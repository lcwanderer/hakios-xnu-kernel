// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Coalesced Data sync ranges and generation tracking from Venice v30. */
#ifndef PORT_DIRTY_RUNS_H
#define PORT_DIRTY_RUNS_H

#include "storage_bounds.h"
#include <stddef.h>
#include <stdatomic.h>

#define DIRTY_BUCKET_BLOCKS 8192u
#define DIRTY_RUN_LIMIT 7u

struct dirty_bucket {
    _Atomic uint64_t written;
    _Atomic uint64_t complete;
};

struct dirty_map {
    uint64_t blocks;
    size_t count;
    struct dirty_bucket *buckets;
    atomic_bool exhausted;
};

/* Initialize once while no workers are active. Storage belongs to the caller.
 * Return zero on success or a positive errno value on validation failure. */
int dirty_init(struct dirty_map *map, uint64_t blocks, struct dirty_bucket *storage,
               size_t available);
int dirty_note(struct dirty_map *map, struct block_span change);

/* The callback gets one Data-relative interval. A zero result acknowledges
 * exactly the generations sampled before that call. Nonzero stops this pass. */
typedef int (*dirty_ack)(void *context, struct block_span run);
int dirty_visit(struct dirty_map *map, dirty_ack acknowledge, void *context);
#endif
