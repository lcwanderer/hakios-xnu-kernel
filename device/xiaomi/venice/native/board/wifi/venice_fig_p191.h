/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) v191 unified true-FW-timestamp observer & opt-in A/B
 * helpers merging wifi-v189, wifi-v190, and wifi-v190-bdf insights informed
 * by live r1348 (bt=0 T1=000000 -> tl=ef60 b10=1) and r1349 (bt=0 T1=010111
 * cm=3/3 hsv=0x20804000 fwol=1 DP_AUDIT=1 -> ok=1/hp=64/64/rxc=99% busy).
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero memcpy/memset, zero float, zero logging side effects. Zero
 * PMIC/VRM voltage rail mutations.
 *
 * Fixes vs v190:
 *   1. True firmware 19.2 MHz timestamps (relative to first 0x1d011 frame
 *      base_ts) instead of host wall-clock drain ms (v190 P190-TM conflated
 *      bmh/tl/wghts to 1072/1076 ms because they drained in the same ms).
 *   2. Captures MCI handshake messages (0x0958 Version Query, 0x0959 WLAN
 *      resp, 0x095d Disable BT GPM, 0x0954 UpdatePending, 0x08e4 UWB MCI
 *      complete, 0x4192 WCI2 state) and exact 0x848c -> 0x090f delta_us for
 *      bt=3 + full 89-tag cgobtnv20.b27 A/B runs (r1351/r1352).
 *   3. Captures 0x5c34 SET tx_chain_mask[idx]: new<-old, pdev for both pdev=0
 *      and pdev=1 with exact FW dt_us, plus 0x41d9/0x0989/0x4025/0x40d9/0x580e.
 *   4. Records wmi_ready -> pre_scan sub-phase wall-clock timestamps (w_ms of
 *      wmi_ready, 1d021, dp_srng, htt_ver, pre_scan) alongside rx_clear/cycle
 *      delta and busy percentage x100 to pinpoint the ~3.3 ms dfree window.
 *
 * Opt-in boot-arg wifi_p191 (default 0, sanitized to 0x3f):
 *   bit 0 (0x01) VENICE_P191_OBS:
 *       Enables P191 true-FW-timestamp observer (0x090f/0x848c/0x66b9/0x5c34/
 *       0x41d9/0x0989/0x4025/0x40d9/0x08db/0x0958/0x0959/0x095d/0x0954/0x08e4/
 *       0x4192/0x580e) + P191-WRS sub-phase rx_clear breakdown.
 *   bit 1 (0x02) VENICE_P191_INIT_FULL_STOCK:
 *       Convenience WMI_INIT stock flag helper applying p+0x15c|=0x200,
 *       host_svc|=0x200000, host_cap|=0x100000 (reuses v189 patch helper).
 *   bit 2 (0x04) VENICE_P191_REGD_CN_CTL:
 *       Enables verified CN CTL (0x61/0x0f for regdb_xiaomi.bin, 0x46/0x0d if
 *       p175-patched) when 0x4001 is forced (fixing legacy FCC 0x10/0x10).
 *   bit 3 (0x08) VENICE_P191_SKIP_COEX:
 *       Suppresses post-WMI_READY 0x2900b/0x29003 host coex commands for clean
 *       bt=3 + full 89-tag cgobtnv20.b27 firmware-default coex isolation.
 *   bit 4 (0x10) VENICE_P191_DUMP_HEX:
 *       Buffers up to 2 matched 0x1d011 frames containing 0x090f/0x0958/
 *       0x095d/0x5c34/0x580e/0x4192 and logs bounded hex chunks at teardown.
 *   bit 5 (0x20) VENICE_P191_FORCE_PASSIVE:
 *       Guardrail forcing passive scan (wifi_scan_active=0) to avoid line#3262.
 */
#ifndef VENICE_FIG_P191_H
#define VENICE_FIG_P191_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P191_OBS                 (1u << 0) /* 0x01 */
#define VENICE_P191_INIT_FULL_STOCK     (1u << 1) /* 0x02 */
#define VENICE_P191_REGD_CN_CTL         (1u << 2) /* 0x04 */
#define VENICE_P191_SKIP_COEX           (1u << 3) /* 0x08 */
#define VENICE_P191_DUMP_HEX            (1u << 4) /* 0x10 */
#define VENICE_P191_FORCE_PASSIVE       (1u << 5) /* 0x20 */
#define VENICE_P191_MASK                0x3fu

