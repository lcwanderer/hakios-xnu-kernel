/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * HakiOS: Apple80211 v2 (Darwin 27 / 24C69 compatibility).
 *
 * Replaces upstream/kernel/drivers/board/apple80211.c (row 863 in link.filelist)
 * while keeping full backwards compatibility with SIOCGA80211/SIOCSA80211 and
 * sharing a single dispatch table with BoardWLAN_v2.cpp's IO80211APIUserClient.
 */
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/kern_event.h>
#include <sys/kernel.h>
#include <sys/proc.h>
#include <sys/board/input.h>
#include <sys/board/net.h>
#include <sys/board/sta.h>
#include <sys/sockio.h>
#include <sys/systm.h>

#include "log.h"
#include "apple80211_24c69.h"

_Static_assert(sizeof(struct hakios_sta_bss) == APPLE80211_STA_BSS_WIRE_BYTES,
    "hakios_sta_bss wire size must remain 1080 B");

#define NOISE_FLOOR     (-95)

static char interface_name[16] = "en0";

static LCK_GRP_DECLARE(apple80211_lock_group, "hakios-apple80211");
static LCK_MTX_DECLARE(apple80211_lock, &apple80211_lock_group);
static unsigned result_next;
static uint32_t join_result;

static char ident_driver[256] = HAKIOS_A80211_DEFAULT_IDENT;
static char ident_hardware[256] = HAKIOS_A80211_DEFAULT_IDENT;
static struct hakios_a80211_sec_hooks sec_hooks;

/* Single shared dispatch table for SIOCGA80211/SIOCSA80211 and IO80211APIUserClient. */
static const struct hakios_a80211_dispatch_entry a80211_dispatch_table[] = {
	{   1, "SSID",                      1, 0, 0 },
	{   2, "AUTH_TYPE",                 1, 0, 0 },
	{   4, "CHANNEL",                   1, 0, 0 },
	{   5, "POWERSAVE",                 1, 0, 0 },
	{   8, "RATE",                      1, 0, 0 },
	{   9, "BSSID",                     1, 0, 0 },
	{  10, "SCAN_REQ",                  0, 1, 0 },
	{  11, "SCAN_RESULT",               1, 0, 0 },
	{  12, "CARD_CAPABILITIES",         1, 0, 0 },
	{  13, "STATE",                     1, 0, 0 },
	{  14, "PHY_MODE",                  1, 0, 0 },
	{  15, "OP_MODE",                   1, 0, 0 },
	{  16, "RSSI",                      1, 0, 0 },
	{  17, "NOISE",                     1, 0, 0 },
	{  19, "POWER",                     1, 1, 0 },
	{  20, "ASSOCIATE",                 0, 1, 0 },
	{  21, "ASSOCIATE_RESULT",          1, 0, 0 },
	{  22, "DISASSOCIATE",              0, 1, 0 },
	{  27, "SUPPORTED_CHANNELS",        1, 0, 0 },
	{  43, "DRIVER_VERSION",            1, 0, 0 },
	{  44, "HARDWARE_VERSION",          1, 0, 0 },
	{  51, "COUNTRY_CODE",              1, 0, 0 },
	{  57, "MCS",                       1, 0, 0 },
	{ 103, "CURRENT_NETWORK",           1, 0, 0 },
	{ 106, "RSSI_BOUNDS",               1, 0, 0 },
	{ 207, "CHANNELS_INFO",             1, 0, 0 },
	{ 254, "HW_SUPPORTED_CHANNELS",     1, 0, 0 },
	{ 365, "DISPLAY_STATE",             0, 1, 0 },
	{ 383, "SET_PROPERTY",              0, 1, 0 },
	{ 471, "MOVING_NETWORK",            0, 1, 0 },
	{ 473, "MIMO_CONFIG",               0, 1, 0 },
	{ 481, "HEARTBEAT",                 0, 1, 0 },
	{ 483, "EXTERNAL_POWER_STATE",      0, 1, 0 },
	{ 485, "APP_STATE",                 0, 1, 0 },
	{ 512, "INFRA_ENUMERATED",          0, 1, 0 },
	{ 560, "PROTOCOL_CLEANUP_COMPLETE", 0, 1, 0 },
	{ 564, "FILTER_MONITOR_EVENTS",     0, 1, 0 },
	{ 571, "DEVICE_ORIENTATION",        0, 1, 0 },
	{ 572, "ACCESSORY_STATE",           0, 1, 0 },
	{ 582, "REAL_TIME_3PARTY_APP",      0, 1, 0 },
};

