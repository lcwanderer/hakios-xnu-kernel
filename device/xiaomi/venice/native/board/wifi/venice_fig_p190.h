/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) pre-WMI_INIT/COEX/SYSPM observer, WMI_INIT A/B patch
 * controls, DP RX readiness verifier/hardening helpers, and static tx[18]=30
 * stats classifier (wifi_p190, default 0, sanitized to 0x3f).
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero memcpy/memset, zero logging side effects. Zero PMIC/VRM changes.
 *
 * Opt-in boot-arg wifi_p190 (default 0):
 *   bit 0 (0x01) VENICE_P190_OBS:
 *       Passive FWLOG v2 observer extending p188 without modifying p188:
 *       - Separates 0x66b6 (SYSPM_SOC1=0x2000000), 0x66b7 (SOC_DBG_SEL),
 *         0x66b8 (SYSPM_SOC2=0x2040000, correcting v188 REPORT attribution),
 *         and 0x66b9 (SYSPM_TLMM + bit 10 tracking: 0xeb60 vs 0xef60).
 *       - Records first ts_ticks and frame_dt_ms for 0x090f (BMH fail),
 *         0x66b9 (SYSPM_TLMM), 0x413d (COEX_WGHTS), and 0x08db (Soft Abort).
 *       - Captures 0x413e (WGHTS W10), 0x41da (POST_DCVS_MODE_CHANGE),
 *         0x417a (WAL_COEX_MNGR), 0x4025 (ALT_CHM), 0x40d9 (BAND_CHANGE),
 *         0x406d/0x4076/0x411d (UWB coex), 0x5c34 (tx_chain_mask drops to 0),
 *         and all 9 ResetPhyInputCommon (0x5fe2) arguments.
 *   bit 1 (0x02) VENICE_P190_INIT_CM3:
 *       Patches already-packed WMI_INIT (0x1) resource_config tx/rx_chain_mask
 *       (+0x20/+0x24) from 7 -> 3 to match live SREX-MP (cm2=3/3 cm5=3/3).
 *   bit 2 (0x04) VENICE_P190_INIT_HSVC_CLEAN:
 *       Patches already-packed WMI_INIT (0x1) host_svc (+0x110) to clear
 *       HOST_SVC_SUSP (0xc0) and HOST_SVC_B25 (0x02000000) for clean A/B.
 *   bit 3 (0x08) VENICE_P190_FWOL_AND_PREP:
 *       Enables FWOL_ILP_HW_ASSIST (PDEV 0xca=0, 0xcf=1) and PRE_ENABLE_PARAMS
 *       (0x4d=3, 0x6d=15, 0xc0=0, 0xa4/a5/c1/c2=0), both 0 in r1344/r1345.
 *   bit 4 (0x10) VENICE_P190_INIT_HM5_DJ:
 *       Opt-in hm=5 disjoint band_to_mac (b0=1:2312-2732, b1=2:4900-7125, f2=1)
 *       paired with SREX_WIRE/NUM_VDEVS5/FEAT_404D. Logs honest warning
 *       because r1087 (without those bits) asserted line#147.
 *   bit 5 (0x20) VENICE_P190_DP_AUDIT:
 *       Verifies post-flush shadow HP0/HP1 == 64, scans full 64 KiB RX pool
 *       per active MAC ring, logs VENICE-WIFI6-P190-DP, and warns if active=1
 *       is requested (r1345 still hit line#3262 at 20.1 ms with n_probes=1).
 */
#ifndef VENICE_FIG_P190_H
#define VENICE_FIG_P190_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P190_OBS                 (1u << 0) /* 0x01 */
#define VENICE_P190_INIT_CM3            (1u << 1) /* 0x02 */
#define VENICE_P190_INIT_HSVC_CLEAN     (1u << 2) /* 0x04 */
#define VENICE_P190_FWOL_AND_PREP       (1u << 3) /* 0x08 */
#define VENICE_P190_INIT_HM5_DJ         (1u << 4) /* 0x10 */
#define VENICE_P190_DP_AUDIT            (1u << 5) /* 0x20 */
#define VENICE_P190_MASK                0x3fu

/* WMI_INIT (0x1) resource_config layout constants (verified vs venice_fig_wmi.h) */
#define VENICE_P190_WMI_CMD_INIT        0x0001u
#define VENICE_P190_WMI_TLV_RSRC_CFG    0x004bu
#define VENICE_P190_INIT_RSRC_OFF       44u   /* 8 HTC + 4 WMI + 32 fixed_param */
#define VENICE_P190_INIT_RSRC_LEN       0x15cu
#define VENICE_P190_INIT_TX_CM_OFF      0x20u
#define VENICE_P190_INIT_RX_CM_OFF      0x24u
#define VENICE_P190_INIT_HSVC_OFF       0x110u
#define VENICE_P190_HSVC_STRIP_MASK     (0x000000c0u | 0x02000000u)

/* Matching Fig v2 DP ring layout constants (cross-checked via _Static_assert in wifi.c) */
#define VENICE_P190_DP_DMA_BYTES        0x00040000u
#define VENICE_P190_DP_OFF_HP_BUF       0x00000u
#define VENICE_P190_DP_OFF_TP_BUF       0x00040u
#define VENICE_P190_DP_OFF_HP_DST       0x00080u
#define VENICE_P190_DP_OFF_TP_DST       0x000c0u
#define VENICE_P190_DP_OFF_HP_BUF1      0x00100u
#define VENICE_P190_DP_OFF_TP_BUF1      0x00140u
#define VENICE_P190_DP_OFF_RXDMA_BUF    0x01000u
#define VENICE_P190_DP_OFF_RXDMA_BUF1   0x01400u
#define VENICE_P190_DP_OFF_RXDMA_DST    0x02000u
#define VENICE_P190_DP_OFF_RXBUFS       0x04000u
#define VENICE_P190_DP_OFF_RXBUFS1      0x14000u
#define VENICE_P190_DP_BUF_NENT         64u
#define VENICE_P190_DP_BUF_ESZ          8u
#define VENICE_P190_DP_DST_NENT         64u
#define VENICE_P190_DP_DST_ESZ          48u
#define VENICE_P190_DP_RXBUF_COUNT      32u
#define VENICE_P190_DP_RXBUF_SIZE       2048u
#define VENICE_P190_DP_POSTED_DW        (VENICE_P190_DP_RXBUF_COUNT * (VENICE_P190_DP_BUF_ESZ / 4u))
#define VENICE_P190_DP_POOL_BYTES       (VENICE_P190_DP_RXBUF_COUNT * VENICE_P190_DP_RXBUF_SIZE)
#define VENICE_P190_HTT_H2T_RX_RING_CFG 0x0cu

/* Data20.msc 0x100784cb msg IDs (verified argc * 4 B) */
#define VENICE_P190_MSG_SOFT_ABORT      0x08dbu /* argc=1 (4 B) */
#define VENICE_P190_MSG_BMH_FAIL        0x090fu /* argc=0 (0 B) */
#define VENICE_P190_MSG_ALT_CHM         0x4025u /* argc=7 (28 B) */
#define VENICE_P190_MSG_UWB_MON         0x406du /* argc=4 (16 B) */
#define VENICE_P190_MSG_UWB_UPD         0x4076u /* argc=3 (12 B) */
#define VENICE_P190_MSG_BAND_CHG        0x40d9u /* argc=2 (8 B) */
#define VENICE_P190_MSG_UWB_BDF_ERR     0x411du /* argc=1 (4 B) */
#define VENICE_P190_MSG_COEX_WGHTS      0x413du /* argc=8 (32 B) */
#define VENICE_P190_MSG_COEX_WGHTS10    0x413eu /* argc=4 (16 B) */
#define VENICE_P190_MSG_COEX_MNGR       0x417au /* argc=8 (32 B) */
#define VENICE_P190_MSG_COEX_MODE       0x41d9u /* argc=5 (20 B) */
#define VENICE_P190_MSG_POST_DCVS       0x41dau /* argc=7 (28 B) */
#define VENICE_P190_MSG_SET_TX_CM       0x5c34u /* argc=4 (16 B) */
#define VENICE_P190_MSG_RESET_PHY2      0x5fe2u /* argc=9 (36 B) */
#define VENICE_P190_MSG_SYSPM_SOC1      0x66b6u /* argc=1 (4 B) */
#define VENICE_P190_MSG_SYSPM_SEL       0x66b7u /* argc=1 (4 B) */
#define VENICE_P190_MSG_SYSPM_SOC2      0x66b8u /* argc=1 (4 B) */
#define VENICE_P190_MSG_SYSPM_TLMM      0x66b9u /* argc=1 (4 B) */

/* Bounded <= 148 B log formats */
#define VENICE_P190_LOG_MAX_BYTES       148u
#define VENICE_P190_LOG_FMT \
	"VENICE-WIFI6-P190: mask=0x%x obs=%u cm3=%u hsvc=%u fwol=%u hm5=%u dpa=%u\n"
#define VENICE_P190_INIT_FMT \
	"VENICE-WIFI6-P190-INIT: patched=1 cm=%u/%u hsv=0x%x->0x%x hm5=%u warn=%s\n"
#define VENICE_P190_SYS_FMT \
	"VENICE-WIFI6-P190-SYS: s1=%x sel=%x s2=%x tl=%x b10=%u w10=%x/%x/%x/%x\n"
#define VENICE_P190_TIME_FMT \
	"VENICE-WIFI6-P190-TM: bmh=%u/%x tl=%u/%x w=%u/%x sa=%u/%x\n"
#define VENICE_P190_COEX_FMT \
	"VENICE-WIFI6-P190-CX: dc=%x/%x/%x m=%x/%x/%u/%u ac=%x/%x uw=%u/%u/%x\n"
#define VENICE_P190_MNGR_FMT \
	"VENICE-WIFI6-P190-MN: n=%x e=%x bm=%x st=%x r=%x bt=%x/%x uw=%x cf=%x\n"
#define VENICE_P190_PHY_FMT \
	"VENICE-WIFI6-P190-PH: c=%u s=%u ini=%x ml=%u ag=%u a6=%u cm=%x/%x\n"
#define VENICE_P190_DP_FMT \
	"VENICE-WIFI6-P190-DP: at=%s ok=%u hp=%u/%u tp=%u/%u/%u u=%u/%u\n"
#define VENICE_P190_ACTWARN_FMT \
	"VENICE-WIFI6-P190-ACTWARN: risk=l3262_20ms nprobes=1 act=1\n"

struct venice_p190_obs {
	/* SYSPM (distinct 0x66b6..0x66b9) */
	uint32_t syspm_soc1;
	uint32_t syspm_sel;
	uint32_t syspm_soc2;
	uint32_t syspm_tlmm;
	uint8_t  syspm_tlmm_b10;
	/* First-seen frame_dt_ms & ts_ticks */
	bool     seen_bmh;
	bool     seen_tlmm;
	bool     seen_wghts;
	bool     seen_sa;
	uint32_t bmh_dt_ms, bmh_ts;
	uint32_t tlmm_dt_ms, tlmm_ts;
	uint32_t wghts_dt_ms, wghts_ts;
	uint32_t sa_dt_ms, sa_ts;
	/* WGHTS W10 (0x413e) */
	uint32_t w10[4];
	/* POST_DCVS_MODE_CHANGE (0x41da) */
	uint32_t dcvs_new, dcvs_old, dcvs_bmm;
	uint32_t dcvs_mac0, dcvs_mac1;
	uint8_t  dcvs_m0_2x2, dcvs_m1_2x2;
	/* ALT_CHM (0x4025) & BAND_CHANGE (0x40d9) */
	uint32_t alt_en, alt_chm, band_alt_en;
	/* UWB (0x406d/0x4076/0x411d) */
	uint32_t uwb_bdf_err_cnt, uwb_bdf_err_last;
	uint32_t uwb_mon_active, uwb_upd_cnt;
	/* WAL_COEX_MNGR (0x417a) */
	uint32_t mngr_cnt, mngr_err, mngr_bm, mngr_stim, mngr_reason;
	uint32_t mngr_btsm, mngr_bt_res, mngr_uwb_res, mngr_cfg;
	/* ResetPhyInputCommon (0x5fe2) extra args */
	uint32_t phy_conc, phy_sbs, phy_load_ini, phy_emlsr, phy_agile, phy_adc6x;
	/* SET tx_chain_mask (0x5c34) */
	uint32_t tx_cm_cnt, tx_cm_to_zero;
	uint32_t bad_len;
};

struct venice_p190_dp_rx_frame {
	uint8_t  mac_id;
	uint32_t slot1;
	uint16_t frame_len;
	uint32_t buf_off;
	uint32_t desc_off;
	uint32_t hp_off;
	uint32_t dst_tp_before;
	uint32_t dst_tp_after;
	uint32_t recycle_hp_after;
};

static inline uint32_t
venice_p190_sanitize(uint32_t raw)
{
	return raw & VENICE_P190_MASK;
}

static inline bool
venice_p190_obs_enabled(uint32_t raw)
{
	return (venice_p190_sanitize(raw) & VENICE_P190_OBS) != 0u;
}

static inline bool
venice_p190_init_cm3(uint32_t raw)
{
	return (venice_p190_sanitize(raw) & VENICE_P190_INIT_CM3) != 0u;
}

static inline bool
venice_p190_init_hsvc_clean(uint32_t raw)
{
	return (venice_p190_sanitize(raw) & VENICE_P190_INIT_HSVC_CLEAN) != 0u;
}

static inline bool
venice_p190_fwol_and_prep(uint32_t raw)
{
	return (venice_p190_sanitize(raw) & VENICE_P190_FWOL_AND_PREP) != 0u;
}

static inline bool
venice_p190_init_hm5_dj(uint32_t raw)
{
	return (venice_p190_sanitize(raw) & VENICE_P190_INIT_HM5_DJ) != 0u;
}

static inline bool
venice_p190_dp_audit(uint32_t raw)
{
	return (venice_p190_sanitize(raw) & VENICE_P190_DP_AUDIT) != 0u;
}

static inline uint16_t
venice_p190_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p190_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p190_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Patch an already-packed WMI_CMD_INIT (0x1) HTC frame for opt-in CM=3/3
 * and/or stripped host_svc (without 0xc0 | 0x02000000). */
static inline bool
venice_p190_patch_wmi_init(uint8_t *htc_frame, uint16_t frame_len,
    uint32_t raw_p190, uint32_t *out_cm, uint32_t *out_hsvc_old, uint32_t *out_hsvc_new)
{
	bool do_cm3 = venice_p190_init_cm3(raw_p190);
	bool do_hsvc = venice_p190_init_hsvc_clean(raw_p190);
	if (!htc_frame || (!do_cm3 && !do_hsvc)) {
		return false;
	}
	if (frame_len < VENICE_P190_INIT_RSRC_OFF + 4u + VENICE_P190_INIT_RSRC_LEN) {
		return false;
	}
	if (venice_p190_r32_le(htc_frame + 8u) != VENICE_P190_WMI_CMD_INIT) {
		return false;
	}
	uint8_t *rcw = htc_frame + VENICE_P190_INIT_RSRC_OFF;
	uint16_t rc_len = venice_p190_r16_le(rcw);
	uint16_t rc_tag = venice_p190_r16_le(rcw + 2u);
	if (rc_tag != VENICE_P190_WMI_TLV_RSRC_CFG || rc_len < VENICE_P190_INIT_RSRC_LEN) {
		return false;
	}
	uint32_t cm_tx = venice_p190_r32_le(rcw + VENICE_P190_INIT_TX_CM_OFF);
	uint32_t hsvc_old = venice_p190_r32_le(rcw + VENICE_P190_INIT_HSVC_OFF);
	uint32_t hsvc_new = hsvc_old;
	if (do_cm3) {
		cm_tx = 3u;
		venice_p190_w32_le(rcw + VENICE_P190_INIT_TX_CM_OFF, 3u);
		venice_p190_w32_le(rcw + VENICE_P190_INIT_RX_CM_OFF, 3u);
	}
	if (do_hsvc) {
		hsvc_new = hsvc_old & ~VENICE_P190_HSVC_STRIP_MASK;
		venice_p190_w32_le(rcw + VENICE_P190_INIT_HSVC_OFF, hsvc_new);
	}
	if (out_cm) *out_cm = cm_tx;
	if (out_hsvc_old) *out_hsvc_old = hsvc_old;
	if (out_hsvc_new) *out_hsvc_new = hsvc_new;
	return true;
}

static inline void
venice_p190_obs_record(struct venice_p190_obs *o, uint16_t id,
    const uint8_t *args, uint8_t len, uint32_t ts_ticks, uint32_t frame_dt_ms)
{
	if (!o) {
		return;
	}
#define P190_LEN(n) do { if (len != (uint8_t)((n) * 4u) || ((n) > 0u && !args)) { o->bad_len++; return; } } while (0)
#define P190_ARG(i) venice_p190_r32_le(args + (uint32_t)(i) * 4u)
	switch (id) {
	case VENICE_P190_MSG_BMH_FAIL:
		P190_LEN(0);
		if (!o->seen_bmh) {
			o->seen_bmh = true;
			o->bmh_dt_ms = frame_dt_ms;
			o->bmh_ts = ts_ticks;
		}
		break;
	case VENICE_P190_MSG_SOFT_ABORT:
		P190_LEN(1);
		if (!o->seen_sa) {
			o->seen_sa = true;
			o->sa_dt_ms = frame_dt_ms;
			o->sa_ts = ts_ticks;
		}
		break;
	case VENICE_P190_MSG_SYSPM_SOC1:
		P190_LEN(1);
		o->syspm_soc1 = P190_ARG(0);
		break;
	case VENICE_P190_MSG_SYSPM_SEL:
		P190_LEN(1);
		o->syspm_sel = P190_ARG(0);
		break;
	case VENICE_P190_MSG_SYSPM_SOC2:
		P190_LEN(1);
		o->syspm_soc2 = P190_ARG(0);
		break;
	case VENICE_P190_MSG_SYSPM_TLMM:
		P190_LEN(1);
		o->syspm_tlmm = P190_ARG(0);
		o->syspm_tlmm_b10 = (uint8_t)((o->syspm_tlmm >> 10) & 1u);
		if (!o->seen_tlmm) {
			o->seen_tlmm = true;
			o->tlmm_dt_ms = frame_dt_ms;
			o->tlmm_ts = ts_ticks;
		}
		break;
	case VENICE_P190_MSG_COEX_WGHTS:
		P190_LEN(8);
		if (!o->seen_wghts) {
			o->seen_wghts = true;
			o->wghts_dt_ms = frame_dt_ms;
			o->wghts_ts = ts_ticks;
		}
		break;
	case VENICE_P190_MSG_COEX_WGHTS10:
		P190_LEN(4);
		o->w10[0] = P190_ARG(0);
		o->w10[1] = P190_ARG(1);
		o->w10[2] = P190_ARG(2);
		o->w10[3] = P190_ARG(3);
		break;
	case VENICE_P190_MSG_POST_DCVS:
		P190_LEN(7);
		o->dcvs_new = P190_ARG(0);
		o->dcvs_old = P190_ARG(1);
		o->dcvs_bmm = P190_ARG(2);
		o->dcvs_mac0 = P190_ARG(3);
		o->dcvs_mac1 = P190_ARG(4);
		o->dcvs_m0_2x2 = (uint8_t)(P190_ARG(5) & 1u);
		o->dcvs_m1_2x2 = (uint8_t)(P190_ARG(6) & 1u);
		break;
	case VENICE_P190_MSG_ALT_CHM:
		P190_LEN(7);
		o->alt_en = P190_ARG(2);
		o->alt_chm = P190_ARG(4);
		break;
	case VENICE_P190_MSG_BAND_CHG:
		P190_LEN(2);
		o->band_alt_en = P190_ARG(0);
		break;
	case VENICE_P190_MSG_UWB_BDF_ERR:
		P190_LEN(1);
		o->uwb_bdf_err_cnt++;
		o->uwb_bdf_err_last = P190_ARG(0);
		break;
	case VENICE_P190_MSG_UWB_MON:
		P190_LEN(4);
		o->uwb_mon_active = P190_ARG(2);
		break;
	case VENICE_P190_MSG_UWB_UPD:
		P190_LEN(3);
		o->uwb_upd_cnt++;
		break;
	case VENICE_P190_MSG_COEX_MNGR:
		P190_LEN(8);
		o->mngr_cnt++;
		o->mngr_err = P190_ARG(0);
		o->mngr_bm = P190_ARG(1);
		o->mngr_stim = P190_ARG(2);
		o->mngr_reason = P190_ARG(3);
		o->mngr_btsm = P190_ARG(4);
		o->mngr_bt_res = P190_ARG(5);
		o->mngr_uwb_res = P190_ARG(6);
		o->mngr_cfg = P190_ARG(7);
		break;
	case VENICE_P190_MSG_RESET_PHY2:
		P190_LEN(9);
		o->phy_conc = P190_ARG(0);
		o->phy_sbs = P190_ARG(1);
		o->phy_load_ini = P190_ARG(4);
		o->phy_emlsr = P190_ARG(6);
		o->phy_agile = P190_ARG(7);
		o->phy_adc6x = P190_ARG(8);
		break;
	case VENICE_P190_MSG_SET_TX_CM:
		P190_LEN(4);
		o->tx_cm_cnt++;
		if (P190_ARG(1) == 0u) {
			o->tx_cm_to_zero++;
		}
		break;
	default:
		break;
	}
#undef P190_ARG
#undef P190_LEN
}

static inline uint32_t
venice_p190_obs_parse_frame(struct venice_p190_obs *o, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t rec_magic,
    uint32_t max_iters, uint32_t frame_dt_ms)
{
	if (!o || !wmi || wmi_len < 8u || start_off >= wmi_len) {
		return 0u;
	}
	uint16_t tlv_len = venice_p190_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail)
	    ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_p190_r32_le(wmi + off) == rec_magic) {
			uint32_t ts_ticks = venice_p190_r32_le(wmi + off + 4u);
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_p190_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) {
				break;
			}
			venice_p190_obs_record(o, msg_id, wmi + off + 12u, plen,
			    ts_ticks, frame_dt_ms);
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_p190_r32_le(wmi + off) != rec_magic &&
			    venice_p190_r32_le(wmi + off + pad) == rec_magic) {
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

/* Verify posted RXDMA_BUF shadow HP matches VENICE_P190_DP_POSTED_DW (64 dwords). */
static inline bool
venice_p190_dp_verify_shadow_hp(const uint8_t *dma_va, size_t dma_alloc_sz,
    uint8_t mac_rings, uint32_t *out_hp0, uint32_t *out_hp1)
{
	if (!dma_va || dma_alloc_sz < VENICE_P190_DP_DMA_BYTES || mac_rings == 0u || mac_rings > 2u) {
		if (out_hp0) *out_hp0 = 0u;
		if (out_hp1) *out_hp1 = 0u;
		return false;
	}
	uint32_t hp0 = venice_p190_r32_le(dma_va + VENICE_P190_DP_OFF_HP_BUF);
	uint32_t hp1 = (mac_rings >= 2u)
	    ? venice_p190_r32_le(dma_va + VENICE_P190_DP_OFF_HP_BUF1) : 0u;
	if (out_hp0) *out_hp0 = hp0;
	if (out_hp1) *out_hp1 = hp1;
	if (hp0 != VENICE_P190_DP_POSTED_DW) {
		return false;
	}
	if (mac_rings >= 2u && hp1 != VENICE_P190_DP_POSTED_DW) {
		return false;
	}
	return true;
}

/* Caller-supplied data-frame filter setter for HTT_H2T_MSG_TYPE_RX_RING_SELECTION_CFG
 * (dw3=ctrl, dw4=data, dw5=ucast/mcast/bcast data). Deliberately takes explicit
 * caller masks so unproven filter bits are never injected silently. */
static inline bool
venice_p190_htt_rx_cfg_set_filters(uint8_t *htc_frame, uint16_t frame_len,
    uint32_t dw3_ctrl, uint32_t dw4_data, uint32_t dw5_umb_data)
{
	if (!htc_frame || frame_len < 8u + 120u) {
		return false;
	}
	if ((htc_frame[8u] & 0xffu) != VENICE_P190_HTT_H2T_RX_RING_CFG) {
		return false;
	}
	uint8_t *m = htc_frame + 8u;
	venice_p190_w32_le(m + 0x0cu, dw3_ctrl);
	venice_p190_w32_le(m + 0x10u, dw4_data);
	venice_p190_w32_le(m + 0x14u, dw5_umb_data);
	return true;
}

/* Hardened RXDMA_DST consumer helper: validates HP/TP, error bit, cookie,
 * slot, MAC index, and Ethernet ethertype, recycles buffer descriptor, bumps
 * shadow HP_BUF, advances shadow TP_DST mod ring_dw, and outputs exact buffer
 * offsets so the caller performs cache invalidate (buf/dst) + flush (desc/HP/TP). */
static inline int
venice_p190_dp_dst_consume_one(uint8_t *dma_va, size_t dma_alloc_sz,
    uint64_t iova_base, uint8_t mac_rings, uint32_t rbm, bool allow_eapol,
    bool advance_tp_on_err, struct venice_p190_dp_rx_frame *out)
{
	if (!dma_va || dma_alloc_sz < VENICE_P190_DP_DMA_BYTES ||
	    mac_rings == 0u || mac_rings > 2u) {
		return -22;
	}
	const uint32_t dst_esz_dw = VENICE_P190_DP_DST_ESZ / 4u;
	const uint32_t dst_ring_dw = VENICE_P190_DP_DST_NENT * dst_esz_dw;
	uint32_t dst_hp = venice_p190_r32_le(dma_va + VENICE_P190_DP_OFF_HP_DST);
	uint32_t dst_tp = venice_p190_r32_le(dma_va + VENICE_P190_DP_OFF_TP_DST);
	if (dst_hp >= dst_ring_dw || dst_tp >= dst_ring_dw || (dst_tp % dst_esz_dw) != 0u) {
		return -22;
	}
	if (dst_hp == dst_tp) {
		return -11;
	}
	uint32_t dst_idx = dst_tp / dst_esz_dw;
	const uint8_t *ent_dst = dma_va + VENICE_P190_DP_OFF_RXDMA_DST +
	    dst_idx * VENICE_P190_DP_DST_ESZ;
	uint32_t dw0 = venice_p190_r32_le(ent_dst + 0x00u);
	uint32_t dw1 = venice_p190_r32_le(ent_dst + 0x04u);
	uint32_t dw2 = venice_p190_r32_le(ent_dst + 0x08u);
	uint32_t next_tp = (dst_tp + dst_esz_dw) % dst_ring_dw;
	if (dw0 == 0u && dw1 == 0u) {
		return -11;
	}
	if ((dw2 >> 31) != 0u) {
		if (advance_tp_on_err) {
			venice_p190_w32_le(dma_va + VENICE_P190_DP_OFF_TP_DST, next_tp);
		}
		return -5;
	}
	uint32_t cookie = (dw1 >> 12) & 0xfffffu;
	uint8_t mac_id = (uint8_t)((cookie >> 16) & 1u);
	uint32_t slot1 = cookie & 0xffffu;
	uint16_t flen = (uint16_t)(dw2 & 0x3fffu);
	if (mac_id >= mac_rings || slot1 == 0u || slot1 > VENICE_P190_DP_RXBUF_COUNT ||
	    flen < 14u || flen > 1514u || flen > VENICE_P190_DP_RXBUF_SIZE) {
		if (advance_tp_on_err) {
			venice_p190_w32_le(dma_va + VENICE_P190_DP_OFF_TP_DST, next_tp);
		}
		return -22;
	}
	uint32_t bufs_off = (mac_id == 0u) ? VENICE_P190_DP_OFF_RXBUFS : VENICE_P190_DP_OFF_RXBUFS1;
	uint32_t ring_off = (mac_id == 0u) ? VENICE_P190_DP_OFF_RXDMA_BUF : VENICE_P190_DP_OFF_RXDMA_BUF1;
	uint32_t hp_off = (mac_id == 0u) ? VENICE_P190_DP_OFF_HP_BUF : VENICE_P190_DP_OFF_HP_BUF1;
	uint32_t buf_off = bufs_off + (slot1 - 1u) * VENICE_P190_DP_RXBUF_SIZE;
	const uint8_t *buf = dma_va + buf_off;
	uint16_t et = (uint16_t)(((uint16_t)buf[12] << 8) | (uint16_t)buf[13]);
	bool et_ok = (et == 0x0800u || et == 0x0806u || et == 0x86ddu) ||
	    (allow_eapol && et == 0x888eu);
	if (!et_ok) {
		if (advance_tp_on_err) {
			venice_p190_w32_le(dma_va + VENICE_P190_DP_OFF_TP_DST, next_tp);
		}
		return -22;
	}
	uint32_t buf_esz_dw = VENICE_P190_DP_BUF_ESZ / 4u;
	uint32_t buf_ring_dw = VENICE_P190_DP_BUF_NENT * buf_esz_dw;
	uint32_t hp_dw = venice_p190_r32_le(dma_va + hp_off);
	uint32_t desc_idx = (hp_dw % buf_ring_dw) / buf_esz_dw;
	uint32_t desc_off = ring_off + desc_idx * VENICE_P190_DP_BUF_ESZ;
	uint64_t biova = iova_base + (uint64_t)buf_off;
	venice_p190_w32_le(dma_va + desc_off, (uint32_t)(biova & 0xffffffffULL));
	venice_p190_w32_le(dma_va + desc_off + 4u,
	    (uint32_t)((biova >> 32) & 0xffu) | ((rbm & 0xfu) << 8) | (cookie << 12));
	uint32_t new_hp = (hp_dw + buf_esz_dw) % buf_ring_dw;
	venice_p190_w32_le(dma_va + hp_off, new_hp);
	venice_p190_w32_le(dma_va + VENICE_P190_DP_OFF_TP_DST, next_tp);
	if (out) {
		out->mac_id = mac_id;
		out->slot1 = slot1;
		out->frame_len = flen;
		out->buf_off = buf_off;
		out->desc_off = desc_off;
		out->hp_off = hp_off;
		out->dst_tp_before = dst_tp;
		out->dst_tp_after = next_tp;
		out->recycle_hp_after = new_hp;
	}
	return 0;
}

/* Detect the invariant init-time tx[18]==30 word in WMI_UPDATE_STATS_EVENTID
 * (0x1d004) pdev_stats body (240 B = 60 u32s, byte offset 100 = base(28)+18*4).
 * Returns true when tx_fc==0, rx_fc==0, tx[18]==30, and all other tx[0..23]==0. */
static inline bool
venice_p190_stats_is_static_tx18(const uint8_t *pdev_body, uint32_t body_len,
    uint32_t *out_tx18)
{
	if (!pdev_body || body_len < 124u) {
		if (out_tx18) *out_tx18 = 0u;
		return false;
	}
	uint32_t tx_fc = venice_p190_r32_le(pdev_body + 4u);
	uint32_t rx_fc = venice_p190_r32_le(pdev_body + 8u);
	uint32_t tx18 = venice_p190_r32_le(pdev_body + 28u + 18u * 4u);
	if (out_tx18) *out_tx18 = tx18;
	if (tx_fc != 0u || rx_fc != 0u || tx18 != 30u) {
		return false;
	}
	for (uint32_t i = 0u; i < 24u; i++) {
		if (i == 18u) continue;
		if (venice_p190_r32_le(pdev_body + 28u + i * 4u) != 0u) {
			return false;
		}
	}
	return true;
}

#endif /* VENICE_FIG_P190_H */
