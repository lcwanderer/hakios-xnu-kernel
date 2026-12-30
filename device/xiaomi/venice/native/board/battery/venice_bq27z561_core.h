/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 (venice) i2c5@a94000 + TI BQ27Z561 (0x55) fuel gauge core.
 *
 * Verified hardware parameters (android.fdt, gcc-pebble.ko, pinctrl-pebble.ko,
 * i2c-qcom-geni.ko, bq27z561.ko):
 *   - QUP wrapper 1 common: 0x00ac0000 (QUP_HW_VER at +0x04)
 *   - QUP1 SE5 (i2c5@a94000): 0x00a94000, size 0x4000, 400 kHz, qcom,shared
 *   - GCC (0x00100000): APCS vote 0x52008:
 *       wrap1_core_2x (bit 18, CBCR 0x2315c)
 *       wrap1_core    (bit 19, CBCR 0x23148)
 *       wrap1_m_axi   (bit 20, CBCR 0x23140, HW_CTL)
 *       wrap1_s_ahb   (bit 21, CBCR 0x23144, HW_CTL)
 *       wrap1_s5      (bit 27, CBCR 0x18508)
 *     S5 RCG: CMD_RCGR 0x18518, CFG_RCGR 0x1851c, M 0x18520, N 0x18524, D 0x18528
 *   - TLMM active tile (0x0f100000):
 *       gpio52 (SDA, qup1_se5_l0, func=1, pull=3, drv=2mA): 0x0f134000
 *       gpio53 (SCL, qup1_se5_l1, func=1, pull=3, drv=2mA): 0x0f135000
 *       EGPIO_PRESENT (bit 11): EGPIO_ENABLE (bit 12) == 1 for APPS, 0 for remote
 *   - TI BQ27Z561 @ 0x55 standard I2C registers (2-byte LE):
 *       0x00 Control/ControlStatus (u16), 0x06 Temperature (u16 0.1 K),
 *       0x08 Voltage (u16 mV), 0x0a BatteryStatus/Flags (u16),
 *       0x0c Current (s16 mA, + = charging), 0x10 RemainingCapacity (u16 mAh),
 *       0x12 FullChargeCapacity (u16 mAh), 0x2a CycleCount (u16),
 *       0x2c RelativeStateOfCharge (u16 %), 0x2e StateOfHealth (u16 %),
 *       0x3c DesignCapacity (u16 mAh).
 *   - Southchip SC8585/SC8581 master @ 0x6e on the same i2c5@a94000 bus
 *     (strictly read-only external-power detection; verified from
 *     vendor_boot-0-merged.dts and vendor_dlkm sc8581.ko):
 *       0x6e DEVICE_ID (valid: 0x61, 0x68, 0x81, 0x85)
 *       0x10 INT_STAT  (live non-clearing: bit 0 = usb_present, bit 1 = wpc_present)
 *       0x0f OVPGATE   (diagnostic: bit 7 = gate enabled)
 *       0x15 ADC_CTRL  (read-only check: bit 7 = ADC_EN; never written)
 *       0x19 VBUS_ADC  (2-byte BE, 6.25 mV/LSB; read only if ADC_EN already set)
 *       0x1b VUSB_ADC  (2-byte BE, 6.25 mV/LSB; read only if ADC_EN already set)
 *
 * Strictly safe & reversible: zero writes until clocks & TLMM EGPIO ownership pass,
 * zero writes ever to BQ27Z561 or SC8585, and full save & restore of SE5 + TLMM + GCC
 * on every exit (never wedging Android return).
 */
#ifndef HAKIOS_VENICE_BQ27Z561_CORE_H
#define HAKIOS_VENICE_BQ27Z561_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "mmio.h"
#include "geni_i2c.h"

/* SM8950 physical windows (all 16 KiB page-aligned for XNU ml_io_map) */
#define VENICE_BAT_GCC_PHYS             ((vm_offset_t)0x00100000ULL)
#define VENICE_BAT_GCC_SIZE             ((vm_size_t)0x00060000UL)
#define VENICE_BAT_QUP1_COMMON_PHYS     ((vm_offset_t)0x00ac0000ULL)
#define VENICE_BAT_QUP1_COMMON_SIZE     ((vm_size_t)0x00004000UL)
#define VENICE_BAT_I2C5_SE_PHYS         ((vm_offset_t)0x00a94000ULL)
#define VENICE_BAT_I2C5_SE_SIZE         ((vm_size_t)0x00004000UL)
#define VENICE_BAT_TLMM_PAGE_PHYS       ((vm_offset_t)0x0f134000ULL)
#define VENICE_BAT_TLMM_PAGE_SIZE       ((vm_size_t)0x00004000UL)

/* GCC wrapper 1 + SE5 clock offsets */
#define VENICE_BAT_GCC_VOTE_REG         0x00052008u
#define VENICE_BAT_GCC_CBCR_2X          0x0002315cu     /* bit 18 */
#define VENICE_BAT_GCC_CBCR_CORE        0x00023148u     /* bit 19 */
#define VENICE_BAT_GCC_CBCR_MAXI        0x00023140u     /* bit 20 (HW_CTL) */
#define VENICE_BAT_GCC_CBCR_SAHB        0x00023144u     /* bit 21 (HW_CTL) */
#define VENICE_BAT_GCC_CBCR_S5          0x00018508u     /* bit 27 */
#define VENICE_BAT_GCC_VOTE_MASK        0x083c0000u
#define VENICE_BAT_GCC_S5_CMD_RCGR      0x00018518u
#define VENICE_BAT_GCC_S5_CFG_RCGR      0x0001851cu
#define VENICE_BAT_GCC_S5_M             0x00018520u
#define VENICE_BAT_GCC_S5_N             0x00018524u
#define VENICE_BAT_GCC_S5_D             0x00018528u
#define VENICE_GCC_CBCR_CLK_OFF         (1u << 31)
#define VENICE_GCC_RCG_UPDATE           (1u << 0)
#define VENICE_GCC_RCG_ROOT_OFF         (1u << 31)

/* QUP common */
#define VENICE_QUP_HW_VER               0x0004u

/* TLMM offsets inside the mapped 0x0f134000 page */
#define VENICE_BAT_GPIO52_OFF           0x0000u         /* gpio52 SDA */
#define VENICE_BAT_GPIO53_OFF           0x1000u         /* gpio53 SCL */
#define VENICE_TLMM_CTL_OFF             0x0000u
#define VENICE_TLMM_IO_OFF              0x0004u
#define VENICE_TLMM_PULL_MASK           0x0003u
#define VENICE_TLMM_PULL_UP             3u
#define VENICE_TLMM_FUNC_GPIO           0u
#define VENICE_TLMM_FUNC_QUP_I2C        1u
#define VENICE_TLMM_CFG_LOW_MASK        0x03ffu         /* pull[1:0], func[5:2], drv[8:6], oe[9] */
#define VENICE_TLMM_CFG_OE              (1u << 9)
#define VENICE_TLMM_CFG_EGPIO_PRESENT   (1u << 11)
#define VENICE_TLMM_CFG_EGPIO_ENABLE    (1u << 12)
#define VENICE_TLMM_IO_IN               (1u << 0)
#define VENICE_TLMM_IO_OUT              (1u << 1)

/* SE5 GENI status busy mask: M_GENI_CMD_ACTIVE [0] | S_GENI_CMD_ACTIVE [12] */
#define VENICE_SE_STATUS_BUSY_MASK      0x00001001u
#define VENICE_BAT_I2C5_BUS_HZ          400000u

/* TI BQ27Z561 standard 7-bit I2C address & 16-bit LE registers */
#define VENICE_BQ27Z561_ADDR            0x55u
#define VENICE_BQ_REG_CTRL              0x00u
#define VENICE_BQ_REG_TEMP              0x06u
#define VENICE_BQ_REG_VOLT              0x08u
#define VENICE_BQ_REG_FLAGS             0x0au
#define VENICE_BQ_REG_CURR              0x0cu
#define VENICE_BQ_REG_RM                0x10u
#define VENICE_BQ_REG_FCC               0x12u
#define VENICE_BQ_REG_CC                0x2au
#define VENICE_BQ_REG_RSOC              0x2cu
#define VENICE_BQ_REG_SOH               0x2eu
#define VENICE_BQ_REG_DC                0x3cu