static const char *
type_name(int32_t type)
{
	static const struct {
		int32_t type;
		const char *name;
	} extra_names[] = {
		{ 3, "CIPHER_KEY" }, { 6, "PROTMODE" }, { 7, "TXPOWER" }, { 18, "INT_MIT" },
		{ 23, "STATUS_DEV_NAME" }, { 24, "IBSS_MODE" }, { 25, "HOST_AP_MODE" },
		{ 26, "AP_MODE" }, { 28, "LOCALE" }, { 29, "DEAUTH" }, { 30, "COUNTERMEASURES" },
		{ 32, "RATE_SET" }, { 42, "STATION_LIST" }, { 46, "RSN_IE" },
		{ 47, "BACKGROUND_SCAN" }, { 48, "AP_IE_LIST" }, { 49, "STATS" },
		{ 50, "ASSOCIATION_STATUS" }, { 54, "RADIO_INFO" }, { 66, "MCS_INDEX_SET" },
		{ 79, "STA_STATS" }, { 80, "ROAM_THRESH" }, { 85, "IE" },
		{ 86, "SCAN_REQ_MULTIPLE" }, { 87, "BTCOEX_MODE" }, { 90, "SCANCACHE_CLEAR" },
		{ 94, "VIRTUAL_IF_CREATE" }, { 95, "VIRTUAL_IF_DELETE" }, { 96, "VIRTUAL_IF_ROLE" },
		{ 97, "VIRTUAL_IF_PARENT" }, { 107, "ROAM" }, { 115, "POWER_DEBUG_INFO" },
		{ 387, "COLOCATED_NETWORK_SCOPE_ID" }, { 552, "DEVICE_TYPE_IN_DHCP_ALLOW" },
		{ 563, "CONNECTION_ID" },
	};

	for (unsigned i = 0; i < sizeof(a80211_dispatch_table) / sizeof(a80211_dispatch_table[0]); i++) {
		if (a80211_dispatch_table[i].req_type == type) {
			return a80211_dispatch_table[i].name;
		}
	}
	for (unsigned i = 0; i < sizeof(extra_names) / sizeof(extra_names[0]); i++) {
		if (extra_names[i].type == type) {
			return extra_names[i].name;
		}
	}
	return "?";
}

const struct hakios_a80211_dispatch_entry *
hakios_apple80211_dispatch_table(unsigned *count_out)
{
	if (count_out != NULL) {
		*count_out = (unsigned)(sizeof(a80211_dispatch_table) / sizeof(a80211_dispatch_table[0]));
	}
	return a80211_dispatch_table;
}

void
hakios_apple80211_set_identity(const char *driver_ver, const char *hw_ver)
{
	lck_mtx_lock(&apple80211_lock);
	if (driver_ver != NULL && driver_ver[0] != '\0') {
		strlcpy(ident_driver, driver_ver, sizeof(ident_driver));
	}
	if (hw_ver != NULL && hw_ver[0] != '\0') {
		strlcpy(ident_hardware, hw_ver, sizeof(ident_hardware));
	}
	lck_mtx_unlock(&apple80211_lock);
}

void
hakios_apple80211_set_sec_hooks(const struct hakios_a80211_sec_hooks *hooks)
{
	lck_mtx_lock(&apple80211_lock);
	if (hooks != NULL) {
		sec_hooks = *hooks;
	} else {
		bzero(&sec_hooks, sizeof(sec_hooks));
	}
	lck_mtx_unlock(&apple80211_lock);
}

static bool
sae_enabled(void)
{
	bool ready;

	lck_mtx_lock(&apple80211_lock);
	ready = sec_hooks.sae_ready &&
	    (sec_hooks.sae_supported == NULL || sec_hooks.sae_supported());
	lck_mtx_unlock(&apple80211_lock);
	return ready;
}

static bool
pmf_enabled(void)
{
	bool ready;

	lck_mtx_lock(&apple80211_lock);
	ready = sec_hooks.pmf_ready &&
	    (sec_hooks.pmf_supported == NULL || sec_hooks.pmf_supported());
	lck_mtx_unlock(&apple80211_lock);
	return ready;
}

/* Unified user/kernel buffer transfer context */
struct req_ctx {
	int32_t req_type;
	int32_t req_val;
	uint32_t req_len;
	uint64_t data_addr;
	void *kbuf;
	uint32_t kbuf_cap;
	bool is_kernel;
};

static int
req_copyin(const struct req_ctx *ctx, void *dst, size_t len)
{
	if (len == 0) {
		return 0;
	}
	if (ctx->is_kernel) {
		if (ctx->kbuf == NULL || len > ctx->kbuf_cap) {
			return EINVAL;
		}
		memcpy(dst, ctx->kbuf, len);
		return 0;
	}
	if ((user_addr_t)ctx->data_addr == USER_ADDR_NULL) {
		return EINVAL;
	}
	return copyin((user_addr_t)ctx->data_addr, dst, len);
}

static int
req_give(const struct req_ctx *ctx, const void *src, size_t len)
{
	size_t n = len < ctx->req_len ? len : ctx->req_len;

	if (ctx->is_kernel) {
		if (ctx->kbuf == NULL) {
			return 0;
		}
		if (n > ctx->kbuf_cap) {
			n = ctx->kbuf_cap;
		}
		memcpy(ctx->kbuf, src, n);
		return 0;
	}
	if ((user_addr_t)ctx->data_addr == USER_ADDR_NULL) {
		return 0;
	}
	return copyout(src, (user_addr_t)ctx->data_addr, n);
}

static unsigned
bss_ssid_length(const struct hakios_sta_bss *bss)
{
	return bss->ssid_length <= sizeof(bss->ssid) ? bss->ssid_length : sizeof(bss->ssid);
}

static unsigned
bss_elements_length(const struct hakios_sta_bss *bss)
{
	return bss->elements_length <= sizeof(bss->elements) ? bss->elements_length : sizeof(bss->elements);
}

