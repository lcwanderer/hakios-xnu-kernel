// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "resident.h"

#define MB UINT64_C(1048576)
#define PAGE UINT64_C(4096)
#define WB UINT64_C(8)
#define MAX_ROWS 1024u
#define FDT_MAX (2*MB-UINT64_C(0x40000)-32936u)
enum { LOADER_DATA=2, BS_CODE=3, BS_DATA=4, CONVENTIONAL=7 };

static int valid(struct hrm_span x) { return x.bytes && x.bytes <= UINT64_MAX-x.base; }
static uint64_t end(struct hrm_span x) { return x.base+x.bytes; }
static int equal(struct hrm_span a, struct hrm_span b) {
    return a.base == b.base && a.bytes == b.bytes;
}
static int contains(struct hrm_span a, struct hrm_span b) {
    return a.base <= b.base && end(a) >= end(b);
}
static int overlap(struct hrm_span a, struct hrm_span b) {
    return a.base < end(b) && b.base < end(a);
}

static uint32_t boundaries(const struct hrm_layout *p) {
    if (!p || !valid(p->image) || !valid(p->gki) || !valid(p->dtb) || !valid(p->initrd) ||
        !valid(p->window) || !valid(p->source) || !valid(p->stack)) return HRM_INVALID;
    uint32_t r=0;
    if (p->image.base != HRM_IMAGE_BASE || end(p->image) != end(p->gki) ||
        p->image.bytes != p->copied_bytes || p->copied_bytes > UINT32_MAX ||
        p->copied_bytes % PAGE || end(p->image) > HRM_KERNEL_END) r |= HRM_IMAGE;
    if (p->gki.base != HRM_GKI || p->gki.bytes != HRM_GKI_BYTES ||
        p->stock_file_bytes != HRM_GKI_FILE || !contains(p->image,p->gki) ||
        p->gki.base % (2*MB)) r |= HRM_FALLBACK;
    if (p->dtb.base % 8 || p->dtb.bytes < 76 || p->dtb.bytes > FDT_MAX ||
        p->dtb.base < HRM_GKI || p->dtb.base >= UINT64_C(0xd7600000) ||
        end(p->image) > p->dtb.base || end(p->dtb) > HRM_KERNEL_END) r |= HRM_DTB;
    if (p->initrd.base % PAGE || p->initrd.base < end(p->dtb) ||
        end(p->initrd) > HRM_KERNEL_END || p->initrd.base < end(p->image)) r |= HRM_INITRD;
    if (p->window.base != HRM_WINDOW || p->window.bytes != HRM_CAPACITY ||
        !contains(p->image,p->window) || end(p->window)>p->gki.base ||
#ifdef VENICE_PUBLIC_SESSION
        p->top_offset != 0x1698000 ||
        p->top_offset % 16384 || p->top_offset > HRM_CAPACITY-64*MB)
#else
        p->top_offset % 16384 || p->top_offset < 0x1834000 || p->top_offset > HRM_CAPACITY-64*MB)
#endif
        r |= HRM_WINDOW_BAD;
    if (p->source.base != HRM_SOURCE || end(p->window) != p->source.base ||
        (p->source.bytes != 20*MB && p->source.bytes != 21*MB && p->source.bytes != 25*MB) ||
        p->payload_bytes < 8 || p->payload_bytes % 8 || p->payload_bytes > p->source.bytes || end(p->source) > p->stack.base)
        r |= HRM_SOURCE_BAD;
    if (end(p->stack) != HRM_STACK_LIMIT || p->stack.bytes != 256*1024 ||
        end(p->stack) > p->gki.base || p->stack.base <= end(p->source)) r |= HRM_STACK;
    return r;
}

uint32_t hrm_geometry(const struct hrm_layout *p, const struct hrm_span *banks, size_t nbanks,
                      const struct hrm_span *excluded, size_t nexcluded) {
    uint32_t r=boundaries(p);
    if (r == HRM_INVALID || !banks || !nbanks || nbanks>MAX_ROWS ||
        (nexcluded && !excluded) || nexcluded>MAX_ROWS) return HRM_INVALID;
    unsigned cover=0;
    for (size_t i=0; i<nbanks; ++i) {
        if (!valid(banks[i])) return HRM_INVALID;
        // Require a single unambiguous bank, not a union of adjacent ranges.
        if (contains(banks[i],p->image) && contains(banks[i],p->dtb) &&
            contains(banks[i],p->initrd)) ++cover;
        else if (overlap(banks[i],p->image) || overlap(banks[i],p->dtb) ||
                 overlap(banks[i],p->initrd)) r |= HRM_BANK;
    }
    if (cover != 1) r |= HRM_BANK;
    for (size_t i=0; i<nexcluded; ++i) {
        if (!valid(excluded[i])) return HRM_INVALID;
        if (overlap(p->image,excluded[i]) || overlap(p->dtb,excluded[i]) ||
            overlap(p->initrd,excluded[i])) r |= HRM_RESERVED;
    }
    return r;
}