/* BatteryStatus / Flags bits (verified in bq27z561.ko <fg_read_status>) */
#define VENICE_BQ_FLAG_TD               (1u << 4)
#define VENICE_BQ_FLAG_FC               (1u << 5)
#define VENICE_BQ_FLAG_DSG              (1u << 6)
#define VENICE_BQ_FLAG_TC               (1u << 9)

/* Southchip SC8585/SC8581 master @ 0x6e on i2c5@a94000 (verified in sc8581.ko) */
#define VENICE_SC8585_ADDR              0x6eu
#define VENICE_SC8585_REG_CTRL1         0x0bu
#define VENICE_SC8585_REG_OVPGATE       0x0fu
#define VENICE_SC8585_REG_INT_STAT      0x10u
#define VENICE_SC8585_REG_INT_FLAG      0x11u
#define VENICE_SC8585_REG_ADC_CTRL      0x15u
#define VENICE_SC8585_REG_ADC_FN_DIS    0x16u
#define VENICE_SC8585_REG_VBUS_ADC      0x19u
#define VENICE_SC8585_REG_VUSB_ADC      0x1bu
#define VENICE_SC8585_REG_DEV_ID        0x6eu
#define VENICE_SC8585_STAT_USB_PRESENT  (1u << 0)
#define VENICE_SC8585_STAT_WPC_PRESENT  (1u << 1)
#define VENICE_SC8585_OVP_GATE_ON       (1u << 7)
#define VENICE_SC8585_ADC_EN            (1u << 7)
#define VENICE_SC8585_MAX_VBUS_MV       30000u
#define VENICE_USB_TYPE_WIRELESS        100

/*
 * Southchip SC96281 wireless charger receiver @ 0x33 on i2c23@1a90000 (QUP4 SE4,
 * GPIOs 161/162 qup4_se4_l0/l1). Verified against inputs/xiaomi/dt/vendor_boot-0..3-merged.dts:
 *   - sc96281@33 carries status = "disabled" across all 4 M261DB DTBs
 *   - nu1671@34 carries status = "ok" on the same bus
 * Strictly read-only: never writes SC96281 or guesses unverified QUP4 GCC clock offsets.
 */
#define VENICE_SC96281_ADDR             0x33u
#define VENICE_SC96281_BUS_PHYS         ((vm_offset_t)0x01a90000ULL)
#define VENICE_SC96281_DTS_DISABLED     1u

enum venice_ext_power_source {
	VENICE_EXT_SRC_NONE        = 0,
	VENICE_EXT_SRC_SC8585_USB  = 1,
	VENICE_EXT_SRC_SC8585_WPC  = 2,
	VENICE_EXT_SRC_SC96281_WPC = 3,
	VENICE_EXT_SRC_FG_FALLBACK = 4,
};

struct venice_sc96281_status {
	bool        dts_disabled;
	bool        probed;
	bool        valid;
	bool        rx_online;
	uint16_t    chip_id;
	int32_t     vout_mv;            /* -1 when unavailable */
	int32_t     iout_ma;            /* -1 when unavailable */
	const char *err;
};

/*
 * Unified read-only battery health telemetry aligned to BoardBattery.cpp / IOPMPowerSource.
 */
struct venice_battery_health {
	uint32_t cycle_count;             /* IOPMPowerSource: CycleCount */
	uint32_t design_capacity_mah;     /* IOPMPowerSource: DesignCapacity */
	uint32_t full_charge_capacity_mah;/* IOPMPowerSource: AppleRawMaxCapacity / NominalChargeCapacity */
	uint32_t remaining_capacity_mah;  /* IOPMPowerSource: AppleRawCurrentCapacity */
	uint32_t health_pct;              /* 0 = unknown, 1..100 = SOH or FCC/DC % */
	uint32_t rsoc_pct;                /* IOPMPowerSource: CurrentCapacity (0..100) */
	uint32_t voltage_mv;              /* IOPMPowerSource: Voltage */
	int32_t  current_ma;              /* IOPMPowerSource: Amperage (+ = charging) */
	int32_t  temp_c;                  /* rounded Celsius, -273 when unknown */
	int32_t  temp_hundredths_c;       /* IOPMPowerSource: Temperature */
	uint8_t  external_power;          /* IOPMPowerSource: ExternalConnected */
	uint8_t  charging;                /* IOPMPowerSource: IsCharging */
	uint8_t  power_status;            /* POWER_SUPPLY_STATUS_* (1 chg, 2 dsg, 3 hold, 4 full) */
	uint8_t  ext_source;              /* enum venice_ext_power_source */
	uint8_t  sc8585_valid;
	uint8_t  sc96281_present;
	uint8_t  sc96281_dts_disabled;
	uint8_t  reserved;
	int32_t  sc8585_vbus_mv;          /* -1 when unavailable */
	int32_t  sc8585_vusb_mv;          /* -1 when unavailable */
};

static inline const char *
venice_ext_source_word(uint8_t src)
{
	switch (src) {
	case VENICE_EXT_SRC_SC8585_USB:  return "sc8585_usb";
	case VENICE_EXT_SRC_SC8585_WPC:  return "sc8585_wpc";
	case VENICE_EXT_SRC_SC96281_WPC: return "sc96281_wpc";
	case VENICE_EXT_SRC_FG_FALLBACK: return "fg_fallback";
	default:                         return "none";
	}
}

static inline void
venice_sc96281_init_dts_disabled(struct venice_sc96281_status *out)
{
	if (out == NULL) {
		return;
	}
	out->dts_disabled = true;
	out->probed = false;
	out->valid = false;
	out->rx_online = false;
	out->chip_id = 0u;
	out->vout_mv = -1;
	out->iout_ma = -1;
	out->err = "dts_disabled";
}

static inline uint32_t
venice_battery_compute_health_pct(uint16_t soh_pct, uint16_t fcc_mah, uint16_t dc_mah)
{
	if (soh_pct >= 1u && soh_pct <= 100u) {
		return soh_pct;
	}
	if (fcc_mah > 0u && dc_mah > 0u) {
		uint32_t pct = ((uint32_t)fcc_mah * 100u + (uint32_t)dc_mah / 2u) / (uint32_t)dc_mah;
		if (pct > 100u) {
			pct = 100u;
		}
		return pct == 0u ? 1u : pct;
	}
	return 0u;
}

#ifdef KERNEL
int hakios_battery_get_health(struct venice_battery_health *out);
#endif

#define VENICE_BQ_MAX_VOLT_MV           10000u
#define VENICE_BQ_MAX_CAP_MAH           15000u
#define VENICE_BQ_MAX_CURRENT_MA        25000
#define VENICE_BQ_BITBANG_HALF_US       3u
#define VENICE_BQ_SCL_STRETCH_US        500u
#define VENICE_GCC_WAIT_US              500u
#define VENICE_BQ_TBUF_US               100u    /* TI BQ27Z561 datasheet tBUF >= 66 us between STOP and next START */
#define VENICE_BQ_MAX_RETRIES           2u      /* bounded retries on transient bus-busy / NACK / arb-lost */
#define VENICE_BQ_RETRY_BACKOFF_US      500u

enum venice_i2c_xfer_mode {
	VENICE_I2C_MODE_NONE = 0,
	VENICE_I2C_MODE_FIFO = 1,
	VENICE_I2C_MODE_BITBANG = 2,
};

struct venice_bat_mmio {
	vm_offset_t gcc_va;
	vm_offset_t qup_common_va;
	vm_offset_t se_va;
	vm_offset_t tlmm_va;
};

struct venice_bat_audit {
	uint32_t ctl52, io52, ctl53, io53;
	uint32_t gcc_vote;
	uint32_t cbcr_2x, cbcr_core, cbcr_maxi, cbcr_sahb, cbcr_s5;
	uint32_t cmd_rcgr, cfg_rcgr;
	uint32_t qup_hw_ver;
	uint32_t fw_rev, if_dis, se_status, dma_mode_en;
	uint32_t attempts;
	uint32_t opt_errors;
	enum venice_i2c_xfer_mode mode;
	const char *block_reason;
};

