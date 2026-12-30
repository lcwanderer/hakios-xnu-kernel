// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_UFS5_TEST_DATA_H
#define VENICE_UFS5_TEST_DATA_H
#include "ufs5_hc.h"

#define VENICE_DATA_FIRST_LBA UINT64_C(82499328)
#define VENICE_DATA_END_LBA   UINT64_C(126523136)
#define VENICE_DATA_BLOCKS    (VENICE_DATA_END_LBA - VENICE_DATA_FIRST_LBA)

#define VENICE_DATA_SYNC_BLOCKS               8192u /* 32 MiB */
#define VENICE_DATA_SYNC_COALESCE_MAX_BUCKETS 7u    /* 57,344 <= 65,535 */

struct ufs5_hc_data_stats {
	uint64_t pre_us;
	uint64_t hw_dbr_us;
	uint64_t post_us;
	uint64_t cc_us;
	uint64_t last_lba;
	uint32_t last_blks;
	uint32_t sync_inflight;
	uint32_t polls;
	uint32_t sleeps;
	uint32_t sync_cmds;
	uint32_t sync_blocks;
	uint8_t  timed_out;
	uint8_t  used_block_sleep;
};

struct ufs5_hc_data_counters {
	uint64_t sync_cmds_total;
	uint64_t sync_blocks_total;
	uint64_t sync_coalesced_buckets;
	uint64_t timeouts_total;
	uint64_t coh_data_skip_total;
	uint32_t coh_optin;
	uint32_t sleep_allowed;
};

/* The device owner verifies the GPT and current APFS checkpoint before calling.
 * UUIDs are the two 16-byte on-media fields, not textual strings. Absolute LBAs.
 * All int results use the HC convention (0 or negative errno). */
int ufs5_hc_data_register(struct ufs5_hc *hc, uint8_t lun, uint64_t first, uint64_t end,
    const uint8_t *nx_uuid, const uint8_t *volume_uuid, uint64_t xid);
bool ufs5_hc_data_armed(const struct ufs5_hc *hc);
/* No new writes after revocation begins. Drain current users and retry -EBUSY. */
int ufs5_hc_data_revoke(struct ufs5_hc *hc);
int ufs5_hc_data_read_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t block_count, const struct ufs5_dma_seg *segs,
    size_t nsegs, bool force_read16);
int ufs5_hc_data_write_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t block_count, const struct ufs5_dma_seg *segs,
    size_t nsegs, bool force_write16);
int ufs5_hc_data_sync_cache10_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun);

/* Wave 3 v19 telemetry & opt-in controls (zero change to struct ufs5_hc ABI). */
void ufs5_hc_data_last_slot_stats(uint32_t slot, struct ufs5_hc_data_stats *out);
void ufs5_hc_data_set_coh_optin(bool enabled);
void ufs5_hc_data_set_sleep_allowed(bool enabled);
void ufs5_hc_data_get_counters(struct ufs5_hc_data_counters *out);
#endif
