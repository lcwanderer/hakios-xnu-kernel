/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure C SM8950 ("venice") Phase 2 polled DWC3 USB 2.0 HS/FS CDC-ACM console core.
 *
 *   - Shared by kernel driver (src/usb_venice.c) and host unit tests (test/).
 *   - Zero XNU-only headers, zero floating-point, zero dynamic allocations,
 *     zero dc zva / FP-SIMD patterns.
 *   - Provides:
 *       * CDC-ACM device (VID 0x0525, PID 0xa4a7): EP 0x01 Bulk OUT, EP 0x81 Bulk IN,
 *         EP 0x82 Interrupt IN, plus Chapter 9 + CDC ACM class requests
 *       * Single-page (<= 4 KiB) DMA arena for event buffer, TRBs, and EP bounce buffers
 *       * 64 KiB non-blocking circular log ring streamed over EP 0x81 Bulk IN
 *       * Spin-safe vusb_cdc_quiesce(): DEPCMD DEPENDXFER -> DCTL RunStop=0 ->
 *         poll DSTS DEVCTRLHLT=1 -> clear event buffer -> restore DCFG/GCTL/DCTL
 */
#ifndef _VENICE_USB_CDC_CORE_H
#define _VENICE_USB_CDC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if !defined(KERNEL) || defined(HAKIOS_MMIO_TEST)
#include <stdio.h>
#endif
#include "venice_usb_ncm_core.h"

/* ---- Qualcomm SM8950 DWC3 wrapper QSCRATCH registers (0x0a6f8800, non-TZ) ---- */
#define VUSB_QSCRATCH_BASE_PHYS         UINT64_C(0x000000000a6f8800)
#define VUSB_QSCRATCH_SIZE              UINT32_C(0x00000400)
#define VUSB_QSCRATCH_GENERAL_CFG       UINT32_C(0x0008)
#define VUSB_QSCRATCH_HS_PHY_CTRL       UINT32_C(0x0010)
#define VUSB_QSCRATCH_SS_PHY_CTRL       UINT32_C(0x0030)
#define VUSB_QSCRATCH_PIPE_UTMI_CLK_SEL (UINT32_C(1) << 0)
#define VUSB_QSCRATCH_PIPE3_PHYSTATUS_SW (UINT32_C(1) << 3)
#define VUSB_QSCRATCH_PIPE_UTMI_CLK_DIS (UINT32_C(1) << 8)
#define VUSB_QSCRATCH_UTMI_VBUS_VALID   (UINT32_C(1) << 20)
#define VUSB_QSCRATCH_SW_SESSVLD_SEL    (UINT32_C(1) << 28)
#define VUSB_QSCRATCH_LANE0_PWR_PRESENT (UINT32_C(1) << 24)

/* ---- SM8950 M31 eUSB2 PHY (0x00fe3000..0x00fe329b) & GCC phy_reset (0x00112000) ---- */
#define VUSB_M31_PHY_PAGE_PHYS          UINT64_C(0x0000000000fe0000)
#define VUSB_M31_PHY_PHYS               UINT64_C(0x0000000000fe3000)
#define VUSB_M31_PHY_SIZE               UINT32_C(0x0000029c)
#define VUSB_M31_PHY_MIN_OFF            UINT32_C(0x00003000)
#define VUSB_M31_PHY_MAX_OFF            UINT32_C(0x0000329c)
#define VUSB_GCC_QUSB2PHY_BCR_PHYS      UINT64_C(0x0000000000112000) /* pebble reset[0x18] */
#define VUSB_GCC_QUSB2PHY_BCR_SIZE      UINT32_C(0x00001000)

/* ---- Low-PA (< 4 GiB) & 4-Bank 12 GB SM8950 DRAM DMA arena bounds ---- */
#define VUSB_DEFAULT_LOW_PA             UINT64_C(0x00000000c8080000)
#define VUSB_LOW_DRAM_BASE              UINT64_C(0x0000000080000000) /* Bank 0 base (2 GiB) */
#define VUSB_LOW_PA_LIMIT               UINT64_C(0x0000000100000000) /* End of Bank 0 / start of 30 GiB MMIO hole */
#define VUSB_HIGH_DRAM_BASE             UINT64_C(0x0000000880000000) /* Banks 1..3 base (10 GiB) */
#define VUSB_HIGH_DRAM_LIMIT            UINT64_C(0x0000000b00000000) /* End of Bank 3 */
#define VUSB_DMA_PA_LIMIT               UINT64_C(0x0000010000000000) /* 40-bit PA (1 TiB) */

/* ---- DWC3 register & bit definitions ---- */
#define VUSB_DWC3_GSBUSCFG0             UINT32_C(0xc100)
#define VUSB_DWC3_GCTL                  UINT32_C(0xc110)
#define VUSB_DWC3_GSTS                  UINT32_C(0xc118)
#define VUSB_DWC3_GSNPSID               UINT32_C(0xc120)
#define VUSB_DWC3_GHWPARAMS1            UINT32_C(0xc144)
#define VUSB_DWC3_GHWPARAMS3            UINT32_C(0xc14c)
#define VUSB_DWC3_GUSB2PHYCFG0          UINT32_C(0xc200)
#define VUSB_DWC3_GUSB3PIPECTL0         UINT32_C(0xc2c0)
#define VUSB_DWC3_GTXFIFOSIZ(n)         (UINT32_C(0xc300) + 4u * (uint32_t)(n))

#define VUSB_DWC3_GCTL_DSBLCLKGTNG      (UINT32_C(1) << 0)
#define VUSB_DWC3_GUSB2PHYCFG_SUSPHY    (UINT32_C(1) << 6)
#define VUSB_DWC3_GUSB2PHYCFG_ENBLSLPM  (UINT32_C(1) << 8)
#define VUSB_DWC3_GUSB2PHYCFG_PHYSOFTRST (UINT32_C(1) << 31)
#define VUSB_DWC3_GUSB3PIPECTL_SUSPHY   (UINT32_C(1) << 17)

/* ---- PMIH010X eusb2-repeater@fd00 SPMI1 v8.5 write/status constants ---- */
#define VUSB_SPMI_V8_CHNLS_STRIDE       UINT32_C(0x0200)
#define VUSB_SPMI_WDATA0_REG            UINT32_C(0x0010)
#define VUSB_SPMI_CMD_EXT_WRITEL        UINT32_C(0x00000000)
#define VUSB_SPMI_V8P5_ERR_MASK         UINT32_C(0x0000002e) /* FAILURE|DENIED|DROPPED|V8P5_DENIED */
#define VUSB_REPEATER_REG_STATUS        UINT8_C(0x08)
#define VUSB_REPEATER_STATUS_OK         UINT8_C(0x80)
#define VUSB_REPEATER_TUNE_BASE         UINT8_C(0x50)
#define VUSB_REPEATER_TUNE_COUNT        12u
#define VUSB_CDC_HB_INTERVAL_NS         UINT64_C(10000000000) /* 10 seconds */

#define VUSB_DWC3_GEVNTADRLO(n)         (UINT32_C(0xc400) + 0x10u * (uint32_t)(n))
#define VUSB_DWC3_GEVNTADRHI(n)         (UINT32_C(0xc404) + 0x10u * (uint32_t)(n))
#define VUSB_DWC3_GEVNTSIZ(n)           (UINT32_C(0xc408) + 0x10u * (uint32_t)(n))
#define VUSB_DWC3_GEVNTCOUNT(n)         (UINT32_C(0xc40c) + 0x10u * (uint32_t)(n))
#define VUSB_DWC3_GEVNTSIZ_INTMASK      (UINT32_C(1) << 31)

#define VUSB_DWC3_DCFG                  UINT32_C(0xc700)
#define VUSB_DWC3_DCTL                  UINT32_C(0xc704)
#define VUSB_DWC3_DEVTEN                UINT32_C(0xc708)
#define VUSB_DWC3_DSTS                  UINT32_C(0xc70c)
#define VUSB_DWC3_DALEPENA              UINT32_C(0xc720)

#define VUSB_DWC3_DEPCMDPAR2(ep)        (UINT32_C(0xc800) + 0x10u * (uint32_t)(ep))
#define VUSB_DWC3_DEPCMDPAR1(ep)        (UINT32_C(0xc804) + 0x10u * (uint32_t)(ep))
#define VUSB_DWC3_DEPCMDPAR0(ep)        (UINT32_C(0xc808) + 0x10u * (uint32_t)(ep))
#define VUSB_DWC3_DEPCMD(ep)            (UINT32_C(0xc80c) + 0x10u * (uint32_t)(ep))

#define VUSB_DWC3_GCTL_PRTCAPDIR_MASK   UINT32_C(0x00003000)
#define VUSB_DWC3_GCTL_PRTCAP_DEVICE    UINT32_C(0x00002000)
#define VUSB_DWC3_DCFG_SPEED_MASK       UINT32_C(0x00000007)
#define VUSB_DWC3_DCFG_SPEED_HS         UINT32_C(0x00000000)
#define VUSB_DWC3_DCFG_SPEED_FS         UINT32_C(0x00000001)
#define VUSB_DWC3_DCFG_DEVADDR_MASK     UINT32_C(0x000003f8)
#define VUSB_DWC3_DCFG_DEVADDR_SHIFT    3u
#define VUSB_DWC3_DCFG_INTRNUM_MASK     UINT32_C(0x0001f000)
#define VUSB_DWC3_DCTL_RUN_STOP         (UINT32_C(1) << 31)
#define VUSB_DWC3_DCTL_CSFTRST          (UINT32_C(1) << 30)
#define VUSB_DWC3_DCTL_ULSTCHNG_MASK    (UINT32_C(0xf) << 5)
#define VUSB_DWC3_DCTL_ULSTCHNG_RECOV   (UINT32_C(8) << 5)
#define VUSB_DWC3_DSTS_DEVCTRLHLT       (UINT32_C(1) << 22)
#define VUSB_DWC3_DSTS_USBLNKST_SHIFT   18u
#define VUSB_DWC3_DSTS_USBLNKST_U3      UINT32_C(3)
#define VUSB_DWC3_DSTS_CONNECTSPD_MASK  UINT32_C(0x00000007)
#define VUSB_DWC3_DEVTEN_EN_MASK        UINT32_C(0x0000000f) /* disconn, usbrst, connectdone, ulst */

/* DWC3 EP command opcodes & bits */
#define VUSB_DEPCMD_SETEPCONFIG         1u
#define VUSB_DEPCMD_SETTRANSFRESOURCE   2u
#define VUSB_DEPCMD_SETSTALL            4u
#define VUSB_DEPCMD_CLEARSTALL          5u
#define VUSB_DEPCMD_STARTTRANSFER       6u
#define VUSB_DEPCMD_UPDATETRANSFER      7u
#define VUSB_DEPCMD_ENDTRANSFER         8u
#define VUSB_DEPCMD_STARTNEWCONFIG      9u
#define VUSB_DEPCMD_CMDIOC              (UINT32_C(1) << 8)
#define VUSB_DEPCMD_CMDACT              (UINT32_C(1) << 10)
#define VUSB_DEPCMD_HIPRI_FORCERM       (UINT32_C(1) << 11)
#define VUSB_DEPCMD_RSCIDX_SHIFT        16u
#define VUSB_DEPCMD_RSCIDX_MASK         UINT32_C(0x007f0000)

/* Physical endpoints used by CDC-ACM + optional CDC-NCM 1.0 */
#define VUSB_PHYS_EP0_OUT               0u
#define VUSB_PHYS_EP0_IN                1u
#define VUSB_PHYS_EP1_OUT               2u /* USB EP 0x01 CDC-ACM Bulk OUT */
#define VUSB_PHYS_EP1_IN                3u /* USB EP 0x81 CDC-ACM Bulk IN (TXFIFO 1) */
#define VUSB_PHYS_EP2_OUT               4u /* USB EP 0x02 CDC-NCM Bulk OUT */
#define VUSB_PHYS_EP2_IN                5u /* USB EP 0x82 CDC-ACM Interrupt IN (TXFIFO 2) */
#define VUSB_PHYS_EP3_IN                7u /* USB EP 0x83 CDC-NCM Interrupt IN (TXFIFO 3) */
#define VUSB_PHYS_EP4_IN                9u /* USB EP 0x84 CDC-NCM Bulk IN (TXFIFO 4) */
#define VUSB_NUM_PHYS_EPS               10u

/* DWC3 TRB layout & flags */
struct vusb_cdc_trb {
	uint32_t ptr_lo;
	uint32_t ptr_hi;
	uint32_t size;
	uint32_t ctrl;
};
_Static_assert(sizeof(struct vusb_cdc_trb) == 16, "DWC3 TRB size");

#define VUSB_TRB_HWO                    (UINT32_C(1) << 0)
#define VUSB_TRB_LST                    (UINT32_C(1) << 1)
#define VUSB_TRB_IOC                    (UINT32_C(1) << 11)
#define VUSB_TRB_TYPE_NORMAL            (UINT32_C(1) << 4)
#define VUSB_TRB_TYPE_CTRL_SETUP        (UINT32_C(2) << 4)
#define VUSB_TRB_TYPE_CTRL_STATUS2      (UINT32_C(3) << 4)
#define VUSB_TRB_TYPE_CTRL_STATUS3      (UINT32_C(4) << 4)
#define VUSB_TRB_TYPE_CTRL_DATA         (UINT32_C(5) << 4)

/* Single 16 KiB DMA page layout (<= 16384 bytes, fits in 0xc8080000..0xc8084000) */
#define VUSB_EVT_WORDS                  256u /* 1024 bytes */
#define VUSB_EVT_BYTES                  (VUSB_EVT_WORDS * 4u)
#define VUSB_CDC_RING_SIZE              65536u
#define VUSB_EP0_MPS                    64u
#define VUSB_CDC_DEFAULT_DTR_WAIT_MS    4000u
#define VUSB_POLL_ACTIVE_MS             2u
#define VUSB_POLL_IDLE_MS               200u
#define VUSB_POLL_ACTIVITY_HOLD_NS      UINT64_C(2000000000) /* 2 s burst hold at 2 ms */
#define VUSB_CDC_VID                    0x0525u /* Netchip/Linux CDC ACM */
#define VUSB_CDC_PID                    0xa4a7u
#define VUSB_CDC_PID_COMP               0xa4a8u /* Composite CDC-ACM + CDC-NCM 1.0 */
#define VUSB_NCM_TX_Q_SLOTS             64u
#define VUSB_NCM_TX_Q_SLOT_BYTES        1536u

struct vusb_cdc_dma_page {
	uint32_t evt_buf[VUSB_EVT_WORDS];    /* +0x000: 1024 B */
	struct vusb_cdc_trb trbs[10];        /* +0x400: 160 B (16-byte aligned) */
	uint8_t ep0_setup[8];                /* +0x4a0: 8 B */
	uint8_t pad0[24];                    /* +0x4a8: 24 B -> 0x4c0 */
	uint8_t ep0_buf[256];                /* +0x4c0: 256 B (fits 160 B composite cfg) */
	uint8_t int_in_buf[64];              /* +0x5c0: 64 B */
	uint8_t ncm_int_buf[64];             /* +0x600: 64 B */
	uint8_t bulk_out_buf[512];           /* +0x640: 512 B */
	uint8_t bulk_in_buf[512];            /* +0x840: 512 B */
	uint8_t pad1[192];                   /* +0xa40: align NCM buffers to 256 B */
	uint8_t ncm_out_buf[VNCM_NTB_MAX_SIZE]; /* +0xb00: 4096 B (8 * 512 B HS MPS) */
	uint8_t ncm_in_buf[VNCM_NTB_MAX_SIZE];  /* +0x1b00: 4096 B multi-dgram NTB-16 TX */
};
_Static_assert(sizeof(struct vusb_cdc_dma_page) <= 16384u, "DMA page fits in 16 KiB");

enum vusb_cdc_ep0_phase {
	VUSB_EP0_IDLE = 0,
	VUSB_EP0_ARMED_SETUP,
	VUSB_EP0_DATA_IN,
	VUSB_EP0_DATA_OUT,
	VUSB_EP0_WAIT_STATUS,
	VUSB_EP0_STATUS,
};

struct vusb_cdc_ops {
	void *ctx;
	uint32_t (*rd32)(void *ctx, uintptr_t va);
	void (*wr32)(void *ctx, uintptr_t va, uint32_t val);
	void (*spin_us)(void *ctx, uint32_t us);
	void (*sync_dma)(void *ctx, uintptr_t va, uint32_t bytes, bool for_device);
	void (*log)(void *ctx, const char *line);
	void (*on_stop)(void *ctx);
	void (*spmi_lock)(void *ctx);
	void (*spmi_unlock)(void *ctx);
	uint64_t (*now_ns)(void *ctx);
	void (*on_ncm_rx)(void *ctx, const uint8_t *frame, uint32_t len);
	void (*on_ncm_close)(void *ctx);
};

