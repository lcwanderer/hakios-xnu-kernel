// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure integer, host-testable Adreno 845 (SM8950 / gen8_14_0) GMU DCVS governor
 * and thermal-throttle policy.
 *
 * ZERO PMIC rail mutations: all voltages / ARC levels remain owned by GMU FW
 * from the cmd-db-derived perf table (gfx.lvl / gmxc.lvl / cx.lvl / mx.lvl / gbx.lvl).
 * Exact OPP table indices verified from venice_sm8950_opps[26] and R904/R1342 klogs:
 *   OPP  1 =  125 MHz (@25)
 *   OPP  4 =  222 MHz (@22, qcom,initial-pwrlevel, idle floor)
 *   OPP 14 =  636 MHz (@12, emergency thermal cap >= 88.0 C)
 *   OPP 18 =  843 MHz (@8,  hard thermal cap      >= 82.0 C)
 *   OPP 20 = 1025 MHz (@6,  boot OPP / warm cap   >= 76.0 C)
 *   OPP 22 = 1201 MHz (@4,  soft thermal cap      >= 70.0 C, matches thermal_v4 th_trip=700)
 *   OPP 26 = 1450 MHz (@0,  peak burst OPP, +41.5% vs OPP 20)
 */
#ifndef VENICE_DCVS_POLICY_H
#define VENICE_DCVS_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_DCVS_OPP_MIN_HW             1u
#define VENICE_DCVS_OPP_IDLE               4u   /* 222 MHz */
#define VENICE_DCVS_OPP_THERM_EMERG        14u  /* 636 MHz */
#define VENICE_DCVS_OPP_THERM_HARD         18u  /* 843 MHz */
#define VENICE_DCVS_OPP_BOOT               20u  /* 1025 MHz */
#define VENICE_DCVS_OPP_THERM_SOFT         22u  /* 1201 MHz */
#define VENICE_DCVS_OPP_MAX_HW             26u  /* 1450 MHz */

/* GMU HFI_MSG_SET_VALUE (13) property IDs verified from gen8_hwsched_hfi_start */
#define VENICE_HFI_PROP_THERM_MAX_OPP      104u
#define VENICE_HFI_PROP_MIN_OPP            105u
#define VENICE_HFI_PROP_INIT_OPP           108u

/* Tick and idle thresholds */
#define VENICE_DCVS_TICK_MS                50u
#define VENICE_DCVS_THERM_POLL_MS          500u
#define VENICE_DCVS_IDLE_DROP_NS           UINT64_C(200000000)   /* 200 ms -> step down toward OPP 4 */
#define VENICE_DCVS_DEEP_IDLE_NS           UINT64_C(1000000000)  /* 1000 ms -> faster drop to OPP 4 */

/* Thermal thresholds in tenths of a degree C (aligned with thermal_v4 trip=700/clear=620) */
#define VENICE_DCVS_TEMP_SOFT_DC           700
#define VENICE_DCVS_TEMP_SOFT_CLR_DC       620
#define VENICE_DCVS_TEMP_WARM_DC           760
#define VENICE_DCVS_TEMP_WARM_CLR_DC       690
#define VENICE_DCVS_TEMP_HARD_DC           820
#define VENICE_DCVS_TEMP_HARD_CLR_DC       750
#define VENICE_DCVS_TEMP_EMERG_DC          880
#define VENICE_DCVS_TEMP_EMERG_CLR_DC      800
#define VENICE_DCVS_TEMP_INVALID           (-2730)

enum venice_hfi_cmd_status {
	VENICE_HFI_CMD_OK         = 0,
	VENICE_HFI_CMD_BUSY_RETRY = 1, /* Transient hfi_cmd_busy / hfi_drain_busy contention (no latch) */
	VENICE_HFI_CMD_FATAL_ERR  = 2, /* Genuine HFI NACK, timeout, or queue/protocol fault */
};

struct venice_dcvs_decision {
	uint32_t next_opp;
	uint32_t next_cap_opp;
	bool update_opp;
	bool update_cap;
};

struct venice_dcvs_ctrl {
	uint32_t mode;            /* 0 = static legacy, 1 = dynamic GMU DCVS */
	uint32_t min_opp;         /* default 4 (222 MHz) */
	uint32_t max_opp;         /* default 26 (1450 MHz) */
	uint32_t cur_opp;         /* last target OPP voted to GMU */
	uint32_t cap_opp;         /* current thermal ceiling OPP */
	uint32_t peak_opp;        /* highest OPP voted this session */
	uint32_t low_opp;         /* lowest OPP voted this session */
	uint32_t thermal_en;      /* 1 = enforce TSENS thermal ceiling */
	int32_t last_temp_dc;     /* tenths of a degree C, or VENICE_DCVS_TEMP_INVALID */
	uint64_t last_submit_ns;
	uint64_t last_tick_ns;
	uint32_t last_submits;
	uint32_t up_votes;
	uint32_t down_votes;
	uint32_t therm_throttles;
	uint32_t set_ok;
	uint32_t set_busy_retry;
	uint32_t set_fail;
	volatile uint32_t submit_count;
	volatile uint64_t submit_last_ns;
	volatile uint64_t active_ns_accum;
	volatile uint32_t paused;
	volatile uint32_t runtime_failed;
};

