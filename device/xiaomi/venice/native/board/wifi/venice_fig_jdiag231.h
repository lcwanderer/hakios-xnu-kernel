/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v231 RXDMA_DST1, WBM2SW_RELEASE[3], HTT response request,
 * and bounded integer-only FWLOG observer (init + join windows).
 *
 * Verified against stock qca_cld3_fig_v2.ko & amss20_r1421.elf:
 *   - RXDMA_DST1 (mac_id=1, pdev=2): 64 * 48 B = 3072 B at 0x02c00 inside
 *     VENICE_FIG_DP_DMA_BYTES (0x40000 @ 0x93000000); HP/TP at 0x00200/0x00240.
 *   - WBM2SW_RELEASE[3] (WBM_RX_REL, ring_id=0x8b, reg0=0x00a3c8a4,
 *     reg1=0x00a3f090): 64 * 32 B = 2048 B at 0x38000 inside
 *     VENICE_P209_TX_DMA_BYTES (0x40000 @ 0x93040000); HP shadow at 0x00180.
 *   - HTT_H2T_SRING_SETUP dw12[19] (0x00080000): amss20 0x19f3bc8..0x19f3bd0
 *     sets msg+0xa0=1 -> emits 0x5b5d (htt_tgt_sring_setup_done) & HTT T2H 0x1a.
 *
 * Privacy: zero MAC/BSSID/SSID/key/frame payload bytes.
 * Pure inline header: freestanding (<stdbool.h>, <stdint.h>), zero MMIO,
 * zero sleep, zero libc, zero float/SIMD.
 */
#ifndef VENICE_FIG_JDIAG231_H
#define VENICE_FIG_JDIAG231_H

#include <stdbool.h>
#include <stdint.h>

/* Disjoint offsets inside VENICE_FIG_DP_DMA_BYTES (0x40000 @ 0x93000000) */
#define VENICE_V231_DP_OFF_HP_DST1        0x00200u
#define VENICE_V231_DP_OFF_TP_DST1        0x00240u
#define VENICE_V231_DP_SHADOW_FLUSH_SZ    0x00280u
#define VENICE_V231_DP_OFF_RXDMA_DST1     0x02c00u /* 64 * 48 B = 0x0c00, ends 0x03800 */
#define VENICE_V231_DP_DST1_BYTES         0x00c00u

/* Disjoint offsets & regs inside VENICE_P209_TX_DMA_BYTES (0x40000 @ 0x93040000) */
#define VENICE_V231_OFF_HP_WBM_RX_REL     0x00180u
#define VENICE_V231_OFF_WBM_RX_REL_RING   0x38000u /* 64 * 32 B = 0x0800, ends 0x38800 */
#define VENICE_V231_WBM_RX_REL_REG0       0x00a3c8a4u /* 0x00a3c73c + 3 * 0x78 */
#define VENICE_V231_WBM_RX_REL_REG1       0x00a3f090u /* 0x00a3f078 + 3 * 0x08 */
#define VENICE_V231_WBM_RX_REL_RING_ID    0x8bu       /* 0x88 + 3 */
#define VENICE_V231_WBM_RX_REL_NENT       64u
#define VENICE_V231_WBM_RX_REL_ESZ_BYTES  32u
#define VENICE_V231_WBM_RX_REL_ESZ_DW     8u
#define VENICE_V231_WBM_RX_REL_WORDS      (VENICE_V231_WBM_RX_REL_NENT * VENICE_V231_WBM_RX_REL_ESZ_DW) /* 512 */
#define VENICE_V231_WBM_RX_REL_BYTES      (VENICE_V231_WBM_RX_REL_NENT * VENICE_V231_WBM_RX_REL_ESZ_BYTES) /* 2048 */

/* HTT_H2T_SRING_SETUP response request bit (dw12[19]) */
#define VENICE_V231_HTT_DW12_RESP_REQ     (1u << 19) /* 0x00080000u */
#define VENICE_V231_HTT_SRING_PKT_BYTES   64u        /* 8 B HTC + 56 B HTT */
#define VENICE_V231_HTT_SRING_DW12_OFF    (8u + 0x30u)

