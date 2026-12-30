/* SPDX-License-Identifier: APSL-2.0 */
#ifndef VENICE_FIG_DP_H
#define VENICE_FIG_DP_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Isolated Fig v2 DP SRNG DMA aperture (separate from WLFW 0x91000000, CE 0x92000000, RDDM 0x94000000). */
#define VENICE_FIG_DP_IOVA              0x93000000ULL
#define VENICE_FIG_DP_DMA_BYTES         0x00040000u /* 256 KiB (MAC0 + MAC1 RXDMA_BUF + shared RXDMA_DST) */

/* In-pool layout within VENICE_FIG_DP_DMA_BYTES */
#define VENICE_FIG_DP_OFF_HP_BUF        0x00000u /* MAC0 rxdma_buf HP shadow (host -> FW) */
#define VENICE_FIG_DP_OFF_TP_BUF        0x00040u /* MAC0 rxdma_buf TP shadow (FW -> host) */
#define VENICE_FIG_DP_OFF_HP_DST        0x00080u /* shared rxdma_dst HP shadow (FW -> host) */
#define VENICE_FIG_DP_OFF_TP_DST        0x000c0u /* shared rxdma_dst TP shadow (host -> FW) */
#define VENICE_FIG_DP_OFF_HP_BUF1       0x00100u /* MAC1 rxdma_buf HP shadow (host -> FW) */
#define VENICE_FIG_DP_OFF_TP_BUF1       0x00140u /* MAC1 rxdma_buf TP shadow (FW -> host) */
#define VENICE_FIG_DP_OFF_RXDMA_BUF     0x01000u /* MAC0: 64 * 8 B = 512 B */
#define VENICE_FIG_DP_OFF_RXDMA_BUF1    0x01400u /* MAC1: 64 * 8 B = 512 B */
#define VENICE_FIG_DP_OFF_RXDMA_DST     0x02000u /* shared: 64 * 48 B = 3072 B */
#define VENICE_FIG_DP_OFF_RXBUFS        0x04000u /* MAC0: 32 * 2048 B = 64 KiB */
#define VENICE_FIG_DP_OFF_RXBUFS1       0x14000u /* MAC1: 32 * 2048 B = 64 KiB */

/* Fig v2 HAL ring parameters verified from qca_cld3_fig_v2.ko:hw_srng_table_fig */
#define VENICE_FIG_DP_RXDMA_BUF_NENT    64u
#define VENICE_FIG_DP_RXDMA_BUF_ESZ     8u   /* 2 dwords */
#define VENICE_FIG_DP_RXDMA_DST_NENT    64u
#define VENICE_FIG_DP_RXDMA_DST_ESZ     48u  /* 12 dwords */
#define VENICE_FIG_DP_RXBUF_COUNT       32u
#define VENICE_FIG_DP_RXBUF_SIZE        2048u

/* Verified from qca_cld3_fig_v2.ko:
 *   dp_soc_attach_be (0x3d17b8): soc->wbm_sw0_bm_id ([soc+0x4f0c]) = 5
 *   dp_rx_pdev_desc_pool_init (0x40c324..0x40c33c): pool->rbm = wbm_sw0_bm_id + 1 = 6
 *   hal_rxdma_buff_addr_info_set_be (0x449448..0x44945c):
 *     dw1 = ((iova >> 32) & 0xff) | (rbm << 8) | (cookie << 12) */
#define VENICE_FIG_DP_WBM_SW0_BM_ID     5u
#define VENICE_FIG_DP_RX_BUF_RBM_SW1    (VENICE_FIG_DP_WBM_SW0_BM_ID + 1u) /* 6u */

/* HTT H2T message types (verified from htt_srng_setup @ 0x3d8b34 & htt_h2t_rx_ring_cfg @ 0x3d9268) */
#define VENICE_HTT_H2T_SRING_SETUP      0x0bu
#define VENICE_HTT_H2T_RX_RING_CFG      0x0cu
#define VENICE_HTT_SRING_SETUP_PAYLOAD  56u  /* 14 dwords */
#define VENICE_HTT_RX_RING_CFG_PAYLOAD  120u /* 30 dwords */

