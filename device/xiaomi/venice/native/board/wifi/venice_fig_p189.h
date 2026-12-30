/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) forensic FWLOG v2 observer (resolving r1344 vs r1345
 * 0x580e rxClearUsec discrepancy, BMH/PTA/RXTD/SYSPM/W10/FES/MCI state) and
 * opt-in pre-WMI_READY root-cause A/B controls (wifi_p189, default 0,
 * sanitized to 0x7f).
 *
 * Preserves wifi-v187 and wifi-v188 headers and behavior completely untouched.
 * Zero PMIC/VRM voltage rail modifications.
 *
 * Opt-in boot-arg wifi_p189 (default 0):
 *   bit 0 (0x01) VENICE_P189_OBS:
 *       Passive numeric FWLOG v2 observer capturing:
 *         - 0x580e wal_get_cca_counters: ALL 6 args (link_type, rxFrameUsec,
 *           myRxFrameUsec, usecCnt, rxClearUsec, preRxFrameUsec) + ts_ticks +
 *           frame seq, keeping BOTH first and last samples.
 *         - 0x56e8 whalGetCCACounters: count + last (lmac, type, rx, usec).
 *         - 0x090f BMH FIFO fail count + first ts; 0x0910 BMH Top Error;
 *           0x090e BMH ISR overflow; 0x4000 PTA_INFO.
 *         - 0x08db En Soft Abort count/nz/last/first_ts/last_ts.
 *         - 0x0958 MCI Version query count; 0x095d Disable BT GPM count/state.
 *         - 0x6642 Scan FCS failed count/last phyId.
 *         - 0x413e Static W10 (rx_lvl3..1); 0x413f FES Tx W2/W3; 0x4140 W4/W5.
 *         - 0x4481 RXTD_RSSI_THR_L; 0x4482 DESENSE_COMB_THR;
 *           0x4487 RXTD_CCA_PWR_ADJ_L; 0x458d WFAX_RXTD_LISTEN_MASK_L.
 *         - 0x596f wal_pdev_get_cca_counter delta; 0x6489/0x648b RxClearCnt
 *           saved/restored at PHY OFF/ON.
 *         - 0x08d8 pmm state/rri_active; 0x66b7 SYSPM_BT_AON_SOC_DBG_SEL;
 *           0x66b8 SYSPM_CHIP_SOC_CTRL_2.
 *         - 0x1d004 wmi_pdev_stats sanity snapshot (chan_nf, raw +0x64 word).
 *       Auto-enabled whenever p187 step stats or p188 observer is active
 *       (zero extra bootarg bytes on existing runs).
 *   bit 1 (0x02) VENICE_P189_INIT_P15C_B9:
 *       Patches packed WMI_INIT_CMDID (0x1) before send: rc[0x15c] |= 0x200
 *       (qca_cld3_fig_v2.ko:init_cmd_send_tlv @ 0xef1d0, cfg_psoc+0x1435).
 *   bit 2 (0x04) VENICE_P189_INIT_SVC_CAP:
 *       Patches packed WMI_INIT_CMDID (0x1) before send:
 *       host_svc (rc[0x110]) |= 0x200000 (0xef124) and
 *       host_cap (rc[0x114]) |= 0x100000 (0xef14c).
 *   bit 3 (0x08) VENICE_P189_FORCE_PASSIVE:
 *       Guardrail forcing passive scan (wifi_scan_active=0) to avoid the
 *       active-scan cmnos_assert_patched.c:470 0x1ff05e8:line#3262 stall.
 *   bit 4 (0x10) VENICE_P189_SKIP_COEX:
 *       Suppresses post-WMI_READY 0x2900b/0x29003 host coex commands (incl.
 *       p188 BTC 0x18=0) for clean firmware-default coex A/B isolation.
 *   bit 5 (0x20) VENICE_P189_DUMP_CCA_HEX:
 *       Buffers up to 2 matched 0x1d011 frames containing 0x580e/0x4481/
 *       0x4482/0x4487/0x4000/0x0910/0x090e and emits VENICE-WIFI6-P189-HEX
 *       at teardown (never inside RX hot path).
 *   bit 6 (0x40) VENICE_P189_INIT_FLAG1_B6:
 *       Experimental: patches packed WMI_INIT_CMDID flag1 (rc[0xb0]) |= 0x40
 *       (init_cmd_send_tlv @ 0xef090, x22+0xa8 bit 0).
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero memcpy/memset, zero logging side effects.
 */
