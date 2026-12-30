/* SPDX-License-Identifier: APSL-2.0 */
// One presenter, one capture per boot. No content, addresses, client IDs or surface IDs.
#ifndef MFB_COST_H
#define MFB_COST_H
#include <stdint.h>

struct MfbCostSlot {
    uint64_t arrival, gap, queued;
};
struct MfbCostSample {
    uint64_t shown;
    uint32_t seq, fence, interval, callback, enqueue, dispatch, prep, wait, runtime;
    uint32_t pace, compose, publish, first_cpu, last_cpu;
};
enum { MFB_COST_PRE=32, MFB_COST_MAX=128 };
struct MfbCostRing {
    MfbCostSample samples[MFB_COST_MAX];
    uint32_t base, count, sent;
    bool fired;
};
static inline uint32_t mfb_cost_delta(uint64_t us)
{
    return us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}
// Only single, fresh, directly scanned out surfaces with a stable nonzero write mark
// can be joined to a submitted command buffer. Other rows still carry all timings.
static inline uint32_t mfb_cost_fence(bool singleFresh, bool direct, bool ready,
    uint32_t before, uint32_t after, uint32_t publish)
{
    return singleFresh && direct && ready && before && before == after && after == publish ? before : 0;
}
static inline bool mfb_cost_push(MfbCostRing *r, uint32_t mode, const MfbCostSample *s)
{
    if (!mode || r->count == MFB_COST_MAX) return false;
    if (!r->fired) {
        // Fixed uptime aperture (>1 second), or a transition after a fast stretch.
        if (mode > 1) {
            if (s->shown < (uint64_t)mode * 1000000ull) return false;
            r->fired = true;
        } else if (r->count == MFB_COST_PRE) {
            if (s->interval >= 35000 && s->interval < 90000) {
                unsigned fast=0;
                for (unsigned i=0; i<MFB_COST_PRE; ++i) {
                    const MfbCostSample &p = r->samples[(r->base+i)%MFB_COST_MAX];
                    fast += p.interval > 0 && p.interval < 18000;
                }
                r->fired = fast >= 24;
            }
            if (!r->fired) {
                r->base = (r->base+1)%MFB_COST_MAX;
                --r->count;
            }
        }
    }
    r->samples[(r->base+r->count)%MFB_COST_MAX] = *s;
    return ++r->count == MFB_COST_MAX;
}
static inline const MfbCostSample *mfb_cost_next(MfbCostRing *r)
{
    if (r->count != MFB_COST_MAX || r->sent >= MFB_COST_MAX) return nullptr;
    return &r->samples[(r->base+r->sent++)%MFB_COST_MAX];
}
#endif