struct venice_sc8585_status {
	bool        probed;
	bool        valid;
	bool        int_stat_ff;        /* true when INT_STAT(0x10) returned anomalous 0xff */
	uint8_t     dev_id;
	uint8_t     int_stat;
	uint8_t     ovpgate;
	uint8_t     adc_ctrl;
	uint8_t     reg0b;              /* diagnostic snapshot when int_stat_ff */
	uint8_t     reg11;
	uint8_t     reg16;
	bool        usb_present;
	bool        wpc_present;
	int32_t     vbus_mv;            /* -1 when ADC disabled or unavailable */
	int32_t     vusb_mv;            /* -1 when ADC disabled or unavailable */
	const char *err;
};

struct venice_bq27z561_sample {
	uint16_t ctrl_status;
	uint16_t temp_01k;
	uint16_t voltage_mv;
	uint16_t flags;
	int16_t  current_ma;            /* TI native: > 0 charging, < 0 discharging */
	uint16_t rm_mah;
	uint16_t fcc_mah;
	uint16_t dc_mah;
	uint16_t cycle_count;
	uint16_t rsoc_percent;
	uint16_t soh_percent;
	int32_t  temp_tenths_c;         /* (int32_t)temp_01k - 2730 */
	int32_t  power_status;          /* POWER_SUPPLY_STATUS_*: 1 chg, 2 dsg, 3 not_chg, 4 full */
	int32_t  external;
	int32_t  charging;
	bool     ext_probed;
	bool     ext_valid;
	bool     ext_int_stat_ff;
	uint8_t  ext_dev_id;
	uint8_t  ext_int_stat;
	uint8_t  ext_ovpgate;
	uint8_t  ext_adc_ctrl;
	uint8_t  ext_reg0b;
	uint8_t  ext_reg11;
	uint8_t  ext_reg16;
	bool     ext_usb_present;
	bool     ext_wpc_present;
	int32_t  ext_vbus_mv;
	int32_t  ext_vusb_mv;
	const char *ext_err;
	enum venice_i2c_xfer_mode mode;
};

static inline void
venice_battery_build_health(const struct venice_bq27z561_sample *s,
    const struct venice_sc96281_status *wlc, int32_t temp_c,
    struct venice_battery_health *out)
{
	uint8_t ext_src = VENICE_EXT_SRC_NONE;
	bool wlc_online = (wlc != NULL && wlc->valid && wlc->rx_online);

	if (out == NULL || s == NULL) {
		return;
	}
	out->cycle_count = s->cycle_count;
	out->design_capacity_mah = s->dc_mah;
	out->full_charge_capacity_mah = s->fcc_mah;
	out->remaining_capacity_mah = s->rm_mah;
	out->health_pct = venice_battery_compute_health_pct(s->soh_percent, s->fcc_mah, s->dc_mah);
	out->rsoc_pct = s->rsoc_percent;
	out->voltage_mv = s->voltage_mv;
	out->current_ma = s->current_ma;
	out->temp_c = temp_c;
	out->temp_hundredths_c = (temp_c == -273) ? -27300 : s->temp_tenths_c * 10;
	out->sc8585_valid = s->ext_valid ? 1u : 0u;
	out->sc8585_vbus_mv = s->ext_vbus_mv;
	out->sc8585_vusb_mv = s->ext_vusb_mv;
	out->sc96281_present = (wlc != NULL && wlc->valid) ? 1u : 0u;
	out->sc96281_dts_disabled = (wlc == NULL || wlc->dts_disabled) ? 1u : 0u;
	out->reserved = 0u;

	if (s->ext_valid && s->ext_usb_present) {
		ext_src = VENICE_EXT_SRC_SC8585_USB;
	} else if (s->ext_valid && s->ext_wpc_present) {
		ext_src = VENICE_EXT_SRC_SC8585_WPC;
	} else if (wlc_online) {
		ext_src = VENICE_EXT_SRC_SC96281_WPC;
	} else if (s->external != 0) {
		ext_src = VENICE_EXT_SRC_FG_FALLBACK;
	}
	out->ext_source = ext_src;
	out->external_power = (s->external != 0 || wlc_online) ? 1u : 0u;
	out->charging = s->charging != 0 ? 1u : 0u;
	out->power_status = (uint8_t)s->power_status;
	if (wlc_online && s->external == 0) {
		if (s->rsoc_percent >= 100u && s->current_ma <= 0) {
			out->power_status = 4u;
			out->charging = 0u;
		} else if (s->current_ma > 0) {
			out->power_status = 1u;
			out->charging = 1u;
		} else {
			out->power_status = 3u;
			out->charging = 0u;
		}
	}
}

/*
 * Map verified SC8585 external-power telemetry onto struct hakios_battery_state
 * adapter fields consumed by BoardBattery.cpp (IOPMPowerSource AdapterDetails).
 * Only reports voltage when positive and <= VENICE_SC8585_MAX_VBUS_MV; never
 * fabricates adapter current (SC8585 probe does not read IBUS ADC).
 */
static inline void
venice_battery_fill_adapter_state(const struct venice_battery_health *h,
    int32_t *usb_type_out, int32_t *usb_voltage_uv_out, int32_t *usb_current_ua_out)
{
	int32_t mv = 0;

	if (usb_type_out != NULL) {
		*usb_type_out = 0;
	}
	if (usb_voltage_uv_out != NULL) {
		*usb_voltage_uv_out = 0;
	}
	if (usb_current_ua_out != NULL) {
		*usb_current_ua_out = 0;
	}
	if (h == NULL || h->external_power == 0u) {
		return;
	}
	if (h->ext_source == VENICE_EXT_SRC_SC8585_USB) {
		if (h->sc8585_vbus_mv > 0 && (uint32_t)h->sc8585_vbus_mv <= VENICE_SC8585_MAX_VBUS_MV) {
			mv = h->sc8585_vbus_mv;
		} else if (h->sc8585_vusb_mv > 0 && (uint32_t)h->sc8585_vusb_mv <= VENICE_SC8585_MAX_VBUS_MV) {
			mv = h->sc8585_vusb_mv;
		}
		if (usb_voltage_uv_out != NULL) {
			*usb_voltage_uv_out = mv * 1000;
		}
		if (usb_type_out != NULL) {
			/* 6 = POWER_SUPPLY_USB_TYPE_PD (HV >= 8V), 5 = USB_TYPE_C (SM8950 Type-C port) */
			*usb_type_out = (mv >= 8000) ? 6 : 5;
		}
	} else if (h->ext_source == VENICE_EXT_SRC_SC8585_WPC ||
	    h->ext_source == VENICE_EXT_SRC_SC96281_WPC) {
		if (usb_type_out != NULL) {
			*usb_type_out = VENICE_USB_TYPE_WIRELESS;
		}
	}
}

struct venice_bq_reg_slot {
	uint8_t reg;
	uint8_t field_index;
	bool    required;
};

static const struct venice_bq_reg_slot venice_bq_reg_table[] __attribute__((unused)) = {
	{ VENICE_BQ_REG_VOLT,  0, true  },  /* Voltage first: fast liveness check */
	{ VENICE_BQ_REG_TEMP,  1, true  },
	{ VENICE_BQ_REG_CURR,  2, true  },
	{ VENICE_BQ_REG_RSOC,  3, true  },
	{ VENICE_BQ_REG_FLAGS, 4, true  },
	{ VENICE_BQ_REG_RM,    5, true  },
	{ VENICE_BQ_REG_FCC,   6, true  },
	{ VENICE_BQ_REG_DC,    7, false },  /* Optional diagnostic registers: degrade to 0 on NACK */
	{ VENICE_BQ_REG_CC,    8, false },
	{ VENICE_BQ_REG_SOH,   9, false },
	{ VENICE_BQ_REG_CTRL,  10, false },
};

static inline bool
venice_bat_reg_dead(uint32_t v)
{
	return v == 0xffffffffu;
}

static inline bool
venice_tlmm_apps_owned(uint32_t ctl)
{
	if ((ctl & VENICE_TLMM_CFG_EGPIO_PRESENT) == 0u) {
		return true;
	}
	return (ctl & VENICE_TLMM_CFG_EGPIO_ENABLE) != 0u;
}

