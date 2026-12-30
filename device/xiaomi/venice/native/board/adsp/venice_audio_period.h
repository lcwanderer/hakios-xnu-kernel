/* SPDX-License-Identifier: APSL-2.0 */
#ifndef VENICE_AUDIO_PERIOD_H
#define VENICE_AUDIO_PERIOD_H
#include <stdbool.h>
#include <stdint.h>

/* A live HAL can produce 256 frames every 5.33 ms. Where the 480-frame
 * boundary splits a write, two more writes can be required to fill a
 * period. Flush an incomplete period after one period of no new PCM, with
 * a hard upper bound of two periods since the first fragment. */
struct venice_partial_pcm {
	uint64_t first_us, last_us;
	uint32_t frames;
};

/* Written by the serialized PCM producer. The consumer reads only the two
 * deadlines. R658 fed the ring at roughly 1024 frames per HAL callback,
 * which is longer than both the 10 ms tail timer and two DSP periods. */
struct venice_pcm_cadence {
	uint64_t start_until, tail_until, last_write;
	uint64_t wide_chunks, blocks1024, starts;
	uint32_t max_gap_us;
};

static inline void
venice_pcm_timing(struct venice_pcm_cadence *c, uint32_t chunk, uint32_t queued,
    uint32_t period_frames, uint32_t period_us, uint64_t now)
{
	uint64_t gap = now - c->last_write;
	bool wide_nonint = (chunk > period_frames && chunk % period_frames);
	if (!queued && chunk && chunk % period_frames && period_frames % chunk &&
	    (!c->last_write || gap >= 4u * period_us)) {
		/* Non-integral blocks can alternate between one and two callbacks
		 * per period. For wide blocks (e.g. 1024 frames = 21.33 ms in r660/r993),
		 * hold two periods so the next callback arrives before the DSP drains. */
		uint64_t hold_us = wide_nonint ? (2ull * period_us) : (uint64_t)period_us;
		__atomic_store_n(&c->start_until, now + hold_us, __ATOMIC_RELEASE);
		c->starts++;
	}
	if (wide_nonint) {
		uint64_t span = ((uint64_t)chunk * period_us + period_frames - 1u) / period_frames;
		uint64_t deadline = now + (span < 3u * period_us ? span : 3u * period_us) + period_us;
		if (deadline > __atomic_load_n(&c->tail_until, __ATOMIC_RELAXED)) {
			__atomic_store_n(&c->tail_until, deadline, __ATOMIC_RELEASE);
		}
		if (c->last_write && gap < 10u * period_us && gap > c->max_gap_us) {
			c->max_gap_us = (uint32_t)gap;
		}
		c->wide_chunks++;
		if (chunk == 1024u) c->blocks1024++;
	}
	if (queued + chunk >= 3u * period_frames) {
		__atomic_store_n(&c->start_until, 0ull, __ATOMIC_RELEASE);
	}
	c->last_write = now;
}

static inline uint32_t
venice_partial_wait(struct venice_partial_pcm *pending, const struct venice_pcm_cadence *cadence, uint32_t frames,
    uint32_t period_frames, uint32_t period_us, uint64_t now)
{
	if (!frames || frames >= period_frames) {
		pending->frames = 0u;
		uint64_t start = __atomic_load_n(&cadence->start_until, __ATOMIC_ACQUIRE);
		if (frames && start > now) return (uint32_t)(start - now);
		return 0u;
	}
	if (!pending->frames) {
		pending->first_us = now;
	}
	if (pending->frames != frames) {
		pending->last_us = now;
		pending->frames = frames;
	}
	uint64_t idle = now - pending->last_us;
	uint64_t age = now - pending->first_us;
	uint64_t limit = 2ull * period_us;
	uint64_t tail = __atomic_load_n(&cadence->tail_until, __ATOMIC_ACQUIRE);
	if (tail > now && age < 2u * limit) {
		uint64_t left = 2u * limit - age;
		return (uint32_t)(tail - now < left ? tail - now : left);
	}
	if (idle >= period_us || age >= limit) {
		pending->frames = 0u;
		return 0u;
	}
	return (uint32_t)((period_us - idle < limit - age) ? period_us - idle : limit - age);
}

