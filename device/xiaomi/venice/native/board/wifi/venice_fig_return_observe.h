/* SPDX-License-Identifier: APSL-2.0 */
/* Offline-prepared passive diagnostics. No writes to the release descriptor,
 * the link object or the ring. The only inputs at runtime are the existing
 * write readback, a host-owned release entry and the caller's status. */
#ifndef VENICE_FIG_RETURN_OBSERVE_H
#define VENICE_FIG_RETURN_OBSERVE_H
struct fig_return_observer {
    uint64_t first_us,last_us;
    unsigned seen,match,meta,n,failed;
};
struct fig_return_report {
    unsigned seen,match,meta,n,failed,age,last,before;
    bool valid;
};
struct fig_return_read {
    uintptr_t target;
    unsigned observed;
    bool seen;
};
static inline void
fig_return_match(struct fig_return_observer *a,unsigned setting_index,uint32_t programmed,
    const struct fig_return_read *q)
{
    if (!q->seen || q->observed==UINT32_MAX || setting_index>=10u) return;
    unsigned bit=1u<<setting_index;
    a->seen|=bit;
    /* Only named configuration fields. INIT_DONE is not written by the host. */
    uint32_t mask=setting_index==1u?0x00ffffffu:
        (setting_index==2u || setting_index==4u)?0xffu:setting_index==9u?0x43u:UINT32_MAX;
    if (((programmed^q->observed)&mask)==0u) a->match|=bit;
    if (setting_index==9u && (q->observed&VENICE_P197_SRNG_MISC_INIT_DONE)) a->match|=1024u;
}
/* Before the first doorbell, while the CPU still owns the uncommitted
 * source slots. Inspect only the fixed-size return command, no link traversal. */
static inline void
fig_return_first(struct fig_return_observer *a,const uint8_t *pool,size_t cap,
    uint64_t base,uint32_t hp,uint32_t n,bool reo)
{
    if (a->n || a->failed || a->meta || !pool || !base || cap<VENICE_P209_TX_DMA_BYTES ||
        !n || n>=VENICE_P209_SW2WBM_NENT || hp!=n*VENICE_P209_SW2WBM_ESZ_DW) return;
    const uint8_t *p=pool+VENICE_P209_OFF_SW2WBM_RING;
    uint32_t lo=venice_p201_r32_le(p),hi=venice_p201_r32_le(p+4u);
    uint32_t ctl=venice_p201_r32_le(p+8u),tail=venice_p201_r32_le(p+12u),off=0u;
    unsigned m=1u|(reo?32u:0u);
    if (venice_v233_link_desc_offset(lo,hi,base,&off)) {
        m|=2u;
        unsigned index=(off-VENICE_P209_OFF_LINK_DESCS)/VENICE_P209_LINK_DESC_BYTES;
        if ((hi>>12)==venice_p209_link_desc_cookie(index)) m|=4u;
    }
    if ((ctl&63u)==VENICE_V233_SW2WBM_LINK_REL_DW2) m|=8u;
    if (!(ctl>>6) && !tail) m|=16u;
    a->meta=m;
}
static inline void
fig_return_post(struct fig_return_observer *a,uint32_t count,bool ok)
{
    if (!ok) { a->failed=1u; return; }
    if (a->n>=VENICE_P209_SW2WBM_NENT) return;
    uint64_t t=now_us();
    if (!a->n) a->first_us=t;
    a->last_us=t;
    a->n=count>=VENICE_P209_SW2WBM_NENT-a->n?VENICE_P209_SW2WBM_NENT:a->n+count;
}
static inline unsigned fig_return_age(uint64_t then,uint64_t now)
{
    return !then||then>now||now-then>=UINT32_MAX?UINT32_MAX:(unsigned)(now-then);
}
static inline struct fig_return_report
fig_return_finish(const struct fig_return_observer *a,uint64_t first_ctl)
{
    struct fig_return_report o={.seen=a->seen,.match=a->match,.meta=a->meta,
        .n=a->n,.failed=a->failed,.valid=true};
    uint64_t t=now_us();
    o.age=fig_return_age(a->first_us,t);
    o.last=fig_return_age(a->last_us,t);
    if (first_ctl && a->first_us) o.before=a->first_us<first_ctl?1u:a->first_us>first_ctl?2u:3u;
    return o;
}
static inline void fig_return_emit(const struct fig_return_report *o)
{
    if (o->valid)
        tell("VENICE-WIFI6-SWOBS: seen=%u eq=%u meta=%u n=%u fail=%u age=%u last=%u pre=%u\n",
            o->seen,o->match,o->meta,o->n,o->failed,o->age,o->last,o->before);
}
#endif
