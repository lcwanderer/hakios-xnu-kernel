// SPDX-License-Identifier: BSD-2-Clause-Patent
/* One request per command. No partial DMA before a later SG fails validation. */
static int data_request(const struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t count, const struct ufs5_dma_seg *segs, size_t n)
{
	if (!data_geometry(hc, lun, slot) || !data_range(lba, count)) return -EROFS;
	if (count > UFS5_MAX_XFER_BYTES / UFS5_BLOCK_BYTES ||
	    !data_sg_valid(hc, count * UFS5_BLOCK_BYTES, segs, n)) return -EINVAL;
	return 0;
}

static inline void
data_slot_timing_begin(uint32_t slot, uint64_t t_api0)
{
	if (slot < UFS5_HW_QUEUE_DEPTH) {
		memset(&data_gate.slot_stats[slot], 0, sizeof(data_gate.slot_stats[slot]));
		data_gate.slot_t0_us[slot] = t_api0;
		data_gate.slot_post0_us[slot] = 0u;
	}
}

static inline void
data_slot_timing_end(uint32_t slot, uint64_t t_api0)
{
	if (slot < UFS5_HW_QUEUE_DEPTH) {
		uint64_t t_end = hc_now_us();
		uint64_t post0 = data_gate.slot_post0_us[slot];
		struct ufs5_hc_data_stats *st = &data_gate.slot_stats[slot];

		if (post0 != 0u) {
			st->post_us = (t_end >= post0) ? (t_end - post0) : 0u;
		} else {
			st->pre_us = (t_api0 != 0u && t_end >= t_api0) ? (t_end - t_api0) : 0u;
			st->hw_dbr_us = 0u;
			st->post_us = 0u;
			st->polls = 0u;
			st->sleeps = 0u;
		}
		data_gate.slot_t0_us[slot] = 0u;
		data_gate.slot_post0_us[slot] = 0u;
	}
}

int
ufs5_hc_data_read_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t count, const struct ufs5_dma_seg *segs,
    size_t n, bool force_read16)
{
	uint64_t t_api0 = hc_now_us();
	int rc = data_request(hc, slot, lun, lba, count, segs, n);
	if (rc) return rc;
	data_slot_timing_begin(slot, t_api0);
	rc = submit_read_chunk_slot(hc, slot, lun, lba, count, count * UFS5_BLOCK_BYTES,
	    segs, n, force_read16, true);
	data_slot_timing_end(slot, t_api0);
	return rc;
}

int
ufs5_hc_data_write_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t count, const struct ufs5_dma_seg *segs,
    size_t n, bool force_write16)
{
	uint64_t t_api0 = hc_now_us();
	int rc = data_request(hc, slot, lun, lba, count, segs, n);
	if (rc) return rc;
	rc = data_enter(hc, lun, slot);
	if (rc) return rc;
	data_slot_timing_begin(slot, t_api0);
	rc = submit_write_chunk_slot(hc, slot, lun, lba, count, count * UFS5_BLOCK_BYTES,
	    segs, n, force_write16, true);
	if (!rc) {
		uint32_t rel = (uint32_t)(lba - VENICE_DATA_FIRST_LBA);
		uint32_t first_b = rel / DATA_SYNC_BLOCKS;
		uint32_t last_b = (rel + count - 1u) / DATA_SYNC_BLOCKS;
		for (uint32_t i = first_b; i <= last_b; i++)
			(void)__atomic_fetch_add(&data_gate.dirty_gen[i], 1u, __ATOMIC_RELEASE);
	}
	rc = data_leave(hc, rc);
	data_slot_timing_end(slot, t_api0);
	return rc;
}

