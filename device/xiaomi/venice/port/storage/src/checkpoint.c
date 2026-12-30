// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Portable, read-only adaptation of vdl_nx_geometry and vdl_verify_checkpoint.
 * Decode little-endian fields directly to avoid alignment and host ABI assumptions. */
#include "checkpoint.h"
#include <string.h>

#define NX_TYPE UINT32_C(0x80000001)
#define MAP_TYPE UINT32_C(0x4000000c)
#define SPACE_TYPE UINT32_C(0x80000005)
#define REAPER_TYPE UINT32_C(0x80000011)
#define MAP_BYTES 40u
#define HEADER_BYTES 40u
#define MAX_ENTRIES ((STORAGE_BLOCK_BYTES - HEADER_BYTES) / MAP_BYTES)

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const uint8_t *p)
{
    return le32(p) | (uint64_t)le32(p + 4) << 32;
}

/* Fletcher-64 detects torn metadata. It does not authenticate the source. */
static bool intact(const uint8_t *b)
{
    const uint64_t mod = UINT32_MAX;
    uint64_t first = 0, second = 0;
    for (size_t i = 8; i < STORAGE_BLOCK_BYTES; i += 4) {
        first += le32(b + i);
        second += first;
    }
    /* At 4 KiB both sums fit in uint64_t before reduction. */
    uint64_t lo = mod - (first + second) % mod;
    uint64_t hi = mod - (first + lo) % mod;
    return le64(b) == (lo | (hi << 32));
}

static bool ring(uint32_t count, uint32_t index, uint32_t length, uint32_t next)
{
    return index < count && length && length <= count &&
           ((uint64_t)index + length) % count == next;
}

static bool profile_ok(const struct checkpoint_profile *p)
{
    static const uint8_t empty[16] = {0};
    return p && p->descriptors >= 2 && p->descriptors <= CHECKPOINT_MAX_DESCRIPTORS &&
           p->data_blocks >= 2 && p->data_blocks < UINT32_C(0x80000000) &&
           p->blocks > UINT64_C(1) + p->descriptors + p->data_blocks &&
           p->blocks <= UINT64_MAX / STORAGE_BLOCK_BYTES && p->volume_oid &&
           memcmp(p->container_id, empty, sizeof(empty)) != 0;
}

static bool geometry(const uint8_t *nx, const struct checkpoint_profile *p)
{
    uint64_t xid = le64(nx + 16);
    uint64_t data_start = UINT64_C(1) + p->descriptors;
    uint64_t omap = le64(nx + 160);
    uint32_t length = le32(nx + 140);
    return le64(nx + 8) == 1 && le32(nx + 24) == NX_TYPE && le32(nx + 28) == 0 &&
           xid && xid != UINT64_MAX && le64(nx + 96) == xid + 1 &&
           !memcmp(nx + 32, "NXSB", 4) && le32(nx + 36) == STORAGE_BLOCK_BYTES &&
           le64(nx + 40) == p->blocks && le64(nx + 48) == 0 &&
           le64(nx + 56) == 0 && le64(nx + 64) == 2 &&
           !memcmp(nx + 72, p->container_id, 16) &&
           le32(nx + 104) == p->descriptors && le32(nx + 108) == p->data_blocks &&
           le64(nx + 112) == 1 && le64(nx + 120) == data_start &&
           length >= 2 && length <= CHECKPOINT_MAX_MAPS + 1 &&
           ring(p->descriptors, le32(nx + 136), length, le32(nx + 128)) &&
           ring(p->data_blocks, le32(nx + 144), le32(nx + 148), le32(nx + 132)) &&
           le64(nx + 152) && le64(nx + 168) && le64(nx + 152) != le64(nx + 168) &&
           omap >= data_start + p->data_blocks && omap < p->blocks &&
           le64(nx + 184) == p->volume_oid;
}

struct mapped {
    uint64_t oid;
    uint32_t first;
    uint32_t length;
};

/* Mapping positions are compared relative to the start of the active ring,
 * even when the active range wraps through slot zero. A single mapped object
 * cannot cross the physical end of the ring. */
