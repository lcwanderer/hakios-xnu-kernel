/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 ordinary station transport and receive metadata selection. */
#ifndef HAKIOS_WLAN_STA_H
#define HAKIOS_WLAN_STA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wire.h"

#define FIG_STA_MIN 14u
#define FIG_STA_MAX 1514u
#define FIG_STA_IPV4 0x0800u
#define FIG_STA_ARP 0x0806u
#define FIG_STA_IPV6 0x86ddu
#define FIG_STA_DESC_BYTES 64u

/* Fragments and extension headers must never be interpreted as ports.
 * Only fixed TCP and UDP headers contribute the destination port. */
static inline uint32_t
fig_sta_netinfo(const uint8_t *eth, uint32_t n, uint16_t et)
{
	if (!eth || n < FIG_STA_MIN || n > FIG_STA_MAX) {
		return 0u;
	}
	uint32_t v = 1u << 24;
	if (eth[0] & 1u) {
		v |= 1u << 25;
		if (eth[0] == 0xffu && eth[1] == 0xffu && eth[2] == 0xffu && eth[3] == 0xffu && eth[4] == 0xffu &&
		    eth[5] == 0xffu) {
			v |= 1u << 26;
		}
	}
	const uint8_t *ip = eth + 14u;
	uint32_t avail = n - 14u, off, end;
	uint8_t proto;
	if (et == FIG_STA_IPV4) {
		if (avail < 20u || (ip[0] >> 4) != 4u) {
			return v;
		}
		off = ((uint32_t)ip[0] & 15u) * 4u;
		end = fig_r16_be(ip + 2u);
		if (off < 20u || end < off || end > avail) {
			return v;
		}
		proto = ip[9];
		if (fig_r16_be(ip + 6u) & 0x3fffu) {
			return v | proto;
		}
	} else if (et == FIG_STA_IPV6) {
		if (avail < 40u || (ip[0] >> 4) != 6u) {
			return v;
		}
		off = 40u;
		end = off + fig_r16_be(ip + 4u);
		if (end > avail) {
			return v;
		}
		proto = ip[6];
	} else {
		return v;
	}
	v |= proto;
	if ((proto == 6u && end - off >= 20u) || (proto == 17u && end - off >= 8u)) {
		v |= (uint32_t)fig_r16_be(ip + off + 2u) << 8;
	}
	return v;
}

/* Classify only ordinary untagged traffic that the caller already accepted.
 * Preserve the low half of word 5 and unrelated flags in words 6 and 11. */
static inline bool
fig_sta_classify(uint8_t *desc, size_t bytes, const uint8_t *eth, size_t n)
{
	if (!desc || bytes != FIG_STA_DESC_BYTES || !eth || n < FIG_STA_MIN || n > FIG_STA_MAX) {
		return false;
	}
	uint16_t et = fig_r16_be(eth + 12u);
	if (et != FIG_STA_IPV4 && et != FIG_STA_IPV6 && et != FIG_STA_ARP) {
		return false;
	}
	uint32_t dw5 = fig_r32_le(desc + 20);
	uint32_t dw6 = fig_r32_le(desc + 24);
	uint32_t dw11 = fig_r32_le(desc + 44);
	fig_w32_le(desc + 20, (dw5 & 0xffffu) | ((uint32_t)et << 16));
	fig_w32_le(desc + 24, (dw6 & 0xf8000000u) | fig_sta_netinfo(eth, (uint32_t)n, et));
	fig_w32_le(desc + 44, dw11 | (1u << 9));
	return true;
}

/* Check the descriptor owner before changing the address-selection field. */
static inline bool
fig_sta_select_address(uint8_t *desc, size_t bytes, uint32_t expected_vdev)
{
	if (!desc || bytes != FIG_STA_DESC_BYTES || expected_vdev >= 6u) {
		return false;
	}
	if (((fig_r32_le(desc + 8u) >> 7) & 0xffu) != expected_vdev) {
		return false;
	}
	uint32_t dw4 = fig_r32_le(desc + 16u);
	dw4 = (dw4 & ~(3u << 21u)) | (2u << 21u);
	fig_w32_le(desc + 16u, dw4);
	return true;
}

/* Only consume an index supplied for this station and this association.
 * Explicit per-transmission classification always has priority. */
static inline bool
fig_sta_apply_index(uint8_t *desc, size_t bytes, uint32_t expected_vdev, bool current, uint8_t index)
{
	if (!current || !desc || bytes != FIG_STA_DESC_BYTES || expected_vdev >= 6u ||
	    ((fig_r32_le(desc + 8u) >> 7) & 0xffu) != expected_vdev || desc[16] != 0u) {
		return false;
	}
	desc[16] = index;
	return true;
}

/* The caller supplies already negotiated capabilities. */
static inline bool
fig_sta_rx_metadata(bool extended, bool version_two, uint32_t dbs_sbs_caps, uint32_t *out_ver, bool *out_is_ext)
{
	if (!out_ver || !out_is_ext) {
		return false;
	}
	*out_ver = 0u;
	*out_is_ext = false;
	if (extended) {
		uint32_t ext_ver = (dbs_sbs_caps >> 26) & 7u;
		if (ext_ver == 4u) {
			*out_ver = 4u;
			*out_is_ext = true;
			return true;
		}
	}
	if (version_two) {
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

#endif
