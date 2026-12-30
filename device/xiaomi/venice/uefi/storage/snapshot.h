// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HKV_SNAPSHOT_H
#define HKV_SNAPSHOT_H
#include <stddef.h>
#include <stdint.h>

#define HKV_SNAPSHOT_MAGIC UINT64_C(0x484b56534e503031)
#define HKV_SNAPSHOT_WORKSPACE (2u*1024u*1024u)
struct hkv_snapshot_volume {
    uint32_t pages,reads,plist_bytes,role;
    uint8_t plist_sha256[32];
};
struct hkv_snapshot_report {
    uint64_t magic;
    uint32_t version,status,stage,volumes;
    uint64_t heap_peak;
    struct hkv_snapshot_volume volume[2];
};
_Static_assert(sizeof(struct hkv_snapshot_report)==128,"fixed result size");
// image must be the exact pinned copy made by storage_snapshot.py.
// workspace is 16-byte aligned and private, disjoint from the immutable input
// and the report. The supplied freestanding runtime is single-threaded.
int hkv_snapshot_verify(const void *image,size_t bytes,void *workspace,size_t workspace_bytes,
                        struct hkv_snapshot_report *out);
#endif
