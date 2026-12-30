// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Header-only Fig v2 (WCN8841) 802.11 Beacon/ProbeResp IE parser, AP dedup/aging
 * table, DPRX RXDMA_DST descriptor decoder, and exact XNU sta.h/BoardWLAN ABI
 * export helper.
 *
 * Verified ABI boundary (out/std-pac-24c69-d93ap-v265/link.filelist row 1105):
 *   - BoardWLAN.cpo exports _HakiosWLANStart and creates the IOKit hierarchy
 *     (IONetworkController -> IOEthernetController -> IO80211Controller ->
 *     IONetworkInterface -> HakiosWLAN) plus BSD en0 with IO80211InterfaceRole.
 *     Its newUserClient returns kIOReturnUnsupported (0xe00002c7).
 *   - Actual scan/join/network state reaches wifid (com.apple.wifid.plist,
 *     _LimitLoadToDeviceTree: ["wlan", ...]) via:
 *       bsd/sys/board/sta.h  -> struct hakios_sta_bss (1080 B) / hakios_sta_ops
 *       bsd/dev/board/apple80211.c -> SCAN_RESULT (11) / CURRENT_NETWORK (103)
 *       bsd/sys/board/net.h  -> struct hakios_net_link (en0, max 1514 B)
 */
#ifndef VENICE_FIG_SCAN_H
#define VENICE_FIG_SCAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "venice_fig_wmi.h"

#define VENICE_STA_ELEMENTS_MOST        1024u
#define VENICE_FIG_AP_TABLE_CAP         32u
#define VENICE_FIG_AP_MAX_RATES         16u

/* Security classification bits (derived from capinfo + RSN/WPA IEs). */
#define VENICE_SEC_OPEN                 0x0000u
#define VENICE_SEC_PRIVACY              0x0001u
#define VENICE_SEC_WPA1                 0x0002u
#define VENICE_SEC_WPA2_PSK             0x0004u
#define VENICE_SEC_WPA2_PSK_SHA256      0x0008u
#define VENICE_SEC_WPA3_SAE             0x0010u
#define VENICE_SEC_ENTERPRISE           0x0020u
#define VENICE_SEC_MFPC                 0x0040u
#define VENICE_SEC_MFPR                 0x0080u

/* Cipher suite type tags (RSN OUI 00-0f-ac). */
#define VENICE_RSN_CIPHER_TKIP          2u
#define VENICE_RSN_CIPHER_CCMP128       4u
#define VENICE_RSN_CIPHER_GCMP128       8u
#define VENICE_RSN_CIPHER_GCMP256       9u
#define VENICE_RSN_CIPHER_CCMP256       10u

/* Byte-exact mirror of bsd/sys/board/sta.h:struct hakios_sta_bss (1080 B). */
struct venice_sta_bss_wire {
	uint8_t bssid[6];
	uint8_t ssid[32];
	uint8_t ssid_length;
	uint16_t frequency;
	int16_t rssi;
	uint16_t beacon_interval;
	uint16_t capability;
	uint32_t age_ms;
	uint16_t elements_length;
	uint8_t elements[VENICE_STA_ELEMENTS_MOST];
};

_Static_assert(sizeof(struct venice_sta_bss_wire) == 1080u &&
    offsetof(struct venice_sta_bss_wire, bssid) == 0u &&
    offsetof(struct venice_sta_bss_wire, ssid) == 6u &&
    offsetof(struct venice_sta_bss_wire, ssid_length) == 38u &&
    offsetof(struct venice_sta_bss_wire, frequency) == 40u &&
    offsetof(struct venice_sta_bss_wire, rssi) == 42u &&
    offsetof(struct venice_sta_bss_wire, beacon_interval) == 44u &&
    offsetof(struct venice_sta_bss_wire, capability) == 46u &&
    offsetof(struct venice_sta_bss_wire, age_ms) == 48u &&
    offsetof(struct venice_sta_bss_wire, elements_length) == 52u &&
    offsetof(struct venice_sta_bss_wire, elements) == 54u,
    "venice_sta_bss_wire must match XNU bsd/sys/board/sta.h:hakios_sta_bss");

