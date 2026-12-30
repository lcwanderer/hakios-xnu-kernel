/* SPDX-License-Identifier: APSL-2.0 */
/*
 * mfb_backlight_core.h — Pure integer brightness & display power-state logic
 * for MiniIOMobileFramebuffer (mfb-swap39, Row 1111).
 *
 * Zero floating point and zero kernel-header dependencies so the exact same
 * header is compiled into both MiniIOMobileFramebuffer.cpo and host -O2 /
 * ASan+UBSan unit tests.
 *
 * Matches platform/venice-defaults-v2/backlight/src/board/backlight_core.h
 * (gamma 2.2 LUT, 0..1000 slider level, DCS 0x51 packet framing) and
 * drivers/xnu-venice-disp-vsync-v2/src/venice_hfi_disp.h (BL_MIN=7, BL_MAX=16383).
 */
#ifndef HAKIOS_MFB_BACKLIGHT_CORE_H
#define HAKIOS_MFB_BACKLIGHT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MFB_BL_LEVEL_MAX            1000u
#define MFB_BL_DIMMED_MAX           150u    /* Matches backlight.c BL_DIMMED_MAX */
#define MFB_BL_Q16_ONE              65536u
#define MFB_BL_COMP_MIN_Q16         0u
#define MFB_BL_COMP_DEFAULT_Q16     65536u  /* 1.0x */
#define MFB_BL_COMP_MAX_Q16         131072u /* 2.0x */

#define MFB_BL_DEFAULT_RAW_MIN      7u      /* VENICE_DISP_BL_MIN */
#define MFB_BL_DEFAULT_RAW_MAX      4095u   /* backlight.c BL_HFI_MAX */
#define MFB_BL_HARD_RAW_MAX         16383u  /* VENICE_DISP_BL_MAX */
#define MFB_BL_DCS_8BIT_MAX         255u

#define MFB_DCS_SET_BRIGHTNESS      0x51u
#define MFB_DSI_DT_SHORT_WRITE_1    0x15u
#define MFB_DSI_DT_LONG_WRITE       0x39u
#define MFB_DSI_CMD_LAST            0x80u
#define MFB_DSI_CMD_LONG            0x40u

/* Matches hw.backlight.power and IOMFBDisplayPowerState */
enum mfb_display_power_state {
	MFB_PWR_OFF    = 0u,
	MFB_PWR_ON     = 1u,
	MFB_PWR_DIMMED = 2u,
};

/* (i / 16) ^ 2.2 in 65536ths, identical to backlight_core.h */
static const uint32_t mfb_bl_gamma_table[17] = {
	0u, 147u, 676u, 1648u, 3104u, 5072u, 7574u, 10632u,
	14263u, 18482u, 23303u, 28739u, 34802u, 41503u, 48853u, 56860u, 65535u,
};

static inline uint32_t
mfb_bl_clamp_level(uint32_t level)
{
	return level > MFB_BL_LEVEL_MAX ? MFB_BL_LEVEL_MAX : level;
}

static inline uint32_t
mfb_bl_clamp_comp_q16(uint32_t comp_q16)
{
	return comp_q16 > MFB_BL_COMP_MAX_Q16 ? MFB_BL_COMP_MAX_Q16 : comp_q16;
}

static inline uint32_t
mfb_bl_normalize_power(uint64_t req)
{
	return req > 2ull ? MFB_PWR_ON : (uint32_t)req;
}

/* Unit Q16 [0..65536] (representing 0.0..1.0) -> slider level [0..1000] */
static inline uint32_t
mfb_bl_q16_to_level(uint32_t q16)
{
	if (q16 >= MFB_BL_Q16_ONE) {
		return MFB_BL_LEVEL_MAX;
	}
	return (uint32_t)(((uint64_t)q16 * MFB_BL_LEVEL_MAX + (MFB_BL_Q16_ONE / 2u)) / MFB_BL_Q16_ONE);
}

/* Slider level [0..1000] -> unit Q16 [0..65536] */
static inline uint32_t
mfb_bl_level_to_q16(uint32_t level)
{
	if (level >= MFB_BL_LEVEL_MAX) {
		return MFB_BL_Q16_ONE;
	}
	return (uint32_t)(((uint64_t)level * MFB_BL_Q16_ONE + (MFB_BL_LEVEL_MAX / 2u)) / MFB_BL_LEVEL_MAX);
}