static int
give_network(const struct req_ctx *ctx, const struct hakios_sta_bss *bss)
{
	struct apple80211_scan_result *result = kalloc_data(sizeof(*result), Z_WAITOK | Z_ZERO);
	unsigned room = sizeof(result->elements), elements = bss_elements_length(bss);
	int error;

	if (result == NULL) {
		return ENOMEM;
	}
	if (ctx->req_len >= sizeof(*result) &&
	    req_copyin(ctx, result, offsetof(struct apple80211_scan_result, elements)) == 0 &&
	    result->elements_length < room) {
		room = result->elements_length;
	}
	bzero(result, sizeof(*result));
	result->version = 1;
	hakios_apple80211_channel_fill(&result->channel, bss->frequency, false, false);
	result->rssi = bss->rssi;
	result->noise_known = 1;
	result->noise = NOISE_FLOOR;
	result->snr = (int16_t)(bss->rssi > NOISE_FLOOR ? bss->rssi - NOISE_FLOOR : 0);
	result->beacon_interval = bss->beacon_interval;
	result->capability = bss->capability;
	memcpy(result->bssid, bss->bssid, sizeof(result->bssid));
	result->ssid_length = (uint8_t)bss_ssid_length(bss);
	memcpy(result->ssid, bss->ssid, result->ssid_length);
	result->age_ms = bss->age_ms;
	result->elements_length = (uint16_t)(elements <= room ? elements : 0);
	memcpy(result->elements, bss->elements, result->elements_length);
	for (unsigned at = 0; at + 2 <= elements && at + 2 + bss->elements[at + 1] <= elements;
	    at += 2 + bss->elements[at + 1]) {
		for (unsigned i = 0; (bss->elements[at] == 1 || bss->elements[at] == 50) &&
		    i < bss->elements[at + 1]; i++) {
			unsigned rate = (bss->elements[at + 2 + i] & 0x7f) / 2;

			if (rate != 0 && rate <= 54 && result->rate_count < 15) {
				result->rates[result->rate_count++] = rate;
			}
		}
	}
	error = req_give(ctx, result, sizeof(*result));
	kfree_data(result, sizeof(*result));
	return error;
}

static int
auth_refused(uint32_t upper, const char **name_out, const char **why_out)
{
	if ((upper & APPLE80211_AUTH_UPPER_PASSPHRASE) != 0) {
		return 0;
	}
	if ((upper & APPLE80211_AUTH_UPPER_SAE) != 0) {
		if (sae_enabled()) {
			return 0;
		}
		if (name_out) *name_out = "WPA3 Personal (SAE)";
		if (why_out) *why_out = "SAE hook not registered";
		return 1;
	}
	if ((upper & APPLE80211_AUTH_UPPER_PSK_SHA256) != 0) {
		if (pmf_enabled()) {
			return 0;
		}
		if (name_out) *name_out = "WPA2 PSK-SHA256 (PMF)";
		if (why_out) *why_out = "PMF hook not registered";
		return 1;
	}
	if ((upper & APPLE80211_AUTH_UPPER_ENTERPRISE) != 0) {
		if (name_out) *name_out = "an enterprise network (802.1X)";
		if (why_out) *why_out = "the station has no EAP";
		return 1;
	}
	return 0;
}

