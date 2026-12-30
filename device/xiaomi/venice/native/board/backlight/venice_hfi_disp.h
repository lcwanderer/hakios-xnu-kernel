// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * venice_hfi_disp.h — SM8950 ("venice", Xiaomi 18 M261DB) Stage D1j
 * Minimal HFI Warm-Attach Display Driver + Full SSPP Layer Commit & Lit OLED Defaults
 *
 * Stage D1j reverse-engineering fixes (post-R315/R316):
 *   1. Root-caused R316 (full-width 1120px lit panel, but DPU SSPP kept scanning out
 *      UEFI's PA 0xf8c60000 with stride 4608 instead of XNU's 0xf9460000 stride 4480):
 *      - In dcp.mbn dcp_physdisp_commit (0xa00f87bc) -> mdp_commit (0xa00fc486/0xa00fc86e),
 *        mdp_commit_layer_config (0xa00fd252 -> mdp_layer_commit 0xa00ff822) and CTL_FLUSH
 *        only execute when (mdp_ctx->0x194 & 0x01) / (0x81) is non-zero, derived from
 *        disp_req->0x1dc. Neither ATTACH_LAYER (0x00020018) nor 0x0003xxxx layer props
 *        set bit 0 of disp_req->0x1dc!
 *      - Per msm_drm.ko hfi_crtc_add_hfi_cmds (0x83594..0x83638) & dcp.mbn (0xa00b0d2a),
 *        sending VENICE_HFI_PROP_DISPLAY_DIM_LAYERS (0x0002002d, 0 bytes when 0 dim layers)
 *        sets disp_req->0x1dc |= 0x2001 (bit 0 = 1), and DISPLAY_RESOURCE_CFG (0x00020030)
 *        sets disp_req->0x220 = 1 and disp_req->0x1dc |= 0x8000.
 *      - Aligned LAYER_SRC_ADDR (0x0003000a) to 48B (12 dwords matching hfi_plane_atomic_update
 *        0x8dd94 & dcp.mbn 0xa00b33e4) + full base layer props (MULTIRECT/CACHE/SECURITY/EXCL)
 *        and added VENICE_HFI_TX_RESP_REQ on DISPLAY_SET_PROPERTY (0x02000001).
 *   2. Safe defaults & teardown:
 *      - When venice_disp_enable=1 or venice_disp_live=1 is used, default to
 *        cont_splash=0 + bl=2048 (proven full-width lit in R316; explicitly overridable).
 *      - Keep venice_disp_disable_mode=0 as safe default (avoids R316 dm=2 reset) and
 *        preserve exact 544-byte venice_hfi_disp_status ABI compatibility with loader_return.o.
 */

#ifndef HAKIOS_VENICE_HFI_DISP_H
#define HAKIOS_VENICE_HFI_DISP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * 1. Panel Geometry & Reserved DRAM Map (Verified: android.fdt + R204/R209)
 * ------------------------------------------------------------------------- */
#define VENICE_DISP_PANEL_W             1120u
#define VENICE_DISP_PANEL_H             2436u
#define VENICE_DISP_BPP                 4u
#define VENICE_DISP_STRIDE              (VENICE_DISP_PANEL_W * VENICE_DISP_BPP) /* 4480 */
#define VENICE_DISP_FB_BYTES_RAW        (VENICE_DISP_STRIDE * VENICE_DISP_PANEL_H) /* 0xa6b600 */
#define VENICE_DISP_FB_BYTES_16K        0x00a6c000u /* 16 KiB aligned (10.42 MiB) */

/* M261DB DT panel timings & topology (android.fdt timing@wqhd_auto_120_to_1hz_index_0) */
#define VENICE_DISP_M261DB_HBP          64u
#define VENICE_DISP_M261DB_HPW          32u
#define VENICE_DISP_M261DB_HFP          64u
#define VENICE_DISP_M261DB_VBP          64u
#define VENICE_DISP_M261DB_VPW          32u
#define VENICE_DISP_M261DB_VFP          64u
#define VENICE_DISP_M261DB_FPS          120u
#define VENICE_DISP_M261DB_PCLK_HZ      UINT64_C(1198000000) /* 0x47680780 */
#define VENICE_DISP_M261DB_TOPOLOGY_LM  2u
#define VENICE_DISP_M261DB_TOPOLOGY_DSC 2u
#define VENICE_DISP_M261DB_TOPOLOGY_INTF 1u
#define VENICE_DISP_M261DB_DSC_SLICE_W  560u
#define VENICE_DISP_BL_MIN              7u
#define VENICE_DISP_BL_MAX              16383u /* 0x3fff */
#define VENICE_DISP_BL_DEFAULT          2048u
#define VENICE_DISP_LAYER_MAX           15u

/*
 * splash_region: 0xf8c60000..0xfb760000 (43 MiB, 32-bit PA).
 *   0xf8c60000..0xf945ffff (8 MiB): disp_rdump_region
 *     - 0xf8c60000..0xf8c65fff: UEFI res_tbl / vq_res / vring (READ-ONLY unless uefi_deinit=1)
 *     - 0xf8ff0000..0xf8ff0fff: 4 KiB staging buffer for optional uefi_deinit=1 (Slot 18: 0x88ff0000)
 *     - 0xf9000000..0xf92fffff (3 MiB): optional venice_disp_rdump=1 HFI backing (R209 verified zero!)
 *     - 0xf9380000..0xf9385fff (24 KiB): optional venice_disp_rdump=1 SMMU S1 L1+L2+4xL3 tables
 *   0xf9460000..0xfb75ffff (35 MiB): free 32-bit DRAM slice:
 *     - 0xf9460000..0xf9ecbfff (~10.42 MiB): Default linear BGRA framebuffer
 *     - 0xfa400000..0xfa405fff (24 KiB):     Default SMMU S1 L1+L2+4xL3 tables
 *     - 0xfa600000..0xfadfffff (8 MiB):      Default HFI shared backing DRAM
 */
#define VENICE_PHYS_SPLASH_REGION       UINT64_C(0xf8c60000)
#define VENICE_SIZE_SPLASH_REGION       UINT64_C(0x02b00000)
#define VENICE_PHYS_DISP_RDUMP          UINT64_C(0xf8c60000)
#define VENICE_SIZE_DISP_RDUMP          UINT64_C(0x00800000)
#define VENICE_PHYS_FREE_SPLASH_MIN     UINT64_C(0xf9460000)
#define VENICE_PHYS_FREE_SPLASH_END     UINT64_C(0xfb760000)