/* Perceptual level [0..1000] -> linear light Q16 [0..65535] (level ^ 2.2) */
static inline uint32_t
mfb_bl_light_q16(uint32_t level)
{
	uint32_t at, i, part;

	if (level >= MFB_BL_LEVEL_MAX) {
		return mfb_bl_gamma_table[16];
	}
	at = (level * 16u * 256u) / MFB_BL_LEVEL_MAX;
	i = at >> 8;
	part = at & 255u;
	return mfb_bl_gamma_table[i] +
	    (uint32_t)(((uint64_t)(mfb_bl_gamma_table[i + 1u] - mfb_bl_gamma_table[i]) * part) >> 8);
}

/* Slider level [0..1000] -> panel DCS 0x51 / HFI DBV raw [raw_min..raw_max] */
static inline uint32_t
mfb_bl_level_to_raw(uint32_t level, uint32_t raw_min, uint32_t raw_max)
{
	if (raw_max <= raw_min) {
		return raw_min;
	}
	level = mfb_bl_clamp_level(level);
	return raw_min +
	    (uint32_t)(((uint64_t)(raw_max - raw_min) * mfb_bl_light_q16(level) + 32767u) / 65535u);
}

/* Inverse mapping: panel raw DBV -> nearest slider level [0..1000] (monotonic) */
static inline uint32_t
mfb_bl_raw_to_level(uint32_t raw, uint32_t raw_min, uint32_t raw_max)
{
	uint32_t lo = 0u, hi = MFB_BL_LEVEL_MAX;

	if (raw_max <= raw_min || raw <= raw_min) {
		return 0u;
	}
	if (raw >= raw_max) {
		return MFB_BL_LEVEL_MAX;
	}
	while (lo + 1u < hi) {
		uint32_t mid = lo + ((hi - lo) >> 1);
		uint32_t r = mfb_bl_level_to_raw(mid, raw_min, raw_max);
		if (r <= raw) {
			lo = mid;
		} else {
			hi = mid;
		}
	}
	{
		uint32_t r_lo = mfb_bl_level_to_raw(lo, raw_min, raw_max);
		uint32_t r_hi = mfb_bl_level_to_raw(hi, raw_min, raw_max);
		uint32_t d_lo = raw >= r_lo ? raw - r_lo : r_lo - raw;
		uint32_t d_hi = r_hi >= raw ? r_hi - raw : raw - r_hi;
		return d_hi < d_lo ? hi : lo;
	}
}

/* Apply IOMFBBrightnessCompensation (Q16, default 1.0x = 65536), clamped to 0..1000 */
static inline uint32_t
mfb_bl_apply_compensation(uint32_t level, uint32_t comp_q16)
{
	uint64_t scaled;

	level = mfb_bl_clamp_level(level);
	comp_q16 = mfb_bl_clamp_comp_q16(comp_q16);
	scaled = ((uint64_t)level * comp_q16 + (MFB_BL_Q16_ONE / 2u)) / MFB_BL_Q16_ONE;
	return scaled > MFB_BL_LEVEL_MAX ? MFB_BL_LEVEL_MAX : (uint32_t)scaled;
}

/* Compute effective display level considering power state, compensation, and thermal cap */
static inline uint32_t
mfb_bl_effective_level(uint32_t user_level, uint32_t power_state, uint32_t comp_q16, uint32_t thermal_cap)
{
	uint32_t goal;

	if (power_state == MFB_PWR_OFF) {
		return 0u;
	}
	goal = mfb_bl_apply_compensation(user_level, comp_q16);
	if (power_state == MFB_PWR_DIMMED && goal > MFB_BL_DIMMED_MAX) {
		goal = MFB_BL_DIMMED_MAX;
	}
	thermal_cap = mfb_bl_clamp_level(thermal_cap);
	if (goal > thermal_cap) {
		goal = thermal_cap;
	}
	return goal;
}

/* Compute panel raw value from effective state (0 when OFF) */
static inline uint32_t
mfb_bl_effective_raw(uint32_t user_level, uint32_t power_state, uint32_t comp_q16,
    uint32_t thermal_cap, uint32_t raw_min, uint32_t raw_max)
{
	if (power_state == MFB_PWR_OFF) {
		return 0u;
	}
	return mfb_bl_level_to_raw(
	    mfb_bl_effective_level(user_level, power_state, comp_q16, thermal_cap),
	    raw_min, raw_max);
}