static int
handle_get(struct req_ctx *ctx)
{
	struct hakios_sta_state *state;
	int error = 0;

	switch (ctx->req_type) {
	case 43:
	case 44: {
		char name[256];

		lck_mtx_lock(&apple80211_lock);
		memcpy(name, ctx->req_type == 43 ? ident_driver : ident_hardware, sizeof(name));
		lck_mtx_unlock(&apple80211_lock);
		return req_give(ctx, name, sizeof(name));
	}
	case 12: {
		uint8_t bits[13] = { 0 };
		static const uint8_t base_caps[] = { 2, 3, 6, 9, 10, 14, 17, 19 };

		for (unsigned i = 0; i < sizeof(base_caps); i++) {
			bits[base_caps[i] / 8] |= (uint8_t)(1u << (base_caps[i] % 8));
		}
		if (pmf_enabled()) {
			bits[APPLE80211_CAP_PMF / 8] |= (uint8_t)(1u << (APPLE80211_CAP_PMF % 8));
		}
		if (sae_enabled()) {
			bits[APPLE80211_CAP_SAE / 8] |= (uint8_t)(1u << (APPLE80211_CAP_SAE % 8));
		}
		return req_give(ctx, bits, sizeof(bits));
	}
	case 19: {
		struct {
			uint32_t version, radios, state[4];
		} answer = { .version = 1, .radios = 1, .state = { !hakios_sta_present() || hakios_sta_powered() } };

		return req_give(ctx, &answer, sizeof(answer));
	}
	case 15:
		ctx->req_val = 1;
		return 0;
	case 106: {
		struct {
			uint32_t version;
			int32_t least, most, threshold;
		} answer = { .version = 1, .least = -19, .most = 65, .threshold = -80 };
		int32_t threshold = 0;

		if (PE_parse_boot_argn("wifi_rssi_threshold", &threshold, sizeof(threshold)) &&
		    threshold >= -127 && threshold <= -1) {
			answer.threshold = threshold;
		}
		return req_give(ctx, &answer, sizeof(answer));
	}
	case 27:
	case 254: {
		struct apple80211_channels *answer;
		struct hakios_sta_channel channels[96];
		unsigned count = hakios_sta_channels(channels, 96);

		if (count == 0 || (answer = kalloc_data(sizeof(*answer), Z_WAITOK | Z_ZERO)) == NULL) {
			return count == 0 ? ENXIO : ENOMEM;
		}
		answer->version = 1;
		answer->count = count;
		for (unsigned i = 0; i < count; i++) {
			hakios_apple80211_channel_fill(&answer->channels[i], channels[i].frequency,
			    (channels[i].flags & HAKIOS_STA_CHANNEL_PASSIVE) != 0,
			    (channels[i].flags & HAKIOS_STA_CHANNEL_RADAR) != 0);
		}
		error = req_give(ctx, answer, sizeof(*answer));
		kfree_data(answer, sizeof(*answer));
		return error;
	}
	case 207: {
		struct apple80211_channels_info *answer;
		struct hakios_sta_channel channels[96];
		unsigned count = hakios_sta_channels(channels, 96);

		if (count == 0 || (answer = kalloc_data(sizeof(*answer), Z_WAITOK | Z_ZERO)) == NULL) {
			return count == 0 ? ENXIO : ENOMEM;
		}
		answer->count = (uint16_t)count;
		for (unsigned i = 0; i < count; i++) {
			struct apple80211_channel channel;

			hakios_apple80211_channel_fill(&channel, channels[i].frequency,
			    (channels[i].flags & HAKIOS_STA_CHANNEL_PASSIVE) != 0,
			    (channels[i].flags & HAKIOS_STA_CHANNEL_RADAR) != 0);
			answer->number[i] = (uint8_t)channel.channel;
			answer->dfs[i] = (channels[i].flags & HAKIOS_STA_CHANNEL_RADAR) != 0;
			answer->passive[i] = (channels[i].flags & HAKIOS_STA_CHANNEL_PASSIVE) != 0;
			answer->flags[i] = channel.flags;
		}
		error = req_give(ctx, answer, sizeof(*answer));
		kfree_data(answer, sizeof(*answer));
		return error;
	}
	case 5:
		ctx->req_val = 0;
		return 0;
	case 51: {
		char code[3] = { 0 };

		if (!hakios_sta_country(code) || ctx->req_len < 2) {
			return ENXIO;
		}
		return req_give(ctx, code, sizeof(code));
	}
	case 21:
		lck_mtx_lock(&apple80211_lock);
		ctx->req_val = (int32_t)join_result;
		lck_mtx_unlock(&apple80211_lock);
		return 0;
	case 11: {
		struct hakios_sta_bss *bss = kalloc_data(sizeof(*bss), Z_WAITOK);
		unsigned index;
		bool there;

		if (bss == NULL) {
			return ENOMEM;
		}
		lck_mtx_lock(&apple80211_lock);
		index = result_next++;
		lck_mtx_unlock(&apple80211_lock);
		there = hakios_sta_heard(index, bss);
		error = there ? give_network(ctx, bss) : EIO;
		kfree_data(bss, sizeof(*bss));
		return error;
	}
	default:
		break;
	}

	if ((state = kalloc_data(sizeof(*state), Z_WAITOK)) == NULL) {
		return ENOMEM;
	}
	hakios_sta_state(state);
	switch (ctx->req_type) {
	case 13:
		ctx->req_val = state->phase == HAKIOS_STA_JOINED ? 4 :
		    state->phase == HAKIOS_STA_JOINING ? 2 :
		    state->phase == HAKIOS_STA_SCANNING ? 1 : 0;
		break;
	case 1:
		if (state->phase != HAKIOS_STA_JOINED) {
			error = ENXIO;
		} else if ((error = req_give(ctx, state->bss.ssid, bss_ssid_length(&state->bss))) == 0) {
			ctx->req_len = bss_ssid_length(&state->bss);
		}
		break;
	case 9:
		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : req_give(ctx, state->bss.bssid, 6);
		break;
	case 4: {
		struct {
			uint32_t version;
			struct apple80211_channel channel;
		} answer = { .version = 1 };

		if (state->phase != HAKIOS_STA_JOINED) {
			error = ENXIO;
		} else {
			hakios_apple80211_channel_fill(&answer.channel, state->bss.frequency, false, false);
			error = req_give(ctx, &answer, sizeof(answer));
		}
		break;
	}
	case 16: {
		struct {
			uint32_t version, radios, unit;
			int32_t each[4], all, each_ext[4], all_ext;
		} answer = { .version = 1, .radios = 1, .each = { state->bss.rssi }, .all = state->bss.rssi,
			     .each_ext = { state->bss.rssi }, .all_ext = state->bss.rssi };

		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : req_give(ctx, &answer, sizeof(answer));
		break;
	}
	case 103:
		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : give_network(ctx, &state->bss);
		break;
	case 17: {
		int noise = state->noise != 0 ? state->noise : NOISE_FLOOR;
		struct {
			uint32_t version, radios, unit;
			int32_t each[4], all, each_ext[4], all_ext;
		} answer = { .version = 1, .radios = 1, .each = { noise }, .all = noise,
			     .each_ext = { noise }, .all_ext = noise };

		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : req_give(ctx, &answer, sizeof(answer));
		break;
	}
	case 8: {
		struct {
			uint32_t version, radios, rate[4];
		} answer = { .version = 1, .radios = 1, .rate = { (state->tx_kbps + 500) / 1000 } };

		error = state->phase != HAKIOS_STA_JOINED || state->tx_kbps == 0 ? ENXIO :
		    req_give(ctx, &answer, sizeof(answer));
		break;
	}
	case 57: {
		struct {
			uint32_t version, index;
		} answer = { .version = 1, .index = state->tx_mcs };

		error = state->phase != HAKIOS_STA_JOINED || state->tx_kind == HAKIOS_STA_RATE_LEGACY ? ENXIO :
		    req_give(ctx, &answer, sizeof(answer));
		break;
	}
	case 14: {
		uint32_t active = state->tx_kind == HAKIOS_STA_RATE_HE ? 0x100 :
		    state->tx_kind == HAKIOS_STA_RATE_VHT ? 0x80 :
		    state->tx_kind == HAKIOS_STA_RATE_HT ? 0x10 :
		    state->bss.frequency >= 5000 ? 0x2 : 0x8;
		struct {
			uint32_t version, modes, active;
		} answer = { .version = 1, .modes = 0x2 | 0x4 | 0x8 | 0x10 | 0x80 | 0x100, .active = active };

		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : req_give(ctx, &answer, sizeof(answer));
		break;
	}
	case 2: {
		struct {
			uint32_t version, lower, upper, extended;
		} answer = { .version = 1, .lower = 1, .upper = 8 };

		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : req_give(ctx, &answer, sizeof(answer));
		break;
	}
	default:
		error = EOPNOTSUPP;
		break;
	}
	kfree_data(state, sizeof(*state));
	return error;
}

