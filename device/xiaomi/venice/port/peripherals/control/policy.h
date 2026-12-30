/* SPDX-License-Identifier: MIT */
#ifndef VENICE_CONTROL_POLICY_H
#define VENICE_CONTROL_POLICY_H

#include "levels.h"
#include "memory.h"
#include "frame_gate.h"

/* One owner serializes observations. No firmware access. The reported
 * levels are requested indices, with the fastest level numbered zero. */
struct venice_sample {
    uint64_t time_us;
    unsigned busy[3];
    unsigned frames;
    int temperature_dc;
    bool touch_edge;
    bool finger;
};

struct venice_control {
    struct dv_frame_gate gate;
    uint64_t now, last_work, last_prime;
    uint64_t turbo_start, turbo_cool_until;
    unsigned phase;
    bool turbo_active;
};

struct venice_target {
    unsigned level[3];
    unsigned phase;
    unsigned ddr_phase;
    bool turbo;
    bool ddr_request;
};

static inline uint64_t venice_cool_until(uint64_t t)
{
    return t > UINT64_MAX - dv2_turbo_cooldown_us ?
        UINT64_MAX : t + dv2_turbo_cooldown_us;
}

/* Active samples only. Pulse and finger are already debounced by the caller.
 * The device worker additionally applies firmware limits and dwell times. */
static inline bool venice_targets(struct venice_control *c,
                                  const struct venice_sample *s,
                                  struct venice_target *target)
{
    if (!c || !s || !target || s->time_us <= c->now)
        return false;
    const uint64_t t = s->time_us;
    unsigned peak = 0;
    for (unsigned d = 0; d < 3; ++d) {
        if (s->busy[d] > 100)
            return false;
        if (s->busy[d] > peak)
            peak = s->busy[d];
    }
    const int temp = s->temperature_dc;
    const bool cool = temp >= 0 && temp < dv2_heat1_dc;
    const bool hot = temp < 0 || temp >= dv2_heat2_dc;
    const bool pulse = s->touch_edge;
    if (s->finger || pulse || s->frames >= 2 || peak >= 60)
        c->last_work = t;
    if (s->busy[0] >= 4 || pulse)
        c->last_prime = t;
    const bool working = c->last_work && t - c->last_work < 160000;
    const bool prime = c->last_prime && t - c->last_prime < 96000;
    const bool demand = pulse || (working && peak >= 90);
    const bool want = cool && temp < dv2_turbo_max_dc && demand &&
        t >= c->turbo_cool_until && t != UINT64_MAX;
    if (c->turbo_active && (!want || t - c->turbo_start >= dv2_turbo_budget_us)) {
        c->turbo_active = false;
        c->turbo_cool_until = venice_cool_until(t);
    } else if (!c->turbo_active && want) {
        c->turbo_start = t;
        c->turbo_active = true;
    }

    for (unsigned d = 0; d < 3; ++d) {
        unsigned level = dv2_load_idx(d, s->busy[d], pulse, s->finger, prime, s->frames);
        if (hot)
            level = dv_cool[d];
        else if (!cool && level < dv2_heat1_cap[d])
            level = dv2_heat1_cap[d];
        else if (c->turbo_active && (pulse || s->busy[d] >= 90))
            level = d == 0 && !pulse && s->busy[d] < 95 ? dv2_burst_alt0 : dv2_peak[d];
        target->level[d] = level;
    }
    unsigned phase = hot ? VENICE_DDR_IDLE :
        (pulse && cool) ? VENICE_DDR_TOUCH :
        working ? VENICE_DDR_LOAD : VENICE_DDR_IDLE;
    target->ddr_request = dv_fg_request(&c->gate, t, s->frames, phase,
        !c->now || c->phase != phase, cool && temp < dv2_turbo_max_dc, &target->ddr_phase);
    target->phase = c->phase = phase;
    target->turbo = c->turbo_active;
    c->now = t;
    return true;
}

/* Standalone version of the acknowledged DDR phase cache. Targets and
 * paths must be stable for a session. A held request is never cached.
 * Time is in microseconds. The caller acknowledges each issued plan once. */
struct venice_vote_cache {
    uint64_t now, raised;
    unsigned applied, rank, requested;
    bool pending, closed;
};
enum venice_vote_result {
    VENICE_VOTE_INVALID, VENICE_VOTE_DUPLICATE, VENICE_VOTE_HOLD,
    VENICE_VOTE_SUBMIT, VENICE_VOTE_CLOSED
};

static inline enum venice_vote_result
venice_vote_plan(struct venice_vote_cache *c, uint64_t t, unsigned phase)
{
    if (!c || !t || t < c->now || phase > VENICE_DDR_AUDIO_SAFE)
        return VENICE_VOTE_INVALID;
    if (phase == VENICE_DDR_EXIT || c->closed) {
        c->closed = true;
        c->pending = false;
        c->applied = 0;
        return VENICE_VOTE_CLOSED;
    }
    if (c->pending)
        return VENICE_VOTE_INVALID;
    c->now = t;
    if (c->applied == phase + 1)
        return VENICE_VOTE_DUPLICATE;
    uint32_t ddr, llcc, pct;
    unsigned rank;
    ddr_phase_profile(phase, &ddr, &llcc, &pct, &rank);
    if (rank < c->rank && phase <= VENICE_DDR_TOUCH &&
        c->raised && t - c->raised < 250000)
        return VENICE_VOTE_HOLD;
    c->applied = 0;
    c->requested = phase;
    c->pending = true;
    return VENICE_VOTE_SUBMIT;
}

static inline bool venice_vote_finish(struct venice_vote_cache *c, bool applied)
{
    if (!c || !c->pending || c->closed)
        return false;
    c->pending = false;
    if (applied) {
        uint32_t ddr, llcc, pct;
        unsigned rank;
        ddr_phase_profile(c->requested, &ddr, &llcc, &pct, &rank);
        if (rank > c->rank)
            c->raised = c->now;
        c->rank = rank;
        c->applied = c->requested + 1;
    }
    return true;
}
#endif
