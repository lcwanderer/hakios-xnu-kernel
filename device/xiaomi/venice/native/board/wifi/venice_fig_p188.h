/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) rx_clear/CCA/Coex/CTL_ENGINE/SYSPM FWLOG observer and
 * opt-in root-cause A/B controls (wifi_p188, default 0, sanitized to 0x7f).
 *
 * Preserves wifi-v187 Pass-2 WL_EN+PERST# recovery retry and w/p/a/o/c
 * step-isolated rx_clr telemetry completely untouched. Zero PMIC/VRM changes.
 *
 * Opt-in boot-arg wifi_p188 (default 0):
 *   bit 0 (0x01) VENICE_P188_OBS:
 *       Explicitly enables passive numeric FWLOG v2 observer for
 *       wal_get_cca_counters (0x580e), dynamic_cca_algo (0x5818), tx_dbg
 *       eMLSR rxclear (0x5d3a), WFAX_RXTD_RX_CLEAR_CNT_L_n (0x44c2),
 *       WFAX_RXTD_LPL_RX_CLEAR_CNT_CONFIG_L (0x44c4), SPM_CU_MAC%d (0x6738),
 *       En Soft Abort (0x08db), BMH FIFO reset fail (0x090f), COEX_MODE_CHANGE
 *       (0x41d9), WAL_COEX_WGHTS (0x413d), WAL_COEX_TXGRANT (0x0989), SYSPM
 *       (0x66b6/0x66b9), CTL_ENGINE Rule NOT FOUND (0x8234), CALSM (0x064f),
 *       doScanCalFlagRxDCO (0x662a), and ResetPhyInputCommon (0x5fe2).
 *       Also auto-enabled whenever p187 step stats are active (zero extra
 *       bootarg bytes on existing 696 B configs).
 *   bit 1 (0x02) VENICE_P188_XLNA_BYPASS:
 *       Sends WMI_PDEV_SET_PARAM 0xc4 (SAP_XLNA_BYPASS=0), 0x98
 *       (ANTENNA_DIVERSITY=1), and 0x34 (MEM_DEEP_SLEEP=0) on target_pdev_id
 *       (and pdev=2 when dual) before coex/scan.
 *   bit 2 (0x04) VENICE_P188_REGD_FORCE:
 *       Overrides regdb offload-skip and sends WMI_PDEV_SET_REGDOMAIN_CMDID
 *       (0x4001, CN 0x9c, ctl=0x10, dfs=4) before SET_CURRENT_COUNTRY.
 *   bit 3 (0x08) VENICE_P188_MODEM_OFF_EARLY:
 *       Sends WMI_MODEM_POWER_STATE (0x29001, state=0) immediately after
 *       pre_wmi_ready (before COUNTRY, VDEV, PDEV, ANI, COEX).
 *   bit 4 (0x10) VENICE_P188_SAFE_ACTIVE_SCAN:
 *       Patches active WMI_START_SCAN_CMDID (0x3001) to n_probes=1,
 *       repeat_probe_time=0, scan_flags |= CHAN_STAT (0x10) to avoid the
 *       20 ms cmnos_assert line#3262 seen across r1040/r1046/r1052/r1069/r1327.
 *   bit 5 (0x20) VENICE_P188_COEX_BTC_TDD:
 *       Sends WMI_COEX_CONFIG (0x29003) type=0x18 (true BTC_MODE=0, NOT the
 *       mislabeled legacy 0x0c TX_POWER macro) before COUNTRY/VDEV/COEX.
 *   bit 6 (0x40) VENICE_P188_EXTRA_STEP_STATS:
 *       Requests extra WMI_REQUEST_STATS (0x16001, pdev=1) snapshots at
 *       post_mpwr, post_country, and post_vdev; logs VENICE-WIFI6-P188-RXCLR2.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero memcpy/memset, zero logging side effects.
 */