struct vusb_repeater_state {
	bool active;
	bool saved;
	int32_t apid;
	uint8_t orig_r46;
	uint8_t orig_tune[VUSB_REPEATER_TUNE_COUNT]; /* 0x50..0x5b */
	uint8_t orig_re8;
	uint8_t orig_red;
	uint8_t last_r08;
	uint8_t last_r46;
};

struct vusb_cdc_state {
	bool active;
	bool quiesced;
	bool high_speed;
	bool configured;
	bool usb_connected;
	bool usb_suspended;
	bool dtr_active;
	bool rts_active;
	uint64_t last_activity_ns;
	bool ep0_pending_addr;
	bool ep0_pending_cfg;
	bool ep0_pending_line_coding;
	bool tx_busy;
	bool tx_need_zlp;
	bool rx_armed;
	bool int_busy;
	bool in_poll;
	bool qscratch_saved;
	bool stop_requested;
	bool dma_canary_ok;
	bool csftrst_done;
	bool tx_wait_dtr;
	bool acm_cons_enabled;
	uint64_t tx_dtr_wait_ns;
	uint64_t cfg_time_ns;

	/* Opt-in Phase 3 CDC-NCM 1.0 Ethernet state (usb_net=1) */
	bool net_enabled;
	bool net_ping_enabled;
	bool net_bsd_dhcp_enabled;
	bool ep0_pending_ntb_in_size;
	bool ep0_pending_max_dgram;
	bool ncm_rx_armed;
	bool ncm_tx_busy;
	bool ncm_tx_need_zlp;
	bool ncm_int_busy;
	uint8_t ncm_alt;
	uint8_t ncm_notif_stage;
	uint8_t ncm_mac[6];
	uint16_t ncm_pkt_filter;
	uint16_t ncm_tx_seq;
	uint32_t ncm_ip_be;
	uint32_t ncm_ntb_in_size;
	uint32_t ncm_rx_frames;
	uint32_t ncm_tx_frames;
	uint32_t ncm_tx_ntbs;
	uint32_t ncm_diag_replies;
	uint32_t ncm_diag_arp;
	uint32_t ncm_diag_icmp4;
	uint32_t ncm_diag_dhcp;
	uint32_t ncm_diag_ndp;
	uint32_t ncm_diag_icmp6;
	uint32_t ncm_et_arp;
	uint32_t ncm_et_ipv4;
	uint32_t ncm_et_ipv6;
	uint32_t ncm_et_other;
	uint32_t ncm_rx_drops;
	uint32_t str4_req;
	uint32_t ep0_hist[24];
	uint8_t ep0_hist_cnt;
	bool ep0_hist_logged;
	uint32_t ncm_tx_head;
	uint32_t ncm_tx_tail;
	uint16_t ncm_tx_q_len[VUSB_NCM_TX_Q_SLOTS];
	uint8_t ncm_tx_q[VUSB_NCM_TX_Q_SLOTS][VUSB_NCM_TX_Q_SLOT_BYTES];

	uintptr_t dwc_va;
	uintptr_t qscratch_va;
	struct vusb_cdc_dma_page *dma;
	uint64_t dma_iova;

	uint32_t orig_gctl;
	uint32_t orig_gusb2phycfg;
	uint32_t orig_gusb3pipectl;
	uint32_t orig_dcfg;
	uint32_t orig_dctl;
	uint32_t orig_dalepena;
	uint32_t orig_devten;
	uint32_t orig_general_cfg;
	uint32_t orig_hs_phy_ctrl;
	uint32_t orig_ss_phy_ctrl;

	uint32_t evt_idx;
	uint8_t dev_addr;
	uint8_t config_val;
	uint8_t ep0_phase;
	uint8_t ep0_pending_val;
	uint8_t ep0_status_trb;
	uint8_t ep0_status_ep;
	uint8_t ep0_halted_mask;
	uint8_t line_coding[7];

	bool ep_active[VUSB_NUM_PHYS_EPS];
	uint8_t ep_rsc_idx[VUSB_NUM_PHYS_EPS];

	uint32_t ring_head;
	uint32_t ring_tail;
	uint32_t ring_drops;
	uint32_t tx_bytes;
	uint32_t tx_packets;
	uint32_t tx_zlps;
	uint32_t rx_bytes;
	uint32_t rx_pings;
	uint32_t rx_cmd_len;
	uint32_t usb_resets;
	uint32_t usb_disconnects;
	uint32_t rep_reinit_count;
	uint32_t evts_total;
	uint32_t evts_zero;
	uint32_t last_ev;
	uint32_t ep0_setups;
	uint32_t depevt_count;
	uint32_t last_depevt;
	uint32_t ep_cmd_errs;
	uint32_t last_ep_cmd_err;
	uint32_t last_setup;
	uint32_t ep0_stalls;
	uint32_t last_stall_setup;
	uint32_t early_status_cnt;
	uint16_t last_setup_wlen;
	uint8_t last_stall_reason;
	uint8_t last_stall_phase;
	uint8_t depevt_hist_idx;
	uint32_t depevt_hist[4];
	uint32_t stall_hist[4];
	char rx_cmd_buf[64];
	char ring[VUSB_CDC_RING_SIZE];
};

static inline uint32_t
vusb_ep0_out_trb_len(uint32_t wlen)
{
	if (wlen == 0u) {
		return 0u;
	}
	uint32_t rounded = (wlen + (VUSB_EP0_MPS - 1u)) & ~(VUSB_EP0_MPS - 1u);
	return (rounded <= 128u) ? rounded : 128u;
}

static inline void
vusb_zero_mem(volatile void *dst, uint32_t bytes)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;
	for (uint32_t i = 0u; i < bytes; i++) {
		p[i] = 0u;
	}
}

static inline void
vusb_copy_mem(volatile void *dst, const void *src, uint32_t bytes)
{
	volatile uint8_t *d = (volatile uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (uint32_t i = 0u; i < bytes; i++) {
		d[i] = s[i];
	}
}

static inline bool
vusb_dma_iova_valid(uint64_t iova)
{
	return iova != 0ULL && iova < VUSB_LOW_PA_LIMIT && (iova & 0xfffULL) == 0ULL;
}

static inline bool
vusb_dma_pa_valid(uint64_t iova)
{
	if (iova == 0ULL || (iova & 0xfffULL) != 0ULL || iova >= VUSB_DMA_PA_LIMIT) {
		return false;
	}
	/* Reject low MMIO (< 2 GiB), the 30 GiB MMIO/PCIe hole [4 GiB, 34 GiB), and >= 44 GiB */
	bool in_low_dram = (iova >= VUSB_LOW_DRAM_BASE && iova < VUSB_LOW_PA_LIMIT);
	bool in_high_dram = (iova >= VUSB_HIGH_DRAM_BASE && iova < VUSB_HIGH_DRAM_LIMIT);
	return in_low_dram || in_high_dram;
}

static inline uint32_t
vusb_dwc3_drain_gevnt0(const struct vusb_cdc_ops *ops, uintptr_t dwc_va)
{
	uint32_t evt_cnt = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTCOUNT(0)) & 0xffffu;
	if (evt_cnt != 0u) {
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTCOUNT(0), evt_cnt);
	}
	return evt_cnt;
}

/*
 * Synopsys DWC3 Databook §8.1.8 & Linux dwc3_gadget_run_stop():
 *   1. If link is in U3/Suspend (USBLNKST == 3), request Recovery (ULSTCHNGREQ = 8)
 *      before clearing RunStop so UTMI clock ticks.
 *   2. DWC3 refuses to assert DSTS.DEVCTRLHLT while GEVNTCOUNT(0) != 0!
 *      Drain GEVNTCOUNT(0) before clearing RunStop AND on every poll iteration.
 */
static inline bool
vusb_dwc3_halt_device(const struct vusb_cdc_ops *ops, uintptr_t dwc_va, uint32_t max_iters)
{
	uint32_t cur_dctl = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DCTL);
	if ((cur_dctl & VUSB_DWC3_DCTL_RUN_STOP) != 0u) {
		uint32_t dsts0 = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DSTS);
		if (((dsts0 >> VUSB_DWC3_DSTS_USBLNKST_SHIFT) & 0xfu) == VUSB_DWC3_DSTS_USBLNKST_U3) {
			uint32_t base_dctl = cur_dctl & ~VUSB_DWC3_DCTL_ULSTCHNG_MASK;
			ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DCTL, base_dctl);
			ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DCTL, base_dctl | VUSB_DWC3_DCTL_ULSTCHNG_RECOV);
			if (ops->spin_us != NULL) {
				ops->spin_us(ops->ctx, 20u);
			}
		}
		(void)vusb_dwc3_drain_gevnt0(ops, dwc_va);
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DCTL,
		    cur_dctl & ~(VUSB_DWC3_DCTL_RUN_STOP | VUSB_DWC3_DCTL_ULSTCHNG_MASK));
	}
	for (uint32_t i = 0u; i < max_iters; i++) {
		(void)vusb_dwc3_drain_gevnt0(ops, dwc_va);
		if ((ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DSTS) & VUSB_DWC3_DSTS_DEVCTRLHLT) != 0u) {
			return true;
		}
		if (ops->spin_us != NULL) {
			ops->spin_us(ops->ctx, 5u);
		}
	}
	return false;
}

static inline uint64_t
vusb_select_low_pa(bool has_arg, uint64_t arg_val)
{
	return has_arg ? arg_val : VUSB_DEFAULT_LOW_PA;
}

/*
 * 16 KiB Stage-1 page guard for SM8950 M31 eUSB2 PHY:
 * 0x00fe0000..0x00fe2fff is TZ-guarded EUD (eud_enable_reg = 0x00fe2000).
 * Only [0x3000, 0x329c) within the 16 KiB page (0x00fe3000..0x00fe329b) may ever be touched.
 */
static inline bool
vusb_phy_page_off_valid(uint32_t page_off)
{
	return page_off >= VUSB_M31_PHY_MIN_OFF &&
	    page_off <= (VUSB_M31_PHY_MAX_OFF - 4u) &&
	    (page_off & 3u) == 0u;
}

static inline bool
vusb_phy_rd32(const struct vusb_cdc_ops *ops, uintptr_t phy_page_va, uint32_t page_off, uint32_t *val_out)
{
	if (ops == NULL || ops->rd32 == NULL || phy_page_va == 0u || val_out == NULL ||
	    !vusb_phy_page_off_valid(page_off)) {
		return false;
	}
	*val_out = ops->rd32(ops->ctx, phy_page_va + (uintptr_t)page_off);
	return true;
}

static inline bool
vusb_phy_wr32(const struct vusb_cdc_ops *ops, uintptr_t phy_page_va, uint32_t page_off, uint32_t val)
{
	if (ops == NULL || ops->wr32 == NULL || phy_page_va == 0u ||
	    !vusb_phy_page_off_valid(page_off)) {
		return false;
	}
	ops->wr32(ops->ctx, phy_page_va + (uintptr_t)page_off, val);
	return true;
}

static inline bool
vusb_phy_rmw32(const struct vusb_cdc_ops *ops, uintptr_t phy_page_va,
    uint32_t reg_off, uint32_t mask, uint32_t shifted_val)
{
	uint32_t page_off = VUSB_M31_PHY_MIN_OFF + reg_off;
	uint32_t cur = 0u;

	if (reg_off > VUSB_M31_PHY_SIZE || !vusb_phy_rd32(ops, phy_page_va, page_off, &cur)) {
		return false;
	}
	uint32_t next = (cur & ~mask) | (shifted_val & mask);
	return vusb_phy_wr32(ops, phy_page_va, page_off, next);
}

/*
 * Exact SM8950 M31 eUSB2 PHY init sequence extracted from vendor_dlkm.img phy-qcom-m31-eusb2.ko
 * (m31_eusb_v1_data: setup_tbl[4] -> +0x54 refclk=6 -> override_tbl[5] -> reset_tbl[8]).
 * Every offset is strictly within [0x003c, 0x01a8] -> [0x00fe303c, 0x00fe31a8] (zero TZ registers).
 */
static inline bool
vusb_m31_phy_init(const struct vusb_cdc_ops *ops, uintptr_t phy_page_va, uintptr_t gcc_phy_bcr_va)
{
	static const struct {
		uint32_t reg;
		uint32_t mask;
		uint32_t shifted;
	} seq[] = {
		/* m31_eusb2_setup_tbl */
		{ 0x0094u, 0x00000002u, 0x00000002u },
		{ 0x0050u, 0x00000002u, 0x00000002u },
		{ 0x0054u, 0x00000001u, 0x00000001u },
		{ 0x00b8u, 0x00000001u, 0x00000001u },
		/* refclk frequency = 6 (19.2 MHz) at +0x54 bits [6:4] */
		{ 0x0054u, 0x00000070u, 0x00000060u },
		/* m31_eusb_phy_override_tbl */
		{ 0x01a8u, 0x00000080u, 0x00000080u },
		{ 0x016cu, 0x0000000cu, 0x00000000u },
		{ 0x017cu, 0x0000000fu, 0x00000007u },
		{ 0x0168u, 0x00000007u, 0x00000000u },
		{ 0x015cu, 0x00000003u, 0x00000000u },
		/* m31_eusb_phy_reset_tbl */
		{ 0x0064u, 0x00000008u, 0x00000008u },
		{ 0x0064u, 0x00000004u, 0x00000004u },
		{ 0x003cu, 0x00000001u, 0x00000001u },
		{ 0x0054u, 0x00000002u, 0x00000002u },
		{ 0x0054u, 0x00000004u, 0x00000000u },
		{ 0x0050u, 0x00000002u, 0x00000000u },
		{ 0x0064u, 0x00000008u, 0x00000000u },
		{ 0x0094u, 0x00000002u, 0x00000000u },
	};

	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || phy_page_va == 0u) {
		return false;
	}

	uint32_t bcr_before = 0u, bcr_after = 0u;
	if (gcc_phy_bcr_va != 0u) {
		bcr_before = ops->rd32(ops->ctx, gcc_phy_bcr_va);
		ops->wr32(ops->ctx, gcc_phy_bcr_va, bcr_before | 1u);
		if (ops->spin_us != NULL) {
			ops->spin_us(ops->ctx, 10u);
		}
		bcr_after = bcr_before & ~1u;
		ops->wr32(ops->ctx, gcc_phy_bcr_va, bcr_after);
		if (ops->spin_us != NULL) {
			ops->spin_us(ops->ctx, 10u);
		}
	}

	for (uint32_t i = 0u; i < (uint32_t)(sizeof(seq) / sizeof(seq[0])); i++) {
		if (!vusb_phy_rmw32(ops, phy_page_va, seq[i].reg, seq[i].mask, seq[i].shifted)) {
			return false;
		}
	}
	if (ops->spin_us != NULL) {
		ops->spin_us(ops->ctx, 100u);
	}
	if (ops->log != NULL) {
		uint32_t r50 = 0u, r54 = 0u, r94 = 0u;
		(void)vusb_phy_rd32(ops, phy_page_va, VUSB_M31_PHY_MIN_OFF + 0x0050u, &r50);
		(void)vusb_phy_rd32(ops, phy_page_va, VUSB_M31_PHY_MIN_OFF + 0x0054u, &r54);
		(void)vusb_phy_rd32(ops, phy_page_va, VUSB_M31_PHY_MIN_OFF + 0x0094u, &r94);
		char pmsg[160];
		snprintf(pmsg, sizeof(pmsg),
		    "VENICE-USB: m31_phy=init_ok(bcr=0x%x->0x%x r50=0x%x r54=0x%x r94=0x%x)\n",
		    bcr_before, bcr_after, r50, r54, r94);
		ops->log(ops->ctx, pmsg);
	}
	return true;
}

static inline bool
vusb_spmi_obs_rd8(const struct vusb_cdc_ops *ops, uintptr_t obs_ch_va, uint8_t reg, uint8_t *val_out)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || obs_ch_va == 0u || val_out == NULL) {
		return false;
	}
	if (ops->spmi_lock != NULL) {
		ops->spmi_lock(ops->ctx);
	}
	ops->wr32(ops->ctx, obs_ch_va + 0x00u, (UINT32_C(1) << 27) | ((uint32_t)reg << 4));
	bool ok = false;
	for (uint32_t i = 0u; i < 4000u; i++) {
		uint32_t st = ops->rd32(ops->ctx, obs_ch_va + 0x08u);
		if ((st & 0x1u) != 0u) {
			if ((st & VUSB_SPMI_V8P5_ERR_MASK) == 0u) {
				*val_out = (uint8_t)(ops->rd32(ops->ctx, obs_ch_va + 0x18u) & 0xffu);
				ok = true;
			}
			break;
		}
	}
	if (ops->spmi_unlock != NULL) {
		ops->spmi_unlock(ops->ctx);
	}
	return ok;
}

