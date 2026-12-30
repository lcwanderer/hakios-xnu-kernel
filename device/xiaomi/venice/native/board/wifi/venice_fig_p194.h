/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v194 desktop preset, 3-ring BUF0/1/2 DPRX cookie decoder,
 * STA management/EAPOL hardening helpers, and honest apple80211/sta.h delivery
 * predicates.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero libc/memcpy/memset, zero float, zero logging side effects. Zero
 * PMIC/VRM voltage rail mutations. Zero fake AP spoofing.
 *
 * Root causes fixed in wifi-v194 vs wifi-v193:
 *   1. Compact desktop bootarg preset:
 *        - wifi=6 with venice_desktop=1 (+6 B cmdline over v452 r1375 -> 298 B)
 *          or explicit wifi=6 wifi_desktop=1 (active, p186=60) /
 *          wifi=6 wifi_desktop=2 (passive 6-AP fallback, p186=28), with
 *          wifi_desktop=0 explicit opt-out.
 *        - Defaults proven v192/v193 flags (fig_audits=1 so audit_er1=true,
 *          fixing r1369 arguments rejection; vrm_cfg=25, wmi_cfg=1324089343,
 *          wmi_cfg2=2052178639, p146=8336627, p188=111, p192=15, p193=23
 *          no-hex-spam, sta_bridge=1, cbc=1, wlfw_stop=9, defer=1,
 *          defer_ms=3500, trace_ms=50, rc_watch=1, keep_wlen=1,
 *          split_resume=1, qmp_trace=1, cx_service=1, fig_qdss=1, fig_htc=1).
 *        - Every explicit wifi_* bootarg overrides its preset default verbatim.
 *   2. 3-ring BUF0/BUF1/BUF2 cookie aliasing bug in DPRX RX path:
 *        - v193 p193_buf_fix tags BUF0=0x00001..0x00020, BUF1=0x10001..0x10020,
 *          and BUF2=0x20001..0x20020 in cookie bits [17:16].
 *        - Legacy venice_fig_dp_rx_deliver_entry / venice_fig_dprx_parse_dst_entry
 *          masked (cookie >> 16) & 1u, silently aliasing BUF2 (pool +0x24000,
 *          ring +0x01800, HP +0x00180) onto BUF0 (+0x04000/+0x01000/+0x00000)
 *          and accepting invalid ring_idx=3 (0x30001).
 *        - venice_p194_dprx_parse_dst_entry / venice_p194_dp_rx_deliver_entry
 *          decode exact 2-bit ring_idx (0..2), validate buf_rings, rbm, error
 *          bit, slot (1..32), eth len (14..1514), ethertype, and HP alignment,
 *          and recycle to the exact owning ring descriptor and shadow HP.
 *   3. STA RX management / EAPOL / honest bridge readiness guards:
 *        - Strict DA + BSSID (+ 26 B DEAUTH min) frame filter before
 *          venice_sb_rx_mgmt.
 *        - EAPOL v1/v2 validation + post-M3 M1 downgrade rejection.
 *        - Honest join_ops_ready and scan_cb_action predicates so wifid never
 *          sees fake association or fake live scan when radio WMI ops are absent.
 */
#ifndef VENICE_FIG_P194_H
#define VENICE_FIG_P194_H

#include <stdbool.h>
#include <stdint.h>

/* Desktop preset modes (opt-in via wifi=6 + venice_desktop=1 or wifi_desktop=1|2). */
#define VENICE_P194_DESK_OFF            0u
#define VENICE_P194_DESK_ACTIVE         1u /* wifi_p186=60 (active probe) */
#define VENICE_P194_DESK_PASSIVE        2u /* wifi_p186=28 (passive 6-AP dwell) */

