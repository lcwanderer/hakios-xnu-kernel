// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Strictly read-only LUN-0 GPT parser (4096-byte logical blocks) and
 * bounds-checked partition reader ("unixnu").
 */
#include "ufs5_gpt.h"
#include "ufs5_mmio.h"

#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif
#include <string.h>

#ifdef KERNEL
#include <libkern/crc.h>
#endif

#ifndef EINVAL
#define EINVAL  22
#endif
#ifndef EIO
#define EIO     5
#endif
#ifndef ENOENT
#define ENOENT  2
#endif
#ifndef EOVERFLOW
#define EOVERFLOW 84
#endif

/* Mixed-endian GPT GUID encoding for GPT type */
const uint8_t UFS5_GUID_LINUX_DATA[16] = {
	0xaf, 0x3d, 0xc6, 0x0f,
	0x83, 0x84,
	0x72, 0x47,
	0x8e, 0x79,
	0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4,
};

#define UFS5_GPT_DMA_MIN_BYTES  (UFS5_BLOCK_BYTES + 2u * 128u * UFS5_GPT_ENTRY_SIZE)

static inline uint16_t
le16_rd(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
le32_rd(const uint8_t *p)
{
	return (uint32_t)p[0] |
	    ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) |
	    ((uint32_t)p[3] << 24);
}

static inline uint64_t
le64_rd(const uint8_t *p)
{
	return (uint64_t)le32_rd(p) | ((uint64_t)le32_rd(p + 4) << 32);
}

static uint32_t
ufs5_crc32_ieee_step(uint32_t crc, const void *data, size_t len)
{
#ifdef KERNEL
	return crc32(crc, data, len);
#else
	const uint8_t *buf = (const uint8_t *)data;
	crc ^= 0xffffffffu;

	for (size_t i = 0; i < len; i++) {
		crc ^= buf[i];
		for (int bit = 0; bit < 8; bit++) {
			uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
			crc = (crc >> 1) ^ (0xedb88320u & mask);
		}
	}
	return crc ^ 0xffffffffu;
#endif
}

uint32_t
ufs5_crc32_ieee(const void *data, size_t len)
{
	return ufs5_crc32_ieee_step(0u, data, len);
}

static bool
guid_is_zero(const uint8_t guid[16])
{
	for (size_t i = 0; i < 16u; i++) {
		if (guid[i] != 0u) {
			return false;
		}
	}
	return true;
}

static int
verify_pmbr(const uint8_t *blk, uint64_t disk_blocks)
{
	uint32_t p_lba, p_size;
	uint8_t ostype;

	if (le16_rd(&blk[510]) != 0xaa55u) {
		return -EINVAL;
	}

	/* Slot 0 at 446..461 must be GPT Protective MBR (0xEE). */
	ostype = blk[446 + 4];
	p_lba = le32_rd(&blk[446 + 8]);
	p_size = le32_rd(&blk[446 + 12]);
	if (ostype != 0xeeu || p_lba != 1u || p_size == 0u) {
		return -EINVAL;
	}
	if (p_size != 0xffffffffu) {
		if (disk_blocks - 1u >= 0xffffffffULL ||
		    p_size != (uint32_t)(disk_blocks - 1u)) {
			return -EINVAL;
		}
	}

	/* Slots 1..3 must be unused in strict protective MBR. */
	for (size_t slot = 1u; slot < 4u; slot++) {
		const uint8_t *rec = &blk[446u + slot * 16u];
		for (size_t j = 0; j < 16u; j++) {
			if (rec[j] != 0u) {
				return -EINVAL;
			}
		}
	}
	return 0;
}

struct parsed_gpt_hdr {
	uint64_t my_lba;
	uint64_t alt_lba;
	uint64_t first_usable_lba;
	uint64_t last_usable_lba;
	uint8_t disk_guid[16];
	uint64_t entries_lba;
	uint32_t entry_count;
	uint32_t entry_size;
	uint32_t header_crc32;
	uint32_t array_crc32;
};

