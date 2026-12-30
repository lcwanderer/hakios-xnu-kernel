/* SPDX-License-Identifier: APSL-2.0 */
/* Exact WCN8841 (Fig v2) Copy-Engine / SRNG v3 + HTC transport primitives.
 * All offsets, bitfields, ring sizes, and service mappings are extracted
 * directly from stock qca_cld3_fig_v2.ko (SHA-256 644a7c74...):
 *   - hif_write32_mb_reg_window (0x4a5ee4): BAR0+0x3278 = 0x40000000 | (off>>19),
 *     512 KB aperture at BAR0+0x80000 + (off & 0x7ffff)
 *   - hw_srng_table_fig (.data+0xcdc8, 29 x 36 B):
 *       [8]  CE_SRC:        R0=0x01b80000 R2=0x01b80400 stride=0x2000 esz=4w
 *       [9]  CE_DST:        R0=0x01b81000 R2=0x01b81400 stride=0x2000 esz=2w
 *       [10] CE_DST_STATUS: R0=0x01b81058 R2=0x01b81408 stride=0x2000 esz=4w id=0x64+pipe
 *   - hal_fig_attach (0x45983c), hal_srng_src_hw_init_generic (0x45a6e8),
 *     hal_srng_dst_hw_init_fig (0x45a22c), hal_srng_setup_idx (0x44b7e0)
 *   - host_ce_config_wlan_kiwi (.data+0x612b0), target_service_to_ce_map_kiwi:
 *       CE0: SRC  nent=16  max=2048  (HTC ctrl H2T, svc=0x0001)
 *       CE1: DST  nent=512 max=2048  (HTT data T2H, svc=0x0300)
 *       CE2: DST  nent=256 max=3520  (HTC ctrl + WMI T2H, svc=0x0001/0x0100)
 *       CE3: SRC  nent=32  max=3520  (WMI ctrl H2T, svc=0x0100)
 *   - ce_send_nolock_srng (0x44d6f8), ce_recv_buf_enqueue_srng (0x44dca4),
 *     ce_completed_recv_next_nolock_srng (0x44df58)
 */
#ifndef VENICE_FIG_CE_H
#define VENICE_FIG_CE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define VENICE_FIG_BAR_WIN_REG       0x3278u
#define VENICE_FIG_BAR_WIN_BASE      0x80000u
#define VENICE_FIG_BAR_WIN_SIZE      0x80000u
#define VENICE_FIG_BAR_WIN_EN        0x40000000u

#define VENICE_FIG_CE_WIN_BASE       0x01b80000u
#define VENICE_FIG_CE_WIN_ID         (VENICE_FIG_CE_WIN_BASE >> 19) /* 0x37 */
#define VENICE_FIG_CE_WIN_VAL        (VENICE_FIG_BAR_WIN_EN | VENICE_FIG_CE_WIN_ID)
#define VENICE_FIG_CE_STRIDE         0x2000u

#define VENICE_FIG_CE_SRC_R0(p)      (0x01b80000u + (uint32_t)(p) * VENICE_FIG_CE_STRIDE)
#define VENICE_FIG_CE_SRC_R2(p)      (0x01b80400u + (uint32_t)(p) * VENICE_FIG_CE_STRIDE)
#define VENICE_FIG_CE_DST_R0(p)      (0x01b81000u + (uint32_t)(p) * VENICE_FIG_CE_STRIDE)
#define VENICE_FIG_CE_DST_R2(p)      (0x01b81400u + (uint32_t)(p) * VENICE_FIG_CE_STRIDE)
#define VENICE_FIG_CE_STS_R0(p)      (0x01b81058u + (uint32_t)(p) * VENICE_FIG_CE_STRIDE)
#define VENICE_FIG_CE_STS_R2(p)      (0x01b81408u + (uint32_t)(p) * VENICE_FIG_CE_STRIDE)
#define VENICE_FIG_CE_STS_RING_ID(p) (0x64u + (uint32_t)(p))

/* Common SRNG R0 offsets from hal_fig_attach (0x45985c..0x4598f8) */
#define VENICE_SRNG_R0_BASE_LSB      0x00u
#define VENICE_SRNG_R0_BASE_MSB      0x04u /* bits[7:0]=addr_hi, bits[27:8]=ring_size_words */
#define VENICE_SRNG_R0_ID            0x08u /* SRC: entry_sz_w; DST: (ring_id<<8)|entry_sz_w */
#define VENICE_SRNG_R0_MISC          0x10u /* bit 6 = SRNG_ENABLE; SRC bit 1 = TP_ADDR_EN */
#define VENICE_SRNG_DST_R0_HP_LSB    0x14u /* DST (CE_DST_STATUS): HP_ADDR [x19,#0x228] */
#define VENICE_SRNG_DST_R0_HP_MSB    0x18u /* DST (CE_DST_STATUS): HP_ADDR [x19,#0x22c] */
#define VENICE_SRNG_SRC_R0_TP_LSB    0x1cu /* SRC (CE_SRC/CE_DST): TP_ADDR [x19,#0x270] */
#define VENICE_SRNG_SRC_R0_TP_MSB    0x20u /* SRC (CE_SRC/CE_DST): TP_ADDR [x19,#0x274] */
#define VENICE_SRNG_R0_DST_INT_SETUP 0x24u
#define VENICE_SRNG_R0_SRC_INT_IX0   0x30u
#define VENICE_SRNG_R0_SRC_INT_IX1   0x34u
#define VENICE_SRNG_R0_CE_LOW_THRESH 0x40u /* CE_DST only, bits[2:0] */
#define VENICE_SRNG_R0_MSI1_LSB      0x48u
#define VENICE_SRNG_R0_MSI1_MSB      0x4cu
#define VENICE_SRNG_R0_MSI1_DATA     0x50u
#define VENICE_SRNG_R0_CE_MAX_BUF    0xb0u /* CE_DST only, bits[15:0] */

