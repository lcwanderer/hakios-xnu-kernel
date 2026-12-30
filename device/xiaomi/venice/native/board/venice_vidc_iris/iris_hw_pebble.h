// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * iris_hw_pebble.h — Verified SM8950 ("venice" / "pebble", Xiaomi 18 M261DB)
 * Video Codec (qcom,pebble-vidc / Iris VPU40-VPU50) Hardware & DT Constants.
 *
 * Source of truth:
 *   - inputs/xiaomi/dt/vendor_boot-0-merged.dts (msm_vidc@2000000, videocc@20f0000,
 *     video_region@9a600000, apps_smmu@2e00000)
 *   - inputs/xiaomi/vendor_dlkm.img (msm_video.ko firmware & Iris generation strings)
 *
 * Mainline reference: Linux 6.15+ drivers/media/platform/qcom/iris/ (HFI Gen2).
 * NEVER uses deprecated qcom-venus HFI Gen1.
 */
#ifndef HAKIOS_IRIS_HW_PEBBLE_H
#define HAKIOS_IRIS_HW_PEBBLE_H

#include <stdint.h>

/* -------------------------------------------------------------------------
 * 1. Device Tree Register Ranges, IRQ & Reserved Memory (vendor_boot-0-merged.dts)
 * ------------------------------------------------------------------------- */
#define IRIS_PEBBLE_COMPATIBLE          "qcom,pebble-vidc"
#define IRIS_PEBBLE_MMIO_BASE           0x02000000ULL
#define IRIS_PEBBLE_MMIO_SIZE           0x000f0000ULL

/* GICv3.1 Extended SPI: interrupts = <0x02 0xee 0x04> (type=ESPI, #238, LEVEL_HIGH) */
#define IRIS_PEBBLE_IRQ_TYPE_ESPI       2u
#define IRIS_PEBBLE_IRQ_ESPI_NUM        0xeeu          /* 238 */
#define IRIS_PEBBLE_IRQ_INTID           (4096u + IRIS_PEBBLE_IRQ_ESPI_NUM) /* 4334 */
#define IRIS_PEBBLE_IRQ_TRIGGER         4u             /* IRQ_TYPE_LEVEL_HIGH */

/* Reserved memory carveout: video_mem: video_region@9a600000 (no-map, 8 MiB) */
#define IRIS_PEBBLE_FW_MEM_BASE         0x9a600000ULL
#define IRIS_PEBBLE_FW_MEM_SIZE         0x00800000ULL  /* 8 MiB */

/* Video clock controller: videocc: clock-controller@20f0000 */
#define IRIS_PEBBLE_VIDEOCC_BASE        0x020f0000ULL
#define IRIS_PEBBLE_VIDEOCC_SIZE        0x00010000ULL
#define IRIS_PEBBLE_GCC_BASE            0x00100000ULL
#define IRIS_PEBBLE_GCC_SIZE            0x001f4200ULL

/* Power domains (phandle 0x26c = videocc) */
#define IRIS_PD_IRIS_CTL_ID             3u
#define IRIS_PD_VCODEC_ID               0u
#define IRIS_PD_VPP0_ID                 1u

/* GCC clocks (phandle 0x2d) & videocc clocks (phandle 0x26c) */
#define IRIS_CLK_GCC_VIDEO_AXI1         0xc9u
#define IRIS_CLK_GCC_VIDEO_AXI0         0xc8u
#define IRIS_CLK_GCC_VIDEO_IFACE        0xc7u
#define IRIS_CLK_VCC_MVS0C_FREERUN      0x13u
#define IRIS_CLK_VCC_MVS0_FREERUN       0x07u
#define IRIS_CLK_VCC_MVS0               0x05u
#define IRIS_CLK_VCC_MVS0B              0x0du
#define IRIS_CLK_VCC_MVS0C              0x10u
#define IRIS_CLK_VCC_MVS0_VPP0          0x09u
#define IRIS_CLK_VCC_MVS0_SRC           0x06u
#define IRIS_CLK_VCC_MVS0B_SRC          0x0eu
#define IRIS_CLK_VCC_MVS0C_SRC          0x11u

