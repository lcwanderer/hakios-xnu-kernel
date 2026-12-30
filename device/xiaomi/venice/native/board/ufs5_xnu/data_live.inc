// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Production bounded RW block device (/dev/ufs_unixnu_data) for persistent
 * APFS /private/var on LUN 0 sda37 [8,388,608, 52,412,416) ->
 * absolute LBAs [82,499,328, 126,523,136).
 *
 * Armed synchronously during ufs5_early=1 init (BEFORE bsd_init spawns PID 1)
 * ONLY when boot-arg var_apfs=1 is set and independent GPT + APFS checkpoint +
 * UUID + APFS_VOL_ROLE_DATA + XID>=2 checks pass. No raw char node is exposed.
 */
#ifdef KERNEL
#include <miscfs/apfs/apfs.h>
#endif
#include "identity.h"
#include "ufs5_data.h"
#include "ufs5_slow_diag.h"
#include "venice_data_live.h"

#define VDL_BATCH 32u
#define VDL_STOP  (UINT32_C(1) << 31)
#define VDL_MAX_CPM_BLOCKS 16u

_Static_assert(UFS5_BLOCK_BYTES == VDR_BS && VDR_BLOCKS == UINT64_C(44023808) &&
    VDR_FIRST >= UFS5_RW_OFFSET_BLOCKS + UFS5_RW_NUM_BLOCKS &&
    VDR_FIRST >= UFS5_LOG_OFFSET_BLOCKS + UFS5_LOG_NUM_BLOCKS &&
    VDR_END + 16384u == VENICE_UNIXNU_BLOCKS &&
    VENICE_UNIXNU_FIRST + VDR_FIRST == VENICE_DATA_FIRST_LBA &&
    VENICE_UNIXNU_FIRST + VDR_END == VENICE_DATA_END_LBA, "Data boundaries");

static struct {
	uint32_t gate;
	uint32_t ready;
	uint32_t registered;
	uint32_t quiesced;
	uint32_t reads;
	uint32_t writes;
	uint32_t syncs;
	uint32_t denied;
	uint64_t read_blocks;
	uint64_t write_blocks;
	uint64_t xid;
	int      last_error;
	dev_t    dev;
	int      bmajor;
	void    *node;
} vdl;

static struct ufs5_slow_diag vdl_slow;

static inline uint64_t
vdl_ticks_to_us(uint64_t ticks)
{
	uint64_t ns = 0u;
	absolutetime_to_nanoseconds(ticks, &ns);
	return ns / 1000ULL;
}

static void
vdl_slow_report(char op, uint32_t slot, uint64_t lba, uint32_t blks,
    uint64_t total_us, uint64_t slot_wait_us,
    const struct ufs5_hc_data_stats *st, int rc)
{
	uint64_t pre_us = st ? st->pre_us : 0u;
	uint64_t hw_dbr_us = st ? st->hw_dbr_us : 0u;
	uint64_t post_us = st ? st->post_us : 0u;
	uint64_t cc_us = st ? st->cc_us : 0u;
	uint32_t sync_inflight = st ? st->sync_inflight : 0u;
	uint32_t polls = st ? st->polls : 0u;
	uint32_t sleeps = st ? st->sleeps : 0u;
	if (total_us < UFS5_SLOW_IO_THRESH_US && hw_dbr_us < UFS5_SLOW_IO_THRESH_US) {
		return;
	}
	uint64_t now_us = vdl_ticks_to_us(mach_absolute_time());
	if (ufs5_slow_diag_record(&vdl_slow, now_us, op, slot, lba, blks,
	    total_us, slot_wait_us, pre_us, hw_dbr_us, post_us, cc_us,
	    sync_inflight, polls, sleeps, rc) &&
	    !ml_at_interrupt_context()) {
		const char *op_s = (op == 'W') ? "W" : ((op == 'S') ? "S" : "R");
		hakios_tl(
		    "VENICE-UFS5-SLOW: op=%s slot=%u lba=%llu blks=%u tot=%llu sw=%llu"
		    " pre=%llu dbr=%llu post=%llu cc=%llu polls=%u si=%u slp=%u rc=%d\n",
		    op_s, slot, (unsigned long long)lba, blks,
		    (unsigned long long)total_us, (unsigned long long)slot_wait_us,
		    (unsigned long long)pre_us, (unsigned long long)hw_dbr_us,
		    (unsigned long long)post_us, (unsigned long long)cc_us,
		    polls, sync_inflight, sleeps, rc);
	}
}

static bool
vdl_stopped(void)
{
	return (__atomic_load_n(&vdl.gate, __ATOMIC_ACQUIRE) & VDL_STOP) != 0u ||
	    __atomic_load_n(&vdl.quiesced, __ATOMIC_ACQUIRE) != 0u ||
	    __atomic_load_n(&g_ufs5.quiesced, __ATOMIC_ACQUIRE) != 0u;
}

