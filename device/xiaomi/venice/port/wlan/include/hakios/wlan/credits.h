/* SPDX-License-Identifier: MIT */
/* Host model of the bounded release queue used in the Venice port. */
#ifndef HAKIOS_WLAN_CREDITS_H
#define HAKIOS_WLAN_CREDITS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "release.h"

/* One entry consumes four words. Return an out-of-range distance for
 * misaligned or invalid cursor pairs, so the room check fails closed. */
static inline unsigned
fig_pending(uint32_t hp, uint32_t tp)
{
	if (hp >= FIG_RELEASE_WORDS || tp >= FIG_RELEASE_WORDS || ((hp | tp) & 3u)) {
		return FIG_RELEASE_NENT;
	}
	return ((hp - tp) & FIG_RELEASE_MASK) / 4u;
}

/* A producer always retains one unused slot. Reserve room for the entire
 * pending chain before processing its first entry. */
struct fig_queue {
	uint32_t confirmed, refresh, full, invalid;
};

static inline bool
fig_room(uint32_t head, uint32_t confirmed, uint32_t count)
{
	unsigned used = fig_pending(head, confirmed);
	return count != 0 && count < FIG_RELEASE_NENT && used < FIG_RELEASE_NENT && used + count < FIG_RELEASE_NENT;
}

static inline bool
fig_refresh(struct fig_queue *q, uint32_t head, uint32_t published, uint32_t tail, uint32_t count)
{
	/* A returned credit cannot be for an item from the current, unpublished
     * batch. A stale read moving backwards is rejected in modulo space. */
	if (!q) {
		return false;
	}
	unsigned old = fig_pending(published, q->confirmed);
	unsigned advanced = fig_pending(tail, q->confirmed);
	unsigned local = fig_pending(head, published);
	if (old >= FIG_RELEASE_NENT || local >= FIG_RELEASE_NENT || old + local >= FIG_RELEASE_NENT || advanced > old) {
		if (q->invalid != UINT32_MAX) {
			q->invalid++;
		}
		return false;
	}
	if (q->refresh != UINT32_MAX) {
		q->refresh++;
	}
	q->confirmed = tail;
	if (fig_room(head, tail, count)) {
		return true;
	}
	if (q->full != UINT32_MAX) {
		q->full++;
	}
	return false;
}

#endif