/* Resets */
#define IRIS_RST_GCC_VIDEO_AXI1         0x29u
#define IRIS_RST_GCC_VIDEO_AXI0         0x28u
#define IRIS_RST_VCC_MVS0C_FREERUN      0x06u
#define IRIS_RST_VCC_MVS0_FREERUN       0x08u

/* Firmware filenames observed in vendor_dlkm.img (msm_video.ko).
 * NOTE: Not yet extracted locally into inputs/xiaomi/venice-peripherals/. */
#define IRIS_PEBBLE_FW_NAME_VPU40       "vpu40_1v.mbn"
#define IRIS_PEBBLE_FW_NAME_VPU50       "vpu50_2v.mbn"

/* Mainline Linux drivers/media/platform/qcom/iris/iris_firmware.c constant.
 * DT note: vendor_boot-0-merged.dts omits pas-id inside qcom,vidc@2000000
 * (cpas/icp0=0x21, icp1=0x32, evass=0x1a, ipa_fws=0x0f, dcp=0x3f/0x40). */
#define IRIS_PEBBLE_PAS_ID              9u

/* Boot-arg gate: default 0 = ZERO MMIO, ZERO PAS SMCs. */
#define IRIS_BOOT_ARG_PROBE             "iris_probe"
#define IRIS_PROBE_MODE_OFF             0u
#define IRIS_PROBE_MODE_AUDIT           1u
#define IRIS_PROBE_MODE_PAS_INIT        2u

/* -------------------------------------------------------------------------
 * 2. SMMU Context Banks (apps_smmu @ 0x02e00000, qcom,qsmmu-v500)
 *    All 8 SIDs carry qcom,actlr = 0x103, iova-max-align-shift = 8.
 *    EL1 policy: ONLY non-secure CBs are usable; secure VMIDs 9/10/11 are
 *    rejected cleanly because AP EL1 cannot allocate TZ-protected memory.
 * ------------------------------------------------------------------------- */
#define IRIS_SMMU_BASE                  0x02e00000ULL
#define IRIS_SMMU_SIZE                  0x00100000ULL
#define IRIS_SMMU_ACTLR_DEFAULT         0x103u
#define IRIS_SMMU_IOVA_MAX_ALIGN_SHIFT  8u

/* Non-secure context banks (usable from AP EL1) */
#define IRIS_CB_NS_SID0                 0x1540u
#define IRIS_CB_NS_SID1                 0x1620u
#define IRIS_CB_NS_IOVA_BASE            0x25800000ULL /* [0, 0x25800000) reserved */
#define IRIS_CB_NS_IOVA_LIMIT           0xffc00000ULL /* [0xffc00000, 4G) reserved */

#define IRIS_CB_NS_PXL_SID              0x1543u
#define IRIS_CB_NS_PXL_IOVA_BASE        0x00100000ULL /* [0, 0x100000) reserved */
#define IRIS_CB_NS_PXL_IOVA_LIMIT       0xffc00000ULL /* [0xffc00000, 4G) reserved */

#define IRIS_CB_NS_BITSTREAM_SID        0x1544u
#define IRIS_CB_NS_BITSTREAM_IOVA_BASE  0x00100000ULL /* [0, 0x100000) reserved */
#define IRIS_CB_NS_BITSTREAM_IOVA_LIMIT 0xffc00000ULL /* [0xffc00000, 4G) reserved */

/* Secure context banks (TZ-owned, unavailable in EL1) */
#define IRIS_CB_SEC_NON_PXL_SID0        0x1541u
#define IRIS_CB_SEC_NON_PXL_SID1        0x1621u
#define IRIS_CB_SEC_NON_PXL_VMID        0x0bu
#define IRIS_CB_SEC_BITSTREAM_SID       0x1546u
#define IRIS_CB_SEC_BITSTREAM_MASK      0x04u
#define IRIS_CB_SEC_BITSTREAM_VMID      0x09u
#define IRIS_CB_SEC_PXL_SID             0x1545u
#define IRIS_CB_SEC_PXL_VMID            0x0au
#define IRIS_SMMU_CB_COUNT              8u