/* HTT LMAC ring IDs/types from htt_srng_setup @ 0x3d892c..0x3d8a98 */
#define VENICE_HTT_RING_TYPE_HW_TO_SW   0u   /* hal 0x0f Rxdma_dst */
#define VENICE_HTT_RING_TYPE_SW_TO_HW   2u   /* hal 0x0e Rxdma_buf */
#define VENICE_HTT_RING_ID_RXDMA_BUF    5u   /* 0xb8 + 18*mac */
#define VENICE_HTT_RING_ID_RXDMA_DST    7u   /* hal 0x0f (max_rings=1) */

struct venice_fig_dp_state {
	uint64_t iova_base;
	uint8_t *dma_va;
	size_t dma_alloc_sz;
	uint32_t rings_sent;
	uint32_t rings_ok;
	int cfg_rc;
	int cfg1_rc;
	uint8_t mac_rings;
	bool ready;
};

static inline void
venice_fig_dp_w32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t
venice_fig_dp_r32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
venice_fig_dp_fill_rxdma_buf_opt(uint8_t *dma_va, uint64_t iova_base, uint32_t mac_id,
    uint32_t ring_off, uint32_t hp_off, uint32_t bufs_off, uint32_t rbm, bool defer_hp)
{
	uint8_t *ring = dma_va + ring_off;
	for (uint32_t i = 0u; i < VENICE_FIG_DP_RXBUF_COUNT; i++) {
		uint64_t biova = iova_base + bufs_off +
		    (uint64_t)i * VENICE_FIG_DP_RXBUF_SIZE;
		uint32_t cookie = (((mac_id & 1u) << 16) | (i + 1u)) & 0xfffffu;
		venice_fig_dp_w32(ring + i * VENICE_FIG_DP_RXDMA_BUF_ESZ,
		    (uint32_t)(biova & 0xffffffffULL));
		venice_fig_dp_w32(ring + i * VENICE_FIG_DP_RXDMA_BUF_ESZ + 4u,
		    (uint32_t)((biova >> 32) & 0xffu) | ((rbm & 0xfu) << 8) | (cookie << 12));
	}
	/* Advance RXDMA_BUF shadow HP to posted word index (32 * 2 = 64 dwords),
	 * or hold at 0 until post-SRING_SETUP kick (wifi_wmi_cfg bit 25). */
	venice_fig_dp_w32(dma_va + hp_off,
	    defer_hp ? 0u : (VENICE_FIG_DP_RXBUF_COUNT * (VENICE_FIG_DP_RXDMA_BUF_ESZ / 4u)));
}

static inline void
venice_fig_dp_fill_rxdma_buf(uint8_t *dma_va, uint64_t iova_base, uint32_t mac_id,
    uint32_t ring_off, uint32_t hp_off, uint32_t bufs_off, uint32_t rbm)
{
	venice_fig_dp_fill_rxdma_buf_opt(dma_va, iova_base, mac_id,
	    ring_off, hp_off, bufs_off, rbm, false);
}

static inline void
venice_fig_dp_init_rings_opt(struct venice_fig_dp_state *dp, uint64_t iova_base,
    uint8_t *dma_va, size_t dma_alloc_sz, uint32_t rbm, bool dual_mac, bool defer_hp)
{
	memset(dp, 0, sizeof(*dp));
	dp->iova_base = iova_base;
	dp->dma_va = dma_va;
	dp->dma_alloc_sz = dma_alloc_sz;
	dp->cfg_rc = -1;
	dp->cfg1_rc = -1;
	if (!dma_va || dma_alloc_sz < VENICE_FIG_DP_DMA_BYTES) return;
	memset(dma_va, 0, VENICE_FIG_DP_DMA_BYTES);
	venice_fig_dp_fill_rxdma_buf_opt(dma_va, iova_base, 0u,
	    VENICE_FIG_DP_OFF_RXDMA_BUF, VENICE_FIG_DP_OFF_HP_BUF, VENICE_FIG_DP_OFF_RXBUFS,
	    rbm, defer_hp);
	dp->mac_rings = 1u;
	if (dual_mac) {
		venice_fig_dp_fill_rxdma_buf_opt(dma_va, iova_base, 1u,
		    VENICE_FIG_DP_OFF_RXDMA_BUF1, VENICE_FIG_DP_OFF_HP_BUF1,
		    VENICE_FIG_DP_OFF_RXBUFS1, rbm, defer_hp);
		dp->mac_rings = 2u;
	}
	dp->ready = true;
}

