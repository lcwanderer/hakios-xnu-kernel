/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure-C SM8950 (Xiaomi 18 M261DB, "venice") PMH0101 flash LED safety core (v2).
 *
 * Verified directly against:
 *   - inputs/xiaomi/dt/vendor_boot-0-merged.dts:18619-18627
 *     (/soc/arbiter@c400000/spmi@c426000/pmh0101@1/led-controller@ee00/led-0, phandle 0x6de)
 *   - inputs/xiaomi/dt/dtbo-0.dts:722-736
 *     led-sources=<0x01> (ch0), led-max-microamp=<0x7a120> (500 mA),
 *     flash-max-microamp=<0x7a120> (500 mA), flash-max-timeout-us=<0x493e0> (300 ms)
 *   - vendor_dlkm.img /lib/modules/leds-qcom-flash.ko (mvflash_4ch_regs):
 *     TYPE=0x18, SUBTYPE=0x07 (4ch), STATUS1=0x06, STATUS2=0x07, STATUS3=0x09,
 *     SAFETY_TIMER0=0x3e, ITARGET0=0x42, MODULE_EN=0x46, IRESOLUTION=0x49,
 *     STROBE_CTRL0=0x4a, EN_LED_CTRL=0x4e, OTST2=0x78, OTST1=0x7a.
 *
 * v2 adds strict default-disarmed dry-run mode (torch_arm=0): zero PMH0101 SPMI
 * writes are allowed unless boot-arg torch_arm=1 is explicitly supplied.
 *
 * Zero XNU headers, zero FP/SIMD; shared by src/board/torch.c and host unit tests.
 */
#ifndef HAKIOS_PMH0101_TORCH_CORE_H
#define HAKIOS_PMH0101_TORCH_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define PMH0101_FLASH_SID           1u
#define PMH0101_FLASH_PERIPH        0xeeu
#define PMH0101_FLASH_ID            ((uint16_t)((PMH0101_FLASH_SID << 8) | PMH0101_FLASH_PERIPH)) /* 0x1ee */
#define PMH0101_TEMP_ALARM_PERIPH   0x0au
#define PMH0101_TEMP_ALARM_ID       ((uint16_t)((PMH0101_FLASH_SID << 8) | PMH0101_TEMP_ALARM_PERIPH)) /* 0x10a */

#define PMH0101_FLASH_TYPE_VAL      0x18u
#define PMH0101_FLASH_SUBTYPE_4CH   0x07u

#define PMH0101_REG_REVISION1       0x00u
#define PMH0101_REG_TYPE            0x04u
#define PMH0101_REG_SUBTYPE         0x05u
#define PMH0101_REG_STATUS1         0x06u
#define PMH0101_REG_STATUS2         0x07u
#define PMH0101_REG_STATUS3         0x09u
#define PMH0101_REG_INT_RT_STS      0x10u
#define PMH0101_REG_SAFETY_TIMER0   0x3eu
#define PMH0101_REG_ITARGET0        0x42u
#define PMH0101_REG_MODULE_EN       0x46u
#define PMH0101_REG_IRESOLUTION     0x49u
#define PMH0101_REG_STROBE_CTRL0    0x4au
#define PMH0101_REG_EN_LED_CTRL     0x4eu
#define PMH0101_REG_OTST2_CFG1      0x78u
#define PMH0101_REG_OTST1_CFG1      0x7au

/* Hard safety ceilings from pmh0101_flash_led0 (phandle 0x6de) */
#define PMH0101_LED0_MAX_MA         500u
#define PMH0101_LED0_MAX_MS         300u
#define PMH0101_LED0_DEFAULT_MA     125u
#define PMH0101_LED0_DEFAULT_MS     200u
#define PMH0101_IRES_HIGH_UA        12500u
#define PMH0101_IRES_LOW_UA         5000u
#define PMH0101_TIMER_STEP_MS       10u
#define PMH0101_TIMER_EN_BIT        0x80u
#define PMH0101_TIMER_MAX_CODE      0x1du /* (300 / 10) - 1 = 29 */