#define VENICE_PHYS_UEFI_HFI_BASE       UINT64_C(0xf8c60000)
#define VENICE_SIZE_UEFI_HFI_WINDOW     UINT64_C(0x00004000) /* res_tbl + vq_res + vring */
#define VENICE_PHYS_UEFI_DUMP_LO_BASE   UINT64_C(0xf8c60000)
#define VENICE_SIZE_UEFI_DUMP_LO        UINT64_C(0x00030000) /* 192 KiB: 0xf8c60000..0xf8c90000 */
#define VENICE_SIZE_UEFI_SCAN_LO        0x00020000u          /* 128 KiB: 32 x 4 KiB pages */
#define VENICE_PHYS_UEFI_TAIL_BASE      UINT64_C(0xfb75c000)
#define VENICE_SIZE_UEFI_TAIL           UINT64_C(0x00004000) /* 16 KiB: 4 tail pages 0xfb75c000..0xfb75ffff */
#define VENICE_SIZE_UEFI_VQRES_BYTES    0x0000004cu /* 19 uint32_t words at 0xf8c61000 */
#define VENICE_PHYS_UEFI_DEINIT_STAGE   UINT64_C(0xf8ff0000) /* Legacy R259 OOB staging PA (unused in D1e+) */
#define VENICE_SIZE_UEFI_DEINIT_STAGE   UINT64_C(0x00001000)
#define VENICE_DISP_HOLD_MS_MAX         10000u

#define VENICE_PHYS_DEFAULT_FB          UINT64_C(0xf9460000)
#define VENICE_PHYS_HFI_PT              UINT64_C(0xfa400000)
#define VENICE_SIZE_HFI_PT              UINT64_C(0x00006000) /* 1xL1 + 1xL2 + 4xL3 = 24 KiB */
#define VENICE_PHYS_HFI_BACKING         UINT64_C(0xfa600000) /* 2 MiB aligned */
#define VENICE_SIZE_HFI_BACKING         UINT64_C(0x00800000) /* 8 MiB legacy splash window */

/* Active UEFI cont_splash SSPP scanout window (verified live in R316 & R327: PA 0xf8c60000, stride 4608) */
#define VENICE_PHYS_UEFI_MIRROR_FB      VENICE_PHYS_SPLASH_REGION /* 0xf8c60000 */
#define VENICE_DISP_UEFI_MIRROR_STRIDE  4608u                     /* 1152 * 4 bytes (64-pixel aligned) */
#define VENICE_DISP_UEFI_MIRROR_BYTES   (VENICE_DISP_PANEL_H * VENICE_DISP_UEFI_MIRROR_STRIDE) /* 0x00ab3000 */
#define VENICE_DISP_UEFI_MIRROR_END     (VENICE_PHYS_UEFI_MIRROR_FB + (uint64_t)(VENICE_DISP_UEFI_MIRROR_BYTES)) /* 0xf9713000 */
#define VENICE_DISP_SLOW_COMMIT_US      180000u /* Auto-latch mirror_splash when FRAME_TRIGGER stalls >= 180 ms */
#define VENICE_DISP_CMD_TIMEOUT_US      400000u /* Default simple HFI command RX wait budget */
#define VENICE_DISP_DISABLE_TIMEOUT_US  1500000u /* R332 measured ~753 ms for DISPLAY_DISABLE RX completion */
#define VENICE_DISP_ENABLE_TIMEOUT_US   800000u /* Cold-allocate DISPLAY_ENABLE RX wait budget */
#define VENICE_SIZE_MIRROR_SHADOW       UINT64_C(0x002c0000) /* 2.75 MiB (> 0x002b3000 overlap [0xf9460000, 0xf9713000)) */
#define VENICE_PHYS_MIRROR_SHADOW_TOP   UINT64_C(0xfaf00000) /* Pristine pre-mirror top-row backup */
#define VENICE_PHYS_MIRROR_SHADOW_BOT   UINT64_C(0xfb1c0000) /* Last mirror-written bottom-row fingerprint */

/* Compact 3 MiB backing layout (used by venice_disp_rdump=1 and venice_disp_hlos_ram=1) */
#define VENICE_PHYS_RDUMP_BACKING       UINT64_C(0xf9000000) /* 3.6 MiB past UEFI 0xf8c60000 */
#define VENICE_PHYS_RDUMP_PT            UINT64_C(0xf9380000) /* 24 KiB PT inside disp_rdump */
#define VENICE_SIZE_COMPACT_BACKING     UINT64_C(0x00300000) /* 3 MiB = 2 MiB HFI + 472K trace + 256K log */
#define VENICE_SIZE_HLOS_PT_ALLOC       UINT64_C(0x00008000) /* 32 KiB = 2 x 16 KiB XNU pages for 6 x 4 KiB PT */

/*
 * Firmware-mandated HLOS IOVA window for SID 0x15a3 (dcp_fdt_1.dts + dcp.mbn):
 *   qcom,res-tbl-fixed-addr = 0x84000000 (HLOS Slot 17), 0x8c000000 (TVM Slot 19)
 *   qcom,trace-events-addr  = 0x84410000 (0x75300 bytes -> 0x76000)
 *   qcom,log-buffer-addr    = 0x847ba000 (0x40000 bytes)
 *
 * UEFI Slot 18 (rvcp-remapper@208d000 slot 18: 0x88000000..0x8bffffff -> +0x70000000
 * -> 0xf8000000..0xfbffffff, SID 0x15a4 pre-mapped in SMR[6] -> cb=4 bypass):
 *   - Default backing PA 0xfa600000 -> Slot 18 DCP VA 0x8a600000
 *   - Rdump backing   PA 0xf9000000 -> Slot 18 DCP VA 0x89000000
 *   - UEFI HFI table  PA 0xf8c60000 -> Slot 18 DCP VA 0x88c60000
 */
#define VENICE_HFI_IOVA_BASE            0x84000000u
#define VENICE_HFI_IOVA_WINDOW_SIZE     0x00800000u /* 8 MiB IOVA span: 0x84000000..0x847fffff */
#define VENICE_HFI_IOVA_RES_TBL         0x84000000u
#define VENICE_HFI_IOVA_TRACE_EVENTS    0x84410000u
#define VENICE_HFI_SIZE_TRACE_EVENTS    0x00076000u /* 0x75300 rounded to 4 KiB */
#define VENICE_HFI_IOVA_LOG_BUFFER      0x847ba000u
#define VENICE_HFI_SIZE_LOG_BUFFER      0x00040000u /* 256 KiB */

