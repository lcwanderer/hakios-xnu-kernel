/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2: only the current station VDEV's aggregate counters.
 * Same 3 bounded requests as v222. Never request peer or channel records.
 * Driver extract_vdev_stats_tlv at 0x46787c uses 240/164 byte strides.
 * The firmware has no per-request cookie: ignore results outside the
 * active transaction. A missing/ambiguous record is not a zero count. */
#ifndef VENICE_FIG_P223_H
#define VENICE_FIG_P223_H
#include "venice_fig_p222.h"

#define V223_VDEV_BIT 8u
#define V223_STAT_MASK (VENICE_WMI_STAT_PDEV | V223_VDEV_BIT)
#define V223_PDEV_BYTES 240u
#define V223_VDEV_BYTES 164u
#define V223_MAX_VDEVS 5u
#define V223_STATS_TAG 0x46u
struct v223_counts {
    uint32_t rx, tx, failed, err, discard, noack;
    uint32_t status, n;
};

static inline unsigned
v223_parse(struct v223_counts *c,const uint8_t *w,uint16_t len)
{
    *c=(struct v223_counts){0};
    if (!w || len<44u || venice_wmi_r32(w)!=VENICE_WMI_EVT_UPDATE_STATS ||
        venice_wmi_r16(w+6)!=V223_STATS_TAG) return 1u;
    uint32_t end=8u+(uint32_t)venice_wmi_r16(w+4);
    if (end<40u || (end&3u) || end+4u>len ||
        venice_wmi_r16(w+end+2u)!=0x11u) return 2u;
    if (venice_wmi_r32(w+8)!=V223_STAT_MASK || venice_wmi_r32(w+12)!=1u ||
        venice_wmi_r32(w+36)!=1u || venice_wmi_r32(w+20)!=0u) return 3u;
    uint32_t n=venice_wmi_r32(w+16);
    if (n==0u || n>V223_MAX_VDEVS) return 4u;
    c->n=n;
    uint32_t bytes=venice_wmi_r16(w+end);
    if (bytes!=V223_PDEV_BYTES+n*V223_VDEV_BYTES || bytes>len-end-4u) return 5u;
    const uint8_t *v=NULL;
    for (uint32_t i=0;i<n;i++) {
        const uint8_t *p=w+end+4u+V223_PDEV_BYTES+i*V223_VDEV_BYTES;
        /* The owning interface in this single-STA test is always VDEV 0. */
        if (venice_wmi_r32(p)!=0u) continue;
        if (v) return 6u;
        v=p;
    }
    if (!v) return 7u;
    for (uint32_t ac=0;ac<4u;ac++) {
        c->tx+=venice_wmi_r32(v+0x0cu+4u*ac);
        c->failed+=venice_wmi_r32(v+0x30u+4u*ac);
    }
    c->rx=venice_wmi_r32(v+0x1cu);
    c->err=venice_wmi_r32(v+0x48u);
    c->discard=venice_wmi_r32(v+0x4cu);
    c->noack=venice_wmi_r32(v+0x50u);
    return 0u;
}

static inline void
v223_seen(struct v222_observer *o,struct v223_counts *c,
          const uint8_t *w,uint16_t n,uint64_t now)
{
    if (!v222_seen(o,w,n,now) || o->result.rc) return;
    unsigned rc=v223_parse(c,w,n);
    c->status=rc;
    if (rc) o->count=3u;
}
#endif