#define VENICE_SRNG_DST_MISC_ENABLE  0x40u /* hal_srng_dst_hw_init_fig (0x45a6b8) */
#define VENICE_SRNG_SRC_MISC_ENABLE  0x42u /* hal_srng_src_hw_init_generic (0x45aac8) */

/* Isolated DMA aperture strictly between MEM/M3/AUX (0x91000000..0x91ffffff),
 * WMI MEM (0x92100000..), DP (0x93000000..), and BHIE_RXVEC RDDM (0x94000000..0x94603fff). */
#define VENICE_FIG_CE_IOVA           0x92000000ULL
#define VENICE_FIG_CE_DMA_BYTES      0x80000u /* 512 KB (128 x 4 KB pages) */

/* Ring geometries (fig_tbl_host[0] for dl=0, fig_tbl_host[1] for dl=1) */
#define VENICE_FIG_CE0_NENT          16u
#define VENICE_FIG_CE0_NENT_DL       32u
#define VENICE_FIG_CE0_BUF_COUNT     16u
#define VENICE_FIG_CE0_MAX_BUF       2048u
#define VENICE_FIG_CE1_NENT          512u
#define VENICE_FIG_CE1_MAX_BUF       2048u
#define VENICE_FIG_CE1_POST_BUFS     32u
#define VENICE_FIG_CE2_NENT          256u
#define VENICE_FIG_CE2_MAX_BUF       3520u
#define VENICE_FIG_CE2_BUF_STRIDE    4096u
#define VENICE_FIG_CE2_POST_BUFS     32u
#define VENICE_FIG_CE3_NENT          32u
#define VENICE_FIG_CE3_MAX_BUF       3520u
#define VENICE_FIG_CE3_BUF_STRIDE    4096u
#define VENICE_FIG_CE4_NENT          8u
#define VENICE_FIG_CE4_NENT_DL       256u
#define VENICE_FIG_CE4_BUF_COUNT_DL  32u
#define VENICE_FIG_CE4_MAX_BUF       256u
#define VENICE_FIG_CE5_NENT_DL       32u
#define VENICE_FIG_CE5_POST_BUFS_DL  16u
#define VENICE_FIG_CE5_MAX_BUF       256u

/* Offsets inside the single 512 KB contiguous CE DMA allocation */
#define VENICE_FIG_CE_OFF_META       0x00000u
#define VENICE_FIG_CE_OFF_CE0_RING   0x01000u /* dl=0: 16*16=256 B; dl=1: 32*16=512 B */
#define VENICE_FIG_CE_OFF_CE1_DST    0x02000u /* 512 * 8 = 4096 B */
#define VENICE_FIG_CE_OFF_CE1_STS    0x03000u /* 512 * 16 = 8192 B */
#define VENICE_FIG_CE_OFF_CE2_DST    0x05000u /* 256 * 8 = 2048 B */
#define VENICE_FIG_CE_OFF_CE2_STS    0x06000u /* 256 * 16 = 4096 B */
#define VENICE_FIG_CE_OFF_CE3_RING   0x07000u /* 32 * 16 = 512 B */
#define VENICE_FIG_CE_OFF_CE4_RING   0x07400u /* dl=0: 8 * 16 = 128 B */
#define VENICE_FIG_CE_OFF_CE4_BUFS   0x07800u /* dl=0: 8 * 256 = 2048 B */
#define VENICE_FIG_CE_OFF_CE0_BUFS   0x08000u /* 16 * 2048 = 32 KB (circular idx % 16) */
#define VENICE_FIG_CE_OFF_CE1_BUFS   0x10000u /* 32 * 2048 = 64 KB */
#define VENICE_FIG_CE_OFF_CE2_BUFS   0x20000u /* 32 * 4096 = 128 KB */
#define VENICE_FIG_CE_OFF_CE3_BUFS   0x40000u /* 32 * 4096 = 128 KB */
/* Dedicated direct_link=1 region [0x60000, 0x80000), 4 KB page-aligned */
#define VENICE_FIG_CE_OFF_CE4_RING_DL 0x60000u /* 256 * 16 = 4096 B */
#define VENICE_FIG_CE_OFF_CE4_BUFS_DL 0x61000u /* 32 * 256 = 8192 B (circular idx % 32) */
#define VENICE_FIG_CE_OFF_CE5_DST     0x63000u /* 32 * 8 = 256 B */
#define VENICE_FIG_CE_OFF_CE5_STS     0x64000u /* 32 * 16 = 512 B */
#define VENICE_FIG_CE_OFF_CE5_BUFS    0x65000u /* 16 * 256 = 4096 B */

/* Meta-page 64 B-spaced pointer writeback slots */
#define VENICE_FIG_CE_META_CE0_TP    0x000u
#define VENICE_FIG_CE_META_CE1_DSTTP 0x040u
#define VENICE_FIG_CE_META_CE1_STSHP 0x080u
#define VENICE_FIG_CE_META_CE2_DSTTP 0x0c0u
#define VENICE_FIG_CE_META_CE2_STSHP 0x100u
#define VENICE_FIG_CE_META_CE3_TP    0x140u
#define VENICE_FIG_CE_META_CE4_TP    0x180u
#define VENICE_FIG_CE_META_CE5_DSTTP 0x1c0u
#define VENICE_FIG_CE_META_CE5_STSHP 0x200u

/* Compile-time non-overlap, bounds, and circular-index assertions */
_Static_assert(VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE5_STSHP + 64u <= VENICE_FIG_CE_OFF_CE0_RING,
    "CE meta slots overlap CE0 ring");
_Static_assert(VENICE_FIG_CE_OFF_CE0_RING + VENICE_FIG_CE0_NENT_DL * 16u <= VENICE_FIG_CE_OFF_CE1_DST,
    "CE0 dl=1 ring overlaps CE1 DST");