#define VENICE_HFI_SLOT18_DELTA         0x70000000u
#define VENICE_HFI_IOVA_SLOT18_BASE     ((uint32_t)(VENICE_PHYS_HFI_BACKING - VENICE_HFI_SLOT18_DELTA))   /* 0x8a600000 */
#define VENICE_HFI_IOVA_RDUMP_SLOT18    ((uint32_t)(VENICE_PHYS_RDUMP_BACKING - VENICE_HFI_SLOT18_DELTA)) /* 0x89000000 */
#define VENICE_HFI_IOVA_UEFI_CLONE_BASE ((uint32_t)(VENICE_PHYS_UEFI_HFI_BASE - VENICE_HFI_SLOT18_DELTA)) /* 0x88c60000 */
#define VENICE_HFI_IOVA_UEFI_DEINIT_BUF ((uint32_t)(VENICE_PHYS_UEFI_DEINIT_STAGE - VENICE_HFI_SLOT18_DELTA)) /* 0x88ff0000 */
#define VENICE_HFI_UEFI_CLONE_POOL_OFF  0x00003000u /* RX[0..7] 0x88c63000..0x88c72fff, TX[0..7] 0x88c73000..0x88c82fff */
#define VENICE_HFI_UEFI_CLONE_BUF_SIZE  8192u

/* Offsets inside backing DRAM (first 2 MiB = res_tbl + vq_res + vrings + all 4 buffer pools) */
#define VENICE_HFI_OFF_RES_TBL          0x00000000u /* Page 0: res_tbl_hdr + res_entry_hdr */
#define VENICE_HFI_OFF_VQ_RES           0x00001000u /* Page 1: vq_res_hdr + 1..4 x vq_desc */
#define VENICE_HFI_OFF_VQ0_VRING        0x00002000u /* Q0: prio 1, 64 descs (32+32) [or 1q prio 0, 8+8] */
#define VENICE_HFI_OFF_VQ1_VRING        0x00004000u /* Q1: prio 2, 64 descs (32+32) */
#define VENICE_HFI_OFF_VQ2_VRING        0x00006000u /* Q2: prio 0, 128 descs (64+64) */
#define VENICE_HFI_OFF_VQ3_VRING        0x0000a000u /* Q3: prio 3, 32 descs (16+16) */
#define VENICE_HFI_OFF_BUF_POOL         0x00010000u /* TX/RX premapped HFI buffers (1.625 MiB for 4q) */
#define VENICE_HFI_CORE_SPAN            0x00200000u /* First 2 MiB covers all core HFI structs + pools */

/* Compact 3 MiB offsets for trace & log backing */
#define VENICE_HFI_COMPACT_OFF_TRACE    0x00200000u /* 472 KiB -> mapped at IOVA 0x84410000 */
#define VENICE_HFI_COMPACT_OFF_LOG      0x00280000u /* 256 KiB -> mapped at IOVA 0x847ba000 */

/* Legacy 8 MiB 1:1 offsets for trace & log backing */
#define VENICE_HFI_OFF_TRACE_EVENTS     (VENICE_HFI_IOVA_TRACE_EVENTS - VENICE_HFI_IOVA_BASE) /* 0x410000 */
#define VENICE_HFI_OFF_LOG_BUFFER       (VENICE_HFI_IOVA_LOG_BUFFER   - VENICE_HFI_IOVA_BASE) /* 0x7ba000 */

/* Backing mode enum */
#define VENICE_BACKING_SPLASH           0u /* Default: PA 0xfa600000 (8 MiB), PT 0xfa400000 */
#define VENICE_BACKING_RDUMP            1u /* venice_disp_rdump=1: PA 0xf9000000 (3 MiB), PT 0xf9380000 */
#define VENICE_BACKING_HLOS_RAM         2u /* venice_disp_hlos_ram=1: kmem_alloc (3 MiB) + kvtophys() */
#define VENICE_BACKING_UEFI_CLONE       3u /* venice_disp_uefi_clone=1: PA 0xf8c60000 (192 KiB), Slot 18, 0 SMMU */

/* -------------------------------------------------------------------------
 * 2. MMIO Blocks (Verified: pinctrl-pebble.ko + R204/R207/R208)
 * ------------------------------------------------------------------------- */
#define VENICE_PHYS_APPS_SMMU           UINT64_C(0x02e00000)
#define VENICE_SIZE_APPS_SMMU           UINT64_C(0x00100000) /* 1 MiB covers global + 87 CBs */

#define VENICE_PHYS_SWI_GLOBAL          UINT64_C(0x09c60000) /* DCP local 0x2060000 (not in HLOS DTS; do not probe) */
#define VENICE_PHYS_SWI_DEV0            UINT64_C(0x09c61000) /* HLOS SWI dev0 (qcom,hfi-core) */
#define VENICE_SIZE_SWI_DEV0            UINT64_C(0x00001000)
#define VENICE_PHYS_SWI_DEV1            UINT64_C(0x09c62000) /* TVM/MDP hfi_core reg (not ioremapped by HLOS) */

#define VENICE_PHYS_IPCC_MPROC          UINT64_C(0x01106000)
#define VENICE_SIZE_IPCC_MPROC          UINT64_C(0x00001000)

/* Corrected SM8950 TLMM GPIO base (stock pinctrl-pebble.ko + R207 live check) */
#define VENICE_PHYS_TLMM_BASE           UINT64_C(0x0f100000)
#define VENICE_TLMM_GPIO_STRIDE         0x00001000u
#define VENICE_TLMM_GPIO_TE             86u  /* 0x0f156000: func 1 mdp_vsync_p */
#define VENICE_TLMM_GPIO_DVDD           121u /* 0x0f179000: HIGH */
#define VENICE_TLMM_GPIO_TOUCH_RST      122u /* 0x0f17a000 */
#define VENICE_TLMM_GPIO_TOUCH_IRQ      158u /* 0x0f19e000 */
#define VENICE_TLMM_GPIO_PANEL_RST      210u /* 0x0f1d2000: HIGH */

/* swi_dev0 registers (verified: msm_hfi_core.ko + dcp.mbn + R208) */
#define VENICE_SWI_REG_POWER_CTRL       0x08u
#define VENICE_SWI_REG_SETUP_FLAGS      0x0cu
#define VENICE_SWI_REG_RES_TBL_IOVA_HI  0x10u
#define VENICE_SWI_REG_RES_TBL_IOVA_LO  0x14u
#define VENICE_SWI_REG_COLLAPSE_STATUS  0x18u
#define VENICE_SWI_POWER_OFF_BIT        (1u << 1)
#define VENICE_SWI_SETUP_READY_MASK     0x01000001u

/* IPCC MPROC registers & DCP doorbells (verified: android.fdt + ipc.h + R207) */
#define VENICE_IPCC_REG_VERSION         0x08u
#define VENICE_IPCC_REG_SEND            0x0cu
#define VENICE_IPCC_REG_RECV            0x10u
#define VENICE_IPCC_REG_ENABLE          0x14u
#define VENICE_IPCC_REG_DISABLE         0x18u
#define VENICE_IPCC_REG_CLEAR           0x1cu
#define VENICE_IPCC_RECV_EMPTY          0xffffffffu
#define VENICE_IPCC_CLIENT_DCP          0x000du
#define VENICE_IPCC_SIG_DCP_POWER       5u
#define VENICE_IPCC_SIG_DCP_XFER        6u
#define VENICE_IPCC_WORD_DCP_POWER      ((VENICE_IPCC_CLIENT_DCP << 16) | VENICE_IPCC_SIG_DCP_POWER) /* 0x000d0005 */
#define VENICE_IPCC_WORD_DCP_XFER       ((VENICE_IPCC_CLIENT_DCP << 16) | VENICE_IPCC_SIG_DCP_XFER)  /* 0x000d0006 */