static inline bool
vusb_spmi_chnl_wr8(const struct vusb_cdc_ops *ops, uintptr_t wr_ch_va, uint8_t reg, uint8_t val)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || wr_ch_va == 0u) {
		return false;
	}
	if (ops->spmi_lock != NULL) {
		ops->spmi_lock(ops->ctx);
	}
	ops->wr32(ops->ctx, wr_ch_va + VUSB_SPMI_WDATA0_REG, (uint32_t)val);
	ops->wr32(ops->ctx, wr_ch_va + 0x00u, VUSB_SPMI_CMD_EXT_WRITEL | ((uint32_t)reg << 4));
	bool ok = false;
	for (uint32_t i = 0u; i < 4000u; i++) {
		uint32_t st = ops->rd32(ops->ctx, wr_ch_va + 0x08u);
		if ((st & 0x1u) != 0u) {
			ok = ((st & VUSB_SPMI_V8P5_ERR_MASK) == 0u);
			break;
		}
	}
	if (ops->spmi_unlock != NULL) {
		ops->spmi_unlock(ops->ctx);
	}
	return ok;
}

/*
 * Exact PMIH010X eusb2-repeater@fd00 init sequence from phy-qcom-eusb2-repeater.ko
 * + M261DB android.fdt (qcom,param-override-seq + qcom,tune-usb2-disc-thres + Device mode).
 * Runs BEFORE M31 eUSB2 PHY init, matching m31eusb2_phy_init() -> phy_init(repeater).
 */
static inline bool
vusb_repeater_init(const struct vusb_cdc_ops *ops, struct vusb_repeater_state *rep,
    int32_t apid, uintptr_t obs_ch_va, uintptr_t wr_ch_va)
{
	static const uint8_t param_override[VUSB_REPEATER_TUNE_COUNT] = {
		0x00u, /* 0x50 */
		0x0eu, /* 0x51 */
		0x04u, /* 0x52 */
		0x07u, /* 0x53 */
		0x03u, /* 0x54 */
		0x03u, /* 0x55 */
		0x00u, /* 0x56 */
		0x06u, /* 0x57 */
		0x02u, /* 0x58 */
		0x03u, /* 0x59 */
		0x01u, /* 0x5a */
		0x02u, /* 0x5b */
	};

	if (ops == NULL || rep == NULL || apid < 0 || obs_ch_va == 0u || wr_ch_va == 0u) {
		return false;
	}
	vusb_zero_mem(rep, (uint32_t)sizeof(*rep));
	rep->apid = apid;

	/* Save original repeater registers for clean restore in quiesce */
	if (!vusb_spmi_obs_rd8(ops, obs_ch_va, 0x46u, &rep->orig_r46)) {
		return false;
	}
	for (uint32_t i = 0u; i < VUSB_REPEATER_TUNE_COUNT; i++) {
		(void)vusb_spmi_obs_rd8(ops, obs_ch_va, (uint8_t)(VUSB_REPEATER_TUNE_BASE + i), &rep->orig_tune[i]);
	}
	(void)vusb_spmi_obs_rd8(ops, obs_ch_va, 0xe8u, &rep->orig_re8);
	(void)vusb_spmi_obs_rd8(ops, obs_ch_va, 0xedu, &rep->orig_red);
	rep->saved = true;

	/* Clean EN_CTL1 reset (0x00 -> 100 us -> 0x80) so repeater re-latches on Type-C port */
	if (!vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x46u, 0x00u)) {
		return false;
	}
	if (ops->spin_us != NULL) {
		ops->spin_us(ops->ctx, 100u);
	}
	if (!vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x46u, 0x80u)) {
		return false;
	}

	/* pmih010x_init_tbl defaults (0x51=0x0a, 0x54=0x03, 0x57=0x03) + qcom,param-override-seq (0x50..0x5b) */
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x51u, 0x0au);
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x54u, 0x03u);
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x57u, 0x03u);
	for (uint32_t i = 0u; i < VUSB_REPEATER_TUNE_COUNT; i++) {
		(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, (uint8_t)(VUSB_REPEATER_TUNE_BASE + i), param_override[i]);
	}
	/* eusb2_repeater_set_mode(PHY_MODE_USB_DEVICE=6): 0xe8=0x00, 0xed=0x00 */
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0xe8u, 0x00u);
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0xedu, 0x00u);

	/* Poll EUSB2_RPTR_STATUS (0x08) bit 7 (RPTR_OK) up to 2 ms */
	uint8_t r08 = 0u;
	bool rptr_ok = false;
	for (uint32_t i = 0u; i < 200u; i++) {
		if (vusb_spmi_obs_rd8(ops, obs_ch_va, VUSB_REPEATER_REG_STATUS, &r08) &&
		    (r08 & VUSB_REPEATER_STATUS_OK) != 0u) {
			rptr_ok = true;
			break;
		}
		if (ops->spin_us != NULL) {
			ops->spin_us(ops->ctx, 10u);
		}
	}
	uint8_t r46_now = 0x80u;
	(void)vusb_spmi_obs_rd8(ops, obs_ch_va, 0x46u, &r46_now);
	rep->last_r08 = r08;
	rep->last_r46 = r46_now;
	rep->active = true;

	if (ops->log != NULL) {
		char rmsg[160];
		snprintf(rmsg, sizeof(rmsg),
		    "VENICE-USB: eusb2_rep=init_ok(apid=%d r46=0x%02x->0x%02x r08=0x%02x ok=%u)\n",
		    (int)apid, (unsigned)rep->orig_r46, (unsigned)r46_now, (unsigned)r08, rptr_ok ? 1u : 0u);
		ops->log(ops->ctx, rmsg);
	}
	return true;
}

/*
 * Re-latch PMIH010X eusb2-repeater@fd00 on late cable plug-in or Type-C detach/re-attach
 * when PMIC Type-C state machine clears EN_CTL1 (0x46 -> 0x00), WITHOUT overwriting the
 * boot-time saved registers (rep->orig_*) used by vusb_repeater_restore() on quiesce.
 */
static inline bool
vusb_repeater_reinit(const struct vusb_cdc_ops *ops, struct vusb_repeater_state *rep,
    uintptr_t obs_ch_va, uintptr_t wr_ch_va)
{
	static const uint8_t param_override[VUSB_REPEATER_TUNE_COUNT] = {
		0x08u, 0x09u, 0x00u, 0x05u, 0x01u, 0x00u,
		0x00u, 0x06u, 0x02u, 0x03u, 0x01u, 0x02u,
	};
	if (ops == NULL || rep == NULL || rep->apid < 0 || obs_ch_va == 0u || wr_ch_va == 0u) {
		return false;
	}
	if (!rep->saved) {
		return vusb_repeater_init(ops, rep, rep->apid, obs_ch_va, wr_ch_va);
	}
	if (!vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x46u, 0x00u)) {
		return false;
	}
	if (ops->spin_us != NULL) {
		ops->spin_us(ops->ctx, 100u);
	}
	if (!vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x46u, 0x80u)) {
		return false;
	}
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x51u, 0x0au);
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x54u, 0x03u);
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x57u, 0x03u);
	for (uint32_t i = 0u; i < VUSB_REPEATER_TUNE_COUNT; i++) {
		(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, (uint8_t)(VUSB_REPEATER_TUNE_BASE + i), param_override[i]);
	}
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0xe8u, 0x00u);
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0xedu, 0x00u);

	uint8_t r08 = 0u;
	for (uint32_t i = 0u; i < 200u; i++) {
		if (vusb_spmi_obs_rd8(ops, obs_ch_va, VUSB_REPEATER_REG_STATUS, &r08) &&
		    (r08 & VUSB_REPEATER_STATUS_OK) != 0u) {
			break;
		}
		if (ops->spin_us != NULL) {
			ops->spin_us(ops->ctx, 10u);
		}
	}
	uint8_t r46_now = 0x80u;
	(void)vusb_spmi_obs_rd8(ops, obs_ch_va, 0x46u, &r46_now);
	rep->last_r08 = r08;
	rep->last_r46 = r46_now;
	rep->active = true;
	return true;
}

static inline void
vusb_repeater_restore(const struct vusb_cdc_ops *ops, struct vusb_repeater_state *rep, uintptr_t wr_ch_va)
{
	if (ops == NULL || rep == NULL || !rep->saved || wr_ch_va == 0u) {
		return;
	}
	for (uint32_t i = 0u; i < VUSB_REPEATER_TUNE_COUNT; i++) {
		(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, (uint8_t)(VUSB_REPEATER_TUNE_BASE + i), rep->orig_tune[i]);
	}
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0xe8u, rep->orig_re8);
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0xedu, rep->orig_red);
	(void)vusb_spmi_chnl_wr8(ops, wr_ch_va, 0x46u, rep->orig_r46);
	rep->saved = false;
	rep->active = false;
}

static inline void
vusb_cdc_log_heartbeat_ex(const struct vusb_cdc_ops *ops, const struct vusb_cdc_state *st,
    uint8_t rep46, uint32_t smmu_sgfsr, uint32_t smmu_cbfsr)
{
	if (ops == NULL || ops->log == NULL || ops->rd32 == NULL || st == NULL || st->dwc_va == 0u) {
		return;
	}
	uint32_t dsts = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DSTS);
	uint32_t gevt = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_GEVNTCOUNT(0));
	uint32_t dcfg = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DCFG);
	uint32_t gusb2 = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_GUSB2PHYCFG0);
	uint32_t gusb3 = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_GUSB3PIPECTL0);
	uint32_t eb_nz = 0u;
	uint32_t eb_first_idx = 0u;
	uint32_t eb_first_val = 0u;
	uint32_t trb0_ctrl = 0u;
	if (st->dma != NULL) {
		if (ops->sync_dma != NULL) {
			ops->sync_dma(ops->ctx, (uintptr_t)st->dma->evt_buf, VUSB_EVT_BYTES, false);
			ops->sync_dma(ops->ctx, (uintptr_t)&st->dma->trbs[VUSB_PHYS_EP0_OUT], sizeof(st->dma->trbs[0]), false);
		}
		trb0_ctrl = st->dma->trbs[VUSB_PHYS_EP0_OUT].ctrl;
		for (uint32_t i = 0u; i < VUSB_EVT_WORDS; i++) {
			uint32_t w = st->dma->evt_buf[i];
			if (w != 0u) {
				if (eb_nz == 0u) {
					eb_first_idx = i;
					eb_first_val = w;
				}
				eb_nz++;
			}
		}
	}
	char msg[448];
	snprintf(msg, sizeof(msg),
	    "VENICE-USB-CDC: hb dsts=0x%08x gevt=0x%08x dcfg=0x%08x gusb2=0x%08x gusb3=0x%08x "
	    "ev=%u(z=%u last=0x%08x eb=%u@%u:0x%08x) dep=%u(0x%08x) cerr=%u(0x%08x) t0=0x%08x "
	    "ep0=%u/%u su=0x%08x(wl=%u) st=%u(r=%u p=%u 0x%08x) se=%x,%x,%x,%x es=%u rst=%u cfg=%u rep46=0x%02x smmu=(g=0x%x,f=0x%x)\n",
	    dsts, gevt, dcfg, gusb2, gusb3,
	    st->evts_total, st->evts_zero, st->last_ev,
	    eb_nz, eb_first_idx, eb_first_val,
	    st->depevt_count, st->last_depevt,
	    st->ep_cmd_errs, st->last_ep_cmd_err, trb0_ctrl,
	    (unsigned)st->ep0_phase, st->ep0_setups,
	    st->last_setup, (unsigned)st->last_setup_wlen,
	    st->ep0_stalls, (unsigned)st->last_stall_reason, (unsigned)st->last_stall_phase,
	    st->last_stall_setup,
	    st->stall_hist[0], st->stall_hist[1], st->stall_hist[2], st->stall_hist[3],
	    st->early_status_cnt,
	    st->usb_resets, (unsigned)st->config_val, (unsigned)rep46,
	    smmu_sgfsr, smmu_cbfsr);
	ops->log(ops->ctx, msg);
}

static inline void
vusb_cdc_log_heartbeat(const struct vusb_cdc_ops *ops, const struct vusb_cdc_state *st, uint8_t rep46)
{
	vusb_cdc_log_heartbeat_ex(ops, st, rep46, 0u, 0u);
}

static inline uint64_t
vusb_cdc_dma_iova(const struct vusb_cdc_state *st, const volatile void *ptr)
{
	uintptr_t off = (uintptr_t)ptr - (uintptr_t)st->dma;
	return st->dma_iova + (uint64_t)off;
}

static inline bool
vusb_dwc3_epcmd(const struct vusb_cdc_ops *ops, uintptr_t dwc_va, uint32_t ep,
    uint32_t cmd, uint32_t par0, uint32_t par1, uint32_t par2, uint32_t *cmd_out)
{
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DEPCMDPAR2(ep), par2);
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DEPCMDPAR1(ep), par1);
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DEPCMDPAR0(ep), par0);
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DEPCMD(ep), cmd | VUSB_DEPCMD_CMDACT);
	for (uint32_t i = 0u; i < 1000u; i++) {
		uint32_t cur = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DEPCMD(ep));
		if ((cur & VUSB_DEPCMD_CMDACT) == 0u) {
			if (cmd_out != NULL) {
				*cmd_out = cur;
			}
			return true;
		}
		if (ops->spin_us != NULL) {
			ops->spin_us(ops->ctx, 5u);
		}
	}
	return false;
}

static inline bool
vusb_dwc3_start_xfer(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st,
    uint32_t ep, volatile struct vusb_cdc_trb *trb,
    volatile void *buf, uint32_t len, uint32_t trb_type)
{
	uint64_t buf_iova = buf != NULL ? vusb_cdc_dma_iova(st, buf) : 0ULL;
	uint64_t trb_iova = vusb_cdc_dma_iova(st, trb);

	trb->ptr_lo = (uint32_t)buf_iova;
	trb->ptr_hi = (uint32_t)(buf_iova >> 32);
	trb->size = len & 0x00ffffffu;
	trb->ctrl = trb_type | VUSB_TRB_LST | VUSB_TRB_IOC | VUSB_TRB_HWO;

	if (ops->sync_dma != NULL) {
		if (buf != NULL && len > 0u) {
			ops->sync_dma(ops->ctx, (uintptr_t)buf, len, true);
		}
		ops->sync_dma(ops->ctx, (uintptr_t)trb, sizeof(*trb), true);
	}

	uint32_t cmd_done = 0u;
	if (!vusb_dwc3_epcmd(ops, st->dwc_va, ep, VUSB_DEPCMD_STARTTRANSFER,
	    (uint32_t)(trb_iova >> 32), (uint32_t)trb_iova, 0u, &cmd_done)) {
		st->ep_cmd_errs++;
		st->last_ep_cmd_err = (ep << 24) | (VUSB_DEPCMD_STARTTRANSFER << 16) | 0xffffu;
		return false;
	}
	if ((cmd_done & 0x0000f000u) != 0u) {
		st->ep_cmd_errs++;
		st->last_ep_cmd_err = (ep << 24) | (VUSB_DEPCMD_STARTTRANSFER << 16) | (cmd_done & 0xffffu);
		return false;
	}
	st->ep_active[ep] = true;
	st->ep_rsc_idx[ep] = (uint8_t)((cmd_done & VUSB_DEPCMD_RSCIDX_MASK) >> VUSB_DEPCMD_RSCIDX_SHIFT);
	return true;
}

static inline void
vusb_dwc3_end_ep(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st, uint32_t ep)
{
	if (!st->ep_active[ep]) {
		return;
	}
	uint32_t cmd = VUSB_DEPCMD_ENDTRANSFER | VUSB_DEPCMD_HIPRI_FORCERM |
	    ((uint32_t)st->ep_rsc_idx[ep] << VUSB_DEPCMD_RSCIDX_SHIFT);
	(void)vusb_dwc3_epcmd(ops, st->dwc_va, ep, cmd, 0u, 0u, 0u, NULL);
	/* Per Synopsys DWC3 Databook §6.3.2.5.8: allow hardware to release EP resource */
	if (ops->spin_us != NULL) {
		ops->spin_us(ops->ctx, 100u);
	}
	st->ep_active[ep] = false;
	st->ep_rsc_idx[ep] = 0u;
}