_Static_assert(VENICE_FIG_CE_OFF_CE1_DST + VENICE_FIG_CE1_NENT * 8u <= VENICE_FIG_CE_OFF_CE1_STS,
    "CE1 DST overlaps CE1 STS");
_Static_assert(VENICE_FIG_CE_OFF_CE1_STS + VENICE_FIG_CE1_NENT * 16u <= VENICE_FIG_CE_OFF_CE2_DST,
    "CE1 STS overlaps CE2 DST");
_Static_assert(VENICE_FIG_CE_OFF_CE2_DST + VENICE_FIG_CE2_NENT * 8u <= VENICE_FIG_CE_OFF_CE2_STS,
    "CE2 DST overlaps CE2 STS");
_Static_assert(VENICE_FIG_CE_OFF_CE2_STS + VENICE_FIG_CE2_NENT * 16u <= VENICE_FIG_CE_OFF_CE3_RING,
    "CE2 STS overlaps CE3 ring");
_Static_assert(VENICE_FIG_CE_OFF_CE3_RING + VENICE_FIG_CE3_NENT * 16u <= VENICE_FIG_CE_OFF_CE4_RING,
    "CE3 ring overlaps CE4 dl=0 ring");
_Static_assert(VENICE_FIG_CE_OFF_CE4_RING + VENICE_FIG_CE4_NENT * 16u <= VENICE_FIG_CE_OFF_CE4_BUFS,
    "CE4 dl=0 ring overlaps CE4 dl=0 bufs");
_Static_assert(VENICE_FIG_CE_OFF_CE4_BUFS + VENICE_FIG_CE4_NENT * VENICE_FIG_CE4_MAX_BUF <= VENICE_FIG_CE_OFF_CE0_BUFS,
    "CE4 dl=0 bufs overlap CE0 bufs");
_Static_assert(VENICE_FIG_CE_OFF_CE0_BUFS + VENICE_FIG_CE0_BUF_COUNT * VENICE_FIG_CE0_MAX_BUF <= VENICE_FIG_CE_OFF_CE1_BUFS,
    "CE0 bufs overlap CE1 bufs");
_Static_assert(VENICE_FIG_CE_OFF_CE1_BUFS + VENICE_FIG_CE1_POST_BUFS * VENICE_FIG_CE1_MAX_BUF <= VENICE_FIG_CE_OFF_CE2_BUFS,
    "CE1 bufs overlap CE2 bufs");
_Static_assert(VENICE_FIG_CE_OFF_CE2_BUFS + VENICE_FIG_CE2_POST_BUFS * VENICE_FIG_CE2_BUF_STRIDE <= VENICE_FIG_CE_OFF_CE3_BUFS,
    "CE2 bufs overlap CE3 bufs");
_Static_assert(VENICE_FIG_CE_OFF_CE3_BUFS + VENICE_FIG_CE3_NENT * VENICE_FIG_CE3_BUF_STRIDE <= VENICE_FIG_CE_OFF_CE4_RING_DL,
    "CE3 bufs overlap CE4 dl=1 ring");
_Static_assert(VENICE_FIG_CE_OFF_CE4_RING_DL + VENICE_FIG_CE4_NENT_DL * 16u <= VENICE_FIG_CE_OFF_CE4_BUFS_DL,
    "CE4 dl=1 ring overlaps CE4 dl=1 bufs");
_Static_assert(VENICE_FIG_CE_OFF_CE4_BUFS_DL + VENICE_FIG_CE4_BUF_COUNT_DL * VENICE_FIG_CE4_MAX_BUF <= VENICE_FIG_CE_OFF_CE5_DST,
    "CE4 dl=1 bufs overlap CE5 DST");
_Static_assert(VENICE_FIG_CE_OFF_CE5_DST + VENICE_FIG_CE5_NENT_DL * 8u <= VENICE_FIG_CE_OFF_CE5_STS,
    "CE5 DST overlaps CE5 STS");
_Static_assert(VENICE_FIG_CE_OFF_CE5_STS + VENICE_FIG_CE5_NENT_DL * 16u <= VENICE_FIG_CE_OFF_CE5_BUFS,
    "CE5 STS overlaps CE5 bufs");
_Static_assert(VENICE_FIG_CE_OFF_CE5_BUFS + VENICE_FIG_CE5_POST_BUFS_DL * VENICE_FIG_CE5_MAX_BUF <= VENICE_FIG_CE_DMA_BYTES,
    "CE5 bufs exceed VENICE_FIG_CE_DMA_BYTES");
_Static_assert(VENICE_FIG_CE_IOVA + VENICE_FIG_CE_DMA_BYTES <= 0x92100000ULL,
    "CE DMA aperture overlaps WMI MEM region");
_Static_assert(VENICE_FIG_CE_IOVA + VENICE_FIG_CE_DMA_BYTES <= 0x94000000ULL,
    "CE DMA aperture overlaps RDDM region");
_Static_assert((VENICE_FIG_CE0_NENT_DL % VENICE_FIG_CE0_BUF_COUNT) == 0u,
    "CE0 dl=1 nent must be a multiple of buf count");
_Static_assert((VENICE_FIG_CE4_NENT_DL % VENICE_FIG_CE4_BUF_COUNT_DL) == 0u,
    "CE4 dl=1 nent must be a multiple of buf count");
_Static_assert((VENICE_FIG_CE5_NENT_DL % VENICE_FIG_CE5_POST_BUFS_DL) == 0u,
    "CE5 dl=1 nent must be a multiple of post bufs");
_Static_assert((VENICE_FIG_CE5_NENT_DL % 4u) == 0u,
    "CE5 dl=1 nent must align to 64 B status cache line");

