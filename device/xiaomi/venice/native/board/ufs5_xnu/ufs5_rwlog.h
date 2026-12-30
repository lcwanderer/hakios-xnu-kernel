// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Host-testable HKLOGV01 persistent disk log ring & loader_live tailing helper
 * for SM8950 (Venice) UFS5 minor 3 (/dev/rufs_unixnu_log).
 */
#ifndef HAKIOS_UFS5_RWLOG_H
#define HAKIOS_UFS5_RWLOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ufs5_gpt.h"
#include "ufs5_regs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UFS5_RW_OFFSET_BLOCKS       UINT64_C(4194304) /* 16.0 GiB / 4096 */
#define UFS5_RW_NUM_BLOCKS          UINT64_C(16384)   /* 64 MiB / 4096 */
#define UFS5_LOG_OFFSET_BLOCKS      UINT64_C(3932160) /* 15.0 GiB / 4096 */
#define UFS5_LOG_NUM_BLOCKS         UINT64_C(16384)   /* 64 MiB / 4096 (blk 0 SB + 1..16383 data) */
#define UFS5_LOG_DATA_FIRST_BLK     1u
#define UFS5_LOG_DATA_BLOCKS        (UFS5_LOG_NUM_BLOCKS - 1u) /* 16383 */

#define UFS5_HKLOG_MAGIC            "HKLOGV01"
#define UFS5_HKLOG_VERSION          1u
#define UFS5_HKLOG_HDR_SIZE         64u

struct ufs5_hklog_sb {
	uint8_t magic[8];
	uint32_t version;
	uint32_t hdr_size;
	uint64_t write_seq;
	uint64_t total_bytes;
	uint32_t used_blocks;
	uint32_t crc32_last_chunk;
	uint64_t boot_abs_time;
};

/* Mirrors platform/ios-24b119-unified-return-v6/src/loader_return.c struct loader_live. */
struct ufs5_loader_live {
	uint64_t magic;
	uint64_t heartbeat;
	const char *log;
	const uint32_t *log_len;
	const uint32_t *log_ring_at;
	const bool *log_wrapped;
	uint64_t log_head, log_ring;
	const uint64_t *recording;
	volatile uint64_t stop;
	uint64_t magic2;
	const uint64_t *sound;
	volatile uint64_t crumb;
	uint64_t magic3;
	volatile uint64_t screen;
	uint64_t magic4;
	volatile uint64_t screen_seq;
	volatile uint64_t screen_geometry;
};

struct ufs5_hklog_state {
	uint64_t head_flushed;
	bool ring_started;
	bool prev_wrapped;
	uint32_t ring_cursor;

	uint64_t write_seq;
	uint64_t total_bytes;
	uint32_t cur_blk;      /* next/active data block in [1, 16383] */
	uint32_t used_blocks;  /* [0, 16383] */
	uint32_t crc32_last_chunk;
	uint64_t boot_abs_time;

	uint32_t partial_len;
	uint8_t partial_blk[UFS5_BLOCK_BYTES];
};

typedef int (*ufs5_hklog_write_fn)(void *ctx, uint64_t part_lba,
    const void *buf, uint32_t block_count);
typedef int (*ufs5_hklog_sync_fn)(void *ctx);

static inline void
ufs5_hklog_wr_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
ufs5_hklog_wr_le64(uint8_t *p, uint64_t v)
{
	ufs5_hklog_wr_le32(p, (uint32_t)(v & 0xffffffffu));
	ufs5_hklog_wr_le32(p + 4, (uint32_t)(v >> 32));
}

static inline uint32_t
ufs5_hklog_rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t
ufs5_hklog_rd_le64(const uint8_t *p)
{
	return (uint64_t)ufs5_hklog_rd_le32(p) |
	    ((uint64_t)ufs5_hklog_rd_le32(p + 4) << 32);
}

static inline void
ufs5_hklog_encode_sb(uint8_t blk[UFS5_BLOCK_BYTES], const struct ufs5_hklog_sb *sb)
{
	memset(blk, 0, UFS5_BLOCK_BYTES);
	memcpy(&blk[0], UFS5_HKLOG_MAGIC, 8u);
	ufs5_hklog_wr_le32(&blk[8], sb->version);
	ufs5_hklog_wr_le32(&blk[12], sb->hdr_size);
	ufs5_hklog_wr_le64(&blk[16], sb->write_seq);
	ufs5_hklog_wr_le64(&blk[24], sb->total_bytes);
	ufs5_hklog_wr_le32(&blk[32], sb->used_blocks);
	ufs5_hklog_wr_le32(&blk[36], sb->crc32_last_chunk);
	ufs5_hklog_wr_le64(&blk[40], sb->boot_abs_time);
}

