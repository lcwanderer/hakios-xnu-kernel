/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v209 WBM_IDLE_LINK & SW2WBM_RELEASE SRC ring init helpers
 * and RDDM register-context dump constants.
 *
 * Register offsets and entry formats verified against stock qca_cld3_fig_v2.ko:
 *   - hw_srng_table_fig[11] WBM_IDLE_LINK:  id=0x78, esz=2 dw (8 B),
 *     reg0=0x00a3451c, reg1=0x00a37040, dir=SRC
 *   - hw_srng_table_fig[12] SW2WBM_RELEASE: id=0x79, esz=4 dw (16 B),
 *     reg0=0x00a3424c, reg1=0x00a37010, dir=SRC
 *   - hal_get_link_desc_size_fig @ 0x45ba10: 256 B per link descriptor
 *   - wbm_idle_link_bm_map[0]    @ .data+0xb64c: bm_id = 1
 *   - hal_set_link_desc_addr_be  @ 0x448908:
 *     dw0 = paddr[31:0]
 *     dw1 = paddr[39:32] | ((bm_id & 0xf) << 8) | ((cookie & 0xfffff) << 12)
 *   - dp_link_desc_ring_replenish @ 0x3e1b44..0x3e1b60:
 *     16 descriptors per 4 KiB bank -> cookie = ((idx >> 4) << 5) | (idx & 0xf)
 *
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging, zero
 * SSID/passphrase/key/MAC bytes.
 */
#ifndef VENICE_FIG_P209_H
#define VENICE_FIG_P209_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_P209_WBMIDLE_FMT \
	"VENICE-WIFI6-WBMIDLE: st=%s ok=%u pm=0x%x/0x%x pb=0x%x/0x%x nd=%u hp=%u tp=%u\n"

/* Extended 256 KiB DMA pool at VENICE_P197_TX_IOVA (0x93040000..0x9307ffff).
 * Disjoint from 0x00000..0x000ff (shadow ptrs), 0x01000..0x037ff (TCL/WBM/REO),
 * and 0x04000..0x13fff (32 x 2048 B TX buffers). */
#define VENICE_P209_TX_DMA_BYTES       0x00040000u
#define VENICE_P209_OFF_TP_WBM_IDLE    0x00100u
#define VENICE_P209_OFF_TP_SW2WBM      0x00140u
#define VENICE_P209_OFF_WBM_IDLE_RING  0x14000u /* 512 x 8 B = 4096 B */
#define VENICE_P209_OFF_SW2WBM_RING    0x15000u /* 512 x 16 B = 8192 B (ends 0x17000) */
#define VENICE_P209_OFF_LINK_DESCS     0x18000u /* 511 x 256 B, one 256 B gap before RX release */

#define VENICE_P209_WBM_IDLE_REG0      0x00a3451cu
#define VENICE_P209_WBM_IDLE_REG1      0x00a37040u
#define VENICE_P209_WBM_IDLE_RING_ID   0x78u
#define VENICE_P209_WBM_IDLE_ESZ_DW    2u
#define VENICE_P209_WBM_IDLE_NENT      512u
#define VENICE_P209_WBM_IDLE_WORDS     (VENICE_P209_WBM_IDLE_NENT * VENICE_P209_WBM_IDLE_ESZ_DW) /* 1024 */
#define VENICE_P209_WBM_IDLE_NDESC     511u
#define VENICE_P209_LINK_DESC_BYTES    256u
#define VENICE_P209_WBM_IDLE_BM_ID     1u

#define VENICE_P209_SW2WBM_REG0        0x00a3424cu
#define VENICE_P209_SW2WBM_REG1        0x00a37010u
#define VENICE_P209_SW2WBM_RING_ID     0x79u
#define VENICE_P209_SW2WBM_ESZ_DW      4u
#define VENICE_P209_SW2WBM_NENT        512u
#define VENICE_P209_SW2WBM_WORDS       (VENICE_P209_SW2WBM_NENT * VENICE_P209_SW2WBM_ESZ_DW) /* 2048 */

#define VENICE_P209_RDDM_REG_OFF       0x50u
#define VENICE_P209_RDDM_REG_BYTES     256u
#define VENICE_P209_RDDM_REG_CHUNK     64u

static inline bool
venice_p209_should_init_src_ring(uint32_t misc)
{
	return (misc != 0xffffffffu) && ((misc & 0x80u) != 0u) && ((misc & 0x40u) == 0u);
}

static inline uint32_t
venice_p209_link_desc_cookie(uint32_t desc_idx)
{
	uint32_t bank_idx = desc_idx >> 4;
	uint32_t in_bank = desc_idx & 0xfu;
	return (bank_idx << 5) | in_bank;
}

static inline void
venice_p209_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
venice_p209_pack_link_desc_entry(uint8_t dst8[8], uint64_t desc_iova,
    uint32_t desc_idx, uint8_t bm_id)
{
	if (!dst8) return;
	uint32_t cookie = venice_p209_link_desc_cookie(desc_idx);
	uint32_t dw0 = (uint32_t)(desc_iova & 0xffffffffULL);
	uint32_t dw1 = (uint32_t)((desc_iova >> 32) & 0xffULL) |
	    (((uint32_t)bm_id & 0xfu) << 8) |
	    ((cookie & 0xfffffu) << 12);
	venice_p209_w32_le(dst8, dw0);
	venice_p209_w32_le(dst8 + 4u, dw1);
}

static inline uint32_t
venice_p209_fill_wbm_idle_ring(uint8_t *dma_va, uint64_t dma_iova, uint32_t ndesc)
{
	if (!dma_va || ndesc == 0u || ndesc >= VENICE_P209_WBM_IDLE_NENT ||
	    ndesc > VENICE_P209_WBM_IDLE_NDESC) {
		return 0u;
	}
	uint8_t *ring = dma_va + VENICE_P209_OFF_WBM_IDLE_RING;
	uint64_t desc_base = dma_iova + (uint64_t)VENICE_P209_OFF_LINK_DESCS;
	for (uint32_t i = 0u; i < ndesc; i++) {
		uint64_t desc_iova = desc_base + (uint64_t)i * (uint64_t)VENICE_P209_LINK_DESC_BYTES;
		venice_p209_pack_link_desc_entry(ring + i * 8u, desc_iova, i,
		    VENICE_P209_WBM_IDLE_BM_ID);
	}
	return ndesc * VENICE_P209_WBM_IDLE_ESZ_DW;
}

#endif /* VENICE_FIG_P209_H */
