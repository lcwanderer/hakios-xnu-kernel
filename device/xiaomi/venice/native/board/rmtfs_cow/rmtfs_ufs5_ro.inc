/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * rmtfs_ufs5_ro.inc -- Pure-integer freestanding UFS5 strictly Read-Only EFS
 * + modem_a GPT lookup, 512-byte RMTFS sector reader, and byte-offset reader.
 * Included by rmtfs_cow.c so rmtfs_cow.o remains a single drop-in replacement.
 */
#include "rmtfs_ufs5_ro.h"

static const char *const k_efs_part_names[RMTFS_MAX_PARTITIONS] = {
	"modemst1",
	"modemst2",
	"fsg",
	"fsc"
};

uint32_t rmtfs_ufs5_crc32_ieee(const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = 0xffffffffu;

	for (size_t i = 0u; i < len; i++) {
		crc ^= (uint32_t)p[i];
		for (uint32_t b = 0u; b < 8u; b++) {
			uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
			crc = (crc >> 1) ^ (0xedb88320u & mask);
		}
	}
	return ~crc;
}

int rmtfs_ufs5_ro_check_opcode(uint8_t scsi_opcode)
{
	switch (scsi_opcode) {
	case RMTFS_SCSI_TEST_UNIT_READY:
	case RMTFS_SCSI_INQUIRY:
	case RMTFS_SCSI_READ_CAPACITY_10:
	case RMTFS_SCSI_READ_10:
	case RMTFS_SCSI_READ_16:
	case RMTFS_SCSI_SERVICE_ACTION_IN_16:
		return CELL_OK;
	default:
		/* Every write, erase, discard, unmap, sync, or unknown opcode is hard-denied. */
		return CELL_EROFS;
	}
}

int rmtfs_ufs5_ro_init(struct rmtfs_ufs5_ro *u, const struct rmtfs_ufs5_ro_ops *ops)
{
	if (!u || !ops || !ops->read_blocks) {
		return CELL_EINVAL;
	}
	cell_memset(u, 0, sizeof(*u));
	u->ops = *ops;
	u->initialized = true;
	return CELL_OK;
}

static bool ufs5_decode_gpt_name(const uint8_t ent_name[72], char out[16])
{
	uint32_t pos = 0u;

	cell_memset(out, 0, 16u);
	for (uint32_t i = 0u; i < 36u; i++) {
		uint16_t ch = cell_rd_le16(ent_name + (i * 2u));
		if (ch == 0u) {
			break;
		}
		if (ch < 0x20u || ch > 0x7eu || pos >= 15u) {
			return false;
		}
		out[pos++] = (char)ch;
	}
	out[pos] = '\0';
	return pos > 0u;
}

static int ufs5_fill_extent(struct rmtfs_ufs5_ro *u,
			    struct rmtfs_ufs5_part_extent *ext,
			    uint8_t lun, uint32_t block_size,
			    uint64_t first_usable, uint64_t last_usable,
			    const uint8_t *ent, const char pname[16])
{
	uint64_t p_first = cell_rd_le64(ent + 32);
	uint64_t p_last = cell_rd_le64(ent + 40);
	uint64_t p_blocks, sec64;
	uint32_t scale;

	if (p_first < first_usable || p_last > last_usable || p_last < p_first) {
		u->stats.bounds_rejected++;
		return CELL_EBADMSG;
	}
	p_blocks = (p_last - p_first) + 1ULL;
	scale = block_size / RMTFS_SECTOR_SIZE;
	if (p_blocks > 0xffffffffULL / (uint64_t)scale) {
		u->stats.bounds_rejected++;
		return CELL_ENOSPC;
	}
	sec64 = p_blocks * (uint64_t)scale;
	ext->found = true;
	ext->lun = lun;
	ext->block_size = block_size;
	ext->first_lba = p_first;
	ext->last_lba = p_last;
	ext->num_blocks = p_blocks;
	ext->rmtfs_sectors = (uint32_t)sec64;
	cell_memcpy(ext->name, pname, 16u);
	return CELL_OK;
}

