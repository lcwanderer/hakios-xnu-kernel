/* SPDX-License-Identifier: APSL-2.0 */
/* One-shot passive observation of the first timed-out local TX.
 * Included before venice_wifi_core.h. No hardware access or new polling.
 * Never passed back to the transmit, install or authorization state machines. */
#ifndef VENICE_FIG_LATE_H
#define VENICE_FIG_LATE_H
enum { VL_ER_SYS=1, VL_ER_DUMP, VL_IPCR_SYS, VL_LIVE_SYS, VL_LIVE_EE,
       VL_LIVE_DBG, VL_DIAG, VL_TD_EE, VL_TD_DBG, VL_DIAG_PRE };
/* QRTR and the resident worker hold different locks. Readers publish one
 * timestamp by CAS and do not access the resident object. A zero in the
 * top nibble means no fault yet, not a successful completion. */
static uint64_t vl_clock; /* baseline+1 in us, or source:4 and delta:60 */
struct vl_tx {
    struct v237_tx pending;
    uint64_t start;
    uint32_t result,after_ms;
};
static inline uint32_t vl_delta(uint64_t start,uint64_t now)
{
    uint64_t ms=now>=start?(now-start)/1000u:0u;
    return ms>UINT32_MAX?UINT32_MAX:(uint32_t)ms;
}
static void __attribute__((noinline,minsize))
vl_first(unsigned why)
{
    uint64_t c=__atomic_load_n(&vl_clock,__ATOMIC_ACQUIRE);
    if (!c || (c>>60)) return;
    uint64_t t=now_us();
    if (t<c-1u) return;
    uint64_t next=((uint64_t)why<<60)|vl_delta(c-1u,t);
    (void)__atomic_compare_exchange_n(&vl_clock,&c,next,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
/* Caller holds the resident lock. Never reuse or mutate the actual TX. */
static inline void vl_open(struct vl_tx *l,uint32_t slot,uint64_t epoch)
{
    if (l->start || !epoch || slot>=VENICE_P197_TX_BUF_COUNT) return;
    uint64_t t=now_us();
    if (!t || t>=(1ULL<<60)-1u) return;
    l->start=t;
    v237_arm(&l->pending,slot,epoch);
    __atomic_store_n(&vl_clock,t+1u,__ATOMIC_RELEASE);
}
static inline void
vl_observe(struct vl_tx *l,const struct venice_p201_wbm_rel_info *r,
           uint64_t base,uint32_t active)
{
    if (l->pending.outcome!=V237_PENDING) return;
    v237_release(&l->pending,r,base,active);
    if (l->pending.outcome==V237_PENDING) return;
    l->result=l->pending.outcome==V237_ACCEPTED?1u:
        ((r->rel_src==VENICE_P201_WBM_SRC_FW && r->tx_status==1u)?2u:3u);
    l->after_ms=vl_delta(l->start,now_us());
    l->pending=(struct v237_tx){0};
}
static inline void vl_reuse(struct vl_tx *l,uint32_t slot)
{
    if (l->pending.outcome==V237_PENDING && l->pending.cookie==slot+1u) {
        l->pending=(struct v237_tx){0};
        l->result=4u; /* slot reused, no reliable completion */
    }
}
#endif