static inline uint32_t
venice_tlmm_pin_cfg(uint32_t orig_ctl, uint32_t func, bool oe)
{
	uint32_t high = orig_ctl & ~VENICE_TLMM_CFG_LOW_MASK;
	uint32_t val = high | VENICE_TLMM_PULL_UP | ((func & 0xfu) << 2);

	if (oe) {
		val |= VENICE_TLMM_CFG_OE;
	}
	if ((orig_ctl & VENICE_TLMM_CFG_EGPIO_PRESENT) != 0u) {
		val |= VENICE_TLMM_CFG_EGPIO_ENABLE;
	}
	return val;
}

static inline void
venice_bat_zero_bytes(void *dst, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;

	for (size_t i = 0; i < len; i++) {
		p[i] = 0u;
	}
}

struct venice_bat_clk_save {
	vm_offset_t gcc_va;
	bool        vote_modified;
	uint32_t    orig_vote;
	bool        rcg_modified;
	uint32_t    orig_cmd_rcgr;
	uint32_t    orig_cfg_rcgr;
	uint32_t    orig_m, orig_n, orig_d;
	uint32_t    source_hz;
};

static inline bool
venice_bat_wait_mask(vm_offset_t reg, uint32_t mask, uint32_t expect, uint32_t timeout_us)
{
	for (uint32_t waited = 0; waited <= timeout_us; waited += 10u) {
		if ((rd(reg) & mask) == expect) {
			return true;
		}
		if (waited >= timeout_us) {
			break;
		}
		spin_us(10u);
	}
	return false;
}

static inline void
venice_bat_gcc_restore(struct venice_bat_clk_save *save)
{
	if (save->gcc_va == 0) {
		return;
	}
	if (save->rcg_modified) {
		wr(save->gcc_va + VENICE_BAT_GCC_S5_CFG_RCGR, save->orig_cfg_rcgr);
		wr(save->gcc_va + VENICE_BAT_GCC_S5_M, save->orig_m);
		wr(save->gcc_va + VENICE_BAT_GCC_S5_N, save->orig_n);
		wr(save->gcc_va + VENICE_BAT_GCC_S5_D, save->orig_d);
		wr(save->gcc_va + VENICE_BAT_GCC_S5_CMD_RCGR,
		    (save->orig_cmd_rcgr & ~VENICE_GCC_RCG_ROOT_OFF) | VENICE_GCC_RCG_UPDATE);
		(void)venice_bat_wait_mask(save->gcc_va + VENICE_BAT_GCC_S5_CMD_RCGR,
		    VENICE_GCC_RCG_UPDATE, 0u, VENICE_GCC_WAIT_US);
		save->rcg_modified = false;
	}
	if (save->vote_modified) {
		wr(save->gcc_va + VENICE_BAT_GCC_VOTE_REG, save->orig_vote);
		save->vote_modified = false;
	}
}

static inline const char *
venice_bat_gcc_acquire(const struct venice_bat_mmio *mm, struct venice_bat_audit *audit,
    struct venice_bat_clk_save *save)
{
	bool is_xo;

	venice_bat_zero_bytes(save, sizeof(*save));
	save->gcc_va = mm->gcc_va;
	if (mm->gcc_va == 0) {
		return "no_gcc_map";
	}

	save->orig_vote = rd(mm->gcc_va + VENICE_BAT_GCC_VOTE_REG);
	save->orig_cmd_rcgr = rd(mm->gcc_va + VENICE_BAT_GCC_S5_CMD_RCGR);
	save->orig_cfg_rcgr = rd(mm->gcc_va + VENICE_BAT_GCC_S5_CFG_RCGR);
	save->orig_m = rd(mm->gcc_va + VENICE_BAT_GCC_S5_M);
	save->orig_n = rd(mm->gcc_va + VENICE_BAT_GCC_S5_N);
	save->orig_d = rd(mm->gcc_va + VENICE_BAT_GCC_S5_D);

	audit->gcc_vote = save->orig_vote;
	audit->cmd_rcgr = save->orig_cmd_rcgr;
	audit->cfg_rcgr = save->orig_cfg_rcgr;
	audit->cbcr_2x = rd(mm->gcc_va + VENICE_BAT_GCC_CBCR_2X);
	audit->cbcr_core = rd(mm->gcc_va + VENICE_BAT_GCC_CBCR_CORE);
	audit->cbcr_maxi = rd(mm->gcc_va + VENICE_BAT_GCC_CBCR_MAXI);
	audit->cbcr_sahb = rd(mm->gcc_va + VENICE_BAT_GCC_CBCR_SAHB);
	audit->cbcr_s5 = rd(mm->gcc_va + VENICE_BAT_GCC_CBCR_S5);

	if (venice_bat_reg_dead(save->orig_vote) || venice_bat_reg_dead(audit->cbcr_s5) ||
	    venice_bat_reg_dead(save->orig_cfg_rcgr)) {
		return "gcc_dead";
	}

	is_xo = (save->orig_cfg_rcgr & 0x371eu) == 0u; /* src=0 (XO), mode=0, div<=1 */
	if (!is_xo) {
		if (!venice_bat_wait_mask(mm->gcc_va + VENICE_BAT_GCC_S5_CMD_RCGR,
		    VENICE_GCC_RCG_UPDATE, 0u, VENICE_GCC_WAIT_US)) {
			return "rcg_busy";
		}
	}

	if ((save->orig_vote & VENICE_BAT_GCC_VOTE_MASK) != VENICE_BAT_GCC_VOTE_MASK) {
		wr(mm->gcc_va + VENICE_BAT_GCC_VOTE_REG, save->orig_vote | VENICE_BAT_GCC_VOTE_MASK);
		save->vote_modified = true;
	}

	if (!is_xo) {
		wr(mm->gcc_va + VENICE_BAT_GCC_S5_CFG_RCGR, 0u);
		wr(mm->gcc_va + VENICE_BAT_GCC_S5_M, 0u);
		wr(mm->gcc_va + VENICE_BAT_GCC_S5_N, 0u);
		wr(mm->gcc_va + VENICE_BAT_GCC_S5_D, 0u);
		wr(mm->gcc_va + VENICE_BAT_GCC_S5_CMD_RCGR,
		    (save->orig_cmd_rcgr & ~VENICE_GCC_RCG_ROOT_OFF) | VENICE_GCC_RCG_UPDATE);
		save->rcg_modified = true;
		if (!venice_bat_wait_mask(mm->gcc_va + VENICE_BAT_GCC_S5_CMD_RCGR,
		    VENICE_GCC_RCG_UPDATE, 0u, VENICE_GCC_WAIT_US)) {
			venice_bat_gcc_restore(save);
			return "rcg_update_timeout";
		}
	}
	save->source_hz = 19200000u;

	if (!venice_bat_wait_mask(mm->gcc_va + VENICE_BAT_GCC_CBCR_2X, VENICE_GCC_CBCR_CLK_OFF, 0u, VENICE_GCC_WAIT_US) ||
	    !venice_bat_wait_mask(mm->gcc_va + VENICE_BAT_GCC_CBCR_CORE, VENICE_GCC_CBCR_CLK_OFF, 0u, VENICE_GCC_WAIT_US) ||
	    !venice_bat_wait_mask(mm->gcc_va + VENICE_BAT_GCC_CBCR_S5, VENICE_GCC_CBCR_CLK_OFF, 0u, VENICE_GCC_WAIT_US)) {
		audit->cbcr_2x = rd(mm->gcc_va + VENICE_BAT_GCC_CBCR_2X);
		audit->cbcr_core = rd(mm->gcc_va + VENICE_BAT_GCC_CBCR_CORE);
		audit->cbcr_s5 = rd(mm->gcc_va + VENICE_BAT_GCC_CBCR_S5);
		venice_bat_gcc_restore(save);
		return "clk_off";
	}
	return NULL;
}

/* Open-drain TLMM bit-bang fallback when SE5 firmware disabled FIFO (GPI-DMA mode) */
struct venice_bat_tlmm_save {
	vm_offset_t tlmm_va;
	bool        saved;
	bool        io_written;
	uint32_t    ctl52, io52, ctl53, io53;
};

static inline void
venice_tlmm_save_init(const struct venice_bat_mmio *mm, struct venice_bat_tlmm_save *ts,
    struct venice_bat_audit *audit)
{
	venice_bat_zero_bytes(ts, sizeof(*ts));
	ts->tlmm_va = mm->tlmm_va;
	ts->ctl52 = rd(mm->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_CTL_OFF);
	ts->io52 = rd(mm->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_IO_OFF);
	ts->ctl53 = rd(mm->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_CTL_OFF);
	ts->io53 = rd(mm->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_IO_OFF);
	ts->saved = true;

