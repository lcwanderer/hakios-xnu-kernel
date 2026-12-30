/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v202 real-router join & REO2SW1 data-RX wire helpers:
 *   1. qca_cld3_fig_v2.ko-verified REO_DST (REO2SW1) + REO_EXCEPTION SRNG
 *      offsets, remap (IX_2/IX_3 = 0x11111111), aging, FRAG_CFG, and
 *      SW_COOKIE_CFG (RBM=6 WBM_SW1_BM) constants inside the 128 KiB
 *      VENICE_P197_TX_IOVA pool (zero overlap with TCL/WBM/TX_BUFS).
 *   2. WMI_VDEV_START_RESP_EVENTID (0x5001), WMI_VDEV_STOPPED_EVENTID (0x5002),
 *      and WMI_MGMT_TX_COMPLETION_EVENTID (0x7006) parsers.
 *   3. 5 GHz 802.11a OFDM & 2.4 GHz 802.11g Assoc Request builders (with
 *      Privacy bit & AP Beacon group cipher match) + peer_assoc legacy rates.
 *   4. 22 non-DFS scan channel WMI packers (byte-exact parity with v4/v3).
 *   5. WPA2/WPA3 mixed-mode transition M3 RSN IE validator (no downgrade).
 *   6. Deauth (0xc0) / Disassoc (0xa0) / Auth (0xb0) / AssocResp (0x10) filter.
 *
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging, zero
 * key/SSID/PSK output.
 */
#ifndef VENICE_FIG_P202_H
#define VENICE_FIG_P202_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Log formats (zero key/SSID/PSK bytes) ---- */
#define VENICE_P202_REORX_FMT \
	"VENICE-WIFI6-REORX: st=%s r=%u m=0x%x/0x%x ix=0x%x/0x%x gen=0x%x rb=0x%x\n"
#define VENICE_P202_JOIN_OK_FMT \
	"VENICE-WIFI6-JOIN: st=ok freq=%u sec=%d ms=%u\n"
#define VENICE_P202_JOIN_FAIL_FMT \
	"VENICE-WIFI6-JOIN: st=fail err=%d ms=%u\n"
#define VENICE_P202_JOIN_TMO_FMT \
	"VENICE-WIFI6-JOIN: st=tmo st=%d ms=%u\n"

/* ---- 1. REO2SW1 & REO_EXCEPTION DMA layout (within 0x93040000 + 128 KiB) ---- */
#define VENICE_P202_OFF_HP_REO_DST        0x00080u
#define VENICE_P202_OFF_HP_REO_EXC        0x000c0u
#define VENICE_P202_OFF_REO_DST_RING      0x02800u /* 64 * 32 B = 2048 B */
#define VENICE_P202_OFF_REO_EXC_RING      0x03000u /* 64 * 32 B = 2048 B */

#define VENICE_P202_REO_RING_NENT         64u
#define VENICE_P202_REO_ESZ_BYTES         32u
#define VENICE_P202_REO_ESZ_DW            8u
#define VENICE_P202_REO_RING_WORDS        (VENICE_P202_REO_RING_NENT * VENICE_P202_REO_ESZ_DW) /* 512 */
#define VENICE_P202_REO_RING_BYTES        (VENICE_P202_REO_RING_NENT * VENICE_P202_REO_ESZ_BYTES) /* 2048 */

/* Verified qca_cld3_fig_v2.ko REO register offsets (hw_srng_table_fig .data+0xcdc8). */
#define VENICE_P202_REO_DST0_REG0         0x00a387d0u
#define VENICE_P202_REO_DST0_REG1         0x00a3b070u /* TP doorbell @ +0x04 = 0x00a3b074 */
#define VENICE_P202_REO_DST0_RING_ID      0x01u
#define VENICE_P202_REO_EXC_REG0          0x00a38c08u
#define VENICE_P202_REO_EXC_REG1          0x00a3b0b8u /* TP doorbell @ +0x04 = 0x00a3b0bc */
#define VENICE_P202_REO_EXC_RING_ID       0x00u