#define VENICE_ZC_PREROLL_FRAMES        (8u * 480u) /* 3840 frames = 80 ms */
#define VENICE_ZC_PREROLL_MIN_FRAMES    (2u * 480u) /* 960 frames = 20 ms */
#define VENICE_ZC_PREROLL_MAX_FRAMES    (10u * 480u) /* 4800 frames = 100 ms */
#define VENICE_ZC_PREROLL_TIMEOUT_US    120000u     /* 120 ms cap (covers 8x10 ms..10x10 ms fill + jitter) */
#define VENICE_ZC_PARTIAL_TIMEOUT_US    20000u      /* 20 ms wait before EOS fade+zero-pad (2x period; 4x shorter tail than v46 80 ms) */
#define VENICE_ZC_PARTIAL_MAX_AGE_US    (2u * VENICE_ZC_PARTIAL_TIMEOUT_US)
#define VENICE_ZC_MID_PAD_WINDOW_US     100000u     /* 100 ms continuation window */
#define VENICE_ZC_WAIT_WDONE            UINT32_MAX
#define VENICE_EOS_FADE_FRAMES          32u

static inline uint32_t
venice_clamp_preroll_frames(uint32_t raw)
{
	if (raw < VENICE_ZC_PREROLL_MIN_FRAMES) {
		raw = VENICE_ZC_PREROLL_MIN_FRAMES;
	}
	if (raw > VENICE_ZC_PREROLL_MAX_FRAMES) {
		raw = VENICE_ZC_PREROLL_MAX_FRAMES;
	}
	return (raw / 480u) * 480u;
}

struct venice_zc_pacer {
	bool preroll_pending;
	bool preroll_seeded;
	uint64_t preroll_first_us;
	uint64_t preroll_last_us;
	uint32_t preroll_frames;

	uint64_t partial_first_us;
	uint64_t partial_last_us;
	uint32_t partial_frames;
};

static inline void
venice_zc_pacer_clear_partial(struct venice_zc_pacer *p)
{
	p->partial_first_us = 0ULL;
	p->partial_last_us = 0ULL;
	p->partial_frames = 0u;
}

static inline void
venice_zc_pacer_reset(struct venice_zc_pacer *p)
{
	p->preroll_pending = true;
	p->preroll_seeded = false;
	p->preroll_first_us = 0ULL;
	p->preroll_last_us = 0ULL;
	p->preroll_frames = 0u;
	venice_zc_pacer_clear_partial(p);
}

static inline void
venice_zc_pacer_on_idle(struct venice_zc_pacer *p)
{
	venice_zc_pacer_reset(p);
}

/*
 * Pacer for wake-from-idle pre-roll and zero-copy partial-period protection.
 * Returns:
 *   0                 -> ready to submit a period now (if partial, *eos_timeout_out
 *                        is true when wait_us elapsed with no new frames, or stopping=true)
 *   VENICE_ZC_WAIT_WDONE -> partial buffer while DSP still has >= 1 period in flight;
 *                        caller must wait on WDONE rather than zero-padding or idling
 *   1..UINT32_MAX-1   -> sleep this many microseconds waiting for RING_KICK / sink_head
 */
