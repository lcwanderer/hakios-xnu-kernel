/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Read-only framebuffer downsampler, bounding-box analyzer, IEEE CRC-32, and
 * chunked Base64 RGB565 snapshot exporter for remote Stage-2 inspection over
 * USB CDC (host_cdc_rx.bin) and disk_klog.txt.
 *
 * Strictly read-only: performs only volatile 32-bit loads from the supplied
 * mapped framebuffer VA; uses integer arithmetic only (safe under
 * -mgeneral-regs-only with zero FP/SIMD and zero heap allocation).
 */
#ifndef VENICE_FB_SNAP_CORE_H
#define VENICE_FB_SNAP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef KERNEL
#include <stdio.h>
#endif

#include "smpfix_core.h"

#define FB_SNAP_MODE_OFF        0u
#define FB_SNAP_MODE_TRANSITION 1u
#define FB_SNAP_MODE_PERIODIC   2u

#define FB_SNAP_MIN_DIM         8u
#define FB_SNAP_DEFAULT_W       36u
#define FB_SNAP_MAX_W           64u
#define FB_SNAP_DEFAULT_H       76u
#define FB_SNAP_MAX_H           128u
#define FB_SNAP_DEFAULT_MAX     8u
#define FB_SNAP_MAX_COUNT       64u
#define FB_SNAP_DEFAULT_EVERY   1u
#define FB_SNAP_MAX_EVERY       60u
#define FB_SNAP_RAW_CHUNK       90u  /* Divisible by 3 -> 120 clean Base64 chars */

typedef struct fb_snap_cfg {
	uint32_t mode;
	uint32_t w;
	uint32_t h;
	uint32_t max_snaps;
	uint32_t every;
} fb_snap_cfg_t;

typedef struct fb_snap_state {
	uint32_t busy;
	uint32_t seq;
	uint32_t emitted;
	uint64_t last_beat;
	uint32_t last_hash;
	uint32_t last_swaps;
	uint32_t has_baseline;
	uint32_t return_sent;
} fb_snap_state_t;

typedef struct fb_snap_summary {
	uint32_t grid_w;
	uint32_t grid_h;
	uint32_t raw_bytes;
	uint32_t b64_len;
	uint32_t chunks;
	uint32_t hdr_crc32;
	uint32_t end_crc32;
	uint32_t fnv32;
	uint32_t rgb_nz;
	uint32_t color_nz;
	uint32_t bbox_x0;
	uint32_t bbox_y0;
	uint32_t bbox_x1;
	uint32_t bbox_y1;
	bool     torn;
} fb_snap_summary_t;

static inline uint32_t
fb_snap_clamp_u32(uint32_t v, uint32_t lo, uint32_t hi)
{
	if (v < lo) {
		return lo;
	}
	if (v > hi) {
		return hi;
	}
	return v;
}

static inline fb_snap_cfg_t
fb_snap_resolve_cfg(bool has_mode, uint32_t mode_val,
    bool has_w, uint32_t w_val, bool has_h, uint32_t h_val,
    bool has_max, uint32_t max_val, bool has_every, uint32_t every_val)
{
	fb_snap_cfg_t cfg;

	cfg.mode = (!has_mode || mode_val == 0u) ? FB_SNAP_MODE_OFF :
	    (mode_val >= FB_SNAP_MODE_PERIODIC ? FB_SNAP_MODE_PERIODIC : FB_SNAP_MODE_TRANSITION);
	cfg.w = has_w ? fb_snap_clamp_u32(w_val, FB_SNAP_MIN_DIM, FB_SNAP_MAX_W) : FB_SNAP_DEFAULT_W;
	cfg.h = has_h ? fb_snap_clamp_u32(h_val, FB_SNAP_MIN_DIM, FB_SNAP_MAX_H) : FB_SNAP_DEFAULT_H;
	cfg.max_snaps = has_max ? fb_snap_clamp_u32(max_val, 1u, FB_SNAP_MAX_COUNT) : FB_SNAP_DEFAULT_MAX;
	cfg.every = has_every ? fb_snap_clamp_u32(every_val, 1u, FB_SNAP_MAX_EVERY) : FB_SNAP_DEFAULT_EVERY;
	return cfg;
}

