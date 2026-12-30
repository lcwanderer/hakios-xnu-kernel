/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) v193 DP/RXDMA/MGMT-RX root-cause fixes & targeted observers.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero libc/memcpy/memset, zero float, zero logging side effects. Zero
 * PMIC/VRM voltage rail mutations.
 *
 * Disassembly-verified root causes in wifi-v192 vs qca_cld3_fig_v2.ko &
 * live r1359/r1360/r1361 (v449, real OTA RX active: rx_fc=99k..297,843 us,
 * r1360 my_rx_cc=20,233, yet ap=0, DPRX=0, CE2MG m=0, MEM-POST seg=8 nz=99):
 *   1. HTT_H2T_SRING_SETUP (0x0b) dw11 (+0x2c) fields were SWAPPED in v192:
 *        ko (htt_srng_setup 0x3d8cfc..0x3d8d2c):
 *          dw11 = (batch_words & 0x7fffu) | (timer_ticks << 16) -> 0x003e000c
 *        v192 (venice_fig_p192.h:447):
 *          dw11 = (batch_words << 19) | timer_ticks             -> 0x0060003e
 *   2. HTT_H2T_RX_RING_SELECTION_CFG (0x0c) dw2..dw5 in v192 sent
 *        dw2=0x3fffffff, dw3=0x0003ffff, dw4=0x00007000, dw5=0x00000fc0
 *      steering all 16 mgmt subtypes (incl. Beacon & ProbeResp) away from FW's
 *      WMI_MGMT_RX_EVENTID (0x7001) path onto an unconsumed SW2RXDMA path.
 *      Stock qca_cld3_fig_v2.ko:dp_rxdma_ring_sel_cfg_be (0x3d2474..0x3d24a0)
 *      -> htt_h2t_rx_ring_cfg (0x3d94b0..0x3d9d38) emits:
 *        flag_bit0=0: dw2=0, dw3=0, dw4=0x01000000, dw5=0x00200000, dw6=0x0d
 *        flag_bit0=1: dw2=0, dw3=0, dw4=0x01000000, dw5=0x00240000, dw6=0x0d
 *        dw7=0x80, dw8=0x00480000, dw11=0x00800000, dw14=0x7b8, dw15=0x155ca
 *   3. wifi.c venice_fig_dp_setup_and_send passed mac_id=1 for BOTH BUF1 (0xb9)
 *      and BUF2 (0xcb), causing cookie collision (0x10001..0x10020 on both
 *      rings) and omitting RXBUFS2 (+0x24000) used2 scan from RXPOOL.
 *
 * Opt-in boot-arg wifi_p193 (default 0, sanitized to 0x7f):
 *   bit 0 (0x01) VENICE_P193_OBS:
 *       Data20.msc observer for SRNG setup, consumer empty counters, RXDMA/REO
 *       errors, mgmt drops, ucode RX/TX counters, rx_filter + P193-WIRE/DP/RXPOOL.
 *   bit 1 (0x02) VENICE_P193_DW11_FIX:
 *       Exact ko dw11 = (batch_words & 0x7fffu) | (timer_ticks << 16).
 *   bit 2 (0x04) VENICE_P193_STOCK_RX_SEL:
 *       Exact ko dp_rxdma_ring_sel_cfg_be -> htt_h2t_rx_ring_cfg 0x0c payload.
 *   bit 3 (0x08) VENICE_P193_SKIP_DP_SRNG:
 *       Skips 0x0b/0x0c entirely (A/B isolating DP SRNG vs FW WMI_MGMT_RX).
 *   bit 4 (0x10) VENICE_P193_BUF_RING_FIX:
 *       Unique BUF0/BUF1/BUF2 cookie tags (ring_idx 0/1/2 in bits [17:16]),
 *       RXBUFS2 (+0x24000) used2 scan, and 0x1000..0x1a00 flush before HP kick.
 *   bit 5 (0x20) VENICE_P193_HEX_DUMP:
 *       Captures up to 2 0x1d011 frames (32 B chunks, <= 148 B lines):
 *         win 0: SRNG setup msgs (0x5950/0x5951/0x5b57/0x5b5d) or dt=250..360ms
 *         win 1: RX err/empty/drop/ucode msgs or dt=800..1500ms fallback
 *   bit 6 (0x40) VENICE_P193_SKIP_RX_SEL:
 *       Sends 0x0b rings while skipping 0x0c (A/B isolating 0x0b vs 0x0c).
 */
#ifndef VENICE_FIG_P193_H
#define VENICE_FIG_P193_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P193_OBS                 (1u << 0) /* 0x01 */
#define VENICE_P193_DW11_FIX            (1u << 1) /* 0x02 */
#define VENICE_P193_STOCK_RX_SEL        (1u << 2) /* 0x04 */
#define VENICE_P193_SKIP_DP_SRNG        (1u << 3) /* 0x08 */
#define VENICE_P193_BUF_RING_FIX        (1u << 4) /* 0x10 */
#define VENICE_P193_HEX_DUMP            (1u << 5) /* 0x20 */
#define VENICE_P193_SKIP_RX_SEL         (1u << 6) /* 0x40 */
#define VENICE_P193_MASK                0x7fu

