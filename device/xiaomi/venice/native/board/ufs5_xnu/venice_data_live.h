// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_DATA_LIVE_H
#define VENICE_DATA_LIVE_H
#include <sys/types.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_DATA_LIVE_DEVNAME "ufs_unixnu_data"
#define VENICE_DATA_LIVE_PATH    "/dev/ufs_unixnu_data"

/* Maximum logical unit number permitted by the strictly read-only multi-LUN bridge. */
#define UFS5_RO_LUN_MAX          5u

/* Returns the verified /dev/ufs_unixnu_data block dev_t while armed, else NODEV. */
dev_t ufs5_data_verified_dev(void);
/* Returns the verified live XID observed at boot (or 0 if unverified). */
uint64_t ufs5_data_verified_xid(void);
/* Flushes remaining dirty Data buckets and revokes ufs5_hc Data write grant. */
int ufs5_data_quiesce(void);

/*
 * Strictly read-only multi-LUN exports (LUN 0..5) for cellular EFS/firmware readers.
 * Zero write/erase/discard/sync paths exist. Returns 0 or negative errno.
 */
int ufs5_xnu_ro_lun_read_capacity(uint8_t lun, uint64_t *out_blocks,
    uint32_t *out_block_size);
int ufs5_xnu_ro_lun_read_blocks(uint8_t lun, uint64_t lba,
    uint32_t block_count, void *dst_va, size_t dst_cap);
#endif