static inline uint32_t
venice_zc_pacer_wait_ex(struct venice_zc_pacer *p, uint32_t buffered_frames,
    bool inflight_empty, bool stopping, uint32_t period_frames,
    uint32_t preroll_frames, uint32_t preroll_wait_us, uint32_t partial_wait_us,
    uint64_t now, bool *eos_timeout_out)
{
	if (eos_timeout_out != NULL) {
		*eos_timeout_out = false;
	}
	if (stopping || buffered_frames == 0u) {
		return 0u;
	}
	if (p->preroll_pending) {
		if (buffered_frames >= preroll_frames) {
			p->preroll_pending = false;
			p->preroll_seeded = false;
			p->preroll_frames = 0u;
			venice_zc_pacer_clear_partial(p);
			return 0u;
		}
		if (p->preroll_frames == 0u) {
			p->preroll_first_us = now;
			p->preroll_last_us = now;
			p->preroll_frames = buffered_frames;
		} else if (p->preroll_frames != buffered_frames) {
			p->preroll_last_us = now;
			p->preroll_frames = buffered_frames;
		}
		uint64_t age = now >= p->preroll_first_us ? (now - p->preroll_first_us) : 0ULL;
		if (age < preroll_wait_us) {
			return (uint32_t)(preroll_wait_us - age);
		}
		p->preroll_pending = false;
		p->preroll_seeded = true;
		p->preroll_frames = 0u;
	}
	if (buffered_frames >= period_frames) {
		p->preroll_seeded = false;
		venice_zc_pacer_clear_partial(p);
		return 0u;
	}
	if (!inflight_empty) {
		p->preroll_seeded = false;
		venice_zc_pacer_clear_partial(p);
		return VENICE_ZC_WAIT_WDONE;
	}
	if (p->partial_frames == 0u) {
		if (p->preroll_seeded) {
			p->partial_first_us = p->preroll_first_us;
			p->partial_last_us = p->preroll_last_us;
			p->preroll_seeded = false;
		} else {
			p->partial_first_us = now;
			p->partial_last_us = now;
		}
		p->partial_frames = buffered_frames;
	} else if (p->partial_frames != buffered_frames) {
		p->partial_last_us = now;
		p->partial_frames = buffered_frames;
	}
	uint64_t idle = now >= p->partial_last_us ? (now - p->partial_last_us) : 0ULL;
	uint64_t age = now >= p->partial_first_us ? (now - p->partial_first_us) : 0ULL;
	uint64_t max_age = 2ull * (uint64_t)partial_wait_us;
	if (idle >= partial_wait_us || age >= max_age) {
		venice_zc_pacer_clear_partial(p);
		if (eos_timeout_out != NULL) {
			*eos_timeout_out = true;
		}
		return 0u;
	}
	uint64_t rem_idle = (uint64_t)partial_wait_us - idle;
	uint64_t rem_age = max_age - age;
	return (uint32_t)(rem_idle < rem_age ? rem_idle : rem_age);
}

static inline uint32_t
venice_zc_pacer_wait(struct venice_zc_pacer *p, uint32_t buffered_frames,
    bool inflight_empty, bool stopping, uint32_t period_frames,
    uint32_t preroll_frames, uint32_t wait_us, uint64_t now, bool *eos_timeout_out)
{
	return venice_zc_pacer_wait_ex(p, buffered_frames, inflight_empty, stopping,
	    period_frames, preroll_frames, wait_us, wait_us, now, eos_timeout_out);
}

#define VENICE_WFM_ZGAP_THRESH_FRAMES   16u        /* >= 0.33 ms consecutive zeros inside active burst */
#define VENICE_WFM_TL_INTERVAL_US       2000000ULL /* 2 s periodic hakios_tl() summary */

struct venice_wfm_stats {
	uint64_t total_frames;
	uint64_t nz_frames[2];
	uint64_t energy_sum[2];
	uint32_t peak[2];
	bool seen_nz;
	uint32_t cur_zero_run;
	uint32_t max_zero_run;
	uint32_t zgap_cnt;
	uint32_t pending_eos_pad_frames;
	uint32_t inflight_min;
	uint32_t inflight_active_min;
	uint32_t inflight_max;
	uint64_t last_report_us;
	uint32_t tl_reports;
};

static inline uint32_t
venice_isqrt64(uint64_t x)
{
	uint64_t res = 0ULL;
	uint64_t bit = 1ULL << 62;
	while (bit > x) {
		bit >>= 2;
	}
	while (bit != 0ULL) {
		if (x >= res + bit) {
			x -= res + bit;
			res = (res >> 1) + bit;
		} else {
			res >>= 1;
		}
		bit >>= 2;
	}
	return (uint32_t)(res > 0xffffffffULL ? 0xffffffffULL : res);
}

static inline void
venice_wfm_stats_reset(struct venice_wfm_stats *w, uint64_t now)
{
	w->total_frames = 0ULL;
	w->nz_frames[0] = 0ULL;
	w->nz_frames[1] = 0ULL;
	w->energy_sum[0] = 0ULL;
	w->energy_sum[1] = 0ULL;
	w->peak[0] = 0u;
	w->peak[1] = 0u;
	w->seen_nz = false;
	w->cur_zero_run = 0u;
	w->max_zero_run = 0u;
	w->zgap_cnt = 0u;
	w->pending_eos_pad_frames = 0u;
	w->inflight_min = 0xffffffffu;
	w->inflight_active_min = 0xffffffffu;
	w->inflight_max = 0u;
	w->last_report_us = now;
	w->tl_reports = 0u;
}

