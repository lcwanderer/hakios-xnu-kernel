/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2: aggregate time addressed to the PDEV's VDEVs, never per-peer.
 * Keep the first-association lifetime, single pending request, credit limit,
 * stage count and 450 ms deadline from v222. */
#ifndef VENICE_FIG_MYRX_H
#define VENICE_FIG_MYRX_H
#include "venice_fig_p224.h"
#define MYRX_EXT_BIT 0x20000u
#define MYRX_STAT_MASK (V223_STAT_MASK | MYRX_EXT_BIT)
#define MYRX_INNER_TAG 0x3cfu
#define MYRX_ELEM_SIZE 24u
_Static_assert(MYRX_STAT_MASK==0x2000cu, "only base PDEV, station VDEV and extended PDEV");
enum myrx_validity {
    MYRX_ABSENT=0, MYRX_PRESENT=1, MYRX_LAYOUT=2, MYRX_TAG=3,
    MYRX_WRONG_UNIT=4, MYRX_DUP=5, MYRX_FLAGS=6, MYRX_SCOPE=7,
    MYRX_BASE=8, MYRX_EMPTY=9
};
struct myrx_parts {
    struct v223_counts sta;
    unsigned messages,have,final,reason,shape;
    uint32_t my_ticks;
    uint8_t status, ext_msg;
};

/* Fixed parameters and ARRAY_BYTE have already been validated. Additional
 * elements are separate ordered TLVs. Do not scan for signatures or read
 * fields in any other region. A missing array/record is distinct from zero. */
static inline unsigned
myrx_tail(const uint8_t *p, uint32_t n, bool requested, uint32_t *ticks)
{
    unsigned status=MYRX_ABSENT;
    uint32_t time=0u;
    for (unsigned i=2u; n; ++i) {
        if (i>=12u || n<4u) return MYRX_LAYOUT;
        uint32_t body=venice_wmi_r16(p);
        uint32_t tag=venice_wmi_r16(p+2u);
        if ((body&3u)!=0u || body>n-4u) return MYRX_LAYOUT;
        if (i==2u) {
            if (tag!=0x220u || body!=4u) return MYRX_LAYOUT;
        } else if (tag!=0x12u) return MYRX_LAYOUT;
        if (i==8u) {
            if (body==0u) {
                if (requested) status=MYRX_EMPTY;
            } else {
                if (!requested) return MYRX_FLAGS;
                if (body!=MYRX_ELEM_SIZE) return MYRX_LAYOUT;
                const uint8_t *entry=p+4u;
                if (venice_wmi_r16(entry)!=MYRX_ELEM_SIZE-4u ||
                    venice_wmi_r16(entry+2u)!=MYRX_INNER_TAG) return MYRX_TAG;
                if (venice_wmi_r32(entry+4u)!=1u) return MYRX_WRONG_UNIT;
                time=venice_wmi_r32(entry+8u); status=MYRX_PRESENT;
            }
        }
        p+=body+4u;n-=body+4u;
    }
    if (status==MYRX_PRESENT) *ticks=time;
    return status;
}

static inline void
myrx_reject(struct v222_observer *o,struct myrx_parts *z,uint64_t now,unsigned why)
{
    z->reason=why;
    o->result=(struct v222_counts){0};
    z->sta=(struct v223_counts){0};
    z->status=MYRX_BASE;z->my_ticks=0u;
    v222_finish(o,now,8u);
}

/* The two existing CE consumers serialize these calls under the resident
 * lock. Do not defer the terminal event and do not make a retry request. */
