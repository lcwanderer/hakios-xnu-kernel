/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure-integer, zero-alloc RGB565 framebuffer snapshot core for
 * MiniIOMobileFramebuffer (mfb-swap46).
 *
 * Emits VENICE-FBSNAP-{HDR,D,END} lines matching
 * platform/ios-24b119-unified-return-v10/decode_fbsnap.py exactly.
 * Safe under -mgeneral-regs-only (zero FP/SIMD instructions, zero heap allocs).
 */
#ifndef VENICE_MFB_SNAP_CORE_H
#define VENICE_MFB_SNAP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef KERNEL
#include <stdio.h>
#endif

#define MFB_SNAP_GRID_W       64u
#define MFB_SNAP_GRID_H       138u
#define MFB_SNAP_RAW_BYTES    (MFB_SNAP_GRID_W * MFB_SNAP_GRID_H * 2u) /* 17,664 B */
#define MFB_SNAP_B64_LEN      (((MFB_SNAP_RAW_BYTES + 2u) / 3u) * 4u) /* 23,552 B */
#define MFB_SNAP_CROP_W       128u
#define MFB_SNAP_CROP_H       128u
#define MFB_SNAP_CROP_RAW_BYTES (MFB_SNAP_CROP_W * MFB_SNAP_CROP_H * 2u) /* 32,768 B */
#define MFB_SNAP_CROP_B64_LEN (((MFB_SNAP_CROP_RAW_BYTES + 2u) / 3u) * 4u) /* 43,692 B */
#define MFB_SNAP_CROP_SEQ_BASE 100u
#define MFB_SNAP_CROP_AUTO    0xffffffffu
#define MFB_SNAP_RAW_CHUNK    66u /* divisible by 3 -> 88 b64 chars, line <= 122 B */
#define MFB_SNAP_MIN_COLOR_NZ 64u
#define MFB_SNAP_MIN_MAX      1u
#define MFB_SNAP_DEF_MAX      3u
#define MFB_SNAP_ABS_MAX      6u
#define MFB_SNAP_SEC_NS       1000000000ULL
#define MFB_SNAP_GAP_1_2_NS   (20ULL * MFB_SNAP_SEC_NS)
#define MFB_SNAP_GAP_2_3_NS   (30ULL * MFB_SNAP_SEC_NS)
#define MFB_SNAP_GAP_N_NS     (25ULL * MFB_SNAP_SEC_NS)
#define MFB_SNAP_HDR_LINE_CAP 192u /* matches hakios_tl char line[192] */
#define MFB_SNAP_DAT_LINE_CAP 128u /* D and END lines stay strictly < 128 B */

struct mfb_snap_summary {
	uint32_t rgb_nz;
	uint32_t color_nz;
	uint32_t bbox_x0;
	uint32_t bbox_y0;
	uint32_t bbox_x1;
	uint32_t bbox_y1;
	uint32_t crc32;
	uint32_t fnv32;
	uint32_t chunks;
};

static inline uint32_t
mfb_snap_clamp_max(uint32_t v)
{
	if (v < MFB_SNAP_MIN_MAX) {
		return MFB_SNAP_MIN_MAX;
	}
	if (v > MFB_SNAP_ABS_MAX) {
		return MFB_SNAP_ABS_MAX;
	}
	return v;
}

static inline uint64_t
mfb_snap_required_gap_ns(uint32_t emitted)
{
	if (emitted == 0u) {
		return 0ULL;
	}
	if (emitted == 1u) {
		return MFB_SNAP_GAP_1_2_NS;
	}
	if (emitted == 2u) {
		return MFB_SNAP_GAP_2_3_NS;
	}
	return MFB_SNAP_GAP_N_NS;
}

static inline bool
mfb_snap_time_ready(uint32_t emitted, uint32_t max_snaps, uint64_t last_ns, uint64_t now_ns)
{
	if (emitted >= max_snaps) {
		return false;
	}
	if (emitted == 0u) {
		return true;
	}
	if (now_ns < last_ns) {
		return false;
	}
	return (now_ns - last_ns) >= mfb_snap_required_gap_ns(emitted);
}

static inline uint16_t
mfb_snap_pack_rgb565(uint32_t r8, uint32_t g8, uint32_t b8)
{
	uint32_t r5 = (r8 >> 3) & 0x1fu;
	uint32_t g6 = (g8 >> 2) & 0x3fu;
	uint32_t b5 = (b8 >> 3) & 0x1fu;

	return (uint16_t) ((r5 << 11) | (g6 << 5) | b5);
}