static inline void
venice_wfm_stats_add_zero_run(struct venice_wfm_stats *w, uint32_t n)
{
	if (!w->seen_nz || n == 0u) {
		return;
	}
	uint32_t prev = w->cur_zero_run;
	uint64_t next64 = (uint64_t)prev + (uint64_t)n;
	uint32_t next = next64 > 0xffffffffULL ? 0xffffffffu : (uint32_t)next64;
	w->cur_zero_run = next;
	if (next > w->max_zero_run) {
		w->max_zero_run = next;
	}
	if (prev < VENICE_WFM_ZGAP_THRESH_FRAMES && next >= VENICE_WFM_ZGAP_THRESH_FRAMES) {
		w->zgap_cnt++;
	}
}

static inline void
venice_wfm_stats_record(struct venice_wfm_stats *w, const int16_t *dst, uint32_t take_n,
    uint32_t ch, uint32_t period_frames, bool is_eos_pad)
{
	for (uint32_t i = 0u; i < take_n; i++) {
		int32_t sl = (ch == 1u) ? (int32_t)dst[i] : (int32_t)dst[i * 2u + 0u];
		int32_t sr = (ch == 1u) ? 0 : (int32_t)dst[i * 2u + 1u];
		uint32_t al = (sl < 0) ? (uint32_t)(-sl) : (uint32_t)sl;
		uint32_t ar = (sr < 0) ? (uint32_t)(-sr) : (uint32_t)sr;
		if (al != 0u) {
			w->nz_frames[0]++;
			if (al > w->peak[0]) w->peak[0] = al;
			uint64_t e = (uint64_t)al * (uint64_t)al;
			w->energy_sum[0] = (UINT64_MAX - w->energy_sum[0] < e) ?
			    UINT64_MAX : (w->energy_sum[0] + e);
		}
		if (ar != 0u) {
			w->nz_frames[1]++;
			if (ar > w->peak[1]) w->peak[1] = ar;
			uint64_t e = (uint64_t)ar * (uint64_t)ar;
			w->energy_sum[1] = (UINT64_MAX - w->energy_sum[1] < e) ?
			    UINT64_MAX : (w->energy_sum[1] + e);
		}
		if (al == 0u && ar == 0u) {
			venice_wfm_stats_add_zero_run(w, 1u);
		} else {
			w->seen_nz = true;
			w->cur_zero_run = 0u;
		}
	}
	if (take_n < period_frames) {
		uint32_t pad_n = period_frames - take_n;
		if (is_eos_pad) {
			w->pending_eos_pad_frames = w->seen_nz ? pad_n : 0u;
		} else {
			venice_wfm_stats_add_zero_run(w, pad_n);
		}
	}
	w->total_frames += (take_n < period_frames) ? period_frames : take_n;
}

static inline void
venice_wfm_note_inflight(struct venice_wfm_stats *w, uint32_t inflight,
    bool wfm_primed, bool preroll_filled, uint32_t zc_avail,
    bool eos_draining, bool stopping, uint32_t period_frames)
{
	if (wfm_primed && !eos_draining && !stopping && inflight < w->inflight_min) {
		w->inflight_min = inflight;
	}
	if (preroll_filled && !eos_draining && !stopping &&
	    zc_avail >= period_frames && inflight < w->inflight_active_min) {
		w->inflight_active_min = inflight;
	}
}

/*
 * Pure-integer linear ramp-to-zero EOS fade-out (ZERO FP/SIMD).
 * Fades the final min(take_n, 32) frames of a partial period (0 < take_n < period_frames)
 * down to exact 0 at sample (take_n - 1) so transitioning into zero padding has no DC step pop.
 * Handles both mono (ch == 1) and interleaved stereo (ch == 2) int16_t safely (incl. INT16_MIN).
 */