/* -------------------------------------------------------------------------
 * 3. APPS SMMU (ARM SMMUv2 / QSMMU-v500) Registers & SIDs
 * ------------------------------------------------------------------------- */
#define VENICE_SMMU_SID_SDE_UNSEC       0x0400u
#define VENICE_SMMU_SID_HFI_CORE        0x15a3u /* Slot 17 HLOS HFI (0x84000000..0x87ffffff) */
#define VENICE_SMMU_SID_HFI_ALT         0x15a4u /* Slot 18 UEFI/Splash (0x88000000..0x8bffffff) */

#define VENICE_SMMU_GR0_SCR0            0x0000u
#define VENICE_SMMU_GR0_IDR0            0x0020u
#define VENICE_SMMU_GR0_IDR1            0x0024u
#define VENICE_SMMU_GR0_IDR2            0x0028u
#define VENICE_SMMU_GR0_SGFSR           0x0048u
#define VENICE_SMMU_GR0_SGFSYNR0        0x0050u
#define VENICE_SMMU_GR0_SGFSYNR1        0x0054u
/*
 * NOTE: GR0 0x0068 (TLBIALLH), 0x0070 (TLBGSYNC), 0x0074 (TLBGSTATUS) are
 * Hyp/Secure-trapped on Qualcomm QSMMU-v500 and MUST NEVER be accessed from EL1!
 * Use ONLY Context Bank TLBIASID (0x610) + TLBSYNC (0x7f0, val=1) + TLBSTATUS (0x7f4).
 */
#define VENICE_SMMU_GR0_SMR(n)          (0x0800u + 4u * (n))
#define VENICE_SMMU_GR0_S2CR(n)         (0x0c00u + 4u * (n))

#define VENICE_SMMU_SMR_VALID           (1u << 31)
#define VENICE_SMMU_SMR_MASK_SHIFT      16u
#define VENICE_SMMU_SMR_MASK_MASK       0x7fffu
#define VENICE_SMMU_SMR_ID_MASK         0x7fffu

#define VENICE_SMMU_S2CR_TYPE_SHIFT     16u
#define VENICE_SMMU_S2CR_TYPE_MASK      0x3u
#define VENICE_SMMU_S2CR_TYPE_TRANS     0u
#define VENICE_SMMU_S2CR_TYPE_BYPASS    1u
#define VENICE_SMMU_S2CR_CBNDX_MASK     0xffu

/* Global Space 1 (offset = 1 * pagesize = 0x1000 on 4 KiB SMMU) */
#define VENICE_SMMU_GR1_CBAR(cb)        (0x0000u + 4u * (cb))
#define VENICE_SMMU_GR1_CBA2R(cb)       (0x0800u + 4u * (cb))
/* Exact mpss.c / fastrpc.c Stage-1 CB attributes */
#define VENICE_SMMU_CBAR_STAGE_1        ((1u << 16) | (3u << 8) | (0xfu << 12)) /* 0x0001f300 */
#define VENICE_SMMU_CBA2R_VA64          0x00000001u

/* Stage-1 Context Bank Registers (relative to CB base = (num_pages + cb) * pagesize) */
#define VENICE_SMMU_CB_SCTLR            0x0000u
#define VENICE_SMMU_CB_ACTLR            0x0004u /* QSMMU-v500 ACTLR: android.dts qcom,actlr=<0x15a3 0 1> */
#define VENICE_SMMU_CB_TCR2             0x0010u
#define VENICE_SMMU_CB_TTBR0_LO         0x0020u
#define VENICE_SMMU_CB_TTBR0_HI         0x0024u
#define VENICE_SMMU_CB_TTBR1_LO         0x0028u
#define VENICE_SMMU_CB_TTBR1_HI         0x002cu
#define VENICE_SMMU_CB_TCR              0x0030u
#define VENICE_SMMU_CB_MAIR0            0x0038u
#define VENICE_SMMU_CB_MAIR1            0x003cu
#define VENICE_SMMU_CB_FSR              0x0058u
#define VENICE_SMMU_CB_FAR_LO           0x0060u
#define VENICE_SMMU_CB_FAR_HI           0x0064u
#define VENICE_SMMU_CB_FSYNR0           0x0068u
#define VENICE_SMMU_CB_TLBIASID         0x0610u
#define VENICE_SMMU_CB_TLBSYNC          0x07f0u
#define VENICE_SMMU_CB_TLBSTATUS        0x07f4u

#define VENICE_SMMU_CB_SCTLR_M          (1u << 0)
#define VENICE_SMMU_CB_SCTLR_TRE        (1u << 1)
#define VENICE_SMMU_CB_SCTLR_AFE        (1u << 2)
#define VENICE_SMMU_CB_SCTLR_CFRE       (1u << 5)
#define VENICE_SMMU_CB_SCTLR_CFIE       (1u << 6)  /* MUST STAY 0 (no unhandled GIC fault IRQ!) */
#define VENICE_SMMU_CB_SCTLR_CFCFG      (1u << 7)  /* MUST STAY 0 (non-stalling!) */
#define VENICE_SMMU_CB_SCTLR_HUPCF      (1u << 8)
#define VENICE_SMMU_CB_SCTLR_SHCFG      (1u << 12)
/* Exact mpss.c / fastrpc.c SCTLR_ON = 0x1127 (CFIE=0, CFCFG=0) */
#define VENICE_SMMU_CB_SCTLR_EN_VAL     (VENICE_SMMU_CB_SCTLR_M | VENICE_SMMU_CB_SCTLR_TRE | \
                                         VENICE_SMMU_CB_SCTLR_AFE | VENICE_SMMU_CB_SCTLR_CFRE | \
                                         VENICE_SMMU_CB_SCTLR_HUPCF | VENICE_SMMU_CB_SCTLR_SHCFG)

/* 36-bit Stage-1 TCR (T0SZ=28 -> 64-28 = 36-bit VA matching IDR2=0x5211 & sf_qtb) */
#define VENICE_SMMU_TCR_T0SZ_36         28u
#define VENICE_SMMU_TCR_36_BITS         (VENICE_SMMU_TCR_T0SZ_36 | (1u << 8) | (1u << 10) | \
                                         (3u << 12) | (1u << 23)) /* 0x0080351c */
