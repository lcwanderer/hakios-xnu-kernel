/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * rmtfs_ufs5_ro.h -- Strictly Read-Only UFS5 GPT lookup and sector/byte reader
 * contract for EFS partitions (`modemst1`, `modemst2`, `fsg`, `fsc`) and
 * read-only firmware partition (`modem_a`).
 *
 * HARDWARE RED LINE (HARD -EROFS INVARIANT):
 *   - struct rmtfs_ufs5_ro_ops deliberately contains ZERO write/erase/discard/
 *     unmap/sync function pointers.
 *   - Every mutating entry point (`write`, `erase`, `discard`, `flush`)
 *     unconditionally returns CELL_EROFS (-30), increments
 *     `refused_mutating_ops`, and keeps `write_ops == erase_ops ==
 *     discard_ops == 0`.
 *   - `storage/venice-data-live-v29/` exports strictly read-only multi-LUN
 *     `ufs5_xnu_ro_lun_read_capacity` and `ufs5_xnu_ro_lun_read_blocks`
 *     (LUNs 0..5, zero write-path changes).
 */
#ifndef VENICE_RMTFS_UFS5_RO_H
#define VENICE_RMTFS_UFS5_RO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef VENICE_RMTFS_COW_H
#include "rmtfs_cow.h"
#endif

#define RMTFS_UFS5_BLOCK_SIZE_4K        4096u
#define RMTFS_UFS5_BLOCK_SIZE_512       512u
#define RMTFS_UFS5_GPT_SIG              0x5452415020494645ULL /* "EFI PART" */
#define RMTFS_UFS5_GPT_REV_1_0          0x00010000u
#define RMTFS_UFS5_GPT_HDR_MIN          92u
#define RMTFS_UFS5_GPT_ENT_MIN          128u
#define RMTFS_UFS5_GPT_ENT_MAX          512u
#define RMTFS_UFS5_GPT_MAX_ENTRIES      256u
#define RMTFS_UFS5_MAX_LUN_SCAN         6u /* Strictly LUN 0..5 */
#define RMTFS_UFS5_MAX_TABLE_BYTES      (128u * 128u) /* 16 KiB default ceiling */
#define RMTFS_UFS5_SCRATCH_MAX_BYTES    (RMTFS_UFS5_BLOCK_SIZE_4K + RMTFS_UFS5_MAX_TABLE_BYTES)

/* SCSI opcode whitelist constants (read-only audit) */
#define RMTFS_SCSI_TEST_UNIT_READY      0x00u
#define RMTFS_SCSI_INQUIRY              0x12u
#define RMTFS_SCSI_READ_CAPACITY_10     0x25u
#define RMTFS_SCSI_READ_10              0x28u
#define RMTFS_SCSI_READ_16              0x88u
#define RMTFS_SCSI_SERVICE_ACTION_IN_16 0x9eu
#define RMTFS_SCSI_WRITE_6              0x0au
#define RMTFS_SCSI_WRITE_10             0x2au
#define RMTFS_SCSI_SYNC_CACHE_10        0x35u
#define RMTFS_SCSI_WRITE_SAME_10        0x41u
#define RMTFS_SCSI_UNMAP                0x42u
#define RMTFS_SCSI_WRITE_16             0x8au
#define RMTFS_SCSI_WRITE_SAME_16        0x93u

/*
 * Strictly read-only UFS5 provider callbacks.
 * Deliberately has NO write, erase, discard, unmap, or sync callback.
 */
struct rmtfs_ufs5_ro_ops {
	void *ctx;
	/* Returns true when the UFS5 host controller is ready (mirrors ufs5_xnu_is_ready). */
	bool (*is_ready)(void *ctx);
	/* Reads `block_count` logical blocks starting at `lba` on `lun` (0..5) into `dst`.
	 * Implementations MUST emit ONLY READ(10)/READ(16). */
	int (*read_blocks)(void *ctx, uint8_t lun, uint64_t lba,
			   uint32_t block_count, uint8_t *dst, uint32_t dst_cap);
	/* Optional: returns total logical blocks and logical block size (512 or 4096). */
	int (*read_capacity)(void *ctx, uint8_t lun, uint64_t *out_blocks,
			     uint32_t *out_block_size);
};