/* Lightweight parsed summary (safe for XNU kernel stack: ~128 B). */
struct venice_fig_ap_parsed {
	bool valid;
	bool is_probe_resp;
	bool hidden_ssid;
	bool rsn_present;
	bool wpa_present;
	uint8_t bssid[6];
	uint8_t ssid_raw[32];
	uint8_t ssid_len;
	char ssid[33];
	uint8_t ds_channel;
	uint8_t n_rates;
	uint8_t rates[VENICE_FIG_AP_MAX_RATES]; /* 500 kbps units, basic bit stripped */
	uint8_t rsn_group_cipher;
	uint8_t rsn_pairwise_mask; /* bit 0=TKIP, 1=CCMP128, 2=GCMP128, 3=GCMP256/CCMP256 */
	uint16_t rsn_caps;
	uint16_t sec_flags;
	uint16_t beacon_interval;
	uint16_t capability;
	uint32_t freq_mhz;
	int32_t rssi_dbm;
	uint16_t ie_off;
	uint16_t ie_len;
};

struct venice_fig_ap_entry {
	bool used;
	bool is_probe_resp;
	bool hidden_ssid;
	uint8_t bssid[6];
	uint8_t ssid_raw[32];
	uint8_t ssid_len;
	char ssid[33];
	uint8_t ds_channel;
	uint8_t n_rates;
	uint8_t rates[VENICE_FIG_AP_MAX_RATES];
	uint16_t rsn_caps;
	uint16_t sec_flags;
	uint16_t beacon_interval;
	uint16_t capability;
	uint32_t freq_mhz;
	int32_t rssi_dbm;
	uint64_t last_seen_ms;
	uint32_t seen_count;
	uint16_t elements_length;
	uint8_t elements[VENICE_STA_ELEMENTS_MOST];
};

struct venice_fig_ap_table {
	uint32_t count;
	uint32_t drops_full;
	uint32_t aged_out;
	struct venice_fig_ap_entry entries[VENICE_FIG_AP_TABLE_CAP];
};

static inline uint32_t
venice_dot11_chan_to_freq(uint8_t ch)
{
	if (ch >= 1u && ch <= 13u) return 2407u + (uint32_t)ch * 5u;
	if (ch == 14u) return 2484u;
	if (ch >= 36u && ch <= 177u) return 5000u + (uint32_t)ch * 5u;
	return 0u;
}

static inline uint8_t
venice_dot11_freq_to_chan(uint32_t freq_mhz)
{
	if (freq_mhz == 2484u) return 14u;
	if (freq_mhz >= 2412u && freq_mhz <= 2472u && ((freq_mhz - 2407u) % 5u) == 0u) {
		return (uint8_t)((freq_mhz - 2407u) / 5u);
	}
	if (freq_mhz >= 5180u && freq_mhz <= 5885u && ((freq_mhz - 5000u) % 5u) == 0u) {
		return (uint8_t)((freq_mhz - 5000u) / 5u);
	}
	return 0u;
}

static inline const char *
venice_fig_sec_name(uint16_t sec)
{
	bool wpa2 = (sec & (VENICE_SEC_WPA2_PSK | VENICE_SEC_WPA2_PSK_SHA256)) != 0u;
	bool wpa3 = (sec & VENICE_SEC_WPA3_SAE) != 0u;
	if ((sec & VENICE_SEC_ENTERPRISE) != 0u) return "802.1X";
	if (wpa2 && wpa3) return "WPA2/3";
	if (wpa3) return "WPA3-SAE";
	if (wpa2) return "WPA2-PSK";
	if ((sec & VENICE_SEC_WPA1) != 0u) return "WPA1";
	if ((sec & VENICE_SEC_PRIVACY) != 0u) return "WEP";
	return "OPEN";
}

static inline uint8_t
venice_fig_rsn_cipher_bit(uint8_t ctype)
{
	if (ctype == VENICE_RSN_CIPHER_TKIP) return 0x01u;
	if (ctype == VENICE_RSN_CIPHER_CCMP128) return 0x02u;
	if (ctype == VENICE_RSN_CIPHER_GCMP128) return 0x04u;
	if (ctype == VENICE_RSN_CIPHER_GCMP256 || ctype == VENICE_RSN_CIPHER_CCMP256) return 0x08u;
	return 0u;
}