/* -------------------------------------------------------------------------
 * 3. Iris VPU Wrapper / Host-CPU Control Register Offsets (mainline qcom-iris)
 *    Offsets follow VPU3x/VPU4x wrapper layout relative to IRIS_PEBBLE_MMIO_BASE.
 *    Hardware bring-up must confirm against extracted vpu40/vpu50 & msm_video.ko.
 *    EL1 policy: only non-secure CPU_CS/CPU_IC/WRAPPER windows are accessible.
 * ------------------------------------------------------------------------- */
#define IRIS_CPU_BASE_OFFS              0x000a0000u
#define IRIS_CPU_WIN_SIZE               0x00001000u
#define IRIS_CPU_CS_BASE_OFFS           (IRIS_CPU_BASE_OFFS + 0x00000000u)
#define IRIS_CPU_IC_BASE_OFFS           (IRIS_CPU_BASE_OFFS + 0x00000200u)
#define IRIS_WRAPPER_BASE_OFFS          0x000b0000u
#define IRIS_WRAPPER_WIN_SIZE           0x00010000u

#define IRIS_CPU_CS_A2HSOFTINTCLR       (IRIS_CPU_CS_BASE_OFFS + 0x001cu)
#define IRIS_CPU_CS_SCIACMD             (IRIS_CPU_CS_BASE_OFFS + 0x0048u)
#define IRIS_CPU_CS_SCIACMD_INIT        0x00000001u
#define IRIS_CPU_CS_SCIACMDARG0         (IRIS_CPU_CS_BASE_OFFS + 0x004cu)
#define IRIS_CPU_CS_SCIACMDARG1         (IRIS_CPU_CS_BASE_OFFS + 0x0050u)
#define IRIS_CPU_CS_QTBL_INFO           IRIS_CPU_CS_SCIACMDARG1
#define IRIS_CPU_CS_SCIACMDARG2         (IRIS_CPU_CS_BASE_OFFS + 0x0054u)
#define IRIS_CPU_CS_QTBL_ADDR           IRIS_CPU_CS_SCIACMDARG2
#define IRIS_CPU_CS_SCIACMDARG3         (IRIS_CPU_CS_BASE_OFFS + 0x0058u)
#define IRIS_CPU_CS_SFR_ADDR            (IRIS_CPU_CS_BASE_OFFS + 0x0060u)
#define IRIS_CPU_CS_VCODEC_UC_REGION_ADDR (IRIS_CPU_CS_BASE_OFFS + 0x0064u)
#define IRIS_CPU_CS_VCODEC_UC_REGION_SIZE (IRIS_CPU_CS_BASE_OFFS + 0x0068u)
#define IRIS_CPU_CS_H2XSOFTINTEN        (IRIS_CPU_CS_BASE_OFFS + 0x0148u)
/* Verified in msm_video.ko __raise_interrupt_iris4 (0xf8e8) & __raise_interrupt_iris5 (0x1b588):
 * SOFTINT is at CPU_BASE + 0x0150 (0x000a0150, NOT 0x000a0350) and H2A bit is bit 0 (1u). */
#define IRIS_CPU_IC_SOFTINT             (IRIS_CPU_BASE_OFFS + 0x0150u)
#define IRIS_CPU_IC_SOFTINT_H2A_SHFT    0u

/* Default cb-ns boot regions (inside [IRIS_CB_NS_IOVA_BASE=0x25800000, 0xffc00000)) */
#define IRIS_UC_REGION_DEFAULT_IOVA     0x25800000u
#define IRIS_UC_REGION_DEFAULT_SIZE     0x00300000u
#define IRIS_QTBL_DEFAULT_IOVA          0x25b00000u
#define IRIS_SFR_DEFAULT_IOVA           0x25b40000u