static int
parse_and_check_header(const uint8_t *blk, uint64_t expected_my_lba,
    uint64_t expected_alt_lba, struct parsed_gpt_hdr *out)
{
	static const uint8_t zero4[4] = {0u, 0u, 0u, 0u};
	uint32_t hdr_size, rev, stored_crc, calc_crc;

	if (le64_rd(&blk[0]) != UFS5_GPT_SIGNATURE) {
		return -EINVAL;
	}
	rev = le32_rd(&blk[8]);
	hdr_size = le32_rd(&blk[12]);
	if (rev != UFS5_GPT_REVISION_1_0 || hdr_size < 92u || hdr_size > UFS5_BLOCK_BYTES) {
		return -EINVAL;
	}
	if (le32_rd(&blk[20]) != 0u) {
		return -EINVAL;
	}

	stored_crc = le32_rd(&blk[16]);
	calc_crc = ufs5_crc32_ieee_step(0u, blk, 16u);
	calc_crc = ufs5_crc32_ieee_step(calc_crc, zero4, 4u);
	if (hdr_size > 20u) {
		calc_crc = ufs5_crc32_ieee_step(calc_crc, blk + 20u, hdr_size - 20u);
	}
	if (calc_crc != stored_crc) {
		return -EINVAL;
	}

	out->my_lba = le64_rd(&blk[24]);
	out->alt_lba = le64_rd(&blk[32]);
	out->first_usable_lba = le64_rd(&blk[40]);
	out->last_usable_lba = le64_rd(&blk[48]);
	memcpy(out->disk_guid, &blk[56], 16u);
	out->entries_lba = le64_rd(&blk[72]);
	out->entry_count = le32_rd(&blk[80]);
	out->entry_size = le32_rd(&blk[84]);
	out->header_crc32 = stored_crc;
	out->array_crc32 = le32_rd(&blk[88]);

	if (out->my_lba != expected_my_lba || out->alt_lba != expected_alt_lba) {
		return -EINVAL;
	}
	if (guid_is_zero(out->disk_guid)) {
		return -EINVAL;
	}
	if (out->entry_size != UFS5_GPT_ENTRY_SIZE ||
	    out->entry_count == 0u ||
	    out->entry_count > UFS5_GPT_MAX_ENTRIES) {
		return -EINVAL;
	}
	if (out->first_usable_lba > out->last_usable_lba) {
		return -EINVAL;
	}
	return 0;
}

static void
decode_utf16le_name(const uint8_t *utf16, char out[37])
{
	size_t i;
	for (i = 0u; i < 36u; i++) {
		uint16_t ch = le16_rd(&utf16[i * 2u]);
		if (ch == 0u) {
			break;
		}
		out[i] = (ch < 0x80u) ? (char)ch : '?';
	}
	out[i] = '\0';
}

/*
 * Read one 4 KiB block through the DMA bounce and copy it into normal RAM.
 * When blk_dma_va == dst_ram (legacy single-buffer host API) no copy is needed.
 * DMA memory is only ever touched by the controller and by ufs5_dma_copy_from().
 */
static int
gpt_read_blk(struct ufs5_hc *hc, uint8_t lun, uint64_t lba, void *blk_dma_va,
    uint64_t blk_dma_pa, uint8_t *dst_ram)
{
	int rc = ufs5_hc_read_blocks_contig(hc, lun, lba, 1u, blk_dma_va, blk_dma_pa, false);

	if (rc != 0) {
		return rc;
	}
	if ((void *)dst_ram != blk_dma_va) {
		ufs5_dma_copy_from(dst_ram, blk_dma_va, UFS5_BLOCK_BYTES);
	}
	return 0;
}