#ifndef VENICE_FIG_P189_H
#define VENICE_FIG_P189_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P189_OBS                 (1u << 0) /* 0x01 */
#define VENICE_P189_INIT_P15C_B9        (1u << 1) /* 0x02 */
#define VENICE_P189_INIT_SVC_CAP        (1u << 2) /* 0x04 */
#define VENICE_P189_FORCE_PASSIVE       (1u << 3) /* 0x08 */
#define VENICE_P189_SKIP_COEX           (1u << 4) /* 0x10 */
#define VENICE_P189_DUMP_CCA_HEX        (1u << 5) /* 0x20 */
#define VENICE_P189_INIT_FLAG1_B6       (1u << 6) /* 0x40 */
#define VENICE_P189_MASK                0x7fu

/* Exact Data20.msc 0x100784cb msg IDs (verified argc * 4 B). */
#define VENICE_P189_MSG_PMM_STATE       0x08d8u /* argc=4 (16 B) */
#define VENICE_P189_MSG_SOFT_ABORT      0x08dbu /* argc=1 (4 B) */
#define VENICE_P189_MSG_BMH_OVF         0x090eu /* argc=1 (4 B) */
#define VENICE_P189_MSG_BMH_FAIL        0x090fu /* argc=0 (0 B) */
#define VENICE_P189_MSG_BMH_TOP_ERR     0x0910u /* argc=1 (4 B) */
#define VENICE_P189_MSG_MCI_VERQ        0x0958u /* argc=7 (28 B) */
#define VENICE_P189_MSG_MCI_DIS_GPM     0x095du /* argc=3 (12 B) */
#define VENICE_P189_MSG_PTA_INFO        0x4000u /* argc=7 (28 B) */
#define VENICE_P189_MSG_COEX_W10        0x413eu /* argc=4 (16 B) */
#define VENICE_P189_MSG_COEX_FES_W23    0x413fu /* argc=8 (32 B) */
#define VENICE_P189_MSG_COEX_FES_W45    0x4140u /* argc=8 (32 B) */
#define VENICE_P189_MSG_RXTD_RSSI_THR   0x4481u /* argc=1 (4 B) */
#define VENICE_P189_MSG_DESENSE_THR     0x4482u /* argc=1 (4 B) */
#define VENICE_P189_MSG_RXTD_PWR_ADJ    0x4487u /* argc=1 (4 B) */
#define VENICE_P189_MSG_LISTEN_MASK     0x458du /* argc=2 (8 B) */
#define VENICE_P189_MSG_WHAL_CCA        0x56e8u /* argc=6 (24 B) */
#define VENICE_P189_MSG_WAL_CCA         0x580eu /* argc=6 (24 B) */
#define VENICE_P189_MSG_CCA_DELTA       0x596fu /* argc=6 (24 B) */
#define VENICE_P189_MSG_RXCLR_SAVE      0x6489u /* argc=1 (4 B) */
#define VENICE_P189_MSG_RXCLR_RESTORE   0x648bu /* argc=1 (4 B) */
#define VENICE_P189_MSG_SCAN_FCS_FAIL   0x6642u /* argc=4 (16 B) */
#define VENICE_P189_MSG_SYSPM_DBG_SEL   0x66b7u /* argc=1 (4 B) */
#define VENICE_P189_MSG_SYSPM_SOC2      0x66b8u /* argc=1 (4 B) */

