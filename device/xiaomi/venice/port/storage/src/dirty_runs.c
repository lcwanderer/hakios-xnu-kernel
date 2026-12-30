// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Host extraction from the generation and run-planning logic of data_io.inc. */
#include "dirty_runs.h"
#include <errno.h>

_Static_assert(DIRTY_BUCKET_BLOCKS * DIRTY_RUN_LIMIT <= UINT16_MAX,
               "run cannot fit the bounded block count");

static size_t needed(uint64_t blocks)
{
    return (size_t)(1 + (blocks - 1) / DIRTY_BUCKET_BLOCKS);
}

int dirty_init(struct dirty_map *map, uint64_t blocks, struct dirty_bucket *storage,
               size_t available)
{
    if (!map || !storage || !blocks || blocks > UINT32_MAX || available < needed(blocks))
        return EINVAL;
    map->blocks = blocks;
    map->count = needed(blocks);
    map->buckets = storage;
    atomic_init(&map->exhausted, false);
    for (size_t i = 0; i < map->count; ++i) {
        atomic_init(&storage[i].written, 0);
        atomic_init(&storage[i].complete, 0);
    }
    return 0;
}

static int ready(const struct dirty_map *m)
{
    if (!m || !m->buckets || !m->blocks || m->blocks > UINT32_MAX ||
        m->count != needed(m->blocks))
        return EINVAL;
    return atomic_load_explicit(&m->exhausted, memory_order_acquire) ? EOVERFLOW : 0;
}

int dirty_note(struct dirty_map *m, struct block_span change)
{
    int err = ready(m);
    if (err)
        return err;
    if (!block_span_contains((struct block_span){0, m->blocks}, change))
        return ERANGE;
    size_t first = (size_t)(change.first / DIRTY_BUCKET_BLOCKS);
    size_t last = (size_t)((change.first + change.count - 1) / DIRTY_BUCKET_BLOCKS);
    for (size_t i = first; i <= last; ++i) {
        _Atomic uint64_t *counter = &m->buckets[i].written;
        uint64_t old = atomic_load_explicit(counter, memory_order_acquire);
        do {
            /* Never let wrap make a pending generation look acknowledged. */
            if (old == UINT64_MAX) {
                atomic_store_explicit(&m->exhausted, true, memory_order_release);
                return EOVERFLOW;
            }
        } while (!atomic_compare_exchange_weak_explicit(counter, &old, old + 1,
                                                        memory_order_acq_rel,
                                                        memory_order_acquire));
    }
    return 0;
}

int dirty_visit(struct dirty_map *m, dirty_ack acknowledge, void *context)
{
    int err = ready(m);
    if (err || !acknowledge)
        return err ? err : EINVAL;
    for (size_t i = 0; i < m->count;) {
        uint64_t snapshot[DIRTY_RUN_LIMIT];
        size_t n = 0;
        while (n < DIRTY_RUN_LIMIT && i + n < m->count) {
            const struct dirty_bucket *b = &m->buckets[i + n];
            uint64_t g = atomic_load_explicit(&b->written, memory_order_acquire);
            if (g <= atomic_load_explicit(&b->complete, memory_order_acquire))
                break;
            snapshot[n++] = g;
        }
        if (!n) {
            ++i;
            continue;
        }
        uint64_t start = (uint64_t)i * DIRTY_BUCKET_BLOCKS;
        uint64_t blocks = (uint64_t)n * DIRTY_BUCKET_BLOCKS;
        if (blocks > m->blocks - start)
            blocks = m->blocks - start;
        if (!blocks || blocks > UINT16_MAX)
            return ERANGE;
        err = acknowledge(context, (struct block_span){start, blocks});
        if (err)
            return err;
        for (size_t k = 0; k < n; ++k) {
            _Atomic uint64_t *counter = &m->buckets[i + k].complete;
            uint64_t done = atomic_load_explicit(counter, memory_order_acquire);
            while (done < snapshot[k] &&
                   !atomic_compare_exchange_weak_explicit(counter, &done, snapshot[k],
                                                          memory_order_acq_rel,
                                                          memory_order_acquire)) {
                /* A later completion wins even if it returned first. */
            }
        }
        i += n;
    }
    return ready(m);
}