static inline bool
vusb_cdc_cfg_ep(const struct vusb_cdc_ops *ops, uintptr_t dwc_va, uint32_t phys_ep,
    uint32_t ep_type, uint32_t mps, uint32_t fifo_num, uint32_t interval_m1,
    bool nrdy_en, bool modify)
{
	uint32_t par0 = ((ep_type & 3u) << 1) | ((mps & 0x7ffu) << 3) |
	    ((fifo_num & 0x1fu) << 17) | ((modify ? 2u : 0u) << 30);
	uint32_t par1 = (1u << 8) | (nrdy_en ? (1u << 10) : 0u) |
	    ((interval_m1 & 0xffu) << 16) | ((phys_ep & 0x1fu) << 25);
	uint32_t cmd_done = 0u;
	if (!vusb_dwc3_epcmd(ops, dwc_va, phys_ep, VUSB_DEPCMD_SETEPCONFIG, par0, par1, 0u, &cmd_done)) {
		return false;
	}
	/*
	 * Synopsys DWC3 Databook §8.1.5 / Linux dwc3_gadget_conndone_interrupt():
	 * On CONNECTDONE (modify=true), issue DEPCFG(MODIFY) ONLY — NEVER issue
	 * DEPXFERCFG (SETTRANSFRESOURCE) again without DEPSTARTCFG, or DWC3 aborts/corrupts
	 * the already-armed EP0_OUT SETUP transfer resource!
	 */
	if (modify) {
		return true;
	}
	return vusb_dwc3_epcmd(ops, dwc_va, phys_ep, VUSB_DEPCMD_SETTRANSFRESOURCE, 1u, 0u, 0u, NULL);
}

static inline bool
vusb_cdc_arm_setup(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	st->ep0_phase = VUSB_EP0_ARMED_SETUP;
	st->ep0_pending_addr = false;
	st->ep0_pending_cfg = false;
	st->ep0_pending_line_coding = false;
	st->ep0_pending_ntb_in_size = false;
	st->ep0_pending_max_dgram = false;
	return vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_OUT,
	    &st->dma->trbs[VUSB_PHYS_EP0_OUT], st->dma->ep0_setup, 8u, VUSB_TRB_TYPE_CTRL_SETUP);
}

static inline void
vusb_cdc_stall_rearm_ep0_ex(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st, uint8_t reason)
{
	/*
	 * Synopsys DWC3 Databook §8.2.3 & Linux dwc3_ep0_stall_and_restart():
	 * 1. End any active EP0_IN / EP0_OUT transfer so DEPSTRTXFER(EP0_OUT) never hits
	 *    CmdStatus=1 (NO_TRANSFER_RESOURCE / 0x00061006).
	 * 2. Issue SETSTALL ONLY on EP0_OUT (phys ep 0), NEVER on EP0_IN (phys ep 1):
	 *    DWC3 hardware auto-clears EP0_OUT STALL on the next SETUP, whereas EP0_IN
	 *    SETSTALL stays permanently wedged and breaks subsequent GET_DESCRIPTOR/SET_CONFIG!
	 */
	st->ep0_stalls++;
	st->last_stall_setup = st->last_setup;
	st->last_stall_reason = reason;
	st->last_stall_phase = st->ep0_phase;
	if (st->ep0_stalls == 1u) {
		for (uint32_t i = 0u; i < 4u; i++) {
			st->stall_hist[i] = st->depevt_hist[(st->depevt_hist_idx + i) & 3u];
		}
	}
	if (st->ep_active[VUSB_PHYS_EP0_IN]) {
		vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP0_IN);
	}
	if (st->ep_active[VUSB_PHYS_EP0_OUT]) {
		vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP0_OUT);
	}
	(void)vusb_dwc3_epcmd(ops, st->dwc_va, VUSB_PHYS_EP0_OUT, VUSB_DEPCMD_SETSTALL, 0u, 0u, 0u, NULL);
	(void)vusb_cdc_arm_setup(ops, st);
}

static inline void
vusb_cdc_stall_rearm_ep0(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	vusb_cdc_stall_rearm_ep0_ex(ops, st, 0u);
}

static inline void
vusb_cdc_arm_bulk_out(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (!st->configured || st->rx_armed) {
		return;
	}
	uint32_t mps = st->high_speed ? 512u : 64u;
	if (vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP1_OUT,
	    &st->dma->trbs[VUSB_PHYS_EP1_OUT], st->dma->bulk_out_buf, mps, VUSB_TRB_TYPE_NORMAL)) {
		st->rx_armed = true;
	}
}

static inline void
vusb_ncm_arm_bulk_out(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (!st->configured || !st->net_enabled || st->ncm_alt != 1u || st->ncm_rx_armed) {
		return;
	}
	if (ops->sync_dma != NULL) {
		ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ncm_out_buf, VNCM_NTB_MAX_SIZE, false);
	}
	/* VNCM_NTB_MAX_SIZE (2048 B) is an exact multiple of HS (512 B) and FS (64 B) MPS */
	if (vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP2_OUT,
	    &st->dma->trbs[VUSB_PHYS_EP2_OUT], st->dma->ncm_out_buf, VNCM_NTB_MAX_SIZE, VUSB_TRB_TYPE_NORMAL)) {
		st->ncm_rx_armed = true;
	}
}

static inline void
vusb_ncm_pump_notif(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (!st->active || st->quiesced || !st->configured || !st->net_enabled || st->ncm_int_busy) {
		return;
	}
	if (st->ncm_notif_stage == 1u) {
		vncm_build_notif_conn(st->dma->ncm_int_buf, 2u, st->ncm_alt == 1u);
		if (vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP3_IN,
		    &st->dma->trbs[VUSB_PHYS_EP3_IN], st->dma->ncm_int_buf, 8u, VUSB_TRB_TYPE_NORMAL)) {
			st->ncm_int_busy = true;
			st->ncm_notif_stage = (st->ncm_alt == 1u) ? 2u : 0u;
		}
	} else if (st->ncm_notif_stage == 2u) {
		uint32_t bps = st->high_speed ? UINT32_C(480000000) : UINT32_C(12000000);
		vncm_build_notif_speed(st->dma->ncm_int_buf, 2u, bps);
		if (vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP3_IN,
		    &st->dma->trbs[VUSB_PHYS_EP3_IN], st->dma->ncm_int_buf, 16u, VUSB_TRB_TYPE_NORMAL)) {
			st->ncm_int_busy = true;
			st->ncm_notif_stage = 0u;
		}
	}
}

static inline bool
vusb_ncm_enqueue_tx(struct vusb_cdc_state *st, const uint8_t *frame, uint32_t len)
{
	if (st == NULL || frame == NULL || len < VNCM_ETH_MIN_LEN || len > VNCM_ETH_MAX_LEN) {
		return false;
	}
	uint32_t next = (st->ncm_tx_head + 1u) & (VUSB_NCM_TX_Q_SLOTS - 1u);
	if (next == st->ncm_tx_tail) {
		return false;
	}
	vusb_copy_mem(st->ncm_tx_q[st->ncm_tx_head], frame, len);
	st->ncm_tx_q_len[st->ncm_tx_head] = (uint16_t)len;
	st->ncm_tx_head = next;
	return true;
}

static inline void
vusb_ncm_try_tx(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (!st->active || st->quiesced || !st->configured || !st->net_enabled ||
	    st->ncm_alt != 1u || st->ncm_tx_busy) {
		return;
	}
	if (st->ncm_tx_need_zlp) {
		if (vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP4_IN,
		    &st->dma->trbs[VUSB_PHYS_EP4_IN], NULL, 0u, VUSB_TRB_TYPE_NORMAL)) {
			st->ncm_tx_busy = true;
			st->ncm_tx_need_zlp = false;
		}
		return;
	}
	if (st->ncm_tx_head == st->ncm_tx_tail) {
		return;
	}
	uint32_t next_tail = st->ncm_tx_tail;
	uint32_t packed_frames = 0u;
	uint32_t max_ntb = (st->ncm_ntb_in_size >= 1600u && st->ncm_ntb_in_size <= VNCM_NTB_MAX_SIZE)
	    ? st->ncm_ntb_in_size : VNCM_NTB_MAX_SIZE;
	uint32_t ntb_len = vncm_pack_ntb16_multi(st->dma->ncm_in_buf, max_ntb,
	    st->ncm_tx_seq, st->ncm_tx_q, st->ncm_tx_q_len,
	    VUSB_NCM_TX_Q_SLOTS - 1u, st->ncm_tx_head, &next_tail, &packed_frames);
	if (ntb_len == 0u || packed_frames == 0u) {
		st->ncm_tx_tail = next_tail;
		return;
	}
	if (vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP4_IN,
	    &st->dma->trbs[VUSB_PHYS_EP4_IN], st->dma->ncm_in_buf, ntb_len, VUSB_TRB_TYPE_NORMAL)) {
		uint32_t mps = st->high_speed ? 512u : 64u;
		st->ncm_tx_seq++;
		st->ncm_tx_tail = next_tail;
		st->ncm_tx_busy = true;
		st->ncm_tx_need_zlp = (ntb_len < max_ntb && (ntb_len % mps) == 0u);
		st->ncm_tx_frames += packed_frames;
		st->ncm_tx_ntbs++;
	}
}

/* End only a live data alternate. Called with the controller lock.
 * Do not carry an old NTB queue into the next interface selection. */
static inline void
vusb_ncm_close_data(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (st->net_enabled && st->ncm_alt == 1u) {
		st->ncm_tx_tail = st->ncm_tx_head;
		st->ncm_tx_need_zlp = false;
		if (ops->on_ncm_close != NULL) {
			ops->on_ncm_close(ops->ctx);
		}
	}
}

static inline void
vusb_ncm_set_alt(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st, uint8_t alt)
{
	if (!st->configured || !st->net_enabled) {
		return;
	}
	uint32_t base_ena = (1u << VUSB_PHYS_EP0_OUT) | (1u << VUSB_PHYS_EP0_IN) |
	    (1u << VUSB_PHYS_EP1_OUT) | (1u << VUSB_PHYS_EP1_IN) |
	    (1u << VUSB_PHYS_EP2_IN) | (1u << VUSB_PHYS_EP3_IN);
	if (alt == 0u) {
		vusb_ncm_close_data(ops, st);
		vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP4_IN);
		vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP2_OUT);
		ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DALEPENA, base_ena);
		st->ncm_alt = 0u;
		st->ncm_rx_armed = false;
		st->ncm_tx_busy = false;
		st->ncm_tx_need_zlp = false;
		st->ncm_notif_stage = 1u;
		vusb_ncm_pump_notif(ops, st);
	} else {
		ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DALEPENA,
		    base_ena | (1u << VUSB_PHYS_EP2_OUT) | (1u << VUSB_PHYS_EP4_IN));
		st->ncm_alt = 1u;
		st->ncm_rx_armed = false;
		st->ncm_tx_busy = false;
		st->ncm_tx_need_zlp = false;
		vusb_ncm_arm_bulk_out(ops, st);
		st->ncm_notif_stage = 1u;
		vusb_ncm_pump_notif(ops, st);
		if (ops->log != NULL) {
			ops->log(ops->ctx, "VENICE-USB: ncm=active(alt=1 ep=0x02/0x84/0x83)\n");
		}
	}
}

static inline bool
vusb_cdc_configure_data_eps(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	vusb_ncm_close_data(ops, st);
	uint32_t bulk_mps = st->high_speed ? 512u : 64u;
	uint32_t int_binterval_m1 = st->high_speed ? 8u : 15u;

	if (!vusb_dwc3_epcmd(ops, st->dwc_va, VUSB_PHYS_EP0_OUT,
	    VUSB_DEPCMD_STARTNEWCONFIG | (2u << VUSB_DEPCMD_RSCIDX_SHIFT), 0u, 0u, 0u, NULL)) {
		return false;
	}
	if (!vusb_cdc_cfg_ep(ops, st->dwc_va, VUSB_PHYS_EP1_OUT, 2u, bulk_mps, 0u, 0u, false, false)) {
		return false;
	}
	if (!vusb_cdc_cfg_ep(ops, st->dwc_va, VUSB_PHYS_EP1_IN, 2u, bulk_mps, 1u, 0u, false, false)) {
		return false;
	}
	if (!vusb_cdc_cfg_ep(ops, st->dwc_va, VUSB_PHYS_EP2_IN, 3u, 16u, 2u, int_binterval_m1, false, false)) {
		return false;
	}
	uint32_t ena = (1u << VUSB_PHYS_EP0_OUT) | (1u << VUSB_PHYS_EP0_IN) |
	    (1u << VUSB_PHYS_EP1_OUT) | (1u << VUSB_PHYS_EP1_IN) | (1u << VUSB_PHYS_EP2_IN);
	if (st->net_enabled) {
		if (!vusb_cdc_cfg_ep(ops, st->dwc_va, VUSB_PHYS_EP3_IN, 3u, 16u, 3u, int_binterval_m1, false, false) ||
		    !vusb_cdc_cfg_ep(ops, st->dwc_va, VUSB_PHYS_EP2_OUT, 2u, bulk_mps, 0u, 0u, false, false) ||
		    !vusb_cdc_cfg_ep(ops, st->dwc_va, VUSB_PHYS_EP4_IN, 2u, bulk_mps, 4u, 0u, false, false)) {
			return false;
		}
		ena |= (1u << VUSB_PHYS_EP3_IN);
	}
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DALEPENA, ena);
	st->configured = true;
	st->ep0_halted_mask = 0u;
	st->tx_busy = false;
	st->rx_armed = false;
	st->int_busy = false;
	st->ncm_alt = 0u;
	st->ncm_rx_armed = false;
	st->ncm_tx_busy = false;
	st->ncm_tx_need_zlp = false;
	st->ncm_int_busy = false;
	st->ncm_notif_stage = 0u;
	vusb_cdc_arm_bulk_out(ops, st);
	return true;
}

static inline void
vusb_cdc_disable_data_eps(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	vusb_ncm_close_data(ops, st);
	if (st->net_enabled) {
		vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP4_IN);
		vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP3_IN);
		vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP2_OUT);
	}
	vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP2_IN);
	vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP1_IN);
	vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP1_OUT);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DALEPENA,
	    (1u << VUSB_PHYS_EP0_OUT) | (1u << VUSB_PHYS_EP0_IN));
	st->configured = false;
	st->tx_busy = false;
	st->rx_armed = false;
	st->int_busy = false;
	st->ncm_alt = 0u;
	st->ncm_rx_armed = false;
	st->ncm_tx_busy = false;
	st->ncm_tx_need_zlp = false;
	st->ncm_int_busy = false;
	st->ncm_notif_stage = 0u;
}

