/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * 24C69, D93AP. Keep native single-timing mode identity unique. */
#ifndef MFB_VSYNC_OBSERVE_H
#define MFB_VSYNC_OBSERVE_H
#include "mfb_pacing_core.h"

static inline bool
mfb_native_120_target(const struct mfb_pacing_24c69 * p, uint32_t desktop,
    uint32_t pw, uint32_t ph, uint32_t width, uint32_t height)
{
	return desktop == 1u && pw == 1120u && ph == 2436u && width == 1206u && height == 2622u &&
	    p->timing_count == 1u && p->timings[0].id == 1u && p->timings[0].hz == 120u &&
	    p->timings[0].rate_q16 == (120u << 16) && p->vrr.hz == 120u;
}

static inline bool
mfb_pacing_native_mode(struct mfb_pacing_24c69 * p, uint32_t desktop, uint32_t raw,
    uint32_t pw, uint32_t ph, uint32_t width, uint32_t height)
{
	if (raw != MFB_VRR_RANGE || !mfb_native_120_target(p, desktop, pw, ph, width, height)) {
		return false;
	}
	/* On this panel QuartzCore can derive the same VRR key twice if the
	 * single native 120 Hz timing is also above the global VRR floor.
	 * Recompute all published fields together, including media rates. */
	mfb_pacing_compute_24c69(120u, MFB_VRR_FIXED, p);
	return true;
}

/* Per-client. Access only under the existing notification lock. Never hold
 * that lock while printing, and never count an inactive gap as a callback. */
struct mfb_vsync_observation {
	uint64_t start, previous, sum_gap, sum_late, worst_late, missed;
	uint32_t calls, gaps, lt10, early, errors, last_error;
};

static inline void
mfb_vsync_clear(struct mfb_vsync_observation * s)
{
	s->start = 0;
	s->previous = 0;
	s->sum_gap = 0;
	s->sum_late = 0;
	s->worst_late = 0;
	s->missed = 0;
	s->calls = s->gaps = s->lt10 = s->early = s->errors = s->last_error = 0;
}

static inline void
mfb_vsync_pause(struct mfb_vsync_observation * s)
{
	s->previous = 0;
}

static inline bool
mfb_vsync_record(struct mfb_vsync_observation * s, uint64_t entry, uint64_t due,
    uint64_t next_due, uint64_t period, uint64_t ten_ms, uint64_t window, uint32_t result)
{
	if ((s->calls == 0u && s->start == 0u) || entry < s->start || entry < s->previous) {
		mfb_vsync_clear(s);
		s->start = entry;
	}
	if (s->previous != 0u) {
		const uint64_t delta = entry - s->previous;
		s->sum_gap += delta;
		s->gaps++;
		s->lt10 += (delta < ten_ms);
	}
	s->previous = entry;
	s->calls++;
	if (entry >= due) {
		const uint64_t late = entry - due;
		s->sum_late += late;
		if (late > s->worst_late) {
			s->worst_late = late;
		}
	} else {
		s->early++;
	}
	/* Count whole nominal slots skipped by the actual rearm decision.
	 * Do not infer drops from a long delivery gap or from send failures. */
	if (period && next_due > due && (next_due - due) / period > 1u) {
		s->missed += (next_due - due) / period - 1u;
	}
	if (result != 0u) {
		s->errors++;
		s->last_error = result;
	}
	return entry - s->start >= window;
}

static inline void
mfb_vsync_roll(struct mfb_vsync_observation * s, uint64_t entry)
{
	mfb_vsync_clear(s);
	s->start = entry;
	s->previous = entry;
}

static inline uint32_t
mfb_vsync_limit(uint64_t value)
{
	return value > 9999999u ? 9999999u : (uint32_t)value;
}

#define MFB_VSYNC_LOG_CAP 192u
#define MFB_VSYNC_LOG_LIMIT 192u
#define MFB_VSYNC_LOG_FMT "VENICE-VSYNC: c=%u t=%u n=%u g=%u lt10=%u miss=%u dt=%u late=%u/%u early=%u p=%u err=%u rc=%08x\n"
#endif