	audit->ctl52 = ts->ctl52;
	audit->io52 = ts->io52;
	audit->ctl53 = ts->ctl53;
	audit->io53 = ts->io53;
}

static inline void
venice_tlmm_restore(struct venice_bat_tlmm_save *ts)
{
	if (ts->tlmm_va == 0 || !ts->saved) {
		return;
	}
	wr(ts->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_CTL_OFF, ts->ctl52);
	wr(ts->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_CTL_OFF, ts->ctl53);
	if (ts->io_written) {
		wr(ts->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_IO_OFF, ts->io52);
		wr(ts->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_IO_OFF, ts->io53);
		ts->io_written = false;
	}
}

static inline void
venice_bb_sda(struct venice_bat_tlmm_save *ts, bool high)
{
	if (!high) {
		wr(ts->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_IO_OFF, 0u);
		ts->io_written = true;
		wr(ts->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_CTL_OFF,
		    venice_tlmm_pin_cfg(ts->ctl52, VENICE_TLMM_FUNC_GPIO, true));
	} else {
		wr(ts->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_CTL_OFF,
		    venice_tlmm_pin_cfg(ts->ctl52, VENICE_TLMM_FUNC_GPIO, false));
	}
}

static inline bool
venice_bb_sda_in(const struct venice_bat_tlmm_save *ts)
{
	return (rd(ts->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_IO_OFF) & VENICE_TLMM_IO_IN) != 0u;
}

static inline void
venice_bb_scl_low(struct venice_bat_tlmm_save *ts)
{
	wr(ts->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_IO_OFF, 0u);
	ts->io_written = true;
	wr(ts->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_CTL_OFF,
	    venice_tlmm_pin_cfg(ts->ctl53, VENICE_TLMM_FUNC_GPIO, true));
}

static inline bool
venice_bb_scl_high(const struct venice_bat_tlmm_save *ts)
{
	uint64_t deadline = now_us() + VENICE_BQ_SCL_STRETCH_US;

	wr(ts->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_CTL_OFF,
	    venice_tlmm_pin_cfg(ts->ctl53, VENICE_TLMM_FUNC_GPIO, false));
	for (;;) {
		if ((rd(ts->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_IO_OFF) & VENICE_TLMM_IO_IN) != 0u) {
			return true;
		}
		if (now_us() >= deadline) {
			return false;
		}
		spin_us(2u);
	}
}

static inline bool
venice_bb_start(struct venice_bat_tlmm_save *ts)
{
	venice_bb_sda(ts, true);
	if (!venice_bb_scl_high(ts)) {
		return false;
	}
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	if (!venice_bb_sda_in(ts)) {
		return false;
	}
	venice_bb_sda(ts, false);
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	venice_bb_scl_low(ts);
	return true;
}

static inline bool
venice_bb_stop(struct venice_bat_tlmm_save *ts)
{
	venice_bb_sda(ts, false);
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	if (!venice_bb_scl_high(ts)) {
		venice_bb_sda(ts, true);
		return false;
	}
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	venice_bb_sda(ts, true);
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	return true;
}

static inline bool
venice_bb_tx_byte(struct venice_bat_tlmm_save *ts, uint8_t byte, bool *acked)
{
	for (int bit = 7; bit >= 0; bit--) {
		venice_bb_sda(ts, ((byte >> bit) & 1u) != 0u);
		spin_us(VENICE_BQ_BITBANG_HALF_US);
		if (!venice_bb_scl_high(ts)) {
			return false;
		}
		spin_us(VENICE_BQ_BITBANG_HALF_US);
		venice_bb_scl_low(ts);
	}
	venice_bb_sda(ts, true);
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	if (!venice_bb_scl_high(ts)) {
		return false;
	}
	*acked = !venice_bb_sda_in(ts);
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	venice_bb_scl_low(ts);
	return true;
}

static inline bool
venice_bb_rx_byte(struct venice_bat_tlmm_save *ts, bool send_ack, uint8_t *out)
{
	uint8_t v = 0u;

	venice_bb_sda(ts, true);
	for (int bit = 7; bit >= 0; bit--) {
		spin_us(VENICE_BQ_BITBANG_HALF_US);
		if (!venice_bb_scl_high(ts)) {
			return false;
		}
		if (venice_bb_sda_in(ts)) {
			v |= (uint8_t)(1u << bit);
		}
		spin_us(VENICE_BQ_BITBANG_HALF_US);
		venice_bb_scl_low(ts);
	}
	venice_bb_sda(ts, !send_ack);
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	if (!venice_bb_scl_high(ts)) {
		return false;
	}
	spin_us(VENICE_BQ_BITBANG_HALF_US);
	venice_bb_scl_low(ts);
	venice_bb_sda(ts, true);
	*out = v;
	return true;
}

