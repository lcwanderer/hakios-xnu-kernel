/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 normal, protected STA. TX release and command completion are
 * separate events. No packet pointers or user data are retained. */
#ifndef VENICE_FIG_V237_H
#define VENICE_FIG_V237_H
#include "venice_fig_v234.h"
#include "venice_fig_install.h"
#define V237_CONFIRM_US 300000ULL
enum v237_outcome { V237_IDLE, V237_PENDING, V237_ACCEPTED, V237_FAILED };
struct v237_tx {
    uint32_t cookie;
    uint64_t epoch;
    enum v237_outcome outcome;
};
struct v237_wmi {
    uint64_t epoch, deadline;
    uint32_t index;
    bool group, blocked;
    enum venice_install_result result;
    bool waiting;
};
static inline void
v237_arm(struct v237_tx *s, uint32_t slot, uint64_t epoch)
{
    *s=(struct v237_tx){0};
    if (slot<VENICE_P197_TX_BUF_COUNT && epoch)
        *s=(struct v237_tx){.cookie=slot+1u,.epoch=epoch,.outcome=V237_PENDING};
}
static inline void
v237_release(struct v237_tx *s,const struct venice_p201_wbm_rel_info *r,
             uint64_t base,uint32_t active)
{
    if (s->outcome!=V237_PENDING || !r || !r->valid || r->sw_va_mode ||
        r->sw_cookie!=s->cookie || !s->cookie || s->cookie>VENICE_P197_TX_BUF_COUNT ||
        r->rbm_id!=VENICE_P201_WBM_RBM_SW0_TX0) return;
    const unsigned slot=s->cookie-1u;
    const uint32_t off=VENICE_P197_TX_OFF_BUFS+slot*VENICE_P197_TX_BUF_SIZE;
    if (!base || base>UINT64_MAX-off || base+off!=r->buf_iova ||
        !(active&(1u<<slot))) return;
    if (r->rel_src!=VENICE_P201_WBM_SRC_TQM && r->rel_src!=VENICE_P201_WBM_SRC_FW &&
        r->rel_src!=VENICE_P201_WBM_SRC_TCL) return;
    s->outcome=(r->rel_src!=VENICE_P201_WBM_SRC_TCL &&
                r->tx_status==VENICE_P201_WBM_STATUS_OK)?V237_ACCEPTED:V237_FAILED;
}
static inline bool
v237_start(struct v237_wmi *q,bool group,uint32_t idx,uint64_t epoch,uint64_t now)
{
    if (!epoch || q->blocked || q->waiting || now>UINT64_MAX-V237_CONFIRM_US ||
        !venice_install_role(!group,idx)) return false;
    *q=(struct v237_wmi){.epoch=epoch,.deadline=now+V237_CONFIRM_US,
                         .index=idx,.group=group,.waiting=true};
    return true;
}
static inline void
v237_event(struct v237_wmi *q,const uint8_t *p,uint16_t n,size_t capacity,
           uint8_t ep,uint32_t vid,const uint8_t *selected,uint64_t now)
{
    if (!q->waiting || q->blocked || now>=q->deadline || q->result!=VENICE_INSTALL_OTHER) return;
    q->result=venice_install_ack_htc(p,n,capacity,ep,true,vid,selected,
                                    !q->group,q->index,NULL);
}
static inline bool
v237_close(struct v237_wmi *q,bool active,uint64_t epoch)
{
    if (!q->waiting) return false;
    bool clean=active && q->epoch==epoch && !q->blocked && q->result==VENICE_INSTALL_OK;
    bool block=!active || q->epoch!=epoch || q->blocked ||
        q->result==VENICE_INSTALL_OTHER || q->result==VENICE_INSTALL_INVALID;
    *q=(struct v237_wmi){.blocked=block};
    return clean;
}
#endif
