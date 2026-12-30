/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v228 bounded integer-only join-window WMI_DIAG_EVENTID
 * (0x1d011) and WMI_PDEV_HW_MODE_TRANSITION_EVENTID (0x4011) observer.
 * Captures verified Data20.msc (0x100784cb) integer args plus a bounded
 * 256-slot frequency histogram (top-16 heavy hitters) across the full
 * post-assoc join window (16384 record cap).
 * Privacy: explicitly ignores 0x6dc0, 0x573b, 0x573c, and NEVER stores or
 * emits BSSID/MAC bytes from 0x56e0 (args[2..7]) or 0x5799 (args[1..2]).
 * Zero MMIO, zero sleep, zero libc, zero float/SIMD, zero string/frame/key bytes.
 */
#ifndef VENICE_FIG_JDIAG228_H
#define VENICE_FIG_JDIAG228_H

#include <stdbool.h>
#include <stdint.h>
#include "venice_fig_p193.h"

#define VENICE_J228_WMI_DIAG_EVT       0x1d011u
#define VENICE_J228_WMI_HWM_EVT        0x4011u
#define VENICE_J228_REC_CAP            16384u
#define VENICE_J228_HIST_SLOTS         256u
#define VENICE_J228_TOP_N              16u

/* Verified Data20.msc (0x100784cb) msg IDs. */
/* Explicitly excluded/masked (MAC/BSSID): 0x6dc0, 0x573b, 0x573c. */
#define VENICE_J228_MSG_BSSID_WRITE    0x56e0u /* IIIIIIIII (36 B; args[2..7] -> nz bool only) */
#define VENICE_J228_MSG_MBSSID_UPD     0x5799u /* IIIII     (20 B; args[1..2] -> nz bools only) */
#define VENICE_J228_MSG_HALPHY_AID     0x56ddu /* ii         (8 B) */
#define VENICE_J228_MSG_STAID_CHK      0x56dfu /* iiii      (16 B) */

#define VENICE_J228_MSG_VDEV_PAUSE     0x6f50u /* iiiIii    (24 B) */
#define VENICE_J228_MSG_VDEV_UNPAUSE   0x6f52u /* iiiIii    (24 B) */
#define VENICE_J228_MSG_CHM_VPAUSE     0x006cu /* iIIiI     (20 B) */
#define VENICE_J228_MSG_CHM_VUNPAUSE   0x006eu /* iII       (12 B) */

#define VENICE_J228_MSG_BCN_RX_OK      0x574fu /* IiI       (12 B) */
#define VENICE_J228_MSG_OWN_BCN_OK     0x6f17u /* iIIIiiiiI (36 B) */
#define VENICE_J228_MSG_FIRST_BCN      0x6f23u /* i          (4 B) */
#define VENICE_J228_MSG_BCN_DROP_5746  0x5746u /* i          (4 B) */
#define VENICE_J228_MSG_BCN_DROP_5747  0x5747u /* iii       (12 B) */
#define VENICE_J228_MSG_BCN_DROP_5748  0x5748u /* i          (4 B) */
#define VENICE_J228_MSG_BCN_DROP_5749  0x5749u /* IIi       (12 B) */
#define VENICE_J228_MSG_BCN_DROP_574E  0x574eu /* Ii         (8 B) */
#define VENICE_J228_MSG_OWN_DROP_6F13  0x6f13u /*            (0 B) */
#define VENICE_J228_MSG_OWN_DROP_6F14  0x6f14u /* I          (4 B) */
#define VENICE_J228_MSG_OWN_DROP_6F15  0x6f15u /*            (0 B) */
#define VENICE_J228_MSG_OWN_DROP_6F16  0x6f16u /* I          (4 B) */

#define VENICE_J228_MSG_RX_FLT         0x09cdu /* iIII      (16 B) */
#define VENICE_J228_MSG_RX_FLT23       0x56d0u /* iIIII     (20 B) */
#define VENICE_J228_MSG_WHAL_FLT       0x564eu /* iiI       (12 B) */
#define VENICE_J228_MSG_VDEV_RXF_D81   0x6d81u /* I          (4 B) */
#define VENICE_J228_MSG_UCODE_STATS    0x5810u /* iIIIIIIII (36 B) */

#define VENICE_J228_MSG_ILP_DROP       0x66d8u /* IIIIII    (24 B) */
#define VENICE_J228_MSG_ILP_PFULL0     0x66d9u /* IIIIIII   (28 B) */
#define VENICE_J228_MSG_ILP_PFULL1     0x66dau /* IIIIIII   (28 B) */
#define VENICE_J228_MSG_ILP_CEMPTY0    0x66dbu /* IIIIII    (24 B) */

#define VENICE_J228_MSG_PM_IMPS        0x670du /* i          (4 B) */
#define VENICE_J228_MSG_PM_SWDTIM      0x670eu /* i          (4 B) */
#define VENICE_J228_MSG_PM_SOLVER      0x670fu /* iiiii     (20 B) */
#define VENICE_J228_MSG_WPM_REQ        0x6765u /* iiiIi     (20 B) */
#define VENICE_J228_MSG_SWDTIM_ST      0x66deu /* ii         (8 B) */