uint32_t hrm_compare_handoff(const struct hrm_layout *p, const struct hrm_handoff *a) {
    uint32_t r=boundaries(p);
    if (r == HRM_INVALID || !a || !valid(a->outer) || !valid(a->fallback) ||
        !valid(a->dtb) || !valid(a->initrd)) return HRM_INVALID;
    if (!equal(p->image,a->outer) || !equal(p->gki,a->fallback) ||
        !equal(p->dtb,a->dtb) || !equal(p->initrd,a->initrd)) r |= HRM_MISMATCH;
    if (overlap(a->fallback,p->window) || overlap(a->fallback,p->source) ||
        overlap(a->fallback,p->stack)) r |= HRM_OLD_GKI;
    return r;
}

// These checks describe this proposed resident layout, not generic EFI maps.
static uint32_t descriptor_check(const struct hrm_layout *p, const struct hrm_desc *map,
                                 size_t n, int after) {
    if (!map || !n || n > MAX_ROWS) return HRM_MAP;
    const uint32_t phase=after ? HRM_AFTER : HRM_BEFORE;
    uint64_t cursor=HRM_FD_BASE;
    unsigned windows=0, sources=0;
    for (size_t i=0; i<n; ++i) {
        const struct hrm_desc *d=&map[i];
        struct hrm_span x=d->span;
        if (!valid(x) || x.base!=cursor || (x.base|x.bytes)%PAGE ||
            end(x)>HRM_STACK_LIMIT || d->type>15) return HRM_MAP;
        cursor=end(x);
        if (i==0 && (d->type!=BS_CODE || x.bytes!=4*MB || d->attribute!=WB)) return HRM_MAP;
        if (x.base<HRM_WINDOW && end(x)>HRM_FD_BASE+4*MB &&
            (d->type!=BS_DATA || end(x)>HRM_WINDOW || d->attribute!=WB)) return HRM_MAP;
        if (overlap(x,p->stack) && (d->type!=BS_DATA || d->attribute!=WB ||
                                  !contains(x,p->stack))) return HRM_MAP;
        if (overlap(x,p->window)) {
            if (d->type!=(uint64_t)(after ? LOADER_DATA : CONVENTIONAL) || d->attribute!=WB ||
                x.base!=HRM_WINDOW || (end(x)!=HRM_SOURCE && !(after && end(x)==end(p->source))))
                return phase;
            ++windows;
        }
        if (overlap(x,p->source)) {
            if (d->type!=LOADER_DATA || d->attribute!=WB || end(x)!=end(p->source) ||
                (x.base!=HRM_SOURCE && !(after && x.base==HRM_WINDOW))) return phase;
            ++sources;
        }
    }
    if (cursor!=HRM_STACK_LIMIT) return HRM_MAP;
    return windows==1 && sources==1 ? 0 : phase;
}

uint32_t hrm_compare_maps(const struct hrm_layout *p,
                          const struct hrm_desc *before, size_t n_before,
                          const struct hrm_claim *claim,
                          const struct hrm_desc *after, size_t n_after) {
    uint32_t r=boundaries(p);
    if (r) return r;
    if (!claim || claim->status || claim->type!=LOADER_DATA ||
        claim->base!=HRM_WINDOW || claim->pages!=HRM_CAPACITY/PAGE) r |= HRM_CLAIM;
    r |= descriptor_check(p,before,n_before,0);
    r |= descriptor_check(p,after,n_after,1);
    // These snapshots bracket one allocation, with no intervening service.
    // Ignore descriptor splitting/merging, but reject a change of any byte's
    // memory type or attributes outside the exact claimed window.
    if (r) return r;
    size_t i=0, j=0;
    uint64_t cursor=HRM_FD_BASE;
    while (i<n_before && j<n_after) {
        const uint64_t a=end(before[i].span), b=end(after[j].span);
        const uint64_t limit=a<b ? a : b;
        if ((cursor<HRM_WINDOW || limit>HRM_SOURCE) &&
            (before[i].type!=after[j].type || before[i].attribute!=after[j].attribute))
            return HRM_AFTER;
        cursor=limit;
        if (a==limit) ++i;
        if (b==limit) ++j;
    }
    return (cursor == HRM_STACK_LIMIT && i==n_before && j==n_after) ? 0 : HRM_MAP;
}