/* Exact Data20.msc 0x100784cb msg IDs (all verified argc * 4 B). */
#define VENICE_P191_MSG_SOFT_ABORT      0x08dbu /* argc=1 (4 B) */
#define VENICE_P191_MSG_UWB_MCI_DONE    0x08e4u /* argc=0 (0 B) */
#define VENICE_P191_MSG_BMH_FAIL        0x090fu /* argc=0 (0 B) */
#define VENICE_P191_MSG_MCI_PENDING     0x0954u /* argc=3 (12 B) */
#define VENICE_P191_MSG_MCI_VERQ        0x0958u /* argc=7 (28 B) */
#define VENICE_P191_MSG_MCI_WRESP       0x0959u /* argc=5 (20 B) */
#define VENICE_P191_MSG_MCI_DIS_GPM     0x095du /* argc=3 (12 B) */
#define VENICE_P191_MSG_TXGRANT         0x0989u /* argc=5 (20 B) */
#define VENICE_P191_MSG_ALT_CHM         0x4025u /* argc=7 (28 B) */
#define VENICE_P191_MSG_BAND_CHG        0x40d9u /* argc=2 (8 B) */
#define VENICE_P191_MSG_WCI2_INIT       0x4192u /* argc=8 (32 B) */
#define VENICE_P191_MSG_COEX_MODE       0x41d9u /* argc=5 (20 B) */
#define VENICE_P191_MSG_WAL_CCA         0x580eu /* argc=6 (24 B) */
#define VENICE_P191_MSG_SET_TX_CM       0x5c34u /* argc=4 (16 B) */
#define VENICE_P191_MSG_SYSPM_TLMM      0x66b9u /* argc=1 (4 B) */
#define VENICE_P191_MSG_PHYRF_SVC       0x848cu /* argc=6 (24 B) */

#define VENICE_P191_HEX_CAP             2u
#define VENICE_P191_HEX_MAX_BYTES       1500u
#define VENICE_P191_HEX_CHUNK_BYTES     40u

/* Bounded <= 148 B log format strings. */
#define VENICE_P191_LOG_MAX_BYTES       148u
#define VENICE_P191_LOG_FMT \
	"VENICE-WIFI6-P191: mask=0x%x obs=%u fstk=%u cnctl=%u skcx=%u dhex=%u pass=%u\n"
#define VENICE_P191_TM_FMT \
	"VENICE-WIFI6-P191-TM: bmh=%u/%u tl=%u/%x/%u cm=%u/%u sa=%u/%u cc=%u/%u\n"
#define VENICE_P191_BMH_FMT \
	"VENICE-WIFI6-P191-BMH: pmod=%u op=%u phy=%u w=%u d=%u b10=%u tl0=%x tl1=%x\n"
#define VENICE_P191_CM_FMT \
	"VENICE-WIFI6-P191-CM: n=%u z=%u c0=%u/%u/%u>%u c1=%u/%u/%u>%u md=%u/%u>%u\n"
#define VENICE_P191_MCI_FMT \
	"VENICE-WIFI6-P191-MCI: q=%u/%u wr=%u dis=%u/%x p=%u/%x uwb=%u/%u wc=%u/%x\n"
#define VENICE_P191_WRS_FMT \
	"VENICE-WIFI6-P191-WRS: wr=%u d21=%u dp=%u hv=%u ps=%u df=%u dc=%u b=%u\n"
#define VENICE_P191_CCA_FMT \
	"VENICE-WIFI6-P191-CCA: n=%u us=%u rxc=%x uc=%x tg=%u/%u ac=%u bc=%u\n"
#define VENICE_P191_HEX_FMT \
	"VENICE-WIFI6-P191-HEX: f=%u off=%u len=%u wlen=%u hex=%s\n"