static int ufs5_try_load_gpt_header_and_array(struct rmtfs_ufs5_ro *u, uint8_t lun,
					      uint64_t hdr_lba, bool is_backup,
					      uint64_t total_blocks, uint32_t block_size,
					      uint8_t *work_buf, uint32_t work_cap,
					      uint64_t *out_first_usable,
					      uint64_t *out_last_usable,
					      uint32_t *out_num_entries,
					      uint32_t *out_ent_sz)
{
	uint8_t saved_crc[4];
	uint64_t sig, my_lba, alt_lba, first_usable, last_usable, ent_lba;
	uint32_t rev, hdr_sz, hdr_crc_orig, hdr_crc_calc;
	uint32_t num_entries, ent_sz, arr_crc_orig;
	uint64_t arr_bytes64;
	uint32_t arr_bytes, arr_blocks;
	int rc;

	rc = u->ops.read_blocks(u->ops.ctx, lun, hdr_lba, 1u, u->blk_buf, block_size);
	if (rc != CELL_OK) {
		return rc;
	}
	u->stats.read_ops++;
	u->stats.read_blocks++;
	u->stats.read_bytes += block_size;

	sig = cell_rd_le64(u->blk_buf + 0);
	rev = cell_rd_le32(u->blk_buf + 8);
	hdr_sz = cell_rd_le32(u->blk_buf + 12);
	hdr_crc_orig = cell_rd_le32(u->blk_buf + 16);
	my_lba = cell_rd_le64(u->blk_buf + 24);
	alt_lba = cell_rd_le64(u->blk_buf + 32);
	first_usable = cell_rd_le64(u->blk_buf + 40);
	last_usable = cell_rd_le64(u->blk_buf + 48);
	ent_lba = cell_rd_le64(u->blk_buf + 72);
	num_entries = cell_rd_le32(u->blk_buf + 80);
	ent_sz = cell_rd_le32(u->blk_buf + 84);
	arr_crc_orig = cell_rd_le32(u->blk_buf + 88);

	if (sig != RMTFS_UFS5_GPT_SIG || rev != RMTFS_UFS5_GPT_REV_1_0 ||
	    hdr_sz < RMTFS_UFS5_GPT_HDR_MIN || hdr_sz > block_size ||
	    my_lba != hdr_lba ||
	    first_usable < 2ULL || last_usable < first_usable ||
	    ent_lba < 2ULL || ent_sz < RMTFS_UFS5_GPT_ENT_MIN ||
	    ent_sz > RMTFS_UFS5_GPT_ENT_MAX ||
	    num_entries == 0u || num_entries > RMTFS_UFS5_GPT_MAX_ENTRIES) {
		return CELL_EBADMSG;
	}
	if (!is_backup) {
		if (my_lba != 1ULL || alt_lba < 3ULL ||
		    (total_blocks > 0ULL && alt_lba >= total_blocks) ||
		    (total_blocks > 0ULL && last_usable >= alt_lba)) {
			return CELL_EBADMSG;
		}
	} else {
		if (alt_lba != 1ULL || hdr_lba < 3ULL || last_usable >= hdr_lba) {
			return CELL_EBADMSG;
		}
	}

	cell_memcpy(saved_crc, u->blk_buf + 16, 4u);
	cell_memset(u->blk_buf + 16, 0u, 4u);
	hdr_crc_calc = rmtfs_ufs5_crc32_ieee(u->blk_buf, hdr_sz);
	cell_memcpy(u->blk_buf + 16, saved_crc, 4u);
	if (hdr_crc_calc != hdr_crc_orig) {
		return CELL_EBADMSG;
	}

	arr_bytes64 = (uint64_t)num_entries * (uint64_t)ent_sz;
	if (arr_bytes64 > (uint64_t)work_cap || arr_bytes64 > 0x100000ULL) {
		return CELL_ENOSPC;
	}
	arr_bytes = (uint32_t)arr_bytes64;
	arr_blocks = (arr_bytes + block_size - 1u) / block_size;
	if (arr_blocks == 0u) {
		return CELL_EBADMSG;
	}
	if (!is_backup) {
		if (ent_lba >= first_usable || (uint64_t)arr_blocks > first_usable - ent_lba) {
			return CELL_EBADMSG;
		}
	} else {
		if (ent_lba <= last_usable || ent_lba >= hdr_lba ||
		    (uint64_t)arr_blocks > hdr_lba - ent_lba) {
			return CELL_EBADMSG;
		}
	}

	for (uint32_t b = 0u; b < arr_blocks; b++) {
		uint32_t off = b * block_size;
		uint32_t take = (arr_bytes - off < block_size) ? (arr_bytes - off) : block_size;
		rc = u->ops.read_blocks(u->ops.ctx, lun, ent_lba + (uint64_t)b, 1u,
					u->blk_buf, block_size);
		if (rc != CELL_OK) {
			return rc;
		}
		u->stats.read_ops++;
		u->stats.read_blocks++;
		u->stats.read_bytes += block_size;
		cell_memcpy(work_buf + off, u->blk_buf, take);
	}

	if (rmtfs_ufs5_crc32_ieee(work_buf, arr_bytes) != arr_crc_orig) {
		return CELL_EBADMSG;
	}

	*out_first_usable = first_usable;
	*out_last_usable  = last_usable;
	*out_num_entries  = num_entries;
	*out_ent_sz       = ent_sz;
	return CELL_OK;
}