#define VENICE_J228_MSG_RX_SUSPEND     0x5952u /* iiiIIiiI  (32 B) */
#define VENICE_J228_MSG_RX_RESUME      0x5955u /* iiIIiiI   (28 B) */
#define VENICE_J228_MSG_SCHED_NODESC   0x5f2fu /* i          (4 B) */
#define VENICE_J228_MSG_RX_CHAINMASK   0x44a0u /* II         (8 B) */
#define VENICE_J228_MSG_LISTEN_MASK_L  0x44a1u /* II         (8 B) */

#define VENICE_J228_MSG_SWB_EN         0x0047u /* iiIii     (20 B) */
#define VENICE_J228_MSG_SWB_DIS        0x0048u /* iiIiI     (20 B) */
#define VENICE_J228_MSG_SWBMISS_BCN    0x004au /* ii         (8 B) */
#define VENICE_J228_MSG_SWB_NULL_CMPLT 0x004du /* iiiiiiii  (32 B) */
#define VENICE_J228_MSG_SWB_TIMER      0x67bau /* iiiiiii   (28 B) */
#define VENICE_J228_MSG_SWB_RESYNC     0x67beu /* iii       (12 B) */

#define VENICE_J228_MSG_PA_REQ         0x69fdu /* iiIIiiII  (32 B) */
#define VENICE_J228_MSG_VDEV_UP_SEQ    0x6dc4u /* iiIi      (16 B) */
#define VENICE_J228_MSG_VDEV_UP_MGR    0x6d87u /* ii         (8 B) */
#define VENICE_J228_MSG_CHM_DB_UPD     0x00eau /* iiIIi     (20 B) */

/* All 15 worst-case formatted outputs strictly <= 148 B (checked in test_v228.c). */
#define VENICE_J228_SUM_FMT \
	"VENICE-WIFI6-J228-SUM: ev=%u rec=%u ovf=%u u=%u bcf=%u/%d bcr=%u bad=%u\n"
#define VENICE_J228_TOP0_FMT \
	"VENICE-WIFI6-J228-TOP0: %x:%u %x:%u %x:%u %x:%u %x:%u %x:%u %x:%u %x:%u\n"
#define VENICE_J228_TOP1_FMT \
	"VENICE-WIFI6-J228-TOP1: %x:%u %x:%u %x:%u %x:%u %x:%u %x:%u %x:%u %x:%u\n"
#define VENICE_J228_BSSID_FMT \
	"VENICE-WIFI6-J228-BSSID: wb=%x/%x/%x/%u/%x mb=%x/%x/%u/%u/%x/%x ha=%x/%x/%x\n"
#define VENICE_J228_PAUSE_FMT \
	"VENICE-WIFI6-J228-PAUSE: vp=%x/%x/%x/%x vu=%x/%x/%x cp=%x/%x cu=%x si=%x\n"
#define VENICE_J228_BCN_FMT \
	"VENICE-WIFI6-J228-BCN: ok=%x/%x/%x/%x own=%x/%x/%d/%x fb=%x d5=%x d6=%x\n"
#define VENICE_J228_FLT_FMT \
	"VENICE-WIFI6-J228-FLT: f=%x/%x/%x f2=%x/%x/%x ws=%x/%x d8=%x/%x\n"
#define VENICE_J228_UC0_FMT \
	"VENICE-WIFI6-J228-UC0: c=%x a=%x b=%x n=%x ac=%x ax=%x be=%x am=%x\n"
#define VENICE_J228_UC1_FMT \
	"VENICE-WIFI6-J228-UC1: c=%x a=%x b=%x n=%x ac=%x ax=%x be=%x am=%x\n"
#define VENICE_J228_ILP0_FMT \
	"VENICE-WIFI6-J228-ILP0: c=%x p=%x/%x m=%x/%x dbg=%x md=%x e=%x/%x\n"
#define VENICE_J228_ILP1_FMT \
	"VENICE-WIFI6-J228-ILP1: c=%x s1=%x rf=%x m0=%x m1=%x sw=%x/%x fw=%x/%x\n"
#define VENICE_J228_PM_FMT \
	"VENICE-WIFI6-J228-PM: im=%x sw=%x sl=%x/%x/%x/%x wp=%x/%x sd=%x/%x\n"
#define VENICE_J228_SUS_FMT \
	"VENICE-WIFI6-J228-SUS: sp=%x/%x/%x/%x rr=%x/%x/%x/%x q=%x/%x\n"
#define VENICE_J228_SWB_FMT \
	"VENICE-WIFI6-J228-SWB: e=%x/%x d=%x/%x t=%x/%x/%x n=%x/%x r=%x/%x\n"
#define VENICE_J228_PA_FMT \
	"VENICE-WIFI6-J228-PA: rq=%x/%x up=%x/%x/%x mg=%x db=%x/%x rc=%x lm=%x hw=%x\n"

struct venice_jdiag228_ucode {
	uint32_t cnt;
	uint32_t r11a, r11b, r11n, r11ac, r11ax, r11be, aid_mis;
};