/* Verified Data20.msc (0x100784cb) msg IDs */
#define VENICE_P193_MSG_RX_SRC_SETUP    0x5950u /* iii  (12 B) */
#define VENICE_P193_MSG_RX_DST_SETUP    0x5951u /* iii  (12 B) */
#define VENICE_P193_MSG_HTT_SRNG_SETUP  0x5b57u /* iiiiii (24 B) */
#define VENICE_P193_MSG_HTT_SRNG_DONE   0x5b5du /* i    (4 B) */
#define VENICE_P193_MSG_HP_TP_LOG       0x5a77u /* IIII (16 B) */
#define VENICE_P193_MSG_FW2RXDMA_EMPTY  0x09ccu /* II   (8 B) */
#define VENICE_P193_MSG_CONS_EMPTY1     0x66dbu /* IIIIII (24 B) */
#define VENICE_P193_MSG_CONS_EMPTY2     0x66dcu /* IIIII  (20 B) */
#define VENICE_P193_MSG_RX_ERR_DBG      0x5970u /* IIII (16 B) */
#define VENICE_P193_MSG_MGMT_HOST_INT   0x5c5au /* iiiii (20 B) */
#define VENICE_P193_MSG_MGMT_FW_INT     0x5c5bu /* iiiii (20 B) */
#define VENICE_P193_MSG_MGMT_FW_FLUSH   0x5c5cu /* iiiii (20 B) */
#define VENICE_P193_MSG_MGMT_REO_ERR    0x5c5du /* iiiii (20 B) */
#define VENICE_P193_MSG_RXDMA_ERR_CODE  0x5c8bu /* IIIIII (24 B) */
#define VENICE_P193_MSG_MGMT_DROP_PEER  0x6aefu /* IIi  (12 B) */
#define VENICE_P193_MSG_BCN_RECV_FAIL   0x0132u /* iiiiii (24 B) */
#define VENICE_P193_MSG_SCAN_BCN_RECV1  0x0115u /* iIi  (12 B) */
#define VENICE_P193_MSG_SCAN_BCN_RECV2  0x0116u /* iIii (16 B) */
#define VENICE_P193_MSG_UCODE_RX        0x5810u /* iIIIIIIII (36 B) */
#define VENICE_P193_MSG_UCODE_TX        0x5811u /* iIIIIIII  (32 B) */
#define VENICE_P193_MSG_RX_FILTER_PWR   0x0894u /* iI   (8 B) */
#define VENICE_P193_MSG_RX_FILTER_CFG   0x09cdu /* iIII (16 B) */
#define VENICE_P193_MSG_RX_FILTER_TS1   0x564eu /* iiI  (12 B) */
#define VENICE_P193_MSG_RX_FILTER_TS2   0x564fu /* I    (4 B) */
#define VENICE_P193_MSG_VDEV_RX_FILTER  0x6d81u /* I    (4 B) */

/* Capture windows (us after true INITF f=1 base_ts) */
#define VENICE_P193_WIN0_FB_MIN_US      250000u
#define VENICE_P193_WIN0_FB_MAX_US      360000u
#define VENICE_P193_WIN1_FB_MIN_US      800000u
#define VENICE_P193_WIN1_FB_MAX_US      1500000u
#define VENICE_P193_HEX_CAP             2u
#define VENICE_P193_HEX_MAX_BYTES       1500u
#define VENICE_P193_HEX_CHUNK_BYTES     32u

/* Layout inside 256 KiB VENICE_FIG_DP_DMA_BYTES (matches v192/dp.h) */
#define VENICE_P193_DP_OFF_RXDMA_BUF0   0x01000u
#define VENICE_P193_DP_OFF_RXDMA_BUF1   0x01400u
#define VENICE_P193_DP_OFF_RXDMA_BUF2   0x01800u
#define VENICE_P193_DP_OFF_HP_BUF0      0x00000u
#define VENICE_P193_DP_OFF_HP_BUF1      0x00100u
#define VENICE_P193_DP_OFF_HP_BUF2      0x00180u
#define VENICE_P193_DP_OFF_RXBUFS0      0x04000u
#define VENICE_P193_DP_OFF_RXBUFS1      0x14000u
#define VENICE_P193_DP_OFF_RXBUFS2      0x24000u
#define VENICE_P193_DP_FLUSH_RING_OFF   0x01000u
#define VENICE_P193_DP_FLUSH_RING_SZ    0x00a00u /* covers BUF0/BUF1/BUF2 descriptors */
#define VENICE_P193_DP_RXBUF_COUNT      32u
#define VENICE_P193_DP_RXBUF_SIZE       2048u
#define VENICE_P193_DP_RXDMA_BUF_ESZ    8u