static int ufs5_parse_one_lun_gpt(struct rmtfs_ufs5_ro *u, uint8_t lun,
				  uint8_t *work_buf, uint32_t work_cap,
				  bool found_any[RMTFS_MAX_PARTITIONS],
				  bool *found_modem_a)
{
	uint64_t total_blocks = 0ULL;
	uint32_t block_size = RMTFS_UFS5_BLOCK_SIZE_4K;
	uint64_t first_usable = 0ULL;
	uint64_t last_usable = 0ULL;
	uint32_t num_entries = 0u;
	uint32_t ent_sz = 0u;
	int rc;

	if (lun >= RMTFS_UFS5_MAX_LUN_SCAN) {
		u->stats.bounds_rejected++;
		return CELL_EINVAL;
	}
	u->stats.gpt_luns_scanned++;
	if (u->ops.read_capacity) {
		rc = u->ops.read_capacity(u->ops.ctx, lun, &total_blocks, &block_size);
		if (rc != CELL_OK) {
			u->stats.gpt_rejected_luns++;
			return rc;
		}
	}
	if (block_size != RMTFS_UFS5_BLOCK_SIZE_4K && block_size != RMTFS_UFS5_BLOCK_SIZE_512) {
		u->stats.gpt_rejected_luns++;
		return CELL_EPROTO;
	}

	/* 1. Try Primary GPT at LBA 1 (strictly read-only). */
	rc = ufs5_try_load_gpt_header_and_array(u, lun, 1ULL, false, total_blocks,
						block_size, work_buf, work_cap,
						&first_usable, &last_usable,
						&num_entries, &ent_sz);
	/* 2. Read-only Backup GPT fallback at LBA (total_blocks - 1) if Primary is corrupt. */
	if (rc == CELL_EBADMSG && total_blocks >= 6ULL) {
		int brc = ufs5_try_load_gpt_header_and_array(u, lun, total_blocks - 1ULL,
							     true, total_blocks, block_size,
							     work_buf, work_cap,
							     &first_usable, &last_usable,
							     &num_entries, &ent_sz);
		if (brc == CELL_OK) {
			u->stats.gpt_backup_recovered++;
			rc = CELL_OK;
		}
	}
	if (rc != CELL_OK) {
		u->stats.gpt_rejected_luns++;
		return rc;
	}

	u->stats.gpt_valid_luns++;

	/* Inspect all entries for unique exact matches on EFS + modem_a. */
	for (uint32_t i = 0u; i < num_entries; i++) {
		const uint8_t *ent = work_buf + (i * ent_sz);
		bool zero_type = true;
		char pname[16];

		for (uint32_t k = 0u; k < 16u; k++) {
			if (ent[k] != 0u) {
				zero_type = false;
				break;
			}
		}
		if (zero_type) {
			continue;
		}
		if (!ufs5_decode_gpt_name(ent + 56, pname)) {
			continue;
		}
		if (cell_streq_n(pname, "modem_a", sizeof(pname))) {
			if (*found_modem_a) {
				u->stats.ambiguous_rejected++;
				cell_memset(&u->modem_a, 0, sizeof(u->modem_a));
				return CELL_EPROTO;
			}
			rc = ufs5_fill_extent(u, &u->modem_a, lun, block_size,
					      first_usable, last_usable, ent, pname);
			if (rc != CELL_OK) {
				return rc;
			}
			*found_modem_a = true;
			continue;
		}
		for (uint32_t pid = 0u; pid < RMTFS_MAX_PARTITIONS; pid++) {
			if (!cell_streq_n(pname, k_efs_part_names[pid], sizeof(pname))) {
				continue;
			}
			if (found_any[pid]) {
				/* Duplicate partition name across/within LUNs: fail closed. */
				u->stats.ambiguous_rejected++;
				cell_memset(&u->parts[pid], 0, sizeof(u->parts[pid]));
				return CELL_EPROTO;
			}
			rc = ufs5_fill_extent(u, &u->parts[pid], lun, block_size,
					      first_usable, last_usable, ent, pname);
			if (rc != CELL_OK) {
				return rc;
			}
			found_any[pid] = true;
		}
	}
	return CELL_OK;
}