static inline void
venice_dot11_parse_rsn_ie(const uint8_t *ie, uint8_t len, struct venice_fig_ap_parsed *out)
{
	if (!ie || len < 2u || venice_wmi_r16(ie) != 1u) return;
	out->rsn_present = true;
	uint16_t pos = 2u;
	if ((uint32_t)pos + 4u > (uint32_t)len) return;
	if (ie[pos] == 0x00u && ie[pos + 1u] == 0x0fu && ie[pos + 2u] == 0xacu) {
		out->rsn_group_cipher = ie[pos + 3u];
	}
	pos = (uint16_t)(pos + 4u);
	if ((uint32_t)pos + 2u > (uint32_t)len) return;
	uint16_t pw_cnt = venice_wmi_r16(ie + pos);
	pos = (uint16_t)(pos + 2u);
	if ((uint32_t)pos + (uint32_t)pw_cnt * 4u > (uint32_t)len) return;
	for (uint16_t i = 0u; i < pw_cnt; i++) {
		const uint8_t *cs = ie + pos + (uint32_t)i * 4u;
		if (cs[0] == 0x00u && cs[1] == 0x0fu && cs[2] == 0xacu) {
			out->rsn_pairwise_mask |= venice_fig_rsn_cipher_bit(cs[3]);
		}
	}
	pos = (uint16_t)(pos + pw_cnt * 4u);
	if ((uint32_t)pos + 2u > (uint32_t)len) return;
	uint16_t akm_cnt = venice_wmi_r16(ie + pos);
	pos = (uint16_t)(pos + 2u);
	if ((uint32_t)pos + (uint32_t)akm_cnt * 4u > (uint32_t)len) return;
	for (uint16_t i = 0u; i < akm_cnt; i++) {
		const uint8_t *ak = ie + pos + (uint32_t)i * 4u;
		if (ak[0] == 0x00u && ak[1] == 0x0fu && ak[2] == 0xacu) {
			switch (ak[3]) {
			case 1u:
			case 3u:
			case 5u:
				out->sec_flags |= VENICE_SEC_ENTERPRISE;
				break;
			case 2u:
			case 4u:
				out->sec_flags |= VENICE_SEC_WPA2_PSK;
				break;
			case 6u:
				out->sec_flags |= VENICE_SEC_WPA2_PSK_SHA256;
				break;
			case 8u:
			case 9u:
				out->sec_flags |= VENICE_SEC_WPA3_SAE;
				break;
			default:
				break;
			}
		}
	}
	pos = (uint16_t)(pos + akm_cnt * 4u);
	if ((uint32_t)pos + 2u <= (uint32_t)len) {
		out->rsn_caps = venice_wmi_r16(ie + pos);
		if ((out->rsn_caps & 0x0080u) != 0u) out->sec_flags |= VENICE_SEC_MFPC;
		if ((out->rsn_caps & 0x0040u) != 0u) out->sec_flags |= VENICE_SEC_MFPR;
	}
}