/* HTT H2T wire constants verified against qca_cld3_fig_v2.ko */
#define VENICE_P193_HTC_HDR_BYTES       8u
#define VENICE_P193_HTT_H2T_SRING_SETUP 0x0bu
#define VENICE_P193_HTT_H2T_RX_RING_CFG 0x0cu
#define VENICE_P193_HTT_SRING_BYTES     56u
#define VENICE_P193_HTT_RX_CFG_BYTES    120u
#define VENICE_P193_HTT_DW3_FLAGS_MASK  0x3a000000u
#define VENICE_P193_HTT_DW12_PF_8MS     (1u << 21)
#define VENICE_P193_HTT_RX_SEL_SW2RXDMA 0u
#define VENICE_P193_HTT_SEL_OFF_VALID   (1u << 26)
#define VENICE_P193_HTT_SEL_BSZ_VALID   (1u << 27)
#define VENICE_P193_HTT_TLV_FLAGS_STOCK 0x0020400du
#define VENICE_P193_HTT_STOCK_DW2       0x00000000u
#define VENICE_P193_HTT_STOCK_DW3       0x00000000u
#define VENICE_P193_HTT_STOCK_DW4       0x01000000u
#define VENICE_P193_HTT_STOCK_DW5_B0_0  0x00200000u
#define VENICE_P193_HTT_STOCK_DW5_B0_1  0x00240000u
#define VENICE_P193_HTT_V192_DW2        0x3fffffffu
#define VENICE_P193_HTT_V192_DW3        0x0003ffffu
#define VENICE_P193_HTT_V192_DW4        0x00007000u
#define VENICE_P193_HTT_V192_DW5_MO     0x00000900u
#define VENICE_P193_HTT_V192_DW5_ALL    0x00000fc0u
#define VENICE_P193_HTT_DW7_TLV_OFF     0x00000080u
#define VENICE_P193_HTT_DW8_MPDU_OFF    0x00480000u
#define VENICE_P193_HTT_DW11_WMASK_EN   0x00800000u
#define VENICE_P193_HTT_DW14_MPDU_WMASK 0x000007b8u
#define VENICE_P193_HTT_DW15_MSDU_WMASK 0x000155cau

/* Bounded <= 148 B log format strings (all verified worst-case in test_p193.c) */
#define VENICE_P193_LOG_MAX_BYTES       148u
#define VENICE_P193_LOG_FMT \
	"VENICE-WIFI6-P193: m=0x%x o=%u d11=%u rs=%u sk=%u bf=%u hx=%u sr=%u\n"
#define VENICE_P193_DP_FMT \
	"VENICE-WIFI6-P193-DP: sk=%u sr=%u ok=%u/%u mc=%u rc=%d/%d d11=%x pte=%u\n"
#define VENICE_P193_WIRE_FMT \
	"VENICE-WIFI6-P193-WIRE: d11=%x d2=%x d3=%x d4=%x d5=%x d6=%x c=%x/%x/%x\n"
#define VENICE_P193_RXPOOL_FMT \
	"VENICE-WIFI6-P193-RXPOOL: at=%s u=%u/%u/%u b=%u/%u/%u\n"
#define VENICE_P193_SRNG_FMT \
	"VENICE-WIFI6-P193-SRNG: %u/%x/%x %u/%x/%x %u/%d/%d %u/%d\n"
#define VENICE_P193_HP_FMT \
	"VENICE-WIFI6-P193-HP: hp0=%x tp0=%x hp1=%x tp1=%x\n"
#define VENICE_P193_EMP1_FMT \
	"VENICE-WIFI6-P193-EMP1: fe=%u/%x/%x e1=%u/%x/%x/%x/%x/%x/%x\n"
#define VENICE_P193_EMP2_FMT \
	"VENICE-WIFI6-P193-EMP2: e2=%u/%x/%x/%x/%x/%x bad=%u\n"
#define VENICE_P193_RXERR_FMT \
	"VENICE-WIFI6-P193-RXERR: re=%u/%x/%x/%x/%x ec=%u/%x/%x/%x\n"
#define VENICE_P193_MG_FMT \
	"VENICE-WIFI6-P193-MG: hi=%u fi=%u ff=%u ro=%u dr=%u/%x/%x/%x\n"
#define VENICE_P193_BCN_FMT \
	"VENICE-WIFI6-P193-BCN: bf=%u/%d br=%u/%u/%x fl=%u/%x/%x/%x\n"
#define VENICE_P193_UC_FMT \
	"VENICE-WIFI6-P193-UC: rx=%u/%x/%x/%x/%x/%x tx=%u/%x/%x/%x/%x\n"
#define VENICE_P193_HEX_FMT \
	"VENICE-WIFI6-P193-HEX: w=%u f=%u dt=%u r=%x o=%u l=%u/%u h=%s\n"