static int
set_scan(const struct req_ctx *ctx, char *said, size_t said_size)
{
	struct apple80211_scan_request *asked;
	struct hakios_sta_scan *what;
	unsigned unknown = 0;
	int error = 0;

	/* Accepts Darwin 16.5 (5456 B) and Darwin 26/27 (24C69, 5528 B) safely. */
	if (ctx->req_len < APPLE80211_SCAN_REQ_MIN_BYTES) {
		return EINVAL;
	}
	if (!hakios_sta_present()) {
		return EBUSY;
	}
	asked = kalloc_data(sizeof(*asked), Z_WAITOK);
	what = kalloc_data(sizeof(*what), Z_WAITOK | Z_ZERO);
	if (asked == NULL || what == NULL || (error = req_copyin(ctx, asked, sizeof(*asked))) != 0) {
		error = asked == NULL || what == NULL ? ENOMEM : error;
		goto out;
	}
	if (asked->ssid_length <= sizeof(what->ssid)) {
		what->ssid_length = (uint8_t)asked->ssid_length;
		memcpy(what->ssid, asked->ssid, asked->ssid_length);
	}
	what->passive = asked->scan_type == 2;
	what->dwell_ms = asked->dwell_ms;
	for (unsigned i = 0; i < asked->channel_count && i < 400 && asked->channel_count <= 64; i++) {
		unsigned frequency = hakios_apple80211_channel_frequency(&asked->channels[i]);

		if (frequency != 0) {
			what->frequencies[what->frequency_count++] = (uint16_t)frequency;
		} else {
			unknown++;
		}
	}
	snprintf(said, said_size,
	    " (scan: len=%u type=%u ch=%u unk=%u dwell=%u ssid=%u names=%u fl=%#llx)",
	    ctx->req_len, asked->scan_type, asked->channel_count, unknown,
	    asked->dwell_ms, asked->ssid_length, asked->name_count,
	    (unsigned long long)asked->flags);
	if (asked->channel_count != 0 && asked->channel_count <= 64 && what->frequency_count == 0) {
		error = EINVAL;
	} else {
		error = hakios_sta_ask_scan(what);
	}
out:
	if (asked != NULL) {
		kfree_data(asked, sizeof(*asked));
	}
	if (what != NULL) {
		kfree_data(what, sizeof(*what));
	}
	return error;
}