#define VENICE_P202_REO_GEN_ENABLE        0x00a38000u
#define VENICE_P202_REO_DEST_CTRL_IX2     0x00a3800cu
#define VENICE_P202_REO_DEST_CTRL_IX3     0x00a38010u
#define VENICE_P202_REO_ERR_DST_REMAP0    0x00a38038u
#define VENICE_P202_REO_ERR_DST_REMAP1    0x00a3803cu
#define VENICE_P202_REO_AGING_BE0         0x00a39468u
#define VENICE_P202_REO_AGING_BE1         0x00a3946cu
#define VENICE_P202_REO_AGING_BE2         0x00a39470u
#define VENICE_P202_REO_AGING_BE3         0x00a39474u
#define VENICE_P202_REO_FRAG_DST_CFG      0x00a394dcu
#define VENICE_P202_REO_SW_COOKIE_CFG     0x00a39710u

#define VENICE_P202_REO_MAP_ALL_SW1       0x11111111u /* reo_dest_ring_remap[0] == 1 */
#define VENICE_P202_REO_AGING_BE_VAL      0x000186a0u /* 100000 */
#define VENICE_P202_REO_AGING_VI_VAL      0x00009c40u /* 40000 */
#define VENICE_P202_REO_FRAG_DST_MASK     0xfe01ffffu
#define VENICE_P202_REO_FRAG_DST_SW1      (1u << 17)
#define VENICE_P202_REO_COOKIE_RBM_MASK   0xf0ffffffu
#define VENICE_P202_REO_COOKIE_RBM_SW1    (6u << 24) /* WBM_SW1_BM = 6 */

#define VENICE_P202_REO_DRAIN_MAX         16u

/* ---- 2. Verified WMI event IDs (qca_cld3_fig_v2.ko wmi_tlv_attach) ---- */
#define VENICE_P202_WMI_EVT_VDEV_START_RESP 0x5001u
#define VENICE_P202_WMI_EVT_VDEV_STOPPED    0x5002u
#define VENICE_P202_WMI_EVT_MGMT_TX_COMP    0x7006u

#define VENICE_P202_MAX_SCAN_CHANS        32u
#define VENICE_P202_SCAN_NCH              22u
#define VENICE_P202_WMI_TXBUF_BYTES       1536u
#define VENICE_P202_JOIN_TMO_MS           10000u
#define VENICE_P202_JOIN_RETRY_MS         1200u
#define VENICE_P202_VDEV_START_WAIT_MS    500u
#define VENICE_P202_VDEV_STOP_WAIT_MS     200u

#define VENICE_P202_CCMP128_KEY_LEN       16u
#define VENICE_P202_RSN_IE_22_LEN         22u