static inline uint32_t
mfb_snap_crc32_byte(uint32_t crc, uint8_t b)
{
	/* 4-bit nibble table: pure integer, immune to NEON auto-vectorization in XNU. */
	static const uint32_t tbl[16] = {
		0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
		0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
		0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
		0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
	};
	uint32_t c = crc ^ (uint32_t) b;

	c = (c >> 4) ^ tbl[c & 0x0fu];
	c = (c >> 4) ^ tbl[c & 0x0fu];
	return c;
}

static inline uint32_t
mfb_snap_fnv32_byte(uint32_t h, uint8_t b)
{
	h ^= (uint32_t) b;
	h *= 16777619u;
	return h;
}

static inline size_t
mfb_snap_b64_encode(const uint8_t * in, size_t in_len, char * out, size_t out_cap)
{
	static const char tbl[65] =
	    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t o = 0u;

	if (in == NULL || out == NULL || out_cap == 0u) {
		return 0u;
	}
	for (size_t i = 0u; i < in_len; i += 3u) {
		size_t rem = in_len - i;
		uint32_t a = in[i];
		uint32_t b = (rem > 1u) ? in[i + 1u] : 0u;
		uint32_t c = (rem > 2u) ? in[i + 2u] : 0u;
		uint32_t tri = (a << 16) | (b << 8) | c;

		if (o + 5u > out_cap) {
			break;
		}
		out[o++] = tbl[(tri >> 18) & 0x3fu];
		out[o++] = tbl[(tri >> 12) & 0x3fu];
		out[o++] = (rem > 1u) ? tbl[(tri >> 6) & 0x3fu] : '=';
		out[o++] = (rem > 2u) ? tbl[tri & 0x3fu] : '=';
	}
	out[o < out_cap ? o : (out_cap - 1u)] = '\0';
	return o;
}

/*
 * Sample BGRA8888 (b=byte0, g=byte1, r=byte2) into a 64x138 little-endian
 * RGB565 grid in out_buf (size MFB_SNAP_RAW_BYTES), computing rgb_nz, color_nz,
 * bbox, IEEE CRC-32, and FNV-1a 32-bit in a single pass so emitted streams are
 * guaranteed tear-free (torn=0).
 */
static inline void
mfb_snap_capture_bgra(const uint8_t * pixels, uint32_t w, uint32_t h, uint32_t rowBytes,
    bool invalidate, uint8_t out_buf[MFB_SNAP_RAW_BYTES], struct mfb_snap_summary * out_sum)
{
	uint32_t rgb_nz = 0u, color_nz = 0u;
	uint32_t x0 = MFB_SNAP_GRID_W, y0 = MFB_SNAP_GRID_H, x1 = 0u, y1 = 0u;
	uint32_t crc = 0xFFFFFFFFu;
	uint32_t fnv = 2166136261u;
	size_t off = 0u;

#if defined(__clang__)
#pragma clang loop vectorize(disable)
#endif
	for (uint32_t gy = 0u; gy < MFB_SNAP_GRID_H; gy++) {
		uint32_t y = (uint32_t) (((uint64_t) (gy * 2u + 1u) * h) / (MFB_SNAP_GRID_H * 2u));
		const uint8_t * row = pixels + (size_t) y * rowBytes;

#if defined(__clang__)
#pragma clang loop vectorize(disable)
#endif
		for (uint32_t gx = 0u; gx < MFB_SNAP_GRID_W; gx++) {
			uint32_t x = (uint32_t) (((uint64_t) (gx * 2u + 1u) * w) / (MFB_SNAP_GRID_W * 2u));
			const uint8_t * pxp = row + (size_t) x * 4u;
			uint32_t b, g, r;
			uint16_t px565;
			uint8_t lo, hi;

#if defined(__aarch64__) && defined(KERNEL)
			if (invalidate) {
				__asm__ volatile ("dc civac, %0\n\tdsb sy" : : "r" ((uintptr_t) pxp & ~(uintptr_t) 63) : "memory");
			}
#else
			(void) invalidate;
#endif
			b = pxp[0];
			g = pxp[1];
			r = pxp[2];
			if ((r | g | b) != 0u) {
				rgb_nz++;
				if (gx < x0) x0 = gx;
				if (gy < y0) y0 = gy;
				if (gx > x1) x1 = gx;
				if (gy > y1) y1 = gy;
			}
			if (r != g || g != b) {
				color_nz++;
			}
			px565 = mfb_snap_pack_rgb565(r, g, b);
			lo = (uint8_t) (px565 & 0xffu);
			hi = (uint8_t) ((px565 >> 8) & 0xffu);
			out_buf[off++] = lo;
			out_buf[off++] = hi;
			crc = mfb_snap_crc32_byte(crc, lo);
			crc = mfb_snap_crc32_byte(crc, hi);
			fnv = mfb_snap_fnv32_byte(fnv, lo);
			fnv = mfb_snap_fnv32_byte(fnv, hi);
		}
	}
	if (rgb_nz == 0u) {
		x0 = 0u;
		y0 = 0u;
		x1 = 0u;
		y1 = 0u;
	}
	out_sum->rgb_nz = rgb_nz;
	out_sum->color_nz = color_nz;
	out_sum->bbox_x0 = x0;
	out_sum->bbox_y0 = y0;
	out_sum->bbox_x1 = x1;
	out_sum->bbox_y1 = y1;
	out_sum->crc32 = crc ^ 0xFFFFFFFFu;
	out_sum->fnv32 = fnv;
	out_sum->chunks = (MFB_SNAP_RAW_BYTES + MFB_SNAP_RAW_CHUNK - 1u) / MFB_SNAP_RAW_CHUNK;
}