static inline uint32_t
vusb_cdc_build_descriptor(const struct vusb_cdc_state *st, uint16_t val, uint8_t *out, uint32_t cap)
{
	uint8_t desc_type = (uint8_t)(val >> 8);
	uint8_t desc_idx = (uint8_t)(val & 0xffu);
	uint32_t len = 0u;

	if (desc_type == 1u && desc_idx == 0u) {
		uint16_t pid = st->net_enabled ? VUSB_CDC_PID_COMP : VUSB_CDC_PID;
		const uint8_t dev[18] = {
			18u, 1u, 0x00u, 0x02u,
			st->net_enabled ? 0xefu : 0x02u,
			st->net_enabled ? 0x02u : 0x00u,
			st->net_enabled ? 0x01u : 0x00u,
			64u,
			(uint8_t)(VUSB_CDC_VID & 0xffu), (uint8_t)(VUSB_CDC_VID >> 8),
			(uint8_t)(pid & 0xffu), (uint8_t)(pid >> 8),
			0x00u, 0x01u, 1u, 2u, 3u, 1u
		};
		len = sizeof(dev);
		if (len <= cap) vusb_copy_mem(out, dev, len);
		return len <= cap ? len : 0u;
	}
	if (desc_type == 6u && desc_idx == 0u) {
		const uint8_t qual[10] = {
			10u, 6u, 0x00u, 0x02u,
			st->net_enabled ? 0xefu : 0x02u,
			st->net_enabled ? 0x02u : 0x00u,
			st->net_enabled ? 0x01u : 0x00u,
			64u, 1u, 0u
		};
		len = sizeof(qual);
		if (len <= cap) vusb_copy_mem(out, qual, len);
		return len <= cap ? len : 0u;
	}
	if ((desc_type == 2u || desc_type == 7u) && desc_idx == 0u) {
		bool use_hs = (st->high_speed != (desc_type == 7u));
		uint8_t lo = use_hs ? 0x00u : 64u;
		uint8_t hi = use_hs ? 0x02u : 0x00u;
		uint8_t b_int = use_hs ? 9u : 16u;
		if (!st->net_enabled) {
			const uint8_t cfg[67] = {
				9u, desc_type, 67u, 0u, 2u, 1u, 0u, 0x80u, 50u,
				9u, 4u, 0u, 0u, 1u, 0x02u, 0x02u, 0x01u, 0u,
				5u, 0x24u, 0x00u, 0x10u, 0x01u,
				5u, 0x24u, 0x01u, 0x00u, 0x01u,
				4u, 0x24u, 0x02u, 0x02u,
				5u, 0x24u, 0x06u, 0x00u, 0x01u,
				7u, 5u, 0x82u, 0x03u, 16u, 0u, b_int,
				9u, 4u, 1u, 0u, 2u, 0x0au, 0x00u, 0x00u, 0u,
				7u, 5u, 0x01u, 0x02u, lo, hi, 0u,
				7u, 5u, 0x81u, 0x02u, lo, hi, 0u,
			};
			len = sizeof(cfg);
			if (len <= cap) vusb_copy_mem(out, cfg, len);
			return len <= cap ? len : 0u;
		}
		/* Composite CDC-ACM (IAD0 IF 0+1) + CDC-NCM 1.0 (IAD1 IF 2+3): exact 160 bytes */
		const uint8_t comp_cfg[160] = {
			/* Configuration Descriptor (9 B): wTotalLength = 160, bNumInterfaces = 4 */
			9u, desc_type, 160u, 0u, 4u, 1u, 0u, 0x80u, 50u,
			/* IAD 0: CDC-ACM (IF 0..1) (8 B) */
			8u, 0x0bu, 0u, 2u, 0x02u, 0x02u, 0x01u, 0u,
			/* IF 0: CDC-ACM Control (9 B) */
			9u, 4u, 0u, 0u, 1u, 0x02u, 0x02u, 0x01u, 0u,
			5u, 0x24u, 0x00u, 0x10u, 0x01u, /* Header */
			5u, 0x24u, 0x01u, 0x00u, 0x01u, /* Call Mgmt */
			4u, 0x24u, 0x02u, 0x02u,        /* ACM */
			5u, 0x24u, 0x06u, 0x00u, 0x01u, /* Union IF0->IF1 */
			7u, 5u, 0x82u, 0x03u, 16u, 0u, b_int, /* EP 0x82 INT IN */
			/* IF 1: CDC-ACM Data (9 B + 14 B) */
			9u, 4u, 1u, 0u, 2u, 0x0au, 0x00u, 0x00u, 0u,
			7u, 5u, 0x01u, 0x02u, lo, hi, 0u, /* EP 0x01 Bulk OUT */
			7u, 5u, 0x81u, 0x02u, lo, hi, 0u, /* EP 0x81 Bulk IN */
			/* IAD 1: CDC-NCM 1.0 (IF 2..3) (8 B) */
			8u, 0x0bu, 2u, 2u, 0x02u, 0x0du, 0x00u, 0u,
			/* IF 2: CDC-NCM Control (9 B + 5 + 5 + 13 + 6 + 7 = 45 B) */
			9u, 4u, 2u, 0u, 1u, 0x02u, 0x0du, 0x00u, 0u,
			5u, 0x24u, 0x00u, 0x10u, 0x01u, /* Header */
			5u, 0x24u, 0x06u, 0x02u, 0x03u, /* Union IF2->IF3 */
			13u, 0x24u, 0x0fu, 4u, 0u, 0u, 0u, 0u, 0xeau, 0x05u, 0u, 0u, 0u, /* Ethernet (iMAC=4, MTU 1514) */
			6u, 0x24u, 0x1au, 0x00u, 0x01u, 0x00u, /* NCM Functional (v1.00, caps=0) */
			7u, 5u, 0x83u, 0x03u, 16u, 0u, b_int, /* EP 0x83 INT IN */
			/* IF 3 Alt 0: CDC-NCM Data Idle (9 B, 0 EPs) */
			9u, 4u, 3u, 0u, 0u, 0x0au, 0x00u, 0x01u, 0u,
			/* IF 3 Alt 1: CDC-NCM Data Active (9 B + 14 B) */
			9u, 4u, 3u, 1u, 2u, 0x0au, 0x00u, 0x01u, 0u,
			7u, 5u, 0x02u, 0x02u, lo, hi, 0u, /* EP 0x02 Bulk OUT */
			7u, 5u, 0x84u, 0x02u, lo, hi, 0u, /* EP 0x84 Bulk IN */
		};
		len = sizeof(comp_cfg);
		if (len <= cap) vusb_copy_mem(out, comp_cfg, len);
		return len <= cap ? len : 0u;
	}
	if (desc_type == 3u) {
		if (desc_idx == 0u) {
			static const uint8_t lang[4] = { 4u, 3u, 0x09u, 0x04u };
			len = sizeof(lang);
			if (len <= cap) vusb_copy_mem(out, lang, len);
			return len <= cap ? len : 0u;
		}
		const char *s = NULL;
		if (desc_idx == 1u) s = "HakiOS";
		else if (desc_idx == 2u) s = st->net_enabled ? "Venice CDC-ACM+NCM" : "Venice CDC-ACM Console";
		else if (desc_idx == 3u) s = "24B119";
		else if (desc_idx == 4u && st->net_enabled) s = "0256454E4902";
		if (s != NULL) {
			uint32_t chars = 0u;
			while (s[chars] != '\0' && (2u + 2u * (chars + 1u)) <= cap) {
				out[2u + 2u * chars] = (uint8_t)s[chars];
				out[3u + 2u * chars] = 0u;
				chars++;
			}
			len = 2u + 2u * chars;
			out[0] = (uint8_t)len;
			out[1] = 3u;
			return len;
		}
	}
	return 0u;
}

static inline void
vusb_cdc_log_state(const struct vusb_cdc_ops *ops, const struct vusb_cdc_state *st)
{
	if (ops == NULL || ops->log == NULL || st == NULL || st->dwc_va == 0u) {
		return;
	}
	uint32_t dsts = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DSTS);
	uint32_t dctl = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DCTL);
	char msg[144];
	snprintf(msg, sizeof(msg),
	    "VENICE-USB-CDC: dsts=0x%08x dctl=0x%08x cfg=%u dtr=%u tx_pkt=%u rx_b=%u rst=%u\n",
	    dsts, dctl, (unsigned)st->config_val, st->dtr_active ? 1u : 0u,
	    st->tx_packets, st->rx_bytes, st->usb_resets);
	ops->log(ops->ctx, msg);
}

static inline bool
vusb_cdc_cmd_eq(const char *cmd, uint32_t len, const char *lit)
{
	uint32_t i = 0u;
	while (lit[i] != '\0') {
		if (i >= len || cmd[i] != lit[i]) {
			return false;
		}
		i++;
	}
	return i == len;
}

static inline void
vusb_cdc_ring_write(struct vusb_cdc_state *st, const char *buf, size_t len);

static inline void
vusb_cdc_dispatch_rx_cmd(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st,
    const char *cmd, uint32_t len)
{
	if (st == NULL || !st->acm_cons_enabled) {
		return;
	}
	/* Trim leading/trailing ASCII whitespace */
	uint32_t s = 0u;
	while (s < len && (cmd[s] == ' ' || cmd[s] == '\t' || cmd[s] == '\r' || cmd[s] == '\n')) {
		s++;
	}
	while (len > s && (cmd[len - 1u] == ' ' || cmd[len - 1u] == '\t' || cmd[len - 1u] == '\r' || cmd[len - 1u] == '\n')) {
		len--;
	}
	uint32_t clen = len - s;
	if (clen == 0u) {
		return;
	}
	if (vusb_cdc_cmd_eq(cmd + s, clen, "ping")) {
		static const char pong[] = "PONG\n";
		vusb_cdc_ring_write(st, pong, sizeof(pong) - 1u);
		st->rx_pings++;
	} else if (vusb_cdc_cmd_eq(cmd + s, clen, "status")) {
		uint32_t dsts = (ops != NULL && ops->rd32 != NULL && st->dwc_va != 0u)
		    ? ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DSTS) : 0u;
		uint32_t dctl = (ops != NULL && ops->rd32 != NULL && st->dwc_va != 0u)
		    ? ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DCTL) : 0u;
		char smsg[160];
		int n = snprintf(smsg, sizeof(smsg),
		    "VENICE-USB-CDC: dsts=0x%08x dctl=0x%08x cfg=%u dtr=%u tx_pkt=%u rx_b=%u rst=%u\n",
		    dsts, dctl, (unsigned)st->config_val, st->dtr_active ? 1u : 0u,
		    st->tx_packets, st->rx_bytes, st->usb_resets);
		if (n > 0) {
			size_t slen = (size_t)n < sizeof(smsg) ? (size_t)n : (sizeof(smsg) - 1u);
			vusb_cdc_ring_write(st, smsg, slen);
		}
	} else if (vusb_cdc_cmd_eq(cmd + s, clen, "stop") ||
	    vusb_cdc_cmd_eq(cmd + s, clen, "return") ||
	    vusb_cdc_cmd_eq(cmd + s, clen, "reboot")) {
		static const char stop_msg[] = "[USB-STOP] triggering clean return...\n";
		vusb_cdc_ring_write(st, stop_msg, sizeof(stop_msg) - 1u);
		st->stop_requested = true;
		if (ops != NULL && ops->on_stop != NULL) {
			ops->on_stop(ops->ctx);
		}
	}
}

static inline void
vusb_cdc_process_rx_bytes(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st,
    const uint8_t *buf, uint32_t len)
{
	bool had_nl = false;
	for (uint32_t i = 0u; i < len; i++) {
		char c = (char)buf[i];
		if (c == '\r' || c == '\n') {
			had_nl = true;
			if (st->rx_cmd_len > 0u) {
				vusb_cdc_dispatch_rx_cmd(ops, st, st->rx_cmd_buf, st->rx_cmd_len);
				st->rx_cmd_len = 0u;
			}
		} else if (st->rx_cmd_len + 1u < (uint32_t)sizeof(st->rx_cmd_buf)) {
			st->rx_cmd_buf[st->rx_cmd_len++] = c;
		} else {
			/* Oversized junk line: reset accumulator */
			st->rx_cmd_len = 0u;
		}
	}
	/* Also accept bare exact single-packet commands without trailing newline */
	if (!had_nl && st->rx_cmd_len > 0u &&
	    (vusb_cdc_cmd_eq(st->rx_cmd_buf, st->rx_cmd_len, "ping") ||
	     vusb_cdc_cmd_eq(st->rx_cmd_buf, st->rx_cmd_len, "status") ||
	     vusb_cdc_cmd_eq(st->rx_cmd_buf, st->rx_cmd_len, "stop") ||
	     vusb_cdc_cmd_eq(st->rx_cmd_buf, st->rx_cmd_len, "return") ||
	     vusb_cdc_cmd_eq(st->rx_cmd_buf, st->rx_cmd_len, "reboot"))) {
		vusb_cdc_dispatch_rx_cmd(ops, st, st->rx_cmd_buf, st->rx_cmd_len);
		st->rx_cmd_len = 0u;
	}
}

