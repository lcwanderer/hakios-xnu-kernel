/* SPDX-License-Identifier: APSL-2.0 */
/* One outstanding host request, fixed-size aggregate fields only.
 * Fig replies may be PDEV, VDEV, end marker (R1412) or a combined event.
 * Never interpret the first partial as an empty VDEV record. */
#ifndef VENICE_FIG_P224_H
#define VENICE_FIG_P224_H
#include "venice_fig_p223.h"
struct v224_parts {
    struct v223_counts sta;
    unsigned messages,have,final,reason,shape;
};
static inline void v224_reject(struct v222_observer *o,struct v224_parts *z,
                               uint64_t now,unsigned reason)
{
    z->reason=reason;
    o->result=(struct v222_counts){0};
    z->sta=(struct v223_counts){0};
    v222_finish(o,now,8u);
}
static inline void v224_seen(struct v222_observer *o,struct v224_parts *z,
                             const uint8_t *p,uint16_t len,uint64_t now)
{
    if (!o->pending || !p || len<4u || now<o->sent || now-o->sent>=450000u ||
        venice_wmi_r32(p)!=VENICE_WMI_EVT_UPDATE_STATS) return;
    if (++z->messages>4u || len<44u || venice_wmi_r16(p+6)!=V223_STATS_TAG)
        return v224_reject(o,z,now,1);
    uint32_t end=8u+(uint32_t)venice_wmi_r16(p+4);
    if (end<40u || (end&3u) || end+4u>len || venice_wmi_r16(p+end+2)!=0x11u)
        return v224_reject(o,z,now,2);
    uint32_t np=venice_wmi_r32(p+12),nv=venice_wmi_r32(p+16);
    uint32_t id=venice_wmi_r32(p+8), bytes=venice_wmi_r16(p+end);
    uint32_t final=end>=56u ? venice_wmi_r32(p+52):0u;
    z->final=(final>>31) ? 1u+(final&1u):0u;
    unsigned kind=(np?1u:0u)|(nv?2u:0u);
    /* Eight bounded layout flags per response. No opaque fields. */
    unsigned flags=kind | (id&12u) | (z->final<<4u) |
        ((venice_wmi_r32(p+36)==1u)?64u:0u) | ((venice_wmi_r32(p+20)==0u)?128u:0u);
    z->shape|=(flags&255u)<<(8u*(z->messages-1u));
    if (np>1u || nv>V223_MAX_VDEVS || venice_wmi_r32(p+20) ||
        (kind && venice_wmi_r32(p+36)!=1u) ||
        (id&~V223_STAT_MASK) || (np && !(id&VENICE_WMI_STAT_PDEV)) ||
        (nv && !(id&V223_VDEV_BIT))) return v224_reject(o,z,now,3);
    if (bytes>len-end-4u || bytes!=np*V223_PDEV_BYTES+nv*V223_VDEV_BYTES)
        return v224_reject(o,z,now,4);
    if (z->have&kind) return v224_reject(o,z,now,5);
    const uint8_t *data=p+end+4u;
    if (np) {
        struct venice_wmi_pdev_stats_base a;
        if (!venice_wmi_parse_pdev_stats(p,len,&a)) return v224_reject(o,z,now,6);
        o->result=(struct v222_counts){.tx=a.tx_frame_count,.rx=a.rx_frame_count,
            .clear=a.rx_clear_count,.cycles=a.cycle_count,.phy=a.phy_err_count};
    }
    if (nv) {
        const uint8_t *station=NULL;
        for (unsigned i=0;i<nv;i++) {
            const uint8_t *v=data+np*V223_PDEV_BYTES+i*V223_VDEV_BYTES;
            if (venice_wmi_r32(v)!=0u) continue;
            if (station) return v224_reject(o,z,now,7);
            station=v;
        }
        if (!station) return v224_reject(o,z,now,8);
        z->sta.n=nv;
        for (unsigned i=0;i<4;i++) {
            z->sta.tx+=venice_wmi_r32(station+12u+i*4u);
            z->sta.failed+=venice_wmi_r32(station+48u+i*4u);
        }
        z->sta.rx=venice_wmi_r32(station+28);
        z->sta.err=venice_wmi_r32(station+72);
        z->sta.discard=venice_wmi_r32(station+76);
        z->sta.noack=venice_wmi_r32(station+80);
    }
    z->have|=kind;
    if (z->have==3u && z->final!=1u) v222_finish(o,now,0u);
    else if (z->final==2u || !kind) v224_reject(o,z,now,9);
}
#endif
