/* SPDX-License-Identifier: MIT
 *
 * Pure-C SM8950 ("venice", Xiaomi 18 M261DB) PMH0101 SPMI Flash LED (flashlight) core.
 *
 * Verified directly against inputs/xiaomi/dt/vendor_boot-0-merged.dts:
 *   - Arbiter:   qcom,canoe-spmi-pmic-arb @ 0x0c400000
 *                core=0x0c400000, chnls=0x0c900000, obsrvr=0x0c4c0000, chnl_map=0x0c403000, ee=0
 *   - Bus:       spmi0_bus @ 0x0c426000 (cnfg=0x0c426000, chnl_owner=0x0c42a000, APIDs [0 .. N0-1])
 *   - PMIC:      pmh0101@1 (SID=1)
 *   - Node:      pmh0101_flash: led-controller@ee00
 *                compatible = "qcom,pmh0101-flash-led", "qcom,spmi-flash-led"
 *                PPID = (SID << 8) | 0xee = 0x1ee
 *   - Channels:
 *       led-0: sources=<1>,     led-max-uA=500000, flash-max-uA=500000,  flash-timeout-us=300000
 *       led-1: sources=<2 3>,   led-max-uA=500000, flash-max-uA=2000000, flash-timeout-us=1280000
 *       led-2: sources=<1..4>,  led-max-uA=500000, flash-max-uA=2000000, flash-timeout-us=1280000
 *
 * Safety policy (strictly opt-in, default OFF):
 *   - flash=0 (default): complete no-op (zero SPMI maps/reads/writes).
 *   - flash=1: read-only probe of PPID 0x1ee on spmi0_bus (zero writes unless flash_arm=1).
 *   - flash=2 (or flash=1 flash_arm=1): opt-in torch control via hw.flash.* / hakios_flash_*.
 *   - Hard current limit: default 125 mA (matching Android led:torch_0), ceiling 250 mA
 *     (half the DTS 500 mA led-max-microamp limit).
 *   - Auto-off safety timeout: default 30000 ms, clamped to [1000, 120000] ms.
 *   - Register whitelist ONLY; channel-map PPID re-checked before every write; read-back
 *     verified; any fault (OTST1/OTST2/VPH_LOW/INT_FAULT) or mismatch immediately turns off
 *     MODULE_EN + EN_LED_CTRL and latches broken.
 *
 * Zero XNU-only headers; safe for arm64e kernel (-mno-implicit-float) and host tests.
 */
#ifndef _VENICE_FLASH_LED_H_
#define _VENICE_FLASH_LED_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Verified DTS addresses for spmi0_bus -> pmh0101@1 -> led-controller@ee00 */
#define VENICE_FLASH_SID                1u
#define VENICE_FLASH_PERIPH             0xeeu
#define VENICE_FLASH_PPID               0x1eeu  /* (1 << 8) | 0xee */
#define VENICE_FLASH_SPMI0_CNFG         0x0c426000u
#define VENICE_FLASH_SPMI0_CHNL_OWNER   0x0c42a000u

/* DTS hardware maxima (led-0 / led-1 / led-2) */
#define VENICE_FLASH_DTS_LED_MAX_MA     500u
#define VENICE_FLASH_DTS_FLASH0_MAX_MA  500u
#define VENICE_FLASH_DTS_FLASH12_MAX_MA 2000u
#define VENICE_FLASH_DTS_TIMEOUT0_US    300000u
#define VENICE_FLASH_DTS_TIMEOUT12_US   1280000u

/* Driver safety envelopes (strictly tighter than DTS limits) */
#define VENICE_FLASH_DEFAULT_MAX_MA     125u    /* matches Android torch_0 */
#define VENICE_FLASH_HARD_MAX_MA        250u    /* hard ceiling = 50% of DTS led-max-microamp */
#define VENICE_FLASH_IRES_COARSE_UA     12500u  /* IRESOLUTION bit 0 == 0: 12.5 mA/LSB */
#define VENICE_FLASH_IRES_FINE_UA       5000u   /* IRESOLUTION bit 0 == 1: 5.0 mA/LSB */
#define VENICE_FLASH_DEFAULT_TIMEOUT_MS 30000u  /* 30 s default auto-off */
#define VENICE_FLASH_MIN_TIMEOUT_MS     1000u   /* 1 s minimum */
#define VENICE_FLASH_MAX_TIMEOUT_MS     120000u /* 2 min hard maximum */

