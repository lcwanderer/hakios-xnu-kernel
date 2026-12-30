/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Darwin 27 (24C69 / iPhoneOS 27.3) Apple80211 & IO80211APIUserClient ABI header.
 *
 * Shared by:
 *   - drivers/xnu-venice-p3-wifi-v128/src/board/apple80211_v2.c  -> out/apple80211.o
 *   - drivers/xnu-venice-p3-wifi-v128/src/iokit/BoardWLAN_v2.cpp -> out/BoardWLAN.cpo
 *   - Host unit tests (-O2 and ASan/UBSan)
 *
 * Preserves Darwin 16.5 minimum layouts while safely accepting Darwin 26/27 widened
 * SCAN_REQ (5528 B vs 5456 B), EVENT_LQM (0x250 B), 6 GHz channel flag (0x2000),
 * and WPA3-SAE / PMF capability hook plumbing.
 */
#ifndef _HAKIOS_APPLE80211_24C69_H_
#define _HAKIOS_APPLE80211_24C69_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#define HAKIOS_A80211_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define HAKIOS_A80211_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

/* Socket ioctl commands (IO80211.framework fallback path) */
#define APPLE80211_SIOCSA80211                  0x802869c8u /* _IOW('i', 200, struct apple80211req) */
#define APPLE80211_SIOCGA80211                  0xc02869c9u /* _IOWR('i', 201, struct apple80211req) */

/* ABI struct size contracts */
#define APPLE80211_SCAN_REQ_MIN_BYTES           5456u
#define APPLE80211_SCAN_REQ_24C69_BYTES         5528u
#define APPLE80211_SCAN_RESULT_BYTES            1164u
#define APPLE80211_ASSOC_BYTES                  592u
#define APPLE80211_ASSOC_24C69_BYTES            656u /* 0x290 */
#define APPLE80211_LINK_CHANGED_BYTES           32u
#define APPLE80211_CHANNELS_BYTES               4824u
#define APPLE80211_CHANNELS_INFO_BYTES          10016u
#define APPLE80211_LQM_BYTES                    0x250u
#define APPLE80211_STA_BSS_WIRE_BYTES           1080u

/* Channel flags */
#define APPLE80211_CHANNEL_20MHZ                0x2u
#define APPLE80211_CHANNEL_2GHZ                 0x8u
#define APPLE80211_CHANNEL_5GHZ                 0x10u
#define APPLE80211_CHANNEL_ACTIVE               0x80u
#define APPLE80211_CHANNEL_DFS                  0x100u
#define APPLE80211_CHANNEL_6GHZ                 0x2000u

/* Cipher suite identifiers inside apple80211_assoc.key_cipher */
#define APPLE80211_CIPHER_PMK                   6u
#define APPLE80211_CIPHER_PASSPHRASE            10u

/* Auth upper bits */
#define APPLE80211_AUTH_UPPER_WPA_PSK           0x0002u
#define APPLE80211_AUTH_UPPER_WPA2_PSK          0x0008u
#define APPLE80211_AUTH_UPPER_WPA2_PSK_ALT      0x0010u
#define APPLE80211_AUTH_UPPER_PASSPHRASE        (APPLE80211_AUTH_UPPER_WPA_PSK | APPLE80211_AUTH_UPPER_WPA2_PSK | APPLE80211_AUTH_UPPER_WPA2_PSK_ALT)
#define APPLE80211_AUTH_UPPER_PSK_SHA256        0x0400u
#define APPLE80211_AUTH_UPPER_SAE               0x1000u
#define APPLE80211_AUTH_UPPER_ENTERPRISE        (0x0001u | 0x0004u | 0x0080u | 0x0800u | 0x4000u | 0x8000u)

/* CARD_CAPABILITIES (12) bit positions */
#define APPLE80211_CAP_PMF                      52u
#define APPLE80211_CAP_SAE                      75u