struct rmtfs_ufs5_part_extent {
	bool     found;
	uint8_t  lun;
	uint32_t block_size;
	uint64_t first_lba;
	uint64_t last_lba;       /* inclusive */
	uint64_t num_blocks;
	uint32_t rmtfs_sectors;  /* 512-byte sector count (saturated if > u32 max) */
	char     name[16];
};

struct rmtfs_ufs5_ro_stats {
	uint64_t gpt_luns_scanned;
	uint64_t gpt_valid_luns;
	uint64_t gpt_backup_recovered;
	uint64_t gpt_rejected_luns;
	uint64_t read_ops;
	uint64_t read_blocks;
	uint64_t read_bytes;
	uint64_t write_ops;            /* HARD INVARIANT: ALWAYS 0 */
	uint64_t erase_ops;            /* HARD INVARIANT: ALWAYS 0 */
	uint64_t discard_ops;          /* HARD INVARIANT: ALWAYS 0 */
	uint64_t refused_mutating_ops; /* Incremented on every write/erase/discard/flush */
	uint64_t bounds_rejected;
	uint64_t ambiguous_rejected;
};

struct rmtfs_ufs5_ro {
	bool                          initialized;
	bool                          gpt_scanned;
	struct rmtfs_ufs5_ro_ops      ops;
	struct rmtfs_ufs5_part_extent parts[RMTFS_MAX_PARTITIONS]; /* modemst1, modemst2, fsg, fsc */
	struct rmtfs_ufs5_part_extent modem_a;                     /* strictly RO firmware partition */
	struct rmtfs_ufs5_ro_stats    stats;
	/* MUST be 4 KiB page-aligned so single-PRDT contiguous DMA never crosses a 4K page boundary! */
	uint8_t                       blk_buf[RMTFS_UFS5_BLOCK_SIZE_4K] __attribute__((aligned(4096)));
};

/* Compile-time structural invariant: only 4 EFS partitions exist in RMTFS table. */
_Static_assert(RMTFS_MAX_PARTITIONS == 4u, "EFS table must hold strictly modemst1/modemst2/fsg/fsc");
_Static_assert(RMTFS_UFS5_MAX_LUN_SCAN == 6u, "UFS5 RO scan strictly bounded to LUN 0..5");

/* IEEE 802.3 CRC32 (matches GPT header/array & ufs5_ab_crc32_ieee). */
uint32_t rmtfs_ufs5_crc32_ieee(const void *data, size_t len);

/* Read-only SCSI opcode check: CELL_OK only for safe RO opcodes, else CELL_EROFS. */
int rmtfs_ufs5_ro_check_opcode(uint8_t scsi_opcode);

/* Initialize strictly read-only UFS5 EFS + modem_a reader context. */
int rmtfs_ufs5_ro_init(struct rmtfs_ufs5_ro *u, const struct rmtfs_ufs5_ro_ops *ops);

/* Scan `luns[0..num_luns)` primary GPTs (strictly read-only, LUN <= 5) to locate
 * unique `modemst1`, `modemst2`, `fsg`, `fsc`, and `modem_a` partitions. */
int rmtfs_ufs5_ro_scan_gpt(struct rmtfs_ufs5_ro *u, const uint8_t *luns,
			   uint32_t num_luns, uint8_t *work_buf, uint32_t work_cap);

/* Build a `struct rmtfs_ro_backing` pointing strictly to `u`'s 4 EFS partitions. */
int rmtfs_ufs5_ro_to_backing(struct rmtfs_ufs5_ro *u, struct rmtfs_ro_backing *out);

