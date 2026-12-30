/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v204 stock qca_cld3_fig_v2.ko-verified WMI join packers:
 *   1. WMI_VDEV_START_REQUEST_CMDID (0x5003, send_vdev_start_cmd_tlv @ 0xe4758):
 *      212 B (12 B HTC/WMI + 0xc8 B TLVs), LDPC_RX (0x8), puncture_20mhz_bitmap
 *      (~0u = 0xffffffffu), wmi_channel HT20 phy mode (5u/4u) + reg_class_id +
 *      max_pwr_half_dbm, trailing noa_descriptors + mlo_params (0x3d6/0xc, +0xbc=0xf)
 *      + partner_link_params.
 *   2. WMI_VDEV_STOP_CMDID (0x5006, send_vdev_stop_cmd_tlv @ 0xe43a4):
 *      24 B (12 B HTC/WMI + 12 B TLVs including trailing empty ARRAY_STRUC 0x12).
 *   3. WMI_PEER_ASSOC_CMDID (0x6005, send_peer_assoc_cmd_tlv @ 0xe6eb8):
 *      fp+0xb4 puncture_20mhz_bitmap = 0xffffffffu, Fig BE trailing TLV order
 *      HE -> MLO (0x12/0x44 + 0x3d0/0x40) -> EHT -> Links -> T2LM.
 *   4. Dual-band AP scoring bonus (+10 dBm for 5 GHz >= -75 dBm).
 *
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging.
 */
#ifndef VENICE_FIG_P204_H
#define VENICE_FIG_P204_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_P204_WMI_CMD_VDEV_START       0x5003u
#define VENICE_P204_WMI_CMD_VDEV_STOP        0x5006u
#define VENICE_P204_WMI_CMD_PEER_ASSOC       0x6005u

#define VENICE_P204_WMI_TAG_ARRAY_BYTE       0x0011u
#define VENICE_P204_WMI_TAG_ARRAY_STRUCT     0x0012u
#define VENICE_P204_WMI_TAG_CHANNEL          0x0050u
#define VENICE_P204_WMI_TAG_VDEV_START_FP    0x0058u
#define VENICE_P204_WMI_TAG_VDEV_STOP_FP     0x005du
#define VENICE_P204_WMI_TAG_PEER_ASSOC_FP    0x0065u
#define VENICE_P204_WMI_TAG_VHT_RATE_SET     0x0066u
#define VENICE_P204_WMI_TAG_PEER_ASSOC_MLO   0x03d0u
#define VENICE_P204_WMI_TAG_VDEV_START_MLO   0x03d6u

#define VENICE_P204_WMI_VDEV_START_LDPC_RX   0x00000008u
#define VENICE_P204_PHY_MODE_11NA_HT20       4u
#define VENICE_P204_PHY_MODE_11NG_HT20       5u