static inline void
venice_eos_fade_out_i16(int16_t *dst, uint32_t take_n, uint32_t ch, uint32_t period_frames)
{
	if (dst == NULL || take_n == 0u || take_n >= period_frames) {
		return;
	}
	uint32_t nch = (ch == 1u) ? 1u : 2u;
	uint32_t fade_n = take_n < VENICE_EOS_FADE_FRAMES ? take_n : VENICE_EOS_FADE_FRAMES;
	uint32_t start = take_n - fade_n;
	int32_t den = (int32_t)fade_n;
	for (uint32_t k = 0u; k < fade_n; k++) {
		int32_t num = (int32_t)(fade_n - 1u - k);
		uint32_t idx = (start + k) * nch;
		for (uint32_t c = 0u; c < nch; c++) {
			int32_t s = (int32_t)dst[idx + c];
			dst[idx + c] = (int16_t)((s * num) / den);
		}
	}
}

/*
 * Pure-integer stereo-linked piecewise-quadratic soft-knee limiter (ZERO FP/SIMD).
 *   - Linear & bit-exact transparent for |x| <= 20480 (~ -4.08 dBFS)
 *   - C1-smooth quadratic knee over (20480, 36864): y = T + u - (u*u)/32768
 *     (shift >> 15, zero hardware division; 32768 -> 28160 = -1.31 dBFS)
 *   - Hard ceiling at 28672 (~ -1.16 dBFS) for out-of-range inputs
 *   - Stereo-linked gain keeps L/R pan balance exact and preserves odd symmetry
 */
#define VENICE_LIMITER_KNEE             20480u  /* ~ -4.08 dBFS */
#define VENICE_LIMITER_SPAN             8192u   /* 2^13; 4*SPAN = 32768 = 1<<15 */
#define VENICE_LIMITER_CEIL             (VENICE_LIMITER_KNEE + VENICE_LIMITER_SPAN)

static inline uint32_t
venice_soft_knee_mag(uint32_t mag)
{
	if (mag <= VENICE_LIMITER_KNEE) {
		return mag;
	}
	uint32_t u = mag - VENICE_LIMITER_KNEE;
	if (u >= 2u * VENICE_LIMITER_SPAN) {
		return VENICE_LIMITER_CEIL;
	}
	return VENICE_LIMITER_KNEE + u - ((u * u) >> 15);
}

static inline int32_t
venice_apply_gain_q15_sym(int32_t x, uint32_t gain_q15)
{
	uint32_t mag = (x < 0) ? (uint32_t)(0u - (uint32_t)x) : (uint32_t)x;
	uint32_t scaled = (uint32_t)((((uint64_t)mag * (uint64_t)gain_q15) + 16384ULL) >> 15);
	if (scaled > 32767u) {
		scaled = 32767u;
	}
	return (x < 0) ? -(int32_t)scaled : (int32_t)scaled;
}

static inline bool
venice_soft_limit_stereo(int32_t *l_io, int32_t *r_io)
{
	int32_t l = *l_io;
	int32_t r = *r_io;
	uint32_t ml = (l < 0) ? (uint32_t)(0u - (uint32_t)l) : (uint32_t)l;
	uint32_t mr = (r < 0) ? (uint32_t)(0u - (uint32_t)r) : (uint32_t)r;
	uint32_t peak = ml > mr ? ml : mr;
	if (peak <= VENICE_LIMITER_KNEE) {
		return false;
	}
	uint32_t lim_peak = venice_soft_knee_mag(peak);
	uint32_t gain_q15 = (uint32_t)((((uint64_t)lim_peak) << 15) / (uint64_t)peak);
	*l_io = venice_apply_gain_q15_sym(l, gain_q15);
	*r_io = venice_apply_gain_q15_sym(r, gain_q15);
	return true;
}

/*
 * Pure-integer post-volume / post-limiter / post-fade DMA PCM auditor (adsp-v48).
 * Zero FP/SIMD, zero allocations, INT16_MIN-safe int32_t math.
 */
#define VENICE_PCM_AUDIT_STEP_THRESH    8000
#define VENICE_PCM_AUDIT_CLIP_THRESH    32000
#define VENICE_PCM_AUDIT_DROP_THRESH    1000u

enum {
	VENICE_PCM_EV_NONE       = 0u,
	VENICE_PCM_EV_BIG_STEP_L = 1u,
	VENICE_PCM_EV_BIG_STEP_R = 2u,
	VENICE_PCM_EV_ZDROP_L    = 3u,
	VENICE_PCM_EV_ZDROP_R    = 4u,
};