/* Parse a raw 802.11 Beacon (0x80) or Probe Response (0x50) frame into out. */
static inline bool
venice_dot11_parse_bcn_or_probe(const uint8_t *frame, uint16_t frame_len,
    uint32_t rx_freq_mhz, int32_t rssi_dbm, struct venice_fig_ap_parsed *out)
{
	memset(out, 0, sizeof(*out));
	if (!frame || frame_len < 36u) return false;
	if (frame[0] != 0x80u && frame[0] != 0x50u) return false;

	out->is_probe_resp = (frame[0] == 0x50u);
	memcpy(out->bssid, frame + 16u, 6u);
	out->beacon_interval = venice_wmi_r16(frame + 32u);
	out->capability = venice_wmi_r16(frame + 34u);
	if ((out->capability & 0x0010u) != 0u) out->sec_flags |= VENICE_SEC_PRIVACY;
	out->freq_mhz = rx_freq_mhz;
	out->rssi_dbm = rssi_dbm;
	out->ie_off = 36u;
	out->ie_len = (uint16_t)(frame_len - 36u);

	uint16_t pos = 36u;
	bool saw_ssid = false;
	while ((uint32_t)pos + 2u <= (uint32_t)frame_len) {
		uint8_t eid = frame[pos];
		uint8_t elen = frame[pos + 1u];
		pos = (uint16_t)(pos + 2u);
		if ((uint32_t)pos + (uint32_t)elen > (uint32_t)frame_len) break;
		const uint8_t *val = frame + pos;
		if (eid == 0u && !saw_ssid) {
			saw_ssid = true;
			uint8_t sl = elen <= 32u ? elen : 32u;
			out->ssid_len = sl;
			bool all_zero = (sl > 0u);
			for (uint8_t i = 0u; i < sl; i++) {
				uint8_t c = val[i];
				if (c != 0u) all_zero = false;
				out->ssid_raw[i] = c;
				out->ssid[i] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '?';
			}
			out->ssid[sl] = '\0';
			out->hidden_ssid = (sl == 0u || all_zero);
		} else if ((eid == 1u || eid == 50u) && out->n_rates < VENICE_FIG_AP_MAX_RATES) {
			for (uint8_t i = 0u; i < elen && out->n_rates < VENICE_FIG_AP_MAX_RATES; i++) {
				uint8_t r = (uint8_t)(val[i] & 0x7fu);
				if (r != 0u) out->rates[out->n_rates++] = r;
			}
		} else if (eid == 3u && elen >= 1u) {
			out->ds_channel = val[0];
			if (out->freq_mhz == 0u) out->freq_mhz = venice_dot11_chan_to_freq(val[0]);
		} else if (eid == 48u) {
			venice_dot11_parse_rsn_ie(val, elen, out);
		} else if (eid == 221u && elen >= 6u &&
		    val[0] == 0x00u && val[1] == 0x50u && val[2] == 0xf2u && val[3] == 0x01u &&
		    venice_wmi_r16(val + 4u) == 1u) {
			out->wpa_present = true;
			out->sec_flags |= VENICE_SEC_WPA1;
		}
		pos = (uint16_t)(pos + elen);
	}
	if (out->ds_channel == 0u && out->freq_mhz != 0u) {
		out->ds_channel = venice_dot11_freq_to_chan(out->freq_mhz);
	}
	if (!saw_ssid) out->hidden_ssid = true;
	out->valid = true;
	return true;
}

/* Parse WMI_MGMT_RX_EVENTID (0x7001) directly into venice_fig_ap_parsed plus raw frame slice. */
static inline bool
venice_wmi_parse_mgmt_rx_ie(const uint8_t *wmi, uint16_t wmi_len,
    struct venice_fig_ap_parsed *out, const uint8_t **frame_out, uint16_t *frame_len_out)
{
	if (!wmi || wmi_len < 4u + 4u + 0x1cu || !out) return false;
	if (venice_rx_mgmt_shape(wmi, wmi_len) != VENICE_RX_VALID) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_wmi_r16(fp);
	if (flen < 0x18u || (uint32_t)(8u + flen) > (uint32_t)wmi_len) return false;

	uint32_t chan = venice_wmi_r32(fp + 0x04u);
	uint32_t snr = venice_wmi_r32(fp + 0x08u);
	uint32_t buf_len = venice_wmi_r32(fp + 0x14u);
	uint32_t freq = flen >= 0x44u ? venice_wmi_r32(fp + 0x44u) : 0u;

	uint16_t pos = (uint16_t)(8u + venice_wmi_align4(flen));
	if ((uint32_t)pos + 4u > (uint32_t)wmi_len) return false;
	uint16_t btlv_len = venice_wmi_r16(wmi + pos);
	if ((uint32_t)pos + 4u + (uint32_t)btlv_len > (uint32_t)wmi_len) return false;
	uint16_t fl = (uint16_t)(buf_len <= btlv_len ? buf_len : btlv_len);
	const uint8_t *f = wmi + pos + 4u;

	if (!venice_dot11_parse_bcn_or_probe(f, fl, freq != 0u ? freq : chan, (int32_t)snr - 95, out)) {
		return false;
	}
	if (frame_out) *frame_out = f;
	if (frame_len_out) *frame_len_out = fl;
	return true;
}

static inline void
venice_fig_ap_table_init(struct venice_fig_ap_table *tbl)
{
	if (tbl) memset(tbl, 0, sizeof(*tbl));
}

/* Insert or update AP entry (dedup by BSSID, merge hidden SSID, keep best RSSI).
 * Returns slot index (>= 0) on insert, -1 on update/dedup, -2 on table full/invalid. */