/* Proven v451 / r1373 & r1374 live defaults (zero PMIC rail mutations). */
#define VENICE_P194_DEF_WLFW_STOP       9u
#define VENICE_P194_DEF_DEFER           1u
#define VENICE_P194_DEF_DEFER_MS        3500u
#define VENICE_P194_DEF_TRACE_MS        50u
#define VENICE_P194_DEF_RC_WATCH        1u
#define VENICE_P194_DEF_KEEP_WLEN       1u
#define VENICE_P194_DEF_FIG_AUDITS      1u /* satisfies audit_er1=true (fixes r1369) */
#define VENICE_P194_DEF_SPLIT_RESUME    1u
#define VENICE_P194_DEF_QMP_TRACE       1u
#define VENICE_P194_DEF_CX_SERVICE      1u
#define VENICE_P194_DEF_FIG_QDSS        1u
#define VENICE_P194_DEF_FIG_HTC         1u
#define VENICE_P194_DEF_CBC             1u
#define VENICE_P194_DEF_VRM_CFG         25u
#define VENICE_P194_DEF_WMI_CFG         1324089343u /* 0x4eebffff */
#define VENICE_P194_DEF_WMI_CFG2        2052178639u /* 0x7a51c2cf */
#define VENICE_P194_DEF_P146            8336627u    /* 0x007f34f3 */
#define VENICE_P194_DEF_P186_ACTIVE     60u         /* 0x3c (r1374) */
#define VENICE_P194_DEF_P186_PASSIVE    28u         /* 0x1c (r1373) */
#define VENICE_P194_DEF_P188            111u        /* 0x6f */
#define VENICE_P194_DEF_P192            15u         /* 0x0f: OBS|PINS|DP_FIX|SAFE; bit5 BT0=0 */
#define VENICE_P194_DEF_P193            23u         /* 0x17: OBS|DW11|STOCK_SEL|BUF_FIX (no hex spam) */
#define VENICE_P194_DEF_STA_BRIDGE      1u

/* 256 KiB DP DMA layout (matches venice_fig_dp.h / venice_fig_p192.h / venice_fig_p193.h). */
#define VENICE_P194_DP_DMA_BYTES        0x00040000u
#define VENICE_P194_DP_RXDMA_BUF_NENT   64u
#define VENICE_P194_DP_RXDMA_BUF_ESZ    8u
#define VENICE_P194_DP_RXDMA_BUF_DW     (VENICE_P194_DP_RXDMA_BUF_NENT * (VENICE_P194_DP_RXDMA_BUF_ESZ / 4u))
#define VENICE_P194_DP_RXBUF_COUNT      32u
#define VENICE_P194_DP_RXBUF_SIZE       2048u
#define VENICE_P194_DP_RBM_SW1          6u
#define VENICE_P194_DP_MAX_BUF_RINGS    3u
#define VENICE_P194_DP_OFF_HP_BUF0      0x00000u
#define VENICE_P194_DP_OFF_HP_BUF1      0x00100u
#define VENICE_P194_DP_OFF_HP_BUF2      0x00180u
#define VENICE_P194_DP_OFF_RXDMA_BUF0   0x01000u
#define VENICE_P194_DP_OFF_RXDMA_BUF1   0x01400u
#define VENICE_P194_DP_OFF_RXDMA_BUF2   0x01800u
#define VENICE_P194_DP_OFF_RXBUFS0      0x04000u
#define VENICE_P194_DP_OFF_RXBUFS1      0x14000u
#define VENICE_P194_DP_OFF_RXBUFS2      0x24000u

#define VENICE_P194_ETH_MIN             14u
#define VENICE_P194_ETH_MAX             1514u
#define VENICE_P194_ETH_IPV4            0x0800u
#define VENICE_P194_ETH_ARP             0x0806u
#define VENICE_P194_ETH_IPV6            0x86ddu
#define VENICE_P194_ETH_EAPOL           0x888eu

/* Bounded <= 148 B log format strings (zero SSIDs logged). */
#define VENICE_P194_LOG_MAX_BYTES       148u
#define VENICE_P194_DESK_FMT \
	"VENICE-WIFI6-P194-DESK: mode=%u p186=%u p192=%u p193=%u sb=%u aud=%u\n"
#define VENICE_P194_BRIDGE_PUSH_FMT \
	"VENICE-WIFI6-BRIDGE: scan_push ap=%u rc=%d net=%u\n"
#define VENICE_P194_DPRX_FMT \
	"VENICE-WIFI6-P194-DPRX: ok=%u err=%u r0=%u r1=%u r2=%u\n"

