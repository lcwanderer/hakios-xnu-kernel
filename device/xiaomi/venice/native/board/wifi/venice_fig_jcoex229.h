/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v229 join-window BT/Wi-Fi coex override & extended
 * integer-only WMI_DIAG_EVENTID (0x1d011) observer.
 *
 * Verified directly against amss20.elf (0x1a810fc -> 0x1a80e80 -> 0x196e7b8):
 *   - WMI_COEX_CONFIG_CMDID = 0x29003, TLV tag = 0x20a, len = 0x20 (48 B HTC+WMI)
 *   - config_type = 0x18 (BTC_MODE): 0=TDD, 1=FDD, 2=HYBRID
 *     (NOTE: venice_fig_wmi.h has legacy mislabeled VENICE_WMI_COEX_CFG_BTC_MODE=0x0c)
 *   - config_type = 0x30 (BLE_SCAN_POL): policy=1 stored to mac_obj+0x8e
 *
 * Privacy: zero MAC/BSSID/SSID/key/frame bytes. Zero MMIO, sleep, libc, float/SIMD.
 */
#ifndef VENICE_FIG_JCOEX229_H
#define VENICE_FIG_JCOEX229_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_JCOEX229_CMD_ID            0x29003u
#define VENICE_JCOEX229_TLV_TAG           0x020au
#define VENICE_JCOEX229_TLV_BODY_LEN      0x0020u
#define VENICE_JCOEX229_TLV_BYTES         0x0024u
#define VENICE_JCOEX229_CMD_BYTES         48u

#define VENICE_JCOEX229_TYPE_BTC_MODE     0x18u
#define VENICE_JCOEX229_TYPE_BLE_SCAN_POL 0x30u
#define VENICE_JCOEX229_BTC_TDD           0u
#define VENICE_JCOEX229_BTC_FDD           1u
#define VENICE_JCOEX229_BTC_HYBRID        2u
#define VENICE_JCOEX229_BLE_POL_LOW_LAT   1u

#define VENICE_JCOEX229_WMI_DIAG_EVT      0x1d011u
#define VENICE_JCOEX229_REC_CAP           16384u

/* Verified Data20.msc (0x100784cb) msg IDs. */
#define VENICE_JCOEX229_MSG_COEX_SYS_UPD  0x4179u /* IIIIIIIII (36 B) */
#define VENICE_JCOEX229_MSG_COEX_MNGR     0x417au /* IIIIIIII  (32 B) */
#define VENICE_JCOEX229_MSG_COEX_WGHT     0x41e2u /* IIIIIIII  (32 B) */
#define VENICE_JCOEX229_MSG_COEX_SLEEP    0x4131u /* IIIIIIII  (32 B) */
#define VENICE_JCOEX229_MSG_SOFT_ABORT    0x08dbu /* i          (4 B) */
#define VENICE_JCOEX229_MSG_OCS_INVOKED   0x00a2u /* iIIIi     (20 B) */
#define VENICE_JCOEX229_MSG_ILP_DROP      0x66d8u /* IIIIII    (24 B) */
#define VENICE_JCOEX229_MSG_CCA_CNT       0x56e8u /* iiIIII    (24 B) */
#define VENICE_JCOEX229_MSG_PEER_AUTH     0x6f24u /* i          (4 B) */
#define VENICE_JCOEX229_MSG_DPD_CAL       0x6f25u /* i          (4 B) */

/* All 5 worst-case formatted lines strictly <= 148 B (verified in test_v229.c). */
#define VENICE_JCOEX229_LOG_FMT \
	"VENICE-WIFI6-JCOEX: vdev=%u freq=%u btc=%u rc=%d/%d\n"
#define VENICE_J229_CX0_FMT \
	"VENICE-WIFI6-J229-CX0: u=%x/%x/%x/%x/%x a=%x/%x/%x/%x m=%x/%x/%x/%x/%x\n"
#define VENICE_J229_CX1_FMT \
	"VENICE-WIFI6-J229-CX1: w=%x/%x/%x/%x/%x s=%x/%x/%x/%x/%x/%x\n"
#define VENICE_J229_OCS_FMT \
	"VENICE-WIFI6-J229-OCS: sa=%x/%x/%x ocs=%x/%x/%x/%x/%x spf=%x->%x pa=%x/%x\n"
#define VENICE_J229_CCA_FMT \
	"VENICE-WIFI6-J229-CCA: m0=%x/%x/%x/%x m1=%x/%x/%x/%x/%x\n"

