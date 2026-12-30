/* SPDX-License-Identifier: APSL-2.0 */
#ifndef VENICE_APFS_SYNC_STATUS_H
#define VENICE_APFS_SYNC_STATUS_H
#include <stdint.h>
/* As in apfs_rw_sync, return zero or an XNU errno. Existing users of
 * void apfs_rw_sync_all(void) remain source- and ABI-compatible. */
int apfs_rw_sync_all_checked(void);
/* Quiesce further APFS Data mutations before final sync/return. */
void apfs_rw_quiesce_data(void);
/* Return the most recently committed durable XID observed on RW Data mount. */
uint64_t apfs_rw_last_committed_xid(void);

/*
 * Lock-free resource-monitor snapshot exported for loader_return_v3 (VENICE-RESMON).
 * Layout (152 bytes, natural alignment, arm64e):
 *   0x00 data_blk          (uint64_t)    4 KiB file data blocks via VNOP_STRATEGY
 *   0x08 meta_blk          (uint64_t)    4 KiB metadata/dev blocks via rw_dev_write
 *   0x10 fsyncs            (uint64_t)    total fsync/F_FULLFSYNC/F_BARRIERFSYNC calls
 *   0x18 commits           (uint64_t)    completed durable commits
 *   0x20 fsync_wait_max_us (uint64_t)    max fsync wall-time latency (us)
 *   0x28 fsync_wait_tot_us (uint64_t)    cumulative fsync wall-time latency (us)
 *   0x30 top_ino[3]        (uint64_t[3]) top-3 inode numbers by written 4 KiB blocks
 *   0x48 top_blk[3]        (uint64_t[3]) corresponding 4 KiB block counts (descending)
 *   0x60 top_by[3][16]     (char[3][16]) NUL-terminated writer comm names
 *   0x90 mounted           (uint32_t)    1 if RW Data mount active, else 0
 *   0x94 (4 bytes trailing struct padding -> sizeof == 0x98 == 152)
 */
struct venice_apfs_resmon {
	uint64_t data_blk;
	uint64_t meta_blk;
	uint64_t fsyncs;
	uint64_t commits;
	uint64_t fsync_wait_max_us;
	uint64_t fsync_wait_tot_us;
	uint64_t top_ino[3];
	uint64_t top_blk[3];
	char     top_by[3][16];
	uint32_t mounted;
};

/*
 * Sample active RW mount counters without sleeping or taking rm_lock/rm_cmtx/apfs_rw_list_lock.
 * Takes rm_map_spin briefly only to copy and rank Top-3 entries.
 * Returns 1 if an RW mount is active (filling *out), 0 otherwise (zeroing *out).
 */
int apfs_rw_resmon_sample(struct venice_apfs_resmon *out);
#endif