static inline void
venice_fig_dp_init_rings_ex(struct venice_fig_dp_state *dp, uint64_t iova_base,
    uint8_t *dma_va, size_t dma_alloc_sz, uint32_t rbm, bool dual_mac)
{
	venice_fig_dp_init_rings_opt(dp, iova_base, dma_va, dma_alloc_sz, rbm, dual_mac, false);
}

static inline void
venice_fig_dp_kick_hp(struct venice_fig_dp_state *dp)
{
	if (!dp || !dp->dma_va || dp->dma_alloc_sz < VENICE_FIG_DP_DMA_BYTES) return;
	uint32_t posted_dw = VENICE_FIG_DP_RXBUF_COUNT * (VENICE_FIG_DP_RXDMA_BUF_ESZ / 4u);
	venice_fig_dp_w32(dp->dma_va + VENICE_FIG_DP_OFF_HP_BUF, posted_dw);
	if (dp->mac_rings >= 2u) {
		venice_fig_dp_w32(dp->dma_va + VENICE_FIG_DP_OFF_HP_BUF1, posted_dw);
	}
}

static inline uint32_t
venice_fig_dp_count_nz32(const uint8_t *p, uint32_t nbytes)
{
	uint32_t nz = 0u;
	if (!p) return 0u;
	for (uint32_t off = 0u; off + 4u <= nbytes; off += 4u) {
		if (venice_fig_dp_r32(p + off) != 0u) nz++;
	}
	return nz;
}

/* Slot counts reveal memory written by RXDMA even if a shadow pointer
 * was not updated. Never parse, store or log a frame here. */
#define VENICE_DP_RX_POOL_BYTES (VENICE_FIG_DP_RXBUF_COUNT * VENICE_FIG_DP_RXBUF_SIZE)
_Static_assert(VENICE_FIG_DP_OFF_RXBUFS + VENICE_DP_RX_POOL_BYTES <= VENICE_FIG_DP_OFF_RXBUFS1,
    "RX pool overlap");
_Static_assert(VENICE_FIG_DP_OFF_RXBUFS1 + VENICE_DP_RX_POOL_BYTES <= VENICE_FIG_DP_DMA_BYTES,
    "RX pool beyond allocation");
static inline uint32_t
venice_fig_dp_nonempty(const uint8_t *pool)
{
	uint32_t count = 0u;
	for (unsigned i = 0; i < VENICE_FIG_DP_RXBUF_COUNT; i++)
		count += venice_fig_dp_count_nz32(pool + i * VENICE_FIG_DP_RXBUF_SIZE,
		    VENICE_FIG_DP_RXBUF_SIZE) != 0u;
	return count;
}

static inline void
venice_fig_dp_init_rings(struct venice_fig_dp_state *dp, uint64_t iova_base,
    uint8_t *dma_va, size_t dma_alloc_sz)
{
	venice_fig_dp_init_rings_ex(dp, iova_base, dma_va, dma_alloc_sz,
	    VENICE_FIG_DP_RX_BUF_RBM_SW1, true);
}