static inline void
vusb_cdc_handle_setup(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (ops->sync_dma != NULL) {
		ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ep0_setup, 8u, false);
	}
	uint8_t bm = st->dma->ep0_setup[0];
	uint8_t req = st->dma->ep0_setup[1];
	uint16_t val = (uint16_t)((uint16_t)st->dma->ep0_setup[2] | ((uint16_t)st->dma->ep0_setup[3] << 8));
	uint16_t idx = (uint16_t)((uint16_t)st->dma->ep0_setup[4] | ((uint16_t)st->dma->ep0_setup[5] << 8));
	uint16_t wlen = (uint16_t)((uint16_t)st->dma->ep0_setup[6] | ((uint16_t)st->dma->ep0_setup[7] << 8));

	st->ep0_setups++;
	uint32_t su_word = ((uint32_t)bm << 24) | ((uint32_t)req << 16) | (uint32_t)val;
	st->last_setup = su_word;
	st->last_setup_wlen = wlen;
	if (st->ep0_hist_cnt < 24u) {
		st->ep0_hist[st->ep0_hist_cnt++] = su_word;
	}
	if (bm == 0x80u && req == 0x06u && val == 0x0304u) {
		st->str4_req++;
	}
	st->ep0_pending_addr = false;
	st->ep0_pending_cfg = false;
	st->ep0_pending_line_coding = false;
	st->ep0_pending_ntb_in_size = false;
	st->ep0_pending_max_dgram = false;

	if (bm == 0x80u && req == 0x06u && wlen > 0u) {
		uint32_t dlen = vusb_cdc_build_descriptor(st, val, st->dma->ep0_buf, 256u);
		if (dlen > 0u) {
			uint32_t send_len = dlen < wlen ? dlen : wlen;
			if (send_len > 256u) send_len = 256u;
			st->ep0_phase = VUSB_EP0_DATA_IN;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
			    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, send_len, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		vusb_cdc_stall_rearm_ep0_ex(ops, st, 1u);
		return;
	}
	if (bm == 0x00u && req == 0x05u && val <= 127u && idx == 0u && wlen == 0u) {
		/*
		 * Synopsys DWC3 Databook §8.2.2: DCFG.DEVADDR MUST be written BEFORE
		 * the Status stage; hardware holds address 0 until Status IN ACK, then
		 * atomically switches to the new address.
		 */
		st->dev_addr = (uint8_t)val;
		uint32_t dcfg = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DCFG);
		dcfg = (dcfg & ~VUSB_DWC3_DCFG_DEVADDR_MASK) |
		    (((uint32_t)st->dev_addr << VUSB_DWC3_DCFG_DEVADDR_SHIFT) & VUSB_DWC3_DCFG_DEVADDR_MASK);
		ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DCFG, dcfg);
		st->ep0_phase = VUSB_EP0_WAIT_STATUS;
		st->ep0_status_trb = 3u;
		return;
	}
	if (bm == 0x00u && req == 0x09u && val <= 1u && idx == 0u && wlen == 0u) {
		/*
		 * Configure/disable data endpoints BEFORE sending Status ACK so EP1/EP2
		 * are live in DALEPENA the instant the host finishes SET_CONFIGURATION.
		 */
		st->config_val = (uint8_t)val;
		if (st->config_val == 1u) {
			if (!vusb_cdc_configure_data_eps(ops, st)) {
				st->config_val = 0u;
				vusb_cdc_stall_rearm_ep0_ex(ops, st, 2u);
				return;
			}
			st->cfg_time_ns = (ops->now_ns != NULL) ? ops->now_ns(ops->ctx) : 0ULL;
			if (ops->log != NULL) {
				char msg[96];
				snprintf(msg, sizeof(msg), "VENICE-USB: cdc=configured(speed=%s addr=%u)\n",
				    st->high_speed ? "HS" : "FS", (unsigned)st->dev_addr);
				ops->log(ops->ctx, msg);
			}
			vusb_cdc_log_state(ops, st);
		} else {
			vusb_cdc_disable_data_eps(ops, st);
			vusb_cdc_log_state(ops, st);
		}
		st->ep0_phase = VUSB_EP0_WAIT_STATUS;
		st->ep0_status_trb = 3u;
		return;
	}
	if (bm == 0x80u && req == 0x08u && wlen == 1u) {
		st->dma->ep0_buf[0] = st->config_val;
		st->ep0_phase = VUSB_EP0_DATA_IN;
		st->ep0_status_trb = 4u;
		(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
		    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 1u, VUSB_TRB_TYPE_CTRL_DATA);
		return;
	}
	if ((bm == 0x80u || bm == 0x81u || bm == 0x82u) && req == 0x00u && wlen == 2u) {
		st->dma->ep0_buf[0] = 0u;
		st->dma->ep0_buf[1] = 0u;
		st->ep0_phase = VUSB_EP0_DATA_IN;
		st->ep0_status_trb = 4u;
		(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
		    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 2u, VUSB_TRB_TYPE_CTRL_DATA);
		return;
	}
	if (bm == 0x02u && (req == 0x01u || req == 0x03u) && wlen == 0u) {
		uint32_t phys = (idx == 0x01u) ? VUSB_PHYS_EP1_OUT :
		    (idx == 0x81u) ? VUSB_PHYS_EP1_IN :
		    (idx == 0x82u) ? VUSB_PHYS_EP2_IN :
		    (st->net_enabled && idx == 0x02u) ? VUSB_PHYS_EP2_OUT :
		    (st->net_enabled && idx == 0x83u) ? VUSB_PHYS_EP3_IN :
		    (st->net_enabled && idx == 0x84u) ? VUSB_PHYS_EP4_IN : 0xffu;
		if (phys != 0xffu && st->configured) {
			(void)vusb_dwc3_epcmd(ops, st->dwc_va, phys,
			    req == 0x01u ? VUSB_DEPCMD_CLEARSTALL : VUSB_DEPCMD_SETSTALL, 0u, 0u, 0u, NULL);
			if (req == 0x01u) {
				if (phys == VUSB_PHYS_EP1_OUT) {
					vusb_cdc_arm_bulk_out(ops, st);
				} else if (phys == VUSB_PHYS_EP2_OUT) {
					vusb_ncm_arm_bulk_out(ops, st);
				}
			}
		}
		st->ep0_phase = VUSB_EP0_WAIT_STATUS;
		st->ep0_status_trb = 3u;
		return;
	}
	/* CDC ACM class requests */
	if (bm == 0x21u && req == 0x20u && wlen == 7u) { /* SET_LINE_CODING */
		/*
		 * Synopsys DWC3 Databook §8.2.3.3 & Linux dwc3_ep0_start_trans():
		 * Control-OUT TRB BUFSIZ MUST be an integer multiple of EP0 MaxPacketSize (64 B).
		 * Passing 7 B causes DWC3 to wedge EP0_OUT in DATA_OUT forever.
		 */
		uint32_t out_trb_len = vusb_ep0_out_trb_len(wlen);
		if (ops->sync_dma != NULL) {
			ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ep0_buf, out_trb_len, false);
		}
		st->ep0_pending_line_coding = true;
		st->ep0_phase = VUSB_EP0_DATA_OUT;
		st->ep0_status_trb = 4u;
		(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_OUT,
		    &st->dma->trbs[VUSB_PHYS_EP0_OUT], st->dma->ep0_buf, out_trb_len, VUSB_TRB_TYPE_CTRL_DATA);
		return;
	}
	if (bm == 0xa1u && req == 0x21u && wlen == 7u) { /* GET_LINE_CODING */
		vusb_copy_mem(st->dma->ep0_buf, st->line_coding, 7u);
		st->ep0_phase = VUSB_EP0_DATA_IN;
		st->ep0_status_trb = 4u;
		(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
		    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 7u, VUSB_TRB_TYPE_CTRL_DATA);
		return;
	}
	if (bm == 0x21u && req == 0x22u && wlen == 0u) { /* SET_CONTROL_LINE_STATE */
		bool new_dtr = (val & 1u) != 0u;
		bool dtr_changed = (new_dtr != st->dtr_active);
		st->dtr_active = new_dtr;
		st->rts_active = (val & 2u) != 0u;
		if (dtr_changed) {
			if (ops->log != NULL) {
				ops->log(ops->ctx, new_dtr ? "VENICE-USB: cdc=dtr(1)\n" : "VENICE-USB: cdc=dtr(0)\n");
			}
			vusb_cdc_log_state(ops, st);
		}
		st->ep0_phase = VUSB_EP0_WAIT_STATUS;
		st->ep0_status_trb = 3u;
		return;
	}
	if (bm == 0x21u && req == 0x23u && wlen == 0u) { /* SEND_BREAK */
		st->ep0_phase = VUSB_EP0_WAIT_STATUS;
		st->ep0_status_trb = 3u;
		return;
	}
	/* Standard Interface requests + CDC-NCM 1.0 Class requests (when usb_net=1) */
	if (st->net_enabled) {
		if (bm == 0x01u && req == 0x0bu && wlen == 0u) { /* SET_INTERFACE */
			if (idx == 3u && val <= 1u) {
				vusb_ncm_set_alt(ops, st, (uint8_t)val);
				st->ep0_phase = VUSB_EP0_WAIT_STATUS;
				st->ep0_status_trb = 3u;
				return;
			}
			if (idx < 3u && val == 0u) {
				st->ep0_phase = VUSB_EP0_WAIT_STATUS;
				st->ep0_status_trb = 3u;
				return;
			}
		}
		if (bm == 0x81u && req == 0x0au && wlen == 1u) { /* GET_INTERFACE */
			st->dma->ep0_buf[0] = (idx == 3u) ? st->ncm_alt : 0u;
			st->ep0_phase = VUSB_EP0_DATA_IN;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
			    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 1u, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		if (bm == 0xa1u && req == VNCM_REQ_GET_NTB_PARAMETERS && wlen >= 28u) {
			vncm_build_ntb_params(st->dma->ep0_buf, VNCM_NTB_MAX_SIZE);
			st->ep0_phase = VUSB_EP0_DATA_IN;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
			    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 28u, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		if (bm == 0xa1u && req == VNCM_REQ_GET_NET_ADDRESS && wlen >= 6u) {
			uint8_t hmac[6];
			vncm_default_host_mac(hmac);
			vusb_copy_mem(st->dma->ep0_buf, hmac, 6u);
			st->ep0_phase = VUSB_EP0_DATA_IN;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
			    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 6u, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		if (bm == 0xa1u && req == VNCM_REQ_GET_NTB_FORMAT && wlen >= 2u) {
			vncm_wr16_le(st->dma->ep0_buf, 0u); /* NTB-16 */
			st->ep0_phase = VUSB_EP0_DATA_IN;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
			    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 2u, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		if (bm == 0x21u && req == VNCM_REQ_SET_NTB_FORMAT && val == 0u && wlen == 0u) {
			st->ep0_phase = VUSB_EP0_WAIT_STATUS;
			st->ep0_status_trb = 3u;
			return;
		}
		if (bm == 0xa1u && req == VNCM_REQ_GET_NTB_INPUT_SIZE && wlen >= 4u) {
			uint32_t sz = (st->ncm_ntb_in_size >= 1600u) ? st->ncm_ntb_in_size : VNCM_NTB_MAX_SIZE;
			vncm_wr32_le(st->dma->ep0_buf, sz);
			st->ep0_phase = VUSB_EP0_DATA_IN;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
			    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 4u, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		if (bm == 0x21u && req == VNCM_REQ_SET_NTB_INPUT_SIZE && wlen == 4u) {
			uint32_t out_trb_len = vusb_ep0_out_trb_len(wlen);
			if (ops->sync_dma != NULL) {
				ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ep0_buf, out_trb_len, false);
			}
			st->ep0_pending_ntb_in_size = true;
			st->ep0_phase = VUSB_EP0_DATA_OUT;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_OUT,
			    &st->dma->trbs[VUSB_PHYS_EP0_OUT], st->dma->ep0_buf, out_trb_len, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		if (bm == 0xa1u && req == VNCM_REQ_GET_MAX_DATAGRAM_SIZE && wlen >= 2u) {
			vncm_wr16_le(st->dma->ep0_buf, VNCM_ETH_MAX_LEN);
			st->ep0_phase = VUSB_EP0_DATA_IN;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
			    &st->dma->trbs[VUSB_PHYS_EP0_IN], st->dma->ep0_buf, 2u, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		if (bm == 0x21u && req == VNCM_REQ_SET_MAX_DATAGRAM_SIZE && wlen == 2u) {
			uint32_t out_trb_len = vusb_ep0_out_trb_len(wlen);
			if (ops->sync_dma != NULL) {
				ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ep0_buf, out_trb_len, false);
			}
			st->ep0_pending_max_dgram = true;
			st->ep0_phase = VUSB_EP0_DATA_OUT;
			st->ep0_status_trb = 4u;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_OUT,
			    &st->dma->trbs[VUSB_PHYS_EP0_OUT], st->dma->ep0_buf, out_trb_len, VUSB_TRB_TYPE_CTRL_DATA);
			return;
		}
		if (bm == 0x21u && req == VNCM_REQ_SET_ETH_PKT_FILTER && wlen == 0u) {
			st->ncm_pkt_filter = val;
			st->ep0_phase = VUSB_EP0_WAIT_STATUS;
			st->ep0_status_trb = 3u;
			return;
		}
	}
	vusb_cdc_stall_rearm_ep0_ex(ops, st, 3u);
}

static inline void
vusb_cdc_commit_ep0(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (st->ep0_pending_addr) {
		st->dev_addr = st->ep0_pending_val;
		uint32_t dcfg = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DCFG);
		dcfg = (dcfg & ~VUSB_DWC3_DCFG_DEVADDR_MASK) |
		    (((uint32_t)st->dev_addr << VUSB_DWC3_DCFG_DEVADDR_SHIFT) & VUSB_DWC3_DCFG_DEVADDR_MASK);
		ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DCFG, dcfg);
		st->ep0_pending_addr = false;
	}
	if (st->ep0_pending_cfg) {
		st->config_val = st->ep0_pending_val;
		if (st->config_val == 1u) {
			(void)vusb_cdc_configure_data_eps(ops, st);
		} else {
			vusb_cdc_disable_data_eps(ops, st);
		}
		st->ep0_pending_cfg = false;
	}
	if (st->ep0_pending_line_coding) {
		if (ops->sync_dma != NULL) {
			ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ep0_buf, VUSB_EP0_MPS, false);
		}
		vusb_copy_mem(st->line_coding, st->dma->ep0_buf, 7u);
		st->ep0_pending_line_coding = false;
	}
	if (st->ep0_pending_ntb_in_size) {
		if (ops->sync_dma != NULL) {
			ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ep0_buf, VUSB_EP0_MPS, false);
		}
		uint32_t req_sz = vncm_rd32_le(st->dma->ep0_buf);
		if (req_sz >= 1600u && req_sz <= VNCM_NTB_MAX_SIZE) {
			st->ncm_ntb_in_size = req_sz;
		} else {
			st->ncm_ntb_in_size = VNCM_NTB_MAX_SIZE;
		}
		st->ep0_pending_ntb_in_size = false;
	}
	if (st->ep0_pending_max_dgram) {
		st->ep0_pending_max_dgram = false;
	}
}

static inline void
vusb_cdc_handle_ep0_event(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st,
    uint32_t ep, uint32_t evt_type, uint32_t evt_sts)
{
	if (evt_type == 3u) { /* XferNotReady */
		/*
		 * Synopsys DWC3 Databook Table 6-55: EventStatus[15:12] has
		 *   bit 3 (0x8) = XferActive (set whenever a transfer is already queued!)
		 *   bits [1:0]  = Control Phase (1 = CONTROL_DATA, 2 = CONTROL_STATUS).
		 * Always mask to bits [1:0] so XferActive|CONTROL_DATA (0x9) is not misread as stall!
		 */
		uint32_t ctrl_phase = evt_sts & 0x3u;
		if (st->ep0_phase == VUSB_EP0_WAIT_STATUS && ep == (uint32_t)st->ep0_status_ep &&
		    (ctrl_phase == 2u || ctrl_phase == 0u)) {
			uint32_t trb_type = (st->ep0_status_trb == 4u)
			    ? VUSB_TRB_TYPE_CTRL_STATUS3 : VUSB_TRB_TYPE_CTRL_STATUS2;
			st->ep0_phase = VUSB_EP0_STATUS;
			(void)vusb_dwc3_start_xfer(ops, st, ep,
			    &st->dma->trbs[ep], NULL, 0u, trb_type);
		} else if (st->ep0_phase == VUSB_EP0_DATA_IN && ep == VUSB_PHYS_EP0_OUT && ctrl_phase == 2u) {
			/*
			 * Host moved to 3-stage Status OUT (0x000020c0) before XferComplete(EP0_IN)
			 * was processed (or truncated DATA_IN early): end EP0_IN and complete Status3!
			 */
			st->early_status_cnt++;
			if (st->ep_active[VUSB_PHYS_EP0_IN]) {
				vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP0_IN);
			}
			st->ep0_phase = VUSB_EP0_STATUS;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_OUT,
			    &st->dma->trbs[VUSB_PHYS_EP0_OUT], NULL, 0u, VUSB_TRB_TYPE_CTRL_STATUS3);
		} else if (st->ep0_phase == VUSB_EP0_DATA_OUT && ep == VUSB_PHYS_EP0_IN && ctrl_phase == 2u) {
			st->early_status_cnt++;
			if (st->ep_active[VUSB_PHYS_EP0_OUT]) {
				vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP0_OUT);
			}
			st->ep0_phase = VUSB_EP0_STATUS;
			(void)vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP0_IN,
			    &st->dma->trbs[VUSB_PHYS_EP0_IN], NULL, 0u, VUSB_TRB_TYPE_CTRL_STATUS3);
		} else if ((st->ep0_phase == VUSB_EP0_DATA_IN && ep == VUSB_PHYS_EP0_IN && ctrl_phase == 1u) ||
		    (st->ep0_phase == VUSB_EP0_DATA_OUT && ep == VUSB_PHYS_EP0_OUT && ctrl_phase == 1u)) {
			/* Data phase XferNotReady (evt_sts=0x1 or 0x9 XferActive|Data) while queued: ignore */
		} else if (st->ep0_phase != VUSB_EP0_ARMED_SETUP && st->ep0_phase != VUSB_EP0_STATUS) {
			vusb_cdc_stall_rearm_ep0_ex(ops, st, 4u);
		}
		return;
	}
	if (evt_type != 1u) { /* XferComplete */
		return;
	}
	st->ep_active[ep] = false;
	st->ep_rsc_idx[ep] = 0u;

	if (st->ep0_phase == VUSB_EP0_ARMED_SETUP && ep == VUSB_PHYS_EP0_OUT) {
		vusb_cdc_handle_setup(ops, st);
		if (st->ep0_phase == VUSB_EP0_WAIT_STATUS) {
			st->ep0_status_ep = VUSB_PHYS_EP0_IN;
		}
	} else if (st->ep0_phase == VUSB_EP0_DATA_IN && ep == VUSB_PHYS_EP0_IN) {
		st->ep0_phase = VUSB_EP0_WAIT_STATUS;
		st->ep0_status_trb = 4u;
		st->ep0_status_ep = VUSB_PHYS_EP0_OUT;
	} else if (st->ep0_phase == VUSB_EP0_DATA_OUT && ep == VUSB_PHYS_EP0_OUT) {
		if (ops->sync_dma != NULL) {
			ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ep0_buf, VUSB_EP0_MPS, false);
		}
		st->ep0_phase = VUSB_EP0_WAIT_STATUS;
		st->ep0_status_trb = 4u;
		st->ep0_status_ep = VUSB_PHYS_EP0_IN;
	} else if (st->ep0_phase == VUSB_EP0_STATUS) {
		vusb_cdc_commit_ep0(ops, st);
		(void)vusb_cdc_arm_setup(ops, st);
	} else {
		(void)vusb_cdc_arm_setup(ops, st);
	}
}

static inline void
vusb_cdc_ring_write(struct vusb_cdc_state *st, const char *buf, size_t len)
{
	if (st == NULL || buf == NULL || len == 0u) {
		return;
	}
	for (size_t i = 0u; i < len; i++) {
		uint32_t next = (st->ring_head + 1u) & (VUSB_CDC_RING_SIZE - 1u);
		if (next == st->ring_tail) {
			st->ring_tail = (st->ring_tail + 1u) & (VUSB_CDC_RING_SIZE - 1u);
			st->ring_drops++;
		}
		st->ring[st->ring_head] = buf[i];
		st->ring_head = next;
	}
}

static inline uint32_t
vusb_cdc_ring_pending(const struct vusb_cdc_state *st)
{
	return (st->ring_head - st->ring_tail) & (VUSB_CDC_RING_SIZE - 1u);
}

static inline void
vusb_cdc_try_tx(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (!st->active || st->quiesced || !st->configured || st->tx_busy) {
		return;
	}
	if (st->tx_wait_dtr && !st->dtr_active) {
		if (st->tx_dtr_wait_ns == 0ULL || ops->now_ns == NULL) {
			return;
		}
		uint64_t now = ops->now_ns(ops->ctx);
		if (now < st->cfg_time_ns || (now - st->cfg_time_ns) < st->tx_dtr_wait_ns) {
			return;
		}
	}
	uint32_t avail = vusb_cdc_ring_pending(st);
	if (avail == 0u) {
		if (st->tx_need_zlp) {
			if (vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP1_IN,
			    &st->dma->trbs[VUSB_PHYS_EP1_IN], NULL, 0u, VUSB_TRB_TYPE_NORMAL)) {
				st->tx_busy = true;
				st->tx_need_zlp = false;
				st->tx_zlps++;
			}
		}
		return;
	}
	uint32_t max_chunk = st->high_speed ? 512u : 64u;
	uint32_t n = avail < max_chunk ? avail : max_chunk;
	for (uint32_t i = 0u; i < n; i++) {
		st->dma->bulk_in_buf[i] = (uint8_t)st->ring[st->ring_tail];
		st->ring_tail = (st->ring_tail + 1u) & (VUSB_CDC_RING_SIZE - 1u);
	}
	if (vusb_dwc3_start_xfer(ops, st, VUSB_PHYS_EP1_IN,
	    &st->dma->trbs[VUSB_PHYS_EP1_IN], st->dma->bulk_in_buf, n, VUSB_TRB_TYPE_NORMAL)) {
		st->tx_busy = true;
		st->tx_need_zlp = (n == max_chunk && vusb_cdc_ring_pending(st) == 0u);
		st->tx_bytes += n;
		st->tx_packets++;
	}
}