/* HTC control framing & IDs */
#define VENICE_HTC_HDR_BYTES         8u
#define VENICE_HTC_EP_CTRL           0u
#define VENICE_HTC_MSG_READY         1u
#define VENICE_HTC_MSG_CONNECT_SVC   2u
#define VENICE_HTC_MSG_CONNECT_RESP  3u
#define VENICE_HTC_MSG_SETUP_CMP     4u
#define VENICE_HTC_MSG_SETUP_CMP_EX  5u
#define VENICE_HTC_MSG_READY_EX      6u
#define VENICE_HTC_SVC_CTRL_RSVD     0x0001u
#define VENICE_HTC_SVC_WMI_CTRL      0x0100u
#define VENICE_HTC_SVC_HTT_DATA      0x0300u
#define VENICE_HTC_CONN_FLAG_NO_CRED 0x0008u /* htt_soc_initialize @ 0x3ddc44 */

/* Exact Fig v2 descriptor packing/unpacking
 * (ce_send_nolock_srng @ 0x44d7d4..0x44d800:
 *   dw0 = iova_lo
 *   dw1 = ((iova >> 32) & 0xff) | (byte_swap << 9) | (gather << 11) | (nbytes << 16)
 *   dw2 = meta_info (transfer_id) & 0xffff
 *   dw3 = 0) */
static inline void
venice_fig_ce_pack_src(uint32_t *desc, uint64_t iova, uint16_t nbytes, uint16_t meta_info)
{
	uint32_t dw1 = ((uint32_t)(iova >> 32) & 0xffu) | ((uint32_t)nbytes << 16);
	desc[0] = (uint32_t)(iova & 0xffffffffULL);
	desc[1] = dw1;
	desc[2] = (uint32_t)meta_info;
	desc[3] = 0u;
}

static inline void
venice_fig_ce_pack_dst(uint32_t *desc, uint64_t iova)
{
	desc[0] = (uint32_t)(iova & 0xffffffffULL);
	desc[1] = (uint32_t)(iova >> 32) & 0xffu;
}

static inline uint16_t
venice_fig_ce_sts_len(const uint32_t *desc)
{
	return (uint16_t)(desc[0] >> 16);
}

static inline uint16_t
venice_fig_ce_sts_meta(const uint32_t *desc)
{
	return (uint16_t)(desc[1] & 0xffffu);
}

static inline void
venice_fig_ce_sts_clear(uint32_t *desc)
{
	desc[0] &= 0x0000ffffu;
	desc[1] &= 0xffff0000u;
}

static inline uint32_t
venice_fig_ce_win_off(uint32_t target_reg)
{
	return target_reg & (VENICE_FIG_BAR_WIN_SIZE - 1u);
}

struct venice_fig_ce_ops {
	void *ctx;
	uint32_t (*rd32)(void *ctx, uint32_t win_off);
	void (*wr32)(void *ctx, uint32_t win_off, uint32_t val);
	void (*flush)(void *ctx, const void *va, size_t len);
	void (*clean)(void *ctx, const void *va, size_t len);
	void (*inval)(void *ctx, void *va, size_t len);
	void (*barrier)(void *ctx);
};

struct venice_fig_ce_state {
	bool active;
	bool win_saved;
	bool direct_link;
	uint32_t orig_remap;
	uint64_t iova_base;
	uint8_t *dma_va;
	size_t dma_alloc_sz;
	uint32_t ce0_hp; /* entry index */
	uint32_t ce1_dst_hp;
	uint32_t ce1_sts_tp;
	uint32_t ce2_dst_hp;
	uint32_t ce2_sts_tp;
	uint32_t ce3_hp;
	uint32_t ce4_hp;
	uint32_t ce5_dst_hp;
	uint32_t ce5_sts_tp;
	uint32_t ce1_rx_cnt;
	uint32_t ce2_rx_cnt;
	uint32_t ce5_rx_cnt;
	uint32_t ce0_tx_cnt;
	uint32_t ce3_tx_cnt;
	uint32_t ce4_tx_cnt;
};

static inline uint32_t
venice_fig_ce_ctrl_tx_pipe(const struct venice_fig_ce_state *st)
{
	return (st && st->direct_link) ? 4u : 0u;
}

static inline void
venice_fig_ce_init_src_ring(const struct venice_fig_ce_ops *ops, uint32_t pipe,
    uint64_t ring_iova, uint32_t nent, uint64_t tp_iova)
{
	uint32_t r0 = venice_fig_ce_win_off(VENICE_FIG_CE_SRC_R0(pipe));
	uint32_t r2 = venice_fig_ce_win_off(VENICE_FIG_CE_SRC_R2(pipe));
	uint32_t ring_words = nent * 4u;
	uint32_t base_msb = (uint32_t)(((ring_iova >> 32) & 0xffULL) | ((uint64_t)(ring_words & 0xfffffu) << 8));

	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_MSI1_LSB, 0u);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_MSI1_MSB, 0u);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_MSI1_DATA, 0u);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_BASE_LSB, (uint32_t)(ring_iova & 0xffffffffULL));
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_BASE_MSB, base_msb);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_ID, 4u);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_SRC_INT_IX0, 0u);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_SRC_INT_IX1, 0u);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_SRC_R0_TP_LSB, (uint32_t)(tp_iova & 0xffffffffULL));
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_SRC_R0_TP_MSB, (uint32_t)(tp_iova >> 32));
	ops->wr32(ops->ctx, r2 + 0x00u, 0u);
	ops->wr32(ops->ctx, r2 + 0x04u, 0u);
	ops->wr32(ops->ctx, r0 + VENICE_SRNG_R0_MISC, VENICE_SRNG_SRC_MISC_ENABLE);
}