#ifndef VENICE_FIG_P188_H
#define VENICE_FIG_P188_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P188_OBS                 (1u << 0) /* 0x01 */
#define VENICE_P188_XLNA_BYPASS         (1u << 1) /* 0x02 */
#define VENICE_P188_REGD_FORCE          (1u << 2) /* 0x04 */
#define VENICE_P188_MODEM_OFF_EARLY     (1u << 3) /* 0x08 */
#define VENICE_P188_SAFE_ACTIVE_SCAN    (1u << 4) /* 0x10 */
#define VENICE_P188_COEX_BTC_TDD        (1u << 5) /* 0x20 */
#define VENICE_P188_EXTRA_STEP_STATS    (1u << 6) /* 0x40 */
#define VENICE_P188_MASK                0x7fu

/* True WMI_COEX_CONFIG config_type for BTC_MODE (0x0c is TX_POWER). */
#define VENICE_P188_COEX_TYPE_BTC_MODE  0x18u
#define VENICE_P188_PDEV_PARAM_COUNT    3u
#define VENICE_P188_PDEV_PACE_US        15000ULL
#define VENICE_P188_STATS_WAIT_US       50000ULL

/* WMI_PDEV_SET_PARAM IDs for VENICE_P188_XLNA_BYPASS diagnostic. */
#define VENICE_P188_PARAM_MEM_DEEP_SLP  0x34u
#define VENICE_P188_PARAM_ANT_DIV       0x98u
#define VENICE_P188_PARAM_SAP_XLNA_BYP  0xc4u

/* Exact Data20.msc 0x100784cb msg IDs (verified argc * 4 B). */
#define VENICE_P188_MSG_CALSM           0x064fu /* argc=5 (20 B) */
#define VENICE_P188_MSG_SOFT_ABORT      0x08dbu /* argc=1 (4 B) */
#define VENICE_P188_MSG_BMH_FAIL        0x090fu /* argc=0 (0 B) */
#define VENICE_P188_MSG_TXGRANT         0x0989u /* argc=5 (20 B) */
#define VENICE_P188_MSG_COEX_WGHTS      0x413du /* argc=8 (32 B) */
#define VENICE_P188_MSG_COEX_MODE       0x41d9u /* argc=5 (20 B) */
#define VENICE_P188_MSG_RXTD_RXCLR      0x44c2u /* argc=1 (4 B) */
#define VENICE_P188_MSG_RXTD_LPL_CFG    0x44c4u /* argc=1 (4 B) */
#define VENICE_P188_MSG_CCA_CNTRS       0x580eu /* argc=6 (24 B) */
#define VENICE_P188_MSG_DYN_CCA         0x5818u /* argc=9 (36 B) */
#define VENICE_P188_MSG_TXDBG_EMLSR     0x5d3au /* argc=6 (24 B) */
#define VENICE_P188_MSG_RESET_PHY2      0x5fe2u /* argc=9 (36 B) */
#define VENICE_P188_MSG_SCAN_RXDCO      0x662au /* argc=6 (24 B) */
#define VENICE_P188_MSG_SYSPM_SOC1      0x66b6u /* argc=1 (4 B) */
#define VENICE_P188_MSG_SYSPM_TLMM      0x66b9u /* argc=1 (4 B) */
#define VENICE_P188_MSG_SPM_CU          0x6738u /* argc=6 (24 B) */
#define VENICE_P188_MSG_CTL_NOTFOUND    0x8234u /* argc=2 (8 B) */

/* Bounded <= 148 B log format strings. */
#define VENICE_P188_LOG_MAX_BYTES       148u
#define VENICE_P188_LOG_FMT \
	"VENICE-WIFI6-P188: mask=0x%x obs=%u xlna=%u regd=%u mpwr=%u sact=%u btc=%u est=%u\n"
#define VENICE_P188_CCA_FMT \
	"VENICE-WIFI6-P188-CCA: n=%x rxc=%x pre=%x uc=%x cb=%x vc=%x l=%x/%x spm=%x/%x\n"