#define VENICE_SMMU_TCR2_VAL            ((1u << 0) | (1u << 4) | (7u << 15)) /* 0x00038011: PS=1 36b, AS=1 16b ASID, SEP=7 */
#define VENICE_SMMU_MAIR0_VAL           0xf404ff44u /* Attr0=0x44 Normal-NC, Attr1=0xff WBWA, Attr2=0x04 Dev */
#define VENICE_SMMU_CB_ACTLR_HFI_VAL    0x00000001u /* android.dts qcom,actlr = <0x15a3 0x00 0x01> */
#define VENICE_SMMU_CB_FSR_ALL          0xc00001feu /* Fault bits only (excludes RO FORMAT=2 bit 10 = 0x400) */

/* ARMv8 4 KiB 3-level (36-bit VA, 36-bit PA) Stage-1 descriptors */
#define VENICE_PTE_VALID                UINT64_C(0x1)
#define VENICE_PTE_TABLE                UINT64_C(0x3)
#define VENICE_PTE_PAGE                 UINT64_C(0x3)      /* Level-3 4 KiB page descriptor */
#define VENICE_PTE_ATTR_NORMAL_NC       (UINT64_C(0) << 2) /* MAIR0 Attr0 = 0x44 (matches CPU wcomb) */
#define VENICE_PTE_ATTR_WBWA            (UINT64_C(1) << 2) /* MAIR0 Attr1 = 0xff (dma-coherent WBWA) */
#define VENICE_PTE_AP_RW_ALL            (UINT64_C(1) << 6) /* EL1+EL0 RW (mpss.c / fastrpc.c) */
#define VENICE_PTE_SH_OUTER             (UINT64_C(2) << 8) /* Outer Shareable (mpss.c / fastrpc.c) */
#define VENICE_PTE_SH_INNER             (UINT64_C(3) << 8) /* Inner Shareable (dma-coherent WBWA) */
#define VENICE_PTE_AF                   (UINT64_C(1) << 10)
#define VENICE_PTE_NG                   (UINT64_C(1) << 11) /* non-Global so TLBIASID invalidates */

/* Default L3 4 KiB PTE (Normal-NC matching CPU ml_io_map_wcomb; exact fastrpc.c/sound.c PTE = 0xe43) */
#define VENICE_PTE_L3_NC_FLAGS          (VENICE_PTE_PAGE | VENICE_PTE_ATTR_NORMAL_NC | \
                                         VENICE_PTE_AP_RW_ALL | VENICE_PTE_SH_OUTER | \
                                         VENICE_PTE_AF | VENICE_PTE_NG)
/* Optional dma-coherent WBWA L3 4 KiB PTE (venice_disp_wbwa=1; 0xf47) */
#define VENICE_PTE_L3_WBWA_FLAGS        (VENICE_PTE_PAGE | VENICE_PTE_ATTR_WBWA | \
                                         VENICE_PTE_AP_RW_ALL | VENICE_PTE_SH_INNER | \
                                         VENICE_PTE_AF | VENICE_PTE_NG)

/* Diagnostic bisection step & disable mode constants */
#define VENICE_DISP_STEP_SWI_ONLY       40u /* Step 3 + swi_dev0 write/readback WITHOUT IPCC XFER */
#define VENICE_DISP_DISABLE_NONE        0u  /* Default: skip 0x02000008/0x02000009 (warm cont_splash safe) */
#define VENICE_DISP_DISABLE_PRE_ONLY    1u  /* Opt-in: send 0x02000008 only (already invokes host_dsi_post_disable) */
#define VENICE_DISP_DISABLE_FULL        2u  /* Opt-in: send 0x02000008 + 0x02000009 */

/* -------------------------------------------------------------------------
 * 4. HFI Resource Table & VirtIO Split Vring Wire Structures
 * ------------------------------------------------------------------------- */
#define VENICE_HFI_VRING_ALIGN          1024u
#define VENICE_HFI_NUM_HLOS_QUEUES      4u
#define VENICE_HFI_CMD_QUEUE_IDX_4Q     2u /* stock msmxxxx_data Q2: prio 0, 128 descs (64+64), 8 KiB */
#define VENICE_HFI_CMD_QUEUE_IDX_1Q     0u /* UEFI-identical 1q mode Q0: prio 0, 16 descs (8+8), 4 KiB */
#define VENICE_VRING_DESC_F_NEXT        1u
#define VENICE_VRING_DESC_F_WRITE       2u

struct venice_hfi_res_tbl_hdr {
	uint32_t version;        /* +0x00: 1 */
	uint32_t size;           /* +0x04: 0x14 (20) */
	uint32_t res_hdr_offset; /* +0x08: 0x14 (20) */
	uint32_t res_hdr_size;   /* +0x0c: 0x18 (24) */
	uint32_t num_resources;  /* +0x10: 1 */
};

struct venice_hfi_res_entry_hdr {
	uint32_t version;        /* +0x00 (tbl+0x14): 1 */
	uint32_t res_type;       /* +0x04 (tbl+0x18): 1 = virtqueue resource */
	uint32_t flags;          /* +0x08 (tbl+0x1c): 1 */
	uint32_t addr_hi;        /* +0x0c (tbl+0x20): 0 */
	uint32_t addr_lo;        /* +0x10 (tbl+0x24): 32-bit IOVA of vq_res_hdr */
	uint32_t res_size;       /* +0x14 (tbl+0x28): 12 + num_queues*64 (4q: 0x10c, 1q: 0x4c) */
};

struct venice_hfi_vq_res_hdr {
	uint32_t version;        /* +0x00: 0 (R209 ABL) or 1 (Linux) */
	uint32_t reserved;       /* +0x04: 0 */
	uint32_t num_queues;     /* +0x08: 4 (HLOS) or 1 (1q mode); dcp.mbn reads *(s3+0x08) */
};

#define VENICE_HFI_VQ_DIR_BIDIR         3u      /* TX(1) | RX(2); verified in R209 w5=0x3 */
#define VENICE_HFI_VQ_PAGE_SIZE         0x1000u /* hardcoded 0x1000 in msm_hfi_core.ko & R209 w9=0x1000 */

struct venice_hfi_vq_desc {
	uint32_t flags;          /* +0x00 (vq+0x0c): 0 */
	uint32_t priority;       /* +0x04 (vq+0x10): stock msmxxxx_data Q0=1,Q1=2,Q2=0,Q3=3 (1q: Q0=0) */
	uint32_t direction;      /* +0x08 (vq+0x14): 3 (BIDIR, R209 w5=0x3) */
	uint32_t total_descs;    /* +0x0c (vq+0x18): TX+RX descs (Q0/1=64, Q2=128, Q3=32; 1q: 16) */
	uint32_t start_addr_lo;  /* +0x10 (vq+0x1c): 32-bit IOVA of TX vring; dcp.mbn reads *(s1+0x0c) */
	uint32_t start_addr_hi;  /* +0x14 (vq+0x20): 0 */
	uint32_t page_size;      /* +0x18 (vq+0x24): 0x1000 (R209 w9=0x1000) */
	uint32_t queue_size;     /* +0x1c (vq+0x28): 2 * vring_size(total_descs/2, 1024) */
	uint32_t reserved[8];    /* +0x20..+0x3f: 0 */
};