struct venice_jdiag228_state {
	struct venice_p193_obs obs;
	uint32_t ev_cnt;
	uint32_t rec_cnt;
	uint32_t bad_wrap;
	/* Bounded 256-slot frequency table for heavy hitters */
	uint16_t hist_id[VENICE_J228_HIST_SLOTS];
	uint32_t hist_cnt[VENICE_J228_HIST_SLOTS];
	uint16_t hist_used;
	uint32_t hist_ovf;
	/* BSSID / AID / MBSSID (booleans only, ZERO BSSID bytes!) */
	uint32_t wb_cnt, wb_mac, wb_bssid_idx, wb_nz, wb_aid;
	uint32_t mb_cnt, mb_w0, mb_bnz, mb_tbnz, mb_w3, mb_w4;
	uint32_t ha_cnt;
	int32_t  ha_dev, ha_aid;
	uint32_t sid_cnt;
	int32_t  sid_en, sid_op;
	/* VDEV Pause / Unpause */
	uint32_t vp_cnt, vp_mod;
	int32_t  vp_vdev, vp_bmap, vp_st;
	uint32_t vu_cnt, vu_mod;
	int32_t  vu_bmap, vu_st;
	uint32_t cp_cnt, cp_flg;
	int32_t  cp_chan;
	uint32_t cu_cnt;
	int32_t  cu_chan;
	/* Beacon handler / own beacon / drops */
	uint32_t bcn_ok_cnt, bcn_mac, bcn_dtim;
	int32_t  bcn_vdev;
	uint32_t own_cnt, own_ch;
	int32_t  own_vdev, own_rssi;
	uint32_t fbcn_cnt;
	uint32_t d5746, d5747, d5748, d5749, d574e;
	uint32_t d6f13, d6f14, d6f15, d6f16;
	/* RX filter & per-MAC ucode_stats */
	uint32_t fl_cnt, fl_ft, fl_frt, fl_rxfl;
	int32_t  fl_mac;
	uint32_t f2_cnt, f2_v2, f2_v3;
	int32_t  f2_mac;
	uint32_t ws_cnt, ws_reg;
	int32_t  ws_type, ws_en;
	uint32_t d81_cnt, d81_val;
	struct venice_jdiag228_ucode uc[2];
	/* ILP drop & ring full/empty values */
	uint32_t ilp8_cnt, ppdu_spf, ppdu_sfm, mpdu_spf, mpdu_gse, mcmn_dbg, ilp_mode;
	uint32_t ilp9_cnt, reo2sw1_full;
	uint32_t ilpa_cnt, reo2fw_full, rxdma2fw_m0, rxdma2fw_m1;
	uint32_t ilpb_cnt, sw_buf0, sw_buf1, fw_buf0, fw_buf1;
	/* Power management / sleep solver / SWDTIM */
	uint32_t imp_cnt;
	int32_t  imp_mac;
	uint32_t swd_cnt;
	int32_t  swd_mac;
	uint32_t slv_cnt;
	int32_t  slv_mac, slv_cur, slv_new, slv_mode, slv_lvl;
	uint32_t wpm_cnt;
	int32_t  wpm_id, wpm_mac, wpm_pwr;
	uint32_t sdt_cnt;
	int32_t  sdt_st, sdt_tmo;
	/* RX suspend/resume & sched desc & PHY masks */
	uint32_t sp_cnt, sp_fl, sp_caller;
	int32_t  sp_pdev, sp_mod;
	uint32_t rr_cnt, rr_fl, rr_caller;
	int32_t  rr_pdev, rr_mod;
	uint32_t q0_cnt;
	int32_t  q0_last;
	uint32_t rc_cnt, rc_last;
	uint32_t lm_cnt, lm_last;
	/* SWBMISS */
	uint32_t sbe_cnt, sbe_bmap;
	int32_t  sbe_mod;
	uint32_t sbd_cnt, sbd_bmap;
	int32_t  sbd_mod;
	uint32_t sbt_cnt;
	int32_t  sbt_curr, sbt_first, sbt_cons;
	uint32_t sbn_cnt;
	int32_t  sbn_ok, sbn_fin;
	uint32_t sbr_cnt;
	int32_t  sbr_mac, sbr_dss;
	/* Retained Peer Assoc / VDEV UP / CHM DB / HWM */
	uint32_t rq_cnt, rq_txcm;
	int32_t  rq_nss, rq_pm;
	uint32_t up_cnt, up_fl;
	int32_t  up_pdev, up_ucnt;
	uint32_t mg_cnt;
	int32_t  mg_mode;
	uint32_t db_cnt, db_txcm, db_rxcm;
	int32_t  db_mac;
	uint32_t hwm_cnt;
	uint32_t hwm_fp[4];
	uint32_t hwm_e0[3];
	bool     hwm_armed;
	bool     armed;
	bool     emitted;
};

static inline void
venice_jdiag228_reset_for_vdev(struct venice_jdiag228_state *st)
{
	if (!st) return;
	uint8_t *p = (uint8_t *)st;
	for (uint32_t i = 0u; i < (uint32_t)sizeof(*st); i++) p[i] = 0u;
	st->hwm_armed = true;
}