static inline bool
mfb_snap_resolve_crop(uint32_t w, uint32_t h, uint32_t req_x, uint32_t req_y,
    uint32_t * out_x, uint32_t * out_y)
{
	uint32_t max_x, max_y;

	if (out_x == NULL || out_y == NULL || w < MFB_SNAP_CROP_W || h < MFB_SNAP_CROP_H) {
		return false;
	}
	max_x = w - MFB_SNAP_CROP_W;
	max_y = h - MFB_SNAP_CROP_H;
	*out_x = (req_x == MFB_SNAP_CROP_AUTO) ? (max_x / 2u) : (req_x > max_x ? max_x : req_x);
	*out_y = (req_y == MFB_SNAP_CROP_AUTO) ? (max_y / 2u) : (req_y > max_y ? max_y : req_y);
	return true;
}

/*
 * Sample a 1:1 native-resolution 128x128 crop of BGRA8888 starting at (x0, y0)
 * into little-endian RGB565 in out_buf (size MFB_SNAP_CROP_RAW_BYTES), computing
 * rgb_nz, color_nz, bbox, IEEE CRC-32, and FNV-1a 32-bit in a single pass.
 */
/* The crop touches 128 consecutive 4-byte pixels, hence exactly eight
 * or nine 64B cache lines per row. Keep the same inclusive line set as the
 * original per-pixel loop. Never merge across a row or over the stride. */
static inline uint32_t
mfb_snap_crop_row_lines(uintptr_t first_pixel)
{
	return 1u + (uint32_t)(((first_pixel & 63u) + (MFB_SNAP_CROP_W - 1u) * 4u) >> 6);
}

static inline void
mfb_snap_prepare_crop_row(const uint8_t * start)
{
#if defined(__aarch64__) && defined(KERNEL)
	const uintptr_t first = (uintptr_t)start & ~(uintptr_t)63u;
	const uint32_t lines = mfb_snap_crop_row_lines((uintptr_t)start);
	for (uint32_t i = 0; i < lines; ++i) {
		__asm__ volatile ("dc civac, %0" : : "r" (first + (uintptr_t)i * 64u) : "memory");
	}
	__asm__ volatile ("dsb sy" : : : "memory");
#else
	(void)start;
#endif
}
static inline void
mfb_snap_capture_crop_bgra(const uint8_t * pixels, uint32_t w, uint32_t h, uint32_t rowBytes,
    uint32_t x0, uint32_t y0, bool invalidate, uint8_t out_buf[MFB_SNAP_CROP_RAW_BYTES],
    struct mfb_snap_summary * out_sum)
{
	uint32_t rgb_nz = 0u, color_nz = 0u;
	uint32_t bx0 = MFB_SNAP_CROP_W, by0 = MFB_SNAP_CROP_H, bx1 = 0u, by1 = 0u;
	uint32_t crc = 0xFFFFFFFFu;
	uint32_t fnv = 2166136261u;
	size_t off = 0u;