static inline void
venice_fig_dp_read_ptrs_ex(const struct venice_fig_dp_state *dp,
    uint32_t *dst_hp_out, uint32_t *dst_tp_out, uint32_t *buf0_tp_out,
    uint32_t *buf1_tp_out, uint32_t *rx_cnt_out)
{
	uint32_t dst_hp = 0u, dst_tp = 0u, buf0_tp = 0u, buf1_tp = 0u, rx_cnt = 0u;
	if (dp && dp->dma_va && dp->dma_alloc_sz >= VENICE_FIG_DP_DMA_BYTES) {
		const uint32_t ring_dw = VENICE_FIG_DP_RXDMA_DST_NENT * (VENICE_FIG_DP_RXDMA_DST_ESZ / 4u);
		const uint32_t esz_dw = VENICE_FIG_DP_RXDMA_DST_ESZ / 4u;
		dst_hp = venice_fig_dp_r32(dp->dma_va + VENICE_FIG_DP_OFF_HP_DST);
		dst_tp = venice_fig_dp_r32(dp->dma_va + VENICE_FIG_DP_OFF_TP_DST);
		buf0_tp = venice_fig_dp_r32(dp->dma_va + VENICE_FIG_DP_OFF_TP_BUF);
		buf1_tp = venice_fig_dp_r32(dp->dma_va + VENICE_FIG_DP_OFF_TP_BUF1);
		if (dst_hp < ring_dw && dst_tp < ring_dw) {
			uint32_t delta = dst_hp >= dst_tp ? (dst_hp - dst_tp) : ((ring_dw - dst_tp) + dst_hp);
			rx_cnt = delta / esz_dw;
		}
	}
	if (dst_hp_out) *dst_hp_out = dst_hp;
	if (dst_tp_out) *dst_tp_out = dst_tp;
	if (buf0_tp_out) *buf0_tp_out = buf0_tp;
	if (buf1_tp_out) *buf1_tp_out = buf1_tp;
	if (rx_cnt_out) *rx_cnt_out = rx_cnt;
}

static inline void
venice_fig_dp_read_ptrs(const struct venice_fig_dp_state *dp,
    uint32_t *dst_hp_out, uint32_t *dst_tp_out, uint32_t *buf_tp_out, uint32_t *rx_cnt_out)
{
	venice_fig_dp_read_ptrs_ex(dp, dst_hp_out, dst_tp_out, buf_tp_out, NULL, rx_cnt_out);
}

static inline void
venice_fig_dp_quiesce(struct venice_fig_dp_state *dp)
{
	if (!dp) return;
	if (dp->dma_va && dp->dma_alloc_sz >= VENICE_FIG_DP_DMA_BYTES) {
		venice_fig_dp_w32(dp->dma_va + VENICE_FIG_DP_OFF_HP_BUF, 0u);
		venice_fig_dp_w32(dp->dma_va + VENICE_FIG_DP_OFF_HP_BUF1, 0u);
		venice_fig_dp_w32(dp->dma_va + VENICE_FIG_DP_OFF_TP_DST, 0u);
	}
	dp->ready = false;
}

/* Pack HTC hdr (8 B) + HTT_H2T_MSG_TYPE_SRING_SETUP (56 B) = 64 B total.
 * Verified against qca_cld3_fig_v2.ko:htt_srng_setup (0x3d8960..0x3d8ba8):
 *   - hal 0x0e (RXDMA_BUF, rid=5, rtype=2): w27=0, w25=0 -> dw0[15:8] = raw mac_id (0 or 1).
 *   - hal 0x0f (RXDMA_DST, rid=7, rtype=0): w27=0, w25=1 -> dw0[15:8] = pdev_id + 1 (1). */
static inline uint16_t
venice_htt_pack_sring_setup(uint8_t *out, uint8_t ep, uint8_t pdev_or_mac_id,
    uint8_t htt_ring_type, uint8_t htt_ring_id,
    uint64_t ring_iova, uint32_t num_entries, uint32_t entry_size,
    uint64_t hp_iova, uint64_t tp_iova, uint32_t flags)
{
	memset(out, 0, 8u + VENICE_HTT_SRING_SETUP_PAYLOAD);
	out[0] = ep;
	out[2] = VENICE_HTT_SRING_SETUP_PAYLOAD;
	uint8_t *m = out + 8u;
	uint32_t esz_dw = entry_size >> 2;
	uint32_t ring_words = num_entries * esz_dw;
	uint32_t dw0 = VENICE_HTT_H2T_SRING_SETUP |
	    ((uint32_t)pdev_or_mac_id << 8) |
	    ((uint32_t)htt_ring_id << 16) |
	    ((uint32_t)(htt_ring_type & 0x3u) << 24);
	venice_fig_dp_w32(m + 0x00u, dw0);
	venice_fig_dp_w32(m + 0x04u, (uint32_t)(ring_iova & 0xffffffffULL));
	venice_fig_dp_w32(m + 0x08u, (uint32_t)(ring_iova >> 32));
	venice_fig_dp_w32(m + 0x0cu, (ring_words & 0xffffu) | (esz_dw << 16) | (flags & 0x3a000000u));
	venice_fig_dp_w32(m + 0x10u, (uint32_t)(hp_iova & 0xffffffffULL));
	venice_fig_dp_w32(m + 0x14u, (uint32_t)(hp_iova >> 32));
	venice_fig_dp_w32(m + 0x18u, (uint32_t)(tp_iova & 0xffffffffULL));
	venice_fig_dp_w32(m + 0x1cu, (uint32_t)(tp_iova >> 32));
	/* dw8..dw13 (msi_addr/data, intr_batch/timer, low_thresh) stay 0 for polled bring-up. */
	return 8u + VENICE_HTT_SRING_SETUP_PAYLOAD;
}

