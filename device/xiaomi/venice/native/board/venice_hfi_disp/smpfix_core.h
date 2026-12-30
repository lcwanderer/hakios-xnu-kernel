// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Shared SMP teardown, lock-guard, and code-signing bitmap primitives for
 * Stage 2 M261DB / 24B119 (compiled into kernel objects & host tests).
 */
#ifndef STAGE2_SMPFIX_CORE_H
#define STAGE2_SMPFIX_CORE_H

#include <stdbool.h>
#include <stdint.h>

enum smpfix_clean_return_action {
	SMPFIX_RET_DISPATCH_XCALL = 1, /* non-boot CPU: xcall boot_cpu & park */
	SMPFIX_RET_PARK_SECONDARY = 2, /* non-boot CPU: secondary lost race, park for STOP */
	SMPFIX_RET_BOOT_FINISH    = 3, /* boot_cpu: run psci_smp_stop_others -> quiesce -> jump */
	SMPFIX_RET_BOOT_REENTER   = 4, /* boot_cpu: re-entrant emergency jump */
};

/*
 * Decide what loader_return() must do when venice_clean_return_enabled() is active.
 * Guarantees loader_jump(0, 0) is NEVER called on an arbitrary secondary CPU.
 */
static inline enum smpfix_clean_return_action
smpfix_route_clean_return(bool is_boot_cpu, uint32_t *once_flag)
{
	uint32_t expected = 0u;

	if (__atomic_compare_exchange_n(once_flag, &expected, 1u, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return is_boot_cpu ? SMPFIX_RET_BOOT_FINISH : SMPFIX_RET_DISPATCH_XCALL;
	}
	return is_boot_cpu ? SMPFIX_RET_BOOT_REENTER : SMPFIX_RET_PARK_SECONDARY;
}

/*
 * Atomic once-guard for single-execution hardware teardown (e.g. ufs5_xnu_quiesce).
 * Returns true strictly for the winning caller.
 */
static inline bool
smpfix_acquire_once(uint32_t *flag)
{
	return __atomic_exchange_n(flag, 1u, __ATOMIC_ACQ_REL) == 0u;
}

/*
 * Bounded trylock helper for quiesce paths that may execute both while SMP is
 * active (waiting for in-flight I/O) and after psci_smp_stop_others() (where a
 * halted CPU could leave a lock held and unbounded blocking would deadlock).
 */
typedef bool (*smpfix_trylock_fn)(void *ctx);
typedef void (*smpfix_delay_fn)(uint32_t us, void *ctx);

static inline bool
smpfix_bounded_trylock(smpfix_trylock_fn try_fn, void *lock_ctx,
    smpfix_delay_fn delay_fn, void *delay_ctx, uint32_t max_tries, uint32_t delay_us)
{
	if (try_fn == 0) {
		return false;
	}
	for (uint32_t i = 0u; i < max_tries; i++) {
		if (try_fn(lock_ctx)) {
			return true;
		}
		if (delay_fn != 0 && i + 1u < max_tries) {
			delay_fn(delay_us, delay_ctx);
		}
	}
	return false;
}

/*
 * Code-signing validation bitmap byte bounds + atomic bit ops.
 * Fixes the off-by-one (byte > size -> byte >= size) and non-atomic byte RMW.
 */
enum smpfix_cs_op {
	SMPFIX_CS_SET   = 1,
	SMPFIX_CS_CLEAR = 2,
	SMPFIX_CS_CHECK = 3,
};

static inline int
smpfix_cs_bitmap_op(volatile unsigned char *bitmap, uint64_t bitmap_size,
    uint64_t page_index, int optype, bool *out_set)
{
	uint64_t byte = page_index >> 3;
	unsigned char mask = (unsigned char)(1u << (page_index & 7u));

	if (bitmap == 0 || bitmap_size == 0u || byte >= bitmap_size) {
		return -1; /* EINVAL / KERN_INVALID_ARGUMENT */
	}
	if (optype == SMPFIX_CS_SET) {
		(void)__atomic_fetch_or(&bitmap[byte], mask, __ATOMIC_RELAXED);
		if (out_set != 0) {
			*out_set = true;
		}
		return 0;
	}
	if (optype == SMPFIX_CS_CLEAR) {
		(void)__atomic_fetch_and(&bitmap[byte], (unsigned char)~mask, __ATOMIC_RELAXED);
		if (out_set != 0) {
			*out_set = false;
		}
		return 0;
	}
	if (optype == SMPFIX_CS_CHECK) {
		unsigned char v = __atomic_load_n(&bitmap[byte], __ATOMIC_RELAXED);
		if (out_set != 0) {
			*out_set = (v & mask) != 0u;
		}
		return 0;
	}
	return -1;
}

#endif /* STAGE2_SMPFIX_CORE_H */