static inline void
venice_jdiag228_arm_assoc(struct venice_jdiag228_state *st)
{
	if (!st) return;
	uint32_t hwm_cnt = st->hwm_cnt;
	uint32_t hwm_fp[4];
	uint32_t hwm_e0[3];
	for (uint32_t i = 0u; i < 4u; i++) hwm_fp[i] = st->hwm_fp[i];
	for (uint32_t i = 0u; i < 3u; i++) hwm_e0[i] = st->hwm_e0[i];
	uint8_t *p = (uint8_t *)st;
	for (uint32_t i = 0u; i < (uint32_t)sizeof(*st); i++) p[i] = 0u;
	st->hwm_cnt = hwm_cnt;
	for (uint32_t i = 0u; i < 4u; i++) st->hwm_fp[i] = hwm_fp[i];
	for (uint32_t i = 0u; i < 3u; i++) st->hwm_e0[i] = hwm_e0[i];
	st->hwm_armed = true;
	st->armed = true;
}

static inline void
venice_jdiag228_sat_inc(uint32_t *c)
{
	if (*c < 0xffffffffu) (*c)++;
}

static inline uint32_t
venice_jdiag228_arg_u32(const uint8_t *args, uint32_t idx)
{
	return venice_p193_r32_le(args + idx * 4u);
}

static inline int32_t
venice_jdiag228_arg_i32(const uint8_t *args, uint32_t idx)
{
	return (int32_t)venice_p193_r32_le(args + idx * 4u);
}

static inline uint32_t
venice_jdiag228_clamp(uint32_t v, uint32_t hi)
{
	return v < hi ? v : hi;
}

static inline void
venice_jdiag228_hist_add(struct venice_jdiag228_state *st, uint16_t msg_id)
{
	uint16_t used = st->hist_used;
	if (used > VENICE_J228_HIST_SLOTS) used = VENICE_J228_HIST_SLOTS;
	for (uint16_t i = 0u; i < used; i++) {
		if (st->hist_id[i] == msg_id) {
			venice_jdiag228_sat_inc(&st->hist_cnt[i]);
			return;
		}
	}
	if (used < VENICE_J228_HIST_SLOTS) {
		st->hist_id[used] = msg_id;
		st->hist_cnt[used] = 1u;
		st->hist_used = (uint16_t)(used + 1u);
	} else {
		venice_jdiag228_sat_inc(&st->hist_ovf);
	}
}

static inline void
venice_jdiag228_top16(const struct venice_jdiag228_state *st,
    uint16_t out_id[VENICE_J228_TOP_N], uint32_t out_cnt[VENICE_J228_TOP_N])
{
	for (uint32_t k = 0u; k < VENICE_J228_TOP_N; k++) {
		out_id[k] = 0u;
		out_cnt[k] = 0u;
	}
	if (!st) return;
	uint16_t used = st->hist_used;
	if (used > VENICE_J228_HIST_SLOTS) used = VENICE_J228_HIST_SLOTS;
	uint32_t picked[8] = { 0u };
	for (uint32_t k = 0u; k < VENICE_J228_TOP_N; k++) {
		uint32_t best_c = 0u;
		uint16_t best_id = 0xffffu;
		uint32_t best_i = VENICE_J228_HIST_SLOTS;
		for (uint32_t i = 0u; i < (uint32_t)used; i++) {
			if ((picked[i >> 5] & (1u << (i & 31u))) != 0u) continue;
			uint32_t c = st->hist_cnt[i];
			uint16_t id = st->hist_id[i];
			if (c > best_c || (c == best_c && c != 0u && id < best_id)) {
				best_c = c;
				best_id = id;
				best_i = i;
			}
		}
		if (best_i >= VENICE_J228_HIST_SLOTS || best_c == 0u) break;
		picked[best_i >> 5] |= (1u << (best_i & 31u));
		out_id[k] = best_id;
		out_cnt[k] = best_c;
	}
}