/* Apple80211 events (APPLE80211_M_*) */
enum apple80211_event_code {
	APPLE80211_EVENT_POWER_CHANGED          = 1,
	APPLE80211_EVENT_SSID_CHANGED           = 2,
	APPLE80211_EVENT_BSSID_CHANGED          = 3,
	APPLE80211_EVENT_LINK_CHANGED           = 4,
	APPLE80211_EVENT_ASSOC_DONE             = 9,
	APPLE80211_EVENT_SCAN_DONE              = 10,
	APPLE80211_EVENT_LQM                    = 39,
};

/* IO80211APIUserClient externalMethod selectors */
enum hakios_a80211_iouc_selector {
	HAKIOS_A80211_IOUC_SEL_REQ_V2           = 0, /* apple80211IOUCReqV2 */
	HAKIOS_A80211_IOUC_SEL_USE_IOUC         = 1, /* useIOUCWhenPossible */
	HAKIOS_A80211_IOUC_SEL_USE_EVENT_PIPE   = 2, /* useIOUCEventPipe */
	HAKIOS_A80211_IOUC_SEL_DISPATCH_COUNT   = 3, /* shared dispatch table entry count */
	HAKIOS_A80211_IOUC_SEL_MAX              = 4,
};

#define HAKIOS_A80211_DEFAULT_IDENT             "hakios: fig/WCN8841"
#define HAKIOS_A80211_IOUC_REQ_VERSION          2u

struct apple80211req {
	char req_if_name[16];
	int32_t req_type;
	int32_t req_val;
	uint32_t req_len;
	uint64_t req_data __attribute__((aligned(8)));
};

struct apple80211_channel {
	uint32_t version;
	uint32_t channel;
	uint32_t flags;
};

struct apple80211_channels {
	uint32_t version;
	uint32_t count;
	struct apple80211_channel channels[401];
	uint32_t unused;
};

struct apple80211_channels_info {
	uint8_t unknown_0[12];
	uint16_t count;
	uint8_t unknown_1[800];
	uint8_t number[400];
	uint8_t indoor[400];
	uint8_t dfs[400];
	uint8_t passive[400];
	uint8_t wide_40[400];
	uint8_t wide_80[400];
	uint8_t unknown_2[1602];
	uint32_t flags[400];
	uint8_t unknown_3[3600];
} __attribute__((packed));

/* SCAN_REQ (10): minimum Darwin 16.5 layout (5456 B). */
struct apple80211_scan_request {
	uint32_t version;
	uint32_t bss_type;
	uint8_t bssid[6];
	uint8_t unused_0[2];
	uint32_t ssid_length;
	uint8_t ssid[32];
	uint32_t scan_type;                     /* 1: active, 2: passive */
	uint32_t phy_mode;
	uint16_t dwell_ms;
	uint16_t unused_1;
	uint32_t rest_ms;
	uint32_t channel_count;
	struct apple80211_channel channels[400];
	uint64_t flags;
	uint32_t unused_2;
	uint32_t name_count;
	uint8_t names[10][56];
	uint32_t short_ssid;
	uint32_t unused_3;
};

/* SCAN_REQ (10): widened Darwin 26/27 (24C69) layout (5528 B = 5456 + 72 B tail). */
struct apple80211_scan_request_24c69 {
	struct apple80211_scan_request base;
	uint8_t ext_24c69[APPLE80211_SCAN_REQ_24C69_BYTES - APPLE80211_SCAN_REQ_MIN_BYTES];
};

/* SCAN_RESULT (11) & CURRENT_NETWORK (103): 1164 B */
struct apple80211_scan_result {
	uint32_t version;
	struct apple80211_channel channel;
	uint16_t noise_known;
	int16_t noise;
	int16_t snr;
	int16_t rssi;
	uint16_t beacon_interval;
	uint16_t capability;
	uint8_t bssid[6];
	uint8_t rate_count;
	uint8_t unused_0;
	uint32_t rates[15];
	uint8_t ssid_length;
	uint8_t ssid[32];
	uint8_t unused_1[3];
	uint32_t age_ms;
	uint8_t flags;
	uint8_t unused_2;
	uint16_t elements_length;
	uint8_t elements[1024];
};

