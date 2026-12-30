/* SPDX-License-Identifier: APSL-2.0 */
/* Read-only compositor timing. The caller serializes this state with gGPULock. */
#ifndef VENICE_BOARDGPU_COST_H
#define VENICE_BOARDGPU_COST_H
#include <stdint.h>
#include <stdbool.h>

#define BOARDGPU_COST_WINDOW 128u
#define BOARDGPU_COST_THRESHOLD_NS 2000000ull
#define BOARDGPU_COST_LINE "GPU-Q2: f=%u n=%u slow=%u held=%u polls=%u us=%u/%u/%u/%u/%u/%u\n"

struct GPUQueueCost {
	uint64_t setup, lock, shown, prep, ring, tail;
	uint32_t count, slow, held, polls, last;
};

static inline bool
boardgpu_cost_enabled(uint32_t desktop, uint32_t requested)
{
	return desktop == 1u && requested != 0u;
}

/* Record each successful compositor submission once. Only slow ones contribute
 * to the six elapsed time sums. Taking the snapshot resets only diagnostics.
 * The caller computes means and formats the line after releasing gGPULock. */
/* Scalar volatile accesses keep the compiler from emitting SIMD for this
 * kernel-only counter block. Serialization still comes from gGPULock. */
static inline __attribute__((always_inline)) bool
boardgpu_cost_record(volatile struct GPUQueueCost *x, struct GPUQueueCost *report,
    uint64_t threshold, uint32_t fence, uint32_t heldPolls, uint64_t entered,
    uint64_t lockStart, uint64_t acquired, uint64_t began, uint64_t ringStart,
    uint64_t ringEnd, uint64_t end)
{
	if (!threshold || !fence) {
		return false;
	}
	x->count = x->count + 1u;
	if (end - entered >= threshold) {
		x->slow = x->slow + 1u;
		x->held = x->held + (heldPolls != 0u);
		x->polls = x->polls + heldPolls;
		x->setup = x->setup + (lockStart - entered);
		x->lock = x->lock + (acquired - lockStart);
		x->shown = x->shown + (began - acquired);
		x->prep = x->prep + (ringStart - began);
		x->ring = x->ring + (ringEnd - ringStart);
		x->tail = x->tail + (end - ringEnd);
	}
	if (x->count != BOARDGPU_COST_WINDOW) {
		return false;
	}
	x->last = fence;
	report->setup = x->setup;
	x->setup = 0;
	report->lock = x->lock;
	x->lock = 0;
	report->shown = x->shown;
	x->shown = 0;
	report->prep = x->prep;
	x->prep = 0;
	report->ring = x->ring;
	x->ring = 0;
	report->tail = x->tail;
	x->tail = 0;
	report->count = x->count;
	x->count = 0;
	report->slow = x->slow;
	x->slow = 0;
	report->held = x->held;
	x->held = 0;
	report->polls = x->polls;
	x->polls = 0;
	report->last = x->last;
	x->last = 0;
	return true;
}
#endif