static inline void
venice_jdiag228_record(struct venice_jdiag228_state *st, uint16_t msg_id,
    const uint8_t *args, uint8_t plen)
{
	switch (msg_id) {
	/* Explicitly ignore MAC/BSSID-bearing FWLOG entries */
	case 0x6dc0u:
	case 0x573bu:
	case 0x573cu:
		break;
	case VENICE_J228_MSG_BSSID_WRITE:
		if (plen >= 36u) {
			uint32_t b_or = venice_jdiag228_arg_u32(args, 2u) |
			    venice_jdiag228_arg_u32(args, 3u) |
			    venice_jdiag228_arg_u32(args, 4u) |
			    venice_jdiag228_arg_u32(args, 5u) |
			    venice_jdiag228_arg_u32(args, 6u) |
			    venice_jdiag228_arg_u32(args, 7u);
			venice_jdiag228_sat_inc(&st->wb_cnt);
			st->wb_mac       = venice_jdiag228_arg_u32(args, 0u);
			st->wb_bssid_idx = venice_jdiag228_arg_u32(args, 1u);
			st->wb_nz        = (b_or != 0u) ? 1u : 0u;
			st->wb_aid       = venice_jdiag228_arg_u32(args, 8u);
		}
		break;
	case VENICE_J228_MSG_MBSSID_UPD:
		if (plen >= 20u) {
			venice_jdiag228_sat_inc(&st->mb_cnt);
			st->mb_w0   = venice_jdiag228_arg_u32(args, 0u);
			st->mb_bnz  = (venice_jdiag228_arg_u32(args, 1u) != 0u) ? 1u : 0u;
			st->mb_tbnz = (venice_jdiag228_arg_u32(args, 2u) != 0u) ? 1u : 0u;
			st->mb_w3   = venice_jdiag228_arg_u32(args, 3u);
			st->mb_w4   = venice_jdiag228_arg_u32(args, 4u);
		}
		break;
	case VENICE_J228_MSG_HALPHY_AID:
		if (plen >= 8u) {
			venice_jdiag228_sat_inc(&st->ha_cnt);
			st->ha_dev = venice_jdiag228_arg_i32(args, 0u);
			st->ha_aid = venice_jdiag228_arg_i32(args, 1u);
		}
		break;
	case VENICE_J228_MSG_STAID_CHK:
		if (plen >= 16u) {
			venice_jdiag228_sat_inc(&st->sid_cnt);
			st->sid_en = venice_jdiag228_arg_i32(args, 2u);
			st->sid_op = venice_jdiag228_arg_i32(args, 3u);
		}
		break;
	case VENICE_J228_MSG_VDEV_PAUSE:
		if (plen >= 24u) {
			venice_jdiag228_sat_inc(&st->vp_cnt);
			st->vp_vdev = venice_jdiag228_arg_i32(args, 0u);
			st->vp_mod  = venice_jdiag228_arg_u32(args, 3u);
			st->vp_bmap = venice_jdiag228_arg_i32(args, 4u);
			st->vp_st   = venice_jdiag228_arg_i32(args, 5u);
		}
		break;
	case VENICE_J228_MSG_VDEV_UNPAUSE:
		if (plen >= 24u) {
			venice_jdiag228_sat_inc(&st->vu_cnt);
			st->vu_mod  = venice_jdiag228_arg_u32(args, 3u);
			st->vu_bmap = venice_jdiag228_arg_i32(args, 4u);
			st->vu_st   = venice_jdiag228_arg_i32(args, 5u);
		}
		break;
	case VENICE_J228_MSG_CHM_VPAUSE:
		if (plen >= 20u) {
			venice_jdiag228_sat_inc(&st->cp_cnt);
			st->cp_chan = venice_jdiag228_arg_i32(args, 0u);
			st->cp_flg  = venice_jdiag228_arg_u32(args, 2u);
		}
		break;
	case VENICE_J228_MSG_CHM_VUNPAUSE:
		if (plen >= 12u) {
			venice_jdiag228_sat_inc(&st->cu_cnt);
			st->cu_chan = venice_jdiag228_arg_i32(args, 0u);
		}
		break;
	case VENICE_J228_MSG_BCN_RX_OK:
		if (plen >= 12u) {
			venice_jdiag228_sat_inc(&st->bcn_ok_cnt);
			st->bcn_mac  = venice_jdiag228_arg_u32(args, 0u);
			st->bcn_vdev = venice_jdiag228_arg_i32(args, 1u);
			st->bcn_dtim = venice_jdiag228_arg_u32(args, 2u);
		}
		break;
	case VENICE_J228_MSG_OWN_BCN_OK:
		if (plen >= 36u) {
			venice_jdiag228_sat_inc(&st->own_cnt);
			st->own_vdev = venice_jdiag228_arg_i32(args, 0u);
			st->own_rssi = venice_jdiag228_arg_i32(args, 4u);
			st->own_ch   = venice_jdiag228_arg_u32(args, 8u);
		}
		break;
	case VENICE_J228_MSG_FIRST_BCN:
		if (plen >= 4u) venice_jdiag228_sat_inc(&st->fbcn_cnt);
		break;
	case VENICE_J228_MSG_BCN_DROP_5746:
		venice_jdiag228_sat_inc(&st->d5746);
		break;
	case VENICE_J228_MSG_BCN_DROP_5747:
		venice_jdiag228_sat_inc(&st->d5747);
		break;
	case VENICE_J228_MSG_BCN_DROP_5748:
		venice_jdiag228_sat_inc(&st->d5748);
		break;
	case VENICE_J228_MSG_BCN_DROP_5749:
		venice_jdiag228_sat_inc(&st->d5749);
		break;
	case VENICE_J228_MSG_BCN_DROP_574E:
		venice_jdiag228_sat_inc(&st->d574e);
		break;
	case VENICE_J228_MSG_OWN_DROP_6F13:
		venice_jdiag228_sat_inc(&st->d6f13);
		break;
	case VENICE_J228_MSG_OWN_DROP_6F14:
		venice_jdiag228_sat_inc(&st->d6f14);
		break;
	case VENICE_J228_MSG_OWN_DROP_6F15:
		venice_jdiag228_sat_inc(&st->d6f15);
		break;
	case VENICE_J228_MSG_OWN_DROP_6F16:
		venice_jdiag228_sat_inc(&st->d6f16);
		break;
	case VENICE_J228_MSG_RX_FLT:
		if (plen >= 16u) {
			venice_jdiag228_sat_inc(&st->fl_cnt);
			st->fl_mac  = venice_jdiag228_arg_i32(args, 0u);
			st->fl_ft   = venice_jdiag228_arg_u32(args, 1u);
			st->fl_frt  = venice_jdiag228_arg_u32(args, 2u);
			st->fl_rxfl = venice_jdiag228_arg_u32(args, 3u);
		}
		break;
	case VENICE_J228_MSG_RX_FLT23:
		if (plen >= 20u) {
			venice_jdiag228_sat_inc(&st->f2_cnt);
			st->f2_mac = venice_jdiag228_arg_i32(args, 0u);
			st->f2_v2  = venice_jdiag228_arg_u32(args, 3u);
			st->f2_v3  = venice_jdiag228_arg_u32(args, 4u);
		}
		break;
	case VENICE_J228_MSG_WHAL_FLT:
		if (plen >= 12u) {
			venice_jdiag228_sat_inc(&st->ws_cnt);
			st->ws_type = venice_jdiag228_arg_i32(args, 0u);
			st->ws_en   = venice_jdiag228_arg_i32(args, 1u);
			st->ws_reg  = venice_jdiag228_arg_u32(args, 2u);
		}
		break;
	case VENICE_J228_MSG_VDEV_RXF_D81:
		if (plen >= 4u) {
			venice_jdiag228_sat_inc(&st->d81_cnt);
			st->d81_val = venice_jdiag228_arg_u32(args, 0u);
		}
		break;
	case VENICE_J228_MSG_UCODE_STATS:
		if (plen >= 36u) {
			int32_t mac = venice_jdiag228_arg_i32(args, 0u);
			if (mac == 0 || mac == 1) {
				struct venice_jdiag228_ucode *u = &st->uc[mac];
				venice_jdiag228_sat_inc(&u->cnt);
				u->r11a    = venice_jdiag228_arg_u32(args, 1u);
				u->r11b    = venice_jdiag228_arg_u32(args, 2u);
				u->r11n    = venice_jdiag228_arg_u32(args, 3u);
				u->r11ac   = venice_jdiag228_arg_u32(args, 4u);
				u->r11ax   = venice_jdiag228_arg_u32(args, 5u);
				u->r11be   = venice_jdiag228_arg_u32(args, 6u);
				u->aid_mis = venice_jdiag228_arg_u32(args, 8u);
			}
		}
		break;
	case VENICE_J228_MSG_ILP_DROP:
		if (plen >= 24u) {
			venice_jdiag228_sat_inc(&st->ilp8_cnt);
			st->ppdu_spf = venice_jdiag228_arg_u32(args, 0u);
			st->ppdu_sfm = venice_jdiag228_arg_u32(args, 1u);
			st->mpdu_spf = venice_jdiag228_arg_u32(args, 2u);
			st->mpdu_gse = venice_jdiag228_arg_u32(args, 3u);
			st->mcmn_dbg = venice_jdiag228_arg_u32(args, 4u);
			st->ilp_mode = venice_jdiag228_arg_u32(args, 5u);
		}
		break;
	case VENICE_J228_MSG_ILP_PFULL0:
		if (plen >= 28u) {
			venice_jdiag228_sat_inc(&st->ilp9_cnt);
			st->reo2sw1_full = venice_jdiag228_arg_u32(args, 1u);
		}
		break;
	case VENICE_J228_MSG_ILP_PFULL1:
		if (plen >= 28u) {
			venice_jdiag228_sat_inc(&st->ilpa_cnt);
			st->reo2fw_full = venice_jdiag228_arg_u32(args, 2u);
			st->rxdma2fw_m0 = venice_jdiag228_arg_u32(args, 5u);
			st->rxdma2fw_m1 = venice_jdiag228_arg_u32(args, 6u);
		}
		break;
	case VENICE_J228_MSG_ILP_CEMPTY0:
		if (plen >= 24u) {
			venice_jdiag228_sat_inc(&st->ilpb_cnt);
			st->sw_buf0 = venice_jdiag228_arg_u32(args, 0u);
			st->sw_buf1 = venice_jdiag228_arg_u32(args, 1u);
			st->fw_buf0 = venice_jdiag228_arg_u32(args, 2u);
			st->fw_buf1 = venice_jdiag228_arg_u32(args, 3u);
		}
		break;
	case VENICE_J228_MSG_PM_IMPS:
		if (plen >= 4u) {
			venice_jdiag228_sat_inc(&st->imp_cnt);
			st->imp_mac = venice_jdiag228_arg_i32(args, 0u);
		}
		break;
	case VENICE_J228_MSG_PM_SWDTIM:
		if (plen >= 4u) {
			venice_jdiag228_sat_inc(&st->swd_cnt);
			st->swd_mac = venice_jdiag228_arg_i32(args, 0u);
		}
		break;
	case VENICE_J228_MSG_PM_SOLVER:
		if (plen >= 20u) {
			venice_jdiag228_sat_inc(&st->slv_cnt);
			st->slv_mac  = venice_jdiag228_arg_i32(args, 0u);
			st->slv_cur  = venice_jdiag228_arg_i32(args, 1u);
			st->slv_new  = venice_jdiag228_arg_i32(args, 2u);
			st->slv_mode = venice_jdiag228_arg_i32(args, 3u);
			st->slv_lvl  = venice_jdiag228_arg_i32(args, 4u);
		}
		break;
	case VENICE_J228_MSG_WPM_REQ:
		if (plen >= 20u) {
			venice_jdiag228_sat_inc(&st->wpm_cnt);
			st->wpm_id  = venice_jdiag228_arg_i32(args, 0u);
			st->wpm_mac = venice_jdiag228_arg_i32(args, 1u);
			st->wpm_pwr = venice_jdiag228_arg_i32(args, 2u);
		}
		break;
	case VENICE_J228_MSG_SWDTIM_ST:
		if (plen >= 8u) {
			venice_jdiag228_sat_inc(&st->sdt_cnt);
			st->sdt_st  = venice_jdiag228_arg_i32(args, 0u);
			st->sdt_tmo = venice_jdiag228_arg_i32(args, 1u);
		}
		break;
	case VENICE_J228_MSG_RX_SUSPEND:
		if (plen >= 32u) {
			venice_jdiag228_sat_inc(&st->sp_cnt);
			st->sp_pdev   = venice_jdiag228_arg_i32(args, 0u);
			st->sp_mod    = venice_jdiag228_arg_i32(args, 1u);
			st->sp_fl     = venice_jdiag228_arg_u32(args, 3u);
			st->sp_caller = venice_jdiag228_arg_u32(args, 4u);
		}
		break;
	case VENICE_J228_MSG_RX_RESUME:
		if (plen >= 28u) {
			venice_jdiag228_sat_inc(&st->rr_cnt);
			st->rr_pdev   = venice_jdiag228_arg_i32(args, 0u);
			st->rr_mod    = venice_jdiag228_arg_i32(args, 1u);
			st->rr_fl     = venice_jdiag228_arg_u32(args, 2u);
			st->rr_caller = venice_jdiag228_arg_u32(args, 3u);
		}
		break;
	case VENICE_J228_MSG_SCHED_NODESC:
		if (plen >= 4u) {
			venice_jdiag228_sat_inc(&st->q0_cnt);
			st->q0_last = venice_jdiag228_arg_i32(args, 0u);
		}
		break;
	case VENICE_J228_MSG_RX_CHAINMASK:
		if (plen >= 8u) {
			venice_jdiag228_sat_inc(&st->rc_cnt);
			st->rc_last = venice_jdiag228_arg_u32(args, 1u);
		}
		break;
	case VENICE_J228_MSG_LISTEN_MASK_L:
		if (plen >= 8u) {
			venice_jdiag228_sat_inc(&st->lm_cnt);
			st->lm_last = venice_jdiag228_arg_u32(args, 1u);
		}
		break;
	case VENICE_J228_MSG_SWB_EN:
		if (plen >= 20u) {
			venice_jdiag228_sat_inc(&st->sbe_cnt);
			st->sbe_mod  = venice_jdiag228_arg_i32(args, 1u);
			st->sbe_bmap = venice_jdiag228_arg_u32(args, 2u);
		}
		break;
	case VENICE_J228_MSG_SWB_DIS:
		if (plen >= 20u) {
			venice_jdiag228_sat_inc(&st->sbd_cnt);
			st->sbd_mod  = venice_jdiag228_arg_i32(args, 1u);
			st->sbd_bmap = venice_jdiag228_arg_u32(args, 2u);
		}
		break;
	case VENICE_J228_MSG_SWB_NULL_CMPLT:
		if (plen >= 32u) {
			venice_jdiag228_sat_inc(&st->sbn_cnt);
			st->sbn_ok  = venice_jdiag228_arg_i32(args, 1u);
			st->sbn_fin = venice_jdiag228_arg_i32(args, 2u);
		}
		break;
	case VENICE_J228_MSG_SWB_TIMER:
		if (plen >= 28u) {
			venice_jdiag228_sat_inc(&st->sbt_cnt);
			st->sbt_curr  = venice_jdiag228_arg_i32(args, 1u);
			st->sbt_first = venice_jdiag228_arg_i32(args, 3u);
			st->sbt_cons  = venice_jdiag228_arg_i32(args, 6u);
		}
		break;
	case VENICE_J228_MSG_SWB_RESYNC:
		if (plen >= 12u) {
			venice_jdiag228_sat_inc(&st->sbr_cnt);
			st->sbr_mac = venice_jdiag228_arg_i32(args, 0u);
			st->sbr_dss = venice_jdiag228_arg_i32(args, 2u);
		}
		break;
	case VENICE_J228_MSG_PA_REQ:
		if (plen >= 32u) {
			venice_jdiag228_sat_inc(&st->rq_cnt);
			st->rq_txcm = venice_jdiag228_arg_u32(args, 3u);
			st->rq_nss  = venice_jdiag228_arg_i32(args, 4u);
			st->rq_pm   = venice_jdiag228_arg_i32(args, 5u);
		}
		break;
	case VENICE_J228_MSG_VDEV_UP_SEQ:
		if (plen >= 16u) {
			venice_jdiag228_sat_inc(&st->up_cnt);
			st->up_pdev = venice_jdiag228_arg_i32(args, 1u);
			st->up_fl   = venice_jdiag228_arg_u32(args, 2u);
			st->up_ucnt = venice_jdiag228_arg_i32(args, 3u);
		}
		break;
	case VENICE_J228_MSG_VDEV_UP_MGR:
		if (plen >= 8u) {
			venice_jdiag228_sat_inc(&st->mg_cnt);
			st->mg_mode = venice_jdiag228_arg_i32(args, 1u);
		}
		break;
	case VENICE_J228_MSG_CHM_DB_UPD:
		if (plen >= 20u) {
			venice_jdiag228_sat_inc(&st->db_cnt);
			st->db_mac  = venice_jdiag228_arg_i32(args, 0u);
			st->db_txcm = venice_jdiag228_arg_u32(args, 2u);
			st->db_rxcm = venice_jdiag228_arg_u32(args, 3u);
		}
		break;
	default:
		break;
	}
}

