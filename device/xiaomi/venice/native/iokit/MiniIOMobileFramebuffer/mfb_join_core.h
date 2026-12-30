/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Only the already captured RGB565 status-area tile. No pixel memory mapping,
 * waits, frame retention, or additional pixel reads from the scanout target. */
#ifndef VENICE_MFB_JOIN_CORE_H
#define VENICE_MFB_JOIN_CORE_H
#include "mfb_snap_core.h"
#include "minisurf_sync_abi.h"

/* Upper bounds including newline, excluding the NUL, even with UINT32_MAX
 * for booleans and counts and UINT64_MAX for uptime. */
#define MFB_JOIN_MAX_CHARS 137u
#define MFB_ROI_MAX_CHARS   96u
#if MFB_JOIN_MAX_CHARS >= MFB_SNAP_HDR_LINE_CAP || MFB_ROI_MAX_CHARS >= MFB_SNAP_HDR_LINE_CAP
#error "scanout summary exceeds the existing line buffer"
#endif

struct mfb_join_token {
	uint32_t sid, submitted, pending, fence, drawn;
	uint64_t submitted64, pending64;
	bool valid;
};

static inline void
mfb_join_read(void * shared, uint32_t sid, const volatile uint32_t * drawn,
    volatile struct mfb_join_token * t)
{
	const struct minisurf_sync * sync = minisurf_sync_from_shared(shared);
	if (sid == 0u || drawn == NULL || !minisurf_sync_valid(sync)) {
		/* Explicit scalar stores keep this kernel-only record free of SIMD. */
		t->sid = sid;
		t->submitted = 0u;
		t->pending = 0u;
		t->fence = 0u;
		t->drawn = 0u;
		t->submitted64 = 0u;
		t->pending64 = 0u;
		t->valid = false;
		return;
	}
	t->sid = sid;
	t->drawn = __atomic_load_n(drawn, __ATOMIC_ACQUIRE);
	t->fence = __atomic_load_n(&sync->lastSubmitFence, __ATOMIC_ACQUIRE);
	t->submitted = __atomic_load_n(&sync->submittedWriteSeq, __ATOMIC_ACQUIRE);
	t->pending = __atomic_load_n(&sync->pendingWriteSeq, __ATOMIC_ACQUIRE);
	t->submitted64 = __atomic_load_n(&sync->submittedWriteSeq64, __ATOMIC_ACQUIRE);
	t->pending64 = __atomic_load_n(&sync->pendingWriteSeq64, __ATOMIC_ACQUIRE);
	t->valid = t->drawn != 0u && t->drawn == t->fence && t->fence == t->submitted &&
	    __atomic_load_n(drawn, __ATOMIC_ACQUIRE) == t->drawn && minisurf_sync_valid(sync);
}

static inline bool
mfb_join_stable(const struct mfb_join_token * a, const struct mfb_join_token * b)
{
	/* pending counts writes on this surface. BoardGPU supplies a global fence
	 * for submitted. Compare each with its own prior value only. */
	return a->valid && b->valid && a->sid == b->sid && a->drawn == b->drawn &&
	    a->fence == b->fence && a->submitted == b->submitted && a->pending == b->pending &&
	    a->submitted64 == b->submitted64 && a->pending64 == b->pending64;
}

static inline bool
mfb_join_eligible(uint32_t seq, uint32_t w, uint32_t h, uint32_t cx, uint32_t cy)
{
	return seq >= 101u && seq <= 103u && w == 1206u && h == 2622u &&
	    cx <= 471u && cy <= 9u && 521u - cx <= MFB_SNAP_CROP_W &&
	    107u - cy <= MFB_SNAP_CROP_H;
}

struct mfb_join_roi {
	uint32_t crc32, dark, errors;
};

static inline bool
mfb_join_score(const uint8_t * crop, size_t length, uint32_t cx, uint32_t cy,
    struct mfb_join_roi * out)
{
	if (crop == NULL || out == NULL || length != MFB_SNAP_CROP_RAW_BYTES ||
	    cx > 471u || cy > 9u || 521u - cx > MFB_SNAP_CROP_W || 107u - cy > MFB_SNAP_CROP_H) {
		return false;
	}
	uint32_t crc = 0xffffffffu, dark = 0u, errors = 0u;
	for (uint32_t y = 9u; y < 107u; ++y) {
		const size_t off = ((size_t)(y - cy) * MFB_SNAP_CROP_W + (471u - cx)) * 2u;
		const uint8_t * row = crop + off;
		const uint32_t top = (y | 1u) - 9u, bottom = y >= 106u ? 0u : 106u - (y | 1u);
		const uint32_t span = top < bottom ? top : bottom;
		for (uint32_t x = 471u; x < 521u; ++x) {
			const uint32_t i = 2u * (x - 471u);
			crc = mfb_snap_crc32_byte(crc, row[i]);
			crc = mfb_snap_crc32_byte(crc, row[i + 1u]);
			/* Red bit 7 survives RGB565 quantization exactly. */
			const bool low = (row[i + 1u] & 0x80u) == 0u;
			dark += low;
			errors += low != (((x | 1u) - 471u) < span);
		}
	}
	out->crc32 = crc ^ 0xffffffffu;
	out->dark = dark;
	out->errors = errors;
	return true;
}

static inline int
mfb_join_format(char * dst, size_t cap, uint32_t seq, const struct mfb_join_token * t, uint32_t stable)
{
	return snprintf(dst, cap,
	    "VENICE-FBJOIN: seq=%u sid=%u submitted=%u pending=%u fence=%u drawn=%u stable=%u\n",
	    seq, t->sid, t->submitted, t->pending, t->fence, t->drawn, stable);
}

static inline int
mfb_roi_format(char * dst, size_t cap, uint32_t seq, uint64_t ms, const struct mfb_join_roi * r)
{
	return snprintf(dst, cap, "VENICE-FBROI: seq=%u ms=%llu crc32=0x%08x d=%u x=%u\n",
	    seq, (unsigned long long)ms, r->crc32, r->dark, r->errors);
}
#endif
