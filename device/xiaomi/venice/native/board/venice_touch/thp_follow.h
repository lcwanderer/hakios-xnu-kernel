/* SPDX-License-Identifier: MIT
 * v55: Tightened start-of-drag responsiveness with wider dt_us continuity
 * window (3000..25000 us) and 1.75 px lag margin while preserving stationary
 * jitter rejection. Pure integer, normalized coordinates. */
#ifndef VENICE_THP_FOLLOW_H
#define VENICE_THP_FOLLOW_H
#include "thp_v33.h"

struct thp_follow_axis {
    int32_t prev;
    int32_t step;
    uint32_t corrections;
};

static inline void
thp_follow_begin(struct thp_follow_axis *hist, int32_t norm)
{
    hist->prev = norm;
    hist->step = 0;
}

static inline int32_t
thp_follow_move(struct thp_follow_axis *hist, struct thp_v33_euro_state *st,
                int32_t raw, uint64_t dt_us, uint32_t span, bool allow)
{
    const bool initialized = st->init;
    const int32_t filtered = thp_v33_one_euro_step(st, raw, dt_us);
    if (!allow || !initialized || dt_us < 3000u || dt_us > 25000u ||
        (span != 1120u && span != 2436u)) {
        thp_follow_begin(hist, raw);
        return filtered;
    }
    const int32_t step = raw - hist->prev;
    const int32_t last = hist->step;
    hist->prev = raw;
    hist->step = step;
    /* Require two >=2px steps in the same direction. Reject sudden outliers,
     * reversals, and stationary +/-1px jitter. Keep 1.75px of filtering. */
    const int32_t min_step = (int32_t)(2u * 65535u / span);
    const int32_t residual = raw - filtered;
    const int32_t sign = step < 0 ? -1 : 1;
    if (step * sign < min_step || last * sign < min_step ||
        step * sign > 4 * last * sign + min_step) return filtered;
    const int32_t excess = residual * sign - (int32_t)(7u * 65535u / (4u * span));
    if (excess < 2) return filtered;
    hist->corrections++;
    /* Interpolate toward this sample. Never extrapolate. Keep state at the
     * resulting position to avoid stepping backwards on the next sample. */
    st->x_q16 = filtered + sign * ((3 * excess) / 4);
    return st->x_q16;
}
#endif