	if (pixels == NULL || out_buf == NULL || out_sum == NULL ||
	    w < MFB_SNAP_CROP_W || h < MFB_SNAP_CROP_H || rowBytes < w * 4u ||
	    x0 > w - MFB_SNAP_CROP_W || y0 > h - MFB_SNAP_CROP_H) {
		if (out_sum != NULL) {
			out_sum->rgb_nz = 0u;
			out_sum->color_nz = 0u;
			out_sum->bbox_x0 = 0u;
			out_sum->bbox_y0 = 0u;
			out_sum->bbox_x1 = 0u;
			out_sum->bbox_y1 = 0u;
			out_sum->crc32 = 0u;
			out_sum->fnv32 = 0u;
			out_sum->chunks = 0u;
		}
		return;
	}
#if defined(__clang__)
#pragma clang loop vectorize(disable)
#endif
	for (uint32_t gy = 0u; gy < MFB_SNAP_CROP_H; gy++) {
		const uint8_t * row = pixels + (size_t) (y0 + gy) * rowBytes;
		if (invalidate) {
			mfb_snap_prepare_crop_row(row + (size_t)x0 * 4u);
		}

#if defined(__clang__)
#pragma clang loop vectorize(disable)
#endif
		for (uint32_t gx = 0u; gx < MFB_SNAP_CROP_W; gx++) {
			const uint8_t * pxp = row + (size_t) (x0 + gx) * 4u;
			uint32_t b, g, r;
			uint16_t px565;
			uint8_t lo, hi;


			b = pxp[0];
			g = pxp[1];
			r = pxp[2];
			if ((r | g | b) != 0u) {
				rgb_nz++;
				if (gx < bx0) bx0 = gx;
				if (gy < by0) by0 = gy;
				if (gx > bx1) bx1 = gx;
				if (gy > by1) by1 = gy;
			}
			if (r != g || g != b) {
				color_nz++;
			}
			px565 = mfb_snap_pack_rgb565(r, g, b);
			lo = (uint8_t) (px565 & 0xffu);
			hi = (uint8_t) ((px565 >> 8) & 0xffu);
			out_buf[off++] = lo;
			out_buf[off++] = hi;
			crc = mfb_snap_crc32_byte(crc, lo);
			crc = mfb_snap_crc32_byte(crc, hi);
			fnv = mfb_snap_fnv32_byte(fnv, lo);
			fnv = mfb_snap_fnv32_byte(fnv, hi);
		}
	}
	if (rgb_nz == 0u) {
		bx0 = 0u;
		by0 = 0u;
		bx1 = 0u;
		by1 = 0u;
	}
	out_sum->rgb_nz = rgb_nz;
	out_sum->color_nz = color_nz;
	out_sum->bbox_x0 = bx0;
	out_sum->bbox_y0 = by0;
	out_sum->bbox_x1 = bx1;
	out_sum->bbox_y1 = by1;
	out_sum->crc32 = crc ^ 0xFFFFFFFFu;
	out_sum->fnv32 = fnv;
	out_sum->chunks = (MFB_SNAP_CROP_RAW_BYTES + MFB_SNAP_RAW_CHUNK - 1u) / MFB_SNAP_RAW_CHUNK;
}

static inline int
mfb_snap_format_crop(char * line, size_t cap, uint32_t seq, uint32_t x0, uint32_t y0,
    uint32_t crop_w, uint32_t crop_h, uint32_t src_w, uint32_t src_h, uint64_t fb_pa)
{
	unsigned long long pa_c = (unsigned long long) (fb_pa & 0x0000ffffffffffffULL);

	if (line == NULL || cap == 0u) {
		return 0;
	}
	return snprintf(line, cap,
	    "VENICE-FBSNAP-CROP: seq=%u x=%u y=%u w=%u h=%u src=%ux%u fb=0x%llx\n",
	    seq, x0, y0, crop_w, crop_h, src_w, src_h, pa_c);
}

static inline int
mfb_snap_format_hdr_ex(char * line, size_t cap, uint32_t seq, uint32_t beat, uint32_t swaps,
    uint64_t fb_pa, uint32_t src_w, uint32_t src_h, uint32_t grid_w, uint32_t grid_h,
    uint32_t raw_bytes, uint32_t b64_len, const struct mfb_snap_summary * sum)
{
	uint32_t beat_c = beat > 99999u ? 99999u : beat;
	uint32_t swaps_c = swaps > 99999u ? 99999u : swaps;
	/* Mask to 48-bit physical address space so worst-case line always fits hakios_tl's 192 B buffer. */
	unsigned long long pa_c = (unsigned long long) (fb_pa & 0x0000ffffffffffffULL);

	if (line == NULL || cap == 0u || sum == NULL) {
		return 0;
	}
	return snprintf(line, cap,
	    "VENICE-FBSNAP-HDR: seq=%u beat=%u swaps=%u ret=0 fb=0x%llx src=%ux%u "
	    "grid=%ux%u fmt=rgb565 raw=%u b64=%u crc32=0x%08x rgb_nz=%u color_nz=%u bbox=%u,%u,%u,%u\n",
	    seq, beat_c, swaps_c, pa_c, src_w, src_h, grid_w, grid_h,
	    raw_bytes, b64_len, sum->crc32, sum->rgb_nz, sum->color_nz,
	    sum->bbox_x0, sum->bbox_y0, sum->bbox_x1, sum->bbox_y1);
}