struct venice_p191_obs {
	bool     have_f1_base;
	uint32_t f1_base_ts;
	/* Last 0x848c before first 0x090f */
	bool     have_pre_bmh_svc;
	uint32_t last_svc_mod, last_svc_op, last_svc_phy, last_svc_wait, last_svc_us;
	uint32_t bmh_svc_mod, bmh_svc_op, bmh_svc_phy, bmh_svc_wait, bmh_svc_delta_us;
	/* 0x090f BMH fail */
	uint32_t bmh_cnt, bmh_first_us;
	/* 0x66b9 SYSPM_TLMM */
	uint32_t tlmm_cnt, tlmm_first, tlmm_last, tlmm_first_us;
	uint8_t  tlmm_b10;
	/* 0x5c34 SET tx_chain_mask[idx]: new<-old, pdev */
	uint32_t tx_cm_cnt, tx_cm_to_zero;
	uint32_t cm_idx[2], cm_pdev[2], cm_old[2], cm_new[2], cm_us[2];
	uint8_t  cm_saved;
	/* 0x41d9 WAL_COEX_MODE_CHANGE */
	uint32_t mode_val, mode_sub_old, mode_sub_new, mode_bm_old, mode_bm_new, mode_us;
	/* 0x0989 TXGRANT, 0x4025 ALT_CHM, 0x40d9 BAND_CHG */
	uint32_t tg_cnt, tg_first_us;
	uint32_t alt_en, band_alt_en;
	/* 0x08db Soft Abort */
	uint32_t sa_cnt, sa_first_us;
	/* MCI + WCI2 (0x0958/0x0959/0x095d/0x0954/0x08e4/0x4192) */
	uint32_t mci_q_cnt, mci_q_first_us, mci_wresp_cnt;
	uint32_t mci_dis_cnt, mci_dis_last;
	uint32_t mci_pend_cnt, mci_pend_last;
	uint32_t uwb_done_cnt, uwb_done_us;
	uint32_t wci2_cnt, wci2_err_retry;
	/* 0x580e wal_get_cca_counters */
	uint32_t cca_cnt, cca_first_us, cca_rxc, cca_uc;
	/* wmi_ready -> pre_scan wall-clock sub-phases (ms) + rx_clear */
	uint32_t wr_ms, d21_ms, dp_ms, hv_ms, ps_ms;
	uint32_t wr_clr, wr_cyc, ps_clr, ps_cyc;
	uint32_t bad_len;
	bool     frame_hit_hex;
};

static inline uint32_t
venice_p191_sanitize(uint32_t raw)
{
	return raw & VENICE_P191_MASK;
}

static inline bool
venice_p191_obs_enabled(uint32_t raw)
{
	return (venice_p191_sanitize(raw) & VENICE_P191_OBS) != 0u;
}

static inline bool
venice_p191_init_full_stock(uint32_t raw)
{
	return (venice_p191_sanitize(raw) & VENICE_P191_INIT_FULL_STOCK) != 0u;
}

static inline bool
venice_p191_regd_cn_ctl(uint32_t raw)
{
	return (venice_p191_sanitize(raw) & VENICE_P191_REGD_CN_CTL) != 0u;
}

static inline bool
venice_p191_skip_coex(uint32_t raw)
{
	return (venice_p191_sanitize(raw) & VENICE_P191_SKIP_COEX) != 0u;
}

static inline bool
venice_p191_dump_hex(uint32_t raw)
{
	return (venice_p191_sanitize(raw) & VENICE_P191_DUMP_HEX) != 0u;
}

static inline bool
venice_p191_force_passive(uint32_t raw)
{
	return (venice_p191_sanitize(raw) & VENICE_P191_FORCE_PASSIVE) != 0u;
}

static inline uint16_t
venice_p191_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p191_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Convert 19.2 MHz firmware ticks (frame_base_ts + rec_ts - f1_base_ts) to integer us. */
static inline uint32_t
venice_p191_fw_dt_us(const struct venice_p191_obs *o, uint32_t frame_base_ts, uint32_t rec_ts)
{
	if (!o || !o->have_f1_base || frame_base_ts == 0u) {
		return 0u;
	}
	uint32_t abs_ts = frame_base_ts + rec_ts;
	uint32_t diff = abs_ts - o->f1_base_ts;
	return (uint32_t)(((uint64_t)diff * 10ULL) / 192ULL);
}

