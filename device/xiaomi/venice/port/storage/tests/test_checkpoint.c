// SPDX-License-Identifier: MIT
/* Entirely synthetic metadata. There is no backing file or device. */
#include "checkpoint.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { DESCRIPTORS = 6, DATA = 9, BLOCKS = 24, LIVE = 2 };
struct fixture {
    struct checkpoint_profile expected;
    uint8_t block[DESCRIPTORS + 1][STORAGE_BLOCK_BYTES];
    unsigned reads;
    unsigned fail_at;
};

static void put32(uint8_t *p, uint32_t x)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(x >> (i * 8));
}

static void put64(uint8_t *p, uint64_t x)
{
    put32(p, (uint32_t)x);
    put32(p + 4, (uint32_t)(x >> 32));
}

/* Independent weighted-sum form of the metadata checksum. */
static void seal(uint8_t *p)
{
    const uint64_t m = UINT32_MAX;
    uint64_t a = 0, b = 0;
    for (unsigned j = 8; j < STORAGE_BLOCK_BYTES; j += 4) {
        uint64_t x = 0;
        for (int k = 3; k >= 0; --k)
            x = 256 * x + p[j + k];
        a = (a + x) % m;
        b = (b + x * ((STORAGE_BLOCK_BYTES - j) / 4)) % m;
    }
    uint64_t low = m - (a + b) % m;
    put32(p, (uint32_t)low);
    put32(p + 4, (uint32_t)(m - (a + low) % m));
}

static void super(struct fixture *f, unsigned block, uint64_t xid)
{
    uint8_t *p = f->block[block];
    memset(p, 0, STORAGE_BLOCK_BYTES);
    put64(p + 8, 1);
    put64(p + 16, xid);
    put32(p + 24, UINT32_C(0x80000001));
    memcpy(p + 32, "NXSB", 4);
    put32(p + 36, STORAGE_BLOCK_BYTES);
    put64(p + 40, BLOCKS);
    put64(p + 64, 2);
    memcpy(p + 72, f->expected.container_id, 16);
    put64(p + 96, xid + 1);
    put32(p + 104, DESCRIPTORS);
    put32(p + 108, DATA);
    put64(p + 112, 1);
    put64(p + 120, 1 + DESCRIPTORS);
    /* Descriptor slots 5,0,1 and data slots 8,0,1 each wrap once. */
    put32(p + 128, 2);
    put32(p + 132, 2);
    put32(p + 136, 5);
    put32(p + 140, 3);
    put32(p + 144, 8);
    put32(p + 148, 3);
    put64(p + 152, 5);
    put64(p + 160, 18);
    put64(p + 168, 9);
    put64(p + 184, f->expected.volume_oid);
    seal(p);
}

static void map(struct fixture *f, unsigned block, bool last)
{
    uint8_t *p = f->block[block];
    put64(p + 8, block);
    put64(p + 16, 3);
    put32(p + 24, UINT32_C(0x4000000c));
    put32(p + 32, last);
    put32(p + 36, 1);
    put32(p + 40, last ? UINT32_C(0x80000011) : UINT32_C(0x80000005));
    put32(p + 48, (last ? 2u : 1u) * STORAGE_BLOCK_BYTES);
    put64(p + 64, last ? 9 : 5);
    put64(p + 72, last ? 7 : 15);
    seal(p);
}

static void reset(struct fixture *f)
{
    memset(f, 0, sizeof(*f));
    f->expected = (struct checkpoint_profile){
        .blocks = BLOCKS, .descriptors = DESCRIPTORS, .data_blocks = DATA,
        .volume_oid = 41
    };
    for (unsigned i = 0; i < 16; ++i)
        f->expected.container_id[i] = (uint8_t)(i + 1);
    super(f, 0, 1);
    super(f, 4, 1);
    super(f, LIVE, 3);
    map(f, 6, false);
    map(f, 1, true);
}

static size_t read_block(void *arg, uint64_t block, uint8_t *dst)
{
    struct fixture *f = arg;
    assert(block <= DESCRIPTORS);
    if (++f->reads == f->fail_at)
        return STORAGE_BLOCK_BYTES - 1;
    memcpy(dst, f->block[block], STORAGE_BLOCK_BYTES);
    return STORAGE_BLOCK_BYTES;
}

static unsigned cases;
static void expect(struct fixture *f, enum checkpoint_status want)
{
    struct checkpoint_result out = {88, 99, 77, 66, 55};
    assert(checkpoint_inspect(&f->expected, read_block, f, &out) == want);
    if (want == CHECKPOINT_OK) {
        assert(out.transaction == 3 && out.object_map == 18);
        assert(out.descriptor_block == LIVE && out.maps == 2 && out.entries == 2);
        assert(f->reads == 1 + DESCRIPTORS + 2);
    } else {
        assert(out.transaction == 88 && out.object_map == 99 &&
               out.descriptor_block == 77 && out.maps == 66 && out.entries == 55);
    }
    ++cases;
}

