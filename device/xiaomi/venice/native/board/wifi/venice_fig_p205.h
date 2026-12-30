/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v205 stock amss20.bin / qca_cld3_fig_v2.ko-verified fixes
 * for WMI_VDEV_START_RESP status=8:
 *   1. BSS peer must be created (WMI_PEER_CREATE_CMDID 0x6001) BEFORE
 *      WMI_VDEV_START_REQUEST_CMDID (0x5003). Disassembly of amss20.bin
 *      wmi_vdev_start_cmd_handler @ VA 0x014ef498 (0x014ef5f8..0x014ef604)
 *      checks *(uint32_t *)(vdev + 12) (vdev->bss_peer) and immediately
 *      returns status=8 if NULL.
 *   2. Populate preferred_tx_streams (+0x4c), preferred_rx_streams (+0x50),
 *      oper_tx_streams (+0x84), oper_rx_streams (+0x88) in VDEV_START fixed
 *      params (amss20.bin @ 0x014ef6b8..0x014ef6e0, 0x014ef89c..0x014ef8a4;
 *      qca_cld3_fig_v2.ko wmi_vdev_start_cmd_fill_params @ 0xff218..0xff234).
 *   3. Stock Fig v2 peer event IDs (qca_cld3_fig_v2.ko wmi_tlv_attach @ 0xfdc68):
 *      - WMI_PEER_CREATE_CONF_EVENTID = 0x601a (fp+0x04=vdev, +0x08=mac, +0x10=st)
 *      - WMI_PEER_DELETE_RESP_EVENTID = 0x6007 (fp+0x04=vdev)
 *      - WMI_PEER_ASSOC_CONF_EVENTID  = 0x6006 (fp+0x04=vdev, +0x10=st)
 *
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging.
 */
#ifndef VENICE_FIG_P205_H
#define VENICE_FIG_P205_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_P205_WMI_CMD_VDEV_START       0x5003u
#define VENICE_P205_WMI_EVT_PEER_ASSOC_CONF  0x6006u
#define VENICE_P205_WMI_EVT_PEER_DELETE_RESP 0x6007u
#define VENICE_P205_WMI_EVT_PEER_CREATE_CONF 0x601au

#define VENICE_P205_WMI_TAG_CHANNEL          0x0050u
#define VENICE_P205_WMI_TAG_VDEV_START_FP    0x0058u
#define VENICE_P205_WMI_TAG_VDEV_START_MLO   0x03d6u

#define VENICE_P205_WMI_VDEV_START_LDPC_RX   0x00000008u
#define VENICE_P205_PHY_MODE_11NA_HT20       4u
#define VENICE_P205_PHY_MODE_11NG_HT20       5u

#define VENICE_P205_PEER_CREATE_WAIT_MS      250u
#define VENICE_P205_PEER_DELETE_WAIT_MS      150u

