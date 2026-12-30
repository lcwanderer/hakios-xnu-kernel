// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Zero-stack-bloat, rate-limited slow-IO wall-clock split telemetry for
 * /dev/ufs_unixnu_data (threshold >= 20 ms).
 */
#ifndef VENICE_UFS5_SLOW_DIAG_H
#define VENICE_UFS5_SLOW_DIAG_H

#include <stdbool.h>
#include <stdint.h>

#define UFS5_SLOW_IO_THRESH_US   UINT64_C(20000)   /* 20 ms */
#define UFS5_SLOW_BURST_CAP      16u
#define UFS5_SLOW_TOTAL_CAP      64u
#define UFS5_SLOW_RATE_US        UINT64_C(1000000) /* 1 s between non-record emits */

struct ufs5_slow_diag {
	uint32_t slow_cnt;
	uint32_t slow_emitted;
	uint32_t slow_suppressed;
	uint32_t max_busy;
	uint32_t max_sync_inflight;
	uint32_t max_blks;
	uint32_t max_slot;
	uint32_t max_sleeps;
	uint32_t max_polls;
	int      max_rc;
	uint8_t  max_op; /* 'W', 'R', 'S' */
	uint64_t last_emit_us;
	uint64_t logged_max_us;
	uint64_t max_total_us;
	uint64_t max_slot_wait_us;
	uint64_t max_pre_us;
	uint64_t max_hw_dbr_us;
	uint64_t max_post_us;
	uint64_t max_cc_us;
	uint64_t max_lba;
};

static inline bool
ufs5_slow_diag_record(struct ufs5_slow_diag *d, uint64_t now_us,
    char op, uint32_t slot, uint64_t lba, uint32_t blks,
    uint64_t total_us, uint64_t slot_wait_us, uint64_t pre_us,
    uint64_t hw_dbr_us, uint64_t post_us, uint64_t cc_us,
    uint32_t sync_inflight, uint32_t polls, uint32_t sleeps, int rc)
{
	if (!d || (total_us < UFS5_SLOW_IO_THRESH_US && hw_dbr_us < UFS5_SLOW_IO_THRESH_US)) {
		return false;
	}
	(void)__atomic_fetch_add(&d->slow_cnt, 1u, __ATOMIC_RELAXED);

	uint64_t cmp = (total_us > hw_dbr_us) ? total_us : hw_dbr_us;
	uint64_t cur_max = __atomic_load_n(&d->max_total_us, __ATOMIC_RELAXED);
	bool is_new_max = false;
	if (cmp > cur_max && __atomic_exchange_n(&d->max_busy, 1u, __ATOMIC_ACQ_REL) == 0u) {
		if (cmp > __atomic_load_n(&d->max_total_us, __ATOMIC_RELAXED)) {
			__atomic_store_n(&d->max_total_us, cmp, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_slot_wait_us, slot_wait_us, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_pre_us, pre_us, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_hw_dbr_us, hw_dbr_us, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_post_us, post_us, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_cc_us, cc_us, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_sync_inflight, sync_inflight, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_lba, lba, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_blks, blks, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_slot, slot, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_polls, polls, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_sleeps, sleeps, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_rc, rc, __ATOMIC_RELAXED);
			__atomic_store_n(&d->max_op, (uint8_t)op, __ATOMIC_RELAXED);
			is_new_max = true;
		}
		__atomic_store_n(&d->max_busy, 0u, __ATOMIC_RELEASE);
	}

	uint32_t emitted = __atomic_load_n(&d->slow_emitted, __ATOMIC_RELAXED);
	if (emitted >= UFS5_SLOW_TOTAL_CAP) {
		(void)__atomic_fetch_add(&d->slow_suppressed, 1u, __ATOMIC_RELAXED);
		return false;
	}

	bool allow = false;
	if (emitted < UFS5_SLOW_BURST_CAP) {
		uint32_t old_em = emitted;
		while (old_em < UFS5_SLOW_BURST_CAP) {
			if (__atomic_compare_exchange_n(&d->slow_emitted, &old_em, old_em + 1u,
			    false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
				allow = true;
				break;
			}
		}
	}
	if (!allow) {
		uint64_t lmax = __atomic_load_n(&d->logged_max_us, __ATOMIC_RELAXED);
		uint64_t last = __atomic_load_n(&d->last_emit_us, __ATOMIC_RELAXED);
		bool rate_ok = (now_us >= last && (now_us - last) >= UFS5_SLOW_RATE_US);
		bool max_ok = (is_new_max && cmp > lmax);
		if (max_ok) {
			while (cmp > lmax) {
				if (__atomic_compare_exchange_n(&d->logged_max_us, &lmax, cmp,
				    false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
					allow = true;
					break;
				}
			}
		} else if (rate_ok) {
			allow = __atomic_compare_exchange_n(&d->last_emit_us, &last, now_us,
			    false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
		}
		if (!allow) {
			(void)__atomic_fetch_add(&d->slow_suppressed, 1u, __ATOMIC_RELAXED);
			return false;
		}
		uint32_t old_em = __atomic_load_n(&d->slow_emitted, __ATOMIC_RELAXED);
		bool claimed = false;
		while (old_em < UFS5_SLOW_TOTAL_CAP) {
			if (__atomic_compare_exchange_n(&d->slow_emitted, &old_em, old_em + 1u,
			    false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
				claimed = true;
				break;
			}
		}
		if (!claimed) {
			(void)__atomic_fetch_add(&d->slow_suppressed, 1u, __ATOMIC_RELAXED);
			return false;
		}
	}

	uint64_t prev_last = __atomic_load_n(&d->last_emit_us, __ATOMIC_RELAXED);
	while (now_us > prev_last &&
	    !__atomic_compare_exchange_n(&d->last_emit_us, &prev_last, now_us,
	        false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
	uint64_t prev_lmax = __atomic_load_n(&d->logged_max_us, __ATOMIC_RELAXED);
	while (cmp > prev_lmax &&
	    !__atomic_compare_exchange_n(&d->logged_max_us, &prev_lmax, cmp,
	        false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
	return true;
}

#endif /* VENICE_UFS5_SLOW_DIAG_H */
