// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Minimal strictly read-only multi-LUN (0..5) block export for venice-data-live-v29.
 * Included directly at the end of ufs5_xnu.c (or under UFS5_RO_LUN_HOST_TEST in
 * tests/test_ro_lun.c).
 *
 * HARDWARE RED LINE:
 *   - Strictly read-only: calls ONLY ufs5_hc_test_unit_ready(),
 *     ufs5_hc_read_capacity16(), ufs5_hc_read_capacity10(), and
 *     ufs5_hc_read_blocks_sg_slot().
 *   - Zero write/erase/discard/unmap/sync calls.
 *   - Zero struct ufs5_hc ABI changes (ufs5_hc.o byte-identical to v28).
 *   - Bounded to LUNs 0..5 (UFS5_RO_LUN_MAX == 5).
 */

#ifndef UFS5_RO_LUN_MAX
#define UFS5_RO_LUN_MAX 5u
#endif

_Static_assert(UFS5_RO_LUN_MAX == 5u, "Read-only multi-LUN bridge limited to LUN 0..5");

static int
ufs5_ro_slot0_acquire(void)
{
	if (g_ufs5.mtx == NULL) {
		return -ENXIO;
	}
	lck_mtx_lock(g_ufs5.mtx);
	for (;;) {
		if (!g_ufs5.ready || g_ufs5.quiesced ||
		    !g_ufs5.hc.switched_in || g_ufs5.hc.quiesced) {
			lck_mtx_unlock(g_ufs5.mtx);
			return -ENXIO;
		}
		if ((g_ufs5.slot_inuse_mask & 1u) == 0u) {
			g_ufs5.slot_inuse_mask |= 1u;
			lck_mtx_unlock(g_ufs5.mtx);
			return 0;
		}
		g_ufs5.slot_waiters++;
		(void)lck_mtx_sleep(g_ufs5.mtx, LCK_SLEEP_DEFAULT,
		    (event_t)&g_ufs5.slot_inuse_mask, THREAD_UNINT);
		if (g_ufs5.slot_waiters > 0u) {
			g_ufs5.slot_waiters--;
		}
	}
}

int
ufs5_xnu_ro_lun_read_capacity(uint8_t lun, uint64_t *out_blocks,
    uint32_t *out_block_size)
{
	uint64_t blocks = 0u;
	uint32_t bsz = 0u;
	int rc;

	if (lun > UFS5_RO_LUN_MAX || out_blocks == NULL || out_block_size == NULL) {
		return -EINVAL;
	}
	rc = ufs5_ro_slot0_acquire();
	if (rc != 0) {
		return rc;
	}

	/* Clear Unit Attention on freshly probed LUNs (1..5) before READ CAPACITY. */
	for (uint32_t attempt = 0u; attempt < 3u; attempt++) {
		rc = ufs5_hc_test_unit_ready(&g_ufs5.hc, lun);
		if (rc == 0) {
			break;
		}
		if (rc == -EAGAIN) {
			ufs5_udelay(1000u);
			continue;
		}
		goto out;
	}
	if (rc != 0) {
		goto out;
	}

	rc = ufs5_hc_read_capacity16(&g_ufs5.hc, lun, &blocks, &bsz);
	if (rc != 0) {
		rc = ufs5_hc_read_capacity10(&g_ufs5.hc, lun, &blocks, &bsz);
		if (rc != 0) {
			goto out;
		}
	}
	if (blocks == 0u || (bsz != UFS5_BLOCK_BYTES && bsz != 512u)) {
		rc = -EIO;
		goto out;
	}
	*out_blocks = blocks;
	*out_block_size = bsz;
	rc = 0;

out:
	ufs5_slot_release(0u);
	return rc;
}

int
ufs5_xnu_ro_lun_read_blocks(uint8_t lun, uint64_t lba, uint32_t block_count,
    void *dst_va, size_t dst_cap)
{
	uint8_t *out = (uint8_t *)dst_va;
	uint32_t blk_sz;
	uint32_t slot = 0u;
	struct ufs5_slot_bounce *sb;
	struct ufs5_dma_seg *sg_segs;
	int err;

	if (lun > UFS5_RO_LUN_MAX || dst_va == NULL || block_count == 0u) {
		return -EINVAL;
	}
	if (!g_ufs5.ready || g_ufs5.quiesced ||
	    !g_ufs5.hc.switched_in || g_ufs5.hc.quiesced ||
	    g_ufs5.mtx == NULL) {
		return -ENXIO;
	}
	blk_sz = g_ufs5.hc.capacity_valid ? g_ufs5.hc.block_size : UFS5_BLOCK_BYTES;
	if (blk_sz != UFS5_BLOCK_BYTES && blk_sz != 512u) {
		return -EIO;
	}
	if ((uint64_t)block_count > (uint64_t)dst_cap / (uint64_t)blk_sz) {
		return -ENOSPC;
	}
	if (lba > UINT64_MAX - (uint64_t)block_count) {
		return -EINVAL;
	}

	err = ufs5_slot_acquire(false, &slot);
	if (err != 0) {
		return (err > 0) ? -err : err;
	}
	sb = &g_ufs5.slot_bounce[slot];
	sg_segs = g_ufs5.slot_sg_segs[slot];
	if (!g_ufs5.ready || g_ufs5.quiesced ||
	    !g_ufs5.hc.switched_in || g_ufs5.hc.quiesced ||
	    sb->va == NULL || sb->blocks == 0u) {
		ufs5_slot_release(slot);
		return -ENXIO;
	}

	/* Strictly bounce-buffered read-only path (zero dc civac on caller pages). */
	err = 0;
	for (uint32_t done = 0u; done < block_count;) {
		uint32_t n = block_count - done;
		uint32_t max_blk = (blk_sz == UFS5_BLOCK_BYTES)
		    ? sb->blocks
		    : (sb->bytes / blk_sz);
		size_t chunk_bytes;
		int rc;

		if (max_blk == 0u) {
			err = -EIO;
			break;
		}
		if (n > max_blk) {
			n = max_blk;
		}
		chunk_bytes = (size_t)n * (size_t)blk_sz;
		if (!g_ufs5.using_low_dma && sb->nsegs > 0u) {
			size_t use_nsegs = 0u;

			rc = ufs5_fastio_slice_segs(sb->segs, sb->nsegs,
			    chunk_bytes, sg_segs, UFS5_PRDT_MAX_ENTRIES, &use_nsegs);
			if (rc != 0) {
				err = -EIO;
				break;
			}
			rc = ufs5_hc_read_blocks_sg_slot(&g_ufs5.hc, slot, lun,
			    lba + (uint64_t)done, n, sg_segs, use_nsegs, false);
		} else {
			struct ufs5_dma_seg seg;

			seg.va = sb->va;
			seg.pa = sb->pa;
			seg.len = (uint32_t)chunk_bytes;
			rc = ufs5_hc_read_blocks_sg_slot(&g_ufs5.hc, slot, lun,
			    lba + (uint64_t)done, n, &seg, 1u, false);
		}
		if (rc != 0) {
			err = (rc < 0) ? rc : -EIO;
			break;
		}
		if (g_ufs5.using_low_dma) {
			ufs5_dma_copy_from(out + (size_t)done * (size_t)blk_sz,
			    sb->va, chunk_bytes);
		} else {
			memcpy(out + (size_t)done * (size_t)blk_sz,
			    sb->va, chunk_bytes);
		}
		done += n;
	}

	ufs5_slot_release(slot);
	return err;
}
