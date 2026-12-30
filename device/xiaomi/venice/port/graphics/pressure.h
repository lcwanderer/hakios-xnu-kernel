/* SPDX-License-Identifier: MIT */
/*
 * Bound admitted display work, without changing the number of backing
 * buffers. Producers waiting for a slot are counted separately.
 */
#ifndef _HAKIOS_PRESSURE_H
#define _HAKIOS_PRESSURE_H

#include "depth.h"

/*
 * Called under the queue lock. Mode 2 limits admitted requests,
 * never physical buffers, command buffers, or the order in which swaps retire.
 */
static inline bool
pressureEligible(unsigned mode, unsigned async, unsigned configured, unsigned hz)
{
	return (mode == 1u || mode == 2u) && mfb_depth_eligible(1u, async, configured, hz);
}

static inline unsigned
pressureLimit(const MfbDepth *s, unsigned mode, unsigned configured)
{
	if (mode == 2u && s->active && configured == 3u) {
		return 1u;
	}
	return mfb_depth_target(s, configured);
}

static inline void
pressureStep(MfbDepth *s, unsigned mode, unsigned occupied, unsigned blocked, uint64_t waitUs)
{
	if (mode == 2u) {
		/* Restore queue capacity on a stall or when no one is waiting. */
		if (waitUs >= 50000u || occupied == 0u || (occupied == 1u && !blocked)) {
			mfb_depth_clear(s);
			return;
		}
		if (s->active && occupied == 1u && blocked) {
			/* The producer is waiting for admission. */
			s->relief = waitUs < 12500u ? s->relief + 1u : 0u;
			if (s->relief >= 6u) {
				mfb_depth_clear(s);
			}
			return;
		}
	}
	mfb_depth_sample(s, occupied, waitUs);
}

/*
 * Classify why a front buffer could not be preserved. The first failure
 * takes precedence. The result is diagnostic only.
 */
static inline unsigned
pressureReason(bool frontMismatch, bool readsChanged, bool markChanged, bool readers)
{
	if (frontMismatch) {
		return 0;
	}
	if (readsChanged) {
		return 1;
	}
	if (markChanged) {
		return 2;
	}
	if (readers) {
		return 3;
	}
	return 4;
}

#endif