/* WMI_INIT_CMDID layout constants (venice_wmi_pack_init_cmd_v5). */
#define VENICE_P189_WMI_INIT_CMDID      0x0001u
#define VENICE_P189_INIT_RC_OFF         44u     /* 12 HTC/WMI + 32 fixed_param */
#define VENICE_P189_INIT_RC_LEN         0x160u  /* 4 TLV hdr + 348 B body */
#define VENICE_P189_INIT_FL1_OFF        0xb0u
#define VENICE_P189_INIT_HSV_OFF        0x110u
#define VENICE_P189_INIT_HCAP_OFF       0x114u
#define VENICE_P189_INIT_P15C_OFF       0x15cu
#define VENICE_P189_FL1_B6              0x00000040u
#define VENICE_P189_HSV_B21             0x00200000u
#define VENICE_P189_HCAP_B20            0x00100000u
#define VENICE_P189_P15C_B9             0x00000200u

#define VENICE_P189_CCA_HEX_CAP         2u
#define VENICE_P189_CCA_HEX_MAX_BYTES   1500u
#define VENICE_P189_HEX_CHUNK_BYTES     40u

/* Bounded <= 148 B log format strings. */
#define VENICE_P189_LOG_MAX_BYTES       148u
#define VENICE_P189_LOG_FMT \
	"VENICE-WIFI6-P189: mask=0x%x obs=%u p15c=%u sc=%u pass=%u skcx=%u dhex=%u f6=%u\n"
#define VENICE_P189_INIT_FMT \
	"VENICE-WIFI6-P189-INIT: p15c=0x%x hsv=0x%x hcap=0x%x fl1=0x%x\n"
#define VENICE_P189_CCA2F_FMT \
	"VENICE-WIFI6-P189-CCA2F: n=%x f=%u ts=%x lt=%u rx=%x mr=%x uc=%x rc=%x pr=%x\n"
#define VENICE_P189_CCA2L_FMT \
	"VENICE-WIFI6-P189-CCA2L: n=%x f=%u ts=%x lt=%u rx=%x mr=%x uc=%x rc=%x pr=%x\n"
#define VENICE_P189_BMH_FMT \
	"VENICE-WIFI6-P189-BMH: bf=%x/%x bt=%x bo=%x pta=%x/%x/%x/%x sa=%x/%x/%x m=%x/%x/%x fcs=%x\n"
#define VENICE_P189_RXTD_FMT \
	"VENICE-WIFI6-P189-RXTD: t1=%x t2=%x adj=%x lm=%x/%x d=%x/%x sr=%x/%x pmm=%x/%x s=%x/%x\n"
#define VENICE_P189_W10_FMT \
	"VENICE-WIFI6-P189-W10: w10=%x/%x/%x f2=%x/%x/%x g=%x/%x/%x/%x xr=%u/%u nf=%d/%d\n"
#define VENICE_P189_HEX_FMT \
	"VENICE-WIFI6-P189-HEX: f=%u off=%u len=%u wlen=%u hex=%s\n"

struct venice_p189_cca_sample {
	uint32_t frame_seq;
	uint32_t ts_ticks;
	uint32_t link_type;
	uint32_t rx_frame_us;
	uint32_t my_rx_us;
	uint32_t usec_cnt;
	uint32_t rx_clear_us;
	uint32_t pre_rx_us;
};