#define PMH0101_WARM_BATTERY_C      48
#define PMH0101_COOLED_BATTERY_C    46

static inline bool
pmh0101_reg_writable(uint8_t reg)
{
	return reg == PMH0101_REG_SAFETY_TIMER0 ||
	       reg == PMH0101_REG_ITARGET0 ||
	       reg == PMH0101_REG_MODULE_EN ||
	       reg == PMH0101_REG_IRESOLUTION ||
	       reg == PMH0101_REG_STROBE_CTRL0 ||
	       reg == PMH0101_REG_EN_LED_CTRL;
}

static inline bool
pmh0101_off_reg_allowed(uint8_t reg)
{
	return reg == PMH0101_REG_MODULE_EN || reg == PMH0101_REG_EN_LED_CTRL;
}

static inline bool
pmh0101_arm_parse(bool present, uint32_t raw_arm)
{
	/* Strict opt-in: only explicit torch_arm=1 arms PMH0101 hardware writes. */
	return present && (raw_arm == 1u);
}

static inline bool
pmh0101_arm_allows_hw_write(bool armed, uint8_t reg)
{
	return armed && pmh0101_reg_writable(reg);
}

static inline bool
pmh0101_arm_allows_hw_off(bool armed, uint8_t reg)
{
	return armed && pmh0101_off_reg_allowed(reg);
}

static inline uint32_t
pmh0101_clamp_permille(uint32_t req)
{
	return req > 1000u ? 1000u : req;
}

static inline uint32_t
pmh0101_clamp_current_ma(uint32_t req_ma, uint32_t hard_cap_ma)
{
	uint32_t cap = (hard_cap_ma == 0u || hard_cap_ma > PMH0101_LED0_MAX_MA) ?
	    PMH0101_LED0_MAX_MA : hard_cap_ma;
	if (req_ma == 0u) {
		return 0u;
	}
	return req_ma > cap ? cap : req_ma;
}

static inline uint8_t
pmh0101_encode_itarget(uint32_t req_ua, bool low_ires, uint32_t cap_ma)
{
	uint32_t cap_ua = pmh0101_clamp_current_ma(cap_ma, PMH0101_LED0_MAX_MA) * 1000u;
	uint32_t ires = low_ires ? PMH0101_IRES_LOW_UA : PMH0101_IRES_HIGH_UA;
	uint32_t max_code;
	uint32_t code;

	if (cap_ua < ires) {
		return 0u;
	}
	max_code = (cap_ua / ires) - 1u;
	if (max_code > 0x7fu) {
		max_code = 0x7fu;
	}
	if (req_ua > cap_ua) {
		req_ua = cap_ua;
	}
	if (req_ua < ires) {
		req_ua = ires;
	}
	code = (req_ua + ires / 2u) / ires;
	code = (code > 0u) ? (code - 1u) : 0u;
	if (code > max_code) {
		code = max_code;
	}
	return (uint8_t)code;
}

static inline uint32_t
pmh0101_clamp_timeout_ms(uint32_t req_ms, uint32_t hard_cap_ms)
{
	uint32_t cap = (hard_cap_ms == 0u || hard_cap_ms > PMH0101_LED0_MAX_MS) ?
	    PMH0101_LED0_MAX_MS : hard_cap_ms;
	if (cap < PMH0101_TIMER_STEP_MS) {
		cap = PMH0101_TIMER_STEP_MS;
	}
	if (req_ms < PMH0101_TIMER_STEP_MS) {
		return PMH0101_TIMER_STEP_MS;
	}
	return req_ms > cap ? cap : req_ms;
}

static inline uint8_t
pmh0101_encode_safety_timer(uint32_t timeout_ms, bool enable)
{
	if (!enable) {
		return 0x00u;
	}
	uint32_t clamped = pmh0101_clamp_timeout_ms(timeout_ms, PMH0101_LED0_MAX_MS);
	uint32_t code = (clamped / PMH0101_TIMER_STEP_MS);
	if (code > 0u) {
		code -= 1u;
	}
	if (code > PMH0101_TIMER_MAX_CODE) {
		code = PMH0101_TIMER_MAX_CODE;
	}
	return (uint8_t)(PMH0101_TIMER_EN_BIT | code);
}