/* Compute exact wmi_ready -> pre_scan delta free ticks and busy % x100 (integer only). */
static inline void
venice_p191_wrs_deltas(const struct venice_p191_obs *o,
    uint32_t *out_dfree, uint32_t *out_dcyc, uint32_t *out_busy_x100)
{
	uint32_t dfree = 0u, dcyc = 0u, bx100 = 0u;
	if (o && o->ps_cyc > o->wr_cyc && o->ps_clr >= o->wr_clr) {
		dcyc = o->ps_cyc - o->wr_cyc;
		uint32_t drxc = o->ps_clr - o->wr_clr;
		if (dcyc >= drxc) {
			dfree = dcyc - drxc;
			bx100 = (uint32_t)(((uint64_t)drxc * 10000ULL) / (uint64_t)dcyc);
		}
	}
	if (out_dfree) *out_dfree = dfree;
	if (out_dcyc) *out_dcyc = dcyc;
	if (out_busy_x100) *out_busy_x100 = bx100;
}

static inline void
venice_p191_obs_record(struct venice_p191_obs *o, uint16_t id,
    const uint8_t *args, uint8_t len, uint32_t frame_base_ts, uint32_t rec_ts)
{
	if (!o) {
		return;
	}
	if (!o->have_f1_base && frame_base_ts != 0u) {
		o->have_f1_base = true;
		o->f1_base_ts = frame_base_ts;
	}
	uint32_t dt_us = venice_p191_fw_dt_us(o, frame_base_ts, rec_ts);
#define P191_LEN(n) do { if (len != (uint8_t)((n) * 4u) || ((n) > 0u && !args)) { o->bad_len++; return; } } while (0)
#define P191_ARG(i) venice_p191_r32_le(args + (uint32_t)(i) * 4u)
	switch (id) {
	case VENICE_P191_MSG_PHYRF_SVC:
		P191_LEN(6);
		o->last_svc_mod = P191_ARG(0);
		o->last_svc_op = P191_ARG(1);
		o->last_svc_phy = P191_ARG(2);
		o->last_svc_wait = P191_ARG(4);
		o->last_svc_us = dt_us;
		o->have_pre_bmh_svc = true;
		break;
	case VENICE_P191_MSG_BMH_FAIL:
		P191_LEN(0);
		if (o->bmh_cnt == 0u) {
			o->bmh_first_us = dt_us;
			if (o->have_pre_bmh_svc) {
				o->bmh_svc_mod = o->last_svc_mod;
				o->bmh_svc_op = o->last_svc_op;
				o->bmh_svc_phy = o->last_svc_phy;
				o->bmh_svc_wait = o->last_svc_wait;
				o->bmh_svc_delta_us = (dt_us >= o->last_svc_us) ? (dt_us - o->last_svc_us) : 0u;
			}
		}
		o->bmh_cnt++;
		o->frame_hit_hex = true;
		break;
	case VENICE_P191_MSG_SYSPM_TLMM:
		P191_LEN(1);
		{
			uint32_t v = P191_ARG(0);
			if (o->tlmm_cnt == 0u) {
				o->tlmm_first = v;
				o->tlmm_first_us = dt_us;
			}
			o->tlmm_last = v;
			o->tlmm_b10 = (uint8_t)((v >> 10) & 1u);
			o->tlmm_cnt++;
		}
		break;
	case VENICE_P191_MSG_SET_TX_CM:
		P191_LEN(4);
		{
			uint32_t idx = P191_ARG(0);
			uint32_t nw = P191_ARG(1);
			uint32_t ol = P191_ARG(2);
			uint32_t pdev = P191_ARG(3);
			o->tx_cm_cnt++;
			if (nw == 0u) {
				o->tx_cm_to_zero++;
			}
			if (o->cm_saved == 0u) {
				o->cm_idx[0] = idx;
				o->cm_new[0] = nw;
				o->cm_old[0] = ol;
				o->cm_pdev[0] = pdev;
				o->cm_us[0] = dt_us;
				o->cm_saved = 1u;
			} else if (o->cm_saved == 1u && pdev != o->cm_pdev[0]) {
				o->cm_idx[1] = idx;
				o->cm_new[1] = nw;
				o->cm_old[1] = ol;
				o->cm_pdev[1] = pdev;
				o->cm_us[1] = dt_us;
				o->cm_saved = 2u;
			}
			o->frame_hit_hex = true;
		}
		break;
	case VENICE_P191_MSG_COEX_MODE:
		P191_LEN(5);
		o->mode_val = P191_ARG(0);
		o->mode_sub_old = P191_ARG(1);
		o->mode_sub_new = P191_ARG(2);
		o->mode_bm_old = P191_ARG(3);
		o->mode_bm_new = P191_ARG(4);
		o->mode_us = dt_us;
		break;
	case VENICE_P191_MSG_TXGRANT:
		P191_LEN(5);
		if (o->tg_cnt == 0u) {
			o->tg_first_us = dt_us;
		}
		o->tg_cnt++;
		break;
	case VENICE_P191_MSG_ALT_CHM:
		P191_LEN(7);
		o->alt_en = P191_ARG(2);
		break;
	case VENICE_P191_MSG_BAND_CHG:
		P191_LEN(2);
		o->band_alt_en = P191_ARG(0);
		break;
	case VENICE_P191_MSG_SOFT_ABORT:
		P191_LEN(1);
		if (o->sa_cnt == 0u) {
			o->sa_first_us = dt_us;
		}
		o->sa_cnt++;
		break;
	case VENICE_P191_MSG_MCI_VERQ:
		P191_LEN(7);
		if (o->mci_q_cnt == 0u) {
			o->mci_q_first_us = dt_us;
		}
		o->mci_q_cnt++;
		o->frame_hit_hex = true;
		break;
	case VENICE_P191_MSG_MCI_WRESP:
		P191_LEN(5);
		o->mci_wresp_cnt++;
		break;
	case VENICE_P191_MSG_MCI_DIS_GPM:
		P191_LEN(3);
		o->mci_dis_cnt++;
		o->mci_dis_last = P191_ARG(2);
		o->frame_hit_hex = true;
		break;
	case VENICE_P191_MSG_MCI_PENDING:
		P191_LEN(3);
		o->mci_pend_cnt++;
		o->mci_pend_last = P191_ARG(0);
		break;
	case VENICE_P191_MSG_UWB_MCI_DONE:
		P191_LEN(0);
		if (o->uwb_done_cnt == 0u) {
			o->uwb_done_us = dt_us;
		}
		o->uwb_done_cnt++;
		break;
	case VENICE_P191_MSG_WCI2_INIT:
		P191_LEN(8);
		o->wci2_cnt++;
		o->wci2_err_retry = P191_ARG(4);
		o->frame_hit_hex = true;
		break;
	case VENICE_P191_MSG_WAL_CCA:
		P191_LEN(6);
		if (o->cca_cnt == 0u) {
			o->cca_first_us = dt_us;
			o->cca_uc = P191_ARG(3);
			o->cca_rxc = P191_ARG(4);
		}
		o->cca_cnt++;
		o->frame_hit_hex = true;
		break;
	default:
		break;
	}
#undef P191_ARG
#undef P191_LEN
}

static inline uint32_t
venice_p191_obs_parse_frame(struct venice_p191_obs *o, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t frame_base_ts,
    uint32_t rec_magic, uint32_t max_iters, bool *out_hit_hex)
{
	if (out_hit_hex) {
		*out_hit_hex = false;
	}
	if (!o || !wmi || wmi_len < 8u || start_off >= wmi_len) {
		return 0u;
	}
	o->frame_hit_hex = false;
	uint16_t tlv_len = venice_p191_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail)
	    ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_p191_r32_le(wmi + off) == rec_magic) {
			uint32_t rec_ts = venice_p191_r32_le(wmi + off + 4u);
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_p191_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) {
				break;
			}
			venice_p191_obs_record(o, msg_id, wmi + off + 12u, plen,
			    frame_base_ts, rec_ts);
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_p191_r32_le(wmi + off) != rec_magic &&
			    venice_p191_r32_le(wmi + off + pad) == rec_magic) {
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
	if (out_hit_hex) {
		*out_hit_hex = o->frame_hit_hex;
	}
	return seen;
}

#endif /* VENICE_FIG_P191_H */