struct venice_pcm_audit {
	int32_t prev_l;
	int32_t prev_r;
	bool have_prev;
	bool drop_armed_l;
	bool drop_armed_r;
	bool prev_nz_period;
	bool ev_logged;
	uint32_t zero_run_l;
	uint32_t zero_run_r;
	uint32_t frame_idx;
	uint32_t max_step_l;
	uint32_t max_step_r;
	uint32_t big_steps;
	uint32_t zero_drops;
	uint32_t clip_cnt;
	uint32_t active_underruns;
	uint32_t first_urun_f;
	uint32_t first_urun_zc;
	uint32_t first_urun_nz;
	uint32_t first_ev_frame;
	uint32_t first_ev_type;
	uint32_t pending_frames; /* retain original event timing without a sample window */
};

static inline void
venice_pcm_audit_reset(struct venice_pcm_audit *a)
{
	a->prev_l = 0;
	a->prev_r = 0;
	a->have_prev = false;
	a->drop_armed_l = false;
	a->drop_armed_r = false;
	a->prev_nz_period = false;
	a->ev_logged = false;
	a->zero_run_l = 0u;
	a->zero_run_r = 0u;
	a->frame_idx = 0u;
	a->max_step_l = 0u;
	a->max_step_r = 0u;
	a->big_steps = 0u;
	a->zero_drops = 0u;
	a->clip_cnt = 0u;
	a->active_underruns = 0u;
	a->first_urun_f = 0u;
	a->first_urun_zc = 0u;
	a->first_urun_nz = 0u;
	a->first_ev_frame = 0u;
	a->first_ev_type = VENICE_PCM_EV_NONE;
	a->pending_frames = 0u;
}

static inline void
venice_pcm_audit_on_idle(struct venice_pcm_audit *a)
{
	a->prev_nz_period = false;
	a->drop_armed_l = false;
	a->drop_armed_r = false;
}