/* Honest scan callback actions for venice_fig_sta_scan_cb. */
enum venice_p194_scan_action {
	VENICE_P194_SCAN_OFF_ENXIO = 0,
	VENICE_P194_SCAN_LIVE      = 1,
	VENICE_P194_SCAN_CACHED_OK = 2,
};

struct venice_p194_desk_cfg {
	bool     enabled;
	uint32_t mode;
	uint32_t wlfw_stop;
	uint32_t defer;
	uint32_t defer_ms;
	uint32_t trace_ms;
	uint32_t rc_watch;
	uint32_t keep_wlen;
	uint32_t fig_audits;
	uint32_t split_resume;
	uint32_t qmp_trace;
	uint32_t cx_service;
	uint32_t fig_qdss;
	uint32_t fig_htc;
	uint32_t cbc;
	uint32_t vrm_cfg;
	uint32_t wmi_cfg;
	uint32_t wmi_cfg2;
	uint32_t p146;
	uint32_t p186;
	uint32_t p188;
	uint32_t p192;
	uint32_t p193;
	uint32_t sta_bridge;
};

struct venice_p194_dprx_dst_info {
	bool     valid;
	uint32_t buf_iova_lo;
	uint8_t  buf_iova_hi;
	uint8_t  rbm;
	uint8_t  ring_idx;    /* exact 2-bit tag 0..2 from cookie[17:16] */
	uint8_t  mac_id;      /* logical MAC: ring 0->0, ring 1->(3-ring?0:1), ring 2->1 */
	uint32_t cookie;      /* full 20-bit cookie */
	uint32_t cookie_slot; /* 1-based slot (1..32) */
	uint16_t msdu_len;
	bool     has_error;
};

typedef void (*venice_p194_rx_sink_fn)(void *ctx, uint8_t mac_id, uint8_t ring_idx,
    const uint8_t *eth, uint32_t len);