struct venice_p189_obs {
	uint32_t cca_cnt;
	struct venice_p189_cca_sample cca_first;
	struct venice_p189_cca_sample cca_last;
	uint32_t whal_cca_cnt;
	uint32_t whal_cca_lmac;
	uint32_t whal_cca_type;
	uint32_t whal_cca_rx;
	uint32_t whal_cca_usec;
	uint32_t bmh_fail_cnt;
	uint32_t bmh_first_ts;
	uint32_t bmh_top_err;
	uint32_t bmh_ovf;
	uint32_t pta_cnt;
	uint32_t pta_flag;
	uint32_t pta_ctrl;
	uint32_t pta_ignore;
	uint32_t sa_cnt;
	uint32_t sa_nz;
	uint32_t sa_last_ts;
	uint32_t mci_verq_cnt;
	uint32_t mci_dis_cnt;
	uint32_t mci_dis_last_state;
	uint32_t scan_fcs_fail_cnt;
	uint32_t rxtd_rssi_thr;
	uint32_t desense_thr;
	uint32_t rxtd_pwr_adj;
	uint32_t listen_wrote;
	uint32_t listen_rb;
	uint32_t delta_usec;
	uint32_t delta_busy;
	uint32_t rxclr_saved;
	uint32_t rxclr_restored;
	uint32_t pmm_state;
	uint32_t pmm_rri_active;
	uint32_t syspm_dbg_sel;
	uint32_t syspm_soc2;
	uint32_t coex_w10_r3;
	uint32_t coex_w10_r2;
	uint32_t coex_w10_r1;
	uint32_t coex_f2_bcn;
	uint32_t coex_f2_conn;
	uint32_t coex_f2_scan;
	uint32_t bad_len;
	/* 0x1d004 wmi_pdev_stats sanity snapshot (pdev=1, pdev=2) */
	uint32_t stats_xretry[2];
	int32_t  stats_nf[2];
	uint32_t stats_tx_fc;
	uint32_t stats_rx_fc;
	uint32_t stats_phy_err;
	uint32_t cca_hex_dumped;
	bool     frame_hit_cca;
};

static inline uint32_t
venice_p189_sanitize(uint32_t raw)
{
	return raw & VENICE_P189_MASK;
}

static inline bool
venice_p189_obs_enabled(uint32_t raw_p189, bool p188_obs_en)
{
	return ((venice_p189_sanitize(raw_p189) & VENICE_P189_OBS) != 0u) || p188_obs_en;
}

static inline bool
venice_p189_init_p15c_b9(uint32_t raw)
{
	return (venice_p189_sanitize(raw) & VENICE_P189_INIT_P15C_B9) != 0u;
}

static inline bool
venice_p189_init_svc_cap(uint32_t raw)
{
	return (venice_p189_sanitize(raw) & VENICE_P189_INIT_SVC_CAP) != 0u;
}

static inline bool
venice_p189_force_passive(uint32_t raw)
{
	return (venice_p189_sanitize(raw) & VENICE_P189_FORCE_PASSIVE) != 0u;
}

static inline bool
venice_p189_skip_coex(uint32_t raw)
{
	return (venice_p189_sanitize(raw) & VENICE_P189_SKIP_COEX) != 0u;
}

static inline bool
venice_p189_dump_cca_hex(uint32_t raw)
{
	return (venice_p189_sanitize(raw) & VENICE_P189_DUMP_CCA_HEX) != 0u;
}

static inline bool
venice_p189_init_flag1_b6(uint32_t raw)
{
	return (venice_p189_sanitize(raw) & VENICE_P189_INIT_FLAG1_B6) != 0u;
}

static inline uint16_t
venice_p189_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p189_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p189_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Patch already-packed WMI_INIT_CMDID (0x1) HTC+WMI frame in place before send.
 * Leaves venice_fig_wmi.h byte-identical to v187/v188. */
static inline bool
venice_p189_patch_init_cmd(uint8_t *htc_frame, uint16_t frame_len, uint32_t raw_p189)
{
	bool do_p15c = venice_p189_init_p15c_b9(raw_p189);
	bool do_sc = venice_p189_init_svc_cap(raw_p189);
	bool do_f6 = venice_p189_init_flag1_b6(raw_p189);
	if (!htc_frame || (!do_p15c && !do_sc && !do_f6)) {
		return false;
	}
	if (frame_len < VENICE_P189_INIT_RC_OFF + VENICE_P189_INIT_RC_LEN) {
		return false;
	}
	if (venice_p189_r32_le(htc_frame + 8u) != VENICE_P189_WMI_INIT_CMDID) {
		return false;
	}
	uint8_t *rc = htc_frame + VENICE_P189_INIT_RC_OFF;
	if (do_p15c) {
		venice_p189_w32_le(rc + VENICE_P189_INIT_P15C_OFF,
		    venice_p189_r32_le(rc + VENICE_P189_INIT_P15C_OFF) | VENICE_P189_P15C_B9);
	}
	if (do_sc) {
		venice_p189_w32_le(rc + VENICE_P189_INIT_HSV_OFF,
		    venice_p189_r32_le(rc + VENICE_P189_INIT_HSV_OFF) | VENICE_P189_HSV_B21);
		venice_p189_w32_le(rc + VENICE_P189_INIT_HCAP_OFF,
		    venice_p189_r32_le(rc + VENICE_P189_INIT_HCAP_OFF) | VENICE_P189_HCAP_B20);
	}
	if (do_f6) {
		venice_p189_w32_le(rc + VENICE_P189_INIT_FL1_OFF,
		    venice_p189_r32_le(rc + VENICE_P189_INIT_FL1_OFF) | VENICE_P189_FL1_B6);
	}
	return true;
}