/* Pack HTC hdr (8 B) + HTT_H2T_MSG_TYPE_RX_RING_SELECTION_CFG (120 B) = 128 B total.
 * Verified against qca_cld3_fig_v2.ko:htt_h2t_rx_ring_cfg:
 *   - 0x3d92fc: dw0[15:8] = mac_id + 1 (1 for MAC0, 2 for MAC1).
 *   - 0x3d9d20..0x3d9d38: wire dw6 encodes host tlv_filter_in_flags via:
 *       (f & 0x3f) | (((f >> 6) & 0x7f) << 7) | ((f >> 7) & 0x40)
 *     so host word 0x0020400d encodes to wire dw6 = 0x0000000d. */
#define VENICE_HTT_RX_CFG_FP_MGMT_ALL   0x09249249u
#define VENICE_HTT_RX_CFG_MGMT_ALL      0x3fffffffu /* fp|md|mo for unconnected scan beacons/probes */
#define VENICE_HTT_RX_CFG_TLV_FLAGS_BE  0x0000400du
#define VENICE_HTT_RX_CFG_TLV_FLAGS_STOCK 0x0020400du /* dp_rxdma_ring_sel_cfg_be @ 0x3d2490..0x3d2498 */
/* Stock Fig v2 BE RXDMA TLV offsets & compact word masks (qca_cld3_fig_v2.ko):
 *   hal_rx_get_tlv_size_generic_be (0x45e9d4) = 128 B -> dw7
 *   hal_rx_mpdu_start_offset_get_generic (0x45e2e4) = 72 B -> dw8[31:16]
 *   dp_rx_word_mask_subscribe_be (0x3d44d8): WORD_MASK_COMPACT_SET = bit 23 -> dw11
 *   hal_rx_mpdu_start_wmask_get_be (0x45dc28) = 0x7b8 -> dw14
 *   hal_rx_msdu_end_wmask_get_be (0x45dc38) = 0x155ca -> dw15 */
#define VENICE_HTT_RX_CFG_BE_DW7_TLV_OFF    0x00000080u
#define VENICE_HTT_RX_CFG_BE_DW8_MPDU_OFF   0x00480000u
#define VENICE_HTT_RX_CFG_BE_DW11_WMASK_EN  0x00800000u
#define VENICE_HTT_RX_CFG_BE_DW14_MPDU_WM   0x000007b8u
#define VENICE_HTT_RX_CFG_BE_DW15_MSDU_WM   0x000155cau

static inline uint32_t
venice_htt_encode_rx_tlv_dw6(uint32_t host_flags)
{
	return (host_flags & 0x3fu) |
	    (((host_flags >> 6) & 0x7fu) << 7) |
	    ((host_flags >> 7) & 0x40u);
}