static inline void
venice_p204_zero(void *dst, uint32_t n)
{
	uint8_t *p = (uint8_t *)dst;
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline void
venice_p204_copy(void *dst, const void *src, uint32_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (uint32_t i = 0u; i < n; i++) d[i] = s[i];
}

static inline uint16_t
venice_p204_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p204_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p204_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint16_t
venice_p204_align4(uint16_t n)
{
	return (uint16_t)((n + 3u) & ~3u);
}

static inline void
venice_p204_wmi_tlv_hdr(uint8_t *p, uint16_t tag, uint16_t len_body)
{
	venice_p204_w32_le(p, ((uint32_t)tag << 16) | (uint32_t)len_body);
}

static inline uint16_t
venice_p204_wmi_wrap_htc(uint8_t *out, uint8_t ep, uint32_t cmd_id, uint16_t tlv_bytes)
{
	uint16_t htc_plen = (uint16_t)(4u + tlv_bytes);
	out[0] = ep; out[1] = 0u;
	out[2] = (uint8_t)(htc_plen & 0xffu);
	out[3] = (uint8_t)((htc_plen >> 8) & 0xffu);
	out[4] = 0u; out[5] = 0u; out[6] = 0u; out[7] = 0u;
	venice_p204_w32_le(out + 8u, cmd_id);
	return (uint16_t)(8u + htc_plen);
}

static inline uint16_t
venice_p204_wmi_pack_vdev_start_fig(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t freq_mhz, uint32_t beacon_int, uint32_t dtim_period,
    uint32_t flags, uint8_t max_pwr_half_dbm)
{
	const uint16_t tlv_bytes = 0xc8u; /* fp(0x90) + ch(0x1c) + noa(4) + mlo(0x14) + links(4) */
	const uint16_t tot_bytes = (uint16_t)(12u + tlv_bytes);
	if (!out || freq_mhz == 0u || out_cap < tot_bytes) return 0u;

	venice_p204_zero(out, tot_bytes);
	uint8_t *p = out + 12u;
	venice_p204_wmi_tlv_hdr(p, VENICE_P204_WMI_TAG_VDEV_START_FP, 0x8cu);
	venice_p204_w32_le(p + 0x04u, vdev_id);
	venice_p204_w32_le(p + 0x0cu, beacon_int != 0u ? beacon_int : 100u);
	venice_p204_w32_le(p + 0x10u, dtim_period != 0u ? dtim_period : 1u);
	venice_p204_w32_le(p + 0x14u, flags | VENICE_P204_WMI_VDEV_START_LDPC_RX);
	venice_p204_w32_le(p + 0x70u, 0xffffffffu); /* puncture_20mhz_bitmap = ~0u */

	uint8_t *ch = p + 0x90u;
	uint32_t mode = (freq_mhz < 3000u)
	    ? VENICE_P204_PHY_MODE_11NG_HT20
	    : VENICE_P204_PHY_MODE_11NA_HT20;
	uint32_t mp = (max_pwr_half_dbm != 0u) ? (uint32_t)max_pwr_half_dbm : 0x28u;
	uint32_t cls = (freq_mhz < 3000u) ? 81u : ((freq_mhz < 5500u) ? 115u : 124u);
	venice_p204_wmi_tlv_hdr(ch, VENICE_P204_WMI_TAG_CHANNEL, 0x18u);
	venice_p204_w32_le(ch + 0x04u, freq_mhz);
	venice_p204_w32_le(ch + 0x08u, freq_mhz);
	venice_p204_w32_le(ch + 0x0cu, 0u);
	venice_p204_w32_le(ch + 0x10u, mode);
	venice_p204_w32_le(ch + 0x14u, (mp << 8) | (mp << 16) | (cls << 24));
	venice_p204_w32_le(ch + 0x18u, mp << 8);

	venice_p204_w32_le(p + 0xacu, 0x00120000u); /* noa_descriptors (empty ARRAY_STRUC) */
	venice_p204_w32_le(p + 0xb0u, 0x00120010u); /* mlo_params ARRAY_STRUC (16 B) */
	venice_p204_wmi_tlv_hdr(p + 0xb4u, VENICE_P204_WMI_TAG_VDEV_START_MLO, 0x0cu);
	venice_p204_w32_le(p + 0xb8u, 0x00000000u); /* mlo_flags */
	venice_p204_w32_le(p + 0xbcu, 0x0000000fu); /* stock 0x5c0b98 */
	venice_p204_w32_le(p + 0xc0u, 0x00000000u);
	venice_p204_w32_le(p + 0xc4u, 0x00120000u); /* partner_link_params (empty ARRAY_STRUC) */
	return venice_p204_wmi_wrap_htc(out, ep, VENICE_P204_WMI_CMD_VDEV_START, tlv_bytes);
}

static inline uint16_t
venice_p204_wmi_pack_vdev_stop_fig(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id)
{
	const uint16_t tlv_bytes = 12u;
	const uint16_t tot_bytes = (uint16_t)(12u + tlv_bytes);
	if (!out || out_cap < tot_bytes) return 0u;
	venice_p204_zero(out, tot_bytes);
	uint8_t *p = out + 12u;
	venice_p204_wmi_tlv_hdr(p, VENICE_P204_WMI_TAG_VDEV_STOP_FP, 0x04u);
	venice_p204_w32_le(p + 0x04u, vdev_id);
	venice_p204_w32_le(p + 0x08u, 0x00120000u); /* non-MLO empty ARRAY_STRUC */
	return venice_p204_wmi_wrap_htc(out, ep, VENICE_P204_WMI_CMD_VDEV_STOP, tlv_bytes);
}

static inline uint16_t
venice_p204_wmi_pack_peer_assoc_fig(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, const uint8_t peer_mac[6], uint16_t assoc_id,
    uint32_t peer_flags, uint16_t peer_caps, uint32_t phymode, uint8_t nss,
    const uint8_t *legacy_rates, uint8_t num_legacy,
    const uint8_t *ht_rates, uint8_t num_ht)
{
	if (!out || !peer_mac || num_legacy > 32u || num_ht > 32u) return 0u;
	if ((num_legacy != 0u && !legacy_rates) || (num_ht != 0u && !ht_rates)) return 0u;
	uint16_t leg_pad = venice_p204_align4(num_legacy);
	uint16_t ht_pad  = venice_p204_align4(num_ht);
	uint16_t tlv_bytes = (uint16_t)(0x17cu + 4u + leg_pad + 4u + ht_pad +
	    0x18u + 4u + 0x48u + 4u + 4u + 4u);
	uint16_t tot_bytes = (uint16_t)(12u + tlv_bytes);
	if (out_cap < tot_bytes) return 0u;

	venice_p204_zero(out, tot_bytes);
	uint8_t *fp = out + 12u;
	venice_p204_wmi_tlv_hdr(fp, VENICE_P204_WMI_TAG_PEER_ASSOC_FP, 0x178u);
	venice_p204_w32_le(fp + 0x04u, venice_p204_r32_le(peer_mac));
	venice_p204_w32_le(fp + 0x08u, (uint32_t)venice_p204_r16_le(peer_mac + 4u));
	venice_p204_w32_le(fp + 0x0cu, vdev_id);
	venice_p204_w32_le(fp + 0x10u, 1u);
	venice_p204_w32_le(fp + 0x14u, (uint32_t)(assoc_id & 0x07ffu));
	venice_p204_w32_le(fp + 0x18u, peer_flags);
	/* Only two station auth modes are supported here. Fig WMI_AUTH_RSNA_PSK = 11.
	 * Keep ambiguous values unset, never classify a protected peer as open. */
	if ((peer_flags & 4u) != 0u)
		venice_p204_w32_le(fp + 0xacu, 11u);
	else if ((peer_flags & 1u) != 0u && (peer_caps & 0x10u) == 0u)
		venice_p204_w32_le(fp + 0xacu, 1u);
	venice_p204_w32_le(fp + 0x1cu, (uint32_t)peer_caps);
	venice_p204_w32_le(fp + 0x20u, 10u);
	venice_p204_w32_le(fp + 0x28u, 3895u);
	uint32_t eff_nss = (uint32_t)(nss != 0u ? nss : 1u);
	venice_p204_w32_le(fp + 0x34u, eff_nss);
	venice_p204_w32_le(fp + 0xfcu, eff_nss); /* peer_max_tx_nss (amss20 @ 0x1a5bd48 -> wal param 0x7d) */
	venice_p204_w32_le(fp + 0x100u, eff_nss); /* peer_nss/max_rx_nss (qca_cld3 wmi_peer_assoc_cmd_fill_params @ 0xff7c8) */
	venice_p204_w32_le(fp + 0x3cu, phymode);
	venice_p204_w32_le(fp + 0x48u, (uint32_t)num_legacy);
	venice_p204_w32_le(fp + 0x4cu, (uint32_t)num_ht);
	venice_p204_w32_le(fp + 0xb4u, 0xffffffffu); /* puncture_20mhz_bitmap = ~0u */

	uint8_t *q = fp + 0x17cu;
	venice_p204_wmi_tlv_hdr(q, VENICE_P204_WMI_TAG_ARRAY_BYTE, leg_pad);
	q += 4u;
	if (num_legacy != 0u) venice_p204_copy(q, legacy_rates, num_legacy);
	q += leg_pad;

	venice_p204_wmi_tlv_hdr(q, VENICE_P204_WMI_TAG_ARRAY_BYTE, ht_pad);
	q += 4u;
	if (num_ht != 0u) venice_p204_copy(q, ht_rates, num_ht);
	q += ht_pad;

	venice_p204_wmi_tlv_hdr(q, VENICE_P204_WMI_TAG_VHT_RATE_SET, 0x14u);
	q += 0x18u;
	/* Stock Fig BE order (wmi_tlv_defs.h:2820-2829): HE -> MLO -> EHT -> Links -> T2LM. */
	venice_p204_wmi_tlv_hdr(q, VENICE_P204_WMI_TAG_ARRAY_STRUCT, 0u); /* HE */
	q += 4u;
	venice_p204_wmi_tlv_hdr(q, VENICE_P204_WMI_TAG_ARRAY_STRUCT, 0x44u); /* MLO */
	venice_p204_wmi_tlv_hdr(q + 4u, VENICE_P204_WMI_TAG_PEER_ASSOC_MLO, 0x40u);
	q += 0x48u;
	venice_p204_wmi_tlv_hdr(q, VENICE_P204_WMI_TAG_ARRAY_STRUCT, 0u); /* EHT */
	q += 4u;
	venice_p204_wmi_tlv_hdr(q, VENICE_P204_WMI_TAG_ARRAY_STRUCT, 0u); /* Links */
	q += 4u;
	venice_p204_wmi_tlv_hdr(q, VENICE_P204_WMI_TAG_ARRAY_STRUCT, 0u); /* T2LM */
	return venice_p204_wmi_wrap_htc(out, ep, VENICE_P204_WMI_CMD_PEER_ASSOC, tlv_bytes);
}

static inline int32_t
venice_p204_ap_score(uint32_t freq_mhz, int32_t rssi_dbm)
{
	return rssi_dbm + ((freq_mhz >= 5000u && rssi_dbm >= -75) ? 10 : 0);
}

#endif /* VENICE_FIG_P204_H */
