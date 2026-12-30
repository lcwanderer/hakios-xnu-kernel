/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v180 Pass 1->2 BT death tracer, shared-rail BT retention +
 * Pass 2 WLAN_EN re-arm, and instrumented BT_EN=LOW diagnostics (wifi_p180,
 * default 0; optional wifi_p180_step=0..5 bracket selector, default 0).
 *
 * When wifi_p180 is omitted or 0 (or only reserved bits are set), wifi-v180
 * performs zero extra WMI commands, zero extra SPMI reads/writes, zero extra
 * waits, zero extra BT probes, and emits zero extra log lines — behaviorally
 * identical to wifi-v179.
 *
 * Whenever wifi_p180 != 0 (after sanitizing to 0x07), the existing BMH FIFO
 * reset failure counter (FWLOG 0b:090f, VENICE-WIFI6-BMH: fail=%u) is always
 * enabled without forcing wifi_p179 COEX179 per-send prints.
 *
 * Bitmask (sanitized to 0x07; bits 3..31 reserved):
 *   bit 0 (0x01) VENICE_P180_BT_TRACE (E1c):
 *       Dumps PMH0104 gpio6 (BT_EN, PPID 0x28d) {0x08,0x40,0x41,0x42,0x44,0x46}
 *       read-only at all 8 Pass 1->2 teardown and Pass 2 bringup boundaries
 *       (pre_mode_off, post_mode_off, post_mhi_rst, post_pcie_perst,
 *       post_vrm_off, post_p2_pwr_pcie, post_p2_mode_on, pre_wmi_init), and
 *       calls venice_bt_cbc_read_version(phase) across the 3-step bracket
 *       selected by wifi_p180_step=0..5 (respecting bt_uart_v11's strict
 *       one-shot phase 1->2->3 state machine). Logs:
 *         VENICE-WIFI6-P180-BTENRO: s=<step> w=<pre|post> ok=.. r=../../...
 *         VENICE-WIFI6-P180-BTSTEP: step=<step> ok=btspi st=btspi ... ph=<1..3>
 *
 *   bit 1 (0x02) VENICE_P180_KEEP_BT (E1):
 *       Under bt_chk=1 (when bt_uart_v11 declines shared ownership), retains
 *       all 7 shared BT/WLAN RPMh votes {S4C_E0,S7G_E0,S1J_E1,L2D_E0,L4G_E0,
 *       L6K_E1,C1A_E0} in p173_held across Pass 1->2 (even when vrm_cfg=25 /
 *       !vrm_post_unvoted) AND allows Pass 2 WLAN_EN low->high re-arm when
 *       pre_wsw == 0 so Pass 2 avoids r1232's wlan_not_ready hang. All held
 *       rails are always drained on Pass 2 exit, skip, error, or fallback.
 *
 *   bit 2 (0x04) VENICE_P180_BTEN_LOW (E1b):
 *       Only when bt bootarg is 0/unset (refuses if bt != 0). Reads/saves
 *       {0x08,0x40,0x41,0x42,0x44,0x46}, drives {0x44=0x00,0x40=0x01,0x41=0x01,
 *       0x46=0x80} (setting DIG_VIN_CTL=0x01 to match bt_uwb_en DTS and
 *       venice_wifi_wlan_en_drive_low), waits 2 ms, reads back all 6 regs,
 *       records SPMI arbiter write return codes (0=ok,1=denied,2=fail,3=drop,
 *       4=tmo,5=not_one,6=err,255=skip), verifies output level via r44 bit 7
 *       (LV_MV_DIG_OUT_SOURCE_CTL; r08 bit 7 is MASTER_EN tracking 0x46=0x80,
 *       kept in diagnostic logs), and unconditionally restores exact
 *       original {0x40,0x41,0x44,0x46} on all exit/error/quiesce paths.
 *
 * Pure inline helpers only: <stdbool.h> and <stdint.h> only, zero MMIO, zero
 * sleep, zero logging side effects.
 */
#ifndef VENICE_FIG_P180_H
#define VENICE_FIG_P180_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P180_BT_TRACE            (1u << 0) /* 0x01 */
#define VENICE_P180_KEEP_BT             (1u << 1) /* 0x02 */
#define VENICE_P180_BTEN_LOW            (1u << 2) /* 0x04 */
#define VENICE_P180_MASK                0x07u

#define VENICE_P180_BTEN_SETTLE_US      2000u
#define VENICE_P180_BTEN_REST_US        1000u

