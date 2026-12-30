// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Strictly read-only LUN-0 GPT parser (4096-byte logical blocks) and
 * bounds-checked partition reader for HakiOS SM8950 ("unixnu").
 */
#ifndef HAKIOS_UFS5_GPT_H
#define HAKIOS_UFS5_GPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ufs5_hc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UFS5_GPT_MAX_ENTRIES            256u
#define UFS5_GPT_ENTRY_SIZE             128u
#define UFS5_GPT_MAX_TABLE_BYTES        (UFS5_GPT_MAX_ENTRIES * UFS5_GPT_ENTRY_SIZE)
#define UFS5_GPT_SIGNATURE              UINT64_C(0x5452415020494645) /* "EFI PART" */
#define UFS5_GPT_REVISION_1_0           0x00010000u

/* Linux Filesystem Data GUID: GPT type */
extern const uint8_t UFS5_GUID_LINUX_DATA[16];

struct ufs5_gpt_part {
	bool valid;
	uint32_t index;
	uint8_t type_guid[16];
	uint8_t unique_guid[16];
	uint64_t first_lba;
	uint64_t last_lba;
	uint64_t num_blocks;
	uint64_t attributes;
	char name[37];
};

struct ufs5_gpt_disk {
	bool valid;
	uint32_t block_size;
	uint64_t disk_blocks;
	uint8_t disk_guid[16];
	uint64_t first_usable_lba;
	uint64_t last_usable_lba;
	uint32_t header_crc32_primary;
	uint32_t header_crc32_backup;
	uint32_t array_crc32;
	uint32_t entry_count;
	uint32_t active_partitions;
	struct ufs5_gpt_part parts[UFS5_GPT_MAX_ENTRIES];
};

/*
 * Verify Protective MBR, Primary & Backup GPT headers and arrays over LUN 0,
 * enforce non-overlap & usable-LBA bounds, and decode UTF-16LE partition names.
 * Caller supplies a 4096-byte aligned scratch workspace of at least 36 KiB
 * (4096 + 2 * 128 * 128 for 128-entry GPT, or up to 4096 + 64 KiB = 68 KiB for
 * 256 entries); ONLY the first 4096-byte block (dma_pa) is used for physical DMA,
 * making this safe across non-contiguous 4 KiB / 16 KiB XNU kernel allocations.
 */
int ufs5_gpt_read_and_verify(struct ufs5_hc *hc, uint8_t lun,
    void *dma_va, uint64_t dma_pa, size_t dma_size,
    struct ufs5_gpt_disk *out_disk);

/*
 * Split variant for non-cacheable (Device-GRE) DMA windows: exactly ONE 4 KiB
 * block (blk_dma_va/blk_dma_pa) lives in DMA memory and is only accessed via
 * ufs5_dma_copy_from(); ram_work_va (normal RAM, >= 4096 + 2 * table blocks,
 * i.e. 4096 + 2 * 16384 for 128 entries) holds [ram_blk | pri_tbl | bak_tbl]
 * and ALL parsing / CRC32 / memcmp happens there.
 */
int ufs5_gpt_read_and_verify_split(struct ufs5_hc *hc, uint8_t lun,
    void *blk_dma_va, uint64_t blk_dma_pa, void *ram_work_va, size_t ram_work_size,
    struct ufs5_gpt_disk *out_disk);

int ufs5_gpt_probe_unixnu_split(struct ufs5_hc *hc, void *blk_dma_va, uint64_t blk_dma_pa,
    void *ram_work_va, size_t ram_work_size, struct ufs5_gpt_disk *out_disk,
    struct ufs5_gpt_part *out_unixnu);

/* Find an exact partition name (case-sensitive ASCII/UTF-16LE); ensures unique. */
int ufs5_gpt_find_partition(const struct ufs5_gpt_disk *disk, const char *name,
    struct ufs5_gpt_part *out_part);

/* Convenience helper verifying LUN 0 GPT and finding unique "unixnu". */
int ufs5_gpt_probe_unixnu(struct ufs5_hc *hc, void *dma_va, uint64_t dma_pa,
    size_t dma_size, struct ufs5_gpt_disk *out_disk,
    struct ufs5_gpt_part *out_unixnu);

/* Strictly bounds-checked read within a verified partition (4096-byte LBAs). */
int ufs5_part_read_blocks(struct ufs5_hc *hc, uint8_t lun,
    const struct ufs5_gpt_part *part, uint64_t part_lba, uint32_t block_count,
    void *buf_va, uint64_t buf_pa, bool force_read16);

int ufs5_part_read_blocks_sg(struct ufs5_hc *hc, uint8_t lun,
    const struct ufs5_gpt_part *part, uint64_t part_lba, uint32_t block_count,
    const struct ufs5_dma_seg *segs, size_t nsegs, bool force_read16);

/* Helper exposed for unit tests and metadata verification. */
uint32_t ufs5_crc32_ieee(const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_UFS5_GPT_H */
