/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure C SCMI performance helpers for SM8950 ("venice") thermal=2 active control.
 *
 * Fixes two compounding bugs that prevented thermal=2 from throttling SM8950:
 *   1. Frozen EFI prefix sets scmi_perf=0, so upstream scmi_perf.o hands 0 domains to thermal.c.
 *   2. SM8950 PDP firmware returns LIMITS_GET words reversed ({0, max} instead of {max, min}),
 *      so scmi_perf.o's `limits[0] < level` check rejects all 3 domains even with scmi_perf=2.
 *
 * Shared by src/board/thermal.c and host unit tests (test/). Zero XNU headers.
 */
#ifndef _VENICE_THERMAL_SCMI_H
#define _VENICE_THERMAL_SCMI_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_TH_SCMI_SHMEM_SIZE       0x80UL
#define VENICE_TH_SCMI_MAILBOX_SIZE     0x1000UL
#define VENICE_TH_SCMI_WORDS            ((VENICE_TH_SCMI_SHMEM_SIZE - 0x1cu) / 4u)
#define VENICE_TH_SCMI_PERF             0x13u
#define VENICE_TH_SCMI_VERSION          0x0u
#define VENICE_TH_SCMI_ATTRIBUTES       0x1u
#define VENICE_TH_SCMI_DOMAIN_ATTR      0x3u
#define VENICE_TH_SCMI_DESCRIBE_LVLS    0x4u
#define VENICE_TH_SCMI_LIMITS_GET       0x6u
#define VENICE_TH_SCMI_LEVEL_SET        0x7u
#define VENICE_TH_SCMI_LEVEL_GET        0x8u
#define VENICE_TH_SCMI_DEFAULT_FLOOR_PCT 40u

/* Closed-loop thermal governor defaults (opt-in via thermal_throttle=1; default 0 = no-op) */
#define VENICE_TH_GOV_SOFT_DC           750   /* 75.0 C: soft step-down begins */
#define VENICE_TH_GOV_HARD_DC           850   /* 85.0 C: hard clamp to hard_floor_pct */
#define VENICE_TH_GOV_RECOVER_DC        680   /* 68.0 C: hysteresis recovery begins */
#define VENICE_TH_GOV_EMERG_DC          950   /* 95.0 C: emergency quiesce guard */
#define VENICE_TH_GOV_SOFT_FLOOR_PCT    65u
#define VENICE_TH_GOV_HARD_FLOOR_PCT    40u
#define VENICE_TH_GOV_EMERG_HOLD_TICKS  3u

enum venice_th_gov_mode {
	VENICE_TH_GOV_NORMAL    = 0,
	VENICE_TH_GOV_SOFT      = 1,
	VENICE_TH_GOV_HARD      = 2,
	VENICE_TH_GOV_EMERGENCY = 3,
};

struct venice_th_gov_policy {
	int32_t  recover_dc;
	int32_t  soft_dc;
	int32_t  hard_dc;
	int32_t  emerg_dc;
	uint32_t soft_floor_pct;
	uint32_t hard_floor_pct;
	uint32_t emerg_hold_ticks;
};

struct venice_th_gov_state {
	enum venice_th_gov_mode mode;
	uint32_t recover_streak;
	uint32_t emerg_count;
	uint32_t throttle_ticks;
	int32_t  last_temp_dc;
};

static inline bool __attribute__((unused))
venice_th_gov_policy_valid(const struct venice_th_gov_policy *p)
{
	return p != NULL &&
	    p->recover_dc >= 0 &&
	    p->recover_dc < p->soft_dc &&
	    p->soft_dc < p->hard_dc &&
	    p->hard_dc < p->emerg_dc &&
	    p->emerg_dc <= 1250 &&
	    p->hard_floor_pct >= 10u && p->hard_floor_pct <= 100u &&
	    p->soft_floor_pct >= p->hard_floor_pct && p->soft_floor_pct <= 100u &&
	    p->emerg_hold_ticks >= 1u;
}