static inline uint32_t
venice_dcvs_clamp_opp(uint32_t opp, uint32_t lo, uint32_t hi)
{
	if (lo < VENICE_DCVS_OPP_MIN_HW) lo = VENICE_DCVS_OPP_MIN_HW;
	if (hi > VENICE_DCVS_OPP_MAX_HW) hi = VENICE_DCVS_OPP_MAX_HW;
	if (lo > hi) lo = hi;
	if (opp < lo) return lo;
	if (opp > hi) return hi;
	return opp;
}

static inline void
venice_dcvs_init(struct venice_dcvs_ctrl *c, uint32_t mode, uint32_t init_opp,
    uint32_t min_opp, uint32_t max_opp, uint32_t thermal_en)
{
	if (c == NULL) {
		return;
	}
	uint32_t hi = venice_dcvs_clamp_opp(max_opp, VENICE_DCVS_OPP_MIN_HW, VENICE_DCVS_OPP_MAX_HW);
	uint32_t lo = venice_dcvs_clamp_opp(min_opp, VENICE_DCVS_OPP_MIN_HW, hi);
	uint32_t cur = venice_dcvs_clamp_opp(init_opp, lo, hi);
	c->mode = mode;
	c->min_opp = lo;
	c->max_opp = hi;
	c->cur_opp = cur;
	c->cap_opp = hi;
	c->peak_opp = cur;
	c->low_opp = cur;
	c->thermal_en = thermal_en ? 1u : 0u;
	c->last_temp_dc = VENICE_DCVS_TEMP_INVALID;
	c->last_submit_ns = 0ULL;
	c->last_tick_ns = 0ULL;
	c->last_submits = 0u;
	c->up_votes = 0u;
	c->down_votes = 0u;
	c->therm_throttles = 0u;
	c->set_ok = 0u;
	c->set_busy_retry = 0u;
	c->set_fail = 0u;
	c->submit_count = 0u;
	c->submit_last_ns = 0ULL;
	c->active_ns_accum = 0ULL;
	c->paused = 0u;
	c->runtime_failed = 0u;
}

static inline uint32_t
venice_dcvs_thermal_cap_opp(int32_t temp_dc, uint32_t prev_cap_opp,
    uint32_t min_opp, uint32_t max_opp)
{
	uint32_t hi = venice_dcvs_clamp_opp(max_opp, VENICE_DCVS_OPP_MIN_HW, VENICE_DCVS_OPP_MAX_HW);
	uint32_t lo = venice_dcvs_clamp_opp(min_opp, VENICE_DCVS_OPP_MIN_HW, hi);
	uint32_t prev = venice_dcvs_clamp_opp(prev_cap_opp, lo, hi);

	if (temp_dc <= VENICE_DCVS_TEMP_INVALID || temp_dc > 1500) {
		return prev;
	}
	uint32_t cap = hi;
	if (temp_dc >= VENICE_DCVS_TEMP_EMERG_DC) {
		cap = VENICE_DCVS_OPP_THERM_EMERG;
	} else if (temp_dc >= VENICE_DCVS_TEMP_HARD_DC) {
		cap = (prev <= VENICE_DCVS_OPP_THERM_EMERG && temp_dc > VENICE_DCVS_TEMP_EMERG_CLR_DC)
		    ? VENICE_DCVS_OPP_THERM_EMERG : VENICE_DCVS_OPP_THERM_HARD;
	} else if (temp_dc >= VENICE_DCVS_TEMP_WARM_DC) {
		if (prev <= VENICE_DCVS_OPP_THERM_EMERG && temp_dc > VENICE_DCVS_TEMP_EMERG_CLR_DC) {
			cap = VENICE_DCVS_OPP_THERM_EMERG;
		} else if (prev <= VENICE_DCVS_OPP_THERM_HARD && temp_dc > VENICE_DCVS_TEMP_HARD_CLR_DC) {
			cap = VENICE_DCVS_OPP_THERM_HARD;
		} else {
			cap = VENICE_DCVS_OPP_BOOT;
		}
	} else if (temp_dc >= VENICE_DCVS_TEMP_SOFT_DC) {
		if (prev <= VENICE_DCVS_OPP_THERM_EMERG && temp_dc > VENICE_DCVS_TEMP_EMERG_CLR_DC) {
			cap = VENICE_DCVS_OPP_THERM_EMERG;
		} else if (prev <= VENICE_DCVS_OPP_THERM_HARD && temp_dc > VENICE_DCVS_TEMP_HARD_CLR_DC) {
			cap = VENICE_DCVS_OPP_THERM_HARD;
		} else if (prev <= VENICE_DCVS_OPP_BOOT && temp_dc > VENICE_DCVS_TEMP_WARM_CLR_DC) {
			cap = VENICE_DCVS_OPP_BOOT;
		} else {
			cap = VENICE_DCVS_OPP_THERM_SOFT;
		}
	} else {
		/* Cool-down hysteresis: avoid oscillating around 70/76/82/88 C. */
		if (prev <= VENICE_DCVS_OPP_THERM_EMERG && temp_dc > VENICE_DCVS_TEMP_EMERG_CLR_DC) {
			cap = VENICE_DCVS_OPP_THERM_EMERG;
		} else if (prev <= VENICE_DCVS_OPP_THERM_HARD && temp_dc > VENICE_DCVS_TEMP_HARD_CLR_DC) {
			cap = VENICE_DCVS_OPP_THERM_HARD;
		} else if (prev <= VENICE_DCVS_OPP_BOOT && temp_dc > VENICE_DCVS_TEMP_WARM_CLR_DC) {
			cap = VENICE_DCVS_OPP_BOOT;
		} else if (prev <= VENICE_DCVS_OPP_THERM_SOFT && temp_dc > VENICE_DCVS_TEMP_SOFT_CLR_DC) {
			cap = VENICE_DCVS_OPP_THERM_SOFT;
		} else {
			cap = hi;
		}
	}
	return venice_dcvs_clamp_opp(cap, lo, hi);
}

