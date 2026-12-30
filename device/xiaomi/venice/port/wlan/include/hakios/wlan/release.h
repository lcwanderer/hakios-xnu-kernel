/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 release-ring geometry and status checks on caller-supplied values. */
#ifndef HAKIOS_WLAN_RELEASE_H
#define HAKIOS_WLAN_RELEASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FIG_RELEASE_NENT 512u
#define FIG_RELEASE_WORDS (FIG_RELEASE_NENT * 4u)
#define FIG_RELEASE_MASK (FIG_RELEASE_WORDS - 1u)

struct fig_release_status {
	bool valid;
	bool en;
	bool init;
	bool base_ok;
	bool sz_ok;
	bool tp_ok;
	uint8_t misc_lo;
	uint16_t avail;
};

static inline struct fig_release_status
fig_release_classify(uint32_t base_lsb, uint32_t base_msb_sz, uint32_t reg0c, uint32_t misc, uint32_t tp_lsb,
    uint32_t want_base_lsb, uint32_t want_msb_sz, uint32_t want_tp_lsb)
{
	struct fig_release_status out = {0};
	if (base_lsb == UINT32_MAX || base_msb_sz == UINT32_MAX || reg0c == UINT32_MAX || misc == UINT32_MAX ||
	    tp_lsb == UINT32_MAX) {
		return out;
	}
	out.valid = true;
	out.en = (misc & 0x40u) != 0u;
	out.init = (misc & 0x80u) != 0u;
	out.base_ok = (base_lsb == want_base_lsb);
	out.sz_ok = ((base_msb_sz & 0x0fffffffu) == (want_msb_sz & 0x0fffffffu));
	out.tp_ok = (tp_lsb == want_tp_lsb);
	out.misc_lo = (uint8_t)(misc & 0x3fu);
	out.avail = (uint16_t)(reg0c >> 16);
	return out;
}

#endif