/* ASSOCIATE (20): 592 B (legacy Darwin 16.5 layout) */
struct apple80211_assoc {
	uint32_t version;
	uint16_t mode;
	uint16_t auth_lower;
	uint16_t auth_upper;
	uint16_t unused_0;
	uint32_t ssid_length;
	uint8_t ssid[32];
	uint8_t bssid[6];
	uint8_t unused_1[2];
	uint32_t key_version;
	uint32_t key_length;
	uint32_t key_cipher;
	uint16_t key_flags;
	uint16_t key_index;
	uint8_t key[64];
	uint8_t rest[APPLE80211_ASSOC_BYTES - 0x88u];
};

/* ASSOCIATE (20): Darwin 27 (24C69) layout (656 B = 0x290, u32 auth_lower/upper). */
struct apple80211_assoc_24c69 {
	uint32_t version;                                           /* 0x00 */
	uint16_t mode;                                              /* 0x04 */
	uint16_t unused_0;                                          /* 0x06 */
	uint32_t auth_lower;                                        /* 0x08 */
	uint32_t auth_upper;                                        /* 0x0c */
	uint32_t ssid_length;                                       /* 0x10 */
	uint8_t  ssid[32];                                          /* 0x14 */
	uint8_t  bssid[6];                                          /* 0x34 */
	uint8_t  unused_1[2];                                       /* 0x3a */
	uint32_t key_version;                                       /* 0x3c */
	uint32_t key_length;                                        /* 0x40 */
	uint32_t key_cipher;                                        /* 0x44 */
	uint16_t key_flags;                                         /* 0x48 */
	uint16_t key_index;                                         /* 0x4a */
	uint8_t  key[64];                                           /* 0x4c */
	uint8_t  mid[0x1d8u - 0x8cu];                               /* 0x8c..0x1d7 */
	uint32_t pmk_length;                                        /* 0x1d8 */
	uint8_t  pmk[32];                                           /* 0x1dc */
	uint8_t  rest[APPLE80211_ASSOC_24C69_BYTES - 0x1fcu];       /* 0x1fc..0x28f */
};

struct apple80211_link_changed {
	uint8_t down;
	uint8_t unused_0[3];
	int32_t rssi;
	uint16_t snr;
	uint16_t noise;
	uint8_t unused_1[4];
	uint8_t involuntary;
	uint8_t unused_2[3];
	uint32_t reason;
	uint32_t subreason;
	uint8_t unused_3[4];
};

/* EVENT_LQM (39): 0x250 B (Darwin 27.x __dispatchlqmChangedEvent) */
struct apple80211_lqm {
	uint8_t rssi_valid;
	uint8_t unused_0[3];
	int32_t rssi;                           /* 0x04 */
	uint8_t per_core_valid;                 /* 0x08 */
	int8_t per_core_rssi[2];                /* 0x09, 0x0a */
	uint8_t snr_valid;                      /* 0x0b */
	int16_t snr;                            /* 0x0c */
	uint8_t noise_valid;                    /* 0x0e */
	uint8_t unused_1;
	int16_t noise;                          /* 0x10 */
	uint8_t rest[APPLE80211_LQM_BYTES - 0x12u];
};

/* Shared UserClient header carried by HAKIOS_A80211_IOUC_SEL_REQ_V2 */
struct hakios_a80211_iouc_hdr {
	uint32_t version;                       /* HAKIOS_A80211_IOUC_REQ_VERSION (2) */
	uint32_t is_set;                        /* 0 = get, 1 = set */
	int32_t req_type;                       /* APPLE80211_IOC_* */
	int32_t req_val;                        /* in/out scalar value */
	uint32_t req_len;                       /* in/out payload bytes following header */
	uint32_t result_errno;                  /* out POSIX errno (0 = success) */
};