static inline void
venice_dcvs_note_submit(struct venice_dcvs_ctrl *c, uint64_t now_ns)
{
	if (c == NULL || c->mode == 0u) {
		return;
	}
	(void)__atomic_fetch_add(&c->submit_count, 1u, __ATOMIC_RELAXED);
	__atomic_store_n(&c->submit_last_ns, now_ns, __ATOMIC_RELAXED);
}

static inline void
venice_dcvs_note_retire_ns(struct venice_dcvs_ctrl *c, uint64_t elapsed_ns)
{
	if (c == NULL || c->mode == 0u || elapsed_ns == 0ULL) {
		return;
	}
	/* Clamp single-submit sample to 100 ms so a stall never pegs busy% permanently. */
	if (elapsed_ns > UINT64_C(100000000)) {
		elapsed_ns = UINT64_C(100000000);
	}
	(void)__atomic_fetch_add(&c->active_ns_accum, elapsed_ns, __ATOMIC_RELAXED);
}

static inline void
venice_dcvs_set_paused(struct venice_dcvs_ctrl *c, bool paused)
{
	if (c == NULL) {
		return;
	}
	__atomic_store_n(&c->paused, paused ? 1u : 0u, __ATOMIC_RELEASE);
}

static inline struct venice_dcvs_decision
venice_dcvs_policy_step(struct venice_dcvs_ctrl *c, uint64_t now_ns,
    uint32_t in_flight, int32_t temp_dc)
{
	struct venice_dcvs_decision d = { 0u, 0u, false, false };
	if (c == NULL || c->mode == 0u ||
	    __atomic_load_n(&c->paused, __ATOMIC_ACQUIRE) != 0u ||
	    __atomic_load_n(&c->runtime_failed, __ATOMIC_ACQUIRE) != 0u) {
		return d;
	}

	uint32_t cap = c->max_opp;
	if (c->thermal_en != 0u) {
		if (temp_dc > VENICE_DCVS_TEMP_INVALID) {
			c->last_temp_dc = temp_dc;
		}
		cap = venice_dcvs_thermal_cap_opp(c->last_temp_dc, c->cap_opp, c->min_opp, c->max_opp);
	}
	d.next_cap_opp = cap;
	d.update_cap = (cap != c->cap_opp);
	if (cap < c->cap_opp) {
		c->therm_throttles++;
	}

	uint32_t cur_sub = __atomic_load_n(&c->submit_count, __ATOMIC_RELAXED);
	uint32_t delta_sub = cur_sub - c->last_submits;
	c->last_submits = cur_sub;

	uint64_t last_sub_ns = __atomic_load_n(&c->submit_last_ns, __ATOMIC_RELAXED);
	if (last_sub_ns > c->last_submit_ns) {
		c->last_submit_ns = last_sub_ns;
	}
	uint64_t active_ns = __atomic_exchange_n(&c->active_ns_accum, 0ULL, __ATOMIC_RELAXED);
	uint64_t win_ns = (c->last_tick_ns != 0ULL && now_ns > c->last_tick_ns)
	    ? (now_ns - c->last_tick_ns) : ((uint64_t)VENICE_DCVS_TICK_MS * UINT64_C(1000000));
	c->last_tick_ns = now_ns;
	uint64_t busy_pct = (win_ns > 0ULL) ? ((active_ns * 100ULL) / win_ns) : 0ULL;
	if (busy_pct > 100ULL) {
		busy_pct = 100ULL;
	}

	uint32_t target = c->cur_opp;
	if (delta_sub >= 6u || busy_pct >= 80ULL) {
		/* Animation / 120 Hz frame burst: jump straight to peak thermal-safe OPP (26 = 1450 MHz). */
		target = cap;
	} else if (delta_sub >= 3u || busy_pct >= 55ULL) {
		/* Sustained load: ramp briskly toward peak OPP. */
		uint32_t step = (target + 3u <= cap) ? (target + 3u) : cap;
		target = step;
	} else if (delta_sub >= 1u || in_flight != 0u || busy_pct >= 20ULL) {
		/* Light interactive load: keep responsive near boot OPP without churning. */
		if (target < VENICE_DCVS_OPP_BOOT && busy_pct >= 30ULL) {
			uint32_t step = target + 2u;
			target = (step > VENICE_DCVS_OPP_BOOT) ? VENICE_DCVS_OPP_BOOT : step;
		} else if (target > VENICE_DCVS_OPP_BOOT && busy_pct < 25ULL) {
			target = (target >= VENICE_DCVS_OPP_BOOT + 2u) ? (target - 2u) : VENICE_DCVS_OPP_BOOT;
		}
	} else {
		/* Idle: smooth drop down to OPP 4 (222 MHz) so GMU enters low power + IFPC/GX Slumber. */
		uint64_t idle_ns = (now_ns >= c->last_submit_ns) ? (now_ns - c->last_submit_ns) : 0ULL;
		if (c->last_submit_ns == 0ULL || idle_ns >= VENICE_DCVS_DEEP_IDLE_NS) {
			target = (target > c->min_opp + 4u) ? (target - 4u) : c->min_opp;
		} else if (idle_ns >= VENICE_DCVS_IDLE_DROP_NS) {
			target = (target > c->min_opp + 2u) ? (target - 2u) : c->min_opp;
		}
	}

	target = venice_dcvs_clamp_opp(target, c->min_opp, cap);
	d.next_opp = target;
	d.update_opp = (target != c->cur_opp);
	return d;
}