static inline void
venice_pcm_audit_record_ex(struct venice_pcm_audit *a, const int16_t *dst, uint32_t take_n,
    uint32_t ch, uint32_t period_frames, bool eos_timeout, bool stopping,
    uint32_t inflight_pre, bool any_nz, uint32_t zc_staged)
{
	if (a->prev_nz_period && inflight_pre == 0u && !eos_timeout && !stopping) {
		if (a->active_underruns == 0u) {
			a->first_urun_f = a->frame_idx;
			a->first_urun_zc = zc_staged;
			a->first_urun_nz = any_nz ? 1u : 0u;
		}
		if (a->active_underruns < UINT32_MAX) {
			a->active_underruns++;
		}
	}
	a->prev_nz_period = any_nz;

	bool in_eos_fade_period = (take_n > 0u && take_n < period_frames && (eos_timeout || stopping));
	uint32_t fade_n = take_n < VENICE_EOS_FADE_FRAMES ? take_n : VENICE_EOS_FADE_FRAMES;
	uint32_t fade_start = in_eos_fade_period ? (take_n - fade_n) : take_n;

	for (uint32_t i = 0u; i < take_n; i++) {
		int32_t sl = (ch == 1u) ? (int32_t)dst[i] : (int32_t)dst[i * 2u + 0u];
		int32_t sr = (ch == 1u) ? sl : (int32_t)dst[i * 2u + 1u];
		bool in_fade = in_eos_fade_period && (i >= fade_start);

		if (a->pending_frames) --a->pending_frames;

		if (sl >= VENICE_PCM_AUDIT_CLIP_THRESH || sl <= -VENICE_PCM_AUDIT_CLIP_THRESH ||
		    sr >= VENICE_PCM_AUDIT_CLIP_THRESH || sr <= -VENICE_PCM_AUDIT_CLIP_THRESH) {
			if (a->clip_cnt < UINT32_MAX) {
				a->clip_cnt++;
			}
		}

		uint32_t latch_type = VENICE_PCM_EV_NONE;
		if (a->have_prev && !in_fade) {
			if (a->prev_l != 0 || sl != 0) {
				uint32_t dl = (sl >= a->prev_l) ?
				    ((uint32_t)sl - (uint32_t)a->prev_l) :
				    ((uint32_t)a->prev_l - (uint32_t)sl);
				if (dl > a->max_step_l) a->max_step_l = dl;
				if (dl > (uint32_t)VENICE_PCM_AUDIT_STEP_THRESH) {
					if (a->big_steps < UINT32_MAX) a->big_steps++;
					if (a->first_ev_type == VENICE_PCM_EV_NONE && latch_type == VENICE_PCM_EV_NONE) {
						latch_type = VENICE_PCM_EV_BIG_STEP_L;
					}
				}
			}
			if (ch != 1u && (a->prev_r != 0 || sr != 0)) {
				uint32_t dr = (sr >= a->prev_r) ?
				    ((uint32_t)sr - (uint32_t)a->prev_r) :
				    ((uint32_t)a->prev_r - (uint32_t)sr);
				if (dr > a->max_step_r) a->max_step_r = dr;
				if (dr > (uint32_t)VENICE_PCM_AUDIT_STEP_THRESH) {
					if (a->big_steps < UINT32_MAX) a->big_steps++;
					if (a->first_ev_type == VENICE_PCM_EV_NONE && latch_type == VENICE_PCM_EV_NONE) {
						latch_type = VENICE_PCM_EV_BIG_STEP_R;
					}
				}
			}
		}

		if (in_fade) {
			a->drop_armed_l = false;
			a->drop_armed_r = false;
			if (sl == 0) {
				if (a->zero_run_l < UINT32_MAX) a->zero_run_l++;
			} else {
				a->zero_run_l = 0u;
			}
			if (sr == 0) {
				if (a->zero_run_r < UINT32_MAX) a->zero_run_r++;
			} else {
				a->zero_run_r = 0u;
			}
		} else {
			if (sl != 0) {
				uint32_t al = (sl < 0) ? (uint32_t)(0u - (uint32_t)sl) : (uint32_t)sl;
				a->drop_armed_l = (al > VENICE_PCM_AUDIT_DROP_THRESH);
				a->zero_run_l = 0u;
			} else {
				if (a->zero_run_l < UINT32_MAX) a->zero_run_l++;
				if (a->drop_armed_l && a->zero_run_l == 2u) {
					if (a->zero_drops < UINT32_MAX) a->zero_drops++;
					a->drop_armed_l = false;
					if (a->first_ev_type == VENICE_PCM_EV_NONE && latch_type == VENICE_PCM_EV_NONE) {
						latch_type = VENICE_PCM_EV_ZDROP_L;
					}
				}
			}
			if (ch != 1u) {
				if (sr != 0) {
					uint32_t ar = (sr < 0) ? (uint32_t)(0u - (uint32_t)sr) : (uint32_t)sr;
					a->drop_armed_r = (ar > VENICE_PCM_AUDIT_DROP_THRESH);
					a->zero_run_r = 0u;
				} else {
					if (a->zero_run_r < UINT32_MAX) a->zero_run_r++;
					if (a->drop_armed_r && a->zero_run_r == 2u) {
						if (a->zero_drops < UINT32_MAX) a->zero_drops++;
						a->drop_armed_r = false;
						if (a->first_ev_type == VENICE_PCM_EV_NONE && latch_type == VENICE_PCM_EV_NONE) {
							latch_type = VENICE_PCM_EV_ZDROP_R;
						}
					}
				}
			}
		}

		if (latch_type != VENICE_PCM_EV_NONE && a->first_ev_type == VENICE_PCM_EV_NONE) {
			a->first_ev_type = latch_type;
			a->first_ev_frame = a->frame_idx;
			a->pending_frames = 3u;
		}
		a->prev_l = sl;
		a->prev_r = sr;
		a->have_prev = true;
		a->frame_idx++;
	}
}

static inline void
venice_pcm_audit_record(struct venice_pcm_audit *a, const int16_t *dst, uint32_t take_n,
    uint32_t ch, uint32_t period_frames, bool eos_timeout, bool stopping,
    uint32_t inflight_pre, bool any_nz)
{
	venice_pcm_audit_record_ex(a, dst, take_n, ch, period_frames, eos_timeout, stopping,
	    inflight_pre, any_nz, 0u);
}
#endif
