// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Device-independent extraction of the Venice v30 range checks. */
#ifndef PORT_STORAGE_BOUNDS_H
#define PORT_STORAGE_BOUNDS_H

#include <stdbool.h>
#include <stdint.h>

#define STORAGE_BLOCK_BYTES 4096u

/* Coordinates are in blocks. The owner is relative to the full array.
 * Its children are relative to the owner's first block. */
struct block_span {
    uint64_t first;
    uint64_t count;
};

struct storage_layout {
    uint64_t capacity;
    struct block_span owner;
    uint64_t prefix_blocks;
    uint64_t suffix_blocks;
    struct block_span log;
    struct block_span resources;
    struct block_span data;
};

bool block_span_contains(struct block_span window, struct block_span request);
bool storage_layout_valid(const struct storage_layout *layout);

/* Resolve a Data-relative range into a block index in the outer array.
 * On failure, the output is left untouched. No access is performed. */
bool storage_data_range(const struct storage_layout *layout,
                        struct block_span relative, struct block_span *out);
bool storage_data_bytes(const struct storage_layout *layout, uint64_t offset,
                        uint64_t length, struct block_span *out);
#endif