static int
set_join(const struct req_ctx *ctx, char *said, size_t said_size)
{
	struct apple80211_assoc_24c69 *asked24 = NULL;
	struct hakios_sta_join *what = NULL;
	const char *rname = NULL, *rwhy = NULL;
	bool is_24c69 = ctx->req_len >= APPLE80211_ASSOC_24C69_BYTES;
	bool bssid_set = false;
	uint32_t auth_lower = 0, auth_upper = 0, ssid_length = 0;
	uint32_t key_length = 0, key_cipher = 0, aux_pmk_len = 0;
	uint8_t ssid[32] = { 0 }, bssid[6] = { 0 }, key[64] = { 0 }, aux_pmk[32] = { 0 };
	int error = 0;

	if (!is_24c69 && ctx->req_len < offsetof(struct apple80211_assoc, rest)) {
		hakios_say("apple80211: join abi=short len=%u rc=%d\n", ctx->req_len, EINVAL);
		return EINVAL;
	}
	asked24 = kalloc_data(sizeof(*asked24), Z_WAITOK | Z_ZERO);
	what = kalloc_data(sizeof(*what), Z_WAITOK | Z_ZERO);
	if (asked24 == NULL || what == NULL) {
		error = ENOMEM;
		goto out;
	}
	if (is_24c69) {
		if ((error = req_copyin(ctx, asked24, sizeof(*asked24))) != 0) {
			goto out;
		}
		auth_lower = asked24->auth_lower;
		auth_upper = asked24->auth_upper;
		ssid_length = asked24->ssid_length;
		memcpy(ssid, asked24->ssid, sizeof(ssid));
		memcpy(bssid, asked24->bssid, sizeof(bssid));
		key_length = asked24->key_length;
		key_cipher = asked24->key_cipher;
		memcpy(key, asked24->key, sizeof(key));
		aux_pmk_len = asked24->pmk_length;
		memcpy(aux_pmk, asked24->pmk, sizeof(aux_pmk));
	} else {
		struct apple80211_assoc *asked = (struct apple80211_assoc *)(void *)asked24;

		if ((error = req_copyin(ctx, asked, offsetof(struct apple80211_assoc, rest))) != 0) {
			goto out;
		}
		auth_lower = asked->auth_lower;
		auth_upper = asked->auth_upper;
		ssid_length = asked->ssid_length;
		memcpy(ssid, asked->ssid, sizeof(ssid));
		memcpy(bssid, asked->bssid, sizeof(bssid));
		key_length = asked->key_length;
		key_cipher = asked->key_cipher;
		memcpy(key, asked->key, sizeof(key));
	}
	bssid_set = (bssid[0] | bssid[1] | bssid[2] | bssid[3] | bssid[4] | bssid[5]) != 0;
	snprintf(said, said_size,
	    " (join: abi=%s ssid=%u bssid=%s auth=%#x/%#x key=%u cipher=%u)",
	    is_24c69 ? "24c69" : "legacy", ssid_length, bssid_set ? "set" : "any",
	    auth_lower, auth_upper, key_length, key_cipher);
	if (auth_refused(auth_upper, &rname, &rwhy)) {
		hakios_say("apple80211: A JOIN OF %s IS REFUSED (auth %#x): %s\n",
		    rname ? rname : "?", auth_upper, rwhy ? rwhy : "unsupported");
		error = EINVAL;
		goto out;
	}
	if (ssid_length == 0 || ssid_length > sizeof(what->ssid)) {
		error = EINVAL;
		goto out;
	}
	what->ssid_length = (uint8_t)ssid_length;
	memcpy(what->ssid, ssid, ssid_length);
	memcpy(what->bssid, bssid, sizeof(what->bssid));
	if (key_length == 0) {
		what->security = HAKIOS_STA_OPEN;
	} else if (key_cipher == APPLE80211_CIPHER_PMK &&
	    key_length == sizeof(what->pmk)) {
		what->security = HAKIOS_STA_WPA2_PSK;
		memcpy(what->pmk, key, sizeof(what->pmk));
	} else if (key_cipher == APPLE80211_CIPHER_PASSPHRASE &&
	    key_length >= 8 && key_length <= 63) {
		what->security = HAKIOS_STA_WPA2_PSK;
		what->passphrase_length = (uint8_t)key_length;
		memcpy(what->passphrase, key, key_length);
	} else if (is_24c69 && key_cipher == APPLE80211_CIPHER_PASSPHRASE &&
	    key_length == 64 && aux_pmk_len == sizeof(what->pmk)) {
		what->security = HAKIOS_STA_WPA2_PSK;
		memcpy(what->pmk, aux_pmk, sizeof(what->pmk));
	} else {
		error = EINVAL;
		goto out;
	}
	lck_mtx_lock(&apple80211_lock);
	join_result = 0;
	lck_mtx_unlock(&apple80211_lock);
	error = hakios_sta_ask_join(what);
out:
	hakios_say("apple80211: join abi=%s len=%u ssid_len=%u bssid=%s auth=%#x/%#x key=%u cipher=%u rc=%d\n",
	    is_24c69 ? "24c69" : "legacy", ctx->req_len, ssid_length, bssid_set ? "set" : "any",
	    auth_lower, auth_upper, key_length, key_cipher, error);
	memset_s(ssid, sizeof(ssid), 0, sizeof(ssid));
	memset_s(bssid, sizeof(bssid), 0, sizeof(bssid));
	memset_s(key, sizeof(key), 0, sizeof(key));
	memset_s(aux_pmk, sizeof(aux_pmk), 0, sizeof(aux_pmk));
	if (asked24 != NULL) {
		memset_s(asked24, sizeof(*asked24), 0, sizeof(*asked24));
		kfree_data(asked24, sizeof(*asked24));
	}
	if (what != NULL) {
		memset_s(what, sizeof(*what), 0, sizeof(*what));
		kfree_data(what, sizeof(*what));
	}
	return error;
}

static int
handle_set(const struct req_ctx *ctx, char *said, size_t said_size)
{
	switch (ctx->req_type) {
	case 20:
		return set_join(ctx, said, said_size);
	case 22: {
		int error = hakios_sta_ask_leave();

		hakios_say("apple80211: leave rc=%d\n", error);
		return error;
	}
	case 19: {
		struct {
			uint32_t version, radios, state[4];
		} asked;
		int error;

		if (ctx->req_len < sizeof(asked) || (error = req_copyin(ctx, &asked, sizeof(asked))) != 0) {
			return ctx->req_len < sizeof(asked) ? EINVAL : error;
		}
		snprintf(said, said_size, " (power: %s)", asked.state[0] ? "on" : "off");
		return hakios_sta_ask_power(asked.state[0] != 0);
	}
	case 10:
		return set_scan(ctx, said, said_size);
	case 365: case 383: case 471: case 473: case 481: case 483: case 485:
	case 512: case 560: case 564: case 571: case 572: case 582: {
		uint8_t first = 0;

		if (ctx->req_len > 0) {
			(void)req_copyin(ctx, &first, 1);
		}
		snprintf(said, said_size, " (taken: value %d, first byte %u)", ctx->req_val, first);
		return 0;
	}
	default:
		return EOPNOTSUPP;
	}
}