static inline uint32_t
venice_p194_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p194_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
venice_p194_zero(void *dst, uint32_t n)
{
	uint8_t *p = (uint8_t *)dst;
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline bool
venice_p194_mac_eq(const uint8_t a[6], const uint8_t b[6])
{
	uint8_t diff = 0u;
	for (uint32_t i = 0u; i < 6u; i++) diff |= (uint8_t)(a[i] ^ b[i]);
	return diff == 0u;
}

static inline bool
venice_p194_mac_is_bcast(const uint8_t a[6])
{
	return (a[0] & a[1] & a[2] & a[3] & a[4] & a[5]) == 0xffu;
}

/* Resolve compact desktop mode.
 * Returns 0 for non-wifi=6, explicit wifi_desktop=0, invalid wifi_desktop, or
 * non-desktop radio test invocations (preserving 100% wifi-v193 parity). */
static inline uint32_t
venice_p194_desktop_mode(bool has_wifi_desk, uint32_t wifi_desk_val,
    bool has_venice_desk, uint32_t venice_desk_val, uint32_t wifi_val)
{
	if (wifi_val != 6u) {
		return VENICE_P194_DESK_OFF;
	}
	if (has_wifi_desk) {
		if (wifi_desk_val == VENICE_P194_DESK_ACTIVE ||
		    wifi_desk_val == VENICE_P194_DESK_PASSIVE) {
			return wifi_desk_val;
		}
		return VENICE_P194_DESK_OFF;
	}
	if (has_venice_desk && venice_desk_val == 1u) {
		return VENICE_P194_DESK_ACTIVE;
	}
	return VENICE_P194_DESK_OFF;
}

static inline void
venice_p194_fill_desk_cfg(uint32_t mode, struct venice_p194_desk_cfg *out)
{
	if (!out) return;
	venice_p194_zero(out, (uint32_t)sizeof(*out));
	if (mode != VENICE_P194_DESK_ACTIVE && mode != VENICE_P194_DESK_PASSIVE) {
		return;
	}
	out->enabled      = true;
	out->mode         = mode;
	out->wlfw_stop    = VENICE_P194_DEF_WLFW_STOP;
	out->defer        = VENICE_P194_DEF_DEFER;
	out->defer_ms     = VENICE_P194_DEF_DEFER_MS;
	out->trace_ms     = VENICE_P194_DEF_TRACE_MS;
	out->rc_watch     = VENICE_P194_DEF_RC_WATCH;
	out->keep_wlen    = VENICE_P194_DEF_KEEP_WLEN;
	out->fig_audits   = VENICE_P194_DEF_FIG_AUDITS;
	out->split_resume = VENICE_P194_DEF_SPLIT_RESUME;
	out->qmp_trace    = VENICE_P194_DEF_QMP_TRACE;
	out->cx_service   = VENICE_P194_DEF_CX_SERVICE;
	out->fig_qdss     = VENICE_P194_DEF_FIG_QDSS;
	out->fig_htc      = VENICE_P194_DEF_FIG_HTC;
	out->cbc          = VENICE_P194_DEF_CBC;
	out->vrm_cfg      = VENICE_P194_DEF_VRM_CFG;
	out->wmi_cfg      = VENICE_P194_DEF_WMI_CFG;
	out->wmi_cfg2     = VENICE_P194_DEF_WMI_CFG2;
	out->p146         = VENICE_P194_DEF_P146;
	out->p186         = (mode == VENICE_P194_DESK_PASSIVE)
	    ? VENICE_P194_DEF_P186_PASSIVE : VENICE_P194_DEF_P186_ACTIVE;
	out->p188         = VENICE_P194_DEF_P188;
	out->p192         = VENICE_P194_DEF_P192;
	out->p193         = VENICE_P194_DEF_P193;
	out->sta_bridge   = VENICE_P194_DEF_STA_BRIDGE;
}

static inline bool
venice_p194_ring_offsets(uint8_t ring_idx, uint32_t *ring_off,
    uint32_t *hp_off, uint32_t *bufs_off)
{
	if (ring_idx == 0u) {
		if (ring_off) *ring_off = VENICE_P194_DP_OFF_RXDMA_BUF0;
		if (hp_off)   *hp_off   = VENICE_P194_DP_OFF_HP_BUF0;
		if (bufs_off) *bufs_off = VENICE_P194_DP_OFF_RXBUFS0;
		return true;
	}
	if (ring_idx == 1u) {
		if (ring_off) *ring_off = VENICE_P194_DP_OFF_RXDMA_BUF1;
		if (hp_off)   *hp_off   = VENICE_P194_DP_OFF_HP_BUF1;
		if (bufs_off) *bufs_off = VENICE_P194_DP_OFF_RXBUFS1;
		return true;
	}
	if (ring_idx == 2u) {
		if (ring_off) *ring_off = VENICE_P194_DP_OFF_RXDMA_BUF2;
		if (hp_off)   *hp_off   = VENICE_P194_DP_OFF_HP_BUF2;
		if (bufs_off) *bufs_off = VENICE_P194_DP_OFF_RXBUFS2;
		return true;
	}
	return false;
}

static inline bool
venice_p194_eth_type_ok(const uint8_t *eth, uint32_t len, bool allow_eapol)
{
	if (!eth || len < VENICE_P194_ETH_MIN || len > VENICE_P194_ETH_MAX) return false;
	uint16_t et = (uint16_t)(((uint16_t)eth[12] << 8) | (uint16_t)eth[13]);
	if (et == VENICE_P194_ETH_IPV4 || et == VENICE_P194_ETH_ARP || et == VENICE_P194_ETH_IPV6) {
		return true;
	}
	return allow_eapol && et == VENICE_P194_ETH_EAPOL;
}

/* Cookie-safe 3-ring RXDMA_DST 48 B descriptor parser (fixes v193 1-bit alias bug). */
static inline bool
venice_p194_dprx_parse_dst_entry(const uint8_t entry[48], uint8_t buf_rings,
    uint8_t expected_rbm, struct venice_p194_dprx_dst_info *out)
{
	if (!entry || !out) return false;
	venice_p194_zero(out, (uint32_t)sizeof(*out));
	if (buf_rings == 0u || buf_rings > VENICE_P194_DP_MAX_BUF_RINGS) return false;
	uint32_t dw0 = venice_p194_r32_le(entry + 0x00u);
	uint32_t dw1 = venice_p194_r32_le(entry + 0x04u);
	uint32_t dw2 = venice_p194_r32_le(entry + 0x08u);
	if (dw0 == 0u && dw1 == 0u) return false;
	uint32_t cookie = (dw1 >> 12) & 0xfffffu;
	uint8_t rbm = (uint8_t)((dw1 >> 8) & 0xfu);
	uint8_t ring_idx = (uint8_t)((cookie >> 16) & 0x3u);
	uint32_t slot1 = cookie & 0xffffu;
	out->buf_iova_lo = dw0;
	out->buf_iova_hi = (uint8_t)(dw1 & 0xffu);
	out->rbm = rbm;
	out->ring_idx = ring_idx;
	out->mac_id = (buf_rings >= 3u) ? (ring_idx == 2u ? 1u : 0u) : ring_idx;
	out->cookie = cookie;
	out->cookie_slot = slot1;
	out->msdu_len = (uint16_t)(dw2 & 0x3fffu);
	out->has_error = ((dw2 >> 31) & 1u) != 0u;
	/* Reject upper reserved cookie bits [19:18], invalid ring_idx, bad rbm, and out-of-range slot. */
	if ((cookie >> 18) != 0u || ring_idx >= buf_rings ||
	    rbm != (expected_rbm & 0xfu) ||
	    slot1 == 0u || slot1 > VENICE_P194_DP_RXBUF_COUNT) {
		return false;
	}
	out->valid = true;
	return true;
}

/* Cookie-safe 3-ring RXDMA_DST delivery and recycle (BUF0/1/2 never alias). */
static inline int
venice_p194_dp_rx_deliver_entry(uint8_t *dma_va, uint32_t dma_sz, uint64_t iova_base,
    uint8_t buf_rings, uint8_t expected_rbm, const uint8_t dst_entry[48],
    bool allow_eapol, venice_p194_rx_sink_fn sink, void *sink_ctx,
    uint8_t *out_ring_idx)
{
	if (out_ring_idx) *out_ring_idx = 0xffu;
	if (!dma_va || dma_sz < VENICE_P194_DP_DMA_BYTES || !dst_entry) return -22;
	uint32_t dw0 = venice_p194_r32_le(dst_entry + 0x00u);
	uint32_t dw1 = venice_p194_r32_le(dst_entry + 0x04u);
	if (dw0 == 0u && dw1 == 0u) return -11;
	struct venice_p194_dprx_dst_info info;
	if (!venice_p194_dprx_parse_dst_entry(dst_entry, buf_rings, expected_rbm, &info)) {
		return -22;
	}
	if (info.has_error) return -5; /* EIO */
	if (info.msdu_len < VENICE_P194_ETH_MIN || info.msdu_len > VENICE_P194_ETH_MAX) {
		return -22;
	}
	uint32_t ring_off = 0u, hp_off = 0u, bufs_off = 0u;
	if (!venice_p194_ring_offsets(info.ring_idx, &ring_off, &hp_off, &bufs_off)) {
		return -22;
	}
	uint32_t slot0 = info.cookie_slot - 1u;
	uint32_t buf_pos = bufs_off + slot0 * VENICE_P194_DP_RXBUF_SIZE;
	if (buf_pos + VENICE_P194_DP_RXBUF_SIZE > dma_sz) return -22;
	const uint8_t *buf = dma_va + buf_pos;
	if (!venice_p194_eth_type_ok(buf, info.msdu_len, allow_eapol)) return -22;

	/* Verify shadow HP before committing recycle to avoid corrupting owning ring. */
	uint32_t hp_dw = venice_p194_r32_le(dma_va + hp_off);
	const uint32_t esz_dw = VENICE_P194_DP_RXDMA_BUF_ESZ / 4u;
	if (hp_dw >= VENICE_P194_DP_RXDMA_BUF_DW || (hp_dw % esz_dw) != 0u) {
		return -22;
	}
	if (out_ring_idx) *out_ring_idx = info.ring_idx;
	if (sink) sink(sink_ctx, info.mac_id, info.ring_idx, buf, info.msdu_len);

	uint32_t idx = hp_dw / esz_dw;
	uint64_t biova = iova_base + (uint64_t)buf_pos;
	uint8_t *ent = dma_va + ring_off + idx * VENICE_P194_DP_RXDMA_BUF_ESZ;
	venice_p194_w32_le(ent, (uint32_t)(biova & 0xffffffffULL));
	venice_p194_w32_le(ent + 4u, (uint32_t)((biova >> 32) & 0xffu) |
	    (((uint32_t)expected_rbm & 0xfu) << 8) | (info.cookie << 12));
	venice_p194_w32_le(dma_va + hp_off, (hp_dw + esz_dw) % VENICE_P194_DP_RXDMA_BUF_DW);
	return 0;
}

/* Strict DA + BSSID (+ 26 B DEAUTH minimum) filter guarding venice_sb_rx_mgmt. */
static inline bool
venice_p194_mgmt_frame_matches_sta(const uint8_t *frame, uint16_t len,
    const uint8_t self_mac[6], const uint8_t bssid[6], bool allow_bcast_da)
{
	if (!frame || !self_mac || !bssid || len < 26u) return false;
	uint8_t fc0 = frame[0];
	if (fc0 == 0xc0u) {
		/* DEAUTH: DA must match self or broadcast, BSSID must match. */
		bool da_ok = venice_p194_mac_eq(frame + 4u, self_mac) ||
		    (allow_bcast_da && venice_p194_mac_is_bcast(frame + 4u));
		return da_ok && venice_p194_mac_eq(frame + 16u, bssid);
	}
	if (fc0 == 0xb0u || fc0 == 0x10u) {
		/* AUTH / ASSOC_RESP: >= 30 B, unicast DA == self_mac, BSSID == target. */
		if (len < 30u) return false;
		return venice_p194_mac_eq(frame + 4u, self_mac) &&
		    venice_p194_mac_eq(frame + 16u, bssid);
	}
	return false;
}

/* Pre-validate EAPOL version (802.1X-2001/2004) and reject M1 downgrade after M3. */
static inline bool
venice_p194_eapol_precheck(const uint8_t *eth, uint32_t len, bool m3_done)
{
	if (!eth || len < 18u + 95u || len > 398u) return false;
	if (eth[12] != 0x88u || eth[13] != 0x8eu) return false;
	if (eth[14] != 1u && eth[14] != 2u) return false;
	if (eth[15] != 3u) return false;
	uint16_t body_len = (uint16_t)(((uint16_t)eth[16] << 8) | (uint16_t)eth[17]);
	if (body_len < 95u || (uint32_t)(18u + body_len) > len) return false;
	uint16_t kinfo = (uint16_t)(((uint16_t)eth[19] << 8) | (uint16_t)eth[20]);
	bool ack = (kinfo & 0x0080u) != 0u;
	bool mic = (kinfo & 0x0100u) != 0u;
	if (m3_done && ack && !mic) {
		return false; /* reject unauthenticated M1 reset after port open */
	}
	return true;
}

/* Honest STA join readiness: never report success without live vdev_start + tx_mgmt. */
static inline bool
venice_p194_join_ops_ready(bool radio_ready, bool has_vdev_start, bool has_tx_mgmt)
{
	return radio_ready && has_vdev_start && has_tx_mgmt;
}

/* Honest scan callback action: allow live scan when trigger_scan exists, allow
 * one-shot boot-scan cache harvest while radio_ready is still true, else ENXIO. */
static inline enum venice_p194_scan_action
venice_p194_scan_cb_action(bool radio_ready, bool has_trigger_scan, bool boot_scan_ready)
{
	if (!radio_ready) return VENICE_P194_SCAN_OFF_ENXIO;
	if (has_trigger_scan) return VENICE_P194_SCAN_LIVE;
	if (boot_scan_ready) return VENICE_P194_SCAN_CACHED_OK;
	return VENICE_P194_SCAN_OFF_ENXIO;
}

#endif /* VENICE_FIG_P194_H */