#define VENICE_P188_COEX_FMT \
	"VENICE-WIFI6-P188-COEX: sa=%x/%x bmh=%x cm=%x/%x bm=%x sw=%x tg=%x s=%x/%x\n"
#define VENICE_P188_CTL_FMT \
	"VENICE-WIFI6-P188-CTL: nr=%u rm=0x%x cal=%u/%u dco=%u nf=%d pm=0x%x bid=0x%x\n"
#define VENICE_P188_RXCLR2_FMT \
	"VENICE-WIFI6-P188-RXCLR2: m=%u/%u c=%u/%u v=%u/%u\n"

struct venice_p188_obs {
	uint32_t cca_cnt;
	uint32_t cca_rxclear_us;
	uint32_t cca_prerx_us;
	uint32_t cca_usec_cnt;
	uint32_t dyn_cnt;
	uint32_t dyn_cca_busy;
	uint32_t dyn_virt_cca;
	uint32_t rxtd_cnt;
	uint32_t rxtd_rxclear;
	uint32_t rxtd_lpl_cfg;
	uint32_t emlsr_rxclear;
	uint32_t emlsr_listen;
	uint32_t spm_cnt;
	uint32_t spm_rxclr_delta;
	uint32_t spm_cu_last;
	uint32_t soft_abort_cnt;
	uint32_t soft_abort_nz;
	uint32_t soft_abort_last;
	uint32_t bmh_fail;
	uint32_t coex_mode_cnt;
	uint32_t coex_mode_last;
	uint32_t coex_sub_last;
	uint32_t coex_band_map;
	uint32_t coex_sw3;
	uint32_t txgrant_cnt;
	uint32_t syspm_soc1;
	uint32_t syspm_tlmm;
	uint32_t ctl_notfound_cnt;
	uint32_t ctl_regdmn_mask;
	uint32_t calsm_cnt;
	uint32_t calsm_db_exist;
	uint32_t scan_rxdco_cnt;
	int32_t  phy_nf;
	uint32_t phy_pwr_mask;
	uint32_t phy_board_id;
	uint32_t bad_len;
	/* Extra step-isolated rx_clr: 0=post_mpwr, 1=post_country, 2=post_vdev */
	uint32_t rx_clr2[3];
	uint32_t cycle2[3];
	bool     extra_emitted;
};

static inline uint32_t
venice_p188_sanitize(uint32_t raw)
{
	return raw & VENICE_P188_MASK;
}

static inline bool
venice_p188_obs_enabled(uint32_t raw_p188, bool p187_step_stats)
{
	return ((venice_p188_sanitize(raw_p188) & VENICE_P188_OBS) != 0u) || p187_step_stats;
}

static inline bool
venice_p188_xlna_bypass(uint32_t raw_p188)
{
	return (venice_p188_sanitize(raw_p188) & VENICE_P188_XLNA_BYPASS) != 0u;
}

static inline bool
venice_p188_regd_force(uint32_t raw_p188)
{
	return (venice_p188_sanitize(raw_p188) & VENICE_P188_REGD_FORCE) != 0u;
}

static inline bool
venice_p188_modem_off_early(uint32_t raw_p188)
{
	return (venice_p188_sanitize(raw_p188) & VENICE_P188_MODEM_OFF_EARLY) != 0u;
}

static inline bool
venice_p188_safe_active_scan(uint32_t raw_p188)
{
	return (venice_p188_sanitize(raw_p188) & VENICE_P188_SAFE_ACTIVE_SCAN) != 0u;
}

static inline bool
venice_p188_coex_btc_tdd(uint32_t raw_p188)
{
	return (venice_p188_sanitize(raw_p188) & VENICE_P188_COEX_BTC_TDD) != 0u;
}

static inline bool
venice_p188_extra_step_stats(uint32_t raw_p188)
{
	return (venice_p188_sanitize(raw_p188) & VENICE_P188_EXTRA_STEP_STATS) != 0u;
}