static int
gpt_verify_impl(struct ufs5_hc *hc, uint8_t lun, void *blk_dma_va, uint64_t blk_dma_pa,
    uint8_t *ram_work, size_t ram_work_size, struct ufs5_gpt_disk *out_disk)
{
	uint8_t *ram_blk;
	uint8_t *pri_tbl;
	uint8_t *bak_tbl;
	uint64_t disk_blocks = 0u;
	uint32_t blk_sz = 0u;
	struct parsed_gpt_hdr pri, bak;
	uint32_t tbl_bytes, tbl_blocks;
	uint32_t pri_arr_crc, bak_arr_crc;
	int rc;

	if (hc == NULL || out_disk == NULL || blk_dma_va == NULL || ram_work == NULL ||
	    ram_work_size < UFS5_GPT_DMA_MIN_BYTES) {
		return -EINVAL;
	}
	/* Only the single 4096-byte DMA bounce block is touched by physical DMA. */
	if (!ufs5_dma_addr_valid(blk_dma_pa, UFS5_BLOCK_BYTES, UFS5_BLOCK_BYTES)) {
		return -EINVAL;
	}

	memset(out_disk, 0, sizeof(*out_disk));

	if (lun == 0u && hc->capacity_valid) {
		disk_blocks = hc->total_blocks;
		blk_sz = hc->block_size;
	} else {
		rc = ufs5_hc_read_capacity16(hc, lun, &disk_blocks, &blk_sz);
		if (rc != 0) {
			return rc;
		}
	}
	if (blk_sz != UFS5_BLOCK_BYTES || disk_blocks < 6u) {
		return -EINVAL;
	}

	ram_blk = ram_work;

	/* LBA 0: Protective MBR */
	rc = gpt_read_blk(hc, lun, 0u, blk_dma_va, blk_dma_pa, ram_blk);
	if (rc != 0) {
		return rc;
	}
	rc = verify_pmbr(ram_blk, disk_blocks);
	if (rc != 0) {
		return rc;
	}

	/* LBA 1: Primary GPT Header */
	rc = gpt_read_blk(hc, lun, 1u, blk_dma_va, blk_dma_pa, ram_blk);
	if (rc != 0) {
		return rc;
	}
	rc = parse_and_check_header(ram_blk, 1u, disk_blocks - 1u, &pri);
	if (rc != 0) {
		return rc;
	}

	/* Backup GPT Header at disk_blocks - 1 (auto READ(16) if >= 4G LBA) */
	rc = gpt_read_blk(hc, lun, disk_blocks - 1u, blk_dma_va, blk_dma_pa, ram_blk);
	if (rc != 0) {
		return rc;
	}
	rc = parse_and_check_header(ram_blk, disk_blocks - 1u, 1u, &bak);
	if (rc != 0) {
		return rc;
	}

	if (memcmp(pri.disk_guid, bak.disk_guid, 16u) != 0 ||
	    pri.first_usable_lba != bak.first_usable_lba ||
	    pri.last_usable_lba != bak.last_usable_lba ||
	    pri.entry_count != bak.entry_count ||
	    pri.entry_size != bak.entry_size ||
	    pri.array_crc32 != bak.array_crc32) {
		return -EINVAL;
	}

	tbl_bytes = pri.entry_count * pri.entry_size;
	tbl_blocks = (tbl_bytes + UFS5_BLOCK_BYTES - 1u) / UFS5_BLOCK_BYTES;
	if ((size_t)UFS5_BLOCK_BYTES + (size_t)2u * tbl_blocks * UFS5_BLOCK_BYTES > ram_work_size) {
		return -EINVAL;
	}
	if (pri.entries_lba < 2u ||
	    pri.entries_lba + tbl_blocks > pri.first_usable_lba ||
	    bak.entries_lba <= pri.last_usable_lba ||
	    bak.entries_lba + tbl_blocks > disk_blocks - 1u) {
		return -EINVAL;
	}

	pri_tbl = ram_work + UFS5_BLOCK_BYTES;
	bak_tbl = pri_tbl + (size_t)tbl_blocks * UFS5_BLOCK_BYTES;

	for (uint32_t b = 0u; b < tbl_blocks; b++) {
		rc = gpt_read_blk(hc, lun, bak.entries_lba + b, blk_dma_va, blk_dma_pa,
		    bak_tbl + (size_t)b * UFS5_BLOCK_BYTES);
		if (rc != 0) {
			return rc;
		}
	}
	bak_arr_crc = ufs5_crc32_ieee(bak_tbl, tbl_bytes);
	if (bak_arr_crc != bak.array_crc32) {
		return -EINVAL;
	}

	for (uint32_t b = 0u; b < tbl_blocks; b++) {
		rc = gpt_read_blk(hc, lun, pri.entries_lba + b, blk_dma_va, blk_dma_pa,
		    pri_tbl + (size_t)b * UFS5_BLOCK_BYTES);
		if (rc != 0) {
			return rc;
		}
	}
	pri_arr_crc = ufs5_crc32_ieee(pri_tbl, tbl_bytes);
	if (pri_arr_crc != pri.array_crc32 || memcmp(pri_tbl, bak_tbl, tbl_bytes) != 0) {
		return -EINVAL;
	}

	out_disk->block_size = blk_sz;
	out_disk->disk_blocks = disk_blocks;
	memcpy(out_disk->disk_guid, pri.disk_guid, 16u);
	out_disk->first_usable_lba = pri.first_usable_lba;
	out_disk->last_usable_lba = pri.last_usable_lba;
	out_disk->header_crc32_primary = pri.header_crc32;
	out_disk->header_crc32_backup = bak.header_crc32;
	out_disk->array_crc32 = pri.array_crc32;
	out_disk->entry_count = pri.entry_count;

	for (uint32_t i = 0u; i < pri.entry_count; i++) {
		const uint8_t *e = pri_tbl + (size_t)i * pri.entry_size;
		struct ufs5_gpt_part *p = &out_disk->parts[i];

		memcpy(p->type_guid, &e[0], 16u);
		if (guid_is_zero(p->type_guid)) {
			continue;
		}
		memcpy(p->unique_guid, &e[16], 16u);
		if (guid_is_zero(p->unique_guid)) {
			return -EINVAL;
		}
		p->first_lba = le64_rd(&e[32]);
		p->last_lba = le64_rd(&e[40]);
		p->attributes = le64_rd(&e[48]);
		decode_utf16le_name(&e[56], p->name);

		if (p->first_lba < pri.first_usable_lba ||
		    p->last_lba > pri.last_usable_lba ||
		    p->last_lba < p->first_lba) {
			return -EINVAL;
		}
		p->num_blocks = p->last_lba - p->first_lba + 1u;
		p->index = i;
		p->valid = true;
		out_disk->active_partitions++;

		for (uint32_t j = 0u; j < i; j++) {
			const struct ufs5_gpt_part *prev = &out_disk->parts[j];
			if (!prev->valid) {
				continue;
			}
			if (p->first_lba <= prev->last_lba && prev->first_lba <= p->last_lba) {
				return -EINVAL;
			}
		}
	}

	out_disk->valid = true;
	return 0;
}