int rmtfs_ufs5_ro_scan_gpt(struct rmtfs_ufs5_ro *u, const uint8_t *luns,
			   uint32_t num_luns, uint8_t *work_buf, uint32_t work_cap)
{
	bool found_any[RMTFS_MAX_PARTITIONS] = { false, false, false, false };
	bool found_modem_a = false;
	uint32_t found_count = 0u;
	int last_err = CELL_ENOENT;

	if (!u || !u->initialized || !luns || num_luns == 0u ||
	    num_luns > RMTFS_UFS5_MAX_LUN_SCAN || !work_buf ||
	    work_cap < RMTFS_UFS5_BLOCK_SIZE_4K) {
		return CELL_EINVAL;
	}
	if (u->ops.is_ready && !u->ops.is_ready(u->ops.ctx)) {
		return CELL_ESTATE;
	}

	cell_memset(u->parts, 0, sizeof(u->parts));
	cell_memset(&u->modem_a, 0, sizeof(u->modem_a));
	u->gpt_scanned = false;

	{
		uint32_t seen_lun_mask = 0u;
		for (uint32_t i = 0u; i < num_luns; i++) {
			uint8_t lun = luns[i];
			int rc;
			if (lun >= RMTFS_UFS5_MAX_LUN_SCAN) {
				u->stats.bounds_rejected++;
				return CELL_EINVAL;
			}
			if ((seen_lun_mask & (1u << lun)) != 0u) {
				/* Deduplicate repeated LUN numbers in caller array */
				continue;
			}
			seen_lun_mask |= (1u << lun);
			rc = ufs5_parse_one_lun_gpt(u, lun, work_buf, work_cap,
						    found_any, &found_modem_a);
			if (rc == CELL_EPROTO) {
				/* Ambiguous duplicate partition name: hard fail closed. */
				cell_memset(u->parts, 0, sizeof(u->parts));
				cell_memset(&u->modem_a, 0, sizeof(u->modem_a));
				return CELL_EPROTO;
			}
			if (rc != CELL_OK) {
				last_err = rc;
			}
		}
	}

	for (uint32_t pid = 0u; pid < RMTFS_MAX_PARTITIONS; pid++) {
		if (u->parts[pid].found) {
			found_count++;
		}
	}
	u->gpt_scanned = true;
	if (found_count == 0u && !u->modem_a.found) {
		return last_err;
	}
	return CELL_OK;
}