static inline uint32_t
venice_p188_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p188_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline bool
venice_p188_pdev_param_get(uint8_t step, uint32_t target_pdev_id,
    uint32_t *out_pdev, uint32_t *out_param, uint32_t *out_val)
{
	if (step >= VENICE_P188_PDEV_PARAM_COUNT || !out_pdev || !out_param || !out_val) {
		return false;
	}
	*out_pdev = target_pdev_id;
	if (step == 0u) {
		*out_param = VENICE_P188_PARAM_SAP_XLNA_BYP;
		*out_val = 0u;
	} else if (step == 1u) {
		*out_param = VENICE_P188_PARAM_ANT_DIV;
		*out_val = 1u;
	} else {
		*out_param = VENICE_P188_PARAM_MEM_DEEP_SLP;
		*out_val = 0u;
	}
	return true;
}

static inline bool
venice_p188_pdev_param_ready(uint32_t raw_p188, bool prev_ok, uint8_t step,
    uint64_t now_us, uint64_t last_t0_us, uint8_t wmi_ep, uint8_t credits)
{
	if (!venice_p188_xlna_bypass(raw_p188) || !prev_ok ||
	    step >= VENICE_P188_PDEV_PARAM_COUNT || wmi_ep == 0u || credits == 0u) {
		return false;
	}
	if (step > 0u && (now_us < last_t0_us || (now_us - last_t0_us) < VENICE_P188_PDEV_PACE_US)) {
		return false;
	}
	return true;
}

/* Patch an already-packed WMI_START_SCAN_CMDID (0x3001) HTC+WMI buffer for safe
 * active probing (n_probes=1, repeat_probe_time=0, scan_flags |= CHAN_STAT 0x10).
 * Leaves venice_fig_wmi.h untouched and byte-identical to v186/v187. */
static inline bool
venice_p188_patch_active_scan(uint8_t *htc_frame, uint16_t frame_len,
    bool is_active, uint32_t raw_p188)
{
	if (!htc_frame || !is_active || !venice_p188_safe_active_scan(raw_p188)) {
		return false;
	}
	if (frame_len < 12u + 0x58u) {
		return false;
	}
	if (venice_p188_r32_le(htc_frame + 8u) != 0x3001u) {
		return false;
	}
	uint8_t *fp = htc_frame + 12u;
	uint32_t sf = venice_p188_r32_le(fp + 0x3cu);
	venice_p188_w32_le(fp + 0x28u, 0u);          /* repeat_probe_time = 0 (no 20 ms retry) */
	venice_p188_w32_le(fp + 0x3cu, sf | 0x10u);  /* WMI_SCAN_FLAG_CHAN_STAT */
	venice_p188_w32_le(fp + 0x54u, 1u);          /* n_probes = 1 */
	return true;
}