/* FWLOG observer constants */
#define VENICE_J231_WMI_DIAG_EVT          0x1d011u
#define VENICE_J231_REC_CAP               16384u

/* Verified Data20.msc (0x100784cb) msg IDs */
#define VENICE_J231_MSG_SRING_DONE        0x5b5du /* i       (4 B) */
#define VENICE_J231_MSG_RING_SEL_CFG      0x5b5eu /* IIIIIII (28 B) */
#define VENICE_J231_MSG_HP_TP_REMOTE      0x5a77u /* IIII    (16 B) */
#define VENICE_J231_MSG_RXDMA0_CFG        0x09d7u /* IIIIIII (28 B) */
#define VENICE_J231_MSG_RXDMA1_CFG        0x09d8u /* IIIIIII (28 B) */
#define VENICE_J231_MSG_TPC_SCHED_ID      0x4581u /* IIII    (16 B) */
#define VENICE_J231_MSG_TPC_TYPE          0x4582u /* IIII    (16 B) */
#define VENICE_J231_MSG_UCODE_TX          0x5811u /* iIIIIIII(32 B) */

/* Worst-case formatted lengths strictly <= 148 B (verified in test_v231.c) */
#define VENICE_V231_WBMRX_FMT \
	"VENICE-WIFI6-WBMRX: st=%s r=%u m=0x%x base=0x%x\n"
#define VENICE_J231_DP_FMT \
	"VENICE-WIFI6-J231-DP: dn=%u/%d sc=%u/%x/%x/%x hp=%u/%x/%x/%x/%x\n"
#define VENICE_J231_RM_FMT \
	"VENICE-WIFI6-J231-RM: r0=%u/%x/%x/%x r1=%u/%x/%x/%x\n"
#define VENICE_J231_TX_FMT \
	"VENICE-WIFI6-J231-TX: tp=%u/%x/%x ut1=%x->%x mg=%u/%x/%u w3=%u/%u/%u d1=%u/%u/%u\n"

