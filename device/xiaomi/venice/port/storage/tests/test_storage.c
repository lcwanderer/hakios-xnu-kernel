// SPDX-License-Identifier: MIT
#include "storage_bounds.h"
#include "dirty_runs.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static void test_bounds(void)
{
    const struct storage_layout ok = {
        .capacity = 128, .owner = {8, 100}, .prefix_blocks = 4,
        .suffix_blocks = 2, .log = {4, 8}, .resources = {12, 6},
        .data = {20, 78}
    };
    struct block_span result;
    assert(storage_layout_valid(&ok));
    assert(!storage_layout_valid(NULL));
    assert(!storage_data_range(&ok, (struct block_span){1, 1}, NULL));
    for (uint64_t i = 0; i < 130; ++i) {
        for (uint64_t n = 0; n < 130; ++n) {
            bool expected = n > 0 && i + n <= 78;
            result = (struct block_span){1000, 2000};
            assert(storage_data_range(&ok, (struct block_span){i, n}, &result) == expected);
            assert(storage_data_bytes(&ok, i * STORAGE_BLOCK_BYTES,
                                      n * STORAGE_BLOCK_BYTES, &result) == expected);
            if (expected) {
                assert(result.first == i + 28 && result.count == n);
            } else {
                assert(result.first == 1000 && result.count == 2000);
            }
        }
    }
    assert(!storage_data_bytes(&ok, 1, STORAGE_BLOCK_BYTES, &result));
    assert(!storage_data_bytes(&ok, 0, STORAGE_BLOCK_BYTES - 1, &result));
    assert(!storage_data_bytes(&ok, UINT64_MAX - 4095, STORAGE_BLOCK_BYTES, &result));
    assert(!block_span_contains((struct block_span){UINT64_MAX, 1},
                                (struct block_span){UINT64_MAX, 1}));
    assert(!block_span_contains(ok.owner, (struct block_span){16, UINT64_MAX}));
    struct storage_layout bad = ok;
    bad.owner.first = UINT64_MAX - 20;
    assert(!storage_layout_valid(&bad));
    bad = ok;
    bad.resources.first--;
    assert(!storage_layout_valid(&bad));
    bad = ok;
    bad.resources.count = 9;
    assert(!storage_layout_valid(&bad));
    bad = ok;
    bad.log.first--;
    assert(!storage_layout_valid(&bad));
    bad = ok;
    bad.suffix_blocks--;
    assert(!storage_layout_valid(&bad));
    bad = ok;
    bad.capacity = UINT64_MAX;
    bad.owner.first = UINT64_MAX - bad.owner.count;
    assert(storage_data_range(&bad, (struct block_span){77, 1}, &result));
    assert(result.first == UINT64_MAX - 3 && result.count == 1);
}

struct record {
    struct dirty_map *map;
    size_t n;
    size_t fail_at;
    struct block_span observed[6];
};

static int collect(void *context, struct block_span span)
{
    struct record *r = context;
    assert(r->n < 6 && span.count <= UINT16_MAX);
    assert(block_span_contains((struct block_span){0, r->map->blocks}, span));
    r->observed[r->n++] = span;
    return r->n == r->fail_at ? EIO : 0;
}

static void *new_generation(void *context)
{
    struct dirty_map *map = context;
    assert(!dirty_note(map, (struct block_span){0, 1}));
    return NULL;
}

static int update_after_snapshot(void *context, struct block_span span)
{
    struct record *r = context;
    pthread_t other;
    assert(!pthread_create(&other, NULL, new_generation, r->map));
    assert(!pthread_join(other, NULL));
    return collect(r, span);
}

static int finish_newer_first(void *context, struct block_span span)
{
    struct record *r = context;
    assert(!dirty_note(r->map, (struct block_span){0, 1}));
    assert(!dirty_visit(r->map, collect, context));
    return collect(context, span);
}

static void test_runs(void)
{
    const uint64_t b = DIRTY_BUCKET_BLOCKS;
    const uint64_t blocks = 10 * b + 13;
    struct dirty_bucket storage[11];
    struct dirty_map map;
    struct record r = {.map = &map};
    assert(dirty_init(&map, blocks, storage, 10) == EINVAL);
    assert(dirty_init(&map, UINT64_MAX, storage, 11) == EINVAL);
    assert(dirty_init(&map, 0, storage, 11) == EINVAL);
    assert(!dirty_init(&map, blocks, storage, 11));
    assert(dirty_note(&map, (struct block_span){0, 0}) == ERANGE);
    assert(dirty_note(&map, (struct block_span){blocks, 1}) == ERANGE);
    assert(dirty_note(&map, (struct block_span){1, UINT64_MAX}) == ERANGE);
    assert(dirty_visit(&map, NULL, &r) == EINVAL);
    assert(!dirty_visit(&map, collect, &r) && !r.n);
    assert(!dirty_note(&map, (struct block_span){0, blocks}));
    r.fail_at = 2;
    assert(dirty_visit(&map, collect, &r) == EIO && r.n == 2);
    assert(r.observed[0].first == 0 && r.observed[0].count == 7 * b);
    assert(r.observed[1].first == 7 * b && r.observed[1].count == 3 * b + 13);
    assert(!dirty_visit(&map, collect, &r) && r.n == 3);
    assert(r.observed[2].first == 7 * b && r.observed[2].count == 3 * b + 13);
    assert(!dirty_visit(&map, collect, &r) && r.n == 3);

    r = (struct record){.map = &map};
    assert(!dirty_note(&map, (struct block_span){b - 1, 2}));
    assert(!dirty_note(&map, (struct block_span){blocks - 1, 1}));
    assert(!dirty_visit(&map, collect, &r) && r.n == 2);
    assert(r.observed[0].first == 0 && r.observed[0].count == b * 2);
    assert(r.observed[1].first == b * 10 && r.observed[1].count == 13);

    assert(!dirty_init(&map, blocks, storage, 11));
    r = (struct record){.map = &map};
    assert(!dirty_note(&map, (struct block_span){0, 1}));
    assert(!dirty_visit(&map, update_after_snapshot, &r) && r.n == 1);
    assert(storage[0].written == 2 && storage[0].complete == 1);
    assert(!dirty_visit(&map, collect, &r) && r.n == 2);
    assert(storage[0].complete == 2);
    assert(!dirty_note(&map, (struct block_span){0, 1}));
    assert(!dirty_visit(&map, finish_newer_first, &r) && r.n == 4);
    assert(storage[0].written == 4 && storage[0].complete == 4);
    assert(!dirty_visit(&map, collect, &r) && r.n == 4);

    atomic_store(&storage[0].written, UINT64_MAX);
    assert(dirty_note(&map, (struct block_span){0, 1}) == EOVERFLOW);
    assert(dirty_visit(&map, collect, &r) == EOVERFLOW && r.n == 4);
}

int main(void)
{
    test_bounds();
    test_runs();
    puts("bounds and dirty generation tests passed");
    return 0;
}
