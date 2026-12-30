/* SPDX-License-Identifier: APSL-2.0 */
#ifndef MFB_PRESSURE_H
#define MFB_PRESSURE_H
#include "depth.h"
// Called only under fSwapLock. Mode 2 limits already ACCEPTED display requests,
// never physical buffers, command buffers, or the order in which swaps retire.
static inline bool pressureEligible(unsigned mode, unsigned async, unsigned configured, unsigned hz)
{
    return (mode==1u || mode==2u) && mfb_depth_eligible(1u,async,configured,hz);
}
static inline unsigned pressureLimit(const MfbDepth *s,unsigned mode,unsigned configured)
{
    if (mode==2u && s->active && configured==3u) return 1u;
    return mfb_depth_target(s,configured);
}
static inline void pressureStep(MfbDepth *s,unsigned mode,unsigned occupied,
                                unsigned blocked,uint64_t waitUs)
{
    if (mode==2u) {
        // Do not extend a deep stall; restore headroom when no one is waiting.
        if (waitUs>=50000u || occupied==0u || (occupied==1u && !blocked)) {
            mfb_depth_clear(s);
            return;
        }
        if (s->active && occupied==1u && blocked) {
            // The blocked caller is upstream, not part of the accepted queue.
            s->relief = waitUs < 12500u ? s->relief+1u : 0u;
            if (s->relief >= 6u) mfb_depth_clear(s);
            return;
        }
    }
    mfb_depth_sample(s,occupied,waitUs);
}
// One first-failure category for a failed hold-copy attempt. The original
// holdOwner() remains authoritative; this never changes admission or retirement.
static inline unsigned pressureReason(bool frontMismatch,bool readsChanged,
                                     bool markChanged,bool readers)
{
    if(frontMismatch)return 0;
    if(readsChanged)return 1;
    if(markChanged)return 2;
    if(readers)return 3;
    return 4;
}
#endif
