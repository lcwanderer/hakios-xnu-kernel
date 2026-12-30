/* SPDX-License-Identifier: APSL-2.0 */
/* The release source ring always needs one unused slot. The receiver can
 * touch up to four links before publishing the next local producer. Check
 * room for the whole bounded chain before accepting the first RX entry. */
#ifndef VENICE_FIG_P248_H
#define VENICE_FIG_P248_H
#include <stdbool.h>
#include <stdint.h>
#include "venice_fig_p209.h"
#include "venice_fig_p244.h"
struct p248_queue {
    uint32_t confirmed, refresh, full, invalid;
};

static inline bool
p248_room(uint32_t head,uint32_t confirmed,uint32_t count)
{
    unsigned used=fig244_pending(head,confirmed);
    return count!=0 && count<VENICE_P209_SW2WBM_NENT && used<VENICE_P209_SW2WBM_NENT &&
        used+count<VENICE_P209_SW2WBM_NENT;
}

static inline bool
p248_refresh(struct p248_queue *q,uint32_t head,uint32_t published,uint32_t tail,uint32_t count)
{
    /* A returned credit cannot be for an item from the current, unpublished
     * batch. A stale read moving backwards is rejected in modulo space. */
    unsigned old=fig244_pending(published,q->confirmed);
    unsigned advanced=fig244_pending(tail,q->confirmed);
    unsigned local=fig244_pending(head,published);
    if(old>=VENICE_P209_SW2WBM_NENT || local>=VENICE_P209_SW2WBM_NENT ||
        old+local>=VENICE_P209_SW2WBM_NENT || advanced>old){
        if(q->invalid!=UINT32_MAX)q->invalid++;
        return false;
    }
    if(q->refresh!=UINT32_MAX)q->refresh++;
    q->confirmed=tail;
    if(p248_room(head,tail,count))return true;
    if(q->full!=UINT32_MAX)q->full++;
    return false;
}
#endif