#define IRIS_WRAPPER_INTR_STATUS        (IRIS_WRAPPER_BASE_OFFS + 0x000cu)
#define IRIS_WRAPPER_INTR_MASK          (IRIS_WRAPPER_BASE_OFFS + 0x0010u)
#define IRIS_WRAPPER_TZ_CPU_STATUS      (IRIS_WRAPPER_BASE_OFFS + 0x0060u)
#define IRIS_WRAPPER_CORE_CLOCK_CONFIG  (IRIS_WRAPPER_BASE_OFFS + 0x0088u)
#define IRIS_WRAPPER_INTR_STATUS_A2H_BMSK 0x00000004u
#define IRIS_WRAPPER_INTR_STATUS_A2HWD_BMSK 0x00000008u

#define IRIS_CTRL_STATUS_INIT_DONE      0x00000001u
/* Verified in msm_video.ko __boot_firmware_iris4/iris5: bits [7:1] report boot/FW errors */
#define IRIS_CTRL_ERROR_STATUS_MASK     0x000000feu

/* SM8950 VIDEO_CC (0x020f0000) GDSC & CBCR offsets (verified against videocc-pebble.ko) */
#define IRIS_VCC_GDSCR_SW_COLLAPSE      (1u << 0)
#define IRIS_VCC_GDSCR_PWR_ON           (1u << 31)
#define IRIS_VCC_CBCR_CLK_ENABLE        (1u << 0)
#define IRIS_VCC_CBCR_CLK_OFF           (1u << 31)

#define IRIS_VCC_MVS0_BCR               0x80a4u
#define IRIS_VCC_MVS0_GDSCR             0x80a8u
#define IRIS_VCC_MVS0B_CBCR             0x80bcu
#define IRIS_VCC_MVS0_CBCR              0x80d0u
#define IRIS_VCC_MVS0_FREERUN_CBCR      0x80e4u
#define IRIS_VCC_MVS0_VPP0_BCR          0x811cu
#define IRIS_VCC_MVS0_VPP0_GDSCR        0x8120u
#define IRIS_VCC_MVS0_VPP0_CBCR         0x8134u
#define IRIS_VCC_MVS0C_BCR              0x8148u
#define IRIS_VCC_MVS0C_GDSCR            0x814cu
#define IRIS_VCC_MVS0C_CBCR             0x8164u
#define IRIS_VCC_MVS0C_FREERUN_CBCR     0x8174u
#define IRIS_VCC_MVS0C_FREERUN_BCR      0x8178u

/* -------------------------------------------------------------------------
 * 4. Shared-memory Interface Queue Sizing & Alignment
 * ------------------------------------------------------------------------- */
#define IRIS_HFI_Q_COUNT                3u
#define IRIS_HFI_Q_CMD_BYTES            (64u * 1024u)  /* 16384 dwords */
#define IRIS_HFI_Q_MSG_BYTES            (64u * 1024u)  /* 16384 dwords */
#define IRIS_HFI_Q_DBG_BYTES            (32u * 1024u)  /* 8192 dwords */
#define IRIS_HFI_MAX_PKT_BYTES          4096u
#define IRIS_HFI_MAX_SUBPKTS            32u

#define IRIS_DMA_ALIGN_BYTES            4096u
#define IRIS_NV12_STRIDE_ALIGN          128u           /* VPU linear NV12 stride align */
#define IRIS_NV12_SCANLINE_ALIGN        32u            /* VPU linear NV12 scanline align */
#define IRIS_MAX_WIDTH                  8192u
#define IRIS_MAX_HEIGHT                 4320u
#define IRIS_MIN_WIDTH                  96u
#define IRIS_MIN_HEIGHT                 96u

#endif /* HAKIOS_IRIS_HW_PEBBLE_H */