static inline uint8_t
pmh0101_alarm_stage(uint8_t subtype, uint8_t status)
{
	return (subtype == 0x08u) ? (uint8_t)(status & 0x03u) : (uint8_t)((status >> 4) & 0x07u);
}

static inline bool
pmh0101_warm_hysteresis(int temp_c, bool *warm_state)
{
	if (warm_state == (bool *)0) {
		return temp_c >= PMH0101_WARM_BATTERY_C;
	}
	if (temp_c >= PMH0101_WARM_BATTERY_C) {
		*warm_state = true;
	} else if (temp_c <= PMH0101_COOLED_BATTERY_C) {
		*warm_state = false;
	}
	return *warm_state;
}

/*
 * Shadow dry-run register state machine used when torch_arm=0.
 * Simulates the exact PMH0101 write ordering and readback invariants with
 * zero SPMI hardware accesses.
 */
struct pmh0101_dry_state {
	bool     configured;
	bool     lit;
	bool     waiting_for_off;
	bool     warm_state;
	uint8_t  regs[256];
	uint32_t applied;
	uint32_t shown;
	uint32_t last_itarget;
	uint32_t last_timer;
	uint32_t dry_wr;
	uint32_t hw_wr;
	uint32_t times;
	uint32_t cut;
	uint32_t warm_hits;
	uint64_t since_ms;
};

static inline void
pmh0101_dry_init(struct pmh0101_dry_state *st)
{
	for (unsigned i = 0; i < 256u; i++) {
		st->regs[i] = 0u;
	}
	st->configured = false;
	st->lit = false;
	st->waiting_for_off = false;
	st->warm_state = false;
	st->applied = 0u;
	st->shown = 0u;
	st->last_itarget = 0u;
	st->last_timer = 0u;
	st->dry_wr = 0u;
	st->hw_wr = 0u;
	st->times = 0u;
	st->cut = 0u;
	st->warm_hits = 0u;
	st->since_ms = 0u;
}

static inline bool
pmh0101_dry_put_bits(struct pmh0101_dry_state *st, uint8_t reg, uint8_t mask, uint8_t value)
{
	uint8_t next;

	if (!pmh0101_reg_writable(reg)) {
		return false;
	}
	next = (uint8_t)((st->regs[reg] & ~mask) | (value & mask));
	if (next != st->regs[reg]) {
		st->regs[reg] = next;
		st->dry_wr++;
	}
	return true;
}

static inline bool
pmh0101_dry_put(struct pmh0101_dry_state *st, uint8_t reg, uint8_t value)
{
	if (!pmh0101_reg_writable(reg)) {
		return false;
	}
	st->regs[reg] = value;
	st->dry_wr++;
	return true;
}

static inline bool
pmh0101_dry_light(struct pmh0101_dry_state *st, uint32_t permille, bool is_venice,
    uint32_t cap_ma, uint32_t pulse_ms)
{
	uint32_t clamped = pmh0101_clamp_permille(permille);
	uint32_t eff_cap = is_venice ? pmh0101_clamp_current_ma(cap_ma, PMH0101_LED0_MAX_MA) : PMH0101_LED0_DEFAULT_MA;
	uint32_t ua = eff_cap * 1000u * clamped / 1000u;
	uint8_t code = pmh0101_encode_itarget(ua, false, eff_cap);
	uint8_t timer = is_venice ? pmh0101_encode_safety_timer(pulse_ms, true) : 0x00u;

	if (!st->configured) {
		if (!pmh0101_dry_put_bits(st, PMH0101_REG_STROBE_CTRL0, 0x74u, 0x00u) ||
		    !pmh0101_dry_put_bits(st, PMH0101_REG_SAFETY_TIMER0, 0xffu, timer)) {
			return false;
		}
		st->configured = true;
	}
	if (!pmh0101_dry_put_bits(st, PMH0101_REG_IRESOLUTION, 0x01u, 0x00u) ||
	    (is_venice && !pmh0101_dry_put_bits(st, PMH0101_REG_SAFETY_TIMER0, 0xffu, timer)) ||
	    !pmh0101_dry_put_bits(st, PMH0101_REG_ITARGET0, 0x7fu, code)) {
		return false;
	}
	if (!st->lit) {
		st->lit = true;
		if (!pmh0101_dry_put(st, PMH0101_REG_MODULE_EN, 0x80u) ||
		    !pmh0101_dry_put_bits(st, PMH0101_REG_EN_LED_CTRL, 0x01u, 0x01u)) {
			return false;
		}
	}
	st->last_itarget = code;
	st->last_timer = timer;
	return true;
}

