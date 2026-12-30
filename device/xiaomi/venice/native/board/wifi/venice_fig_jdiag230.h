/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v230 bounded integer-only join-window WMI_DIAG_EVENTID
 * (0x1d011) observer for OCS/chreq, GPM subtype, WPM caller PC/line, and
 * MAC1 ucode/CCA first->last deltas.
 *
 * All message IDs and signatures verified against Data20.msc (0x100784cb).
 * Privacy: zero MAC/BSSID/SSID/key/frame bytes. Zero MMIO, sleep, libc, float.
 */
#ifndef VENICE_FIG_JDIAG230_H
#define VENICE_FIG_JDIAG230_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_J230_WMI_DIAG_EVT       0x1d011u
#define VENICE_J230_REC_CAP            16384u

/* Verified Data20.msc (0x100784cb) msg IDs */
#define VENICE_J230_MSG_CHREQ_HP_LP    0x6f29u /* iIIIiII  (28 B) */
#define VENICE_J230_MSG_CHREQ_START    0x00adu /* III      (12 B) */
#define VENICE_J230_MSG_CHREQ_UPDATE   0x0091u /* IIIIiIII (32 B) */
#define VENICE_J230_MSG_CHREQ_COMPLETE 0x0092u /* II        (8 B) */
#define VENICE_J230_MSG_CHREQ_PREEMPT  0x0093u /* IIi      (12 B) */
#define VENICE_J230_MSG_NON_WLAN_WIN   0x0097u /* II        (8 B) */
#define VENICE_J230_MSG_GPM_RECV       0x414au /* IIIIIIII (32 B) */
#define VENICE_J230_MSG_WPM_REQ        0x6765u /* iiiIi    (20 B) */
#define VENICE_J230_MSG_UCODE_STATS    0x5810u /* iIIIIIIII(36 B) */
#define VENICE_J230_MSG_CCA_CNT        0x56e8u /* iiIIII   (24 B) */

/* All 3 worst-case formatted lines strictly <= 148 B (verified in test_v230.c). */
#define VENICE_J230_CH_FMT \
	"VENICE-WIFI6-J230-CH: hplp=%x/%x/%x/%x/%x/%x st=%x/%x/%x up=%x/%x/%x/%x\n"
#define VENICE_J230_OC_FMT \
	"VENICE-WIFI6-J230-OC: cm=%x/%x nw=%x/%x/%x gpm=%x/%x/%x/%x\n"
#define VENICE_J230_PM_FMT \
	"VENICE-WIFI6-J230-PM: wp=%x/%x/%x/%x/%x uc1=%x->%x my=%x->%x rx=%x->%x\n"