struct venice_vring_desc {
	uint64_t addr;
	uint32_t len;
	uint16_t flags;
	uint16_t next;
};

struct venice_vring_used_elem {
	uint32_t id;
	uint32_t len;
};

_Static_assert(sizeof(struct venice_hfi_res_tbl_hdr) == 20, "res_tbl_hdr size");
_Static_assert(sizeof(struct venice_hfi_res_entry_hdr) == 24, "res_entry_hdr size");
_Static_assert(sizeof(struct venice_hfi_vq_res_hdr) == 12, "vq_res_hdr size");
_Static_assert(sizeof(struct venice_hfi_vq_desc) == 64, "vq_desc size");
_Static_assert(sizeof(struct venice_vring_desc) == 16, "vring_desc size");
_Static_assert(sizeof(struct venice_vring_used_elem) == 8, "vring_used_elem size");

/* Exact Linux / OpenAMP / dcp.mbn (0xa00b96ae) vring_size(num, align) */
static inline uint32_t
venice_vring_size(uint32_t num, uint32_t align)
{
	uint32_t desc_avail = 16u * num + 6u + 2u * num;
	uint32_t used_off   = (desc_avail + align - 1u) & ~(align - 1u);
	return used_off + 6u + 8u * num;
}

/* Exact OpenAMP / dcp.mbn (0xa0117a02) absolute used-ring address for vring at base_iova */
static inline uint32_t
venice_vring_used_iova(uint32_t base_iova, uint32_t num, uint32_t align)
{
	uint32_t avail_end = base_iova + 16u * num + 6u + 2u * num;
	return (avail_end + align - 1u) & ~(align - 1u);
}

/* -------------------------------------------------------------------------
 * 5. HFI Packet / Command / Property Wire ABI
 * ------------------------------------------------------------------------- */
#define VENICE_HFI_CLIENT_ID_UEFI       0u /* UEFI / ABL uses client_id=0 ("HLOS") */
#define VENICE_HFI_CLIENT_ID_HLOS       1u
#define VENICE_HFI_BUF_TYPE_SYSTEM      1u
#define VENICE_HFI_BUF_TYPE_DEVICE      2u
#define VENICE_HFI_BUF_TYPE_DISPLAY     3u

#define VENICE_HFI_PAYLOAD_NONE         0u
#define VENICE_HFI_PAYLOAD_U32          1u
#define VENICE_HFI_PAYLOAD_U32_ARRAY    2u

#define VENICE_HFI_TX_INTR_REQ          (1u << 0)
#define VENICE_HFI_TX_RESP_REQ          (1u << 1)
#define VENICE_HFI_TX_NON_DISCARDABLE   (1u << 2)

#define VENICE_HFI_RX_SUCCESS           (1u << 0)
#define VENICE_HFI_RX_INFO              (1u << 1)
#define VENICE_HFI_RX_DEV_ERR           (1u << 2)
#define VENICE_HFI_RX_SYS_ERR           (1u << 3)

/* Commands (verified against dcp.mbn jump table 0xa012e330 & hfi_kms.c) */
#define VENICE_HFI_CMD_DEVICE_INIT              0x01000001u
#define VENICE_HFI_CMD_DEVICE_INIT_CAPS         0x01000002u
#define VENICE_HFI_CMD_DEVICE_DEINIT            0x0100000Du /* 0xa00ae14e -> hfi_core_deinit_channel! */
#define VENICE_HFI_CMD_DISPLAY_SET_PROPERTY     0x02000001u
#define VENICE_HFI_CMD_DISPLAY_FRAME_TRIGGER    0x02000003u
#define VENICE_HFI_CMD_DISPLAY_ENABLE           0x02000006u
#define VENICE_HFI_CMD_DISPLAY_POST_ENABLE      0x02000007u /* dsi_display_hfi_post_enable */
#define VENICE_HFI_CMD_DISPLAY_DISABLE          0x02000008u /* dsi_display_hfi_pre_disable -> dcp_physdisp_disable */
#define VENICE_HFI_CMD_DISPLAY_POST_DISABLE     0x02000009u /* dsi_display_hfi_disable -> dcp_physdisp_post_disable */
#define VENICE_HFI_CMD_DISPLAY_SET_MODE         0x0200000Au
#define VENICE_HFI_CMD_DISPLAY_DSI_XFER         0x0200000Eu /* dsi_hfi_host_transfer_sub -> handle_dcs_cmd_transfer */
#define VENICE_HFI_CMD_CONNECTOR_INIT           0x03000001u /* s8->+0x10 */
#define VENICE_HFI_CMD_PANEL_TIMING             0x03000002u /* s8->+0x14 */
#define VENICE_HFI_CMD_DISPLAY_CTRL             0x03000003u /* s8->+0x10 */
#define VENICE_HFI_CMD_CONT_SPLASH_STS          0x03000004u /* s8->+0x2c (0xa00b20dc) -> phys_disp->0x648 */

#define VENICE_HFI_COMMIT_VALIDATE              1u
#define VENICE_HFI_COMMIT_EXEC                  2u

/* Device Init capability properties */
#define VENICE_HFI_PROP_DEV_DCP_HW_VER          0x00010001u
#define VENICE_HFI_PROP_DEV_MDSS_HW_VER         0x00010002u
#define VENICE_HFI_PROP_DEV_DCP_FW_VER          0x00010003u
#define VENICE_HFI_PROP_DEV_VIG_INDICES         0x00010004u
#define VENICE_HFI_PROP_DEV_DMA_INDICES         0x00010005u
#define VENICE_HFI_PROP_DEV_DSI_INDICES         0x0001000Au