static inline uint16_t
venice_jdiag231_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_jdiag231_r32_le(const uint8_t *p)
{
	return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_jdiag231_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t
venice_jdiag231_clamp(uint32_t v, uint32_t hi)
{
	return v < hi ? v : hi;
}

static inline void
venice_jdiag231_sat_inc(uint32_t *c)
{
	if (*c < 0xffffffffu) (*c)++;
}

/* Safely set HTT_SRING_SETUP_RESPONSE_REQ (dw12[19]) on a packed 64 B HTC+HTT
 * SRING_SETUP frame. Returns true if modified. */
static inline bool
venice_v231_htt_set_resp_req(uint8_t *htc_pkt, uint16_t pkt_len)
{
	if (!htc_pkt || pkt_len != VENICE_V231_HTT_SRING_PKT_BYTES) return false;
	uint32_t dw12 = venice_jdiag231_r32_le(htc_pkt + VENICE_V231_HTT_SRING_DW12_OFF);
	dw12 |= VENICE_V231_HTT_DW12_RESP_REQ;
	venice_jdiag231_w32_le(htc_pkt + VENICE_V231_HTT_SRING_DW12_OFF, dw12);
	return true;
}

struct venice_jdiag231_ext {
	/* 0x5b5d htt_tgt_sring_setup_done */
	uint32_t dn_cnt;
	int32_t  dn_last;
	/* 0x5b5e ring_selection_cfg */
	uint32_t sc_cnt, sc_a0, sc_a1, sc_a4, sc_a5, sc_a6;
	/* 0x5a77 whalRxLogHpTpRemotePktRing */
	uint32_t hp_cnt, hp0, tp0, hp1, tp1;
	/* 0x09d7 / 0x09d8 rxdma0/1 config */
	uint32_t r0_cnt, r0_src, r0_dst, r0_sf, r0_sfm;
	uint32_t r1_cnt, r1_src, r1_dst, r1_sf, r1_sfm;
	/* 0x4581 / 0x4582 TPC_PERPKT */
	uint32_t tpc_cnt, tpc_sched0, tpc_type0;
	/* 0x5811 ucode_stats(1) tx */
	bool     ut1_have_first;
	uint32_t ut1_11a_first, ut1_11a_last;
	/* Post-assoc WMI_MGMT_RX counters (integers only, zero MAC/payload) */
	uint32_t mg_cnt;
	uint8_t  mg_last_fc0;
	uint16_t mg_last_fl;
	/* Snapshot ring watermarks for J231-TX */
	uint32_t w3_hp, w3_tp, w3_nz;
	uint32_t d1_hp, d1_tp, d1_nz;
	uint32_t rec_cnt;
	bool     armed;
};

static inline void
venice_jdiag231_reset_for_vdev(struct venice_jdiag231_ext *ext)
{
	if (!ext) return;
	uint8_t *p = (uint8_t *)ext;
	for (uint32_t i = 0u; i < (uint32_t)sizeof(*ext); i++) p[i] = 0u;
}

static inline void
venice_jdiag231_arm(struct venice_jdiag231_ext *ext)
{
	if (!ext) return;
	venice_jdiag231_reset_for_vdev(ext);
	ext->armed = true;
}

static inline void
venice_jdiag231_note_mgmt_rx(struct venice_jdiag231_ext *ext, uint8_t fc0, uint16_t fl)
{
	if (!ext || !ext->armed) return;
	venice_jdiag231_sat_inc(&ext->mg_cnt);
	ext->mg_last_fc0 = fc0;
	ext->mg_last_fl = fl;
}

static inline void
venice_jdiag231_record(struct venice_jdiag231_ext *ext, uint16_t msg_id,
    const uint8_t *args, uint8_t plen)
{
	switch (msg_id) {
	case VENICE_J231_MSG_SRING_DONE:
		if (plen >= 4u) {
			venice_jdiag231_sat_inc(&ext->dn_cnt);
			ext->dn_last = (int32_t)venice_jdiag231_r32_le(args + 0u);
		}
		break;
	case VENICE_J231_MSG_RING_SEL_CFG:
		if (plen >= 28u) {
			venice_jdiag231_sat_inc(&ext->sc_cnt);
			ext->sc_a0 = venice_jdiag231_r32_le(args + 0u);
			ext->sc_a1 = venice_jdiag231_r32_le(args + 4u);
			ext->sc_a4 = venice_jdiag231_r32_le(args + 16u);
			ext->sc_a5 = venice_jdiag231_r32_le(args + 20u);
			ext->sc_a6 = venice_jdiag231_r32_le(args + 24u);
		}
		break;
	case VENICE_J231_MSG_HP_TP_REMOTE:
		if (plen >= 16u) {
			venice_jdiag231_sat_inc(&ext->hp_cnt);
			ext->hp0 = venice_jdiag231_r32_le(args + 0u);
			ext->tp0 = venice_jdiag231_r32_le(args + 4u);
			ext->hp1 = venice_jdiag231_r32_le(args + 8u);
			ext->tp1 = venice_jdiag231_r32_le(args + 12u);
		}
		break;
	case VENICE_J231_MSG_RXDMA0_CFG:
		if (plen >= 28u) {
			venice_jdiag231_sat_inc(&ext->r0_cnt);
			ext->r0_src = venice_jdiag231_r32_le(args + 12u);
			ext->r0_dst = venice_jdiag231_r32_le(args + 16u);
			ext->r0_sf  = venice_jdiag231_r32_le(args + 20u);
			ext->r0_sfm = venice_jdiag231_r32_le(args + 24u);
		}
		break;
	case VENICE_J231_MSG_RXDMA1_CFG:
		if (plen >= 28u) {
			venice_jdiag231_sat_inc(&ext->r1_cnt);
			ext->r1_src = venice_jdiag231_r32_le(args + 12u);
			ext->r1_dst = venice_jdiag231_r32_le(args + 16u);
			ext->r1_sf  = venice_jdiag231_r32_le(args + 20u);
			ext->r1_sfm = venice_jdiag231_r32_le(args + 24u);
		}
		break;
	case VENICE_J231_MSG_TPC_SCHED_ID:
		if (plen >= 16u) {
			venice_jdiag231_sat_inc(&ext->tpc_cnt);
			ext->tpc_sched0 = venice_jdiag231_r32_le(args + 0u);
		}
		break;
	case VENICE_J231_MSG_TPC_TYPE:
		if (plen >= 16u) {
			ext->tpc_type0 = venice_jdiag231_r32_le(args + 0u);
		}
		break;
	case VENICE_J231_MSG_UCODE_TX:
		if (plen >= 32u) {
			int32_t mac = (int32_t)venice_jdiag231_r32_le(args + 0u);
			if (mac == 1) {
				uint32_t t11a = venice_jdiag231_r32_le(args + 4u);
				if (!ext->ut1_have_first) {
					ext->ut1_have_first = true;
					ext->ut1_11a_first = t11a;
				}
				ext->ut1_11a_last = t11a;
			}
		}
		break;
	default:
		break;
	}
}

static inline uint32_t
venice_jdiag231_feed_raw(struct venice_jdiag231_ext *ext, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t rec_magic, uint32_t max_iters)
{
	if (!ext || !ext->armed || !wmi || wmi_len < 12u || start_off >= wmi_len) return 0u;
	uint16_t tlv_len = venice_jdiag231_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	if (ext->rec_cnt >= VENICE_J231_REC_CAP || start_off >= pay_end) return 0u;

	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && ext->rec_cnt < VENICE_J231_REC_CAP &&
	     off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_jdiag231_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_jdiag231_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) break;
			venice_jdiag231_record(ext, msg_id, wmi + off + 12u, plen);
			ext->rec_cnt++;
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_jdiag231_r32_le(wmi + off) != rec_magic &&
			    venice_jdiag231_r32_le(wmi + off + pad) == rec_magic) {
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

static inline uint32_t
venice_jdiag231_feed(struct venice_jdiag231_ext *ext, const uint8_t *wmi,
    uint16_t wmi_len, uint32_t rec_magic, uint32_t max_iters)
{
	if (!ext || !ext->armed || !wmi || wmi_len < 12u) return 0u;
	if (venice_jdiag231_r32_le(wmi) != VENICE_J231_WMI_DIAG_EVT) return 0u;
	uint16_t tlv_len = venice_jdiag231_r16_le(wmi + 4u);
	uint16_t tlv_tag = venice_jdiag231_r16_le(wmi + 6u);
	if (tlv_tag != 0x0011u) return 0u;
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	if (ext->rec_cnt >= VENICE_J231_REC_CAP) return 0u;

	uint32_t start = pay_end;
	if (pay_end >= 60u && venice_jdiag231_r32_le(wmi + 48u) == rec_magic) {
		start = 48u;
	} else if (pay_end >= 64u && venice_jdiag231_r32_le(wmi + 52u) == rec_magic) {
		start = 52u;
	} else {
		uint32_t scan_from = (pay_len >= 24u &&
		    venice_jdiag231_r32_le(wmi + 8u) == 0u &&
		    venice_jdiag231_r32_le(wmi + 12u) == 0u &&
		    venice_jdiag231_r32_le(wmi + 16u) != 0u) ? 32u : 8u;
		for (uint32_t p = scan_from; p <= pay_end && pay_end - p >= 12u; p += 4u) {
			if (venice_jdiag231_r32_le(wmi + p) == rec_magic) {
				start = p;
				break;
			}
		}
	}
	if (start >= pay_end || start > 0xffffu) return 0u;
	return venice_jdiag231_feed_raw(ext, wmi, wmi_len, (uint16_t)start, rec_magic, max_iters);
}

#endif /* VENICE_FIG_JDIAG231_H */
