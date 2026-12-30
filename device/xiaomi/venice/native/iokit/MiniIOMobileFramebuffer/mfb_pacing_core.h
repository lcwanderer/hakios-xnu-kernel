/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure-integer 24C69 120Hz ProMotion & VSync pacing helpers for
 * MiniIOMobileFramebuffer (ios-24c69-120fps-pacing-v3).
 *
 * Verified against 24C69 dyld_shared_cache_arm64e disassembly:
 *   1. IOMobileFramebuffer VSync type-5 Mach callback (0x22feed174..0x22feed234)
 *      + QuartzCore VSync callback (0x1843190d4..0x1843193b0):
 *        args[0..1] = VSync sequence seed (x1)
 *        args[2..3] = VSync timestamp in mach_absolute_time ticks (x2)
 *        args[4..5] = VSync refresh period in mach_absolute_time ticks (x3),
 *                     used to compute targetTimestamp = x2 + x3 (0x184319280).
 *   2. QuartzCore IOMFBDisplay::get_heartbeat_period (0x184319a30..0x184319b14)
 *      + update_display_limits (0x184524364..0x1845243ec)
 *      + CAFrameIntervalRangeFromRateRange (0x18432104c..0x1843212c0):
 *        When SupportsPerseus is active on >=120Hz panels, QuartzCore uses a
 *        240Hz (1 / (2 * max_hz) = 4.1667 ms) virtual step quantum so
 *        interval=2 equals 8.3333 ms (120.0 Hz) across both dynamic VRR and
 *        CA_FORCE_120HZ (0x1843eb684: mov w23, #2).
 *   3. IOMobileFramebufferGetSupportedDigitalOutModes (0x22fee97d8)
 *      + QuartzCore mode parser (0x1846e8dac..0x1846edb38):
 *        Requires >1 ColorElements or >1 TimingElements to enter VRR mode
 *        parsing (0x1846e8e48), plus SupportsVariableRefreshRate,
 *        MinimumVariableRefreshRate (16.16 Hz), and MaximumVariableRefreshRate
 *        (16.16 Hz) inside DisplayAttributes (0x1846ed538).
 *   4. IOMobileFramebufferIsMainDisplay (selector 18 @ 0x22febd1bc),
 *      IOMobileFramebufferGetDigitalOutState (selector 25 @ 0x22febc73c),
 *      IOMobileFramebufferGetDisplayArea (selector 29 @ 0x22fee9cd0, 2x f32 mm),
 *      and 12 notification port types 0..11 (0x22fee5ffc: cmp w1, #0xb).
 *   5. Async triple-buffered SWAP_QUEUE=3 state machine decoupling ring-slot
 *      occupancy from presenter show() GPU+TE latency.
 *
 * Strictly safe under -mkernel -mgeneral-regs-only (zero FP/SIMD, zero allocs).
 */
#ifndef VENICE_MFB_PACING_CORE_H
#define VENICE_MFB_PACING_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include "mfb_vrr_core.h"

#define MFB_24C69_NOTIFY_TYPES       16u  /* covers 24C69 types 0..11 (0x22fee5ffc) */
#define MFB_ASYNC_SWAP_QUEUE_CAP     3u   /* triple-buffered swap ring */
#define MFB_DEFAULT_SWAP_QUEUE_DEPTH 3u
#define MFB_BLOCK_DIGITAL_OUT_MODE_V1 0x40u
#define MFB_BLOCK_DIGITAL_OUT_MODE_V2 0x41u

struct mfb_digital_out_state {
	uint32_t display_device;
	uint32_t color_id;
	uint32_t timing_id;
	uint32_t max_color_id;
	uint32_t max_timing_id;
	uint32_t set_dev_count;
	uint32_t set_mode_count;
};

struct mfb_timing_desc_24c69 {
	uint32_t id;
	uint32_t hz;
	uint32_t rate_q16;
	uint32_t score;
	uint32_t is_preferred;
};

struct mfb_color_desc_24c69 {
	uint32_t id;
	uint32_t depth;
	uint32_t pixel_encoding;
	uint32_t colorimetry;
	uint32_t eotf;
	uint32_t dynamic_range;
	uint32_t score;
};

struct mfb_pacing_24c69 {
	struct mfb_vrr_params vrr;
	uint32_t supports_vrr;
	uint32_t refresh_step_interval;
	uint64_t refresh_step_ns;
	uint32_t timing_count;
	struct mfb_timing_desc_24c69 timings[2];
	uint32_t color_count;
	struct mfb_color_desc_24c69 colors[2];
};

static inline void
mfb_pacing_compute_24c69(uint32_t hz, uint32_t raw_vrr, struct mfb_pacing_24c69 * out)
{
	mfb_vrr_compute(hz, raw_vrr, &out->vrr);

	out->supports_vrr = (out->vrr.mode != MFB_VRR_OFF) ? 1u : 0u;
	if (out->supports_vrr && out->vrr.max_hz >= 120u) {
		/*
		 * 24C69 QuartzCore (0x184319adc / 0x184319afc / 0x184319ac4):
		 * ProMotion virtual heartbeat step is 1 / (2 * max_hz) = 1/240 s
		 * (4,166,666 ns = 100,000 ticks @ 24 MHz), making interval=2 equal
		 * 8.3333 ms (120.0 Hz) across both dynamic VRR and CA_FORCE_120HZ.
		 */
		out->refresh_step_interval = out->vrr.min_interval / 2u;
		out->refresh_step_ns = out->vrr.min_ns / 2ULL;
	} else {
		out->refresh_step_interval = 0u;
		out->refresh_step_ns = 0ULL;
	}

	/* Primary preferred timing (e.g. 120 Hz, ID 1) */
	out->timings[0].id = 1u;
	out->timings[0].hz = out->vrr.hz;
	out->timings[0].rate_q16 = out->vrr.hz << 16;
	out->timings[0].score = 20000u;
	out->timings[0].is_preferred = 1u;

	/* There is one actual scan timing. A second fixed timing advertised
	 * at 60Hz was selected on wake even for a fixed 120Hz panel.
	 * The two colors trigger the 24C69 mode parser independently.
	 * Keep the unused array entry zero across calls and keep the ABI. */
	out->timing_count = 1u;
	out->timings[1].id = 0u;
	out->timings[1].hz = 0u;
	out->timings[1].rate_q16 = 0u;
	out->timings[1].score = 0u;
	out->timings[1].is_preferred = 0u;

	/*
	 * Two color modes (8-bit sRGB SDR + 10-bit DisplayP3 SDR) so
	 * IOMobileFramebufferGetSupportedDigitalOutModes (0x22fee97d8) succeeds and
	 * QuartzCore (0x1846e8e48) sees count(ColorElements) == 2 > 1.
	 */
	out->color_count = 2u;
	out->colors[0].id = 1u;
	out->colors[0].depth = 8u;
	out->colors[0].pixel_encoding = 0u; /* RGB 4:4:4 */
	out->colors[0].colorimetry = 1u;    /* sRGB */
	out->colors[0].eotf = 2u;           /* sRGB / SDR gamma */
	out->colors[0].dynamic_range = 0u;  /* SDR */
	out->colors[0].score = 240999u;

	out->colors[1].id = 2u;
	out->colors[1].depth = 10u;
	out->colors[1].pixel_encoding = 0u; /* RGB 4:4:4 */
	out->colors[1].colorimetry = 16u;   /* DisplayP3 */
	out->colors[1].eotf = 2u;           /* SDR gamma */
	out->colors[1].dynamic_range = 0u;  /* SDR */
	out->colors[1].score = 240500u;
}

/*
 * Pack the 6 io_user_reference_t words delivered via OSAsyncReference64 for
 * kFBNotifyVSync (type 5).
 *
 * Verified at IOMobileFramebuffer 0x22feed1e0..0x22feed234 & QuartzCore 0x1843190d4:
 *   x1 (seed)      = args[0] | (args[1] << 32)
 *   x2 (timestamp) = args[2] | (args[3] << 32)
 *   x3 (period)    = args[4] | (args[5] << 32)
 *   targetTimestamp = x2 + x3 (0x184319280)
 */
static inline void
mfb_vsync_pack_24c69(uint64_t vsync_count, uint64_t vsync_abs, uint64_t period_abs,
    bool legacy_darwin16, uint64_t args_out[6])
{
	if (legacy_darwin16) {
		args_out[0] = (uint64_t) (uint32_t) vsync_abs;
		args_out[1] = (uint64_t) (uint32_t) (vsync_abs >> 32);
		args_out[2] = (uint64_t) (uint32_t) vsync_abs;
		args_out[3] = (uint64_t) (uint32_t) (vsync_abs >> 32);
		args_out[4] = (uint64_t) (uint32_t) vsync_count;
		args_out[5] = (uint64_t) (uint32_t) (vsync_count >> 32);
		return;
	}
	args_out[0] = (uint64_t) (uint32_t) vsync_count;
	args_out[1] = (uint64_t) (uint32_t) (vsync_count >> 32);
	args_out[2] = (uint64_t) (uint32_t) vsync_abs;
	args_out[3] = (uint64_t) (uint32_t) (vsync_abs >> 32);
	args_out[4] = (uint64_t) (uint32_t) period_abs;
	args_out[5] = (uint64_t) (uint32_t) (period_abs >> 32);
}

/* Exact userspace unpacking mirror of IOMobileFramebuffer 0x22feed1e0..0x22feed204. */
static inline void
mfb_vsync_unpack_24c69(const uint64_t args_in[6], uint64_t * out_seed,
    uint64_t * out_timestamp, uint64_t * out_period)
{
	if (out_seed != 0) {
		*out_seed = args_in[0] | (args_in[1] << 32);
	}
	if (out_timestamp != 0) {
		*out_timestamp = args_in[2] | (args_in[3] << 32);
	}
	if (out_period != 0) {
		*out_period = args_in[4] | (args_in[5] << 32);
	}
}

/*
 * Pure-integer unsigned Q24.8 -> IEEE-754 binary32 float bit encoder.
 * Zero floating-point types or instructions (safe under -mgeneral-regs-only).
 */
static inline uint32_t
mfb_u32_q8_to_f32_bits(uint32_t val_q8)
{
	uint32_t msb = 0u;
	uint32_t tmp;
	int32_t exp_unbiased;
	uint32_t exp_biased;
	uint32_t sig24;

	if (val_q8 == 0u) {
		return 0u;
	}
	tmp = val_q8;
	while ((tmp >>= 1) != 0u) {
		msb++;
	}
	exp_unbiased = (int32_t) msb - 8;
	exp_biased = (uint32_t) (exp_unbiased + 127);
	if (msb <= 23u) {
		sig24 = val_q8 << (23u - msb);
	} else {
		uint32_t shift = msb - 23u;
		sig24 = (val_q8 + (1u << (shift - 1u))) >> shift;
		if (sig24 >= (1u << 24)) {
			sig24 >>= 1;
			exp_biased++;
		}
	}
	return (exp_biased << 23) | (sig24 & 0x7fffffu);
}

/*
 * Compute physical display width & height in millimeters encoded as two
 * IEEE-754 binary32 words for selector 29 (IOMobileFramebufferGetDisplayArea @
 * 0x22fee9cd0, consumed by QuartzCore 0x1846edee0 via fcvtl v0.2d, v0.2s).
 */
static inline void
mfb_display_area_mm_f32_bits(uint32_t width_px, uint32_t height_px, uint32_t dpi,
    uint32_t * out_width_f32_bits, uint32_t * out_height_f32_bits)
{
	uint32_t eff_dpi = (dpi >= 50u && dpi <= 1200u) ? dpi : 458u;
	uint64_t denom = (uint64_t) eff_dpi * 10ULL;
	/* mm in Q24.8 = px * 25.4 * 256 = (px * 254 * 256) / (dpi * 10) */
	uint32_t w_q8 = (uint32_t) (((uint64_t) width_px * 254ULL * 256ULL + denom / 2ULL) / denom);
	uint32_t h_q8 = (uint32_t) (((uint64_t) height_px * 254ULL * 256ULL + denom / 2ULL) / denom);

	if (out_width_f32_bits != 0) {
		*out_width_f32_bits = mfb_u32_q8_to_f32_bits(w_q8);
	}
	if (out_height_f32_bits != 0) {
		*out_height_f32_bits = mfb_u32_q8_to_f32_bits(h_q8);
	}
}

/*
 * Async pipelined SWAP_QUEUE state machine.
 *
 * Decouples ring-slot occupancy (`waiting`) from active presenter scanout
 * (`in_show`), allowing `backboardd` to enqueue frame N+1 (and N+2 when
 * max_inflight == 3) while presenter() overlaps GPU fence wait + TE/HFI commit
 * for frame N.
 */
struct mfb_async_queue {
	uint32_t first;
	uint32_t waiting;
	uint32_t in_show;
};

static inline void
mfb_async_queue_init(struct mfb_async_queue * q)
{
	q->first = 0u;
	q->waiting = 0u;
	q->in_show = 0u;
}

static inline uint32_t
mfb_async_queue_inflight(const struct mfb_async_queue * q)
{
	return q->waiting + q->in_show;
}

static inline bool
mfb_async_queue_can_push(const struct mfb_async_queue * q, uint32_t ring_cap, uint32_t max_inflight)
{
	uint32_t eff_max = (max_inflight >= 1u) ? max_inflight : 1u;
	return (q->waiting < ring_cap) && ((q->waiting + q->in_show) < eff_max);
}

static inline uint32_t
mfb_async_queue_push_slot(const struct mfb_async_queue * q, uint32_t ring_cap)
{
	return (q->first + q->waiting) % ring_cap;
}

static inline void
mfb_async_queue_commit_push(struct mfb_async_queue * q)
{
	q->waiting++;
}

static inline uint32_t
mfb_async_queue_pop_for_show(struct mfb_async_queue * q, uint32_t ring_cap)
{
	uint32_t slot = q->first;
	q->first = (q->first + 1u) % ring_cap;
	if (q->waiting > 0u) {
		q->waiting--;
	}
	q->in_show++;
	return slot;
}

static inline void
mfb_async_queue_finish_show(struct mfb_async_queue * q)
{
	if (q->in_show > 0u) {
		q->in_show--;
	}
}

static inline void
mfb_digital_out_init(struct mfb_digital_out_state * st, const struct mfb_pacing_24c69 * pacing)
{
	st->display_device = 0u;
	st->color_id = pacing->color_count > 0u ? pacing->colors[0].id : 1u;
	st->timing_id = pacing->timing_count > 0u ? pacing->timings[0].id : 1u;
	st->max_color_id = pacing->color_count;
	st->max_timing_id = pacing->timing_count;
	st->set_dev_count = 0u;
	st->set_mode_count = 0u;
}

static inline void
mfb_digital_out_set_device(struct mfb_digital_out_state * st, uint32_t dev)
{
	st->display_device = dev;
	st->set_dev_count++;
}

static inline bool
mfb_digital_out_set_mode(struct mfb_digital_out_state * st, uint32_t color_id, uint32_t timing_id)
{
	if (color_id == 0u || color_id > st->max_color_id || timing_id == 0u || timing_id > st->max_timing_id) {
		return false;
	}
	st->color_id = color_id;
	st->timing_id = timing_id;
	st->set_mode_count++;
	return true;
}

static inline bool
mfb_digital_out_pack_block(const struct mfb_digital_out_state * st, uint64_t block_id,
    uint8_t * out, uint32_t out_size)
{
	if ((block_id != MFB_BLOCK_DIGITAL_OUT_MODE_V1 && block_id != MFB_BLOCK_DIGITAL_OUT_MODE_V2) ||
	    out == 0 || out_size < 12u) {
		return false;
	}
	out[4] = (uint8_t) (st->color_id & 0xffu);
	out[5] = (uint8_t) ((st->color_id >> 8) & 0xffu);
	out[6] = (uint8_t) ((st->color_id >> 16) & 0xffu);
	out[7] = (uint8_t) ((st->color_id >> 24) & 0xffu);
	out[8] = (uint8_t) (st->timing_id & 0xffu);
	out[9] = (uint8_t) ((st->timing_id >> 8) & 0xffu);
	out[10] = (uint8_t) ((st->timing_id >> 16) & 0xffu);
	out[11] = (uint8_t) ((st->timing_id >> 24) & 0xffu);
	return true;
}

#endif /* VENICE_MFB_PACING_CORE_H */