static inline const char *
venice_bb_read_reg16(struct venice_bat_tlmm_save *ts, uint8_t addr, uint8_t reg, uint16_t *out)
{
	bool ack = false;
	uint8_t lo = 0u, hi = 0u;
	const char *err = NULL;

	if (!venice_bb_start(ts)) {
		err = "bb_bus_busy";
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, (uint8_t)(addr << 1), &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_ADDR_NACK;
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, reg, &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_DATA_NACK;
		goto stop_out;
	}
	if (!venice_bb_start(ts)) {
		err = "bb_sr_bus_busy";
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, (uint8_t)((addr << 1) | 1u), &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_ADDR_NACK;
		goto stop_out;
	}
	if (!venice_bb_rx_byte(ts, true, &lo) || !venice_bb_rx_byte(ts, false, &hi)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	*out = (uint16_t)((uint32_t)lo | ((uint32_t)hi << 8));

stop_out:
	(void)venice_bb_stop(ts);
	return err;
}

static inline bool
venice_sc8585_dev_id_valid(uint8_t id)
{
	/* Verified from vendor_dlkm sc8581.ko <cp_charge_detect_device> */
	return id == 0x61u || id == 0x68u || id == 0x81u || id == 0x85u;
}

static inline int32_t
venice_sc8585_adc_mv(uint8_t hi, uint8_t lo)
{
	uint32_t raw = ((uint32_t)hi << 8) | (uint32_t)lo;
	uint32_t mv = (raw * 625u) / 100u; /* 6.25 mV/LSB (sc8581.ko cp_get_adc_data ch 1/2) */

	if (mv > VENICE_SC8585_MAX_VBUS_MV) {
		return -1;
	}
	return (int32_t)mv;
}

static inline const char *
venice_bb_read_reg8(struct venice_bat_tlmm_save *ts, uint8_t addr, uint8_t reg, uint8_t *out)
{
	bool ack = false;
	uint8_t val = 0u;
	const char *err = NULL;

	if (!venice_bb_start(ts)) {
		err = "bb_bus_busy";
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, (uint8_t)(addr << 1), &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_ADDR_NACK;
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, reg, &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_DATA_NACK;
		goto stop_out;
	}
	if (!venice_bb_start(ts)) {
		err = "bb_sr_bus_busy";
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, (uint8_t)((addr << 1) | 1u), &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_ADDR_NACK;
		goto stop_out;
	}
	if (!venice_bb_rx_byte(ts, false, &val)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	*out = val;

stop_out:
	(void)venice_bb_stop(ts);
	return err;
}

static inline const char *
venice_bb_read_reg16_be(struct venice_bat_tlmm_save *ts, uint8_t addr, uint8_t reg, uint8_t out[2])
{
	bool ack = false;
	const char *err = NULL;

	if (!venice_bb_start(ts)) {
		err = "bb_bus_busy";
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, (uint8_t)(addr << 1), &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_ADDR_NACK;
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, reg, &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_DATA_NACK;
		goto stop_out;
	}
	if (!venice_bb_start(ts)) {
		err = "bb_sr_bus_busy";
		goto stop_out;
	}
	if (!venice_bb_tx_byte(ts, (uint8_t)((addr << 1) | 1u), &ack)) {
		err = "bb_scl_timeout";
		goto stop_out;
	}
	if (!ack) {
		err = GENI_I2C_SAYS_ADDR_NACK;
		goto stop_out;
	}
	if (!venice_bb_rx_byte(ts, true, &out[0]) || !venice_bb_rx_byte(ts, false, &out[1])) {
		err = "bb_scl_timeout";
		goto stop_out;
	}

stop_out:
	(void)venice_bb_stop(ts);
	return err;
}

/* Strictly read-only SC8585/SC8581 external-power probe (FIFO mode).
 * Default (allow_adc_pulse == false): zero writes ever.
 * Opt-in (battery_sc8585_adc=1): toggles ADC_CTRL(0x15) bit 7 on briefly to read
 * VBUS_ADC(0x19)/VUSB_ADC(0x1b), then unconditionally restores original 0x15. */
static inline void
venice_sc8585_read_fifo_ex(struct hakios_geni_i2c *i2c, struct venice_sc8585_status *ext, bool allow_adc_pulse)
{
	uint8_t dev_id = 0u, int_stat = 0u, ovp = 0u, adc_ctrl = 0u, adc_buf[2] = { 0u, 0u };
	bool ovp_ok = false;
	const char *rerr;

	venice_bat_zero_bytes(ext, sizeof(*ext));
	ext->probed = true;
	ext->vbus_mv = -1;
	ext->vusb_mv = -1;

	spin_us(VENICE_BQ_TBUF_US);
	rerr = hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_DEV_ID, &dev_id, 1u);
	if (rerr != NULL) {
		ext->err = rerr;
		return;
	}
	ext->dev_id = dev_id;
	if (!venice_sc8585_dev_id_valid(dev_id)) {
		ext->err = "bad_dev_id";
		return;
	}

	spin_us(VENICE_BQ_TBUF_US);
	rerr = hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_INT_STAT, &int_stat, 1u);
	if (rerr != NULL) {
		ext->err = rerr;
		return;
	}
	ext->int_stat = int_stat;
	ext->valid = true;

	spin_us(VENICE_BQ_TBUF_US);
	if (hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_OVPGATE, &ovp, 1u) == NULL) {
		ext->ovpgate = ovp;
		ovp_ok = true;
	}
	if (int_stat == 0xffu) {
		/* r1001..r1068 observation on id=0x68: INT_STAT(0x10) stuck at 0xff while OVPGATE(0x0f)=0x80
		 * and ADC_CTRL(0x15)=0x00 read cleanly. Do NOT assert phantom dual usb=1,wpc=1; corroborate
		 * USB presence from OVPGATE bit 7 and capture read-only diagnostic regs 0x0b/0x11/0x16. */
		ext->int_stat_ff = true;
		ext->usb_present = ovp_ok && ((ovp & VENICE_SC8585_OVP_GATE_ON) != 0u);
		ext->wpc_present = false;
		spin_us(VENICE_BQ_TBUF_US);
		(void)hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_CTRL1, &ext->reg0b, 1u);
		spin_us(VENICE_BQ_TBUF_US);
		(void)hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_INT_FLAG, &ext->reg11, 1u);
		spin_us(VENICE_BQ_TBUF_US);
		(void)hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_ADC_FN_DIS, &ext->reg16, 1u);
	} else {
		ext->usb_present = (int_stat & VENICE_SC8585_STAT_USB_PRESENT) != 0u;
		ext->wpc_present = (int_stat & VENICE_SC8585_STAT_WPC_PRESENT) != 0u;
	}

	spin_us(VENICE_BQ_TBUF_US);
	if (hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_ADC_CTRL, &adc_ctrl, 1u) == NULL) {
		bool pulsed = false;
		ext->adc_ctrl = adc_ctrl;
		if ((adc_ctrl & VENICE_SC8585_ADC_EN) == 0u && allow_adc_pulse) {
			uint8_t en_val = (uint8_t)(adc_ctrl | VENICE_SC8585_ADC_EN);
			spin_us(VENICE_BQ_TBUF_US);
			if (hakios_geni_i2c_write_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_ADC_CTRL, &en_val, 1u) == NULL) {
				pulsed = true;
				spin_us(15000u);
			}
		}
		if (((adc_ctrl & VENICE_SC8585_ADC_EN) != 0u) || pulsed) {
			spin_us(VENICE_BQ_TBUF_US);
			if (hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_VBUS_ADC, adc_buf, 2u) == NULL) {
				ext->vbus_mv = venice_sc8585_adc_mv(adc_buf[0], adc_buf[1]);
			}
			spin_us(VENICE_BQ_TBUF_US);
			if (hakios_geni_i2c_read_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_VUSB_ADC, adc_buf, 2u) == NULL) {
				ext->vusb_mv = venice_sc8585_adc_mv(adc_buf[0], adc_buf[1]);
			}
		}
		if (pulsed) {
			spin_us(VENICE_BQ_TBUF_US);
			(void)hakios_geni_i2c_write_reg(i2c, VENICE_SC8585_ADDR, VENICE_SC8585_REG_ADC_CTRL, &adc_ctrl, 1u);
		}
	}
}

static inline void
venice_sc8585_read_fifo(struct hakios_geni_i2c *i2c, struct venice_sc8585_status *ext)
{
	venice_sc8585_read_fifo_ex(i2c, ext, false);
}

/* Strictly read-only SC8585/SC8581 external-power probe (bitbang fallback). Never writes any register. */
static inline void
venice_sc8585_read_bb(struct venice_bat_tlmm_save *ts, struct venice_sc8585_status *ext)
{
	uint8_t dev_id = 0u, int_stat = 0u, ovp = 0u, adc_ctrl = 0u, adc_buf[2] = { 0u, 0u };
	const char *rerr;

	venice_bat_zero_bytes(ext, sizeof(*ext));
	ext->probed = true;
	ext->vbus_mv = -1;
	ext->vusb_mv = -1;

	spin_us(VENICE_BQ_TBUF_US);
	rerr = venice_bb_read_reg8(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_DEV_ID, &dev_id);
	if (rerr != NULL) {
		ext->err = rerr;
		return;
	}
	ext->dev_id = dev_id;
	if (!venice_sc8585_dev_id_valid(dev_id)) {
		ext->err = "bad_dev_id";
		return;
	}

	spin_us(VENICE_BQ_TBUF_US);
	rerr = venice_bb_read_reg8(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_INT_STAT, &int_stat);
	if (rerr != NULL) {
		ext->err = rerr;
		return;
	}
	ext->int_stat = int_stat;
	ext->valid = true;

	spin_us(VENICE_BQ_TBUF_US);
	if (venice_bb_read_reg8(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_OVPGATE, &ovp) == NULL) {
		ext->ovpgate = ovp;
	}
	if (int_stat == 0xffu) {
		ext->int_stat_ff = true;
		ext->usb_present = (ovp & VENICE_SC8585_OVP_GATE_ON) != 0u;
		ext->wpc_present = false;
		spin_us(VENICE_BQ_TBUF_US);
		(void)venice_bb_read_reg8(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_CTRL1, &ext->reg0b);
		spin_us(VENICE_BQ_TBUF_US);
		(void)venice_bb_read_reg8(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_INT_FLAG, &ext->reg11);
		spin_us(VENICE_BQ_TBUF_US);
		(void)venice_bb_read_reg8(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_ADC_FN_DIS, &ext->reg16);
	} else {
		ext->usb_present = (int_stat & VENICE_SC8585_STAT_USB_PRESENT) != 0u;
		ext->wpc_present = (int_stat & VENICE_SC8585_STAT_WPC_PRESENT) != 0u;
	}
	spin_us(VENICE_BQ_TBUF_US);
	if (venice_bb_read_reg8(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_ADC_CTRL, &adc_ctrl) == NULL) {
		ext->adc_ctrl = adc_ctrl;
		if ((adc_ctrl & VENICE_SC8585_ADC_EN) != 0u) {
			spin_us(VENICE_BQ_TBUF_US);
			if (venice_bb_read_reg16_be(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_VBUS_ADC, adc_buf) == NULL) {
				ext->vbus_mv = venice_sc8585_adc_mv(adc_buf[0], adc_buf[1]);
			}
			spin_us(VENICE_BQ_TBUF_US);
			if (venice_bb_read_reg16_be(ts, VENICE_SC8585_ADDR, VENICE_SC8585_REG_VUSB_ADC, adc_buf) == NULL) {
				ext->vusb_mv = venice_sc8585_adc_mv(adc_buf[0], adc_buf[1]);
			}
		}
	}
}

