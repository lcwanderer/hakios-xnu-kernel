/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Offline Fig v2 BN comparison. Metadata only, no packet access, no I/O.
 * Apply to a successful v237 untagged linear STA descriptor after the
 * classifier, before cache clean, only when using the ordinary interface.
 * Not for exception, TDLS, OCB, multipass, monitor, mesh, or raw TX.
 */
#ifndef VENICE_FIG_ROUTE_NEXT_H
#define VENICE_FIG_ROUTE_NEXT_H
#include "venice_fig_p201.h"

enum vroute_delta {
	VROUTE_ORDINARY,  /* clear the unconditional type-based route */
	VROUTE_CRITICAL,  /* mark critical without changing TID */
	VROUTE_TID6       /* default queue selection only */
};

/* The caller must attest that there is no higher-layer request for FW TX.
 * Decline nonmatching inputs untouched. A no-op must never be used to
 * accept a transmission, install credentials, or open a controlled port. */
static inline bool
vroute_plain_sta(uint8_t *d, size_t bytes, bool ordinary,
    uint32_t expected_vdev, enum vroute_delta delta)
{
	if (!ordinary || !d || bytes != 64u || expected_vdev >= 6u) return false;
	uint32_t d2 = venice_p201_r32_le(d+8);
	uint32_t d4 = venice_p201_r32_le(d+16);
	uint32_t d11 = venice_p201_r32_le(d+44);
	uint32_t d13 = venice_p201_r32_le(d+52);
	if ((d2 & 1u) != 0u || ((d2>>7)&255u)!=expected_vdev ||
	    (venice_p201_r32_le(d+12)>>25)!=0u ||
	    (venice_p201_r32_le(d+20)>>16)!=VENICE_P201_ETH_EAPOL ||
	    venice_p201_r32_le(d+24)!=0x01000000u ||
	    (d11 & 0x00000e00u)!=0x00000200u ||
	    (d13 & ~0x0c00u)!=(1u | (expected_vdev<<2))) return false;
	switch (delta) {
	case VROUTE_ORDINARY:
		if (!(d2 & (1u<<29))) return false;
		venice_p201_w32_le(d+8,d2 & ~(1u<<29));
		return true;
	case VROUTE_CRITICAL:
		if ((d4 & 0xff00u) || (d11 & 0xc000u)) return false;
		venice_p201_w32_le(d+16,d4 | 0x6800u);
		venice_p201_w32_le(d+44,d11 | 0xc000u);
		return true;
	case VROUTE_TID6:
		if ((d4 & 0x001f0000u) != 0x00170000u) return false;
		venice_p201_w32_le(d+16,(d4 & ~0x000f0000u) | 0x00060000u);
		return true;
	}
	return false;
}
#endif