static inline void
venice_p205_zero(void *dst, uint32_t n)
{
	uint8_t *p = (uint8_t *)dst;
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline uint16_t
venice_p205_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p205_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p205_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
venice_p205_wmi_tlv_hdr(uint8_t *p, uint16_t tag, uint16_t len_body)
{
	venice_p205_w32_le(p, ((uint32_t)tag << 16) | (uint32_t)len_body);
}

static inline uint16_t
venice_p205_wmi_wrap_htc(uint8_t *out, uint8_t ep, uint32_t cmd_id, uint16_t tlv_bytes)
{
	uint16_t htc_plen = (uint16_t)(4u + tlv_bytes);
	out[0] = ep; out[1] = 0u;
	out[2] = (uint8_t)(htc_plen & 0xffu);
	out[3] = (uint8_t)((htc_plen >> 8) & 0xffu);
	out[4] = 0u; out[5] = 0u; out[6] = 0u; out[7] = 0u;
	venice_p205_w32_le(out + 8u, cmd_id);
	return (uint16_t)(8u + htc_plen);
}

static inline bool
venice_p205_mac_eq(const uint8_t a[6], const uint8_t b[6])
{
	uint8_t d = 0u;
	for (uint32_t i = 0u; i < 6u; i++) d |= (uint8_t)(a[i] ^ b[i]);
	return d == 0u;
}

static inline bool
venice_p205_mac_nonzero(const uint8_t a[6])
{
	uint8_t o = 0u;
	for (uint32_t i = 0u; i < 6u; i++) o |= a[i];
	return o != 0u;
}

static inline uint32_t
venice_p205_norm_streams(uint32_t s)
{
	if (s == 0u) return 2u;
	if (s > 4u) return 4u;
	return s;
}

static inline uint16_t
venice_p205_wmi_pack_vdev_start_fig(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t freq_mhz, uint32_t beacon_int, uint32_t dtim_period,
    uint32_t flags, uint8_t max_pwr_half_dbm, uint32_t tx_streams, uint32_t rx_streams)
{
	const uint16_t tlv_bytes = 0xc8u; /* fp(0x90) + ch(0x1c) + noa(4) + mlo(0x14) + links(4) */
	const uint16_t tot_bytes = (uint16_t)(12u + tlv_bytes);
	if (!out || freq_mhz == 0u || out_cap < tot_bytes) return 0u;

	uint32_t txs = venice_p205_norm_streams(tx_streams);
	uint32_t rxs = venice_p205_norm_streams(rx_streams);

	venice_p205_zero(out, tot_bytes);
	uint8_t *p = out + 12u;
	venice_p205_wmi_tlv_hdr(p, VENICE_P205_WMI_TAG_VDEV_START_FP, 0x8cu);
	venice_p205_w32_le(p + 0x04u, vdev_id);
	venice_p205_w32_le(p + 0x0cu, beacon_int != 0u ? beacon_int : 100u);
	venice_p205_w32_le(p + 0x10u, dtim_period != 0u ? dtim_period : 1u);
	venice_p205_w32_le(p + 0x14u, flags | VENICE_P205_WMI_VDEV_START_LDPC_RX);
	venice_p205_w32_le(p + 0x4cu, txs); /* preferred_tx_streams */
	venice_p205_w32_le(p + 0x50u, rxs); /* preferred_rx_streams */
	venice_p205_w32_le(p + 0x70u, 0xffffffffu); /* puncture_20mhz_bitmap = ~0u */
	venice_p205_w32_le(p + 0x84u, txs); /* oper_tx_streams */
	venice_p205_w32_le(p + 0x88u, rxs); /* oper_rx_streams */

	uint8_t *ch = p + 0x90u;
	uint32_t mode = (freq_mhz < 3000u)
	    ? VENICE_P205_PHY_MODE_11NG_HT20
	    : VENICE_P205_PHY_MODE_11NA_HT20;
	uint32_t mp = (max_pwr_half_dbm != 0u) ? (uint32_t)max_pwr_half_dbm : 0x28u;
	uint32_t cls = (freq_mhz < 3000u) ? 81u : ((freq_mhz < 5500u) ? 115u : 124u);
	venice_p205_wmi_tlv_hdr(ch, VENICE_P205_WMI_TAG_CHANNEL, 0x18u);
	venice_p205_w32_le(ch + 0x04u, freq_mhz);
	venice_p205_w32_le(ch + 0x08u, freq_mhz);
	venice_p205_w32_le(ch + 0x0cu, 0u);
	venice_p205_w32_le(ch + 0x10u, mode);
	venice_p205_w32_le(ch + 0x14u, (mp << 8) | (mp << 16) | (cls << 24));
	venice_p205_w32_le(ch + 0x18u, mp << 8);

	venice_p205_w32_le(p + 0xacu, 0x00120000u); /* noa_descriptors */
	venice_p205_w32_le(p + 0xb0u, 0x00120010u); /* mlo_params ARRAY_STRUC (16 B) */
	venice_p205_wmi_tlv_hdr(p + 0xb4u, VENICE_P205_WMI_TAG_VDEV_START_MLO, 0x0cu);
	venice_p205_w32_le(p + 0xb8u, 0x00000000u); /* mlo_flags */
	venice_p205_w32_le(p + 0xbcu, 0x0000000fu); /* stock 0x5c0b98 */
	venice_p205_w32_le(p + 0xc0u, 0x00000000u);
	venice_p205_w32_le(p + 0xc4u, 0x00120000u); /* partner_link_params */
	return venice_p205_wmi_wrap_htc(out, ep, VENICE_P205_WMI_CMD_VDEV_START, tlv_bytes);
}

static inline bool
venice_p205_parse_peer_create_conf(const uint8_t *wmi, uint16_t wmi_len,
    uint32_t *out_vdev_id, uint32_t *out_status, uint8_t out_mac[6])
{
	if (!wmi || wmi_len < 4u + 0x14u) return false;
	if (venice_p205_r32_le(wmi) != VENICE_P205_WMI_EVT_PEER_CREATE_CONF) return false;
	const uint8_t *fp = wmi + 4u;
	uint16_t flen = venice_p205_r16_le(fp);
	if (flen < 0x10u || (uint32_t)(8u + flen) > (uint32_t)wmi_len) return false;
	if (out_vdev_id) *out_vdev_id = venice_p205_r32_le(fp + 0x04u);
	if (out_mac) {
		for (uint32_t i = 0u; i < 6u; i++) out_mac[i] = fp[0x08u + i];
	}
	if (out_status) *out_status = venice_p205_r32_le(fp + 0x10u);
	return true;
}

static inline bool
venice_p205_parse_peer_delete_resp(const uint8_t *wmi, uint16_t wmi_len,
    uint32_t *out_vdev_id)
{
	if (!wmi || wmi_len < 4u + 0x14u) return false;
	if (venice_p205_r32_le(wmi) != VENICE_P205_WMI_EVT_PEER_DELETE_RESP) return false;
	const uint8_t *fp = wmi + 4u;
	if (venice_p205_r32_le(fp) != 0x01c30010u) return false;
	if (out_vdev_id) *out_vdev_id = venice_p205_r32_le(fp + 0x04u);
	return true;
}

static inline bool
venice_p205_parse_peer_assoc_conf(const uint8_t *wmi, uint16_t wmi_len,
    uint32_t *out_vdev_id, uint32_t *out_status)
{
	if (!wmi || wmi_len < 4u + 0x14u) return false;
	if (venice_p205_r32_le(wmi) != VENICE_P205_WMI_EVT_PEER_ASSOC_CONF) return false;
	const uint8_t *fp = wmi + 4u;
	if (venice_p205_r32_le(fp) != 0x01b20010u) return false;
	if (out_vdev_id) *out_vdev_id = venice_p205_r32_le(fp + 0x04u);
	if (out_status) *out_status = venice_p205_r32_le(fp + 0x10u);
	return true;
}

#endif /* VENICE_FIG_P205_H */