static void
post(uint32_t code, const void *data, uint32_t length)
{
	struct kev_msg message = {
		.vendor_code = KEV_VENDOR_APPLE,
		.kev_class = KEV_IEEE80211_CLASS,
		.kev_subclass = 1,
		.event_code = code,
	};
	char name[16];

	lck_mtx_lock(&apple80211_lock);
	memcpy(name, interface_name, sizeof(name));
	lck_mtx_unlock(&apple80211_lock);
	message.dv[0].data_length = sizeof(name);
	message.dv[0].data_ptr = name;
	if (length != 0) {
		message.dv[1].data_length = length;
		message.dv[1].data_ptr = __DECONST(void *, data);
	}
	kev_post_msg(&message);
}

static void
post_quality(void)
{
	struct hakios_sta_state *state = kalloc_data(sizeof(*state), Z_WAITOK | Z_ZERO);
	struct apple80211_lqm *lqm = kalloc_data(sizeof(*lqm), Z_WAITOK | Z_ZERO);
	static unsigned said;

	if (state != NULL && lqm != NULL) {
		hakios_sta_state(state);
		if (state->phase == HAKIOS_STA_JOINED && state->bss.rssi < 0) {
			int noise = state->noise != 0 ? state->noise : NOISE_FLOOR;

			lqm->rssi_valid = 1;
			lqm->rssi = state->bss.rssi;
			lqm->per_core_valid = 1;
			lqm->per_core_rssi[0] = (int8_t)state->bss.rssi;
			lqm->per_core_rssi[1] = (int8_t)0x80;
			lqm->snr_valid = 1;
			lqm->snr = (int16_t)(state->bss.rssi > noise ? state->bss.rssi - noise : 0);
			lqm->noise_valid = 1;
			lqm->noise = (int16_t)noise;
			post(APPLE80211_EVENT_LQM, lqm, sizeof(*lqm));
			if (said < 20) {
				said++;
				printf("apple80211: LQM %d dBm, noise %d, SNR %d, tx %u kbit/s\n",
				    lqm->rssi, lqm->noise, lqm->snr, state->tx_kbps);
			}
		}
	}
	if (state != NULL) {
		kfree_data(state, sizeof(*state));
	}
	if (lqm != NULL) {
		kfree_data(lqm, sizeof(*lqm));
	}
}

void
hakios_apple80211_event(enum hakios_sta_event event, int status)
{
	static unsigned said;

	if (said < 200) {
		said++;
		printf("apple80211: sta event %d status %d\n", (int)event, status);
	}
	switch (event) {
	case HAKIOS_STA_POWER:
		post(APPLE80211_EVENT_POWER_CHANGED, NULL, 0);
		break;
	case HAKIOS_STA_SCAN_DONE:
		lck_mtx_lock(&apple80211_lock);
		result_next = 0;
		lck_mtx_unlock(&apple80211_lock);
		post(APPLE80211_EVENT_SCAN_DONE, NULL, 0);
		break;
	case HAKIOS_STA_JOIN_DONE: {
		uint32_t jr;

		if (!hakios_sta_join_by_darwin()) {
			break;
		}
		lck_mtx_lock(&apple80211_lock);
		jr = join_result = status == 0 ? 1 : status == EAUTH ? 21 : status == ETIMEDOUT ? 9 : 2;
		lck_mtx_unlock(&apple80211_lock);
		hakios_say("apple80211: event=%d status=%d jr=%u\n", (int)event, status, jr);
		post(APPLE80211_EVENT_ASSOC_DONE, NULL, 0);
		break;
	}
	case HAKIOS_STA_LINK: {
		uint32_t jr;
		struct apple80211_link_changed link = {
			.down = (uint8_t)(status != 1),
			.involuntary = (uint8_t)(status != 1 && status != 0),
			.reason = (status != 1 && status != 0) ? 4u : 0u,
		};
		struct hakios_sta_state *state = kalloc_data(sizeof(*state), Z_WAITOK | Z_ZERO);

		lck_mtx_lock(&apple80211_lock);
		jr = join_result;
		lck_mtx_unlock(&apple80211_lock);
		hakios_say("apple80211: event=%d status=%d jr=%u\n", (int)event, status, jr);

		if (state != NULL) {
			hakios_sta_state(state);
			link.rssi = status == 1 ? state->bss.rssi : 0;
			if (status == 1) {
				int noise = state->noise != 0 ? state->noise : NOISE_FLOOR;

				link.noise = (uint16_t)(int16_t)noise;
				link.snr = (uint16_t)(state->bss.rssi > noise ? state->bss.rssi - noise : 0);
			}
			kfree_data(state, sizeof(*state));
		}
		post(APPLE80211_EVENT_SSID_CHANGED, NULL, 0);
		post(APPLE80211_EVENT_BSSID_CHANGED, NULL, 0);
		post(APPLE80211_EVENT_LINK_CHANGED, &link, sizeof(link));
		if (status == 1) {
			post_quality();
		}
		break;
	}
	case HAKIOS_STA_QUALITY:
		post_quality();
		break;
	}
}