static void bad32(struct fixture *f, unsigned slot, unsigned off, uint32_t value,
                  enum checkpoint_status why)
{
    reset(f);
    put32(f->block[slot] + off, value);
    seal(f->block[slot]);
    expect(f, why);
}

int main(void)
{
    struct fixture f;
    reset(&f);
    expect(&f, CHECKPOINT_OK);
    reset(&f);
    super(&f, 0, 3);
    expect(&f, CHECKPOINT_OK);
    reset(&f);
    super(&f, 5, 4);
    f.block[5][200] ^= 1;
    expect(&f, CHECKPOINT_OK);
    reset(&f);
    f.block[0][100] ^= 1;
    expect(&f, CHECKPOINT_BAD_PRIMARY);
    reset(&f);
    f.block[LIVE][200] ^= 1;
    expect(&f, CHECKPOINT_STALE);
    reset(&f);
    f.expected.container_id[0] ^= 1;
    expect(&f, CHECKPOINT_BAD_PRIMARY);
    reset(&f);
    memset(f.expected.container_id, 0, 16);
    expect(&f, CHECKPOINT_BAD_PROFILE);
    reset(&f);
    f.expected.descriptors = CHECKPOINT_MAX_DESCRIPTORS + 1;
    expect(&f, CHECKPOINT_BAD_PROFILE);
    reset(&f);
    f.expected.blocks = UINT64_MAX;
    expect(&f, CHECKPOINT_BAD_PROFILE);
    reset(&f);
    super(&f, 3, 3);
    expect(&f, CHECKPOINT_AMBIGUOUS);
    reset(&f);
    super(&f, 0, 4);
    expect(&f, CHECKPOINT_STALE);
    reset(&f);
    super(&f, 0, 3);
    put64(f.block[0] + 160, 19);
    seal(f.block[0]);
    expect(&f, CHECKPOINT_AMBIGUOUS);
    reset(&f);
    super(&f, LIVE, UINT64_MAX);
    expect(&f, CHECKPOINT_BAD_DESCRIPTOR);
    reset(&f);
    f.block[1][160] ^= 1;
    expect(&f, CHECKPOINT_BAD_MAP);
    reset(&f);
    put32(f.block[LIVE] + 128, 3);
    put32(f.block[LIVE] + 136, 0);
    seal(f.block[LIVE]);
    expect(&f, CHECKPOINT_BAD_DESCRIPTOR);
    for (unsigned i = 1; i <= DESCRIPTORS + 3; ++i) {
        reset(&f);
        f.fail_at = i;
        expect(&f, CHECKPOINT_SHORT_READ);
    }
    bad32(&f, LIVE, 24, 1, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 36, 512, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 40, BLOCKS - 1, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 48, 1, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 56, 1, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 64, 7, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 96, 3, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 104, 3, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 128, 0, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 132, 0, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 136, DESCRIPTORS, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 140, 1, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 144, DATA, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 148, 0, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 160, BLOCKS, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, LIVE, 184, 0, CHECKPOINT_BAD_DESCRIPTOR);
    bad32(&f, 6, 8, 1, CHECKPOINT_BAD_MAP);
    bad32(&f, 6, 16, 2, CHECKPOINT_BAD_MAP);
    bad32(&f, 6, 24, 0, CHECKPOINT_BAD_MAP);
    bad32(&f, 6, 32, 1, CHECKPOINT_BAD_MAP);
    bad32(&f, 1, 32, 0, CHECKPOINT_BAD_MAP);
    bad32(&f, 1, 36, 0, CHECKPOINT_BAD_MAP);
    bad32(&f, 1, 36, 102, CHECKPOINT_BAD_MAP);
    bad32(&f, 6, 48, 0, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 6, 48, STORAGE_BLOCK_BYTES + 1, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 6, 48, 17u * STORAGE_BLOCK_BYTES, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 6, 48, 2u * STORAGE_BLOCK_BYTES, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 6, 64, 0, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 6, 72, 6, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 6, 72, 16, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 6, 72, 12, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 6, 72, 8, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 1, 64, 5, CHECKPOINT_BAD_MAPPING);
    bad32(&f, 1, 64, 7, CHECKPOINT_MISSING_OBJECT);
    bad32(&f, 1, 40, 5, CHECKPOINT_MISSING_OBJECT);
    printf("checkpoint inspection passed %u cases\n", cases);
    return 0;
}