static inline const char *
venice_bq27z561_decode_and_classify_ex(const uint16_t raw[11], enum venice_i2c_xfer_mode mode,
    const struct venice_sc8585_status *ext, struct venice_bq27z561_sample *out)
{
	uint16_t volt_mv = raw[0];
	uint16_t temp_01k = raw[1];
	int16_t curr_ma = (int16_t)raw[2];
	uint16_t rsoc_pct = raw[3];
	uint16_t flags = raw[4];
	uint16_t rm_mah = raw[5];
	uint16_t fcc_mah = raw[6];
	uint16_t dc_mah = raw[7];
	uint16_t cc = raw[8];
	uint16_t soh_pct = raw[9];
	uint16_t ctrl = raw[10];
	int32_t curr_clamped;

	if (volt_mv == 0xffffu && temp_01k == 0xffffu && raw[2] == 0xffffu && rsoc_pct == 0xffffu) {
		return "bus_ff";
	}
	if (volt_mv == 0u || volt_mv > VENICE_BQ_MAX_VOLT_MV) {
		return "bad_volt";
	}
	if (rsoc_pct > 100u) {
		return "bad_soc";
	}

	venice_bat_zero_bytes(out, sizeof(*out));
	out->ctrl_status = ctrl;
	out->temp_01k = temp_01k;
	out->voltage_mv = volt_mv;
	out->flags = flags;
	out->current_ma = curr_ma;
	out->rm_mah = rm_mah <= VENICE_BQ_MAX_CAP_MAH ? rm_mah : 0u;
	out->fcc_mah = fcc_mah <= VENICE_BQ_MAX_CAP_MAH ? fcc_mah : 0u;
	out->dc_mah = dc_mah <= VENICE_BQ_MAX_CAP_MAH ? dc_mah : 0u;
	out->cycle_count = cc;
	out->rsoc_percent = rsoc_pct;
	out->soh_percent = soh_pct <= 100u ? soh_pct : 0u;
	out->temp_tenths_c = (int32_t)temp_01k - 2730;
	out->ext_vbus_mv = -1;
	out->ext_vusb_mv = -1;
	out->mode = mode;

	if (ext != NULL) {
		out->ext_probed = ext->probed;
		out->ext_valid = ext->valid;
		out->ext_int_stat_ff = ext->int_stat_ff;
		out->ext_dev_id = ext->dev_id;
		out->ext_int_stat = ext->int_stat;
		out->ext_ovpgate = ext->ovpgate;
		out->ext_adc_ctrl = ext->adc_ctrl;
		out->ext_reg0b = ext->reg0b;
		out->ext_reg11 = ext->reg11;
		out->ext_reg16 = ext->reg16;
		out->ext_usb_present = ext->usb_present;
		out->ext_wpc_present = ext->wpc_present;
		out->ext_vbus_mv = ext->vbus_mv;
		out->ext_vusb_mv = ext->vusb_mv;
		out->ext_err = ext->err;
	}

	curr_clamped = (int32_t)curr_ma;
	if (curr_clamped < -VENICE_BQ_MAX_CURRENT_MA || curr_clamped > VENICE_BQ_MAX_CURRENT_MA) {
		curr_clamped = 0;
	}
	out->current_ma = (int16_t)curr_clamped;

	/*
	 * Preferred path: combine verified hardware external-power presence (SC8585 INT_STAT)
	 * with BQ27Z561 current & SOC. On a 500 mA USB SDP port under heavy load (r993:
	 * 100%/4497 mV, -319..-1422 mA, flags=0x0060 FC|DSG), external stays 1 and status
	 * reports FULL (at 100%) or NOT_CHARGING (<100%) instead of misclassifying as
	 * DISCHARGING / unplugged.
	 */
	if (ext != NULL && ext->valid) {
		bool ext_present = ext->usb_present || ext->wpc_present;

		if (!ext_present) {
			out->external = 0;
			out->power_status = 2;  /* DISCHARGING */
			out->charging = 0;
		} else {
			out->external = 1;
			if (rsoc_pct >= 100u && (curr_clamped <= 0 || (flags & VENICE_BQ_FLAG_FC) != 0u)) {
				out->power_status = 4;  /* FULL */
				out->charging = 0;
			} else if (curr_clamped > 0) {
				out->power_status = 1;  /* CHARGING */
				out->charging = 1;
			} else {
				out->power_status = 3;  /* NOT_CHARGING (plugged in, net draw <= 0) */
				out->charging = 0;
			}
		}
		return NULL;
	}

	/* Fallback when SC8585 is disabled or unavailable: TI BQ27Z561 current & flags */
	if (curr_clamped > 0) {
		out->external = 1;
		if ((flags & VENICE_BQ_FLAG_FC) != 0u && rsoc_pct >= 100u) {
			out->power_status = 4;  /* FULL */
			out->charging = 0;
		} else {
			out->power_status = 1;  /* CHARGING */
			out->charging = 1;
		}
	} else if (curr_clamped < 0 || (flags & VENICE_BQ_FLAG_DSG) != 0u) {
		out->external = 0;
		out->power_status = 2;          /* DISCHARGING */
		out->charging = 0;
	} else if ((flags & VENICE_BQ_FLAG_FC) != 0u || rsoc_pct >= 100u) {
		out->external = 1;
		out->power_status = 4;          /* FULL */
		out->charging = 0;
	} else {
		out->external = 1;
		out->power_status = 3;          /* NOT_CHARGING */
		out->charging = 0;
	}
	return NULL;
}

static inline const char *
venice_bq27z561_decode_and_classify(const uint16_t raw[11], enum venice_i2c_xfer_mode mode,
    struct venice_bq27z561_sample *out)
{
	return venice_bq27z561_decode_and_classify_ex(raw, mode, NULL, out);
}

static inline const char *
venice_bq_status_word(int32_t status)
{
	switch (status) {
	case 1: return "chg";
	case 2: return "dsg";
	case 3: return "hold";
	case 4: return "full";
	default: return "unk";
	}
}

static inline const char *
venice_bq_mode_word(enum venice_i2c_xfer_mode mode)
{
	switch (mode) {
	case VENICE_I2C_MODE_FIFO: return "fifo";
	case VENICE_I2C_MODE_BITBANG: return "bitbang";
	default: return "none";
	}
}

static inline bool
venice_bat_err_transient(const char *err)
{
	if (err == NULL) {
		return false;
	}
	return strcmp(err, GENI_I2C_SAYS_ADDR_NACK) == 0 ||
	    strcmp(err, GENI_I2C_SAYS_DATA_NACK) == 0 ||
	    strcmp(err, GENI_I2C_SAYS_ARB_LOST) == 0 ||
	    strcmp(err, GENI_I2C_SAYS_BUS_PROTO) == 0 ||
	    strcmp(err, GENI_I2C_SAYS_TIMEOUT) == 0 ||
	    strcmp(err, "se_busy") == 0 ||
	    strcmp(err, "bb_bus_busy") == 0 ||
	    strcmp(err, "bb_sr_bus_busy") == 0;
}

static inline const char *
venice_bq27z561_probe_once_ex2(const struct venice_bat_mmio *mm, struct venice_bat_audit *audit,
    struct venice_bq27z561_sample *sample, bool probe_ext, bool allow_adc_pulse)
{
	struct venice_bat_tlmm_save ts;
	struct venice_bat_clk_save cs;
	struct venice_sc8585_status ext;
	uint16_t raw[11];
	const char *err = NULL;

	venice_bat_zero_bytes(&ts, sizeof(ts));
	venice_bat_zero_bytes(&cs, sizeof(cs));
	venice_bat_zero_bytes(&ext, sizeof(ext));
	ext.vbus_mv = -1;
	ext.vusb_mv = -1;
	audit->opt_errors = 0u;
	for (unsigned i = 0; i < 11u; i++) {
		raw[i] = 0u;
	}

	if (mm == NULL || mm->gcc_va == 0 || mm->se_va == 0 || mm->tlmm_va == 0) {
		audit->block_reason = "not_mapped";
		return "not_mapped";
	}