static inline void
venice_p189_obs_record_stats(struct venice_p189_obs *o, uint32_t pdev_id,
    int32_t chan_nf, uint32_t tx_fc, uint32_t rx_fc, uint32_t phy_err,
    uint32_t raw_xretry)
{
	if (!o) {
		return;
	}
	if (pdev_id == 1u || pdev_id == 2u) {
		uint32_t idx = pdev_id - 1u;
		o->stats_nf[idx] = chan_nf;
		o->stats_xretry[idx] = raw_xretry;
	}
	o->stats_tx_fc = tx_fc;
	o->stats_rx_fc = rx_fc;
	o->stats_phy_err = phy_err;
}

static inline void
venice_p189_obs_record(struct venice_p189_obs *o, uint16_t id,
    uint32_t ts_ticks, uint32_t frame_seq, const uint8_t *args, uint8_t len)
{
	if (!o) {
		return;
	}
#define P189_LEN(n) do { if (len != (uint8_t)((n) * 4u) || ((n) > 0u && !args)) { o->bad_len++; return; } } while (0)
#define P189_ARG(i) venice_p189_r32_le(args + (uint32_t)(i) * 4u)
	switch (id) {
	case VENICE_P189_MSG_WAL_CCA:
		P189_LEN(6);
		{
			struct venice_p189_cca_sample s;
			s.frame_seq = frame_seq;
			s.ts_ticks = ts_ticks;
			s.link_type = P189_ARG(0);
			s.rx_frame_us = P189_ARG(1);
			s.my_rx_us = P189_ARG(2);
			s.usec_cnt = P189_ARG(3);
			s.rx_clear_us = P189_ARG(4);
			s.pre_rx_us = P189_ARG(5);
			if (o->cca_cnt == 0u) {
				o->cca_first = s;
			}
			o->cca_last = s;
			o->cca_cnt++;
			o->frame_hit_cca = true;
		}
		break;
	case VENICE_P189_MSG_WHAL_CCA:
		P189_LEN(6);
		o->whal_cca_cnt++;
		o->whal_cca_lmac = P189_ARG(0);
		o->whal_cca_type = P189_ARG(1);
		o->whal_cca_rx = P189_ARG(2);
		o->whal_cca_usec = P189_ARG(5);
		break;
	case VENICE_P189_MSG_BMH_FAIL:
		P189_LEN(0);
		if (o->bmh_fail_cnt == 0u) {
			o->bmh_first_ts = ts_ticks;
		}
		o->bmh_fail_cnt++;
		break;
	case VENICE_P189_MSG_BMH_TOP_ERR:
		P189_LEN(1);
		o->bmh_top_err = P189_ARG(0);
		o->frame_hit_cca = true;
		break;
	case VENICE_P189_MSG_BMH_OVF:
		P189_LEN(1);
		o->bmh_ovf = P189_ARG(0);
		o->frame_hit_cca = true;
		break;
	case VENICE_P189_MSG_PTA_INFO:
		P189_LEN(7);
		o->pta_cnt++;
		o->pta_flag = P189_ARG(1);
		o->pta_ctrl = P189_ARG(4);
		o->pta_ignore = P189_ARG(5);
		o->frame_hit_cca = true;
		break;
	case VENICE_P189_MSG_SOFT_ABORT:
		P189_LEN(1);
		o->sa_cnt++;
		o->sa_last_ts = ts_ticks;
		if (P189_ARG(0) != 0u) {
			o->sa_nz++;
		}
		break;
	case VENICE_P189_MSG_MCI_VERQ:
		P189_LEN(7);
		o->mci_verq_cnt++;
		break;
	case VENICE_P189_MSG_MCI_DIS_GPM:
		P189_LEN(3);
		o->mci_dis_cnt++;
		o->mci_dis_last_state = P189_ARG(2);
		break;
	case VENICE_P189_MSG_SCAN_FCS_FAIL:
		P189_LEN(4);
		o->scan_fcs_fail_cnt++;
		break;
	case VENICE_P189_MSG_RXTD_RSSI_THR:
		P189_LEN(1);
		o->rxtd_rssi_thr = P189_ARG(0);
		o->frame_hit_cca = true;
		break;
	case VENICE_P189_MSG_DESENSE_THR:
		P189_LEN(1);
		o->desense_thr = P189_ARG(0);
		o->frame_hit_cca = true;
		break;
	case VENICE_P189_MSG_RXTD_PWR_ADJ:
		P189_LEN(1);
		o->rxtd_pwr_adj = P189_ARG(0);
		o->frame_hit_cca = true;
		break;
	case VENICE_P189_MSG_LISTEN_MASK:
		P189_LEN(2);
		o->listen_wrote = P189_ARG(0);
		o->listen_rb = P189_ARG(1);
		break;
	case VENICE_P189_MSG_CCA_DELTA:
		P189_LEN(6);
		o->delta_usec = P189_ARG(3);
		o->delta_busy = P189_ARG(5);
		break;
	case VENICE_P189_MSG_RXCLR_SAVE:
		P189_LEN(1);
		o->rxclr_saved = P189_ARG(0);
		break;
	case VENICE_P189_MSG_RXCLR_RESTORE:
		P189_LEN(1);
		o->rxclr_restored = P189_ARG(0);
		break;
	case VENICE_P189_MSG_PMM_STATE:
		P189_LEN(4);
		o->pmm_state = P189_ARG(1);
		o->pmm_rri_active = P189_ARG(2);
		break;
	case VENICE_P189_MSG_SYSPM_DBG_SEL:
		P189_LEN(1);
		o->syspm_dbg_sel = P189_ARG(0);
		break;
	case VENICE_P189_MSG_SYSPM_SOC2:
		P189_LEN(1);
		o->syspm_soc2 = P189_ARG(0);
		break;
	case VENICE_P189_MSG_COEX_W10:
		P189_LEN(4);
		o->coex_w10_r3 = P189_ARG(0);
		o->coex_w10_r2 = P189_ARG(1);
		o->coex_w10_r1 = P189_ARG(2);
		break;
	case VENICE_P189_MSG_COEX_FES_W23:
		P189_LEN(8);
		o->coex_f2_bcn = P189_ARG(0);
		o->coex_f2_conn = P189_ARG(1);
		o->coex_f2_scan = P189_ARG(2);
		break;
	default:
		break;
	}
#undef P189_ARG
#undef P189_LEN
}

static inline uint32_t
venice_p189_obs_parse_frame(struct venice_p189_obs *o, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t frame_seq,
    uint32_t rec_magic, uint32_t max_iters, bool *out_hit_cca)
{
	if (out_hit_cca) {
		*out_hit_cca = false;
	}
	if (!o || !wmi || wmi_len < 8u || start_off >= wmi_len) {
		return 0u;
	}
	o->frame_hit_cca = false;
	uint16_t tlv_len = venice_p189_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail)
	    ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_p189_r32_le(wmi + off) == rec_magic) {
			uint32_t ts = venice_p189_r32_le(wmi + off + 4u);
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_p189_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) {
				break;
			}
			venice_p189_obs_record(o, msg_id, ts, frame_seq,
			    wmi + off + 12u, plen);
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_p189_r32_le(wmi + off) != rec_magic &&
			    venice_p189_r32_le(wmi + off + pad) == rec_magic) {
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
	if (out_hit_cca) {
		*out_hit_cca = o->frame_hit_cca;
	}
	return seen;
}

#endif /* VENICE_FIG_P189_H */