static inline bool
vusb_cdc_start_v9(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st,
    uintptr_t dwc_va, uintptr_t qscratch_va, uintptr_t phy_page_va, uintptr_t gcc_phy_bcr_va,
    struct vusb_cdc_dma_page *dma, uint64_t dma_iova, bool do_csftrst, bool allow_high_pa)
{
	bool pa_ok = allow_high_pa ? vusb_dma_pa_valid(dma_iova) : vusb_dma_iova_valid(dma_iova);
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL ||
	    st == NULL || dwc_va == 0u || dma == NULL || !pa_ok) {
		return false;
	}
	vusb_zero_mem(st, (uint32_t)sizeof(*st));
	vusb_zero_mem(dma, (uint32_t)sizeof(*dma));

	/* Verify CPU read/write canary on the mapped DMA arena */
	dma->evt_buf[0] = UINT32_C(0x5a5a1234);
	if (ops->sync_dma != NULL) {
		ops->sync_dma(ops->ctx, (uintptr_t)dma->evt_buf, 64u, true);
	}
	st->dma_canary_ok = (dma->evt_buf[0] == UINT32_C(0x5a5a1234));
	dma->evt_buf[0] = 0u;
	if (ops->sync_dma != NULL) {
		ops->sync_dma(ops->ctx, (uintptr_t)dma->evt_buf, 64u, true);
	}

	st->dwc_va = dwc_va;
	st->qscratch_va = qscratch_va;
	st->dma = dma;
	st->dma_iova = dma_iova;
	st->high_speed = true;
	st->acm_cons_enabled = true;
	/* Default 115200 8N1 */
	st->line_coding[0] = 0x00u;
	st->line_coding[1] = 0xc2u;
	st->line_coding[2] = 0x01u;
	st->line_coding[3] = 0x00u;
	st->line_coding[4] = 0x00u;
	st->line_coding[5] = 0x00u;
	st->line_coding[6] = 0x08u;
	/* Default NCM parameters (used only if st->net_enabled is set) */
	vncm_default_mac(st->ncm_mac);
	st->ncm_ip_be = VNCM_DEFAULT_IP_BE;
	st->ncm_ntb_in_size = VNCM_NTB_MAX_SIZE;

	uint32_t gsnpsid = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GSNPSID);
	uint32_t id_hi = gsnpsid >> 16;
	if (id_hi != 0x5533u && id_hi != 0x3331u && id_hi != 0x3332u) {
		return false;
	}
	uint32_t gsts = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GSTS);
	st->orig_gctl = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GCTL);
	st->orig_gusb2phycfg = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GUSB2PHYCFG0);
	st->orig_gusb3pipectl = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GUSB3PIPECTL0);
	st->orig_dcfg = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DCFG);
	st->orig_dctl = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DCTL);
	if ((st->orig_dctl & VUSB_DWC3_DCTL_CSFTRST) != 0u) {
		return false;
	}
	st->orig_dalepena = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DALEPENA);
	st->orig_devten = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DEVTEN);

	/* Warm handoff already running in Device mode: halt before touching PHY/QSCRATCH. */
	uint32_t dctl = st->orig_dctl & ~VUSB_DWC3_DCTL_RUN_STOP;
	if ((gsts & 0x3u) == 0u && (st->orig_dctl & VUSB_DWC3_DCTL_RUN_STOP) != 0u) {
		if (!vusb_dwc3_halt_device(ops, dwc_va, 2000u)) {
			return false;
		}
	}

	/* Bring up M31 eUSB2 PHY first so UTMI clock is live before QSCRATCH mux switch. */
	if (phy_page_va != 0u) {
		(void)vusb_m31_phy_init(ops, phy_page_va, gcc_phy_bcr_va);
	}

	/* QSCRATCH HS-only UTMI clock switch (0x0a6f8808) & VBUS/session-valid assertion */
	if (qscratch_va != 0u) {
		uint32_t gcfg = ops->rd32(ops->ctx, qscratch_va + VUSB_QSCRATCH_GENERAL_CFG);
		uint32_t hs = ops->rd32(ops->ctx, qscratch_va + VUSB_QSCRATCH_HS_PHY_CTRL);
		uint32_t ss = ops->rd32(ops->ctx, qscratch_va + VUSB_QSCRATCH_SS_PHY_CTRL);
		if (hs != 0xffffffffu && hs != 0xdeadbeefu) {
			st->orig_general_cfg = gcfg;
			st->orig_hs_phy_ctrl = hs;
			st->orig_ss_phy_ctrl = ss;
			st->qscratch_saved = true;

			uint32_t new_gcfg = gcfg;
			if (gcfg != 0xffffffffu && gcfg != 0xdeadbeefu) {
				/* dwc3-msm.ko HS-only sequence: DIS -> SEL|PHYSTATUS_SW -> clear DIS */
				ops->wr32(ops->ctx, qscratch_va + VUSB_QSCRATCH_GENERAL_CFG,
				    gcfg | VUSB_QSCRATCH_PIPE_UTMI_CLK_DIS);
				if (ops->spin_us != NULL) {
					ops->spin_us(ops->ctx, 10u);
				}
				uint32_t mid_gcfg = (gcfg | VUSB_QSCRATCH_PIPE_UTMI_CLK_DIS) |
				    VUSB_QSCRATCH_PIPE_UTMI_CLK_SEL | VUSB_QSCRATCH_PIPE3_PHYSTATUS_SW;
				ops->wr32(ops->ctx, qscratch_va + VUSB_QSCRATCH_GENERAL_CFG, mid_gcfg);
				if (ops->spin_us != NULL) {
					ops->spin_us(ops->ctx, 10u);
				}
				new_gcfg = mid_gcfg & ~VUSB_QSCRATCH_PIPE_UTMI_CLK_DIS;
				ops->wr32(ops->ctx, qscratch_va + VUSB_QSCRATCH_GENERAL_CFG, new_gcfg);
				if (ops->spin_us != NULL) {
					ops->spin_us(ops->ctx, 10u);
				}
			}

			uint32_t new_hs = hs | VUSB_QSCRATCH_UTMI_VBUS_VALID | VUSB_QSCRATCH_SW_SESSVLD_SEL;
			/* Per dwc3-msm.ko dwc3_override_vbus_status: clear LANE0_PWR_PRESENT in HS-only mode */
			uint32_t new_ss = (ss != 0xffffffffu && ss != 0xdeadbeefu)
			    ? (ss & ~VUSB_QSCRATCH_LANE0_PWR_PRESENT) : ss;
			ops->wr32(ops->ctx, qscratch_va + VUSB_QSCRATCH_HS_PHY_CTRL, new_hs);
			if (new_ss != ss) {
				ops->wr32(ops->ctx, qscratch_va + VUSB_QSCRATCH_SS_PHY_CTRL, new_ss);
			}
			if (ops->log != NULL) {
				char qmsg[160];
				snprintf(qmsg, sizeof(qmsg),
				    "VENICE-USB: qscratch hs=0x%08x->0x%08x ss=0x%08x->0x%08x gcfg=0x%08x->0x%08x\n",
				    hs, new_hs, ss, new_ss, gcfg, new_gcfg);
				ops->log(ops->ctx, qmsg);
			}
		}
	}

	/* Cold-boot DWC3 starts in Host/OTG reset state; switch PRTCAPDIR after PHY/QSCRATCH mux. */
	gsts = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GSTS);
	if ((gsts & 0x3u) != 0u ||
	    (st->orig_gctl & VUSB_DWC3_GCTL_PRTCAPDIR_MASK) != VUSB_DWC3_GCTL_PRTCAP_DEVICE) {
		uint32_t sw_gctl = (st->orig_gctl & ~VUSB_DWC3_GCTL_PRTCAPDIR_MASK) |
		    VUSB_DWC3_GCTL_PRTCAP_DEVICE | VUSB_DWC3_GCTL_DSBLCLKGTNG;
		uint32_t gsts_after = gsts;
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GCTL, sw_gctl);
		for (uint32_t i = 0u; i < 2000u; i++) {
			gsts_after = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GSTS);
			if ((gsts_after & 0x3u) == 0u) {
				break;
			}
			if (ops->spin_us != NULL) {
				ops->spin_us(ops->ctx, 5u);
			}
		}
		if (ops->log != NULL) {
			char smsg[160];
			snprintf(smsg, sizeof(smsg),
			    "VENICE-USB: dwc3_mode_switch gctl=0x%08x->0x%08x gsts=0x%08x->0x%08x\n",
			    st->orig_gctl, sw_gctl, gsts, gsts_after);
			ops->log(ops->ctx, smsg);
		}
		if ((gsts_after & 0x3u) != 0u) {
			if (st->qscratch_saved && st->qscratch_va != 0u) {
				if (st->orig_general_cfg != 0xffffffffu && st->orig_general_cfg != 0xdeadbeefu) {
					ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_GENERAL_CFG, st->orig_general_cfg);
				}
				ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_HS_PHY_CTRL, st->orig_hs_phy_ctrl);
				if (st->orig_ss_phy_ctrl != 0xffffffffu && st->orig_ss_phy_ctrl != 0xdeadbeefu) {
					ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_SS_PHY_CTRL, st->orig_ss_phy_ctrl);
				}
				st->qscratch_saved = false;
			}
			ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GCTL, st->orig_gctl);
			return false;
		}
	}

	/* Ensure halted before configuring event buffer & EP0 (never trigger CSFTRST here). */
	bool halted = vusb_dwc3_halt_device(ops, dwc_va, 2000u);
	if (!halted) {
		if (st->qscratch_saved && st->qscratch_va != 0u) {
			if (st->orig_general_cfg != 0xffffffffu && st->orig_general_cfg != 0xdeadbeefu) {
				ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_GENERAL_CFG, st->orig_general_cfg);
			}
			ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_HS_PHY_CTRL, st->orig_hs_phy_ctrl);
			if (st->orig_ss_phy_ctrl != 0xffffffffu && st->orig_ss_phy_ctrl != 0xdeadbeefu) {
				ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_SS_PHY_CTRL, st->orig_ss_phy_ctrl);
			}
			st->qscratch_saved = false;
		}
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GCTL, st->orig_gctl);
		return false;
	}

	/* Device mode, USB 2.0 High-Speed, disable clock gating & PHY suspend/LPM quirks + PHYSOFTRST */
	uint32_t gctl = (st->orig_gctl & ~VUSB_DWC3_GCTL_PRTCAPDIR_MASK) |
	    VUSB_DWC3_GCTL_PRTCAP_DEVICE | VUSB_DWC3_GCTL_DSBLCLKGTNG;
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GCTL, gctl);
	uint32_t gusb2 = st->orig_gusb2phycfg &
	    ~(VUSB_DWC3_GUSB2PHYCFG_SUSPHY | VUSB_DWC3_GUSB2PHYCFG_ENBLSLPM | VUSB_DWC3_GUSB2PHYCFG_PHYSOFTRST);
	/* mdwc3_usb2_phy_soft_reset: assert GUSB2PHYCFG(0).PHYSOFTRST (bit 31), spin, deassert */
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GUSB2PHYCFG0, gusb2 | VUSB_DWC3_GUSB2PHYCFG_PHYSOFTRST);
	if (ops->spin_us != NULL) {
		ops->spin_us(ops->ctx, 100u);
	}
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GUSB2PHYCFG0, gusb2);
	if (ops->spin_us != NULL) {
		ops->spin_us(ops->ctx, 100u);
	}

	/*
	 * Synopsys DWC3 Databook §8.1.1: pulse DCTL.CSFTRST (after UTMI clock is live)
	 * to reset DWC3's internal Event Buffer write pointer (ev_ptr -> 0), RXFIFO/TXFIFO,
	 * and Endpoint state machines left over from ABL/UEFI fastboot.
	 */
	uint32_t csftrst_polls = 0u;
	if (do_csftrst) {
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DCTL, dctl | VUSB_DWC3_DCTL_CSFTRST);
		for (uint32_t i = 0u; i < 10000u; i++) {
			csftrst_polls = i + 1u;
			if ((ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DCTL) & VUSB_DWC3_DCTL_CSFTRST) == 0u) {
				st->csftrst_done = true;
				break;
			}
			if (ops->spin_us != NULL) {
				ops->spin_us(ops->ctx, 5u);
			}
		}
		if (ops->spin_us != NULL) {
			ops->spin_us(ops->ctx, 100u);
		}
		/* Re-apply GCTL and GUSB2PHYCFG0 after CSFTRST */
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GCTL, gctl);
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GUSB2PHYCFG0, gusb2);
	}

	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GUSB3PIPECTL0,
	    st->orig_gusb3pipectl & ~VUSB_DWC3_GUSB3PIPECTL_SUSPHY);
	uint32_t dcfg = (st->orig_dcfg & ~(VUSB_DWC3_DCFG_SPEED_MASK | VUSB_DWC3_DCFG_DEVADDR_MASK |
	    VUSB_DWC3_DCFG_INTRNUM_MASK)) | VUSB_DWC3_DCFG_SPEED_HS;
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DCFG, dcfg);

	/* Event buffer 0 in polled mode (INTMASK = 1); drain before & after programming address */
	uint64_t evt_iova = vusb_cdc_dma_iova(st, dma->evt_buf);
	if (ops->sync_dma != NULL) {
		ops->sync_dma(ops->ctx, (uintptr_t)dma->evt_buf, VUSB_EVT_BYTES, true);
	}
	uint32_t stale = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTCOUNT(0));
	if ((stale & 0xffffu) != 0u) {
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTCOUNT(0), stale & 0xffffu);
	}
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTADRLO(0), (uint32_t)evt_iova);
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTADRHI(0), (uint32_t)(evt_iova >> 32));
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTSIZ(0), VUSB_EVT_BYTES | VUSB_DWC3_GEVNTSIZ_INTMASK);
	stale = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTCOUNT(0));
	if ((stale & 0xffffu) != 0u) {
		ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTCOUNT(0), stale & 0xffffu);
	}
	if (ops->log != NULL) {
		uint32_t rb_lo = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTADRLO(0));
		uint32_t rb_hi = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GEVNTADRHI(0));
		uint32_t gsbus0 = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GSBUSCFG0);
		uint32_t tf0 = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GTXFIFOSIZ(0));
		uint32_t tf1 = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GTXFIFOSIZ(1));
		uint32_t tf2 = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GTXFIFOSIZ(2));
		uint32_t tf3 = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GTXFIFOSIZ(3));
		uint32_t tf4 = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GTXFIFOSIZ(4));
		char cmsg[256];
		snprintf(cmsg, sizeof(cmsg),
		    "VENICE-USB: dwc3_init csftrst=%u(ok=%u p=%u) canary=%u gevnt=0x%08x_%08x gsbus0=0x%08x "
		    "txfifo=(0x%x,0x%x,0x%x,0x%x,0x%x)\n",
		    do_csftrst ? 1u : 0u, st->csftrst_done ? 1u : 0u, csftrst_polls,
		    st->dma_canary_ok ? 1u : 0u, rb_hi, rb_lo, gsbus0,
		    tf0, tf1, tf2, tf3, tf4);
		ops->log(ops->ctx, cmsg);
	}

	/* Configure EP0 OUT (phys 0) & EP0 IN (phys 1) */
	if (!vusb_dwc3_epcmd(ops, dwc_va, VUSB_PHYS_EP0_OUT, VUSB_DEPCMD_STARTNEWCONFIG, 0u, 0u, 0u, NULL) ||
	    !vusb_cdc_cfg_ep(ops, dwc_va, VUSB_PHYS_EP0_OUT, 0u, 64u, 0u, 0u, true, false) ||
	    !vusb_cdc_cfg_ep(ops, dwc_va, VUSB_PHYS_EP0_IN, 0u, 64u, 0u, 0u, true, false)) {
		return false;
	}

	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DALEPENA,
	    (1u << VUSB_PHYS_EP0_OUT) | (1u << VUSB_PHYS_EP0_IN));
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DEVTEN, VUSB_DWC3_DEVTEN_EN_MASK);

	st->active = true;
	if (!vusb_cdc_arm_setup(ops, st)) {
		st->active = false;
		return false;
	}

	/* Clean D+ pull-up disconnect (10 ms) -> reconnect so host re-enumerates CDC-ACM */
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DCTL, dctl);
	if (ops->spin_us != NULL) {
		ops->spin_us(ops->ctx, 10000u);
	}
	ops->wr32(ops->ctx, dwc_va + VUSB_DWC3_DCTL, dctl | VUSB_DWC3_DCTL_RUN_STOP);
	vusb_cdc_log_state(ops, st);
	return true;
}

static inline bool
vusb_cdc_start_v6(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st,
    uintptr_t dwc_va, uintptr_t qscratch_va, uintptr_t phy_page_va, uintptr_t gcc_phy_bcr_va,
    struct vusb_cdc_dma_page *dma, uint64_t dma_iova)
{
	return vusb_cdc_start_v9(ops, st, dwc_va, qscratch_va, phy_page_va, gcc_phy_bcr_va,
	    dma, dma_iova, true, false);
}