int rmtfs_ufs5_ro_read_extent_bytes(struct rmtfs_ufs5_ro *u,
				    const struct rmtfs_ufs5_part_extent *ext,
				    uint64_t byte_off, uint32_t len,
				    uint8_t *dst, uint32_t dst_cap)
{
	uint64_t ext_bytes;
	uint32_t done = 0u;

	if (!u || !u->initialized || !u->ops.read_blocks || !ext || !ext->found ||
	    !dst || len == 0u) {
		return CELL_EINVAL;
	}
	if (len > dst_cap) {
		u->stats.bounds_rejected++;
		return CELL_ENOSPC;
	}
	if (u->ops.is_ready && !u->ops.is_ready(u->ops.ctx)) {
		return CELL_ESTATE;
	}
	if (ext->lun >= RMTFS_UFS5_MAX_LUN_SCAN ||
	    (ext->block_size != RMTFS_UFS5_BLOCK_SIZE_4K &&
	     ext->block_size != RMTFS_UFS5_BLOCK_SIZE_512)) {
		u->stats.bounds_rejected++;
		return CELL_EINVAL;
	}
	if (ext->num_blocks > UINT64_MAX / (uint64_t)ext->block_size) {
		u->stats.bounds_rejected++;
		return CELL_ENOSPC;
	}
	ext_bytes = ext->num_blocks * (uint64_t)ext->block_size;
	if (byte_off > ext_bytes || (uint64_t)len > ext_bytes - byte_off) {
		u->stats.bounds_rejected++;
		return CELL_EINVAL;
	}

	while (done < len) {
		uint64_t pos = byte_off + (uint64_t)done;
		uint64_t rel_blk = pos / (uint64_t)ext->block_size;
		uint32_t blk_off = (uint32_t)(pos % (uint64_t)ext->block_size);
		uint32_t take = ext->block_size - blk_off;
		uint64_t abs_lba;
		int rc;

		if (take > len - done) {
			take = len - done;
		}
		if (rel_blk >= ext->num_blocks || ext->first_lba > (~0ULL - rel_blk)) {
			u->stats.bounds_rejected++;
			return CELL_EINVAL;
		}
		abs_lba = ext->first_lba + rel_blk;
		if (abs_lba > ext->last_lba) {
			u->stats.bounds_rejected++;
			return CELL_EINVAL;
		}
		rc = u->ops.read_blocks(u->ops.ctx, ext->lun, abs_lba, 1u,
					u->blk_buf, ext->block_size);
		if (rc != CELL_OK) {
			return rc;
		}
		u->stats.read_ops++;
		u->stats.read_blocks++;
		u->stats.read_bytes += ext->block_size;
		cell_memcpy(dst + done, u->blk_buf + blk_off, take);
		done += take;
	}
	return CELL_OK;
}

int rmtfs_ufs5_ro_read_sectors(void *ctx, enum rmtfs_part_id part,
			       uint32_t sector, uint32_t count,
			       uint8_t *dst, uint32_t dst_cap)
{
	struct rmtfs_ufs5_ro *u = (struct rmtfs_ufs5_ro *)ctx;
	const struct rmtfs_ufs5_part_extent *ext;
	uint64_t byte_off, bytes64;

	if (!u || !u->initialized || !dst || count == 0u ||
	    (uint32_t)part >= RMTFS_MAX_PARTITIONS) {
		return CELL_EINVAL;
	}
	ext = &u->parts[part];
	if (!ext->found) {
		return CELL_ENOENT;
	}
	if (sector > ext->rmtfs_sectors || count > ext->rmtfs_sectors - sector) {
		u->stats.bounds_rejected++;
		return CELL_EINVAL;
	}
	bytes64 = (uint64_t)count * (uint64_t)RMTFS_SECTOR_SIZE;
	if (bytes64 > (uint64_t)dst_cap) {
		u->stats.bounds_rejected++;
		return CELL_ENOSPC;
	}
	byte_off = (uint64_t)sector * (uint64_t)RMTFS_SECTOR_SIZE;
	return rmtfs_ufs5_ro_read_extent_bytes(u, ext, byte_off, (uint32_t)bytes64,
					       dst, dst_cap);
}

int rmtfs_ufs5_ro_to_backing(struct rmtfs_ufs5_ro *u, struct rmtfs_ro_backing *out)
{
	if (!u || !u->initialized || !out) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	out->ctx = u;
	out->read_sectors = rmtfs_ufs5_ro_read_sectors;
	for (uint32_t pid = 0u; pid < RMTFS_MAX_PARTITIONS; pid++) {
		out->sector_count[pid] = u->parts[pid].found ? u->parts[pid].rmtfs_sectors : 0u;
	}
	return CELL_OK;
}

int rmtfs_ufs5_ro_write_blocks(struct rmtfs_ufs5_ro *u, enum rmtfs_part_id part,
			       uint32_t sector, uint32_t count, const uint8_t *src)
{
	(void)part;
	(void)sector;
	(void)count;
	(void)src;
	if (u) {
		u->stats.refused_mutating_ops++;
	}
	/* HARDWARE RED LINE: zero physical writes ever permitted. */
	return CELL_EROFS;
}

int rmtfs_ufs5_ro_erase_blocks(struct rmtfs_ufs5_ro *u, enum rmtfs_part_id part,
			       uint32_t sector, uint32_t count)
{
	(void)part;
	(void)sector;
	(void)count;
	if (u) {
		u->stats.refused_mutating_ops++;
	}
	return CELL_EROFS;
}

