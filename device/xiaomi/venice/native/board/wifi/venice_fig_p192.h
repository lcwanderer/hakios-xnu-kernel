/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) v192 root-cause fix & targeted diagnostic helpers.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero libc/memcpy/memset, zero float, zero logging side effects. Zero
 * PMIC/VRM voltage rail mutations.
 *
 * Root-cause findings from live r1351..r1355 (ALL bt=3 + 89-tag cgobtnv20.b27):
 *   1. PINMON proves GPIO 155/156 (cnss_sw_ctrl_data_0/1) remained at 0x204
 *      (func=1, OE=1, out=0 while d0 io=0x1!) vs DTS mandate 0x000 (func=0,
 *      OE=0, NO_PULL) because wifi.c gated run_ops.d01_gpio_in behind debug
 *      boot-arg wifi_p141 & 4.
 *   2. wifi-v191 venice_fig_dp_setup_and_send still carried all 3 qca_cld3_fig_v2.ko
 *      BE DP RX bugs: (a) dw12=0 disables HAL_SRNG_PREFETCH_TIMER (8 ms),
 *      (b) sends rid=5/rtype=2 twice instead of DMAC refill (rid=5,rtype=2,pdev=0)
 *          + per-MAC link (rid=0,rtype=1,pdev=m+1,LOOP_CNT_DIS), and
 *      (c) 0x0c passes invalid htt_ring_id=5 (must be 0 = SW2RXDMA_BUF_RING),
 *          omits BIT(26) PKT_TLV_OFFSET_VALID, and zeroes dw3..dw5 filters.
 *   3. wifi-v191 P191-TM latched f1_base_ts from f=0 (0x0499ae60) instead of
 *      INITF f=1 (0x04d6ed28), shifting all FW timestamps by +209,050 us.
 *   4. True f=1-anchored timeline shows BMH fail (0x090f) at +106.45 ms,
 *      MAC0 channel_change (2412 MHz) at +153.56 ms, Soft Abort 1 (0x08db) at
 *      +196.07 ms, and wmi_ready at +222.0 ms (already rx_clr=68,192 us = 100%
 *      since +153.8 ms!). The constant ~3.3 ms dfree (3277..3336 us) occurs
 *      between wmi_ready (+222 ms) and pre_scan (+360 ms); pre_dp/post_dp
 *      STATS probes plus dt=215..450 ms FWLOG capture close that blind spot.
 *   5. Active-scan unstarted-STA self-peer guard (line#3262), ANTSW (-94)
 *      latch/grant gate, and RDDM/SYS_ERR MODEOFF bypass + L1SS quiesce.
 *
 * Opt-in boot-arg wifi_p192 (default 0, sanitized to 0x3f):
 *   bit 0 (0x01) VENICE_P192_OBS:
 *       f=1-anchored true-FW-timestamp observer (incl. 0x413d/0x08e7/0x44a0/
 *       0x8234/0x56e8) + pre_dp / post_dp intermediate WMI_REQUEST_STATS probes
 *       splitting wmi_ready -> pre_scan into 3 exact dfree segments.
 *   bit 1 (0x02) VENICE_P192_CNSS_PINS:
 *       Telemetry marker; stock DTS cnss_pins (d01_gpio_in=true,
 *       GPIO 155/156 0x204->0x000, restore_gpio18=true GPIO 18->0x004) are
 *       applied UNCONDITIONALLY in wifi-v192.
 *   bit 2 (0x04) VENICE_P192_DP_BE_FIX:
 *       Exact qca_cld3_fig_v2.ko 3-ring BE DP RX HTT topology + 8 ms prefetch
 *       timer + 0x0c rid=0/BIT(26)/dw2..dw5 + SMMU S1 PTE check + coherent ptrs.
 *   bit 3 (0x08) VENICE_P192_SAFE_PEER_OFF:
 *       Unstarted-STA self-peer guard + ANTSW (-94) latch/coex-grant gate +
 *       RDDM/SYS_ERR QMI MODEOFF bypass + L1SS quiesce predicate.
 *   bit 4 (0x10) VENICE_P192_DUMP_POST_F33:
 *       Captures up to 2 0x1d011 frames in dt=215..265 ms and dt=265..450 ms
 *       (covering wmi_ready -> dp_srng -> pre_scan) as bounded 40 B hex chunks.
 *   bit 5 (0x20) VENICE_P192_BT0_BTEN_LOW:
 *       When bt==0, allows p180 BT_EN (PMH0104 0x28d) LOW drive before WLAN_EN;
 *       no-op when bt!=0 (e.g. bt=3).
 */
#ifndef VENICE_FIG_P192_H
#define VENICE_FIG_P192_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P192_OBS                 (1u << 0) /* 0x01 */
#define VENICE_P192_CNSS_PINS           (1u << 1) /* 0x02 */
#define VENICE_P192_DP_BE_FIX           (1u << 2) /* 0x04 */
#define VENICE_P192_SAFE_PEER_OFF       (1u << 3) /* 0x08 */
#define VENICE_P192_DUMP_POST_F33       (1u << 4) /* 0x10 */
#define VENICE_P192_BT0_BTEN_LOW        (1u << 5) /* 0x20 */
#define VENICE_P192_MASK                0x3fu

/* Verified Data20.msc 0x100784cb msg IDs */
#define VENICE_P192_MSG_SOFT_ABORT      0x08dbu /* argc=1 (4 B) */
#define VENICE_P192_MSG_COEX_SYS_IND    0x08e7u /* argc=2 (8 B) */
#define VENICE_P192_MSG_BMH_FAIL        0x090fu /* argc=0 (0 B) */
#define VENICE_P192_MSG_MCI_PENDING     0x0954u /* argc=3 (12 B) */
#define VENICE_P192_MSG_MCI_VERQ        0x0958u /* argc=7 (28 B) */
#define VENICE_P192_MSG_MCI_WRESP       0x0959u /* argc=5 (20 B) */
#define VENICE_P192_MSG_MCI_DIS_GPM     0x095du /* argc=3 (12 B) */
#define VENICE_P192_MSG_COEX_WGHTS      0x413du /* argc=8 (32 B) */
#define VENICE_P192_MSG_RX_CHM_REG      0x44a0u /* argc=2 (8 B) */
#define VENICE_P192_MSG_WHAL_CCA        0x56e8u /* argc=6 (24 B) */
#define VENICE_P192_MSG_WAL_CCA         0x580eu /* argc=6 (24 B) */
#define VENICE_P192_MSG_SYSPM_TLMM      0x66b9u /* argc=1 (4 B) */
#define VENICE_P192_MSG_CTL_NOTFOUND    0x8234u /* argc=2 (8 B) */

/* Capture windows (us after true INITF f=1 base_ts) */
#define VENICE_P192_WIN0_MIN_US         215000u
#define VENICE_P192_WIN0_MAX_US         265000u
#define VENICE_P192_WIN1_MIN_US         265000u
#define VENICE_P192_WIN1_MAX_US         450000u
#define VENICE_P192_HEX_CAP             2u
#define VENICE_P192_HEX_MAX_BYTES       1500u
#define VENICE_P192_HEX_CHUNK_BYTES     40u
#define VENICE_P192_STATS_WAIT_US       35000ULL

/* BE DP RX layout within existing 256 KiB VENICE_FIG_DP_DMA_BYTES (0x40000) */
#define VENICE_P192_DP_OFF_HP_BUF2      0x00180u
#define VENICE_P192_DP_OFF_TP_BUF2      0x001c0u
#define VENICE_P192_DP_OFF_RXDMA_BUF2   0x01800u
#define VENICE_P192_DP_OFF_RXBUFS2      0x24000u

/* HTT H2T wire constants verified against qca_cld3_fig_v2.ko */
#define VENICE_P192_HTC_HDR_BYTES       8u
#define VENICE_P192_HTT_H2T_SRING_SETUP 0x0bu
#define VENICE_P192_HTT_H2T_RX_RING_CFG 0x0cu
#define VENICE_P192_HTT_SRING_BYTES     56u
#define VENICE_P192_HTT_RX_CFG_BYTES    120u
#define VENICE_P192_HTT_RTYPE_HW_TO_SW  0u
#define VENICE_P192_HTT_RTYPE_SW_TO_SW  1u
#define VENICE_P192_HTT_RTYPE_SW_TO_HW  2u
#define VENICE_P192_HTT_SRNG_NON_MON_SW 0u
#define VENICE_P192_HTT_SRNG_DMAC_BUF   5u
#define VENICE_P192_HTT_SRNG_RXDMA_DST  7u
#define VENICE_P192_HTT_RX_SEL_SW2RXDMA 0u
#define VENICE_P192_HTT_DW3_LOOP_DIS    (1u << 25)
#define VENICE_P192_HTT_DW3_FLAGS_MASK  0x3a000000u
#define VENICE_P192_HTT_DW12_PF_8MS     (1u << 21)
#define VENICE_P192_HTT_DST_BATCH       1u
#define VENICE_P192_HTT_DST_TIMER_US    500u
#define VENICE_P192_HTT_SEL_OFF_VALID   (1u << 26)
#define VENICE_P192_HTT_SEL_BSZ_VALID   (1u << 27)
#define VENICE_P192_HTT_SEL_MGMT_0_9    0x3fffffffu
#define VENICE_P192_HTT_SEL_MGMT_10_15  0x0003ffffu
#define VENICE_P192_HTT_SEL_CTRL_BAR    0x00007000u
#define VENICE_P192_HTT_SEL_DATA_MO     0x00000900u
#define VENICE_P192_HTT_SEL_DATA_ALL    0x00000fc0u
#define VENICE_P192_HTT_TLV_FLAGS_STOCK 0x0020400du
#define VENICE_P192_HTT_DW7_TLV_OFF     0x00000080u
#define VENICE_P192_HTT_DW8_MPDU_OFF    0x00480000u
#define VENICE_P192_HTT_DW11_WMASK_EN   0x00800000u
#define VENICE_P192_HTT_DW14_MPDU_WMASK 0x000007b8u
#define VENICE_P192_HTT_DW15_MSDU_WMASK 0x000155cau

/* SMMU Stage-1 leaf PTE checks */
#define VENICE_P192_PTE_TYPE_MASK       0x3ULL
#define VENICE_P192_PTE_TYPE_PAGE       0x3ULL
#define VENICE_P192_PTE_AP_RO           (1ULL << 7)
#define VENICE_P192_PTE_AF              (1ULL << 10)
#define VENICE_P192_PTE_OA_MASK         0x0000fffffffff000ULL

/* QMI / VDEV / RDDM / MHI constants */
#define VENICE_P192_QMI_ERR_NOT_SUP     94u
#define VENICE_P192_VDEV_TYPE_STA       2u
#define VENICE_P192_BHI_EXEC_RDDM       3u
#define VENICE_P192_MHI_SYSERR_MASK     0xff00u
#define VENICE_P192_MHI_SYSERR_VAL      0xff00u

/* Bounded <= 148 B log format strings */
#define VENICE_P192_LOG_MAX_BYTES       148u
#define VENICE_P192_LOG_FMT \
	"VENICE-WIFI6-P192: mask=0x%x obs=%u pins=%u dp=%u safe=%u df33=%u bt0=%u\n"
#define VENICE_P192_TM_FMT \
	"VENICE-WIFI6-P192-TM: f1=0x%x bmh=%u/%u tl=%u/%x/%u sa=%u/%u cc=%u/%u\n"
#define VENICE_P192_WRS_FMT \
	"VENICE-WIFI6-P192-WRS: wr=%u/%u pdp=%u/%u odp=%u/%u ps=%u/%u\n"
#define VENICE_P192_WRS2_FMT \
	"VENICE-WIFI6-P192-WRS2: ms=%u/%u/%u/%u df=%u/%u/%u dc=%u/%u/%u\n"
#define VENICE_P192_SW_FMT \
	"VENICE-WIFI6-P192-SW: sw3=%u si=%u/%u rxcm=0x%x ctl=%u wc=%u/%u wh=%u/%u\n"
#define VENICE_P192_PINS_FMT \
	"VENICE-WIFI6-P192-PINS: app=%u d0=%x>%x d1=%x>%x g18=%x>%x\n"
#define VENICE_P192_DP_FMT \
	"VENICE-WIFI6-P192-DP: fix=1 ok=%u/%u macs=%u rc=%d/%d sel=0 pf=8ms pte=%u\n"
#define VENICE_P192_DPRX_FMT \
	"VENICE-WIFI6-P192-DPRX: d=%u/%u b0=%u b1=%u b2=%u rdy=%u c=%u/%u/%u\n"
#define VENICE_P192_HEX_FMT \
	"VENICE-WIFI6-P192-HEX: w=%u f=%u dt=%u off=%u len=%u wlen=%u hex=%s\n"

struct venice_p192_obs {
	bool     have_f1_base;
	uint32_t f1_base_ts;
	uint8_t  win_cap_mask; /* bit0=win0, bit1=win1 */
	uint32_t bmh_cnt, bmh_us;
	uint32_t tlmm_cnt, tlmm_last, tlmm_us;
	uint32_t sa_cnt, sa_us;
	uint32_t cca_cnt, cca_us;
	uint32_t sw_cnt, sw3_last;
	uint32_t si_cnt, si_last_type;
	uint32_t rxcm_last;
	uint32_t ctl_nf_cnt;
	uint32_t wc_cnt, wc_usec;
	uint32_t wh_cnt, wh_usec;
	uint32_t mci_q, mci_wr, mci_dis, mci_pend;
	/* Sub-phase w_ms and rx_clear/cycle: wr -> pre_dp -> post_dp -> pre_scan */
	uint32_t wr_ms, pdp_ms, odp_ms, ps_ms;
	uint32_t wr_clr, wr_cyc;
	uint32_t pdp_clr, pdp_cyc;
	uint32_t odp_clr, odp_cyc;
	uint32_t ps_clr, ps_cyc;
	uint32_t bad_len;
};

struct venice_p192_sring_cfg {
	uint8_t  htc_ep;
	uint8_t  target_pdev_id;
	uint8_t  htt_ring_type;
	uint8_t  htt_ring_id;
	uint64_t ring_base_iova;
	uint64_t hp_shadow_iova;
	uint64_t tp_shadow_iova;
	uint32_t num_entries;
	uint32_t entry_bytes;
	uint32_t dw3_flags;
	uint16_t intr_batch_thres;
	uint16_t intr_timer_us;
	uint16_t low_threshold_entries;
	bool     enable_prefetch_timer;
};

struct venice_p192_dp_ptrs {
	uint32_t dst_hp, dst_tp;
	uint32_t b0_tp, b1_tp, b2_tp;
	uint32_t dst_ready;
	uint32_t b0_cons, b1_cons, b2_cons;
};

struct venice_p192_antsw_state {
	bool     probed;
	bool     unsupported;
	bool     coex_grant_valid;
	uint64_t coex_grant;
	uint64_t last_req_antenna;
};

static inline uint32_t venice_p192_sanitize(uint32_t raw) { return raw & VENICE_P192_MASK; }
static inline bool venice_p192_obs_en(uint32_t raw) { return (venice_p192_sanitize(raw) & VENICE_P192_OBS) != 0u; }
static inline bool venice_p192_cnss_pins_en(uint32_t raw) { return (venice_p192_sanitize(raw) & VENICE_P192_CNSS_PINS) != 0u; }
static inline bool venice_p192_dp_fix_en(uint32_t raw) { return (venice_p192_sanitize(raw) & VENICE_P192_DP_BE_FIX) != 0u; }
static inline bool venice_p192_safe_peer_off_en(uint32_t raw) { return (venice_p192_sanitize(raw) & VENICE_P192_SAFE_PEER_OFF) != 0u; }
static inline bool venice_p192_dump_post_f33_en(uint32_t raw) { return (venice_p192_sanitize(raw) & VENICE_P192_DUMP_POST_F33) != 0u; }
static inline bool venice_p192_bt0_bten_low_en(uint32_t raw) { return (venice_p192_sanitize(raw) & VENICE_P192_BT0_BTEN_LOW) != 0u; }

static inline void
venice_p192_zero_bytes(uint8_t *p, uint32_t n)
{
	if (!p) return;
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline uint16_t
venice_p192_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p192_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p192_w16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void
venice_p192_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Fix vs v191: explicitly anchor to true INITF f=1 base_ts (never f=0!). */
static inline void
venice_p192_obs_set_f1_base(struct venice_p192_obs *o, uint32_t f1_base_ts)
{
	if (!o || o->have_f1_base || f1_base_ts == 0u) return;
	o->have_f1_base = true;
	o->f1_base_ts = f1_base_ts;
}

static inline uint32_t
venice_p192_fw_dt_us(const struct venice_p192_obs *o, uint32_t frame_base_ts, uint32_t rec_ts)
{
	if (!o || !o->have_f1_base || frame_base_ts == 0u) return 0u;
	uint32_t abs_ts = frame_base_ts + rec_ts;
	uint32_t diff = abs_ts - o->f1_base_ts;
	return (uint32_t)(((uint64_t)diff * 10ULL) / 192ULL);
}

/* Return capture window index (0 or 1), or -1 if outside/already captured. */
static inline int
venice_p192_pick_dump_win(struct venice_p192_obs *o, uint32_t frame_base_ts)
{
	if (!o || !o->have_f1_base || frame_base_ts == 0u) return -1;
	uint32_t dt_us = venice_p192_fw_dt_us(o, frame_base_ts, 0u);
	if ((o->win_cap_mask & 1u) == 0u &&
	    dt_us >= VENICE_P192_WIN0_MIN_US && dt_us < VENICE_P192_WIN0_MAX_US) {
		o->win_cap_mask |= 1u;
		return 0;
	}
	if ((o->win_cap_mask & 2u) == 0u &&
	    dt_us >= VENICE_P192_WIN1_MIN_US && dt_us <= VENICE_P192_WIN1_MAX_US) {
		o->win_cap_mask |= 2u;
		return 1;
	}
	return -1;
}

static inline void
venice_p192_seg_delta(uint32_t c0, uint32_t y0, uint32_t c1, uint32_t y1,
    uint32_t *out_dfree, uint32_t *out_dcyc)
{
	uint32_t df = 0u, dc = 0u;
	if (y1 > y0 && c1 >= c0) {
		dc = y1 - y0;
		uint32_t dr = c1 - c0;
		if (dc >= dr) df = dc - dr;
	}
	if (out_dfree) *out_dfree = df;
	if (out_dcyc) *out_dcyc = dc;
}

static inline void
venice_p192_obs_record(struct venice_p192_obs *o, uint16_t id,
    const uint8_t *args, uint8_t len, uint32_t frame_base_ts, uint32_t rec_ts)
{
	if (!o) return;
	uint32_t dt_us = venice_p192_fw_dt_us(o, frame_base_ts, rec_ts);
#define P192_LEN(n) do { if (len != (uint8_t)((n) * 4u) || ((n) > 0u && !args)) { o->bad_len++; return; } } while (0)
#define P192_ARG(i) venice_p192_r32_le(args + (uint32_t)(i) * 4u)
	switch (id) {
	case VENICE_P192_MSG_BMH_FAIL:
		P192_LEN(0);
		if (o->bmh_cnt == 0u) o->bmh_us = dt_us;
		o->bmh_cnt++;
		break;
	case VENICE_P192_MSG_SYSPM_TLMM:
		P192_LEN(1);
		if (o->tlmm_cnt == 0u) o->tlmm_us = dt_us;
		o->tlmm_last = P192_ARG(0);
		o->tlmm_cnt++;
		break;
	case VENICE_P192_MSG_SOFT_ABORT:
		P192_LEN(1);
		if (o->sa_cnt == 0u) o->sa_us = dt_us;
		o->sa_cnt++;
		break;
	case VENICE_P192_MSG_COEX_SYS_IND:
		P192_LEN(2);
		o->si_last_type = P192_ARG(0);
		o->si_cnt++;
		break;
	case VENICE_P192_MSG_MCI_VERQ:
		P192_LEN(7);
		o->mci_q++;
		break;
	case VENICE_P192_MSG_MCI_WRESP:
		P192_LEN(5);
		o->mci_wr++;
		break;
	case VENICE_P192_MSG_MCI_DIS_GPM:
		P192_LEN(3);
		o->mci_dis++;
		break;
	case VENICE_P192_MSG_MCI_PENDING:
		P192_LEN(3);
		o->mci_pend++;
		break;
	case VENICE_P192_MSG_COEX_WGHTS:
		P192_LEN(8);
		o->sw3_last = P192_ARG(1);
		o->sw_cnt++;
		break;
	case VENICE_P192_MSG_RX_CHM_REG:
		P192_LEN(2);
		o->rxcm_last = P192_ARG(1);
		break;
	case VENICE_P192_MSG_WHAL_CCA:
		P192_LEN(6);
		o->wh_usec = P192_ARG(5);
		o->wh_cnt++;
		break;
	case VENICE_P192_MSG_WAL_CCA:
		P192_LEN(6);
		if (o->cca_cnt == 0u) o->cca_us = dt_us;
		o->wc_usec = P192_ARG(3);
		o->cca_cnt++;
		o->wc_cnt++;
		break;
	case VENICE_P192_MSG_CTL_NOTFOUND:
		P192_LEN(2);
		o->ctl_nf_cnt++;
		break;
	default:
		break;
	}
#undef P192_ARG
#undef P192_LEN
}

static inline uint32_t
venice_p192_obs_parse_frame(struct venice_p192_obs *o, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t frame_base_ts,
    uint32_t rec_magic, uint32_t max_iters)
{
	if (!o || !wmi || wmi_len < 8u || start_off >= wmi_len) return 0u;
	uint16_t tlv_len = venice_p192_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u; iter < max_iters && off <= pay_end && pay_end - off >= 12u; iter++) {
		if (venice_p192_r32_le(wmi + off) == rec_magic) {
			uint32_t rec_ts = venice_p192_r32_le(wmi + off + 4u);
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_p192_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) break;
			venice_p192_obs_record(o, msg_id, wmi + off + 12u, plen, frame_base_ts, rec_ts);
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_p192_r32_le(wmi + off) != rec_magic &&
			    venice_p192_r32_le(wmi + off + pad) == rec_magic) {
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

static inline uint16_t
venice_p192_htt_pack_sring_setup_be(uint8_t *out, uint16_t cap,
    const struct venice_p192_sring_cfg *cfg)
{
	const uint16_t tot = (uint16_t)(VENICE_P192_HTC_HDR_BYTES + VENICE_P192_HTT_SRING_BYTES);
	if (!out || !cfg || cap < tot || cfg->entry_bytes < 4u || (cfg->entry_bytes & 3u) != 0u) return 0u;
	venice_p192_zero_bytes(out, tot);
	out[0] = cfg->htc_ep;
	venice_p192_w16_le(out + 2u, VENICE_P192_HTT_SRING_BYTES);
	uint8_t *m = out + VENICE_P192_HTC_HDR_BYTES;
	uint32_t esz_dw = cfg->entry_bytes >> 2;
	uint32_t ring_words = cfg->num_entries * esz_dw;
	uint32_t dw0 = VENICE_P192_HTT_H2T_SRING_SETUP |
	    ((uint32_t)cfg->target_pdev_id << 8) |
	    ((uint32_t)cfg->htt_ring_id << 16) |
	    (((uint32_t)cfg->htt_ring_type & 0x3u) << 24);
	uint32_t dw3 = (ring_words & 0xffffu) | ((esz_dw & 0xffu) << 16) |
	    (cfg->dw3_flags & VENICE_P192_HTT_DW3_FLAGS_MASK);
	uint32_t batch_words = ((uint32_t)cfg->intr_batch_thres * esz_dw) & 0x1fffu;
	uint32_t timer_ticks = ((uint32_t)cfg->intr_timer_us >> 3) & 0xffffu;
	uint32_t dw11 = (batch_words << 19) | timer_ticks;
	uint32_t low_words = ((uint32_t)cfg->low_threshold_entries * esz_dw) & 0xffffu;
	uint32_t dw12 = low_words | (cfg->enable_prefetch_timer ? VENICE_P192_HTT_DW12_PF_8MS : 0u);
	venice_p192_w32_le(m + 0x00u, dw0);
	venice_p192_w32_le(m + 0x04u, (uint32_t)(cfg->ring_base_iova & 0xffffffffULL));
	venice_p192_w32_le(m + 0x08u, (uint32_t)(cfg->ring_base_iova >> 32));
	venice_p192_w32_le(m + 0x0cu, dw3);
	venice_p192_w32_le(m + 0x10u, (uint32_t)(cfg->hp_shadow_iova & 0xffffffffULL));
	venice_p192_w32_le(m + 0x14u, (uint32_t)(cfg->hp_shadow_iova >> 32));
	venice_p192_w32_le(m + 0x18u, (uint32_t)(cfg->tp_shadow_iova & 0xffffffffULL));
	venice_p192_w32_le(m + 0x1cu, (uint32_t)(cfg->tp_shadow_iova >> 32));
	venice_p192_w32_le(m + 0x2cu, dw11);
	venice_p192_w32_le(m + 0x30u, dw12);
	return tot;
}

static inline void
venice_p192_fill_dmac_refill_cfg(struct venice_p192_sring_cfg *cfg,
    uint8_t ep, uint64_t ring, uint64_t hp, uint64_t tp, uint32_t nent)
{
	if (!cfg) return;
	venice_p192_zero_bytes((uint8_t *)cfg, (uint32_t)sizeof(*cfg));
	cfg->htc_ep = ep;
	cfg->target_pdev_id = 0u;
	cfg->htt_ring_type = VENICE_P192_HTT_RTYPE_SW_TO_HW;
	cfg->htt_ring_id = VENICE_P192_HTT_SRNG_DMAC_BUF;
	cfg->ring_base_iova = ring;
	cfg->hp_shadow_iova = hp;
	cfg->tp_shadow_iova = tp;
	cfg->num_entries = nent;
	cfg->entry_bytes = 8u;
	cfg->low_threshold_entries = (uint16_t)(nent >= 4u ? (nent / 4u) : 1u);
	cfg->enable_prefetch_timer = true;
}

static inline void
venice_p192_fill_per_mac_buf_cfg(struct venice_p192_sring_cfg *cfg,
    uint8_t ep, uint8_t mac_id, uint64_t ring, uint64_t hp, uint64_t tp, uint32_t nent)
{
	if (!cfg) return;
	venice_p192_zero_bytes((uint8_t *)cfg, (uint32_t)sizeof(*cfg));
	cfg->htc_ep = ep;
	cfg->target_pdev_id = (uint8_t)(mac_id + 1u);
	cfg->htt_ring_type = VENICE_P192_HTT_RTYPE_SW_TO_SW;
	cfg->htt_ring_id = VENICE_P192_HTT_SRNG_NON_MON_SW;
	cfg->ring_base_iova = ring;
	cfg->hp_shadow_iova = hp;
	cfg->tp_shadow_iova = tp;
	cfg->num_entries = nent;
	cfg->entry_bytes = 8u;
	cfg->dw3_flags = VENICE_P192_HTT_DW3_LOOP_DIS;
	cfg->low_threshold_entries = (uint16_t)(nent >= 4u ? (nent / 4u) : 1u);
	cfg->enable_prefetch_timer = true;
}

static inline void
venice_p192_fill_rxdma_dst_cfg(struct venice_p192_sring_cfg *cfg,
    uint8_t ep, uint8_t mac_id, uint64_t ring, uint64_t hp, uint64_t tp, uint32_t nent)
{
	if (!cfg) return;
	venice_p192_zero_bytes((uint8_t *)cfg, (uint32_t)sizeof(*cfg));
	cfg->htc_ep = ep;
	cfg->target_pdev_id = (uint8_t)(mac_id + 1u);
	cfg->htt_ring_type = VENICE_P192_HTT_RTYPE_HW_TO_SW;
	cfg->htt_ring_id = VENICE_P192_HTT_SRNG_RXDMA_DST;
	cfg->ring_base_iova = ring;
	cfg->hp_shadow_iova = hp;
	cfg->tp_shadow_iova = tp;
	cfg->num_entries = nent;
	cfg->entry_bytes = 48u;
	cfg->intr_batch_thres = VENICE_P192_HTT_DST_BATCH;
	cfg->intr_timer_us = VENICE_P192_HTT_DST_TIMER_US;
	cfg->enable_prefetch_timer = false;
}

static inline uint32_t
venice_p192_encode_rx_tlv_dw6(uint32_t host_flags)
{
	return (host_flags & 0x3fu) | (((host_flags >> 6) & 0x7fu) << 7) | ((host_flags >> 7) & 0x40u);
}

static inline uint16_t
venice_p192_htt_pack_rx_ring_sel_cfg_be(uint8_t *out, uint16_t cap,
    uint8_t ep, uint8_t mac_id, uint16_t rx_buf_size, bool pass_all)
{
	const uint16_t tot = (uint16_t)(VENICE_P192_HTC_HDR_BYTES + VENICE_P192_HTT_RX_CFG_BYTES);
	if (!out || cap < tot) return 0u;
	venice_p192_zero_bytes(out, tot);
	out[0] = ep;
	venice_p192_w16_le(out + 2u, VENICE_P192_HTT_RX_CFG_BYTES);
	uint8_t *m = out + VENICE_P192_HTC_HDR_BYTES;
	uint32_t dw0 = VENICE_P192_HTT_H2T_RX_RING_CFG |
	    ((uint32_t)(mac_id + 1u) << 8) |
	    ((uint32_t)VENICE_P192_HTT_RX_SEL_SW2RXDMA << 16) |
	    VENICE_P192_HTT_SEL_OFF_VALID |
	    VENICE_P192_HTT_SEL_BSZ_VALID;
	venice_p192_w32_le(m + 0x00u, dw0);
	venice_p192_w32_le(m + 0x04u, (uint32_t)rx_buf_size);
	venice_p192_w32_le(m + 0x08u, VENICE_P192_HTT_SEL_MGMT_0_9);
	venice_p192_w32_le(m + 0x0cu, VENICE_P192_HTT_SEL_MGMT_10_15);
	venice_p192_w32_le(m + 0x10u, VENICE_P192_HTT_SEL_CTRL_BAR);
	venice_p192_w32_le(m + 0x14u, pass_all ? VENICE_P192_HTT_SEL_DATA_ALL : VENICE_P192_HTT_SEL_DATA_MO);
	venice_p192_w32_le(m + 0x18u, venice_p192_encode_rx_tlv_dw6(VENICE_P192_HTT_TLV_FLAGS_STOCK));
	venice_p192_w32_le(m + 0x1cu, VENICE_P192_HTT_DW7_TLV_OFF);
	venice_p192_w32_le(m + 0x20u, VENICE_P192_HTT_DW8_MPDU_OFF);
	venice_p192_w32_le(m + 0x2cu, VENICE_P192_HTT_DW11_WMASK_EN);
	venice_p192_w32_le(m + 0x38u, VENICE_P192_HTT_DW14_MPDU_WMASK);
	venice_p192_w32_le(m + 0x3cu, VENICE_P192_HTT_DW15_MSDU_WMASK);
	return tot;
}

static inline bool
venice_p192_validate_dp_pte(uint64_t pte, uint64_t expected_pa, uint64_t granule)
{
	if (granule != 0x1000ULL && granule != 0x4000ULL) return false;
	uint64_t oa_mask = VENICE_P192_PTE_OA_MASK & ~(granule - 1ULL);
	if ((pte & VENICE_P192_PTE_TYPE_MASK) != VENICE_P192_PTE_TYPE_PAGE) return false;
	if ((pte & VENICE_P192_PTE_AF) == 0ULL) return false;
	if ((pte & VENICE_P192_PTE_AP_RO) != 0ULL) return false;
	return expected_pa != 0ULL && (pte & oa_mask) == (expected_pa & oa_mask);
}

static inline void
venice_p192_read_dp_ptrs(const uint8_t *dma_va, uint32_t dma_sz,
    uint32_t dst_nent, uint32_t dst_esz, uint32_t buf_nent, uint32_t buf_esz,
    struct venice_p192_dp_ptrs *out)
{
	if (!out) return;
	venice_p192_zero_bytes((uint8_t *)out, (uint32_t)sizeof(*out));
	if (!dma_va || dma_sz < 0x200u || dst_esz < 4u || buf_esz < 4u) return;
	out->b0_tp = venice_p192_r32_le(dma_va + 0x00040u);
	out->dst_hp = venice_p192_r32_le(dma_va + 0x00080u);
	out->dst_tp = venice_p192_r32_le(dma_va + 0x000c0u);
	out->b1_tp = venice_p192_r32_le(dma_va + 0x00140u);
	out->b2_tp = venice_p192_r32_le(dma_va + 0x001c0u);
	uint32_t dst_dw = dst_esz >> 2;
	uint32_t dst_ring = dst_nent * dst_dw;
	if (dst_ring != 0u && out->dst_hp < dst_ring && out->dst_tp < dst_ring) {
		uint32_t delta = (out->dst_hp >= out->dst_tp)
		    ? (out->dst_hp - out->dst_tp)
		    : ((dst_ring - out->dst_tp) + out->dst_hp);
		out->dst_ready = delta / dst_dw;
	}
	uint32_t buf_dw = buf_esz >> 2;
	uint32_t buf_ring = buf_nent * buf_dw;
	if (buf_ring != 0u) {
		if (out->b0_tp < buf_ring) out->b0_cons = out->b0_tp / buf_dw;
		if (out->b1_tp < buf_ring) out->b1_cons = out->b1_tp / buf_dw;
		if (out->b2_tp < buf_ring) out->b2_cons = out->b2_tp / buf_dw;
	}
}

static inline bool
venice_p192_should_create_self_peer(bool cfg_want_peer, uint32_t vdev_type, bool vdev_started)
{
	if (!cfg_want_peer) return false;
	if (vdev_type == VENICE_P192_VDEV_TYPE_STA && !vdev_started) return false;
	return true;
}

static inline bool
venice_p192_antsw_decide(struct venice_p192_antsw_state *st,
    int asw_rc, uint16_t qmi_result, uint16_t qmi_error,
    bool antenna_valid, uint64_t antenna, uint64_t *out_grant)
{
	if (out_grant) *out_grant = 0ULL;
	if (!st || st->unsupported) return false;
	st->probed = true;
	if (asw_rc == -(int)VENICE_P192_QMI_ERR_NOT_SUP ||
	    (qmi_result != 0u && qmi_error == VENICE_P192_QMI_ERR_NOT_SUP)) {
		st->unsupported = true;
		return false;
	}
	if (asw_rc == 0 && qmi_result == 0u && qmi_error == 0u) {
		st->last_req_antenna = antenna_valid ? antenna : 0ULL;
		if (st->coex_grant_valid) {
			if (out_grant) *out_grant = st->coex_grant;
			return true;
		}
	}
	return false;
}

static inline bool
venice_p192_can_send_qmi_mode_off(bool mission_ok, bool handle_open,
    bool defer_stopping, bool qrtr_syserr, bool qrtr_stopping,
    bool bar_lost, bool ep_lost, uint32_t bhi_exec, uint32_t mhi_status)
{
	if (!mission_ok || !handle_open || defer_stopping || qrtr_syserr || qrtr_stopping || bar_lost || ep_lost) {
		return false;
	}
	if (bhi_exec == VENICE_P192_BHI_EXEC_RDDM || bhi_exec == 0xffffffffu) return false;
	if (mhi_status == 0xffffffffu || (mhi_status & VENICE_P192_MHI_SYSERR_MASK) == VENICE_P192_MHI_SYSERR_VAL) {
		return false;
	}
	return true;
}

static inline bool
venice_p192_bt0_should_bten_low(uint32_t raw_p192, uint32_t bt_bootarg)
{
	return venice_p192_bt0_bten_low_en(raw_p192) && (bt_bootarg == 0u);
}

#endif /* VENICE_FIG_P192_H */