static inline void
venice_fig_ce_init_dst_ring(const struct venice_fig_ce_ops *ops, uint32_t pipe,
    uint64_t dst_iova, uint32_t nent, uint16_t max_buf, uint64_t dst_tp_iova,
    uint64_t sts_iova, uint64_t sts_hp_iova)
{
	uint32_t dr0 = venice_fig_ce_win_off(VENICE_FIG_CE_DST_R0(pipe));
	uint32_t dr2 = venice_fig_ce_win_off(VENICE_FIG_CE_DST_R2(pipe));
	uint32_t sr0 = venice_fig_ce_win_off(VENICE_FIG_CE_STS_R0(pipe));
	uint32_t sr2 = venice_fig_ce_win_off(VENICE_FIG_CE_STS_R2(pipe));
	uint32_t dst_words = nent * 2u;
	uint32_t sts_words = nent * 4u;
	uint32_t dst_msb = (uint32_t)(((dst_iova >> 32) & 0xffULL) | ((uint64_t)(dst_words & 0xfffffu) << 8));
	uint32_t sts_msb = (uint32_t)(((sts_iova >> 32) & 0xffULL) | ((uint64_t)(sts_words & 0xfffffu) << 8));
	uint32_t sts_id = 4u | (VENICE_FIG_CE_STS_RING_ID(pipe) << 8);

	/* CE_DST (type 9: SRC ring direction for host-posted RX buffers) */
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_MSI1_LSB, 0u);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_MSI1_MSB, 0u);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_MSI1_DATA, 0u);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_BASE_LSB, (uint32_t)(dst_iova & 0xffffffffULL));
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_BASE_MSB, dst_msb);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_ID, 2u);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_SRC_INT_IX0, 0u);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_SRC_INT_IX1, 0u);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_SRC_R0_TP_LSB, (uint32_t)(dst_tp_iova & 0xffffffffULL));
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_SRC_R0_TP_MSB, (uint32_t)(dst_tp_iova >> 32));
	ops->wr32(ops->ctx, dr2 + 0x00u, 0u);
	ops->wr32(ops->ctx, dr2 + 0x04u, 0u);
	ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_MISC, VENICE_SRNG_SRC_MISC_ENABLE);
	/* hal_srng_setup_idx (0x44bec0..0x44bf44): CE_DST max buffer length & low_thresh */
	{
		uint32_t v = ops->rd32(ops->ctx, dr0 + VENICE_SRNG_R0_CE_MAX_BUF);
		ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_CE_MAX_BUF, (v & 0xffff0000u) | (uint32_t)max_buf);
		v = ops->rd32(ops->ctx, dr0 + VENICE_SRNG_R0_CE_LOW_THRESH);
		ops->wr32(ops->ctx, dr0 + VENICE_SRNG_R0_CE_LOW_THRESH, (v & 0xfffffff8u) | 4u);
		(void)ops->rd32(ops->ctx, dr0 + VENICE_SRNG_R0_CE_LOW_THRESH);
	}

	/* CE_DST_STATUS (type 10: DST ring direction, hal_srng_dst_hw_init_fig 0x45a22c) */
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_MISC,
	    ops->rd32(ops->ctx, sr0 + VENICE_SRNG_R0_MISC) & ~VENICE_SRNG_DST_MISC_ENABLE);
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_MSI1_LSB, 0u);
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_MSI1_MSB, 0u);
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_MSI1_DATA, 0u);
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_BASE_LSB, (uint32_t)(sts_iova & 0xffffffffULL));
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_BASE_MSB, sts_msb);
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_ID, sts_id);
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_DST_INT_SETUP, 0u);
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_DST_R0_HP_LSB, (uint32_t)(sts_hp_iova & 0xffffffffULL));
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_DST_R0_HP_MSB, (uint32_t)(sts_hp_iova >> 32));
	ops->wr32(ops->ctx, sr2 + 0x00u, 0u);
	ops->wr32(ops->ctx, sr2 + 0x04u, 0u);
	ops->wr32(ops->ctx, sr0 + VENICE_SRNG_R0_MISC, VENICE_SRNG_DST_MISC_ENABLE);
}

