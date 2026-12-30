/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Fig v2 BN untagged STA TX classification. Layer on the v234 descriptor
 * BEFORE cache clean, without changing frame bytes, keys, port state, route,
 * bank selection, queue, cookie, metadata type, alignment or ring handling.
 */
#ifndef VENICE_FIG_BN_TXROUTE_H
#define VENICE_FIG_BN_TXROUTE_H

#include "venice_fig_v234.h"

/* Pure encoding for comparison. vdev + 0x48 selects the DSCP table.
 * Only for encap 2, non-mesh. The vendor profile uses cipher bits in raw
 * mode only. No MMIO or change of installed security policy here. */
static inline bool
venice_bn_sta_ethernet_profile(uint8_t dscp_map_id, uint32_t *out)
{
	if (!out || dscp_map_id > 63u) return false;
	*out = (VENICE_P201_HAL_ENCAP_ETHERNET_8023 << 1) |
	    ((uint32_t)dscp_map_id << 17);
	return true;
}

/* The MAC classifier already permits these four untagged Ethernet II types.
 * The transport classifier uses only the fixed header for unfragmented
 * IPv4/IPv6 TCP/UDP. Never interpret an extension or fragment as a port.
 * It is intentionally separate from protocol validation and port admission. */
static inline uint32_t
venice_bn_sta_netinfo(const uint8_t *eth, uint32_t n, uint16_t et)
{
	if (!eth || n < VENICE_P201_ETH_MIN || n > VENICE_P201_ETH_MAX) return 0u;
	uint32_t v = 1u << 24;
	if (eth[0] & 1u) {
		v |= 1u << 25;
		if (eth[0] == 0xffu && eth[1] == 0xffu && eth[2] == 0xffu &&
		    eth[3] == 0xffu && eth[4] == 0xffu && eth[5] == 0xffu) {
			v |= 1u << 26;
		}
	}
	const uint8_t *ip = eth + 14u;
	uint32_t avail = n - 14u, off, end;
	uint8_t proto;
	if (et == VENICE_P201_ETH_IPV4) {
		if (avail < 20u || (ip[0] >> 4) != 4u) return v;
		off = ((uint32_t)ip[0] & 15u) * 4u;
		end = venice_p201_r16_be(ip + 2u);
		if (off < 20u || end < off || end > avail) return v;
		proto = ip[9];
		if (venice_p201_r16_be(ip + 6u) & 0x3fffu) return v | proto;
	} else if (et == VENICE_P201_ETH_IPV6) {
		if (avail < 40u || (ip[0] >> 4) != 6u) return v;
		off = 40u;
		end = off + venice_p201_r16_be(ip + 4u);
		if (end > avail) return v;
		proto = ip[6];
	} else {
		return v;
	}
	v |= proto;
	if ((proto == 6u && end - off >= 20u) || (proto == 17u && end - off >= 8u)) {
		v |= (uint32_t)venice_p201_r16_be(ip + off + 2u) << 8;
	}
	return v;
}

/* Hook only on a successfully built v234 descriptor. eapol_only=true
 * isolates the pre-DHCP case. tid6=true additionally enables vendor WMM
 * priority for EAPOL. Flags are local build choices, not runtime commands. */
static inline void
venice_bn_sta_tx_classify(uint8_t *desc, const uint8_t *eth, uint32_t n,
    bool eapol_only, bool tid6)
{
	if (!desc || !eth || n < VENICE_P201_ETH_MIN || n > VENICE_P201_ETH_MAX) return;
	uint16_t et = venice_p201_r16_be(eth + 12u);
	bool eapol = et == VENICE_P201_ETH_EAPOL;
	if (!eapol && (eapol_only || (et != VENICE_P201_ETH_IPV4 &&
	    et != VENICE_P201_ETH_IPV6 && et != VENICE_P201_ETH_ARP))) return;
	uint32_t dw4 = venice_p201_r32_le(desc + 0x10u);
	uint32_t dw5 = venice_p201_r32_le(desc + 0x14u);
	uint32_t dw6 = venice_p201_r32_le(desc + 0x18u);
	uint32_t dw11 = venice_p201_r32_le(desc + 0x2cu);
	if (eapol && tid6) {
		dw4 = (dw4 & ~(15u << 16)) | (6u << 16) | (1u << 20);
		venice_p201_w32_le(desc + 0x10u, dw4);
	}
	venice_p201_w32_le(desc + 0x14u, (dw5 & 0xffffu) | ((uint32_t)et << 16));
	venice_p201_w32_le(desc + 0x18u, (dw6 & 0xf8000000u) |
	    venice_bn_sta_netinfo(eth, n, et));
	venice_p201_w32_le(desc + 0x2cu, dw11 | (1u << 9));
}

#endif /* VENICE_FIG_BN_TXROUTE_H */
