/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Shared ABI & pure-C bounds/clamping helper for full-resolution framebuffer
 * band capture (mfb-swap47 -> loader_return_v9 -> hakios-netctl).
 *
 * Safe under -mgeneral-regs-only (zero FP/SIMD instructions, zero heap allocs).
 */
#ifndef HAKIOS_MFB_CAPTURE_H
#define HAKIOS_MFB_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

#define HAKIOS_FB_BAND_MAX_ROWS 256u

struct hakios_fb_band_req {
	uint32_t y_start;    /* input: first row to copy */
	uint32_t rows;       /* input: requested rows (1..256) */
	uint32_t x_start;    /* input: first column (0 for full width) */
	uint32_t cols;       /* input: requested cols (0 => full width) */
	uint32_t out_w;      /* output: full framebuffer width (e.g. 1206) */
	uint32_t out_h;      /* output: full framebuffer height (e.g. 2622) */
	uint32_t out_stride; /* output: bytes per copied row (cols * 4) */
	uint32_t out_rows;   /* output: actual rows copied */
	uint32_t out_sid;    /* output: MiniIOSurface ID (0 if flip buffer) */
	uint32_t out_swaps;  /* output: total swap count */
	uint64_t out_phys;   /* output: scanout physical address */
	uint64_t dst_uaddr;  /* input: userland BGRA8888 dst buffer */
};

static inline bool
hakios_fb_band_validate_req(const struct hakios_fb_band_req *req)
{
	if (req == 0 || req->dst_uaddr == 0 || req->rows == 0 || req->rows > HAKIOS_FB_BAND_MAX_ROWS) {
		return false;
	}
	return true;
}

static inline bool
hakios_fb_band_validate_src(uint32_t w, uint32_t h, uint32_t bytes_per_row,
    uint64_t offset, uint64_t alloc_size)
{
	if (w == 0 || h == 0 || (uint64_t)bytes_per_row < (uint64_t)w * 4ULL) {
		return false;
	}
	if (offset >= alloc_size) {
		return false;
	}
	if ((uint64_t)bytes_per_row * (uint64_t)h > alloc_size - offset) {
		return false;
	}
	return true;
}

static inline bool
hakios_fb_band_resolve_roi(const struct hakios_fb_band_req *req, uint32_t w, uint32_t h,
    uint32_t *out_cols, uint32_t *out_rows)
{
	uint32_t cols;
	uint32_t rem_rows;
	uint64_t total_bytes;

	if (req == 0 || out_cols == 0 || out_rows == 0 || w == 0 || h == 0) {
		return false;
	}
	if (req->x_start >= w || req->y_start >= h) {
		return false;
	}
	cols = (req->cols == 0) ? (w - req->x_start) : req->cols;
	if (cols == 0 || cols > w - req->x_start) {
		return false;
	}
	rem_rows = h - req->y_start;
	*out_cols = cols;
	*out_rows = (req->rows < rem_rows) ? req->rows : rem_rows;
	total_bytes = (uint64_t)(*out_rows) * (uint64_t)cols * 4ULL;
	if (req->dst_uaddr + total_bytes < req->dst_uaddr) {
		return false;
	}
	return true;
}

static inline void
hakios_fb_inval_poc_range(const void *ptr, uint64_t len)
{
#ifdef KERNEL
	uintptr_t start = (uintptr_t)ptr & ~(uintptr_t)63u;
	uintptr_t end = (uintptr_t)ptr + (uintptr_t)len;
	if (len == 0 || end < (uintptr_t)ptr) {
		return;
	}
	for (uintptr_t line = start; line < end; line += 64u) {
		__asm__ volatile ("dc civac, %0" : : "r" (line) : "memory");
	}
	__asm__ volatile ("dsb sy" : : : "memory");
#else
	(void)ptr;
	(void)len;
#endif
}

#endif /* HAKIOS_MFB_CAPTURE_H */