static inline uint16_t
venice_htt_pack_rx_ring_cfg_v2(uint8_t *out, uint8_t ep, uint8_t mac_id_plus_1,
    uint8_t htt_ring_id, uint16_t rx_buf_size, bool filter_enable, bool stock_all_mgmt)
{
	memset(out, 0, 8u + VENICE_HTT_RX_RING_CFG_PAYLOAD);
	out[0] = ep;
	out[2] = VENICE_HTT_RX_RING_CFG_PAYLOAD;
	uint8_t *m = out + 8u;
	uint32_t dw0 = VENICE_HTT_H2T_RX_RING_CFG |
	    ((uint32_t)mac_id_plus_1 << 8) |
	    ((uint32_t)htt_ring_id << 16) |
	    (1u << 27); /* rx_buff_size valid (htt_h2t_rx_ring_cfg @ 0x3d9350) */
	venice_fig_dp_w32(m + 0x00u, dw0);
	venice_fig_dp_w32(m + 0x04u, (uint32_t)rx_buf_size);
	if (stock_all_mgmt) {
		venice_fig_dp_w32(m + 0x08u, VENICE_HTT_RX_CFG_MGMT_ALL);
		venice_fig_dp_w32(m + 0x18u, venice_htt_encode_rx_tlv_dw6(VENICE_HTT_RX_CFG_TLV_FLAGS_STOCK));
		venice_fig_dp_w32(m + 0x1cu, VENICE_HTT_RX_CFG_BE_DW7_TLV_OFF);
		venice_fig_dp_w32(m + 0x20u, VENICE_HTT_RX_CFG_BE_DW8_MPDU_OFF);
		venice_fig_dp_w32(m + 0x2cu, VENICE_HTT_RX_CFG_BE_DW11_WMASK_EN);
		venice_fig_dp_w32(m + 0x38u, VENICE_HTT_RX_CFG_BE_DW14_MPDU_WM);
		venice_fig_dp_w32(m + 0x3cu, VENICE_HTT_RX_CFG_BE_DW15_MSDU_WM);
	} else if (filter_enable) {
		venice_fig_dp_w32(m + 0x08u, VENICE_HTT_RX_CFG_FP_MGMT_ALL);
		venice_fig_dp_w32(m + 0x18u, venice_htt_encode_rx_tlv_dw6(VENICE_HTT_RX_CFG_TLV_FLAGS_BE));
	}
	return 8u + VENICE_HTT_RX_RING_CFG_PAYLOAD;
}

static inline uint16_t
venice_htt_pack_rx_ring_cfg_ex(uint8_t *out, uint8_t ep, uint8_t pdev_id,
    uint8_t htt_ring_id, uint16_t rx_buf_size, bool filter_enable)
{
	return venice_htt_pack_rx_ring_cfg_v2(out, ep, pdev_id, htt_ring_id, rx_buf_size,
	    filter_enable, false);
}

static inline uint16_t
venice_htt_pack_rx_ring_cfg(uint8_t *out, uint8_t ep, uint8_t pdev_id,
    uint8_t htt_ring_id, uint16_t rx_buf_size)
{
	return venice_htt_pack_rx_ring_cfg_ex(out, ep, pdev_id, htt_ring_id, rx_buf_size, false);
}

/* Host-testable HTT/DP TX & RX data-ring descriptor path for XNU en0 ifnet bridge.
 * Strictly decoupled from live DMA until on-device scan confirms ap > 0 and
 * venice-fig-ifnet (net.o/lx.o/sta.o) is linked alongside wifi.o. */
#define VENICE_FIG_DP_TX_RING_NENT      32u
#define VENICE_FIG_DP_TX_BUF_SIZE       1600u /* >= HAKIOS_NET_FRAME_MAX (1514) + header headroom */
#define VENICE_FIG_DP_ETH_MAX           1514u
#define VENICE_FIG_DP_ETH_MIN           14u

struct venice_fig_dp_tx_desc {
	uint32_t iova_lo;
	uint32_t iova_hi;
	uint32_t len_flags; /* [15:0]=len, [16]=valid, [17]=eapol */
	uint32_t cookie;    /* [15:0]=slot+1, [31:16]=peer_epoch low16 */
};

struct venice_fig_dp_tx_ring {
	uint64_t radio_epoch;
	uint64_t peer_epoch;
	uint64_t iova_base;
	uint32_t hp; /* host producer index (0..NENT-1) */
	uint32_t tp; /* firmware consumer index (0..NENT-1) */
	uint32_t inflight;
	uint64_t accepted;
	uint64_t completed;
	uint64_t dropped;
	struct venice_fig_dp_tx_desc desc[VENICE_FIG_DP_TX_RING_NENT];
	uint8_t bufs[VENICE_FIG_DP_TX_RING_NENT][VENICE_FIG_DP_TX_BUF_SIZE];
};