static inline uint32_t
fb_snap_crc32_byte(uint32_t crc, uint8_t b)
{
	uint32_t c = crc ^ (uint32_t)b;

	for (unsigned bit = 0u; bit < 8u; bit++) {
		c = (c >> 1) ^ ((c & 1u) != 0u ? 0xEDB88320u : 0u);
	}
	return c;
}

static inline uint32_t
fb_snap_fnv32_byte(uint32_t h, uint8_t b)
{
	h ^= (uint32_t)b;
	h *= 16777619u;
	return h;
}

static inline uint16_t
fb_snap_pack_rgb565(uint32_t r8, uint32_t g8, uint32_t b8)
{
	uint32_t r5 = (r8 >> 3) & 0x1fu;
	uint32_t g6 = (g8 >> 2) & 0x3fu;
	uint32_t b5 = (b8 >> 3) & 0x1fu;

	return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

/*
 * Sample one downsampled output cell (gx, gy) using a 2x2 sub-grid inside the
 * mapped rectangle of (width x height) so thin UI glyphs/lines are preserved.
 * Pixel format in MiniIOMobileFramebuffer / vinfo is BGRA8888 LE (R[23:16], G[15:8], B[7:0]).
 */
static inline void
fb_snap_sample_cell(uintptr_t v_baseaddr, uint32_t width, uint32_t height,
    uint32_t rowbytes, uint32_t gx, uint32_t gy, uint32_t gw, uint32_t gh,
    uint32_t *out_r, uint32_t *out_g, uint32_t *out_b)
{
	uint64_t x0 = ((uint64_t)gx * (uint64_t)width) / (uint64_t)gw;
	uint64_t x1 = (((uint64_t)gx + 1u) * (uint64_t)width) / (uint64_t)gw;
	uint64_t y0 = ((uint64_t)gy * (uint64_t)height) / (uint64_t)gh;
	uint64_t y1 = (((uint64_t)gy + 1u) * (uint64_t)height) / (uint64_t)gh;
	uint32_t sx[2];
	uint32_t sy[2];
	uint32_t sr = 0u, sg = 0u, sb = 0u;

	if (x1 <= x0) {
		x1 = x0 + 1u;
	}
	if (y1 <= y0) {
		y1 = y0 + 1u;
	}
	if (x1 > width) {
		x1 = width;
	}
	if (y1 > height) {
		y1 = height;
	}
	sx[0] = (uint32_t)(x0 + (x1 - x0) / 4u);
	sx[1] = (uint32_t)(x0 + ((x1 - x0) * 3u) / 4u);
	sy[0] = (uint32_t)(y0 + (y1 - y0) / 4u);
	sy[1] = (uint32_t)(y0 + ((y1 - y0) * 3u) / 4u);
	if (sx[1] >= width) {
		sx[1] = width - 1u;
	}
	if (sy[1] >= height) {
		sy[1] = height - 1u;
	}
	for (unsigned iy = 0u; iy < 2u; iy++) {
		const volatile uint32_t *row =
		    (const volatile uint32_t *)(v_baseaddr + (size_t)sy[iy] * (size_t)rowbytes);
		for (unsigned ix = 0u; ix < 2u; ix++) {
			uint32_t px = row[sx[ix]];
			sb += px & 0xffu;
			sg += (px >> 8) & 0xffu;
			sr += (px >> 16) & 0xffu;
		}
	}
	*out_r = sr >> 2;
	*out_g = sg >> 2;
	*out_b = sb >> 2;
}

static inline size_t
fb_snap_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap)
{
	static const char tbl[65] =
	    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t o = 0u;

	if (in == NULL || out == NULL) {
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
	if (out_cap > 0u) {
		out[o < out_cap ? o : (out_cap - 1u)] = '\0';
	}
	return o;
}

static inline bool
fb_snap_should_emit(const fb_snap_cfg_t *cfg, const fb_snap_state_t *st,
    uint64_t beat, uint32_t swaps, uint32_t fb_hash, bool is_return)
{
	uint32_t emitted;

	if (cfg == NULL || st == NULL || cfg->mode == FB_SNAP_MODE_OFF) {
		return false;
	}
	emitted = __atomic_load_n(&st->emitted, __ATOMIC_ACQUIRE);
	if (is_return) {
		if (__atomic_load_n(&st->return_sent, __ATOMIC_ACQUIRE) != 0u) {
			return false;
		}
		return emitted < cfg->max_snaps;
	}
	/* Reserve 1 snapshot slot for clean return when max_snaps >= 2. */
	if (cfg->max_snaps >= 2u && emitted + 1u >= cfg->max_snaps) {
		return false;
	}
	if (emitted >= cfg->max_snaps) {
		return false;
	}
	if (st->has_baseline == 0u) {
		return true;
	}
	if (beat > st->last_beat && (beat - st->last_beat) < (uint64_t)cfg->every) {
		return false;
	}
	if (cfg->mode == FB_SNAP_MODE_PERIODIC) {
		return beat >= st->last_beat + (uint64_t)cfg->every;
	}
	return (fb_hash != st->last_hash) || (swaps != 0u && st->last_swaps == 0u);
}

static inline bool
fb_snap_emit(const fb_snap_cfg_t *cfg, fb_snap_state_t *st,
    uintptr_t v_baseaddr, uint64_t fb_pa, uint32_t width, uint32_t height,
    uint32_t rowbytes, uint32_t depth, uint64_t beat, uint32_t swaps,
    uint32_t fb_hash, bool is_return, void (*log_line)(const char *),
    fb_snap_summary_t *out_summary)
{
	fb_snap_summary_t sum;
	uint8_t raw_chunk[FB_SNAP_RAW_CHUNK];
	char b64_chunk[128];
	char line[224];
	uint32_t crc;
	uint32_t fnv;
	uint32_t raw_bytes;
	uint32_t b64_len;
	uint32_t chunks;
	uint32_t seq;
	size_t chunk_fill = 0u;
	uint32_t raw_off = 0u;
	uint32_t chunk_idx = 0u;

	if (cfg == NULL || st == NULL || log_line == NULL || cfg->mode == FB_SNAP_MODE_OFF) {
		return false;
	}
	if (v_baseaddr == 0u || (v_baseaddr & 3u) != 0u || depth != 32u ||
	    width == 0u || height == 0u || (uint64_t)rowbytes < (uint64_t)width * 4u) {
		return false;
	}
	if (!smpfix_acquire_once(&st->busy)) {
		return false;
	}
	if (!fb_snap_should_emit(cfg, st, beat, swaps, fb_hash, is_return)) {
		__atomic_store_n(&st->busy, 0u, __ATOMIC_RELEASE);
		return false;
	}

	raw_bytes = cfg->w * cfg->h * 2u;
	b64_len = ((raw_bytes + 2u) / 3u) * 4u;
	chunks = (raw_bytes + FB_SNAP_RAW_CHUNK - 1u) / FB_SNAP_RAW_CHUNK;

	/* Pass 1: Read-only downsampled scan for bbox, color density & header CRC-32. */
	crc = 0xFFFFFFFFu;
	sum.grid_w = cfg->w;
	sum.grid_h = cfg->h;
	sum.raw_bytes = raw_bytes;
	sum.b64_len = b64_len;
	sum.chunks = chunks;
	sum.rgb_nz = 0u;
	sum.color_nz = 0u;
	sum.bbox_x0 = cfg->w;
	sum.bbox_y0 = cfg->h;
	sum.bbox_x1 = 0u;
	sum.bbox_y1 = 0u;

	for (uint32_t gy = 0u; gy < cfg->h; gy++) {
		for (uint32_t gx = 0u; gx < cfg->w; gx++) {
			uint32_t r8 = 0u, g8 = 0u, b8 = 0u;
			uint16_t px565;

			fb_snap_sample_cell(v_baseaddr, width, height, rowbytes,
			    gx, gy, cfg->w, cfg->h, &r8, &g8, &b8);
			if ((r8 | g8 | b8) != 0u) {
				sum.rgb_nz++;
				if (gx < sum.bbox_x0) sum.bbox_x0 = gx;
				if (gy < sum.bbox_y0) sum.bbox_y0 = gy;
				if (gx > sum.bbox_x1) sum.bbox_x1 = gx;
				if (gy > sum.bbox_y1) sum.bbox_y1 = gy;
			}
			if (r8 != g8 || g8 != b8) {
				sum.color_nz++;
			}
			px565 = fb_snap_pack_rgb565(r8, g8, b8);
			crc = fb_snap_crc32_byte(crc, (uint8_t)(px565 & 0xffu));
			crc = fb_snap_crc32_byte(crc, (uint8_t)((px565 >> 8) & 0xffu));
		}
	}
	if (sum.rgb_nz == 0u) {
		sum.bbox_x0 = 0u;
		sum.bbox_y0 = 0u;
		sum.bbox_x1 = 0u;
		sum.bbox_y1 = 0u;
	}
	sum.hdr_crc32 = crc ^ 0xFFFFFFFFu;

	seq = __atomic_fetch_add(&st->seq, 1u, __ATOMIC_ACQ_REL) + 1u;
	(void)snprintf(line, sizeof(line),
	    "VENICE-FBSNAP-HDR: seq=%u beat=%llu swaps=%u ret=%u fb=0x%llx src=%ux%u "
	    "grid=%ux%u fmt=rgb565 raw=%u b64=%u crc32=0x%08x rgb_nz=%u color_nz=%u bbox=%u,%u,%u,%u\n",
	    seq, (unsigned long long)beat, swaps, is_return ? 1u : 0u,
	    (unsigned long long)fb_pa, width, height, cfg->w, cfg->h,
	    raw_bytes, b64_len, sum.hdr_crc32, sum.rgb_nz, sum.color_nz,
	    sum.bbox_x0, sum.bbox_y0, sum.bbox_x1, sum.bbox_y1);
	log_line(line);

	/* Pass 2: Stream Base64 RGB565 chunks; END crc32 always matches streamed bytes. */
	crc = 0xFFFFFFFFu;
	fnv = 2166136261u;
	for (uint32_t gy = 0u; gy < cfg->h; gy++) {
		for (uint32_t gx = 0u; gx < cfg->w; gx++) {
			uint32_t r8 = 0u, g8 = 0u, b8 = 0u;
			uint16_t px565;
			uint8_t lo, hi;

			fb_snap_sample_cell(v_baseaddr, width, height, rowbytes,
			    gx, gy, cfg->w, cfg->h, &r8, &g8, &b8);
			px565 = fb_snap_pack_rgb565(r8, g8, b8);
			lo = (uint8_t)(px565 & 0xffu);
			hi = (uint8_t)((px565 >> 8) & 0xffu);
			raw_chunk[chunk_fill++] = lo;
			raw_chunk[chunk_fill++] = hi;
			crc = fb_snap_crc32_byte(crc, lo);
			crc = fb_snap_crc32_byte(crc, hi);
			fnv = fb_snap_fnv32_byte(fnv, lo);
			fnv = fb_snap_fnv32_byte(fnv, hi);

			if (chunk_fill == FB_SNAP_RAW_CHUNK) {
				(void)fb_snap_b64_encode(raw_chunk, chunk_fill, b64_chunk, sizeof(b64_chunk));
				(void)snprintf(line, sizeof(line),
				    "VENICE-FBSNAP-D: seq=%u off=%u %s\n",
				    seq, raw_off, b64_chunk);
				log_line(line);
				raw_off += (uint32_t)chunk_fill;
				chunk_fill = 0u;
				chunk_idx++;
			}
		}
	}
	if (chunk_fill > 0u) {
		(void)fb_snap_b64_encode(raw_chunk, chunk_fill, b64_chunk, sizeof(b64_chunk));
		(void)snprintf(line, sizeof(line),
		    "VENICE-FBSNAP-D: seq=%u off=%u %s\n",
		    seq, raw_off, b64_chunk);
		log_line(line);
		chunk_idx++;
	}

	sum.end_crc32 = crc ^ 0xFFFFFFFFu;
	sum.fnv32 = fnv;
	sum.torn = (sum.hdr_crc32 != sum.end_crc32);
	(void)snprintf(line, sizeof(line),
	    "VENICE-FBSNAP-END: seq=%u chunks=%u raw=%u crc32=0x%08x fnv32=0x%08x torn=%u\n",
	    seq, chunk_idx, raw_bytes, sum.end_crc32, sum.fnv32, sum.torn ? 1u : 0u);
	log_line(line);

	(void)__atomic_fetch_add(&st->emitted, 1u, __ATOMIC_ACQ_REL);
	st->last_beat = beat;
	st->last_hash = fb_hash;
	st->last_swaps = swaps;
	st->has_baseline = 1u;
	if (is_return) {
		__atomic_store_n(&st->return_sent, 1u, __ATOMIC_RELEASE);
	}
	if (out_summary != NULL) {
		*out_summary = sum;
	}
	__atomic_store_n(&st->busy, 0u, __ATOMIC_RELEASE);
	return true;
}

#endif /* VENICE_FB_SNAP_CORE_H */