struct hakios_a80211_dispatch_entry {
	int32_t req_type;
	const char *name;
	uint8_t can_get;
	uint8_t can_set;
	uint16_t reserved;
};

struct hakios_a80211_sec_hooks {
	bool sae_ready;
	bool pmf_ready;
	bool (*sae_supported)(void);
	bool (*pmf_supported)(void);
};

/* Compile-time ABI checks (Darwin 27 / 24C69 + 16.5 compatibility) */
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211req) == 40u && offsetof(struct apple80211req, req_data) == 32u,
    "apple80211req must be 40 B (0x28) matching SIOCGA80211/SIOCSA80211");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_scan_request) >= APPLE80211_SCAN_REQ_MIN_BYTES &&
    sizeof(struct apple80211_scan_request) == APPLE80211_SCAN_REQ_MIN_BYTES &&
    offsetof(struct apple80211_scan_request, channels) == 0x48u &&
    offsetof(struct apple80211_scan_request, flags) == 0x1308u &&
    offsetof(struct apple80211_scan_request, names) == 0x1318u,
    "SCAN_REQ minimum layout mismatch");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_scan_request_24c69) == APPLE80211_SCAN_REQ_24C69_BYTES,
    "SCAN_REQ 24C69 widened size must be 5528 B");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_scan_result) == APPLE80211_SCAN_RESULT_BYTES &&
    offsetof(struct apple80211_scan_result, ssid_length) == 0x60u &&
    offsetof(struct apple80211_scan_result, age_ms) == 0x84u &&
    offsetof(struct apple80211_scan_result, elements) == 0x8cu,
    "SCAN_RESULT layout must be 1164 B");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_assoc) == APPLE80211_ASSOC_BYTES &&
    offsetof(struct apple80211_assoc, key) == 0x48u,
    "ASSOC layout must be 592 B with key@0x48");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_assoc_24c69) == APPLE80211_ASSOC_24C69_BYTES &&
    offsetof(struct apple80211_assoc_24c69, auth_lower) == 0x08u &&
    offsetof(struct apple80211_assoc_24c69, auth_upper) == 0x0cu &&
    offsetof(struct apple80211_assoc_24c69, ssid_length) == 0x10u &&
    offsetof(struct apple80211_assoc_24c69, ssid) == 0x14u &&
    offsetof(struct apple80211_assoc_24c69, bssid) == 0x34u &&
    offsetof(struct apple80211_assoc_24c69, key_version) == 0x3cu &&
    offsetof(struct apple80211_assoc_24c69, key_length) == 0x40u &&
    offsetof(struct apple80211_assoc_24c69, key_cipher) == 0x44u &&
    offsetof(struct apple80211_assoc_24c69, key) == 0x4cu &&
    offsetof(struct apple80211_assoc_24c69, pmk_length) == 0x1d8u &&
    offsetof(struct apple80211_assoc_24c69, pmk) == 0x1dcu,
    "ASSOC 24C69 layout must be 656 B with u32 auth_lower@0x08/auth_upper@0x0c and key@0x4c");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_link_changed) == APPLE80211_LINK_CHANGED_BYTES &&
    offsetof(struct apple80211_link_changed, reason) == 0x14u,
    "LINK_CHANGED layout must be 32 B");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_channels) == APPLE80211_CHANNELS_BYTES,
    "CHANNELS layout must be 4824 B");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_channels_info) == APPLE80211_CHANNELS_INFO_BYTES &&
    offsetof(struct apple80211_channels_info, number) == 0x32eu &&
    offsetof(struct apple80211_channels_info, flags) == 0x12d0u,
    "CHANNELS_INFO layout must be 10016 B");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct apple80211_lqm) == APPLE80211_LQM_BYTES &&
    offsetof(struct apple80211_lqm, snr) == 0x0cu &&
    offsetof(struct apple80211_lqm, noise) == 0x10u,
    "EVENT_LQM layout must be 0x250 B");
