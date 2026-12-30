/* SPDX-License-Identifier: MIT */
/*
 * Screen out ineligible front buffers before looking up a surface. A slot
 * holds a cookie, an opaque surface pointer and a buffer index. Here a
 * buffer index of -1 denotes direct scanout.
 */
#ifndef _HAKIOS_SURFACE_GUARD_H
#define _HAKIOS_SURFACE_GUARD_H

#include "pressure.h"

/*
 * The caller holds the display lock. This filter may only reject. It never
 * dereferences a slot pointer. A pass still needs the full ownership check.
 */
template <class Slots, class Surface>
static inline unsigned
holdPreflight(uint32_t requested, uint32_t last, const Surface *front, const Slots &slots)
{
	if (last != requested) {
		return 1u;
	}
	bool seen = false;
	for (const auto &slot : slots) {
		if (!slot.cookie) {
			continue;
		}
		if (seen || !slot.surface || slot.buf != -1) {
			return 2u;
		}
		if (front && front != slot.surface) {
			return 1u;
		}
		seen = true;
	}
	return seen ? 0u : 2u;
}

/*
 * Reserve the next admission only. No existing frame or fence is discarded.
 * Existing pressureStep() controls relief, pauses, and the regular six-frame path.
 */
static inline bool
guardPressure(MfbDepth *d, bool enabled, bool direct, uint32_t start, uint32_t end, unsigned queued, uint64_t waitUs)
{
	if (!enabled || !direct || !start || !end || start == end || queued != 2u || d->active || !waitUs || waitUs >= 50000u) {
		return false;
	}
	d->heavy = d->relief = 0u;
	d->active = 1u;
	++d->entered;
	return true;
}

#endif