int rmtfs_ufs5_ro_discard_blocks(struct rmtfs_ufs5_ro *u, enum rmtfs_part_id part,
				 uint32_t sector, uint32_t count)
{
	(void)part;
	(void)sector;
	(void)count;
	if (u) {
		u->stats.refused_mutating_ops++;
	}
	return CELL_EROFS;
}

int rmtfs_ufs5_ro_flush(struct rmtfs_ufs5_ro *u)
{
	if (u) {
		u->stats.refused_mutating_ops++;
	}
	return CELL_EROFS;
}

int rmtfs_ufs5_ro_bind_external_hooks(struct rmtfs_ufs5_external_hooks *out_hooks,
				      const struct rmtfs_ufs5_external_hooks *in_hooks)
{
	if (!out_hooks || !in_hooks) {
		return CELL_EINVAL;
	}
	cell_memset(out_hooks, 0, sizeof(*out_hooks));
	/* Fail closed unless BOTH HC context AND slot-acquire/release serialization
	 * hooks are supplied so multi-LUN RO reads NEVER collide with live APFS
	 * QD=8 I/O on UTRD/UCD slot 0! */
	if (!in_hooks->hc_ctx || !in_hooks->slot_acquire || !in_hooks->slot_release ||
	    !in_hooks->hc_read_blocks_slot || !in_hooks->va_to_pa) {
		return CELL_ENOENT;
	}
	*out_hooks = *in_hooks;
	return CELL_OK;
}

int rmtfs_ufs5_ext_read_blocks(const struct rmtfs_ufs5_external_hooks *hooks,
			       uint8_t lun, uint64_t lba, uint32_t block_count,
			       uint8_t *dst, uint32_t dst_cap)
{
	uint64_t pa;
	uint64_t total_bytes;
	uint8_t slot = 0xffu;
	int rc;

	if (!hooks || !hooks->hc_ctx || !hooks->slot_acquire || !hooks->slot_release ||
	    !hooks->hc_read_blocks_slot || !hooks->va_to_pa || !dst || block_count == 0u) {
		return CELL_EINVAL;
	}
	if (lun >= RMTFS_UFS5_MAX_LUN_SCAN) {
		return CELL_EINVAL;
	}
	if (hooks->xnu_is_ready && !hooks->xnu_is_ready()) {
		return CELL_ESTATE;
	}
	total_bytes = (uint64_t)block_count * (uint64_t)RMTFS_UFS5_BLOCK_SIZE_4K;
	if (total_bytes > (uint64_t)dst_cap) {
		return CELL_ENOSPC;
	}
	/* Single-PRDT 4K DMA safety: buffer PA must be 4 KiB-aligned. */
	pa = hooks->va_to_pa(dst);
	if (pa == 0ULL || (pa & 0xfffULL) != 0ULL) {
		return CELL_EINVAL;
	}
	if (lba > (~0ULL - (uint64_t)block_count)) {
		return CELL_EINVAL;
	}

	rc = hooks->slot_acquire(hooks->lock_ctx, &slot);
	if (rc != 0) {
		return rc;
	}
	rc = hooks->hc_read_blocks_slot(hooks->hc_ctx, slot, lun, lba, block_count,
					dst, pa, (lba > 0xffffffffULL));
	hooks->slot_release(hooks->lock_ctx, slot);
	return rc;
}

int rmtfs_ufs5_ext_read_capacity(const struct rmtfs_ufs5_external_hooks *hooks,
				 uint8_t lun, uint64_t *out_blocks,
				 uint32_t *out_block_size)
{
	uint8_t slot = 0xffu;
	int rc;

	if (!hooks || !hooks->hc_ctx || !hooks->slot_acquire || !hooks->slot_release ||
	    !hooks->hc_read_lun_capacity_slot || !out_blocks || !out_block_size) {
		return CELL_EINVAL;
	}
	if (lun >= RMTFS_UFS5_MAX_LUN_SCAN) {
		return CELL_EINVAL;
	}
	if (hooks->xnu_is_ready && !hooks->xnu_is_ready()) {
		return CELL_ESTATE;
	}
	rc = hooks->slot_acquire(hooks->lock_ctx, &slot);
	if (rc != 0) {
		return rc;
	}
	rc = hooks->hc_read_lun_capacity_slot(hooks->hc_ctx, slot, lun,
					      out_blocks, out_block_size);
	hooks->slot_release(hooks->lock_ctx, slot);
	return rc;
}
