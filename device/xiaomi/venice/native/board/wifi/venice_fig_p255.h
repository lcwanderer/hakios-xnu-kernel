/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v255 pure helpers:
 *   1. Expanded 512-entry SW2WBM_RELEASE ring constants (8 KiB at 0x15000..0x16fff,
 *      4 KiB clear of OFF_LINK_DESCS at 0x18000).
 *   2. Pure SW2WBM_R0 (0x00a3424c) status classifier returning booleans and
 *      small fields only (zero raw addresses, registers, or secrets).
 */
#ifndef VENICE_FIG_P255_H
#define VENICE_FIG_P255_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_P255_SW2WBM_NENT   512u
#define VENICE_P255_SW2WBM_WORDS  (VENICE_P255_SW2WBM_NENT * 4u) /* 2048 */
#define VENICE_P255_SW2WBM_MASK   (VENICE_P255_SW2WBM_WORDS - 1u) /* 2047 */

struct fig255_sw_diag {
	bool     valid;
	bool     en;
	bool     init;
	bool     base_ok;
	bool     sz_ok;
	bool     tp_ok;
	uint8_t  misc_lo;
	uint16_t avail;
};

static inline struct fig255_sw_diag
fig255_sw_classify(uint32_t base_lsb, uint32_t base_msb_sz, uint32_t reg0c,
    uint32_t misc, uint32_t tp_lsb, uint32_t want_base_lsb,
    uint32_t want_msb_sz, uint32_t want_tp_lsb)
{
	struct fig255_sw_diag out = {0};
	if (base_lsb == UINT32_MAX || base_msb_sz == UINT32_MAX ||
	    reg0c == UINT32_MAX || misc == UINT32_MAX || tp_lsb == UINT32_MAX) {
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

#endif /* VENICE_FIG_P255_H */
