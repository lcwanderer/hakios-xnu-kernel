/* SPDX-License-Identifier: MIT */
/*
 * Keep offsets into an immutable array of buffer descriptors for one
 * submission. Pass the descriptor limit and the exact read-only flag
 * used by the caller. Recheck the ownership of each potential writer.
 */
#ifndef _HAKIOS_WRITER_PLAN_H
#define _HAKIOS_WRITER_PLAN_H

#include <stdint.h>

/* Only the repeated check for a write to a displayed buffer uses this index. */
struct WriterPlan {
	uint16_t index[32];
	uint32_t count;
	bool valid, overflow;
};

struct WriterStats {
	uint64_t indexed, overflow, repeats, skipped;
};

static inline bool
writerCandidate(uint32_t flags, uint32_t read_only)
{
	/*
	 * Skip an entry only if its entire flag word says read-only. Retain
	 * unspecified access, tracking bits and read-modify-write operations.
	 */
	return read_only == 0u || flags != read_only;
}

template <class Entry>
static inline void
buildWriterPlan(WriterPlan *plan, const Entry *bos, uint32_t size, uint32_t max_buffers, uint32_t read_only)
{
	plan->count = 0;
	plan->valid = false;
	plan->overflow = false;
	if (!bos || size < 8u || size > max_buffers || size > UINT16_MAX) {
		return;
	}
	for (uint32_t i = 0; i < size; ++i) {
		if (!writerCandidate(bos[i].flags, read_only)) {
			continue;
		}
		if (plan->count >= sizeof(plan->index) / sizeof(plan->index[0])) {
			plan->overflow = true;
			plan->count = 0;
			return;
		}
		plan->index[plan->count++] = (uint16_t)i;
	}
	plan->valid = plan->count != 0u && plan->count < size;
}

#endif