static inline void
venice_p188_obs_record(struct venice_p188_obs *o, uint16_t id,
    const uint8_t *args, uint8_t len)
{
	if (!o) {
		return;
	}
#define P188_LEN(n) do { if (len != (uint8_t)((n) * 4u) || ((n) > 0u && !args)) { o->bad_len++; return; } } while (0)
#define P188_ARG(i) venice_p188_r32_le(args + (uint32_t)(i) * 4u)
	switch (id) {
	case VENICE_P188_MSG_CCA_CNTRS:
		P188_LEN(6);
		o->cca_cnt++;
		o->cca_usec_cnt = P188_ARG(3);
		o->cca_rxclear_us = P188_ARG(4);
		o->cca_prerx_us = P188_ARG(5);
		break;
	case VENICE_P188_MSG_DYN_CCA:
		P188_LEN(9);
		o->dyn_cnt++;
		o->dyn_cca_busy = P188_ARG(6);
		o->dyn_virt_cca = P188_ARG(8);
		break;
	case VENICE_P188_MSG_TXDBG_EMLSR:
		P188_LEN(6);
		o->emlsr_rxclear = P188_ARG(4);
		o->emlsr_listen = P188_ARG(5);
		break;
	case VENICE_P188_MSG_RXTD_RXCLR:
		P188_LEN(1);
		o->rxtd_cnt++;
		o->rxtd_rxclear = P188_ARG(0);
		break;
	case VENICE_P188_MSG_RXTD_LPL_CFG:
		P188_LEN(1);
		o->rxtd_lpl_cfg = P188_ARG(0);
		break;
	case VENICE_P188_MSG_SPM_CU:
		P188_LEN(6);
		o->spm_cnt++;
		o->spm_rxclr_delta = P188_ARG(4);
		o->spm_cu_last = P188_ARG(5);
		break;
	case VENICE_P188_MSG_SOFT_ABORT:
		P188_LEN(1);
		o->soft_abort_cnt++;
		o->soft_abort_last = P188_ARG(0);
		if (o->soft_abort_last != 0u) o->soft_abort_nz++;
		break;
	case VENICE_P188_MSG_BMH_FAIL:
		P188_LEN(0);
		o->bmh_fail++;
		break;
	case VENICE_P188_MSG_COEX_MODE:
		P188_LEN(5);
		o->coex_mode_cnt++;
		o->coex_mode_last = P188_ARG(0);
		o->coex_sub_last = P188_ARG(2);
		o->coex_band_map = P188_ARG(4);
		break;
	case VENICE_P188_MSG_COEX_WGHTS:
		P188_LEN(8);
		o->coex_sw3 = P188_ARG(1);
		break;
	case VENICE_P188_MSG_TXGRANT:
		P188_LEN(5);
		o->txgrant_cnt++;
		break;
	case VENICE_P188_MSG_SYSPM_SOC1:
		P188_LEN(1);
		o->syspm_soc1 = P188_ARG(0);
		break;
	case VENICE_P188_MSG_SYSPM_TLMM:
		P188_LEN(1);
		o->syspm_tlmm = P188_ARG(0);
		break;
	case VENICE_P188_MSG_CTL_NOTFOUND:
		P188_LEN(2);
		o->ctl_notfound_cnt++;
		{
			uint32_t dmn = P188_ARG(1);
			if (dmn < 32u) o->ctl_regdmn_mask |= (1u << dmn);
		}
		break;
	case VENICE_P188_MSG_CALSM:
		P188_LEN(5);
		o->calsm_cnt++;
		if (P188_ARG(3) != 0u) o->calsm_db_exist++;
		break;
	case VENICE_P188_MSG_SCAN_RXDCO:
		P188_LEN(6);
		o->scan_rxdco_cnt++;
		break;
	case VENICE_P188_MSG_RESET_PHY2:
		P188_LEN(9);
		o->phy_nf = (int32_t)P188_ARG(2);
		o->phy_pwr_mask = P188_ARG(3);
		o->phy_board_id = P188_ARG(5);
		break;
	default:
		break;
	}
#undef P188_ARG
#undef P188_LEN
}

static inline uint16_t
venice_p188_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p188_obs_parse_frame(struct venice_p188_obs *o, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t rec_magic, uint32_t max_iters)
{
	if (!o || !wmi || wmi_len < 8u || start_off >= wmi_len) {
		return 0u;
	}
	/* Exact Fig v2 FWLOG v2 record envelope matching venice_p179_count_bmh_fail:
	 *   +0..3: rec_magic (LE u32), +4..7: ts_ticks (LE u32), +8: plen,
	 *   +9: mod_id, +10..11: msg_id (LE u16), +12..: payload (plen bytes). */
	uint16_t tlv_len = venice_p188_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail)
	    ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_p188_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_p188_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) {
				break;
			}
			venice_p188_obs_record(o, msg_id, wmi + off + 12u, plen);
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_p188_r32_le(wmi + off) != rec_magic &&
			    venice_p188_r32_le(wmi + off + pad) == rec_magic) {
				off += pad;
			}
		} else {
			uint32_t adv = (off & 3u) != 0u ? (4u - (off & 3u)) : 4u;
			if (adv > pay_end - off) {
				break;
			}
			off += adv;
		}
	}
	return seen;
}

#endif /* VENICE_FIG_P188_H */