static inline bool
vusb_cdc_start_ex(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st,
    uintptr_t dwc_va, uintptr_t qscratch_va, struct vusb_cdc_dma_page *dma, uint64_t dma_iova)
{
	return vusb_cdc_start_v6(ops, st, dwc_va, qscratch_va, 0u, 0u, dma, dma_iova);
}

static inline bool
vusb_cdc_start(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st,
    uintptr_t dwc_va, struct vusb_cdc_dma_page *dma, uint64_t dma_iova)
{
	return vusb_cdc_start_ex(ops, st, dwc_va, 0u, dma, dma_iova);
}

struct vusb_ncm_rx_cb_ctx {
	const struct vusb_cdc_ops *ops;
	struct vusb_cdc_state *st;
};

static inline void
vusb_ncm_on_rx_frame(void *vctx, const uint8_t *frame, uint32_t frame_len)
{
	struct vusb_ncm_rx_cb_ctx *c = (struct vusb_ncm_rx_cb_ctx *)vctx;
	struct vusb_cdc_state *st = c->st;
	const struct vusb_cdc_ops *ops = c->ops;

	st->ncm_rx_frames++;
	if (frame_len >= VNCM_ETH_MIN_LEN) {
		uint16_t et = vncm_rd16_be(frame + 12);
		if (et == 0x0806u) st->ncm_et_arp++;
		else if (et == 0x0800u) st->ncm_et_ipv4++;
		else if (et == 0x86ddu) st->ncm_et_ipv6++;
		else st->ncm_et_other++;
	}
	if (st->net_ping_enabled) {
		uint8_t reply_buf[VNCM_ETH_MAX_LEN];
		uint32_t reply_len = 0u;
		enum vncm_diag_kind dkind = VNCM_DIAG_NONE;
		if (vncm_diag_handle_frame_ex(st->ncm_mac, st->ncm_ip_be,
		    frame, frame_len, reply_buf, sizeof(reply_buf), &reply_len, &dkind)) {
			if (vusb_ncm_enqueue_tx(st, reply_buf, reply_len)) {
				st->ncm_diag_replies++;
				if (dkind == VNCM_DIAG_ARP) st->ncm_diag_arp++;
				else if (dkind == VNCM_DIAG_ICMP4) st->ncm_diag_icmp4++;
				else if (dkind == VNCM_DIAG_DHCP) st->ncm_diag_dhcp++;
				else if (dkind == VNCM_DIAG_NDP) st->ncm_diag_ndp++;
				else if (dkind == VNCM_DIAG_ICMP6) st->ncm_diag_icmp6++;
			}
		}
	} else if (st->net_bsd_dhcp_enabled) {
		/*
		 * usb_net_bsd=1 + usb_net_bsd_dhcp=1: intercept ONLY IPv4 UDP dst port 67
		 * DHCPv4 Discover/Request (giving the host 10.77.24.2/24); pass EVERY other
		 * frame (ARP, ICMPv4, IPv6, TCP, non-DHCP UDP) up to hakios_net_input_unit().
		 */
		uint8_t reply_buf[VNCM_ETH_MAX_LEN];
		uint32_t reply_len = 0u;
		if (vncm_diag_handle_dhcpv4_only(st->ncm_mac, st->ncm_ip_be,
		    frame, frame_len, reply_buf, sizeof(reply_buf), &reply_len)) {
			if (vusb_ncm_enqueue_tx(st, reply_buf, reply_len)) {
				st->ncm_diag_replies++;
				st->ncm_diag_dhcp++;
			}
			return;
		}
	}
	if (ops->on_ncm_rx != NULL) {
		ops->on_ncm_rx(ops->ctx, frame, frame_len);
	}
}

static inline uint32_t
vusb_select_poll_ms(uint32_t active_ms, uint32_t idle_ms, bool connected, bool suspended,
    bool screen_off, bool pending_tx, uint64_t now_ns, uint64_t last_activity_ns, bool backoff_en)
{
	if (active_ms == 0u) {
		return 0u;
	}
	if (!backoff_en) {
		return active_ms;
	}
	if (idle_ms < active_ms) {
		idle_ms = active_ms;
	}
	if (!connected || suspended) {
		return idle_ms;
	}
	if (!screen_off || pending_tx) {
		return active_ms;
	}
	if (last_activity_ns != 0u && now_ns >= last_activity_ns &&
	    (now_ns - last_activity_ns) < VUSB_POLL_ACTIVITY_HOLD_NS) {
		return active_ms;
	}
	return idle_ms;
}

/*
 * Cleanly terminate all data & in-flight EP0 transfers, clear session state
 * (DEVADDR, config_val, DTR/RTS, pending EP0 control-OUT flags, stale NCM TX
 * frames), and re-arm EP0 SETUP so 1,000+ physical cable unplug/re-plug or
 * bus-reset cycles never leak a DWC3 transfer resource or send stale frames.
 */
static inline void
vusb_cdc_reset_session_locked(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st, bool force_rearm_ep0)
{
	vusb_cdc_disable_data_eps(ops, st);
	st->dev_addr = 0u;
	st->config_val = 0u;
	st->dtr_active = false;
	st->rts_active = false;
	st->tx_need_zlp = false;
	st->rx_cmd_len = 0u;
	st->ep0_pending_addr = false;
	st->ep0_pending_cfg = false;
	st->ep0_pending_line_coding = false;
	st->ep0_pending_ntb_in_size = false;
	st->ep0_pending_max_dgram = false;
	st->ncm_tx_tail = st->ncm_tx_head;
	st->ncm_tx_need_zlp = false;
	st->ncm_ntb_in_size = VNCM_NTB_MAX_SIZE;
	st->ncm_pkt_filter = 0u;

	if (ops != NULL && ops->rd32 != NULL && ops->wr32 != NULL && st->dwc_va != 0u) {
		uint32_t dcfg = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DCFG);
		ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DCFG,
		    dcfg & ~VUSB_DWC3_DCFG_DEVADDR_MASK);
	}
	if (st->ep_active[VUSB_PHYS_EP0_IN]) {
		vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP0_IN);
	}
	if (force_rearm_ep0 || st->ep0_phase != VUSB_EP0_ARMED_SETUP || !st->ep_active[VUSB_PHYS_EP0_OUT]) {
		if (st->ep_active[VUSB_PHYS_EP0_OUT]) {
			vusb_dwc3_end_ep(ops, st, VUSB_PHYS_EP0_OUT);
		}
		(void)vusb_cdc_arm_setup(ops, st);
	}
}

static inline uint32_t
vusb_cdc_poll(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (ops == NULL || st == NULL || !st->active || st->quiesced || st->in_poll) {
		return 0u;
	}
	st->in_poll = true;

	uint32_t processed = 0u;
	uint64_t now_ns = (ops->now_ns != NULL) ? ops->now_ns(ops->ctx) : 0u;
	uint32_t count = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_GEVNTCOUNT(0)) & 0xfffcu;
	if (count > 0u) {
		if (ops->sync_dma != NULL) {
			ops->sync_dma(ops->ctx, (uintptr_t)st->dma->evt_buf, VUSB_EVT_BYTES, false);
		}
		uint32_t words = count / 4u;
		if (words > VUSB_EVT_WORDS) {
			words = VUSB_EVT_WORDS;
		}
		for (uint32_t i = 0u; i < words; i++) {
			uint32_t ev = st->dma->evt_buf[st->evt_idx];
			st->evt_idx = (st->evt_idx + 1u) % VUSB_EVT_WORDS;
			processed++;
			st->evts_total++;
			if (ev == 0u) {
				st->evts_zero++;
				continue;
			}
			st->last_ev = ev;

			if ((ev & 1u) != 0u) {
				if ((ev & 0xffu) == 1u) {
					uint32_t type = (ev >> 8) & 0xfu;
					if (type == 1u) { /* USBRST */
						st->usb_resets++;
						st->usb_connected = true;
						st->usb_suspended = false;
						st->last_activity_ns = now_ns;
						vusb_cdc_reset_session_locked(ops, st, false);
						vusb_cdc_log_state(ops, st);
					} else if (type == 2u) { /* CONNECTDONE */
						uint32_t dsts = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DSTS);
						uint32_t spd = dsts & VUSB_DWC3_DSTS_CONNECTSPD_MASK;
						st->high_speed = (spd == 0u);
						st->usb_connected = true;
						st->usb_suspended = false;
						st->last_activity_ns = now_ns;
						(void)vusb_cdc_cfg_ep(ops, st->dwc_va, VUSB_PHYS_EP0_OUT, 0u, 64u, 0u, 0u, true, true);
						(void)vusb_cdc_cfg_ep(ops, st->dwc_va, VUSB_PHYS_EP0_IN, 0u, 64u, 0u, 0u, true, true);
						vusb_cdc_log_state(ops, st);
					} else if (type == 0u) { /* DISCONN */
						st->usb_disconnects++;
						st->usb_connected = false;
						st->usb_suspended = false;
						vusb_cdc_reset_session_locked(ops, st, true);
						vusb_cdc_log_state(ops, st);
					} else if (type == 3u) { /* ULST link-state change */
						uint32_t dsts = ops->rd32(ops->ctx, st->dwc_va + VUSB_DWC3_DSTS);
						uint32_t lnkst = (dsts >> 18) & 0xfu;
						if (lnkst == 3u || lnkst == 15u) { /* U3/Suspend or EarlySuspend */
							st->usb_suspended = true;
						} else if (lnkst == 0u) { /* U0/ON */
							st->usb_suspended = false;
							st->last_activity_ns = now_ns;
						}
					}
				}
			} else {
				st->usb_connected = true;
				st->usb_suspended = false;
				st->last_activity_ns = now_ns;
				st->depevt_count++;
				st->last_depevt = ev;
				st->depevt_hist[st->depevt_hist_idx & 3u] =
				    (((uint32_t)st->ep0_phase & 0xfu) << 16) | (ev & 0xffffu);
				st->depevt_hist_idx = (uint8_t)((st->depevt_hist_idx + 1u) & 3u);
				uint32_t ep = (ev >> 1) & 0x1fu;
				uint32_t etype = (ev >> 6) & 0xfu;
				uint32_t ests = (ev >> 12) & 0xfu;
				if (ep <= VUSB_PHYS_EP0_IN) {
					vusb_cdc_handle_ep0_event(ops, st, ep, etype, ests);
				} else if (ep == VUSB_PHYS_EP1_OUT && etype == 1u) {
					st->ep_active[VUSB_PHYS_EP1_OUT] = false;
					st->ep_rsc_idx[VUSB_PHYS_EP1_OUT] = 0u;
					st->rx_armed = false;
					uint32_t mps = st->high_speed ? 512u : 64u;
					uint32_t rem = st->dma->trbs[VUSB_PHYS_EP1_OUT].size & 0x00ffffffu;
					if (rem <= mps) {
						uint32_t got = mps - rem;
						st->rx_bytes += got;
						if (got > 0u) {
							if (ops->sync_dma != NULL) {
								ops->sync_dma(ops->ctx, (uintptr_t)st->dma->bulk_out_buf, got, false);
							}
							vusb_cdc_process_rx_bytes(ops, st, st->dma->bulk_out_buf, got);
						}
					}
					vusb_cdc_arm_bulk_out(ops, st);
				} else if (ep == VUSB_PHYS_EP1_IN && etype == 1u) {
					st->ep_active[VUSB_PHYS_EP1_IN] = false;
					st->ep_rsc_idx[VUSB_PHYS_EP1_IN] = 0u;
					st->tx_busy = false;
				} else if (ep == VUSB_PHYS_EP2_IN && etype == 1u) {
					st->ep_active[VUSB_PHYS_EP2_IN] = false;
					st->ep_rsc_idx[VUSB_PHYS_EP2_IN] = 0u;
					st->int_busy = false;
				} else if (st->net_enabled && ep == VUSB_PHYS_EP2_OUT && etype == 1u) {
					st->ep_active[VUSB_PHYS_EP2_OUT] = false;
					st->ep_rsc_idx[VUSB_PHYS_EP2_OUT] = 0u;
					st->ncm_rx_armed = false;
					uint32_t rem = st->dma->trbs[VUSB_PHYS_EP2_OUT].size & 0x00ffffffu;
					if (rem <= VNCM_NTB_MAX_SIZE) {
						uint32_t got = VNCM_NTB_MAX_SIZE - rem;
						if (got >= (VNCM_NTH16_LEN + VNCM_NDP16_MIN_LEN)) {
							if (ops->sync_dma != NULL) {
								ops->sync_dma(ops->ctx, (uintptr_t)st->dma->ncm_out_buf, got, false);
							}
							struct vusb_ncm_rx_cb_ctx rctx = { .ops = ops, .st = st };
							(void)vncm_unpack_ntb16(st->dma->ncm_out_buf, got,
							    vusb_ncm_on_rx_frame, &rctx);
						}
					}
					vusb_ncm_arm_bulk_out(ops, st);
				} else if (st->net_enabled && ep == VUSB_PHYS_EP3_IN && etype == 1u) {
					st->ep_active[VUSB_PHYS_EP3_IN] = false;
					st->ep_rsc_idx[VUSB_PHYS_EP3_IN] = 0u;
					st->ncm_int_busy = false;
					vusb_ncm_pump_notif(ops, st);
				} else if (st->net_enabled && ep == VUSB_PHYS_EP4_IN && etype == 1u) {
					st->ep_active[VUSB_PHYS_EP4_IN] = false;
					st->ep_rsc_idx[VUSB_PHYS_EP4_IN] = 0u;
					st->ncm_tx_busy = false;
				}
			}
		}
		ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_GEVNTCOUNT(0), words * 4u);
	}

	vusb_cdc_try_tx(ops, st);
	if (st->net_enabled) {
		vusb_ncm_pump_notif(ops, st);
		vusb_ncm_try_tx(ops, st);
	}
	st->in_poll = false;
	return processed;
}

static inline bool
vusb_cdc_quiesce(const struct vusb_cdc_ops *ops, struct vusb_cdc_state *st)
{
	if (st == NULL || !st->active || st->quiesced) {
		return true;
	}
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || st->dwc_va == 0u) {
		st->quiesced = true;
		st->active = false;
		return false;
	}

	/* 1. Issue DEPCMD ENDTRANSFER on every active physical endpoint */
	for (uint32_t i = VUSB_NUM_PHYS_EPS; i > 0u; i--) {
		vusb_dwc3_end_ep(ops, st, i - 1u);
	}

	/* 2. Disable active endpoints & device event generation */
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DALEPENA, 0u);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DEVTEN, 0u);

	/* 3. Wake from U3 if suspended, drain GEVNTCOUNT(0) continuously, clear DCTL.RunStop,
	 *    and poll DSTS.DEVCTRLHLT == 1 (unread GEVNTCOUNT blocks DEVCTRLHLT on DWC3!). */
	bool halted = vusb_dwc3_halt_device(ops, st->dwc_va, 4000u);

	/* 4. Final drain & mask event buffer */
	(void)vusb_dwc3_drain_gevnt0(ops, st->dwc_va);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_GEVNTSIZ(0), VUSB_DWC3_GEVNTSIZ_INTMASK);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_GEVNTADRLO(0), 0u);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_GEVNTADRHI(0), 0u);

	/* 5. Restore QSCRATCH VBUS/session-valid, PHY cfg, and DCFG/GCTL/DCTL cleanly (RunStop kept 0 for handoff) */
	if (st->qscratch_saved && st->qscratch_va != 0u) {
		if (st->orig_general_cfg != 0xffffffffu && st->orig_general_cfg != 0xdeadbeefu) {
			ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_GENERAL_CFG, st->orig_general_cfg);
		}
		ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_HS_PHY_CTRL, st->orig_hs_phy_ctrl);
		if (st->orig_ss_phy_ctrl != 0xffffffffu && st->orig_ss_phy_ctrl != 0xdeadbeefu) {
			ops->wr32(ops->ctx, st->qscratch_va + VUSB_QSCRATCH_SS_PHY_CTRL, st->orig_ss_phy_ctrl);
		}
		st->qscratch_saved = false;
	}
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_GUSB2PHYCFG0, st->orig_gusb2phycfg);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_GUSB3PIPECTL0, st->orig_gusb3pipectl);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DCFG, st->orig_dcfg);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_GCTL, st->orig_gctl);
	ops->wr32(ops->ctx, st->dwc_va + VUSB_DWC3_DCTL, st->orig_dctl & ~VUSB_DWC3_DCTL_RUN_STOP);

	st->configured = false;
	st->tx_busy = false;
	st->rx_armed = false;
	st->int_busy = false;
	st->quiesced = true;
	st->active = false;
	return halted;
}

#endif /* _VENICE_USB_CDC_CORE_H */
