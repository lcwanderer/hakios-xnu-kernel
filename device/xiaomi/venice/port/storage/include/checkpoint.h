// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Read-only APFS container checkpoint metadata. No on-disk structs in the ABI. */
#ifndef PORT_STORAGE_CHECKPOINT_H
#define PORT_STORAGE_CHECKPOINT_H

#include "storage_bounds.h"
#include <stddef.h>

#define CHECKPOINT_MAX_DESCRIPTORS 4096u
#define CHECKPOINT_MAX_MAPS 16u

/* Supply an independently established profile. No identity is inferred from
 * the candidate checkpoint. The callback sees container-relative blocks. */
struct checkpoint_profile {
    uint64_t blocks;
    uint32_t descriptors;
    uint32_t data_blocks;
    uint64_t volume_oid;
    uint8_t container_id[16];
};

struct checkpoint_result {
    uint64_t transaction;
    uint64_t object_map;
    uint32_t descriptor_block;
    uint32_t maps;
    uint32_t entries;
};

enum checkpoint_status {
    CHECKPOINT_OK = 0,
    CHECKPOINT_BAD_PROFILE,
    CHECKPOINT_SHORT_READ,
    CHECKPOINT_BAD_PRIMARY,
    CHECKPOINT_BAD_DESCRIPTOR,
    CHECKPOINT_AMBIGUOUS,
    CHECKPOINT_STALE,
    CHECKPOINT_BAD_MAP,
    CHECKPOINT_BAD_MAPPING,
    CHECKPOINT_MISSING_OBJECT
};

/* Copy exactly STORAGE_BLOCK_BYTES to destination and return that length.
 * Any other value means the read failed. Memory must stay stable for a scan. */
typedef size_t (*checkpoint_read)(void *context, uint64_t index,
                                  uint8_t *destination);

/* The result is published only after every required check has passed.
 * This is a metadata inspection operation, never a write or mount grant. */
enum checkpoint_status checkpoint_inspect(const struct checkpoint_profile *profile,
                                          checkpoint_read read, void *context,
                                          struct checkpoint_result *out);
#endif