/* 8 chronological Pass 1->2 teardown and Pass 2 bringup boundaries. */
#define VENICE_P180_STEP_PRE_MODE_OFF   0u
#define VENICE_P180_STEP_POST_MODE_OFF  1u
#define VENICE_P180_STEP_POST_MHI_RST   2u
#define VENICE_P180_STEP_POST_PCIE_PERST 3u
#define VENICE_P180_STEP_POST_VRM_OFF   4u
#define VENICE_P180_STEP_POST_P2_PWR    5u
#define VENICE_P180_STEP_POST_P2_MODE   6u
#define VENICE_P180_STEP_PRE_WMI_INIT   7u
#define VENICE_P180_STEP_COUNT          8u
#define VENICE_P180_BRACKET_COUNT       6u

/* SPMI transfer error codes for compact diagnostics. */
#define VENICE_P180_SPMI_RC_OK          0u
#define VENICE_P180_SPMI_RC_DENIED      1u
#define VENICE_P180_SPMI_RC_FAILED      2u
#define VENICE_P180_SPMI_RC_DROPPED     3u
#define VENICE_P180_SPMI_RC_TIMEOUT     4u
#define VENICE_P180_SPMI_RC_NOT_ONE     5u
#define VENICE_P180_SPMI_RC_OTHER       6u
#define VENICE_P180_SPMI_RC_SKIP        255u

#define VENICE_P180_LOG_MAX_BYTES       148u
#define VENICE_P180_LOG_FMT \
	"VENICE-WIFI6-P180: flags=0x%x trace=%u keep=%u bten=%u bmh=%u step=%u\n"
#define VENICE_P180_BTSTEP_FMT \
	"VENICE-WIFI6-P180-BTSTEP: step=%s ok=btspi st=btspi mfr=btspi lmp=btspi ph=%u\n"
#define VENICE_P180_BTENRO_FMT \
	"VENICE-WIFI6-P180-BTENRO: s=%s w=%s ok=%u r=%02x/%02x/%02x/%02x/%02x/%02x\n"
#define VENICE_P180_KEEP_FMT \
	"VENICE-WIFI6-P180-KEEP: p=%u held=0x%x drop=0x%x rearm=%u\n"
#define VENICE_P180_BTEN_SKIP_FMT \
	"VENICE-WIFI6-P180-BTEN: skip=bt_on\n"
#define VENICE_P180_BTEN_FMT \
	"VENICE-WIFI6-P180-BTEN: ch=%d wr=%u v=0x%x rc=%u/%u/%u/%u d=%u r=%u ok=%u\n"
#define VENICE_P180_BTEN_REG_FMT \
	"VENICE-WIFI6-P180-BTEN-%s: ok=%u r=%02x/%02x/%02x/%02x/%02x/%02x rc=%u/%u/%u/%u\n"

struct venice_p180_bten_regs {
	bool    ok;
	uint8_t r08;
	uint8_t r40;
	uint8_t r41;
	uint8_t r42;
	uint8_t r44;
	uint8_t r46;
};

struct venice_p180_bten_state {
	bool     attempted;
	bool     modified;
	bool     restored;
	bool     drive_ok;
	bool     rest_ok;
	bool     ok;
	bool     wr_ok;
	int32_t  bt_ch;
	uint32_t spmi_ver;
	uint8_t  rc44;
	uint8_t  rc40;
	uint8_t  rc41;
	uint8_t  rc46;
	uint8_t  rrc40;
	uint8_t  rrc41;
	uint8_t  rrc44;
	uint8_t  rrc46;
	struct venice_p180_bten_regs pre;
	struct venice_p180_bten_regs post;
	struct venice_p180_bten_regs rest;
	uint64_t obs_va;
	uint64_t wr_va;
};

static const uint8_t venice_p180_brackets[VENICE_P180_BRACKET_COUNT][3] = {
	{ VENICE_P180_STEP_POST_MODE_OFF,  VENICE_P180_STEP_POST_PCIE_PERST, VENICE_P180_STEP_POST_VRM_OFF  },
	{ VENICE_P180_STEP_PRE_MODE_OFF,   VENICE_P180_STEP_POST_MHI_RST,    VENICE_P180_STEP_POST_PCIE_PERST },
	{ VENICE_P180_STEP_PRE_MODE_OFF,   VENICE_P180_STEP_POST_VRM_OFF,    VENICE_P180_STEP_POST_P2_PWR   },
	{ VENICE_P180_STEP_POST_P2_PWR,    VENICE_P180_STEP_POST_P2_MODE,    VENICE_P180_STEP_PRE_WMI_INIT  },
	{ VENICE_P180_STEP_PRE_MODE_OFF,   VENICE_P180_STEP_POST_MODE_OFF,   VENICE_P180_STEP_POST_MHI_RST  },
	{ VENICE_P180_STEP_PRE_MODE_OFF,   VENICE_P180_STEP_POST_P2_MODE,    VENICE_P180_STEP_PRE_WMI_INIT  },
};

static inline uint32_t
venice_p180_sanitize(uint32_t raw)
{
	return raw & VENICE_P180_MASK;
}