static struct {
	int32_t type;
	bool set;
	unsigned times, answered;
	int last_error;
} kinds[96];
static unsigned kind_count;

static void
note(int32_t req_type, bool is_set, int error)
{
	unsigned i;

	lck_mtx_lock(&apple80211_lock);
	for (i = 0; i < kind_count && !(kinds[i].type == req_type && kinds[i].set == is_set); i++) {
	}
	if (i < sizeof(kinds) / sizeof(kinds[0])) {
		if (i == kind_count) {
			kinds[kind_count++] = (typeof(kinds[0])) { .type = req_type, .set = is_set };
		}
		kinds[i].times++;
		kinds[i].answered += error == 0;
		kinds[i].last_error = error != 0 ? error : kinds[i].last_error;
	}
	lck_mtx_unlock(&apple80211_lock);
}

void
hakios_apple80211_summary(void)
{
	static bool said;

	if (said) {
		return;
	}
	said = true;
	for (unsigned i = 0; i < kind_count; i++) {
		if (kinds[i].last_error != 0) {
			hakios_say("apple80211: %s %d (%s) %u/%u; last err %d%s\n",
			    kinds[i].set ? "set" : "get", kinds[i].type, type_name(kinds[i].type),
			    kinds[i].answered, kinds[i].times, kinds[i].last_error,
			    kinds[i].last_error == EOPNOTSUPP ? " (not built)" : "");
		} else {
			hakios_say("apple80211: %s %d (%s) %u/%u\n",
			    kinds[i].set ? "set" : "get", kinds[i].type, type_name(kinds[i].type),
			    kinds[i].answered, kinds[i].times);
		}
	}
}

/* Single shared dispatcher invoked by both SIOCGA80211/SIOCSA80211 and IO80211APIUserClient. */
static int
dispatch_common(const char *transport, bool is_set, struct req_ctx *ctx, bool privileged)
{
	static unsigned said;
	char who[32] = "?", what[200] = "";
	int error;

	proc_selfname(who, sizeof(who));
	error = !is_set ? handle_get(ctx) : !privileged ? EPERM : handle_set(ctx, what, sizeof(what));
	note(ctx->req_type, is_set, error);
	if (said < 800) {
		said++;
		printf("apple80211[%s]: %s %s %d (%s), val %d, %u B%s: %s",
		    transport, who, is_set ? "sets" : "gets", ctx->req_type,
		    type_name(ctx->req_type), ctx->req_val, ctx->req_len, what,
		    error == 0 ? "ok\n" : error == EOPNOTSUPP ? "REFUSED\n" : "");
		if (error != 0 && error != EOPNOTSUPP) {
			printf("error %d\n", error);
		}
	}
	return error;
}

int
hakios_apple80211_iouc_req(uint32_t is_set, int32_t req_type,
    int32_t *req_val, uint32_t *req_len, void *kbuf, uint32_t kbuf_cap, bool privileged)
{
	struct req_ctx ctx = {
		.req_type = req_type,
		.req_val = req_val ? *req_val : 0,
		.req_len = req_len ? *req_len : 0,
		.data_addr = 0,
		.kbuf = kbuf,
		.kbuf_cap = kbuf_cap,
		.is_kernel = true,
	};
	int error = dispatch_common("iouc", is_set != 0, &ctx, privileged);

	if (req_val != NULL) {
		*req_val = ctx.req_val;
	}
	if (req_len != NULL) {
		*req_len = ctx.req_len;
	}
	return error;
}

errno_t
hakios_apple80211_ioctl(u_long command, void *data)
{
	struct apple80211req *request = data;
	bool is_set = command == APPLE80211_SIOCSA80211;
	struct req_ctx ctx;
	int error;

	if (command != APPLE80211_SIOCSA80211 && command != APPLE80211_SIOCGA80211) {
		return EOPNOTSUPP;
	}
	if (request == NULL) {
		return EINVAL;
	}
	ctx.req_type = request->req_type;
	ctx.req_val = request->req_val;
	ctx.req_len = request->req_len;
	ctx.data_addr = request->req_data;
	ctx.kbuf = NULL;
	ctx.kbuf_cap = 0;
	ctx.is_kernel = false;
	error = dispatch_common("ioctl", is_set, &ctx, suser(kauth_cred_get(), NULL) == 0);
	request->req_val = ctx.req_val;
	request->req_len = ctx.req_len;
	return error;
}

void
hakios_apple80211_set_ifname(const char *ifname)
{
	if (ifname == NULL || ifname[0] == '\0') {
		return;
	}
	lck_mtx_lock(&apple80211_lock);
	bzero(interface_name, sizeof(interface_name));
	strlcpy(interface_name, ifname, sizeof(interface_name));
	lck_mtx_unlock(&apple80211_lock);
}

void
hakios_apple80211_get_ifname(char out_ifname[16])
{
	if (out_ifname == NULL) {
		return;
	}
	lck_mtx_lock(&apple80211_lock);
	memcpy(out_ifname, interface_name, 16u);
	lck_mtx_unlock(&apple80211_lock);
}