static inline void
myrx_seen(struct v222_observer *o,struct myrx_parts *z,
          const uint8_t *p,uint16_t len,uint64_t now)
{
    if (!o->pending || !p || len<4u || now<o->sent || now-o->sent>=450000u ||
        venice_wmi_r32(p)!=VENICE_WMI_EVT_UPDATE_STATS) return;
    if (++z->messages>4u || len<44u || venice_wmi_r16(p+6)!=V223_STATS_TAG)
        return myrx_reject(o,z,now,1u);
    uint32_t end=8u+(uint32_t)venice_wmi_r16(p+4);
    if (end<40u || (end&3u) || end+4u>len || venice_wmi_r16(p+end+2u)!=0x11u)
        return myrx_reject(o,z,now,2u);
    uint32_t np=venice_wmi_r32(p+12u),nv=venice_wmi_r32(p+16u);
    uint32_t id=venice_wmi_r32(p+8u),bytes=venice_wmi_r16(p+end);
    uint32_t final=end>=56u ? venice_wmi_r32(p+52u):0u;
    z->final=(final>>31) ? 1u+(final&1u):0u;
    unsigned kind=(np?1u:0u)|(nv?2u:0u);
    uint32_t exp_pdev=o->pdev_id ? (uint32_t)o->pdev_id : 1u;
    unsigned flags=kind | (id&12u) | (z->final<<4u) |
        ((venice_wmi_r32(p+36u)==exp_pdev)?64u:0u) | ((venice_wmi_r32(p+20u)==0u)?128u:0u);
    z->shape|=(flags&255u)<<(8u*(z->messages-1u));
    bool ext=(id&MYRX_EXT_BIT)!=0u;
    if (np>1u || nv>1u || venice_wmi_r32(p+20u) ||
        ((kind||ext) && venice_wmi_r32(p+36u)!=exp_pdev) ||
        (id&~MYRX_STAT_MASK) || (np && !(id&VENICE_WMI_STAT_PDEV)) ||
        (nv && !(id&V223_VDEV_BIT))) return myrx_reject(o,z,now,3u);
    if (bytes>len-end-4u || bytes!=np*V223_PDEV_BYTES+nv*V223_VDEV_BYTES)
        return myrx_reject(o,z,now,4u);
    if (z->have&kind) return myrx_reject(o,z,now,5u);
    const uint8_t *data=p+end+4u;
    if (np) {
        struct venice_wmi_pdev_stats_base a;
        if (!venice_wmi_parse_pdev_stats(p,len,&a)) return myrx_reject(o,z,now,6u);
        o->result=(struct v222_counts){.tx=a.tx_frame_count,.rx=a.rx_frame_count,
            .clear=a.rx_clear_count,.cycles=a.cycle_count,.phy=a.phy_err_count};
    }
    if (nv) {
        const uint8_t *station=data+np*V223_PDEV_BYTES;
        if (venice_wmi_r32(station)!=0u) return myrx_reject(o,z,now,8u);
        z->sta.n=1u;
        for (unsigned i=0;i<4;i++) {
            z->sta.tx+=venice_wmi_r32(station+12u+i*4u);
            z->sta.failed+=venice_wmi_r32(station+48u+i*4u);
        }
        z->sta.rx=venice_wmi_r32(station+28u);
        z->sta.err=venice_wmi_r32(station+72u);
        z->sta.discard=venice_wmi_r32(station+76u);
        z->sta.noack=venice_wmi_r32(station+80u);
    }
    uint32_t ticks=0u;
    unsigned state=myrx_tail(data+bytes,(uint32_t)len-end-4u-bytes,ext,&ticks);
    if (state==MYRX_PRESENT) {
        if (z->status==MYRX_PRESENT) z->status=MYRX_DUP;
        else if (z->status==MYRX_ABSENT || z->status==MYRX_EMPTY) {
            z->status=MYRX_PRESENT;z->ext_msg=(uint8_t)z->messages;
            z->my_ticks=ticks;
        }
    } else if (state!=MYRX_ABSENT) {
        if (state!=MYRX_EMPTY || z->status==MYRX_ABSENT) z->status=(uint8_t)state;
    }
    if (z->status!=MYRX_PRESENT) z->my_ticks=0u;
    z->have|=kind;
    if (z->have==3u && z->final!=1u) v222_finish(o,now,0u);
    else if (z->final==2u || (!kind && !ext)) myrx_reject(o,z,now,9u);
}

static inline unsigned
myrx_status(const struct v222_counts *c,const struct myrx_parts *z,bool live)
{
    if (!live) return MYRX_SCOPE;
    if (c->rc || z->reason || z->have!=3u || z->sta.n!=1u ||
        z->final==1u) return MYRX_BASE;
    return z->status;
}
#endif