static inline bool
pmh0101_dry_dark(struct pmh0101_dry_state *st)
{
	if (!pmh0101_off_reg_allowed(PMH0101_REG_MODULE_EN) ||
	    !pmh0101_off_reg_allowed(PMH0101_REG_EN_LED_CTRL)) {
		return false;
	}
	st->regs[PMH0101_REG_MODULE_EN] = 0x00u;
	st->dry_wr++;
	st->regs[PMH0101_REG_EN_LED_CTRL] = 0x00u;
	st->dry_wr++;
	if (!pmh0101_dry_put_bits(st, PMH0101_REG_ITARGET0, 0x7fu, 0x00u) ||
	    !pmh0101_dry_put_bits(st, PMH0101_REG_SAFETY_TIMER0, 0x80u, 0x00u)) {
		return false;
	}
	st->lit = false;
	st->last_itarget = 0u;
	st->last_timer = st->regs[PMH0101_REG_SAFETY_TIMER0];
	return true;
}

/*
 * Single dry-run serve tick. Returns:
 *   0 = steady/no-op, 1 = transition applied, 2 = safety cutoff, 3 = thermal block.
 */
static inline int
pmh0101_dry_step(struct pmh0101_dry_state *st, uint32_t raw_want, uint64_t now_ms,
    bool is_venice, uint32_t cap_ma, uint32_t pulse_ms, uint32_t max_secs, int batt_temp_c)
{
	uint32_t want = pmh0101_clamp_permille(raw_want);
	int event = 0;

	if (want == 0u) {
		st->waiting_for_off = false;
	}
	if (st->waiting_for_off) {
		want = 0u;
	}
	if (want != st->applied && want != 0u && st->applied == 0u) {
		if (pmh0101_warm_hysteresis(batt_temp_c, &st->warm_state)) {
			st->warm_hits++;
			st->waiting_for_off = true;
			return 3;
		}
	}
	if (want != st->applied) {
		if (want == 0u) {
			(void)pmh0101_dry_dark(st);
		} else {
			if (!pmh0101_dry_light(st, want, is_venice, cap_ma, pulse_ms)) {
				return -1;
			}
			if (st->applied == 0u) {
				st->since_ms = now_ms;
				st->times++;
			}
		}
		st->applied = want;
		st->shown = want;
		event = 1;
	}
	if (st->applied != 0u && is_venice && (now_ms - st->since_ms >= pulse_ms)) {
		st->cut++;
		st->waiting_for_off = true;
		(void)pmh0101_dry_dark(st);
		st->applied = 0u;
		st->shown = 0u;
		return 2;
	}
	if (st->applied != 0u && max_secs != 0u && (now_ms - st->since_ms >= (uint64_t)max_secs * 1000ull)) {
		st->cut++;
		st->waiting_for_off = true;
		(void)pmh0101_dry_dark(st);
		st->applied = 0u;
		st->shown = 0u;
		return 2;
	}
	if (st->applied != 0u && pmh0101_warm_hysteresis(batt_temp_c, &st->warm_state)) {
		st->warm_hits++;
		st->waiting_for_off = true;
		(void)pmh0101_dry_dark(st);
		st->applied = 0u;
		st->shown = 0u;
		return 3;
	}
	return event;
}

#endif /* HAKIOS_PMH0101_TORCH_CORE_H */