/* MIPI DCS set_display_brightness (0x51) framing (identical to backlight_core.h) */
static inline unsigned
mfb_bl_encode_dcs51(uint32_t raw, unsigned bytes, bool little_endian, unsigned channel,
    uint32_t words[4], uint32_t *length_out)
{
	uint8_t b[16];
	unsigned length, n;

	if (words == NULL || length_out == NULL) {
		return 0u;
	}
	for (unsigned i = 0; i < sizeof(b); i++) {
		b[i] = 0xffu;
	}
	channel &= 3u;
	if (bytes == 1u) {
		b[0] = (uint8_t)MFB_DCS_SET_BRIGHTNESS;
		b[1] = (uint8_t)(raw > MFB_BL_DCS_8BIT_MAX ? MFB_BL_DCS_8BIT_MAX : raw);
		b[2] = (uint8_t)((channel << 6) | MFB_DSI_DT_SHORT_WRITE_1);
		b[3] = (uint8_t)MFB_DSI_CMD_LAST;
		length = 4u;
	} else if (bytes == 2u) {
		raw = raw > 0xffffu ? 0xffffu : raw;
		b[0] = 3u;
		b[1] = 0u;
		b[2] = (uint8_t)((channel << 6) | MFB_DSI_DT_LONG_WRITE);
		b[3] = (uint8_t)(MFB_DSI_CMD_LAST | MFB_DSI_CMD_LONG);
		b[4] = (uint8_t)MFB_DCS_SET_BRIGHTNESS;
		b[5] = (uint8_t)(little_endian ? (raw & 0xffu) : (raw >> 8));
		b[6] = (uint8_t)(little_endian ? (raw >> 8) : (raw & 0xffu));
		length = 7u;
	} else {
		return 0u;
	}
	n = (length + 3u) / 4u;
	*length_out = n * 4u;
	for (unsigned i = 0; i < n; i++) {
		words[i] = (uint32_t)b[4u * i] |
		    ((uint32_t)b[4u * i + 1u] << 8) |
		    ((uint32_t)b[4u * i + 2u] << 16) |
		    ((uint32_t)b[4u * i + 3u] << 24);
	}
	if ((n & 1u) != 0u) {
		words[n++] = 0u;
	}
	return n;
}

struct mfb_bl_state {
	uint32_t user_level;        /* 0..1000 */
	uint32_t effective_level;   /* 0..1000 after power/comp/thermal */
	uint32_t raw;               /* 0 when off, else raw_min..raw_max */
	uint32_t comp_q16;          /* IOMFBBrightnessCompensation (Q16) */
	uint32_t thermal_cap;       /* 0..1000 */
	uint32_t raw_min;
	uint32_t raw_max;
	uint32_t power_state;       /* committed IOMFBDisplayPowerState */
	uint32_t target_power_state;/* latest requested state */
	bool     pending_power_change;
	uint64_t transition_seq;
	uint64_t completed_seq;
	uint32_t power_transitions;
	uint32_t brightness_writes;
	uint32_t completions_sent;
};

static inline void
mfb_bl_recompute(struct mfb_bl_state *st)
{
	st->effective_level = mfb_bl_effective_level(
	    st->user_level, st->power_state, st->comp_q16, st->thermal_cap);
	st->raw = mfb_bl_effective_raw(
	    st->user_level, st->power_state, st->comp_q16, st->thermal_cap,
	    st->raw_min, st->raw_max);
}

static inline void
mfb_bl_init(struct mfb_bl_state *st, uint32_t raw_min, uint32_t raw_max, uint32_t initial_level)
{
	if (raw_max > MFB_BL_HARD_RAW_MAX) {
		raw_max = MFB_BL_HARD_RAW_MAX;
	}
	if (raw_min > raw_max) {
		raw_min = raw_max;
	}
	st->user_level = mfb_bl_clamp_level(initial_level);
	st->comp_q16 = MFB_BL_COMP_DEFAULT_Q16;
	st->thermal_cap = MFB_BL_LEVEL_MAX;
	st->raw_min = raw_min;
	st->raw_max = raw_max;
	st->power_state = MFB_PWR_ON;
	st->target_power_state = MFB_PWR_ON;
	st->pending_power_change = false;
	st->transition_seq = 0ull;
	st->completed_seq = 0ull;
	st->power_transitions = 0u;
	st->brightness_writes = 0u;
	st->completions_sent = 0u;
	mfb_bl_recompute(st);
}