static inline int
venice_fig_ap_table_upsert(struct venice_fig_ap_table *tbl,
    const struct venice_fig_ap_parsed *ap, const uint8_t *raw_ie, uint16_t raw_ie_len,
    uint64_t now_ms, bool *is_new_out)
{
	if (is_new_out) *is_new_out = false;
	if (!tbl || !ap || !ap->valid) return -2;
	uint16_t copy_ie = raw_ie ? (raw_ie_len <= VENICE_STA_ELEMENTS_MOST ? raw_ie_len : VENICE_STA_ELEMENTS_MOST) : 0u;
	int free_idx = -1;
	for (uint32_t i = 0u; i < VENICE_FIG_AP_TABLE_CAP; i++) {
		struct venice_fig_ap_entry *e = &tbl->entries[i];
		if (!e->used) {
			if (free_idx < 0) free_idx = (int)i;
			continue;
		}
		if (memcmp(e->bssid, ap->bssid, 6u) == 0) {
			e->seen_count++;
			e->last_seen_ms = now_ms;
			if (ap->rssi_dbm > e->rssi_dbm) e->rssi_dbm = ap->rssi_dbm;
			if (ap->freq_mhz != 0u) e->freq_mhz = ap->freq_mhz;
			if (ap->ds_channel != 0u) e->ds_channel = ap->ds_channel;
			if ((e->hidden_ssid || e->ssid_len == 0u) && !ap->hidden_ssid && ap->ssid_len > 0u) {
				e->hidden_ssid = false;
				e->ssid_len = ap->ssid_len;
				memcpy(e->ssid_raw, ap->ssid_raw, ap->ssid_len);
				memcpy(e->ssid, ap->ssid, sizeof(e->ssid));
			}
			e->sec_flags |= ap->sec_flags;
			e->rsn_caps |= ap->rsn_caps;
			if (ap->is_probe_resp && !e->is_probe_resp) e->is_probe_resp = true;
			if (copy_ie > 0u && (e->elements_length == 0u || ap->is_probe_resp)) {
				memcpy(e->elements, raw_ie, copy_ie);
				e->elements_length = copy_ie;
			}
			return -1;
		}
	}
	if (free_idx < 0) {
		tbl->drops_full++;
		return -2;
	}
	struct venice_fig_ap_entry *dst = &tbl->entries[free_idx];
	memset(dst, 0, sizeof(*dst));
	dst->used = true;
	dst->is_probe_resp = ap->is_probe_resp;
	dst->hidden_ssid = ap->hidden_ssid;
	memcpy(dst->bssid, ap->bssid, 6u);
	dst->ssid_len = ap->ssid_len;
	memcpy(dst->ssid_raw, ap->ssid_raw, ap->ssid_len);
	memcpy(dst->ssid, ap->ssid, sizeof(dst->ssid));
	dst->ds_channel = ap->ds_channel;
	dst->n_rates = ap->n_rates;
	memcpy(dst->rates, ap->rates, ap->n_rates);
	dst->rsn_caps = ap->rsn_caps;
	dst->sec_flags = ap->sec_flags;
	dst->beacon_interval = ap->beacon_interval;
	dst->capability = ap->capability;
	dst->freq_mhz = ap->freq_mhz;
	dst->rssi_dbm = ap->rssi_dbm;
	dst->last_seen_ms = now_ms;
	dst->seen_count = 1u;
	if (copy_ie > 0u) {
		memcpy(dst->elements, raw_ie, copy_ie);
		dst->elements_length = copy_ie;
	}
	tbl->count++;
	if (is_new_out) *is_new_out = true;
	return free_idx;
}

/* Age out entries older than max_age_ms relative to now_ms. Returns evicted count. */
static inline uint32_t
venice_fig_ap_table_age(struct venice_fig_ap_table *tbl, uint64_t now_ms, uint64_t max_age_ms)
{
	if (!tbl) return 0u;
	uint32_t evicted = 0u;
	for (uint32_t i = 0u; i < VENICE_FIG_AP_TABLE_CAP; i++) {
		struct venice_fig_ap_entry *e = &tbl->entries[i];
		if (!e->used) continue;
		if (now_ms >= e->last_seen_ms && (now_ms - e->last_seen_ms) > max_age_ms) {
			memset(e, 0, sizeof(*e));
			if (tbl->count > 0u) tbl->count--;
			tbl->aged_out++;
			evicted++;
		}
	}
	return evicted;
}

