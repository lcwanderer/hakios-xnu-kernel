// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Adapted from the v30 log-window and Data predicates. See SOURCES.md. */
#include "storage_bounds.h"

static bool valid(struct block_span s)
{
    return s.count != 0 && s.count <= UINT64_MAX - s.first;
}

bool block_span_contains(struct block_span window, struct block_span request)
{
    if (!valid(window) || !valid(request) || request.first < window.first)
        return false;
    const uint64_t skip = request.first - window.first;
    return skip < window.count && request.count <= window.count - skip;
}

static bool before(struct block_span left, struct block_span right)
{
    return left.first < right.first && left.count <= right.first - left.first;
}

bool storage_layout_valid(const struct storage_layout *l)
{
    if (!l || !l->prefix_blocks || !l->suffix_blocks ||
        !block_span_contains((struct block_span){0, l->capacity}, l->owner))
        return false;

    const struct block_span owner = {0, l->owner.count};
    if (!block_span_contains(owner, l->log) ||
        !block_span_contains(owner, l->resources) ||
        !block_span_contains(owner, l->data))
        return false;

    /* Independent of the origin of the owner. Leave the last guard intact. */
    return l->prefix_blocks <= l->log.first &&
           before(l->log, l->resources) && before(l->resources, l->data) &&
           l->suffix_blocks == owner.count - l->data.first - l->data.count;
}

bool storage_data_range(const struct storage_layout *l,
                        struct block_span relative, struct block_span *out)
{
    if (!out || !storage_layout_valid(l) ||
        !block_span_contains((struct block_span){0, l->data.count}, relative))
        return false;

    /* Both sums are bounded by the validated parent extent. */
    *out = (struct block_span){
        l->owner.first + l->data.first + relative.first, relative.count
    };
    return true;
}

bool storage_data_bytes(const struct storage_layout *l, uint64_t offset,
                        uint64_t length, struct block_span *out)
{
    if (offset % STORAGE_BLOCK_BYTES || length % STORAGE_BLOCK_BYTES ||
        length > UINT64_MAX - offset)
        return false;
    return storage_data_range(l, (struct block_span){
        offset / STORAGE_BLOCK_BYTES, length / STORAGE_BLOCK_BYTES
    }, out);
}