static inline void
venice_dcvs_commit_cap_ok(struct venice_dcvs_ctrl *c, struct venice_dcvs_decision *d)
{
	if (c == NULL || d == NULL || !d->update_cap) {
		return;
	}
	c->cap_opp = venice_dcvs_clamp_opp(d->next_cap_opp, c->min_opp, c->max_opp);
	d->update_cap = false;
	if (!d->update_opp) {
		c->set_ok++;
	}
}

static inline void
venice_dcvs_commit_status(struct venice_dcvs_ctrl *c, const struct venice_dcvs_decision *d,
    enum venice_hfi_cmd_status status)
{
	if (c == NULL || d == NULL) {
		return;
	}
	if (status == VENICE_HFI_CMD_BUSY_RETRY) {
		c->set_busy_retry++;
		return;
	}
	if (status != VENICE_HFI_CMD_OK) {
		c->set_fail++;
		__atomic_store_n(&c->runtime_failed, 1u, __ATOMIC_RELEASE);
		return;
	}
	c->set_ok++;
	if (d->update_cap) {
		c->cap_opp = d->next_cap_opp;
	}
	if (d->update_opp) {
		if (d->next_opp > c->cur_opp) {
			c->up_votes++;
		} else if (d->next_opp < c->cur_opp) {
			c->down_votes++;
		}
		c->cur_opp = d->next_opp;
		if (d->next_opp > c->peak_opp) {
			c->peak_opp = d->next_opp;
		}
		if (d->next_opp < c->low_opp) {
			c->low_opp = d->next_opp;
		}
	}
}

static inline void
venice_dcvs_commit_result(struct venice_dcvs_ctrl *c, const struct venice_dcvs_decision *d, bool ok)
{
	venice_dcvs_commit_status(c, d, ok ? VENICE_HFI_CMD_OK : VENICE_HFI_CMD_FATAL_ERR);
}

#endif /* VENICE_DCVS_POLICY_H */