static bool mapping_ok(const uint8_t *entry, const uint8_t *nx,
                       const struct mapped *prior, size_t used, struct mapped *out)
{
    const uint64_t base = le64(nx + 120);
    const uint64_t slot = le64(entry + 32);
    const uint64_t oid = le64(entry + 24);
    const uint32_t bytes = le32(entry + 8);
    const uint32_t blocks = bytes / STORAGE_BLOCK_BYTES;
    const uint32_t size = le32(nx + 108);
    if (!oid || !blocks || blocks > 16 || bytes % STORAGE_BLOCK_BYTES ||
        le32(entry + 12) || slot < base || slot - base >= size ||
        blocks > size - (slot - base))
        return false;
    const uint32_t first = (uint32_t)(slot - base);
    const uint32_t relative =
        (uint32_t)(((uint64_t)first + size - le32(nx + 144)) % size);
    if (!block_span_contains((struct block_span){0, le32(nx + 148)},
                             (struct block_span){relative, blocks}))
        return false;
    for (size_t i = 0; i < used; ++i) {
        if (oid == prior[i].oid ||
            (first < prior[i].first + prior[i].length &&
             prior[i].first < first + blocks))
            return false;
    }
    *out = (struct mapped){oid, first, blocks};
    return true;
}

enum checkpoint_status checkpoint_inspect(const struct checkpoint_profile *p,
                                          checkpoint_read read, void *context,
                                          struct checkpoint_result *out)
{
    if (!read || !out || !profile_ok(p))
        return CHECKPOINT_BAD_PROFILE;

    uint8_t primary[STORAGE_BLOCK_BYTES], scratch[STORAGE_BLOCK_BYTES];
    uint8_t live[STORAGE_BLOCK_BYTES];
    if (read(context, 0, primary) != sizeof(primary))
        return CHECKPOINT_SHORT_READ;
    if (!intact(primary) || !geometry(primary, p))
        return CHECKPOINT_BAD_PRIMARY;

    struct checkpoint_result r = {0};
    bool ambiguous = false;
    for (uint32_t i = 1; i <= p->descriptors; ++i) {
        if (read(context, i, scratch) != sizeof(scratch))
            return CHECKPOINT_SHORT_READ;
        if (memcmp(scratch + 32, "NXSB", 4) || !intact(scratch))
            continue;
        if (!geometry(scratch, p))
            return CHECKPOINT_BAD_DESCRIPTOR;
        uint64_t xid = le64(scratch + 16);
        if (xid == r.transaction) {
            ambiguous = true;
        } else if (xid > r.transaction) {
            r.transaction = xid;
            r.descriptor_block = i;
            ambiguous = false;
            memcpy(live, scratch, sizeof(live));
        }
    }
    if (ambiguous)
        return CHECKPOINT_AMBIGUOUS;
    if (r.transaction < 2 || r.transaction < le64(primary + 16))
        return CHECKPOINT_STALE;
    if (r.transaction == le64(primary + 16) && memcmp(primary, live, sizeof(live)))
        return CHECKPOINT_AMBIGUOUS;

    const uint32_t start = le32(live + 136);
    r.maps = le32(live + 140) - 1;
    r.object_map = le64(live + 160);
    if (1u + (start + r.maps) % p->descriptors != r.descriptor_block)
        return CHECKPOINT_BAD_DESCRIPTOR;
    struct mapped prior[CHECKPOINT_MAX_MAPS * MAX_ENTRIES];
    bool space = false, reaper = false;
    for (uint32_t i = 0; i < r.maps; ++i) {
        uint32_t address = 1u + (start + i) % p->descriptors;
        if (read(context, address, scratch) != sizeof(scratch))
            return CHECKPOINT_SHORT_READ;
        uint32_t count = le32(scratch + 36);
        if (!intact(scratch) || le64(scratch + 8) != address ||
            le64(scratch + 16) != r.transaction || le32(scratch + 24) != MAP_TYPE ||
            le32(scratch + 28) || le32(scratch + 32) != (uint32_t)(i + 1 == r.maps) ||
            !count || count > MAX_ENTRIES)
            return CHECKPOINT_BAD_MAP;
        for (uint32_t j = 0; j < count; ++j) {
            const uint8_t *m = scratch + HEADER_BYTES + j * MAP_BYTES;
            if (!mapping_ok(m, live, prior, r.entries, &prior[r.entries]))
                return CHECKPOINT_BAD_MAPPING;
            uint64_t oid = prior[r.entries++].oid;
            if (le32(m) == SPACE_TYPE && oid == le64(live + 152))
                space = true;
            if (le32(m) == REAPER_TYPE && oid == le64(live + 168))
                reaper = true;
        }
    }
    if (!space || !reaper)
        return CHECKPOINT_MISSING_OBJECT;
    *out = r;
    return CHECKPOINT_OK;
}