/* Export AP table entry into exact XNU struct hakios_sta_bss wire format (for hakios_sta_ops->heard). */
static inline bool
venice_fig_ap_export_sta_bss(const struct venice_fig_ap_entry *e, uint64_t now_ms,
    struct venice_sta_bss_wire *out)
{
	if (!e || !e->used || !out) return false;
	memset(out, 0, sizeof(*out));
	memcpy(out->bssid, e->bssid, 6u);
	uint8_t sl = e->ssid_len <= 32u ? e->ssid_len : 32u;
	memcpy(out->ssid, e->ssid_raw, sl);
	out->ssid_length = sl;
	out->frequency = (uint16_t)(e->freq_mhz & 0xffffu);
	int32_t r = e->rssi_dbm;
	if (r < -128) r = -128;
	if (r > 0) r = 0;
	out->rssi = (int16_t)r;
	out->beacon_interval = e->beacon_interval;
	out->capability = e->capability;
	uint64_t age = (now_ms >= e->last_seen_ms) ? (now_ms - e->last_seen_ms) : 0ULL;
	out->age_ms = age > 0xffffffffULL ? 0xffffffffu : (uint32_t)age;
	uint16_t el = e->elements_length <= VENICE_STA_ELEMENTS_MOST ? e->elements_length : VENICE_STA_ELEMENTS_MOST;
	out->elements_length = el;
	if (el > 0u) memcpy(out->elements, e->elements, el);
	return true;
}

/* Export up to max_out active AP entries sorted by descending RSSI (for apple80211 SCAN_RESULT). */
static inline uint32_t
venice_fig_ap_table_export_all(const struct venice_fig_ap_table *tbl, uint64_t now_ms,
    struct venice_sta_bss_wire *out, uint32_t max_out)
{
	if (!tbl || !out || max_out == 0u) return 0u;
	uint32_t idx_list[VENICE_FIG_AP_TABLE_CAP];
	uint32_t n = 0u;
	for (uint32_t i = 0u; i < VENICE_FIG_AP_TABLE_CAP; i++) {
		if (tbl->entries[i].used) idx_list[n++] = i;
	}
	/* Simple insertion sort by descending RSSI (small fixed cap <= 32). */
	for (uint32_t i = 1u; i < n; i++) {
		uint32_t key = idx_list[i];
		int32_t krssi = tbl->entries[key].rssi_dbm;
		uint32_t j = i;
		while (j > 0u && tbl->entries[idx_list[j - 1u]].rssi_dbm < krssi) {
			idx_list[j] = idx_list[j - 1u];
			j--;
		}
		idx_list[j] = key;
	}
	uint32_t emit = n <= max_out ? n : max_out;
	for (uint32_t i = 0u; i < emit; i++) {
		(void)venice_fig_ap_export_sta_bss(&tbl->entries[idx_list[i]], now_ms, &out[i]);
	}
	return emit;
}

/* Minimal DPRX RXDMA_DST 48 B descriptor decoder (mirrors hal_rxdma_buff_addr_info_set_be). */
struct venice_fig_dprx_dst_info {
	bool valid;
	uint32_t buf_iova_lo;
	uint8_t buf_iova_hi;
	uint8_t rbm;
	uint8_t mac_id;
	uint32_t cookie_slot; /* 1-based slot index from venice_fig_dp_fill_rxdma_buf */
	uint16_t msdu_len;
	bool has_error;
};

static inline bool
venice_fig_dprx_parse_dst_entry(const uint8_t entry[48], struct venice_fig_dprx_dst_info *out)
{
	if (!entry || !out) return false;
	memset(out, 0, sizeof(*out));
	uint32_t dw0 = venice_wmi_r32(entry + 0x00u);
	uint32_t dw1 = venice_wmi_r32(entry + 0x04u);
	uint32_t dw2 = venice_wmi_r32(entry + 0x08u);
	if (dw0 == 0u && dw1 == 0u) return false;
	uint32_t cookie = (dw1 >> 12) & 0xfffffu;
	out->buf_iova_lo = dw0;
	out->buf_iova_hi = (uint8_t)(dw1 & 0xffu);
	out->rbm = (uint8_t)((dw1 >> 8) & 0xfu);
	out->mac_id = (uint8_t)((cookie >> 16) & 1u);
	out->cookie_slot = cookie & 0xffffu;
	out->msdu_len = (uint16_t)(dw2 & 0x3fffu);
	out->has_error = ((dw2 >> 31) & 1u) != 0u;
	out->valid = (out->cookie_slot >= 1u);
	return out->valid;
}

#endif /* VENICE_FIG_SCAN_H */