int
ufs5_hc_data_sync_cache10_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun)
{
	uint64_t sync_pre_us = 0u, sync_hw_dbr_us = 0u, sync_post_us = 0u, sync_cc_us = 0u;
	uint64_t first_lba = 0u;
	uint32_t sync_cmds = 0u, sync_blocks = 0u, sync_polls = 0u, sync_sleeps = 0u;
	uint32_t coalesced_extra = 0u;
	uint8_t timed_out = 0u, used_block_sleep = 0u;
	int rc = data_enter(hc, lun, slot);
	if (rc) return rc;
	(void)__atomic_fetch_add(&data_gate.sync_inflight, 1u, __ATOMIC_ACQ_REL);
	(void)__atomic_fetch_add(&data_gate.sync_epoch, 1u, __ATOMIC_RELEASE);

	/* A zero transfer length would extend through the rest of the LUN. Only
	 * send nonempty, bounded contiguous dirty runs strictly inside Data. */
	uint32_t i = 0u;
	while (i < DATA_SYNC_BUCKETS) {
		uint64_t gen_snap[DATA_SYNC_COALESCE_MAX_BUCKETS];
		uint64_t synced_snap[DATA_SYNC_COALESCE_MAX_BUCKETS];
		uint64_t g0 = __atomic_load_n(&data_gate.dirty_gen[i], __ATOMIC_ACQUIRE);
		uint64_t s0 = __atomic_load_n(&data_gate.synced_gen[i], __ATOMIC_ACQUIRE);
		if (g0 <= s0) {
			i++;
			continue;
		}
		gen_snap[0] = g0;
		synced_snap[0] = s0;
		uint32_t run = 1u;
		while (run < DATA_SYNC_COALESCE_MAX_BUCKETS && (i + run) < DATA_SYNC_BUCKETS) {
			uint64_t gk = __atomic_load_n(&data_gate.dirty_gen[i + run], __ATOMIC_ACQUIRE);
			uint64_t sk = __atomic_load_n(&data_gate.synced_gen[i + run], __ATOMIC_ACQUIRE);
			if (gk <= sk) break;
			gen_snap[run] = gk;
			synced_snap[run] = sk;
			run++;
		}
		uint64_t lba = VENICE_DATA_FIRST_LBA + (uint64_t)i * DATA_SYNC_BLOCKS;
		uint64_t span = (uint64_t)run * DATA_SYNC_BLOCKS;
		if (span > VENICE_DATA_END_LBA - lba) span = VENICE_DATA_END_LBA - lba;
		if (span == 0u || span > 65535u) {
			rc = -EINVAL;
			break;
		}
		uint32_t blocks = (uint32_t)span;
		uint8_t cdb[10] = { UFS5_SCSI_SYNC_CACHE_10 };
		uint64_t t_cmd0 = hc_now_us();
		ufs5_put_be32(cdb + 2, (uint32_t)lba);
		ufs5_put_be16(cdb + 7, (uint16_t)blocks);
		data_slot_timing_begin(slot, t_cmd0);
		rc = hc_exec_rw_cmd_slot(hc, slot, lun, cdb, 10u, 0u, false, lba, blocks,
		    NULL, 0u, true);
		data_slot_timing_end(slot, t_cmd0);
		if (slot < UFS5_HW_QUEUE_DEPTH) {
			const struct ufs5_hc_data_stats *st = &data_gate.slot_stats[slot];
			sync_pre_us += st->pre_us;
			sync_hw_dbr_us += st->hw_dbr_us;
			sync_post_us += st->post_us;
			sync_cc_us += st->cc_us;
			sync_polls += st->polls;
			sync_sleeps += st->sleeps;
			if (st->timed_out) timed_out = 1u;
			if (st->used_block_sleep) used_block_sleep = 1u;
		}
		if (rc) break;
		if (sync_cmds == 0u) first_lba = lba;
		sync_cmds++;
		sync_blocks += blocks;
		if (run > 1u) coalesced_extra += (run - 1u);

		/* Monotonically advance synced_gen[i + k] to gen_snap[k] so concurrent
		 * later writes (gen + 1) remain dirty and concurrent syncs cannot regress. */
		for (uint32_t k = 0u; k < run; k++) {
			uint64_t synced = synced_snap[k];
			uint64_t gen = gen_snap[k];
			while (synced < gen) {
				if (__atomic_compare_exchange_n(&data_gate.synced_gen[i + k],
				    &synced, gen, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
			}
		}
		i += run;
	}
	(void)__atomic_fetch_sub(&data_gate.sync_inflight, 1u, __ATOMIC_ACQ_REL);
	if (sync_cmds > 0u) {
		(void)__atomic_fetch_add(&data_gate.sync_cmds_total, sync_cmds, __ATOMIC_RELAXED);
		(void)__atomic_fetch_add(&data_gate.sync_blocks_total, sync_blocks, __ATOMIC_RELAXED);
		if (coalesced_extra > 0u) {
			(void)__atomic_fetch_add(&data_gate.sync_coalesced_buckets,
			    coalesced_extra, __ATOMIC_RELAXED);
		}
	}
	if (slot < UFS5_HW_QUEUE_DEPTH) {
		struct ufs5_hc_data_stats *st = &data_gate.slot_stats[slot];
		st->pre_us = sync_pre_us;
		st->hw_dbr_us = sync_hw_dbr_us;
		st->post_us = sync_post_us;
		st->cc_us = sync_cc_us;
		st->last_lba = first_lba;
		st->last_blks = sync_blocks;
		st->sync_inflight = (sync_cmds > 0u) ? 1u : 0u;
		st->polls = sync_polls;
		st->sleeps = sync_sleeps;
		st->sync_cmds = sync_cmds;
		st->sync_blocks = sync_blocks;
		st->timed_out = timed_out;
		st->used_block_sleep = used_block_sleep;
	}
	return data_leave(hc, rc);
}
