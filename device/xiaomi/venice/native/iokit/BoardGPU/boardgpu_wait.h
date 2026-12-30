/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Lock-free SC waiter-gated wakeup protocol for BoardGPU v15.
 * Eliminates wasted IOLockLock / IOLockWakeup calls inside GMU2HOST hard-IRQ
 * context and compositor-exit paths whenever no thread is actually sleeping.
 *
 * Ordering (Dekker SC pair, matching boardgpu_retire.h):
 *   Notifier: atomic_fetch_add(seq, 1, SEQ_CST); if (atomic_load(waiters, SEQ_CST) != 0) lock+wake.
 *   Waiter:   lock; atomic_fetch_add(waiters, 1, SEQ_CST); if (atomic_load(seq, SEQ_CST) == seen) sleep;
 *             atomic_fetch_sub(waiters, 1, SEQ_CST); unlock.
 * Either notifier sees waiters > 0 (and waits for sleep to release lock), or
 * waiter sees seq != seen (and skips sleeping). Zero lost wakeups.
 */
#ifndef BOARDGPU_WAIT_H
#define BOARDGPU_WAIT_H

#include <stdbool.h>
#include <stdint.h>

static inline uint64_t
boardgpu_wait_publish(volatile uint64_t *seq)
{
	return __atomic_fetch_add(seq, 1ULL, __ATOMIC_SEQ_CST) + 1ULL;
}

static inline bool
boardgpu_wait_has_waiters(volatile uint32_t *waiters)
{
	return __atomic_load_n(waiters, __ATOMIC_SEQ_CST) != 0u;
}

static inline void
boardgpu_wait_register(volatile uint32_t *waiters)
{
	(void)__atomic_fetch_add(waiters, 1u, __ATOMIC_SEQ_CST);
}

static inline void
boardgpu_wait_unregister(volatile uint32_t *waiters)
{
	(void)__atomic_fetch_sub(waiters, 1u, __ATOMIC_SEQ_CST);
}

static inline bool
boardgpu_wait_seq_unchanged(volatile uint64_t *seq, uint64_t seen)
{
	return __atomic_load_n(seq, __ATOMIC_SEQ_CST) == seen;
}

static inline bool
boardgpu_spare_should_yield(uint32_t page_index, uint32_t yield_chunk,
    uint32_t compositor_waiting)
{
	return yield_chunk != 0u && ((page_index + 1u) % yield_chunk) == 0u &&
	       compositor_waiting != 0u;
}

static inline bool
boardgpu_wait_should_report_hang(uint64_t milliseconds, bool timed_out,
    bool already_reported, bool gpu_ready)
{
	return milliseconds >= 1000ULL && timed_out && !already_reported && gpu_ready;
}

static inline bool
boardgpu_submit_should_report_zero_fence(uint32_t fence,
    bool already_reported, bool gpu_ready)
{
	return fence == 0u && !already_reported && gpu_ready;
}

static inline bool
boardgpu_wait_should_report_hang_epoch(uint64_t ms, bool timed_out,
    bool already_reported, bool gpu_ready,
    uint32_t epoch_before, uint32_t epoch_after)
{
	return ms >= 1000ULL && timed_out && !already_reported && gpu_ready &&
	       (epoch_before == epoch_after);
}

static inline bool
boardgpu_submit_should_report_zero_fence_epoch(uint32_t fence,
    bool already_reported, bool gpu_ready,
    uint32_t epoch_before, uint32_t epoch_after)
{
	return fence == 0u && !already_reported && gpu_ready &&
	       (epoch_before == epoch_after);
}

#endif /* BOARDGPU_WAIT_H */