HAKIOS_A80211_STATIC_ASSERT(sizeof(struct hakios_a80211_iouc_hdr) == 24u,
    "IOUC request header size mismatch");

/* Shared channel conversion helpers (2.4 GHz, 5 GHz, and 6 GHz via 0x2000) */
static inline unsigned
hakios_apple80211_channel_number(unsigned frequency, bool *is_6ghz_out)
{
	if (is_6ghz_out) {
		*is_6ghz_out = false;
	}
	if (frequency == 2484u) {
		return 14u;
	}
	if (frequency >= 2412u && frequency < 4000u) {
		return (frequency - 2407u) / 5u;
	}
	if (frequency >= 5925u && frequency <= 7125u) {
		if (is_6ghz_out) {
			*is_6ghz_out = true;
		}
		if (frequency == 5935u) {
			return 2u;
		}
		if (frequency >= 5955u && ((frequency - 5950u) % 5u) == 0u) {
			return (frequency - 5950u) / 5u;
		}
		return 0u;
	}
	if (frequency >= 4900u && frequency < 5925u) {
		return (frequency - 5000u) / 5u;
	}
	return 0u;
}

static inline unsigned
hakios_apple80211_channel_frequency(const struct apple80211_channel *channel)
{
	if (!channel || channel->channel == 0u) {
		return 0u;
	}
	if ((channel->flags & APPLE80211_CHANNEL_6GHZ) != 0u) {
		if (channel->channel == 2u) {
			return 5935u;
		}
		if (channel->channel >= 1u && channel->channel <= 233u) {
			return 5950u + 5u * channel->channel;
		}
		return 0u;
	}
	if (channel->channel > 196u) {
		return 0u;
	}
	bool low = (channel->flags & APPLE80211_CHANNEL_2GHZ) != 0u ? true :
	    (channel->flags & APPLE80211_CHANNEL_5GHZ) != 0u ? false :
	    (channel->channel <= 14u);
	return low ? (channel->channel == 14u ? 2484u : 2407u + 5u * channel->channel) :
	    5000u + 5u * channel->channel;
}

static inline void
hakios_apple80211_channel_fill(struct apple80211_channel *channel, unsigned frequency,
    bool passive, bool radar)
{
	bool is_6ghz = false;
	channel->version = 1u;
	channel->channel = hakios_apple80211_channel_number(frequency, &is_6ghz);
	uint32_t band = is_6ghz ? APPLE80211_CHANNEL_6GHZ :
	    (frequency < 4000u ? APPLE80211_CHANNEL_2GHZ : APPLE80211_CHANNEL_5GHZ);
	channel->flags = APPLE80211_CHANNEL_20MHZ | band |
	    (passive ? 0u : APPLE80211_CHANNEL_ACTIVE) |
	    (radar ? APPLE80211_CHANNEL_DFS : 0u);
}

/* Shared dispatch API used by both SIOCGA80211/SIOCSA80211 and IO80211APIUserClient */
int hakios_apple80211_iouc_req(uint32_t is_set, int32_t req_type,
    int32_t *req_val, uint32_t *req_len, void *kbuf, uint32_t kbuf_cap, bool privileged);
const struct hakios_a80211_dispatch_entry *hakios_apple80211_dispatch_table(unsigned *count_out);
void hakios_apple80211_set_identity(const char *driver_ver, const char *hw_ver);
void hakios_apple80211_set_sec_hooks(const struct hakios_a80211_sec_hooks *hooks);
void hakios_apple80211_set_ifname(const char *ifname);
void hakios_apple80211_get_ifname(char out_ifname[16]);

#ifdef __cplusplus
}
#endif

#endif /* _HAKIOS_APPLE80211_24C69_H_ */
