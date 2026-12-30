/* SPDX-License-Identifier: MIT */
#ifndef VENICE_CONTROL_FRAME_GATE_H
#define VENICE_CONTROL_FRAME_GATE_H

#include <stdbool.h>
#include <stdint.h>

/* Opt-in, worker-owned DDR-only classifier. Never a CPU/GPU/voltage target.
 * A frame OR touch notification increments dv_frame_count. A 120 Hz stream
 * can repeatedly generate one hint per 8/16 ms poll. Qualify three distinct
 * polls within one 50 ms DCVS period of one another. Use the existing LOAD
 * profile only. A single hint after a gap cannot extend a previous run.
 */
#define DV_FG_GAP_US UINT64_C(50000)
#define DV_FG_HOLD_US UINT64_C(256000) /* exceeds ddr_v3 250 ms down dwell */
struct dv_frame_gate {
    uint64_t last, qualified, promoted;
    unsigned count, extensions, load_calls, idle_calls, rechecks, errors;
    bool enabled, active;
};

static inline void
dv_fg_reset_window(struct dv_frame_gate *g)
{
    g->last = g->qualified = 0;
    g->count = 0;
}

/* CPU phase, turbo, clock limits and GPU cooperation are entirely untouched.
 * When thermal loss cancels an early LOAD, offer one bounded re-check after
 * the existing DDR driver's downvote hysteresis, even if CPU phase is flat. */
static inline bool
dv_fg_request(struct dv_frame_gate *g, uint64_t t, unsigned frames, unsigned phase,
              bool phase_changed, bool cool, unsigned *ddr_phase)
{
    *ddr_phase = phase;
    if (!g->enabled) return phase_changed;
    if (!cool || !t || t < g->last || t < g->qualified || t < g->promoted) {
        dv_fg_reset_window(g);
        if (t < g->promoted) g->promoted = 0;
    } else if (frames) {
        if (!g->last || t - g->last > DV_FG_GAP_US) g->count = 1;
        else if (t != g->last && g->count < 3u) ++g->count;
        g->last = t;
        if (g->count == 3u) g->qualified = t;
    }
    bool lift = phase == 0u && cool && g->qualified && t >= g->qualified &&
                t - g->qualified < DV_FG_HOLD_US;
    bool changed = lift != g->active;
    bool recheck = false;
    if (lift) {
        *ddr_phase = 1u;
        ++g->extensions;
        if (!g->active) g->promoted = t;
    } else if (phase == 2u) {
        g->promoted = 0;
    } else if (!phase && g->promoted && t >= g->promoted && t - g->promoted >= DV_FG_HOLD_US) {
        recheck = !changed && !phase_changed;
        g->promoted = 0;
    }
    if (recheck) ++g->rechecks;
    if (lift && (phase_changed || changed)) ++g->load_calls;
    if (!phase && !lift && (changed || recheck)) ++g->idle_calls;
    g->active = lift;
    return phase_changed || changed || recheck;
}

#endif