static inline uint32_t
venice_p180_sanitize_step(uint32_t raw)
{
	return raw < VENICE_P180_BRACKET_COUNT ? raw : 0u;
}

static inline bool
venice_p180_bmh_enabled(uint32_t raw)
{
	return venice_p180_sanitize(raw) != 0u;
}

static inline bool
venice_p180_trace_enabled(uint32_t raw)
{
	return (venice_p180_sanitize(raw) & VENICE_P180_BT_TRACE) != 0u;
}

static inline bool
venice_p180_keep_bt_enabled(uint32_t raw)
{
	return (venice_p180_sanitize(raw) & VENICE_P180_KEEP_BT) != 0u;
}

static inline bool
venice_p180_bten_enabled(uint32_t raw)
{
	return (venice_p180_sanitize(raw) & VENICE_P180_BTEN_LOW) != 0u;
}

static inline bool
venice_p180_bten_should_run(uint32_t raw_flags, uint32_t bt_arg)
{
	return venice_p180_bten_enabled(raw_flags) && bt_arg == 0u;
}

static inline bool
venice_p180_bten_skip_bt_on(uint32_t raw_flags, uint32_t bt_arg)
{
	return venice_p180_bten_enabled(raw_flags) && bt_arg != 0u;
}

static inline const char *
venice_p180_step_name(uint8_t step)
{
	switch (step) {
	case VENICE_P180_STEP_PRE_MODE_OFF:   return "pre_mode_off";
	case VENICE_P180_STEP_POST_MODE_OFF:  return "post_mode_off";
	case VENICE_P180_STEP_POST_MHI_RST:   return "post_mhi_rst";
	case VENICE_P180_STEP_POST_PCIE_PERST:return "post_pcie_perst";
	case VENICE_P180_STEP_POST_VRM_OFF:   return "post_vrm_off";
	case VENICE_P180_STEP_POST_P2_PWR:    return "post_p2_pwr_pcie";
	case VENICE_P180_STEP_POST_P2_MODE:   return "post_p2_mode_on";
	case VENICE_P180_STEP_PRE_WMI_INIT:   return "pre_wmi_init";
	default:                              return "unknown";
	}
}

static inline uint8_t
venice_p180_step_phase(uint32_t bracket, uint8_t step)
{
	uint32_t idx = venice_p180_sanitize_step(bracket);
	for (uint8_t p = 0u; p < 3u; p++) {
		if (venice_p180_brackets[idx][p] == step) {
			return (uint8_t)(p + 1u);
		}
	}
	return 0u;
}

static inline bool
venice_p180_step_should_probe(uint32_t raw_flags, uint32_t bracket,
    uint8_t step, uint8_t next_phase)
{
	if (!venice_p180_trace_enabled(raw_flags) || step >= VENICE_P180_STEP_COUNT) {
		return false;
	}
	if (next_phase < 1u || next_phase > 3u) {
		return false;
	}
	return venice_p180_step_phase(bracket, step) == next_phase;
}

static inline bool
venice_p180_bten_drive_ok(uint8_t rc44, uint8_t rc40, uint8_t rc41, uint8_t rc46,
    const struct venice_p180_bten_regs *post)
{
	if (post == 0 || !post->ok) {
		return false;
	}
	/* PMH0104 0x28d reg 0x08 bit 7 is MASTER_EN status (tracks 0x46=0x80),
	 * not output level; reg 0x44 bit 7 is actual output level (0x80=HIGH,
	 * 0x00=LOW). Keep r08 in diagnostic logs only. */
	return rc44 == VENICE_P180_SPMI_RC_OK &&
	       rc40 == VENICE_P180_SPMI_RC_OK &&
	       rc41 == VENICE_P180_SPMI_RC_OK &&
	       rc46 == VENICE_P180_SPMI_RC_OK &&
	       post->r44 == 0x00u &&
	       post->r40 == 0x01u &&
	       post->r41 == 0x01u &&
	       post->r46 == 0x80u &&
	       (post->r44 & 0x80u) == 0u;
}

static inline bool
venice_p180_bten_rest_ok(uint8_t rrc40, uint8_t rrc41, uint8_t rrc44, uint8_t rrc46,
    const struct venice_p180_bten_regs *pre, const struct venice_p180_bten_regs *rest)
{
	if (pre == 0 || rest == 0 || !pre->ok || !rest->ok) {
		return false;
	}
	return rrc40 == VENICE_P180_SPMI_RC_OK &&
	       rrc41 == VENICE_P180_SPMI_RC_OK &&
	       rrc44 == VENICE_P180_SPMI_RC_OK &&
	       rrc46 == VENICE_P180_SPMI_RC_OK &&
	       rest->r40 == pre->r40 &&
	       rest->r41 == pre->r41 &&
	       rest->r44 == pre->r44 &&
	       rest->r46 == pre->r46;
}

#endif /* VENICE_FIG_P180_H */