static inline uint16_t
venice_jdiag230_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_jdiag230_r32_le(const uint8_t *p)
{
	return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t
venice_jdiag230_clamp(uint32_t v, uint32_t hi)
{
	return v < hi ? v : hi;
}

static inline void
venice_jdiag230_sat_inc(uint32_t *c)
{
	if (*c < 0xffffffffu) (*c)++;
}

struct venice_jdiag230_ext {
	/* 0x6f29 VDEV_MGR_CH_REQ_HP_LP_SETUP */
	uint32_t hplp_cnt;
	uint32_t hplp_chan, hplp_tsf, hplp_off;
	int32_t  hplp_sx;
	uint32_t hplp_hp_nz, hplp_lp_nz;
	/* 0x00ad CHREQ_START */
	uint32_t chst_cnt, chst_chan, chst_meta;
	/* 0x0091 CHREQ_UPDATE */
	uint32_t chup_cnt, chup_chan, chup_dur, chup_meta;
	int32_t  chup_ival;
	/* 0x0092 / 0x0093 */
	uint32_t chcm_cnt, chpr_cnt;
	/* 0x0097 non_wlan winning cat before */
	uint32_t nw_cnt, nw_start, nw_stop;
	/* 0x414a WAL_COEX_GPM_RECV */
	uint32_t gpm_cnt, gpm_first_sub, gpm_last_sub, gpm_last_f1;
	bool     gpm_have_first;
	/* 0x6765 wpm_change_req */
	uint32_t wpm_cnt, wpm_fn;
	int32_t  wpm_id, wpm_mac, wpm_pwr, wpm_line;
	/* 0x5810 ucode_stats (mac == 1) first -> last */
	bool     uc1_have_first;
	uint32_t uc1_11a_first, uc1_11a_last;
	/* 0x56e8 whalGetCCACounters (lmac == 1) first -> last */
	bool     m1_have_first;
	uint32_t m1_myrx_first, m1_myrx_last;
	uint32_t m1_rx_first, m1_rx_last;
	uint32_t rec_cnt;
	bool     armed;
};

static inline void
venice_jdiag230_reset_for_vdev(struct venice_jdiag230_ext *ext)
{
	if (!ext) return;
	uint8_t *p = (uint8_t *)ext;
	for (uint32_t i = 0u; i < (uint32_t)sizeof(*ext); i++) p[i] = 0u;
}

static inline void
venice_jdiag230_arm_assoc(struct venice_jdiag230_ext *ext)
{
	if (!ext) return;
	venice_jdiag230_reset_for_vdev(ext);
	ext->armed = true;
}

static inline void
venice_jdiag230_record(struct venice_jdiag230_ext *ext, uint16_t msg_id,
    const uint8_t *args, uint8_t plen)
{
	switch (msg_id) {
	case VENICE_J230_MSG_CHREQ_HP_LP:
		if (plen >= 28u) {
			venice_jdiag230_sat_inc(&ext->hplp_cnt);
			ext->hplp_chan  = venice_jdiag230_r32_le(args + 4u);
			ext->hplp_tsf   = venice_jdiag230_r32_le(args + 8u);
			ext->hplp_off   = venice_jdiag230_r32_le(args + 12u);
			ext->hplp_sx    = (int32_t)venice_jdiag230_r32_le(args + 16u);
			ext->hplp_hp_nz = venice_jdiag230_r32_le(args + 20u) != 0u ? 1u : 0u;
			ext->hplp_lp_nz = venice_jdiag230_r32_le(args + 24u) != 0u ? 1u : 0u;
		}
		break;
	case VENICE_J230_MSG_CHREQ_START:
		if (plen >= 12u) {
			venice_jdiag230_sat_inc(&ext->chst_cnt);
			ext->chst_chan = (venice_jdiag230_r32_le(args + 4u) >> 16) & 0xffffu;
			ext->chst_meta = venice_jdiag230_r32_le(args + 8u);
		}
		break;
	case VENICE_J230_MSG_CHREQ_UPDATE:
		if (plen >= 32u) {
			venice_jdiag230_sat_inc(&ext->chup_cnt);
			ext->chup_chan = (venice_jdiag230_r32_le(args + 4u) >> 16) & 0xffffu;
			ext->chup_dur  = venice_jdiag230_r32_le(args + 12u);
			ext->chup_ival = (int32_t)venice_jdiag230_r32_le(args + 16u);
			ext->chup_meta = venice_jdiag230_r32_le(args + 20u);
		}
		break;
	case VENICE_J230_MSG_CHREQ_COMPLETE:
		if (plen >= 8u) {
			venice_jdiag230_sat_inc(&ext->chcm_cnt);
		}
		break;
	case VENICE_J230_MSG_CHREQ_PREEMPT:
		if (plen >= 12u) {
			venice_jdiag230_sat_inc(&ext->chpr_cnt);
		}
		break;
	case VENICE_J230_MSG_NON_WLAN_WIN:
		if (plen >= 8u) {
			venice_jdiag230_sat_inc(&ext->nw_cnt);
			ext->nw_start = venice_jdiag230_r32_le(args + 0u);
			ext->nw_stop  = venice_jdiag230_r32_le(args + 4u);
		}
		break;
	case VENICE_J230_MSG_GPM_RECV:
		if (plen >= 32u) {
			uint32_t sub = venice_jdiag230_r32_le(args + 0u);
			venice_jdiag230_sat_inc(&ext->gpm_cnt);
			if (!ext->gpm_have_first) {
				ext->gpm_have_first = true;
				ext->gpm_first_sub = sub;
			}
			ext->gpm_last_sub = sub;
			ext->gpm_last_f1  = venice_jdiag230_r32_le(args + 8u);
		}
		break;
	case VENICE_J230_MSG_WPM_REQ:
		if (plen >= 20u) {
			venice_jdiag230_sat_inc(&ext->wpm_cnt);
			ext->wpm_id   = (int32_t)venice_jdiag230_r32_le(args + 0u);
			ext->wpm_mac  = (int32_t)venice_jdiag230_r32_le(args + 4u);
			ext->wpm_pwr  = (int32_t)venice_jdiag230_r32_le(args + 8u);
			ext->wpm_fn   = venice_jdiag230_r32_le(args + 12u);
			ext->wpm_line = (int32_t)venice_jdiag230_r32_le(args + 16u);
		}
		break;
	case VENICE_J230_MSG_UCODE_STATS:
		if (plen >= 36u) {
			int32_t mac = (int32_t)venice_jdiag230_r32_le(args + 0u);
			if (mac == 1) {
				uint32_t r11a = venice_jdiag230_r32_le(args + 4u);
				if (!ext->uc1_have_first) {
					ext->uc1_have_first = true;
					ext->uc1_11a_first = r11a;
				}
				ext->uc1_11a_last = r11a;
			}
		}
		break;
	case VENICE_J230_MSG_CCA_CNT:
		if (plen >= 24u) {
			int32_t lmac = (int32_t)venice_jdiag230_r32_le(args + 0u);
			if (lmac == 1) {
				uint32_t rx_us   = venice_jdiag230_r32_le(args + 8u);
				uint32_t myrx_us = venice_jdiag230_r32_le(args + 12u);
				if (!ext->m1_have_first) {
					ext->m1_have_first = true;
					ext->m1_rx_first   = rx_us;
					ext->m1_myrx_first = myrx_us;
				}
				ext->m1_rx_last   = rx_us;
				ext->m1_myrx_last = myrx_us;
			}
		}
		break;
	default:
		break;
	}
}

static inline uint32_t
venice_jdiag230_feed(struct venice_jdiag230_ext *ext, const uint8_t *wmi,
    uint16_t wmi_len, uint32_t rec_magic, uint32_t max_iters)
{
	if (!ext || !ext->armed || !wmi || wmi_len < 12u) return 0u;
	if (venice_jdiag230_r32_le(wmi) != VENICE_J230_WMI_DIAG_EVT) return 0u;
	uint16_t tlv_len = venice_jdiag230_r16_le(wmi + 4u);
	uint16_t tlv_tag = venice_jdiag230_r16_le(wmi + 6u);
	if (tlv_tag != 0x0011u) return 0u;
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	if (ext->rec_cnt >= VENICE_J230_REC_CAP) return 0u;

	uint32_t start = pay_end;
	if (pay_end >= 60u && venice_jdiag230_r32_le(wmi + 48u) == rec_magic) {
		start = 48u;
	} else if (pay_end >= 64u && venice_jdiag230_r32_le(wmi + 52u) == rec_magic) {
		start = 52u;
	} else {
		uint32_t scan_from = (pay_len >= 24u &&
		    venice_jdiag230_r32_le(wmi + 8u) == 0u &&
		    venice_jdiag230_r32_le(wmi + 12u) == 0u &&
		    venice_jdiag230_r32_le(wmi + 16u) != 0u) ? 32u : 8u;
		for (uint32_t p = scan_from; p <= pay_end && pay_end - p >= 12u; p += 4u) {
			if (venice_jdiag230_r32_le(wmi + p) == rec_magic) {
				start = p;
				break;
			}
		}
	}
	if (start >= pay_end || start > 0xffffu) return 0u;

	uint32_t off = start;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && ext->rec_cnt < VENICE_J230_REC_CAP &&
	     off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_jdiag230_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_jdiag230_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) break;
			venice_jdiag230_record(ext, msg_id, wmi + off + 12u, plen);
			ext->rec_cnt++;
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_jdiag230_r32_le(wmi + off) != rec_magic &&
			    venice_jdiag230_r32_le(wmi + off + pad) == rec_magic) {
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

#endif /* VENICE_FIG_JDIAG230_H */