int
ufs5_gpt_read_and_verify(struct ufs5_hc *hc, uint8_t lun,
    void *dma_va, uint64_t dma_pa, size_t dma_size,
    struct ufs5_gpt_disk *out_disk)
{
	/* Legacy single-buffer API (host tests / normal RAM): bounce == work area. */
	return gpt_verify_impl(hc, lun, dma_va, dma_pa, (uint8_t *)dma_va, dma_size, out_disk);
}

int
ufs5_gpt_read_and_verify_split(struct ufs5_hc *hc, uint8_t lun,
    void *blk_dma_va, uint64_t blk_dma_pa, void *ram_work_va, size_t ram_work_size,
    struct ufs5_gpt_disk *out_disk)
{
	return gpt_verify_impl(hc, lun, blk_dma_va, blk_dma_pa, (uint8_t *)ram_work_va,
	    ram_work_size, out_disk);
}

int
ufs5_gpt_find_partition(const struct ufs5_gpt_disk *disk, const char *name,
    struct ufs5_gpt_part *out_part)
{
	const struct ufs5_gpt_part *found = NULL;

	if (disk == NULL || !disk->valid || name == NULL || out_part == NULL) {
		return -EINVAL;
	}
	for (uint32_t i = 0u; i < disk->entry_count; i++) {
		const struct ufs5_gpt_part *p = &disk->parts[i];
		if (!p->valid) {
			continue;
		}
		if (strcmp(p->name, name) == 0) {
			if (found != NULL) {
				/* Duplicate partition name is rejected. */
				return -EINVAL;
			}
			found = p;
		}
	}
	if (found == NULL) {
		return -ENOENT;
	}
	*out_part = *found;
	return 0;
}

int
ufs5_gpt_probe_unixnu(struct ufs5_hc *hc, void *dma_va, uint64_t dma_pa,
    size_t dma_size, struct ufs5_gpt_disk *out_disk,
    struct ufs5_gpt_part *out_unixnu)
{
	int rc;

	if (out_disk == NULL || out_unixnu == NULL) {
		return -EINVAL;
	}
	rc = ufs5_gpt_read_and_verify(hc, 0u, dma_va, dma_pa, dma_size, out_disk);
	if (rc != 0) {
		return rc;
	}
	return ufs5_gpt_find_partition(out_disk, "unixnu", out_unixnu);
}

int
ufs5_gpt_probe_unixnu_split(struct ufs5_hc *hc, void *blk_dma_va, uint64_t blk_dma_pa,
    void *ram_work_va, size_t ram_work_size, struct ufs5_gpt_disk *out_disk,
    struct ufs5_gpt_part *out_unixnu)
{
	int rc;

	if (out_disk == NULL || out_unixnu == NULL) {
		return -EINVAL;
	}
	rc = ufs5_gpt_read_and_verify_split(hc, 0u, blk_dma_va, blk_dma_pa, ram_work_va,
	    ram_work_size, out_disk);
	if (rc != 0) {
		return rc;
	}
	return ufs5_gpt_find_partition(out_disk, "unixnu", out_unixnu);
}

int
ufs5_part_read_blocks_sg(struct ufs5_hc *hc, uint8_t lun,
    const struct ufs5_gpt_part *part, uint64_t part_lba, uint32_t block_count,
    const struct ufs5_dma_seg *segs, size_t nsegs, bool force_read16)
{
	if (hc == NULL || part == NULL || !part->valid || block_count == 0u) {
		return -EINVAL;
	}
	if (part_lba >= part->num_blocks || block_count > part->num_blocks - part_lba) {
		return -EOVERFLOW;
	}
	return ufs5_hc_read_blocks_sg(hc, lun, part->first_lba + part_lba,
	    block_count, segs, nsegs, force_read16);
}

int
ufs5_part_read_blocks(struct ufs5_hc *hc, uint8_t lun,
    const struct ufs5_gpt_part *part, uint64_t part_lba, uint32_t block_count,
    void *buf_va, uint64_t buf_pa, bool force_read16)
{
	if (hc == NULL || part == NULL || !part->valid || block_count == 0u) {
		return -EINVAL;
	}
	if (part_lba >= part->num_blocks || block_count > part->num_blocks - part_lba) {
		return -EOVERFLOW;
	}
	return ufs5_hc_read_blocks_contig(hc, lun, part->first_lba + part_lba,
	    block_count, buf_va, buf_pa, force_read16);
}