static inline bool
venice_fig_dp_eth_type_ok(const uint8_t *eth, size_t len, bool allow_eapol)
{
	if (!eth || len < VENICE_FIG_DP_ETH_MIN || len > VENICE_FIG_DP_ETH_MAX) return false;
	uint16_t et = (uint16_t)(((uint16_t)eth[12] << 8) | (uint16_t)eth[13]);
	if (et == 0x0800u || et == 0x0806u || et == 0x86ddu) return true;
	return allow_eapol && et == 0x888eu;
}

static inline void
venice_fig_dp_tx_ring_init(struct venice_fig_dp_tx_ring *r, uint64_t iova_base,
    uint64_t radio_epoch, uint64_t peer_epoch)
{
	if (!r) return;
	memset(r, 0, sizeof(*r));
	r->iova_base = iova_base;
	r->radio_epoch = radio_epoch;
	r->peer_epoch = peer_epoch;
}

/* Copy ordinary Ethernet (or opt-in EAPOL) frame into owning TX ring slot & advance HP. */
static inline int
venice_fig_dp_tx_enqueue(struct venice_fig_dp_tx_ring *r,
    uint64_t radio_epoch, uint64_t peer_epoch,
    const uint8_t *eth, size_t len, bool allow_eapol, uint32_t *out_cookie)
{
	if (!r || !venice_fig_dp_eth_type_ok(eth, len, allow_eapol)) {
		if (r) r->dropped++;
		return -22; /* EINVAL */
	}
	if (r->radio_epoch != radio_epoch || r->peer_epoch != peer_epoch) {
		r->dropped++;
		return -116; /* ESTALE */
	}
	if (r->inflight >= VENICE_FIG_DP_TX_RING_NENT) {
		r->dropped++;
		return -28; /* ENOSPC */
	}
	uint32_t slot = r->hp;
	uint64_t biova = r->iova_base + (uint64_t)slot * VENICE_FIG_DP_TX_BUF_SIZE;
	uint16_t et = (uint16_t)(((uint16_t)eth[12] << 8) | (uint16_t)eth[13]);
	uint32_t cookie = (slot + 1u) | ((uint32_t)(peer_epoch & 0xffffu) << 16);
	memcpy(r->bufs[slot], eth, len);
	r->desc[slot].iova_lo = (uint32_t)(biova & 0xffffffffULL);
	r->desc[slot].iova_hi = (uint32_t)(biova >> 32);
	r->desc[slot].len_flags = (uint32_t)len | (1u << 16) | (et == 0x888eu ? (1u << 17) : 0u);
	r->desc[slot].cookie = cookie;
	r->hp = (slot + 1u) % VENICE_FIG_DP_TX_RING_NENT;
	r->inflight++;
	r->accepted++;
	if (out_cookie) *out_cookie = cookie;
	return 0;
}

/* Reclaim one completed TX descriptor at ring TP. Returns 0 on reclaim, -11 if empty. */
static inline int
venice_fig_dp_tx_complete_one(struct venice_fig_dp_tx_ring *r, uint32_t *out_cookie)
{
	if (!r || r->inflight == 0u) return -11;
	uint32_t slot = r->tp;
	if ((r->desc[slot].len_flags & (1u << 16)) == 0u) return -11;
	if (out_cookie) *out_cookie = r->desc[slot].cookie;
	r->desc[slot].len_flags = 0u;
	r->desc[slot].cookie = 0u;
	r->tp = (slot + 1u) % VENICE_FIG_DP_TX_RING_NENT;
	r->inflight--;
	r->completed++;
	return 0;
}

/* Deliver one RXDMA_DST entry -> lookup RX buf -> validate Ethernet frame -> invoke sink -> recycle. */
typedef void (*venice_fig_dp_rx_sink_fn)(void *ctx, uint8_t mac_id, const uint8_t *eth, size_t len);

