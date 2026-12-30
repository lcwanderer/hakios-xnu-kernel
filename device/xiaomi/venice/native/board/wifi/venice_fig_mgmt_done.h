/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 ordinary management completion accounting only.
 * No payload, addresses, keys or raw event copies retained. */
#ifndef VENICE_FIG_MGMT_DONE_H
#define VENICE_FIG_MGMT_DONE_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "venice_fig_p201.h"

#define MG_DONE_SINGLE 0x7006u
#define MG_DONE_BATCH  0x7007u
#define MG_DONE_SLOTS  4u
struct mg_done_counts {
    uint32_t posted, pending, single, batch, ok, discard, inspect, noack;
    uint32_t other, unmatched, bad, missed, failed;
};
struct mg_done {
    struct mg_done_counts c;
    uint32_t pending[MG_DONE_SLOTS];
};
static inline void mg_note(struct mg_done *s, uint32_t desc, bool success)
{
    if (!success) {s->c.failed++;return;}
    s->c.posted++;
    if (desc && desc<=UINT16_MAX) {
        for (unsigned i=0;i<MG_DONE_SLOTS;i++)
            if (s->pending[i]==desc) { s->c.missed++;return; }
        for (unsigned i=0;i<MG_DONE_SLOTS;i++) {
            if (!s->pending[i]) {
                s->pending[i]=desc;
                s->c.pending++;
                return;
            }
        }
    }
    s->c.missed++;
}
static inline void mg_report(struct mg_done *s,uint32_t desc,uint32_t status)
{
    if (desc && desc<=UINT16_MAX) for (unsigned i=0;i<MG_DONE_SLOTS;i++) {
        if (s->pending[i]!=desc) continue;
        s->pending[i]=0;
        s->c.pending--;
        switch (status) {
        case 0u: s->c.ok++;break;
        case 1u: s->c.discard++;break;
        case 2u: s->c.inspect++;break;
        case 3u: s->c.noack++;break;
        default: s->c.other++;break;
        }
        return;
    }
    s->c.unmatched++;
}
static inline bool mg_done_array(const uint8_t **p, size_t *n, uint16_t tag,
    uint32_t count, const uint8_t **values)
{
    if (*n<4u || venice_p201_r16_le(*p+2)!=tag) return false;
    size_t bytes=venice_p201_r16_le(*p);
    if ((bytes&3u) || bytes>*n-4u || bytes/4u<count) return false;
    if (values) *values=*p+4;
    *p+=4u+bytes;
    *n-=4u+bytes;
    return true;
}
/* Only called after the existing CE2 WMI endpoint check. The caller
 * supplies the WMI extent without HTC/trailer bytes. Validate all lengths
 * before accounting for a single element from a bundle. */
static inline bool mg_done_wmi(struct mg_done *s,const uint8_t *w,size_t n)
{
    if (!s || !w || n<4u) return false;
    uint32_t id=venice_p201_r32_le(w)&0xffffffu;
    if (id!=MG_DONE_SINGLE && id!=MG_DONE_BATCH) return false;
    const uint8_t *f=w+4u,*ids=NULL,*status=NULL;
    n-=4u;
    uint32_t count=1u;
    if (id==MG_DONE_SINGLE) {
        if (n<48u || venice_p201_r32_le(f)!=0x01a7002cu) goto malformed;
        ids=f+4;
        status=f+8;
        f+=48u;n-=48u;
    } else {
        if (n<8u || venice_p201_r32_le(f)!=0x02280004u) goto malformed;
        count=venice_p201_r32_le(f+4);
        if (!count || count>=192u) goto malformed;
        f+=8u;n-=8u;
        if (!mg_done_array(&f,&n,16u,count,&ids) ||
            !mg_done_array(&f,&n,16u,count,&status)) goto malformed;
        for (unsigned i=0;n && i<2u;i++) {
            if (n<4u) goto malformed;
            if (venice_p201_r16_le(f+2)!=16u) break;
            if (!mg_done_array(&f,&n,16u,0,NULL)) goto malformed;
        }
    }
    /* Optional vendor statistics are opaque. Never consume their contents. */
    if (n && (!mg_done_array(&f,&n,18u,0,NULL) || n)) goto malformed;
    if (id==MG_DONE_SINGLE) s->c.single++; else s->c.batch++;
    for (uint32_t i=0u;i<count;i++)
        mg_report(s,venice_p201_r32_le(ids+i*4u),venice_p201_r32_le(status+i*4u));
    return true;
malformed:
    s->c.bad++;
    return false;
}
static inline void mg_done_ce2(struct mg_done *s,const uint8_t *f,size_t received,
    size_t capacity,uint8_t ep)
{
    if (!s || !f || !ep || ep>=9u || received<12u || received>capacity || f[0]!=ep) return;
    uint32_t id=venice_p201_r32_le(f+8)&0xffffffu;
    if (id!=MG_DONE_SINGLE && id!=MG_DONE_BATCH) return;
    size_t plen=venice_p201_r16_le(f+2);
    bool has_tail=(f[1]&2u)!=0u;
    size_t tail=has_tail?f[4]:0u;
    if (plen>received-8u || (has_tail && tail<4u) || plen<tail+4u) {
        s->c.bad++;
        return;
    }
    (void)mg_done_wmi(s,f+8,plen-tail);
}
#endif