struct venice_p193_sring_cfg {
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

struct venice_p193_wire_snap {
	uint32_t dst_dw11;
	uint32_t sel_dw2, sel_dw3, sel_dw4, sel_dw5, sel_dw6;
	uint32_t c0, c1, c2;
};

struct venice_p193_obs {
	bool     have_f1_base;
	uint32_t f1_base_ts;
	uint8_t  win_cap_mask; /* bit0=win0, bit1=win1 */
	uint16_t win_trig_id[VENICE_P193_HEX_CAP];
	/* SRNG setup */
	uint32_t rx_src_cnt, rx_src_last_rid, rx_src_last_max;
	uint32_t rx_dst_cnt, rx_dst_last_rid, rx_dst_last_max;
	uint32_t htt_srng_cnt;
	int32_t  htt_srng_last_a0, htt_srng_last_a2;
	uint32_t htt_done_cnt;
	int32_t  htt_done_last;
	uint32_t hp0, tp0, hp1, tp1;
	/* Consumer empty counters */
	uint32_t fe_cnt, fe_a0, fe_a1;
	uint32_t emp1_cnt, emp1[6];
	uint32_t emp2_cnt, emp2[5];
	/* RXDMA/REO/MGMT error & drop */
	uint32_t re_cnt, re[4];
	uint32_t ec_cnt, ec_code, ec_peer, ec_grp;
	uint32_t mg_hi, mg_fi, mg_ff, mg_ro;
	uint32_t drop_cnt, drop_type, drop_sub, drop_bnull;
	uint32_t bcn_fail_cnt;
	int32_t  bcn_fail_last;
	uint32_t bcn_recv_cnt, bcn_recv_last_mhz, bcn_recv_last_flag;
	/* ucode stats (last seen) */
	uint32_t uc_rx_cnt, uc_rx_11a, uc_rx_11b, uc_rx_11n, uc_rx_11ax, uc_rx_aid;
	uint32_t uc_tx_cnt, uc_tx_11a, uc_tx_11b, uc_tx_11n, uc_tx_11ax;
	/* RX filter */
	uint32_t flt_cnt, flt_pwr, flt_cfg, flt_vdev;
	uint32_t bad_len;
};

static inline uint32_t venice_p193_sanitize(uint32_t raw) { return raw & VENICE_P193_MASK; }
static inline bool venice_p193_obs_en(uint32_t raw) { return (venice_p193_sanitize(raw) & VENICE_P193_OBS) != 0u; }
static inline bool venice_p193_dw11_fix_en(uint32_t raw) { return (venice_p193_sanitize(raw) & VENICE_P193_DW11_FIX) != 0u; }
static inline bool venice_p193_stock_rx_sel_en(uint32_t raw) { return (venice_p193_sanitize(raw) & VENICE_P193_STOCK_RX_SEL) != 0u; }
static inline bool venice_p193_skip_dp_srng_en(uint32_t raw) { return (venice_p193_sanitize(raw) & VENICE_P193_SKIP_DP_SRNG) != 0u; }
static inline bool venice_p193_buf_ring_fix_en(uint32_t raw) { return (venice_p193_sanitize(raw) & VENICE_P193_BUF_RING_FIX) != 0u; }
static inline bool venice_p193_hex_dump_en(uint32_t raw) { return (venice_p193_sanitize(raw) & VENICE_P193_HEX_DUMP) != 0u; }
static inline bool venice_p193_skip_rx_sel_en(uint32_t raw) { return (venice_p193_sanitize(raw) & VENICE_P193_SKIP_RX_SEL) != 0u; }

static inline void
venice_p193_zero_bytes(uint8_t *p, uint32_t n)
{
	if (!p) return;
	for (uint32_t i = 0u; i < n; i++) p[i] = 0u;
}

static inline uint16_t
venice_p193_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p193_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_p193_w16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void
venice_p193_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
venice_p193_obs_set_f1_base(struct venice_p193_obs *o, uint32_t f1_base_ts)
{
	if (!o || o->have_f1_base || f1_base_ts == 0u) return;
	o->have_f1_base = true;
	o->f1_base_ts = f1_base_ts;
}

static inline uint32_t
venice_p193_fw_dt_us(const struct venice_p193_obs *o, uint32_t frame_base_ts, uint32_t rec_ts)
{
	if (!o || !o->have_f1_base || frame_base_ts == 0u) return 0u;
	uint32_t abs_ts = frame_base_ts + rec_ts;
	uint32_t diff = abs_ts - o->f1_base_ts;
	return (uint32_t)(((uint64_t)diff * 10ULL) / 192ULL);
}

static inline bool
venice_p193_is_win0_trig(uint16_t id)
{
	return id == VENICE_P193_MSG_RX_SRC_SETUP ||
	    id == VENICE_P193_MSG_RX_DST_SETUP ||
	    id == VENICE_P193_MSG_HTT_SRNG_SETUP ||
	    id == VENICE_P193_MSG_HTT_SRNG_DONE;
}

static inline bool
venice_p193_is_win1_trig(uint16_t id)
{
	return id == VENICE_P193_MSG_FW2RXDMA_EMPTY ||
	    id == VENICE_P193_MSG_CONS_EMPTY1 ||
	    id == VENICE_P193_MSG_CONS_EMPTY2 ||
	    id == VENICE_P193_MSG_RX_ERR_DBG ||
	    id == VENICE_P193_MSG_MGMT_HOST_INT ||
	    id == VENICE_P193_MSG_MGMT_FW_INT ||
	    id == VENICE_P193_MSG_MGMT_FW_FLUSH ||
	    id == VENICE_P193_MSG_MGMT_REO_ERR ||
	    id == VENICE_P193_MSG_RXDMA_ERR_CODE ||
	    id == VENICE_P193_MSG_MGMT_DROP_PEER ||
	    id == VENICE_P193_MSG_BCN_RECV_FAIL ||
	    id == VENICE_P193_MSG_UCODE_RX ||
	    id == VENICE_P193_MSG_VDEV_RX_FILTER;
}

static inline void
venice_p193_obs_record(struct venice_p193_obs *o, uint16_t id,
    const uint8_t *args, uint8_t len)
{
	if (!o) return;
#define P193_LEN(n) do { if (len != (uint8_t)((n) * 4u) || ((n) > 0u && !args)) { o->bad_len++; return; } } while (0)
#define P193_ARG(i) venice_p193_r32_le(args + (uint32_t)(i) * 4u)
	switch (id) {
	case VENICE_P193_MSG_RX_SRC_SETUP:
		P193_LEN(3);
		o->rx_src_cnt++;
		o->rx_src_last_rid = P193_ARG(0);
		o->rx_src_last_max = P193_ARG(2);
		break;
	case VENICE_P193_MSG_RX_DST_SETUP:
		P193_LEN(3);
		o->rx_dst_cnt++;
		o->rx_dst_last_rid = P193_ARG(0);
		o->rx_dst_last_max = P193_ARG(2);
		break;
	case VENICE_P193_MSG_HTT_SRNG_SETUP:
		P193_LEN(6);
		o->htt_srng_cnt++;
		o->htt_srng_last_a0 = (int32_t)P193_ARG(0);
		o->htt_srng_last_a2 = (int32_t)P193_ARG(2);
		break;
	case VENICE_P193_MSG_HTT_SRNG_DONE:
		P193_LEN(1);
		o->htt_done_cnt++;
		o->htt_done_last = (int32_t)P193_ARG(0);
		break;
	case VENICE_P193_MSG_HP_TP_LOG:
		P193_LEN(4);
		o->hp0 = P193_ARG(0);
		o->tp0 = P193_ARG(1);
		o->hp1 = P193_ARG(2);
		o->tp1 = P193_ARG(3);
		break;
	case VENICE_P193_MSG_FW2RXDMA_EMPTY:
		P193_LEN(2);
		o->fe_cnt++;
		o->fe_a0 = P193_ARG(0);
		o->fe_a1 = P193_ARG(1);
		break;
	case VENICE_P193_MSG_CONS_EMPTY1:
		P193_LEN(6);
		o->emp1_cnt++;
		for (uint32_t i = 0u; i < 6u; i++) o->emp1[i] = P193_ARG(i);
		break;
	case VENICE_P193_MSG_CONS_EMPTY2:
		P193_LEN(5);
		o->emp2_cnt++;
		for (uint32_t i = 0u; i < 5u; i++) o->emp2[i] = P193_ARG(i);
		break;
	case VENICE_P193_MSG_RX_ERR_DBG:
		P193_LEN(4);
		o->re_cnt++;
		for (uint32_t i = 0u; i < 4u; i++) o->re[i] = P193_ARG(i);
		break;
	case VENICE_P193_MSG_MGMT_HOST_INT:
		P193_LEN(5);
		o->mg_hi++;
		break;
	case VENICE_P193_MSG_MGMT_FW_INT:
		P193_LEN(5);
		o->mg_fi++;
		break;
	case VENICE_P193_MSG_MGMT_FW_FLUSH:
		P193_LEN(5);
		o->mg_ff++;
		break;
	case VENICE_P193_MSG_MGMT_REO_ERR:
		P193_LEN(5);
		o->mg_ro++;
		break;
	case VENICE_P193_MSG_RXDMA_ERR_CODE:
		P193_LEN(6);
		o->ec_cnt++;
		o->ec_code = P193_ARG(0);
		o->ec_peer = P193_ARG(1);
		o->ec_grp = P193_ARG(2);
		break;
	case VENICE_P193_MSG_MGMT_DROP_PEER:
		P193_LEN(3);
		o->drop_cnt++;
		o->drop_type = P193_ARG(0);
		o->drop_sub = P193_ARG(1);
		o->drop_bnull = P193_ARG(2);
		break;
	case VENICE_P193_MSG_BCN_RECV_FAIL:
		P193_LEN(6);
		o->bcn_fail_cnt++;
		o->bcn_fail_last = (int32_t)P193_ARG(0);
		break;
	case VENICE_P193_MSG_SCAN_BCN_RECV1:
		P193_LEN(3);
		o->bcn_recv_cnt++;
		o->bcn_recv_last_mhz = P193_ARG(0);
		o->bcn_recv_last_flag = P193_ARG(2);
		break;
	case VENICE_P193_MSG_SCAN_BCN_RECV2:
		P193_LEN(4);
		o->bcn_recv_cnt++;
		o->bcn_recv_last_mhz = P193_ARG(0);
		o->bcn_recv_last_flag = P193_ARG(2);
		break;
	case VENICE_P193_MSG_UCODE_RX:
		P193_LEN(9);
		o->uc_rx_cnt++;
		o->uc_rx_11a = P193_ARG(1);
		o->uc_rx_11b = P193_ARG(2);
		o->uc_rx_11n = P193_ARG(3);
		o->uc_rx_11ax = P193_ARG(5);
		o->uc_rx_aid = P193_ARG(8);
		break;
	case VENICE_P193_MSG_UCODE_TX:
		P193_LEN(8);
		o->uc_tx_cnt++;
		o->uc_tx_11a = P193_ARG(1);
		o->uc_tx_11b = P193_ARG(2);
		o->uc_tx_11n = P193_ARG(3);
		o->uc_tx_11ax = P193_ARG(5);
		break;
	case VENICE_P193_MSG_RX_FILTER_PWR:
		P193_LEN(2);
		o->flt_cnt++;
		o->flt_pwr = P193_ARG(1);
		break;
	case VENICE_P193_MSG_RX_FILTER_CFG:
		P193_LEN(4);
		o->flt_cnt++;
		o->flt_cfg = P193_ARG(3);
		break;
	case VENICE_P193_MSG_RX_FILTER_TS1:
		P193_LEN(3);
		o->flt_cnt++;
		o->flt_cfg = P193_ARG(2);
		break;
	case VENICE_P193_MSG_RX_FILTER_TS2:
		P193_LEN(1);
		o->flt_cnt++;
		o->flt_cfg = P193_ARG(0);
		break;
	case VENICE_P193_MSG_VDEV_RX_FILTER:
		P193_LEN(1);
		o->flt_cnt++;
		o->flt_vdev = P193_ARG(0);
		break;
	default:
		break;
	}
#undef P193_ARG
#undef P193_LEN
}

static inline uint32_t
venice_p193_obs_parse_frame(struct venice_p193_obs *o, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t rec_magic, uint32_t max_iters,
    uint16_t *out_w0_trig, uint16_t *out_w1_trig)
{
	if (out_w0_trig) *out_w0_trig = 0u;
	if (out_w1_trig) *out_w1_trig = 0u;
	if (!o || !wmi || wmi_len < 8u || start_off >= wmi_len) return 0u;
	uint16_t tlv_len = venice_p193_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	uint16_t w0_t = 0u, w1_t = 0u;
	for (uint32_t iter = 0u; iter < max_iters && off <= pay_end && pay_end - off >= 12u; iter++) {
		if (venice_p193_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_p193_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) break;
			venice_p193_obs_record(o, msg_id, wmi + off + 12u, plen);
			if (w0_t == 0u && venice_p193_is_win0_trig(msg_id)) w0_t = msg_id;
			if (w1_t == 0u && venice_p193_is_win1_trig(msg_id)) w1_t = msg_id;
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
	if (out_w0_trig) *out_w0_trig = w0_t;
	if (out_w1_trig) *out_w1_trig = w1_t;
	return seen;
}

static inline int
venice_p193_pick_dump_win(struct venice_p193_obs *o, uint32_t frame_base_ts,
    uint16_t w0_trig, uint16_t w1_trig)
{
	if (!o) return -1;
	uint32_t dt_us = venice_p193_fw_dt_us(o, frame_base_ts, 0u);
	if ((o->win_cap_mask & 1u) == 0u &&
	    (w0_trig != 0u || (o->have_f1_base && frame_base_ts != 0u &&
	     dt_us >= VENICE_P193_WIN0_FB_MIN_US && dt_us <= VENICE_P193_WIN0_FB_MAX_US))) {
		o->win_cap_mask |= 1u;
		o->win_trig_id[0] = w0_trig;
		return 0;
	}
	if ((o->win_cap_mask & 2u) == 0u &&
	    (w1_trig != 0u || (o->have_f1_base && frame_base_ts != 0u &&
	     dt_us >= VENICE_P193_WIN1_FB_MIN_US && dt_us <= VENICE_P193_WIN1_FB_MAX_US))) {
		o->win_cap_mask |= 2u;
		o->win_trig_id[1] = w1_trig;
		return 1;
	}
	return -1;
}

/* Pack HTC hdr (8 B) + HTT_H2T_SRING_SETUP (56 B) = 64 B.
 * Fix #1 vs v192: when dw11_fix==true, uses exact ko layout from
 * qca_cld3_fig_v2.ko:htt_srng_setup (0x3d8cfc..0x3d8d2c):
 *   dw11 = (batch_words & 0x7fffu) | (timer_ticks << 16)
 *   (0xc0 DST: batch=1 * 12 dw = 0x000c, 500 us >> 3 = 0x003e -> 0x003e000c). */
static inline uint16_t
venice_p193_htt_pack_sring_setup_be(uint8_t *out, uint16_t cap,
    const struct venice_p193_sring_cfg *cfg, bool dw11_fix, uint32_t *out_dw11)
{
	const uint16_t tot = (uint16_t)(VENICE_P193_HTC_HDR_BYTES + VENICE_P193_HTT_SRING_BYTES);
	if (out_dw11) *out_dw11 = 0u;
	if (!out || !cfg || cap < tot || cfg->entry_bytes < 4u || (cfg->entry_bytes & 3u) != 0u) return 0u;
	venice_p193_zero_bytes(out, tot);
	out[0] = cfg->htc_ep;
	venice_p193_w16_le(out + 2u, VENICE_P193_HTT_SRING_BYTES);
	uint8_t *m = out + VENICE_P193_HTC_HDR_BYTES;
	uint32_t esz_dw = cfg->entry_bytes >> 2;
	uint32_t ring_words = cfg->num_entries * esz_dw;
	uint32_t dw0 = VENICE_P193_HTT_H2T_SRING_SETUP |
	    ((uint32_t)cfg->target_pdev_id << 8) |
	    ((uint32_t)cfg->htt_ring_id << 16) |
	    (((uint32_t)cfg->htt_ring_type & 0x3u) << 24);
	uint32_t dw3 = (ring_words & 0xffffu) | ((esz_dw & 0xffu) << 16) |
	    (cfg->dw3_flags & VENICE_P193_HTT_DW3_FLAGS_MASK);
	uint32_t timer_ticks = ((uint32_t)cfg->intr_timer_us >> 3) & 0xffffu;
	uint32_t dw11;
	if (dw11_fix) {
		uint32_t batch_words = ((uint32_t)cfg->intr_batch_thres * esz_dw) & 0x7fffu;
		dw11 = batch_words | (timer_ticks << 16);
	} else {
		uint32_t batch_words = ((uint32_t)cfg->intr_batch_thres * esz_dw) & 0x1fffu;
		dw11 = (batch_words << 19) | timer_ticks;
	}
	uint32_t low_words = ((uint32_t)cfg->low_threshold_entries * esz_dw) & 0xffffu;
	uint32_t dw12 = low_words | (cfg->enable_prefetch_timer ? VENICE_P193_HTT_DW12_PF_8MS : 0u);
	venice_p193_w32_le(m + 0x00u, dw0);
	venice_p193_w32_le(m + 0x04u, (uint32_t)(cfg->ring_base_iova & 0xffffffffULL));
	venice_p193_w32_le(m + 0x08u, (uint32_t)(cfg->ring_base_iova >> 32));
	venice_p193_w32_le(m + 0x0cu, dw3);
	venice_p193_w32_le(m + 0x10u, (uint32_t)(cfg->hp_shadow_iova & 0xffffffffULL));
	venice_p193_w32_le(m + 0x14u, (uint32_t)(cfg->hp_shadow_iova >> 32));
	venice_p193_w32_le(m + 0x18u, (uint32_t)(cfg->tp_shadow_iova & 0xffffffffULL));
	venice_p193_w32_le(m + 0x1cu, (uint32_t)(cfg->tp_shadow_iova >> 32));
	venice_p193_w32_le(m + 0x2cu, dw11);
	venice_p193_w32_le(m + 0x30u, dw12);
	if (out_dw11) *out_dw11 = dw11;
	return tot;
}

static inline uint32_t
venice_p193_encode_rx_tlv_dw6(uint32_t host_flags)
{
	return (host_flags & 0x3fu) | (((host_flags >> 6) & 0x7fu) << 7) | ((host_flags >> 7) & 0x40u);
}

/* Pack HTC hdr (8 B) + HTT_H2T_RX_RING_SELECTION_CFG (120 B) = 128 B.
 * Fix #2 vs v192: when stock_rx_sel==true, emits exact stock ko values from
 * dp_rxdma_ring_sel_cfg_be (0x3d2474..0x3d24a0) -> htt_h2t_rx_ring_cfg:
 *   dw2=0, dw3=0, dw4=0x01000000, dw5=0x00240000 (bit0=1) or 0x00200000 (bit0=0). */
static inline uint16_t
venice_p193_htt_pack_rx_ring_sel_cfg_be(uint8_t *out, uint16_t cap,
    uint8_t ep, uint8_t mac_id, uint16_t rx_buf_size,
    bool stock_rx_sel, bool flag_bit0_or_pass_all, struct venice_p193_wire_snap *snap)
{
	const uint16_t tot = (uint16_t)(VENICE_P193_HTC_HDR_BYTES + VENICE_P193_HTT_RX_CFG_BYTES);
	if (!out || cap < tot) return 0u;
	venice_p193_zero_bytes(out, tot);
	out[0] = ep;
	venice_p193_w16_le(out + 2u, VENICE_P193_HTT_RX_CFG_BYTES);
	uint8_t *m = out + VENICE_P193_HTC_HDR_BYTES;
	uint32_t dw0 = VENICE_P193_HTT_H2T_RX_RING_CFG |
	    ((uint32_t)(mac_id + 1u) << 8) |
	    ((uint32_t)VENICE_P193_HTT_RX_SEL_SW2RXDMA << 16) |
	    VENICE_P193_HTT_SEL_OFF_VALID |
	    VENICE_P193_HTT_SEL_BSZ_VALID;
	uint32_t dw2 = stock_rx_sel ? VENICE_P193_HTT_STOCK_DW2 : VENICE_P193_HTT_V192_DW2;
	uint32_t dw3 = stock_rx_sel ? VENICE_P193_HTT_STOCK_DW3 : VENICE_P193_HTT_V192_DW3;
	uint32_t dw4 = stock_rx_sel ? VENICE_P193_HTT_STOCK_DW4 : VENICE_P193_HTT_V192_DW4;
	uint32_t dw5 = stock_rx_sel
	    ? (flag_bit0_or_pass_all ? VENICE_P193_HTT_STOCK_DW5_B0_1 : VENICE_P193_HTT_STOCK_DW5_B0_0)
	    : (flag_bit0_or_pass_all ? VENICE_P193_HTT_V192_DW5_ALL : VENICE_P193_HTT_V192_DW5_MO);
	uint32_t dw6 = venice_p193_encode_rx_tlv_dw6(VENICE_P193_HTT_TLV_FLAGS_STOCK);
	venice_p193_w32_le(m + 0x00u, dw0);
	venice_p193_w32_le(m + 0x04u, (uint32_t)rx_buf_size);
	venice_p193_w32_le(m + 0x08u, dw2);
	venice_p193_w32_le(m + 0x0cu, dw3);
	venice_p193_w32_le(m + 0x10u, dw4);
	venice_p193_w32_le(m + 0x14u, dw5);
	venice_p193_w32_le(m + 0x18u, dw6);
	venice_p193_w32_le(m + 0x1cu, VENICE_P193_HTT_DW7_TLV_OFF);
	venice_p193_w32_le(m + 0x20u, VENICE_P193_HTT_DW8_MPDU_OFF);
	venice_p193_w32_le(m + 0x2cu, VENICE_P193_HTT_DW11_WMASK_EN);
	venice_p193_w32_le(m + 0x38u, VENICE_P193_HTT_DW14_MPDU_WMASK);
	venice_p193_w32_le(m + 0x3cu, VENICE_P193_HTT_DW15_MSDU_WMASK);
	if (snap) {
		snap->sel_dw2 = dw2;
		snap->sel_dw3 = dw3;
		snap->sel_dw4 = dw4;
		snap->sel_dw5 = dw5;
		snap->sel_dw6 = dw6;
	}
	return tot;
}

/* Fix #3 vs v192: unique cookie tag per physical RXDMA_BUF ring (0/1/2 in bits [17:16])
 * so BUF0 (0x00001..0x00020), BUF1 (0x10001..0x10020), and BUF2 (0x20001..0x20020)
 * never collide. Keeps venice_fig_dp.h byte-identical to v184. */
static inline uint32_t
venice_p193_make_buf_cookie(uint8_t ring_idx, uint32_t slot0)
{
	return ((((uint32_t)ring_idx & 0x3u) << 16) | ((slot0 + 1u) & 0xffffu)) & 0xfffffu;
}

static inline void
venice_p193_fill_rxdma_buf_tagged(uint8_t *dma_va, uint32_t dma_sz, uint64_t iova_base,
    uint8_t ring_idx, uint32_t ring_off, uint32_t hp_off, uint32_t bufs_off,
    uint32_t rbm, bool defer_hp, uint32_t *out_first_cookie)
{
	if (out_first_cookie) *out_first_cookie = 0u;
	if (!dma_va || dma_sz < 0x40000u || ring_off + VENICE_P193_DP_RXBUF_COUNT * VENICE_P193_DP_RXDMA_BUF_ESZ > dma_sz ||
	    hp_off + 4u > dma_sz || bufs_off + VENICE_P193_DP_RXBUF_COUNT * VENICE_P193_DP_RXBUF_SIZE > dma_sz) {
		return;
	}
	uint8_t *ring = dma_va + ring_off;
	for (uint32_t i = 0u; i < VENICE_P193_DP_RXBUF_COUNT; i++) {
		uint64_t biova = iova_base + bufs_off + (uint64_t)i * VENICE_P193_DP_RXBUF_SIZE;
		uint32_t cookie = venice_p193_make_buf_cookie(ring_idx, i);
		if (i == 0u && out_first_cookie) *out_first_cookie = cookie;
		venice_p193_w32_le(ring + i * VENICE_P193_DP_RXDMA_BUF_ESZ,
		    (uint32_t)(biova & 0xffffffffULL));
		venice_p193_w32_le(ring + i * VENICE_P193_DP_RXDMA_BUF_ESZ + 4u,
		    (uint32_t)((biova >> 32) & 0xffu) | ((rbm & 0xfu) << 8) | (cookie << 12));
	}
	uint32_t hp_val = defer_hp ? 0u : (VENICE_P193_DP_RXBUF_COUNT * (VENICE_P193_DP_RXDMA_BUF_ESZ / 4u));
	venice_p193_w32_le(dma_va + hp_off, hp_val);
}

static inline uint32_t
venice_p193_pool_nonempty(const uint8_t *dma_va, uint32_t dma_sz, uint32_t bufs_off)
{
	uint32_t pool_sz = VENICE_P193_DP_RXBUF_COUNT * VENICE_P193_DP_RXBUF_SIZE;
	if (!dma_va || bufs_off + pool_sz > dma_sz) return 0u;
	uint32_t used = 0u;
	for (uint32_t s = 0u; s < VENICE_P193_DP_RXBUF_COUNT; s++) {
		const uint8_t *slot = dma_va + bufs_off + s * VENICE_P193_DP_RXBUF_SIZE;
		bool nz = false;
		for (uint32_t off = 0u; off < VENICE_P193_DP_RXBUF_SIZE; off += 4u) {
			if (venice_p193_r32_le(slot + off) != 0u) {
				nz = true;
				break;
			}
		}
		if (nz) used++;
	}
	return used;
}

#endif /* VENICE_FIG_P193_H */