static inline int
venice_fig_dp_rx_deliver_entry(struct venice_fig_dp_state *dp, const uint8_t dst_entry[48],
    bool allow_eapol, venice_fig_dp_rx_sink_fn sink, void *sink_ctx)
{
	if (!dp || !dp->ready || !dp->dma_va || dp->dma_alloc_sz < VENICE_FIG_DP_DMA_BYTES || !dst_entry) {
		return -22;
	}
	uint32_t dw0 = venice_fig_dp_r32(dst_entry + 0x00u);
	uint32_t dw1 = venice_fig_dp_r32(dst_entry + 0x04u);
	uint32_t dw2 = venice_fig_dp_r32(dst_entry + 0x08u);
	if (dw0 == 0u && dw1 == 0u) return -11;
	if ((dw2 >> 31) != 0u) return -5; /* EIO: RX error bit set */
	uint32_t cookie = (dw1 >> 12) & 0xfffffu;
	uint8_t mac_id = (uint8_t)((cookie >> 16) & 1u);
	uint32_t slot1 = cookie & 0xffffu;
	uint16_t flen = (uint16_t)(dw2 & 0x3fffu);
	if (slot1 == 0u || slot1 > VENICE_FIG_DP_RXBUF_COUNT || flen > VENICE_FIG_DP_RXBUF_SIZE) {
		return -22;
	}
	if (mac_id >= dp->mac_rings) return -22;
	uint32_t bufs_off = (mac_id == 0u) ? VENICE_FIG_DP_OFF_RXBUFS : VENICE_FIG_DP_OFF_RXBUFS1;
	uint32_t ring_off = (mac_id == 0u) ? VENICE_FIG_DP_OFF_RXDMA_BUF : VENICE_FIG_DP_OFF_RXDMA_BUF1;
	uint32_t hp_off = (mac_id == 0u) ? VENICE_FIG_DP_OFF_HP_BUF : VENICE_FIG_DP_OFF_HP_BUF1;
	const uint8_t *buf = dp->dma_va + bufs_off + (uint32_t)(slot1 - 1u) * VENICE_FIG_DP_RXBUF_SIZE;
	if (!venice_fig_dp_eth_type_ok(buf, flen, allow_eapol)) return -22;
	if (sink) sink(sink_ctx, mac_id, buf, flen);
	/* Recycle buffer descriptor and bump shadow HP (2 dwords per RXDMA_BUF entry). */
	uint32_t hp_dw = venice_fig_dp_r32(dp->dma_va + hp_off);
	uint32_t ring_dw = VENICE_FIG_DP_RXDMA_BUF_NENT * (VENICE_FIG_DP_RXDMA_BUF_ESZ / 4u);
	uint32_t esz_dw = VENICE_FIG_DP_RXDMA_BUF_ESZ / 4u;
	uint32_t idx = (hp_dw % ring_dw) / esz_dw;
	uint64_t biova = dp->iova_base + bufs_off + (uint64_t)(slot1 - 1u) * VENICE_FIG_DP_RXBUF_SIZE;
	uint8_t *ent = dp->dma_va + ring_off + idx * VENICE_FIG_DP_RXDMA_BUF_ESZ;
	venice_fig_dp_w32(ent, (uint32_t)(biova & 0xffffffffULL));
	venice_fig_dp_w32(ent + 4u, (uint32_t)((biova >> 32) & 0xffu) |
	    ((VENICE_FIG_DP_RX_BUF_RBM_SW1 & 0xfu) << 8) | (cookie << 12));
	venice_fig_dp_w32(dp->dma_va + hp_off, (hp_dw + esz_dw) % ring_dw);
	return 0;
}

/* Classify IPv4 UDP port inside an ordinary Ethernet frame (e.g. DHCP 67/68, DNS 53). */
static inline bool
venice_fig_dp_is_ipv4_udp_port(const uint8_t *eth, size_t len, uint16_t port)
{
	if (!eth || len < 14u + 20u + 8u) return false;
	if (eth[12] != 0x08u || eth[13] != 0x00u) return false;
	const uint8_t *ip = eth + 14u;
	if ((ip[0] >> 4) != 4u) return false;
	size_t ihl = (size_t)(ip[0] & 0x0fu) * 4u;
	if (ihl < 20u || 14u + ihl + 8u > len || ip[9] != 17u) return false;
	const uint8_t *udp = ip + ihl;
	uint16_t sport = (uint16_t)(((uint16_t)udp[0] << 8) | (uint16_t)udp[1]);
	uint16_t dport = (uint16_t)(((uint16_t)udp[2] << 8) | (uint16_t)udp[3]);
	return sport == port || dport == port;
}

#endif /* VENICE_FIG_DP_H */