/* Display & Layer properties */
#define VENICE_HFI_PROP_DISPLAY_ATTACH_LAYER    0x00020018u
#define VENICE_HFI_PROP_DISPLAY_SCAN_SEQ_ID     0x0002001Au
#define VENICE_HFI_PROP_DISPLAY_DIM_LAYERS      0x0002002Du /* _populate_dim_layers (0B => 0x1dc |= 0x2001) */
#define VENICE_HFI_PROP_DISPLAY_RESOURCE_CFG    0x00020030u /* set_display_resource_cfg (20B => 0x220=1,0x1dc|=0x8000) */
#define VENICE_HFI_PROP_DISPLAY_BRIGHTNESS      0x00020034u /* u32 DBV (DCS 0x51), [7..16383] */
#define VENICE_HFI_PROP_LAYER_BLEND_TYPE        0x00030002u
#define VENICE_HFI_PROP_LAYER_ALPHA             0x00030003u
#define VENICE_HFI_PROP_LAYER_ZPOS              0x00030004u
#define VENICE_HFI_PROP_LAYER_SRC_ROI           0x00030005u
#define VENICE_HFI_PROP_LAYER_DEST_ROI          0x00030006u
#define VENICE_HFI_PROP_LAYER_SRC_IMG_H         0x00030008u
#define VENICE_HFI_PROP_LAYER_SRC_IMG_W         0x00030009u
#define VENICE_HFI_PROP_LAYER_SRC_ADDR          0x0003000Au
#define VENICE_HFI_PROP_LAYER_SRC_FORMAT        0x0003000Bu
#define VENICE_HFI_PROP_LAYER_STRIDE            0x0003000Cu
#define VENICE_HFI_PROP_LAYER_MULTIRECT_MODE    0x0003000Du
#define VENICE_HFI_PROP_LAYER_BG_ALPHA          0x0003000Eu /* dcp.mbn 0xa00b14c4 -> layer+1316 BG alpha */
#define VENICE_HFI_PROP_LAYER_MULTIRECT_IDX     VENICE_HFI_PROP_LAYER_BG_ALPHA
#define VENICE_HFI_PROP_LAYER_FLAGS             0x00030016u /* 0xa00b1456 -> 0xa00b3aec layer->0x4b8 flags */
#define VENICE_HFI_PROP_LAYER_ROTATION          VENICE_HFI_PROP_LAYER_FLAGS
#define VENICE_HFI_PROP_LAYER_SECURITY_POLICY   0x00030017u
#define VENICE_HFI_PROP_LAYER_CACHE_ATTR        0x00030024u
#define VENICE_HFI_PROP_LAYER_SECURITY_MODE     0x00030025u
#define VENICE_HFI_PROP_LAYER_EXCLUDE_RECT      0x0003002Au

#define VENICE_HFI_BLEND_OP_OPAQUE              1u
#define VENICE_HFI_BLEND_STAGE_0                1u
#define VENICE_HFI_ALPHA_16_OPAQUE              0xffffu     /* dcp.mbn 0xa01004b4 >> (8 - (cat & 2)) => 0xff/0x3ff */
#define VENICE_HFI_ROTATION_0                   (1u << 0)
#define VENICE_HFI_SEC_POLICY_NON_SECURE        0u
#define VENICE_HFI_FMT_BGRX8888                 0x02000005u /* DRM XR24 / Darwin BGRA opaque */

/* Exact 32-byte HFI header wire layout (dcp.mbn 0xa00bade6 + msm_hfi_core.ko 0x10590) */
struct venice_hfi_header {
	uint32_t size_and_type; /* +0x00: [23:0] total bytes | [31:24] HFI_CMD_BUFF_TYPE */
	uint16_t flags;         /* +0x04: header flags (0) */
	uint16_t header_id;     /* +0x06: display / device object ID (u16) */
	uint32_t timestamp_hi;  /* +0x08: 0 */
	uint32_t timestamp_lo;  /* +0x0c: timestamp_lo (0 or ktime lo) */
	uint32_t seq_num;       /* +0x10: ((seq & 0xffffffu) << 8) | (client_id & 0xffu) */
	uint32_t reserved[2];   /* +0x14..+0x1b: 0 */
	uint32_t num_packets;   /* +0x1c: packet count (>= 1) */
};

struct venice_hfi_packet {
	uint32_t payload_info;  /* [20:0] total pkt bytes | [31:21] payload_type */
	uint32_t cmd;
	uint32_t flags;
	uint32_t id;
	uint32_t packet_id;
	uint32_t reserved[3];
};

struct venice_hfi_display_mode_info {
	uint32_t size;
	uint32_t h_active;
	uint32_t h_back_porch;
	uint32_t h_sync_width;
	uint32_t h_front_porch;
	uint32_t h_skew;
	uint32_t h_sync_polarity;
	uint32_t v_active;
	uint32_t v_back_porch;
	uint32_t v_sync_width;
	uint32_t v_front_porch;
	uint32_t v_sync_polarity;
	uint32_t refresh_rate;
	uint32_t clk_rate_hz_lo;
	uint32_t clk_rate_hz_hi;
	uint32_t flags_lo;
	uint32_t flags_hi;
	uint32_t reserved1;
	uint32_t reserved2;
};

_Static_assert(sizeof(struct venice_hfi_header) == 32, "hfi_header size");
_Static_assert(offsetof(struct venice_hfi_header, header_id) == 0x06u, "hfi_header header_id off");
_Static_assert(offsetof(struct venice_hfi_header, seq_num) == 0x10u, "hfi_header seq_num off");
_Static_assert(offsetof(struct venice_hfi_header, num_packets) == 0x1cu, "hfi_header num_packets off");
_Static_assert(sizeof(struct venice_hfi_packet) == 32, "hfi_packet size");
_Static_assert(sizeof(struct venice_hfi_display_mode_info) == 76, "hfi_display_mode_info size");

static inline uint32_t
venice_hfi_buf_info(uint32_t size_bytes, uint32_t buf_type)
{
	return (size_bytes & 0x00ffffffu) | ((buf_type & 0xffu) << 24);
}

static inline uint32_t
venice_hfi_flags_id(uint16_t flags, uint16_t header_id)
{
	return ((uint32_t)flags) | ((uint32_t)header_id << 16);
}

static inline uint32_t
venice_hfi_seq_num(uint32_t seq, uint32_t client_id)
{
	return ((seq & 0x00ffffffu) << 8) | (client_id & 0xffu);
}

static inline uint32_t
venice_hfi_pkt_info(uint32_t size_bytes, uint32_t payload_type)
{
	return (size_bytes & 0x001fffffu) | ((payload_type & 0x7ffu) << 21);
}

static inline uint32_t
venice_hfi_prop_key(uint32_t prop_id, uint8_t ndwords)
{
	return (prop_id & 0x000fffffu) | ((uint32_t)ndwords << 24);
}

/* -------------------------------------------------------------------------
 * 6. Diagnostic Status Snapshot & Public Driver API
 * ------------------------------------------------------------------------- */
#define VENICE_SMMU_SNAP_SMR_COUNT      9u /* SMR[0..8] diagnostic snapshot */

struct venice_hfi_disp_status {
	bool     attached;
	bool     smmu_installed;
	bool     did_enable_fallback;
	bool     use_slot18;
	bool     use_wbwa;
	bool     wrote_actlr;
	bool     use_1q;
	bool     tried_uefi_deinit;
	bool     sent_device_deinit;
	uint32_t backing_mode; /* VENICE_BACKING_SPLASH / RDUMP / HLOS_RAM */
	int32_t  last_err;
	int32_t  uefi_deinit_rc;
	int32_t  device_deinit_rc;
	uint32_t fail_stage; /* 0=ok 1=map 2=smmu 3=power_ack 4=xfer_ack 5=dev_init 6=commit */
	uint32_t last_step;  /* venice_disp_steps target executed (1,2,3,40,4,5) */
	uint32_t hfi_iova_base;
	uint64_t hfi_backing_pa;
	uint64_t hfi_pt_pa;