static inline uint16_t
venice_jcoex229_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_jcoex229_r32_le(const uint8_t *p)
{
	return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_jcoex229_w16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void
venice_jcoex229_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t
venice_jcoex229_clamp(uint32_t v, uint32_t hi)
{
	return v < hi ? v : hi;
}

static inline void
venice_jcoex229_sat_inc(uint32_t *c)
{
	if (*c < 0xffffffffu) (*c)++;
}

static inline uint32_t
venice_jcoex229_btc_mode(uint32_t freq_mhz)
{
	return freq_mhz >= 5000u ? VENICE_JCOEX229_BTC_FDD : VENICE_JCOEX229_BTC_HYBRID;
}

static inline uint16_t
venice_jcoex229_pack_coex(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t config_type, uint32_t arg0)
{
	if (!out || out_cap < VENICE_JCOEX229_CMD_BYTES) return 0u;
	for (uint32_t i = 0u; i < VENICE_JCOEX229_CMD_BYTES; i++) out[i] = 0u;
	/* HTC header (8 B) + WMI cmd_id (4 B) */
	out[0] = ep;
	out[1] = 0u;
	venice_jcoex229_w16_le(out + 2u, (uint16_t)(4u + VENICE_JCOEX229_TLV_BYTES));
	venice_jcoex229_w32_le(out + 8u, VENICE_JCOEX229_CMD_ID);
	/* TLV header (tag=0x20a, len=0x20) + body */
	uint8_t *p = out + 12u;
	venice_jcoex229_w16_le(p + 0x00u, VENICE_JCOEX229_TLV_BODY_LEN);
	venice_jcoex229_w16_le(p + 0x02u, VENICE_JCOEX229_TLV_TAG);
	venice_jcoex229_w32_le(p + 0x04u, vdev_id);
	venice_jcoex229_w32_le(p + 0x08u, config_type);
	venice_jcoex229_w32_le(p + 0x0cu, arg0);
	return VENICE_JCOEX229_CMD_BYTES;
}

static inline uint16_t
venice_jcoex229_pack_btc(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t freq_mhz)
{
	return venice_jcoex229_pack_coex(out, out_cap, ep, vdev_id,
	    VENICE_JCOEX229_TYPE_BTC_MODE, venice_jcoex229_btc_mode(freq_mhz));
}

static inline uint16_t
venice_jcoex229_pack_ble_pol(uint8_t *out, uint16_t out_cap, uint8_t ep,
    uint32_t vdev_id, uint32_t policy)
{
	return venice_jcoex229_pack_coex(out, out_cap, ep, vdev_id,
	    VENICE_JCOEX229_TYPE_BLE_SCAN_POL, policy);
}

struct venice_jdiag229_cca {
	uint32_t cnt;
	uint32_t rx_us;
	uint32_t myrx_us;
	uint32_t tx_us;
	uint32_t usec_cnt;
};

struct venice_jdiag229_ext {
	/* 0x4179 COEX_SYSTEM_UPDATE */
	uint32_t u_cnt, u_st, u_stim, u_hwm, u_nch, u_aggr;
	uint32_t u_bt_sep, u_ant_iso, u_cfg_mode, u_run_mode;
	/* 0x417a WAL_COEX_MNGR */
	uint32_t m_cnt, m_err, m_mac_bm, m_stim, m_reason;
	uint32_t m_btsm, m_tupd, m_uwb, m_cfg_mngr;
	/* 0x41e2 COEX_SET_COEX_WEIGHT */
	uint32_t w_cnt, w_mac, w_grp, w_reason, w_ovrd;
	uint32_t w_pfc, w_fc, w_conc_tx, w_bcn_tx_prio;
	/* 0x4131 WAL_COEX_SLEEP */
	uint32_t s_cnt, s_st, s_bm0, s_bm1, s_flags;
	uint32_t s_src, s_reasons, s_num_2g, s_vote_bt;
	/* 0x08db En Soft Abort */
	uint32_t sa_cnt;
	int32_t  sa_first, sa_last;
	bool     sa_have_first;
	/* 0x00a2 OCS_INVOKED */
	uint32_t ocs_cnt;
	int32_t  ocs_ins, ocs_next;
	uint32_t ocs_last_sch, ocs_entry, ocs_exit;
	/* 0x66d8 ppdu_drop_spf_scf first -> last delta */
	uint32_t ilp8_cnt, spf_first, spf_last;
	bool     ilp8_have_first;
	/* 0x56e8 whalGetCCACounters per lmac (0..1) */
	struct venice_jdiag229_cca cca[2];
	/* 0x6f24 VDEV_MGR_PEER_AUTHORIZED / 0x6f25 WLAN_VDEV_DPD_CAL_START */
	uint32_t pa_cnt;
	int32_t  pa_vdev;
	uint32_t dpd_cnt;
	int32_t  dpd_vdev;
	uint32_t rec_cnt;
	bool     armed;
};

static inline void
venice_jdiag229_reset_for_vdev(struct venice_jdiag229_ext *ext)
{
	if (!ext) return;
	uint8_t *p = (uint8_t *)ext;
	for (uint32_t i = 0u; i < (uint32_t)sizeof(*ext); i++) p[i] = 0u;
}

static inline void
venice_jdiag229_arm_assoc(struct venice_jdiag229_ext *ext)
{
	if (!ext) return;
	venice_jdiag229_reset_for_vdev(ext);
	ext->armed = true;
}

static inline void
venice_jdiag229_record(struct venice_jdiag229_ext *ext, uint16_t msg_id,
    const uint8_t *args, uint8_t plen)
{
	switch (msg_id) {
	case VENICE_JCOEX229_MSG_COEX_SYS_UPD:
		if (plen >= 36u) {
			venice_jcoex229_sat_inc(&ext->u_cnt);
			ext->u_st       = venice_jcoex229_r32_le(args + 0u);
			ext->u_stim     = venice_jcoex229_r32_le(args + 4u);
			ext->u_hwm      = venice_jcoex229_r32_le(args + 8u);
			ext->u_nch      = venice_jcoex229_r32_le(args + 12u);
			ext->u_aggr     = venice_jcoex229_r32_le(args + 16u);
			ext->u_bt_sep   = venice_jcoex229_r32_le(args + 20u);
			ext->u_ant_iso  = venice_jcoex229_r32_le(args + 24u);
			ext->u_cfg_mode = venice_jcoex229_r32_le(args + 28u);
			ext->u_run_mode = venice_jcoex229_r32_le(args + 32u);
		}
		break;
	case VENICE_JCOEX229_MSG_COEX_MNGR:
		if (plen >= 32u) {
			venice_jcoex229_sat_inc(&ext->m_cnt);
			ext->m_err      = venice_jcoex229_r32_le(args + 0u);
			ext->m_mac_bm   = venice_jcoex229_r32_le(args + 4u);
			ext->m_stim     = venice_jcoex229_r32_le(args + 8u);
			ext->m_reason   = venice_jcoex229_r32_le(args + 12u);
			ext->m_btsm     = venice_jcoex229_r32_le(args + 16u);
			ext->m_tupd     = venice_jcoex229_r32_le(args + 20u);
			ext->m_uwb      = venice_jcoex229_r32_le(args + 24u);
			ext->m_cfg_mngr = venice_jcoex229_r32_le(args + 28u);
		}
		break;
	case VENICE_JCOEX229_MSG_COEX_WGHT:
		if (plen >= 32u) {
			venice_jcoex229_sat_inc(&ext->w_cnt);
			ext->w_mac         = venice_jcoex229_r32_le(args + 0u);
			ext->w_grp         = venice_jcoex229_r32_le(args + 4u);
			ext->w_reason      = venice_jcoex229_r32_le(args + 8u);
			ext->w_ovrd        = venice_jcoex229_r32_le(args + 12u);
			ext->w_pfc         = venice_jcoex229_r32_le(args + 16u);
			ext->w_fc          = venice_jcoex229_r32_le(args + 20u);
			ext->w_conc_tx     = venice_jcoex229_r32_le(args + 24u);
			ext->w_bcn_tx_prio = venice_jcoex229_r32_le(args + 28u);
		}
		break;
	case VENICE_JCOEX229_MSG_COEX_SLEEP:
		if (plen >= 32u) {
			venice_jcoex229_sat_inc(&ext->s_cnt);
			ext->s_st      = venice_jcoex229_r32_le(args + 0u);
			ext->s_bm0     = venice_jcoex229_r32_le(args + 4u);
			ext->s_bm1     = venice_jcoex229_r32_le(args + 8u);
			ext->s_flags   = venice_jcoex229_r32_le(args + 12u);
			ext->s_src     = venice_jcoex229_r32_le(args + 16u);
			ext->s_reasons = venice_jcoex229_r32_le(args + 20u);
			ext->s_num_2g  = venice_jcoex229_r32_le(args + 24u);
			ext->s_vote_bt = venice_jcoex229_r32_le(args + 28u);
		}
		break;
	case VENICE_JCOEX229_MSG_SOFT_ABORT:
		if (plen >= 4u) {
			int32_t v = (int32_t)venice_jcoex229_r32_le(args + 0u);
			venice_jcoex229_sat_inc(&ext->sa_cnt);
			if (!ext->sa_have_first) {
				ext->sa_have_first = true;
				ext->sa_first = v;
			}
			ext->sa_last = v;
		}
		break;
	case VENICE_JCOEX229_MSG_OCS_INVOKED:
		if (plen >= 20u) {
			venice_jcoex229_sat_inc(&ext->ocs_cnt);
			ext->ocs_ins      = (int32_t)venice_jcoex229_r32_le(args + 0u);
			ext->ocs_last_sch = venice_jcoex229_r32_le(args + 4u);
			ext->ocs_entry    = venice_jcoex229_r32_le(args + 8u);
			ext->ocs_exit     = venice_jcoex229_r32_le(args + 12u);
			ext->ocs_next     = (int32_t)venice_jcoex229_r32_le(args + 16u);
		}
		break;
	case VENICE_JCOEX229_MSG_ILP_DROP:
		if (plen >= 24u) {
			uint32_t spf = venice_jcoex229_r32_le(args + 0u);
			venice_jcoex229_sat_inc(&ext->ilp8_cnt);
			if (!ext->ilp8_have_first) {
				ext->ilp8_have_first = true;
				ext->spf_first = spf;
			}
			ext->spf_last = spf;
		}
		break;
	case VENICE_JCOEX229_MSG_CCA_CNT:
		if (plen >= 24u) {
			int32_t lmac = (int32_t)venice_jcoex229_r32_le(args + 0u);
			if (lmac >= 0 && lmac < 2) {
				struct venice_jdiag229_cca *c = &ext->cca[lmac];
				venice_jcoex229_sat_inc(&c->cnt);
				c->rx_us    = venice_jcoex229_r32_le(args + 8u);
				c->myrx_us  = venice_jcoex229_r32_le(args + 12u);
				c->tx_us    = venice_jcoex229_r32_le(args + 16u);
				c->usec_cnt = venice_jcoex229_r32_le(args + 20u);
			}
		}
		break;
	case VENICE_JCOEX229_MSG_PEER_AUTH:
		if (plen >= 4u) {
			venice_jcoex229_sat_inc(&ext->pa_cnt);
			ext->pa_vdev = (int32_t)venice_jcoex229_r32_le(args + 0u);
		}
		break;
	case VENICE_JCOEX229_MSG_DPD_CAL:
		if (plen >= 4u) {
			venice_jcoex229_sat_inc(&ext->dpd_cnt);
			ext->dpd_vdev = (int32_t)venice_jcoex229_r32_le(args + 0u);
		}
		break;
	default:
		break;
	}
}

static inline uint32_t
venice_jdiag229_feed(struct venice_jdiag229_ext *ext, const uint8_t *wmi,
    uint16_t wmi_len, uint32_t rec_magic, uint32_t max_iters)
{
	if (!ext || !ext->armed || !wmi || wmi_len < 12u) return 0u;
	if (venice_jcoex229_r32_le(wmi) != VENICE_JCOEX229_WMI_DIAG_EVT) return 0u;
	uint16_t tlv_len = venice_jcoex229_r16_le(wmi + 4u);
	uint16_t tlv_tag = venice_jcoex229_r16_le(wmi + 6u);
	if (tlv_tag != 0x0011u) return 0u;
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	if (ext->rec_cnt >= VENICE_JCOEX229_REC_CAP) return 0u;

	uint32_t start = pay_end;
	if (pay_end >= 60u && venice_jcoex229_r32_le(wmi + 48u) == rec_magic) {
		start = 48u;
	} else if (pay_end >= 64u && venice_jcoex229_r32_le(wmi + 52u) == rec_magic) {
		start = 52u;
	} else {
		uint32_t scan_from = (pay_len >= 24u &&
		    venice_jcoex229_r32_le(wmi + 8u) == 0u &&
		    venice_jcoex229_r32_le(wmi + 12u) == 0u &&
		    venice_jcoex229_r32_le(wmi + 16u) != 0u) ? 32u : 8u;
		for (uint32_t p = scan_from; p <= pay_end && pay_end - p >= 12u; p += 4u) {
			if (venice_jcoex229_r32_le(wmi + p) == rec_magic) {
				start = p;
				break;
			}
		}
	}
	if (start >= pay_end || start > 0xffffu) return 0u;

	uint32_t off = start;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && ext->rec_cnt < VENICE_JCOEX229_REC_CAP &&
	     off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_jcoex229_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_jcoex229_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) break;
			venice_jdiag229_record(ext, msg_id, wmi + off + 12u, plen);
			ext->rec_cnt++;
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_jcoex229_r32_le(wmi + off) != rec_magic &&
			    venice_jcoex229_r32_le(wmi + off + pad) == rec_magic) {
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

#endif /* VENICE_FIG_JCOEX229_H */