static inline uint32_t
venice_jdiag228_feed(struct venice_jdiag228_state *st, const uint8_t *wmi,
    uint16_t wmi_len, uint32_t rec_magic, uint32_t max_iters)
{
	if (!st || !st->armed || !wmi || wmi_len < 12u) return 0u;
	if (venice_p193_r32_le(wmi) != VENICE_J228_WMI_DIAG_EVT) return 0u;
	uint16_t tlv_len = venice_p193_r16_le(wmi + 4u);
	uint16_t tlv_tag = venice_p193_r16_le(wmi + 6u);
	if (tlv_tag != 0x0011u) {
		venice_jdiag228_sat_inc(&st->bad_wrap);
		return 0u;
	}
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	venice_jdiag228_sat_inc(&st->ev_cnt);
	if (st->rec_cnt >= VENICE_J228_REC_CAP) return 0u;

	uint32_t start = pay_end;
	if (pay_end >= 60u && venice_p193_r32_le(wmi + 48u) == rec_magic) {
		start = 48u;
	} else if (pay_end >= 64u && venice_p193_r32_le(wmi + 52u) == rec_magic) {
		start = 52u;
	} else {
		uint32_t scan_from = (pay_len >= 24u &&
		    venice_p193_r32_le(wmi + 8u) == 0u &&
		    venice_p193_r32_le(wmi + 12u) == 0u &&
		    venice_p193_r32_le(wmi + 16u) != 0u) ? 32u : 8u;
		for (uint32_t p = scan_from; p <= pay_end && pay_end - p >= 12u; p += 4u) {
			if (venice_p193_r32_le(wmi + p) == rec_magic) {
				start = p;
				break;
			}
		}
	}
	if (start >= pay_end || start > 0xffffu) {
		venice_jdiag228_sat_inc(&st->bad_wrap);
		return 0u;
	}

	uint32_t budget = VENICE_J228_REC_CAP - st->rec_cnt;
	uint32_t cap_iters = (max_iters < budget) ? max_iters : budget;
	(void)venice_p193_obs_parse_frame(&st->obs, wmi, wmi_len,
	    (uint16_t)start, rec_magic, cap_iters, NULL, NULL);

	uint32_t off = start;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && st->rec_cnt < VENICE_J228_REC_CAP &&
	     off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_p193_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_p193_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) break;
			venice_jdiag228_hist_add(st, msg_id);
			venice_jdiag228_record(st, msg_id, wmi + off + 12u, plen);
			st->rec_cnt++;
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_p193_r32_le(wmi + off) != rec_magic &&
			    venice_p193_r32_le(wmi + off + pad) == rec_magic) {
				off += pad;
			}
		} else {
			uint32_t adv = (off & 3u) != 0u ? (4u - (off & 3u)) : 4u;
			if (adv > pay_end - off) break;
			off += adv;
		}
	}
	return seen;
}