/* qcom,spmi-flash-led register offsets (verified in leds-qcom-flash.ko / torch.c) */
#define VENICE_FLASH_REG_REV1           0x00u
#define VENICE_FLASH_REG_REV2           0x01u
#define VENICE_FLASH_REG_TYPE           0x04u   /* 0x18 = flash LED module */
#define VENICE_FLASH_REG_SUBTYPE        0x05u
#define VENICE_FLASH_REG_STATUS1        0x06u
#define VENICE_FLASH_REG_STATUS2        0x07u
#define  VENICE_FLASH_ST2_OTST1         0x20u
#define  VENICE_FLASH_ST2_OTST2         0x10u
#define  VENICE_FLASH_ST2_VPH_LOW       0x01u
#define  VENICE_FLASH_ST2_FAULT_MASK    (VENICE_FLASH_ST2_OTST1 | VENICE_FLASH_ST2_OTST2 | VENICE_FLASH_ST2_VPH_LOW)
#define VENICE_FLASH_REG_INT_RT_STS     0x10u
#define  VENICE_FLASH_INT_FAULT         0x01u
#define VENICE_FLASH_REG_SAFETY_TIMER0  0x3eu   /* bit 7: HW flash timer (0 for torch) */
#define VENICE_FLASH_REG_ITARGET0       0x42u   /* [6:0]: (code + 1) * ires_ua */
#define VENICE_FLASH_REG_MODULE_EN      0x46u   /* bit 7: enable module */
#define VENICE_FLASH_REG_IRESOLUTION    0x49u   /* bit 0: 0=12.5mA, 1=5mA */
#define VENICE_FLASH_REG_STROBE_CTRL0   0x4au   /* SW strobe: clear [6:4] and [2] */
#define VENICE_FLASH_REG_EN_LED_CTRL    0x4eu   /* bit 0: enable led-0 */

#define VENICE_FLASH_TYPE_FLASH_LED     0x18u

struct venice_flash_status {
	uint8_t  ready;
	uint8_t  armed;
	uint8_t  active;
	uint8_t  broken;
	uint8_t  mode;          /* 0=off, 1=ro-probe, 2=armed */
	uint8_t  periph_type;
	uint8_t  periph_subtype;
	uint8_t  reserved;
	uint32_t current_ma;
	uint32_t max_ma;
	uint32_t timeout_ms;
	uint32_t faults;
	uint32_t auto_offs;
	uint32_t on_count;
};

static inline bool
venice_flash_reg_writable(uint8_t reg)
{
	switch (reg) {
	case VENICE_FLASH_REG_SAFETY_TIMER0:
	case VENICE_FLASH_REG_ITARGET0:
	case VENICE_FLASH_REG_MODULE_EN:
	case VENICE_FLASH_REG_IRESOLUTION:
	case VENICE_FLASH_REG_STROBE_CTRL0:
	case VENICE_FLASH_REG_EN_LED_CTRL:
		return true;
	default:
		return false;
	}
}

static inline uint32_t
venice_flash_clamp_max_ma(uint32_t req_max_ma)
{
	if (req_max_ma < 12u) {
		return 12u;
	}
	if (req_max_ma > VENICE_FLASH_HARD_MAX_MA) {
		return VENICE_FLASH_HARD_MAX_MA;
	}
	return req_max_ma;
}

static inline uint32_t
venice_flash_clamp_current_ma(uint32_t req_ma, uint32_t max_ma)
{
	uint32_t cap = venice_flash_clamp_max_ma(max_ma);

	if (req_ma > cap) {
		return cap;
	}
	return req_ma;
}

static inline uint32_t
venice_flash_clamp_timeout_ms(uint32_t req_ms)
{
	if (req_ms < VENICE_FLASH_MIN_TIMEOUT_MS) {
		return VENICE_FLASH_MIN_TIMEOUT_MS;
	}
	if (req_ms > VENICE_FLASH_MAX_TIMEOUT_MS) {
		return VENICE_FLASH_MAX_TIMEOUT_MS;
	}
	return req_ms;
}

/*
 * Convert target current (mA) and IRESOLUTION register bit 0 into ITARGET0 code [0..127].
 * Returns true if current > 0 and encodes safely without exceeding cap_ma.
 * Code 0 corresponds to 1 * ires_ua; ITARGET0 = (uA / ires_ua) - 1 (floors down, never overshoots).
 */
static inline bool
venice_flash_encode_itarget(uint32_t req_ma, uint32_t cap_ma, bool fine_res,
    uint8_t *code_out, uint32_t *actual_ma_out)
{
	uint32_t eff_ma = venice_flash_clamp_current_ma(req_ma, cap_ma);
	uint32_t ires_ua = fine_res ? VENICE_FLASH_IRES_FINE_UA : VENICE_FLASH_IRES_COARSE_UA;
	uint32_t req_ua = eff_ma * 1000u;
	uint32_t steps;

	if (code_out != NULL) {
		*code_out = 0u;
	}
	if (actual_ma_out != NULL) {
		*actual_ma_out = 0u;
	}
	if (eff_ma == 0u || req_ua < ires_ua) {
		return false;
	}
	steps = req_ua / ires_ua; /* floor so we NEVER exceed requested/capped current */
	if (steps == 0u) {
		return false;
	}
	if (steps > 128u) {
		steps = 128u;
	}
	if (code_out != NULL) {
		*code_out = (uint8_t)(steps - 1u);
	}
	if (actual_ma_out != NULL) {
		*actual_ma_out = (steps * ires_ua) / 1000u;
	}
	return true;
}

static inline bool
venice_flash_status_faulted(uint8_t status2, uint8_t int_rt_sts)
{
	return ((status2 & VENICE_FLASH_ST2_FAULT_MASK) != 0u) ||
	       ((int_rt_sts & VENICE_FLASH_INT_FAULT) != 0u);
}

#ifdef KERNEL
int hakios_flash_set(bool on, uint32_t current_ma);
int hakios_flash_off(void);
int hakios_flash_get_status(struct venice_flash_status *out);
#endif

#endif /* _VENICE_FLASH_LED_H_ */
