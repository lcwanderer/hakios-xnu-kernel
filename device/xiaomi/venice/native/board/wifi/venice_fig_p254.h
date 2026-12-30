/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v254 pure helpers:
 *   WMI_INIT wmi_resource_config host_service_flags (+0x110) rx_peer_metadata
 *   version selector and patcher (verified against qca_cld3_fig_v2.ko
 *   init_deinit_prepare_send_init_cmd @ 0x373f0..0x37448,
 *   init_cmd_send_tlv @ 0xeef9c..0xeefc8, wmi_tlv_attach @ 0xfea44 / 0xfee7c,
 *   and amss20.bin 0x01950064..0x019500b4 -> 0x019f5644).
 */
#ifndef VENICE_FIG_P254_H
#define VENICE_FIG_P254_H

#include "venice_fig_p253.h"

#define V254_WMI_SVC_WIRE_RX_PEER_META_EXT  492u /* host 359 */
#define V254_WMI_SVC_WIRE_RX_PEER_META_V2   365u /* host 290 */
#define V254_RSRC_HOST_SVC_OFF              0x110u
#define V254_HSV_PEER_META_CLEAR_MASK       0xe3ffffcfu /* ~(0x30u | (7u << 26)) */

static inline bool
v254_select_rx_peer_meta_ver(bool svc_ext_492, bool svc_v2_365,
    uint32_t dbs_sbs_caps, uint32_t *out_ver, bool *out_is_ext)
{
	if (!out_ver || !out_is_ext) {
		return false;
	}
	*out_ver = 0u;
	*out_is_ext = false;
	if (svc_ext_492) {
		uint32_t ext_ver = (dbs_sbs_caps >> 26) & 7u;
		if (ext_ver == 4u) {
			*out_ver = 4u;
			*out_is_ext = true;
			return true;
		}
	}
	if (svc_v2_365) {
		*out_ver = 2u;
		*out_is_ext = false;
		return true;
	}
	uint32_t base_ver = dbs_sbs_caps & 3u;
	if (base_ver >= 1u && base_ver <= 3u) {
		*out_ver = base_ver;
		*out_is_ext = false;
		return true;
	}
	return false;
}

static inline bool
v254_init_rx_peer_meta(uint8_t *buf, size_t len, uint32_t ver, bool is_ext)
{
	if (!buf || len != 400u || v212_u32(buf + 8u) != 1u ||
	    v212_u32(buf + 12u) != 0x004a001cu || v212_u32(buf + 40u) != 0u ||
	    v212_u32(buf + V212_RSRC) != ((0x4bu << 16) | V212_RLEN)) {
		return false;
	}
	if (is_ext ? (ver != 4u) : (ver < 1u || ver > 3u)) {
		return false;
	}
	uint8_t *p = buf + V212_RSRC + V254_RSRC_HOST_SVC_OFF;
	uint32_t hsv = v212_u32(p);
	hsv &= V254_HSV_PEER_META_CLEAR_MASK;
	hsv |= is_ext ? (ver << 26) : (ver << 4);
	v252_w32(p, hsv);
	return true;
}

#endif /* VENICE_FIG_P254_H */
