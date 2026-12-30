/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * modem_fw_ro.h -- Strictly Read-Only `modem_a` firmware filesystem reader
 * (FAT16/FAT32, ext2/ext3/ext4, EROFS) and ELF32/ELF64 MDT header/carveout
 * validator for `modem.mdt`, `modem_dtb.mdt`, and `ipa_fws.mdt`.
 *
 * HARDWARE RED LINE:
 *   - ZERO write/erase/discard paths exist against `modem_a`.
 *   - All mutating traps unconditionally return CELL_EROFS (-30).
 *   - Validates every PT_LOAD segment against SM8950 stock /reserved-memory
 *     carveouts (`mpss_region@89e00000` 230 MiB, `q6_mpss_dtb_region@98400000`
 *     512 KiB, `ipa_gsi_region@99590000` 48 KiB).
 */
#ifndef VENICE_MODEM_FW_RO_H
#define VENICE_MODEM_FW_RO_H

#include <stdbool.h>
#include <stdint.h>

#ifndef VENICE_RMTFS_UFS5_RO_H
#include "rmtfs_ufs5_ro.h"
#endif

#define MODEM_FW_MAX_LOAD_SEGS          32u
#define MODEM_FW_NAME_MAX               64u
#define MODEM_FW_SCRATCH_MAX            4096u
#define MODEM_FW_MDT_BUF_DEFAULT        65536u

/* Target firmware carveouts (matches venice_cellular_dt.h & usable_banks_12g.json) */
#define MODEM_FW_REGION_MPSS_MAIN       0u
#define MODEM_FW_REGION_MPSS_DTB        1u
#define MODEM_FW_REGION_IPA_GSI         2u

enum modem_fw_fs_type {
	MODEM_FW_FS_UNKNOWN = 0,
	MODEM_FW_FS_FAT16,
	MODEM_FW_FS_FAT32,
	MODEM_FW_FS_EXT,
	MODEM_FW_FS_EROFS
};

struct modem_fw_file_handle {
	bool                  found;
	enum modem_fw_fs_type fs_type;
	uint64_t              file_size;
	uint32_t              first_cluster_or_ino; /* cluster (FAT), inode (ext), nid (EROFS) */
	uint32_t              extra_meta;           /* EROFS datalayout/raw_blkaddr helper */
	char                  path[MODEM_FW_NAME_MAX];
};

struct modem_fw_seg_desc {
	uint64_t offset;
	uint64_t paddr;
	uint64_t filesz;
	uint64_t memsz;
	uint32_t flags;
};

struct modem_fw_mdt_info {
	bool                     valid;
	bool                     is_elf64;
	bool                     hash_seg_present;
	uint32_t                 region;
	uint32_t                 phnum;
	uint32_t                 load_seg_count;
	uint64_t                 total_memsz;
	struct modem_fw_seg_desc segs[MODEM_FW_MAX_LOAD_SEGS];
};

struct modem_fw_ro_stats {
	uint64_t fs_probes;
	uint64_t file_lookups;
	uint64_t file_reads;
	uint64_t bytes_read;
	uint64_t mdt_validated;
	uint64_t mdt_rejected;
	uint64_t write_ops;            /* HARD INVARIANT: ALWAYS 0 */
	uint64_t erase_ops;            /* HARD INVARIANT: ALWAYS 0 */
	uint64_t discard_ops;          /* HARD INVARIANT: ALWAYS 0 */
	uint64_t refused_mutating_ops;
};

struct modem_fw_probe_summary {
	enum modem_fw_fs_type    fs_type;
	bool                     modem_a_found;
	bool                     modem_mdt_ok;
	bool                     modem_dtb_mdt_ok;
	bool                     ipa_fws_mdt_ok;
	struct modem_fw_mdt_info modem_mdt;
	struct modem_fw_mdt_info modem_dtb_mdt;
	struct modem_fw_mdt_info ipa_fws_mdt;
	char                     modem_mdt_path[MODEM_FW_NAME_MAX];
	char                     modem_dtb_mdt_path[MODEM_FW_NAME_MAX];
	char                     ipa_fws_mdt_path[MODEM_FW_NAME_MAX];
};