/* ---- Pure freestanding memory & endian helpers ---- */
static inline void
venice_p202_zero(void *dst, uint32_t n)
{
	uint8_t *p = (uint8_t *)dst;
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline void
venice_p202_copy(void *dst, const void *src, uint32_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (uint32_t i = 0u; i < n; i++) d[i] = s[i];
}

static inline bool
venice_p202_ct_eq(const uint8_t *a, const uint8_t *b, uint32_t n)
{
	uint8_t diff = 0u;
	for (uint32_t i = 0u; i < n; i++) diff |= (uint8_t)(a[i] ^ b[i]);
	return diff == 0u;
}

static inline uint16_t
venice_p202_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void
venice_p202_w16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline uint32_t
venice_p202_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p202_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
venice_p202_wmi_tlv_hdr(uint8_t *p, uint16_t tag, uint16_t body_len)
{
	venice_p202_w32_le(p, ((uint32_t)tag << 16) | (uint32_t)body_len);
}

static inline uint16_t
venice_p202_wmi_wrap_htc(uint8_t *out, uint8_t ep, uint32_t cmd_id, uint16_t tlv_bytes)
{
	uint16_t htc_plen = (uint16_t)(4u + tlv_bytes);
	out[0] = ep; out[1] = 0u;
	out[2] = (uint8_t)(htc_plen & 0xffu);
	out[3] = (uint8_t)((htc_plen >> 8) & 0xffu);
	out[4] = 0u; out[5] = 0u; out[6] = 0u; out[7] = 0u;
	venice_p202_w32_le(out + 8u, cmd_id);
	return (uint16_t)(8u + htc_plen);
}

static inline bool
venice_p202_mac_eq(const uint8_t a[6], const uint8_t b[6])
{
	return venice_p202_ct_eq(a, b, 6u);
}

static inline bool
venice_p202_mac_is_bcast(const uint8_t a[6])
{
	return (a[0] & a[1] & a[2] & a[3] & a[4] & a[5]) == 0xffu;
}

/* ---- REO RMW helpers ---- */
static inline uint32_t
venice_p202_reo_frag_cfg_val(uint32_t orig)
{
	return (orig & VENICE_P202_REO_FRAG_DST_MASK) | VENICE_P202_REO_FRAG_DST_SW1;
}

static inline uint32_t
venice_p202_reo_cookie_cfg_val(uint32_t orig)
{
	return (orig & VENICE_P202_REO_COOKIE_RBM_MASK) | VENICE_P202_REO_COOKIE_RBM_SW1;
}

/* ---- WMI_VDEV_START_RESP_EVENTID (0x5001) parser (extract_vdev_start_resp_tlv @ 0x1015f0) ---- */
static inline bool
venice_p202_parse_vdev_start_resp(const uint8_t *wmi, uint16_t wmi_len,
    uint32_t *out_vdev_id, uint32_t *out_status)
{
	if (!wmi || wmi_len < 4u + 0x14u) return false;
	if (venice_p202_r32_le(wmi) != VENICE_P202_WMI_EVT_VDEV_START_RESP) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_p202_r16_le(fp);
	if (flen < 0x10u || (uint32_t)(8u + flen) > (uint32_t)wmi_len) return false;
	if (out_vdev_id) *out_vdev_id = venice_p202_r32_le(fp + 0x04u);
	if (out_status)  *out_status  = venice_p202_r32_le(fp + 0x10u);
	return true;
}

/* ---- 3. 5 GHz OFDM & 2.4 GHz 802.11g Assoc Req + group cipher + legacy rates ---- */
static inline uint8_t
venice_p202_rsn_group_cipher(const uint8_t *rsn_ie, uint32_t rsn_len)
{
	if (!rsn_ie || rsn_len < 10u || rsn_ie[0] != 0x30u || rsn_ie[1] < 8u ||
	    (uint32_t)(2u + rsn_ie[1]) > rsn_len) {
		return 4u; /* CCMP-128 default */
	}
	if (venice_p202_r16_le(rsn_ie + 2u) != 1u) return 4u;
	if (rsn_ie[4] == 0x00u && rsn_ie[5] == 0x0fu && rsn_ie[6] == 0xacu) {
		uint8_t c = rsn_ie[7];
		if (c == 2u || c == 4u) return c; /* TKIP(2) or CCMP-128(4) */
	}
	return 4u;
}

static inline void
venice_p202_build_rsn_ie_22(uint8_t out22[VENICE_P202_RSN_IE_22_LEN], uint8_t group_cipher)
{
	uint8_t grp = (group_cipher == 2u) ? 2u : 4u;
	out22[0]  = 0x30u; out22[1]  = 20u;
	out22[2]  = 0x01u; out22[3]  = 0x00u; /* version 1 */
	out22[4]  = 0x00u; out22[5]  = 0x0fu; out22[6]  = 0xacu; out22[7]  = grp;
	out22[8]  = 0x01u; out22[9]  = 0x00u; /* pairwise count = 1 */
	out22[10] = 0x00u; out22[11] = 0x0fu; out22[12] = 0xacu; out22[13] = 0x04u; /* CCMP-128 */
	out22[14] = 0x01u; out22[15] = 0x00u; /* AKM count = 1 */
	out22[16] = 0x00u; out22[17] = 0x0fu; out22[18] = 0xacu; out22[19] = 0x02u; /* PSK */
	out22[20] = 0x00u; out22[21] = 0x00u; /* RSN capabilities = 0 */
}

static inline void
venice_p202_legacy_rates(uint32_t freq_mhz, uint8_t out_rates[8], uint8_t *out_n)
{
	static const uint8_t rates_5g[8] = {
		0x8cu, 0x12u, 0x98u, 0x24u, 0xb0u, 0x48u, 0x60u, 0x6cu
	};
	static const uint8_t rates_2g[8] = {
		0x82u, 0x84u, 0x8bu, 0x96u, 0x0cu, 0x12u, 0x18u, 0x24u
	};
	const uint8_t *src = (freq_mhz >= 5000u) ? rates_5g : rates_2g;
	for (uint32_t i = 0u; i < 8u; i++) out_rates[i] = src[i];
	if (out_n) *out_n = 8u;
}

static inline uint16_t
venice_p202_build_assoc_req(uint8_t *out, uint16_t out_cap,
    const uint8_t bssid[6], const uint8_t sa[6], uint16_t seq,
    const uint8_t *ssid, uint8_t ssid_len, uint32_t freq_mhz,
    bool wpa2, uint8_t group_cipher,
    uint8_t out_rsn22[VENICE_P202_RSN_IE_22_LEN])
{
	static const uint8_t ext_rates_2g[4] = { 0x30u, 0x48u, 0x60u, 0x6cu };
	if (!out || !bssid || !sa || ssid_len > 32u || (ssid_len > 0u && !ssid)) return 0u;
	bool is_5g = (freq_mhz >= 5000u);
	uint16_t need = (uint16_t)(28u + 2u + ssid_len + 2u + 8u +
	    (is_5g ? 0u : 6u) + (wpa2 ? VENICE_P202_RSN_IE_22_LEN : 0u));
	if (out_cap < need) return 0u;

	venice_p202_zero(out, need);
	out[0] = 0x00u; /* Assoc Request */
	venice_p202_copy(out + 4u, bssid, 6u);
	venice_p202_copy(out + 10u, sa, 6u);
	venice_p202_copy(out + 16u, bssid, 6u);
	venice_p202_w16_le(out + 22u, (uint16_t)(seq << 4));
	uint16_t cap = (uint16_t)((is_5g ? 0x0001u : 0x0421u) | (wpa2 ? 0x0010u : 0u));
	venice_p202_w16_le(out + 24u, cap);
	venice_p202_w16_le(out + 26u, 10u); /* listen interval */

	uint16_t pos = 28u;
	out[pos++] = 0u; /* SSID IE */
	out[pos++] = ssid_len;
	if (ssid_len > 0u) {
		venice_p202_copy(out + pos, ssid, ssid_len);
		pos = (uint16_t)(pos + ssid_len);
	}
	uint8_t sr[8], sr_n = 0u;
	venice_p202_legacy_rates(freq_mhz, sr, &sr_n);
	out[pos++] = 1u; /* Supported Rates */
	out[pos++] = sr_n;
	venice_p202_copy(out + pos, sr, sr_n);
	pos = (uint16_t)(pos + sr_n);
	if (!is_5g) {
		out[pos++] = 50u; /* Extended Supported Rates (18..54 Mbps) */
		out[pos++] = 4u;
		venice_p202_copy(out + pos, ext_rates_2g, 4u);
		pos = (uint16_t)(pos + 4u);
	}
	if (wpa2) {
		uint8_t rsn22[VENICE_P202_RSN_IE_22_LEN];
		venice_p202_build_rsn_ie_22(rsn22, group_cipher);
		venice_p202_copy(out + pos, rsn22, VENICE_P202_RSN_IE_22_LEN);
		if (out_rsn22) venice_p202_copy(out_rsn22, rsn22, VENICE_P202_RSN_IE_22_LEN);
		pos = (uint16_t)(pos + VENICE_P202_RSN_IE_22_LEN);
	}
	return pos;
}

/* ---- 4. 22 non-DFS scan channel list & WMI packers (nch <= 32) ---- */
static inline uint16_t
venice_p202_wmi_pack_scan_chan_list(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t pdev_id, const uint32_t *freqs_mhz, uint32_t nch,
    bool passive, bool full_reg2, uint32_t list_flags, bool ieee_opclass,
    uint8_t max_pwr_half_dbm)
{
	if (!out || !freqs_mhz || nch == 0u || nch > VENICE_P202_MAX_SCAN_CHANS) return 0u;
	uint16_t arr_bytes = (uint16_t)(nch * 28u);
	uint16_t tlv_len = (uint16_t)(16u + 4u + arr_bytes);
	uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (total_bytes > out_cap) return 0u;

	venice_p202_zero(out, total_bytes);
	uint8_t *p = out + 12u;
	venice_p202_wmi_tlv_hdr(p, 0x004fu, 0x0cu); /* VENICE_WMI_TLV_SCAN_CHAN_LIST_FP */
	venice_p202_w32_le(p + 0x04u, nch);
	venice_p202_w32_le(p + 0x08u, list_flags);
	venice_p202_w32_le(p + 0x0cu, pdev_id);

	uint32_t mp = (max_pwr_half_dbm != 0u) ? (uint32_t)max_pwr_half_dbm : 0x14u;
	uint8_t *q = p + 16u;
	venice_p202_wmi_tlv_hdr(q, 0x0012u, arr_bytes);
	q += 4u;
	for (uint32_t i = 0u; i < nch; i++) {
		uint32_t f = freqs_mhz[i];
		uint32_t mode = (f < 3000u) ? 1u : 0u;
		uint32_t info = mode | (passive ? 0x80u : 0u);
		if (full_reg2) info |= 0x00000800u | 0x00001000u; /* ALLOW_HT | ALLOW_VHT */
		uint32_t cls = 0u;
		if (ieee_opclass) cls = (f < 3000u) ? 81u : ((f < 5500u) ? 115u : 124u);
		uint32_t r1 = ((mp & 0xffu) << 8) | ((mp & 0xffu) << 16) | ((cls & 0xffu) << 24);
		uint32_t r2 = full_reg2 ? (((mp & 0xffu) << 8) | ((mp & 0xffu) << 16)) : ((mp & 0xffu) << 16);
		venice_p202_wmi_tlv_hdr(q, 0x0050u, 0x18u); /* VENICE_WMI_TLV_CHANNEL */
		venice_p202_w32_le(q + 0x04u, f);
		venice_p202_w32_le(q + 0x08u, f);
		venice_p202_w32_le(q + 0x0cu, 0u);
		venice_p202_w32_le(q + 0x10u, info);
		venice_p202_w32_le(q + 0x14u, r1);
		venice_p202_w32_le(q + 0x18u, r2);
		q += 28u;
	}
	return venice_p202_wmi_wrap_htc(out, ep, 0x3003u, tlv_len); /* VENICE_WMI_CMD_SCAN_CHAN_LIST */
}

static inline uint16_t
venice_p202_wmi_pack_start_scan(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t scan_id, uint32_t scan_req_id,
    const uint32_t *freqs_mhz, uint32_t nch,
    bool active, uint32_t max_scan_ms, bool bcast, bool passive_150_phymode,
    bool with_tail9)
{
	if (!out || !freqs_mhz || nch == 0u || nch > VENICE_P202_MAX_SCAN_CHANS) return 0u;
	uint16_t chan_bytes = (uint16_t)(nch * 4u);
	uint16_t ssid_bytes = bcast ? 36u : 0u;
	uint16_t bssid_bytes = bcast ? 8u : 0u;
	uint16_t tail9_bytes = with_tail9 ? 4u : 0u;
	uint16_t tlv_len = (uint16_t)(0xccu + chan_bytes + ssid_bytes + bssid_bytes + tail9_bytes);
	uint16_t total_bytes = (uint16_t)(12u + tlv_len);
	if (total_bytes > out_cap) return 0u;

	venice_p202_zero(out, total_bytes);
	uint8_t *p = out + 12u;
	venice_p202_wmi_tlv_hdr(p, 0x004du, 0xa8u); /* VENICE_WMI_TLV_START_SCAN_FP */
	venice_p202_w32_le(p + 0x04u, scan_id);
	venice_p202_w32_le(p + 0x08u, scan_req_id);
	venice_p202_w32_le(p + 0x0cu, vdev_id);
	venice_p202_w32_le(p + 0x10u, 0u);
	venice_p202_w32_le(p + 0x14u, 0x1ffu);
	venice_p202_w32_le(p + 0x18u, 40u);
	venice_p202_w32_le(p + 0x1cu, passive_150_phymode ? 150u : 80u);
	venice_p202_w32_le(p + 0x20u, 50u);
	venice_p202_w32_le(p + 0x24u, 500u);
	venice_p202_w32_le(p + 0x28u, active ? 20u : 0u);
	venice_p202_w32_le(p + 0x2cu, 0u);
	venice_p202_w32_le(p + 0x30u, 25u);
	venice_p202_w32_le(p + 0x34u, max_scan_ms != 0u ? max_scan_ms : 1500u);
	venice_p202_w32_le(p + 0x3cu, active ? 0x0000002eu : 0x00000001u); /* ACTIVE_STOCK / PASSIVE */
	venice_p202_w32_le(p + 0x44u, nch);
	if (bcast) {
		venice_p202_w32_le(p + 0x48u, 1u);
		venice_p202_w32_le(p + 0x4cu, 1u);
	}
	if (active) {
		venice_p202_w32_le(p + 0x54u, 2u);
		venice_p202_w32_le(p + 0x90u, 40u);
	}
	uint8_t *q = p + 0xacu;
	venice_p202_wmi_tlv_hdr(q, 0x0010u, chan_bytes); /* 1. chan_list */
	q += 4u;
	for (uint32_t i = 0u; i < nch; i++) {
		uint32_t cw = freqs_mhz[i] & 0xfffffu;
		if (passive_150_phymode && freqs_mhz[i] < 3000u) cw |= (1u << 20);
		venice_p202_w32_le(q, cw);
		q += 4u;
	}
	venice_p202_wmi_tlv_hdr(q, 0x0013u, ssid_bytes); /* 2. ssid_list */
	q += 4u + ssid_bytes;
	venice_p202_wmi_tlv_hdr(q, 0x0013u, bssid_bytes); /* 3. bssid_list */
	q += 4u;
	if (bcast) {
		venice_p202_w32_le(q, 0xffffffffu);
		venice_p202_w32_le(q + 4u, 0x0000ffffu);
		q += 8u;
	}
	venice_p202_wmi_tlv_hdr(q, 0x0011u, 0u); q += 4u; /* 4. ie_data */
	venice_p202_wmi_tlv_hdr(q, 0x0012u, 0u); q += 4u; /* 5. scan_chan_ext */
	venice_p202_wmi_tlv_hdr(q, 0x0011u, 0u); q += 4u; /* 6. chan_flags */
	venice_p202_wmi_tlv_hdr(q, 0x0013u, 0u); q += 4u; /* 7. 6g_rnr */
	venice_p202_wmi_tlv_hdr(q, 0x0013u, 0u);          /* 8. 6g_bssid_hint */
	if (with_tail9) {
		q += 4u;
		venice_p202_wmi_tlv_hdr(q, 0x0010u, 0u);      /* 9. optional tail */
	}
	return venice_p202_wmi_wrap_htc(out, ep, 0x3001u, tlv_len); /* VENICE_WMI_CMD_START_SCAN */
}

/* ---- 5. WPA2/WPA3 mixed-mode transition M3 RSN IE check (zero downgrade) ---- */
static inline bool
venice_p202_rsn_ie_compat(const uint8_t *m3_rsn, uint32_t m3_len,
    const uint8_t *ap_rsn, uint32_t ap_len)
{
	if (!m3_rsn || m3_len < 20u || m3_rsn[0] != 0x30u) return false;
	uint32_t m3_tot = 2u + (uint32_t)m3_rsn[1];
	if (m3_tot != m3_len || m3_rsn[1] < 18u) return false;
	if (ap_rsn && ap_len == m3_len && venice_p202_ct_eq(m3_rsn, ap_rsn, m3_len)) {
		return true;
	}
	if (!ap_rsn || ap_len < 10u || ap_rsn[0] != 0x30u || (uint32_t)(2u + ap_rsn[1]) != ap_len) {
		return false;
	}
	if (venice_p202_r16_le(m3_rsn + 2u) != 1u || venice_p202_r16_le(ap_rsn + 2u) != 1u) {
		return false;
	}
	/* Group cipher must match AP's Beacon RSN IE exactly (no downgrade). */
	if (!venice_p202_ct_eq(m3_rsn + 4u, ap_rsn + 4u, 4u)) {
		return false;
	}
	uint32_t pos = 8u;
	if (pos + 2u > m3_tot) return false;
	uint16_t pw_cnt = venice_p202_r16_le(m3_rsn + pos);
	pos += 2u;
	if (pw_cnt == 0u || pos + (uint32_t)pw_cnt * 4u > m3_tot) return false;
	bool has_ccmp_pw = false;
	for (uint16_t i = 0u; i < pw_cnt; i++) {
		const uint8_t *s = m3_rsn + pos + (uint32_t)i * 4u;
		if (s[0] == 0x00u && s[1] == 0x0fu && s[2] == 0xacu && s[3] == 0x04u) {
			has_ccmp_pw = true;
		}
	}
	pos += (uint32_t)pw_cnt * 4u;
	if (!has_ccmp_pw || pos + 2u > m3_tot) return false;

	uint16_t akm_cnt = venice_p202_r16_le(m3_rsn + pos);
	pos += 2u;
	if (akm_cnt == 0u || pos + (uint32_t)akm_cnt * 4u > m3_tot) return false;
	bool has_psk_akm = false;
	for (uint16_t i = 0u; i < akm_cnt; i++) {
		const uint8_t *s = m3_rsn + pos + (uint32_t)i * 4u;
		if (s[0] == 0x00u && s[1] == 0x0fu && s[2] == 0xacu && s[3] == 0x02u) {
			has_psk_akm = true;
		}
	}
	if (!has_psk_akm) return false;
	return true;
}

static inline int
venice_p202_validate_m3_keydata(const uint8_t *plain, uint32_t plain_len,
    const uint8_t *expected_rsn, uint8_t expected_rsn_len, bool require_rsn_ie,
    uint8_t out_gtk[VENICE_P202_CCMP128_KEY_LEN], uint8_t *out_gtk_id)
{
	if (out_gtk_id) *out_gtk_id = 0u;
	if (!plain || !out_gtk || plain_len < 22u) return -71;
	bool saw_rsn = false, saw_gtk = false;
	uint32_t pos = 0u;
	while (pos + 2u <= plain_len) {
		uint8_t eid = plain[pos], elen = plain[pos + 1u];
		if (eid == 0xddu && elen == 0u) break;
		if (pos + 2u + (uint32_t)elen > plain_len) return -71;
		if (eid == 0x30u) {
			uint32_t tot = 2u + (uint32_t)elen;
			if (elen < 18u) return -71;
			if (expected_rsn && expected_rsn_len > 0u &&
			    !venice_p202_rsn_ie_compat(plain + pos, tot, expected_rsn, expected_rsn_len)) {
				return -80;
			}
			saw_rsn = true;
		} else if (eid == 0xddu && elen >= 6u + VENICE_P202_CCMP128_KEY_LEN &&
		    plain[pos + 2u] == 0x00u && plain[pos + 3u] == 0x0fu &&
		    plain[pos + 4u] == 0xacu && plain[pos + 5u] == 0x01u) {
			uint8_t glen = (uint8_t)(elen - 6u);
			uint8_t gid = (uint8_t)(plain[pos + 6u] & 0x03u);
			if (glen != VENICE_P202_CCMP128_KEY_LEN || gid < 1u || gid > 3u) return -71;
			venice_p202_copy(out_gtk, plain + pos + 8u, VENICE_P202_CCMP128_KEY_LEN);
			if (out_gtk_id) *out_gtk_id = gid;
			saw_gtk = true;
		}
		pos += 2u + (uint32_t)elen;
	}
	if ((require_rsn_ie || (expected_rsn && expected_rsn_len > 0u)) && !saw_rsn) return -80;
	if (!saw_gtk) return -71;
	return 0;
}

/* ---- 6. Deauth (0xc0) / Disassoc (0xa0) / Auth (0xb0) / AssocResp (0x10) ---- */
static inline bool
venice_p202_mgmt_frame_matches_sta(const uint8_t *frame, uint16_t len,
    const uint8_t self_mac[6], const uint8_t bssid[6], bool allow_bcast_da)
{
	if (!frame || !self_mac || !bssid || len < 26u) return false;
	uint8_t fc0 = frame[0];
	if (fc0 == 0xc0u || fc0 == 0xa0u) {
		bool da_ok = venice_p202_mac_eq(frame + 4u, self_mac) ||
		    (allow_bcast_da && venice_p202_mac_is_bcast(frame + 4u));
		return da_ok && venice_p202_mac_eq(frame + 16u, bssid);
	}
	if (fc0 == 0xb0u || fc0 == 0x10u) {
		if (len < 30u) return false;
		return venice_p202_mac_eq(frame + 4u, self_mac) &&
		    venice_p202_mac_eq(frame + 16u, bssid);
	}
	return false;
}

static inline int
venice_p202_join_timeout_err(bool m1_done, int eauth_code, int etimedout_code)
{
	return m1_done ? eauth_code : etimedout_code;
}

static inline int
venice_p202_join_fail_err(int last_err, int eauth_code, int eio_code)
{
	if (last_err == 1 /* EPERM/auth */ || last_err == -4 /* WPA2_ERR_AUTH */ ||
	    last_err == -80 || last_err == 54 /* ECONNRESET */) {
		return eauth_code;
	}
	return last_err > 0 ? last_err : eio_code;
}

#endif /* VENICE_FIG_P202_H */