static inline bool
ufs5_hklog_decode_sb(const uint8_t blk[UFS5_BLOCK_BYTES], struct ufs5_hklog_sb *out)
{
	if (blk == NULL || out == NULL) {
		return false;
	}
	if (memcmp(&blk[0], UFS5_HKLOG_MAGIC, 8u) != 0) {
		return false;
	}
	memcpy(out->magic, &blk[0], 8u);
	out->version = ufs5_hklog_rd_le32(&blk[8]);
	out->hdr_size = ufs5_hklog_rd_le32(&blk[12]);
	out->write_seq = ufs5_hklog_rd_le64(&blk[16]);
	out->total_bytes = ufs5_hklog_rd_le64(&blk[24]);
	out->used_blocks = ufs5_hklog_rd_le32(&blk[32]);
	out->crc32_last_chunk = ufs5_hklog_rd_le32(&blk[36]);
	out->boot_abs_time = ufs5_hklog_rd_le64(&blk[40]);
	return (out->version == UFS5_HKLOG_VERSION &&
	    out->hdr_size == UFS5_HKLOG_HDR_SIZE);
}

static inline void
ufs5_hklog_state_init(struct ufs5_hklog_state *st, uint64_t boot_abs_time)
{
	memset(st, 0, sizeof(*st));
	st->cur_blk = UFS5_LOG_DATA_FIRST_BLK;
	st->boot_abs_time = boot_abs_time;
}

/*
 * Pull new unread bytes from loader_live without blocking the writer.
 * Handles both the initial 256 KiB linear head and the 1024 KiB circular ring.
 */
static inline size_t
ufs5_hklog_pull_live(struct ufs5_hklog_state *st, const struct ufs5_loader_live *live,
    uint8_t *dst, size_t dst_cap)
{
	size_t copied = 0u;
	uint32_t cur_len;
	uint32_t cur_ring_at;
	bool cur_wrapped;
	uint64_t head_avail;

	if (st == NULL || live == NULL || dst == NULL || dst_cap == 0u) {
		return 0u;
	}
	if (memcmp(&live->magic, "XNULIVE!", 8u) != 0 ||
	    live->log == NULL || live->log_len == NULL ||
	    live->log_ring_at == NULL || live->log_wrapped == NULL ||
	    live->log_head == 0u || live->log_ring == 0u) {
		return 0u;
	}

	cur_len = __atomic_load_n(live->log_len, __ATOMIC_ACQUIRE);
	cur_ring_at = __atomic_load_n(live->log_ring_at, __ATOMIC_ACQUIRE);
	cur_wrapped = __atomic_load_n(live->log_wrapped, __ATOMIC_ACQUIRE);

	if ((uint64_t)cur_ring_at >= live->log_ring) {
		cur_ring_at = 0u;
	}

	head_avail = ((uint64_t)cur_len < live->log_head) ? (uint64_t)cur_len : live->log_head;
	if (st->head_flushed < head_avail && copied < dst_cap) {
		uint64_t take = head_avail - st->head_flushed;
		if (take > dst_cap - copied) {
			take = dst_cap - copied;
		}
		memcpy(dst + copied, live->log + st->head_flushed, (size_t)take);
		st->head_flushed += take;
		copied += (size_t)take;
	}

	if ((uint64_t)cur_len > live->log_head || cur_wrapped) {
		const char *ring_base = live->log + live->log_head;
		uint32_t ring_sz = (uint32_t)live->log_ring;

		if (!st->ring_started) {
			st->ring_started = true;
			st->ring_cursor = 0u;
			st->prev_wrapped = false;
			if (cur_wrapped) {
				/* Ring already wrapped before first flush; start from oldest byte. */
				st->ring_cursor = cur_ring_at;
				st->prev_wrapped = true;
			}
		}

		if (copied < dst_cap) {
			bool wrapped_edge = (cur_ring_at < st->ring_cursor) ||
			    (cur_wrapped && !st->prev_wrapped && cur_ring_at == st->ring_cursor);

			if (wrapped_edge) {
				uint32_t tail = ring_sz - st->ring_cursor;
				if (tail > dst_cap - copied) {
					tail = (uint32_t)(dst_cap - copied);
				}
				if (tail > 0u) {
					memcpy(dst + copied, ring_base + st->ring_cursor, tail);
					st->ring_cursor = (st->ring_cursor + tail) % ring_sz;
					copied += tail;
				}
			}
			if (copied < dst_cap && st->ring_cursor < cur_ring_at) {
				uint32_t take = cur_ring_at - st->ring_cursor;
				if (take > dst_cap - copied) {
					take = (uint32_t)(dst_cap - copied);
				}
				memcpy(dst + copied, ring_base + st->ring_cursor, take);
				st->ring_cursor += take;
				copied += take;
			}
		}
		st->prev_wrapped = cur_wrapped;
	}

	return copied;
}

static inline uint32_t
ufs5_hklog_next_blk(uint32_t blk)
{
	return (blk >= (uint32_t)UFS5_LOG_DATA_BLOCKS) ? UFS5_LOG_DATA_FIRST_BLK : (blk + 1u);
}