	uint32_t smmu_smr_idx;
	uint32_t smmu_cb_idx;
	uint32_t smmu_sde_smr_idx;
	uint32_t smmu_sde_cb_idx;
	uint32_t smmu_sde_sctlr;
	uint32_t smmu_cb_tcr;
	uint32_t smmu_cb_tcr2;
	uint32_t smmu_cb_actlr;
	uint32_t smmu_cb_sctlr;
	uint32_t smmu_sgfsr;
	uint32_t smmu_cb_fsr;        /* Raw CB_FSR readback (includes RO FORMAT=2 bit 10 = 0x400) */
	uint32_t smmu_cb_fsr_masked; /* CB_FSR & VENICE_SMMU_CB_FSR_ALL (actual fault bits) */
	uint32_t smmu_cb_fsynr0;
	uint64_t smmu_cb_far;
	uint32_t smmu_smr_snap[VENICE_SMMU_SNAP_SMR_COUNT];
	uint32_t smmu_s2cr_snap[VENICE_SMMU_SNAP_SMR_COUNT];

	uint32_t swi_orig_power;
	uint32_t swi_orig_setup;
	uint32_t swi_orig_iova_hi;
	uint32_t swi_orig_iova_lo;
	uint32_t swi_after_power;
	uint32_t swi_after_setup;
	uint32_t swi_after_iova_hi;
	uint32_t swi_after_iova_lo;

	/* Read-only UEFI live HFI channel forensic snapshot (0xf8c60000..0xf8c63fff) */
	bool     uefi_ring_valid;
	uint32_t uefi_num_queues;
	uint32_t uefi_total_descs;
	uint32_t uefi_vring_iova;
	uint16_t uefi_tx_avail_pre;
	uint16_t uefi_tx_used_pre;
	uint16_t uefi_rx_avail_pre;
	uint16_t uefi_rx_used_pre;
	uint16_t uefi_tx_used_post;
	uint16_t uefi_rx_used_post;
	uint32_t uefi_last_tx_iova;
	uint32_t uefi_last_tx_len;
	uint32_t uefi_last_tx_cmd; /* 0x0100000d if ABL called DEVICE_DEINIT, else last display cmd */

	/* Wall-clock CNTVCT_EL0 microsecond latencies & IPCC snapshot */
	uint32_t pwr_on_us;
	uint32_t xfer_ack_us;
	uint32_t dev_init_us;
	uint32_t deinit_us;
	uint32_t pwr_off_us;
	uint32_t ipcc_recv_last;

	uint32_t mdss_hw_ver;
	uint32_t dcp_fw_ver;
	uint32_t display_id;
	uint32_t layer_id;
	uint32_t vig_count;
	uint32_t dma_count;
	uint32_t dsi_count;

	uint32_t init_rx_flags;
	uint32_t last_commit_rx_flags;
	uint32_t last_rx_len;
	uint32_t last_rx_words[8];     /* bytes 0..31: HFI header */
	uint32_t last_rx_pkt_words[5]; /* bytes 32..51: pkt0 payload_info, cmd, flags, id, pkt_id */
	uint32_t frames_presented;
	uint32_t present_errors;

	/* Stage D1e: Read-only UEFI dump & opt-in in-range UEFI TX telemetry */
	bool     tried_uefi_dump;
	bool     tried_uefi_tx_test;
	int32_t  uefi_tx_test_rc;
	uint32_t uefi_dump_lo_nz_pages;
	uint32_t uefi_dump_tail_nz_pages;
	uint32_t uefi_tx_test_iova;
	uint32_t uefi_tx_test_cmd;
	uint32_t uefi_tx_test_rx_cmd;
	uint32_t uefi_tx_test_rx_flags;

	/* Stage D1f: UEFI clone mode, hold_ms, boot-attach / live path, DCP HW ver */
	bool     use_uefi_clone;
	bool     boot_attached;
	bool     keep_alive_boot;
	bool     force_enable;
	uint32_t client_id_used;
	uint32_t hold_ms_actual;
	int32_t  boot_attach_rc;
	uint32_t dcp_hw_ver;

	/* Stage D1g/D1h: Q1 init caps/props words, Q2a disable teardown, Q2b SDE CB snapshot */
	bool     opt_set_mode;
	bool     did_set_mode;
	bool     sent_display_disable;
	uint8_t  disable_mode; /* Replaces 1B alignment pad before display_disable_rc (ABI size preserved) */
	int32_t  display_disable_rc;
	uint32_t init_pkt0_len;
	uint32_t init_pkt0_w[8];
	uint32_t init_pkt1_len;
	uint32_t init_pkt1_w[8];
	uint32_t smmu_sde_fsr;
	uint32_t smmu_sde_fsr_masked;
	uint32_t smmu_sde_ttbr0_lo;
	uint64_t smmu_sde_far;
};

_Static_assert(sizeof(struct venice_hfi_disp_status) == 544u,
    "venice_hfi_disp_status ABI size must stay compatible with loader_return.o");

int  venice_hfi_disp_probe_and_attach(uint64_t fb_pa, uint32_t w, uint32_t h, uint32_t stride);
int  venice_hfi_disp_boot_attach(void);
int  venice_hfi_disp_set_brightness(uint32_t level);
void hakios_display_present(uint64_t fb_phys, uint32_t width, uint32_t height, uint32_t row_bytes);
void venice_hfi_disp_selftest(void);
void venice_hfi_disp_quiesce(void);
void venice_hfi_disp_get_status(struct venice_hfi_disp_status *out);

#ifdef VENICE_HFI_HOST_TEST
/* Host simulator hooks (implemented in test_venice_hfi_disp.c) */
uint32_t venice_host_mmio_rd32(uint64_t phys_addr);
void     venice_host_mmio_wr32(uint64_t phys_addr, uint32_t value);
void    *venice_host_map_wcomb(uint64_t phys_addr, size_t size);
void     venice_host_cache_clean(void *addr, size_t len);
void     venice_host_udelay(uint32_t us);
uint64_t venice_host_now_us(void);
void    *venice_host_alloc_hlos(size_t size, uint64_t *out_pa_base);
void     venice_host_free_hlos(void *va, size_t size);
uint64_t venice_host_kvtophys(const void *va);
bool     venice_host_boot_arg_u32(const char *name, uint32_t *out_val);
void     venice_host_log(const char *line);
#endif

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_VENICE_HFI_DISP_H */