static inline int
mfb_snap_format_hdr(char * line, size_t cap, uint32_t seq, uint32_t beat, uint32_t swaps,
    uint64_t fb_pa, uint32_t src_w, uint32_t src_h, const struct mfb_snap_summary * sum)
{
	return mfb_snap_format_hdr_ex(line, cap, seq, beat, swaps, fb_pa, src_w, src_h,
	    MFB_SNAP_GRID_W, MFB_SNAP_GRID_H, MFB_SNAP_RAW_BYTES, MFB_SNAP_B64_LEN, sum);
}

static inline int
mfb_snap_format_data(char * line, size_t cap, uint32_t seq, uint32_t off, const char * b64)
{
	if (line == NULL || cap == 0u || b64 == NULL) {
		return 0;
	}
	return snprintf(line, cap, "VENICE-FBSNAP-D: seq=%u off=%u %s\n", seq, off, b64);
}

static inline int
mfb_snap_format_end_ex(char * line, size_t cap, uint32_t seq, uint32_t raw_bytes,
    const struct mfb_snap_summary * sum)
{
	if (line == NULL || cap == 0u || sum == NULL) {
		return 0;
	}
	return snprintf(line, cap,
	    "VENICE-FBSNAP-END: seq=%u chunks=%u raw=%u crc32=0x%08x fnv32=0x%08x torn=0\n",
	    seq, sum->chunks, raw_bytes, sum->crc32, sum->fnv32);
}

static inline int
mfb_snap_format_end(char * line, size_t cap, uint32_t seq, const struct mfb_snap_summary * sum)
{
	return mfb_snap_format_end_ex(line, cap, seq, MFB_SNAP_RAW_BYTES, sum);
}

static inline void
mfb_snap_emit_buffer_ex(uint32_t seq, uint32_t beat, uint32_t swaps, uint64_t fb_pa,
    uint32_t src_w, uint32_t src_h, uint32_t grid_w, uint32_t grid_h,
    const uint8_t * raw, uint32_t raw_bytes, uint32_t b64_len,
    const struct mfb_snap_summary * sum, char * line_buf, size_t line_cap,
    char * b64_buf, size_t b64_cap,
    void (*emit_fn)(const char * line, void * ctx), void * ctx)
{
	uint32_t off = 0u;

	if (raw == NULL || raw_bytes == 0u || sum == NULL || line_buf == NULL || b64_buf == NULL ||
	    line_cap < MFB_SNAP_HDR_LINE_CAP || b64_cap < 128u || emit_fn == NULL) {
		return;
	}
	(void) mfb_snap_format_hdr_ex(line_buf, line_cap, seq, beat, swaps, fb_pa, src_w, src_h,
	    grid_w, grid_h, raw_bytes, b64_len, sum);
	emit_fn(line_buf, ctx);
	while (off < raw_bytes) {
		size_t n = raw_bytes - off;
		if (n > MFB_SNAP_RAW_CHUNK) {
			n = MFB_SNAP_RAW_CHUNK;
		}
		(void) mfb_snap_b64_encode(raw + off, n, b64_buf, b64_cap);
		(void) mfb_snap_format_data(line_buf, line_cap, seq, off, b64_buf);
		emit_fn(line_buf, ctx);
		off += (uint32_t) n;
	}
	(void) mfb_snap_format_end_ex(line_buf, line_cap, seq, raw_bytes, sum);
	emit_fn(line_buf, ctx);
}

static inline void
mfb_snap_emit_buffer(uint32_t seq, uint32_t beat, uint32_t swaps, uint64_t fb_pa,
    uint32_t src_w, uint32_t src_h, const uint8_t raw[MFB_SNAP_RAW_BYTES],
    const struct mfb_snap_summary * sum, char * line_buf, size_t line_cap,
    char * b64_buf, size_t b64_cap,
    void (*emit_fn)(const char * line, void * ctx), void * ctx)
{
	mfb_snap_emit_buffer_ex(seq, beat, swaps, fb_pa, src_w, src_h,
	    MFB_SNAP_GRID_W, MFB_SNAP_GRID_H, raw, MFB_SNAP_RAW_BYTES, MFB_SNAP_B64_LEN,
	    sum, line_buf, line_cap, b64_buf, b64_cap, emit_fn, ctx);
}

#endif /* VENICE_MFB_SNAP_CORE_H */