/*
 * Append len bytes into blocks 1..16383 of minor 3, zero-padding any partial
 * tail block so every flush leaves complete readable blocks on disk, advancing
 * cur_blk cleanly as blocks fill (wrapping 1..16383 only if > 64 MiB), then
 * sync cache and update block 0 HKLOGV01 superblock + sync cache.
 */
static inline int
ufs5_hklog_flush_bytes(struct ufs5_hklog_state *st, const uint8_t *data, size_t len,
    ufs5_hklog_write_fn write_fn, ufs5_hklog_sync_fn sync_fn, void *io_ctx,
    uint8_t sb_blk_scratch[UFS5_BLOCK_BYTES], uint8_t *batch_scratch, size_t batch_blocks)
{
	size_t off = 0u;
	uint32_t last_crc = st->crc32_last_chunk;
	int rc;

	if (st == NULL || write_fn == NULL || sb_blk_scratch == NULL) {
		return -1;
	}
	if (len == 0u && st->write_seq > 0u) {
		return 0;
	}
	if (len > 0u && data == NULL) {
		return -1;
	}

	while (off < len) {
		if (st->partial_len > 0u || (len - off) < UFS5_BLOCK_BYTES ||
		    batch_scratch == NULL || batch_blocks == 0u) {
			uint32_t space = UFS5_BLOCK_BYTES - st->partial_len;
			uint32_t take = ((len - off) < space) ? (uint32_t)(len - off) : space;
			uint32_t tail_pad;

			memcpy(st->partial_blk + st->partial_len, data + off, take);
			st->partial_len += take;
			off += take;
			st->total_bytes += take;

			tail_pad = UFS5_BLOCK_BYTES - st->partial_len;
			if (tail_pad > 0u) {
				memset(st->partial_blk + st->partial_len, 0, tail_pad);
			}

			rc = write_fn(io_ctx, st->cur_blk, st->partial_blk, 1u);
			if (rc != 0) {
				return rc;
			}
			last_crc = ufs5_crc32_ieee(st->partial_blk, UFS5_BLOCK_BYTES);
			if (st->used_blocks < st->cur_blk) {
				st->used_blocks = st->cur_blk;
			}
			if (st->partial_len == UFS5_BLOCK_BYTES) {
				st->cur_blk = ufs5_hklog_next_blk(st->cur_blk);
				st->partial_len = 0u;
			}
		} else {
			/* Aligned multi-block contiguous write bounded to [cur_blk, 16383]. */
			uint32_t full_avail = (uint32_t)((len - off) / UFS5_BLOCK_BYTES);
			uint32_t to_wrap = (uint32_t)UFS5_LOG_DATA_BLOCKS - st->cur_blk + 1u;
			uint32_t nblk = full_avail;
			size_t nbytes;

			if (nblk > to_wrap) {
				nblk = to_wrap;
			}
			if (nblk > (uint32_t)batch_blocks) {
				nblk = (uint32_t)batch_blocks;
			}
			nbytes = (size_t)nblk * UFS5_BLOCK_BYTES;
			memcpy(batch_scratch, data + off, nbytes);
			rc = write_fn(io_ctx, st->cur_blk, batch_scratch, nblk);
			if (rc != 0) {
				return rc;
			}
			last_crc = ufs5_crc32_ieee(batch_scratch, nbytes);
			if (st->used_blocks < st->cur_blk + nblk - 1u) {
				st->used_blocks = st->cur_blk + nblk - 1u;
			}
			st->total_bytes += nbytes;
			off += nbytes;
			st->cur_blk = ((st->cur_blk + nblk - 1u) >= (uint32_t)UFS5_LOG_DATA_BLOCKS)
			    ? UFS5_LOG_DATA_FIRST_BLK
			    : (st->cur_blk + nblk);
		}
	}

	st->write_seq++;
	st->crc32_last_chunk = last_crc;

	if (sync_fn != NULL) {
		rc = sync_fn(io_ctx);
		if (rc != 0) {
			return rc;
		}
	}

	{
		struct ufs5_hklog_sb sb;
		memset(&sb, 0, sizeof(sb));
		memcpy(sb.magic, UFS5_HKLOG_MAGIC, 8u);
		sb.version = UFS5_HKLOG_VERSION;
		sb.hdr_size = UFS5_HKLOG_HDR_SIZE;
		sb.write_seq = st->write_seq;
		sb.total_bytes = st->total_bytes;
		sb.used_blocks = st->used_blocks;
		sb.crc32_last_chunk = st->crc32_last_chunk;
		sb.boot_abs_time = st->boot_abs_time;
		ufs5_hklog_encode_sb(sb_blk_scratch, &sb);
	}

	rc = write_fn(io_ctx, 0u, sb_blk_scratch, 1u);
	if (rc != 0) {
		return rc;
	}
	if (sync_fn != NULL) {
		rc = sync_fn(io_ctx);
		if (rc != 0) {
			return rc;
		}
	}
	return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_UFS5_RWLOG_H */