static inline void __attribute__((unused))
venice_th_gov_reset(struct venice_th_gov_state *st)
{
	if (st == NULL) {
		return;
	}
	st->mode = VENICE_TH_GOV_NORMAL;
	st->recover_streak = 0u;
	st->emerg_count = 0u;
	st->throttle_ticks = 0u;
	st->last_temp_dc = -2730;
}

/*
 * Advance closed-loop thermal governor mode from hottest sensor (deci-Celsius).
 *   - >= emerg_dc (95 C): latch EMERGENCY, increment emerg_count, hold until ALL
 *     sensors answer AND temp <= recover_dc (68 C) for emerg_hold_ticks ticks.
 *   - >= hard_dc  (85 C): enter HARD clamp.
 *   - >  soft_dc  (75 C): enter SOFT step-down.
 *   - <= recover_dc (68 C) and silent == 0: recover toward NORMAL.
 *   - Between recover_dc and soft_dc, or when any sensor is silent (or TH_NONE):
 *     never recover upward (hysteresis + fail-safe hold).
 */
static inline enum venice_th_gov_mode __attribute__((unused))
venice_th_gov_eval_mode(struct venice_th_gov_state *st, int32_t hottest_dc,
    unsigned silent, const struct venice_th_gov_policy *p)
{
	if (st == NULL || p == NULL) {
		return VENICE_TH_GOV_NORMAL;
	}
	st->last_temp_dc = hottest_dc;
	if (hottest_dc == -2730) {
		st->recover_streak = 0u;
		return st->mode;
	}
	if (hottest_dc >= p->emerg_dc) {
		if (st->mode != VENICE_TH_GOV_EMERGENCY) {
			st->emerg_count++;
		}
		st->mode = VENICE_TH_GOV_EMERGENCY;
		st->recover_streak = 0u;
		st->throttle_ticks++;
		return st->mode;
	}
	if (hottest_dc >= p->hard_dc) {
		if (st->mode != VENICE_TH_GOV_EMERGENCY) {
			st->mode = VENICE_TH_GOV_HARD;
		}
		st->recover_streak = 0u;
		st->throttle_ticks++;
		return st->mode;
	}
	if (hottest_dc > p->soft_dc) {
		if (st->mode == VENICE_TH_GOV_NORMAL) {
			st->mode = VENICE_TH_GOV_SOFT;
		}
		st->recover_streak = 0u;
		st->throttle_ticks++;
		return st->mode;
	}
	if (hottest_dc <= p->recover_dc && silent == 0u) {
		if (st->mode == VENICE_TH_GOV_EMERGENCY) {
			st->recover_streak++;
			if (st->recover_streak >= p->emerg_hold_ticks) {
				st->mode = VENICE_TH_GOV_SOFT;
				st->recover_streak = 0u;
			}
			st->throttle_ticks++;
		} else {
			st->recover_streak = 0u;
			st->mode = VENICE_TH_GOV_NORMAL;
		}
		return st->mode;
	}
	/* Deadband (recover_dc < temp <= soft_dc) or silent sensor: hold current mode. */
	st->recover_streak = 0u;
	if (st->mode != VENICE_TH_GOV_NORMAL) {
		st->throttle_ticks++;
	}
	return st->mode;
}

static inline bool __attribute__((unused))
venice_th_scmi_channel_valid(uint32_t shmem, uint32_t mailbox, uint32_t doorbell, uint32_t mbox_size)
{
	return shmem != 0u && mailbox != 0u && mbox_size >= 4u &&
	    doorbell <= mbox_size - 4u && (doorbell & 3u) == 0u;
}

/* Handles both ARM SCMI DEN0056 {range_max, range_min} and SM8950 PDP reversed {0, max}. */
static inline void __attribute__((unused))
venice_th_scmi_normalize_limits(uint32_t word0, uint32_t word1, uint32_t *min_out, uint32_t *max_out)
{
	if (word0 >= word1) {
		*min_out = word1;
		*max_out = word0;
	} else {
		*min_out = word0;
		*max_out = word1;
	}
}