static bool
vdl_enter(void)
{
	uint32_t old = __atomic_load_n(&vdl.gate, __ATOMIC_ACQUIRE);
	do {
		if ((old & VDL_STOP) != 0u || old >= 256u ||
		    __atomic_load_n(&vdl.quiesced, __ATOMIC_ACQUIRE) != 0u ||
		    __atomic_load_n(&g_ufs5.quiesced, __ATOMIC_ACQUIRE) != 0u) {
			return false;
		}
	} while (!__atomic_compare_exchange_n(&vdl.gate, &old, old + 1u, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
	return true;
}

static void
vdl_leave(void)
{
	(void)__atomic_fetch_sub(&vdl.gate, 1u, __ATOMIC_RELEASE);
}

static bool
vdl_idle(void)
{
	return (__atomic_load_n(&vdl.gate, __ATOMIC_ACQUIRE) & ~VDL_STOP) == 0u;
}

static int
vdl_errno(int rc)
{
	return (rc < 0 && rc > -4096) ? -rc : (rc ? EIO : 0);
}

static bool
vdl_range(uint64_t first, uint32_t count)
{
	return count != 0u && first < VDR_BLOCKS && count <= VDR_BLOCKS - first;
}

static bool
vdl_layout(void)
{
	const struct ufs5_gpt_part *part = &g_ufs5.unixnu;
	const uint64_t hklog_abs = g_ufs5.unixnu_log.first_lba;
	const uint64_t rw_abs = g_ufs5.unixnu_rw.first_lba;
	if (hklog_abs < VENICE_UNIXNU_FIRST || rw_abs < VENICE_UNIXNU_FIRST) {
		return false;
	}
	const uint64_t hklog_rel = hklog_abs - VENICE_UNIXNU_FIRST;
	const uint64_t rw_rel = rw_abs - VENICE_UNIXNU_FIRST;
	return g_ufs5.ready && g_ufs5.os_valid && g_ufs5.rw_valid && g_ufs5.log_valid &&
	    ufs5_unixnu_layout(g_ufs5.disk, part) && part->index == 36u &&
	    !strcmp(part->name, "unixnu") &&
	    !memcmp(g_ufs5.disk->disk_guid,
	        "\x00\x03\xe2\x77\x7d\x3f\xe4\x7f\x97\xda\x05\x4a\xd7\x99\x0a\x07", 16) &&
	    !memcmp(part->type_guid,
	        "\xaf\x3d\xc6\x0f\x83\x84\x72\x47\x8e\x79\x3d\x69\xd8\x47\x7d\xe4", 16) &&
	    !memcmp(part->unique_guid,
	        "\xd1\x17\xde\xd6\x45\xec\xd6\x41\x8f\x56\xa6\x38\x6d\x0c\xcf\x6d", 16) &&
	    ufs5_hklog_rw_offsets_valid(hklog_rel, rw_rel) &&
	    ufs5_hklog_armed(&g_ufs5.hc, 0u) &&
	    g_ufs5.hc.write_first_lba == hklog_abs &&
	    g_ufs5.hc.write_end_lba == hklog_abs + UFS5_LOG_NUM_BLOCKS &&
	    ufs5_hklog_os_separate_at(&g_ufs5.unixnu_os, hklog_abs) &&
	    ufs5_hklog_os_separate_at(&g_ufs5.unixnu_os, rw_abs) &&
	    ufs5_log_request_at(&g_ufs5.unixnu_log, hklog_abs, 0u, UFS5_LOG_NUM_BLOCKS) &&
	    g_ufs5.unixnu_rw.valid &&
	    g_ufs5.unixnu_rw.num_blocks == UFS5_RW_NUM_BLOCKS &&
	    g_ufs5.unixnu_rw.last_lba == rw_abs + UFS5_RW_NUM_BLOCKS - 1u;
}

static int
vdl_chunk(uint32_t slot, uint64_t first, uint32_t count, uint8_t *bytes, bool write,
    uint64_t slot_wait_us)
{
	struct ufs5_slot_bounce *sb = &g_ufs5.slot_bounce[slot];
	struct ufs5_dma_seg *sg = g_ufs5.slot_sg_segs[slot];
	uint64_t sw_rem = slot_wait_us;
	if (!sb->va || !sb->blocks || sb->blocks > sb->bytes / VDR_BS ||
	    sb->nsegs > UFS5_PRDT_MAX_ENTRIES) {
		return EIO;
	}
	for (uint32_t done = 0u; done < count;) {
		uint32_t n = count - done;
		if (n > VDL_BATCH) n = VDL_BATCH;
		if (n > sb->blocks) n = sb->blocks;
		size_t len = (size_t)n * VDR_BS, nsg = 1u;
		uint8_t *p = bytes + (size_t)done * VDR_BS;
		if (g_ufs5.using_low_dma) {
			if (slot != 0u || sb->nsegs != 0u || !sb->pa) return EIO;
			sg[0] = (struct ufs5_dma_seg){ .va = sb->va, .pa = sb->pa, .len = (uint32_t)len };
		} else if (!sb->nsegs || ufs5_fastio_slice_segs(sb->segs, sb->nsegs, len, sg,
		    UFS5_PRDT_MAX_ENTRIES, &nsg)) {
			return EIO;
		}
		if (write) {
			if (g_ufs5.using_low_dma) ufs5_dma_copy_to(sb->va, p, len);
			else memcpy(sb->va, p, len);
		}
		if (vdl_stopped() || !vdl_layout() || !vdl_range(first + done, n)) {
			return ECANCELED;
		}
		uint64_t lba = VENICE_DATA_FIRST_LBA + first + done;
		uint64_t t_cmd0 = mach_absolute_time();
		int rc;
		if (write) {
			if (!ufs5_hc_data_armed(&g_ufs5.hc)) {
				(void)__atomic_fetch_add(&vdl.denied, 1u, __ATOMIC_RELAXED);
				return EROFS;
			}
			rc = ufs5_hc_data_write_blocks_sg_slot(&g_ufs5.hc, slot, 0u, lba, n, sg, nsg, false);
		} else {
			rc = ufs5_hc_data_read_blocks_sg_slot(&g_ufs5.hc, slot, 0u, lba, n, sg, nsg, false);
		}
		uint64_t io_us = vdl_ticks_to_us(mach_absolute_time() - t_cmd0);
		uint64_t chunk_sw = sw_rem;
		sw_rem = 0u;
		if (chunk_sw + io_us >= UFS5_SLOW_IO_THRESH_US) {
			struct ufs5_hc_data_stats st;
			ufs5_hc_data_last_slot_stats(slot, &st);
			vdl_slow_report(write ? 'W' : 'R', slot, lba, n,
			    chunk_sw + io_us, chunk_sw, &st, rc);
		}
		if (rc) return vdl_errno(rc);
		if (!write) {
			if (g_ufs5.using_low_dma) ufs5_dma_copy_from(p, sb->va, len);
			else memcpy(p, sb->va, len);
		}
		done += n;
	}
	return 0;
}

static int
vdl_io(bool write, bool sync, uint64_t first, uint32_t count, uint8_t *data)
{
	if (!sync && (!data || !vdl_range(first, count))) return EINVAL;
	if (!vdl_enter()) return ECANCELED;
	int rc = 0;
	if (!vdl_layout()) {
		rc = EXDEV;
		goto out;
	}
	if ((write || sync) && !ufs5_hc_data_armed(&g_ufs5.hc)) {
		(void)__atomic_fetch_add(&vdl.denied, 1u, __ATOMIC_RELAXED);
		rc = EROFS;
		goto out;
	}
	uint32_t slot = 0u;
	uint64_t t_acq0 = mach_absolute_time();
	rc = ufs5_slot_acquire(!sync && count > 1u, &slot);
	uint64_t slot_wait_us = vdl_ticks_to_us(mach_absolute_time() - t_acq0);
	if (rc) goto out;
	if (slot >= UFS5_HW_QUEUE_DEPTH || vdl_stopped() || !vdl_layout()) {
		rc = ECANCELED;
	} else if (sync) {
		uint64_t t_s0 = mach_absolute_time();
		int hrc = ufs5_hc_data_sync_cache10_slot(&g_ufs5.hc, slot, 0u);
		uint64_t io_us = vdl_ticks_to_us(mach_absolute_time() - t_s0);
		if (slot_wait_us + io_us >= UFS5_SLOW_IO_THRESH_US) {
			struct ufs5_hc_data_stats st;
			ufs5_hc_data_last_slot_stats(slot, &st);
			vdl_slow_report('S', slot, st.last_lba, st.sync_blocks,
			    slot_wait_us + io_us, slot_wait_us, &st, hrc);
		}
		rc = vdl_errno(hrc);
		if (!rc) (void)__atomic_fetch_add(&vdl.syncs, 1u, __ATOMIC_RELAXED);
	} else {
		rc = vdl_chunk(slot, first, count, data, write, slot_wait_us);
		if (!rc) {
			if (write) {
				(void)__atomic_fetch_add(&vdl.writes, 1u, __ATOMIC_RELAXED);
				(void)__atomic_fetch_add(&vdl.write_blocks, (uint64_t)count, __ATOMIC_RELAXED);
			} else {
				(void)__atomic_fetch_add(&vdl.reads, 1u, __ATOMIC_RELAXED);
				(void)__atomic_fetch_add(&vdl.read_blocks, (uint64_t)count, __ATOMIC_RELAXED);
			}
		}
	}
	ufs5_slot_release(slot);
out:
	if (rc) __atomic_store_n(&vdl.last_error, rc, __ATOMIC_RELAXED);
	vdl_leave();
	return rc;
}

static int
vdl_read_raw(uint64_t first, uint32_t count, uint8_t *dst)
{
	/* Pre-registration read-only verification helper (before vdl.ready is set). */
	if (!dst || !vdl_range(first, count) || !vdl_layout()) return EINVAL;
	uint32_t slot = 0u;
	int rc = ufs5_slot_acquire(count > 1u, &slot);
	if (rc) return rc;
	if (slot >= UFS5_HW_QUEUE_DEPTH || !vdl_layout()) rc = ECANCELED;
	else rc = vdl_chunk(slot, first, count, dst, false, 0u);
	ufs5_slot_release(slot);
	return rc;
}

static bool
vdl_nx_geometry(const struct apfs_nx_superblock *nx)
{
	/* Historical ring entries start at XID 1 (formatted container before seed/user commits).
	 * The selected live checkpoint is separately enforced to have best >= 2. */
	return (nx->nx_o.o_type & APFS_OBJECT_TYPE_MASK) == APFS_OBJECT_TYPE_NX_SUPERBLOCK &&
	    nx->nx_o.o_oid == 1u && nx->nx_o.o_subtype == 0u &&
	    nx->nx_o.o_xid >= 1u && nx->nx_o.o_xid != UINT64_MAX &&
	    nx->nx_next_xid == nx->nx_o.o_xid + 1u &&
	    nx->nx_magic == APFS_NX_MAGIC &&
	    nx->nx_block_size == VDR_BS &&
	    nx->nx_block_count == VDR_BLOCKS &&
	    !memcmp(nx->nx_uuid, VDR_NX_BYTES, 16) &&
	    nx->nx_xp_desc_base == 1u &&
	    nx->nx_xp_desc_blocks == VDR_DESC &&
	    nx->nx_xp_data_base == VDR_DATA_FIRST &&
	    nx->nx_xp_data_blocks == VDR_DATA &&
	    nx->nx_xp_desc_index < VDR_DESC &&
	    nx->nx_xp_desc_len >= 2u && nx->nx_xp_desc_len <= VDL_MAX_CPM_BLOCKS + 1u &&
	    nx->nx_xp_desc_len <= VDR_DESC &&
	    nx->nx_xp_data_index < VDR_DATA &&
	    nx->nx_xp_data_len > 0u && nx->nx_xp_data_len <= VDR_DATA &&
	    nx->nx_fs_oid[0] == 1028u &&
	    nx->nx_omap_oid >= VDR_DATA_FIRST + VDR_DATA &&
	    nx->nx_omap_oid < VDR_BLOCKS;
}

struct vdl_cp_diag {
	const char *reason;
	uint64_t    best_xid;
	uint64_t    fail_xid;
	uint32_t    desc_idx;
	uint32_t    desc_len;
	uint32_t    fail_slot;
};

/*
 * General multi-commit checkpoint validator:
 *   - Scans the entire descriptor ring [1, 1 + VDR_DESC) ignoring torn blocks,
 *     picking the highest valid checksummed NX superblock (handles ring wrap).
 *   - Allows historical XID 1 ring entries while requiring live best >= 2.
 *   - Validates every CPM block in [desc_index, desc_index + desc_len - 1) mod VDR_DESC,
 *     confirming APFS_CHECKPOINT_MAP_LAST on the final block and that spaceman + reaper
 *     are present within the checkpoint data ring.
 */
static int
vdl_verify_checkpoint(uint8_t *scratch, uint64_t *out_xid, uint64_t *out_omap,
    struct vdl_cp_diag *diag)
{
	struct vdl_cp_diag local = { .reason = "ok" };
	if (!diag) diag = &local;
	memset(diag, 0, sizeof(*diag));
	diag->reason = "ok";

	uint8_t *head = scratch;
	uint8_t *live = scratch + VDR_BS;
	uint8_t *page = live + VDR_BS;
	int rc = vdl_read_raw(0u, 1u, head);
	if (rc) {
		diag->reason = "read_head";
		return rc;
	}
	const struct apfs_nx_superblock *primary = (const void *)head;
	if (primary->nx_magic != APFS_NX_MAGIC || memcmp(primary->nx_uuid, VDR_NX_BYTES, 16)) {
		diag->reason = "head_magic";
		return ENOENT;
	}
	if (!apfs_checksum_ok(head, VDR_BS)) {
		diag->reason = "head_cksum";
		return EINVAL;
	}
	if (!vdl_nx_geometry(primary)) {
		diag->reason = "head_geom";
		diag->fail_xid = primary->nx_o.o_xid;
		diag->desc_idx = primary->nx_xp_desc_index;
		diag->desc_len = primary->nx_xp_desc_len;
		return EINVAL;
	}
	uint64_t best = 0u;
	for (uint32_t i = 0u; i < VDR_DESC;) {
		uint32_t n = VDR_DESC - i;
		if (n > VDL_BATCH - 2u) n = VDL_BATCH - 2u;
		rc = vdl_read_raw(1u + i, n, page);
		if (rc) {
			diag->reason = "read_desc";
			diag->fail_slot = i;
			return rc;
		}
		for (uint32_t b = 0u; b < n; b++) {
			const uint8_t *raw = page + (size_t)b * VDR_BS;
			const struct apfs_nx_superblock *nx = (const void *)raw;
			if (nx->nx_magic != APFS_NX_MAGIC) continue;
			if (!apfs_checksum_ok(raw, VDR_BS)) continue;
			if (!vdl_nx_geometry(nx)) {
				diag->reason = "desc_geom";
				diag->best_xid = best;
				diag->fail_xid = nx->nx_o.o_xid;
				diag->fail_slot = i + b;
				diag->desc_idx = nx->nx_xp_desc_index;
				diag->desc_len = nx->nx_xp_desc_len;
				return EIO;
			}
			if (nx->nx_o.o_xid > best) {
				best = nx->nx_o.o_xid;
				memcpy(live, raw, VDR_BS);
			}
		}
		i += n;
	}
	diag->best_xid = best;
	if (best < 2u || best == UINT64_MAX || best < primary->nx_o.o_xid) {
		diag->reason = "best_xid";
		diag->fail_xid = primary->nx_o.o_xid;
		return EINVAL;
	}
	const struct apfs_nx_superblock *nx = (const void *)live;
	const uint32_t desc_index = nx->nx_xp_desc_index;
	const uint32_t desc_len = nx->nx_xp_desc_len;
	diag->desc_idx = desc_index;
	diag->desc_len = desc_len;
	bool saw_space = false, saw_reaper = false, saw_last = false;
	for (uint32_t i = 0u; i + 1u < desc_len; i++) {
		uint64_t at = 1u + (uint64_t)((desc_index + i) % VDR_DESC);
		rc = vdl_read_raw(at, 1u, page);
		if (rc) {
			diag->reason = "read_cpm";
			diag->fail_slot = (uint32_t)at;
			return rc;
		}
		const struct apfs_checkpoint_map_phys *cp = (const void *)page;
		if (!apfs_checksum_ok(page, VDR_BS)) {
			diag->reason = "cpm_cksum";
			diag->fail_slot = (uint32_t)at;
			return EIO;
		}
		if ((cp->cpm_o.o_type & APFS_OBJECT_TYPE_MASK) != APFS_OBJECT_TYPE_CHECKPOINT_MAP) {
			diag->reason = "cpm_type";
			diag->fail_slot = (uint32_t)at;
			return EIO;
		}
		if (cp->cpm_o.o_xid != best) {
			diag->reason = "cpm_xid";
			diag->fail_xid = cp->cpm_o.o_xid;
			diag->fail_slot = (uint32_t)at;
			return EIO;
		}
		if (cp->cpm_count > (VDR_BS - 40u) / sizeof(struct apfs_checkpoint_mapping)) {
			diag->reason = "cpm_cnt";
			diag->fail_slot = (uint32_t)at;
			return EIO;
		}
		if ((cp->cpm_flags & APFS_CHECKPOINT_MAP_LAST) != 0u) {
			if (i + 2u != desc_len) {
				diag->reason = "cpm_last_order";
				diag->fail_slot = (uint32_t)at;
				return EINVAL;
			}
			saw_last = true;
		}
		for (uint32_t k = 0u; k < cp->cpm_count; k++) {
			const struct apfs_checkpoint_mapping *m = cp->cpm_map + k;
			uint32_t nb = m->cpm_size / VDR_BS;
			if (!m->cpm_oid || !nb || (m->cpm_size % VDR_BS) != 0u || nb > 16u ||
			    m->cpm_paddr < VDR_DATA_FIRST ||
			    m->cpm_paddr >= VDR_DATA_FIRST + VDR_DATA ||
			    nb > (VDR_DATA_FIRST + VDR_DATA) - m->cpm_paddr) {
				diag->reason = "cpm_map_bounds";
				diag->fail_slot = k;
				return EINVAL;
			}
			if ((m->cpm_type & APFS_OBJECT_TYPE_MASK) == APFS_OBJECT_TYPE_SPACEMAN &&
			    m->cpm_oid == nx->nx_spaceman_oid) {
				saw_space = true;
			} else if ((m->cpm_type & APFS_OBJECT_TYPE_MASK) == APFS_OBJECT_TYPE_NX_REAPER &&
			    m->cpm_oid == nx->nx_reaper_oid) {
				saw_reaper = true;
			}
		}
	}
	if (!saw_space || !saw_reaper || !saw_last) {
		diag->reason = "cpm_missing";
		return EINVAL;
	}
	*out_xid = best;
	*out_omap = nx->nx_omap_oid;
	return 0;
}

static int
vdl_metadata_read(void *ctx, uint64_t off, void *data, size_t len)
{
	(void)ctx;
	if ((off % VDR_BS) != 0u || !len || (len % VDR_BS) != 0u || len > UFS5_MAX_XFER_BYTES) {
		return EINVAL;
	}
	return vdl_read_raw(off / VDR_BS, (uint32_t)(len / VDR_BS), data);
}

static int
vdl_open(dev_t dev, int flags, int type, struct proc *p)
{
	(void)type; (void)p;
	if (!__atomic_load_n(&vdl.ready, __ATOMIC_ACQUIRE) || dev != vdl.dev || vdl_stopped()) {
		return ENXIO;
	}
	if ((flags & FWRITE) != 0 && !ufs5_hc_data_armed(&g_ufs5.hc)) {
		return EROFS;
	}
	return 0;
}

static int
vdl_close(dev_t dev, int flags, int type, struct proc *p)
{
	(void)flags; (void)type; (void)p;
	return (dev == vdl.dev) ? 0 : ENXIO;
}

static void
vdl_strategy(struct buf *bp)
{
	int rc;
	if (!__atomic_load_n(&vdl.ready, __ATOMIC_ACQUIRE) || buf_device(bp) != vdl.dev) {
		rc = ENXIO;
		goto done;
	}
	bool read = (buf_flags(bp) & B_READ) != 0;
	uint64_t first = (uint64_t)buf_blkno(bp);
	uint32_t bytes = buf_count(bp);
	if (bytes == 0u || (bytes % VDR_BS) != 0u || !vdl_range(first, bytes / VDR_BS)) {
		rc = EINVAL;
		goto done;
	}
	if (!read && !ufs5_hc_data_armed(&g_ufs5.hc)) {
		(void)__atomic_fetch_add(&vdl.denied, 1u, __ATOMIC_RELAXED);
		rc = EROFS;
		goto done;
	}
	caddr_t ptr = NULL;
	rc = buf_map(bp, &ptr);
	if (rc) goto done;
	rc = vdl_io(!read, false, first, bytes / VDR_BS, (uint8_t *)ptr);
	int unmap = buf_unmap(bp);
	if (!rc && unmap) rc = unmap;
done:
	if (rc) buf_seterror(bp, rc);
	else buf_setresid(bp, 0);
	buf_biodone(bp);
}

static int
vdl_ioctl(dev_t dev, u_long cmd, caddr_t __sized_by(IOCPARM_LEN(cmd)) data,
    int flags, struct proc *p)
{
	(void)p;
	if (!__atomic_load_n(&vdl.ready, __ATOMIC_ACQUIRE) || dev != vdl.dev) {
		return ENXIO;
	}
	uint32_t val = 0u;
	uint64_t large = 0u;
	switch (cmd) {
	case DKIOCSYNCHRONIZE:
	case DKIOCSYNCHRONIZECACHE:
		if ((flags & FWRITE) == 0 || !ufs5_hc_data_armed(&g_ufs5.hc)) return EROFS;
		return vdl_io(false, true, 0u, 0u, NULL);
	case DKIOCUNMAP:
	case DKIOCFORMAT:
		return EROFS;
	case DKIOCSETBLOCKSIZE:
		if (!data || IOCPARM_LEN(cmd) != sizeof(val)) return EINVAL;
		memcpy(&val, data, sizeof(val));
		return (val == VDR_BS) ? 0 : EINVAL;
	case DKIOCGETBLOCKSIZE:
	case DKIOCGETPHYSICALBLOCKSIZE:
		val = VDR_BS;
		break;
	case DKIOCISWRITABLE:
		val = ufs5_hc_data_armed(&g_ufs5.hc) ? 1u : 0u;
		break;
	case DKIOCGETFEATURES:
		val = 0u;
		break;
	case DKIOCISFORMATTED:
	case DKIOCISSOLIDSTATE:
		val = 1u;
		break;
	case DKIOCGETCOMMANDPOOLSIZE:
		val = (g_ufs5.active_qd > 0u) ? g_ufs5.active_qd : 1u;
		break;
	case DKIOCGETBLOCKCOUNT:
		large = VDR_BLOCKS;
		break;
	case DKIOCGETMAXBYTECOUNTWRITE:
	case DKIOCGETMAXBYTECOUNTREAD:
		large = 256u * 1024u;
		break;
	case DKIOCGETMAXBLOCKCOUNTWRITE:
	case DKIOCGETMAXBLOCKCOUNTREAD:
	case DKIOCGETMAXSEGMENTCOUNTWRITE:
	case DKIOCGETMAXSEGMENTCOUNTREAD:
		large = 64u;
		break;
	default:
		return ENOTTY;
	}
	if (large) {
		if (!data || IOCPARM_LEN(cmd) != sizeof(large)) return EINVAL;
		memcpy(data, &large, sizeof(large));
	} else {
		if (!data || IOCPARM_LEN(cmd) != sizeof(val)) return EINVAL;
		memcpy(data, &val, sizeof(val));
	}
	return 0;
}

static int
vdl_psize(dev_t dev)
{
	return (__atomic_load_n(&vdl.ready, __ATOMIC_ACQUIRE) && dev == vdl.dev) ? (int)VDR_BS : -1;
}

static const struct bdevsw vdl_driver = {
	.d_open     = vdl_open,
	.d_close    = vdl_close,
	.d_strategy = vdl_strategy,
	.d_ioctl    = vdl_ioctl,
	.d_dump     = eno_dump,
	.d_psize    = vdl_psize,
	.d_type     = D_DISK,
};

dev_t
ufs5_data_verified_dev(void)
{
	if (!__atomic_load_n(&vdl.ready, __ATOMIC_ACQUIRE) || vdl_stopped() ||
	    !ufs5_hc_data_armed(&g_ufs5.hc)) {
		return NODEV;
	}
	return vdl.dev;
}

uint64_t
ufs5_data_verified_xid(void)
{
	return __atomic_load_n(&vdl.xid, __ATOMIC_ACQUIRE);
}

int
ufs5_data_quiesce(void)
{
	int sync_rc = 0, revoke_rc = 0;
	char line[200];

	if (!__atomic_load_n(&vdl.registered, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&vdl.ready, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	if (__atomic_exchange_n(&vdl.quiesced, 1u, __ATOMIC_ACQ_REL) != 0u) {
		return 0;
	}
	ufs5_hc_data_set_sleep_allowed(false);
	/* Flush any remaining dirty buckets while HC Data grant is still armed. */
	if (ufs5_hc_data_armed(&g_ufs5.hc) && !__atomic_load_n(&g_ufs5.quiesced, __ATOMIC_ACQUIRE)) {
		uint32_t slot = 0u;
		int src = ufs5_slot_acquire(false, &slot);
		if (src == 0) {
			sync_rc = vdl_errno(ufs5_hc_data_sync_cache10_slot(&g_ufs5.hc, slot, 0u));
			if (!sync_rc) (void)__atomic_fetch_add(&vdl.syncs, 1u, __ATOMIC_RELAXED);
			ufs5_slot_release(slot);
		} else {
			sync_rc = src;
		}
	}
	(void)__atomic_fetch_or(&vdl.gate, VDL_STOP, __ATOMIC_ACQ_REL);
	for (uint32_t i = 0u; !vdl_idle() && i < 200u; i++) {
		ufs5_udelay(1000u);
	}
	if (__atomic_load_n(&vdl.registered, __ATOMIC_ACQUIRE) != 0u) {
		revoke_rc = vdl_errno(ufs5_hc_data_revoke(&g_ufs5.hc));
		for (uint32_t i = 0u; revoke_rc == EBUSY && i < 200u; i++) {
			ufs5_udelay(1000u);
			revoke_rc = vdl_errno(ufs5_hc_data_revoke(&g_ufs5.hc));
		}
		if (revoke_rc == 0 && !ufs5_hc_data_armed(&g_ufs5.hc)) {
			__atomic_store_n(&vdl.registered, 0u, __ATOMIC_RELEASE);
		}
	}
	__atomic_store_n(&vdl.ready, 0u, __ATOMIC_RELEASE);
	snprintf(line, sizeof(line),
	    "VENICE-DATA-LIVE: quiesce sync_rc=%d revoke_rc=%d reads=%u writes=%u syncs=%u"
	    " blk_r=%llu blk_w=%llu denied=%u armed=%u\n",
	    sync_rc, revoke_rc,
	    __atomic_load_n(&vdl.reads, __ATOMIC_RELAXED),
	    __atomic_load_n(&vdl.writes, __ATOMIC_RELAXED),
	    __atomic_load_n(&vdl.syncs, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&vdl.read_blocks, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&vdl.write_blocks, __ATOMIC_RELAXED),
	    __atomic_load_n(&vdl.denied, __ATOMIC_RELAXED),
	    __atomic_load_n(&vdl.registered, __ATOMIC_ACQUIRE));
	ufs5_log_fmt(line);
	{
		struct ufs5_hc_data_counters cnt;
		char sum[256];
		uint8_t op_c = __atomic_load_n(&vdl_slow.max_op, __ATOMIC_RELAXED);
		ufs5_hc_data_get_counters(&cnt);
		snprintf(sum, sizeof(sum),
		    "VENICE-UFS5-SLOW-SUM: cnt=%u sup=%u op=%c tot=%llu sw=%llu pre=%llu dbr=%llu"
		    " post=%llu cc=%llu polls=%u si=%u lba=%llu blk=%u slp=%u rc=%d sync_c=%llu"
		    " sync_b=%llu coal=%llu tout=%llu coh_opt=%u coh_skip=%llu\n",
		    __atomic_load_n(&vdl_slow.slow_cnt, __ATOMIC_RELAXED),
		    __atomic_load_n(&vdl_slow.slow_suppressed, __ATOMIC_RELAXED),
		    (op_c ? (char)op_c : '-'),
		    (unsigned long long)__atomic_load_n(&vdl_slow.max_total_us, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&vdl_slow.max_slot_wait_us, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&vdl_slow.max_pre_us, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&vdl_slow.max_hw_dbr_us, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&vdl_slow.max_post_us, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&vdl_slow.max_cc_us, __ATOMIC_RELAXED),
		    __atomic_load_n(&vdl_slow.max_polls, __ATOMIC_RELAXED),
		    __atomic_load_n(&vdl_slow.max_sync_inflight, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&vdl_slow.max_lba, __ATOMIC_RELAXED),
		    __atomic_load_n(&vdl_slow.max_blks, __ATOMIC_RELAXED),
		    __atomic_load_n(&vdl_slow.max_sleeps, __ATOMIC_RELAXED),
		    __atomic_load_n(&vdl_slow.max_rc, __ATOMIC_RELAXED),
		    (unsigned long long)cnt.sync_cmds_total,
		    (unsigned long long)cnt.sync_blocks_total,
		    (unsigned long long)cnt.sync_coalesced_buckets,
		    (unsigned long long)cnt.timeouts_total,
		    cnt.coh_optin,
		    (unsigned long long)cnt.coh_data_skip_total);
		ufs5_log_fmt(sum);
	}
	return sync_rc ? sync_rc : revoke_rc;
}

/* Called synchronously inside ufs5_setup_rw_and_log() right after HKLOG is armed,
 * BEFORE bsd_init spawns PID 1 (init-v8). */
static void
venice_data_live_init(void)
{
	uint32_t var_arg = 0u;
	uint32_t trial_arg = 0u;
	char line[256];
	const char *stage = "guard";
	struct vdl_cp_diag diag = { .reason = "ok" };
	uint8_t *scratch = NULL;
	uint64_t xid = 0u, omap = 0u;
	int rc = 0;

	var_arg = venice_desktop_u32("var_apfs", 1u);
	if (var_arg != 1u) {
		return;
	}
	if (__atomic_load_n(&vdl.ready, __ATOMIC_ACQUIRE) != 0u) {
		return;
	}
	if (PE_parse_boot_argn("apfs_datatrial", &trial_arg, sizeof(trial_arg)) ||
	    PE_parse_boot_argn("apfs_cowtest", &trial_arg, sizeof(trial_arg)) ||
	    PE_parse_boot_argn("apfs_readtest", &trial_arg, sizeof(trial_arg)) ||
	    PE_parse_boot_argn("apfs_dataread", &trial_arg, sizeof(trial_arg)) ||
	    !vdl_layout()) {
		rc = EPERM;
		goto done;
	}
	stage = "alloc";
	scratch = (uint8_t *)IOMallocAligned(VDL_BATCH * VDR_BS, VDR_BS);
	if (!scratch) {
		rc = ENOMEM;
		goto done;
	}
	stage = "checkpoint";
	rc = vdl_verify_checkpoint(scratch, &xid, &omap, &diag);
	if (rc) goto done;

	stage = "volume_id";
	{
		struct apfs_dev source = { .size = VDR_BLOCKS * VDR_BS, .read = vdl_metadata_read };
		_Static_assert(sizeof(struct apfs_nx) <= VDL_BATCH * VDR_BS, "vdl scratch");
		struct apfs_nx *nx = (void *)scratch;
		rc = apfs_nx_open(nx, &source);
		if (rc) goto done;
		if (nx->xid != xid || nx->omap_addr != omap || nx->fs_oid[0] != 1028u) {
			rc = EXDEV;
		} else {
			rc = venice_data_volume_id(nx, xid);
		}
		apfs_nx_close(nx);
		if (rc) goto done;
	}

	stage = "arm";
	rc = vdl_errno(ufs5_hc_data_register(&g_ufs5.hc, 0u, VENICE_DATA_FIRST_LBA,
	    VENICE_DATA_END_LBA, (const uint8_t *)VDR_NX_BYTES,
	    (const uint8_t *)VDR_VOLUME_BYTES, xid));
	if (rc) goto done;
	__atomic_store_n(&vdl.registered, 1u, __ATOMIC_RELEASE);

	stage = "devfs";
	vdl.bmajor = bdevsw_add(-1, &vdl_driver);
	if (vdl.bmajor < 0) {
		rc = ENXIO;
		goto revoke;
	}
	vdl.dev = makedev((uint32_t)vdl.bmajor, 0u);
	vdl.node = devfs_make_node(vdl.dev, DEVFS_BLOCK, UID_ROOT, GID_WHEEL, 0600,
	    VENICE_DATA_LIVE_DEVNAME);
	if (!vdl.node) {
		(void)bdevsw_remove(vdl.bmajor, &vdl_driver);
		vdl.dev = NODEV;
		rc = ENXIO;
		goto revoke;
	}
	__atomic_store_n(&vdl.xid, xid, __ATOMIC_RELEASE);
	{
		uint32_t coh_data_arg = 0u;
		uint32_t no_sleep_arg = 0u;
		(void)PE_parse_boot_argn("ufs5_coh_data", &coh_data_arg, sizeof(coh_data_arg));
		(void)PE_parse_boot_argn("ufs5_no_sleep", &no_sleep_arg, sizeof(no_sleep_arg));
		bool coh_data_en = (coh_data_arg != 0u && g_ufs5.coh_active && !g_ufs5.using_low_dma);
		ufs5_hc_data_set_coh_optin(coh_data_en);
		ufs5_hc_data_set_sleep_allowed(no_sleep_arg == 0u);
		snprintf(line, sizeof(line),
		    "VENICE-UFS5-V20: sync_blk=%u coal_max=%u coh_data=%u sleep=%u slow_ms=20 tout_ms=2000\n",
		    VENICE_DATA_SYNC_BLOCKS, VENICE_DATA_SYNC_COALESCE_MAX_BUCKETS,
		    coh_data_en ? 1u : 0u, (no_sleep_arg == 0u) ? 1u : 0u);
		ufs5_log_fmt(line);
	}
	__atomic_store_n(&vdl.ready, 1u, __ATOMIC_RELEASE);
	stage = "ok";
	goto done;

revoke:
	(void)ufs5_hc_data_revoke(&g_ufs5.hc);
	__atomic_store_n(&vdl.registered, 0u, __ATOMIC_RELEASE);
done:
	if (scratch) {
		bzero(scratch, VDL_BATCH * VDR_BS);
		IOFreeAligned(scratch, VDL_BATCH * VDR_BS);
	}
	snprintf(line, sizeof(line),
	    "VENICE-DATA-LIVE: init stage=%s reason=%s rc=%d xid=%llu best=%llu fail_xid=%llu"
	    " slot=%u desc=(%u,%u) dev=0x%x blocks=%llu armed=%u\n",
	    stage, diag.reason ? diag.reason : "ok", rc,
	    (unsigned long long)xid, (unsigned long long)diag.best_xid,
	    (unsigned long long)diag.fail_xid, diag.fail_slot,
	    diag.desc_idx, diag.desc_len, (unsigned)vdl.dev,
	    (unsigned long long)VDR_BLOCKS,
	    __atomic_load_n(&vdl.registered, __ATOMIC_ACQUIRE));
	ufs5_log_fmt(line);
}