static inline bool
venice_jdiag228_feed_hwm(struct venice_jdiag228_state *st, const uint8_t *wmi,
    uint16_t wmi_len)
{
	if (!st || !st->hwm_armed || !wmi || wmi_len < 24u) return false;
	if (venice_p193_r32_le(wmi) != VENICE_J228_WMI_HWM_EVT) return false;
	uint16_t fp_len = venice_p193_r16_le(wmi + 4u);
	if (fp_len < 16u || 8u + (uint32_t)fp_len > (uint32_t)wmi_len) return false;
	venice_jdiag228_sat_inc(&st->hwm_cnt);
	st->hwm_fp[0] = venice_p193_r32_le(wmi + 8u);
	st->hwm_fp[1] = venice_p193_r32_le(wmi + 12u);
	st->hwm_fp[2] = venice_p193_r32_le(wmi + 16u);
	st->hwm_fp[3] = venice_p193_r32_le(wmi + 20u);
	uint32_t off = 8u + (((uint32_t)fp_len + 3u) & ~3u);
	if (off + 4u <= (uint32_t)wmi_len &&
	    venice_p193_r16_le(wmi + off + 2u) == 0x0012u) {
		uint16_t arr_len = venice_p193_r16_le(wmi + off);
		if (arr_len >= 16u && off + 4u + 16u <= (uint32_t)wmi_len) {
			const uint8_t *ent = wmi + off + 4u;
			if (venice_p193_r16_le(ent) >= 12u) {
				st->hwm_e0[0] = venice_p193_r32_le(ent + 4u);
				st->hwm_e0[1] = venice_p193_r32_le(ent + 8u);
				st->hwm_e0[2] = venice_p193_r32_le(ent + 12u);
			}
		}
	}
	return true;
}

#endif /* VENICE_FIG_JDIAG228_H */
