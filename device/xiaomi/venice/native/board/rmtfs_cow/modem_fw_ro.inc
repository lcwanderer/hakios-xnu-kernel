/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * modem_fw_ro.inc -- Pure-integer freestanding strictly Read-Only `modem_a`
 * FAT16/FAT32, ext2/3/4, and EROFS firmware reader + ELF32/64 MDT parser.
 * Included by rmtfs_cow.c so rmtfs_cow.o remains a single drop-in object.
 */
#include "modem_fw_ro.h"

#define MODEM_FW_ELF_PT_NULL      0u
#define MODEM_FW_ELF_PT_LOAD      1u
#define MODEM_FW_QCOM_HASH_TYPE   2u /* (p_flags >> 24) == 0x02 */
#define MODEM_FW_EXT4_EXTENTS_FL  0x00080000u
#define MODEM_FW_EXT4_EXT_MAGIC   0xf30au
#define MODEM_FW_EROFS_MAGIC      0xe0f5e1e2u
#define MODEM_FW_EXT_MAGIC        0xef53u

static char fw_ascii_lower(char c)
{
	return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool fw_streq_ci(const char *a, const char *b)
{
	for (uint32_t i = 0u; i < MODEM_FW_NAME_MAX; i++) {
		char ca = fw_ascii_lower(a[i]);
		char cb = fw_ascii_lower(b[i]);
		if (ca != cb) {
			return false;
		}
		if (ca == '\0') {
			return true;
		}
	}
	return false;
}

static bool fw_is_pow2(uint32_t v)
{
	return v != 0u && (v & (v - 1u)) == 0u;
}

static int fw_read_bytes(struct modem_fw_ro *fw, uint64_t off, uint32_t len, uint8_t *dst)
{
	return rmtfs_ufs5_ro_read_extent_bytes(fw->ufs5, fw->ext, off, len, dst, len);
}

/* ---- FAT16 / FAT32 ---- */

static int fw_probe_fat(struct modem_fw_ro *fw)
{
	uint8_t *bs = fw->blk_buf;
	uint32_t bps, spc, rsvd, nfats, root_ent, tot16, tot32, tot_sec;
	uint32_t fatsz16, fatsz32, fatsz;
	uint64_t root_dir_secs, data_sec, data_secs, clusters;

	if (fw_read_bytes(fw, 0ULL, 512u, bs) != CELL_OK) {
		return CELL_ENOENT;
	}
	if (bs[510] != 0x55u || bs[511] != 0xaau) {
		return CELL_ENOENT;
	}
	bps = cell_rd_le16(bs + 11);
	spc = bs[13];
	rsvd = cell_rd_le16(bs + 14);
	nfats = bs[16];
	root_ent = cell_rd_le16(bs + 17);
	tot16 = cell_rd_le16(bs + 19);
	fatsz16 = cell_rd_le16(bs + 22);
	tot32 = cell_rd_le32(bs + 32);
	fatsz32 = cell_rd_le32(bs + 36);

	if ((bps != 512u && bps != 1024u && bps != 2048u && bps != 4096u) ||
	    !fw_is_pow2(spc) || spc > 128u || rsvd == 0u ||
	    nfats == 0u || nfats > 4u) {
		return CELL_ENOENT;
	}
	tot_sec = (tot16 != 0u) ? tot16 : tot32;
	fatsz = (fatsz16 != 0u) ? fatsz16 : fatsz32;
	if (tot_sec <= rsvd || fatsz == 0u) {
		return CELL_ENOENT;
	}
	root_dir_secs = ((uint64_t)root_ent * 32ULL + (uint64_t)bps - 1ULL) / (uint64_t)bps;
	data_sec = (uint64_t)rsvd + (uint64_t)nfats * (uint64_t)fatsz + root_dir_secs;
	if ((uint64_t)tot_sec <= data_sec) {
		return CELL_ENOENT;
	}
	data_secs = (uint64_t)tot_sec - data_sec;
	clusters = data_secs / (uint64_t)spc;

	fw->fat_bps = bps;
	fw->fat_spc = spc;
	fw->fat_rsvd = rsvd;
	fw->fat_nfats = nfats;
	fw->fat_fatsz = fatsz;
	fw->fat_root_ent = root_ent;
	fw->fat_root_dir_sec = (uint64_t)rsvd + (uint64_t)nfats * (uint64_t)fatsz;
	fw->fat_data_sec = data_sec;
	if (clusters > 0xffffffffULL) {
		return CELL_ENOSPC;
	}
	fw->fat_cluster_count = (uint32_t)clusters;

	if (fatsz16 == 0u && root_ent == 0u && clusters >= 65525ULL) {
		uint32_t rclus = cell_rd_le32(bs + 44);
		if (rclus < 2u || rclus >= fw->fat_cluster_count + 2u) {
			return CELL_EBADMSG;
		}
		fw->fat_root_clus = rclus;
		fw->fs_type = MODEM_FW_FS_FAT32;
		return CELL_OK;
	}
	if (clusters >= 4085ULL && clusters < 65525ULL && root_ent != 0u) {
		fw->fat_root_clus = 0u;
		fw->fs_type = MODEM_FW_FS_FAT16;
		return CELL_OK;
	}
	return CELL_ENOENT;
}

static uint64_t fw_fat_clus_off(const struct modem_fw_ro *fw, uint32_t clus)
{
	uint64_t sec = fw->fat_data_sec + (uint64_t)(clus - 2u) * (uint64_t)fw->fat_spc;
	return sec * (uint64_t)fw->fat_bps;
}

static int fw_fat_next_clus(struct modem_fw_ro *fw, uint32_t clus, uint32_t *next_out, bool *eof_out)
{
	uint64_t fat_base = (uint64_t)fw->fat_rsvd * (uint64_t)fw->fat_bps;
	uint8_t entry[4];
	uint32_t val;

	if (clus < 2u || clus >= fw->fat_cluster_count + 2u) {
		return CELL_EBADMSG;
	}
	if (fw->fs_type == MODEM_FW_FS_FAT16) {
		if (fw_read_bytes(fw, fat_base + (uint64_t)clus * 2ULL, 2u, entry) != CELL_OK) {
			return CELL_EBADMSG;
		}
		val = cell_rd_le16(entry);
		if (val >= 0xfff8u) {
			*eof_out = true;
			*next_out = 0u;
			return CELL_OK;
		}
	} else {
		if (fw_read_bytes(fw, fat_base + (uint64_t)clus * 4ULL, 4u, entry) != CELL_OK) {
			return CELL_EBADMSG;
		}
		val = cell_rd_le32(entry) & 0x0fffffffu;
		if (val >= 0x0ffffff8u) {
			*eof_out = true;
			*next_out = 0u;
			return CELL_OK;
		}
	}
	if (val < 2u || val >= fw->fat_cluster_count + 2u) {
		return CELL_EBADMSG;
	}
	*eof_out = false;
	*next_out = val;
	return CELL_OK;
}

static void fw_fat_format_83(const uint8_t raw[11], char out[16])
{
	uint32_t p = 0u;
	int base_end = 7;
	int ext_end = 10;

	while (base_end >= 0 && raw[base_end] == ' ') {
		base_end--;
	}
	for (int i = 0; i <= base_end && p < 14u; i++) {
		out[p++] = fw_ascii_lower((char)raw[i]);
	}
	while (ext_end >= 8 && raw[ext_end] == ' ') {
		ext_end--;
	}
	if (ext_end >= 8 && p < 14u) {
		out[p++] = '.';
		for (int i = 8; i <= ext_end && p < 15u; i++) {
			out[p++] = fw_ascii_lower((char)raw[i]);
		}
	}
	out[p] = '\0';
}

static void fw_fat_lfn_put(char lfn[MODEM_FW_NAME_MAX], const uint8_t *ent)
{
	static const uint8_t k_offs[13] = {
		1u, 3u, 5u, 7u, 9u, 14u, 16u, 18u, 20u, 22u, 24u, 28u, 30u
	};
	uint32_t seq = (uint32_t)(ent[0] & 0x1fu);
	if (seq == 0u || seq > 4u) {
		return;
	}
	uint32_t base = (seq - 1u) * 13u;
	for (uint32_t i = 0u; i < 13u; i++) {
		uint32_t idx = base + i;
		uint16_t ch = cell_rd_le16(ent + k_offs[i]);
		if (idx + 1u >= MODEM_FW_NAME_MAX) {
			break;
		}
		if (ch == 0u || ch == 0xffffu) {
			lfn[idx] = '\0';
			break;
		}
		lfn[idx] = (ch < 0x80u) ? fw_ascii_lower((char)ch) : '?';
	}
}

static int fw_fat_scan_dir(struct modem_fw_ro *fw, uint32_t dir_clus, bool is_root_fat16,
			   const char *target, bool want_dir,
			   uint32_t *out_clus, uint32_t *out_size)
{
	char lfn[MODEM_FW_NAME_MAX];
	bool has_lfn = false;
	uint32_t cur_clus = dir_clus;
	uint32_t clus_bytes = fw->fat_spc * fw->fat_bps;
	uint32_t max_steps = is_root_fat16
			     ? (((fw->fat_root_ent * 32u) + 511u) / 512u)
			     : 1024u;
	uint64_t root_off = fw->fat_root_dir_sec * (uint64_t)fw->fat_bps;
	uint32_t root_bytes = fw->fat_root_ent * 32u;

	cell_memset(lfn, 0, sizeof(lfn));
	if (is_root_fat16) {
		for (uint32_t off = 0u; off < root_bytes; ) {
			uint32_t take = (root_bytes - off < 512u) ? (root_bytes - off) : 512u;
			if (fw_read_bytes(fw, root_off + (uint64_t)off, take, fw->dir_buf) != CELL_OK) {
				return CELL_ENOENT;
			}
			for (uint32_t e = 0u; e + 32u <= take; e += 32u) {
				const uint8_t *ent = fw->dir_buf + e;
				if (ent[0] == 0x00u) {
					return CELL_ENOENT;
				}
				if (ent[0] == 0xe5u) {
					has_lfn = false;
					continue;
				}
				if (ent[11] == 0x0fu) {
					if ((ent[0] & 0x40u) != 0u) {
						cell_memset(lfn, 0, sizeof(lfn));
					}
					fw_fat_lfn_put(lfn, ent);
					has_lfn = true;
					continue;
				}
				if ((ent[11] & 0x08u) == 0u) {
					bool is_dir = (ent[11] & 0x10u) != 0u;
					char sname[16];
					fw_fat_format_83(ent, sname);
					if (is_dir == want_dir &&
					    (fw_streq_ci(sname, target) || (has_lfn && fw_streq_ci(lfn, target)))) {
						*out_clus = (uint32_t)cell_rd_le16(ent + 26);
						*out_size = cell_rd_le32(ent + 28);
						return CELL_OK;
					}
				}
				has_lfn = false;
			}
			off += take;
			if (--max_steps == 0u) {
				break;
			}
		}
		return CELL_ENOENT;
	}

	for (uint32_t step = 0u; step < max_steps; step++) {
		uint64_t c_off = fw_fat_clus_off(fw, cur_clus);
		uint32_t next_c = 0u;
		bool eof = false;
		for (uint32_t off = 0u; off < clus_bytes; ) {
			uint32_t take = (clus_bytes - off < 512u) ? (clus_bytes - off) : 512u;
			if (fw_read_bytes(fw, c_off + (uint64_t)off, take, fw->dir_buf) != CELL_OK) {
				return CELL_ENOENT;
			}
			for (uint32_t e = 0u; e + 32u <= take; e += 32u) {
				const uint8_t *ent = fw->dir_buf + e;
				if (ent[0] == 0x00u) {
					return CELL_ENOENT;
				}
				if (ent[0] == 0xe5u) {
					has_lfn = false;
					continue;
				}
				if (ent[11] == 0x0fu) {
					if ((ent[0] & 0x40u) != 0u) {
						cell_memset(lfn, 0, sizeof(lfn));
					}
					fw_fat_lfn_put(lfn, ent);
					has_lfn = true;
					continue;
				}
				if ((ent[11] & 0x08u) == 0u) {
					bool is_dir = (ent[11] & 0x10u) != 0u;
					char sname[16];
					fw_fat_format_83(ent, sname);
					if (is_dir == want_dir &&
					    (fw_streq_ci(sname, target) || (has_lfn && fw_streq_ci(lfn, target)))) {
						uint32_t hi = (fw->fs_type == MODEM_FW_FS_FAT32)
							      ? (uint32_t)cell_rd_le16(ent + 20) : 0u;
						*out_clus = (hi << 16) | (uint32_t)cell_rd_le16(ent + 26);
						*out_size = cell_rd_le32(ent + 28);
						return CELL_OK;
					}
				}
				has_lfn = false;
			}
			off += take;
		}
		if (fw_fat_next_clus(fw, cur_clus, &next_c, &eof) != CELL_OK || eof) {
			break;
		}
		cur_clus = next_c;
	}
	return CELL_ENOENT;
}

static int fw_fat_read(struct modem_fw_ro *fw, const struct modem_fw_file_handle *fh,
		       uint64_t offset, uint32_t len, uint8_t *dst, uint32_t *out_read)
{
	uint32_t clus_bytes = fw->fat_spc * fw->fat_bps;
	uint32_t cur = fh->first_cluster_or_ino;
	uint32_t skip_clus, done = 0u;
	uint32_t in_off;

	if (cur < 2u || clus_bytes == 0u) {
		return CELL_EBADMSG;
	}
	skip_clus = (uint32_t)(offset / (uint64_t)clus_bytes);
	in_off = (uint32_t)(offset % (uint64_t)clus_bytes);
	for (uint32_t i = 0u; i < skip_clus && i < 8192u; i++) {
		uint32_t next_c = 0u;
		bool eof = false;
		if (fw_fat_next_clus(fw, cur, &next_c, &eof) != CELL_OK || eof) {
			return CELL_EBADMSG;
		}
		cur = next_c;
	}
	for (uint32_t step = 0u; done < len && step < 4096u; step++) {
		uint32_t avail = clus_bytes - in_off;
		uint32_t take = (len - done < avail) ? (len - done) : avail;
		uint32_t next_c = 0u;
		bool eof = false;
		if (fw_read_bytes(fw, fw_fat_clus_off(fw, cur) + (uint64_t)in_off,
				  take, dst + done) != CELL_OK) {
			return CELL_EBADMSG;
		}
		done += take;
		in_off = 0u;
		if (done >= len) {
			break;
		}
		if (fw_fat_next_clus(fw, cur, &next_c, &eof) != CELL_OK || eof) {
			break;
		}
		cur = next_c;
	}
	*out_read = done;
	return CELL_OK;
}

/* ---- ext2 / ext3 / ext4 ---- */

static int fw_probe_ext(struct modem_fw_ro *fw)
{
	uint8_t *sb = fw->blk_buf;
	uint32_t log_bsz, bsize, ipg, rev, isz, incompat, dsz;

	if (fw_read_bytes(fw, 1024ULL, 264u, sb) != CELL_OK) {
		return CELL_ENOENT;
	}
	if (cell_rd_le16(sb + 56) != MODEM_FW_EXT_MAGIC) {
		return CELL_ENOENT;
	}
	log_bsz = cell_rd_le32(sb + 24);
	if (log_bsz > 2u) { /* support 1024, 2048, 4096 */
		return CELL_ENOSPC;
	}
	bsize = 1024u << log_bsz;
	ipg = cell_rd_le32(sb + 40);
	rev = cell_rd_le32(sb + 76);
	isz = (rev >= 1u) ? cell_rd_le16(sb + 88) : 128u;
	incompat = cell_rd_le32(sb + 96);
	dsz = ((incompat & 0x80u) != 0u && cell_rd_le16(sb + 254) >= 64u)
	      ? cell_rd_le16(sb + 254) : 32u;
	if (ipg == 0u || isz < 128u || isz > 1024u) {
		return CELL_EBADMSG;
	}
	fw->ext_bsize = bsize;
	fw->ext_inodes_per_group = ipg;
	fw->ext_inode_size = isz;
	fw->ext_desc_size = dsz;
	fw->ext_gdt_block = (bsize == 1024u) ? 2ULL : 1ULL;
	fw->fs_type = MODEM_FW_FS_EXT;
	return CELL_OK;
}

static int fw_ext_read_inode(struct modem_fw_ro *fw, uint32_t ino, uint8_t out_ino[128])
{
	uint32_t group, idx;
	uint64_t gd_off, tbl_blk, ino_off;
	uint8_t gd[64];

	if (ino == 0u) {
		return CELL_EINVAL;
	}
	group = (ino - 1u) / fw->ext_inodes_per_group;
	idx = (ino - 1u) % fw->ext_inodes_per_group;
	gd_off = fw->ext_gdt_block * (uint64_t)fw->ext_bsize + (uint64_t)group * (uint64_t)fw->ext_desc_size;
	if (fw_read_bytes(fw, gd_off, fw->ext_desc_size, gd) != CELL_OK) {
		return CELL_EBADMSG;
	}
	tbl_blk = (uint64_t)cell_rd_le32(gd + 8);
	if (fw->ext_desc_size >= 64u) {
		tbl_blk |= (uint64_t)cell_rd_le32(gd + 40) << 32;
	}
	ino_off = tbl_blk * (uint64_t)fw->ext_bsize + (uint64_t)idx * (uint64_t)fw->ext_inode_size;
	return fw_read_bytes(fw, ino_off, 128u, out_ino);
}

static int fw_ext_map_block(struct modem_fw_ro *fw, const uint8_t ino[128],
			    uint32_t lblock, uint64_t *phys_blk_out)
{
	uint32_t flags = cell_rd_le32(ino + 32);
	const uint8_t *iblk = ino + 40;

	if ((flags & MODEM_FW_EXT4_EXTENTS_FL) != 0u) {
		uint8_t node[12];
		uint32_t depth;
		uint16_t entries;
		const uint8_t *hdr = iblk;
		bool using_buf = false;

		cell_memcpy(node, iblk, 12u);
		for (uint32_t level = 0u; level < 4u; level++) {
			uint16_t magic = cell_rd_le16(hdr + 0);
			entries = cell_rd_le16(hdr + 2);
			depth = cell_rd_le16(hdr + 6);
			if (magic != MODEM_FW_EXT4_EXT_MAGIC || entries == 0u) {
				*phys_blk_out = 0ULL;
				return CELL_OK;
			}
			uint32_t max_e = using_buf ? ((fw->ext_bsize - 12u) / 12u) : 4u;
			if (entries > max_e) {
				return CELL_EBADMSG;
			}
			if (depth == 0u) {
				for (uint32_t i = 0u; i < entries; i++) {
					const uint8_t *ex = hdr + 12u + i * 12u;
					uint32_t ee_blk = cell_rd_le32(ex + 0);
					uint16_t ee_len = cell_rd_le16(ex + 4);
					uint16_t ee_hi = cell_rd_le16(ex + 6);
					uint32_t ee_lo = cell_rd_le32(ex + 8);
					uint64_t start = ((uint64_t)ee_hi << 32) | (uint64_t)ee_lo;
					if (ee_len > 32768u) {
						ee_len = (uint16_t)(ee_len - 32768u); /* uninit extent */
						if (lblock >= ee_blk && lblock < ee_blk + ee_len) {
							*phys_blk_out = 0ULL;
							return CELL_OK;
						}
						continue;
					}
					if (lblock >= ee_blk && lblock < ee_blk + ee_len) {
						*phys_blk_out = start + (uint64_t)(lblock - ee_blk);
						return CELL_OK;
					}
				}
				*phys_blk_out = 0ULL;
				return CELL_OK;
			}
			uint64_t next_blk = 0ULL;
			for (uint32_t i = 0u; i < entries; i++) {
				const uint8_t *ix = hdr + 12u + i * 12u;
				uint32_t ei_blk = cell_rd_le32(ix + 0);
				if (ei_blk <= lblock) {
					next_blk = ((uint64_t)cell_rd_le16(ix + 8) << 32) |
						   (uint64_t)cell_rd_le32(ix + 4);
				} else {
					break;
				}
			}
			if (next_blk == 0ULL) {
				*phys_blk_out = 0ULL;
				return CELL_OK;
			}
			if (fw_read_bytes(fw, next_blk * (uint64_t)fw->ext_bsize,
					  fw->ext_bsize, fw->meta_buf) != CELL_OK) {
				return CELL_EBADMSG;
			}
			hdr = fw->meta_buf;
			using_buf = true;
		}
		return CELL_EBADMSG;
	}

	/* Classic direct + single-indirect */
	if (lblock < 12u) {
		*phys_blk_out = (uint64_t)cell_rd_le32(iblk + lblock * 4u);
		return CELL_OK;
	}
	uint32_t ind_per_blk = fw->ext_bsize / 4u;
	if (lblock < 12u + ind_per_blk) {
		uint32_t ind_blk = cell_rd_le32(iblk + 12u * 4u);
		uint8_t ptr[4];
		if (ind_blk == 0u) {
			*phys_blk_out = 0ULL;
			return CELL_OK;
		}
		if (fw_read_bytes(fw, (uint64_t)ind_blk * (uint64_t)fw->ext_bsize +
				  (uint64_t)(lblock - 12u) * 4ULL, 4u, ptr) != CELL_OK) {
			return CELL_EBADMSG;
		}
		*phys_blk_out = (uint64_t)cell_rd_le32(ptr);
		return CELL_OK;
	}
	return CELL_ENOSPC;
}

static int fw_ext_scan_dir(struct modem_fw_ro *fw, uint32_t dir_ino,
			   const char *target, uint32_t *out_ino, uint64_t *out_size,
			   bool *out_is_dir)
{
	uint8_t ino_buf[128];
	uint64_t dir_size;
	uint32_t nblks;

	if (fw_ext_read_inode(fw, dir_ino, ino_buf) != CELL_OK) {
		return CELL_ENOENT;
	}
	if ((cell_rd_le16(ino_buf + 0) & 0xf000u) != 0x4000u) {
		return CELL_ENOENT;
	}
	dir_size = (uint64_t)cell_rd_le32(ino_buf + 4);
	nblks = (uint32_t)((dir_size + fw->ext_bsize - 1ULL) / fw->ext_bsize);
	if (nblks > 64u) {
		nblks = 64u;
	}
	for (uint32_t b = 0u; b < nblks; b++) {
		uint64_t pblk = 0ULL;
		if (fw_ext_map_block(fw, ino_buf, b, &pblk) != CELL_OK || pblk == 0ULL) {
			continue;
		}
		if (fw_read_bytes(fw, pblk * (uint64_t)fw->ext_bsize, fw->ext_bsize, fw->dir_buf) != CELL_OK) {
			return CELL_ENOENT;
		}
		for (uint32_t off = 0u; off + 8u <= fw->ext_bsize; ) {
			uint32_t child = cell_rd_le32(fw->dir_buf + off);
			uint16_t reclen = cell_rd_le16(fw->dir_buf + off + 4);
			uint8_t nlen = fw->dir_buf[off + 6];
			char name[MODEM_FW_NAME_MAX];
			if (reclen < 8u || off + reclen > fw->ext_bsize) {
				break;
			}
			if (child != 0u && nlen > 0u && nlen < MODEM_FW_NAME_MAX && 8u + nlen <= reclen) {
				cell_memcpy(name, fw->dir_buf + off + 8u, nlen);
				name[nlen] = '\0';
				if (fw_streq_ci(name, target)) {
					uint8_t ci[128];
					if (fw_ext_read_inode(fw, child, ci) != CELL_OK) {
						return CELL_ENOENT;
					}
					uint16_t mode = cell_rd_le16(ci + 0);
					*out_ino = child;
					*out_is_dir = ((mode & 0xf000u) == 0x4000u);
					*out_size = (uint64_t)cell_rd_le32(ci + 4);
					if (!(*out_is_dir)) {
						*out_size |= (uint64_t)cell_rd_le32(ci + 108) << 32;
					}
					return CELL_OK;
				}
			}
			off += reclen;
		}
	}
	return CELL_ENOENT;
}

static int fw_ext_read(struct modem_fw_ro *fw, const struct modem_fw_file_handle *fh,
		       uint64_t offset, uint32_t len, uint8_t *dst, uint32_t *out_read)
{
	uint8_t ino_buf[128];
	uint32_t done = 0u;

	if (fw_ext_read_inode(fw, fh->first_cluster_or_ino, ino_buf) != CELL_OK) {
		return CELL_EBADMSG;
	}
	while (done < len) {
		uint64_t pos = offset + (uint64_t)done;
		uint32_t lblock = (uint32_t)(pos / (uint64_t)fw->ext_bsize);
		uint32_t boff = (uint32_t)(pos % (uint64_t)fw->ext_bsize);
		uint32_t take = fw->ext_bsize - boff;
		uint64_t pblk = 0ULL;
		if (take > len - done) {
			take = len - done;
		}
		if (fw_ext_map_block(fw, ino_buf, lblock, &pblk) != CELL_OK) {
			return CELL_EBADMSG;
		}
		if (pblk == 0ULL) {
			cell_memset(dst + done, 0u, take);
		} else if (fw_read_bytes(fw, pblk * (uint64_t)fw->ext_bsize + (uint64_t)boff,
					 take, dst + done) != CELL_OK) {
			return CELL_EBADMSG;
		}
		done += take;
	}
	*out_read = done;
	return CELL_OK;
}

/* ---- EROFS ---- */

static int fw_probe_erofs(struct modem_fw_ro *fw)
{
	uint8_t *sb = fw->blk_buf;
	uint8_t bits;
	uint32_t bsize;

	if (fw_read_bytes(fw, 1024ULL, 128u, sb) != CELL_OK) {
		return CELL_ENOENT;
	}
	if (cell_rd_le32(sb + 0) != MODEM_FW_EROFS_MAGIC) {
		return CELL_ENOENT;
	}
	bits = sb[12];
	if (bits < 9u || bits > 12u) { /* 512..4096 B */
		return CELL_ENOSPC;
	}
	bsize = 1u << bits;
	fw->erofs_bsize = bsize;
	fw->erofs_root_nid = cell_rd_le16(sb + 14);
	fw->erofs_meta_blkaddr = cell_rd_le32(sb + 40);
	fw->fs_type = MODEM_FW_FS_EROFS;
	return CELL_OK;
}

static int fw_erofs_read_inode(struct modem_fw_ro *fw, uint32_t nid,
			       uint16_t *mode_out, uint64_t *size_out,
			       uint32_t *raw_blk_out, uint32_t *layout_out,
			       uint64_t *inline_off_out)
{
	uint64_t ino_off = (uint64_t)fw->erofs_meta_blkaddr * (uint64_t)fw->erofs_bsize +
			   (uint64_t)nid * 32ULL;
	uint8_t buf[64];
	uint16_t fmt, icount;
	uint32_t layout, isz_hdr, xattr_sz;

	if (fw_read_bytes(fw, ino_off, 64u, buf) != CELL_OK) {
		return CELL_EBADMSG;
	}
	fmt = cell_rd_le16(buf + 0);
	layout = (uint32_t)((fmt >> 1) & 0x7u);
	if (layout != 0u && layout != 2u) { /* flat_plain or flat_inline */
		return CELL_EOPNOTSUPP;
	}
	if ((fmt & 1u) != 0u) { /* extended 64-byte inode */
		isz_hdr = 64u;
		icount = cell_rd_le16(buf + 2);
		*mode_out = cell_rd_le16(buf + 4);
		*size_out = cell_rd_le64(buf + 8);
		*raw_blk_out = cell_rd_le32(buf + 24);
	} else { /* compact 32-byte inode */
		isz_hdr = 32u;
		icount = cell_rd_le16(buf + 2);
		*mode_out = cell_rd_le16(buf + 4);
		*size_out = (uint64_t)cell_rd_le32(buf + 8);
		*raw_blk_out = cell_rd_le32(buf + 16);
	}
	xattr_sz = (icount != 0u) ? (12u + (uint32_t)(icount - 1u) * 4u) : 0u;
	*layout_out = layout;
	*inline_off_out = ino_off + (uint64_t)isz_hdr + (uint64_t)xattr_sz;
	return CELL_OK;
}

static int fw_erofs_read_nid(struct modem_fw_ro *fw, uint32_t nid, uint64_t offset,
			     uint32_t len, uint8_t *dst, uint32_t *out_read)
{
	uint16_t mode = 0u;
	uint64_t fsize = 0ULL, inl_off = 0ULL, tail_start;
	uint32_t raw_blk = 0u, layout = 0u, done = 0u;

	if (fw_erofs_read_inode(fw, nid, &mode, &fsize, &raw_blk, &layout, &inl_off) != CELL_OK) {
		return CELL_EBADMSG;
	}
	tail_start = (layout == 2u) ? ((fsize / fw->erofs_bsize) * fw->erofs_bsize) : fsize;
	while (done < len) {
		uint64_t pos = offset + (uint64_t)done;
		if (pos >= fsize) {
			break;
		}
		uint64_t blk = pos / (uint64_t)fw->erofs_bsize;
		uint32_t boff = (uint32_t)(pos % (uint64_t)fw->erofs_bsize);
		uint32_t take = fw->erofs_bsize - boff;
		if (take > len - done) {
			take = len - done;
		}
		if ((uint64_t)take > fsize - pos) {
			take = (uint32_t)(fsize - pos);
		}
		uint64_t src_off = (layout == 2u && pos >= tail_start)
				   ? (inl_off + (pos - tail_start))
				   : (((uint64_t)raw_blk + blk) * (uint64_t)fw->erofs_bsize + (uint64_t)boff);
		if (fw_read_bytes(fw, src_off, take, dst + done) != CELL_OK) {
			return CELL_EBADMSG;
		}
		done += take;
	}
	*out_read = done;
	return CELL_OK;
}

static int fw_erofs_scan_dir(struct modem_fw_ro *fw, uint32_t dir_nid,
			     const char *target, uint32_t *out_nid,
			     uint64_t *out_size, bool *out_is_dir)
{
	uint16_t mode = 0u;
	uint64_t dsize = 0ULL, inl_off = 0ULL;
	uint32_t raw_blk = 0u, layout = 0u, nblks;

	if (fw_erofs_read_inode(fw, dir_nid, &mode, &dsize, &raw_blk, &layout, &inl_off) != CELL_OK) {
		return CELL_ENOENT;
	}
	if ((mode & 0xf000u) != 0x4000u) {
		return CELL_ENOENT;
	}
	nblks = (uint32_t)((dsize + fw->erofs_bsize - 1ULL) / fw->erofs_bsize);
	if (nblks > 64u) {
		nblks = 64u;
	}
	for (uint32_t b = 0u; b < nblks; b++) {
		uint32_t got = 0u;
		uint32_t want = (uint32_t)((dsize - (uint64_t)b * fw->erofs_bsize < fw->erofs_bsize)
					   ? (dsize - (uint64_t)b * fw->erofs_bsize) : fw->erofs_bsize);
		if (fw_erofs_read_nid(fw, dir_nid, (uint64_t)b * fw->erofs_bsize,
				      want, fw->dir_buf, &got) != CELL_OK || got < 12u) {
			continue;
		}
		uint16_t first_off = cell_rd_le16(fw->dir_buf + 8);
		uint32_t ndir = (uint32_t)(first_off / 12u);
		if (first_off < 12u || first_off > got) {
			continue;
		}
		for (uint32_t i = 0u; i < ndir; i++) {
			const uint8_t *de = fw->dir_buf + i * 12u;
			uint32_t child_nid = (uint32_t)cell_rd_le64(de + 0);
			uint16_t noff = cell_rd_le16(de + 8);
			uint16_t nend = (i + 1u < ndir) ? cell_rd_le16(de + 12u + 8u) : (uint16_t)got;
			char name[MODEM_FW_NAME_MAX];
			if (noff < first_off || nend < noff || nend > got) {
				break;
			}
			uint32_t nlen = (uint32_t)(nend - noff);
			while (nlen > 0u && fw->dir_buf[noff + nlen - 1u] == '\0') {
				nlen--;
			}
			if (nlen > 0u && nlen < MODEM_FW_NAME_MAX) {
				cell_memcpy(name, fw->dir_buf + noff, nlen);
				name[nlen] = '\0';
				if (fw_streq_ci(name, target)) {
					uint16_t cmode = 0u;
					uint64_t csize = 0ULL, ci_off = 0ULL;
					uint32_t crb = 0u, cl = 0u;
					if (fw_erofs_read_inode(fw, child_nid, &cmode, &csize, &crb, &cl, &ci_off) != CELL_OK) {
						return CELL_ENOENT;
					}
					*out_nid = child_nid;
					*out_size = csize;
					*out_is_dir = ((cmode & 0xf000u) == 0x4000u);
					return CELL_OK;
				}
			}
		}
	}
	return CELL_ENOENT;
}

/* ---- Public modem_fw_ro API ---- */

int modem_fw_ro_init(struct modem_fw_ro *fw, struct rmtfs_ufs5_ro *ufs5,
		     const struct rmtfs_ufs5_part_extent *modem_a_ext)
{
	if (!fw || !ufs5 || !ufs5->initialized || !modem_a_ext || !modem_a_ext->found) {
		return CELL_EINVAL;
	}
	cell_memset(fw, 0, sizeof(*fw));
	fw->ufs5 = ufs5;
	fw->ext = modem_a_ext;
	fw->stats.fs_probes++;

	if (fw_probe_fat(fw) == CELL_OK ||
	    fw_probe_erofs(fw) == CELL_OK ||
	    fw_probe_ext(fw) == CELL_OK) {
		fw->initialized = true;
		return CELL_OK;
	}
	return CELL_EPROTO;
}

int modem_fw_ro_find_file(struct modem_fw_ro *fw, const char *filename,
			  struct modem_fw_file_handle *out)
{
	size_t nlen;
	if (!fw || !fw->initialized || !filename || !out) {
		return CELL_EINVAL;
	}
	nlen = cell_strnlen(filename, MODEM_FW_NAME_MAX - 8u);
	if (nlen == 0u) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	fw->stats.file_lookups++;

	if (fw->fs_type == MODEM_FW_FS_FAT16 || fw->fs_type == MODEM_FW_FS_FAT32) {
		bool r16 = (fw->fs_type == MODEM_FW_FS_FAT16);
		uint32_t dclus = 0u, dsz = 0u, fclus = 0u, fsz = 0u;
		if (fw_fat_scan_dir(fw, fw->fat_root_clus, r16, "image", true, &dclus, &dsz) == CELL_OK &&
		    fw_fat_scan_dir(fw, dclus, false, filename, false, &fclus, &fsz) == CELL_OK) {
			out->found = true;
			out->fs_type = fw->fs_type;
			out->first_cluster_or_ino = fclus;
			out->file_size = (uint64_t)fsz;
			cell_memcpy(out->path, "image/", 6u);
			cell_memcpy(out->path + 6u, filename, nlen);
			out->path[6u + nlen] = '\0';
			return CELL_OK;
		}
		if (fw_fat_scan_dir(fw, fw->fat_root_clus, r16, filename, false, &fclus, &fsz) == CELL_OK) {
			out->found = true;
			out->fs_type = fw->fs_type;
			out->first_cluster_or_ino = fclus;
			out->file_size = (uint64_t)fsz;
			cell_memcpy(out->path, filename, nlen);
			out->path[nlen] = '\0';
			return CELL_OK;
		}
		return CELL_ENOENT;
	}

	if (fw->fs_type == MODEM_FW_FS_EXT) {
		uint32_t dino = 0u, fino = 0u;
		uint64_t dsz = 0ULL, fsz = 0ULL;
		bool is_dir = false;
		if (fw_ext_scan_dir(fw, 2u, "image", &dino, &dsz, &is_dir) == CELL_OK && is_dir &&
		    fw_ext_scan_dir(fw, dino, filename, &fino, &fsz, &is_dir) == CELL_OK && !is_dir) {
			out->found = true;
			out->fs_type = MODEM_FW_FS_EXT;
			out->first_cluster_or_ino = fino;
			out->file_size = fsz;
			cell_memcpy(out->path, "image/", 6u);
			cell_memcpy(out->path + 6u, filename, nlen);
			out->path[6u + nlen] = '\0';
			return CELL_OK;
		}
		if (fw_ext_scan_dir(fw, 2u, filename, &fino, &fsz, &is_dir) == CELL_OK && !is_dir) {
			out->found = true;
			out->fs_type = MODEM_FW_FS_EXT;
			out->first_cluster_or_ino = fino;
			out->file_size = fsz;
			cell_memcpy(out->path, filename, nlen);
			out->path[nlen] = '\0';
			return CELL_OK;
		}
		return CELL_ENOENT;
	}

	if (fw->fs_type == MODEM_FW_FS_EROFS) {
		uint32_t dnid = 0u, fnid = 0u;
		uint64_t dsz = 0ULL, fsz = 0ULL;
		bool is_dir = false;
		if (fw_erofs_scan_dir(fw, fw->erofs_root_nid, "image", &dnid, &dsz, &is_dir) == CELL_OK && is_dir &&
		    fw_erofs_scan_dir(fw, dnid, filename, &fnid, &fsz, &is_dir) == CELL_OK && !is_dir) {
			out->found = true;
			out->fs_type = MODEM_FW_FS_EROFS;
			out->first_cluster_or_ino = fnid;
			out->file_size = fsz;
			cell_memcpy(out->path, "image/", 6u);
			cell_memcpy(out->path + 6u, filename, nlen);
			out->path[6u + nlen] = '\0';
			return CELL_OK;
		}
		if (fw_erofs_scan_dir(fw, fw->erofs_root_nid, filename, &fnid, &fsz, &is_dir) == CELL_OK && !is_dir) {
			out->found = true;
			out->fs_type = MODEM_FW_FS_EROFS;
			out->first_cluster_or_ino = fnid;
			out->file_size = fsz;
			cell_memcpy(out->path, filename, nlen);
			out->path[nlen] = '\0';
			return CELL_OK;
		}
		return CELL_ENOENT;
	}

	return CELL_EPROTO;
}

int modem_fw_ro_read_file(struct modem_fw_ro *fw, const struct modem_fw_file_handle *fh,
			  uint64_t offset, uint32_t len, uint8_t *dst, uint32_t dst_cap,
			  uint32_t *out_read)
{
	uint32_t want, got = 0u;
	int rc;

	if (!fw || !fw->initialized || !fh || !fh->found || !dst || !out_read) {
		return CELL_EINVAL;
	}
	*out_read = 0u;
	if (offset >= fh->file_size || len == 0u) {
		return CELL_OK;
	}
	want = (len > dst_cap) ? dst_cap : len;
	if ((uint64_t)want > fh->file_size - offset) {
		want = (uint32_t)(fh->file_size - offset);
	}
	fw->stats.file_reads++;
	if (fw->fs_type == MODEM_FW_FS_FAT16 || fw->fs_type == MODEM_FW_FS_FAT32) {
		rc = fw_fat_read(fw, fh, offset, want, dst, &got);
	} else if (fw->fs_type == MODEM_FW_FS_EXT) {
		rc = fw_ext_read(fw, fh, offset, want, dst, &got);
	} else if (fw->fs_type == MODEM_FW_FS_EROFS) {
		rc = fw_erofs_read_nid(fw, fh->first_cluster_or_ino, offset, want, dst, &got);
	} else {
		return CELL_EPROTO;
	}
	if (rc == CELL_OK) {
		fw->stats.bytes_read += got;
		*out_read = got;
	}
	return rc;
}

int modem_fw_parse_mdt_and_validate(const uint8_t *buf, uint32_t len,
				    uint32_t region, struct modem_fw_mdt_info *out)
{
	bool is_elf64;
	uint64_t phoff;
	uint16_t phentsize, phnum;
	uint64_t tbl_bytes;
	uint64_t lo = 0ULL, hi = 0ULL;
	bool check_rel_ipa = false;

	if (!buf || !out || len < 52u) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	if (buf[0] != 0x7fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F' ||
	    buf[5] != 1u /* LE */) {
		return CELL_EBADMSG;
	}
	is_elf64 = (buf[4] == 2u);
	if (buf[4] != 1u && buf[4] != 2u) {
		return CELL_EBADMSG;
	}
	if (is_elf64) {
		if (len < 64u) {
			return CELL_EBADMSG;
		}
		phoff = cell_rd_le64(buf + 32);
		phentsize = cell_rd_le16(buf + 54);
		phnum = cell_rd_le16(buf + 56);
		if (phentsize < 56u) {
			return CELL_EBADMSG;
		}
	} else {
		phoff = (uint64_t)cell_rd_le32(buf + 28);
		phentsize = cell_rd_le16(buf + 42);
		phnum = cell_rd_le16(buf + 44);
		if (phentsize < 32u) {
			return CELL_EBADMSG;
		}
	}
	if (phnum == 0u || phnum > 128u) {
		return CELL_EBADMSG;
	}
	tbl_bytes = (uint64_t)phnum * (uint64_t)phentsize;
	if (phoff > (uint64_t)len || tbl_bytes > (uint64_t)len - phoff) {
		return CELL_EBADMSG;
	}

	if (region == MODEM_FW_REGION_MPSS_MAIN) {
		lo = VENICE_MPSS_MEM_PA;
		hi = VENICE_MPSS_MEM_PA + VENICE_MPSS_MEM_SIZE;
	} else if (region == MODEM_FW_REGION_MPSS_DTB) {
		lo = VENICE_MPSS_DTB_MEM_PA;
		hi = VENICE_MPSS_DTB_MEM_PA + VENICE_MPSS_DTB_MEM_SIZE;
	} else if (region == MODEM_FW_REGION_IPA_GSI) {
		lo = VENICE_IPA_GSI_MEM_PA;
		hi = VENICE_IPA_GSI_MEM_PA + VENICE_IPA_GSI_MEM_SIZE;
		check_rel_ipa = true;
	} else {
		return CELL_EINVAL;
	}

	out->is_elf64 = is_elf64;
	out->region = region;
	out->phnum = phnum;

	for (uint32_t i = 0u; i < phnum; i++) {
		const uint8_t *ph = buf + (size_t)phoff + (size_t)i * (size_t)phentsize;
		uint32_t p_type, p_flags;
		uint64_t p_off, p_paddr, p_filesz, p_memsz;

		if (is_elf64) {
			p_type = cell_rd_le32(ph + 0);
			p_flags = cell_rd_le32(ph + 4);
			p_off = cell_rd_le64(ph + 8);
			p_paddr = cell_rd_le64(ph + 24);
			p_filesz = cell_rd_le64(ph + 32);
			p_memsz = cell_rd_le64(ph + 40);
		} else {
			p_type = cell_rd_le32(ph + 0);
			p_off = (uint64_t)cell_rd_le32(ph + 4);
			p_paddr = (uint64_t)cell_rd_le32(ph + 12);
			p_filesz = (uint64_t)cell_rd_le32(ph + 16);
			p_memsz = (uint64_t)cell_rd_le32(ph + 20);
			p_flags = cell_rd_le32(ph + 24);
		}
		if (p_type == MODEM_FW_ELF_PT_NULL && ((p_flags >> 24) & 0x07u) == MODEM_FW_QCOM_HASH_TYPE) {
			out->hash_seg_present = true;
			continue;
		}
		if (p_type != MODEM_FW_ELF_PT_LOAD || p_memsz == 0ULL) {
			continue;
		}
		if (p_filesz > p_memsz || p_off > UINT64_MAX - p_filesz) {
			return CELL_EBADMSG;
		}
		if (out->load_seg_count >= MODEM_FW_MAX_LOAD_SEGS) {
			return CELL_ENOSPC;
		}
		if (check_rel_ipa) {
			bool in_ipa_abs = (p_paddr >= lo && p_paddr < hi && p_memsz <= hi - p_paddr);
			bool in_ipa_rel = (p_paddr < VENICE_IPA_GSI_MEM_SIZE &&
					   p_memsz <= VENICE_IPA_GSI_MEM_SIZE - p_paddr);
			if (!in_ipa_abs && !in_ipa_rel) {
				return CELL_ENOSPC;
			}
		} else {
			if (p_paddr < lo || p_paddr >= hi || p_memsz > hi - p_paddr) {
				return CELL_ENOSPC;
			}
		}
		if (out->total_memsz > UINT64_MAX - p_memsz) {
			return CELL_ENOSPC;
		}
		out->segs[out->load_seg_count].offset = p_off;
		out->segs[out->load_seg_count].paddr = p_paddr;
		out->segs[out->load_seg_count].filesz = p_filesz;
		out->segs[out->load_seg_count].memsz = p_memsz;
		out->segs[out->load_seg_count].flags = p_flags;
		out->load_seg_count++;
		out->total_memsz += p_memsz;
	}
	if (out->load_seg_count == 0u) {
		return CELL_EBADMSG;
	}
	if (check_rel_ipa && out->total_memsz > VENICE_IPA_GSI_MEM_SIZE) {
		return CELL_ENOSPC;
	}
	out->valid = true;
	return CELL_OK;
}

static bool fw_probe_one_mdt_path(struct modem_fw_ro *fw, const char *subdir,
				  const char *name, uint32_t region,
				  uint8_t *buf, uint32_t cap,
				  struct modem_fw_mdt_info *out,
				  char matched_path[MODEM_FW_NAME_MAX])
{
	struct modem_fw_file_handle fh;
	uint32_t got = 0u;
	int find_rc = CELL_ENOENT;

	if (subdir == NULL || subdir[0] == '\0') {
		find_rc = modem_fw_ro_find_file(fw, name, &fh);
	} else if (fw->fs_type == MODEM_FW_FS_FAT16 || fw->fs_type == MODEM_FW_FS_FAT32) {
		bool r16 = (fw->fs_type == MODEM_FW_FS_FAT16);
		uint32_t iclus = 0u, isz = 0u, dclus = 0u, dsz = 0u, fclus = 0u, fsz = 0u;
		if (fw_fat_scan_dir(fw, fw->fat_root_clus, r16, "image", true, &iclus, &isz) == CELL_OK &&
		    fw_fat_scan_dir(fw, iclus, false, subdir, true, &dclus, &dsz) == CELL_OK &&
		    fw_fat_scan_dir(fw, dclus, false, name, false, &fclus, &fsz) == CELL_OK) {
			size_t slen = cell_strnlen(subdir, 20u);
			size_t nlen = cell_strnlen(name, 24u);
			fh.found = true;
			fh.fs_type = fw->fs_type;
			fh.first_cluster_or_ino = fclus;
			fh.file_size = (uint64_t)fsz;
			cell_memcpy(fh.path, "image/", 6u);
			cell_memcpy(fh.path + 6u, subdir, slen);
			fh.path[6u + slen] = '/';
			cell_memcpy(fh.path + 7u + slen, name, nlen);
			fh.path[7u + slen + nlen] = '\0';
			find_rc = CELL_OK;
		}
	}
	if (find_rc != CELL_OK) {
		return false;
	}
	if (modem_fw_ro_read_file(fw, &fh, 0ULL, cap, buf, cap, &got) != CELL_OK || got < 52u) {
		fw->stats.mdt_rejected++;
		return false;
	}
	if (modem_fw_parse_mdt_and_validate(buf, got, region, out) != CELL_OK) {
		fw->stats.mdt_rejected++;
		return false;
	}
	if (matched_path != NULL) {
		size_t plen = cell_strnlen(fh.path, MODEM_FW_NAME_MAX - 1u);
		cell_memcpy(matched_path, fh.path, plen);
		matched_path[plen] = '\0';
	}
	fw->stats.mdt_validated++;
	return true;
}

static bool fw_probe_mdt_candidates(struct modem_fw_ro *fw, uint32_t region,
				    const char *const *subdirs,
				    const char *const *names, uint32_t count,
				    uint8_t *buf, uint32_t cap,
				    struct modem_fw_mdt_info *out,
				    char matched_path[MODEM_FW_NAME_MAX])
{
	for (uint32_t i = 0u; i < count; i++) {
		if (fw_probe_one_mdt_path(fw, subdirs[i], names[i], region,
					  buf, cap, out, matched_path)) {
			return true;
		}
	}
	return false;
}

int modem_fw_ro_list_dir(struct modem_fw_ro *fw, const char *subdir,
			 char *out_buf, uint32_t out_cap, uint32_t *out_count)
{
	uint32_t pos = 0u, count = 0u;
	uint32_t dir_clus = 0u, cur_clus;
	bool is_root_fat16 = false;
	uint32_t clus_bytes;

	if (!fw || !fw->initialized || !out_buf || out_cap < 2u) {
		return CELL_EINVAL;
	}
	out_buf[0] = '\0';
	if (out_count != NULL) {
		*out_count = 0u;
	}
	if (fw->fs_type != MODEM_FW_FS_FAT16 && fw->fs_type != MODEM_FW_FS_FAT32) {
		return CELL_EOPNOTSUPP;
	}
	is_root_fat16 = (fw->fs_type == MODEM_FW_FS_FAT16 && (subdir == NULL || subdir[0] == '\0'));
	if (subdir == NULL || subdir[0] == '\0') {
		dir_clus = fw->fat_root_clus;
	} else {
		uint32_t dsz = 0u;
		if (fw_fat_scan_dir(fw, fw->fat_root_clus, (fw->fs_type == MODEM_FW_FS_FAT16),
				    subdir, true, &dir_clus, &dsz) != CELL_OK) {
			return CELL_ENOENT;
		}
	}
	clus_bytes = fw->fat_spc * fw->fat_bps;
	cur_clus = dir_clus;
	uint32_t max_steps = is_root_fat16 ? (((fw->fat_root_ent * 32u) + 511u) / 512u) : 16u;
	uint32_t root_bytes = fw->fat_root_ent * 32u;
	uint64_t root_off = fw->fat_root_dir_sec * (uint64_t)fw->fat_bps;
	char lfn[MODEM_FW_NAME_MAX];
	bool has_lfn = false;
	cell_memset(lfn, 0, sizeof(lfn));

	for (uint32_t step = 0u; step < max_steps && count < 16u; step++) {
		uint64_t base_off = is_root_fat16 ? root_off : fw_fat_clus_off(fw, cur_clus);
		uint32_t span = is_root_fat16 ? root_bytes : clus_bytes;
		uint32_t off = is_root_fat16 ? (step * 512u) : 0u;
		if (is_root_fat16 && off >= span) {
			break;
		}
		for (; off < span && count < 16u; ) {
			uint32_t take = (span - off < 512u) ? (span - off) : 512u;
			if (fw_read_bytes(fw, base_off + (uint64_t)off, take, fw->dir_buf) != CELL_OK) {
				goto done;
			}
			for (uint32_t e = 0u; e + 32u <= take && count < 16u; e += 32u) {
				const uint8_t *ent = fw->dir_buf + e;
				if (ent[0] == 0x00u) {
					goto done;
				}
				if (ent[0] == 0xe5u) {
					has_lfn = false;
					continue;
				}
				if (ent[11] == 0x0fu) {
					if ((ent[0] & 0x40u) != 0u) {
						cell_memset(lfn, 0, sizeof(lfn));
					}
					fw_fat_lfn_put(lfn, ent);
					has_lfn = true;
					continue;
				}
				if ((ent[11] & 0x08u) == 0u) {
					char sname[16];
					const char *nm;
					bool is_dir = (ent[11] & 0x10u) != 0u;
					fw_fat_format_83(ent, sname);
					if (sname[0] == '.' && (sname[1] == '\0' || (sname[1] == '.' && sname[2] == '\0'))) {
						has_lfn = false;
						continue;
					}
					nm = (has_lfn && lfn[0] != '\0') ? lfn : sname;
					size_t nlen = cell_strnlen(nm, 20u);
					uint32_t need = (uint32_t)nlen + (count > 0u ? 1u : 0u) + (is_dir ? 1u : 0u) + 1u;
					if (pos + need <= out_cap) {
						if (count > 0u) {
							out_buf[pos++] = ',';
						}
						for (size_t k = 0u; k < nlen; k++) {
							unsigned char c = (unsigned char)nm[k];
							out_buf[pos++] = (c >= 0x20u && c <= 0x7eu && c != ',') ? (char)c : '?';
						}
						if (is_dir) {
							out_buf[pos++] = '/';
						}
						out_buf[pos] = '\0';
						count++;
					}
				}
				has_lfn = false;
			}
			off += take;
			if (is_root_fat16) {
				break;
			}
		}
		if (!is_root_fat16) {
			uint32_t next_c = 0u;
			bool eof = false;
			if (fw_fat_next_clus(fw, cur_clus, &next_c, &eof) != CELL_OK || eof) {
				break;
			}
			cur_clus = next_c;
		}
	}
done:
	if (out_count != NULL) {
		*out_count = count;
	}
	return CELL_OK;
}

int modem_fw_ro_probe_all(struct modem_fw_ro *fw, uint8_t *mdt_buf, uint32_t mdt_cap,
			  struct modem_fw_probe_summary *out)
{
	static const char *const k_mpss_subdirs[] = { "", "modem", "mpss", "", "", "", "" };
	static const char *const k_mpss_names[] = {
		"modem.mdt", "modem.mdt", "modem.mdt", "modem.mbn", "modem.elf", "mpss.mdt", "mpss.mbn"
	};
	static const char *const k_dtb_subdirs[] = { "", "modem_dtb", "", "", "", "" };
	static const char *const k_dtb_names[] = {
		"modem_dtb.mdt", "modem_dtb.mdt", "modem_dt.mdt", "modem_dtb.mbn", "modem_dtb.elf", "modem_dt.elf"
	};
	static const char *const k_ipa_subdirs[] = { "", "ipa", "" };
	static const char *const k_ipa_names[] = { "ipa_fws.mdt", "ipa_fws.mdt", "ipa_fws.elf" };

	if (!fw || !fw->initialized || !mdt_buf || mdt_cap < 52u || !out) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	out->fs_type = fw->fs_type;
	out->modem_a_found = (fw->ext != NULL && fw->ext->found);
	out->modem_mdt_ok = fw_probe_mdt_candidates(
		fw, MODEM_FW_REGION_MPSS_MAIN, k_mpss_subdirs, k_mpss_names,
		(uint32_t)(sizeof(k_mpss_names) / sizeof(k_mpss_names[0])),
		mdt_buf, mdt_cap, &out->modem_mdt, out->modem_mdt_path);
	out->modem_dtb_mdt_ok = fw_probe_mdt_candidates(
		fw, MODEM_FW_REGION_MPSS_DTB, k_dtb_subdirs, k_dtb_names,
		(uint32_t)(sizeof(k_dtb_names) / sizeof(k_dtb_names[0])),
		mdt_buf, mdt_cap, &out->modem_dtb_mdt, out->modem_dtb_mdt_path);
	out->ipa_fws_mdt_ok = fw_probe_mdt_candidates(
		fw, MODEM_FW_REGION_IPA_GSI, k_ipa_subdirs, k_ipa_names,
		(uint32_t)(sizeof(k_ipa_names) / sizeof(k_ipa_names[0])),
		mdt_buf, mdt_cap, &out->ipa_fws_mdt, out->ipa_fws_mdt_path);
	return (out->modem_mdt_ok || out->modem_dtb_mdt_ok || out->ipa_fws_mdt_ok)
	       ? CELL_OK : CELL_ENOENT;
}

int modem_fw_ro_write_refused(struct modem_fw_ro *fw)
{
	if (fw) {
		fw->stats.refused_mutating_ops++;
	}
	return CELL_EROFS;
}

int modem_fw_ro_erase_refused(struct modem_fw_ro *fw)
{
	if (fw) {
		fw->stats.refused_mutating_ops++;
	}
	return CELL_EROFS;
}

int modem_fw_ro_discard_refused(struct modem_fw_ro *fw)
{
	if (fw) {
		fw->stats.refused_mutating_ops++;
	}
	return CELL_EROFS;
}