static inline void
mfb_bl_set_level(struct mfb_bl_state *st, uint32_t level, uint32_t *out_raw, bool *out_changed)
{
	uint32_t prev_level = st->user_level;
	uint32_t prev_raw = st->raw;

	st->user_level = mfb_bl_clamp_level(level);
	st->brightness_writes++;
	mfb_bl_recompute(st);
	if (out_raw != NULL) {
		*out_raw = st->raw;
	}
	if (out_changed != NULL) {
		*out_changed = (st->user_level != prev_level) || (st->raw != prev_raw);
	}
}

static inline void
mfb_bl_set_q16(struct mfb_bl_state *st, uint32_t q16, uint32_t *out_raw, bool *out_changed)
{
	mfb_bl_set_level(st, mfb_bl_q16_to_level(q16), out_raw, out_changed);
}

static inline void
mfb_bl_set_raw(struct mfb_bl_state *st, uint32_t raw, uint32_t *out_level, bool *out_changed)
{
	uint32_t level = mfb_bl_raw_to_level(raw, st->raw_min, st->raw_max);

	mfb_bl_set_level(st, level, NULL, out_changed);
	if (out_level != NULL) {
		*out_level = st->user_level;
	}
}

static inline void
mfb_bl_set_compensation(struct mfb_bl_state *st, uint32_t comp_q16, uint32_t *out_raw, bool *out_changed)
{
	uint32_t prev_comp = st->comp_q16;
	uint32_t prev_raw = st->raw;

	st->comp_q16 = mfb_bl_clamp_comp_q16(comp_q16);
	mfb_bl_recompute(st);
	if (out_raw != NULL) {
		*out_raw = st->raw;
	}
	if (out_changed != NULL) {
		*out_changed = (st->comp_q16 != prev_comp) || (st->raw != prev_raw);
	}
}

static inline void
mfb_bl_set_thermal_cap(struct mfb_bl_state *st, uint32_t cap, uint32_t *out_raw, bool *out_changed)
{
	uint32_t prev_raw = st->raw;

	st->thermal_cap = mfb_bl_clamp_level(cap);
	mfb_bl_recompute(st);
	if (out_raw != NULL) {
		*out_raw = st->raw;
	}
	if (out_changed != NULL) {
		*out_changed = (st->raw != prev_raw);
	}
}

static inline void
mfb_bl_request_power(struct mfb_bl_state *st, uint64_t req, bool *out_changed,
    uint64_t *out_seq, uint32_t *out_raw)
{
	uint32_t next_state = mfb_bl_normalize_power(req);
	bool changed = (next_state != st->power_state) || (next_state != st->target_power_state);
	uint64_t seq = st->transition_seq + 1ull;

	if (seq == 0ull) {
		seq = 1ull;
	}
	st->transition_seq = seq;
	st->target_power_state = next_state;
	st->pending_power_change = true;
	if (changed) {
		st->power_transitions++;
	}
	if (out_changed != NULL) {
		*out_changed = changed;
	}
	if (out_seq != NULL) {
		*out_seq = seq;
	}
	if (out_raw != NULL) {
		*out_raw = mfb_bl_effective_raw(
		    st->user_level, next_state, st->comp_q16, st->thermal_cap,
		    st->raw_min, st->raw_max);
	}
}

static inline bool
mfb_bl_complete_power(struct mfb_bl_state *st, uint64_t seq, uint32_t *out_state)
{
	if (seq == 0ull || seq <= st->completed_seq || seq > st->transition_seq) {
		return false;
	}
	st->completed_seq = seq;
	st->completions_sent++;
	if (seq == st->transition_seq) {
		st->power_state = st->target_power_state;
		st->pending_power_change = false;
		mfb_bl_recompute(st);
	}
	if (out_state != NULL) {
		*out_state = st->power_state;
	}
	return true;
}

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_MFB_BACKLIGHT_CORE_H */