	/* Step 1: Strictly read-only TLMM & EGPIO ownership check before any writes */
	venice_tlmm_save_init(mm, &ts, audit);
	if (venice_bat_reg_dead(ts.ctl52) || venice_bat_reg_dead(ts.ctl53) ||
	    venice_bat_reg_dead(ts.io52) || venice_bat_reg_dead(ts.io53)) {
		audit->block_reason = "tlmm_dead";
		return "tlmm_dead";
	}
	if (!venice_tlmm_apps_owned(ts.ctl52) || !venice_tlmm_apps_owned(ts.ctl53)) {
		audit->block_reason = "tlmm_remote";
		return "tlmm_remote";
	}

	/* Step 2: Safe GCC wrapper 1 + S5 clock vote & verification */
	err = venice_bat_gcc_acquire(mm, audit, &cs);
	if (err != NULL) {
		audit->block_reason = err;
		return err;
	}

	/* Step 3: Now clocks are proven on, safely audit QUP1 wrapper + SE5 state */
	if (mm->qup_common_va != 0) {
		audit->qup_hw_ver = rd(mm->qup_common_va + VENICE_QUP_HW_VER);
	}
	audit->fw_rev = rd(mm->se_va + GENI_SE_FW_REVISION_RO);
	audit->if_dis = rd(mm->se_va + GENI_SE_IF_DISABLE_RO);
	audit->se_status = rd(mm->se_va + GENI_SE_STATUS);
	audit->dma_mode_en = rd(mm->se_va + GENI_SE_DMA_MODE_EN);

	if (venice_bat_reg_dead(audit->fw_rev) || audit->fw_rev == 0u || venice_bat_reg_dead(audit->if_dis)) {
		err = "se_dead";
		goto out_restore;
	}
	if (((audit->fw_rev >> 8) & 0xffu) != GENI_SE_I2C) {
		err = "not_i2c";
		goto out_restore;
	}
	if ((audit->se_status & VENICE_SE_STATUS_BUSY_MASK) != 0u) {
		err = "se_busy";
		goto out_restore;
	}

	if ((audit->if_dis & 1u) == 0u) {
		/* Primary path: GENI I2C FIFO transfer on i2c5@a94000 */
		struct hakios_geni_i2c i2c;

		venice_bat_zero_bytes(&i2c, sizeof(i2c));
		i2c.se.name = "i2c5";
		i2c.se.base = mm->se_va;
		i2c.se.qup_version = audit->qup_hw_ver;
		i2c.source_hz = cs.source_hz;
		i2c.clock_select = 0u;
		audit->mode = VENICE_I2C_MODE_FIFO;

		wr(mm->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_CTL_OFF,
		    venice_tlmm_pin_cfg(ts.ctl52, VENICE_TLMM_FUNC_QUP_I2C, false));
		wr(mm->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_CTL_OFF,
		    venice_tlmm_pin_cfg(ts.ctl53, VENICE_TLMM_FUNC_QUP_I2C, false));

		err = hakios_geni_i2c_setup(&i2c, VENICE_BAT_I2C5_BUS_HZ);
		if (err != NULL) {
			hakios_geni_i2c_release(&i2c);
			goto out_restore;
		}
		for (unsigned i = 0; i < sizeof(venice_bq_reg_table) / sizeof(venice_bq_reg_table[0]); i++) {
			uint8_t buf[2] = { 0u, 0u };
			uint8_t reg = venice_bq_reg_table[i].reg;
			const char *rerr;

			if (i > 0u) {
				spin_us(VENICE_BQ_TBUF_US);
			}
			rerr = hakios_geni_i2c_read_reg(&i2c, VENICE_BQ27Z561_ADDR, reg, buf, 2u);
			if (rerr != NULL) {
				if (!venice_bq_reg_table[i].required) {
					audit->opt_errors++;
					raw[venice_bq_reg_table[i].field_index] = 0u;
					continue;
				}
				err = rerr;
				hakios_geni_i2c_release(&i2c);
				goto out_restore;
			}
			raw[venice_bq_reg_table[i].field_index] = (uint16_t)((uint32_t)buf[0] | ((uint32_t)buf[1] << 8));
		}
		if (probe_ext) {
			venice_sc8585_read_fifo_ex(&i2c, &ext, allow_adc_pulse);
		}
		hakios_geni_i2c_release(&i2c);
	} else {
		/* Safe open-drain TLMM bit-bang fallback when SE5 firmware is GPI-DMA-only */
		audit->mode = VENICE_I2C_MODE_BITBANG;
		wr(mm->tlmm_va + VENICE_BAT_GPIO52_OFF + VENICE_TLMM_CTL_OFF,
		    venice_tlmm_pin_cfg(ts.ctl52, VENICE_TLMM_FUNC_GPIO, false));
		wr(mm->tlmm_va + VENICE_BAT_GPIO53_OFF + VENICE_TLMM_CTL_OFF,
		    venice_tlmm_pin_cfg(ts.ctl53, VENICE_TLMM_FUNC_GPIO, false));

		if (!venice_bb_sda_in(&ts) || !venice_bb_scl_high(&ts)) {
			err = "bus_stuck_low";
			goto out_restore;
		}
		for (unsigned i = 0; i < sizeof(venice_bq_reg_table) / sizeof(venice_bq_reg_table[0]); i++) {
			uint16_t val = 0u;
			const char *rerr;

			if (i > 0u) {
				spin_us(VENICE_BQ_TBUF_US);
			}
			rerr = venice_bb_read_reg16(&ts, VENICE_BQ27Z561_ADDR, venice_bq_reg_table[i].reg, &val);
			if (rerr != NULL) {
				if (!venice_bq_reg_table[i].required) {
					audit->opt_errors++;
					raw[venice_bq_reg_table[i].field_index] = 0u;
					continue;
				}
				err = rerr;
				goto out_restore;
			}
			raw[venice_bq_reg_table[i].field_index] = val;
		}
		if (probe_ext) {
			venice_sc8585_read_bb(&ts, &ext);
		}
	}

	err = venice_bq27z561_decode_and_classify_ex(raw, audit->mode, probe_ext ? &ext : NULL, sample);

out_restore:
	audit->block_reason = err;
	venice_tlmm_restore(&ts);
	venice_bat_gcc_restore(&cs);
	return err;
}

static inline const char *
venice_bq27z561_probe_once_ex(const struct venice_bat_mmio *mm, struct venice_bat_audit *audit,
    struct venice_bq27z561_sample *sample, bool probe_ext)
{
	return venice_bq27z561_probe_once_ex2(mm, audit, sample, probe_ext, false);
}

static inline const char *
venice_bq27z561_probe_once(const struct venice_bat_mmio *mm, struct venice_bat_audit *audit,
    struct venice_bq27z561_sample *sample)
{
	return venice_bq27z561_probe_once_ex2(mm, audit, sample, true, false);
}

static inline const char *
venice_bq27z561_probe_and_read_ex2(const struct venice_bat_mmio *mm, struct venice_bat_audit *audit,
    struct venice_bq27z561_sample *sample, bool probe_ext, bool allow_adc_pulse)
{
	const char *err = NULL;

	venice_bat_zero_bytes(audit, sizeof(*audit));
	for (uint32_t attempt = 0; attempt <= VENICE_BQ_MAX_RETRIES; attempt++) {
		audit->attempts = attempt + 1u;
		err = venice_bq27z561_probe_once_ex2(mm, audit, sample, probe_ext, allow_adc_pulse);
		if (err == NULL || !venice_bat_err_transient(err) || attempt == VENICE_BQ_MAX_RETRIES) {
			break;
		}
		spin_us(VENICE_BQ_RETRY_BACKOFF_US);
	}
	return err;
}

static inline const char *
venice_bq27z561_probe_and_read_ex(const struct venice_bat_mmio *mm, struct venice_bat_audit *audit,
    struct venice_bq27z561_sample *sample, bool probe_ext)
{
	return venice_bq27z561_probe_and_read_ex2(mm, audit, sample, probe_ext, false);
}

static inline const char *
venice_bq27z561_probe_and_read(const struct venice_bat_mmio *mm, struct venice_bat_audit *audit,
    struct venice_bq27z561_sample *sample)
{
	return venice_bq27z561_probe_and_read_ex(mm, audit, sample, true);
}

#endif /* HAKIOS_VENICE_BQ27Z561_CORE_H */