static inline void
venice_fig_ce_hw_setup_all(struct venice_fig_ce_state *st, const struct venice_fig_ce_ops *ops)
{
	uint64_t b = st->iova_base;
	uint8_t *va = st->dma_va;
	uint32_t ce0_nent = st->direct_link ? VENICE_FIG_CE0_NENT_DL : VENICE_FIG_CE0_NENT;
	uint32_t ce4_nent = st->direct_link ? VENICE_FIG_CE4_NENT_DL : VENICE_FIG_CE4_NENT;
	uint32_t ce4_ring_off = st->direct_link ? VENICE_FIG_CE_OFF_CE4_RING_DL : VENICE_FIG_CE_OFF_CE4_RING;

	venice_fig_ce_init_src_ring(ops, 0u, b + VENICE_FIG_CE_OFF_CE0_RING,
	    ce0_nent, b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE0_TP);
	venice_fig_ce_init_dst_ring(ops, 1u,
	    b + VENICE_FIG_CE_OFF_CE1_DST, VENICE_FIG_CE1_NENT, VENICE_FIG_CE1_MAX_BUF,
	    b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE1_DSTTP,
	    b + VENICE_FIG_CE_OFF_CE1_STS,
	    b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE1_STSHP);
	venice_fig_ce_init_dst_ring(ops, 2u,
	    b + VENICE_FIG_CE_OFF_CE2_DST, VENICE_FIG_CE2_NENT, VENICE_FIG_CE2_MAX_BUF,
	    b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE2_DSTTP,
	    b + VENICE_FIG_CE_OFF_CE2_STS,
	    b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE2_STSHP);
	venice_fig_ce_init_src_ring(ops, 3u, b + VENICE_FIG_CE_OFF_CE3_RING,
	    VENICE_FIG_CE3_NENT, b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE3_TP);
	venice_fig_ce_init_src_ring(ops, 4u, b + ce4_ring_off,
	    ce4_nent, b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE4_TP);
	if (st->direct_link) {
		venice_fig_ce_init_dst_ring(ops, 5u,
		    b + VENICE_FIG_CE_OFF_CE5_DST, VENICE_FIG_CE5_NENT_DL, VENICE_FIG_CE5_MAX_BUF,
		    b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE5_DSTTP,
		    b + VENICE_FIG_CE_OFF_CE5_STS,
		    b + VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE5_STSHP);
	}

	/* Pre-post CE1 (32 x 2048 B), CE2 (32 x 3520 B), and for dl=1 CE5 (16 x 256 B) RX buffers. */
	uint32_t *ce1_dst = (uint32_t *)(void *)(va + VENICE_FIG_CE_OFF_CE1_DST);
	for (uint32_t i = 0u; i < VENICE_FIG_CE1_POST_BUFS; i++) {
		venice_fig_ce_pack_dst(ce1_dst + i * 2u,
		    b + VENICE_FIG_CE_OFF_CE1_BUFS + (uint64_t)i * VENICE_FIG_CE1_MAX_BUF);
	}
	uint32_t *ce2_dst = (uint32_t *)(void *)(va + VENICE_FIG_CE_OFF_CE2_DST);
	for (uint32_t i = 0u; i < VENICE_FIG_CE2_POST_BUFS; i++) {
		venice_fig_ce_pack_dst(ce2_dst + i * 2u,
		    b + VENICE_FIG_CE_OFF_CE2_BUFS + (uint64_t)i * VENICE_FIG_CE2_BUF_STRIDE);
	}
	if (st->direct_link) {
		uint32_t *ce5_dst = (uint32_t *)(void *)(va + VENICE_FIG_CE_OFF_CE5_DST);
		for (uint32_t i = 0u; i < VENICE_FIG_CE5_POST_BUFS_DL; i++) {
			venice_fig_ce_pack_dst(ce5_dst + i * 2u,
			    b + VENICE_FIG_CE_OFF_CE5_BUFS + (uint64_t)i * VENICE_FIG_CE5_MAX_BUF);
		}
	}
	ops->flush(ops->ctx, va, VENICE_FIG_CE_DMA_BYTES);
	ops->barrier(ops->ctx);

	st->ce1_dst_hp = VENICE_FIG_CE1_POST_BUFS;
	st->ce2_dst_hp = VENICE_FIG_CE2_POST_BUFS;
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_DST_R2(1u)), st->ce1_dst_hp * 2u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_DST_R2(2u)), st->ce2_dst_hp * 2u);
	if (st->direct_link) {
		st->ce5_dst_hp = VENICE_FIG_CE5_POST_BUFS_DL;
		ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_DST_R2(5u)), st->ce5_dst_hp * 2u);
	}
	ops->barrier(ops->ctx);
}