/* Read 512-byte RMTFS sectors from a discovered read-only EFS partition. */
int rmtfs_ufs5_ro_read_sectors(void *ctx, enum rmtfs_part_id part,
			       uint32_t sector, uint32_t count,
			       uint8_t *dst, uint32_t dst_cap);

/* Strictly read-only byte-offset reader over any discovered extent (e.g. modem_a). */
int rmtfs_ufs5_ro_read_extent_bytes(struct rmtfs_ufs5_ro *u,
				    const struct rmtfs_ufs5_part_extent *ext,
				    uint64_t byte_off, uint32_t len,
				    uint8_t *dst, uint32_t dst_cap);

/* HARD -EROFS mutating-operation traps: ALWAYS fail closed, ZERO write ops! */
int rmtfs_ufs5_ro_write_blocks(struct rmtfs_ufs5_ro *u, enum rmtfs_part_id part,
			       uint32_t sector, uint32_t count, const uint8_t *src);
int rmtfs_ufs5_ro_erase_blocks(struct rmtfs_ufs5_ro *u, enum rmtfs_part_id part,
			       uint32_t sector, uint32_t count);
int rmtfs_ufs5_ro_discard_blocks(struct rmtfs_ufs5_ro *u, enum rmtfs_part_id part,
				 uint32_t sector, uint32_t count);
int rmtfs_ufs5_ro_flush(struct rmtfs_ufs5_ro *u);

/* Slot-serialized `storage/venice-data-live-v28+` hook descriptor (read-only contract).
 *
 * CRITICAL CONCURRENCY INVARIANT:
 *   Raw slot-0 `hc_read_blocks_contig` collides with live APFS QD=8 (`slots 0..7`)
 *   on LUN 0. External UFS5 hooks MUST supply `slot_acquire` + `slot_release`
 *   (acquiring a free tag `0..7` and calling `hc_read_blocks_slot`), and
 *   `rmtfs_ufs5_ro_bind_external_hooks` fails closed unless slot serialization is provided!
 *   (Built-in `storage/venice-data-live-v29` bindings in `p4_conn_glue.c` use
 *    `ufs5_xnu_ro_lun_read_{capacity,blocks}` directly, which serialize internally.) */
struct rmtfs_ufs5_external_hooks {
	void *hc_ctx;
	void *lock_ctx;
	bool (*xnu_is_ready)(void);
	int  (*slot_acquire)(void *lock_ctx, uint8_t *out_slot);
	void (*slot_release)(void *lock_ctx, uint8_t slot);
	int  (*hc_read_blocks_slot)(void *hc, uint8_t slot, uint8_t lun, uint64_t lba,
				    uint32_t block_count, void *buf_va,
				    uint64_t buf_pa, bool force_read16);
	int  (*hc_read_lun_capacity_slot)(void *hc, uint8_t slot, uint8_t lun,
					  uint64_t *out_blocks, uint32_t *out_bsz);
	uint64_t (*va_to_pa)(const void *va);
};

int rmtfs_ufs5_ro_bind_external_hooks(struct rmtfs_ufs5_external_hooks *out_hooks,
				      const struct rmtfs_ufs5_external_hooks *in_hooks);

/* Execute a strictly read-only, slot-serialized, 4K-page-checked multi-LUN read
 * through bound external hooks (safe concurrently with live APFS QD=8 on LUN 0). */
int rmtfs_ufs5_ext_read_blocks(const struct rmtfs_ufs5_external_hooks *hooks,
			       uint8_t lun, uint64_t lba, uint32_t block_count,
			       uint8_t *dst, uint32_t dst_cap);

int rmtfs_ufs5_ext_read_capacity(const struct rmtfs_ufs5_external_hooks *hooks,
				 uint8_t lun, uint64_t *out_blocks,
				 uint32_t *out_block_size);

#endif /* VENICE_RMTFS_UFS5_RO_H */
