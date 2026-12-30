/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * No asynchronous queue. A single captured frame owns gMfbSnapBusy until
 * the presenter finishes serializing the existing two bounded buffers. */
#ifndef VENICE_MFB_FROZEN_CORE_H
#define VENICE_MFB_FROZEN_CORE_H
#include "mfb_join_core.h"

struct mfb_snap_frozen {
	struct mfb_snap_summary overview, crop;
	struct mfb_join_token before;
	uint64_t address, crop_ns, capture_us;
	uint32_t seq, beat, flips, width, height, cx, cy;
	bool has_crop, has_join, stable, submitted;
};

static inline void
mfb_snap_emit_frozen(const struct mfb_snap_frozen * s,
    const uint8_t * overview, const uint8_t * crop, char * line, size_t cap,
    char * b64, size_t b64_cap, void (*emit)(const char *, void *), void * ctx)
{
	/* The caller still owns both snapshot buffers. No IOSurface is retained
	 * by this record, and nothing here dereferences the scanout address. */
	mfb_snap_emit_buffer(s->seq, s->beat, s->flips, s->address, s->width, s->height,
	    overview, &s->overview, line, cap, b64, b64_cap, emit, ctx);
	if (!s->has_crop) {
		return;
	}
	const uint32_t cseq = MFB_SNAP_CROP_SEQ_BASE + s->seq;
	if (s->has_join) {
		struct mfb_join_roi score;
		if (mfb_join_score(crop, MFB_SNAP_CROP_RAW_BYTES, s->cx, s->cy, &score)) {
			(void)mfb_join_format(line, cap, cseq, &s->before, s->stable ? 1u : 0u);
			emit(line, ctx);
			(void)mfb_roi_format(line, cap, cseq, s->crop_ns / 1000000ULL, &score);
			emit(line, ctx);
		}
	}
	(void)mfb_snap_format_crop(line, cap, cseq, s->cx, s->cy,
	    MFB_SNAP_CROP_W, MFB_SNAP_CROP_H, s->width, s->height, s->address);
	emit(line, ctx);
	mfb_snap_emit_buffer_ex(cseq, s->beat, s->flips, 0ULL, MFB_SNAP_CROP_W,
	    MFB_SNAP_CROP_H, MFB_SNAP_CROP_W, MFB_SNAP_CROP_H, crop,
	    MFB_SNAP_CROP_RAW_BYTES, MFB_SNAP_CROP_B64_LEN, &s->crop,
	    line, cap, b64, b64_cap, emit, ctx);
}
#endif