static inline void
venice_fig_ce_hw_quiesce_all(const struct venice_fig_ce_ops *ops)
{
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_SRC_R0(0u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_DST_R0(1u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_STS_R0(1u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_DST_R0(2u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_STS_R0(2u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_SRC_R0(3u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_SRC_R0(4u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_DST_R0(5u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_STS_R0(5u)) + VENICE_SRNG_R0_MISC, 0u);
	ops->barrier(ops->ctx);
}

static inline int
venice_fig_ce_send_msg(struct venice_fig_ce_state *st, const struct venice_fig_ce_ops *ops,
    uint32_t pipe, const uint8_t *payload, uint16_t len, uint16_t meta_info)
{
	uint32_t nent, buf_cnt, off_ring, off_bufs, stride, *hp_ptr, *tx_cnt;
	if (!st || !st->active || !payload || len == 0u) return -22;
	if (pipe == 0u) {
		if (len > VENICE_FIG_CE0_MAX_BUF) return -90;
		nent = st->direct_link ? VENICE_FIG_CE0_NENT_DL : VENICE_FIG_CE0_NENT;
		buf_cnt = VENICE_FIG_CE0_BUF_COUNT;
		off_ring = VENICE_FIG_CE_OFF_CE0_RING;
		off_bufs = VENICE_FIG_CE_OFF_CE0_BUFS;
		stride = VENICE_FIG_CE0_MAX_BUF;
		hp_ptr = &st->ce0_hp;
		tx_cnt = &st->ce0_tx_cnt;
	} else if (pipe == 3u) {
		if (len > VENICE_FIG_CE3_MAX_BUF) return -90;
		nent = VENICE_FIG_CE3_NENT;
		buf_cnt = VENICE_FIG_CE3_NENT;
		off_ring = VENICE_FIG_CE_OFF_CE3_RING;
		off_bufs = VENICE_FIG_CE_OFF_CE3_BUFS;
		stride = VENICE_FIG_CE3_BUF_STRIDE;
		hp_ptr = &st->ce3_hp;
		tx_cnt = &st->ce3_tx_cnt;
	} else if (pipe == 4u) {
		if (len > VENICE_FIG_CE4_MAX_BUF) return -90;
		if (st->direct_link) {
			nent = VENICE_FIG_CE4_NENT_DL;
			buf_cnt = VENICE_FIG_CE4_BUF_COUNT_DL;
			off_ring = VENICE_FIG_CE_OFF_CE4_RING_DL;
			off_bufs = VENICE_FIG_CE_OFF_CE4_BUFS_DL;
		} else {
			nent = VENICE_FIG_CE4_NENT;
			buf_cnt = VENICE_FIG_CE4_NENT;
			off_ring = VENICE_FIG_CE_OFF_CE4_RING;
			off_bufs = VENICE_FIG_CE_OFF_CE4_BUFS;
		}
		stride = VENICE_FIG_CE4_MAX_BUF;
		hp_ptr = &st->ce4_hp;
		tx_cnt = &st->ce4_tx_cnt;
	} else {
		return -22;
	}
	uint32_t idx = *hp_ptr;
	uint32_t buf_slot = idx % buf_cnt;
	uint8_t *buf = st->dma_va + off_bufs + (size_t)buf_slot * stride;
	uint64_t buf_iova = st->iova_base + off_bufs + (uint64_t)buf_slot * stride;
	uint32_t *desc = (uint32_t *)(void *)(st->dma_va + off_ring) + idx * 4u;

	memcpy(buf, payload, len);
	venice_fig_ce_pack_src(desc, buf_iova, len, meta_info);
	ops->flush(ops->ctx, buf, len);
	ops->flush(ops->ctx, desc, 16u);
	ops->barrier(ops->ctx);

	idx = (idx + 1u) % nent;
	*hp_ptr = idx;
	(*tx_cnt)++;
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_SRC_R2(pipe)), idx * 4u);
	ops->barrier(ops->ctx);
	return 0;
}

static inline uint16_t
venice_fig_ce_poll_rx(struct venice_fig_ce_state *st, const struct venice_fig_ce_ops *ops,
    uint32_t pipe, uint8_t *out, uint16_t out_cap, uint16_t *meta_out)
{
	uint32_t nent, post_bufs, off_dst, off_sts, off_bufs, stride, off_hp;
	uint32_t *dst_hp, *sts_tp, *rx_cnt;
	if (!st || !st->active || !out || out_cap == 0u) return 0u;
	if (pipe == 1u) {
		nent = VENICE_FIG_CE1_NENT;
		post_bufs = VENICE_FIG_CE1_POST_BUFS;
		off_dst = VENICE_FIG_CE_OFF_CE1_DST;
		off_sts = VENICE_FIG_CE_OFF_CE1_STS;
		off_bufs = VENICE_FIG_CE_OFF_CE1_BUFS;
		stride = VENICE_FIG_CE1_MAX_BUF;
		off_hp = VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE1_STSHP;
		dst_hp = &st->ce1_dst_hp;
		sts_tp = &st->ce1_sts_tp;
		rx_cnt = &st->ce1_rx_cnt;
	} else if (pipe == 2u) {
		nent = VENICE_FIG_CE2_NENT;
		post_bufs = VENICE_FIG_CE2_POST_BUFS;
		off_dst = VENICE_FIG_CE_OFF_CE2_DST;
		off_sts = VENICE_FIG_CE_OFF_CE2_STS;
		off_bufs = VENICE_FIG_CE_OFF_CE2_BUFS;
		stride = VENICE_FIG_CE2_BUF_STRIDE;
		off_hp = VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE2_STSHP;
		dst_hp = &st->ce2_dst_hp;
		sts_tp = &st->ce2_sts_tp;
		rx_cnt = &st->ce2_rx_cnt;
	} else if (pipe == 5u && st->direct_link) {
		nent = VENICE_FIG_CE5_NENT_DL;
		post_bufs = VENICE_FIG_CE5_POST_BUFS_DL;
		off_dst = VENICE_FIG_CE_OFF_CE5_DST;
		off_sts = VENICE_FIG_CE_OFF_CE5_STS;
		off_bufs = VENICE_FIG_CE_OFF_CE5_BUFS;
		stride = VENICE_FIG_CE5_MAX_BUF;
		off_hp = VENICE_FIG_CE_OFF_META + VENICE_FIG_CE_META_CE5_STSHP;
		dst_hp = &st->ce5_dst_hp;
		sts_tp = &st->ce5_sts_tp;
		rx_cnt = &st->ce5_rx_cnt;
	} else {
		return 0u;
	}

	uint32_t idx = *sts_tp;
	uint32_t *sdesc = (uint32_t *)(void *)(st->dma_va + off_sts) + idx * 4u;
	void *hp_va = st->dma_va + off_hp;
	ops->inval(ops->ctx, hp_va, 64u);
	ops->inval(ops->ctx, sdesc, 16u);
	ops->barrier(ops->ctx);

	uint16_t nbytes = venice_fig_ce_sts_len(sdesc);
	if (nbytes == 0u) {
		return 0u;
	}
	uint16_t meta = venice_fig_ce_sts_meta(sdesc);
	uint32_t buf_slot = (*rx_cnt) % post_bufs;
	uint8_t *rx_buf = st->dma_va + off_bufs + (size_t)buf_slot * stride;
	uint64_t rx_iova = st->iova_base + off_bufs + (uint64_t)buf_slot * stride;
	ops->inval(ops->ctx, rx_buf, stride);
	ops->barrier(ops->ctx);

	uint16_t copy_len = nbytes <= out_cap ? nbytes : out_cap;
	memcpy(out, rx_buf, copy_len);
	if (meta_out) *meta_out = meta;

	/* Consume status entry and re-post RX buffer immediately.
	 * sdesc entries are 16 B (4 per 64 B cache line): do NOT dc civac on
	 * every entry (false-sharing clobbers adjacent live HW DMA entries).
	 * Zero the consumed entry now, and when (idx & 3u) == 3u clear all 4
	 * entries in the aligned 64 B line (guarding against dc ivac dropping
	 * earlier un-flushed clears) and flush the full 64 B cache line once. */
	venice_fig_ce_sts_clear(sdesc);
	if ((idx & 3u) == 3u) {
		uint32_t *sdesc_base = sdesc - (idx & 3u) * 4u;
		for (uint32_t w = 0u; w < 16u; w++) {
			sdesc_base[w] = 0u;
		}
		ops->flush(ops->ctx, sdesc_base, 64u);
	}
	*sts_tp = (idx + 1u) % nent;
	(*rx_cnt)++;

	uint32_t dhp = *dst_hp;
	uint32_t *ddesc = (uint32_t *)(void *)(st->dma_va + off_dst) + dhp * 2u;
	venice_fig_ce_pack_dst(ddesc, rx_iova);
	/* ddesc is CPU-written / HW-read (8 B, 8 per 64 B line): clean-only (dc cvac). */
	if (ops->clean != NULL) {
		ops->clean(ops->ctx, ddesc, 8u);
	} else {
		ops->flush(ops->ctx, ddesc, 8u);
	}
	ops->barrier(ops->ctx);
	*dst_hp = (dhp + 1u) % nent;

	/* CE_STS_R2+0x00 is HW HP; SW TP is at CE_STS_R2+0x04 (hal_fig_attach 0x218/0x21c). */
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_STS_R2(pipe)) + 4u, (*sts_tp) * 4u);
	ops->wr32(ops->ctx, venice_fig_ce_win_off(VENICE_FIG_CE_DST_R2(pipe)), (*dst_hp) * 2u);
	ops->barrier(ops->ctx);
	return nbytes;
}

static inline uint16_t
venice_fig_htc_pack_connect_svc_flags(uint8_t *out, uint16_t svc_id, uint8_t flags_lo,
    uint8_t credit_alloc)
{
	/* 8 B HTC header (ep=0, payload_len=8) + 8 B htc_connect_service_msg
	 * (matches qca_cld3_fig_v2.ko:htc_connect_service @ 0x14308..0x14328:
	 *  out[12]=flags_lo, out[13]=credit_alloc, out[14]=meta_len(0), out[15]=pad(0)). */
	memset(out, 0, 16u);
	out[0] = VENICE_HTC_EP_CTRL;
	out[2] = 8u; /* payload_len LE */
	out[8] = (uint8_t)(VENICE_HTC_MSG_CONNECT_SVC & 0xffu);
	out[9] = (uint8_t)(VENICE_HTC_MSG_CONNECT_SVC >> 8);
	out[10] = (uint8_t)(svc_id & 0xffu);
	out[11] = (uint8_t)(svc_id >> 8);
	out[12] = flags_lo;
	out[13] = credit_alloc;
	return 16u;
}

static inline uint16_t
venice_fig_htc_pack_connect_svc_credits(uint8_t *out, uint16_t svc_id, uint8_t credit_alloc)
{
	return venice_fig_htc_pack_connect_svc_flags(out, svc_id, 0u, credit_alloc);
}

static inline bool
venice_htc_is_trailer_only(const uint8_t *buf, uint16_t copy_len, uint16_t plen)
{
	if (!buf || copy_len < VENICE_HTC_HDR_BYTES) return false;
	uint8_t tr_len = (buf[1] & 0x02u) ? buf[4] : 0u;
	return (tr_len != 0u && plen <= (uint16_t)tr_len);
}

static inline uint16_t
venice_htt_pack_version_req(uint8_t *out, uint8_t ep)
{
	memset(out, 0, 12u);
	out[0] = ep;
	out[2] = 4u; /* 4-byte HTT_H2T_MSG_TYPE_VERSION_REQ (0x00000000) */
	return 12u;
}

#define VENICE_HTT_T2H_VERSION_CONF 0x00u
#define VENICE_HTT_T2H_PPDU_ID_FMT  0x30u /* dp_htt_ppdu_id_fmt_handler @ 0x3dcc2c */

/* Parse HTT_T2H_MSG_TYPE_VERSION_CONF (dp_htt_t2h_msg_handler @ 0x3db7e8..0x3db82c):
 *   dw0[7:0] = msg_type, dw0[15:8] = minor, dw0[23:16] = major. */
static inline bool
venice_htt_parse_version_conf(const uint8_t *buf, uint16_t copy_len, uint16_t plen,
    uint8_t *type_out, uint8_t *major_out, uint8_t *minor_out)
{
	if (!buf || copy_len < VENICE_HTC_HDR_BYTES + 4u || plen < 4u) return false;
	uint32_t w = (uint32_t)buf[8] | ((uint32_t)buf[9] << 8) |
	    ((uint32_t)buf[10] << 16) | ((uint32_t)buf[11] << 24);
	if (type_out) *type_out = (uint8_t)(w & 0xffu);
	if (minor_out) *minor_out = (uint8_t)((w >> 8) & 0xffu);
	if (major_out) *major_out = (uint8_t)((w >> 16) & 0xffu);
	return true;
}

/* Latch VERSION_CONF strictly when msg_type == 0x00; never overwrite with e.g. 0x30. */
static inline uint8_t
venice_htt_latch_version(const uint8_t *buf, uint16_t copy_len, uint16_t plen,
    bool *ver_seen, uint8_t *major_out, uint8_t *minor_out, uint8_t *last_other_out)
{
	uint8_t t = 0xffu, maj = 0u, min = 0u;
	if (!venice_htt_parse_version_conf(buf, copy_len, plen, &t, &maj, &min)) return 0xffu;
	if (t == VENICE_HTT_T2H_VERSION_CONF) {
		if (ver_seen) *ver_seen = true;
		if (major_out) *major_out = maj;
		if (minor_out) *minor_out = min;
	} else {
		if (last_other_out) *last_other_out = t;
	}
	return t;
}

static inline uint16_t
venice_fig_htc_pack_connect_wmi_credits(uint8_t *out, uint8_t credit_alloc)
{
	return venice_fig_htc_pack_connect_svc_credits(out, VENICE_HTC_SVC_WMI_CTRL, credit_alloc);
}

static inline uint16_t
venice_fig_htc_pack_setup_complete_ex(uint8_t *out)
{
	/* 8 B HTC header (ep=0, payload_len=12) + 12 B htc_setup_complete_extended_msg
	 * (matches qca_cld3_fig_v2.ko:htc_start @ 0xef3c..0xefd8:
	 *  htc_credit_flow=1 -> flags=0; max_bundle=64 is SDIO(4)/USB(5) only, 0 on PCIe). */
	memset(out, 0, 20u);
	out[0] = VENICE_HTC_EP_CTRL;
	out[2] = 12u;
	out[8] = (uint8_t)(VENICE_HTC_MSG_SETUP_CMP_EX & 0xffu);
	out[9] = (uint8_t)(VENICE_HTC_MSG_SETUP_CMP_EX >> 8);
	return 20u;
}

#endif /* VENICE_FIG_CE_H */
