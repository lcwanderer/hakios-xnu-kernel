/* SPDX-License-Identifier: MIT */
/*
 * Admission to a display queue. Six consecutive waits of two periods at
 * 120 Hz are a sign of a backlog. Use a separate, lower threshold for relief.
 * All times passed to these routines are in microseconds.
 */
#ifndef _HAKIOS_DEPTH_H
#define _HAKIOS_DEPTH_H

#include <stdint.h>

/*
 * Each display owns its state. Serialize changes with its queue lock.
 * The physical slots and the ordering of accepted requests never change.
 */
struct MfbDepth {
	uint32_t active, heavy, relief, shallow, entered, exited;
};

static inline bool
mfb_depth_eligible(uint32_t enabled, uint32_t asynchronous, unsigned configured, unsigned hz)
{
	return enabled == 1u && asynchronous != 0u && configured == 3u && hz == 120u;
}

static inline unsigned
mfb_depth_target(const MfbDepth *d, unsigned configured)
{
	return d->active && configured == 3u ? 2u : configured;
}

static inline void
mfb_depth_clear(MfbDepth *d)
{
	d->exited += d->active;
	d->active = d->heavy = d->relief = 0u;
}

static inline void
mfb_depth_sample(MfbDepth *d, unsigned occupied, uint64_t waitUs)
{
	/*
	 * A full queue and a two-period wait for six frames are required.
	 * A pause or an empty waiting list immediately resets the detector.
	 */
	if (occupied < 2u || waitUs >= 90000u) {
		mfb_depth_clear(d);
	} else if (!d->active) {
		if (occupied == 3u && waitUs >= 16667u) {
			if (++d->heavy >= 6u) {
				d->active = 1u;
				d->entered++;
				d->heavy = 0u;
			}
		} else {
			d->heavy = 0u;
		}
	} else {
		d->relief = waitUs < 12500u ? d->relief + 1u : 0u;
		if (d->relief >= 6u) {
			mfb_depth_clear(d);
		}
	}
}

/*
 * Classification is independent of whether the new admission policy is on.
 * Only an unambiguous mark can be paired with a command in the existing trace.
 */
static inline unsigned
mfb_depth_reason(bool one, bool direct, bool ready, uint32_t start, uint32_t end, uint32_t publish)
{
	if (!one || !direct || !ready || !start) {
		return 1u;
	}
	if (start != end) {
		return 2u;
	}
	if (end != publish) {
		return 3u;
	}
	return 0u;
}

#endif
