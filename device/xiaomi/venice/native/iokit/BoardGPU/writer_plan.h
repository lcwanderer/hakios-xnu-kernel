/* SPDX-License-Identifier: APSL-2.0 */
#ifndef V510_WRITER_PLAN_H
#define V510_WRITER_PLAN_H
#include <stdint.h>
// Narrow only the repeated "shownReading" predicate. The original descriptor
// array, validation, cache maintenance, GPU submission and mark publication
// always receive all buffers. This structure never holds a BO or surface.
struct WriterPlan {
    uint16_t index[32];
    uint32_t count;
    bool valid, overflow;
};
struct WriterStats {
    uint64_t indexed, overflow, repeats, skipped;
};
static inline bool writerCandidate(uint32_t flags)
{
    // Only the exact read-only encoding can be elided. Unknown bits, TRACK,
    // unspecified access and read/modify/write must all stay in the loop.
    return flags!=MSM_SUBMIT_BO_READ;
}
template<class Entry>
static inline void buildWriterPlan(WriterPlan *plan,const Entry *bos,uint32_t size)
{
    plan->count=0;
    plan->valid=false;
    plan->overflow=false;
    if (!bos || size<8u || size>GPU_SUBMIT_BOS || size>UINT16_MAX) return;
    for (uint32_t i=0;i<size;++i) {
        if (!writerCandidate(bos[i].flags)) continue;
        if (plan->count>=sizeof(plan->index)/sizeof(plan->index[0])) {
            plan->overflow=true;
            plan->count=0;
            return;
        }
        plan->index[plan->count++]=(uint16_t)i;
    }
    plan->valid=plan->count!=0u && plan->count<size;
}
#endif