/*
 * Computes usable thermal floor level for a domain from [min_lvl, max_lvl], current top_lvl,
 * and floor_pct (10..100). On r993 (top = 36/29/33, min = 0), default 40% yields 15/12/14
 * (rounded up, clamped to [min_lvl, top_lvl]), keeping SpringBoard responsive while sharply
 * cutting voltage/power vs 5.01/3.74/4.03 GHz.
 */
static inline uint32_t __attribute__((unused))
venice_th_scmi_floor_level(uint32_t min_lvl, uint32_t max_lvl, uint32_t top_lvl, uint32_t floor_pct)
{
	uint32_t eff_pct = floor_pct;
	uint32_t floor;

	if (max_lvl < min_lvl) {
		return top_lvl;
	}
	if (top_lvl > max_lvl) {
		top_lvl = max_lvl;
	}
	if (top_lvl < min_lvl) {
		return min_lvl;
	}
	if (eff_pct < 10u) {
		eff_pct = 10u;
	} else if (eff_pct > 100u) {
		eff_pct = 100u;
	}
	floor = (top_lvl * eff_pct + 99u) / 100u;
	if (floor < min_lvl) {
		floor = min_lvl;
	}
	if (floor > top_lvl) {
		floor = top_lvl;
	}
	return floor;
}

/*
 * Compute smoothed next SCMI level for one domain given current governor mode.
 *   - EMERGENCY: immediate clamp to hard_floor.
 *   - HARD:      immediate clamp to hard_floor.
 *   - SOFT:      smooth step-down (1 level/tick, or 2 levels/tick above hard_dc - 5 C)
 *                toward soft_floor (never above current, never below hard_floor).
 *   - NORMAL:    if silent == 0 and temp <= recover_dc, ramp UP by +1 level/tick
 *                toward top_lvl; otherwise hold current level.
 */
static inline uint32_t __attribute__((unused))
venice_th_gov_smooth_level(enum venice_th_gov_mode mode, int32_t hottest_dc, unsigned silent,
    uint32_t cur_lvl, uint32_t hard_floor, uint32_t top_lvl,
    const struct venice_th_gov_policy *p)
{
	uint32_t soft_floor;
	uint32_t step_down;

	if (hard_floor > top_lvl) {
		hard_floor = top_lvl;
	}
	if (cur_lvl > top_lvl) {
		cur_lvl = top_lvl;
	}
	if (cur_lvl < hard_floor) {
		cur_lvl = hard_floor;
	}
	if (p == NULL) {
		return cur_lvl;
	}
	soft_floor = venice_th_scmi_floor_level(hard_floor, top_lvl, top_lvl, p->soft_floor_pct);
	if (mode == VENICE_TH_GOV_EMERGENCY || mode == VENICE_TH_GOV_HARD) {
		return hard_floor;
	}
	if (mode == VENICE_TH_GOV_SOFT) {
		if (hottest_dc == -2730 || hottest_dc <= p->soft_dc) {
			return cur_lvl; /* hold in deadband or silence */
		}
		step_down = (p->hard_dc > 50 && hottest_dc >= p->hard_dc - 50) ? 2u : 1u;
		if (cur_lvl > soft_floor) {
			uint32_t next = (cur_lvl - soft_floor > step_down) ? (cur_lvl - step_down) : soft_floor;
			return next < hard_floor ? hard_floor : next;
		}
		return cur_lvl;
	}
	/* NORMAL: recover smoothly (+1 level/tick) only when sensor is valid, cool, and none silent. */
	if (hottest_dc != -2730 && silent == 0u && hottest_dc <= p->recover_dc && cur_lvl < top_lvl) {
		return cur_lvl + 1u;
	}
	return cur_lvl;
}

#endif /* _VENICE_THERMAL_SCMI_H */