struct modem_fw_ro {
	bool                                 initialized;
	enum modem_fw_fs_type                fs_type;
	struct rmtfs_ufs5_ro                *ufs5;
	const struct rmtfs_ufs5_part_extent *ext;
	/* FAT geometry */
	uint32_t fat_bps;
	uint32_t fat_spc;
	uint32_t fat_rsvd;
	uint32_t fat_nfats;
	uint32_t fat_fatsz;
	uint32_t fat_root_ent;
	uint64_t fat_root_dir_sec;
	uint64_t fat_data_sec;
	uint32_t fat_cluster_count;
	uint32_t fat_root_clus;
	/* ext2/3/4 geometry */
	uint32_t ext_bsize;
	uint32_t ext_inodes_per_group;
	uint32_t ext_inode_size;
	uint32_t ext_desc_size;
	uint64_t ext_gdt_block;
	/* EROFS geometry */
	uint32_t erofs_bsize;
	uint32_t erofs_meta_blkaddr;
	uint32_t erofs_root_nid;
	/* Shared scratch buffers (zero large stack frames -> zero ___chkstk_darwin) */
	uint8_t  blk_buf[MODEM_FW_SCRATCH_MAX];
	uint8_t  meta_buf[MODEM_FW_SCRATCH_MAX];
	uint8_t  dir_buf[MODEM_FW_SCRATCH_MAX];
	struct modem_fw_ro_stats stats;
};

/* Mount modem_a strictly read-only and auto-detect FAT16/FAT32/ext/EROFS. */
int modem_fw_ro_init(struct modem_fw_ro *fw, struct rmtfs_ufs5_ro *ufs5,
		     const struct rmtfs_ufs5_part_extent *modem_a_ext);

/* Lookup file by name (checks `image/<name>` then `<name>` case-insensitively on FAT). */
int modem_fw_ro_find_file(struct modem_fw_ro *fw, const char *filename,
			  struct modem_fw_file_handle *out);

/* Read up to `len` bytes from `fh` starting at `offset` (strictly read-only). */
int modem_fw_ro_read_file(struct modem_fw_ro *fw, const struct modem_fw_file_handle *fh,
			  uint64_t offset, uint32_t len, uint8_t *dst, uint32_t dst_cap,
			  uint32_t *out_read);

/* Parse ELF32/ELF64 MDT header & validate all PT_LOAD segments against carveout. */
int modem_fw_parse_mdt_and_validate(const uint8_t *buf, uint32_t len,
				    uint32_t region, struct modem_fw_mdt_info *out);

/* Probe all 3 SM8950 firmware MDTs (`modem.mdt`, `modem_dtb.mdt`, `ipa_fws.mdt`
 * plus split/unified SM8950 fallback names/subdirs, strictly read-only). */
int modem_fw_ro_probe_all(struct modem_fw_ro *fw, uint8_t *mdt_buf, uint32_t mdt_cap,
			  struct modem_fw_probe_summary *out);

/* Strictly read-only diagnostic listing of FAT16/FAT32 root ("") or subdir (e.g. "image").
 * Emits sanitized printable ASCII comma-separated names (<= 16 entries, bounded by out_cap). */
int modem_fw_ro_list_dir(struct modem_fw_ro *fw, const char *subdir,
			 char *out_buf, uint32_t out_cap, uint32_t *out_count);

/* HARD -EROFS traps against modem_a: ALWAYS fail closed, ZERO write/erase/discard ops! */
int modem_fw_ro_write_refused(struct modem_fw_ro *fw);
int modem_fw_ro_erase_refused(struct modem_fw_ro *fw);
int modem_fw_ro_discard_refused(struct modem_fw_ro *fw);

#endif /* VENICE_MODEM_FW_RO_H */
