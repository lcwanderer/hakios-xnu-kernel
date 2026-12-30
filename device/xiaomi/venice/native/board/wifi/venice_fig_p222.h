/* SPDX-License-Identifier: APSL-2.0 */
/* Read-only PDEV counters. One transaction at a time; only allow the first
 * association per resident lifetime. No per-peer records or raw TLV dumps. */
#ifndef VENICE_FIG_P222_H
#define VENICE_FIG_P222_H
#include "venice_fig_wmi.h"
struct v222_counts {
    uint32_t tx, rx, clear, cycles, phy, ms, elapsed;
    unsigned stage, rc;
};
struct v222_observer {
    uint64_t start, sent, epoch;
    bool armed, used, pending, ready;
    uint8_t count;
    uint8_t pdev_id;
    struct v222_counts result;
};
static inline void
v222_arm(struct v222_observer *s, uint64_t now, uint64_t epoch)
{
    if (s->used || !now || !epoch) return;
    s->start=now;
    s->epoch=epoch;
    s->armed=true;
    s->used=true;
}
static inline bool
v222_due(const struct v222_observer *s,uint64_t now)
{
    if (!s->armed || now < s->start) return false;
    if (s->ready) return true;
    if (s->pending) return now-s->sent>=450000u;
    if (s->count>=3u) return false;
    return now-s->start >= (s->count==0u ? 120000u : (s->count==1u ? 1450000u : 4250000u));
}
static inline void
v222_finish(struct v222_observer *s, uint64_t now, unsigned rc)
{
    struct v222_counts *v=&s->result;
    v->ms=(uint32_t)((now-s->start)/1000u);
    v->elapsed=s->pending?(uint32_t)((now-s->sent)/1000u):0u;
    v->stage=s->count;v->rc=rc;
    s->pending=false;s->ready=true;
    if (rc) s->count=3u;
}
static inline bool
v222_seen(struct v222_observer *s,const uint8_t *p,uint16_t n,uint64_t now)
{
    if (!s->pending || !p || n<12u || now<s->sent || now-s->sent>=450000u ||
        venice_wmi_r32(p)!=VENICE_WMI_EVT_UPDATE_STATS) return false;
    uint32_t off=8u+(uint32_t)venice_wmi_r16(p+4);
    if (off<40u || off+4u>n) {v222_finish(s,now,5u);return true;}
    uint32_t size=venice_wmi_r16(p+off);
    if (size<28u || size>(uint32_t)n-off-4u ||
        venice_wmi_r16(p+off+2u)!=0x11u) {v222_finish(s,now,6u);return true;}
    struct venice_wmi_pdev_stats_base a;
    uint32_t exp_pdev = s->pdev_id ? (uint32_t)s->pdev_id : 1u;
    if (!venice_wmi_parse_pdev_stats(p,n,&a) || a.num_pdev_stats!=1u ||
        a.pdev_id!=exp_pdev || !(a.stats_id & VENICE_WMI_STAT_PDEV)) {
        v222_finish(s,now,7u);return true;
    }
    s->result=(struct v222_counts){.tx=a.tx_frame_count,.rx=a.rx_frame_count,
        .clear=a.rx_clear_count,.cycles=a.cycle_count,.phy=a.phy_err_count};
    v222_finish(s,now,0u);
    return true;
}
static inline bool
v222_begin(struct v222_observer *s,uint64_t now,bool active,unsigned credits)
{
    if (!v222_due(s,now) || s->ready) return false;
    if (s->pending) {v222_finish(s,now,2u);return false;}
    if (!active || now-s->start>5000000u) {s->armed=false;return false;}
    /* Reserve at least one credit for the normal data/key/link path. */
    if (credits<2u) return false;
    ++s->count;s->sent=now;s->pending=true;
    s->result=(struct v222_counts){0};
    return true;
}
#endif
