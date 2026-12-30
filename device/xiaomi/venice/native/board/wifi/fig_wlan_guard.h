/* SPDX-License-Identifier: BSD-2-Clause
 * M261DB only. Include after the board's smem.h. Caller owns a validated
 * Venice SMEM mapping. No mapping, writes, raw result, allocation or logging.
 */
#ifndef VENICE_FIG_WLAN_GUARD_H
#define VENICE_FIG_WLAN_GUARD_H
#ifndef HAKIOS_SMEM_H
#include "smem.h"
#endif

enum fig_wlan_state {
    FIG_WLAN_UNKNOWN = 0,
    FIG_WLAN_DISABLED,
    FIG_WLAN_ALLOWED,
    FIG_WLAN_ABSENT /* complete global lookup -> OEM -ENOENT, never a read error */
};

#define FIG_WLAN_SMEM_BYTES 0x00400000u
#define FIG_WLAN_SMEM_PHYS  0x82700000u

/* No item payload is returned. Positions are private to this header. */
struct fig_wlan_layout {
    uint32_t count, limit, start, bytes, line, bottom, top, field;
};

_Static_assert(sizeof(struct smem_table)==32 && sizeof(struct smem_table_entry)==48 &&
    sizeof(struct smem_partition)==32 && sizeof(struct smem_entry)==16, "Fig SMEM layout");

static inline bool
fig_wlan_layout_read(const struct hakios_smem *area, struct fig_wlan_layout *view)
{
    enum { item_id = 0x28b };
    const uint32_t toc = FIG_WLAN_SMEM_BYTES - SMEM_TABLE_SIZE;
    struct smem_table t;
    struct smem_partition part;
    uint32_t ver, magic;
    uint16_t limit;
    if (!area || !area->at || area->size != FIG_WLAN_SMEM_BYTES) return false;
    if (!hakios_smem_peek(area, 0x5cu, &ver, sizeof(ver)) || (ver >> 16) != 12u ||
        !hakios_smem_peek(area, toc, &t, 12u) || memcmp(t.magic, "$TOC", 4) ||
        t.version != 1u || !t.count || t.count > SMEM_MOST_PARTITIONS) return false;
    const uint32_t info = toc + sizeof(t) + t.count * sizeof(struct smem_table_entry);
    if (!hakios_smem_peek(area, info, &magic, sizeof(magic)) || magic != 0x49494953u ||
        !hakios_smem_peek(area, info + 16u, &limit, sizeof(limit)) || limit <= item_id)
        return false;

    struct fig_wlan_layout v = {.count=t.count, .limit=limit};
    for (uint32_t i=0; i<t.count; ++i) {
        struct smem_table_entry e;
        if (!hakios_smem_peek(area, toc + sizeof(t) + i * sizeof(e), &e, 20u)) return false;
        if (e.host0 != SMEM_GLOBAL || e.host1 != SMEM_GLOBAL) continue;
        if (v.start || !e.offset || e.offset > toc || e.size < sizeof(part) ||
            e.size > toc - e.offset) return false;
        v.start=e.offset;
        v.bytes=e.size;
        v.line=e.cacheline;
    }
    if (!v.start || !hakios_smem_peek(area,v.start,&part,20u) ||
        memcmp(part.magic,"$PRT",4) || part.host0 != SMEM_GLOBAL ||
        part.host1 != SMEM_GLOBAL || part.size != v.bytes ||
        part.free_uncached < sizeof(part) || part.free_uncached > part.free_cached ||
        part.free_cached > v.bytes) return false;
    v.bottom=part.free_uncached;
    v.top=part.free_cached;

    /* Walk headers only. A broken walk must not produce a false absence. */
    for (uint32_t at=sizeof(part); at<v.bottom;) {
        struct smem_entry e;
        if (v.bottom-at < sizeof(e) ||
            !hakios_smem_peek(area,v.start+at,&e,12u) ||
            e.canary != SMEM_CANARY || !e.size || e.padding_data >= e.size) return false;
        at += sizeof(e);
        if (e.padding_header > v.bottom-at) return false;
        at += e.padding_header;
        if (e.size > v.bottom-at) return false;
        if (e.item == item_id) {
            if (v.field || e.size-e.padding_data < 2u) return false;
            v.field=v.start+at+1u;
        }
        at+=e.size;
    }
    if (v.top != v.bytes) {
        if (!v.line || v.line > v.bytes || (v.line & (v.line-1u))) return false;
        const uint32_t guard_step=(sizeof(struct smem_entry)+v.line-1u)&~(v.line-1u);
        for (uint32_t end=v.bytes; end>v.top;) {
            struct smem_entry e;
            if (guard_step > end-v.top) return false;
            end-=guard_step;
            if (!hakios_smem_peek(area,v.start+end,&e,10u) ||
                e.canary != SMEM_CANARY || !e.size || e.size>end-v.top ||
                e.padding_data >= e.size) return false;
            end-=e.size;
            if (e.item == item_id) {
                if (v.field || e.size-e.padding_data < 2u) return false;
                v.field=v.start+end+1u;
            }
        }
    }
    *view=v;
    return true;
}

static inline enum fig_wlan_state
fig_wlan_check(const struct hakios_smem *area)
{
    struct fig_wlan_layout first,second;
    uint8_t a=0,b=0;
    if (!fig_wlan_layout_read(area,&first)) return FIG_WLAN_UNKNOWN;
    if (first.field && !hakios_smem_peek(area,first.field,&a,1u)) return FIG_WLAN_UNKNOWN;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (!fig_wlan_layout_read(area,&second) || memcmp(&first,&second,sizeof(first)))
        return FIG_WLAN_UNKNOWN;
    if (!second.field) return FIG_WLAN_ABSENT;
    if (!hakios_smem_peek(area,second.field,&b,1u) || a!=b) return FIG_WLAN_UNKNOWN;
    return (b & 1u) ? FIG_WLAN_DISABLED : FIG_WLAN_ALLOWED;
}
#endif
