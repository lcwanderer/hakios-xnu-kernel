// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure freestanding slot-0 ordering/guard predicates for venice-data-live-v27.
 * Zero libc, zero FP/SIMD, struct ufs5_hc ABI remains 100% frozen.
 */
#ifndef HAKIOS_UFS5_AB_ORDER_H
#define HAKIOS_UFS5_AB_ORDER_H

#include <stdbool.h>
#include <stdint.h>

enum ufs5_ab_init_phase {
	UFS5_AB_PHASE_HC_READY = 1u,
	UFS5_AB_PHASE_AB_INIT = 2u,
	UFS5_AB_PHASE_LOG_THREAD = 3u,
};

static inline bool
ufs5_ab_init_order_ok(uint32_t ab_init_phase, uint32_t log_thread_phase)
{
	return ab_init_phase >= UFS5_AB_PHASE_HC_READY &&
	    ab_init_phase < log_thread_phase;
}

static inline bool
ufs5_ab_quiesce_slot0_safe(bool switched_in, bool mtx_locked, uint32_t slot_inuse_mask)
{
	return switched_in && mtx_locked && slot_inuse_mask == 0u;
}

/* Cross-LUN atomic commit invariant: ZERO flash writes may occur on either LUN 4
 * or LUN 0 until BOTH LUNs have been read, validated, and transformed in RAM,
 * and bBootLunEn is confirmed to be Slot A (1). */
static inline bool
ufs5_ab_cross_lun_commit_ready(bool lun4_staged_ok, bool lun0_staged_ok, uint32_t blun_before)
{
	return lun4_staged_ok && lun0_staged_ok && blun_before == 1u;
}

#endif /* HAKIOS_UFS5_AB_ORDER_H */
