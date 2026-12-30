/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2, single outstanding per-radio association. No identity copies.
 * All callers serialize on the resident lock. No allocations or logging. */
#ifndef VENICE_FIG_ASSOC_FOLLOW_H
#define VENICE_FIG_ASSOC_FOLLOW_H
#include <stdint.h>
#include <stdbool.h>
#include "venice_fig_p212.h"
#define V214_ASSOC_WIRE 79u
#define V214_ASSOC_WAIT_US 4000000ULL
#define V214_ASSOC_CREDIT_US 150000ULL
enum v214_assoc_state { V214_IDLE, V214_TX, V214_WAIT, V214_UP, V214_REJECT, V214_TIMEOUT };
enum v214_action { V214_NONE, V214_HOLD, V214_SEND, V214_RAISE, V214_FAIL };
struct v214_gate {
    uint64_t epoch, radio, peer, when;
    uint32_t vdev, flags, status, ignored;
    uint16_t aid;
    enum v214_assoc_state state;
    bool publish, blocked;
};
static inline bool
v214_queue(struct v214_gate *g, bool capable, uint64_t now, uint64_t epoch,
           uint64_t radio, uint64_t peer, uint32_t vid, uint16_t aid, uint32_t flags, bool publish)
{
    if (!capable || !aid || !epoch || g->blocked || g->state!=V214_IDLE) return false;
    *g=(struct v214_gate){ .epoch=epoch,.radio=radio,.peer=peer,.when=now,.vdev=vid,
        .flags=flags,.status=UINT32_MAX,.aid=aid,.state=V214_TX,.publish=publish };
    return true;
}
static inline bool
v214_matches(const struct v214_gate *g, uint64_t epoch, uint64_t radio, uint64_t peer,
             uint32_t vid, uint16_t aid)
{
    return g->epoch==epoch && g->radio==radio && g->peer==peer && g->vdev==vid && g->aid==aid;
}
static inline bool
v214_mark_sent(struct v214_gate *g,uint64_t now)
{
    if (g->state!=V214_TX || g->blocked) return false;
    g->state=V214_WAIT; g->when=now;
    return true;
}
static inline bool
v214_event(struct v214_gate *g,uint64_t now,const uint8_t *expected,
           const uint8_t *p,uint16_t n)
{
    if (g->state!=V214_WAIT || g->blocked) return false;
    if (now-g->when>=V214_ASSOC_WAIT_US) {g->state=V214_TIMEOUT;return false;}
    if (!p || n<24u || v212_u32(p)!=0x6006u || v212_u32(p+4)!=0x01b20010u ||
        !v212_match(true,g->vdev,expected,v212_u32(p+8),p+12)) {
        if (g->ignored!=UINT32_MAX) ++g->ignored;
        return false;
    }
    g->status=v212_u32(p+20);
    g->state=g->status==0u ? V214_UP : V214_REJECT;
    g->when=now;
    return true;
}
static inline enum v214_action
v214_next(struct v214_gate *g,uint64_t now,bool live,bool credit)
{
    if (g->state==V214_IDLE) return V214_NONE;
    if (!live || g->blocked || g->state==V214_REJECT || g->state==V214_TIMEOUT) return V214_FAIL;
    if (g->state==V214_WAIT) {
        if (now-g->when<V214_ASSOC_WAIT_US) return V214_HOLD;
        g->state=V214_TIMEOUT;
        return V214_FAIL;
    }
    if (now-g->when>=V214_ASSOC_CREDIT_US) return V214_FAIL;
    if (!credit) return V214_HOLD;
    if (g->state==V214_TX) return V214_SEND;
    return g->state==V214_UP && g->status==0u ? V214_RAISE : V214_FAIL;
}
static inline void
v214_clear(struct v214_gate *g)
{
    /* No firmware cookie: an unanswered transmit cannot be safely retried in the same resident session. */
    bool uncertain=g->blocked || g->state==V214_WAIT || g->state==V214_TIMEOUT;
    *g=(struct v214_gate){.blocked=uncertain};
}
#endif
