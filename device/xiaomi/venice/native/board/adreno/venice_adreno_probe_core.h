// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * SM8950 (venice / pebble / art) Adreno Gen8 (gen81400 / gen81100)
 * Steps 1-18 hardware bring-up probe + clean reverse teardown helper.
 *
 * Strictly offline-verified against:
 *   - android.fdt (qcom,adreno-gpu-gen8-14-0, qcom,gen8-gmu, qcom,pebble-gpucc,
 *     qcom,art-gx_clkctl, qcom,qsmmu-v500, qcom,pebble-qfprom, qcom,cmd-db,
 *     gpu_microcode_region@9959c000)
 *   - gcc-pebble.ko, gpucc-art.ko, debugcc-pebble.ko, clk-qcom.ko
 *   - msm_kgsl.ko, arm_smmu.ko, nvmem_qfprom.ko
 *   - gen81400_gmu.bin (153,139 B, ver 0x50060022), gen81100_zap.mbn (12,304 B),
 *     gen81100_sqe.fw (138,772 B), gen81100_aqe.fw (54,144 B)
 */
#ifndef VENICE_ADRENO_PROBE_CORE_H
#define VENICE_ADRENO_PROBE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if !defined(KERNEL)
#include <stdio.h>
#endif
#include "venice_dcvs_policy.h"
#include "venice_ubwc_gen8.h"

/* ---- Verified SM8950 physical bases & window sizes ---- */
#define VENICE_ADRENO_CHIP_ID              0x00080e00u /* gen8_14_0 (12 MiB GMEM) */
#define VENICE_ADRENO_ZAP_PAS_ID           13u         /* gen81100_zap.mbn */
#define VENICE_ZAP_REGION_PHYS             UINT64_C(0x9959c000) /* gpu_microcode_region@9959c000 */
#define VENICE_ZAP_REGION_SIZE             0x4000u

#define VENICE_GPU_PHYS                    UINT64_C(0x03d00000)
#define VENICE_GPU_SIZE                    0x40000u
#define VENICE_GMU_PHYS                    UINT64_C(0x03d37000)
#define VENICE_GMU_SIZE                    0x68000u
#define VENICE_GMU_AO_DEC2_PHYS            UINT64_C(0x03d40000)
#define VENICE_GMU_AO_DEC2_SIZE            0x10000u
#define VENICE_RSCC_PHYS                   UINT64_C(0x03d50000)
#define VENICE_RSCC_SIZE                   0x10000u
#define VENICE_CX_DBGC_PHYS                UINT64_C(0x03d61000)
#define VENICE_CX_DBGC_SIZE                0x3000u
#define VENICE_GX_CLKCTL_DBG_PHYS          UINT64_C(0x03d64000)
#define VENICE_GX_CLKCTL_DBG_SIZE          0x5000u
#define VENICE_GX_CLKCTL_PAGE_PHYS         UINT64_C(0x03d68000)
#define VENICE_GX_CLKCTL_PAGE_SIZE         0x1000u
#define VENICE_GX_CLKCTL_GDSCR_OFF         0x0024u /* physical 0x03d68024 */
#define VENICE_GPUCC_PHYS                  UINT64_C(0x03d90000)
#define VENICE_GPUCC_SIZE                  0x9800u
#define VENICE_CX_MISC_PHYS                UINT64_C(0x03d9e000)
#define VENICE_CX_MISC_SIZE                0x2000u
#define VENICE_CX_MISC_SPEED_BIN_OFF       0x1014u /* dword 0x27c05 * 4 - 0x9e000; physical 0x03d9f014 */
#define VENICE_SMMU_PHYS                   UINT64_C(0x03da0000)
#define VENICE_SMMU_SIZE                   0x40000u
#define VENICE_GPU_QTB_PHYS                UINT64_C(0x03de8000)
#define VENICE_GPU_QTB_SIZE                0x1000u
#define VENICE_SPEL_PHYS                   UINT64_C(0x0ef3d000)
#define VENICE_SPEL_SIZE                   0x1000u
#define VENICE_SPEL_HANDSHAKE_REQ          0x0280u
#define VENICE_SPEL_HANDSHAKE_ACK          0x0284u

#define VENICE_GCC_PHYS                    UINT64_C(0x00100000)
#define VENICE_GCC_SIZE                    0x80000u
#define VENICE_QFPROM_PHYS                 UINT64_C(0x221c8000)
#define VENICE_QFPROM_SIZE                 0x1000u
#define VENICE_CMD_DB_PHYS                 UINT64_C(0x81c60000)
#define VENICE_CMD_DB_SIZE                 0x20000u

/* ---- Step 1 & 4: GCC GPU clock & vote registers (gcc-pebble.ko) ---- */
#define VENICE_GCC_PLL_VOTE                0x52000u /* bit 15: gpll0, bit 16: gpll0_div */
#define VENICE_GCC_PLL_VOTE_GPU_GPLL0      (1u << 15)
#define VENICE_GCC_PLL_VOTE_GPU_GPLL0_DIV  (1u << 16)
#define VENICE_GCC_GPU_CFG_AHB_CBCR        0x71004u /* gates gpucc@0x3d90000 APB access */
#define VENICE_GCC_GPU_GEMNOC_GFX_CBCR     0x71010u
#define VENICE_GCC_GPU_SNOC_DVM_CBCR       0x7101cu
#define VENICE_GCC_GPU_SMMU_VOTE_CBCR      0x7d000u

/* ---- Step 5: GCC & GPUCC debug mux frequency counter (debugcc-pebble.ko + clk-qcom.ko) ---- */
#define VENICE_GCC_DEBUG_POST_DIV          0x62000u
#define VENICE_GCC_DEBUG_CBCR              0x62004u
#define VENICE_GCC_DEBUG_XO_DIV4_CBCR      0x62008u
#define VENICE_GCC_DEBUG_MUX               0x62024u
#define VENICE_GCC_DEBUG_CTL               0x62048u
#define VENICE_GCC_DEBUG_STATUS            0x6204cu

#define VENICE_GCC_DBG_SEL_GPUCC           0x1d9u   /* gpu_cc_debug_mux */
#define VENICE_GPUCC_DEBUG_POST_DIV        0x9278u
#define VENICE_GPUCC_DEBUG_CBCR            0x9280u
#define VENICE_GPUCC_DEBUG_MUX             0x9564u

#define VENICE_GPUCC_DBG_SEL_CXO_AON       0x0eu
#define VENICE_GPUCC_DBG_SEL_AHB           0x14u
#define VENICE_GPUCC_DBG_SEL_CX_GMU        0x1au
#define VENICE_GPUCC_DBG_SEL_HUB_CX_INT    0x1cu
#define VENICE_GPUCC_DBG_SEL_MEMNOC_GFX    0x1du
#define VENICE_GPUCC_DBG_SEL_HUB_AON       0x28u

#define VENICE_DEBUG_CTL_ENABLE            (1u << 20)
#define VENICE_DEBUG_CTL_RESET             (1u << 21)
#define VENICE_DEBUG_CTL_TICKS_MASK        0x000fffffu
#define VENICE_DEBUG_STATUS_DONE           (1u << 25)
#define VENICE_DEBUG_STATUS_COUNT_MASK     0x01ffffffu
#define VENICE_DEBUG_TICKS_SHORT           0x00001000u
#define VENICE_DEBUG_TICKS_LONG            0x00020000u
#define VENICE_MEASURE_FAILED              0xffffffffu

#define VENICE_CBCR_ENABLE                 (1u << 0)
#define VENICE_CBCR_HW_CTL                 (1u << 1)
#define VENICE_CBCR_CLK_OFF                (1u << 31)
#define VENICE_GDSC_SW_COLLAPSE            (1u << 0)
#define VENICE_GDSC_HW_CONTROL             (1u << 1)
#define VENICE_GDSC_RETAIN_FF_ENABLE       (1u << 11) /* 0x800u */
#define VENICE_MXG_GFSM_PWR_OFF            (1u << 15) /* 0x9620 CFG_GDSCR bit 15 */
#define VENICE_MXG_GFSM_PWR_ON             (1u << 16) /* 0x9620 CFG_GDSCR bit 16 */
#define VENICE_GDSC_PWR_ON                 (1u << 31)
#define VENICE_GMXC_DEFAULT_ADDR           0x300d0u
#define VENICE_RPMH_REGULATOR_LEVEL_NOM    256u

/* ---- Step 2: Safe QFPROM read offsets (outside pebble_qfprom_keepout) ---- */
#define VENICE_QFPROM_JTAG_ID0             0x0000u
#define VENICE_QFPROM_JTAG_ID1             0x0004u
#define VENICE_QFPROM_DISP_QULTIV          0x0144u
#define VENICE_QFPROM_SSIP_CONFIG          0x0148u
#define VENICE_QFPROM_SPMI_DBG_FUSE        0x0780u

/* ---- Steps 3-5: GPUCC offsets ---- */
#define VENICE_GPUCC_PLL0_MODE             0x0000u
#define VENICE_GPUCC_PLL0_OPMODE           0x0004u
#define VENICE_GPUCC_PLL0_STATUS           0x0008u
#define VENICE_GPUCC_PLL0_L                0x0010u
#define VENICE_GPUCC_PLL0_ALPHA            0x0014u
#define VENICE_GPUCC_PLL0_USER_CTL         0x0018u
#define VENICE_GPUCC_PLL0_USER_CTL_U       0x001cu
#define VENICE_GPUCC_PLL0_CONFIG_CTL       0x0020u
#define VENICE_GPUCC_PLL0_CONFIG_CTL_U     0x0024u
#define VENICE_GPUCC_PLL0_CONFIG_CTL_U1    0x0028u
#define VENICE_GPUCC_PLL0_TEST_CTL         0x002cu
#define VENICE_GPUCC_PLL0_TEST_CTL_U       0x0030u
#define VENICE_PLL_OUTCTRL                 (1u << 0)
#define VENICE_PLL_RESET_N                 (1u << 2)
#define VENICE_PLL_LOCK_DET                (1u << 31)
#define VENICE_PLL_OPMODE_STANDBY          0x0u
#define VENICE_PLL_OPMODE_RUN              0x1u
#define VENICE_PLL0_L_788MHZ               0x44440029u /* cal_l=0x4444, L=0x29 (41*19.2 + 0.8 = 788 MHz) */
#define VENICE_PLL0_ALPHA_788MHZ           0x00000aaau
#define VENICE_PLL0_USER_CTL_VAL           0x00000007u
#define VENICE_PLL0_USER_CTL_U_VAL         0x00000002u
#define VENICE_PLL0_CFG_CTL_VAL            0xa5c400e7u
#define VENICE_PLL0_CFG_CTL_U_VAL          0x0a806160u /* qcom,pebble-gpucc patched in gpu_cc_art_probe */
#define VENICE_PLL0_CFG_CTL_U1_VAL         0xf51dea20u

#define VENICE_GPUCC_HLOS1_VOTE_SMMU_CLK   0x7000u
#define VENICE_GPUCC_HLOS1_VOTE_SMMU_GDS   0x7004u
#define VENICE_GPUCC_CX_GDSCR              0x9080u
#define VENICE_GPUCC_CX_CFG_GDSCR          0x9084u
#define VENICE_GPUCC_CX_HW_CTRL_CFG1_GDSR  0x9094u
#define VENICE_GPUCC_CX_HW_CTRL_DVM_STATUS 0x909cu
#define VENICE_GPUCC_AHB_CBCR              0x90bcu
#define VENICE_GPUCC_CXO_CLK_AON           0x90ccu /* gpu_cc_art_probe one-time cxo_clk bit 0 */
#define VENICE_GPUCC_CX_GMU_CBCR           0x90d4u /* gpucc-art.ko gpu_cc_cx_gmu_clk (0x90d4) */
#define VENICE_GPUCC_HUB_CX_INT_CBCR       0x90e8u
#define VENICE_GPUCC_MEMNOC_GFX_CBCR       0x90ecu
#define VENICE_GPUCC_CX_ACCU_SHIFT_CBCR    0x9104u
#define VENICE_GPUCC_DPM_CBCR              0x9108u
#define VENICE_GPUCC_GMU_RCGR              0x9318u
#define VENICE_GPUCC_GMU_CFG_RCGR          0x931cu
#define VENICE_GPUCC_HUB_AON_CBCR          0x93ecu
#define VENICE_GPUCC_HUB_RCGR              0x93f0u
#define VENICE_GPUCC_MXG_GDSCR             0x961cu
#define VENICE_GPUCC_MXG_CFG_GDSCR         0x9620u /* gpu_cc_mxg_gdsc POLL_CFG_GDSCR */
#define VENICE_GPUCC_MXG_AHB_CBCR          0x9744u
#define VENICE_GPUCC_DEMET_CBCR            0x9010u /* gpucc-art.ko gpu_cc_demet_clk (0x9010) */
#define VENICE_GPUCC_FREQ_MEASURE_CBCR     0x900cu /* gpucc-art.ko gpu_cc_freq_measure_clk (0x900c) */
#define VENICE_GPUCC_GX_ACCU_SHIFT_CBCR    0x9070u /* gpucc-art.ko gpu_cc_gx_accu_shift_clk (0x9070) */
#define VENICE_RCGR_CMD_UPDATE             (1u << 0)
#define VENICE_RCGR_CMD_ROOT_EN            (1u << 1)
#define VENICE_GMU_CFG_RCGR_19P2MHZ        0x0000u /* src=0 (bi_tcxo, cfg=0), pre_div=1 */
#define VENICE_GMU_CFG_RCGR_788MHZ         0x0100u /* src=4 (gpu_cc_pll0_out_main -> parent_map cfg=1), pre_div=1 */

#define VENICE_GPUCLK_AHB                  (1u << 0)
#define VENICE_GPUCLK_CX_GMU               (1u << 1)
#define VENICE_GPUCLK_HUB_CX_INT           (1u << 2)
#define VENICE_GPUCLK_MEMNOC_GFX           (1u << 3)
#define VENICE_GPUCLK_CX_ACCU_SHIFT        (1u << 4)
#define VENICE_GPUCLK_DPM                  (1u << 5)
#define VENICE_GPUCLK_HUB_AON              (1u << 6)
#define VENICE_GPUCLK_SMMU_VOTE            (1u << 7)
#define VENICE_GPUCLK_MXG_AHB              (1u << 8)
#define VENICE_GPUCLK_DEMET                (1u << 9)
#define VENICE_GPUCLK_FREQ_MEASURE         (1u << 10)
#define VENICE_GPUCLK_GX_ACCU_SHIFT        (1u << 11)

/* ---- Steps 6, 10, 14, 15: GMU (base 0x03d37000) & CX_DBGC (base 0x03d61000) ---- */
/*
 * In msm_kgsl.ko / gen8_regs.h, GMU dword indices are relative to kgsl-3d0@0x03d00000,
 * so byte offset inside qcom,gen8-gmu@0x03d37000 (size 0x68000) is:
 *   4 * dword - 0x37000.
 */
#define VENICE_GMU_REG_OFF(dword)          ((4u * (uint32_t)(dword)) - 0x37000u)
#define VENICE_GMU_ITCM                    VENICE_GMU_REG_OFF(0x1b400u) /* +0x36000, 16 KiB */
#define VENICE_GMU_DTCM                    VENICE_GMU_REG_OFF(0x1c400u) /* +0x3a000, 16 KiB */
#define VENICE_GMU_DTCM_VERSIONS_BASE      VENICE_GMU_REG_OFF(0x1d3f8u) /* +0x3dfe0, 5 dwords */
#define VENICE_GMU_DTCM_CRASH_OFF          0x1c1cu /* DTCM + 0x1c1c (0x10005c1c CM3 exception frame saved by 0x508) */
#define VENICE_GMU_DTCM_BOOT_CNT_OFF       0x2ffcu /* DTCM + 0x2ffc (0x10006ffc boot milestone count) */
#define VENICE_GMU_DTCM_BOOT_STATUS_OFF    0x3fdcu /* DTCM + 0x3fdc (0x10007fdc boot progress code) */
#define VENICE_GMU_ICACHE_CONFIG           VENICE_GMU_REG_OFF(0x1f400u) /* +0x46000 */
#define VENICE_GMU_DCACHE_CONFIG           VENICE_GMU_REG_OFF(0x1f401u) /* +0x46004 */
#define VENICE_GMU_SYS_BUS_CONFIG          VENICE_GMU_REG_OFF(0x1f40fu) /* +0x4603c */
#define VENICE_GMU_CM3_CFG_EXTRA           VENICE_GMU_REG_OFF(0x1f50bu) /* +0x4642c (0x33) */
#define VENICE_GMU_PWR_CLK_STATUS          VENICE_GMU_REG_OFF(0x1f7e8u) /* +0x46fa0 */
#define VENICE_GMU_RPMH_POWER_STATE        VENICE_GMU_REG_OFF(0x1f7e9u) /* +0x46fa4 */
#define VENICE_GMU_CX_FAL_INTF             VENICE_GMU_REG_OFF(0x1f7ecu) /* +0x46fb0 */
#define VENICE_GMU_CX_FALNEXT_INTF         VENICE_GMU_REG_OFF(0x1f7edu) /* +0x46fb4 */
#define VENICE_GMU_CM3_SYSRESET            VENICE_GMU_REG_OFF(0x1f800u) /* +0x47000 */
#define VENICE_GMU_CM3_BOOT_CONFIG         VENICE_GMU_REG_OFF(0x1f801u) /* +0x47004 */
#define VENICE_GMU_CM3_FW_INIT_RESULT      VENICE_GMU_REG_OFF(0x1f81cu) /* +0x47070 */
#define VENICE_GMU_RPMH_GFX_VOTE           VENICE_GMU_REG_OFF(0x1f824u) /* +0x47090 */
#define VENICE_GMU_RPMH_MX_VOTE            VENICE_GMU_REG_OFF(0x1f825u) /* +0x47094 */
#define VENICE_GMU_CM3_CFG                 VENICE_GMU_REG_OFF(0x1f82du) /* +0x470b4 */
#define VENICE_GMU_ALWAYS_ON_COUNTER_L     VENICE_GMU_REG_OFF(0x1f840u) /* +0x47100 */
#define VENICE_GMU_ALWAYS_ON_COUNTER_H     VENICE_GMU_REG_OFF(0x1f841u) /* +0x47104 */
#define VENICE_GMU_HFI_CTRL_STATUS         VENICE_GMU_REG_OFF(0x1f980u) /* +0x47600 */
#define VENICE_GMU_HFI_VERSION_INFO        VENICE_GMU_REG_OFF(0x1f981u) /* +0x47604 */
#define VENICE_GMU_HFI_QTBL_INFO           VENICE_GMU_REG_OFF(0x1f984u) /* +0x47610 */
#define VENICE_GMU_HFI_QTBL_ADDR           VENICE_GMU_REG_OFF(0x1f985u) /* +0x47614 */
#define VENICE_GMU_HFI_CTRL_INIT           VENICE_GMU_REG_OFF(0x1f986u) /* +0x47618 */
#define VENICE_GMU_GMU2HOST_INTR_SET       VENICE_GMU_REG_OFF(0x1f990u) /* +0x47640 */
#define VENICE_GMU_GMU2HOST_INTR_CLR       VENICE_GMU_REG_OFF(0x1f991u) /* +0x47644 */
#define VENICE_GMU_GMU2HOST_INTR_INFO      VENICE_GMU_REG_OFF(0x1f992u) /* +0x47648 */
#define VENICE_GMU_GMU2HOST_INTR_MASK      VENICE_GMU_REG_OFF(0x1f993u) /* +0x4764c */
#define VENICE_GMU_HOST2GMU_INTR_SET       VENICE_GMU_REG_OFF(0x1f994u) /* +0x47650 */
#define VENICE_GMU_HOST2GMU_INTR_CLR       VENICE_GMU_REG_OFF(0x1f995u) /* +0x47654 */
#define VENICE_GMU_HOST2GMU_INTR_RAW       VENICE_GMU_REG_OFF(0x1f996u) /* +0x47658 */
#define VENICE_GMU_HOST2GMU_INTR_EN0       VENICE_GMU_REG_OFF(0x1f997u) /* +0x4765c (GMU FW 0x1120e -> 0x1) */
#define VENICE_GMU_HOST2GMU_INTR_EN1       VENICE_GMU_REG_OFF(0x1f998u) /* +0x47660 (GMU FW 0x131e0 -> 0xfffe) */
#define VENICE_GMU_HOST2GMU_INTR_EN2       VENICE_GMU_REG_OFF(0x1f999u) /* +0x47664 (GMU FW 0x1121a -> 0xfff00000) */
#define VENICE_GMU_HOST2GMU_INTR_STATUS    VENICE_GMU_REG_OFF(0x1f99cu) /* +0x47670 (GMU FW 0xf2e8) */
#define VENICE_GMU_GENERAL_8               VENICE_GMU_REG_OFF(0x1f9c8u) /* +0x47720 */
#define VENICE_GMU_GENERAL_9               VENICE_GMU_REG_OFF(0x1f9c9u) /* +0x47724 */
#define VENICE_GMU_GENERAL_10              VENICE_GMU_REG_OFF(0x1f9cau) /* +0x47728 */
#define VENICE_GMU_GENERAL_11              VENICE_GMU_REG_OFF(0x1f9cbu) /* +0x4772c */
#define VENICE_GMU_GEN8_PWR_CLK_REG        VENICE_GMU_REG_OFF(0x1fc10u) /* +0x48040 (gen8_start=1, power_off=0) */
#define VENICE_GMU_GEN8_FEATURE_REG        VENICE_GMU_REG_OFF(0x1fc40u) /* +0x48100 (0x19171300) */
#define VENICE_GMU_GEN8_FEATURE_REG_1      VENICE_GMU_REG_OFF(0x1fc41u) /* +0x48104 (gen8_start=4) */
#define VENICE_GMU_IFPC_COUNT              VENICE_GMU_REG_OFF(0x1fca8u) /* +0x482a0 (gen8_power_feature_stats) */
#define VENICE_GMU_AO_HOST_INTR_CLR        VENICE_GMU_REG_OFF(0x23b04u) /* +0x57c10 */
#define VENICE_GMU_AO_HOST_INTR_STATUS     VENICE_GMU_REG_OFF(0x23b05u) /* +0x57c14 */
#define VENICE_GMU_AO_HOST_INTR_MASK       VENICE_GMU_REG_OFF(0x23b06u) /* +0x57c18 */
#define VENICE_GMU_RSCC_CONTROL_REQ        VENICE_GMU_REG_OFF(0x23b07u) /* +0x57c1c */
#define VENICE_GMU_RSCC_CONTROL_ACK        VENICE_GMU_REG_OFF(0x23b08u) /* +0x57c20 */
#define VENICE_GMU_AO_HWCG_0               VENICE_GMU_REG_OFF(0x23b09u) /* +0x57c24 (gen8_14_0 hwcg) */
#define VENICE_GMU_AO_HWCG_1               VENICE_GMU_REG_OFF(0x23b0au) /* +0x57c28 (gen8_14_0 hwcg) */
#define VENICE_GMU_AO_HWCG_2               VENICE_GMU_REG_OFF(0x23b0bu) /* +0x57c2c (gen8_14_0 hwcg) */
#define VENICE_GMU_AO_GPU_CX_BUSY_STATUS   VENICE_GMU_REG_OFF(0x23b0cu) /* +0x57c30 */
#define VENICE_GMU_AO_GPU_CX_BUSY_MASK     VENICE_GMU_REG_OFF(0x23b0eu) /* +0x57c38 (gen8_start=0xff000000) */
#define VENICE_GMU_CP_INIT_DONE_23B30      VENICE_GMU_REG_OFF(0x23b30u) /* gen8_hwsched_boot_gpu (0x622ec) */
#define VENICE_GMU_AHB_FENCE_RANGE_0       VENICE_GMU_REG_OFF(0x23b11u) /* +0x57c44 */
#define VENICE_GMU_AHB_FENCE_STATUS        VENICE_GMU_REG_OFF(0x23b13u) /* +0x57c4c */
#define VENICE_GMU_BUSY_BIT                (1u << 30)
#define VENICE_GMU_GMU2HOST_INTR_MASK_INIT 0xffff7ff9u /* gen8_gmu_irq_enable (0x541c0) */
#define VENICE_GMU_GMU2HOST_INTR_MASK_START 0xffff7ff8u /* gen8_hwsched_hfi_start (0x62ed0) */
#define VENICE_GMU_GMU2HOST_INTR_MASK_FAST 0xffff7ffcu /* runtime fast-submit: mask DBGQ bit 2, keep MSGQ bit 0 + bit 1 + CM3_FAULT bit 15 */
#define VENICE_GMU_AO_HOST_INTR_MASK_INIT  0xffffffd6u /* gen8_gmu_irq_enable (0x541c0) */

#define VENICE_GMU_ITCM_VA_START           0x00000000u
#define VENICE_GMU_DTCM_VA_START           0x10004000u
#define VENICE_GMU_TCM_SIZE                0x00004000u
#define VENICE_GMU_EXPECTED_CORE_VER       0x50060022u
#define VENICE_GMU_VRB_VA                  0x60004000u
#define VENICE_GMU_VRB_SIZE                0x00001000u /* 4 KiB VRB (gmu_core_hwsched_memory_init) */
/* gen8_14_0 core descriptor +0xf0 in the Venice KGSL module. The
 * GMU expects milliseconds for CL NO_FT contexts in VRB word 4. */
#define VENICE_GEN814_CL_NO_FT_TIMEOUT_MS  6500u
#define VENICE_GMU_HFI_VA                  0x60006000u
#define VENICE_GMU_HFI_SIZE                0x00004000u /* 16 KiB: header + 3 x 4 KiB queues */
#define VENICE_GMU_HFI_QUEUE_WORDS         1024u
#define VENICE_GMU_LOG_VA                  0x60010000u
#define VENICE_GMU_LOG_SIZE                0x00010000u /* 64 KiB per gen8_gmu_memory_init */
#define VENICE_GMU_HWSCHED_CTX_VA          0x60020000u
#define VENICE_GMU_HWSCHED_CTX_SIZE        0x00004000u /* 16 KiB trace/hwsched ctx (gmu_core_hwsched_memory_init) */
#define VENICE_GMU_TRACE_VA                0x60030000u
#define VENICE_GMU_TRACE_SIZE              0x00010000u /* 4x 16 KiB trace bufs: VRB 15 (+0), VRB 24 (+0x4000), VRB 9 (+0x8000) */
#define VENICE_GMU_STARTED_MASK            0x1ffu
/* Device msm_kgsl.ko VMA 1, gen8_gmu_vma + 0x18. Both warmboot
 * descriptors contain GMU addresses even for the GPU boot phase. */
#define VENICE_WB_CACHE_FIRST              0x00004000u
#define VENICE_WB_CACHE_LIMIT              0x01000000u
#define VENICE_WB_GMU_SIZE                 0x2000u
#define VENICE_WB_GPU_SIZE                 0x1000u
#define VENICE_WB_GMU                      0u
#define VENICE_WB_GPU                      1u
#define VENICE_WB_SET                      0u
#define VENICE_WB_QUERY                    2u

#define VENICE_GMU_STARTED_VAL             0x100u
#define VENICE_GMU_FAILED_MASK             0xf00u
#define VENICE_GMU_FAILED_VAL              0xe00u

/* Step 16: HFI message IDs & CX_MISC GX status / CNTVCT (msm_kgsl.ko gen8_* disassembly) */
#define VENICE_CX_MISC_CNTVCT_LO           (4u * 0x00080u) /* 0x0200: 0x27880 gen8_cx_timer_init */
#define VENICE_CX_MISC_CNTVCT_HI           (4u * 0x00081u) /* 0x0204: 0x27881 gen8_cx_timer_init */
#define VENICE_CX_MISC_GFX_PWR_CLK_OFF     (4u * 0x00083u) /* 0x020c: (val & 0x18) == 0 -> GX on */
#define VENICE_CX_MISC_SLICE_MASK          (4u * 0x00087u) /* 0x021c: 0x27887 gen8_get_gpu_slice_info (mask & 0xf) */
#define VENICE_CX_MISC_GX_STATUS_DOWN_MASK 0x18u
#define VENICE_HFI_CMD_TYPE                0u
#define VENICE_HFI_ACK_TYPE                1u
#define VENICE_HFI_MSG_BW_TABLE            3u
#define VENICE_HFI_MSG_ACD                 7u  /* gen8_hfi_send_acd_feature_ctrl (0x5abe8): 69 dwords */
#define VENICE_HFI_MSG_CLX                 8u  /* gen8_hfi_send_clx_feature_ctrl (0x5a898): 14 dwords */
#define VENICE_HFI_MSG_START               10u
#define VENICE_HFI_MSG_GET_VALUE           12u /* gen8_hfi_send_get_value: {hdr, prop, sub}; ack dword 3 = value */
#define VENICE_HFI_MSG_WARMBOOT_CMD        154u /* {hdr, 0, flags, scratch_gmuaddr, scratch_size} */
#define VENICE_HFI_MSG_FEATURE_CTRL        11u
#define VENICE_HFI_MSG_SET_VALUE           13u
#define VENICE_HFI_MSG_CORE_FW_START       14u
#define VENICE_HFI_MSG_PERF_TABLE          15u
#define VENICE_HFI_MSG_MEM_ALLOC           20u /* 0x14: HFI_F2H_MSG_MEM_ALLOC */
#define VENICE_HFI_MSG_GX_BW_PERF_VOTE     30u
#define VENICE_HFI_MSG_PREPARE_SLUMBER     33u
#define VENICE_HFI_MSG_PERF_COUNTER_REQ    110u /* 0x6e: HFI_F2H_MSG_PERF_COUNTER */
#define VENICE_HFI_MSG_PERF_COUNTER_PUT    111u /* 0x6f: HFI_F2H_MSG_PERF_COUNTER_PUT (FW 0xf85e) */
#define VENICE_HFI_MSG_CP_INIT             131u /* 0x83: gen8_hwsched_cp_init (44 bytes) */
#define VENICE_HFI_MSG_TS_RETIRE           133u /* 0x85: HFI_F2H_MSG_TS_RETIRE (HWSCHED command retire, 18 dwords) */
#define VENICE_HFI_MSG_GPU_FAULT           150u /* 0x96: HFI_F2H_MSG_GPU_FAULT (adreno_hwsched_log_nonfatal_gpu_fault) */
#define VENICE_HFI_MSG_ERR_NOTIFY          154u /* 0x9a: HFI_F2H_MSG_ERR */
#define VENICE_HFI_MSG_TRACE_DATA          155u /* 0x9b: HFI_F2H_MSG_TRACE_DATA */
#define VENICE_HFI_MSG_CLOCK_SET           200u /* 0xc8: HFI_F2H_MSG_CLOCK_SET */
#define VENICE_HFI_MSG_SPEL_FEATURE_CTRL   201u /* 0xc9: gen8_hfi_send_spel_feature_ctrl */
/* gen8_gmu_dcvs_set (0x58a94) / gen8_hwsched_dcvs_set (0x5f134): @22 = OPP 4, bus_freq=1, no-AB=0xffff0000 */
#define VENICE_HFI_INIT_OPP_LEVEL          4u
#define VENICE_HFI_INIT_BUS_VOTE           0xffff0001u
#define VENICE_GMU_CX_BUSY_CP_INIT_MASK    0x00800000u /* bit 23: gen8_hwsched_cp_init idle poll */
#define VENICE_HFI_FEATURE_DCVS            0u
#define VENICE_HFI_FEATURE_HWSCHED         1u
#define VENICE_HFI_FEATURE_THROTTLE        2u
#define VENICE_HFI_FEATURE_IFPC            9u
#define VENICE_HFI_FEATURE_BCL             11u
#define VENICE_HFI_FEATURE_ACD             12u
#define VENICE_HFI_FEATURE_ACD_THROTTLE    13u
#define VENICE_HFI_FEATURE_KPROF           16u
#define VENICE_HFI_FEATURE_BAIL_OUT_TIMER  17u
#define VENICE_HFI_FEATURE_GMU_STATS       18u
#define VENICE_HFI_FEATURE_MIN_BW          20u
#define VENICE_HFI_FEATURE_CLX             21u /* 0x15: gen8_hfi_send_clx_feature_ctrl (0x5a84c) */
#define VENICE_HFI_FEATURE_23              23u /* 0x17: gen8_hwsched_feature_ctrl (0x63818) */
#define VENICE_HFI_FEATURE_LPAC            24u /* 0x18: gen8_hwsched_feature_ctrl (0x63914..0x63934) */
#define VENICE_HFI_FEATURE_26              26u /* 0x1a: gen8_hwsched_feature_ctrl (0x63844) */
#define VENICE_HFI_FEATURE_THERMAL         28u /* 0x1c: gen8_hfi_send_thermal_feature_ctrl */
#define VENICE_HFI_FEATURE_AQE             29u
#define VENICE_HFI_FEATURE_TDCVS           30u
#define VENICE_HFI_FEATURE_IFF_PCLX        32u /* 0x20: gen8_hfi_send_clx_feature_ctrl (0x5a934) */
#define VENICE_HFI_FEATURE_THINMEM         38u
#define VENICE_MAX_HFI_MEM_ALLOCS          48u
#define VENICE_GMU_DYN_VA_BASE             0x60100000u
#define VENICE_GMU_DYN_VA_LIMIT            0x70000000u
#define VENICE_CORE_DYN_VA_BASE            UINT64_C(0x10000000)
#define VENICE_CORE_DYN_VA_LIMIT           UINT64_C(0x20000000)

/* Steps 17-18: Gen8 3D GPU registers (relative to kgsl-3d0@0x03d00000) */
#define VENICE_GPU_REG_OFF(dword)          (4u * (uint32_t)(dword))
#define VENICE_GPU_RBBM_BLOCK_SW_RESET_ST  VENICE_GPU_REG_OFF(0x0000bu) /* gen8_hwsched_soft_reset */
#define VENICE_GPU_RBBM_STATUS             VENICE_GPU_REG_OFF(0x00012u)
#define VENICE_GPU_RBBM_STATUS1            VENICE_GPU_REG_OFF(0x00013u)
#define VENICE_GPU_RBBM_STATUS2            VENICE_GPU_REG_OFF(0x00015u)
#define VENICE_GPU_RBBM_STATUS3            VENICE_GPU_REG_OFF(0x00016u)
#define VENICE_GPU_RBBM_INT_CLEAR_CMD      VENICE_GPU_REG_OFF(0x00061u)
#define VENICE_GPU_RBBM_INT_0_MASK         VENICE_GPU_REG_OFF(0x00065u)
#define VENICE_GPU_RBBM_INT_0_STATUS       VENICE_GPU_REG_OFF(0x0006au)
#define VENICE_GPU_RBBM_SW_RESET_CMD       VENICE_GPU_REG_OFF(0x00073u)
#define VENICE_GPU_RBBM_GBIF_RESET_CMD     VENICE_GPU_REG_OFF(0x0044du) /* gen8_hwsched_soft_reset (0x80e00) */
#define VENICE_GPU_RBBM_GBIF_RESET_STATUS  VENICE_GPU_REG_OFF(0x0044eu)
#define VENICE_GPU_CP_RB_BASE              VENICE_GPU_REG_OFF(0x00800u)
#define VENICE_GPU_CP_RB_BASE_HI           VENICE_GPU_REG_OFF(0x00801u)
#define VENICE_GPU_CP_RB_CNTL              VENICE_GPU_REG_OFF(0x00802u)
#define VENICE_GPU_CP_RB_RPTR_ADDR         VENICE_GPU_REG_OFF(0x00804u)
#define VENICE_GPU_CP_RB_RPTR_ADDR_HI      VENICE_GPU_REG_OFF(0x00805u)
#define VENICE_GPU_CP_RB_RPTR              VENICE_GPU_REG_OFF(0x00806u)
#define VENICE_GPU_CP_RB_WPTR              VENICE_GPU_REG_OFF(0x00807u)
#define VENICE_GPU_CP_RB_RPTR_ADDR_BV      VENICE_GPU_REG_OFF(0x00808u)
#define VENICE_GPU_CP_RB_RPTR_ADDR_BV_HI   VENICE_GPU_REG_OFF(0x00809u)
#define VENICE_GPU_CP_SQE_CNTL             VENICE_GPU_REG_OFF(0x00815u)
#define VENICE_GPU_CP_SQE_INSTR_BASE       VENICE_GPU_REG_OFF(0x00816u)
#define VENICE_GPU_CP_SQE_INSTR_BASE_HI    VENICE_GPU_REG_OFF(0x00817u)
#define VENICE_GPU_CP_AQE_INSTR_BASE_0     VENICE_GPU_REG_OFF(0x00818u)
#define VENICE_GPU_CP_AQE_INSTR_BASE_0_HI  VENICE_GPU_REG_OFF(0x00819u)
#define VENICE_GPU_CP_AQE_INSTR_BASE_1     VENICE_GPU_REG_OFF(0x0081au)
#define VENICE_GPU_CP_AQE_INSTR_BASE_1_HI  VENICE_GPU_REG_OFF(0x0081bu)
#define VENICE_GPU_CP_APERTURE_CNTL_HOST   VENICE_GPU_REG_OFF(0x0081cu)
#define VENICE_GPU_CP_PROTECT_CNTL_PIPE    VENICE_GPU_REG_OFF(0x0084eu)
#define VENICE_APERTURE_HOST_ALL           0x00070000u
#define VENICE_APERTURE_PIPE0              0x00001000u
#define VENICE_APERTURE_PIPE1              0x00002000u
#define VENICE_APERTURE_PIPE2              0x00003000u
#define VENICE_GPU_CP_HW_FAULT_PIPE        VENICE_GPU_REG_OFF(0x008b3u)
#define VENICE_GPU_CP_GLOBAL_STATUS        VENICE_GPU_REG_OFF(0x008b5u)
#define VENICE_GPU_UCHE_MODE_CNTL          VENICE_GPU_REG_OFF(0x00e01u)
#define VENICE_GPU_UCHE_WRITE_THRU_BASE    VENICE_GPU_REG_OFF(0x00e06u)
#define VENICE_GPU_UCHE_TRAP_BASE          VENICE_GPU_REG_OFF(0x00e08u)
#define VENICE_GPU_UCHE_CCHE_WR_THRU_BASE  VENICE_GPU_REG_OFF(0x00f04u)
#define VENICE_GPU_UCHE_CCHE_TRAP_BASE     VENICE_GPU_REG_OFF(0x00f06u)
#define VENICE_GPU_GBIF_CX_CONFIG          VENICE_GPU_REG_OFF(0x03c00u) /* +0x0f000 (0x20023020) */
#define VENICE_GPU_GBIF_QSB_SIDE0          VENICE_GPU_REG_OFF(0x03c03u) /* +0x0f00c (0x00071e20) */
#define VENICE_GPU_GBIF_QSB_SIDE1          VENICE_GPU_REG_OFF(0x03c04u) /* +0x0f010 (0x00071e20) */
#define VENICE_GPU_GBIF_QSB_SIDE2          VENICE_GPU_REG_OFF(0x03c05u) /* +0x0f014 (0x00071e20) */
#define VENICE_GPU_GBIF_QSB_SIDE3          VENICE_GPU_REG_OFF(0x03c06u) /* +0x0f018 (0x00071e20) */
#define VENICE_GPU_GBIF_CLIENT_HALT        VENICE_GPU_REG_OFF(0x03c40u) /* gen8_11_0_gbif_registers */
#define VENICE_GPU_GBIF_CLIENT_HALT_ACK    VENICE_GPU_REG_OFF(0x03c41u)
#define VENICE_GPU_GBIF_ST                 VENICE_GPU_REG_OFF(0x03c42u)
#define VENICE_GPU_GBIF_HALT               VENICE_GPU_REG_OFF(0x03c45u)
#define VENICE_GPU_GBIF_HALT_ACK           VENICE_GPU_REG_OFF(0x03c46u)
#define VENICE_GPU_GBIF_REINIT             VENICE_GPU_REG_OFF(0x03c49u) /* gen8_gmu_suspend (0x55120) */
#define VENICE_GPU_GBIF_REINIT_ACK         VENICE_GPU_REG_OFF(0x03c4au)

/* Fixed CB0 3D GPU IOVAs & RB0/PM4 parameters */
#define VENICE_CORE_SQE_VA                 0x00100000u
#define VENICE_CORE_AQE_VA                 0x00200000u
#define VENICE_CORE_RB_VA                  0x00400000u
#define VENICE_CORE_RB_SIZE                0x00008000u /* 32 KiB = 8192 dwords */
#define VENICE_CORE_RB_WORDS               (VENICE_CORE_RB_SIZE / 4u)
#define VENICE_CORE_RB_CNTL_VAL            (12u | (2u << 8)) /* 0x20c: 2^12 qwords, shadow rptr */
#define VENICE_CORE_SCRATCH_VA             0x00500000u
#define VENICE_CORE_SCRATCH_SIZE           0x00001000u
#define VENICE_CORE_SCRATCH_DONE_OFF       0x0100u
#define VENICE_CORE_PWRUP_REGLIST_OFF      0x0800u /* v39: zeroed 2 KiB powerup_register_list (0x7d30), never aliases AQE */
#define VENICE_CORE_PWRUP_REGLIST_VA       (VENICE_CORE_SCRATCH_VA + VENICE_CORE_PWRUP_REGLIST_OFF)
#define VENICE_GPU_GMEM_BASE               0x04000000u /* adreno_dev+0x64e8 (gen8_14_0+0x38/+0x40) */
#define VENICE_CORE_PWRUP_PAGE_VA          0x00600000u
#define VENICE_CORE_PWRUP_PAGE_BYTES       0x1000u
#define VENICE_CP_INIT_WORDS               10u
#define VENICE_CORE_SCRATCH_MAGIC          0x600dc0deu
#define VENICE_CORE_MAX_UCODE_BYTES        (1024u * 1024u)

#define VENICE_CP_NOP                      0x10u
#define VENICE_CP_SET_MARKER               0x17u
#define VENICE_CP_WAIT_FOR_IDLE            0x26u
#define VENICE_CP_MEM_WRITE                0x3du
#define VENICE_CP_ME_INIT                  0x48u

/* gen8_11_0_cx_dbgc_registers (0x18400..0x18581) relative to 0x03d61000 */
#define VENICE_CX_DBGC_REG_OFF(dword)      ((4u * ((uint32_t)(dword) - 0x18400u)))
#define VENICE_CX_DBGC_CFG_0               VENICE_CX_DBGC_REG_OFF(0x18400u)
#define VENICE_CX_DBGC_CFG_1               VENICE_CX_DBGC_REG_OFF(0x18401u)
#define VENICE_CX_DBGC_XTRA_0              VENICE_CX_DBGC_REG_OFF(0x18440u)
#define VENICE_CX_DBGC_XTRA_1              VENICE_CX_DBGC_REG_OFF(0x18450u)
#define VENICE_CX_DBGC_TRACE_0             VENICE_CX_DBGC_REG_OFF(0x18580u)

/* ---- Step 7 & 15: RSCC (base 0x03d50000, size 0x10000) ---- */
#define VENICE_RSCC_DRV_CONFIG             0x000cu
#define VENICE_RSCC_RSC_STATUS0_DRV0       (4u * 0x004u) /* 0x0010 */
#define VENICE_RSCC_PDC_SLAVE_ID_DRV0      (4u * 0x00bu) /* 0x002c */
#define VENICE_RSCC_SEQ_BUSY_DRV0          (4u * 0x101u) /* 0x0404 */
#define VENICE_RSCC_SEQ_MEM_0_DRV0         (4u * 0x180u) /* 0x0600 */
#define VENICE_RSCC_TCS0_DRV0_STATUS       (4u * 0x346u) /* 0x0d18 */
#define VENICE_RSCC_SLOTS                  0x0d00u
#define VENICE_RSCC_SLOT_SIZE              0x02a0u
#define VENICE_RSCC_GEN8_ASLEEP            (1u << 30)     /* gen8_rscc_sleep_sequence */

/* ---- Steps 8-9, 13: kgsl-smmu@0x03da0000 (size 0x40000) & gpu_qtb@0x03de8000 ---- */
#define VENICE_SMMU_SCR0                   0x0000u
#define VENICE_SMMU_IDR0                   0x0020u
#define VENICE_SMMU_IDR1                   0x0024u
#define VENICE_SMMU_IDR2                   0x0028u
#define VENICE_SMMU_IDR7                   0x003cu
#define VENICE_SMMU_SGFSR                  0x0048u
#define VENICE_SMMU_SGFSYNR0               0x0050u
#define VENICE_SMMU_SGFSYNR1               0x0054u
#define VENICE_SMMU_QSMMU_CTRL_0           0x6800u /* kgsl_iommu_start+0x2c: 2 */
#define VENICE_SMMU_QSMMU_CTRL_1           0x64a0u /* kgsl_iommu_start+0x40: 1 */
#define VENICE_SMMU_SMR(n)                 (0x0800u + 4u * (uint32_t)(n))
#define VENICE_SMMU_S2CR(n)                (0x0c00u + 4u * (uint32_t)(n))
#define VENICE_SMMU_CBAR(n)                (4u * (uint32_t)(n))
#define VENICE_SMMU_CBA2R(n)               (0x0800u + 4u * (uint32_t)(n))
#define VENICE_SMMU_CB_SCTLR               0x0000u
#define VENICE_SMMU_CB_ACTLR               0x0004u
#define VENICE_SMMU_CB_TCR2                0x0010u
#define VENICE_SMMU_CB_TTBR0               0x0020u
#define VENICE_SMMU_CB_TTBR1               0x0028u
#define VENICE_SMMU_CB_TCR                 0x0030u
#define VENICE_SMMU_CB_MAIR0               0x0038u
#define VENICE_SMMU_CB_MAIR1               0x003cu
#define VENICE_SMMU_CB_FSR                 0x0058u
#define VENICE_SMMU_CB_FAR                 0x0060u
#define VENICE_SMMU_CB_FSYNR0              0x0068u
#define VENICE_SMMU_CB_TLBIASID            0x0610u
#define VENICE_SMMU_CB_TLBSYNC             0x07f0u
#define VENICE_SMMU_CB_TLBSTATUS           0x07f4u

#define VENICE_SMMU_SMR_VALID              (1u << 31)
#define VENICE_SMMU_S2CR_FAULT             (2u << 16)
#define VENICE_SMMU_CBAR_STAGE_1           ((1u << 16) | (3u << 8) | (0xfu << 12))
#define VENICE_SMMU_CBA2R_64_BIT           1u
#define VENICE_SMMU_TCR_39_BITS            (25u | (1u << 8) | (1u << 10) | (3u << 12) | (1u << 23))
#define VENICE_SMMU_TCR2_VAL               (1u | (1u << 4) | (7u << 15))
#define VENICE_SMMU_MAIR0_VAL              0xf404ff44u
#define VENICE_SMMU_ACTLR_ADRENO           0x0000032bu /* dt: qcom,actlr + arm_smmu.ko qsmmuv500_init_cb */
#define VENICE_SMMU_FSR_ALL                0xc00001feu
#define VENICE_SMMU_FSR_FAULT_MASK         0xc00001ffu /* arm_smmu.ko context fault mask; bit 10 (0x400) is FORMAT=2 */
#define VENICE_SMMU_FSR_CLEAR_ALL          0xffffffffu
#define VENICE_SMMU_SCTLR_ON               ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 12))
#define VENICE_SMMU_SCTLR_SERVE_FAULT      (1u << 8)
#define VENICE_SMMU_CORE_CTX               0u
#define VENICE_SMMU_CORE_MATCH             0u
#define VENICE_SMMU_CORE_STREAM            0u            /* gfx3d_user SID 0x0 */
#define VENICE_SMMU_CORE_MASK              0u
#define VENICE_SMMU_GMU_CTX                1u
#define VENICE_SMMU_GMU_MATCH              1u
#define VENICE_SMMU_GMU_STREAM             5u            /* dt: iommus = <0x23 0x5 0x0> */
#define VENICE_SMMU_GMU_MASK               0u

#define VENICE_QTB_HALT_STATUS_LO          0x0418u
#define VENICE_QTB_HALT_STATUS_HI          0x041cu
#define VENICE_QTB_OUTSTANDING_TX_LO       0x0c10u
#define VENICE_QTB_OUTSTANDING_TX_HI       0x0c14u

/* ---- Steps 11-12: SCM / TrustZone constants (matching drivers/board/scm.h) ---- */
#define VENICE_SCM_FAST                    (UINT64_C(1) << 31)
#define VENICE_SCM_64                      (UINT64_C(1) << 30)
#define VENICE_SCM_SIP                     (UINT64_C(2) << 24)
#define VENICE_SCM_IS_CALL_AVAILABLE       ((UINT64_C(6) << 8) | 1u)
#define VENICE_SCM_PAS_INIT_IMAGE          ((UINT64_C(2) << 8) | 1u)
#define VENICE_SCM_PAS_MEM_SETUP           ((UINT64_C(2) << 8) | 2u)
#define VENICE_SCM_PAS_AUTH_AND_RESET      ((UINT64_C(2) << 8) | 5u)
#define VENICE_SCM_PAS_SHUTDOWN            ((UINT64_C(2) << 8) | 6u)
#define VENICE_SCM_PAS_IS_SUPPORTED        ((UINT64_C(2) << 8) | 7u)
#define VENICE_SCM_IO_WRITEL               ((UINT64_C(5) << 8) | 2u)
#define VENICE_SCM_KGSL_INIT_REGS          ((UINT64_C(0x28) << 8) | 1u)
#define VENICE_ADRENO_INIT_REGS_VAL        0xfu        /* gen8_scm_gpu_init_cx_regs(gen8_14_0) */
#define VENICE_SCM_ONE_VALUE               1u
#define VENICE_SCM_TWO_VALUES              2u
#define VENICE_SCM_THREE_VALUES            3u
#define VENICE_SCM_VALUE_AND_BUFFER        (2u | (2u << 6))

/* Opt-in bisection flags for R323/R324 isolation (0 = v8 safe baseline) */
#define VENICE_ADRENO_F_INIT_REGS          (1u << 0) /* adreno_init_regs=1: TZ qcom_scm_kgsl_init_regs(0xf) */
#define VENICE_ADRENO_F_ACTLR              (1u << 1) /* adreno_actlr=1: direct EL1 CB_ACTLR = 0x32b */
#define VENICE_ADRENO_F_PAS_SHUT           (1u << 2) /* adreno_pas_shut=1: TZ PAS_SHUTDOWN(13) on teardown */
#define VENICE_ADRENO_F_GBIF               (1u << 3) /* adreno_gbif=1: gen8_14_0 GBIF/GMU writes in Step 15 */
#define VENICE_ADRENO_F_ACTLR_SCM          (1u << 4) /* adreno_actlr=2: qcom_scm_io_writel(CB_ACTLR, 0x32b) */
#define VENICE_ADRENO_F_AOP_ACD            (1u << 5) /* adreno_aop_acd=1: AOP QMP {class: gpu, res: acd, val: 1} */
#define VENICE_ADRENO_F_START_ASSIST       (1u << 6) /* adreno_start_assist=1: observe-only 10us poll + DPM telemetry during HFI START */
#define VENICE_ADRENO_F_HFI_PREAMBLE       (1u << 8) /* adreno_hfi_preamble=1 (v30): GET_VALUE(125) + H2F 0x9a warmboot scratch before the perf table (msm_kgsl gen8_hwsched_hfi_start) */
#define VENICE_ADRENO_F_GEN8_START         (1u << 9) /* adreno_gen8_start=1 (v32): gen8_start + gen8_14_0_nonctxt global regs + PIPE0/1/2 + hwcg + AQE1 */
#define VENICE_ADRENO_F_HWSCHED_CP         (1u << 10) /* adreno_hwsched_cp=1 (v32): HFI 0x83 CP_INIT + 0x23b0c bit 23 idle poll (gen8_hwsched_boot_gpu) */
#define VENICE_ADRENO_F_MSG30_V2           (1u << 11) /* adreno_msg30_v2=1 (v33): msg=30 {0,1,4,0xffff0001} (0 = v31 {0,4,1,1}) */
#define VENICE_ADRENO_F_TRACE_T2_POST      (1u << 12) /* adreno_trace_t2_post: GMU scratch QUERY after START (0 = legacy early QUERY) */
#define VENICE_ADRENO_F_SLUMBER_V2         (1u << 13) /* adreno_slumber_v2=1 (v33): v32 teardown reset/INT_CLEAR/slumber order/cbcr70 restore (0 = v31) */
#define VENICE_ADRENO_F_CB_ZERO            (1u << 14) /* PERMANENTLY DISABLED (R539 hard reset in venice_smmu_disable_cb); kept only for bit stability */
#define VENICE_ADRENO_F_AQE1               (1u << 15) /* adreno_aqe1=1 (v33): write CP_AQE_INSTR_BASE_1 (0x81a/0x81b) in step=17 (0 = v31) */
#define VENICE_ADRENO_F_PWRCLK_OFF         (1u << 16) /* adreno_pwrclk_off=1 (v33): write GMU 0x1fc10=0 before PREPARE_SLUMBER (0 = v31) */
#define VENICE_ADRENO_F_MSG30_SKIP         (1u << 17) /* adreno_msg30_skip=1 (v35): skip pre-CP_INIT msg=30 GX_BW_PERF_VOTE */
#define VENICE_ADRENO_F_GEN8_PIPES         (1u << 18) /* adreno_gen8_pipes=1 (v36): add 23 missing gen8_14_0_nonctxt_regs pipe=0x2/0x6 + 0x00605 + PIPE1 0x008b4 */
#define VENICE_ADRENO_F_SMMU_INIT          (1u << 19) /* adreno_smmu_init=1 (v37): kgsl_iommu_start SMMU+0x6800=2, +0x64a0=1 */
#define VENICE_ADRENO_F_GEN8_EXTRA         (1u << 20) /* adreno_gen8_extra=1 (v37): gen8_start UBWC/HBB + 57 protected_regs + 0x8af + hwcg_set P2S */
#define VENICE_ADRENO_F_UCODE_AFTER        (1u << 21) /* adreno_ucode_after=1 (v37): program CP_RB/SQE/AQE after gen8_start (msm_kgsl order) */
#define VENICE_ADRENO_F_GBIF_UNHALT_S17    (1u << 22) /* adreno_gbif_unhalt=1 (v38): write 0x3c45=0 in step=17 after GX on */
#define VENICE_ADRENO_F_GBIF_NO8_S15       (1u << 23) /* adreno_gbif_unhalt=2 (v38): write 0x3c45=0 in step=15 (a6xx/gen7) + step=17 */
#define VENICE_ADRENO_F_GBIF_REINIT_S17    (1u << 24) /* adreno_gbif_unhalt=3 (v38): latch 0x3c49=1, poll 0x3c4a&1, then 0x3c45=0 in step=17 */
#define VENICE_ADRENO_F_CP_FIX             (1u << 25) /* adreno_cp_fix=1 (v39): 0x7d30->scratch+0x800, 0xf08/0xae10 GMEM base, 0x1fc41=0x2604 */
#define VENICE_ADRENO_F_GBIF_PULSE_S17     (1u << 26) /* adreno_gbif_unhalt=4 (v39): pulse 0x3c49=1->0, poll 0x3c4a&1, then 0x3c45=0 */
#define VENICE_ADRENO_F_NO_HANG_INT        (1u << 27) /* adreno_no_hang_int=1 (v41): clear bit 30 on 0x2f & 0x58f in gen8_start */
#define VENICE_ADRENO_F_NO_58F_INT         (1u << 28) /* adreno_no_hang_int=2 (v41): clear bit 30 on 0x58f only (keep 0x2f armed) */
#define VENICE_ADRENO_F_SMMU_WB            (1u << 29) /* adreno_smmu_wb=1 (v41): core_smmu cb0 Normal WBWA + IS + global (dma-coherent DTB) */
#define VENICE_ADRENO_F_FW_NO_SKIP4        (1u << 30) /* adreno_fw_skip4=0 (v43 rollback): keep raw 4-byte header on SQE/AQE (default 0 = skip 4B matching msm_kgsl adreno_get_firmware) */
#define VENICE_ADRENO_F_SQE_ONLY           (1u << 31) /* adreno_sqe_only=1 (v44): skip loading/mapping/programming AQE in step=17 to isolate SQE vs AQE */
#define VENICE_ADRENO_F_PAS_DEFER          (1u << 7) /* adreno_pas_defer=1 (v29): no TZ PAS_INIT_IMAGE(13) before GMU HFI START (Linux zap PAS runs after hfi_start) */

/*
 * v28: gpucc DPM/ACD measurement clocks that stock Linux never enables from software
 * (no consumer in the kgsl/gmu DT clock lists, not in gpu_cc_art_probe's always-on set).
 * ops->dpm_clk_off_mask bit set = leave the CBCR to hardware/GMU (do not SW-enable).
 * 0 (unit-test default) == v27 behaviour (all five forced on).
 */
#define VENICE_DPMCLK_CX_ACCU_SHIFT        (1u << 0)
#define VENICE_DPMCLK_DPM                  (1u << 1)
#define VENICE_DPMCLK_GX_ACCU_SHIFT        (1u << 2)
#define VENICE_DPMCLK_FREQ_MEASURE         (1u << 3)
#define VENICE_DPMCLK_DEMET                (1u << 4)
#define VENICE_DPMCLK_ALL                  0x1fu
#define VENICE_DPMCLK_V28_DEFAULT_OFF      (VENICE_DPMCLK_GX_ACCU_SHIFT | VENICE_DPMCLK_FREQ_MEASURE | VENICE_DPMCLK_DEMET)

/* v28: adreno_hfi_skip bitmask of optional HFI feature groups (0 = send everything, v27 behaviour) */
#define VENICE_HFI_SKIP_ACD                (1u << 0) /* feat ACD + acd_tbl + SET_VALUE(112) */
#define VENICE_HFI_SKIP_CLX                (1u << 1) /* feat CLX + clx_tbl */
#define VENICE_HFI_SKIP_IFF_PCLX           (1u << 2) /* feat IFF_PCLX + iff_pclx_tbl */
#define VENICE_HFI_SKIP_BCL                (1u << 3) /* feat BCL */
#define VENICE_HFI_SKIP_IFPC               (1u << 4) /* feat IFPC (v102 A/B diagnostic) */

/*
 * v30: adreno_gx_poke bitmask. gen81400_gmu.bin enables these gx_clkctl (phys 0x03d68000) branches itself in its
 * init (0x1634c: [+0x70] |= 1 when cfg[0x840]==1; 0x6a94: HW clock gating bits in +0x44/+0xd4/+0x250 when dev[0xfc]==1).
 * R499/R508 read gx_clkctl+0x70 == 0x88000000 (CLK_OFF, not enabled) at fail time, so the firmware never did it.
 */
#define VENICE_GXPOKE_CBCR70               (1u << 0) /* gx_clkctl+0x70 |= CLK_ENABLE once GX GDSC is on */
#define VENICE_GXPOKE_HWCG                 (1u << 1) /* gx_clkctl +0x44/+0xd4/+0x250: |= 0x100000, |= 2, |= 4 (exact GMU sequence) */
#define VENICE_GX_CLKCTL_CBCR70_OFF        0x0070u

/*
 * Opt-in step=18 diagnostic read bitmasks (v42: default 0 = exact v40/R578 MMIO parity).
 * v41 read 0x0fc00/0x0fc01 (gen8_11_0_ahb_secure_gpu_registers, TSB write-error IRQ 0x1c regs)
 * unconditionally along with RBBM/CP status regs and R585 hung synchronously inside step=18.
 * 0x0fc00/0x0fc01 are removed; remaining reads are isolated behind opt-in bitmasks with pre-markers.
 */
#define VENICE_DIAG_RBBM_IRQ               (1u << 0) /* 0x0002f, 0x00065, 0x0006a, 0x0006d (gen8_11_0_gpu_registers) */
#define VENICE_DIAG_RBBM_58F               (1u << 1) /* 0x0058f (gen8_11_0_gpu_slice_registers, read under HOST_ALL) */
#define VENICE_DIAG_RBBM_84X               (1u << 2) /* 0x00840, 0x00841 (gen8_11_0_cp_cp_pipe_none_registers) */
#define VENICE_DIAG_RBBM_ALL_MASK          0x7u
#define VENICE_DIAG_CP_NONE                (1u << 0) /* 0x00806..0x00809, 0x00820..0x00824, 0x008c0, 0x008cb under HOST_ALL */
#define VENICE_DIAG_CP_BR_ALL              (1u << 1) /* 0x008b7, 0x008b9, 0x008f1 under HOST_ALL (0x70000) */
#define VENICE_DIAG_CP_BR_P0               (1u << 2) /* 0x008b7, 0x008b9, 0x008f1 under HOST_ALL|PIPE0 (0x71000) */
#define VENICE_DIAG_CP_BR_GMU              (1u << 3) /* 0x008b7, 0x008b9, 0x0084f, 0x008f1 under exact GMU aperture 0x1000 */
#define VENICE_DIAG_CP_ALL_MASK            0xfu

#define VENICE_AOSS_QMP_PHYS               UINT64_C(0x0c300000) /* dt: aoss_qmp: power-controller@c300000 */
#define VENICE_AOSS_QMP_SIZE               0x400u
#define VENICE_IPCC_PHYS                   UINT64_C(0x01106000) /* dt: ipcc (phandle 0x230, mboxes = <0x230 0 0>) */
#define VENICE_IPCC_SIZE                   0x1000u

#define VENICE_PTE_TABLE                   3ULL
#define VENICE_PTE_PAGE                    3ULL
#define VENICE_PTE_ATTR_WB                 (1ULL << 2) /* MAIR0[15:8] = 0xff Normal WBWA */
#define VENICE_PTE_SHARED                  (2ULL << 8)
#define VENICE_PTE_INNER_SHARED            (3ULL << 8)
#define VENICE_PTE_ACCESSED                (1ULL << 10)
#define VENICE_PTE_NOT_GLOBAL              (1ULL << 11)
#define VENICE_PTE_ADDR_MASK               UINT64_C(0x0000fffffffff000)
#define VENICE_PTE_GMU                     (VENICE_PTE_SHARED | VENICE_PTE_ACCESSED | VENICE_PTE_NOT_GLOBAL)
#define VENICE_PTE_CORE_WB                 (VENICE_PTE_ATTR_WB | VENICE_PTE_INNER_SHARED | VENICE_PTE_ACCESSED)

#define VENICE_MAX_GMU_BLOCKS              32u
#define VENICE_MAX_SMMU_TABLES             2048u /* ~4 GiB mapped VA capacity (v112; was 512u) */
#define VENICE_SMMU_PT_ACTIVE              0u
#define VENICE_SMMU_PT_PENDING             1u /* unlinked from L2; awaiting TLBIASID+TLBSYNC */
#define VENICE_SMMU_PT_FREE                2u /* TLBI completed; zeroed and reusable */
#define VENICE_SMMU_PT_QUARANTINED         3u /* TLBSYNC timed out or sec_pt return failed */
#define VENICE_SMMU_ALLOC_FAIL_TL_MAX      32u

struct venice_qfprom_range {
	uint32_t start;
	uint32_t end;
};

/* Exact keepout table from nvmem_qfprom.ko:pebble_qfprom_keepout (23 entries). */
static inline bool
venice_qfprom_is_safe_offset(uint32_t off)
{
	static const struct venice_qfprom_range keepouts[] = {
		{ 0x0020u, 0x0024u }, { 0x0028u, 0x0030u }, { 0x0034u, 0x0040u },
		{ 0x0058u, 0x0060u }, { 0x0068u, 0x0070u }, { 0x0090u, 0x0100u },
		{ 0x0150u, 0x0200u }, { 0x0238u, 0x0300u }, { 0x0330u, 0x0400u },
		{ 0x04a0u, 0x04f0u }, { 0x0538u, 0x0560u }, { 0x05b0u, 0x0600u },
		{ 0x0608u, 0x0610u }, { 0x0618u, 0x0630u }, { 0x0638u, 0x0700u },
		{ 0x0738u, 0x073cu }, { 0x074cu, 0x0770u }, { 0x0900u, 0x0948u },
		{ 0x0950u, 0x0958u }, { 0x0bf0u, 0x0cf0u }, { 0x0e10u, 0x0e90u },
		{ 0x0ed0u, 0x0ee0u }, { 0x0f08u, 0x1000u },
	};
	if ((off & 3u) != 0u || off + 4u > VENICE_QFPROM_SIZE) {
		return false;
	}
	for (size_t i = 0; i < sizeof(keepouts) / sizeof(keepouts[0]); i++) {
		if (off + 4u > keepouts[i].start && off < keepouts[i].end) {
			return false;
		}
	}
	return true;
}

typedef uintptr_t (*venice_adreno_map_fn_t)(void *ctx, uint64_t phys, uint32_t size, bool write_combined);
typedef void (*venice_adreno_unmap_fn_t)(void *ctx, uintptr_t va, uint32_t size);
typedef uint32_t (*venice_adreno_rd32_fn_t)(void *ctx, uintptr_t va);
typedef void (*venice_adreno_wr32_fn_t)(void *ctx, uintptr_t va, uint32_t val);
typedef void (*venice_adreno_delay_us_fn_t)(void *ctx, uint32_t us);
typedef uint64_t (*venice_adreno_now_ns_fn_t)(void *ctx);
typedef uint32_t (*venice_adreno_cmddb_fn_t)(void *ctx, uintptr_t cmd_db_va, uint32_t size,
    const char *name, uint16_t *levels, unsigned max_levels, unsigned *count_out);
typedef uint32_t (*venice_adreno_cmddb_bcm_fn_t)(void *ctx, uintptr_t cmd_db_va, uint32_t size,
    const char *name, uint32_t *unit_out, uint16_t *width_out, uint8_t *vcd_out);
typedef void (*venice_adreno_log_fn_t)(void *ctx, const char *line);
typedef int32_t (*venice_adreno_scm_fn_t)(void *ctx, uint64_t function, uint64_t arguments,
    uint64_t first, uint64_t second, uint64_t third, uint64_t *answer);
typedef int32_t (*venice_adreno_scm_ext_fn_t)(void *ctx, uint64_t function, uint64_t arguments,
    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *answer);
typedef const uint8_t *(*venice_adreno_img_fn_t)(void *ctx, const char *dir, const char *name,
    uint64_t *size_out);
typedef uintptr_t (*venice_adreno_alloc_fn_t)(void *ctx, uint32_t size);
typedef void (*venice_adreno_free_fn_t)(void *ctx, uintptr_t va, uint32_t size);
typedef uint64_t (*venice_adreno_kvtophys_fn_t)(void *ctx, uintptr_t va);
typedef uint32_t (*venice_adreno_read_phys_u32_fn_t)(void *ctx, uint64_t phys);
typedef void (*venice_adreno_flush_fn_t)(void *ctx, uintptr_t va, uint32_t size);
typedef int32_t (*venice_adreno_rpmh_arc_fn_t)(void *ctx, uint32_t addr, uint32_t hlvl, bool leaving);
typedef int32_t (*venice_adreno_aop_acd_fn_t)(void *ctx, bool enable, bool leaving);

struct venice_adreno_probe_ops {
	void *ctx;
	venice_adreno_map_fn_t map;
	venice_adreno_map_fn_t map_unmappable;
	venice_adreno_unmap_fn_t unmap;
	venice_adreno_rd32_fn_t rd32;
	venice_adreno_wr32_fn_t wr32;
	venice_adreno_delay_us_fn_t delay_us;
	/* Non-null only in the explicit step-17 adreno_p2s=1 diagnostic. */
	venice_adreno_delay_us_fn_t p2s_spin_us;
	venice_adreno_now_ns_fn_t now_ns;
	venice_adreno_cmddb_fn_t cmd_db_levels;
	venice_adreno_cmddb_bcm_fn_t cmd_db_bcm;
	venice_adreno_log_fn_t log;
	venice_adreno_scm_fn_t scm_call;
	venice_adreno_scm_ext_fn_t scm_call_ext;
	venice_adreno_img_fn_t image_file;
	venice_adreno_alloc_fn_t alloc_mem;
	venice_adreno_free_fn_t free_mem;
	venice_adreno_kvtophys_fn_t kvtophys;
	venice_adreno_flush_fn_t cache_flush;
	venice_adreno_rpmh_arc_fn_t rpmh_arc_vote;
	venice_adreno_aop_acd_fn_t aop_acd;
	uint32_t feature_flags; /* VENICE_ADRENO_F_*; 0 = v8 safe baseline */
	uint32_t dpm_clk_off_mask; /* VENICE_DPMCLK_*: 1 = do not SW-enable (v28) */
	uint32_t hfi_skip_mask; /* VENICE_HFI_SKIP_*: 1 = do not send group (v28) */
	uint32_t gx_poke_mask; /* VENICE_GXPOKE_*: opt-in AP writes to gx_clkctl once GX is on (v30) */
	uint32_t diag_rbbm_mask; /* VENICE_DIAG_RBBM_*: opt-in step=18 RBBM status reads (v42; 0 = v40 parity) */
	uint32_t diag_cp_mask; /* VENICE_DIAG_CP_*: opt-in step=18 CP status reads (v42; 0 = v40 parity) */
	uint32_t aqe_no_skip4; /* adreno_aqe_skip4=0 (v44): keep raw 4B header on AQE even when SQE skips 4B */
	uint32_t cdc_flush_ms; /* adreno_cdc_flush_ms=N (v44): emit + wait N ms (<=500) at key step=16..18/teardown markers */
	bool late_vote;   /* adreno_late_vote=1: send HFI 30 only after CP completion */
	bool mmu_first; /* adreno_mmu_first: prepare CB0 before OOB in HWSCHED mode */
	bool cp_page;  /* adreno_cp_page: dedicated 4 KiB powerup_register_list */
	bool hfi_ring; /* adreno_hfi_ring: firmware owns the HWSCHED ring registers */
	bool gx_release; /* adreno_gx_release=1: return our CBCR70 vote once GMU is idle */
	bool orderly_off; /* adreno_orderly_off=1: preserve CB0 through GMU shutdown */
	uint32_t skip_cp_poll; /* adreno_skip_cp_poll=1 (v45): skip 0x23b0c bit 23 poll after CP_INIT ACK */
	uint32_t pipe12_prot; /* adreno_pipe12_prot=1 (v45): write 0x0084e=0xffff000b on PIPE1 & PIPE2 (gen8_start parity) */
	bool skip_submit; /* adreno_skip_submit=1 (v83): run ZAP + exit-trust + teardown without ringing doorbell 0x20 */
	bool nop_ib; /* adreno_nop_ib=1 (v84): fill IB with 5x CP_NOP to bisect IB execution vs rb[3] */
	uint32_t dcvs_level; /* adreno_dcvs_level=N (v87): 0=off; 1..26 boot OPP (default 20 = 1025 MHz) */
	uint32_t dcvs_mode;  /* adreno_dcvs_mode=0|1 (fastsubmit-v4): 1=full GMU DCVS OPP 4..26, 0=static legacy */
	uint32_t dcvs_min_opp; /* adreno_dcvs_min=N: idle floor OPP (default 4 = 222 MHz) */
	uint32_t dcvs_max_opp; /* adreno_dcvs_max=N: peak boost OPP (default 26 = 1450 MHz) */
	uint32_t dcvs_therm;   /* adreno_dcvs_therm=0|1: TSENS thermal cap guard (default 1) */
	uint32_t ubwc_cfg;     /* adreno_ubwc=0|1 (fastsubmit-v4): 0=off, 1=readback audit only (RT gated off) */
	bool dump_ib; /* adreno_dump_ib=1 (v88): 1-shot DRAM dump of first userspace submit ib0 */
	uint32_t log_all; /* adreno_log_all=1 (v97): disable per-frame v87_submit/hfi_f2h_skip throttling */
	uint32_t smmu_wb_mode; /* adreno_smmu_wb=0|1|2 (v110): 0=NC rollback, 1=legacy all-WB, 2=IO-coherent WB for non-scanout BOs */
	uint32_t fence_irq; /* adreno_fence_irq=0|1 (v110): attach GIC ESPI #368 (INTID 4464) for GMU2HOST wakeup */
	uint32_t fast_submit; /* gpu_fast_submit=0|1 (fastsubmit-v1): 1=fast submit/SMMU/WB/HFI path, 0=exact v112 fallback */
	venice_adreno_flush_fn_t cache_flush_nobarrier; /* optional dc civac without trailing dsb sy */
	venice_adreno_flush_fn_t cache_clean_nobarrier; /* optional dc cvac without trailing dsb sy */
	void (*cache_barrier)(void *ctx);               /* optional single dsb sy barrier */
	venice_adreno_read_phys_u32_fn_t read_phys_u32;
	void (*on_hfi_drained)(void *ctx);              /* reset GMU IRQ streak / unmask INTID 4464 after HFI drain */
};

static inline void
venice_cache_flush_nb(const struct venice_adreno_probe_ops *ops, uintptr_t va, uint32_t size)
{
	if (ops == NULL || size == 0u) {
		return;
	}
	if (ops->cache_flush_nobarrier != NULL) {
		ops->cache_flush_nobarrier(ops->ctx, va, size);
	} else if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, va, size);
	}
}

static inline void
venice_cache_clean_nb(const struct venice_adreno_probe_ops *ops, uintptr_t va, uint32_t size)
{
	if (ops == NULL || size == 0u) {
		return;
	}
	if (ops->cache_clean_nobarrier != NULL) {
		ops->cache_clean_nobarrier(ops->ctx, va, size);
	} else if (ops->cache_flush_nobarrier != NULL) {
		ops->cache_flush_nobarrier(ops->ctx, va, size);
	} else if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, va, size);
	}
}

static inline void
venice_cache_sync(const struct venice_adreno_probe_ops *ops)
{
	if (ops != NULL && ops->cache_barrier != NULL) {
		ops->cache_barrier(ops->ctx);
	}
}

static inline bool
venice_p2s_allowed(const struct venice_adreno_probe_ops *ops, uint32_t step,
    uint32_t skip_mask, bool keep)
{
	/* Match the board configuration recorded by the step-17 reference.
	 * In particular do not combine with GEN8_EXTRA, AQE1 or direct RB0. */
	return ops && ops->p2s_spin_us && step == 17u && !skip_mask && !keep &&
	    ops->feature_flags == 0x020537efu && ops->dpm_clk_off_mask == VENICE_DPMCLK_V28_DEFAULT_OFF &&
	    ops->gx_poke_mask == VENICE_GXPOKE_CBCR70 && ops->hfi_ring && ops->mmu_first &&
	    ops->orderly_off && ops->late_vote && ops->gx_release &&
	    !ops->hfi_skip_mask && !ops->pipe12_prot && !ops->aqe_no_skip4 &&
	    !ops->skip_cp_poll && !ops->diag_cp_mask && !ops->diag_rbbm_mask;
}

struct venice_hfi_mem_alloc {
	bool valid;
	bool is_secure;
	uint32_t mem_type;
	uint32_t request_bytes, align, version;
	uint32_t id;
	uint32_t flags;
	uint32_t size;
	uint32_t gmu_va;
	uint64_t gpu_va;
	uintptr_t host_va;
};

struct venice_gmu_block {
	uint32_t gmu_va;
	uint32_t size;
	uintptr_t host_va;
};

struct venice_smmu_table {
	uintptr_t host_va;
	uint64_t phys;
	bool assigned_sec_pt;
	bool quarantined;
	uint8_t pt_state;    /* VENICE_SMMU_PT_* (0 = ACTIVE, zero-init safe) */
	uint8_t pt_level;    /* 0 = legacy/untracked, 1 = L1, 2 = L2, 3 = L3 */
	uint16_t next_plus1; /* intrusive pending/free list: 0 = end, else idx + 1 */
	union {
		uint16_t reserved;
		struct {
			uint8_t dirty_lo_line;  /* first dirty 64B cache line [0..63] */
			uint8_t dirty_hi_plus1; /* 0 = clean; 1..64 = exclusive end 64B line */
		};
	};
};

_Static_assert(sizeof(struct venice_smmu_table) == 24u, "venice_smmu_table must remain 24 bytes");
_Static_assert(VENICE_MAX_SMMU_TABLES <= 65534u, "VENICE_MAX_SMMU_TABLES must fit uint16_t next_plus1");

struct venice_smmu_space {
	bool is_secure;
	uint32_t table_count;
	uint32_t active_l3_count;
	uint32_t free_table_count;
	uint32_t free_head_plus1;
	uint32_t pending_head_plus1;
	uint32_t reclaim_total;
	uint32_t reuse_total;
	uint32_t alloc_fail_count;
	uint32_t alloc_fail_logged;
	uint32_t dirty_table_count;
	uint32_t dirty_pad;
	uint64_t dirty_bmap[VENICE_MAX_SMMU_TABLES / 64u];
	uint64_t pt_map_gen;
	uint64_t pt_tlbi_gen;
	uint64_t tlbi_synced_gen;
	uint64_t last_l2_phys;
	uint64_t last_l3_phys;
	uint32_t last_l2_idx;
	uint32_t last_l3_idx;
	uint16_t pt_cache_idx[64]; /* fastsubmit-v4: O(1) phys->table_idx cache (0 = empty, else idx+1) */
	struct venice_smmu_table tables[VENICE_MAX_SMMU_TABLES];
};

#ifndef VENICE_SMMU_V68_TYPES_DEFINED
#define VENICE_SMMU_V68_TYPES_DEFINED
#define VENICE_SMMU_AUDIT_SMRS              24u
#define VENICE_SMMU_AUDIT_CBS               21u
#define VENICE_TYPE5_REC_COUNT              4u

struct venice_type5_record {
	bool allocated;
	bool assigned_cp_pixel;
	bool mapped;
	bool quarantined;
	uint32_t rel_offset;
	uint32_t size;
	uint64_t gpu_va;
	uintptr_t host_va;
	uint32_t region_count;
};

struct venice_type5_state {
	bool valid;
	bool reserved;
	uint64_t gpu_va_base;
	uint32_t span;
	uint32_t flags;
	uint32_t id;
	uint32_t version;
	uint32_t align;
	struct venice_type5_record rec[VENICE_TYPE5_REC_COUNT];
};

struct venice_smmu_audit_report {
	bool audited;
	uint32_t num_smrs;
	uint32_t num_cbs;
	uint32_t smr[VENICE_SMMU_AUDIT_SMRS];
	uint32_t s2cr[VENICE_SMMU_AUDIT_SMRS];
	uint32_t cbar[VENICE_SMMU_AUDIT_CBS];
	uint32_t cba2r[VENICE_SMMU_AUDIT_CBS];
	bool prebound_sid[6];
	uint32_t prebound_cb[6];
	uint32_t prebound_smr[6];
	uint32_t lpac_ctx;
	uint32_t lpac_match;
	uint32_t sec_ctx;
	uint32_t sec_match;
	bool sec_el2_prebound;
};
#endif /* VENICE_SMMU_V68_TYPES_DEFINED */

struct venice_gmu_fw_block {
	uint32_t addr;
	uint32_t size;
	uint32_t type;
	uint32_t value;
};

struct venice_zap_info {
	uint32_t phnum;
	uint32_t mdt_size;
	uint32_t hash_off;
	uint32_t hash_size;
	uint32_t load_off;
	uint32_t load_filesz;
	uint32_t load_paddr;
	uint32_t load_size;
	uint32_t load_mem_size;
};

struct venice_adreno_state {
	bool active;
	bool keep;
	bool aop_acd_sent;
	bool cx_ours;
	bool cx_on;
	bool mxg_ours;
	bool mxg_on;
	bool gmxc_voted;
	uint32_t gmxc_addr;
	uint32_t gmxc_hlvl;
	bool pll0_ours;
	bool pll0_locked;
	bool gmu_rcgr_ours;
	bool gcc_cfg_ahb_ours;
	bool gcc_gemnoc_ours;
	bool gcc_snoc_ours;
	bool gcc_smmu_vote_ours;
	bool gmu_space_is_on;
	bool gmu_fw_loaded;
	bool rsc_was_asleep;
	bool rsc_awake;
	bool gmu_runs;
	bool hfi_started;
	bool oob_requested;
	bool oob_gx_held;
	bool oob_cleared_post_cp;
	bool gx_on;
	bool core_space_is_on;
	bool core_ucode_loaded;
	bool cp_runs;
	uint32_t gcc_pll_vote_mask;
	uint32_t gpucc_clks_ours;
	uint32_t probe_aon_ours_mask;
	uint32_t gmu_rcgr_orig_cmd;
	uint32_t gmu_rcgr_orig_cfg;
	uint32_t pll0_orig_mode;
	uint32_t pll0_orig_opmode;
	uint32_t pll0_orig_l;
	uint32_t pll0_orig_alpha;
	uint32_t pll0_orig_user_ctl;
	uint32_t pll0_orig_user_ctl_u;
	uint32_t pll0_orig_cfg_ctl;
	uint32_t pll0_orig_cfg_ctl_u;
	uint32_t pll0_orig_cfg_ctl_u1;
	uint32_t smmu_page;
	uint32_t smmu_pages;
	uintptr_t gcc_va;
	uintptr_t gpucc_va;
	uintptr_t gpu_va;
	uintptr_t gx_clkctl_va;
	uintptr_t cx_misc_va;
	uintptr_t gmu_va;
	uintptr_t rscc_va;
	uintptr_t smmu_va;
	uintptr_t qtb_va;
	uintptr_t spel_va;

	/* Step 12 Zap MDT metadata page (kept pinned until TZ PAS shutdown/teardown) */
	uint32_t feature_flags;
	uint32_t dpm_clk_off_mask;
	uint32_t hfi_skip_mask;
	uint32_t gx_poke_mask;
	uint32_t last_ack[8]; /* v30: dwords of the most recent matching HFI ack packet */
	uint32_t last_ack_n;
	uint32_t hidden_ack_logged;
	bool warmboot_supported;
	uint32_t warmboot_active; /* zero or phase + 1, set after acknowledged SET */
	uint32_t warmboot_idx[2]; /* owned by gmu_blocks, never a CB0 or host address */
	bool gx_poke_cbcr70_ours;
	uint32_t gx_poke_cbcr70_orig;
	uint32_t perfcnt_put_count;
	bool zap_loaded;
	bool zap_authed;
	uintptr_t zap_meta_va;
	uint32_t zap_meta_alloc_size;

	/* Step 13/15 TrustZone qcom_scm_kgsl_init_regs + saved SMMU register state for teardown restore */
	bool kgsl_init_regs_done;
	struct {
		bool valid;
		uint32_t ctx;
		uint32_t match;
		uint32_t smr;
		uint32_t s2cr;
		uint32_t cbar;
		uint32_t cba2r;
		uint32_t cb_sctlr;
		uint32_t cb_actlr;
		uint32_t cb_tcr;
		uint32_t cb_tcr2;
		uint32_t cb_mair0;
		uint32_t cb_mair1;
		uint32_t cb_ttbr0_lo;
		uint32_t cb_ttbr0_hi;
	} saved_smmu[2];

	/* Step 13-16 GMU SMMU tables & backing buffers */
	uint32_t gmu_block_count;
	struct venice_gmu_block gmu_blocks[VENICE_MAX_GMU_BLOCKS];
	uint32_t gmu_dyn_next_va;
	uint64_t core_dyn_next_va;
	uint32_t hfi_mem_alloc_count;
	struct venice_hfi_mem_alloc hfi_mem_allocs[VENICE_MAX_HFI_MEM_ALLOCS];
	uint32_t perfcnt_alloc_count;
	struct {
		uint16_t group_id;
		uint16_t countable;
		uint32_t lo_off;
		uint32_t hi_off;
	} perfcnt_allocs[32];
	uint32_t hfi_block_idx;
	uint32_t log_block_idx;
	uint32_t vrb_block_idx;
	uint32_t ctx_block_idx;
	uint32_t trace_block_idx;
	bool hfi_broken; /* latched until the next fresh probe */
	bool teardown_started; /* claim before any callbacks or release */
	bool dma_retained; /* no reuse when firmware stop cannot be established */
	bool slumber_sent;
	bool slumber_ack;
	bool slumber_idle;
	bool slumber_gx_off;
	bool hfi_gpu_fault_seen;
	uint32_t hfi_seq;
	struct venice_smmu_space gmu_smmu;
	const uint8_t *gmu_fw;
	uint64_t gmu_fw_size;
	uint32_t gmu_core_ver;
	uint32_t gmu_pwr_ver;
	uint32_t gmu_hfi_ver;

	/* Step 17-18 3D Core CB0 SMMU tables & buffers */
	struct venice_smmu_space core_smmu;
	uintptr_t sqe_va;
	uint32_t sqe_alloc_size;
	uint32_t sqe_size;
	uintptr_t aqe_va;
	uint32_t aqe_alloc_size;
	uint32_t aqe_size;
	uintptr_t pwrup_va;
	uint32_t pwrup_alloc_size;
	uintptr_t rb_va;
	uint32_t rb_alloc_size;
	uintptr_t scratch_va;
	uint32_t scratch_alloc_size;
	uint32_t rb_wptr;
	uintptr_t v70_ctxq_va;
	uintptr_t v70_memstore_va;
	uintptr_t v70_ib_va;
	/* v86: live HWSCHED context state retained when keep=1 for HakiosGPU/BoardGPU */
	bool hwsched_ctx_live;
	uint64_t hwsched_ctxq_gmu;
	uint64_t hwsched_ms_gmu;
	uint64_t hwsched_ms_gpu;
	uint64_t hwsched_ib_gpu;
	uint32_t hwsched_ctxq_wptr;
	uint32_t hwsched_last_ts;
	uint32_t hwsched_retired_ts;
	uint32_t v109_dbgq_drains, v109_dbgq_peak, v109_dbgq_err_logged; /* v109: HFI queue[2] drain stats */
	uint32_t smmu_wb_mode; /* v110: mirrors ops->smmu_wb_mode (0=NC, 1=all-WB, 2=BO-only WB) */
	uint32_t fence_irq_en; /* v110: mirrors ops->fence_irq (0|1) */
	bool fast_submit; /* fastsubmit-v1: mirrors ops->fast_submit != 0 */
	uint32_t hwsched_ctxq_rptr_cached; /* fastsubmit-v1: cached ctxq read_index modulo queue_size */
	uint32_t ts_retire_f2h_count;      /* fastsubmit-v1: decoded HFI_F2H_MSG_TS_RETIRE (id=133) packets */
	volatile uint32_t hfi_drain_busy;  /* fastsubmit-v4: serializes msgq/dbgq drain across submit & gpuWaitUnlocked */
	volatile uint32_t hfi_cmd_busy;    /* fastsubmit-v4: serializes HFI cmdq send_and_ack with DCVS thread */
	uint32_t dcvs_mode;                /* fastsubmit-v4: mirrors ops->dcvs_mode */
	uint32_t dcvs_min_opp;             /* fastsubmit-v4: min OPP programmed via SET_VALUE(105) */
	uint32_t dcvs_max_opp;             /* fastsubmit-v4: max OPP programmed via SET_VALUE(104) */
	uint32_t dcvs_therm_cap_opp;       /* fastsubmit-v4: last thermal ceiling sent via SET_VALUE(104) */
	volatile uint32_t dcvs_paused;     /* fastsubmit-v4: pause HFI DCVS during GX slumber/quiesce (v3 merge hook) */
	volatile uint32_t gx_sleeping;     /* fastsubmit-v6: mirrors bridge->gx_sleeping for post-hfi_cmd_busy recheck */
	volatile uint32_t dcvs_runtime_failed; /* fastsubmit-v4: latch off dynamic HFI DCVS on first NACK/timeout */
	uint32_t ubwc_cfg;                 /* fastsubmit-v4: mirrors ops->ubwc_cfg (RT remains gated off) */
	uint64_t hfi_fast_drains;
	uint64_t hfi_fast_empty_skips;
	uint32_t gpu_slice_mask;
	uint32_t gpu_slice_count;
	bool fault_dump_done;
	bool ib0_dump_done;
	bool pre_dump_done;
	bool dst_dump_done;
	bool cs_dump_done;
	bool gfx_dump_done;
	uint64_t ib0_dst_va;
	uint64_t gfx_dst_va;
	uint32_t msg9b_count;
	uint32_t msg9b_last_hdr;
	uint32_t msg9b_last_w[3];
	uint32_t current_opp;
	uint32_t clock_set_count;
	uint32_t f2h_skip_count;
	uint64_t current_core_hz;
	uint64_t last_ib0_va;
	uint32_t last_ib0_dw;
	uint32_t last_ib_ts;
#define VENICE_RECENT_IB_SLOTS 16u
	struct venice_recent_ib {
		uint64_t va;
		uint32_t dw;
		uint32_t ts;
	} recent_ib[VENICE_RECENT_IB_SLOTS];
	uint32_t recent_ib_idx;

	/* v68: 4-stream SMMU (CB2 LPAC SID 1, CB3 secure SID 2), SCM apertures & Type 5 state */
	uint32_t lpac_ctx;
	uint32_t lpac_match;
	uint32_t sec_ctx;
	uint32_t sec_match;
	bool lpac_space_is_on;
	bool sec_space_is_on;
	int32_t aperture_user_rc;
	int32_t aperture_lpac_rc;
	uint64_t sec_dyn_next_va;
	uint32_t sec_quarantined_count;
	struct venice_smmu_space lpac_smmu;
	struct venice_smmu_space sec_smmu;
	struct venice_smmu_audit_report smmu_audit;
	struct venice_type5_state type5;
};

struct venice_adreno_probe_summary {
	uint32_t steps_completed;
	uint32_t failed_step;
	bool aop_acd_sent;
	bool gpucc_clock_on;
	bool gpucc_read_executed;
	bool cx_powered_on;
	bool mxg_powered_on;
	bool gmxc_voted;
	uint32_t gmxc_hlvl;
	uint32_t mxg_cfg_gdscr;
	bool pll0_locked;
	bool cx_misc_read_executed;
	bool gmu_read_executed;
	bool cx_dbgc_read_executed;
	bool rscc_read_executed;
	bool smmu_read_executed;
	bool qtb_read_executed;
	bool smmu_cb0_read_executed;
	bool gmu_tcm_selftest_passed;
	bool tz_call_available;
	bool tz_pas_gpu_supported;
	bool tz_init_regs_ok;
	bool zap_meta_valid;
	bool zap_tz_init_ok;
	bool gmu_smmu_configured;
	bool gmu_fw_loaded;
	bool gmu_started_out_of_reset;
	bool hfi_started;
	bool gx_powered_on;
	bool core_cb0_configured;
	bool cp_ucode_loaded;
	bool dcvs_ack;
	bool hwsched_cp_idle; /* CP_INIT only. Direct RB0 owns rb_selftest_passed. */
	bool rb_selftest_passed;
	bool torn_down;
	uint32_t qfprom_reads;
	uint32_t rpmh_rails_found;
	uint32_t xo_hz;
	uint32_t ahb_hz;
	uint32_t gmu_hz;
	uint32_t hub_aon_hz;
	uint32_t hub_cx_int_hz;
	uint32_t memnoc_gfx_hz;
	uint32_t pll0_mode;
	uint32_t gmu_rcgr_cmd;
	uint32_t gmu_rcgr_cfg;
	uint32_t aon_counter_hz;
	uint32_t smmu_matches;
	uint32_t smmu_contexts;
	uint32_t smmu_page;
	uint32_t smmu_pages;
	uint32_t zap_mdt_size;
	uint32_t gmu_core_ver;
	uint32_t gmu_ddr_blocks_mapped;
	uint32_t gmu_tcm_words_written;
	uint32_t gmu_fw_init_result;
	uint32_t hfi_ver;
	uint32_t hfi_msgs_sent;
	uint32_t hfi_acks_recv;
	uint32_t gx_gdscr;
	uint32_t cx_misc_gx;
	uint32_t sqe_fw_bytes;
	uint32_t aqe_fw_bytes;
	uint32_t rb_rptr;
	uint32_t rb_wptr;
	uint32_t scratch_word;
};

/* HFI queue table layout inside VENICE_GMU_HFI_VA */
struct venice_hfi_queue {
	uint32_t status, start, type, words, message_words, unused[5], read, write;
};

struct venice_hfi_table {
	uint32_t version, words, first_queue, queue_words, queues, active_queues;
	struct venice_hfi_queue queue[17];
};

/* Only the bounded step-17 profile is reachable from the v67 target.
 * Do not forward the bring-up dumps or addresses over the device console. */
static inline void
venice_adreno_emit_line(const struct venice_adreno_probe_ops *ops, const char *line)
{
	if (!ops || !ops->log || !line) return;
	if (!ops->p2s_spin_us) {
		ops->log(ops->ctx, line);
		return;
	}
	static const char *const allowed[] = {
		"VENICE-ADRENO: hfi_alloc_format ver=",
		"VENICE-ADRENO: hfi_alloc_denied reason=",
		"VENICE-ADRENO: step=16 lpac_request=",
		"VENICE-ADRENO: step=17 audit ",
		"VENICE-ADRENO: step=17 pre_oob_cb0=",
		"VENICE-ADRENO: step=17 hwcg_p2s=",
		"VENICE-ADRENO: step=17 post_s17",
		"VENICE-ADRENO: teardown msg33 ",
		"VENICE-ADRENO: teardown gx_last ",
		"VENICE-ADRENO: teardown dma_plan=",
		"VENICE-ADRENO: teardown dma_retained=",
		"VENICE-ADRENO: step=8 smmu_audit ",
		"VENICE-ADRENO: step=8 audit_",
		"VENICE-ADRENO: step=8 smmu_assign ",
		"VENICE-ADRENO: scm set_smmu_",
		"VENICE-ADRENO: hfi_alloc_type5 ",
		"VENICE-ADRENO: quarantine ",
		"VENICE-ADRENO: smmu_fault ",
		"VENICE-ADRENO: sec_pt ",
		"VENICE-ADRENO: v69 ",
		"VENICE-ADRENO: v70 ",
		"VENICE-ADRENO: v71 ",
		"VENICE-ADRENO: v72 ",
		"VENICE-ADRENO: v73 ",
		"VENICE-ADRENO: v74 ",
		"VENICE-ADRENO: v75 ",
		"VENICE-ADRENO: v76 ",
		"VENICE-ADRENO: v77 ",
		"VENICE-ADRENO: v86 ",
		"VENICE-ADRENO: step=18 v70_",
		"VENICE-ADRENO: step=18 v71_",
		"VENICE-ADRENO: step=18 v72_",
		"VENICE-ADRENO: step=18 v73_",
		"VENICE-ADRENO: step=18 v74_",
		"VENICE-ADRENO: step=18 v75_",
		"VENICE-ADRENO: step=18 v76_",
		"VENICE-ADRENO: step=18 v77_",
		"VENICE-ADRENO: step=18 v78_",
		"VENICE-ADRENO: step=18 v102_",
		"VENICE-ADRENO: teardown v102_",
	};
	for (size_t i = 0; i < sizeof(allowed)/sizeof(allowed[0]); i++) {
		if (!strncmp(line, allowed[i], strlen(allowed[i]))) {
			ops->log(ops->ctx, line);
			return;
		}
	}
	const char *why = line;
	while (*why && strncmp(why, " fail=", 6u)) ++why;
	if (*why) {
		char msg[96] = "VENICE-ADRENO: diagnostic failure=";
		size_t used = strlen(msg);
		why += 6;
		while (used + 2u < sizeof(msg) && ((*why >= 'a' && *why <= 'z') ||
		    (*why >= '0' && *why <= '9') || *why == '_')) msg[used++] = *why++;
		msg[used++] = '\n';
		msg[used] = 0;
		ops->log(ops->ctx, msg);
	}
}

static inline void
venice_adreno_wait_us(const struct venice_adreno_probe_ops *ops, uint32_t us)
{
	if (ops != NULL && ops->delay_us != NULL) {
		ops->delay_us(ops->ctx, us);
	}
}

static inline bool
venice_adreno_wait_bits(const struct venice_adreno_probe_ops *ops, uintptr_t reg_va,
    uint32_t mask, uint32_t want, uint32_t iters, uint32_t step_us)
{
	for (uint32_t i = 0; i < iters; i++) {
		if ((ops->rd32(ops->ctx, reg_va) & mask) == want) {
			return true;
		}
		venice_adreno_wait_us(ops, step_us);
	}
	return (ops->rd32(ops->ctx, reg_va) & mask) == want;
}

static inline bool
venice_adreno_cx_is_on(const struct venice_adreno_probe_ops *ops, uintptr_t gpucc_va)
{
	uint32_t gdscr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_GDSCR);
	uint32_t hw = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_HW_CTRL_CFG1_GDSR);
	return ((gdscr | hw) & VENICE_GDSC_PWR_ON) != 0u;
}

static inline bool
venice_adreno_mxg_is_on(const struct venice_adreno_probe_ops *ops, uintptr_t gpucc_va)
{
	return (ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_CFG_GDSCR) & VENICE_MXG_GFSM_PWR_ON) != 0u;
}

static inline bool
venice_adreno_mxg_is_off(const struct venice_adreno_probe_ops *ops, uintptr_t gpucc_va)
{
	return (ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_CFG_GDSCR) & VENICE_MXG_GFSM_PWR_OFF) != 0u;
}

static inline bool
venice_adreno_cbcr_hw_or_unhalted(uint32_t val)
{
	return (val & VENICE_CBCR_CLK_OFF) == 0u || (val & VENICE_CBCR_HW_CTL) != 0u;
}

static inline bool
venice_adreno_cbcr_aon_running(uint32_t val)
{
	return (val & VENICE_CBCR_CLK_OFF) == 0u || (val & VENICE_CBCR_ENABLE) != 0u;
}

static const uint32_t venice_gpucc_probe_aon_regs[8] = {
	0x93a4u, 0x9704u, 0x90e4u, 0x9008u,
	0x8060u, 0x93e8u, 0x9004u, VENICE_GPUCC_CXO_CLK_AON,
};

static inline bool
venice_gpucc_switch_gmu_rcgr(const struct venice_adreno_probe_ops *ops,
    uintptr_t gpucc_va, uint32_t cfg_val, uint32_t extra_cmd)
{
	uint32_t cmd = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_RCGR);
	cmd |= VENICE_RCGR_CMD_ROOT_EN | extra_cmd;
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_RCGR, cmd);
	venice_adreno_wait_us(ops, 2u);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_CFG_RCGR, cfg_val);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_RCGR, cmd | VENICE_RCGR_CMD_UPDATE);
	return venice_adreno_wait_bits(ops, gpucc_va + VENICE_GPUCC_GMU_RCGR,
	    VENICE_RCGR_CMD_UPDATE, 0u, 500u, 10u);
}

static inline bool
venice_gpucc_enable_pll0(const struct venice_adreno_probe_ops *ops,
    uintptr_t gpucc_va, struct venice_adreno_state *st)
{
	uint32_t mode = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_MODE);
	uint32_t opmode = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_OPMODE);

	if ((mode & (VENICE_PLL_OUTCTRL | VENICE_PLL_LOCK_DET)) ==
	    (VENICE_PLL_OUTCTRL | VENICE_PLL_LOCK_DET) &&
	    (opmode & VENICE_PLL_OPMODE_RUN) != 0u) {
		st->pll0_ours = false;
		st->pll0_locked = true;
		return true;
	}

	st->pll0_orig_mode = mode;
	st->pll0_orig_opmode = opmode;
	st->pll0_orig_l = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_L);
	st->pll0_orig_alpha = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_ALPHA);
	st->pll0_orig_user_ctl = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_USER_CTL);
	st->pll0_orig_user_ctl_u = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_USER_CTL_U);
	st->pll0_orig_cfg_ctl = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL);
	st->pll0_orig_cfg_ctl_u = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL_U);
	st->pll0_orig_cfg_ctl_u1 = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL_U1);
	st->pll0_ours = true;

	/* clk_lucid_evo_pll_configure + _alpha_pll_lucid_evo_enable (clk-qcom.ko) */
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_USER_CTL,
	    st->pll0_orig_user_ctl & ~0x7u);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_MODE,
	    mode & ~(VENICE_PLL_OUTCTRL | VENICE_PLL_RESET_N));
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_L, VENICE_PLL0_L_788MHZ);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_ALPHA, VENICE_PLL0_ALPHA_788MHZ);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL, VENICE_PLL0_CFG_CTL_VAL);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL_U, VENICE_PLL0_CFG_CTL_U_VAL);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL_U1, VENICE_PLL0_CFG_CTL_U1_VAL);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_USER_CTL,
	    (st->pll0_orig_user_ctl & ~0x7u) | VENICE_PLL0_USER_CTL_VAL);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_USER_CTL_U, VENICE_PLL0_USER_CTL_U_VAL);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_TEST_CTL, 0u);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_TEST_CTL_U, 0u);

	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_MODE,
	    (mode & ~VENICE_PLL_OUTCTRL) | VENICE_PLL_RESET_N);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_OPMODE, VENICE_PLL_OPMODE_RUN);
	if (!venice_adreno_wait_bits(ops, gpucc_va + VENICE_GPUCC_PLL0_MODE,
	    VENICE_PLL_LOCK_DET, VENICE_PLL_LOCK_DET, 1000u, 10u)) {
		ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_OPMODE, VENICE_PLL_OPMODE_STANDBY);
		ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_MODE,
		    mode & ~(VENICE_PLL_OUTCTRL | VENICE_PLL_RESET_N));
		st->pll0_locked = false;
		return false;
	}
	mode = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_MODE);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_MODE, mode | VENICE_PLL_OUTCTRL);
	st->pll0_locked = true;
	return true;
}

static inline bool
venice_adreno_enable_gcc_cbcr(const struct venice_adreno_probe_ops *ops, uintptr_t va,
    bool poll_off, bool *ours_out)
{
	uint32_t val = ops->rd32(ops->ctx, va);
	if ((val & VENICE_CBCR_ENABLE) == 0u) {
		ops->wr32(ops->ctx, va, val | VENICE_CBCR_ENABLE);
		if (ours_out != NULL) {
			*ours_out = true;
		}
	}
	if (!poll_off) {
		venice_adreno_wait_us(ops, 10u);
		return true;
	}
	for (uint32_t i = 0u; i < 1000u; i++) {
		uint32_t cur = ops->rd32(ops->ctx, va);
		if (venice_adreno_cbcr_hw_or_unhalted(cur)) {
			return true;
		}
		venice_adreno_wait_us(ops, 10u);
	}
	return venice_adreno_cbcr_hw_or_unhalted(ops->rd32(ops->ctx, va));
}

static inline uint32_t
venice_debug_run_measurement(const struct venice_adreno_probe_ops *ops, uintptr_t gcc_va,
    uint32_t ticks)
{
	uintptr_t ctl = gcc_va + VENICE_GCC_DEBUG_CTL;
	uintptr_t st = gcc_va + VENICE_GCC_DEBUG_STATUS;
	uint32_t val;

	val = ops->rd32(ops->ctx, ctl) & ~VENICE_DEBUG_CTL_ENABLE;
	ops->wr32(ops->ctx, ctl, val);
	ops->wr32(ops->ctx, ctl, val | VENICE_DEBUG_CTL_RESET);
	venice_adreno_wait_us(ops, 2u);
	ops->wr32(ops->ctx, ctl, val);

	val = (val & ~VENICE_DEBUG_CTL_TICKS_MASK) | (ticks & VENICE_DEBUG_CTL_TICKS_MASK);
	ops->wr32(ops->ctx, ctl, val);
	ops->wr32(ops->ctx, ctl, val | VENICE_DEBUG_CTL_ENABLE);

	if (!venice_adreno_wait_bits(ops, st, VENICE_DEBUG_STATUS_DONE,
	    VENICE_DEBUG_STATUS_DONE, 2000u, 50u)) {
		ops->wr32(ops->ctx, ctl, val);
		return VENICE_MEASURE_FAILED;
	}
	ops->wr32(ops->ctx, ctl, val);
	return ops->rd32(ops->ctx, st) & VENICE_DEBUG_STATUS_COUNT_MASK;
}

static inline uint32_t
venice_measure_gpucc_hz(const struct venice_adreno_probe_ops *ops,
    uintptr_t gcc_va, uintptr_t gpucc_va, uint32_t gpucc_sel)
{
	uint32_t saved_gcc_mux, saved_gcc_div, saved_gcc_cbcr, saved_xo4;
	uint32_t saved_gpu_mux, saved_gpu_div, saved_gpu_cbcr;
	uint32_t c_short, c_long;
	uint64_t hz;

	if (ops == NULL || ops->wr32 == NULL || gcc_va == 0u || gpucc_va == 0u) {
		return VENICE_MEASURE_FAILED;
	}

	saved_gcc_mux = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_MUX);
	saved_gcc_div = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_POST_DIV);
	saved_gcc_cbcr = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_CBCR);
	saved_xo4 = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_XO_DIV4_CBCR);
	saved_gpu_mux = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_MUX);
	saved_gpu_div = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_POST_DIV);
	saved_gpu_cbcr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_CBCR);

	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_MUX,
	    (saved_gpu_mux & ~0xffu) | (gpucc_sel & 0xffu));
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_POST_DIV,
	    (saved_gpu_div & ~0xfu) | 1u);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_CBCR,
	    saved_gpu_cbcr | VENICE_CBCR_ENABLE);

	ops->wr32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_MUX,
	    (saved_gcc_mux & ~0x3ffu) | VENICE_GCC_DBG_SEL_GPUCC);
	ops->wr32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_POST_DIV,
	    (saved_gcc_div & ~0xfu) | 1u);
	ops->wr32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_CBCR,
	    saved_gcc_cbcr | VENICE_CBCR_ENABLE);
	ops->wr32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_XO_DIV4_CBCR,
	    saved_xo4 | VENICE_CBCR_ENABLE);

	c_short = venice_debug_run_measurement(ops, gcc_va, VENICE_DEBUG_TICKS_SHORT);
	c_long = (c_short != VENICE_MEASURE_FAILED)
	    ? venice_debug_run_measurement(ops, gcc_va, VENICE_DEBUG_TICKS_LONG)
	    : VENICE_MEASURE_FAILED;

	ops->wr32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_XO_DIV4_CBCR, saved_xo4);
	ops->wr32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_CBCR, saved_gcc_cbcr);
	ops->wr32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_POST_DIV, saved_gcc_div);
	ops->wr32(ops->ctx, gcc_va + VENICE_GCC_DEBUG_MUX, saved_gcc_mux);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_CBCR, saved_gpu_cbcr);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_POST_DIV, saved_gpu_div);
	ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_DEBUG_MUX, saved_gpu_mux);

	if (c_short == VENICE_MEASURE_FAILED || c_long == VENICE_MEASURE_FAILED) {
		return VENICE_MEASURE_FAILED;
	}
	if (c_long <= c_short) {
		return 0u;
	}
	hz = ((uint64_t)(c_long - c_short) * UINT64_C(4800000) * 4ULL) /
	    (uint64_t)(VENICE_DEBUG_TICKS_LONG - VENICE_DEBUG_TICKS_SHORT);
	return hz > UINT32_MAX ? UINT32_MAX : (uint32_t)hz;
}

static inline bool
venice_adreno_cx_ready(const struct venice_adreno_probe_ops *ops,
    uintptr_t gcc_va, uintptr_t gpucc_va, uint32_t step,
    uint32_t *ahb_hz_out, bool quiet_on_ok)
{
	char buf[224];
	uint32_t cfg_ahb, ahb_cbcr, gmu_cbcr, hub_aon, ahb_hz;

	if (gcc_va == 0u || gpucc_va == 0u) {
		return false;
	}
	cfg_ahb = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR);
	if (((cfg_ahb & (VENICE_CBCR_ENABLE | VENICE_CBCR_HW_CTL)) == 0u &&
	     (cfg_ahb & VENICE_CBCR_CLK_OFF) != 0u) ||
	    !venice_adreno_cbcr_hw_or_unhalted(cfg_ahb)) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=%u not_ready=gcc_cfg_ahb(0x%x)\n", step, cfg_ahb);
		venice_adreno_emit_line(ops, buf);
		return false;
	}
	if (!venice_adreno_cx_is_on(ops, gpucc_va)) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=%u not_ready=cx_off\n", step);
		venice_adreno_emit_line(ops, buf);
		return false;
	}
	ahb_cbcr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_AHB_CBCR);
	gmu_cbcr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_GMU_CBCR);
	hub_aon = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_HUB_AON_CBCR);
	if (!venice_adreno_cbcr_aon_running(ahb_cbcr) ||
	    (gmu_cbcr & VENICE_CBCR_CLK_OFF) != 0u ||
	    !venice_adreno_cbcr_aon_running(hub_aon)) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=%u not_ready=gpucc_clks(ahb=0x%x gmu=0x%x hub_aon=0x%x)\n",
		    step, ahb_cbcr, gmu_cbcr, hub_aon);
		venice_adreno_emit_line(ops, buf);
		return false;
	}
	ahb_hz = venice_measure_gpucc_hz(ops, gcc_va, gpucc_va, VENICE_GPUCC_DBG_SEL_AHB);
	if (ahb_hz_out != NULL) {
		*ahb_hz_out = ahb_hz;
	}
	if (ahb_hz == VENICE_MEASURE_FAILED || ahb_hz < 1000000u) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=%u not_ready=ahb_hz(%u)\n", step, ahb_hz);
		venice_adreno_emit_line(ops, buf);
		return false;
	}
	if (!quiet_on_ok) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=%u cx_ready=1 ahb_hz=%u\n", step, ahb_hz);
		venice_adreno_emit_line(ops, buf);
	}
	return true;
}

/* ---- Helpers for Steps 12-15 ---- */
static inline bool
venice_gmu_in_itcm(uint32_t addr)
{
	return addr - VENICE_GMU_ITCM_VA_START < VENICE_GMU_TCM_SIZE;
}

static inline bool
venice_gmu_in_dtcm(uint32_t addr)
{
	return addr - VENICE_GMU_DTCM_VA_START < VENICE_GMU_TCM_SIZE;
}

static inline bool
venice_gmu_in_tcm(uint32_t addr)
{
	return venice_gmu_in_itcm(addr) || venice_gmu_in_dtcm(addr);
}

static inline bool
venice_zap_parse_elf32(const uint8_t *img, uint64_t size, struct venice_zap_info *info)
{
	uint16_t e_phnum, e_phentsize;
	uint32_t e_phoff;
	bool found_hash = false;

	if (img == NULL || info == NULL || size < 52u) {
		return false;
	}
	if (memcmp(img, "\177ELF\1\1\1", 7) != 0) {
		return false;
	}
	memcpy(&e_phoff, img + 28u, sizeof(e_phoff));
	memcpy(&e_phentsize, img + 42u, sizeof(e_phentsize));
	memcpy(&e_phnum, img + 44u, sizeof(e_phnum));
	if (e_phentsize != 32u || e_phnum < 2u || e_phnum > 16u) {
		return false;
	}
	if ((uint64_t)e_phoff + (uint64_t)e_phnum * 32u > size) {
		return false;
	}

	memset(info, 0, sizeof(*info));
	info->phnum = e_phnum;
	uint32_t hdr_bytes = e_phoff + (uint32_t)e_phnum * 32u;

	uint32_t min_paddr = UINT32_MAX, max_paddr = 0u;
	for (uint32_t i = 0u; i < e_phnum; i++) {
		uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags;
		const uint8_t *ph = img + e_phoff + i * 32u;
		memcpy(&p_type, ph + 0u, 4u);
		memcpy(&p_offset, ph + 4u, 4u);
		memcpy(&p_vaddr, ph + 8u, 4u);
		memcpy(&p_paddr, ph + 12u, 4u);
		memcpy(&p_filesz, ph + 16u, 4u);
		memcpy(&p_memsz, ph + 20u, 4u);
		memcpy(&p_flags, ph + 24u, 4u);
		(void)p_vaddr;
		if ((uint64_t)p_offset + (uint64_t)p_filesz > size) {
			return false;
		}
		if ((p_flags & 0x07000000u) == 0x02000000u && p_filesz > 0u) {
			info->hash_off = p_offset;
			info->hash_size = p_filesz;
			found_hash = true;
		} else if (p_type == 1u && p_memsz > 0u) {
			if (p_filesz > p_memsz) {
				return false;
			}
			uint32_t seg_lo = p_paddr & ~4095u;
			uint64_t seg_end = ((uint64_t)p_paddr + (uint64_t)p_memsz + 4095ULL) & ~UINT64_C(4095);
			if (seg_end > UINT64_C(0xffffffff)) {
				return false;
			}
			if (seg_lo < min_paddr) {
				min_paddr = seg_lo;
			}
			if ((uint32_t)seg_end > max_paddr) {
				max_paddr = (uint32_t)seg_end;
			}
			info->load_off = p_offset;
			info->load_filesz = p_filesz;
			info->load_paddr = p_paddr;
			info->load_size = p_memsz;
		}
	}
	if (min_paddr < max_paddr) {
		uint32_t span = max_paddr - min_paddr;
		if (span > VENICE_ZAP_REGION_SIZE) {
			return false;
		}
		info->load_mem_size = span;
	}
	if (!found_hash) {
		/* Legacy standalone .mdt fallback: header + hash segment == file size */
		uint32_t ph1_filesz = 0u;
		memcpy(&ph1_filesz, img + e_phoff + 32u + 16u, 4u);
		if (hdr_bytes + (uint64_t)ph1_filesz == size && ph1_filesz > 0u) {
			info->hash_off = hdr_bytes;
			info->hash_size = ph1_filesz;
			found_hash = true;
		}
	}
	if (!found_hash || hdr_bytes + info->hash_size > VENICE_ZAP_REGION_SIZE) {
		return false;
	}
	info->mdt_size = hdr_bytes + info->hash_size;
	return true;
}

#if defined(KERNEL)
extern void hakios_tl(const char *format, ...) __printflike(1, 2);
#endif

static inline void
venice_smmu_log_alloc_fail(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, const char *reason, uint8_t level)
{
	if (sp == NULL) {
		return;
	}
	sp->alloc_fail_count++;
	if (sp->alloc_fail_logged >= VENICE_SMMU_ALLOC_FAIL_TL_MAX) {
		return;
	}
	sp->alloc_fail_logged++;
	char buf[192];
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: smmu_pt_alloc_fail reason=%s lvl=%u table_count=%u max=%u used_l3=%u free=%u fails=%u\n",
	    reason ? reason : "unknown", (unsigned)level, sp->table_count,
	    VENICE_MAX_SMMU_TABLES, sp->active_l3_count, sp->free_table_count, sp->alloc_fail_count);
#if defined(KERNEL)
	hakios_tl("%s", buf);
#endif
	venice_adreno_emit_line(ops, buf);
}

static inline void
venice_smmu_mark_table_dirty(struct venice_smmu_space *sp, uint32_t idx,
    uint32_t byte_off, uint32_t byte_len)
{
	if (sp == NULL || idx >= sp->table_count || byte_len == 0u || byte_off >= 4096u) {
		return;
	}
	uint32_t end_off = (byte_off + byte_len > 4096u) ? 4096u : (byte_off + byte_len);
	uint8_t lo = (uint8_t)(byte_off >> 6);
	uint8_t hi_p1 = (uint8_t)((end_off + 63u) >> 6);
	if (hi_p1 > 64u) {
		hi_p1 = 64u;
	}
	struct venice_smmu_table *t = &sp->tables[idx];
	if (t->dirty_hi_plus1 == 0u) {
		t->dirty_lo_line = lo;
		t->dirty_hi_plus1 = hi_p1;
	} else {
		if (lo < t->dirty_lo_line) {
			t->dirty_lo_line = lo;
		}
		if (hi_p1 > t->dirty_hi_plus1) {
			t->dirty_hi_plus1 = hi_p1;
		}
	}
	uint64_t bit = UINT64_C(1) << (idx & 63u);
	if ((sp->dirty_bmap[idx >> 6] & bit) == 0ULL) {
		sp->dirty_bmap[idx >> 6] |= bit;
		sp->dirty_table_count++;
	}
}

static inline void
venice_smmu_clear_table_dirty(struct venice_smmu_space *sp, uint32_t idx)
{
	if (sp == NULL || idx >= VENICE_MAX_SMMU_TABLES) {
		return;
	}
	sp->tables[idx].dirty_lo_line = 0u;
	sp->tables[idx].dirty_hi_plus1 = 0u;
	uint64_t bit = UINT64_C(1) << (idx & 63u);
	if ((sp->dirty_bmap[idx >> 6] & bit) != 0ULL) {
		sp->dirty_bmap[idx >> 6] &= ~bit;
		if (sp->dirty_table_count > 0u) {
			sp->dirty_table_count--;
		}
	}
}

static inline void
venice_smmu_reset_dirty_tracking(struct venice_smmu_space *sp)
{
	if (sp == NULL) {
		return;
	}
	for (uint32_t w = 0u; w < (VENICE_MAX_SMMU_TABLES / 64u); w++) {
		uint64_t bits = sp->dirty_bmap[w];
		sp->dirty_bmap[w] = 0ULL;
		while (bits != 0ULL) {
			uint32_t b = (uint32_t)__builtin_ctzll(bits);
			uint32_t idx = (w << 6) + b;
			if (idx < sp->table_count) {
				sp->tables[idx].dirty_lo_line = 0u;
				sp->tables[idx].dirty_hi_plus1 = 0u;
			}
			bits &= (bits - 1ULL);
		}
	}
	sp->dirty_table_count = 0u;
}

static inline uint32_t
venice_smmu_flush_dirty_tables(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp)
{
	if (ops == NULL || sp == NULL || sp->dirty_table_count == 0u) {
		return 0u;
	}
	uint32_t flushed = 0u;
	for (uint32_t w = 0u; w < (VENICE_MAX_SMMU_TABLES / 64u); w++) {
		uint64_t bits = sp->dirty_bmap[w];
		if (bits == 0ULL) {
			continue;
		}
		sp->dirty_bmap[w] = 0ULL;
		while (bits != 0ULL) {
			uint32_t b = (uint32_t)__builtin_ctzll(bits);
			uint32_t idx = (w << 6) + b;
			bits &= (bits - 1ULL);
			if (idx >= sp->table_count) {
				continue;
			}
			struct venice_smmu_table *t = &sp->tables[idx];
			uint8_t lo = t->dirty_lo_line;
			uint8_t hi = t->dirty_hi_plus1;
			t->dirty_lo_line = 0u;
			t->dirty_hi_plus1 = 0u;
			if (t->host_va != 0u && t->pt_state == VENICE_SMMU_PT_ACTIVE && hi > lo) {
				uint32_t off = (uint32_t)lo * 64u;
				uint32_t len = (uint32_t)(hi - lo) * 64u;
				if (off < 4096u) {
					if (off + len > 4096u) {
						len = 4096u - off;
					}
					venice_cache_flush_nb(ops, t->host_va + (uintptr_t)off, len);
					flushed++;
				}
			}
		}
	}
	sp->dirty_table_count = 0u;
	if (flushed > 0u) {
		venice_cache_sync(ops);
	}
	return flushed;
}

static inline uintptr_t
venice_smmu_alloc_table_lvl_idx(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint8_t level, uint64_t *phys_out, uint32_t *idx_out)
{
	uintptr_t va;
	uint64_t phys;

	if (idx_out != NULL) {
		*idx_out = UINT32_MAX;
	}
	if (sp == NULL) {
		return 0u;
	}
	if (ops == NULL || ops->alloc_mem == NULL || ops->kvtophys == NULL) {
		venice_smmu_log_alloc_fail(ops, sp, "no_ops", level);
		return 0u;
	}
	/* Reuse an L3 page-table page reclaimed strictly after TLBIASID+TLBSYNC completed. */
	if (!sp->is_secure) {
		while (sp->free_head_plus1 != 0u) {
			uint32_t idx = sp->free_head_plus1 - 1u;
			if (idx == 0u || idx >= sp->table_count) {
				sp->free_head_plus1 = 0u;
				sp->free_table_count = 0u;
				break;
			}
			struct venice_smmu_table *t = &sp->tables[idx];
			sp->free_head_plus1 = t->next_plus1;
			t->next_plus1 = 0u;
			if (sp->free_table_count > 0u) {
				sp->free_table_count--;
			}
			if (t->pt_state != VENICE_SMMU_PT_FREE || t->quarantined ||
			    t->assigned_sec_pt || t->host_va == 0u ||
			    t->phys == 0ULL || (t->phys & 4095ULL) != 0ULL) {
				t->quarantined = true;
				t->pt_state = VENICE_SMMU_PT_QUARANTINED;
				continue;
			}
			memset((void *)t->host_va, 0, 4096u);
			t->pt_state = VENICE_SMMU_PT_ACTIVE;
			t->pt_level = level;
			t->reserved = 0u;
			if (level == 3u) {
				sp->active_l3_count++;
			}
			sp->reuse_total++;
			venice_smmu_mark_table_dirty(sp, idx, 0u, 4096u);
			if (phys_out != NULL) {
				*phys_out = t->phys;
			}
			if (idx_out != NULL) {
				*idx_out = idx;
			}
			return t->host_va;
		}
	}
	if (sp->table_count >= VENICE_MAX_SMMU_TABLES) {
		venice_smmu_log_alloc_fail(ops, sp, "full", level);
		return 0u;
	}
	va = ops->alloc_mem(ops->ctx, 4096u);
	if (va == 0u) {
		venice_smmu_log_alloc_fail(ops, sp, "oom", level);
		return 0u;
	}
	memset((void *)va, 0, 4096u);
	phys = ops->kvtophys(ops->ctx, va);
	if (phys == 0u || (phys & 4095u) != 0u) {
		if (ops->free_mem != NULL) {
			ops->free_mem(ops->ctx, va, 4096u);
		}
		venice_smmu_log_alloc_fail(ops, sp, "kvtophys", level);
		return 0u;
	}
	uint32_t new_idx = sp->table_count;
	struct venice_smmu_table *t = &sp->tables[new_idx];
	t->host_va = va;
	t->phys = phys;
	t->assigned_sec_pt = false;
	t->quarantined = false;
	t->pt_state = VENICE_SMMU_PT_ACTIVE;
	t->pt_level = level;
	t->next_plus1 = 0u;
	t->reserved = 0u;
	sp->table_count++;
	if (level == 3u) {
		sp->active_l3_count++;
	}
	venice_smmu_mark_table_dirty(sp, new_idx, 0u, 4096u);
	if (phys_out != NULL) {
		*phys_out = phys;
	}
	if (idx_out != NULL) {
		*idx_out = new_idx;
	}
	return va;
}

static inline uintptr_t
venice_smmu_alloc_table_lvl(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint8_t level, uint64_t *phys_out)
{
	return venice_smmu_alloc_table_lvl_idx(ops, sp, level, phys_out, NULL);
}

static inline uintptr_t
venice_smmu_alloc_table(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint64_t *phys_out)
{
	return venice_smmu_alloc_table_lvl(ops, sp, 0u, phys_out);
}

static inline void
venice_smmu_cache_table_idx(struct venice_smmu_space *sp, uint64_t phys, uint32_t idx)
{
	if (sp == NULL || phys == 0ULL || idx >= sp->table_count) {
		return;
	}
	uint32_t slot = (uint32_t)((phys >> 12) ^ (phys >> 18)) & 63u;
	sp->pt_cache_idx[slot] = (uint16_t)(idx + 1u);
	if (sp->tables[idx].pt_level == 2u) {
		sp->last_l2_phys = phys;
		sp->last_l2_idx = idx;
	} else if (sp->tables[idx].pt_level == 3u) {
		sp->last_l3_phys = phys;
		sp->last_l3_idx = idx;
	}
}

static inline uint32_t
venice_smmu_find_table_idx(const struct venice_smmu_space *sp, uint64_t phys)
{
	if (sp == NULL || phys == 0ULL) {
		return UINT32_MAX;
	}
	uint32_t tc = sp->table_count;
	if (sp->last_l3_idx < tc && sp->tables[sp->last_l3_idx].pt_state == VENICE_SMMU_PT_ACTIVE &&
	    sp->tables[sp->last_l3_idx].host_va != 0u && sp->tables[sp->last_l3_idx].phys == phys) {
		return sp->last_l3_idx;
	}
	if (sp->last_l2_idx < tc && sp->tables[sp->last_l2_idx].pt_state == VENICE_SMMU_PT_ACTIVE &&
	    sp->tables[sp->last_l2_idx].host_va != 0u && sp->tables[sp->last_l2_idx].phys == phys) {
		return sp->last_l2_idx;
	}
	uint32_t slot = (uint32_t)((phys >> 12) ^ (phys >> 18)) & 63u;
	uint32_t c = sp->pt_cache_idx[slot];
	if (c != 0u) {
		uint32_t ci = c - 1u;
		if (ci < tc && sp->tables[ci].pt_state == VENICE_SMMU_PT_ACTIVE &&
		    sp->tables[ci].host_va != 0u && sp->tables[ci].phys == phys) {
			return ci;
		}
	}
	for (uint32_t i = 0u; i < tc; i++) {
		if (sp->tables[i].pt_state == VENICE_SMMU_PT_ACTIVE &&
		    sp->tables[i].host_va != 0u && sp->tables[i].phys == phys) {
			return i;
		}
	}
	return UINT32_MAX;
}

static inline uintptr_t
venice_smmu_find_table(const struct venice_smmu_space *sp, uint64_t phys)
{
	uint32_t idx = venice_smmu_find_table_idx(sp, phys);
	return idx != UINT32_MAX ? sp->tables[idx].host_va : 0u;
}

static inline bool
venice_smmu_map_4k(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint64_t iova, uint64_t phys, uint64_t attrs)
{
	uint64_t *l1, *l2, *l3;
	bool fast = (ops != NULL && ops->fast_submit != 0u && !sp->is_secure);

	if (sp == NULL || (iova >> 39) != 0u || (iova & 4095u) != 0u || (phys & 4095u) != 0u) {
		return false;
	}
	if (sp->table_count == 0u) {
		uint32_t l1_idx = UINT32_MAX;
		uintptr_t l1_va = venice_smmu_alloc_table_lvl_idx(ops, sp, 1u, NULL, &l1_idx);
		if (l1_va == 0u) {
			return false;
		}
		if (fast && l1_idx != UINT32_MAX) {
			venice_cache_flush_nb(ops, l1_va, 4096u);
			venice_cache_sync(ops);
			venice_smmu_clear_table_dirty(sp, l1_idx);
		}
	}
	if (sp->tables[0].pt_state != VENICE_SMMU_PT_ACTIVE || sp->tables[0].host_va == 0u) {
		return false;
	}
	l1 = (uint64_t *)sp->tables[0].host_va;
	uint32_t idx1 = (uint32_t)((iova >> 30) & 0x1ffu);
	uint32_t l2_idx = UINT32_MAX;
	if ((l1[idx1] & 1ULL) == 0ULL) {
		uint64_t l2_phys = 0u;
		uintptr_t l2_va = venice_smmu_alloc_table_lvl_idx(ops, sp, 2u, &l2_phys, &l2_idx);
		if (l2_va == 0u) {
			return false;
		}
		if (fast && l2_idx != UINT32_MAX) {
			/* Order zeroed child page table to PoC BEFORE publishing parent descriptor. */
			venice_cache_flush_nb(ops, l2_va, 4096u);
			venice_cache_sync(ops);
			venice_smmu_clear_table_dirty(sp, l2_idx);
		}
		l1[idx1] = (l2_phys & VENICE_PTE_ADDR_MASK) | VENICE_PTE_TABLE;
		venice_smmu_mark_table_dirty(sp, 0u, idx1 * 8u, 8u);
	} else {
		l2_idx = venice_smmu_find_table_idx(sp, l1[idx1] & VENICE_PTE_ADDR_MASK);
	}
	if (l2_idx == UINT32_MAX || sp->tables[l2_idx].host_va == 0u) {
		return false;
	}
	venice_smmu_cache_table_idx(sp, l1[idx1] & VENICE_PTE_ADDR_MASK, l2_idx);
	l2 = (uint64_t *)sp->tables[l2_idx].host_va;
	uint32_t idx2 = (uint32_t)((iova >> 21) & 0x1ffu);
	uint32_t l3_idx = UINT32_MAX;
	if ((l2[idx2] & 1ULL) == 0ULL) {
		uint64_t l3_phys = 0u;
		uintptr_t l3_va = venice_smmu_alloc_table_lvl_idx(ops, sp, 3u, &l3_phys, &l3_idx);
		if (l3_va == 0u) {
			return false;
		}
		if (fast && l3_idx != UINT32_MAX) {
			/* Order zeroed L3 page table to PoC BEFORE publishing L2 table descriptor. */
			venice_cache_flush_nb(ops, l3_va, 4096u);
			venice_cache_sync(ops);
			venice_smmu_clear_table_dirty(sp, l3_idx);
		}
		l2[idx2] = (l3_phys & VENICE_PTE_ADDR_MASK) | VENICE_PTE_TABLE;
		venice_smmu_mark_table_dirty(sp, l2_idx, idx2 * 8u, 8u);
	} else {
		l3_idx = venice_smmu_find_table_idx(sp, l2[idx2] & VENICE_PTE_ADDR_MASK);
	}
	if (l3_idx == UINT32_MAX || sp->tables[l3_idx].host_va == 0u) {
		return false;
	}
	venice_smmu_cache_table_idx(sp, l2[idx2] & VENICE_PTE_ADDR_MASK, l3_idx);
	l3 = (uint64_t *)sp->tables[l3_idx].host_va;
	uint32_t idx3 = (uint32_t)((iova >> 12) & 0x1ffu);
	uint64_t old_pte = l3[idx3];
	uint64_t new_pte = (phys & VENICE_PTE_ADDR_MASK) | attrs | VENICE_PTE_PAGE;
	l3[idx3] = new_pte;
	venice_smmu_mark_table_dirty(sp, l3_idx, idx3 * 8u, 8u);
	sp->pt_map_gen++;
	if ((old_pte & 1ULL) != 0ULL && old_pte != new_pte) {
		/* Existing valid translation modified: SMMU TLBI required on commit. */
		sp->pt_tlbi_gen++;
	}
	return true;
}

static inline uint64_t
venice_smmu_lookup_pte(const struct venice_smmu_space *sp, uint64_t iova)
{
	if (sp == NULL || sp->table_count == 0u || (iova >> 39) != 0u) {
		return 0ULL;
	}
	const uint64_t *l1 = (const uint64_t *)sp->tables[0].host_va;
	if (l1 == NULL) {
		return 0ULL;
	}
	uint64_t e1 = l1[(iova >> 30) & 0x1ffu];
	if ((e1 & 1ULL) == 0ULL) {
		return 0ULL;
	}
	const uint64_t *l2 = (const uint64_t *)venice_smmu_find_table(sp, e1 & VENICE_PTE_ADDR_MASK);
	if (l2 == NULL) {
		return 0ULL;
	}
	uint64_t e2 = l2[(iova >> 21) & 0x1ffu];
	if ((e2 & 1ULL) == 0ULL) {
		return 0ULL;
	}
	if ((e2 & 2ULL) == 0ULL) {
		return e2;
	}
	const uint64_t *l3 = (const uint64_t *)venice_smmu_find_table(sp, e2 & VENICE_PTE_ADDR_MASK);
	if (l3 == NULL) {
		return 0ULL;
	}
	return l3[(iova >> 12) & 0x1ffu];
}

static inline void
venice_smmu_free_space(const struct venice_adreno_probe_ops *ops, struct venice_smmu_space *sp)
{
	if (ops == NULL || ops->free_mem == NULL || sp == NULL) {
		return;
	}
	uint32_t kept = 0u;
	for (uint32_t i = 0u; i < sp->table_count; i++) {
		if (sp->tables[i].quarantined || sp->tables[i].pt_state == VENICE_SMMU_PT_QUARANTINED) {
			kept++;
			continue;
		}
		if (sp->tables[i].host_va != 0u) {
			ops->free_mem(ops->ctx, sp->tables[i].host_va, 4096u);
			sp->tables[i].host_va = 0u;
		}
		sp->tables[i].phys = 0ULL;
		sp->tables[i].assigned_sec_pt = false;
		sp->tables[i].pt_state = VENICE_SMMU_PT_ACTIVE;
		sp->tables[i].pt_level = 0u;
		sp->tables[i].next_plus1 = 0u;
		sp->tables[i].reserved = 0u;
	}
	sp->free_head_plus1 = 0u;
	sp->free_table_count = 0u;
	sp->pending_head_plus1 = 0u;
	sp->active_l3_count = 0u;
	sp->dirty_table_count = 0u;
	memset(sp->dirty_bmap, 0, sizeof(sp->dirty_bmap));
	sp->pt_map_gen = 0ULL;
	sp->pt_tlbi_gen = 0ULL;
	sp->tlbi_synced_gen = 0ULL;
	sp->last_l2_phys = 0ULL;
	sp->last_l3_phys = 0ULL;
	sp->last_l2_idx = UINT32_MAX;
	sp->last_l3_idx = UINT32_MAX;
	memset(sp->pt_cache_idx, 0, sizeof(sp->pt_cache_idx));
	if (kept == 0u) {
		sp->table_count = 0u;
	}
}

static inline bool
venice_scm_is_call_available(const struct venice_adreno_probe_ops *ops,
    uint64_t svc_cmd, uint64_t *how_out)
{
	uint64_t answer = 0ULL;
	uint64_t how = VENICE_SCM_FAST | VENICE_SCM_64 | VENICE_SCM_SIP;

	if (ops == NULL || ops->scm_call == NULL) {
		return false;
	}
	if (ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
	    VENICE_SCM_SIP | svc_cmd, 0ULL, 0ULL, &answer) == 0 && answer == 1ULL) {
		if (how_out != NULL) {
			*how_out = how;
		}
		return true;
	}
	how = VENICE_SCM_FAST | VENICE_SCM_SIP;
	answer = 0ULL;
	if (ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
	    VENICE_SCM_SIP | svc_cmd, 0ULL, 0ULL, &answer) == 0 && answer == 1ULL) {
		if (how_out != NULL) {
			*how_out = how;
		}
		return true;
	}
	return false;
}

static inline void
venice_try_kgsl_init_regs(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, struct venice_adreno_probe_summary *sum,
    const char *step_tag)
{
	char buf[160];
	if (ops == NULL || st == NULL || st->kgsl_init_regs_done ||
	    (st->feature_flags & VENICE_ADRENO_F_INIT_REGS) == 0u || ops->scm_call == NULL) {
		return;
	}
	st->kgsl_init_regs_done = true;
	uint64_t how = 0ULL;
	if (!venice_scm_is_call_available(ops, VENICE_SCM_KGSL_INIT_REGS, &how)) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s tz_init_regs val=0x%x skipped=unavailable\n",
		    step_tag, VENICE_ADRENO_INIT_REGS_VAL);
		venice_adreno_emit_line(ops, buf);
		return;
	}
	uint64_t ir_ans = ~0ULL;
	uint64_t call_id = (how & ~VENICE_SCM_FAST) | VENICE_SCM_KGSL_INIT_REGS;
	int32_t ir_rc = ops->scm_call(ops->ctx, call_id,
	    VENICE_SCM_ONE_VALUE, VENICE_ADRENO_INIT_REGS_VAL, 0ULL, 0ULL, &ir_ans);
	bool ok = (ir_rc == 0 && ir_ans == 0ULL);
	if (sum != NULL) {
		sum->tz_init_regs_ok = ok;
	}
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: %s tz_init_regs id=0x%llx val=0x%x rc=%d ans=0x%llx ok=%u\n",
	    step_tag, (unsigned long long)call_id, VENICE_ADRENO_INIT_REGS_VAL,
	    ir_rc, (unsigned long long)ir_ans, ok ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);
}

static inline void
venice_smmu_flush_tables(const struct venice_adreno_probe_ops *ops, const struct venice_smmu_space *sp)
{
	if (ops != NULL && ops->cache_flush != NULL && sp != NULL) {
		for (uint32_t i = 0u; i < sp->table_count; i++) {
			if (sp->tables[i].host_va != 0u &&
			    sp->tables[i].pt_state == VENICE_SMMU_PT_ACTIVE) {
				ops->cache_flush(ops->ctx, sp->tables[i].host_va, 4096u);
			}
		}
	}
}

static inline bool
venice_smmu_configure_cb(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, const struct venice_smmu_space *sp,
    uint32_t ctx, uint32_t match, uint32_t stream, uint32_t mask, uint32_t sctlr_extra,
    const char *step_tag)
{
	char buf[160];
	if (ops == NULL || st == NULL || sp == NULL || sp->table_count == 0u ||
	    st->smmu_va == 0u || st->smmu_page == 0u || st->smmu_pages == 0u) {
		return false;
	}
	if ((uint64_t)(st->smmu_pages + ctx + 1u) * (uint64_t)st->smmu_page > VENICE_SMMU_SIZE) {
		return false;
	}
	venice_smmu_flush_tables(ops, sp);
	uintptr_t cb_off = (uintptr_t)(st->smmu_pages + ctx) * (uintptr_t)st->smmu_page;
	uint64_t root = sp->tables[0].phys | ((uint64_t)ctx << 48);
	bool actlr_direct = (st->feature_flags & VENICE_ADRENO_F_ACTLR) != 0u;
	bool actlr_scm = (st->feature_flags & VENICE_ADRENO_F_ACTLR_SCM) != 0u;

	if (ctx < 2u && !st->saved_smmu[ctx].valid) {
		st->saved_smmu[ctx].valid = true;
		st->saved_smmu[ctx].ctx = ctx;
		st->saved_smmu[ctx].match = match;
		st->saved_smmu[ctx].smr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_SMR(match));
		st->saved_smmu[ctx].s2cr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_S2CR(match));
		st->saved_smmu[ctx].cbar = ops->rd32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBAR(ctx));
		st->saved_smmu[ctx].cba2r = ops->rd32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBA2R(ctx));
		st->saved_smmu[ctx].cb_sctlr = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR);
		st->saved_smmu[ctx].cb_actlr = actlr_direct
		    ? ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_ACTLR) : 0u;
		st->saved_smmu[ctx].cb_tcr = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TCR);
		st->saved_smmu[ctx].cb_tcr2 = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TCR2);
		st->saved_smmu[ctx].cb_mair0 = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_MAIR0);
		st->saved_smmu[ctx].cb_mair1 = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_MAIR1);
		st->saved_smmu[ctx].cb_ttbr0_lo = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR0);
		st->saved_smmu[ctx].cb_ttbr0_hi = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR0 + 4u);
	}

	uint32_t stale_sgfsr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_SGFSR);
	if (stale_sgfsr != 0u) {
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_SGFSR, stale_sgfsr);
	}

	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR, 0u);
	if (actlr_direct) {
		ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_ACTLR, VENICE_SMMU_ACTLR_ADRENO);
		uint32_t rb_actlr = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_ACTLR);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s actlr ctx=%u want=0x%x got=0x%x\n",
		    step_tag, ctx, VENICE_SMMU_ACTLR_ADRENO, rb_actlr);
		venice_adreno_emit_line(ops, buf);
	} else if (actlr_scm && ops->scm_call != NULL) {
		uint64_t how = 0ULL;
		if (venice_scm_is_call_available(ops, VENICE_SCM_IO_WRITEL, &how)) {
			uint64_t pa = VENICE_SMMU_PHYS + (uint64_t)cb_off + VENICE_SMMU_CB_ACTLR;
			uint64_t ans = ~0ULL;
			int32_t rc = ops->scm_call(ops->ctx, how | VENICE_SCM_IO_WRITEL,
			    VENICE_SCM_TWO_VALUES, pa, VENICE_SMMU_ACTLR_ADRENO, 0ULL, &ans);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: %s scm_actlr ctx=%u pa=0x%llx rc=%d ans=0x%llx\n",
			    step_tag, ctx, (unsigned long long)pa, rc, (unsigned long long)ans);
			venice_adreno_emit_line(ops, buf);
		} else {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: %s scm_actlr ctx=%u skipped=unavailable\n", step_tag, ctx);
			venice_adreno_emit_line(ops, buf);
		}
	}
	ops->wr32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBA2R(ctx), VENICE_SMMU_CBA2R_64_BIT);
	ops->wr32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBAR(ctx), VENICE_SMMU_CBAR_STAGE_1);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TCR2, VENICE_SMMU_TCR2_VAL);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TCR, VENICE_SMMU_TCR_39_BITS);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR0, (uint32_t)root);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR0 + 4u, (uint32_t)(root >> 32));
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR1, 0u);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR1 + 4u, 0u);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_MAIR0, VENICE_SMMU_MAIR0_VAL);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_MAIR1, 0u);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_FSR_CLEAR_ALL);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBIASID, ctx);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBSYNC, 1u);
	if (!venice_adreno_wait_bits(ops, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBSTATUS, 1u, 0u, 1000u, 100u)) {
		(void)snprintf(buf, sizeof(buf), "VENICE-ADRENO: %s fail=tlbsync_timeout\n", step_tag);
		venice_adreno_emit_line(ops, buf);
		return false;
	}
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR,
	    VENICE_SMMU_SCTLR_ON | VENICE_SMMU_SCTLR_SERVE_FAULT | sctlr_extra);
	ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_S2CR(match), ctx);
	uint32_t want_smr = VENICE_SMMU_SMR_VALID | ((mask & 0x7fffu) << 16) | (stream & 0x7fffu);
	ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_SMR(match), want_smr);

	uint32_t rb_smr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_SMR(match));
	uint32_t rb_s2cr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_S2CR(match));
	uint32_t rb_cbar = ops->rd32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBAR(ctx));
	uint32_t rb_sctlr = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR);
	uint32_t rb_tt0 = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR0);
	uint32_t rb_tt1 = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR0 + 4u);
	if (rb_smr != want_smr || (rb_s2cr & 0x300ffu) != ctx ||
	    (rb_cbar & 0x30000u) != (VENICE_SMMU_CBAR_STAGE_1 & 0x30000u) ||
	    (rb_sctlr & 1u) == 0u || rb_tt0 != (uint32_t)root || rb_tt1 != (uint32_t)(root >> 32)) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s fail=smmu_readback smr=0x%x s2cr=0x%x cbar=0x%x sctlr=0x%x\n",
		    step_tag, rb_smr, rb_s2cr, rb_cbar, rb_sctlr);
		venice_adreno_emit_line(ops, buf);
		return false;
	}
	return true;
}

static inline bool
venice_smmu_disable_cb(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t ctx, uint32_t match)
{
	if (ops == NULL || st == NULL || st->smmu_va == 0u || st->smmu_pages == 0u || st->smmu_page == 0u) {
		return false;
	}
	uintptr_t cb_off = (uintptr_t)(st->smmu_pages + ctx) * (uintptr_t)st->smmu_page;
	bool synced = false;
	uint32_t sgfsr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_SGFSR);
	if (sgfsr != 0u) {
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_SGFSR, sgfsr);
	}
	ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_SMR(match), 0u);
	if (cb_off + st->smmu_page <= VENICE_SMMU_SIZE) {
		ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR, 0u);
		ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_FSR_CLEAR_ALL);
		ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBIASID, ctx);
		ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBSYNC, 1u);
		synced = venice_adreno_wait_bits(ops, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBSTATUS, 1u, 0u, 200u, 50u);
	}
	bool had_active = (ctx < 2u && st->saved_smmu[ctx].valid && st->saved_smmu[ctx].match == match &&
	    ((st->saved_smmu[ctx].smr & VENICE_SMMU_SMR_VALID) != 0u || (st->saved_smmu[ctx].cb_sctlr & 1u) != 0u));
	if (had_active) {
		if (cb_off + st->smmu_page <= VENICE_SMMU_SIZE) {
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR0, st->saved_smmu[ctx].cb_ttbr0_lo);
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TTBR0 + 4u, st->saved_smmu[ctx].cb_ttbr0_hi);
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TCR, st->saved_smmu[ctx].cb_tcr);
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TCR2, st->saved_smmu[ctx].cb_tcr2);
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_MAIR0, st->saved_smmu[ctx].cb_mair0);
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_MAIR1, st->saved_smmu[ctx].cb_mair1);
			if ((st->feature_flags & VENICE_ADRENO_F_ACTLR) != 0u) {
				ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_ACTLR, st->saved_smmu[ctx].cb_actlr);
			}
		}
		ops->wr32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBA2R(ctx), st->saved_smmu[ctx].cba2r);
		ops->wr32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBAR(ctx), st->saved_smmu[ctx].cbar);
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_S2CR(match), st->saved_smmu[ctx].s2cr);
		if (cb_off + 4u <= VENICE_SMMU_SIZE) {
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR, st->saved_smmu[ctx].cb_sctlr);
		}
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_SMR(match), st->saved_smmu[ctx].smr);
	} else {
		/*
		 * v34 (R539): never zero CB_TTBR0/TCR/TCR2/MAIR0/1/CBA2R/CBAR when !had_active;
		 * doing so caused an immediate hard reset inside venice_smmu_disable_cb on SM8950.
		 */
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_S2CR(match), VENICE_SMMU_S2CR_FAULT);
		if (cb_off + 4u <= VENICE_SMMU_SIZE) {
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR, 0u);
		}
	}
	if (ctx < 2u) {
		st->saved_smmu[ctx].valid = false;
	}
	return synced;
}

static inline bool
venice_gmu_alloc_and_map(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t gmu_va, uint32_t size, uint32_t *idx_out)
{
	uint32_t aligned = (size + 4095u) & ~4095u;
	uintptr_t host_va;

	if (aligned == 0u || (gmu_va & 4095u) != 0u || aligned > 0x100000u ||
	    st->gmu_block_count >= VENICE_MAX_GMU_BLOCKS ||
	    ops->alloc_mem == NULL || ops->kvtophys == NULL) {
		return false;
	}
	host_va = ops->alloc_mem(ops->ctx, aligned);
	if (host_va == 0u) {
		return false;
	}
	memset((void *)host_va, 0, aligned);
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, host_va, aligned);
	}
	for (uint32_t off = 0u; off < aligned; off += 4096u) {
		uint64_t p = ops->kvtophys(ops->ctx, host_va + off);
		if (p == 0u || !venice_smmu_map_4k(ops, &st->gmu_smmu, (uint64_t)gmu_va + off, p, VENICE_PTE_GMU)) {
			if (ops->free_mem != NULL) {
				ops->free_mem(ops->ctx, host_va, aligned);
			}
			return false;
		}
	}
	uint32_t idx = st->gmu_block_count++;
	st->gmu_blocks[idx].gmu_va = gmu_va;
	st->gmu_blocks[idx].size = aligned;
	st->gmu_blocks[idx].host_va = host_va;
	if (idx_out != NULL) {
		*idx_out = idx;
	}
	return true;
}

static inline bool
venice_core_alloc_and_map(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t core_iova, uint32_t size,
    uintptr_t *va_out, uint32_t *alloc_out)
{
	uint32_t aligned = (size + 4095u) & ~4095u;
	uintptr_t host_va;

	if (aligned == 0u || (core_iova & 4095u) != 0u || aligned > VENICE_CORE_MAX_UCODE_BYTES ||
	    ops->alloc_mem == NULL || ops->kvtophys == NULL) {
		return false;
	}
	host_va = ops->alloc_mem(ops->ctx, aligned);
	if (host_va == 0u) {
		return false;
	}
	memset((void *)host_va, 0, aligned);
	uint64_t core_pte = ((st->feature_flags & VENICE_ADRENO_F_SMMU_WB) != 0u) ? VENICE_PTE_CORE_WB : VENICE_PTE_GMU;
	for (uint32_t off = 0u; off < aligned; off += 4096u) {
		uint64_t p = ops->kvtophys(ops->ctx, host_va + off);
		if (p == 0u || !venice_smmu_map_4k(ops, &st->core_smmu, (uint64_t)core_iova + off, p, core_pte)) {
			if (ops->free_mem != NULL) {
				ops->free_mem(ops->ctx, host_va, aligned);
			}
			return false;
		}
	}
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, host_va, aligned);
	}
	*va_out = host_va;
	*alloc_out = aligned;
	return true;
}

/* Count device mappings, including independent page tables. Host
 * kmem_alloc may round a 4 KiB allocation up to a larger XNU page. */
static inline uint64_t
venice_dma_buffer_bytes(const struct venice_adreno_state *st)
{
	uint64_t bytes = (uint64_t)st->sqe_alloc_size + st->aqe_alloc_size +
	    st->rb_alloc_size + st->scratch_alloc_size + st->pwrup_alloc_size;
	bytes += ((uint64_t)st->gmu_smmu.table_count + st->core_smmu.table_count +
	    st->lpac_smmu.table_count + st->sec_smmu.table_count) * 4096u;
	if (st->v70_ctxq_va != 0u) bytes += 4096u;
	if (st->v70_memstore_va != 0u) bytes += 4096u;
	if (st->v70_ib_va != 0u) bytes += 4096u;
	for (uint32_t i = 0; i < st->hfi_mem_alloc_count && i < VENICE_MAX_HFI_MEM_ALLOCS; ++i) {
		const struct venice_hfi_mem_alloc *a = &st->hfi_mem_allocs[i];
		if (a->valid && !a->is_secure && a->host_va != 0u) bytes += a->size;
	}
	for (uint32_t i = 0; i < VENICE_TYPE5_REC_COUNT; ++i) {
		if (st->type5.rec[i].allocated && !st->type5.rec[i].quarantined) {
			bytes += st->type5.rec[i].size;
		}
	}
	for (uint32_t i = 0; i < st->gmu_block_count && i < VENICE_MAX_GMU_BLOCKS; ++i) {
		if (st->gmu_blocks[i].host_va != 0u) bytes += st->gmu_blocks[i].size;
	}
	return bytes;
}

static inline void
venice_gmu_free_allocations(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	if (ops == NULL || ops->free_mem == NULL || st == NULL || st->dma_retained || st->hfi_gpu_fault_seen) {
		return;
	}
	if (st->sqe_va != 0u) {
		ops->free_mem(ops->ctx, st->sqe_va, st->sqe_alloc_size);
		st->sqe_va = 0u;
		st->sqe_alloc_size = 0u;
	}
	if (st->aqe_va != 0u) {
		ops->free_mem(ops->ctx, st->aqe_va, st->aqe_alloc_size);
		st->aqe_va = 0u;
		st->aqe_alloc_size = 0u;
	}
	if (st->pwrup_va != 0u) {
		ops->free_mem(ops->ctx, st->pwrup_va, st->pwrup_alloc_size);
		st->pwrup_va = 0u;
		st->pwrup_alloc_size = 0u;
	}
	if (st->rb_va != 0u) {
		ops->free_mem(ops->ctx, st->rb_va, st->rb_alloc_size);
		st->rb_va = 0u;
		st->rb_alloc_size = 0u;
	}
	if (st->scratch_va != 0u) {
		ops->free_mem(ops->ctx, st->scratch_va, st->scratch_alloc_size);
		st->scratch_va = 0u;
		st->scratch_alloc_size = 0u;
	}
	if (st->v70_ctxq_va != 0u) {
		ops->free_mem(ops->ctx, st->v70_ctxq_va, 4096u);
		st->v70_ctxq_va = 0u;
	}
	if (st->v70_memstore_va != 0u) {
		ops->free_mem(ops->ctx, st->v70_memstore_va, 4096u);
		st->v70_memstore_va = 0u;
	}
	if (st->v70_ib_va != 0u) {
		ops->free_mem(ops->ctx, st->v70_ib_va, 4096u);
		st->v70_ib_va = 0u;
	}
	venice_smmu_free_space(ops, &st->core_smmu);
	for (uint32_t i = 0u; i < st->hfi_mem_alloc_count && i < VENICE_MAX_HFI_MEM_ALLOCS; i++) {
		if (st->hfi_mem_allocs[i].valid && !st->hfi_mem_allocs[i].is_secure &&
		    st->hfi_mem_allocs[i].host_va != 0u) {
			ops->free_mem(ops->ctx, st->hfi_mem_allocs[i].host_va, st->hfi_mem_allocs[i].size);
			st->hfi_mem_allocs[i].host_va = 0u;
		}
		if (!st->hfi_mem_allocs[i].is_secure) {
			st->hfi_mem_allocs[i].valid = false;
		}
	}
	if (st->sec_quarantined_count == 0u) {
		st->hfi_mem_alloc_count = 0u;
	}
	st->gmu_dyn_next_va = 0u;
	st->core_dyn_next_va = 0ULL;
	for (uint32_t i = 0u; i < st->gmu_block_count; i++) {
		if (st->gmu_blocks[i].host_va != 0u) {
			ops->free_mem(ops->ctx, st->gmu_blocks[i].host_va, st->gmu_blocks[i].size);
			st->gmu_blocks[i].host_va = 0u;
		}
	}
	st->gmu_block_count = 0u;
	venice_smmu_free_space(ops, &st->gmu_smmu);
	st->hfi_block_idx = UINT32_MAX;
	st->log_block_idx = UINT32_MAX;
	st->vrb_block_idx = UINT32_MAX;
	st->ctx_block_idx = UINT32_MAX;
	st->trace_block_idx = UINT32_MAX;
	st->warmboot_idx[0] = st->warmboot_idx[1] = UINT32_MAX;
	st->warmboot_active = 0u;
	st->warmboot_supported = false;
	st->sqe_size = st->aqe_size = 0u;
	st->rb_wptr = 0u;
	st->gmu_fw_loaded = false;
	st->core_ucode_loaded = false;
}

static inline uint32_t
venice_pm4_odd_parity(uint32_t v)
{
	return (0x9669u >> (0xfu & (v ^ (v >> 4) ^ (v >> 8) ^ (v >> 12) ^
	    (v >> 16) ^ (v >> 20) ^ (v >> 24) ^ (v >> 28)))) & 1u;
}

static inline uint32_t
venice_pm4_type7(uint32_t opcode, uint32_t words)
{
	return (7u << 28) | (words & 0x7fffu) | (venice_pm4_odd_parity(words) << 15) |
	    ((opcode & 0x7fu) << 16) | (venice_pm4_odd_parity(opcode) << 23);
}

/* msm_kgsl gen8_rb_start 0x4fa48..0x4fa98 and gen8_cp_init_cmds
 * 0x4cb38..0x4cb84 use the same ten words, including the list GPU VA. */
static inline void
venice_cp_init_words(uint32_t *cmd, uint64_t list_va)
{
	cmd[0] = venice_pm4_type7(VENICE_CP_SET_MARKER, 1u);
	cmd[1] = 0x08000000u;
	cmd[2] = venice_pm4_type7(VENICE_CP_ME_INIT, 7u);
	cmd[3] = 0x14bu;
	cmd[4] = 3u;
	cmd[5] = 0x20000000u;
	cmd[6] = 2u;
	cmd[7] = (uint32_t)list_va;
	cmd[8] = (uint32_t)(list_va >> 32);
	cmd[9] = 0x80000000u;
}

static inline bool
venice_cp_pages_match(const struct venice_adreno_probe_ops *ops,
    const struct venice_smmu_space *sp, uint64_t addr, uintptr_t host, uint32_t bytes)
{
	if (addr == 0u || host == 0u || bytes == 0u || (bytes & 4095u) != 0u ||
	    (addr & 4095u) != 0u || ops->kvtophys == NULL) {
		return false;
	}
	for (uint32_t off = 0u; off < bytes; off += 4096u) {
		uint64_t pte = venice_smmu_lookup_pte(sp, addr + off);
		uint64_t phys = ops->kvtophys(ops->ctx, host + off);
		if ((pte & 3u) != 3u || phys == 0u || (pte & VENICE_PTE_ADDR_MASK) != phys) {
			return false;
		}
	}
	return true;
}

/* M261DB R646: type 1, id 29 is firmware ring 3. Verify the GPU
 * and GMU views point to the same backing pages before CP_INIT. */
static inline const struct venice_hfi_mem_alloc *
venice_cp_rb3(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st)
{
	for (uint32_t i = 0u; i < st->hfi_mem_alloc_count; ++i) {
		const struct venice_hfi_mem_alloc *a = &st->hfi_mem_allocs[i];
		if (a->valid && a->mem_type == 1u && a->id == 29u && a->size == VENICE_CORE_RB_SIZE &&
		    venice_cp_pages_match(ops, &st->core_smmu, a->gpu_va, a->host_va, a->size) &&
		    venice_cp_pages_match(ops, &st->gmu_smmu, a->gmu_va, a->host_va, a->size)) {
			return a;
		}
	}
	return NULL;
}

static inline uint32_t *
venice_hfi_queue_words_ptr(const struct venice_adreno_state *st, uint32_t q_idx)
{
	if (st == NULL || st->hfi_block_idx >= st->gmu_block_count || q_idx >= 3u) {
		return NULL;
	}
	uintptr_t base = st->gmu_blocks[st->hfi_block_idx].host_va;
	if (base == 0u || st->gmu_blocks[st->hfi_block_idx].size < VENICE_GMU_HFI_SIZE) {
		return NULL;
	}
	uint32_t q_off = (uint32_t)(((sizeof(struct venice_hfi_table) + 15u) / 16u) * 16u);
	return (uint32_t *)(base + q_off + (4u * VENICE_GMU_HFI_QUEUE_WORDS) * q_idx);
}

static inline uint32_t
venice_bcm_tcs_cmd(bool commit, uint32_t x, uint32_t y)
{
	uint32_t xv = (x > 0x3fffu) ? 0x3fffu : x;
	uint32_t yv = (y > 0x3fffu) ? 0x3fffu : y;
	uint32_t valid = (xv != 0u || yv != 0u) ? (1u << 29) : 0u;
	uint32_t wait = commit ? (1u << 30) : 0u;
	return wait | valid | (xv << 14) | yv;
}

static inline uint32_t
venice_bcm_div_votes(uint32_t kbps, uint32_t width, uint32_t bw_div, uint32_t unit)
{
	if (kbps == 0u || width == 0u || bw_div == 0u || unit == 0u) {
		return 0u;
	}
	uint64_t scaled = (((uint64_t)kbps * (uint64_t)width) / (uint64_t)bw_div) * 1000ULL;
	uint64_t v = scaled / (uint64_t)unit;
	if (v == 0ULL && scaled != 0ULL) {
		v = 1ULL;
	}
	if (v > 0x3fffULL) {
		v = 0x3fffULL;
	}
	return (uint32_t)v;
}

/*
 * Build SM8950 HFI_MSG_BW_TABLE (3) matching adreno_rpmh_build_bw_table_cmd +
 * adreno_rpmh_build_bw_votes in msm_kgsl.ko (160 dwords / 0x280 bytes).
 */
static inline void
venice_build_sm8950_bw_table(const struct venice_adreno_probe_ops *ops, uintptr_t cmddb_va,
    uint32_t bw_tbl[160], uint32_t *ddr_wait_out)
{
	/* SM8950 android.fdt qcom,bus-table-ddr (12 levels, kBps) & qcom,bus-table-cnoc (2 levels) */
	static const uint32_t ddr_kbps[12] = {
		0x00000000u, 0x00209a8eu, 0x0050a524u, 0x005caf6au,
		0x0065ce03u, 0x007cb163u, 0x00a3140cu, 0x00bdf5c2u,
		0x00dbb3e5u, 0x00fbc520u, 0x011ce903u, 0x013ddf1fu,
	};
	static const uint32_t cnoc_kbps[2] = { 0x00000000u, 0x00000064u };
	static const char *const ddr_names[3] = { "SH0", "MC0", "ACV" };
	static const uint32_t ddr_bw_div[3] = { 32u, 4u, 1u };

	memset(bw_tbl, 0, 160u * sizeof(uint32_t));

	uint32_t ddr_addr[3] = { 0u, 0u, 0u }, ddr_unit[3] = { 1000u, 1000u, 1u };
	uint16_t ddr_width[3] = { 8u, 4u, 1u };
	uint8_t ddr_vcd[3] = { 0u, 1u, 2u };
	for (uint32_t i = 0u; i < 3u; i++) {
		if (ops != NULL && ops->cmd_db_bcm != NULL && cmddb_va != 0u) {
			ddr_addr[i] = ops->cmd_db_bcm(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
			    ddr_names[i], &ddr_unit[i], &ddr_width[i], &ddr_vcd[i]);
		}
	}

	uint32_t cn0_addr = 0u, cn0_unit = 1000u;
	uint16_t cn0_width = 4u;
	uint8_t cn0_vcd = 0u;
	if (ops != NULL && ops->cmd_db_bcm != NULL && cmddb_va != 0u) {
		cn0_addr = ops->cmd_db_bcm(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
		    "CN0", &cn0_unit, &cn0_width, &cn0_vcd);
	}

	uint32_t ddr_wait_mask = 0u;
	bool ddr_wait[3] = { false, false, true };
	for (uint32_t i = 0u; i < 3u; i++) {
		if (i == 2u || ddr_vcd[i] != ddr_vcd[i + 1u]) {
			ddr_wait[i] = true;
			ddr_wait_mask |= (1u << i);
		}
	}

	bw_tbl[1] = 12u;              /* +0x04: ddr_cmds_num (12 levels) */
	bw_tbl[2] = 1u;               /* +0x08: cnoc_bus_num (1 bus: CN0) */
	bw_tbl[3] = 3u;               /* +0x0c: ddr_bus_num (3 buses: SH0, MC0, ACV) */
	bw_tbl[4] = 2u;               /* +0x10: cnoc_cmds_num (2 levels) */
	bw_tbl[5] = ddr_wait_mask;    /* +0x14: ddr_wait_mask */
	bw_tbl[6] = cn0_addr;         /* +0x18: cnoc_bus_list[0] = CN0 */

	for (uint32_t l = 0u; l < 2u; l++) {
		uint32_t y = venice_bcm_div_votes(cnoc_kbps[l], cn0_width, 4u, cn0_unit);
		bw_tbl[12u + l * 6u] = venice_bcm_tcs_cmd(true, 0u, y); /* +0x30..: cnoc_cmds[l][0] */
	}

	for (uint32_t i = 0u; i < 3u; i++) {
		bw_tbl[24u + i] = ddr_addr[i]; /* +0x60..: ddr_bus_list[0..2] */
	}
	for (uint32_t l = 0u; l < 12u; l++) {
		for (uint32_t b = 0u; b < 3u; b++) {
			uint32_t cmd_val;
			if (b == 2u) {
				/* ACV BCM: enable mask 4 above low levels, else wait bit only on off/low */
				uint32_t acv_y = (l >= 4u) ? 4u : 0u;
				cmd_val = venice_bcm_tcs_cmd(ddr_wait[b], 0u, acv_y);
			} else {
				uint32_t y = venice_bcm_div_votes(ddr_kbps[l], ddr_width[b],
				    ddr_bw_div[b], ddr_unit[b]);
				cmd_val = venice_bcm_tcs_cmd(ddr_wait[b], 0u, y);
			}
			bw_tbl[32u + l * 8u + b] = cmd_val; /* +0x80..: ddr_cmds[l][b] */
		}
	}
	if (ddr_wait_out != NULL) {
		*ddr_wait_out = ddr_wait_mask;
	}
}

static inline bool
venice_smmu_tlbi_cb(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t ctx)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || st == NULL ||
	    st->smmu_va == 0u || st->smmu_pages == 0u || st->smmu_page == 0u ||
	    (ctx != VENICE_SMMU_CORE_CTX && ctx != VENICE_SMMU_GMU_CTX)) {
		return false;
	}
	uintptr_t cb_off = (uintptr_t)(st->smmu_pages + ctx) * (uintptr_t)st->smmu_page;
	if (cb_off + st->smmu_page > VENICE_SMMU_SIZE) {
		return false;
	}
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBIASID, ctx);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBSYNC, 1u);
	return venice_adreno_wait_bits(ops, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBSTATUS, 1u, 0u, 200u, 50u);
}

static inline bool
venice_hfi_write_cmdq(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t hdr, const uint32_t *words, uint32_t dwords)
{
	if (ops == NULL || ops->wr32 == NULL || st == NULL ||
	    st->hfi_broken || st->hfi_gpu_fault_seen || st->dma_retained ||
	    st->hfi_block_idx >= st->gmu_block_count || st->gmu_va == 0u ||
	    words == NULL || dwords == 0u || dwords > 200u) {
		return false;
	}
	struct venice_hfi_table *htbl = (struct venice_hfi_table *)st->gmu_blocks[st->hfi_block_idx].host_va;
	if (htbl == NULL) {
		return false;
	}
	struct venice_hfi_queue *cmdq = &htbl->queue[0];
	uint32_t *cmd_buf = venice_hfi_queue_words_ptr(st, 0u);
	if (cmd_buf == NULL) {
		return false;
	}
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)cmdq, sizeof(*cmdq));
	}
	if (cmdq->words != VENICE_GMU_HFI_QUEUE_WORDS || cmdq->read >= cmdq->words ||
	    cmdq->write >= cmdq->words || ((cmdq->read | cmdq->write) & 3u) != 0u) {
		return false;
	}
	/* gen8_hfi_queue_write pads every HFI packet to a 4-dword boundary with 0xfafafafa */
	uint32_t padded = (dwords + 3u) & ~3u;
	uint32_t room = (cmdq->read + cmdq->words - cmdq->write - 1u) % cmdq->words;
	if (padded > room) {
		return false;
	}
	uint32_t wr_idx = cmdq->write % cmdq->words;
	for (uint32_t i = 0u; i < padded; i++) {
		uint32_t w = (i == 0u) ? hdr : (i < dwords ? words[i] : 0xfafafafau);
		cmd_buf[(wr_idx + i) % cmdq->words] = w;
	}
	cmdq->write = (wr_idx + padded) % cmdq->words;
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)htbl, VENICE_GMU_HFI_SIZE);
	}
	/* Ring GMU HFI doorbell bit 0 */
	ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_SET, 1u);
	return true;
}

#include "venice_hfi_policy.h"
#include "venice_scm_smmu_v68.h"

/*
 * Handles HFI_F2H_MSG_MEM_ALLOC (0x14) from GMU firmware per msm_kgsl.ko
 * adreno_hwsched_process_mem_alloc (0x71b10) and send_start_msg (0x63c8c).
 */
static inline bool
venice_hfi_handle_mem_alloc(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t r_hdr, const uint32_t *pkt_words, uint32_t pkt_dwords)
{
	if (!ops || !st || st->hfi_broken || st->hfi_gpu_fault_seen || st->dma_retained) return false;
	if (!pkt_words || pkt_dwords < 10u || pkt_dwords > 11u || pkt_words[0] != r_hdr ||
	    ((r_hdr >> 8) & 255u) != pkt_dwords || (r_hdr & 255u) != VENICE_HFI_MSG_MEM_ALLOC ||
	    (((r_hdr >> 16) & 15u) != 0u && ((r_hdr >> 16) & 15u) != 2u))
		return venice_hfi_refuse(ops, st, "header", 0u);
	/* v0 supplied eight descriptor words, v1 supplies nine, both ACK
	 * formats include nine. Never read a descriptor from queue padding. */
	uint32_t ver = pkt_words[1];
	if (ver > 1u || pkt_dwords != 10u + ver)
		return venice_hfi_refuse(ops, st, "version_length", 0u);
	uint32_t desc[9] = {0};
	memcpy(desc, pkt_words + 2, (pkt_dwords - 2u) * sizeof(*desc));
	uint32_t flags = desc[2], mem_type = desc[3], id = desc[5];
	uint32_t req_size = desc[7], va_align_word = desc[8];
	/* v68: Real Type 5 (0x1007 GFX_SECURE) protected allocator on CB3 */
	if (mem_type == VENICE_HFI_CSW_PRIV_SECURE || (flags & VENICE_HFI_GFX_SECURE) != 0u) {
		return venice_hfi_handle_type5_alloc(ops, st, r_hdr, ver, desc);
	}
	const char *error = venice_hfi_ordinary_policy(mem_type, flags, req_size, va_align_word);
	if (error) return venice_hfi_refuse(ops, st, error, mem_type);
	if (st->hfi_mem_alloc_count > VENICE_MAX_HFI_MEM_ALLOCS ||
	    st->gmu_block_count > VENICE_MAX_GMU_BLOCKS ||
	    st->gmu_smmu.table_count > VENICE_MAX_SMMU_TABLES ||
	    st->core_smmu.table_count > VENICE_MAX_SMMU_TABLES)
		return venice_hfi_refuse(ops, st, "registry", mem_type);

	bool map_gpu = (flags & VENICE_HFI_GFX_ACCESS) != 0;
	bool map_gmu = (flags & VENICE_HFI_GMU_ACCESS) != 0;
	bool cache = (flags & VENICE_HFI_GMU_CACHEABLE) != 0;
	uint64_t gpu_pte = venice_hfi_pte(flags, false, (st->feature_flags & VENICE_ADRENO_F_SMMU_WB) ?
	    VENICE_PTE_CORE_WB : VENICE_PTE_GMU);
	uint64_t gmu_pte = venice_hfi_pte(flags, true, VENICE_PTE_GMU);
	struct venice_hfi_mem_alloc *entry = NULL;
	for (uint32_t i = 0; i < st->hfi_mem_alloc_count; ++i) {
		struct venice_hfi_mem_alloc *a = &st->hfi_mem_allocs[i];
		if (a->valid && a->is_secure) continue;
		if (!a->valid || (a->flags & ~VENICE_HFI_NORMAL_FLAGS) || a->mem_type == VENICE_HFI_CSW_PRIV_SECURE)
			return venice_hfi_refuse(ops, st, "registry", mem_type);
		if (a->mem_type != mem_type || a->id != id) continue;
		if (entry || !venice_hfi_entry_matches(ops, st, a, flags, req_size, va_align_word,
		    ver, gpu_pte, gmu_pte)) return venice_hfi_refuse(ops, st, "reuse_mismatch", mem_type);
		entry = a;
	}
	if (!entry) {
		uint32_t aligned = (req_size + 4095u) & ~4095u;
		if (st->hfi_mem_alloc_count == VENICE_MAX_HFI_MEM_ALLOCS ||
		    !ops->alloc_mem || !ops->kvtophys || !ops->free_mem)
			return venice_hfi_refuse(ops, st, "capacity", mem_type);
		uint64_t gpu_align = venice_hfi_alignment(va_align_word >> 8);
		uint64_t gmu_align = venice_hfi_alignment(va_align_word & 255u);
		uint64_t alloc_gpu_va = 0, alloc_gmu_va = 0;
		if (map_gpu) {
			uint64_t next = st->core_dyn_next_va ? st->core_dyn_next_va : VENICE_CORE_DYN_VA_BASE;
			if (next < VENICE_CORE_DYN_VA_BASE || next >= VENICE_CORE_DYN_VA_LIMIT)
				return venice_hfi_refuse(ops, st, "gpu_window", mem_type);
			alloc_gpu_va = (next + gpu_align - 1u) & ~(gpu_align - 1u);
			if (alloc_gpu_va + aligned > VENICE_CORE_DYN_VA_LIMIT)
				return venice_hfi_refuse(ops, st, "gpu_window", mem_type);
		}
		if (map_gmu) {
			uint64_t next = cache ? venice_hfi_cache_top(st) :
			    (st->gmu_dyn_next_va ? st->gmu_dyn_next_va : VENICE_GMU_DYN_VA_BASE);
			alloc_gmu_va = (next + gmu_align - 1u) & ~(gmu_align - 1u);
			if (cache && (alloc_gmu_va < VENICE_WB_CACHE_FIRST ||
			    alloc_gmu_va + aligned > VENICE_WB_CACHE_LIMIT || alloc_gmu_va + aligned > VENICE_CORE_RB_VA))
				return venice_hfi_refuse(ops, st, "cache_window", mem_type);
			if (!cache && (next < VENICE_GMU_DYN_VA_BASE || alloc_gmu_va + aligned > VENICE_GMU_DYN_VA_LIMIT))
				return venice_hfi_refuse(ops, st, "gmu_window", mem_type);
		}
		/* Reject a collision before creating even the first mapping. */
		for (uint32_t off = 0; off < aligned; off += 4096u) {
			if ((map_gpu && venice_smmu_lookup_pte(&st->core_smmu, alloc_gpu_va + off)) ||
			    (map_gmu && venice_smmu_lookup_pte(&st->gmu_smmu, alloc_gmu_va + off)) ||
			    (cache && venice_smmu_lookup_pte(&st->core_smmu, alloc_gmu_va + off)))
				return venice_hfi_refuse(ops, st, "collision", mem_type);
		}
		uintptr_t host_va = ops->alloc_mem(ops->ctx, aligned);
		if (!host_va) return venice_hfi_refuse(ops, st, "oom", mem_type);
		memset((void *)host_va, 0, aligned);
		if (ops->cache_flush) ops->cache_flush(ops->ctx, host_va, aligned);
		/* Record ownership before publishing any PTE. On a partial map or
		 * TLBI failure the PA must not be recycled under a live translation. */
		entry = &st->hfi_mem_allocs[st->hfi_mem_alloc_count++];
		entry->valid = true;
		entry->mem_type = mem_type;
		entry->id = id;
		entry->flags = flags;
		entry->size = aligned;
		entry->request_bytes = req_size;
		entry->align = va_align_word;
		entry->version = ver;
		entry->gmu_va = (uint32_t)alloc_gmu_va;
		entry->gpu_va = alloc_gpu_va;
		entry->host_va = host_va;
		for (uint32_t off = 0; off < aligned; off += 4096u) {
			uint64_t phys = ops->kvtophys(ops->ctx, host_va + off);
			if (!phys || (phys & ~VENICE_PTE_ADDR_MASK) ||
			    (map_gpu && !venice_smmu_map_4k(ops, &st->core_smmu, alloc_gpu_va + off, phys, gpu_pte)) ||
			    (map_gmu && !venice_smmu_map_4k(ops, &st->gmu_smmu, alloc_gmu_va + off, phys, gmu_pte))) {
				st->dma_retained = true;
				return venice_hfi_refuse(ops, st, "mapping", mem_type);
			}
		}
		if (map_gmu) {
			venice_smmu_flush_tables(ops, &st->gmu_smmu);
			if (st->gmu_space_is_on && !venice_smmu_tlbi_cb(ops, st, VENICE_SMMU_GMU_CTX)) {
				st->dma_retained = true;
				return venice_hfi_refuse(ops, st, "gmu_tlb", mem_type);
			}
			if (!cache) st->gmu_dyn_next_va = (uint32_t)(alloc_gmu_va + aligned);
		}
		if (map_gpu) {
			venice_smmu_flush_tables(ops, &st->core_smmu);
			if (st->core_space_is_on && !venice_smmu_tlbi_cb(ops, st, VENICE_SMMU_CORE_CTX)) {
				st->dma_retained = true;
				return venice_hfi_refuse(ops, st, "gpu_tlb", mem_type);
			}
			st->core_dyn_next_va = alloc_gpu_va + aligned;
		}
	}

	desc[0] = (uint32_t)(entry->gpu_va & 0xffffffffu);
	desc[1] = (uint32_t)(entry->gpu_va >> 32);
	desc[4] = desc[5]; /* send_start_msg / adreno_hwsched_process_mem_alloc sets desc[4] = id */
	desc[6] = entry->gmu_va;

	uint32_t reply_words[11];
	uint32_t reply_seq = (++st->hfi_seq) & 0xfffu;
	if (reply_seq == 0u) {
		reply_seq = (++st->hfi_seq) & 0xfffu;
	}
	uint32_t reply_hdr = VENICE_HFI_MSG_MEM_ALLOC | (11u << 8) |
	    (VENICE_HFI_ACK_TYPE << 16) | (reply_seq << 20);
	reply_words[0] = reply_hdr;
	reply_words[1] = r_hdr;
	memcpy(&reply_words[2], desc, 9u * sizeof(uint32_t));
	if (!venice_hfi_write_cmdq(ops, st, reply_hdr, reply_words, 11u)) {
		return venice_hfi_refuse(ops, st, "queue", mem_type);
	}
	char dbg[160];
	if (ops->p2s_spin_us) {
		/* Only version, lengths and memory kind. Do not log
		 * packet contents or addresses. The ACK has already been sent. */
		(void)snprintf(dbg, sizeof(dbg),
		    "VENICE-ADRENO: hfi_alloc_format ver=%u req_dw=%u ack_dw=%u type=%u size=0x%x allocated=0x%x\n",
		    ver, pkt_dwords, (reply_hdr >> 8) & 0xffu, mem_type, req_size, entry->size);
	} else {
		(void)snprintf(dbg, sizeof(dbg),
		    "VENICE-ADRENO: hfi_mem_alloc type=%u id=%u flags=0x%x size=0x%x gpu=0x%llx gmu=0x%x\n",
		    mem_type, id, flags, entry->size, (unsigned long long)entry->gpu_va, entry->gmu_va);
	}
	venice_adreno_emit_line(ops, dbg);
	return true;
}

static inline bool
venice_hfi_handle_perfcnt(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t r_hdr, const uint32_t *pkt, uint32_t r_dwords)
{
	if (ops == NULL || st == NULL || pkt == NULL || r_dwords < 3u) {
		return false;
	}
	uint32_t group_id = pkt[1];
	uint32_t countable = pkt[2];
	uint32_t lo_off = 0u, hi_off = 0u;
	bool found = false;
	uint32_t grp_slot = 0u;
	for (uint32_t i = 0u; i < st->perfcnt_alloc_count && i < 32u; i++) {
		if (st->perfcnt_allocs[i].group_id == (uint16_t)group_id) {
			if (st->perfcnt_allocs[i].countable == (uint16_t)countable) {
				lo_off = st->perfcnt_allocs[i].lo_off;
				hi_off = st->perfcnt_allocs[i].hi_off;
				found = true;
				break;
			}
			grp_slot++;
		}
	}
	if (!found) {
		/* Byte offsets (dword_reg << 2) from msm_kgsl.ko gen8_perfcounter_groups */
		static const uint32_t gbif_regs[8][2] = {
			{ 0x3cc6u << 2, 0x3cc7u << 2 },
			{ 0x3cc8u << 2, 0x3cc9u << 2 },
			{ 0x3ccau << 2, 0x3ccbu << 2 },
			{ 0x3cccu << 2, 0x3ccdu << 2 },
			{ 0x3cceu << 2, 0x3ccfu << 2 },
			{ 0x3cd0u << 2, 0x3cd1u << 2 },
			{ 0x3cd2u << 2, 0x3cd3u << 2 },
			{ 0x3cd4u << 2, 0x3cd5u << 2 },
		};
		static const uint32_t gbif_pwr_regs[3][2] = {
			{ 0x3ce0u << 2, 0x3ce3u << 2 },
			{ 0x3ce1u << 2, 0x3ce4u << 2 },
			{ 0x3ce2u << 2, 0x3ce5u << 2 },
		};
		if (group_id == 13u) { /* GBIF (8 counters) */
			uint32_t s = grp_slot % 8u;
			lo_off = gbif_regs[s][0];
			hi_off = gbif_regs[s][1];
		} else if (group_id == 14u) { /* GBIF_PWR (3 counters) */
			uint32_t s = grp_slot % 3u;
			lo_off = gbif_pwr_regs[s][0];
			hi_off = gbif_pwr_regs[s][1];
		} else if (group_id == 27u) { /* ALWAYSON */
			lo_off = 0x8e7u << 2;
			hi_off = 0x8e8u << 2;
		} else if (group_id == 39u) { /* GMU_XOCLK */
			uint32_t s = grp_slot % 3u;
			lo_off = (0x1fca2u + s * 2u) << 2;
			hi_off = (0x1fca3u + s * 2u) << 2;
		} else if (group_id == 40u) { /* GMU_GMUCLK */
			uint32_t s = grp_slot % 6u;
			lo_off = (0x1fc60u + s * 2u) << 2;
			hi_off = (0x1fc61u + s * 2u) << 2;
		} else if (group_id == 41u) { /* GMU_PERF */
			uint32_t s = grp_slot % 6u;
			lo_off = (0x1f878u + s * 2u) << 2;
			hi_off = (0x1f879u + s * 2u) << 2;
		}
		if (lo_off != 0u && st->perfcnt_alloc_count < 32u) {
			uint32_t idx = st->perfcnt_alloc_count++;
			st->perfcnt_allocs[idx].group_id = (uint16_t)group_id;
			st->perfcnt_allocs[idx].countable = (uint16_t)countable;
			st->perfcnt_allocs[idx].lo_off = lo_off;
			st->perfcnt_allocs[idx].hi_off = hi_off;
		}
	}
	uint32_t reply_seq = (++st->hfi_seq) & 0xfffu;
	if (reply_seq == 0u) {
		reply_seq = (++st->hfi_seq) & 0xfffu;
	}
	/* send_start_msg (0x63b84) replies to F2H 0x6e with 6 dwords: hdr, r_hdr, pkt[1], pkt[2], lo<<2, hi<<2 */
	uint32_t reply_hdr = VENICE_HFI_MSG_PERF_COUNTER_REQ | (6u << 8) |
	    (VENICE_HFI_ACK_TYPE << 16) | (reply_seq << 20);
	uint32_t reply_words[6] = {
		reply_hdr,
		r_hdr,
		group_id,
		countable,
		lo_off,
		hi_off,
	};
	if (!venice_hfi_write_cmdq(ops, st, reply_hdr, reply_words, 6u)) {
		return false;
	}
	char dbg[160];
	(void)snprintf(dbg, sizeof(dbg),
	    "VENICE-ADRENO: hfi_perfcnt grp=%u cnt=%u lo=0x%x hi=0x%x\n",
	    group_id, countable, lo_off, hi_off);
	venice_adreno_emit_line(ops, dbg);
	return true;
}

static inline const char *
venice_hfi_gpu_fault_name(uint32_t code)
{
	switch (code) {
	case 0x259u: return "misc_hang";
	case 0x25au: return "cp_fault";
	case 0x25eu: return "cp_hw_error"; /* R603: CP_GLOBAL_STATUS bit 16 */
	case 0x26bu: return "cp_lpac_illegal_inst"; /* GMU_CP_LPAC_ILLEGAL_INST_ERROR (619) */
	case 0x26du: return "sw_fuse";
	case 0x276u: return "timeout";
	default: return "unknown";
	}
}

static inline void
venice_hfi_log_gpu_fault(const struct venice_adreno_probe_ops *ops,
    const uint32_t *msg_buf, uint32_t qwords, uint32_t ridx,
    uint32_t r_dwords, uint32_t r_seq)
{
	if (ops == NULL || msg_buf == NULL || qwords == 0u || r_dwords == 0u) {
		return;
	}
	uint32_t n = (r_dwords <= qwords) ? r_dwords : qwords;
	if (n > 255u) {
		n = 255u;
	}
	uint32_t hdr_n = (n < 9u) ? n : 9u;
	uint32_t h[9] = {0};
	for (uint32_t i = 0u; i < hdr_n; i++) {
		h[i] = msg_buf[(ridx + i) % qwords];
	}
	uint32_t fcode = (n > 8u) ? h[8] : 0u;
	char line[240];
	(void)snprintf(line, sizeof(line),
	    "VENICE-ADRENO: hfi_gpu_fault dw=%u seq=%u hdr=[0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x] fault_code=0x%x name=%s\n",
	    n, r_seq, h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7], h[8],
	    fcode, venice_hfi_gpu_fault_name(fcode));
	venice_adreno_emit_line(ops, line);

	/*
	 * gen81400_gmu.bin 0xa378..0xa442 packs TLV sub-records starting at dword 9:
	 * {uint16_t type, uint16_t len_dwords} + payload words (type 1=0x5318 ctx,
	 * type 4=0x5336 subtype, type 3=0x5360 on fault_code 0x25a, plus 0x5384 pipe/ring dump).
	 * Emit parsed TLVs when lengths fit cleanly, then dump any unparsed tail raw so every
	 * single dword of a 94-dword fault record is visible over CDC without growing pkt_buf[32].
	 */
	uint32_t off = 9u;
	for (uint32_t tlv = 0u; tlv < 16u && off < n; tlv++) {
		uint32_t tag = msg_buf[(ridx + off) % qwords];
		uint32_t t_type = tag & 0xffffu;
		uint32_t t_len = (tag >> 16) & 0xffffu;
		if (t_type == 0u || t_type > 0xffu || t_len == 0u || t_len > (n - off - 1u)) {
			break;
		}
		uint32_t show = (t_len < 8u) ? t_len : 8u;
		int pos = snprintf(line, sizeof(line),
		    "VENICE-ADRENO: hfi_gpu_fault_tlv idx=%u off=%u tag=0x%08x type=%u len=%u w=[",
		    tlv, off, tag, t_type, t_len);
		for (uint32_t j = 0u; j < show && pos > 0 && (size_t)pos + 14u < sizeof(line); j++) {
			pos += snprintf(line + pos, sizeof(line) - (size_t)pos,
			    "%s0x%x", j > 0u ? " " : "", msg_buf[(ridx + off + 1u + j) % qwords]);
		}
		if (pos > 0 && (size_t)pos + 3u < sizeof(line)) {
			(void)snprintf(line + pos, sizeof(line) - (size_t)pos, "]\n");
		}
		venice_adreno_emit_line(ops, line);
		for (uint32_t j = 8u; j < t_len; j += 8u) {
			uint32_t c = ((t_len - j) < 8u) ? (t_len - j) : 8u;
			int rpos = snprintf(line, sizeof(line),
			    "VENICE-ADRENO: hfi_gpu_fault_tlv_more idx=%u off=%u:", tlv, off + 1u + j);
			for (uint32_t k = 0u; k < c && rpos > 0 && (size_t)rpos + 13u < sizeof(line); k++) {
				rpos += snprintf(line + rpos, sizeof(line) - (size_t)rpos,
				    " 0x%08x", msg_buf[(ridx + off + 1u + j + k) % qwords]);
			}
			if (rpos > 0 && (size_t)rpos + 2u < sizeof(line)) {
				(void)snprintf(line + rpos, sizeof(line) - (size_t)rpos, "\n");
			}
			venice_adreno_emit_line(ops, line);
		}
		off += 1u + t_len;
	}
	for (; off < n; off += 8u) {
		uint32_t c = ((n - off) < 8u) ? (n - off) : 8u;
		int rpos = snprintf(line, sizeof(line),
		    "VENICE-ADRENO: hfi_gpu_fault_raw[%u..%u]:", off, off + c - 1u);
		for (uint32_t k = 0u; k < c && rpos > 0 && (size_t)rpos + 13u < sizeof(line); k++) {
			rpos += snprintf(line + rpos, sizeof(line) - (size_t)rpos,
			    " 0x%08x", msg_buf[(ridx + off + k) % qwords]);
		}
		if (rpos > 0 && (size_t)rpos + 2u < sizeof(line)) {
			(void)snprintf(line + rpos, sizeof(line) - (size_t)rpos, "\n");
		}
		venice_adreno_emit_line(ops, line);
	}
}

static inline void
venice_v88_on_gpu_fault(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st);

struct venice_sm8950_opp {
	uint32_t freq_khz;
	uint16_t vlvl;
	uint8_t bus_freq;
	uint8_t bus_min;
	uint8_t bus_max;
	uint32_t acd_level;
};

/* Ascending order (@25 -> @0) matching msm_kgsl.ko setup_gx_arc_votes (0x6c910) */
static const struct venice_sm8950_opp venice_sm8950_opps[26] = {
	{  125000u,  49u,  1u,  1u,  1u, 0xe82f5ffdu }, /* @25 */
	{  157000u,  50u,  1u,  1u,  3u, 0xe82f5ffdu }, /* @24 */
	{  190000u,  51u,  1u,  1u,  3u, 0xe82f5ffdu }, /* @23 */
	{  222000u,  52u,  1u,  1u,  3u, 0xe82f5ffdu }, /* @22 (initial-pwrlevel) */
	{  274000u,  54u,  2u,  1u,  3u, 0xe82f5ffdu }, /* @21 */
	{  325000u,  56u,  2u,  1u,  3u, 0xe82f5ffdu }, /* @20 */
	{  357000u,  59u,  3u,  2u,  5u, 0xe82f5ffdu }, /* @19 */
	{  390000u,  60u,  3u,  2u,  5u, 0xe82f5ffdu }, /* @18 */
	{  422000u,  64u,  3u,  2u,  5u, 0xe82f5ffdu }, /* @17 */
	{  461000u,  76u,  5u,  3u,  5u, 0xc02e5ffdu }, /* @16 */
	{  500000u,  80u,  5u,  3u,  5u, 0xc02d5ffdu }, /* @15 */
	{  539000u,  96u,  5u,  3u,  5u, 0xc02c5ffdu }, /* @14 */
	{  578000u, 128u,  5u,  3u,  5u, 0xe02a5ffdu }, /* @13 */
	{  636000u, 144u,  6u,  5u,  7u, 0x882f5ffdu }, /* @12 */
	{  693000u, 192u,  7u,  5u,  7u, 0x882e5ffdu }, /* @11 */
	{  759000u, 224u,  7u,  5u,  7u, 0xa82d5ffdu }, /* @10 */
	{  801000u, 225u,  7u,  5u,  9u, 0x882d5ffdu }, /* @9  */
	{  843000u, 256u,  7u,  5u,  9u, 0xa82c5ffdu }, /* @8  */
	{  951000u, 320u,  7u,  5u,  9u, 0xa82b5ffdu }, /* @7  */
	{ 1025000u, 384u,  9u,  6u, 11u, 0xa82b5ffdu }, /* @6  */
	{ 1126000u, 416u,  9u,  8u, 11u, 0xa82b5ffdu }, /* @5  */
	{ 1201000u, 417u, 10u, 10u, 11u, 0xa82b5ffdu }, /* @4  */
	{ 1275000u, 418u, 10u, 10u, 11u, 0xa82a5ffdu }, /* @3  */
	{ 1350000u, 448u, 11u, 11u, 11u, 0xa8295ffdu }, /* @2  */
	{ 1400000u, 449u, 11u, 11u, 11u, 0x88295ffdu }, /* @1  */
	{ 1450000u, 450u, 11u, 11u, 11u, 0x88295ffdu }, /* @0  */
};

static inline bool
venice_hfi_process_f2h_pkt(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t ctx_msg_id, uint32_t r_hdr,
    const uint32_t *pkt_buf, uint32_t r_dwords)
{
	uint32_t r_id = r_hdr & 0xffu;
	uint32_t r_type = (r_hdr >> 16) & 0xfu;
	uint32_t r_seq = (r_hdr >> 20) & 0xfffu;

	if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_MEM_ALLOC) {
		if (!venice_hfi_handle_mem_alloc(ops, st, r_hdr, pkt_buf, r_dwords)) {
			char dbg[160];
			(void)snprintf(dbg, sizeof(dbg),
			    "VENICE-ADRENO: hfi_mem_alloc_fail msg=%u r_hdr=0x%x dw=%u\n",
			    ctx_msg_id, r_hdr, r_dwords);
			venice_adreno_emit_line(ops, dbg);
			return false;
		}
		return true;
	}
	if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_PERF_COUNTER_REQ) {
		if (!venice_hfi_handle_perfcnt(ops, st, r_hdr, pkt_buf, r_dwords)) {
			char dbg[160];
			(void)snprintf(dbg, sizeof(dbg),
			    "VENICE-ADRENO: hfi_perfcnt_fail msg=%u r_hdr=0x%x dw=%u\n",
			    ctx_msg_id, r_hdr, r_dwords);
			venice_adreno_emit_line(ops, dbg);
			return false;
		}
		return true;
	}
	if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_PERF_COUNTER_PUT) {
		uint32_t grp = (r_dwords >= 2u) ? pkt_buf[1] : 0u;
		uint32_t cnt = (r_dwords >= 3u) ? pkt_buf[2] : 0u;
		st->perfcnt_put_count++;
		char dbg[160];
		(void)snprintf(dbg, sizeof(dbg),
		    "VENICE-ADRENO: hfi_perfcnt_put grp=%u cnt=%u seq=%u\n",
		    grp, cnt, r_seq);
		venice_adreno_emit_line(ops, dbg);
		return true;
	}
	if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_GPU_FAULT) {
		/* Already decoded directly from msg_buf prior to advancing msgq->read */
		st->hfi_gpu_fault_seen = true;
		st->hfi_broken = true;
		venice_v88_on_gpu_fault(ops, st);
		return false;
	}
	if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_TRACE_DATA) {
		st->msg9b_count++;
		st->msg9b_last_hdr = r_hdr;
		for (uint32_t k = 0u; k < 3u; k++) {
			st->msg9b_last_w[k] = (k + 1u < r_dwords) ? pkt_buf[k + 1u] : 0u;
		}
		return true;
	}
	if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_CLOCK_SET) {
		if (r_dwords >= 3u && pkt_buf[1] == 0u && pkt_buf[2] >= 1u && pkt_buf[2] <= 26u) {
			uint32_t opp = pkt_buf[2];
			uint32_t khz = venice_sm8950_opps[opp - 1u].freq_khz;
			st->current_opp = opp;
			st->current_core_hz = (uint64_t)khz * 1000ULL;
			st->clock_set_count++;
			if (st->clock_set_count <= 16u) {
				char dbg[128];
				(void)snprintf(dbg, sizeof(dbg),
				    "VENICE-ADRENO: hfi_clk_set opp=%u khz=%u n=%u\n",
				    opp, khz, st->clock_set_count);
				venice_adreno_emit_line(ops, dbg);
			}
		}
		return true;
	}
	if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_TS_RETIRE &&
	    ops != NULL && ops->fast_submit != 0u) {
		st->ts_retire_f2h_count++;
		if (ops->log_all != 0u) {
			char dbg[160];
			(void)snprintf(dbg, sizeof(dbg),
			    "VENICE-ADRENO: hfi_ts_retire id=%u dw=%u seq=%u n=%u\n",
			    r_id, r_dwords, r_seq, st->ts_retire_f2h_count);
			venice_adreno_emit_line(ops, dbg);
		}
		return true;
	}
	if (r_type != VENICE_HFI_ACK_TYPE &&
	    r_id != VENICE_HFI_MSG_CLOCK_SET &&
	    r_id != VENICE_HFI_MSG_ERR_NOTIFY) {
		st->f2h_skip_count++;
		if (ops->log_all != 0u || st->f2h_skip_count <= 16u ||
		    (st->f2h_skip_count % 100u) == 0u) {
			char dbg[160];
			(void)snprintf(dbg, sizeof(dbg),
			    "VENICE-ADRENO: hfi_f2h_skip id=%u type=%u dw=%u seq=%u n=%u\n",
			    r_id, r_type, r_dwords, r_seq, st->f2h_skip_count);
			venice_adreno_emit_line(ops, dbg);
		}
	}
	return true;
}

/*
 * v109: the GMU's debug queue (HFI queue[2], HFI_DBG_ID) was never read. msm graphics-kernel
 * (adreno_gen7_hwsched_hfi.c: hfi_f2h_main -> process_dbgq_irq) drains it together with the
 * message queue whenever HFI_IRQ_MSGQ_MASK BIT(0) | HFI_IRQ_DBGQ_MASK BIT(2) (adreno_hfi.h) is
 * raised. Here: an F2H_MSG_ERR (0x9a) packet is logged (rate-limited) and the rest discarded, the
 * read index is advanced to the write index, and INTR_INFO's DBGQ bit is cleared.
 */
#define VENICE_HFI_IRQ_MSGQ_MASK           (1u << 0)
#define VENICE_HFI_IRQ_DSPQ_MASK           (1u << 1)
#define VENICE_HFI_IRQ_DBGQ_MASK           (1u << 2)
#define VENICE_GMU_HFI_INTID               4464u /* android.fdt /soc/qcom,gmu@3d37000 "hfi": GIC_ESPI #368 (level-high) */
#define VENICE_GMU_IRQ_INTID               4465u /* android.fdt /soc/qcom,gmu@3d37000 "gmu": GIC_ESPI #369 (level-high) */
#define VENICE_GMU_IRQ_STORM_LIMIT         64u   /* consecutive hard IRQs without thread drain before temporary mask */
#define VENICE_GMU_IRQ_STORM_LIMIT_FAST    8u    /* < GIC_ESPI_STORM_LIMIT (16u) so gic_v3_irq never permanently masks 4464 */

static inline void
venice_hfi_flush_ring_slice(const struct venice_adreno_probe_ops *ops,
    const uint32_t *ring_buf, uint32_t ring_words, uint32_t start_idx, uint32_t dword_count)
{
	if (ops == NULL || ring_buf == NULL || ring_words == 0u || dword_count == 0u) {
		return;
	}
	if (dword_count >= ring_words) {
		venice_cache_flush_nb(ops, (uintptr_t)ring_buf, 4u * ring_words);
		return;
	}
	uint32_t idx = start_idx % ring_words;
	if (idx + dword_count <= ring_words) {
		venice_cache_flush_nb(ops, (uintptr_t)&ring_buf[idx], 4u * dword_count);
	} else {
		uint32_t first = ring_words - idx;
		venice_cache_flush_nb(ops, (uintptr_t)&ring_buf[idx], 4u * first);
		venice_cache_flush_nb(ops, (uintptr_t)&ring_buf[0], 4u * (dword_count - first));
	}
}

static inline void
venice_v109_drain_dbgq(const struct venice_adreno_probe_ops *ops, struct venice_adreno_state *st,
    struct venice_hfi_table *htbl, uint32_t intr)
{
	if ((intr & VENICE_HFI_IRQ_DBGQ_MASK) != 0u) {
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_CLR, VENICE_HFI_IRQ_DBGQ_MASK);
	}
	struct venice_hfi_queue *dq = &htbl->queue[2];
	uint32_t n = dq->words, r = dq->read, w = dq->write;
	if (n != VENICE_GMU_HFI_QUEUE_WORDS || r >= n || w >= n || r == w) {
		return;
	}
	uint32_t used = (w >= r) ? (w - r) : (n - r + w);
	uint32_t *dbuf = venice_hfi_queue_words_ptr(st, 2u);
	if (dbuf != NULL) {
		if (ops != NULL && ops->fast_submit != 0u) {
			venice_hfi_flush_ring_slice(ops, dbuf, n, r, used);
			venice_cache_sync(ops);
		} else if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, (uintptr_t)dbuf, 4u * n);
		}
		uint32_t cur = r;
		for (uint32_t it = 0u; it < 64u && cur != w; it++) {
			uint32_t hdr = dbuf[cur];
			uint32_t dw = (hdr >> 8) & 0xffu;
			uint32_t pad = (dw + 3u) & ~3u;
			if (dw == 0u || pad > (w + n - cur) % n) {
				break;
			}
			if ((hdr & 0xffu) == VENICE_HFI_MSG_ERR_NOTIFY && st->v109_dbgq_err_logged < 8u) {
				st->v109_dbgq_err_logged++;
				char b2[160];
				(void)snprintf(b2, sizeof(b2),
				    "VENICE-ADRENO: v109_dbgq_err hdr=0x%x w=[0x%x 0x%x 0x%x 0x%x]\n", hdr,
				    dbuf[(cur + 1u) % n], dbuf[(cur + 2u) % n], dbuf[(cur + 3u) % n], dbuf[(cur + 4u) % n]);
				venice_adreno_emit_line(ops, b2);
			}
			cur = (cur + pad) % n;
		}
	}
	if (used > st->v109_dbgq_peak) {
		st->v109_dbgq_peak = used;
	}
	st->v109_dbgq_drains++;
	dq->read = w;
	if (ops != NULL && ops->fast_submit != 0u) {
		venice_cache_flush_nb(ops, (uintptr_t)dq, (uint32_t)sizeof(*dq));
		venice_cache_sync(ops);
	} else if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)dq, (uint32_t)sizeof(*dq));
	}
}

static inline void
venice_hfi_drain_msgq_locked(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	if (ops == NULL || st == NULL || st->hfi_broken || st->hfi_gpu_fault_seen ||
	    st->hfi_block_idx >= st->gmu_block_count || st->gmu_va == 0u) {
		return;
	}
	struct venice_hfi_table *htbl = (struct venice_hfi_table *)st->gmu_blocks[st->hfi_block_idx].host_va;
	uint32_t *msg_buf = venice_hfi_queue_words_ptr(st, 1u);
	if (msg_buf == NULL) {
		return;
	}
	struct venice_hfi_queue *msgq = &htbl->queue[1];
	if (ops->fast_submit != 0u) {
		/* Surgical cache-line path: invalidate only queue[1..2] headers (96 B = 2 cache lines)
		 * instead of all 16 KiB (256 lines) of htbl, and skip CX AHB MMIO when both queues are empty. */
		struct venice_hfi_queue *dq = &htbl->queue[2];
		venice_cache_flush_nb(ops, (uintptr_t)msgq, 2u * (uint32_t)sizeof(struct venice_hfi_queue));
		venice_cache_sync(ops);
		bool msg_ok = (msgq->words == VENICE_GMU_HFI_QUEUE_WORDS &&
		    msgq->read < msgq->words && msgq->write < msgq->words);
		bool dbg_ok = (dq->words == VENICE_GMU_HFI_QUEUE_WORDS &&
		    dq->read < dq->words && dq->write < dq->words);
		bool msg_pend = msg_ok && (msgq->read != msgq->write);
		bool dbg_pend = dbg_ok && (dq->read != dq->write);
		if (!msg_pend && !dbg_pend && st->hwsched_ctx_live) {
			st->hfi_fast_empty_skips++;
			if (ops->on_hfi_drained != NULL) {
				ops->on_hfi_drained(ops->ctx);
			}
			return;
		}
		st->hfi_fast_drains++;
		uint32_t intr = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO);
		if ((intr & 1u) != 0u) {
			ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_CLR, 1u);
		}
		venice_v109_drain_dbgq(ops, st, htbl, intr);
		if (!msg_ok || msgq->read == msgq->write) {
			if (msg_ok && ops->on_hfi_drained != NULL) {
				ops->on_hfi_drained(ops->ctx);
			}
			return;
		}
		uint32_t mw = msgq->write;
		uint32_t mr = msgq->read;
		uint32_t m_used = (mw >= mr) ? (mw - mr) : (msgq->words - mr + mw);
		venice_hfi_flush_ring_slice(ops, msg_buf, msgq->words, mr, m_used);
		venice_cache_sync(ops);
		bool advanced = false;
		for (uint32_t pkt_iter = 0u; pkt_iter < 64u && msgq->read != mw; pkt_iter++) {
			uint32_t ridx = msgq->read % msgq->words;
			uint32_t r_hdr = msg_buf[ridx];
			uint32_t r_dwords = (r_hdr >> 8) & 0xffu;
			uint32_t r_padded = (r_dwords + 3u) & ~3u;
			if (r_dwords == 0u || r_padded > (mw + msgq->words - ridx) % msgq->words) {
				msgq->read = mw;
				advanced = true;
				break;
			}
			uint32_t r_id = r_hdr & 0xffu;
			uint32_t r_type = (r_hdr >> 16) & 0xfu;
			uint32_t r_seq = (r_hdr >> 20) & 0xfffu;
			if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_GPU_FAULT) {
				venice_hfi_log_gpu_fault(ops, msg_buf, msgq->words, ridx, r_dwords, r_seq);
			}
			uint32_t pkt_buf[32];
			uint32_t copy_n = r_dwords < 32u ? r_dwords : 32u;
			for (uint32_t j = 0u; j < copy_n; j++) {
				pkt_buf[j] = msg_buf[(ridx + j) % msgq->words];
			}
			msgq->read = (ridx + r_padded) % msgq->words;
			advanced = true;
			if (!venice_hfi_process_f2h_pkt(ops, st, 0u, r_hdr, pkt_buf, r_dwords)) {
				venice_cache_flush_nb(ops, (uintptr_t)msgq, (uint32_t)sizeof(*msgq));
				venice_cache_sync(ops);
				return;
			}
		}
		if (advanced) {
			venice_cache_flush_nb(ops, (uintptr_t)msgq, (uint32_t)sizeof(*msgq));
			venice_cache_sync(ops);
		}
		if (msgq->read == mw && !st->hfi_broken && !st->hfi_gpu_fault_seen &&
		    ops->on_hfi_drained != NULL) {
			ops->on_hfi_drained(ops->ctx);
		}
		return;
	}
	uint32_t intr = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO);
	if ((intr & 1u) != 0u) {
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_CLR, 1u);
	}
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)htbl, VENICE_GMU_HFI_SIZE);
	}
	venice_v109_drain_dbgq(ops, st, htbl, intr);
	if (msgq->words != VENICE_GMU_HFI_QUEUE_WORDS ||
	    msgq->read >= msgq->words || msgq->write >= msgq->words) {
		return;
	}
	for (uint32_t pkt_iter = 0u; pkt_iter < 64u && msgq->read != msgq->write; pkt_iter++) {
		uint32_t ridx = msgq->read % msgq->words;
		uint32_t r_hdr = msg_buf[ridx];
		uint32_t r_dwords = (r_hdr >> 8) & 0xffu;
		uint32_t r_padded = (r_dwords + 3u) & ~3u;
		if (r_dwords == 0u || r_padded > (msgq->write + msgq->words - ridx) % msgq->words) {
			msgq->read = msgq->write;
			break;
		}
		uint32_t r_id = r_hdr & 0xffu;
		uint32_t r_type = (r_hdr >> 16) & 0xfu;
		uint32_t r_seq = (r_hdr >> 20) & 0xfffu;
		if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_GPU_FAULT) {
			venice_hfi_log_gpu_fault(ops, msg_buf, msgq->words, ridx, r_dwords, r_seq);
		}
		uint32_t pkt_buf[32];
		uint32_t copy_n = r_dwords < 32u ? r_dwords : 32u;
		for (uint32_t j = 0u; j < copy_n; j++) {
			pkt_buf[j] = msg_buf[(ridx + j) % msgq->words];
		}
		msgq->read = (ridx + r_padded) % msgq->words;
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, (uintptr_t)htbl, VENICE_GMU_HFI_SIZE);
		}
		if (!venice_hfi_process_f2h_pkt(ops, st, 0u, r_hdr, pkt_buf, r_dwords)) {
			return;
		}
	}
	if (msgq->read == msgq->write && !st->hfi_broken && !st->hfi_gpu_fault_seen &&
	    ops->on_hfi_drained != NULL) {
		ops->on_hfi_drained(ops->ctx);
	}
}

static inline void
venice_hfi_drain_msgq(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	if (ops == NULL || st == NULL || st->hfi_broken || st->hfi_gpu_fault_seen ||
	    st->hfi_block_idx >= st->gmu_block_count || st->gmu_va == 0u) {
		return;
	}
	/* fastsubmit-v4: serialize msgq/dbgq drain across concurrent submit(), gpuWaitUnlocked(),
	 * and DCVS HFI send_and_ack(). Non-blocking: a contending caller skips because the holder
	 * is already draining msgq and dbgq. */
	if (__atomic_exchange_n(&st->hfi_drain_busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
		return;
	}
	venice_hfi_drain_msgq_locked(ops, st);
	__atomic_store_n(&st->hfi_drain_busy, 0u, __ATOMIC_RELEASE);
}

/* A GPU fault can follow the CP_INIT ACK in the same batch. Inspect only
 * published packets. Leave the queue and doorbell untouched for normal drain. */
static inline bool
venice_cp_queue_ok(const struct venice_adreno_probe_ops *ops, struct venice_adreno_state *st)
{
	if (st->hfi_broken || st->hfi_gpu_fault_seen || st->hfi_block_idx >= st->gmu_block_count) {
		return false;
	}
	struct venice_gmu_block *block = &st->gmu_blocks[st->hfi_block_idx];
	if (block->host_va == 0u || block->size < VENICE_GMU_HFI_SIZE) {
		return false;
	}
	struct venice_hfi_table *ht = (struct venice_hfi_table *)block->host_va;
	struct venice_hfi_queue *q = &ht->queue[1];
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)q, sizeof(*q));
	}
	uint32_t n = q->words, r = q->read, w = q->write;
	if (n != VENICE_GMU_HFI_QUEUE_WORDS || r >= n || w >= n || ((r | w) & 3u) != 0u) {
		return false;
	}
	if (r == w) {
		return true;
	}
	const uint32_t *buf = venice_hfi_queue_words_ptr(st, 1u);
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)buf, 4u * n);
	}
	for (uint32_t left = (w + n - r) % n; left > 0u;) {
		uint32_t hdr = buf[r], words = (hdr >> 8) & 0xffu;
		uint32_t padded = (words + 3u) & ~3u;
		if (words == 0u || padded > left) {
			return false;
		}
		if (((hdr >> 16) & 0xfu) != VENICE_HFI_ACK_TYPE &&
		    (hdr & 0xffu) == VENICE_HFI_MSG_GPU_FAULT) {
			/* R646/R651/R656: the asynchronous fault is terminal.
			 * Decode it here without issuing another HFI request. */
			st->hfi_gpu_fault_seen = true;
			st->hfi_broken = true;
			char line[120];
			(void)snprintf(line, sizeof(line),
			    "VENICE-ADRENO: step=18 cp_fault seq=%u dw=%u code=0x%x\n",
			    hdr >> 20, words, words > 8u ? buf[(r + 8u) % n] : 0u);
			venice_adreno_emit_line(ops, line);
			venice_hfi_log_gpu_fault(ops, buf, n, r, words, hdr >> 20);
			venice_v88_on_gpu_fault(ops, st);
			return false;
		}
		r = (r + padded) % n;
		left -= padded;
	}
	return true;
}

static inline void
venice_init_gmu_trace_hdr(uint32_t *slot, uint32_t gmu_va, uint32_t size)
{
	slot[1] = 0x40000001u;
	slot[2] = 0x50u;
	slot[3] = size;
	slot[8] = gmu_va;
	slot[9] = 0u;
	slot[10] = 0x14u;
	slot[11] = 1u;
}

/*
 * v28 GMU firmware assertion decoder.
 *
 * gen81400_gmu.bin ResMgr asserts through gmu_log_assert (0x7e4) which pushes a debug-queue record:
 *   [hdr 0x00a01264] [(code << 16) | line] [ASCII function name, NUL padded]
 * R450: hdr=0x00a01264 0x0073077f "ResMgrCalibrateDcvsLvl" => code 0x73, line 0x77f.
 * Line 0x77f is the `ldrh [r4,#8] == 0` check after 0x15c30(type=1, idx=1): the GMU 0x18080000 block
 * counter [0x88] (dev+0x9c==1) / [0x44] never became non-zero because the type-0 domain "down"
 * handshake (0x16cf0 op=4, status [0x74] bit0 && !bit2) timed out first (gmu_log id 0xaa, lvl=1).
 */
struct venice_gmu_assert {
	bool valid;
	uint32_t hdr;
	uint32_t code;
	uint32_t line;
	char fn[40];
};

static inline bool
venice_gmu_ascii_word(uint32_t w)
{
	for (unsigned b = 0u; b < 4u; b++) {
		uint32_t c = (w >> (8u * b)) & 0xffu;
		if (c == 0u) {
			return b >= 1u;
		}
		bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
		if (!ok) {
			return false;
		}
	}
	return true;
}

/*
 * v31: every {hdr, (code<<16)|line, ASCII fn...} record in the window, oldest first (R512: the first record was
 * HandleHfiCommand code=0x8 line=0x5f5 -- the GMU rejecting our malformed GET_VALUE -- and the fatal
 * ResMgrCalibrateDcvsLvl record came 16 dwords later). Returns the number found (max `max`).
 */
static inline uint32_t
venice_gmu_assert_scan(const uint32_t *w, uint32_t n, struct venice_gmu_assert *out, uint32_t max)
{
	uint32_t found = 0u;
	if (w == NULL || out == NULL || n < 3u || max == 0u) {
		return 0u;
	}
	for (uint32_t i = 2u; i < n; i++) {
		uint32_t meta = w[i - 1u];
		uint32_t code = (meta >> 16) & 0xffffu;
		uint32_t line = meta & 0xffffu;
		if (code == 0u || code > 0xffu || line == 0u || w[i - 2u] == 0u ||
		    !venice_gmu_ascii_word(w[i]) || (w[i] & 0xffu) < 'A') {
			continue;
		}
		struct venice_gmu_assert rec;
		memset(&rec, 0, sizeof(rec));
		size_t len = 0u;
		bool done = false;
		for (uint32_t j = i; j < n && !done && len + 4u < sizeof(rec.fn); j++) {
			for (unsigned b = 0u; b < 4u; b++) {
				uint32_t c = (w[j] >> (8u * b)) & 0xffu;
				if (c == 0u) {
					done = true;
					break;
				}
				rec.fn[len++] = (char)c;
			}
		}
		rec.fn[len] = '\0';
		rec.hdr = w[i - 2u];
		rec.code = code;
		rec.line = line;
		rec.valid = len >= 4u;
		if (!rec.valid) {
			continue;
		}
		if (found == max) {
			for (uint32_t k = 1u; k < max; k++) {
				out[k - 1u] = out[k];
			}
			found--;
		}
		out[found++] = rec;
		i += (uint32_t)((len + 3u) / 4u);
	}
	return found;
}

static inline bool
venice_gmu_assert_decode(const uint32_t *w, uint32_t n, struct venice_gmu_assert *out)
{
	struct venice_gmu_assert recs[8];
	if (out != NULL) {
		memset(out, 0, sizeof(*out));
	}
	if (out == NULL) {
		return false;
	}
	uint32_t c = venice_gmu_assert_scan(w, n, recs, 8u);
	if (c == 0u) {
		return false;
	}
	*out = recs[c - 1u];
	return out->valid;
}

static inline const char *
venice_gmu_assert_hint(const struct venice_gmu_assert *a)
{
	if (a == NULL || !a->valid) {
		return "none";
	}
	if (strcmp(a->fn, "ResMgrCalibrateDcvsLvl") == 0) {
		switch (a->line) {
		case 0x779u:
			return "dpm_type0_counters_zero(gx_clk[0x40],[0x50])";
		case 0x77fu:
			return "dpm_type1_idx1_counter_zero(gx_clk[0x88|0x44]) after domain0 down-handshake timeout";
		case 0x786u:
			return "dpm_type2_counters_zero(gx_clk[0x58],[0x5c])";
		default:
			return "resmgr_calibrate_other";
		}
	}
	if (strcmp(a->fn, "HandleHfiCommand") == 0) {
		return a->code == 8u ? "h2f_cmd_rejected(code 8: bad property/argument or payload layout)" : "h2f_cmd_error";
	}
	return "unclassified";
}

/*
 * v28 observe-only HFI START assist. While the GMU runs BootCalibrate (a few hundred us after GX comes up)
 * the host polls the GX GDSC (10us cadence) and, once GX is on, samples the GMU DPM block
 * (phys 0x03d80000 == GMU 0x18080000) so the next real-hardware run shows *when* the type-1
 * counters/handshake bits move. It never writes any register.
 */
#define VENICE_RAIL_MAX                    32u /* v31: cmd-db ARC level lists (gfx.lvl has 27 entries; a 16 cap clamped the top 11 OPPs) */
#define VENICE_LOG_TAIL_DW                 48u /* v29: gmu_log_tail window (was 16) */
#define VENICE_START_ASSIST_MAX_SAMPLES    6u
#define VENICE_START_ASSIST_POLL_US        10u
#define VENICE_START_ASSIST_ITERS          50000u
#define VENICE_GX_GDSCR_PWR_ON             0x80000000u

struct venice_start_assist {
	bool enabled;
	bool gx_seen;
	uint32_t gx_iter;
	uint32_t samples;
	uint32_t next_iter;
	uint32_t nonzero_c44;
	uintptr_t gx_va;
};

static inline bool venice_gx_is_on(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st);

/* v30 opt-in AP writes to gx_clkctl, only after the GMU has powered the GX GDSC. Every access is logged before/after. */
static inline void
venice_gx_poke(const struct venice_adreno_probe_ops *ops, struct venice_adreno_state *st,
    uintptr_t gx_va, const char *tag)
{
	char b[200];
	if (ops == NULL || st == NULL || gx_va == 0u || st->gx_poke_mask == 0u) {
		return;
	}
	if ((st->gx_poke_mask & VENICE_GXPOKE_CBCR70) != 0u) {
		uint32_t before = ops->rd32(ops->ctx, gx_va + VENICE_GX_CLKCTL_CBCR70_OFF);
		if ((before & VENICE_CBCR_ENABLE) == 0u) {
			if (!st->gx_poke_cbcr70_ours) {
				st->gx_poke_cbcr70_ours = true;
				st->gx_poke_cbcr70_orig = before;
			}
			ops->wr32(ops->ctx, gx_va + VENICE_GX_CLKCTL_CBCR70_OFF, before | VENICE_CBCR_ENABLE);
			venice_adreno_wait_us(ops, 10u);
		}
		uint32_t after = ops->rd32(ops->ctx, gx_va + VENICE_GX_CLKCTL_CBCR70_OFF);
		(void)snprintf(b, sizeof(b), "VENICE-ADRENO: gx_poke %s cbcr70 0x%x->0x%x\n", tag, before, after);
		venice_adreno_emit_line(ops, b);
	}
	if ((st->gx_poke_mask & VENICE_GXPOKE_HWCG) != 0u) {
		static const uint16_t offs[3] = { 0x44u, 0xd4u, 0x250u };
		static const uint32_t bits[3] = { 0x100000u, 0x2u, 0x4u };
		for (unsigned i = 0u; i < 3u; i++) {
			uint32_t first = ops->rd32(ops->ctx, gx_va + offs[i]);
			uint32_t v = first;
			for (unsigned k = 0u; k < 3u; k++) {
				v = ops->rd32(ops->ctx, gx_va + offs[i]);
				ops->wr32(ops->ctx, gx_va + offs[i], v | bits[k]);
			}
			uint32_t after = ops->rd32(ops->ctx, gx_va + offs[i]);
			(void)snprintf(b, sizeof(b), "VENICE-ADRENO: gx_poke %s hwcg[0x%x] 0x%x->0x%x\n", tag, offs[i], first, after);
			venice_adreno_emit_line(ops, b);
		}
	}
}

static inline void
venice_start_assist_tick(const struct venice_adreno_probe_ops *ops, struct venice_adreno_state *st,
    struct venice_start_assist *as, uint32_t iter)
{
	char buf[256];
	if (as == NULL || !as->enabled || as->gx_va == 0u || as->samples >= VENICE_START_ASSIST_MAX_SAMPLES) {
		return;
	}
	if (!as->gx_seen) {
		uint32_t g = ops->rd32(ops->ctx, as->gx_va + VENICE_GX_CLKCTL_GDSCR_OFF);
		if ((g & VENICE_GX_GDSCR_PWR_ON) == 0u) {
			return;
		}
		as->gx_seen = true;
		as->gx_iter = iter;
		as->next_iter = iter;
		venice_gx_poke(ops, st, as->gx_va, "gx_on");
		(void)snprintf(buf, sizeof(buf), "VENICE-ADRENO: start_assist gx_on iter=%u gdscr=0x%x\n", iter, g);
		venice_adreno_emit_line(ops, buf);
	}
	if (iter < as->next_iter) {
		return;
	}
	if (!venice_gx_is_on(ops, st)) {
		as->next_iter = iter + 5u;
		return;
	}
	uintptr_t d = st->gmu_va + (0x03d80000u - VENICE_GMU_PHYS);
	uintptr_t pll0 = st->gmu_va + (0x03d64000u - VENICE_GMU_PHYS);
	uint32_t c44 = ops->rd32(ops->ctx, d + 0x44u);
	uint32_t c88 = ops->rd32(ops->ctx, d + 0x88u);
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: start_assist t=+%u it=%u c40=0x%x c44=0x%x c50=0x%x c58=0x%x c5c=0x%x c88=0x%x s74=0x%x s7c=0x%x s24=0x%x\n",
	    (iter - as->gx_iter) * VENICE_START_ASSIST_POLL_US, iter,
	    ops->rd32(ops->ctx, d + 0x40u), c44, ops->rd32(ops->ctx, d + 0x50u),
	    ops->rd32(ops->ctx, d + 0x58u), ops->rd32(ops->ctx, d + 0x5cu), c88,
	    ops->rd32(ops->ctx, d + 0x74u), ops->rd32(ops->ctx, d + 0x7cu), ops->rd32(ops->ctx, d + 0x24u));
	venice_adreno_emit_line(ops, buf);
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: start_assist it=%u ctl70=0x%x ctl78=0x%x ctl20=0x%x gxpll=0x%x gdscr=0x%x demet=0x%x gxaccu=0x%x fm=0x%x\n",
	    iter, ops->rd32(ops->ctx, d + 0x70u), ops->rd32(ops->ctx, d + 0x78u), ops->rd32(ops->ctx, d + 0x20u),
	    ops->rd32(ops->ctx, pll0 + 0x0u), ops->rd32(ops->ctx, as->gx_va + VENICE_GX_CLKCTL_GDSCR_OFF),
	    st->gpucc_va != 0u ? ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_DEMET_CBCR) : 0u,
	    st->gpucc_va != 0u ? ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_GX_ACCU_SHIFT_CBCR) : 0u,
	    st->gpucc_va != 0u ? ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_FREQ_MEASURE_CBCR) : 0u);
	venice_adreno_emit_line(ops, buf);
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: start_assist it=%u gx2 [0x10]=0x%x [0x70]=0x%x [0xbc]=0x%x [0x348]=0x%x cx20c=0x%x g7dfa0=0x%x\n",
	    iter, ops->rd32(ops->ctx, as->gx_va + 0x10u), ops->rd32(ops->ctx, as->gx_va + 0x70u),
	    ops->rd32(ops->ctx, as->gx_va + 0xbcu), ops->rd32(ops->ctx, as->gx_va + 0x348u),
	    ops->rd32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF),
	    ops->rd32(ops->ctx, st->gmu_va + (0x03d7dfa0u - VENICE_GMU_PHYS)));
	venice_adreno_emit_line(ops, buf);
	if ((c44 | c88) != 0u) {
		as->nonzero_c44++;
	}
	as->samples++;
	as->next_iter = iter + (as->samples < 3u ? 2u : 40u);
}

static inline bool venice_hfi_send_and_ack_ex(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t msg_id, const uint32_t *payload_words,
    uint32_t payload_dwords, uint32_t *ack_err_out, bool assist);

static inline bool
venice_hfi_send_and_ack(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t msg_id, const uint32_t *payload_words,
    uint32_t payload_dwords, uint32_t *ack_err_out)
{
	return venice_hfi_send_and_ack_ex(ops, st, msg_id, payload_words, payload_dwords, ack_err_out, false);
}

static inline bool
venice_hfi_send_and_ack_locked(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t msg_id, const uint32_t *payload_words,
    uint32_t payload_dwords, uint32_t *ack_err_out, bool assist)
{
	if (ops == NULL || st == NULL || st->hfi_block_idx >= st->gmu_block_count ||
	    st->gmu_va == 0u || payload_words == NULL || payload_dwords == 0u || payload_dwords > 200u) {
		return false;
	}
	if (st->hfi_broken || st->hfi_gpu_fault_seen) {
		return false;
	}
	/* A fault can be posted between CP_INIT and trace/clock/exit
	 * commands. Do not ring the doorbell to recover a fault record. */
	if (st->hfi_started && st->core_space_is_on && !venice_cp_queue_ok(ops, st)) {
		st->hfi_broken = true;
		return false;
	}
	struct venice_hfi_table *htbl = (struct venice_hfi_table *)st->gmu_blocks[st->hfi_block_idx].host_va;
	if (htbl == NULL) {
		return false;
	}
	struct venice_hfi_queue *cmdq = &htbl->queue[0];
	struct venice_hfi_queue *msgq = &htbl->queue[1];
	uint32_t *msg_buf = venice_hfi_queue_words_ptr(st, 1u);
	if (msg_buf == NULL || cmdq->words != VENICE_GMU_HFI_QUEUE_WORDS || msgq->words != VENICE_GMU_HFI_QUEUE_WORDS) {
		return false;
	}

	uint32_t seq = (++st->hfi_seq) & 0xfffu;
	if (seq == 0u) {
		seq = (++st->hfi_seq) & 0xfffu;
	}
	uint32_t hdr = (msg_id & 0xffu) | ((payload_dwords & 0xffu) << 8) |
	    (VENICE_HFI_CMD_TYPE << 16) | (seq << 20);
	if (!venice_hfi_write_cmdq(ops, st, hdr, payload_words, payload_dwords)) {
		return false;
	}

	if (msg_id == VENICE_HFI_MSG_PREPARE_SLUMBER) {
		st->slumber_sent = true;
	}
	uint32_t last_hdr = 0u, last_intr = 0u;
	struct venice_start_assist as = {0};
	uint32_t max_iters = 5000u, poll_us = 100u;
	if (assist && st->gmu_va != 0u && st->cx_misc_va != 0u && (st->feature_flags & VENICE_ADRENO_F_START_ASSIST) != 0u) {
		if (st->gx_clkctl_va == 0u) {
			st->gx_clkctl_va = ops->map(ops->ctx, VENICE_GX_CLKCTL_PAGE_PHYS, VENICE_GX_CLKCTL_PAGE_SIZE, false);
		}
		as.gx_va = st->gx_clkctl_va;
		as.enabled = as.gx_va != 0u;
		if (as.enabled) {
			max_iters = VENICE_START_ASSIST_ITERS;
			poll_us = VENICE_START_ASSIST_POLL_US;
		}
	}
	/* Bounded poll (up to 500ms at 100us/iter; 10us/iter with START assist) matching gen8_hfi_send_cmd_wait_inline */
	for (uint32_t iter = 0u; iter < max_iters; iter++) {
		venice_start_assist_tick(ops, st, &as, iter);
		last_intr = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO);
		if ((last_intr & 1u) != 0u) {
			ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_CLR, 1u);
		}
		/* v109: a full debug queue (r980: dbg=0/1020 of 0x66 LOG_BLOCK packets) keeps the GMU from acking */
		venice_v109_drain_dbgq(ops, st, (struct venice_hfi_table *)st->gmu_blocks[st->hfi_block_idx].host_va, last_intr);
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, (uintptr_t)msgq, (uint32_t)sizeof(*msgq));
		}
		if (msgq->words != VENICE_GMU_HFI_QUEUE_WORDS ||
		    msgq->read >= msgq->words || msgq->write >= msgq->words) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: hfi_bad_queue\n");
			return false;
		}
		if (msgq->read != msgq->write) {
			if (ops->cache_flush != NULL) {
				ops->cache_flush(ops->ctx, (uintptr_t)msg_buf, 4u * msgq->words);
			}
			for (uint32_t pkt = 0u; pkt < msgq->words && msgq->read != msgq->write; pkt++) {
				uint32_t ridx = msgq->read % msgq->words;
				uint32_t r_hdr = msg_buf[ridx];
				uint32_t r_id = r_hdr & 0xffu;
				uint32_t r_dwords = (r_hdr >> 8) & 0xffu;
				uint32_t r_type = (r_hdr >> 16) & 0x7u;
				uint32_t r_seq = (r_hdr >> 20) & 0xfffu;
				uint32_t r_padded = (r_dwords + 3u) & ~3u;
				last_hdr = r_hdr;
				if (r_dwords == 0u || r_padded > (msgq->write + msgq->words - ridx) % msgq->words) {
					msgq->read = msgq->write;
					if (ops->cache_flush != NULL) {
						ops->cache_flush(ops->ctx, (uintptr_t)htbl, VENICE_GMU_HFI_SIZE);
					}
					char dbg[160];
					(void)snprintf(dbg, sizeof(dbg),
					    "VENICE-ADRENO: hfi_bad_pkt msg=%u r=%u w=%u intr=0x%x hdr=0x%x\n",
					    msg_id, ridx, msgq->write, last_intr, r_hdr);
					venice_adreno_emit_line(ops, dbg);
					return false;
				}
				if (r_type != VENICE_HFI_ACK_TYPE && r_id == VENICE_HFI_MSG_GPU_FAULT) {
					venice_hfi_log_gpu_fault(ops, msg_buf, msgq->words, ridx, r_dwords, r_seq);
				}
				uint32_t pkt_buf[32];
				uint32_t copy_n = r_dwords < 32u ? r_dwords : 32u;
				for (uint32_t j = 0u; j < copy_n; j++) {
					pkt_buf[j] = msg_buf[(ridx + j) % msgq->words];
				}
				uint32_t ack_err = 0u;
				if (r_type == VENICE_HFI_ACK_TYPE && r_dwords >= 3u) {
					ack_err = pkt_buf[2];
					if (msg_id == VENICE_HFI_MSG_GET_VALUE && r_dwords >= 4u) {
						/* FW 0xf270: GET_VALUE ack = {hdr, ref_hdr, VALUE, ERR} (generic acks are {hdr, ref_hdr, ERR}) */
						ack_err = pkt_buf[3];
					}
				}
				/* gen8_hfi_queue_read advances read index aligned up to 4 dwords */
				msgq->read = (ridx + r_padded) % msgq->words;
				if (ops->cache_flush != NULL) {
					ops->cache_flush(ops->ctx, (uintptr_t)htbl, VENICE_GMU_HFI_SIZE);
				}
				/* CP_INIT completion must refer to this submission. The outer
				 * sequence may be generated independently by firmware. */
				bool ack_match = r_type == VENICE_HFI_ACK_TYPE && (r_seq == seq || r_id == msg_id);
				bool power_ack = (msg_id == VENICE_HFI_MSG_PREPARE_SLUMBER && ops->orderly_off) ||
				    (msg_id == VENICE_HFI_MSG_GX_BW_PERF_VOTE && ops->late_vote);
				bool warmboot_ack = msg_id == VENICE_HFI_MSG_WARMBOOT_CMD;
				if ((msg_id == VENICE_HFI_MSG_CP_INIT || power_ack || warmboot_ack) &&
				    r_type == VENICE_HFI_ACK_TYPE) {
					/* gen8_hwsched_process_msgq (0x5ffc0, 0x5ffdc)
					 * excludes bit 19 from the echoed request comparison. */
					ack_match = r_id == msg_id && r_dwords >= 3u &&
					    ((pkt_buf[1] ^ hdr) & 0xfff7ffffu) == 0u;
					if (!ack_match) {
						char dbg[144];
						(void)snprintf(dbg, sizeof(dbg),
						    warmboot_ack ? "VENICE-ADRENO: warmboot_ack_ignored hdr=0x%x ref=0x%x want=0x%x\n" :
						    power_ack ? "VENICE-ADRENO: power_ack_ignored hdr=0x%x ref=0x%x want=0x%x\n" :
						    "VENICE-ADRENO: step=18 cp_ack_ignored hdr=0x%x ref=0x%x want=0x%x\n",
						    r_hdr, r_dwords > 1u ? pkt_buf[1] : 0u, hdr);
						venice_adreno_emit_line(ops, dbg);
					}
				}
				if (ack_match) {
					/*
					 * v30: keep the ack packet. msm_kgsl's gen8_hfi_send_generic_req_v5 reads the error at ack dword 4
					 * (value at dword 3); this driver has always read dword 2, so log acks that carry a non-zero
					 * dword 3/4 (hidden error / GET_VALUE result) a few times.
					 */
					st->last_ack_n = copy_n < 8u ? copy_n : 8u;
					for (uint32_t j = 0u; j < 8u; j++) {
						st->last_ack[j] = (j < st->last_ack_n) ? pkt_buf[j] : 0u;
					}
					if (msg_id != VENICE_HFI_MSG_GET_VALUE && r_dwords >= 5u && (pkt_buf[3] != 0u || pkt_buf[4] != 0u) &&
					    st->hidden_ack_logged < 12u) {
						st->hidden_ack_logged++;
						char ak[160];
						(void)snprintf(ak, sizeof(ak),
						    "VENICE-ADRENO: hfi_ack msg=%u n=%u w=[0x%x 0x%x 0x%x 0x%x 0x%x]%s\n",
						    msg_id, r_dwords, pkt_buf[0], pkt_buf[1], pkt_buf[2], pkt_buf[3], pkt_buf[4],
						    pkt_buf[4] != 0u ? " ERR5" : "");
						venice_adreno_emit_line(ops, ak);
					}
					if (ack_err_out != NULL) {
						*ack_err_out = ack_err;
					}
					if (!st->hfi_broken && !st->hfi_gpu_fault_seen) {
						if (msgq->read != msgq->write) {
							venice_hfi_drain_msgq_locked(ops, st);
						} else if (ops->on_hfi_drained != NULL) {
							ops->on_hfi_drained(ops->ctx);
						}
					}
					return ack_err == 0u;
				}
				if (!venice_hfi_process_f2h_pkt(ops, st, msg_id, r_hdr, pkt_buf, r_dwords)) {
					return false;
				}
			}
			if (msgq->read != msgq->write) {
				msgq->read = msgq->write;
				if (ops->cache_flush != NULL) {
					ops->cache_flush(ops->ctx, (uintptr_t)htbl, VENICE_GMU_HFI_SIZE);
				}
				char dbg[160];
				(void)snprintf(dbg, sizeof(dbg),
				    "VENICE-ADRENO: hfi_drain_limit msg=%u r=%u w=%u intr=0x%x last=0x%x\n",
				    msg_id, msgq->read, msgq->write, last_intr, last_hdr);
				venice_adreno_emit_line(ops, dbg);
				return false;
			}
		}
		venice_adreno_wait_us(ops, poll_us);
	}
	char dbg[160];
	(void)snprintf(dbg, sizeof(dbg),
	    "VENICE-ADRENO: hfi_timeout msg=%u h_seq=%u msgq=%u/%u cmdq=%u/%u intr=0x%x last=0x%x\n",
	    msg_id, seq, msgq->read, msgq->write, cmdq->read, cmdq->write, last_intr, last_hdr);
	venice_adreno_emit_line(ops, dbg);
	return false;
}

static inline enum venice_hfi_cmd_status
venice_hfi_dcvs_guard_status(const struct venice_adreno_state *st)
{
	if (!__atomic_load_n(&st->hfi_started, __ATOMIC_ACQUIRE) ||
	    !__atomic_load_n(&st->gmu_runs, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&st->hfi_broken, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&st->hfi_gpu_fault_seen, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&st->teardown_started, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&st->dcvs_runtime_failed, __ATOMIC_ACQUIRE) != 0u) {
		return VENICE_HFI_CMD_FATAL_ERR;
	}
	if (__atomic_load_n(&st->dcvs_paused, __ATOMIC_ACQUIRE) != 0u ||
	    __atomic_load_n(&st->gx_sleeping, __ATOMIC_ACQUIRE) != 0u ||
	    !__atomic_load_n(&st->cx_on, __ATOMIC_ACQUIRE)) {
		return VENICE_HFI_CMD_BUSY_RETRY;
	}
	return VENICE_HFI_CMD_OK;
}

static inline enum venice_hfi_cmd_status
venice_hfi_send_and_ack_status_ex(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t msg_id, const uint32_t *payload_words,
    uint32_t payload_dwords, uint32_t *ack_err_out, bool assist,
    bool require_dcvs_unpaused)
{
	if (ops == NULL || st == NULL) {
		return VENICE_HFI_CMD_FATAL_ERR;
	}
	if (__atomic_exchange_n(&st->hfi_cmd_busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
		return VENICE_HFI_CMD_BUSY_RETRY;
	}
	if (require_dcvs_unpaused) {
		enum venice_hfi_cmd_status guard = venice_hfi_dcvs_guard_status(st);
		if (guard != VENICE_HFI_CMD_OK) {
			__atomic_store_n(&st->hfi_cmd_busy, 0u, __ATOMIC_RELEASE);
			return guard;
		}
	}
	uint32_t spin = 0u;
	while (__atomic_exchange_n(&st->hfi_drain_busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
		if (++spin >= 200u) {
			__atomic_store_n(&st->hfi_cmd_busy, 0u, __ATOMIC_RELEASE);
			return VENICE_HFI_CMD_BUSY_RETRY;
		}
		venice_adreno_wait_us(ops, 10u);
	}
	if (require_dcvs_unpaused) {
		enum venice_hfi_cmd_status guard = venice_hfi_dcvs_guard_status(st);
		if (guard != VENICE_HFI_CMD_OK) {
			__atomic_store_n(&st->hfi_drain_busy, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&st->hfi_cmd_busy, 0u, __ATOMIC_RELEASE);
			return guard;
		}
	}
	bool ok = venice_hfi_send_and_ack_locked(ops, st, msg_id, payload_words,
	    payload_dwords, ack_err_out, assist);
	__atomic_store_n(&st->hfi_drain_busy, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&st->hfi_cmd_busy, 0u, __ATOMIC_RELEASE);
	return ok ? VENICE_HFI_CMD_OK : VENICE_HFI_CMD_FATAL_ERR;
}

static inline enum venice_hfi_cmd_status
venice_hfi_send_and_ack_dcvs_status(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t msg_id, const uint32_t *payload_words,
    uint32_t payload_dwords, uint32_t *ack_err_out)
{
	return venice_hfi_send_and_ack_status_ex(ops, st, msg_id, payload_words,
	    payload_dwords, ack_err_out, false, true);
}

static inline enum venice_hfi_cmd_status
venice_hfi_send_and_ack_status(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t msg_id, const uint32_t *payload_words,
    uint32_t payload_dwords, uint32_t *ack_err_out)
{
	return venice_hfi_send_and_ack_status_ex(ops, st, msg_id, payload_words,
	    payload_dwords, ack_err_out, false, false);
}

static inline bool
venice_hfi_send_and_ack_ex(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t msg_id, const uint32_t *payload_words,
    uint32_t payload_dwords, uint32_t *ack_err_out, bool assist)
{
	return venice_hfi_send_and_ack_status_ex(ops, st, msg_id, payload_words,
	    payload_dwords, ack_err_out, assist, false) == VENICE_HFI_CMD_OK;
}

static inline bool
venice_gx_is_on(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st)
{
	if (ops == NULL || ops->rd32 == NULL || st == NULL || st->cx_misc_va == 0u) {
		return false;
	}
	/* Matches gen8_gmu_gx_is_on (0x5438c) for chip_id 0x80e00: CX_MISC 0x20c bits[4:3] == 0 */
	uint32_t pwr = ops->rd32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF);
	return (pwr & VENICE_CX_MISC_GX_STATUS_DOWN_MASK) == 0u;
}

static inline bool
venice_gpu_reg_ready(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || st == NULL ||
	    st->gpu_va == 0u || st->cx_misc_va == 0u) {
		return false;
	}
	if (st->gcc_va != 0u) {
		uint32_t cfg_ahb = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR);
		if ((cfg_ahb & (VENICE_CBCR_ENABLE | VENICE_CBCR_HW_CTL)) == 0u ||
		    !venice_adreno_cbcr_hw_or_unhalted(cfg_ahb)) {
			return false;
		}
	}
	if (st->gpucc_va != 0u && !venice_adreno_cx_is_on(ops, st->gpucc_va)) {
		return false;
	}
	return venice_gx_is_on(ops, st);
}

/* msm_kgsl gen8_fenced_write, 0x4cc20. A plain exact STR
 * (HAKIOS_MMIO_EXACT) is not a completion barrier between blocks. */
static inline void
venice_cp_posted_write_sync(void)
{
#if defined(__aarch64__) || defined(__arm64__)
	__asm__ volatile ("dsb sy" ::: "memory");
#else
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline bool
venice_gpu_wr32(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t reg_off, uint32_t val)
{
	if (!venice_gpu_reg_ready(ops, st)) {
		return false;
	}
	ops->wr32(ops->ctx, st->gpu_va + reg_off, val);
	/* gen8_host_aperture_set (0x4d314): complete the pipe selector
	 * write before the next banked register can be read or written. */
	if (reg_off == VENICE_GPU_CP_APERTURE_CNTL_HOST) {
		venice_cp_posted_write_sync();
	}
	return true;
}

static inline bool
venice_gpu_rd32(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t reg_off, uint32_t *val_out)
{
	if (!venice_gpu_reg_ready(ops, st) || val_out == NULL) {
		return false;
	}
	*val_out = ops->rd32(ops->ctx, st->gpu_va + reg_off);
	return true;
}

static inline void
venice_sync_cx_cntvct(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st)
{
	if (ops == NULL || ops->wr32 == NULL || st == NULL || st->cx_misc_va == 0u) {
		return;
	}
	uint64_t ticks = UINT64_C(0x100000);
	if (ops->now_ns != NULL) {
		uint64_t ns = ops->now_ns(ops->ctx);
		ticks = (ns / UINT64_C(10000)) * UINT64_C(192) +
		    ((ns % UINT64_C(10000)) * UINT64_C(192)) / UINT64_C(10000);
	}
	ops->wr32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_CNTVCT_LO, (uint32_t)(ticks & 0xffffffffu));
	ops->wr32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_CNTVCT_HI, (uint32_t)(ticks >> 32));
}

static inline void
venice_dump_gmu_diag(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, const char *tag)
{
	char buf[240];
	if (ops == NULL || ops->rd32 == NULL || st == NULL) {
		return;
	}
	uint32_t fw_res = 0u, intr = 0u, ao_intr = 0u, busy = 0u, pwr = 0u;
	uint32_t hfi_ctrl = 0u, gen11 = 0u, dtcm_boot = 0u, dtcm_cnt = 0u;
	uint32_t cx_gx = 0u, cnt_lo = 0u, gfx_vote = 0u;
	uint32_t cmd_r = 0u, cmd_w = 0u, msg_r = 0u, msg_w = 0u, dbg_r = 0u, dbg_w = 0u;
	if (st->gmu_va != 0u) {
		fw_res = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_CM3_FW_INIT_RESULT);
		intr = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO);
		ao_intr = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_AO_HOST_INTR_STATUS);
		busy = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS);
		pwr = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_PWR_CLK_STATUS);
		hfi_ctrl = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_HFI_CTRL_STATUS);
		gen11 = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_GENERAL_11);
		gfx_vote = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_RPMH_GFX_VOTE);
		dtcm_boot = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_DTCM + VENICE_GMU_DTCM_BOOT_STATUS_OFF);
		dtcm_cnt = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_DTCM + VENICE_GMU_DTCM_BOOT_CNT_OFF);
	}
	if (st->cx_misc_va != 0u) {
		cx_gx = ops->rd32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF);
		cnt_lo = ops->rd32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_CNTVCT_LO);
	}
	if (st->hfi_block_idx < st->gmu_block_count && st->gmu_blocks[st->hfi_block_idx].host_va != 0u) {
		struct venice_hfi_table *htbl = (struct venice_hfi_table *)st->gmu_blocks[st->hfi_block_idx].host_va;
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, (uintptr_t)htbl, VENICE_GMU_HFI_SIZE);
		}
		cmd_r = htbl->queue[0].read;
		cmd_w = htbl->queue[0].write;
		msg_r = htbl->queue[1].read;
		msg_w = htbl->queue[1].write;
		dbg_r = htbl->queue[2].read;
		dbg_w = htbl->queue[2].write;
	}
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: %s gmu_diag fw=0x%x intr=0x%x ao=0x%x busy=0x%x pwr=0x%x hfi=0x%x g11=0x%x gfx_vote=0x%x boot=0x%x/%u cx_gx=0x%x cnt=0x%x q=%u/%u,%u/%u dbg=%u/%u\n",
	    tag != NULL ? tag : "diag", fw_res, intr, ao_intr, busy, pwr, hfi_ctrl, gen11, gfx_vote,
	    dtcm_boot, dtcm_cnt, cx_gx, cnt_lo, cmd_r, cmd_w, msg_r, msg_w, dbg_r, dbg_w);
	venice_adreno_emit_line(ops, buf);
	if (st->smmu_va != 0u && st->smmu_page != 0u) {
		uintptr_t cb1 = st->smmu_va + (uint64_t)(st->smmu_pages + VENICE_SMMU_GMU_CTX) * st->smmu_page;
		uint32_t sgfsr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_SGFSR);
		uint32_t cb1_fsr = ops->rd32(ops->ctx, cb1 + VENICE_SMMU_CB_FSR);
		uint32_t cb1_flt = ((cb1_fsr & VENICE_SMMU_FSR_FAULT_MASK) != 0u) ? 1u : 0u;
		if (cb1_flt != 0u) {
			uint32_t cb1_far_lo = ops->rd32(ops->ctx, cb1 + VENICE_SMMU_CB_FAR);
			uint32_t cb1_far_hi = ops->rd32(ops->ctx, cb1 + VENICE_SMMU_CB_FAR + 4u);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: %s gmu_smmu sgfsr=0x%x cb1_fsr=0x%x cb1_flt=1 cb1_far=0x%x:%08x\n",
			    tag != NULL ? tag : "diag", sgfsr, cb1_fsr, cb1_far_hi, cb1_far_lo);
		} else {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: %s gmu_smmu sgfsr=0x%x cb1_fsr=0x%x cb1_flt=0\n",
			    tag != NULL ? tag : "diag", sgfsr, cb1_fsr);
		}
		venice_adreno_emit_line(ops, buf);
	}
	if (st->gmu_va != 0u && ((intr & 0x8000u) != 0u ||
	    (dtcm_boot & 0xffu) == 0x12u || (dtcm_boot & 0xffu) == 0x13u)) {
		uintptr_t cf = st->gmu_va + VENICE_GMU_DTCM + VENICE_GMU_DTCM_CRASH_OFF;
		uint32_t r0 = ops->rd32(ops->ctx, cf + 0x00u);
		uint32_t r1 = ops->rd32(ops->ctx, cf + 0x04u);
		uint32_t r2 = ops->rd32(ops->ctx, cf + 0x08u);
		uint32_t r3 = ops->rd32(ops->ctx, cf + 0x0cu);
		uint32_t r12 = ops->rd32(ops->ctx, cf + 0x10u);
		uint32_t lr = ops->rd32(ops->ctx, cf + 0x14u);
		uint32_t pc = ops->rd32(ops->ctx, cf + 0x18u);
		uint32_t xpsr = ops->rd32(ops->ctx, cf + 0x1cu);
		uint32_t sp_f = ops->rd32(ops->ctx, cf + 0x20u);
		uint32_t exc = ops->rd32(ops->ctx, cf + 0x24u);
		uint32_t msp = ops->rd32(ops->ctx, cf + 0x68u);
		uint32_t psp = ops->rd32(ops->ctx, cf + 0x6cu);
		uint32_t cfsr = ops->rd32(ops->ctx, cf + 0xf0u);
		uint32_t hfsr = ops->rd32(ops->ctx, cf + 0xf4u);
		uint32_t mmfar = ops->rd32(ops->ctx, cf + 0xf8u);
		uint32_t bfar = ops->rd32(ops->ctx, cf + 0xfcu);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gmu_fault r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x r12=0x%08x lr=0x%08x pc=0x%08x xpsr=0x%08x\n",
		    tag != NULL ? tag : "diag", r0, r1, r2, r3, r12, lr, pc, xpsr);
		venice_adreno_emit_line(ops, buf);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gmu_scb exc=0x%x sp=0x%x msp=0x%x psp=0x%x cfsr=0x%x hfsr=0x%x mmfar=0x%x bfar=0x%x\n",
		    tag != NULL ? tag : "diag", exc, sp_f, msp, psp, cfsr, hfsr, mmfar, bfar);
		venice_adreno_emit_line(ops, buf);
	}
	if (st->hfi_block_idx < st->gmu_block_count && st->gmu_blocks[st->hfi_block_idx].host_va != 0u) {
		struct venice_hfi_table *htbl = (struct venice_hfi_table *)st->gmu_blocks[st->hfi_block_idx].host_va;
		uint32_t *msg_buf = venice_hfi_queue_words_ptr(st, 1u);
		uint32_t *dbg_buf = venice_hfi_queue_words_ptr(st, 2u);
		if (msg_buf != NULL && htbl->queue[1].words != 0u && msg_r != msg_w) {
			uint32_t w = htbl->queue[1].words;
			uint32_t r = msg_r % w;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: %s gmu_msgq@%u: 0x%08x 0x%08x 0x%08x 0x%08x\n",
			    tag != NULL ? tag : "diag", r,
			    msg_buf[r], msg_buf[(r + 1u) % w], msg_buf[(r + 2u) % w], msg_buf[(r + 3u) % w]);
			venice_adreno_emit_line(ops, buf);
		}
		if (dbg_buf != NULL && htbl->queue[2].words != 0u && dbg_r != dbg_w) {
			uint32_t w = htbl->queue[2].words;
			uint32_t r = dbg_r % w;
			uint32_t raw_avail = (dbg_w >= dbg_r) ? (dbg_w - dbg_r) : (w - dbg_r + dbg_w);
			if (raw_avail > w) {
				raw_avail = w;
			}
			uint32_t head_n = (raw_avail > 64u) ? 64u : raw_avail;
			for (uint32_t off = 0u; off < head_n; off += 4u) {
				uint32_t cur = (r + off) % w;
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: %s gmu_dbgq@%u: 0x%08x 0x%08x 0x%08x 0x%08x\n",
				    tag != NULL ? tag : "diag", cur,
				    dbg_buf[cur], dbg_buf[(cur + 1u) % w],
				    dbg_buf[(cur + 2u) % w], dbg_buf[(cur + 3u) % w]);
				venice_adreno_emit_line(ops, buf);
			}
			if (raw_avail > 64u) {
				uint32_t tail_n = raw_avail - 64u;
				if (tail_n > 64u) {
					tail_n = 64u;
				}
				uint32_t tail_start = raw_avail - tail_n;
				if (tail_start > 64u) {
					uint32_t mid_shown = 0u;
					for (uint32_t off = 64u; off < tail_start && mid_shown < 8u; ) {
						uint32_t cur = (r + off) % w;
						uint32_t dw0 = dbg_buf[cur];
						uint32_t r_len = (dw0 >> 8) & 0xffu;
						if ((dw0 & 0xfffu) == 0x466u) {
							off += 4u;
							continue;
						}
						mid_shown++;
						uint32_t d1 = (off + 1u < raw_avail) ? dbg_buf[(cur + 1u) % w] : 0u;
						uint32_t d2 = (off + 2u < raw_avail) ? dbg_buf[(cur + 2u) % w] : 0u;
						uint32_t d3 = (off + 3u < raw_avail) ? dbg_buf[(cur + 3u) % w] : 0u;
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: %s gmu_dbgq_mid@%u: 0x%08x 0x%08x 0x%08x 0x%08x\n",
						    tag != NULL ? tag : "diag", cur, dw0, d1, d2, d3);
						venice_adreno_emit_line(ops, buf);
						off += (r_len >= 1u && r_len <= 64u && (dw0 & 0xffu) == 0x66u) ? r_len : 4u;
					}
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s gmu_dbgq_gap total=%u head=%u mid_nz=%u tail=%u\n",
					    tag != NULL ? tag : "diag", raw_avail, head_n, mid_shown, tail_n);
					venice_adreno_emit_line(ops, buf);
				}
				for (uint32_t off = tail_start; off < raw_avail; off += 4u) {
					uint32_t cur = (r + off) % w;
					uint32_t d1 = (off + 1u < raw_avail) ? dbg_buf[(cur + 1u) % w] : 0u;
					uint32_t d2 = (off + 2u < raw_avail) ? dbg_buf[(cur + 2u) % w] : 0u;
					uint32_t d3 = (off + 3u < raw_avail) ? dbg_buf[(cur + 3u) % w] : 0u;
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s gmu_dbgq_tail@%u: 0x%08x 0x%08x 0x%08x 0x%08x\n",
					    tag != NULL ? tag : "diag", cur, dbg_buf[cur], d1, d2, d3);
					venice_adreno_emit_line(ops, buf);
				}
			}
			{
				/* v35: scan the entire unread dbgq in overlapping 160-dword windows, deduplicated */
				struct venice_gmu_assert ga_all[6];
				uint32_t ga_cnt = 0u;
				uint32_t lin[160];
				struct venice_gmu_assert ga[6];
				for (uint32_t base = 0u; base < raw_avail; base += 128u) {
					uint32_t ln = raw_avail - base;
					if (ln > 160u) {
						ln = 160u;
					}
					for (uint32_t k = 0u; k < ln; k++) {
						lin[k] = dbg_buf[(r + base + k) % w];
					}
					uint32_t n_hit = venice_gmu_assert_scan(lin, ln, ga, 6u);
					for (uint32_t k = 0u; k < n_hit; k++) {
						bool dup = false;
						for (uint32_t j = 0u; j < ga_cnt; j++) {
							if (ga_all[j].hdr == ga[k].hdr &&
							    ga_all[j].code == ga[k].code &&
							    ga_all[j].line == ga[k].line &&
							    strcmp(ga_all[j].fn, ga[k].fn) == 0) {
								dup = true;
								break;
							}
						}
						if (dup) {
							continue;
						}
						if (ga_cnt == 6u) {
							for (uint32_t j = 1u; j < 6u; j++) {
								ga_all[j - 1u] = ga_all[j];
							}
							ga_cnt--;
						}
						ga_all[ga_cnt++] = ga[k];
					}
					if (base + 160u >= raw_avail) {
						break;
					}
				}
				for (uint32_t k = 0u; k < ga_cnt; k++) {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s %s fn=%s code=0x%x line=0x%x hdr=0x%x hint=%s\n",
					    tag != NULL ? tag : "diag", (k + 1u == ga_cnt) ? "gmu_assert" : "gmu_err",
					    ga_all[k].fn, ga_all[k].code, ga_all[k].line, ga_all[k].hdr,
					    venice_gmu_assert_hint(&ga_all[k]));
					venice_adreno_emit_line(ops, buf);
				}
			}
		}
	}
	if (st->gmu_va != 0u && st->cx_misc_va != 0u &&
	    (cx_gx & VENICE_CX_MISC_GX_STATUS_DOWN_MASK) == 0u) {
		uintptr_t gxclk_base = st->gmu_va + (0x03d80000u - VENICE_GMU_PHYS);
		uintptr_t pll0_base = st->gmu_va + (0x03d64000u - VENICE_GMU_PHYS);
		uintptr_t pll1_base = st->gmu_va + (0x03d68000u - VENICE_GMU_PHYS);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gx_clk [0x40]=0x%x [0x44]=0x%x [0x50]=0x%x [0x58]=0x%x [0x5c]=0x%x [0x70]=0x%x [0x74]=0x%x [0x78]=0x%x [0x7c]=0x%x [0x88]=0x%x\n",
		    tag != NULL ? tag : "diag",
		    ops->rd32(ops->ctx, gxclk_base + 0x40u),
		    ops->rd32(ops->ctx, gxclk_base + 0x44u),
		    ops->rd32(ops->ctx, gxclk_base + 0x50u),
		    ops->rd32(ops->ctx, gxclk_base + 0x58u),
		    ops->rd32(ops->ctx, gxclk_base + 0x5cu),
		    ops->rd32(ops->ctx, gxclk_base + 0x70u),
		    ops->rd32(ops->ctx, gxclk_base + 0x74u),
		    ops->rd32(ops->ctx, gxclk_base + 0x78u),
		    ops->rd32(ops->ctx, gxclk_base + 0x7cu),
		    ops->rd32(ops->ctx, gxclk_base + 0x88u));
		venice_adreno_emit_line(ops, buf);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gx_pll ctl=[0x%x 0x%x 0x%x] p0=[0x%x 0x%x 0x%x] p1=[0x%x 0x%x 0x%x] gcc=[0x%x 0x%x 0x%x]\n",
		    tag != NULL ? tag : "diag",
		    ops->rd32(ops->ctx, gxclk_base + 0x890u),
		    ops->rd32(ops->ctx, gxclk_base + 0x8a0u),
		    ops->rd32(ops->ctx, gxclk_base + 0x8a4u),
		    ops->rd32(ops->ctx, pll0_base + 0x0u),
		    ops->rd32(ops->ctx, pll0_base + 0x708u),
		    ops->rd32(ops->ctx, pll0_base + 0x824u),
		    ops->rd32(ops->ctx, pll1_base + 0x0u),
		    ops->rd32(ops->ctx, pll1_base + 0x20u),
		    ops->rd32(ops->ctx, pll1_base + 0x40u),
		    st->gpucc_va != 0u ? ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_GX_ACCU_SHIFT_CBCR) : 0u,
		    st->gpucc_va != 0u ? ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_DEMET_CBCR) : 0u,
		    st->gpucc_va != 0u ? ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_FREQ_MEASURE_CBCR) : 0u);
		venice_adreno_emit_line(ops, buf);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gx_ctl [0x20]=0x%x [0x24]=0x%x [0xd0]=0x%x [0x348]=0x%x [0x3e4]=0x%x [0x404]=0x%x [0x550]=0x%x [0x800]=0x%x\n",
		    tag != NULL ? tag : "diag",
		    ops->rd32(ops->ctx, pll1_base + 0x20u),
		    ops->rd32(ops->ctx, pll1_base + 0x24u),
		    ops->rd32(ops->ctx, pll1_base + 0xd0u),
		    ops->rd32(ops->ctx, pll1_base + 0x348u),
		    ops->rd32(ops->ctx, pll1_base + 0x3e4u),
		    ops->rd32(ops->ctx, pll1_base + 0x404u),
		    ops->rd32(ops->ctx, pll1_base + 0x550u),
		    ops->rd32(ops->ctx, st->gmu_va + (0x03d37800u - VENICE_GMU_PHYS)));
		venice_adreno_emit_line(ops, buf);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gx_dpm [0x0]=0x%x [0x20]=0x%x [0x24]=0x%x [0x9c8]=0x%x [0x9e4]=0x%x [0x9f0]=0x%x [0xa04]=0x%x [0xa24]=0x%x\n",
		    tag != NULL ? tag : "diag",
		    ops->rd32(ops->ctx, gxclk_base + 0x0u), ops->rd32(ops->ctx, gxclk_base + 0x20u),
		    ops->rd32(ops->ctx, gxclk_base + 0x24u), ops->rd32(ops->ctx, gxclk_base + 0x9c8u),
		    ops->rd32(ops->ctx, gxclk_base + 0x9e4u), ops->rd32(ops->ctx, gxclk_base + 0x9f0u),
		    ops->rd32(ops->ctx, gxclk_base + 0xa04u), ops->rd32(ops->ctx, gxclk_base + 0xa24u));
		venice_adreno_emit_line(ops, buf);
		/*
		 * v29: GMU firmware GX bring-up registers (gen81400_gmu.bin 0x1009c/0x100e0/0x1ce4c/0x1ced8):
		 * second GDSC at gx_clkctl+0xbc (0x223800 written after a +0x348 pulse), GX status cx_misc+0x20c
		 * (bit5 set / bit7 clear), GMU power handshake 0x1807dfa0 (phys 0x03d7dfa0), gx_clkctl+0x10[3:0]
		 * (read by the GMU init at 0x164c2), ctl+0x70 (bit0 set at 0x16454).
		 */
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gx_ctl2 [0x10]=0x%x [0x70]=0x%x [0xbc]=0x%x [0x348]=0x%x cx20c=0x%x g7dfa0=0x%x dom_st=0x%x/0x%x/0x%x\n",
		    tag != NULL ? tag : "diag",
		    ops->rd32(ops->ctx, pll1_base + 0x10u), ops->rd32(ops->ctx, pll1_base + 0x70u),
		    ops->rd32(ops->ctx, pll1_base + 0xbcu), ops->rd32(ops->ctx, pll1_base + 0x348u),
		    ops->rd32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF),
		    ops->rd32(ops->ctx, st->gmu_va + (0x03d7dfa0u - VENICE_GMU_PHYS)),
		    ops->rd32(ops->ctx, gxclk_base + 0x74u), ops->rd32(ops->ctx, gxclk_base + 0x7cu),
		    ops->rd32(ops->ctx, gxclk_base + 0x24u));
		venice_adreno_emit_line(ops, buf);
		/* v30: the gx_clkctl branches/HW clock gating the GMU init touches (0x6a94, 0x1634c, 0x6520, 0x1c130, 0x6c08) */
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gx_ctl3 [0x3c]=0x%x [0x40]=0x%x [0x44]=0x%x [0x50]=0x%x [0x70]=0x%x [0xd4]=0x%x [0x250]=0x%x [0x19c]=0x%x\n",
		    tag != NULL ? tag : "diag",
		    ops->rd32(ops->ctx, pll1_base + 0x3cu), ops->rd32(ops->ctx, pll1_base + 0x40u),
		    ops->rd32(ops->ctx, pll1_base + 0x44u), ops->rd32(ops->ctx, pll1_base + 0x50u),
		    ops->rd32(ops->ctx, pll1_base + 0x70u), ops->rd32(ops->ctx, pll1_base + 0xd4u),
		    ops->rd32(ops->ctx, pll1_base + 0x250u), ops->rd32(ops->ctx, pll1_base + 0x19cu));
		venice_adreno_emit_line(ops, buf);
		/* DPM block registers the firmware programs (0x14678/0x14700/0x155c0/0x15670): 0x850 bit1, 0x980/0x984, 0x9c8.., 0x890 */
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gx_dpm2 [0x10]=0x%x [0x94]=0x%x [0xd0]=0x%x [0x810]=0x%x [0x850]=0x%x [0x890]=0x%x [0x980]=0x%x [0x9c8]=0x%x [0x9d8]=0x%x [0x9e0]=0x%x\n",
		    tag != NULL ? tag : "diag",
		    ops->rd32(ops->ctx, gxclk_base + 0x10u), ops->rd32(ops->ctx, gxclk_base + 0x94u),
		    ops->rd32(ops->ctx, gxclk_base + 0xd0u), ops->rd32(ops->ctx, gxclk_base + 0x810u),
		    ops->rd32(ops->ctx, gxclk_base + 0x850u), ops->rd32(ops->ctx, gxclk_base + 0x890u),
		    ops->rd32(ops->ctx, gxclk_base + 0x980u), ops->rd32(ops->ctx, gxclk_base + 0x9c8u),
		    ops->rd32(ops->ctx, gxclk_base + 0x9d8u), ops->rd32(ops->ctx, gxclk_base + 0x9e0u));
		venice_adreno_emit_line(ops, buf);
	}

	if (st->log_block_idx < st->gmu_block_count &&
	    st->gmu_blocks[st->log_block_idx].host_va != 0u &&
	    st->gmu_blocks[st->log_block_idx].size >= 256u) {
		const uint8_t *logp = (const uint8_t *)st->gmu_blocks[st->log_block_idx].host_va;
		uint32_t scan_sz = st->gmu_blocks[st->log_block_idx].size;
		if (scan_sz > VENICE_GMU_LOG_SIZE) {
			scan_sz = VENICE_GMU_LOG_SIZE;
		}
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, (uintptr_t)logp, scan_sz);
		}
		uint32_t w0 = 0u, w1 = 0u, w2 = 0u, w3 = 0u;
		memcpy(&w0, logp, 4u);
		memcpy(&w1, logp + 4u, 4u);
		memcpy(&w2, logp + 8u, 4u);
		memcpy(&w3, logp + 12u, 4u);
		uint32_t nz = 0u;
		uint32_t last_off = 0u;
		for (uint32_t off = 0u; off + 4u <= scan_sz; off += 4u) {
			uint32_t v = 0u;
			memcpy(&v, logp + off, 4u);
			if (v != 0u) {
				nz++;
				last_off = off;
			}
		}
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: %s gmu_log hdr=[0x%x 0x%x 0x%x 0x%x] nz=%u last_off=0x%x sz=0x%x\n",
		    tag != NULL ? tag : "diag", w0, w1, w2, w3, nz, last_off, scan_sz);
		venice_adreno_emit_line(ops, buf);

		uint32_t hex_vals[16];
		uint32_t hex_offs[16];
		uint32_t hex_cnt = 0u;
		for (uint32_t off = 0u; off + 4u <= scan_sz && hex_cnt < 16u; off += 4u) {
			uint32_t v = 0u;
			memcpy(&v, logp + off, 4u);
			if (v != 0u) {
				hex_offs[hex_cnt] = off;
				hex_vals[hex_cnt] = v;
				hex_cnt++;
			}
		}
		for (uint32_t g = 0u; g < hex_cnt; g += 4u) {
			uint32_t n = hex_cnt - g;
			if (n > 4u) {
				n = 4u;
			}
			uint32_t v0 = hex_vals[g];
			uint32_t v1 = (n > 1u) ? hex_vals[g + 1u] : 0u;
			uint32_t v2 = (n > 2u) ? hex_vals[g + 2u] : 0u;
			uint32_t v3 = (n > 3u) ? hex_vals[g + 3u] : 0u;
			if (n == 4u) {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: %s gmu_log_nz[%u..%u]@0x%x: 0x%08x 0x%08x 0x%08x 0x%08x\n",
				    tag != NULL ? tag : "diag", g, g + 3u, hex_offs[g], v0, v1, v2, v3);
			} else if (n == 3u) {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: %s gmu_log_nz[%u..%u]@0x%x: 0x%08x 0x%08x 0x%08x\n",
				    tag != NULL ? tag : "diag", g, g + 2u, hex_offs[g], v0, v1, v2);
			} else if (n == 2u) {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: %s gmu_log_nz[%u..%u]@0x%x: 0x%08x 0x%08x\n",
				    tag != NULL ? tag : "diag", g, g + 1u, hex_offs[g], v0, v1);
			} else {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: %s gmu_log_nz[%u]@0x%x: 0x%08x\n",
				    tag != NULL ? tag : "diag", g, hex_offs[g], v0);
			}
			venice_adreno_emit_line(ops, buf);
		}
		if (nz > 16u) {
			uint32_t tail_vals[VENICE_LOG_TAIL_DW];
			uint32_t tail_offs[VENICE_LOG_TAIL_DW];
			uint32_t tail_cnt = 0u;
			uint32_t ring[VENICE_LOG_TAIL_DW] = {0};
			uint32_t roff[VENICE_LOG_TAIL_DW] = {0};
			uint32_t total_seen = 0u;
			for (uint32_t off = 0u; off + 4u <= scan_sz; off += 4u) {
				uint32_t v = 0u;
				memcpy(&v, logp + off, 4u);
				if (v != 0u) {
					ring[total_seen % VENICE_LOG_TAIL_DW] = v;
					roff[total_seen % VENICE_LOG_TAIL_DW] = off;
					total_seen++;
				}
			}
			tail_cnt = (total_seen < VENICE_LOG_TAIL_DW) ? total_seen : VENICE_LOG_TAIL_DW;
			uint32_t start = (total_seen > VENICE_LOG_TAIL_DW) ? (total_seen - VENICE_LOG_TAIL_DW) : 0u;
			for (uint32_t i = 0u; i < tail_cnt; i++) {
				tail_vals[i] = ring[(start + i) % VENICE_LOG_TAIL_DW];
				tail_offs[i] = roff[(start + i) % VENICE_LOG_TAIL_DW];
			}
			for (uint32_t g = 0u; g < tail_cnt; g += 4u) {
				uint32_t n = tail_cnt - g;
				if (n > 4u) {
					n = 4u;
				}
				uint32_t v0 = tail_vals[g];
				uint32_t v1 = (n > 1u) ? tail_vals[g + 1u] : 0u;
				uint32_t v2 = (n > 2u) ? tail_vals[g + 2u] : 0u;
				uint32_t v3 = (n > 3u) ? tail_vals[g + 3u] : 0u;
				if (n == 4u) {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s gmu_log_tail[%u..%u]@0x%x: 0x%08x 0x%08x 0x%08x 0x%08x\n",
					    tag != NULL ? tag : "diag", g, g + 3u, tail_offs[g], v0, v1, v2, v3);
				} else if (n == 3u) {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s gmu_log_tail[%u..%u]@0x%x: 0x%08x 0x%08x 0x%08x\n",
					    tag != NULL ? tag : "diag", g, g + 2u, tail_offs[g], v0, v1, v2);
				} else if (n == 2u) {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s gmu_log_tail[%u..%u]@0x%x: 0x%08x 0x%08x\n",
					    tag != NULL ? tag : "diag", g, g + 1u, tail_offs[g], v0, v1);
				} else {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s gmu_log_tail[%u]@0x%x: 0x%08x\n",
					    tag != NULL ? tag : "diag", g, tail_offs[g], v0);
				}
				venice_adreno_emit_line(ops, buf);
			}
		}
		/* v40: scan entire 64 KiB gmu_log for GMU fault IDs (0x259/0x25a/0x26d/0x290) and ring wrap seam */
		uint32_t flt_hits = 0u;
		uint32_t nwords = scan_sz / 4u;
		uint32_t prev_ts = 0u;
		bool have_prev_ts = false;
		bool saw_seam = false;
		for (uint32_t wi = 0u; wi < nwords; wi++) {
			uint32_t v = 0u;
			memcpy(&v, logp + wi * 4u, 4u);
			if (!saw_seam && wi + 1u < nwords && (v & 0xffffff00u) == 0u &&
			    ((v & 0xffu) == 0x21u || (v & 0xffu) == 0x23u)) {
				uint32_t ts = 0u;
				memcpy(&ts, logp + (wi + 1u) * 4u, 4u);
				if (ts != 0u) {
					if (have_prev_ts && ts < prev_ts && (prev_ts - ts) > 0x01000000u) {
						saw_seam = true;
						uint32_t s0 = (wi >= 4u) ? (wi - 4u) : 0u;
						uint32_t sw[8] = {0};
						for (uint32_t k = 0u; k < 8u && s0 + k < nwords; k++) {
							memcpy(&sw[k], logp + (s0 + k) * 4u, 4u);
						}
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: %s gmu_log_seam@0x%x: 0x%08x 0x%08x 0x%08x 0x%08x | 0x%08x 0x%08x 0x%08x 0x%08x\n",
						    tag != NULL ? tag : "diag", wi * 4u,
						    sw[0], sw[1], sw[2], sw[3], sw[4], sw[5], sw[6], sw[7]);
						venice_adreno_emit_line(ops, buf);
					}
					prev_ts = ts;
					have_prev_ts = true;
				}
			}
			if (flt_hits < 4u && wi >= 2u &&
			    (v == 0x259u || v == 0x25au || v == 0x26du || v == 0x290u)) {
				uint32_t p2 = 0u;
				memcpy(&p2, logp + (wi - 2u) * 4u, 4u);
				if ((p2 & 0xffffff00u) == 0u && (p2 & 0xffu) >= 0x20u && (p2 & 0xffu) <= 0x60u) {
					uint32_t fw[6] = {0};
					for (uint32_t k = 0u; k < 6u && (wi - 2u + k) < nwords; k++) {
						memcpy(&fw[k], logp + (wi - 2u + k) * 4u, 4u);
					}
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s gmu_log_flt@0x%x: 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x\n",
					    tag != NULL ? tag : "diag", wi * 4u,
					    fw[0], fw[1], fw[2], fw[3], fw[4], fw[5]);
					venice_adreno_emit_line(ops, buf);
					flt_hits++;
				}
			}
		}

		uint32_t emitted = 0u;
		for (uint32_t i = 0u; i < scan_sz && emitted < 3u; i++) {
			uint8_t c = logp[i];
			if (c >= 0x20u && c <= 0x7eu) {
				char str[96];
				uint32_t n = 0u;
				while (i + n < scan_sz && n + 1u < sizeof(str)) {
					uint8_t ch = logp[i + n];
					if (ch < 0x20u || ch > 0x7eu) {
						break;
					}
					str[n++] = (char)ch;
				}
				str[n] = '\0';
				if (n >= 8u) {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: %s gmu_str[%u]=%s\n",
					    tag != NULL ? tag : "diag", emitted, str);
					venice_adreno_emit_line(ops, buf);
					emitted++;
				}
				i += n;
			}
		}
	}
}

static inline bool
venice_gmu_oob_set(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t oob, bool set)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL ||
	    st == NULL || st->gmu_va == 0u || oob >= 6u) {
		return false;
	}
	if (!set) {
		/* Matches gen8_gmu_oob_clear (0x540b8): write 1 << (31 - 2*oob) to HOST2GMU_INTR_SET */
		uint32_t clr = 1u << (31u - 2u * oob);
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_SET, clr);
		return true;
	}
	uint32_t req = 1u << (30u - 2u * oob);
	uint32_t ack = 0x80000000u >> oob;
	ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_SET, req);
	bool ok = venice_adreno_wait_bits(ops, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO,
	    ack, ack, 2000u, 100u);
	ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_CLR, ack);
	return ok;
}

static inline void
venice_v72_clear_oob_post_cp_init(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp)
{
	if (ops == NULL || stp == NULL || stp->gmu_va == 0u || stp->oob_cleared_post_cp) {
		return;
	}
	if (!stp->oob_gx_held && !stp->oob_requested) {
		return;
	}
	/* Match msm_kgsl.ko gen8_hwsched_gpu_boot (0x5e42c): release OOB_GPU_SET(0)
	 * immediately after CP_INIT succeeds, before dcvs_set (msg=30) and HWSCHED submit. */
	(void)venice_gmu_oob_set(ops, stp, 0u, false);
	stp->oob_gx_held = false;
	stp->oob_requested = false;
	stp->oob_cleared_post_cp = true;
	venice_adreno_wait_us(ops, 100u);
	bool gx_on = venice_gx_is_on(ops, stp);
	uint32_t gdscr = (gx_on && stp->gx_clkctl_va != 0u) ?
	    ops->rd32(ops->ctx, stp->gx_clkctl_va + VENICE_GX_CLKCTL_GDSCR_OFF) : 0u;
	uint32_t gvote = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_RPMH_GFX_VOTE);
	char buf[160];
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=18 v72_oob_clear=1 gx_on=%u gx_gdscr=0x%x gfx_vote=0x%x\n",
	    gx_on ? 1u : 0u, gdscr, gvote);
	venice_adreno_emit_line(ops, buf);
}

static inline bool
venice_gen8_fenced_wr32(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t gpu_reg_off, uint32_t val)
{
	if (!venice_gpu_reg_ready(ops, st) || st->gmu_va == 0u) {
		return false;
	}
	ops->wr32(ops->ctx, st->gpu_va + gpu_reg_off, val);
	for (uint32_t i = 0u; i < 200u; i++) {
		venice_cp_posted_write_sync();
		if ((ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_AHB_FENCE_STATUS) & 1u) == 0u) {
			return true;
		}
		if (i + 1u == 200u) {
			return false;
		}
		venice_adreno_wait_us(ops, 10u);
		if (!venice_gpu_reg_ready(ops, st)) {
			return false;
		}
		ops->wr32(ops->ctx, st->gpu_va + gpu_reg_off, val);
	}
	return false;
}

static inline void
venice_v87_read_slice_info(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp)
{
	if (ops == NULL || ops->rd32 == NULL || stp == NULL || stp->cx_misc_va == 0u) {
		return;
	}
	uint32_t raw = ops->rd32(ops->ctx, stp->cx_misc_va + VENICE_CX_MISC_SLICE_MASK);
	uint32_t mask = raw & 0xfu;
	uint32_t count = 0u;
	for (uint32_t i = 0u; i < 4u; i++) {
		if ((mask & (1u << i)) != 0u) {
			count++;
		}
	}
	stp->gpu_slice_mask = mask;
	stp->gpu_slice_count = count;
	char sbuf[128];
	(void)snprintf(sbuf, sizeof(sbuf),
	    "VENICE-ADRENO: step=17 slice_info raw=0x%x mask=0x%x count=%u\n",
	    raw, mask, count);
	venice_adreno_emit_line(ops, sbuf);
}

static inline uint32_t
venice_aperture_host_all(const struct venice_adreno_state *st)
{
	return (st != NULL && st->gpu_slice_mask != 0u) ?
	    ((uint32_t)__builtin_ctz(st->gpu_slice_mask) << 16) : VENICE_APERTURE_HOST_ALL;
}

/* gen8_hwsched_boot_gpu @ 0x62440 -> gen8_set_gmem_protect @ 0x4d728:
 * Must run on PIPE0 after ZAP exit-trust and before OOB_CLEAR(0). */
static inline bool
venice_v93_set_gmem_protect(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp)
{
	uint32_t pre_8e09 = 0u, post_8e09 = 0u, r_8e07 = 0u, r_8e08 = 0u, r_8f00 = 0u;
	uint32_t r_0f08 = 0u, r_ae10 = 0u;
	uint32_t apr_all = venice_aperture_host_all(stp);
	if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE0) ||
	    !venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x08e09u), &pre_8e09) ||
	    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x08e09u), 0x0c000000u) ||
	    !venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x08e09u), &post_8e09) ||
	    !venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x08e07u), &r_8e07) ||
	    !venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x08e08u), &r_8e08) ||
	    !venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x08f00u), &r_8f00) ||
	    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all) ||
	    !venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00f08u), &r_0f08) ||
	    !venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0ae10u), &r_ae10)) {
		return false;
	}
	char pbuf[160];
	(void)snprintf(pbuf, sizeof(pbuf),
	    "VENICE-ADRENO: step=18 v93_gmem_prot pre=0x%x post=0x%x ccu=0x%x nc=0x%x cmp=0x%x f08=0x%x ae10=0x%x apr=0x%x\n",
	    pre_8e09, post_8e09, r_8e07, r_8e08, r_8f00, r_0f08, r_ae10, apr_all);
	venice_adreno_emit_line(ops, pbuf);
	return true;
}

/* Stock msm_kgsl.ko gen8_hwsched_boot_gpu (0x6245c) -> gen8_patch_pwrup_reglist (0x4da1c..0x4e28c)
 * for gen8_14_0 (chip_id 0x00080e00, LPAC=1, DDE=1 -> pipes 1..7 active):
 * Populates the SQE powerup_register_list buffer (header 16B + 75 IFPC pairs + 50 dynamic pairs
 * + 67 per-pipe extlist triples = 1820 bytes) so every IFPC GX wake-up restores all GX non-context
 * errata, UCHE/CCHE/SP/RB/TPL1, GMEM protect, and CP_PROTECT registers. */
static __attribute__((noinline)) bool
venice_v102_patch_pwrup_reglist(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp)
{
	static const uint16_t ifpc_regs[75] = {
		0x08b6u, 0x0440u, 0x058fu, 0x05ecu, 0x0500u, 0xae03u, 0xae09u, 0xae0au,
		0xae0bu, 0xae14u, 0xae6cu, 0xae73u, 0xae76u, 0xae12u, 0xae13u, 0xae02u,
		0xae0fu, 0xae0eu, 0x0850u, 0x0851u, 0x0852u, 0x0853u, 0x0854u, 0x0855u,
		0x0856u, 0x0857u, 0x0858u, 0x0859u, 0x085au, 0x085bu, 0x085cu, 0x085du,
		0x085eu, 0x085fu, 0x0860u, 0x0861u, 0x0862u, 0x0863u, 0x0864u, 0x0865u,
		0x0866u, 0x0867u, 0x0868u, 0x0869u, 0x086au, 0x086bu, 0x086cu, 0x086du,
		0x086eu, 0x086fu, 0x0870u, 0x0871u, 0x0872u, 0x0873u, 0x0874u, 0x0875u,
		0x0876u, 0x0877u, 0x0878u, 0x0879u, 0x087au, 0x087bu, 0x087cu, 0x087du,
		0x087eu, 0x087fu, 0x0880u, 0x0881u, 0x0882u, 0x0883u, 0x0884u, 0x0885u,
		0x0886u, 0x0887u, 0x088fu,
	};
	static const uint16_t dyn_regs[50] = {
		0x8f00u, 0xae10u, 0xae11u, 0xae6bu, 0xae6du, 0x084au, 0xb606u, 0xb607u,
		0xb608u, 0xb609u, 0xb60au, 0xb60bu, 0xb60cu, 0xb60du, 0xb60eu, 0xb60fu,
		0xb610u, 0xb611u, 0xb612u, 0xb613u, 0xb614u, 0xb615u, 0xb616u, 0xb617u,
		0xb618u, 0xb619u, 0xb600u, 0xb602u, 0xb604u, 0x0e01u, 0x0f01u, 0x0e16u,
		0x0f02u, 0x0f08u, 0x0f09u, 0x0f0au, 0x0f0bu, 0x0f06u, 0x0f07u, 0x0f04u,
		0x0f05u, 0x0e11u, 0x0e15u, 0x0e12u, 0x0e08u, 0x0e09u, 0x0e10u, 0x0e06u,
		0x0e07u, 0x0df8u,
	};
	static const struct {
		uint16_t reg;
		uint8_t pipe_mask;
	} ext_regs[32] = {
		{ 0x08b4u, 0xfeu }, { 0x08b8u, 0xfeu }, { 0x084eu, 0x0eu }, { 0x08afu, 0x0eu },
		{ 0x8702u, 0x06u }, { 0x8600u, 0x06u }, { 0x8700u, 0x06u }, { 0x9e0au, 0x06u },
		{ 0x9e0du, 0x06u }, { 0x9e64u, 0x06u }, { 0x9e50u, 0x06u }, { 0x9f20u, 0x06u },
		{ 0x9e22u, 0x06u }, { 0x9e23u, 0x06u }, { 0x9f23u, 0x06u }, { 0x8e07u, 0x02u },
		{ 0x8e06u, 0x02u }, { 0x8e08u, 0x02u }, { 0x8f00u, 0x02u }, { 0x8e50u, 0x02u },
		{ 0x8e04u, 0x06u }, { 0x8e01u, 0x06u }, { 0x8f01u, 0x02u }, { 0x8f02u, 0x02u },
		{ 0x8e09u, 0x02u }, { 0x8e0au, 0x02u }, { 0xa600u, 0x06u }, { 0xa639u, 0x06u },
		{ 0xa63au, 0x06u }, { 0xa63bu, 0x06u }, { 0xa63cu, 0x06u }, { 0x9741u, 0x06u },
	};
	if (ops == NULL || stp == NULL) {
		return false;
	}
	uintptr_t buf_va = 0u;
	uint32_t buf_size = 0u;
	uint32_t list_gpu_va = 0u;
	if (ops->cp_page && stp->pwrup_va != 0u) {
		buf_va = stp->pwrup_va;
		buf_size = stp->pwrup_alloc_size;
		list_gpu_va = VENICE_CORE_PWRUP_PAGE_VA;
	} else if (!ops->cp_page && stp->scratch_va != 0u &&
	    (stp->feature_flags & VENICE_ADRENO_F_CP_FIX) != 0u) {
		buf_va = stp->scratch_va + VENICE_CORE_PWRUP_REGLIST_OFF;
		buf_size = (stp->scratch_alloc_size > VENICE_CORE_PWRUP_REGLIST_OFF) ?
		    (stp->scratch_alloc_size - VENICE_CORE_PWRUP_REGLIST_OFF) : 0u;
		list_gpu_va = VENICE_CORE_PWRUP_REGLIST_VA;
	} else {
		return false;
	}
	const uint32_t ifpc_n = (uint32_t)(sizeof(ifpc_regs) / sizeof(ifpc_regs[0]));
	const uint32_t dyn_n = (uint32_t)(sizeof(dyn_regs) / sizeof(dyn_regs[0]));
	const uint32_t ext_max_entries = 67u;
	const uint32_t req_bytes = 16u + (ifpc_n + dyn_n) * 8u + ext_max_entries * 12u;
	if (buf_size < req_bytes) {
		return false;
	}
	uint32_t apr_all = venice_aperture_host_all(stp);
	if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all)) {
		return false;
	}
	venice_cp_posted_write_sync();

	memset((void *)buf_va, 0, buf_size);
	uint8_t *hdr = (uint8_t *)buf_va;
	uint32_t *dst = (uint32_t *)(buf_va + 16u);
	uint32_t cur_apr = apr_all;
	uint32_t r_e01 = 0u, r_e08 = 0u, r_ae09 = 0u, r_8e09 = 0u;

	for (uint32_t i = 0u; i < ifpc_n; i++) {
		uint32_t reg = (uint32_t)ifpc_regs[i];
		uint32_t val = 0u;
		if (!venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(reg), &val)) {
			return false;
		}
		if (reg == 0xae09u) {
			r_ae09 = val;
		}
		*dst++ = reg;
		*dst++ = val;
	}
	for (uint32_t i = 0u; i < dyn_n; i++) {
		uint32_t reg = (uint32_t)dyn_regs[i];
		uint32_t val = 0u;
		if (!venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(reg), &val)) {
			return false;
		}
		if (reg == 0x0e01u) {
			r_e01 = val;
		} else if (reg == 0x0e08u) {
			r_e08 = val;
		}
		*dst++ = reg;
		*dst++ = val;
	}
	uint32_t ext_cnt = 0u;
	for (uint32_t pipe = 1u; pipe <= 7u; pipe++) {
		uint32_t pbit = 1u << pipe;
		uint32_t pipe_sh = pipe << 12;
		uint32_t want_apr = pipe_sh | apr_all;
		for (size_t i = 0u; i < sizeof(ext_regs) / sizeof(ext_regs[0]); i++) {
			if ((ext_regs[i].pipe_mask & pbit) == 0u) {
				continue;
			}
			if (ext_cnt >= ext_max_entries) {
				return false;
			}
			if (cur_apr != want_apr) {
				if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, want_apr)) {
					return false;
				}
				venice_cp_posted_write_sync();
				cur_apr = want_apr;
			}
			uint32_t reg = (uint32_t)ext_regs[i].reg;
			uint32_t val = 0u;
			if (!venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(reg), &val)) {
				return false;
			}
			if (pipe == 1u && reg == 0x8e09u) {
				r_8e09 = val;
			}
			/* Match stock gen8_patch_pwrup_reglist (0x4dfdc): stored word 0 is pipe<<12 without slice bits. */
			*dst++ = pipe_sh;
			*dst++ = reg;
			*dst++ = val;
			ext_cnt++;
		}
	}
	if (cur_apr != apr_all) {
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all)) {
			return false;
		}
		venice_cp_posted_write_sync();
	}
	hdr[0x0cu] = (uint8_t)ifpc_n;
	hdr[0x0du] = (uint8_t)dyn_n;
	hdr[0x0eu] = (uint8_t)(ext_cnt & 0xffu);
	hdr[0x0fu] = (uint8_t)((ext_cnt >> 8) & 0xffu);
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, buf_va, buf_size);
	}
	venice_cp_posted_write_sync();

	uint32_t used_bytes = (uint32_t)((uintptr_t)dst - buf_va);
	char lbuf[192];
	(void)snprintf(lbuf, sizeof(lbuf),
	    "VENICE-ADRENO: step=18 v102_pwrup va=0x%x ifpc=%u dyn=%u ext=%u bytes=%u e01=0x%x e08=0x%x ae09=0x%x 8e09=0x%x\n",
	    list_gpu_va, ifpc_n, dyn_n, ext_cnt, used_bytes, r_e01, r_e08, r_ae09, r_8e09);
	venice_adreno_emit_line(ops, lbuf);
	return true;
}

static inline bool
venice_v87_dcvs_vote(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp, uint32_t level, struct venice_adreno_probe_summary *sum)
{
	if (ops == NULL || stp == NULL || level == 0u) {
		return true;
	}
	uint32_t idx = (level > 26u) ? 26u : level;
	uint32_t khz = venice_sm8950_opps[idx - 1u].freq_khz;
	uint32_t bus = 0xffff0000u | (venice_sm8950_opps[idx - 1u].bus_freq & 0xffffu);
	uint32_t vote[4] = { 0u, 1u, idx, bus };
	uint32_t err = UINT32_MAX;
	if (sum != NULL) {
		sum->hfi_msgs_sent++;
	}
	bool ok = venice_hfi_send_and_ack(ops, stp, VENICE_HFI_MSG_GX_BW_PERF_VOTE, vote, 4u, &err);
	if (ok && sum != NULL) {
		sum->hfi_acks_recv++;
	}
	char vbuf[128];
	(void)snprintf(vbuf, sizeof(vbuf),
	    "VENICE-ADRENO: step=18 dcvs_vote idx=%u khz=%u bus=0x%x ack=%u err=0x%x\n",
	    idx, khz, bus, ok ? 1u : 0u, err);
	venice_adreno_emit_line(ops, vbuf);
	return ok;
}

/* v30: dump a whole RPMh ARC level list so the next run shows what cmd-db really holds (R450: "gfx.lvl last=192"). */
static inline void
venice_log_rail(const struct venice_adreno_probe_ops *ops, const char *name, const uint16_t *lv, unsigned cnt)
{
	char b[200];
	size_t n = (size_t)snprintf(b, sizeof(b), "VENICE-ADRENO: step=16 rail_lvls %s n=%u [", name, cnt);
	for (unsigned i = 0u; i < cnt && i < VENICE_RAIL_MAX && n + 8u < sizeof(b); i++) {
		n += (size_t)snprintf(b + n, sizeof(b) - n, "%s%u", i != 0u ? " " : "", (unsigned)lv[i]);
	}
	if (n + 3u < sizeof(b)) {
		(void)snprintf(b + n, sizeof(b) - n, "]\n");
	}
	venice_adreno_emit_line(ops, b);
}

/* Local kgsl gen8_hwsched_first_open: 0x5c8dc allocates 8 KiB
 * for GMU init and 0x5c908 allocates 4 KiB for GPU boot. Place both
 * after the cache firmware high-water mark, before CB1 is installed.
 * All successful allocations stay in gmu_blocks, including partial
 * failures. Normal teardown frees them; a fault pins them with CB1. */
static inline bool
venice_warmboot_alloc(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	if (!ops || !st || st->gmu_space_is_on || st->gmu_block_count > VENICE_MAX_GMU_BLOCKS - 2u ||
	    st->warmboot_idx[0] != UINT32_MAX || st->warmboot_idx[1] != UINT32_MAX ||
	    st->hfi_mem_alloc_count != 0u || st->dma_retained) {
		return false;
	}
	uint64_t top = VENICE_WB_CACHE_FIRST;
	for (uint32_t i = 0u; i < st->gmu_block_count; ++i) {
		const struct venice_gmu_block *b = &st->gmu_blocks[i];
		if (b->gmu_va >= VENICE_WB_CACHE_LIMIT) continue;
		uint64_t end = (uint64_t)b->gmu_va + b->size;
		if (end > top) top = end;
	}
	top = (top + 4095u) & ~UINT64_C(4095);
	const uint64_t end = top + VENICE_WB_GMU_SIZE + VENICE_WB_GPU_SIZE;
	/* Keep the two descriptors in the cache gap between the maximum
	 * firmware ranges and RB0. No fallback to VRB, trace or dynamic HFI. */
	if (top < VENICE_CORE_AQE_VA + VENICE_CORE_MAX_UCODE_BYTES ||
	    end > VENICE_WB_CACHE_LIMIT || end > VENICE_CORE_RB_VA) {
		return false;
	}
	for (uint64_t va = top; va < end; va += 4096u) {
		if (venice_smmu_lookup_pte(&st->gmu_smmu, va) != 0u ||
		    venice_smmu_lookup_pte(&st->core_smmu, va) != 0u) {
			return false;
		}
	}
	if (!venice_gmu_alloc_and_map(ops, st, (uint32_t)top, VENICE_WB_GMU_SIZE,
	    &st->warmboot_idx[VENICE_WB_GMU]) ||
	    !venice_gmu_alloc_and_map(ops, st, (uint32_t)top + VENICE_WB_GMU_SIZE,
	    VENICE_WB_GPU_SIZE, &st->warmboot_idx[VENICE_WB_GPU])) {
		return false;
	}
	char line[160];
	(void)snprintf(line, sizeof(line),
	    "VENICE-ADRENO: step=13 warmboot cb=1 init=0x%x+0x%x boot=0x%x+0x%x\n",
	    (uint32_t)top, VENICE_WB_GMU_SIZE, (uint32_t)top + VENICE_WB_GMU_SIZE, VENICE_WB_GPU_SIZE);
	venice_adreno_emit_line(ops, line);
	return true;
}

static inline bool
venice_hfi_warmboot(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, struct venice_adreno_probe_summary *local,
    uint32_t phase, uint32_t op)
{
	if (!ops || !st || !local || !st->warmboot_supported || !st->gmu_space_is_on || !st->hfi_started ||
	    st->hfi_broken || st->dma_retained || phase > VENICE_WB_GPU ||
	    (op != VENICE_WB_SET && op != VENICE_WB_QUERY) ||
	    st->warmboot_active != (op == VENICE_WB_SET ? 0u : phase + 1u)) {
		return false;
	}
	uint32_t init = st->warmboot_idx[VENICE_WB_GMU], boot = st->warmboot_idx[VENICE_WB_GPU];
	if (init >= st->gmu_block_count || boot >= st->gmu_block_count ||
	    st->gmu_block_count > VENICE_MAX_GMU_BLOCKS || init == boot) return false;
	const struct venice_gmu_block *a = &st->gmu_blocks[init], *b = &st->gmu_blocks[boot];
	if (a->size != VENICE_WB_GMU_SIZE || b->size != VENICE_WB_GPU_SIZE ||
	    a->gmu_va < VENICE_CORE_AQE_VA + VENICE_CORE_MAX_UCODE_BYTES ||
	    (uint64_t)a->gmu_va + a->size != b->gmu_va ||
	    (uint64_t)b->gmu_va + b->size > VENICE_CORE_RB_VA ||
	    a->host_va == b->host_va) return false;
	const struct venice_gmu_block *desc = phase == VENICE_WB_GPU ? b : a;
	if (!venice_cp_pages_match(ops, &st->gmu_smmu, desc->gmu_va, desc->host_va, desc->size)) {
		return false;
	}
	uint32_t cmd[5] = {0u, 0u, op, desc->gmu_va, desc->size};
	uint32_t err = UINT32_MAX;
	local->hfi_msgs_sent++;
	bool ack = venice_hfi_send_and_ack(ops, st, VENICE_HFI_MSG_WARMBOOT_CMD, cmd, 5u, &err);
	if (ack) {
		local->hfi_acks_recv++;
		st->warmboot_active = op == VENICE_WB_SET ? phase + 1u : 0u;
	}
	char line[176];
	(void)snprintf(line, sizeof(line),
	    "VENICE-ADRENO: step=%u warmboot phase=%s op=%u gmu_va=0x%x size=0x%x ack=%u err=0x%x\n",
	    phase == VENICE_WB_GPU ? 18u : 16u, phase == VENICE_WB_GPU ? "gpu" : "gmu",
	    op, desc->gmu_va, desc->size, ack ? 1u : 0u, err);
	venice_adreno_emit_line(ops, line);
	return ack;
}

/* M261DB KGSL gen8_hwcg_set(1), 0x4d938..0x4d9c4. The 0x80e00
 * descriptor reaches this path via gen8_start before SQE/AQE.
 * Each status sample follows one nominal microsecond of busy wait.
 * The selector is cleared only on acknowledgement, as in KGSL.
 * A timeout goes straight to the existing stop path, without a snapshot. */
static __attribute__((noinline)) bool
venice_p2s_handshake(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st)
{
	uint32_t status = 0u, polls = 0u;
	const char *result = "unavailable";
	char line[144];
	bool ok = false;
	if (ops->p2s_spin_us && st->gx_on && st->core_space_is_on &&
	    !st->hfi_broken && !st->hfi_gpu_fault_seen &&
	    venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x9au), 1u) &&
	    venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x9bu), 1u) &&
	    venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x9cu), 1u)) {
		while (polls < 3u) {
			ops->p2s_spin_us(ops->ctx, 1u);
			if (!venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x9fu), &status)) break;
			polls++;
			if (status == UINT32_MAX) {
				result = "invalid";
				break;
			}
			if (status & 1u) {
				ok = venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x9au), 0u);
				result = ok ? "ack" : "release_failed";
				break;
			}
			if (polls == 3u) result = "timeout";
		}
	}
	venice_cp_posted_write_sync();
	(void)snprintf(line, sizeof(line),
	    "VENICE-ADRENO: step=17 hwcg_p2s=%s polls=%u extra=0\n",
	    result, polls);
	venice_adreno_emit_line(ops, line);
	return ok;
}

static __attribute__((noinline)) bool
venice_step17_apply_gen8_start(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp, uint32_t *reg_count_out, bool *hwcg_out, bool *hwcg_tx_out)
{
	static const struct {
		uint32_t reg_off;
		uint32_t val;
	} nonctxt_global[] = {
		{ VENICE_GPU_REG_OFF(0x00814u), 0x00000101u },
		{ VENICE_GPU_REG_OFF(0x0084au), 0x00000001u },
		{ VENICE_GPU_REG_OFF(0x00440u), 0x00000001u },
		{ VENICE_GPU_REG_OFF(0x005ecu), 0x00000001u },
		{ VENICE_GPU_REG_OFF(0x00500u), 0x00000001u },
		{ VENICE_GPU_REG_OFF(0x0007du), 0x70809060u },
		{ VENICE_GPU_REG_OFF(0x0007eu), 0x30000000u },
		{ VENICE_GPU_REG_OFF(0x00010u), 0x00000030u },
		{ VENICE_GPU_REG_OFF(0x00011u), 0x00000030u },
		{ VENICE_GPU_REG_OFF(0x00008u), 0x22122212u },
		{ VENICE_GPU_REG_OFF(0x0009du), 0x00000040u },
		{ VENICE_GPU_REG_OFF(0x0ae03u), 0x01000000u },
		{ VENICE_GPU_REG_OFF(0x0ae09u), 0x00820800u },
		{ VENICE_GPU_REG_OFF(0x0ae0au), 0x00300000u },
		{ VENICE_GPU_REG_OFF(0x0ae0bu), 0x00000020u },
		{ VENICE_GPU_REG_OFF(0x0ae14u), 0x00000008u },
		{ VENICE_GPU_REG_OFF(0x0ae0fu), 0x0000003fu },
		{ VENICE_GPU_REG_OFF(0x0ae6cu), 0x04000000u },
		{ VENICE_GPU_REG_OFF(0x0ae73u), 0x00020000u },
		{ VENICE_GPU_REG_OFF(0x0ae76u), 0x00000002u },
		{ VENICE_GPU_REG_OFF(0x0ae6bu), 0x00000080u },
		{ VENICE_GPU_REG_OFF(0x0ae6du), 0x0001ff00u },
		{ VENICE_GPU_REG_OFF(0x0ae0eu), 0x00000024u },
		{ VENICE_GPU_REG_OFF(0x0b600u), 0x10100000u },
		{ VENICE_GPU_REG_OFF(0x0b602u), 0x00000720u },
		{ VENICE_GPU_REG_OFF(0x00e01u), 0x80080000u },
		{ VENICE_GPU_REG_OFF(0x00f01u), 0x00001000u },
		{ VENICE_GPU_REG_OFF(0x00e15u), 0x80000000u },
		{ VENICE_GPU_REG_OFF(0x00e16u), 0x01410000u },
		{ VENICE_GPU_REG_OFF(0x00f02u), 0x00000800u },
		{ VENICE_GPU_REG_OFF(0x00e12u), 0x010240e0u },
		{ VENICE_GPU_REG_OFF(0x00e10u), 0x00000020u },
		{ VENICE_GPU_REG_OFF(0x00df8u), 0x00080004u },
		/* v102: stock gen8_start (0x4e974..0x4e9f0) UCHE/CCHE trap & write-thru base */
		{ VENICE_GPU_REG_OFF(0x00e08u), 0xfffff000u },
		{ VENICE_GPU_REG_OFF(0x00e09u), 0x0001ffffu },
		{ VENICE_GPU_REG_OFF(0x00e06u), 0xfffff000u },
		{ VENICE_GPU_REG_OFF(0x00e07u), 0x0001ffffu },
		{ VENICE_GPU_REG_OFF(0x00f06u), 0xfffff000u },
		{ VENICE_GPU_REG_OFF(0x00f07u), 0x0001ffffu },
		{ VENICE_GPU_REG_OFF(0x00f04u), 0xfffff000u },
		{ VENICE_GPU_REG_OFF(0x00f05u), 0x0001ffffu },
		/* gen8_start (0x4e6f8..0x4f6f8) */
		{ VENICE_GPU_REG_OFF(0x0019eu), 0xffffffffu },
		{ VENICE_GPU_REG_OFF(0x00460u), 0x00000001u },
		{ VENICE_GPU_REG_OFF(0x0b607u), 0x3fe05ff4u },
		{ VENICE_GPU_REG_OFF(0x0b608u), 0x3fa0ebeeu },
		{ VENICE_GPU_REG_OFF(0x0b609u), 0x3f5193edu },
		{ VENICE_GPU_REG_OFF(0x0b60au), 0x3f0243f0u },
		{ VENICE_GPU_REG_OFF(0x0b60bu), 0x00000000u },
		{ VENICE_GPU_REG_OFF(0x0b60cu), 0x3fd093e8u },
		{ VENICE_GPU_REG_OFF(0x0b60du), 0x3f4133dcu },
		{ VENICE_GPU_REG_OFF(0x0b60eu), 0x3ea1dfdbu },
		{ VENICE_GPU_REG_OFF(0x0b60fu), 0x3e0283e0u },
		{ VENICE_GPU_REG_OFF(0x0b610u), 0x0000ac2bu },
		{ VENICE_GPU_REG_OFF(0x0b611u), 0x0000f01du },
		{ VENICE_GPU_REG_OFF(0x0b612u), 0x00114412u },
		{ VENICE_GPU_REG_OFF(0x0b613u), 0x0021980au },
		{ VENICE_GPU_REG_OFF(0x0b614u), 0x0051ec05u },
		{ VENICE_GPU_REG_OFF(0x0b615u), 0x0000380eu },
		{ VENICE_GPU_REG_OFF(0x0b616u), 0x3ff09001u },
		{ VENICE_GPU_REG_OFF(0x0b617u), 0x3fc10bfau },
		{ VENICE_GPU_REG_OFF(0x0b618u), 0x3f9193f7u },
		{ VENICE_GPU_REG_OFF(0x0b619u), 0x3f7227f7u },
		{ VENICE_GPU_REG_OFF(0x00e11u), 0x00000080u },
		{ VENICE_GPU_REG_OFF(0x0002fu), 0x40000000u },
		{ VENICE_GPU_REG_OFF(0x0058fu), 0x40000000u },
		{ VENICE_GPU_REG_OFF(0x0f803u), 0x00000000u },
		{ VENICE_GPU_REG_OFF(0x0f800u), 0xf0000000u },
		{ VENICE_GPU_REG_OFF(0x0f801u), 0x00000000u },
		{ VENICE_GPU_REG_OFF(0x0f802u), 0x10000000u },
	};
	static const uint32_t pipes[3] = {
		VENICE_APERTURE_PIPE0, VENICE_APERTURE_PIPE1, VENICE_APERTURE_PIPE2,
	};
	/* v36 opt-in: 23 missing pipe_mask=0x2/0x6 entries from msm_kgsl.ko gen8_14_0_nonctxt_regs (.rodata+0xa078) + 0x00605 + PIPE1 0x008b4 */
	static const struct {
		uint32_t reg_off;
		uint32_t val;
		uint32_t pipe_mask;
	} nonctxt_pipes[] = {
		{ VENICE_GPU_REG_OFF(0x08702u), 0x01000800u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x08600u), 0x00200000u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09e0au), 0x00000001u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09e0du), 0x10010000u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09e64u), 0x00000002u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09e50u), 0x00000803u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09f20u), 0x00000200u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09e22u), 0x00400000u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09e23u), 0x00500050u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09f23u), 0x50000000u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x08e07u), 0x00000068u, 0x2u },
		{ VENICE_GPU_REG_OFF(0x08e06u), 0x00000600u, 0x2u },
		{ VENICE_GPU_REG_OFF(0x08e04u), 0x00020000u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x08e09u), 0x0c000000u, 0x2u },
		{ VENICE_GPU_REG_OFF(0x08e01u), 0x00000060u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x08f01u), 0x00000007u, 0x2u },
		{ VENICE_GPU_REG_OFF(0x08f02u), 0x00004000u, 0x2u },
		{ VENICE_GPU_REG_OFF(0x0a600u), 0x00008000u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x0a639u), 0x00500050u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x0a63au), 0x00600060u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x0a63bu), 0x00200020u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x0a63cu), 0x00080020u, 0x6u },
		{ VENICE_GPU_REG_OFF(0x09741u), 0x00000001u, 0x6u },
	};
	/* v37 opt-in: 57 gen8_11_0_protected_regs entries (.rodata+0x93a8) + 0x008af on PIPE0/1/2 */
	static const struct {
		uint32_t reg_off;
		uint32_t val;
	} protected_regs[] = {
		{ VENICE_GPU_REG_OFF(0x00850u), 0x0e6c0008u },
		{ VENICE_GPU_REG_OFF(0x00851u), 0x022c03b4u },
		{ VENICE_GPU_REG_OFF(0x00852u), 0x807c0440u },
		{ VENICE_GPU_REG_OFF(0x00853u), 0x017c0580u },
		{ VENICE_GPU_REG_OFF(0x00854u), 0x847c05e0u },
		{ VENICE_GPU_REG_OFF(0x00855u), 0x0014074au },
		{ VENICE_GPU_REG_OFF(0x00856u), 0x006c0759u },
		{ VENICE_GPU_REG_OFF(0x00857u), 0x80280775u },
		{ VENICE_GPU_REG_OFF(0x00858u), 0x00000789u },
		{ VENICE_GPU_REG_OFF(0x00859u), 0x004c078cu },
		{ VENICE_GPU_REG_OFF(0x0085au), 0x80a40800u },
		{ VENICE_GPU_REG_OFF(0x0085bu), 0x82bc0837u },
		{ VENICE_GPU_REG_OFF(0x0085cu), 0x032408e7u },
		{ VENICE_GPU_REG_OFF(0x0085du), 0x830c08ecu },
		{ VENICE_GPU_REG_OFF(0x0085eu), 0x894009b1u },
		{ VENICE_GPU_REG_OFF(0x0085fu), 0x80200c07u },
		{ VENICE_GPU_REG_OFF(0x00860u), 0x00040ce0u },
		{ VENICE_GPU_REG_OFF(0x00861u), 0x00000df0u },
		{ VENICE_GPU_REG_OFF(0x00862u), 0x80000df1u },
		{ VENICE_GPU_REG_OFF(0x00863u), 0x800c0df5u },
		{ VENICE_GPU_REG_OFF(0x00864u), 0x001c0df9u },
		{ VENICE_GPU_REG_OFF(0x00865u), 0x80000e01u },
		{ VENICE_GPU_REG_OFF(0x00866u), 0xfffc0e03u },
		{ VENICE_GPU_REG_OFF(0x00867u), 0x83143c00u },
		{ VENICE_GPU_REG_OFF(0x00868u), 0x00e43cc6u },
		{ VENICE_GPU_REG_OFF(0x00869u), 0xfffc3d00u },
		{ VENICE_GPU_REG_OFF(0x0086au), 0x87fc8600u },
		{ VENICE_GPU_REG_OFF(0x0086bu), 0x83fc8e00u },
		{ VENICE_GPU_REG_OFF(0x0086cu), 0x00008f00u },
		{ VENICE_GPU_REG_OFF(0x0086du), 0x86f88f01u },
		{ VENICE_GPU_REG_OFF(0x0086eu), 0x87fc9600u },
		{ VENICE_GPU_REG_OFF(0x0086fu), 0x0b94981au },
		{ VENICE_GPU_REG_OFF(0x00870u), 0x87fc9e00u },
		{ VENICE_GPU_REG_OFF(0x00871u), 0x87fca600u },
		{ VENICE_GPU_REG_OFF(0x00872u), 0x8000a82eu },
		{ VENICE_GPU_REG_OFF(0x00873u), 0x8000ae00u },
		{ VENICE_GPU_REG_OFF(0x00874u), 0x8010ae02u },
		{ VENICE_GPU_REG_OFF(0x00875u), 0x8018ae08u },
		{ VENICE_GPU_REG_OFF(0x00876u), 0x82fcae10u },
		{ VENICE_GPU_REG_OFF(0x00877u), 0x00bcaed0u },
		{ VENICE_GPU_REG_OFF(0x00878u), 0x89fcaf00u },
		{ VENICE_GPU_REG_OFF(0x00879u), 0xfffcb600u },
		{ VENICE_GPU_REG_OFF(0x0087au), 0xfffcdc00u },
		{ VENICE_GPU_REG_OFF(0x0087bu), 0x7ffcfc00u },
		{ VENICE_GPU_REG_OFF(0x0087cu), 0x80fd8400u },
		{ VENICE_GPU_REG_OFF(0x0087du), 0x04fd8440u },
		{ VENICE_GPU_REG_OFF(0x0087eu), 0xfffd8580u },
		{ VENICE_GPU_REG_OFF(0x0087fu), 0xfffdac00u },
		{ VENICE_GPU_REG_OFF(0x00880u), 0xfffdcc00u },
		{ VENICE_GPU_REG_OFF(0x00881u), 0x91ddf400u },
		{ VENICE_GPU_REG_OFF(0x00882u), 0x141df878u },
		{ VENICE_GPU_REG_OFF(0x00883u), 0x8ca5f930u },
		{ VENICE_GPU_REG_OFF(0x00884u), 0xfffdfd80u },
		{ VENICE_GPU_REG_OFF(0x00885u), 0x81fe7800u },
		{ VENICE_GPU_REG_OFF(0x00886u), 0x0e167880u },
		{ VENICE_GPU_REG_OFF(0x00887u), 0x80d67882u },
		{ VENICE_GPU_REG_OFF(0x0088fu), 0x80027c06u },
	};
	bool do_pipes = (stp->feature_flags & VENICE_ADRENO_F_GEN8_PIPES) != 0u;
	bool do_extra = (stp->feature_flags & VENICE_ADRENO_F_GEN8_EXTRA) != 0u;
	uint32_t cnt = 0u;
	uint32_t apr_all = venice_aperture_host_all(stp);
	if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all)) {
		return false;
	}
	bool no_hang_both = (stp->feature_flags & VENICE_ADRENO_F_NO_HANG_INT) != 0u;
	bool no_hang_58f = no_hang_both || ((stp->feature_flags & VENICE_ADRENO_F_NO_58F_INT) != 0u);
	for (size_t i = 0u; i < sizeof(nonctxt_global) / sizeof(nonctxt_global[0]); i++) {
		uint32_t val = nonctxt_global[i].val;
		/* SM8950 KGSL gen8_start 0x4ef8c..0x4efb0 sets enable and
		 * core[0x9c] together. Never transiently arm with zero cycles
		 * before updating the slice detector in the CP_FIX path. */
		if (nonctxt_global[i].reg_off == VENICE_GPU_REG_OFF(0x0002fu) &&
		    (stp->feature_flags & VENICE_ADRENO_F_CP_FIX) != 0u) {
			val |= 0x00cfffffu;
		}
		if (no_hang_both && nonctxt_global[i].reg_off == VENICE_GPU_REG_OFF(0x0002fu)) {
			val &= ~0x40000000u;
		} else if (no_hang_58f && nonctxt_global[i].reg_off == VENICE_GPU_REG_OFF(0x0058fu)) {
			val &= ~0x40000000u;
		}
		if (!venice_gpu_wr32(ops, stp, nonctxt_global[i].reg_off, val)) {
			return false;
		}
		cnt++;
	}
	if (do_pipes) {
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x00605u), 0x07000031u)) {
			return false;
		}
		cnt++;
		for (size_t p = 0u; p < 2u; p++) {
			uint32_t pbit = 1u << (p + 1u); /* bit1=PIPE0 (0x1000), bit2=PIPE1 (0x2000) */
			if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, pipes[p])) {
				return false;
			}
			for (size_t i = 0u; i < sizeof(nonctxt_pipes) / sizeof(nonctxt_pipes[0]); i++) {
				if ((nonctxt_pipes[i].pipe_mask & pbit) == 0u) {
					continue;
				}
				if (!venice_gpu_wr32(ops, stp, nonctxt_pipes[i].reg_off, nonctxt_pipes[i].val)) {
					return false;
				}
				cnt++;
			}
		}
	}
	/* PIPE0/1/2 protect & aperture regs per gen8_start (0x4efd0..0x4f694) */
	for (size_t p = 0u; p < 3u; p++) {
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, pipes[p]) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_PROTECT_CNTL_PIPE, 0xffff000bu) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0084du), p == 0u ? 0x6fu : 0xfu) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x008b8u), p == 1u ? 0x07683f7fu : 0x07e83f7fu)) {
			return false;
		}
		cnt += 3u;
		if (p == 0u) {
			if (!venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x008b4u), 0x77fu) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x08e50u), 1u)) {
				return false;
			}
			cnt += 2u;
		} else if (do_pipes && (p == 1u || p == 2u)) {
			if (!venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x008b4u), 0x77fu)) {
				return false;
			}
			cnt++;
		}
	}
	if (do_pipes) {
		/* v102: stock gen8_start (0x4f558..0x4f644) pipes 4..7 (DDE_BR, DDE_BV, AQE0, AQE1) */
		for (uint32_t pipe = 4u; pipe <= 7u; pipe++) {
			if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, pipe << 12) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0084du), 0x0fu) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x008b8u), 0x07e83f7fu) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x008b4u), 0x77fu)) {
				return false;
			}
			cnt += 3u;
		}
	}
	if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all) ||
	    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x008b6u), 0x007f007fu)) {
		return false;
	}
	cnt++;
	if (do_extra) {
		/* gen8_start UBWC/HBB (DTB ubwc-mode=6, min-access-length=32, gen8_14_0+0xb8 hbb=16) */
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE1) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x08700u), 0x00000060u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE0) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x08700u), 0x00000060u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x08e08u), 0x00000046u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x08f00u), 0x00028040u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0ae02u), 0x00000026u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0b604u), 0x00000006u)) {
			return false;
		}
		cnt += 6u;
		/* gen8_11_0_protected_regs (57 entries) on HOST_ALL + 0x008af=0x80027c06 on PIPE0/1/2 */
		for (size_t i = 0u; i < sizeof(protected_regs) / sizeof(protected_regs[0]); i++) {
			if (!venice_gpu_wr32(ops, stp, protected_regs[i].reg_off, protected_regs[i].val)) {
				return false;
			}
			cnt++;
		}
		for (size_t p = 0u; p < 3u; p++) {
			if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, pipes[p]) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x008afu), 0x80027c06u)) {
				return false;
			}
			cnt++;
		}
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all)) {
			return false;
		}
	}
	if ((stp->feature_flags & VENICE_ADRENO_F_CP_FIX) != 0u) {
		/* gen8_start (0x4e700..0x4e744 & 0x4e920..0x4e970): program GMEM base. */
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x00f08u), VENICE_GPU_GMEM_BASE) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x00f09u), 0u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0ae10u), VENICE_GPU_GMEM_BASE) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0ae11u), 0u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x00f0au), VENICE_GPU_GMEM_BASE) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x00f0bu), 0u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0ae12u), VENICE_GPU_GMEM_BASE) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0ae13u), 0u)) {
			return false;
		}
		cnt += 8u;
	}
	/* GMU-side gen8_start (0x4ea24..0x4f074) & gen8_14_0 hwcg (0x78a0) */
	bool hwcg_ok = false;
	bool hwcg_tx_ok = false;
	if (stp->gmu_va != 0u) {
		uint32_t f19_1 = 4u;
		if ((stp->feature_flags & VENICE_ADRENO_F_CP_FIX) != 0u) {
			/* gen8_start (0x4ea38..0x4ea58): gen8_14_0 bit12=1 (bcl_enabled) -> RMW (0xff00, 0x2600) */
			f19_1 = 0x2604u;
		}
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_FEATURE_REG_1, f19_1);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_MASK, 0xff000000u);
		uint32_t f19 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_FEATURE_REG);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_FEATURE_REG, (f19 & ~0xffu) | 0x20u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_PWR_CLK_REG, 1u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_HWCG_0, 0x02220000u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_HWCG_1, 0x00110111u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_HWCG_2, 0x00055555u);
		hwcg_ok = true;
	}
	if (ops->p2s_spin_us) {
		if (do_extra || !hwcg_ok || !venice_p2s_handshake(ops, stp)) return false;
		hwcg_tx_ok = true;
	} else if (do_extra) {
		/* gen8_hwcg_set(1) P2S TX handshake (0x4d938..0x4d9c0) */
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0009au), 1u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0009bu), 1u) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0009cu), 1u)) {
			return false;
		}
		for (uint32_t ti = 0u; ti < 3u; ti++) {
			uint32_t txst = 0u;
			venice_adreno_wait_us(ops, 1000u);
			if (venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0009fu), &txst) && (txst & 1u) != 0u) {
				hwcg_tx_ok = true;
				break;
			}
		}
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_REG_OFF(0x0009au), 0u)) {
			return false;
		}
	}
	/* The P2S helper has already issued this barrier before logging. */
	if (!ops->p2s_spin_us) venice_cp_posted_write_sync();
	if (reg_count_out != NULL) {
		*reg_count_out = cnt;
	}
	if (hwcg_out != NULL) {
		*hwcg_out = hwcg_ok;
	}
	if (hwcg_tx_out != NULL) {
		*hwcg_tx_out = hwcg_tx_ok;
	}
	return true;
}

static inline uint32_t
venice_resolve_init_opp(const struct venice_adreno_probe_ops *ops)
{
	if (ops != NULL && ops->dcvs_level >= 1u && ops->dcvs_level <= 26u) {
		return ops->dcvs_level;
	}
	return VENICE_HFI_INIT_OPP_LEVEL;
}

static inline uint32_t
venice_resolve_min_opp(const struct venice_adreno_probe_ops *ops, uint32_t init_opp)
{
	if (ops == NULL || ops->dcvs_mode == 0u) {
		return init_opp; /* Exact fastsubmit-v1 fallback when dcvs_mode=0 */
	}
	uint32_t req = (ops->dcvs_min_opp >= 1u && ops->dcvs_min_opp <= 26u)
	    ? ops->dcvs_min_opp : VENICE_DCVS_OPP_IDLE;
	return req <= init_opp ? req : init_opp;
}

static inline uint32_t
venice_resolve_max_opp(const struct venice_adreno_probe_ops *ops)
{
	if (ops == NULL || ops->dcvs_mode == 0u) {
		return VENICE_DCVS_OPP_MAX_HW;
	}
	uint32_t req = (ops->dcvs_max_opp >= 1u && ops->dcvs_max_opp <= 26u)
	    ? ops->dcvs_max_opp : VENICE_DCVS_OPP_MAX_HW;
	return req;
}

/*
 * Runtime GMU DCVS HFI vote via SET_VALUE(104/105/108).
 * ZERO PMIC rail mutations; strictly checks active/unpaused/unfaulted state.
 * Tri-state return: transient hfi_cmd_busy / hfi_drain_busy / pause / !cx_on
 * returns VENICE_HFI_CMD_BUSY_RETRY without latching dcvs_runtime_failed, while
 * genuine HFI NACK or ACK timeout latches dcvs_runtime_failed=1.
 */
static inline enum venice_hfi_cmd_status
venice_dcvs_send_prop_hfi_status(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t prop_id, uint32_t opp)
{
	if (ops == NULL || st == NULL || opp < 1u || opp > 26u) {
		return VENICE_HFI_CMD_FATAL_ERR;
	}
	enum venice_hfi_cmd_status pre = venice_hfi_dcvs_guard_status(st);
	if (pre != VENICE_HFI_CMD_OK) {
		return pre;
	}
	uint32_t cmd[4] = { 0u, prop_id, 0u, opp };
	uint32_t err = UINT32_MAX;
	enum venice_hfi_cmd_status rc = venice_hfi_send_and_ack_dcvs_status(ops, st,
	    VENICE_HFI_MSG_SET_VALUE, cmd, 4u, &err);
	if (rc == VENICE_HFI_CMD_BUSY_RETRY) {
		return VENICE_HFI_CMD_BUSY_RETRY;
	}
	if (rc != VENICE_HFI_CMD_OK || err != 0u) {
		__atomic_store_n(&st->dcvs_runtime_failed, 1u, __ATOMIC_RELEASE);
		char ebuf[144];
		(void)snprintf(ebuf, sizeof(ebuf),
		    "VENICE-ADRENO: dcvs_rt fail prop=%u opp=%u err=0x%x (runtime DCVS disabled)\n",
		    prop_id, opp, err);
		venice_adreno_emit_line(ops, ebuf);
		return VENICE_HFI_CMD_FATAL_ERR;
	}
	if (prop_id == VENICE_HFI_PROP_INIT_OPP) {
		st->current_opp = opp;
		st->current_core_hz = (uint64_t)venice_sm8950_opps[opp - 1u].freq_khz * 1000ULL;
	} else if (prop_id == VENICE_HFI_PROP_THERM_MAX_OPP) {
		st->dcvs_therm_cap_opp = opp;
	}
	return VENICE_HFI_CMD_OK;
}

static inline bool
venice_dcvs_send_prop_hfi(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t prop_id, uint32_t opp)
{
	return venice_dcvs_send_prop_hfi_status(ops, st, prop_id, opp) == VENICE_HFI_CMD_OK;
}

static __attribute__((noinline)) bool
venice_step16_hfi_boot(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp, struct venice_adreno_probe_summary *local,
    const uint32_t *perf_tbl, uint32_t perf_dwords,
    const uint32_t *dcvs_tbl, uint32_t dcvs_dwords,
    const uint32_t *bw_tbl)
{
	/* Match msm_kgsl.ko gen8_hwsched_hfi_start (0x62abc) exact order:
	 * perf_tbl -> bw_tbl -> gmu_dcvs_req -> feature_ctrl -> CORE_FW_START -> START -> default_votes */
	static const uint32_t feat_dcvs[4] = { 0u, VENICE_HFI_FEATURE_DCVS, 1u, 3u };
	static const uint32_t scaling_tbl[10] = { 0u, 0u, 9u, 1u, 1u, 1u, 1u, 2u, 0u, 0u };
	static const uint32_t feat_acd[4] = { 0u, VENICE_HFI_FEATURE_ACD, 1u, 0u };
	/* gen8_gmu_acd_probe (0x55f10): mask uses (2 << opp) -> bit 0 (OFF) is 0, bits 1..26 are set */
	static const uint32_t acd_tbl[69] = {
		0u, 1u, 0x07fffffeu, 1u, 26u,
		0xe82f5ffdu, 0xe82f5ffdu, 0xe82f5ffdu, 0xe82f5ffdu, 0xe82f5ffdu, 0xe82f5ffdu,
		0xe82f5ffdu, 0xe82f5ffdu, 0xe82f5ffdu, 0xc02e5ffdu, 0xc02d5ffdu, 0xc02c5ffdu,
		0xe02a5ffdu, 0x882f5ffdu, 0x882e5ffdu, 0xa82d5ffdu, 0x882d5ffdu, 0xa82c5ffdu,
		0xa82b5ffdu, 0xa82b5ffdu, 0xa82b5ffdu, 0xa82b5ffdu, 0xa82a5ffdu, 0xa8295ffdu,
		0x88295ffdu, 0x88295ffdu,
	};
	/* gen8_hfi_send_acd_feature_ctrl (0x5ac2c): SET_VALUE(112, 44), handled by GMU 0xf12e */
	static const uint32_t val_112[4] = { 0u, 112u, 0u, 44u };
	static const uint32_t feat_bcl[4] = { 0u, VENICE_HFI_FEATURE_BCL, 1u, 0u };
	static const uint32_t feat_hwsched[4] = { 0u, VENICE_HFI_FEATURE_HWSCHED, 1u, 0u };
	static const uint32_t feat_kprof[4] = { 0u, VENICE_HFI_FEATURE_KPROF, 1u, 0u };
	static const uint32_t feat_clx[4] = { 0u, VENICE_HFI_FEATURE_CLX, 1u, 0u };
	/* SM8950 gen8_14_0_clx_table (.rodata+0xa324 in msm_kgsl.ko): gates GMU 0x1680c/0x159ec/0x1579c dual-domain GX clocks */
	static const uint32_t clx_tbl[14] = {
		0u,
		0x00020001u,
		0x313c0000u, 0x0000000au, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000064u,
		0x307c0000u, 0x0000000au, 0x00000000u, 0x00000001u, 0x00000000u, 0x00000064u,
	};
	static const uint32_t feat_iff[4] = { 0u, VENICE_HFI_FEATURE_IFF_PCLX, 1u, 0u };
	static const uint32_t iff_pclx_tbl[21] = {
		0u, 0u, 10u, 2u, 8u,
		0x00000000u, 0x00000001u, 0x00000000u, 0x00000000u,
		0x00000000u, 0x0000000cu, 0x00000005u, 0x00007530u,
		0x00000100u, 0x00000001u, 0x00000000u, 0x00000000u,
		0x00000002u, 0x00000012u, 0x000007d0u, 0x00001388u,
	};
	/* v102: stock gen8_gmu_probe (0x55c30) + gen8_hfi_send_ifpc_feature_ctrl (0x5ad80): 0x1680 (300 us @ 19.2 MHz) */
	static const uint32_t feat_ifpc[4] = { 0u, VENICE_HFI_FEATURE_IFPC, 1u, 0x1680u };
	static const uint32_t feat_minbw[4] = { 0u, VENICE_HFI_FEATURE_MIN_BW, 1u, 0u };
	static const uint32_t feat_therm[4] = { 0u, VENICE_HFI_FEATURE_THERMAL, 1u, 0u };
	/* HFI_FEATURE_TDCVS (30) is intentionally omitted for SM8950 (adreno_gpu_core_gen8_14_0+0x24=0x1e, bit 5==0). */
	static const uint32_t feat_23[4] = { 0u, VENICE_HFI_FEATURE_23, 1u, 0u };
	static const uint32_t feat_26[4] = { 0u, VENICE_HFI_FEATURE_26, 0u, 0u };
	static const uint32_t feat_bail[4] = { 0u, VENICE_HFI_FEATURE_BAIL_OUT_TIMER, 1u, 0u };
	static const uint32_t feat_stats[4] = { 0u, VENICE_HFI_FEATURE_GMU_STATS, 1u, 0u };
	static const uint32_t val_119[4] = { 0u, 119u, 0u, 1u };
	static const uint32_t feat_thinmem[4] = { 0u, VENICE_HFI_FEATURE_THINMEM, 1u, 0xe0u };
	static const uint32_t spel_feat[10] = {
		0u, 1u, 1u, 0x00105557u, 0u, 0x50000085u, 0x10d1u, 0u, 0x2eu, 0x00ffffffu,
	};
	static const uint32_t feat_aqe[4] = { 0u, VENICE_HFI_FEATURE_AQE, 1u, 0u };
	static const uint32_t feat_thr[4] = { 0u, VENICE_HFI_FEATURE_THROTTLE, 1u, 0u };
	static const uint32_t core_fw[2] = { 0u, 0u };
	static const uint32_t hfi_start[1] = { 0u };
	uint32_t init_opp = venice_resolve_init_opp(ops);
	uint32_t max_opp = venice_resolve_max_opp(ops);
	uint32_t min_opp = venice_resolve_min_opp(ops, init_opp);
	if (min_opp > max_opp) min_opp = max_opp;
	if (init_opp > max_opp) init_opp = max_opp;
	stp->current_opp = init_opp;
	stp->current_core_hz = (uint64_t)venice_sm8950_opps[init_opp - 1u].freq_khz * 1000ULL;
	stp->dcvs_mode = (ops != NULL) ? ops->dcvs_mode : 0u;
	stp->dcvs_min_opp = min_opp;
	stp->dcvs_max_opp = max_opp;
	stp->dcvs_therm_cap_opp = max_opp;
	stp->ubwc_cfg = (ops != NULL) ? ops->ubwc_cfg : 0u;
	uint32_t def_init[4] = { 0u, VENICE_HFI_PROP_INIT_OPP, 0u, init_opp };
	uint32_t def_min[4]  = { 0u, VENICE_HFI_PROP_MIN_OPP, 0u, min_opp };
	uint32_t def_therm[4] = { 0u, VENICE_HFI_PROP_THERM_MAX_OPP, 0u, max_opp };

	const struct {
		uint32_t msg_id;
		const uint32_t *words;
		uint32_t dwords;
		bool required;
		uint32_t skip_grp; /* VENICE_HFI_SKIP_* group this optional message belongs to (0 = always sent) */
	} seq[] = {
		{ VENICE_HFI_MSG_PERF_TABLE,        perf_tbl,     perf_dwords, true, 0u },
		{ VENICE_HFI_MSG_BW_TABLE,          bw_tbl,      160u,         true, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_dcvs,     4u,         false, 0u },
		{ VENICE_HFI_MSG_PERF_TABLE,        dcvs_tbl,     dcvs_dwords, false, 0u },
		{ VENICE_HFI_MSG_PERF_TABLE,        scaling_tbl,  10u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_acd,      4u,         false, VENICE_HFI_SKIP_ACD },
		{ VENICE_HFI_MSG_ACD,               acd_tbl,      69u,         false, VENICE_HFI_SKIP_ACD },
		{ VENICE_HFI_MSG_SET_VALUE,         val_112,       4u,         false, VENICE_HFI_SKIP_ACD },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_bcl,      4u,         false, VENICE_HFI_SKIP_BCL },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_hwsched,  4u,         true, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_kprof,    4u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_clx,      4u,         false, VENICE_HFI_SKIP_CLX },
		{ VENICE_HFI_MSG_CLX,               clx_tbl,      14u,         false, VENICE_HFI_SKIP_CLX },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_iff,      4u,         false, VENICE_HFI_SKIP_IFF_PCLX },
		{ VENICE_HFI_MSG_PERF_TABLE,        iff_pclx_tbl, 21u,         false, VENICE_HFI_SKIP_IFF_PCLX },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_ifpc,     4u,         false, VENICE_HFI_SKIP_IFPC },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_minbw,    4u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_therm,    4u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_23,       4u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_26,       4u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_bail,     4u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_stats,    4u,         false, 0u },
		{ VENICE_HFI_MSG_SET_VALUE,         val_119,       4u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_thinmem,  4u,         false, 0u },
		{ VENICE_HFI_MSG_SPEL_FEATURE_CTRL, spel_feat,    10u,         false, 0u },
		{ VENICE_HFI_MSG_CORE_FW_START,     core_fw,       2u,         true, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_aqe,      4u,         false, 0u },
		{ VENICE_HFI_MSG_FEATURE_CTRL,      feat_thr,      4u,         false, 0u },
		{ VENICE_HFI_MSG_START,             hfi_start,     1u,         true, 0u },
		{ VENICE_HFI_MSG_SET_VALUE,         def_init,      4u,         false, 0u },
		{ VENICE_HFI_MSG_SET_VALUE,         def_min,       4u,         false, 0u },
		{ VENICE_HFI_MSG_SET_VALUE,         def_therm,     4u,         false, 0u },
	};
	char buf[160];
	if ((stp->feature_flags & VENICE_ADRENO_F_HFI_PREAMBLE) != 0u) {
		/*
		 * GET_VALUE(125) identifies warmboot support. Only a positive
		 * response permits the paired SET and QUERY, never EXEC.
		 */
		/* payload arrays include the header slot (word 0 is replaced by the header; word 1 = property, FW 0xfe78) */
		uint32_t gv[3] = { 0u, 125u, 0u };
		uint32_t gerr = 0u;
		local->hfi_msgs_sent++;
		bool gok = venice_hfi_send_and_ack(ops, stp, VENICE_HFI_MSG_GET_VALUE, gv, 3u, &gerr);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=16 get_value prop=125 ok=%u err=0x%x ack=[0x%x 0x%x 0x%x 0x%x 0x%x] val=0x%x\n",
		    gok ? 1u : 0u, gerr, stp->last_ack[0], stp->last_ack[1], stp->last_ack[2], stp->last_ack[3],
		    stp->last_ack[4], stp->last_ack[2]);
		venice_adreno_emit_line(ops, buf);
		stp->warmboot_supported = gok && stp->last_ack_n >= 4u && stp->last_ack[2] == 1u;
		if (stp->warmboot_supported) {
			if (!venice_hfi_warmboot(ops, stp, local, VENICE_WB_GMU, VENICE_WB_SET) ||
			    ((stp->feature_flags & VENICE_ADRENO_F_TRACE_T2_POST) == 0u &&
			    !venice_hfi_warmboot(ops, stp, local, VENICE_WB_GMU, VENICE_WB_QUERY))) {
				local->failed_step = 16u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 fail=warmboot_init\n");
				return false;
			}
		}
	}
	for (size_t i = 0u; i < sizeof(seq) / sizeof(seq[0]); i++) {
		uint32_t ack_err = 0u;
		bool start_msg = seq[i].msg_id == VENICE_HFI_MSG_START;
		if (seq[i].words == feat_aqe) {
			/* KGSL gates LPAC separately from AQE. Venice currently
			 * owns only SID 0 (user) and SID 5 (GMU), not gfx3d_lpac
			 * SID 1. Even an AQE1 base does not establish that context.
			 * Omit the optional LPAC request, without sending a disable. */
			venice_adreno_emit_line(ops,
			    "VENICE-ADRENO: step=16 lpac_request=0 feature=24 reason=no_sid1_context\n");
			if ((stp->feature_flags & VENICE_ADRENO_F_SQE_ONLY) != 0u) {
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 aqe_request=0 sqe_only=1\n");
				continue;
			}
		}
		if (seq[i].skip_grp != 0u && (stp->hfi_skip_mask & seq[i].skip_grp) != 0u) {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=16 hfi_skip idx=%u msg=%u grp=0x%x\n",
			    (unsigned)i, seq[i].msg_id, seq[i].skip_grp);
			venice_adreno_emit_line(ops, buf);
			continue;
		}
		if (seq[i].msg_id == VENICE_HFI_MSG_ACD) {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=16 acd mask=0x%x val112=%u\n",
			    acd_tbl[2], val_112[3]);
			venice_adreno_emit_line(ops, buf);
		} else if (seq[i].msg_id == VENICE_HFI_MSG_START) {
			if (stp->gpucc_va != 0u) {
				uint32_t demet = ops->rd32(ops->ctx, stp->gpucc_va + VENICE_GPUCC_DEMET_CBCR);
				if ((stp->dpm_clk_off_mask & VENICE_DPMCLK_DEMET) != 0u) {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=16 demet=0x%x left_to_hw (stock Linux never SW-enables it)\n", demet);
					venice_adreno_emit_line(ops, buf);
				} else if ((demet & VENICE_CBCR_ENABLE) == 0u) {
					ops->wr32(ops->ctx, stp->gpucc_va + VENICE_GPUCC_DEMET_CBCR,
					    demet | VENICE_CBCR_ENABLE);
					venice_adreno_wait_us(ops, 10u);
					uint32_t demet_after = ops->rd32(ops->ctx,
					    stp->gpucc_va + VENICE_GPUCC_DEMET_CBCR);
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=16 demet_reenable=0x%x->0x%x\n",
					    demet, demet_after);
					venice_adreno_emit_line(ops, buf);
				}
			}
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 send_start\n");
		}
		local->hfi_msgs_sent++;
		bool ack_ok = venice_hfi_send_and_ack_ex(ops, stp, seq[i].msg_id,
		    seq[i].words, seq[i].dwords, &ack_err, start_msg);
		if (seq[i].words == dcvs_tbl && dcvs_dwords == 106u) {
			/* Report the table that was sent, not a measured clock.
			 * The feature-control message and GX vote are separate. */
			uint32_t idx = dcvs_tbl[6];
			uint32_t khz = idx > 0u && idx <= 26u ? venice_sm8950_opps[idx - 1u].freq_khz : 0u;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=16 dcvs_table words=%u default_idx=%u target_khz=%u ack_ok=%u ref=0x%x err=0x%x\n",
			    dcvs_dwords, idx, khz, ack_ok ? 1u : 0u,
			    ack_ok && stp->last_ack_n >= 2u ? stp->last_ack[1] : 0u, ack_err);
			venice_adreno_emit_line(ops, buf);
		}
		if (!ack_ok) {
			if (seq[i].required || stp->hfi_broken) {
				local->failed_step = 16u;
				stp->hfi_broken = true;
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=16 fail=hfi_msg(%u err=0x%x)\n",
				    seq[i].msg_id, ack_err);
				venice_adreno_emit_line(ops, buf);
				venice_dump_gmu_diag(ops, stp, "step=16");
				return false;
			}
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=16 hfi_opt_err idx=%u msg=%u arg=%u err=0x%x\n",
			    (unsigned)i, seq[i].msg_id,
			    seq[i].dwords > 1u ? seq[i].words[1] : 0u, ack_err);
			venice_adreno_emit_line(ops, buf);
		} else {
			local->hfi_acks_recv++;
		}
	}
	if ((stp->feature_flags & VENICE_ADRENO_F_TRACE_T2_POST) != 0u && stp->warmboot_supported &&
	    !venice_hfi_warmboot(ops, stp, local, VENICE_WB_GMU, VENICE_WB_QUERY)) {
		local->failed_step = 16u;
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 fail=warmboot_query\n");
		return false;
	}
	venice_hfi_drain_msgq(ops, stp);
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=16 gmu_dcvs init_opp=%u min_opp=%u target_khz=%u max_opp=%u mode=%u min_khz=%u max_khz=%u\n",
	    init_opp, min_opp,
	    venice_sm8950_opps[init_opp - 1u].freq_khz,
	    max_opp, stp->dcvs_mode,
	    venice_sm8950_opps[min_opp - 1u].freq_khz,
	    venice_sm8950_opps[max_opp - 1u].freq_khz);
	venice_adreno_emit_line(ops, buf);
	if (stp->hfi_broken) {
		local->failed_step = 16u;
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 fail=hfi_fault\n");
		return false;
	}
	return true;
}

/*
 * Clean reverse power-off returning GMU (CM3_SYSRESET=1), RSCC sleep, GMU SMMU
 * stream/CB1, GPUCC CX clocks, CX GDSC (0x03d99080), and GCC GPU votes back
 * to stock state. Safe for normal stop (wait_hw=true) or panic quiesce (wait_hw=false).
 */
/* v108: defined in venice_hwsched_submit_v70.h (included later) */
static inline void venice_v72_dump_hwsched_state(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t ctxt_id, const char *tag);

static inline bool
venice_adreno_teardown(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, bool wait_hw)
{
	char buf[224];
	/* Both quiesce and the deferred worker can reach here. A second
	 * caller must never run callbacks against partially released state. */
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || st == NULL ||
	    __atomic_exchange_n(&st->teardown_started, true, __ATOMIC_ACQ_REL) || !st->active) {
		return false;
	}
	__atomic_store_n(&st->dcvs_paused, 1u, __ATOMIC_RELEASE);
	if (st->gmu_va != 0u && st->cx_on && st->gmu_runs) {
		uint32_t ifpc_cnt = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_IFPC_COUNT);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: teardown v102_stats ifpc=%u fault=%u v109_dbgq drains=%u peak=%u err=%u\n",
		    ifpc_cnt, st->hfi_gpu_fault_seen ? 1u : 0u, st->v109_dbgq_drains, st->v109_dbgq_peak,
		    st->v109_dbgq_err_logged);
		venice_adreno_emit_line(ops, buf);
	}
	if (ops->cdc_flush_ms != 0u && !st->hfi_gpu_fault_seen) {
		uint32_t ms = (ops->cdc_flush_ms > 500u) ? 500u : ops->cdc_flush_ms;
		venice_adreno_emit_line(ops, "VENICE-ADRENO: teardown pre_slumber\n");
		venice_adreno_wait_us(ops, ms * 1000u);
	}
	/* v86: unregister live HWSCHED context (0x81) before PREPARE_SLUMBER/msg33 */
	if (st->hwsched_ctx_live) {
		st->hwsched_ctx_live = false;
		if (wait_hw && !st->hfi_broken && !st->hfi_gpu_fault_seen &&
		    st->hfi_block_idx < st->gmu_block_count && st->gmu_blocks[st->hfi_block_idx].host_va != 0u) {
			uint32_t unreg_ts = (st->hwsched_retired_ts >= st->hwsched_last_ts) ?
			    st->hwsched_last_ts : 0u;
			uint32_t unreg_cmd[3] = { 0u, 1u, unreg_ts };
			uint32_t unreg_err = UINT32_MAX;
			bool unreg_ok = venice_hfi_send_and_ack(ops, st, 129u, unreg_cmd, 3u, &unreg_err);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: teardown v86_unreg ts=%u ack=%u err=0x%x\n",
			    unreg_ts, unreg_ok ? 1u : 0u, unreg_err);
			venice_adreno_emit_line(ops, buf);
		}
	}
	static const struct {
		uint32_t bit;
		uint32_t reg;
	} gpucc_rev[] = {
		{ VENICE_GPUCLK_SMMU_VOTE,     VENICE_GPUCC_HLOS1_VOTE_SMMU_CLK },
		{ VENICE_GPUCLK_GX_ACCU_SHIFT, VENICE_GPUCC_GX_ACCU_SHIFT_CBCR },
		{ VENICE_GPUCLK_FREQ_MEASURE,  VENICE_GPUCC_FREQ_MEASURE_CBCR },
		{ VENICE_GPUCLK_DEMET,         VENICE_GPUCC_DEMET_CBCR },
		{ VENICE_GPUCLK_MXG_AHB,       VENICE_GPUCC_MXG_AHB_CBCR },
		{ VENICE_GPUCLK_HUB_AON,       VENICE_GPUCC_HUB_AON_CBCR },
		{ VENICE_GPUCLK_DPM,           VENICE_GPUCC_DPM_CBCR },
		{ VENICE_GPUCLK_CX_ACCU_SHIFT, VENICE_GPUCC_CX_ACCU_SHIFT_CBCR },
		{ VENICE_GPUCLK_MEMNOC_GFX,    VENICE_GPUCC_MEMNOC_GFX_CBCR },
		{ VENICE_GPUCLK_HUB_CX_INT,    VENICE_GPUCC_HUB_CX_INT_CBCR },
		{ VENICE_GPUCLK_CX_GMU,        VENICE_GPUCC_CX_GMU_CBCR },
		{ VENICE_GPUCLK_AHB,           VENICE_GPUCC_AHB_CBCR },
	};
	bool cx_is_off = true;
	bool mxg_is_off = true;
	bool gpucc_accessible = false;
	uint32_t before_gdscr = 0u, after_gdscr = 0u, after_hw = 0u;
	uint32_t before_mxg = 0u, after_mxg = 0u, after_mxg_cfg = 0u;
	bool gmxc_withdrawn = false;

	bool require_slumber = st->core_ucode_loaded || st->cp_runs ||
	    (st->hfi_started && st->gmu_runs && !st->hfi_broken);
	if (st->gcc_va != 0u && st->gpucc_va != 0u) {
		uint32_t cfg_ahb = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR);
		gpucc_accessible = ((cfg_ahb & (VENICE_CBCR_ENABLE | VENICE_CBCR_HW_CTL)) != 0u &&
		    venice_adreno_cbcr_hw_or_unhalted(cfg_ahb));
	}

	/* Keep HFI liveness and DMA ownership independent. A rejected
	 * queue must not select the early detach path for CB0. */
	if (st->hfi_gpu_fault_seen || (wait_hw && st->hfi_started && st->gmu_runs &&
	    !st->hfi_broken && !venice_cp_queue_ok(ops, st))) {
		st->hfi_broken = true;
	}
	bool defer_cb0 = st->gmu_runs && (st->hfi_started || st->hfi_broken);
	bool cb0_synced = !st->core_space_is_on;
	bool cb1_synced = !st->gmu_space_is_on;
	if (st->hfi_broken) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: teardown hfi_blocked=1 gpu_fault=%u skip33=1 hold_cb0=%u\n",
		    st->hfi_gpu_fault_seen ? 1u : 0u, defer_cb0 && st->core_space_is_on ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
	}

	/* 0. Halt 3D CP + GBIF only while GX & CX are verified ON */
	bool slumber_v2 = (st->feature_flags & VENICE_ADRENO_F_SLUMBER_V2) != 0u;
	/* The kgsl soft reset path re-enters gen8_start. Do not leave the
	 * device held in reset on ordinary exit after a load-only probe. */
	bool orderly = ops->orderly_off && slumber_v2 && wait_hw && !st->hfi_broken &&
	    st->hfi_started && st->gmu_runs;
	bool should_reset_cp = st->cp_runs || (!orderly && !st->hfi_broken && slumber_v2 && st->core_ucode_loaded &&
	    (st->feature_flags & VENICE_ADRENO_F_HWSCHED_CP) == 0u);
	if (should_reset_cp && gpucc_accessible && venice_gpu_reg_ready(ops, st)) {
		if (venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(st))) {
			(void)venice_gpu_wr32(ops, st, VENICE_GPU_CP_SQE_CNTL, 0u);
			if (slumber_v2) {
				(void)venice_gpu_wr32(ops, st, VENICE_GPU_RBBM_INT_CLEAR_CMD, 0xffffffffu);
			}
		}
		if (venice_gpu_wr32(ops, st, VENICE_GPU_GBIF_HALT, 1u)) {
			if (wait_hw && venice_gpu_reg_ready(ops, st)) {
				(void)venice_adreno_wait_bits(ops, st->gpu_va + VENICE_GPU_GBIF_HALT_ACK, 1u, 1u, 500u, 100u);
			}
			if (venice_gpu_wr32(ops, st, VENICE_GPU_GBIF_HALT, 2u) && wait_hw &&
			    venice_gpu_reg_ready(ops, st)) {
				(void)venice_adreno_wait_bits(ops, st->gpu_va + VENICE_GPU_GBIF_HALT_ACK, 2u, 2u, 500u, 100u);
			}
			(void)venice_gpu_wr32(ops, st, VENICE_GPU_GBIF_HALT, 0u);
			if (venice_gpu_wr32(ops, st, VENICE_GPU_RBBM_GBIF_RESET_CMD, 0x11u) && wait_hw &&
			    venice_gpu_reg_ready(ops, st)) {
				(void)venice_adreno_wait_bits(ops, st->gpu_va + VENICE_GPU_RBBM_GBIF_RESET_STATUS,
				    2u, 2u, 250u, 100u);
			}
			if (slumber_v2) {
				/* v32 opt-in: gen8_hwsched_soft_reset (0x80e00, 0x66a24..0x66b00): 0x73=1 + 100us wait */
				if (venice_gpu_wr32(ops, st, VENICE_GPU_RBBM_SW_RESET_CMD, 1u)) {
					if (wait_hw) {
						venice_adreno_wait_us(ops, 100u);
					}
					uint32_t dummy_rst = 0u;
					(void)venice_gpu_rd32(ops, st, VENICE_GPU_RBBM_SW_RESET_CMD, &dummy_rst);
				}
			} else {
				/* v31 default parity: pulse 0x73=1, readback, clear to 0 */
				uint32_t dummy_rst = 0u;
				if (venice_gpu_wr32(ops, st, VENICE_GPU_RBBM_SW_RESET_CMD, 1u) &&
				    venice_gpu_rd32(ops, st, VENICE_GPU_RBBM_SW_RESET_CMD, &dummy_rst)) {
					(void)venice_gpu_wr32(ops, st, VENICE_GPU_RBBM_SW_RESET_CMD, 0u);
				}
			}
		}
		st->cp_runs = false;
	} else {
		if ((st->feature_flags & VENICE_ADRENO_F_GBIF) != 0u &&
		    st->gpu_va != 0u && gpucc_accessible && venice_gpu_reg_ready(ops, st)) {
			(void)venice_gpu_wr32(ops, st, VENICE_GPU_GBIF_HALT, 0u);
		}
		st->cp_runs = false;
	}

	if (!defer_cb0 && st->core_space_is_on && gpucc_accessible && venice_adreno_cx_is_on(ops, st->gpucc_va)) {
		cb0_synced = venice_smmu_disable_cb(ops, st, VENICE_SMMU_CORE_CTX, VENICE_SMMU_CORE_MATCH);
		st->core_space_is_on = false;
	}

	/* 0b. Release HFI / OOB GX keepalive & wait for GMU slumber idle before collapsing CX/clocks */
	if ((st->oob_gx_held || st->oob_requested || (st->hfi_started && !ops->mmu_first)) && st->gmu_va != 0u && gpucc_accessible &&
	    venice_adreno_cx_is_on(ops, st->gpucc_va)) {
		(void)venice_gmu_oob_set(ops, st, 0u, false);
	}
	st->oob_gx_held = false;
	st->oob_requested = false;
	if (st->hfi_started && st->gmu_runs && st->gmu_va != 0u && gpucc_accessible &&
	    venice_adreno_cx_is_on(ops, st->gpucc_va)) {
		if (wait_hw && !st->hfi_broken) {
			/* KGSL polls AO_BUSY bit 30 after PREPARE_SLUMBER. An
			 * asserted bit before it does not prove the GPU is stuck. */
			if (!orderly) {
				(void)venice_adreno_wait_bits(ops, st->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS,
				    VENICE_GMU_BUSY_BIT, 0u, 500u, 100u);
			} else {
				uint32_t rpmh = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_RPMH_POWER_STATE);
				uint32_t pwr = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_PWR_CLK_STATUS);
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: teardown before33 rpmh=0x%x pwr=0x%x cb0=%u direct_reset=%u\n",
				    rpmh, pwr, st->core_space_is_on ? 1u : 0u, should_reset_cp ? 1u : 0u);
				venice_adreno_emit_line(ops, buf);
			}
			uint32_t slumber_err = UINT32_MAX;
			if ((st->feature_flags & VENICE_ADRENO_F_PWRCLK_OFF) != 0u) {
				ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GEN8_PWR_CLK_REG, 0u);
			}
			if (slumber_v2) {
				/* v32 opt-in: gen8_hwsched_gmu_power_off: {33, bus_vote, gpu_idx}, FALNEXT=1, INTR_MASK */
				uint32_t slumber[3] = { 0u, VENICE_HFI_INIT_BUS_VOTE, VENICE_HFI_INIT_OPP_LEVEL };
				st->slumber_ack = venice_hfi_send_and_ack(ops, st, VENICE_HFI_MSG_PREPARE_SLUMBER,
				    slumber, 3u, &slumber_err);
				ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_CX_FALNEXT_INTF, 1u);
				if (!orderly) {
					ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_AO_HOST_INTR_MASK, 0u);
					ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_MASK, 0xffffffffu);
				}
			} else {
				/* v31 default parity: FALNEXT=0, {0,0,0}, INTR_MASK, FALNEXT=1 */
				ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_CX_FALNEXT_INTF, 0u);
				uint32_t slumber[3] = { 0u, 0u, 0u };
				st->slumber_ack = venice_hfi_send_and_ack(ops, st, VENICE_HFI_MSG_PREPARE_SLUMBER,
				    slumber, 3u, &slumber_err);
				ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_AO_HOST_INTR_MASK, 0u);
				ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_MASK, 0xffffffffu);
				ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_CX_FALNEXT_INTF, 1u);
			}
			if (!st->slumber_ack) {
				/*
				 * v108: PREPARE_SLUMBER got no ACK (r974: hfi_timeout msg=33 intr=0x4). INTR_INFO bit 2 is
				 * HFI_IRQ_DBGQ_MASK (msm graphics-kernel adreno_hfi.h: MSGQ BIT(0), SIDEMSGQ BIT(1),
				 * DBGQ BIT(2), CM3_FAULT BIT(15)): the GMU had debug-queue output pending. Dump the
				 * GMU registers/queues, the hwsched state (GMU SRAM via the existing mapped blocks) and
				 * the unread dbgq, all through mapped VAs already used by these helpers.
				 */
				venice_dump_gmu_diag(ops, st, "msg33_timeout");
				venice_v72_dump_hwsched_state(ops, st, 1u /* VENICE_HWSCHED_CTXT_ID */, "msg33");
			}
			if (st->hfi_broken) {
				venice_adreno_emit_line(ops, "VENICE-ADRENO: teardown msg33 aborted=hfi_fault\n");
				if (orderly) goto stop_hfi;
				goto hfi_masked;
			}
			st->slumber_idle = venice_adreno_wait_bits(ops, st->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS,
			    VENICE_GMU_BUSY_BIT, 0u, 1000u, 100u);
			if (orderly && ops->gx_release && st->cx_misc_va != 0u) {
				/* R645 held CBCR70 through the entire GX-off check. Return
				 * only our enable bit, and only after the slumber ACK and
				 * GMU idle. No readback through GX after dropping the vote. */
				uintptr_t status = st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF;
				uint32_t first = ops->rd32(ops->ctx, status);
				bool owned = st->gx_poke_cbcr70_ours;
				bool released = false;
				uint32_t cbcr = UINT32_MAX;
				if (owned && st->slumber_ack && st->slumber_idle &&
				    st->gx_clkctl_va != 0u && venice_gpu_reg_ready(ops, st)) {
					uintptr_t branch = st->gx_clkctl_va + VENICE_GX_CLKCTL_CBCR70_OFF;
					cbcr = ops->rd32(ops->ctx, branch);
					if ((cbcr & VENICE_CBCR_ENABLE) == 0u) {
						st->gx_poke_cbcr70_ours = false;
					} else if (cbcr != UINT32_MAX && venice_gpu_reg_ready(ops, st)) {
						ops->wr32(ops->ctx, branch, cbcr & ~VENICE_CBCR_ENABLE);
						st->gx_poke_cbcr70_ours = false;
						released = true;
					}
				}
				uint32_t final = ops->rd32(ops->ctx, status);
				uint32_t polls = 0u;
				while (polls < 500u && (final & VENICE_CX_MISC_GX_STATUS_DOWN_MASK) == 0u) {
					venice_adreno_wait_us(ops, 100u);
					polls++;
					final = ops->rd32(ops->ctx, status);
				}
				st->slumber_gx_off = final != UINT32_MAX &&
				    (final & VENICE_CX_MISC_GX_STATUS_DOWN_MASK) != 0u;
				uint32_t pwr = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_PWR_CLK_STATUS);
				uint32_t rpmh = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_RPMH_POWER_STATE);
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: teardown gx owned=%u released=%u cbcr70=0x%x cx20c=0x%x->0x%x polls=%u pwr=0x%x rpmh=0x%x\n",
				    owned ? 1u : 0u, released ? 1u : 0u, cbcr, first, final, polls, pwr, rpmh);
				venice_adreno_emit_line(ops, buf);
			} else {
				for (uint32_t i = 0u; i < 500u && venice_gx_is_on(ops, st); i++) {
					venice_adreno_wait_us(ops, 100u);
				}
				st->slumber_gx_off = st->cx_misc_va != 0u && !venice_gx_is_on(ops, st);
			}
			if (orderly) {
				ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_AO_HOST_INTR_MASK, 0u);
				ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_MASK, 0xffffffffu);
			}
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: teardown msg33 ack=%u err=0x%x idle=%u gx_off=%u orderly=%u\n",
			    st->slumber_ack ? 1u : 0u, slumber_err, st->slumber_idle ? 1u : 0u,
			    st->slumber_gx_off ? 1u : 0u, orderly ? 1u : 0u);
			venice_adreno_emit_line(ops, buf);
		} else {
stop_hfi:
			ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_AO_HOST_INTR_MASK, 0u);
			ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_MASK, 0xffffffffu);
		}
hfi_masked:
		/* An asynchronous GPU_FAULT can also trail a valid 33 ACK.
		 * Inspect shared memory once more before losing the queue. */
		if (wait_hw && st->slumber_sent && !st->hfi_broken && !venice_cp_queue_ok(ops, st)) {
			st->hfi_broken = true;
		}
		if (slumber_v2 && st->gx_poke_cbcr70_ours && st->gx_clkctl_va != 0u && venice_gx_is_on(ops, st)) {
			ops->wr32(ops->ctx, st->gx_clkctl_va + VENICE_GX_CLKCTL_CBCR70_OFF, st->gx_poke_cbcr70_orig);
		}
		st->gx_poke_cbcr70_ours = false;
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HFI_CTRL_INIT, 0u);
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HFI_QTBL_INFO, 0u);
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HFI_QTBL_ADDR, 0u);
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_GMU2HOST_INTR_CLR, 0xffffffffu);
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_AO_HOST_INTR_CLR, 0xffffffffu);
	}
	st->hfi_started = false;
	st->gx_on = false;
	bool reset_confirmed = !st->gmu_runs;
	if (st->hfi_broken) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: teardown hfi_tx_blocked reset_stage=1\n");
	}

	/* 1. Hold GMU Cortex-M3 in reset while CX + GMU clocks are live */
	if (st->gmu_runs && st->gmu_va != 0u && gpucc_accessible && venice_adreno_cx_is_on(ops, st->gpucc_va)) {
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_CM3_BOOT_CONFIG, 0u);
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_CM3_SYSRESET, 1u);
		venice_cp_posted_write_sync();
		/* SYSRESET is already sampled during bring-up. Accept only
		 * the reset value, never an inaccessible 0xffffffff read. */
		reset_confirmed = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_CM3_SYSRESET) == 1u;
	}
	st->gmu_runs = !reset_confirmed;
	if (st->hfi_broken || !reset_confirmed) {
		(void)snprintf(buf, sizeof(buf), "VENICE-ADRENO: teardown reset_confirmed=%u cb0_live=%u\n",
		    reset_confirmed ? 1u : 0u, st->core_space_is_on ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
	}

	/* Keep the GMU's CB0 mappings valid through PREPARE_SLUMBER.
	 * Release before tables are freed and before SMMU clocks collapse. */
	if (reset_confirmed && defer_cb0 && st->core_space_is_on && gpucc_accessible &&
	    venice_adreno_cx_is_on(ops, st->gpucc_va)) {
		cb0_synced = venice_smmu_disable_cb(ops, st, VENICE_SMMU_CORE_CTX, VENICE_SMMU_CORE_MATCH);
		st->core_space_is_on = false;
	}

	/* 2. Sleep GMU RSCC channel ONLY if we woke it from sleep (preserve stock AWAKE state) */
	const char *rscc_result = (st->rsc_was_asleep && st->rsc_awake) ?
	    "unavailable" : "not_owned";
	if (st->rsc_was_asleep && st->rsc_awake && st->gmu_va != 0u && st->rscc_va != 0u &&
	    gpucc_accessible && venice_adreno_cx_is_on(ops, st->gpucc_va)) {
		uint32_t st0 = ops->rd32(ops->ctx, st->rscc_va + VENICE_RSCC_RSC_STATUS0_DRV0);
		rscc_result = st0 == UINT32_MAX ? "invalid" : "already_asleep";
		if ((st0 & VENICE_RSCC_GEN8_ASLEEP) == 0u) {
			rscc_result = "requested";
			ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_RSCC_CONTROL_REQ, 1u);
			if (wait_hw) {
				bool matched = venice_adreno_wait_bits(ops,
				    st->rscc_va + VENICE_RSCC_RSC_STATUS0_DRV0,
				    VENICE_RSCC_GEN8_ASLEEP, VENICE_RSCC_GEN8_ASLEEP,
				    1000u, 100u);
				rscc_result = matched ? "sleep_bit" : "timeout";
			}
			ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_RSCC_CONTROL_REQ, 0u);
		}
		st->rsc_was_asleep = false;
		st->rsc_awake = false;
	} else {
		st->rsc_was_asleep = false;
		st->rsc_awake = false;
	}

	/* 3. Strict reverse teardown of CB3 (Type 5 records + CB3 PT pages) and CB2 (LPAC),
	 * then disable GMU SMMU stream 5 (match 1) & context 1. */
	bool smmu_accessible = (gpucc_accessible && venice_adreno_cx_is_on(ops, st->gpucc_va));
	bool sec_lpac_synced = true;
	if (reset_confirmed) {
		sec_lpac_synced = venice_v68_teardown_sec_and_lpac(ops, st, smmu_accessible);
	} else if (st->type5.valid || st->sec_smmu.table_count != 0u) {
		/* GMU reset not confirmed: quarantine all secure pages rather than risking live DMA */
		for (uint32_t ti = 0u; ti < VENICE_TYPE5_REC_COUNT; ti++) {
			if (st->type5.rec[ti].allocated && !st->type5.rec[ti].quarantined) {
				st->type5.rec[ti].quarantined = true;
				st->sec_quarantined_count++;
			}
		}
		for (uint32_t ti = 0u; ti < st->sec_smmu.table_count; ti++) {
			if (st->sec_smmu.tables[ti].host_va != 0u && !st->sec_smmu.tables[ti].quarantined) {
				st->sec_smmu.tables[ti].quarantined = true;
				st->sec_quarantined_count++;
			}
		}
		sec_lpac_synced = false;
	}
	if (reset_confirmed && st->gmu_space_is_on && smmu_accessible) {
		cb1_synced = venice_smmu_disable_cb(ops, st, VENICE_SMMU_GMU_CTX, VENICE_SMMU_GMU_MATCH);
		st->gmu_space_is_on = false;
	}
	bool mappings_safe = reset_confirmed && cb0_synced && cb1_synced && sec_lpac_synced;
	if (st->hfi_broken || !mappings_safe) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: teardown dma_guard reset=%u cb0_sync=%u cb1_sync=%u\n",
		    reset_confirmed ? 1u : 0u, cb0_synced ? 1u : 0u, cb1_synced ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
	}

	/* 3b. Unconditional TrustZone Zap PAS 13 shutdown (matching kgsl_zap_shader_unload:0xc0e74)
	 * whenever zap_loaded or zap_authed, before CX collapses. Do NOT require adreno_pas_shut=1.
	 * Free zap_meta_va ONLY if PAS_SHUTDOWN returns (0, 0). Never touch 0x9959c000 on teardown. */
	if ((st->zap_loaded || st->zap_authed) && ops->scm_call != NULL) {
		uint64_t how = 0ULL;
		uint64_t call_id = VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_SHUTDOWN;
		if (venice_scm_is_call_available(ops, VENICE_SCM_PAS_SHUTDOWN, &how)) {
			call_id = (how & ~VENICE_SCM_FAST) | VENICE_SCM_PAS_SHUTDOWN;
		}
		int32_t pas_rc = -1;
		uint64_t pas_ans = ~0ULL;
		for (uint32_t t = 0u; t < 3u; t++) {
			if (t == 0u) {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: teardown pre_pas_shutdown pas=%u loaded=%u authed=%u\n",
				    VENICE_ADRENO_ZAP_PAS_ID, st->zap_loaded ? 1u : 0u, st->zap_authed ? 1u : 0u);
				venice_adreno_emit_line(ops, buf);
				venice_adreno_wait_us(ops, 30000u);
			}
			pas_ans = ~0ULL;
			pas_rc = ops->scm_call(ops->ctx, call_id,
			    VENICE_SCM_ONE_VALUE, VENICE_ADRENO_ZAP_PAS_ID, 0ULL, 0ULL, &pas_ans);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: teardown tz_pas_shutdown pas=%u try=%u rc=%d ans=0x%llx\n",
			    VENICE_ADRENO_ZAP_PAS_ID, t + 1u, pas_rc, (unsigned long long)pas_ans);
			venice_adreno_emit_line(ops, buf);
			if (pas_rc == 0 && pas_ans == 0ULL) {
				break;
			}
			venice_adreno_wait_us(ops, 1000u);
		}
		if (pas_rc == 0 && pas_ans == 0ULL) {
			st->zap_loaded = false;
			st->zap_authed = false;
			if (wait_hw && st->zap_meta_va != 0u && ops->free_mem != NULL) {
				ops->free_mem(ops->ctx, st->zap_meta_va, st->zap_meta_alloc_size);
				st->zap_meta_va = 0u;
				st->zap_meta_alloc_size = 0u;
			}
		}
	}

	/* R680: move the existing post-reset CX-side sample to the last
	 * point before withdrawing any GPUCC clocks. No GX access here.
	 * This observation cannot retroactively prove slumber or release DMA. */
	bool sampled = orderly && ops->gx_release && st->cx_misc_va != 0u &&
	    gpucc_accessible && venice_adreno_cx_is_on(ops, st->gpucc_va);
	uint32_t cx20c = sampled
	    ? ops->rd32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF) : UINT32_MAX;
	if (ops->p2s_spin_us) {
		const char *gx_last = !sampled ? "unsampled" : cx20c == UINT32_MAX ? "invalid" :
		    (cx20c & VENICE_CX_MISC_GX_STATUS_DOWN_MASK) != 0u ? "down" : "on";
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: teardown gx_last phase=pre_gpucc_off state=%s rscc=%s reset=%u cb0_sync=%u cb1_sync=%u post_clock=unobserved\n",
		    gx_last, rscc_result, reset_confirmed ? 1u : 0u,
		    cb0_synced ? 1u : 0u, cb1_synced ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
	} else if (sampled) {
		(void)snprintf(buf, sizeof(buf), "VENICE-ADRENO: teardown after_reset cx20c=0x%x down_mask=0x%x\n",
		    cx20c, cx20c & VENICE_CX_MISC_GX_STATUS_DOWN_MASK);
		venice_adreno_emit_line(ops, buf);
	}

	/* 4-5. Disable GPUCC clocks, restore GMU RCG + PLL0 + AON probe bits, collapse MXG then CX GDSC */
	if (gpucc_accessible) {
		if (st->gpucc_clks_ours != 0u) {
			for (size_t i = 0; i < sizeof(gpucc_rev) / sizeof(gpucc_rev[0]); i++) {
				if ((st->gpucc_clks_ours & gpucc_rev[i].bit) != 0u) {
					uint32_t v = ops->rd32(ops->ctx, st->gpucc_va + gpucc_rev[i].reg);
					ops->wr32(ops->ctx, st->gpucc_va + gpucc_rev[i].reg,
					    v & ~VENICE_CBCR_ENABLE);
				}
			}
			st->gpucc_clks_ours = 0u;
		}
		if (st->gmu_rcgr_ours) {
			(void)venice_gpucc_switch_gmu_rcgr(ops, st->gpucc_va, st->gmu_rcgr_orig_cfg, 0u);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_GMU_RCGR, st->gmu_rcgr_orig_cmd);
			st->gmu_rcgr_ours = false;
		}
		if (st->pll0_ours) {
			uint32_t m = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_MODE);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_MODE, m & ~VENICE_PLL_OUTCTRL);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_OPMODE, st->pll0_orig_opmode);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_MODE,
			    st->pll0_orig_mode & ~(VENICE_PLL_OUTCTRL | VENICE_PLL_RESET_N));
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_L, st->pll0_orig_l);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_ALPHA, st->pll0_orig_alpha);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_USER_CTL, st->pll0_orig_user_ctl);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_USER_CTL_U, st->pll0_orig_user_ctl_u);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL, st->pll0_orig_cfg_ctl);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL_U, st->pll0_orig_cfg_ctl_u);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_CONFIG_CTL_U1, st->pll0_orig_cfg_ctl_u1);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_PLL0_MODE, st->pll0_orig_mode);
			st->pll0_ours = false;
			st->pll0_locked = false;
		}
		if (st->probe_aon_ours_mask != 0u) {
			for (size_t idx = 8u; idx > 0u; idx--) {
				size_t i = idx - 1u;
				if ((st->probe_aon_ours_mask & (1u << i)) != 0u) {
					uint32_t v = ops->rd32(ops->ctx, st->gpucc_va + venice_gpucc_probe_aon_regs[i]);
					ops->wr32(ops->ctx, st->gpucc_va + venice_gpucc_probe_aon_regs[i], v & ~1u);
				}
			}
			st->probe_aon_ours_mask = 0u;
		}
		if (st->mxg_ours) {
			before_mxg = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_MXG_GDSCR);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_MXG_GDSCR,
			    before_mxg | VENICE_GDSC_SW_COLLAPSE);
			if (wait_hw) {
				for (uint32_t i = 0u; i < 1000u && !venice_adreno_mxg_is_off(ops, st->gpucc_va); i++) {
					venice_adreno_wait_us(ops, 100u);
				}
			}
			after_mxg = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_MXG_GDSCR);
			after_mxg_cfg = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_MXG_CFG_GDSCR);
			mxg_is_off = venice_adreno_mxg_is_off(ops, st->gpucc_va) || !venice_adreno_mxg_is_on(ops, st->gpucc_va);
			st->mxg_ours = false;
			st->mxg_on = !mxg_is_off;
		} else {
			after_mxg_cfg = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_MXG_CFG_GDSCR);
			mxg_is_off = venice_adreno_mxg_is_off(ops, st->gpucc_va) || !venice_adreno_mxg_is_on(ops, st->gpucc_va);
			st->mxg_on = !mxg_is_off;
		}
		if (st->gmxc_voted) {
			if (ops->rpmh_arc_vote != NULL) {
				uint32_t gaddr = st->gmxc_addr != 0u ? st->gmxc_addr : VENICE_GMXC_DEFAULT_ADDR;
				if (ops->rpmh_arc_vote(ops->ctx, gaddr, 0u, !wait_hw) == 0) {
					gmxc_withdrawn = true;
				}
			}
			st->gmxc_voted = false;
		}
		if (st->cx_ours) {
			before_gdscr = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_CX_GDSCR);
			ops->wr32(ops->ctx, st->gpucc_va + VENICE_GPUCC_CX_GDSCR,
			    before_gdscr | VENICE_GDSC_SW_COLLAPSE);
			if (wait_hw) {
				for (uint32_t i = 0; i < 1000u && venice_adreno_cx_is_on(ops, st->gpucc_va); i++) {
					venice_adreno_wait_us(ops, 100u);
				}
			}
			after_gdscr = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_CX_GDSCR);
			after_hw = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_CX_HW_CTRL_CFG1_GDSR);
			cx_is_off = !venice_adreno_cx_is_on(ops, st->gpucc_va);
			st->cx_ours = false;
			st->cx_on = !cx_is_off;
		} else {
			cx_is_off = !venice_adreno_cx_is_on(ops, st->gpucc_va);
			st->cx_on = !cx_is_off;
		}
	}

	/* 6. Drop GCC GPU votes we turned on once CX is off (or fast quiesce) */
	if (st->gcc_va != 0u && (cx_is_off || !wait_hw)) {
		if (st->gcc_smmu_vote_ours) {
			uint32_t v = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_SMMU_VOTE_CBCR);
			ops->wr32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_SMMU_VOTE_CBCR, v & ~VENICE_CBCR_ENABLE);
			st->gcc_smmu_vote_ours = false;
		}
		if (st->gcc_snoc_ours) {
			uint32_t v = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_SNOC_DVM_CBCR);
			ops->wr32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_SNOC_DVM_CBCR, v & ~VENICE_CBCR_ENABLE);
			st->gcc_snoc_ours = false;
		}
		if (st->gcc_gemnoc_ours) {
			uint32_t v = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_GEMNOC_GFX_CBCR);
			ops->wr32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_GEMNOC_GFX_CBCR, v & ~VENICE_CBCR_ENABLE);
			st->gcc_gemnoc_ours = false;
		}
		if (st->gcc_pll_vote_mask != 0u) {
			uint32_t v = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_PLL_VOTE);
			ops->wr32(ops->ctx, st->gcc_va + VENICE_GCC_PLL_VOTE, v & ~st->gcc_pll_vote_mask);
			st->gcc_pll_vote_mask = 0u;
		}
		if (st->gcc_cfg_ahb_ours) {
			uint32_t v = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR);
			ops->wr32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR, v & ~VENICE_CBCR_ENABLE);
			st->gcc_cfg_ahb_ours = false;
		}
	}

	if (st->gmxc_voted) {
		if (ops->rpmh_arc_vote != NULL) {
			uint32_t gaddr = st->gmxc_addr != 0u ? st->gmxc_addr : VENICE_GMXC_DEFAULT_ADDR;
			if (ops->rpmh_arc_vote(ops->ctx, gaddr, 0u, !wait_hw) == 0) {
				gmxc_withdrawn = true;
			}
		}
		st->gmxc_voted = false;
	}

	/* R659: an asserted GMU reset plus completed TLBI does not
	 * establish CP/GX idle. Decide ownership before the last callback
	 * and never reclaim faulted buffers in this boot. */
	bool slumber_complete = st->slumber_sent && st->slumber_ack &&
	    st->slumber_idle && st->slumber_gx_off;
	uint64_t dma_bytes = venice_dma_buffer_bytes(st);
	const char *hold_reason = NULL;
	if (st->hfi_gpu_fault_seen) hold_reason = "gpu_fault";
	else if (st->dma_retained) hold_reason = "map_tlb";
	else if (!wait_hw) hold_reason = "quiesce";
	else if (!mappings_safe) hold_reason = "reset_or_tlb";
	else if (require_slumber && (st->hfi_broken || !slumber_complete)) hold_reason = "slumber_incomplete";
	else if (st->hfi_broken && (!gpucc_accessible || !cx_is_off || !mxg_is_off)) hold_reason = "power";
	else if (!ops->free_mem) hold_reason = "no_free";
	st->dma_retained = dma_bytes != 0u && hold_reason != NULL;
	if (dma_bytes != 0u) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: teardown dma_plan=%s reason=%s bytes=%llu hfi=%u cx_off=%u mxg_off=%u\n",
		    st->dma_retained ? "retain" : "free", hold_reason ? hold_reason : "safe",
		    (unsigned long long)dma_bytes, st->hfi_mem_alloc_count,
		    cx_is_off ? 1u : 0u, mxg_is_off ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
	}

	if (st->aop_acd_sent && ops->aop_acd != NULL) {
		int32_t aop_rc = ops->aop_acd(ops->ctx, false, !wait_hw);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: teardown aop_acd=0 rc=%d\n", aop_rc);
		venice_adreno_emit_line(ops, buf);
		st->aop_acd_sent = false;
	}

	if (dma_bytes != 0u && !st->dma_retained) {
		venice_gmu_free_allocations(ops, st);
		st->dma_retained = venice_dma_buffer_bytes(st) != 0u;
	}
	if (st->hfi_broken || st->dma_retained) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: teardown dma_retained=%u slumber_sent=%u fault=%u\n",
		    st->dma_retained ? 1u : 0u, st->slumber_sent ? 1u : 0u, st->hfi_gpu_fault_seen ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
	}
	st->active = false;
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: teardown wait=%u cx_off=%u cx_gdscr=0x%x->0x%x cx_hw=0x%x mxg_off=%u mxg=0x%x->0x%x mxg_cfg=0x%x gmxc_off=%u\n",
	    wait_hw ? 1u : 0u, cx_is_off ? 1u : 0u, before_gdscr, after_gdscr, after_hw,
	    mxg_is_off ? 1u : 0u, before_mxg, after_mxg, after_mxg_cfg, gmxc_withdrawn ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);
	return mappings_safe && (!wait_hw || !st->dma_retained) && (!orderly || slumber_complete);
}

/* R653: the GMU can idle GX between HFI START and OOB. The same
 * SMMU already serves CB1 in this state. Verify its CX clocks and
 * votes without probing the GX aperture or touching debug muxes. */
static inline const char *
venice_pre_oob_mmu_gate(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	if (!st->gcc_va || !st->gpucc_va || !st->cx_misc_va || !st->smmu_va ||
	    !st->gmu_va || !st->gmu_space_is_on || !st->gmu_runs || !st->hfi_started) {
		return "state";
	}
	uint32_t cfg = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR);
	if (!(cfg & (VENICE_CBCR_ENABLE | VENICE_CBCR_HW_CTL)) ||
	    !venice_adreno_cbcr_hw_or_unhalted(cfg)) {
		return "gcc_ahb";
	}
	if (!venice_adreno_cx_is_on(ops, st->gpucc_va)) {
		return "cx_off";
	}
	uint32_t ahb = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_AHB_CBCR);
	uint32_t hub = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_HUB_AON_CBCR);
	uint32_t gmu = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_CX_GMU_CBCR);
	if (!venice_adreno_cbcr_aon_running(ahb) || !venice_adreno_cbcr_aon_running(hub) ||
	    (gmu & VENICE_CBCR_CLK_OFF)) {
		return "cx_clocks";
	}
	uint32_t gcc = ops->rd32(ops->ctx, st->gcc_va + VENICE_GCC_GPU_SMMU_VOTE_CBCR);
	uint32_t gpu = ops->rd32(ops->ctx, st->gpucc_va + VENICE_GPUCC_HLOS1_VOTE_SMMU_CLK);
	uint32_t cx = ops->rd32(ops->ctx, st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF);
	bool queue_ok = venice_cp_queue_ok(ops, st);
	char msg[192];
	(void)snprintf(msg, sizeof(msg),
	    "VENICE-ADRENO: step=17 pre_oob_gate cfg=0x%x gcc_smmu=0x%x gpu_smmu=0x%x cx20c=0x%x gx=%u queue_ok=%u\n",
	    cfg, gcc, gpu, cx, (cx & VENICE_CX_MISC_GX_STATUS_DOWN_MASK) == 0u ? 1u : 0u,
	    queue_ok ? 1u : 0u);
	venice_adreno_emit_line(ops, msg);
	if (gcc == UINT32_MAX || gpu == UINT32_MAX || cx == UINT32_MAX) return "invalid_read";
	if (!(gcc & (VENICE_CBCR_ENABLE | VENICE_CBCR_HW_CTL))) return "gcc_smmu_vote";
	if (!(gpu & (VENICE_CBCR_ENABLE | VENICE_CBCR_HW_CTL))) return "gpu_smmu_vote";
	if (!queue_ok) return st->hfi_gpu_fault_seen ? "gpu_fault" : "hfi_queue";
	return NULL;
}

#include "venice_cb_audit.h"

/* Only the SMMU and host allocations belong here. No GX register
 * access is allowed until the GMU has granted the OOB request. */
static inline bool
venice_step17_prepare_cb0(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp, bool hfi_ring, bool cp_page)
{
	char buf[192];
	uint32_t feature_flags = stp->feature_flags;
	if (stp->smmu_va == 0u || stp->core_space_is_on) {
		return false;
	}
	uint64_t sqe_sz = 0ULL, aqe_sz = 0ULL;
	const uint8_t *sqe = ops->image_file != NULL
	    ? ops->image_file(ops->ctx, "fw", "gen81100_sqe.fw", &sqe_sz) : NULL;
	const uint8_t *aqe = ((stp->feature_flags & VENICE_ADRENO_F_SQE_ONLY) == 0u && ops->image_file != NULL)
	    ? ops->image_file(ops->ctx, "fw", "gen81100_aqe.fw", &aqe_sz) : NULL;
	if (sqe == NULL || sqe_sz < 16ULL || sqe_sz > VENICE_CORE_MAX_UCODE_BYTES) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=sqe_missing(fw/gen81100_sqe.fw)\n");
		return false;
	}
	if (hfi_ring && aqe == NULL && (feature_flags & VENICE_ADRENO_F_SQE_ONLY) == 0u) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=aqe_missing\n");
		return false;
	}
	if (aqe != NULL && (aqe_sz < 16ULL || aqe_sz > VENICE_CORE_MAX_UCODE_BYTES)) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=aqe_bad_size\n");
		return false;
	}

	/* msm_kgsl adreno_get_firmware (0x1e0..0x224) skips the 4-byte leading header on both SQE & AQE. */
	bool fw_skip4 = (stp->feature_flags & VENICE_ADRENO_F_FW_NO_SKIP4) == 0u;
	size_t sqe_off = fw_skip4 ? 4u : 0u;
	size_t sqe_len = (size_t)sqe_sz - sqe_off;
	size_t aqe_off = (fw_skip4 && ops->aqe_no_skip4 == 0u) ? 4u : 0u;
	size_t aqe_len = (aqe != NULL) ? ((size_t)aqe_sz - aqe_off) : 0u;
	if (!venice_core_alloc_and_map(ops, stp, VENICE_CORE_SQE_VA, (uint32_t)sqe_len,
	        &stp->sqe_va, &stp->sqe_alloc_size) ||
	    (!hfi_ring && !venice_core_alloc_and_map(ops, stp, VENICE_CORE_RB_VA, VENICE_CORE_RB_SIZE,
	        &stp->rb_va, &stp->rb_alloc_size)) ||
	    (cp_page && !venice_core_alloc_and_map(ops, stp, VENICE_CORE_PWRUP_PAGE_VA,
	        VENICE_CORE_PWRUP_PAGE_BYTES, &stp->pwrup_va, &stp->pwrup_alloc_size)) ||
	    !venice_core_alloc_and_map(ops, stp, VENICE_CORE_SCRATCH_VA, VENICE_CORE_SCRATCH_SIZE,
	        &stp->scratch_va, &stp->scratch_alloc_size)) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=alloc_cb0_bufs\n");
		return false;
	}
	memcpy((void *)stp->sqe_va, sqe + sqe_off, sqe_len);
	stp->sqe_size = (uint32_t)sqe_len;
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, stp->sqe_va, stp->sqe_alloc_size);
	}
	if (aqe != NULL) {
		if (!venice_core_alloc_and_map(ops, stp, VENICE_CORE_AQE_VA, (uint32_t)aqe_len,
		    &stp->aqe_va, &stp->aqe_alloc_size)) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=alloc_aqe\n");
			return false;
		}
		memcpy((void *)stp->aqe_va, aqe + aqe_off, aqe_len);
		stp->aqe_size = (uint32_t)aqe_len;
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, stp->aqe_va, stp->aqe_alloc_size);
		}
	}

	/* At this point all DMA buffers and both driver-owned software
	 * page tables exist, but the GPU has not yet acquired CB0 or OOB. */
	if (ops->p2s_spin_us && !venice_step17_audit(ops, stp)) return false;

	if (cp_page) {
		bool mapped = venice_cp_pages_match(ops, &stp->core_smmu, VENICE_CORE_PWRUP_PAGE_VA,
		    stp->pwrup_va, stp->pwrup_alloc_size) &&
		    venice_cp_pages_match(ops, &stp->core_smmu, VENICE_CORE_SQE_VA, stp->sqe_va, stp->sqe_alloc_size) &&
		    (!stp->aqe_va || venice_cp_pages_match(ops, &stp->core_smmu, VENICE_CORE_AQE_VA,
		        stp->aqe_va, stp->aqe_alloc_size));
		const struct venice_hfi_mem_alloc *rb3 = hfi_ring ? venice_cp_rb3(ops, stp) : NULL;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=17 cp_page=0x%x bytes=%u mapped=%u hfi_ring=%u rb3=0x%llx\n",
		    VENICE_CORE_PWRUP_PAGE_VA, stp->pwrup_alloc_size, mapped ? 1u : 0u,
		    hfi_ring ? 1u : 0u, (unsigned long long)(rb3 ? rb3->gpu_va : 0u));
		venice_adreno_emit_line(ops, buf);
		if (!mapped || (hfi_ring && !rb3)) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=cp_mapping\n");
			return false;
		}
	}
	if ((stp->feature_flags & VENICE_ADRENO_F_SMMU_INIT) != 0u && stp->smmu_va != 0u) {
		/* kgsl_iommu_start (0xd536c..0xd5394): write QSMMU ctrl regs before cb0 activation */
		ops->wr32(ops->ctx, stp->smmu_va + VENICE_SMMU_QSMMU_CTRL_0, 2u);
		ops->wr32(ops->ctx, stp->smmu_va + VENICE_SMMU_QSMMU_CTRL_1, 1u);
		uint32_t r6800 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_QSMMU_CTRL_0);
		uint32_t r64a0 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_QSMMU_CTRL_1);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=17 smmu_init w6800=2 w64a0=1 r6800=0x%x r64a0=0x%x\n",
		    r6800, r64a0);
		venice_adreno_emit_line(ops, buf);
	}
	stp->core_space_is_on = true;
	if (!venice_smmu_configure_cb(ops, stp, &stp->core_smmu, VENICE_SMMU_CORE_CTX,
	    VENICE_SMMU_CORE_MATCH, VENICE_SMMU_CORE_STREAM, VENICE_SMMU_CORE_MASK,
	    VENICE_SMMU_SCTLR_SERVE_FAULT, "step=17")) {
		return false;
	}
	/* v68: Activate CB3 (gfx3d_secure, SID 2) if Type 5 tables were prepared during Step 16 */
	if (stp->sec_smmu.table_count != 0u &&
	    stp->sec_ctx < VENICE_SMMU_AUDIT_CBS && stp->sec_match < VENICE_SMMU_AUDIT_SMRS) {
		if (!venice_smmu_configure_cb(ops, stp, &stp->sec_smmu,
		    stp->sec_ctx, stp->sec_match, VENICE_SMMU_SEC_STREAM, 0u,
		    VENICE_SMMU_SCTLR_SERVE_FAULT, "step=17_sec")) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 warn=sec_cb_cfg_fail\n");
		} else {
			stp->sec_space_is_on = true;
		}
	}
	/* v68: Activate CB2 (gfx3d_lpac, SID 1) + TZ SCM SMMU aperture calls */
	if (!venice_lpac_setup_and_apertures(ops, stp)) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 warn=lpac_setup_fail\n");
	}
	return true;
}

#include "venice_hwsched_submit_v70.h"

/*
 * Run SM8950 Steps 1..max_step (max_step in 0..18) with optional skip_mask (bit S skips step S).
 * - max_step == 0: 100% no-op.
 * - max_step in 1..3: strictly read-only (zero writes).
 * - max_step in 4..18: Steps 4..18 bring-up with clean reverse teardown unless keep == true.
 */
static inline uint32_t
venice_adreno_probe_steps_impl(uint32_t max_step, uint32_t skip_mask, bool keep,
    const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *stp, struct venice_adreno_probe_summary *sum_out)
{
	char buf[256];
	struct venice_adreno_probe_summary local = {0};
	uintptr_t gcc_va = 0u, gpucc_va = 0u;
	uint32_t feature_flags = (ops != NULL) ? ops->feature_flags : 0u;

	if (stp != NULL) {
		memset(stp, 0, sizeof(*stp));
		stp->hfi_block_idx = UINT32_MAX;
		stp->log_block_idx = UINT32_MAX;
		stp->vrb_block_idx = UINT32_MAX;
		stp->ctx_block_idx = UINT32_MAX;
		stp->trace_block_idx = UINT32_MAX;
		stp->lpac_ctx = VENICE_SMMU_DEFAULT_LPAC_CTX;
		stp->lpac_match = VENICE_SMMU_DEFAULT_LPAC_CTX;
		stp->sec_ctx = VENICE_SMMU_DEFAULT_SEC_CTX;
		stp->sec_match = VENICE_SMMU_DEFAULT_SEC_CTX;
		stp->sec_smmu.is_secure = true;
		stp->warmboot_idx[0] = stp->warmboot_idx[1] = UINT32_MAX;
		stp->feature_flags = feature_flags;
		stp->smmu_wb_mode = (ops != NULL) ? ops->smmu_wb_mode : 0u;
		stp->fence_irq_en = (ops != NULL) ? ops->fence_irq : 0u;
		stp->fast_submit = (ops != NULL && ops->fast_submit != 0u);
		stp->dpm_clk_off_mask = (ops != NULL) ? (ops->dpm_clk_off_mask & VENICE_DPMCLK_ALL) : 0u;
		stp->hfi_skip_mask = (ops != NULL) ? ops->hfi_skip_mask : 0u;
		stp->gx_poke_mask = (ops != NULL) ? ops->gx_poke_mask : 0u;
	}

	if (max_step == 0u || ops == NULL || ops->map == NULL || ops->rd32 == NULL ||
	    (max_step > 3u && stp == NULL)) {
		if (sum_out != NULL) {
			*sum_out = local;
		}
		return 0u;
	}
	bool hfi_ring = ops->hfi_ring && (feature_flags & VENICE_ADRENO_F_HWSCHED_CP) != 0u;
	if (ops->p2s_spin_us && !venice_p2s_allowed(ops, max_step, skip_mask, keep)) {
		local.failed_step = 17u;
		goto out;
	}
	bool cp_page = ops->cp_page || hfi_ring;
	if (ops->mmu_first && max_step >= 17u && (!hfi_ring ||
	    (skip_mask & ((1u << 16) | (1u << 17))) != 0u)) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: mmu_first requires HWSCHED + hfi_ring and steps 16,17\n");
		local.failed_step = 17u;
		goto out;
	}
	if (max_step > 18u) {
		max_step = 18u;
	}
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: probe max=%u skip=0x%x keep=%u flags=0x%x (init_regs=%u actlr=%u pas_shut=%u gbif=%u aop_acd=%u start_assist=%u dpm_off=0x%x hfi_skip=0x%x pas_defer=%u hfi_pre=%u gx_poke=0x%x gen8_start=%u hwsched_cp=%u)\n",
	    max_step, skip_mask, keep ? 1u : 0u, feature_flags,
	    (feature_flags & VENICE_ADRENO_F_INIT_REGS) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_ACTLR_SCM) != 0u ? 2u :
	    ((feature_flags & VENICE_ADRENO_F_ACTLR) != 0u ? 1u : 0u),
	    (feature_flags & VENICE_ADRENO_F_PAS_SHUT) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_GBIF) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_AOP_ACD) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_START_ASSIST) != 0u ? 1u : 0u,
	    ops->dpm_clk_off_mask & VENICE_DPMCLK_ALL, ops->hfi_skip_mask,
	    (feature_flags & VENICE_ADRENO_F_PAS_DEFER) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_HFI_PREAMBLE) != 0u ? 1u : 0u, ops->gx_poke_mask,
	    (feature_flags & VENICE_ADRENO_F_GEN8_START) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_HWSCHED_CP) != 0u ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);
	uint32_t gbif_unhalt_mode = 0u;
	if ((feature_flags & VENICE_ADRENO_F_GBIF_PULSE_S17) != 0u) {
		gbif_unhalt_mode = 4u;
	} else if ((feature_flags & VENICE_ADRENO_F_GBIF_REINIT_S17) != 0u) {
		gbif_unhalt_mode = 3u;
	} else if ((feature_flags & VENICE_ADRENO_F_GBIF_NO8_S15) != 0u) {
		gbif_unhalt_mode = 2u;
	} else if ((feature_flags & VENICE_ADRENO_F_GBIF_UNHALT_S17) != 0u) {
		gbif_unhalt_mode = 1u;
	}
	uint32_t no_hang_mode = 0u;
	if ((feature_flags & VENICE_ADRENO_F_NO_HANG_INT) != 0u) {
		no_hang_mode = 1u;
	} else if ((feature_flags & VENICE_ADRENO_F_NO_58F_INT) != 0u) {
		no_hang_mode = 2u;
	}
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: probe_v67 msg30_v2=%u msg30_skip=%u gen8_pipes=%u t2_post=%u slum_v2=%u cb_zero=0 aqe1=%u pwrclk_off=%u smmu_init=%u gen8_extra=%u ucode_after=%u gbif_unhalt=%u cp_fix=%u no_hang_int=%u smmu_wb=%u fw_skip4=%u diag_rbbm=0x%x diag_cp=0x%x\n",
	    (feature_flags & VENICE_ADRENO_F_MSG30_V2) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_MSG30_SKIP) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_GEN8_PIPES) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_TRACE_T2_POST) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_SLUMBER_V2) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_AQE1) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_PWRCLK_OFF) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_SMMU_INIT) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_GEN8_EXTRA) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_UCODE_AFTER) != 0u ? 1u : 0u,
	    gbif_unhalt_mode,
	    (feature_flags & VENICE_ADRENO_F_CP_FIX) != 0u ? 1u : 0u,
	    no_hang_mode,
	    (feature_flags & VENICE_ADRENO_F_SMMU_WB) != 0u ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_FW_NO_SKIP4) == 0u ? 1u : 0u,
	    ops->diag_rbbm_mask & VENICE_DIAG_RBBM_ALL_MASK,
	    ops->diag_cp_mask & VENICE_DIAG_CP_ALL_MASK);
	venice_adreno_emit_line(ops, buf);
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: probe_v67_opt aqe_skip4=%u sqe_only=%u flush_ms=%u skip_poll=%u pipe12_prot=%u late_vote=%u orderly_off=%u gx_release=%u cp_page=%u hfi_ring=%u mmu_first=%u\n",
	    ((feature_flags & VENICE_ADRENO_F_FW_NO_SKIP4) == 0u && ops->aqe_no_skip4 == 0u) ? 1u : 0u,
	    (feature_flags & VENICE_ADRENO_F_SQE_ONLY) != 0u ? 1u : 0u,
	    (ops->cdc_flush_ms > 500u) ? 500u : ops->cdc_flush_ms,
	    ops->skip_cp_poll != 0u ? 1u : 0u,
	    ops->pipe12_prot != 0u ? 1u : 0u, ops->late_vote ? 1u : 0u, ops->orderly_off ? 1u : 0u, ops->gx_release ? 1u : 0u, cp_page ? 1u : 0u, hfi_ring ? 1u : 0u, ops->mmu_first ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);

	/* Step 1: GCC clocks (read-only) + RPMh cmd-db GPU ARC rails */
	gcc_va = ops->map(ops->ctx, VENICE_GCC_PHYS, VENICE_GCC_SIZE, false);
	if (gcc_va == 0u) {
		local.failed_step = 1u;
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=1 fail=map_gcc\n");
		goto out;
	}
	if (stp != NULL) {
		stp->gcc_va = gcc_va;
	}
	if ((skip_mask & (1u << 1)) == 0u) {
		uint32_t pll_vote = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_PLL_VOTE);
		uint32_t cfg_ahb = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR);
		uint32_t gemnoc = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_GPU_GEMNOC_GFX_CBCR);
		uint32_t snoc_dvm = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_GPU_SNOC_DVM_CBCR);
		uint32_t smmu_vote = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_GPU_SMMU_VOTE_CBCR);

		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=1 chip=0x%08x pas=%u gcc_pll=0x%x cfg_ahb=0x%x gemnoc=0x%x snoc_dvm=0x%x smmu_vote=0x%x\n",
		    VENICE_ADRENO_CHIP_ID, VENICE_ADRENO_ZAP_PAS_ID,
		    pll_vote, cfg_ahb, gemnoc, snoc_dvm, smmu_vote);
		venice_adreno_emit_line(ops, buf);
		if (ops->cmd_db_levels != NULL) {
			static const char *const rails[] = { "gfx.lvl", "gmxc.lvl", "cx.lvl", "mx.lvl" };
			uintptr_t cmddb_va = ops->map(ops->ctx, VENICE_CMD_DB_PHYS, VENICE_CMD_DB_SIZE, true);
			if (cmddb_va != 0u) {
				for (size_t i = 0; i < sizeof(rails) / sizeof(rails[0]); i++) {
					uint16_t levels[VENICE_RAIL_MAX] = {0};
					unsigned count = 0;
					uint32_t addr = ops->cmd_db_levels(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
					    rails[i], levels, VENICE_RAIL_MAX, &count);
					if (addr != 0u) {
						local.rpmh_rails_found++;
					}
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=1 rail=%s addr=0x%x levels=%u first=%u last=%u\n",
					    rails[i], addr, count,
					    count > 0u ? (unsigned)levels[0] : 0u,
					    count > 0u ? (unsigned)levels[count - 1u] : 0u);
					venice_adreno_emit_line(ops, buf);
				}
			}
		}
		local.steps_completed = 1u;
	}
	if (max_step < 2u) {
		goto out;
	}

	/* Step 2: Safe non-keepout QFPROM fuses */
	if ((skip_mask & (1u << 2)) == 0u) {
		uintptr_t qfprom_va = ops->map(ops->ctx, VENICE_QFPROM_PHYS, VENICE_QFPROM_SIZE, false);
		static const uint32_t safe_offs[] = {
			VENICE_QFPROM_JTAG_ID0,
			VENICE_QFPROM_JTAG_ID1,
			VENICE_QFPROM_DISP_QULTIV,
			VENICE_QFPROM_SSIP_CONFIG,
			VENICE_QFPROM_SPMI_DBG_FUSE,
		};
		uint32_t vals[5] = {0};

		if (qfprom_va == 0u) {
			local.failed_step = 2u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=2 fail=map_qfprom\n");
			goto out;
		}
		for (size_t i = 0; i < sizeof(safe_offs) / sizeof(safe_offs[0]); i++) {
			if (venice_qfprom_is_safe_offset(safe_offs[i])) {
				vals[i] = ops->rd32(ops->ctx, qfprom_va + safe_offs[i]);
				local.qfprom_reads++;
			}
		}
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=2 qfprom id0=0x%x id1=0x%x disp_fuse=0x%x ssip=0x%x spmi_dbg=0x%x (speed_bin@cx_misc+0x1014 deferred)\n",
		    vals[0], vals[1], vals[2], vals[3], vals[4]);
		venice_adreno_emit_line(ops, buf);
		local.steps_completed = 2u;
	}
	if (max_step < 3u) {
		goto out;
	}

	/* Step 3: Read-only GPUCC state gated on gcc_gpu_cfg_ahb CLK_OFF == 0 */
	if ((skip_mask & (1u << 3)) == 0u) {
		uint32_t cfg_ahb = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR);
		local.gpucc_clock_on = ((cfg_ahb & VENICE_CBCR_CLK_OFF) == 0u) &&
		    ((cfg_ahb & VENICE_CBCR_ENABLE) != 0u);
		if (!local.gpucc_clock_on) {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=3 gpucc=skipped gcc_gpu_cfg_ahb=0x%x (clock gated; ro-safe)\n",
			    cfg_ahb);
			venice_adreno_emit_line(ops, buf);
		} else {
			gpucc_va = ops->map(ops->ctx, VENICE_GPUCC_PHYS, VENICE_GPUCC_SIZE, false);
			if (gpucc_va == 0u) {
				local.failed_step = 3u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=3 fail=map_gpucc\n");
				goto out;
			}
			if (stp != NULL) {
				stp->gpucc_va = gpucc_va;
			}
			uint32_t cx_gdscr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_GDSCR);
			uint32_t cx_hw = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_HW_CTRL_CFG1_GDSR);
			uint32_t mxg_gdscr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_GDSCR);
			uint32_t pll0_mode = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_MODE);
			uint32_t ahb_cbcr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_AHB_CBCR);
			uint32_t cx_gmu_cbcr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_GMU_CBCR);
			uint32_t smmu_clk = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_HLOS1_VOTE_SMMU_CLK);
			uint32_t smmu_gds = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_HLOS1_VOTE_SMMU_GDS);
			uint32_t memnoc_cbcr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MEMNOC_GFX_CBCR);
			local.gpucc_read_executed = true;
			local.cx_powered_on = ((cx_gdscr | cx_hw) & VENICE_GDSC_PWR_ON) != 0u;

			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=3 gpucc cx_gdscr=0x%x cx_hw=0x%x mxg=0x%x pll0=0x%x ahb=0x%x cx_gmu=0x%x smmu_vote=0x%x smmu_gds=0x%x memnoc=0x%x\n",
			    cx_gdscr, cx_hw, mxg_gdscr, pll0_mode, ahb_cbcr, cx_gmu_cbcr, smmu_clk, smmu_gds, memnoc_cbcr);
			venice_adreno_emit_line(ops, buf);

			if (local.cx_powered_on) {
				uintptr_t gx_va = ops->map(ops->ctx, VENICE_GX_CLKCTL_PAGE_PHYS, VENICE_GX_CLKCTL_PAGE_SIZE, false);
				uintptr_t cxm_va = ops->map(ops->ctx, VENICE_CX_MISC_PHYS, VENICE_CX_MISC_SIZE, false);
				uint32_t gx_gdscr = gx_va != 0u ? ops->rd32(ops->ctx, gx_va + VENICE_GX_CLKCTL_GDSCR_OFF) : 0u;
				uint32_t speed_raw = cxm_va != 0u ? ops->rd32(ops->ctx, cxm_va + VENICE_CX_MISC_SPEED_BIN_OFF) : 0u;
				local.cx_misc_read_executed = (cxm_va != 0u);
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=3 cx_on=1 gx_gdscr=0x%x cx_misc_speed_raw=0x%x (bin=%u)\n",
				    gx_gdscr, speed_raw, speed_raw & 0x1ffu);
				venice_adreno_emit_line(ops, buf);
			} else {
				venice_adreno_emit_line(ops,
				    "VENICE-ADRENO: step=3 cx_on=0 gxclkctl/cx_misc=skipped (ro-safe)\n");
			}
		}
		local.steps_completed = 3u;
	}
	if (max_step < 4u) {
		goto out;
	}

	if (ops->wr32 == NULL) {
		local.failed_step = 4u;
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=4 fail=no_wr32\n");
		goto out;
	}

	/* Step 4: GCC clocks + CX GDSC (0x03d99080) enable, checking cx_hw_ctrl (0x03d99094) */
	stp->active = true;
	stp->keep = keep;
	if ((skip_mask & (1u << 4)) == 0u) {
		if (!venice_adreno_enable_gcc_cbcr(ops, gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR, true, &stp->gcc_cfg_ahb_ours)) {
			local.failed_step = 4u;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=4 fail=gcc_cfg_ahb_timeout(cfg_ahb=0x%x)\n",
			    ops->rd32(ops->ctx, gcc_va + VENICE_GCC_GPU_CFG_AHB_CBCR));
			venice_adreno_emit_line(ops, buf);
			goto teardown_fail;
		}
		uint32_t vote = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_PLL_VOTE);
		uint32_t want_bits = VENICE_GCC_PLL_VOTE_GPU_GPLL0 | VENICE_GCC_PLL_VOTE_GPU_GPLL0_DIV;
		uint32_t add_bits = want_bits & ~vote;
		if (add_bits != 0u) {
			ops->wr32(ops->ctx, gcc_va + VENICE_GCC_PLL_VOTE, vote | add_bits);
			stp->gcc_pll_vote_mask = add_bits;
			venice_adreno_wait_us(ops, 10u);
		}
		/* gcc-pebble.ko: gemnoc_gfx (0x71010) & smmu_vote (0x7d000) are BRANCH_HALT_VOTED (poll_off=false) */
		static const struct {
			const char *name;
			uint32_t reg;
			bool poll_off;
			uint8_t slot;
		} gcc_bus_clks[] = {
			{ "gemnoc_gfx", VENICE_GCC_GPU_GEMNOC_GFX_CBCR, false, 0u },
			{ "snoc_dvm",   VENICE_GCC_GPU_SNOC_DVM_CBCR,   true,  1u },
			{ "smmu_vote",  VENICE_GCC_GPU_SMMU_VOTE_CBCR,  false, 2u },
		};
		for (size_t i = 0; i < sizeof(gcc_bus_clks) / sizeof(gcc_bus_clks[0]); i++) {
			bool ours = false;
			bool ok = venice_adreno_enable_gcc_cbcr(ops, gcc_va + gcc_bus_clks[i].reg,
			    gcc_bus_clks[i].poll_off, &ours);
			if (ours) {
				if (gcc_bus_clks[i].slot == 0u) stp->gcc_gemnoc_ours = true;
				else if (gcc_bus_clks[i].slot == 1u) stp->gcc_snoc_ours = true;
				else stp->gcc_smmu_vote_ours = true;
			}
			if (!ok) {
				local.failed_step = 4u;
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=4 fail=gcc_bus_clk_timeout(%s=0x%x)\n",
				    gcc_bus_clks[i].name, ops->rd32(ops->ctx, gcc_va + gcc_bus_clks[i].reg));
				venice_adreno_emit_line(ops, buf);
				goto teardown_fail;
			}
		}
		if (gpucc_va == 0u) {
			gpucc_va = ops->map(ops->ctx, VENICE_GPUCC_PHYS, VENICE_GPUCC_SIZE, false);
			if (gpucc_va == 0u) {
				local.failed_step = 4u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=4 fail=map_gpucc\n");
				goto teardown_fail;
			}
			stp->gpucc_va = gpucc_va;
		}
		local.gpucc_clock_on = true;
		/* gen8_gmu_aop_send_acd_state (0x55794) runs at 0x5e830 before CX GDSC in gen8_hwsched_gmu_first_boot */
		if (ops->aop_acd != NULL && (feature_flags & VENICE_ADRENO_F_AOP_ACD) != 0u) {
			int32_t aop_rc = ops->aop_acd(ops->ctx, true, false);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=4 aop_acd=1 rc=%d\n", aop_rc);
			venice_adreno_emit_line(ops, buf);
			if (aop_rc == 0) {
				stp->aop_acd_sent = true;
				local.aop_acd_sent = true;
			}
		}
		uint32_t cx_before = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_GDSCR);
		uint32_t hw_before = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_HW_CTRL_CFG1_GDSR);
		uint32_t cfg_before = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_CFG_GDSCR);
		uint32_t dvm_before = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_HW_CTRL_DVM_STATUS);

		if ((cx_before & VENICE_GDSC_SW_COLLAPSE) != 0u) {
			ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_GDSCR,
			    cx_before & ~VENICE_GDSC_SW_COLLAPSE);
			stp->cx_ours = true;
		}
		for (uint32_t i = 0; i < 1000u && !venice_adreno_cx_is_on(ops, gpucc_va); i++) {
			venice_adreno_wait_us(ops, 100u);
		}
		uint32_t cx_after = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_GDSCR);
		uint32_t hw_after = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_CX_HW_CTRL_CFG1_GDSR);
		local.cx_powered_on = venice_adreno_cx_is_on(ops, gpucc_va);
		stp->cx_on = local.cx_powered_on;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=4 cx_gdscr=0x%x->0x%x cx_hw=0x%x->0x%x cx_cfg=0x%x dvm=0x%x ours=%u on=%u\n",
		    cx_before, cx_after, hw_before, hw_after, cfg_before, dvm_before,
		    stp->cx_ours ? 1u : 0u, local.cx_powered_on ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
		if (!local.cx_powered_on) {
			local.failed_step = 4u;
			goto teardown_fail;
		}
		/*
		 * gpucc-art.ko: gpu_cc_mxg_gdsc (0x961c) has supply = "vdd_gmxc" (gmxc.lvl @ 0x300d0)
		 * and flags = POLL_CFG_GDSCR (0x20) | RETAIN_FF_ENABLE (0x80).
		 * Vote gmxc.lvl to NOM (>= 256) BEFORE clearing SW_COLLAPSE, poll 0x9620 bit 16,
		 * then set RETAIN_FF_ENABLE (0x800) on 0x961c.
		 */
		uint32_t gmxc_addr = VENICE_GMXC_DEFAULT_ADDR;
		uint32_t gmxc_hlvl = 1u;
		if (ops->cmd_db_levels != NULL) {
			uintptr_t cmddb_va = ops->map(ops->ctx, VENICE_CMD_DB_PHYS, VENICE_CMD_DB_SIZE, true);
			if (cmddb_va != 0u) {
				uint16_t lvls[VENICE_RAIL_MAX] = {0};
				unsigned cnt = 0u;
				uint32_t found = ops->cmd_db_levels(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
				    "gmxc.lvl", lvls, VENICE_RAIL_MAX, &cnt);
				if (found != 0u) {
					gmxc_addr = found;
				}
				if (cnt > 1u) {
					uint32_t chosen = cnt - 1u;
					for (uint32_t idx = 1u; idx < cnt && idx < VENICE_RAIL_MAX; idx++) {
						if (lvls[idx] >= VENICE_RPMH_REGULATOR_LEVEL_NOM) {
							chosen = idx;
							break;
						}
					}
					gmxc_hlvl = chosen;
				}
			}
		}
		if (ops->rpmh_arc_vote != NULL) {
			if (ops->rpmh_arc_vote(ops->ctx, gmxc_addr, gmxc_hlvl, false) != 0) {
				local.failed_step = 4u;
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=4 fail=gmxc_rpmh_vote(addr=0x%x hlvl=%u)\n",
				    gmxc_addr, gmxc_hlvl);
				venice_adreno_emit_line(ops, buf);
				goto teardown_fail;
			}
			stp->gmxc_addr = gmxc_addr;
			stp->gmxc_hlvl = gmxc_hlvl;
			stp->gmxc_voted = true;
			local.gmxc_voted = true;
			local.gmxc_hlvl = gmxc_hlvl;
		}
		uint32_t mxg_before = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_GDSCR);
		uint32_t mxg_cfg_before = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_CFG_GDSCR);
		if ((mxg_before & VENICE_GDSC_SW_COLLAPSE) != 0u) {
			ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_GDSCR,
			    mxg_before & ~VENICE_GDSC_SW_COLLAPSE);
			stp->mxg_ours = true;
		}
		for (uint32_t i = 0; i < 1000u && !venice_adreno_mxg_is_on(ops, gpucc_va); i++) {
			venice_adreno_wait_us(ops, 100u);
		}
		local.mxg_powered_on = venice_adreno_mxg_is_on(ops, gpucc_va);
		stp->mxg_on = local.mxg_powered_on;
		if (local.mxg_powered_on) {
			uint32_t mxg_cur = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_GDSCR);
			if ((mxg_cur & VENICE_GDSC_RETAIN_FF_ENABLE) == 0u) {
				ops->wr32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_GDSCR,
				    mxg_cur | VENICE_GDSC_RETAIN_FF_ENABLE);
			}
		}
		uint32_t mxg_after = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_GDSCR);
		uint32_t mxg_cfg_after = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_MXG_CFG_GDSCR);
		local.mxg_cfg_gdscr = mxg_cfg_after;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=4 gmxc_hlvl=%u mxg_gdscr=0x%x->0x%x mxg_cfg=0x%x->0x%x ours=%u on=%u\n",
		    gmxc_hlvl, mxg_before, mxg_after, mxg_cfg_before, mxg_cfg_after,
		    stp->mxg_ours ? 1u : 0u, local.mxg_powered_on ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
		if (!local.mxg_powered_on) {
			local.failed_step = 4u;
			goto teardown_fail;
		}
		uintptr_t gx_va = ops->map(ops->ctx, VENICE_GX_CLKCTL_PAGE_PHYS, VENICE_GX_CLKCTL_PAGE_SIZE, false);
		uintptr_t cxm_va = ops->map(ops->ctx, VENICE_CX_MISC_PHYS, VENICE_CX_MISC_SIZE, false);
		uint32_t gx_gdscr = gx_va != 0u ? ops->rd32(ops->ctx, gx_va + VENICE_GX_CLKCTL_GDSCR_OFF) : 0u;
		uint32_t speed_raw = cxm_va != 0u ? ops->rd32(ops->ctx, cxm_va + VENICE_CX_MISC_SPEED_BIN_OFF) : 0u;
		local.cx_misc_read_executed = (cxm_va != 0u);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=4 cx_misc_speed_raw=0x%x (bin=%u) gx_gdscr=0x%x\n",
		    speed_raw, speed_raw & 0x1ffu, gx_gdscr);
		venice_adreno_emit_line(ops, buf);
		local.steps_completed = 4u;
	} else if (gpucc_va == 0u) {
		gpucc_va = ops->map(ops->ctx, VENICE_GPUCC_PHYS, VENICE_GPUCC_SIZE, false);
		stp->gpucc_va = gpucc_va;
	}
	if (max_step < 5u) {
		goto finish_or_keep;
	}

	/* Step 5: AON/CXO probe enables + PLL0 + GMU RCG + GPUCC CX clocks + debugcc measurement */
	if ((skip_mask & (1u << 5)) == 0u) {
		/*
		 * gpucc-art.ko .data flags:
		 * - ahb (0x90bc): BRANCH_HALT_DELAY (halt_check=2) -> poll_off=false
		 * - cx_gmu (0x90d4), hub_cx_int (0x90e8), memnoc_gfx (0x90ec),
		 *   cx_accu_shift (0x9104), hub_aon (0x93ec), smmu_vote (0x7000),
		 *   mxg_ahb (0x9744): BRANCH_HALT_VOTED (halt_check=0x80) -> poll_off=false
		 * - dpm (0x9108): BRANCH_HALT -> poll_off=true (accepts CLK_OFF==0 || HW_CTL!=0)
		 */
		static const struct {
			const char *name;
			uint32_t bit;
			uint32_t reg;
			bool poll_off;
			uint32_t dpm_bit;
		} gpucc_clks[] = {
			{ "ahb",           VENICE_GPUCLK_AHB,           VENICE_GPUCC_AHB_CBCR,            false, 0u },
			{ "mxg_ahb",       VENICE_GPUCLK_MXG_AHB,       VENICE_GPUCC_MXG_AHB_CBCR,        false, 0u },
			{ "cx_gmu",        VENICE_GPUCLK_CX_GMU,        VENICE_GPUCC_CX_GMU_CBCR,         false, 0u },
			{ "hub_cx_int",    VENICE_GPUCLK_HUB_CX_INT,    VENICE_GPUCC_HUB_CX_INT_CBCR,     false, 0u },
			{ "memnoc_gfx",    VENICE_GPUCLK_MEMNOC_GFX,    VENICE_GPUCC_MEMNOC_GFX_CBCR,     false, 0u },
			{ "cx_accu_shift", VENICE_GPUCLK_CX_ACCU_SHIFT, VENICE_GPUCC_CX_ACCU_SHIFT_CBCR,  false, VENICE_DPMCLK_CX_ACCU_SHIFT },
			{ "dpm",           VENICE_GPUCLK_DPM,           VENICE_GPUCC_DPM_CBCR,            true, VENICE_DPMCLK_DPM },
			{ "hub_aon",       VENICE_GPUCLK_HUB_AON,       VENICE_GPUCC_HUB_AON_CBCR,        false, 0u },
			{ "smmu_vote",     VENICE_GPUCLK_SMMU_VOTE,     VENICE_GPUCC_HLOS1_VOTE_SMMU_CLK, false, 0u },
			{ "demet",         VENICE_GPUCLK_DEMET,         VENICE_GPUCC_DEMET_CBCR,          false, VENICE_DPMCLK_DEMET },
			{ "freq_measure",  VENICE_GPUCLK_FREQ_MEASURE,  VENICE_GPUCC_FREQ_MEASURE_CBCR,   false, VENICE_DPMCLK_FREQ_MEASURE },
			{ "gx_accu_shift", VENICE_GPUCLK_GX_ACCU_SHIFT, VENICE_GPUCC_GX_ACCU_SHIFT_CBCR,  false, VENICE_DPMCLK_GX_ACCU_SHIFT },
		};
		for (size_t i = 0; i < 8u; i++) {
			uint32_t v = ops->rd32(ops->ctx, gpucc_va + venice_gpucc_probe_aon_regs[i]);
			if ((v & 1u) == 0u) {
				ops->wr32(ops->ctx, gpucc_va + venice_gpucc_probe_aon_regs[i], v | 1u);
				stp->probe_aon_ours_mask |= (1u << i);
			}
		}

		stp->gmu_rcgr_orig_cmd = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_RCGR);
		stp->gmu_rcgr_orig_cfg = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_CFG_RCGR);
		stp->gmu_rcgr_ours = true;
		local.pll0_locked = venice_gpucc_enable_pll0(ops, gpucc_va, stp);
		local.pll0_mode = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_PLL0_MODE);
		uint32_t want_gmu_cfg = local.pll0_locked ? VENICE_GMU_CFG_RCGR_788MHZ : VENICE_GMU_CFG_RCGR_19P2MHZ;
		bool rcgr_ok = venice_gpucc_switch_gmu_rcgr(ops, gpucc_va, want_gmu_cfg, 0u);
		if (!rcgr_ok && want_gmu_cfg != VENICE_GMU_CFG_RCGR_19P2MHZ) {
			uint32_t fail_cmd = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_RCGR);
			uint32_t fail_cfg = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_CFG_RCGR);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=5 gmu_rcgr_788_timeout(cmd=0x%x cfg=0x%x pll0=0x%x) -> fallback 19.2MHz\n",
			    fail_cmd, fail_cfg, local.pll0_mode);
			venice_adreno_emit_line(ops, buf);
			rcgr_ok = venice_gpucc_switch_gmu_rcgr(ops, gpucc_va, VENICE_GMU_CFG_RCGR_19P2MHZ, 0u);
		}

		uint32_t gmu_rcgr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_RCGR);
		uint32_t gmu_cfg = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_GMU_CFG_RCGR);
		uint32_t hub_rcgr = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_HUB_RCGR);
		uint32_t hub_cfg = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_HUB_RCGR + 4u);
		uint32_t smmu_gds = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_HLOS1_VOTE_SMMU_GDS);
		local.gmu_rcgr_cmd = gmu_rcgr;
		local.gmu_rcgr_cfg = gmu_cfg;
		if (!rcgr_ok) {
			local.failed_step = 5u;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=5 fail=gmu_rcgr_update_timeout(cmd=0x%x cfg=0x%x pll0=0x%x)\n",
			    gmu_rcgr, gmu_cfg, local.pll0_mode);
			venice_adreno_emit_line(ops, buf);
			goto teardown_fail;
		}

		for (size_t i = 0; i < sizeof(gpucc_clks) / sizeof(gpucc_clks[0]); i++) {
			bool ours = false;
			if (gpucc_clks[i].dpm_bit != 0u && (stp->dpm_clk_off_mask & gpucc_clks[i].dpm_bit) != 0u) {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=5 clk=%s left_to_hw (stock Linux never SW-enables it)\n",
				    gpucc_clks[i].name);
				venice_adreno_emit_line(ops, buf);
				continue;
			}
			if (!venice_adreno_enable_gcc_cbcr(ops, gpucc_va + gpucc_clks[i].reg,
			    gpucc_clks[i].poll_off, &ours)) {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=5 fail=clk_timeout(%s=0x%x)\n",
				    gpucc_clks[i].name, ops->rd32(ops->ctx, gpucc_va + gpucc_clks[i].reg));
				venice_adreno_emit_line(ops, buf);
				if (ours) {
					stp->gpucc_clks_ours |= gpucc_clks[i].bit;
				}
				local.failed_step = 5u;
				goto teardown_fail;
			}
			if (ours) {
				stp->gpucc_clks_ours |= gpucc_clks[i].bit;
			}
		}

		local.xo_hz = venice_measure_gpucc_hz(ops, gcc_va, gpucc_va, VENICE_GPUCC_DBG_SEL_CXO_AON);
		local.ahb_hz = venice_measure_gpucc_hz(ops, gcc_va, gpucc_va, VENICE_GPUCC_DBG_SEL_AHB);
		local.gmu_hz = venice_measure_gpucc_hz(ops, gcc_va, gpucc_va, VENICE_GPUCC_DBG_SEL_CX_GMU);
		local.hub_aon_hz = venice_measure_gpucc_hz(ops, gcc_va, gpucc_va, VENICE_GPUCC_DBG_SEL_HUB_AON);
		local.hub_cx_int_hz = venice_measure_gpucc_hz(ops, gcc_va, gpucc_va, VENICE_GPUCC_DBG_SEL_HUB_CX_INT);
		local.memnoc_gfx_hz = venice_measure_gpucc_hz(ops, gcc_va, gpucc_va, VENICE_GPUCC_DBG_SEL_MEMNOC_GFX);

		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=5 pll0=0x%x(lock=%u) rcgr gmu=0x%x/0x%x hub=0x%x/0x%x smmu_gds=0x%x aon=0x%x ours=0x%x meas xo=%u ahb=%u gmu=%u hub_aon=%u hub_cx=%u memnoc=%u\n",
		    local.pll0_mode, local.pll0_locked ? 1u : 0u,
		    gmu_rcgr, gmu_cfg, hub_rcgr, hub_cfg, smmu_gds,
		    stp->probe_aon_ours_mask, stp->gpucc_clks_ours,
		    local.xo_hz, local.ahb_hz, local.gmu_hz,
		    local.hub_aon_hz, local.hub_cx_int_hz, local.memnoc_gfx_hz);
		venice_adreno_emit_line(ops, buf);
		if (local.ahb_hz == VENICE_MEASURE_FAILED || local.ahb_hz < 1000000u) {
			local.failed_step = 5u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=5 fail=ahb_freq_low\n");
			goto teardown_fail;
		}
		if (local.gmu_hz == VENICE_MEASURE_FAILED || local.gmu_hz == 0u) {
			local.failed_step = 5u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=5 fail=gmu_freq_zero\n");
			goto teardown_fail;
		}
		local.steps_completed = 5u;
	}
	if (max_step < 6u) {
		goto finish_or_keep;
	}

	/* Step 6: GMU (0x03d37000) & CX_DBGC (0x03d61000) read-only counter/register probes */
	if ((skip_mask & (1u << 6)) == 0u) {
		if (!venice_adreno_cx_ready(ops, gcc_va, gpucc_va, 6u, NULL, true)) {
			local.failed_step = 6u;
			goto teardown_fail;
		}
		uintptr_t gmu_va = ops->map(ops->ctx, VENICE_GMU_PHYS, VENICE_GMU_SIZE, false);
		uintptr_t dbgc_va = ops->map(ops->ctx, VENICE_CX_DBGC_PHYS, VENICE_CX_DBGC_SIZE, false);
		if (gmu_va == 0u || dbgc_va == 0u) {
			local.failed_step = 6u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=6 fail=map_gmu_or_dbgc\n");
			goto teardown_fail;
		}
		stp->gmu_va = gmu_va;
		uint32_t sysreset = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_CM3_SYSRESET);
		uint32_t fw_init = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_CM3_FW_INIT_RESULT);
		uint32_t pwr_clk = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_PWR_CLK_STATUS);
		uint32_t rpmh_st = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_RPMH_POWER_STATE);
		uint32_t hfi_ctrl = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_HFI_CTRL_STATUS);
		uint32_t hfi_ver = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_HFI_VERSION_INFO);
		uint32_t ao_intr = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_AO_HOST_INTR_STATUS);
		uint32_t busy = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS);
		uint32_t fence = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_AHB_FENCE_STATUS);
		uint32_t ver0 = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_DTCM_VERSIONS_BASE);

		uint64_t t0 = ops->now_ns != NULL ? ops->now_ns(ops->ctx) : 0ULL;
		uint32_t ao_l0 = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_ALWAYS_ON_COUNTER_L);
		uint32_t ao_h0 = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_ALWAYS_ON_COUNTER_H);
		venice_adreno_wait_us(ops, 10000u);
		uint32_t ao_l1 = ops->rd32(ops->ctx, gmu_va + VENICE_GMU_ALWAYS_ON_COUNTER_L);
		uint64_t t1 = ops->now_ns != NULL ? ops->now_ns(ops->ctx) : 0ULL;
		uint64_t dt = (t1 > t0) ? (t1 - t0) : 10000000ULL;
		uint32_t d_ao = ao_l1 - ao_l0;
		local.aon_counter_hz = (uint32_t)(((uint64_t)d_ao * UINT64_C(1000000000)) / dt);
		local.gmu_read_executed = true;

		uint32_t dbgc_cfg0 = ops->rd32(ops->ctx, dbgc_va + VENICE_CX_DBGC_CFG_0);
		uint32_t dbgc_cfg1 = ops->rd32(ops->ctx, dbgc_va + VENICE_CX_DBGC_CFG_1);
		uint32_t dbgc_x0 = ops->rd32(ops->ctx, dbgc_va + VENICE_CX_DBGC_XTRA_0);
		uint32_t dbgc_x1 = ops->rd32(ops->ctx, dbgc_va + VENICE_CX_DBGC_XTRA_1);
		uint32_t dbgc_tr0 = ops->rd32(ops->ctx, dbgc_va + VENICE_CX_DBGC_TRACE_0);
		local.cx_dbgc_read_executed = true;

		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=6 gmu sysreset=0x%x fw=0x%x ver0=0x%x pwr=0x%x rpmh=0x%x hfi=0x%x/0x%x ao_intr=0x%x busy=0x%x fence=0x%x\n",
		    sysreset, fw_init, ver0, pwr_clk, rpmh_st, hfi_ctrl, hfi_ver, ao_intr, busy, fence);
		venice_adreno_emit_line(ops, buf);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=6 aon=0x%x:%08x->0x%08x (%u Hz) cx_dbgc cfg=0x%x/0x%x xtra=0x%x/0x%x tr=0x%x\n",
		    ao_h0, ao_l0, ao_l1, local.aon_counter_hz, dbgc_cfg0, dbgc_cfg1, dbgc_x0, dbgc_x1, dbgc_tr0);
		venice_adreno_emit_line(ops, buf);
		local.steps_completed = 6u;
	}
	if (max_step < 7u) {
		goto finish_or_keep;
	}

	/* Step 7: RSCC (0x03d50000) / GMU RPMh channel read-only probe */
	if ((skip_mask & (1u << 7)) == 0u) {
		if (!venice_adreno_cx_ready(ops, gcc_va, gpucc_va, 7u, NULL, true)) {
			local.failed_step = 7u;
			goto teardown_fail;
		}
		if (stp->gmu_va == 0u) {
			stp->gmu_va = ops->map(ops->ctx, VENICE_GMU_PHYS, VENICE_GMU_SIZE, false);
		}
		stp->rscc_va = ops->map(ops->ctx, VENICE_RSCC_PHYS, VENICE_RSCC_SIZE, false);
		if (stp->gmu_va == 0u || stp->rscc_va == 0u) {
			local.failed_step = 7u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=7 fail=map_rscc\n");
			goto teardown_fail;
		}
		uint32_t drv_cfg = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_DRV_CONFIG);
		uint32_t rsc_st0 = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_RSC_STATUS0_DRV0);
		uint32_t pdc_id = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_PDC_SLAVE_ID_DRV0);
		uint32_t seq_busy = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_SEQ_BUSY_DRV0);
		uint32_t seq_mem0 = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_SEQ_MEM_0_DRV0);
		uint32_t tcs0_st = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_TCS0_DRV0_STATUS);
		uint32_t slot_en = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_SLOTS);
		uint32_t slot_pend = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_SLOTS + 4u);
		uint32_t rscc_ack = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_RSCC_CONTROL_ACK);
		local.rscc_read_executed = true;

		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=7 rscc drv_cfg=0x%x st0=0x%x pdc_id=0x%x seq_busy=0x%x seq0=0x%x tcs0=0x%x slots_en=0x%x pend=0x%x ack=0x%x\n",
		    drv_cfg, rsc_st0, pdc_id, seq_busy, seq_mem0, tcs0_st, slot_en, slot_pend, rscc_ack);
		venice_adreno_emit_line(ops, buf);
		for (uint32_t slot = 0u; slot < 4u; slot++) {
			uintptr_t at = stp->rscc_va + VENICE_RSCC_SLOTS + (VENICE_RSCC_SLOT_SIZE * slot);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=7 rscc_slot=%u wait=0x%x ctrl=0x%x idle=0x%x en=0x%x\n",
			    slot,
			    ops->rd32(ops->ctx, at + 0x10u),
			    ops->rd32(ops->ctx, at + 0x14u),
			    ops->rd32(ops->ctx, at + 0x18u),
			    ops->rd32(ops->ctx, at + 0x1cu));
			venice_adreno_emit_line(ops, buf);
		}
		local.steps_completed = 7u;
	}
	if (max_step < 8u) {
		goto finish_or_keep;
	}

	/* Step 8 & 9: kgsl-smmu@0x03da0000 & gpu_qtb@0x03de8000 ID/SMR/S2CR/CBAR + CB0 */
	if ((skip_mask & ((1u << 8) | (1u << 9))) != ((1u << 8) | (1u << 9))) {
		if (!venice_adreno_cx_ready(ops, gcc_va, gpucc_va, 8u, NULL, true)) {
			local.failed_step = 8u;
			goto teardown_fail;
		}
		stp->smmu_va = ops->map(ops->ctx, VENICE_SMMU_PHYS, VENICE_SMMU_SIZE, false);
		if (stp->smmu_va == 0u) {
			local.failed_step = 8u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=8 fail=map_smmu\n");
			goto teardown_fail;
		}
		uint32_t idr0 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_IDR0);
		uint32_t idr1 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_IDR1);
		local.smmu_page = ((idr1 >> 31) != 0u) ? 0x10000u : 0x1000u;
		local.smmu_pages = 2u << ((idr1 >> 28) & 7u);
		local.smmu_contexts = idr1 & 0xffu;
		local.smmu_matches = idr0 & 0xffu;
		stp->smmu_page = local.smmu_page;
		stp->smmu_pages = local.smmu_pages;

		if (2ULL * (uint64_t)local.smmu_pages * (uint64_t)local.smmu_page > VENICE_SMMU_SIZE ||
		    local.smmu_pages == 0u || local.smmu_contexts < 2u) {
			local.failed_step = 8u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=8 fail=smmu_bounds\n");
			goto teardown_fail;
		}
		/* v68: Pre-init read-only audit of ALL 24 SMR/S2CR and 21 CBAR/CBA2R BEFORE any write */
		venice_smmu_preinit_audit(ops, stp, local.smmu_matches, local.smmu_contexts);
		if ((skip_mask & (1u << 8)) == 0u) {
			uint32_t idr2 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_IDR2);
			uint32_t idr7 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_IDR7);
			uint32_t scr0 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SCR0);
			uint32_t sgfsr = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SGFSR);
			local.smmu_read_executed = true;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=8 smmu idr0=0x%x idr1=0x%x idr2=0x%x idr7=0x%x scr0=0x%x sgfsr=0x%x smr=%u cb=%u pg=0x%x*0x%x\n",
			    idr0, idr1, idr2, idr7, scr0, sgfsr,
			    local.smmu_matches, local.smmu_contexts, local.smmu_pages, local.smmu_page);
			venice_adreno_emit_line(ops, buf);
			for (uint32_t i = 0u; i < local.smmu_matches && i < 64u; i++) {
				uint32_t smr = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SMR(i));
				uint32_t s2cr = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_S2CR(i));
				if (i < 4u || (smr & VENICE_SMMU_SMR_VALID) != 0u) {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=8 stream[%u] smr=0x%x s2cr=0x%x\n", i, smr, s2cr);
					venice_adreno_emit_line(ops, buf);
				}
				if ((smr & VENICE_SMMU_SMR_VALID) != 0u) {
					uint32_t smr_id = smr & 0x7fffu;
					uint32_t smr_mask = (smr >> 16) & 0x7fffu;
					if ((i != VENICE_SMMU_CORE_MATCH &&
					    (VENICE_SMMU_CORE_STREAM & ~smr_mask) == (smr_id & ~smr_mask)) ||
					    (i != VENICE_SMMU_GMU_MATCH &&
					    (VENICE_SMMU_GMU_STREAM & ~smr_mask) == (smr_id & ~smr_mask))) {
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: step=8 warn=stream_conflict slot=%u smr=0x%x\n", i, smr);
						venice_adreno_emit_line(ops, buf);
					}
				}
			}
			for (uint32_t i = 0u; i < local.smmu_contexts && i < 8u; i++) {
				uint32_t cbar = ops->rd32(ops->ctx, stp->smmu_va + local.smmu_page + VENICE_SMMU_CBAR(i));
				if (i < 4u || cbar != 0u) {
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=8 cb[%u] cbar=0x%x\n", i, cbar);
					venice_adreno_emit_line(ops, buf);
				}
			}
			uint32_t gcc_smmu = ops->rd32(ops->ctx, gcc_va + VENICE_GCC_GPU_SMMU_VOTE_CBCR);
			uint32_t gpu_smmu = ops->rd32(ops->ctx, gpucc_va + VENICE_GPUCC_HLOS1_VOTE_SMMU_CLK);
			if ((gcc_smmu & (VENICE_CBCR_ENABLE | VENICE_CBCR_HW_CTL)) != 0u &&
			    (gpu_smmu & (VENICE_CBCR_ENABLE | VENICE_CBCR_HW_CTL)) != 0u) {
				uintptr_t qtb_va = ops->map(ops->ctx, VENICE_GPU_QTB_PHYS, VENICE_GPU_QTB_SIZE, false);
				if (qtb_va != 0u) {
					stp->qtb_va = qtb_va;
					uint32_t q_halt_lo = ops->rd32(ops->ctx, qtb_va + VENICE_QTB_HALT_STATUS_LO);
					uint32_t q_halt_hi = ops->rd32(ops->ctx, qtb_va + VENICE_QTB_HALT_STATUS_HI);
					uint32_t q_tx_lo = ops->rd32(ops->ctx, qtb_va + VENICE_QTB_OUTSTANDING_TX_LO);
					uint32_t q_tx_hi = ops->rd32(ops->ctx, qtb_va + VENICE_QTB_OUTSTANDING_TX_HI);
					local.qtb_read_executed = true;
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=8 gpu_qtb halt=0x%x:%08x tx=0x%x:%08x\n",
					    q_halt_hi, q_halt_lo, q_tx_hi, q_tx_lo);
					venice_adreno_emit_line(ops, buf);
				}
			}
			local.steps_completed = 8u;
		}
		if (max_step >= 9u && (skip_mask & (1u << 9)) == 0u) {
			uint64_t cb0_off = (uint64_t)local.smmu_pages * (uint64_t)local.smmu_page;
			uint32_t sctlr = ops->rd32(ops->ctx, stp->smmu_va + (uintptr_t)cb0_off + VENICE_SMMU_CB_SCTLR);
			uint32_t ttbr0_lo = ops->rd32(ops->ctx, stp->smmu_va + (uintptr_t)cb0_off + VENICE_SMMU_CB_TTBR0);
			uint32_t ttbr0_hi = ops->rd32(ops->ctx, stp->smmu_va + (uintptr_t)cb0_off + VENICE_SMMU_CB_TTBR0 + 4u);
			uint32_t tcr = ops->rd32(ops->ctx, stp->smmu_va + (uintptr_t)cb0_off + VENICE_SMMU_CB_TCR);
			uint32_t fsr = ops->rd32(ops->ctx, stp->smmu_va + (uintptr_t)cb0_off + VENICE_SMMU_CB_FSR);
			uint32_t far_lo = ops->rd32(ops->ctx, stp->smmu_va + (uintptr_t)cb0_off + VENICE_SMMU_CB_FAR);
			uint32_t far_hi = ops->rd32(ops->ctx, stp->smmu_va + (uintptr_t)cb0_off + VENICE_SMMU_CB_FAR + 4u);
			uint32_t fsynr0 = ops->rd32(ops->ctx, stp->smmu_va + (uintptr_t)cb0_off + VENICE_SMMU_CB_FSYNR0);
			local.smmu_cb0_read_executed = true;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=9 cb0 sctlr=0x%x ttbr0=0x%x:%08x tcr=0x%x fsr=0x%x\n",
			    sctlr, ttbr0_hi, ttbr0_lo, tcr, fsr);
			venice_adreno_emit_line(ops, buf);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=9 cb0_flt far=0x%x:%08x fsynr0=0x%x\n",
			    far_hi, far_lo, fsynr0);
			venice_adreno_emit_line(ops, buf);
			local.steps_completed = 9u;
		}
	}
	if (max_step < 10u) {
		goto finish_or_keep;
	}

	/* Step 10: GMU TCM read/write selftest (0x03d37000 + 0x36000 ITCM / + 0x3a000 DTCM) */
	if ((skip_mask & (1u << 10)) == 0u) {
		static const uint32_t dpat[2] = { 0x600d0001u, 0x0a110002u };
		static const uint32_t ipat[2] = { 0x0cafe001u, 0x0cafe002u };
		uint32_t dwas[2], dback[2], iwas[2], iback[2];

		if (!venice_adreno_cx_ready(ops, gcc_va, gpucc_va, 10u, NULL, true)) {
			local.failed_step = 10u;
			goto teardown_fail;
		}
		if (stp->gmu_va == 0u) {
			stp->gmu_va = ops->map(ops->ctx, VENICE_GMU_PHYS, VENICE_GMU_SIZE, false);
		}
		if (stp->gmu_va == 0u) {
			local.failed_step = 10u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=10 fail=map_gmu\n");
			goto teardown_fail;
		}
		uint32_t fw_st = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_FW_INIT_RESULT);
		if ((fw_st & VENICE_GMU_STARTED_MASK) == VENICE_GMU_STARTED_VAL || fw_st == 0xbabefaceu) {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=10 fail=gmu_already_running(0x%x)\n", fw_st);
			venice_adreno_emit_line(ops, buf);
			local.failed_step = 10u;
			goto teardown_fail;
		}
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_SYSRESET, 1u);
		uint32_t rst_rb = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_SYSRESET);
		for (uint32_t i = 0u; i < 2u; i++) {
			dwas[i] = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 4u * i);
			iwas[i] = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_ITCM + 4u * i);
		}
		for (uint32_t i = 0u; i < 2u; i++) {
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 4u * i, dpat[i]);
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_ITCM + 4u * i, ipat[i]);
		}
		for (uint32_t i = 0u; i < 2u; i++) {
			dback[i] = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 4u * i);
			iback[i] = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_ITCM + 4u * i);
		}
		for (uint32_t i = 0u; i < 2u; i++) {
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 4u * i, dwas[i]);
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_ITCM + 4u * i, iwas[i]);
		}
		local.gmu_tcm_selftest_passed = (dback[0] == dpat[0] && dback[1] == dpat[1] &&
		    iback[0] == ipat[0] && iback[1] == ipat[1]);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=10 sysreset=0x%x dtcm=0x%x/0x%x itcm=0x%x/0x%x ok=%u\n",
		    rst_rb, dback[0], dback[1], iback[0], iback[1],
		    local.gmu_tcm_selftest_passed ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
		if (!local.gmu_tcm_selftest_passed) {
			local.failed_step = 10u;
			goto teardown_fail;
		}
		local.steps_completed = 10u;
	}
	if (max_step < 11u) {
		goto finish_or_keep;
	}

	/* Step 11: TrustZone SMC availability & PAS_IS_SUPPORTED query */
	if ((skip_mask & (1u << 11)) == 0u) {
		static const struct {
			const char *name;
			uint32_t id;
		} images[] = {
			{ "audio", 1u }, { "modem", 4u }, { "video", 9u }, { "gpu_zap", VENICE_ADRENO_ZAP_PAS_ID }
		};
		uint64_t answer = 0ULL;
		uint64_t how = VENICE_SCM_FAST | VENICE_SCM_64 | VENICE_SCM_SIP;
		uint32_t fast[4] = {0}, slow[4] = {0};

		if (ops->scm_call == NULL) {
			local.failed_step = 11u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=11 fail=no_scm_cb\n");
			goto teardown_fail;
		}
		if (ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
		    VENICE_SCM_SIP | VENICE_SCM_IS_CALL_AVAILABLE, 0ULL, 0ULL, &answer) != 0 || answer != 1ULL) {
			how = VENICE_SCM_FAST | VENICE_SCM_SIP;
			answer = 0ULL;
			if (ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
			    VENICE_SCM_SIP | VENICE_SCM_IS_CALL_AVAILABLE, 0ULL, 0ULL, &answer) != 0 || answer != 1ULL) {
				local.failed_step = 11u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=11 fail=tz_unavailable\n");
				goto teardown_fail;
			}
		}
		local.tz_call_available = true;
		uint64_t init_avail = 0ULL, auth_avail = 0ULL, shut_avail = 0ULL, init_regs_avail = 0ULL, io_wr_avail = 0ULL;
		(void)ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
		    VENICE_SCM_SIP | VENICE_SCM_PAS_INIT_IMAGE, 0ULL, 0ULL, &init_avail);
		(void)ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
		    VENICE_SCM_SIP | VENICE_SCM_PAS_AUTH_AND_RESET, 0ULL, 0ULL, &auth_avail);
		(void)ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
		    VENICE_SCM_SIP | VENICE_SCM_PAS_SHUTDOWN, 0ULL, 0ULL, &shut_avail);
		(void)ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
		    VENICE_SCM_SIP | VENICE_SCM_KGSL_INIT_REGS, 0ULL, 0ULL, &init_regs_avail);
		(void)ops->scm_call(ops->ctx, how | VENICE_SCM_IS_CALL_AVAILABLE, VENICE_SCM_ONE_VALUE,
		    VENICE_SCM_SIP | VENICE_SCM_IO_WRITEL, 0ULL, 0ULL, &io_wr_avail);

		for (size_t i = 0; i < 4u; i++) {
			answer = 0ULL;
			fast[i] = (ops->scm_call(ops->ctx, how | VENICE_SCM_PAS_IS_SUPPORTED,
			    VENICE_SCM_ONE_VALUE, images[i].id, 0ULL, 0ULL, &answer) == 0 && answer != 0ULL) ? 1u : 0u;
			answer = 0ULL;
			slow[i] = (ops->scm_call(ops->ctx, (how & ~VENICE_SCM_FAST) | VENICE_SCM_PAS_IS_SUPPORTED,
			    VENICE_SCM_ONE_VALUE, images[i].id, 0ULL, 0ULL, &answer) == 0 && answer != 0ULL) ? 1u : 0u;
		}
		local.tz_pas_gpu_supported = (fast[3] != 0u || slow[3] != 0u);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=11 tz init_avail=%llu auth_avail=%llu shut_avail=%llu init_regs_avail=%llu io_wr_avail=%llu pas audio=%u/%u modem=%u/%u video=%u/%u gpu=%u/%u\n",
		    (unsigned long long)init_avail, (unsigned long long)auth_avail,
		    (unsigned long long)shut_avail, (unsigned long long)init_regs_avail, (unsigned long long)io_wr_avail,
		    fast[0], slow[0], fast[1], slow[1], fast[2], slow[2], fast[3], slow[3]);
		venice_adreno_emit_line(ops, buf);
		local.steps_completed = 11u;
	}
	if (max_step < 12u) {
		goto finish_or_keep;
	}

	/* Step 12: gen81100_zap.mbn (PAS ID 13, 0x9959c000) metadata check + SCM_PAS_INIT_IMAGE */
	if ((skip_mask & (1u << 12)) == 0u) {
		uint64_t zap_sz = 0ULL;
		const uint8_t *zap = ops->image_file != NULL
		    ? ops->image_file(ops->ctx, "fw", "gen81100_zap.mbn", &zap_sz) : NULL;
		if (zap == NULL && ops->image_file != NULL) {
			zap = ops->image_file(ops->ctx, "fw", "gen81100_zap.mdt", &zap_sz);
		}
		if (zap == NULL) {
			local.failed_step = 12u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=12 fail=zap_missing(fw/gen81100_zap.mbn)\n");
			goto teardown_fail;
		}
		struct venice_zap_info zinfo;
		if (!venice_zap_parse_elf32(zap, zap_sz, &zinfo)) {
			local.failed_step = 12u;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=12 fail=zap_bad_elf(size=%llu)\n", (unsigned long long)zap_sz);
			venice_adreno_emit_line(ops, buf);
			goto teardown_fail;
		}
		local.zap_meta_valid = true;
		local.zap_mdt_size = zinfo.mdt_size;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=12 zap ph=%u mdt=%u hash_off=0x%x hash_sz=0x%x load=0x%x+0x%x region=0x%llx+0x%x\n",
		    zinfo.phnum, zinfo.mdt_size, zinfo.hash_off, zinfo.hash_size,
		    zinfo.load_paddr, zinfo.load_size,
		    (unsigned long long)VENICE_ZAP_REGION_PHYS, VENICE_ZAP_REGION_SIZE);
		venice_adreno_emit_line(ops, buf);

		if ((feature_flags & VENICE_ADRENO_F_PAS_DEFER) != 0u) {
			/*
			 * v29: msm_kgsl never calls PAS_INIT_IMAGE before the GMU boots: adreno_zap_shader_load runs from
			 * gen8_start, after gen8_hwsched_hfi_start. R417..R499 all issued it first and all hit the same
			 * ResMgrCalibrateDcvsLvl assert, so keep the MDT validated but leave TrustZone untouched.
			 */
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=12 tz_pas_init deferred (pas_defer=1; mdt validated only)\n");
			local.steps_completed = 12u;
			goto step12_done;
		}
		if (ops->scm_call == NULL || ops->alloc_mem == NULL || ops->kvtophys == NULL) {
			local.failed_step = 12u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=12 fail=no_alloc_or_scm\n");
			goto teardown_fail;
		}
		uint32_t alloc_sz = (zinfo.mdt_size + 4095u) & ~4095u;
		uintptr_t meta_va = ops->alloc_mem(ops->ctx, alloc_sz);
		if (meta_va == 0u) {
			local.failed_step = 12u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=12 fail=alloc_zap_mdt\n");
			goto teardown_fail;
		}
		uint32_t hdr_sz = zinfo.mdt_size - zinfo.hash_size;
		memset((void *)meta_va, 0, alloc_sz);
		memcpy((void *)meta_va, zap, hdr_sz);
		memcpy((uint8_t *)meta_va + hdr_sz, zap + zinfo.hash_off, zinfo.hash_size);
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, meta_va, alloc_sz);
		}
		uint64_t meta_phys = ops->kvtophys(ops->ctx, meta_va);
		uint64_t answer = ~0ULL;
		int32_t scm_rc = ops->scm_call(ops->ctx,
		    VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_INIT_IMAGE,
		    VENICE_SCM_VALUE_AND_BUFFER, VENICE_ADRENO_ZAP_PAS_ID, meta_phys, 0ULL, &answer);
		local.zap_tz_init_ok = (scm_rc == 0 && answer == 0ULL);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=12 tz_pas_init pas=%u phys=0x%llx rc=%d ans=0x%llx ok=%u\n",
		    VENICE_ADRENO_ZAP_PAS_ID, (unsigned long long)meta_phys, scm_rc,
		    (unsigned long long)answer, local.zap_tz_init_ok ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
		if (local.zap_tz_init_ok) {
			/* Keep MDT page pinned: TrustZone protects it until PAS shutdown/teardown */
			stp->zap_loaded = true;
			stp->zap_meta_va = meta_va;
			stp->zap_meta_alloc_size = alloc_sz;
		} else {
			if (ops->free_mem != NULL) {
				ops->free_mem(ops->ctx, meta_va, alloc_sz);
			}
			local.failed_step = 12u;
			goto teardown_fail;
		}
		local.steps_completed = 12u;
	}
step12_done:
	if (max_step < 13u) {
		goto finish_or_keep;
	}

	/* Step 13: GMU SMMU CB1 page tables (kgsl-smmu@0x03da0000, SID 0x5) */
	if ((skip_mask & (1u << 13)) == 0u) {
		if (!venice_adreno_cx_ready(ops, gcc_va, gpucc_va, 13u, NULL, true)) {
			local.failed_step = 13u;
			goto teardown_fail;
		}
		if (stp->smmu_va == 0u) {
			stp->smmu_va = ops->map(ops->ctx, VENICE_SMMU_PHYS, VENICE_SMMU_SIZE, false);
		}
		if (stp->smmu_va == 0u) {
			local.failed_step = 13u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=13 fail=map_smmu\n");
			goto teardown_fail;
		}
		if (stp->smmu_page == 0u || stp->smmu_pages == 0u) {
			uint32_t idr1 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_IDR1);
			stp->smmu_page = ((idr1 >> 31) != 0u) ? 0x10000u : 0x1000u;
			stp->smmu_pages = 2u << ((idr1 >> 28) & 7u);
		}
		if ((uint64_t)(stp->smmu_pages + VENICE_SMMU_GMU_CTX + 1u) * (uint64_t)stp->smmu_page > VENICE_SMMU_SIZE) {
			local.failed_step = 13u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=13 fail=smmu_cb1_bounds\n");
			goto teardown_fail;
		}

		uint64_t fw_sz = 0ULL;
		const uint8_t *fw = ops->image_file != NULL
		    ? ops->image_file(ops->ctx, "fw", "gen81400_gmu.bin", &fw_sz) : NULL;
		if (fw == NULL || fw_sz < 16u) {
			local.failed_step = 13u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=13 fail=gmu_fw_missing(fw/gen81400_gmu.bin)\n");
			goto teardown_fail;
		}
		stp->gmu_fw = fw;
		stp->gmu_fw_size = fw_sz;

		for (uint64_t at = 0ULL; at + sizeof(struct venice_gmu_fw_block) <= fw_sz;) {
			struct venice_gmu_fw_block blk;
			memcpy(&blk, fw + at, sizeof(blk));
			at += sizeof(blk) + (uint64_t)blk.size;
			if (at > fw_sz) {
				local.failed_step = 13u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=13 fail=gmu_fw_truncated\n");
				goto teardown_fail;
			}
			if (blk.size == 0u) {
				if (blk.type == 2u) stp->gmu_core_ver = blk.value;
				else if (blk.type == 4u) stp->gmu_pwr_ver = blk.value;
				else if (blk.type == 6u) stp->gmu_hfi_ver = blk.value;
				continue;
			}
			/* Skip non-TCM/DDR metadata tags (type 2/3) from gen8_gmu_parse_fw */
			if (blk.type == 2u || blk.type == 3u) {
				continue;
			}
			if (!venice_gmu_in_tcm(blk.addr)) {
				/* Ensure non-TCM firmware payload range is mapped */
				bool covered = false;
				for (uint32_t i = 0u; i < stp->gmu_block_count; i++) {
					if (blk.addr >= stp->gmu_blocks[i].gmu_va &&
					    (uint64_t)blk.addr + blk.size <=
					    (uint64_t)stp->gmu_blocks[i].gmu_va + stp->gmu_blocks[i].size) {
						covered = true;
						break;
					}
				}
				if (!covered && !venice_gmu_alloc_and_map(ops, stp, blk.addr, blk.size, NULL)) {
					local.failed_step = 13u;
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=13 fail=map_ddr(0x%x+0x%x)\n", blk.addr, blk.size);
					venice_adreno_emit_line(ops, buf);
					goto teardown_fail;
				}
			}
		}
		/* Re-walk size==0 prealloc blocks (type 1=NEEDS, 7=NEEDS_KEPT) not yet covered */
		for (uint64_t at = 0ULL; at + sizeof(struct venice_gmu_fw_block) <= fw_sz;) {
			struct venice_gmu_fw_block blk;
			memcpy(&blk, fw + at, sizeof(blk));
			at += sizeof(blk) + (uint64_t)blk.size;
			if (blk.size != 0u || (blk.type != 1u && blk.type != 7u) || venice_gmu_in_tcm(blk.addr)) {
				continue;
			}
			bool covered = false;
			for (uint32_t i = 0u; i < stp->gmu_block_count; i++) {
				if (blk.addr >= stp->gmu_blocks[i].gmu_va &&
				    (uint64_t)blk.addr + blk.value <=
				    (uint64_t)stp->gmu_blocks[i].gmu_va + stp->gmu_blocks[i].size) {
					covered = true;
					break;
				}
			}
			if (!covered && !venice_gmu_alloc_and_map(ops, stp, blk.addr, blk.value, NULL)) {
				local.failed_step = 13u;
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=13 fail=prealloc(0x%x+0x%x)\n", blk.addr, blk.value);
				venice_adreno_emit_line(ops, buf);
				goto teardown_fail;
			}
		}
		if (!venice_gmu_alloc_and_map(ops, stp, VENICE_GMU_LOG_VA, VENICE_GMU_LOG_SIZE, &stp->log_block_idx) ||
		    !venice_gmu_alloc_and_map(ops, stp, VENICE_GMU_HFI_VA, VENICE_GMU_HFI_SIZE, &stp->hfi_block_idx) ||
		    !venice_gmu_alloc_and_map(ops, stp, VENICE_GMU_VRB_VA, VENICE_GMU_VRB_SIZE, &stp->vrb_block_idx) ||
		    !venice_gmu_alloc_and_map(ops, stp, VENICE_GMU_HWSCHED_CTX_VA, VENICE_GMU_HWSCHED_CTX_SIZE, &stp->ctx_block_idx) ||
		    !venice_gmu_alloc_and_map(ops, stp, VENICE_GMU_TRACE_VA, VENICE_GMU_TRACE_SIZE, &stp->trace_block_idx)) {
			local.failed_step = 13u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=13 fail=alloc_hfi_log_vrb\n");
			goto teardown_fail;
		}
		if ((stp->feature_flags & VENICE_ADRENO_F_HFI_PREAMBLE) != 0u &&
		    !venice_warmboot_alloc(ops, stp)) {
			local.failed_step = 13u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=13 fail=warmboot_alloc\n");
			goto teardown_fail;
		}
		/* gmu_core_hwsched_memory_init (0xa05f4) + gen8_hwsched_gmu_first_boot (0x5e7f8) */
		if (stp->vrb_block_idx < stp->gmu_block_count &&
		    stp->ctx_block_idx < stp->gmu_block_count &&
		    stp->trace_block_idx < stp->gmu_block_count) {
			uint32_t *vrb = (uint32_t *)stp->gmu_blocks[stp->vrb_block_idx].host_va;
			uint32_t *ctx = (uint32_t *)stp->gmu_blocks[stp->ctx_block_idx].host_va;
			uint8_t *trc = (uint8_t *)stp->gmu_blocks[stp->trace_block_idx].host_va;
			venice_init_gmu_trace_hdr(ctx, VENICE_GMU_HWSCHED_CTX_VA, VENICE_GMU_HWSCHED_CTX_SIZE);
			venice_init_gmu_trace_hdr((uint32_t *)(uintptr_t)(trc + 0x0000u), VENICE_GMU_TRACE_VA + 0x0000u, 0x4000u);
			venice_init_gmu_trace_hdr((uint32_t *)(uintptr_t)(trc + 0x4000u), VENICE_GMU_TRACE_VA + 0x4000u, 0x4000u);
			venice_init_gmu_trace_hdr((uint32_t *)(uintptr_t)(trc + 0x8000u), VENICE_GMU_TRACE_VA + 0x8000u, 0x4000u);
			vrb[0] = VENICE_GMU_VRB_SIZE / 4u;
			vrb[2] = VENICE_GMU_HWSCHED_CTX_VA;
			vrb[3] = 0x2000u;                    /* qcom,hw-fence-table-entries */
			vrb[4] = VENICE_GEN814_CL_NO_FT_TIMEOUT_MS;
			vrb[9] = VENICE_GMU_TRACE_VA + 0x8000u;
			vrb[10] = 0x00d3f000u >> 10;         /* 0x34fc: gen8_14_0+0xb0 >> 10 */
			vrb[11] = 0x4000u >> 10;             /* AQE context size, KiB */
			vrb[12] = (12u << 20) >> 10;         /* active GMEM, M261DB KGSL receipt 724, KiB */
			vrb[15] = VENICE_GMU_TRACE_VA;
			vrb[19] = 0x78000000u;               /* gen8_gmu_set_non_bufferable_carveout start */
			vrb[20] = 0x08000000u;               /* non-bufferable carveout size */
			vrb[23] = 0x003c0000u;               /* qcom,ipc-core size */
			vrb[24] = VENICE_GMU_TRACE_VA + 0x4000u; /* gen8_allocate_spel_trace_buf */
			vrb[26] = 5000u;                     /* VRB[0x1a] long_ib_timeout_ms (2000..8000 check @0x8d80) */
			if (ops->cache_flush != NULL) {
				ops->cache_flush(ops->ctx, (uintptr_t)vrb, VENICE_GMU_VRB_SIZE);
				ops->cache_flush(ops->ctx, (uintptr_t)ctx, VENICE_GMU_HWSCHED_CTX_SIZE);
				ops->cache_flush(ops->ctx, (uintptr_t)trc, VENICE_GMU_TRACE_SIZE);
			}
		}
		venice_try_kgsl_init_regs(ops, stp, &local, "step=13");
		stp->gmu_space_is_on = true;
		if (!venice_smmu_configure_cb(ops, stp, &stp->gmu_smmu, VENICE_SMMU_GMU_CTX,
		    VENICE_SMMU_GMU_MATCH, VENICE_SMMU_GMU_STREAM, VENICE_SMMU_GMU_MASK, 0u, "step=13")) {
			local.failed_step = 13u;
			goto teardown_fail;
		}
		local.gmu_smmu_configured = true;
		local.gmu_core_ver = stp->gmu_core_ver;
		local.gmu_ddr_blocks_mapped = stp->gmu_block_count;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=13 gmu_smmu cb=1 sid=%u blocks=%u tables=%u root=0x%llx core_ver=0x%x\n",
		    VENICE_SMMU_GMU_STREAM, stp->gmu_block_count, stp->gmu_smmu.table_count,
		    (unsigned long long)stp->gmu_smmu.tables[0].phys, stp->gmu_core_ver);
		venice_adreno_emit_line(ops, buf);
		local.steps_completed = 13u;
	}
	if (max_step < 14u) {
		goto finish_or_keep;
	}

	/* Step 14: gen81400_gmu.bin (0x50060022) load into ITCM/DTCM & DDR */
	if ((skip_mask & (1u << 14)) == 0u) {
		if (!venice_adreno_cx_ready(ops, gcc_va, gpucc_va, 14u, NULL, true) ||
		    !stp->gmu_space_is_on || stp->gmu_fw == NULL) {
			local.failed_step = 14u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=14 fail=precond\n");
			goto teardown_fail;
		}
		if (stp->gmu_va == 0u) {
			stp->gmu_va = ops->map(ops->ctx, VENICE_GMU_PHYS, VENICE_GMU_SIZE, false);
		}
		if (stp->gmu_va == 0u) {
			local.failed_step = 14u;
			goto teardown_fail;
		}
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_SYSRESET, 1u);

		uint32_t wrong = 0u, tcm_words = 0u;
		for (int pass = 0; pass < 2; pass++) {
			for (uint64_t at = 0ULL; at + sizeof(struct venice_gmu_fw_block) <= stp->gmu_fw_size;) {
				struct venice_gmu_fw_block blk;
				const uint8_t *payload = stp->gmu_fw + at + sizeof(blk);
				memcpy(&blk, stp->gmu_fw + at, sizeof(blk));
				at += sizeof(blk) + (uint64_t)blk.size;
				if (blk.size == 0u || blk.type == 2u || blk.type == 3u) {
					continue;
				}
				if (venice_gmu_in_tcm(blk.addr) &&
				    (uint64_t)blk.addr + blk.size <= UINT64_C(0x100000000) &&
				    venice_gmu_in_tcm(blk.addr + blk.size - 1u)) {
					uintptr_t tcm_base = venice_gmu_in_itcm(blk.addr)
					    ? (stp->gmu_va + VENICE_GMU_ITCM + (blk.addr - VENICE_GMU_ITCM_VA_START))
					    : (stp->gmu_va + VENICE_GMU_DTCM + (blk.addr - VENICE_GMU_DTCM_VA_START));
					for (uint32_t off = 0u; off + 4u <= blk.size; off += 4u) {
						uint32_t w = 0u;
						memcpy(&w, payload + off, 4u);
						if (pass == 0) {
							ops->wr32(ops->ctx, tcm_base + off, w);
							tcm_words++;
						} else if (ops->rd32(ops->ctx, tcm_base + off) != w) {
							wrong++;
						}
					}
					continue;
				}
				if (pass == 0) {
					bool copied = false;
					for (uint32_t i = 0u; i < stp->gmu_block_count; i++) {
						if (blk.addr >= stp->gmu_blocks[i].gmu_va &&
						    (uint64_t)blk.addr + blk.size <=
						    (uint64_t)stp->gmu_blocks[i].gmu_va + stp->gmu_blocks[i].size) {
							uintptr_t dst = stp->gmu_blocks[i].host_va +
							    (blk.addr - stp->gmu_blocks[i].gmu_va);
							memcpy((void *)dst, payload, blk.size);
							if (ops->cache_flush != NULL) {
								ops->cache_flush(ops->ctx, stp->gmu_blocks[i].host_va, stp->gmu_blocks[i].size);
							}
							copied = true;
							break;
						}
					}
					if (!copied) {
						local.failed_step = 14u;
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: step=14 fail=unbacked_block(0x%x+0x%x)\n", blk.addr, blk.size);
						venice_adreno_emit_line(ops, buf);
						goto teardown_fail;
					}
				}
			}
		}
		local.gmu_tcm_words_written = tcm_words;
		if (wrong != 0u) {
			local.failed_step = 14u;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=14 fail=tcm_verify_wrong(%u)\n", wrong);
			venice_adreno_emit_line(ops, buf);
			goto teardown_fail;
		}
		uint32_t dt_core = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM_VERSIONS_BASE);
		uint32_t dt_pwr = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM_VERSIONS_BASE + 8u);
		uint32_t dt_hfi = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM_VERSIONS_BASE + 16u);
		stp->gmu_fw_loaded = true;
		local.gmu_fw_loaded = true;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=14 fw_loaded words=%u core=0x%x (dtcm=0x%x pwr=0x%x hfi=0x%x)\n",
		    tcm_words, stp->gmu_core_ver, dt_core, dt_pwr, dt_hfi);
		venice_adreno_emit_line(ops, buf);
		local.steps_completed = 14u;
	}
	if (max_step < 15u) {
		goto finish_or_keep;
	}

	/* Step 15: Configure GMU registers & bring Cortex-M3 out of reset */
	if ((skip_mask & (1u << 15)) == 0u) {
		if (!venice_adreno_cx_ready(ops, gcc_va, gpucc_va, 15u, NULL, true) ||
		    !stp->gmu_space_is_on || !stp->gmu_fw_loaded || stp->hfi_block_idx >= stp->gmu_block_count) {
			local.failed_step = 15u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=15 fail=precond\n");
			goto teardown_fail;
		}
		if (stp->rscc_va == 0u) {
			stp->rscc_va = ops->map(ops->ctx, VENICE_RSCC_PHYS, VENICE_RSCC_SIZE, false);
		}
		if (stp->rscc_va == 0u) {
			local.failed_step = 15u;
			goto teardown_fail;
		}
		uint32_t sysreset = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_SYSRESET);
		if (sysreset != 1u) {
			local.failed_step = 15u;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=15 fail=not_in_reset(0x%x)\n", sysreset);
			venice_adreno_emit_line(ops, buf);
			goto teardown_fail;
		}

		/* msm_kgsl gen8_hwsched_hfi_init (0x61510..0x61558) stores
		 * only CMD/MSG/DBG IDs. The priority bits 10/10/40 belong
		 * to gen8_hfi_init (0x599ec..0x59a1c), the direct path. */
		const bool hwsched = (stp->feature_flags & VENICE_ADRENO_F_HWSCHED_CP) != 0u;
		static const uint8_t direct_prio[3] = { 10u, 10u, 40u };
		struct venice_hfi_table *htbl = (struct venice_hfi_table *)stp->gmu_blocks[stp->hfi_block_idx].host_va;
		uint32_t q_off = (uint32_t)(((sizeof(*htbl) + 15u) / 16u) * 16u);
		memset(htbl, 0, sizeof(*htbl));
		htbl->words = (uint32_t)(sizeof(*htbl) / 4u);
		htbl->first_queue = 6u;
		htbl->queue_words = (uint32_t)(sizeof(htbl->queue[0]) / 4u);
		htbl->queues = 3u;
		htbl->active_queues = 3u;
		for (uint32_t i = 0u; i < 3u; i++) {
			htbl->queue[i].start = VENICE_GMU_HFI_VA + q_off + (4u * VENICE_GMU_HFI_QUEUE_WORDS) * i;
			htbl->queue[i].type = hwsched ? i : (i | ((uint32_t)direct_prio[i] << 8));
			htbl->queue[i].words = VENICE_GMU_HFI_QUEUE_WORDS;
			htbl->queue[i].status = 1u;
		}
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, (uintptr_t)htbl, VENICE_GMU_HFI_SIZE);
		}

		if (ops->cdc_flush_ms != 0u) {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=15 hfi_qtypes=0x%x/0x%x/0x%x hwsched=%u\n",
			    htbl->queue[0].type, htbl->queue[1].type, htbl->queue[2].type, hwsched ? 1u : 0u);
			venice_adreno_emit_line(ops, buf);
		}

		/* gen8_rscc_wakeup_sequence: remember whether RSCC started asleep so teardown preserves stock AWAKE */
		uint32_t rsc_st0 = ops->rd32(ops->ctx, stp->rscc_va + VENICE_RSCC_RSC_STATUS0_DRV0);
		stp->rsc_was_asleep = ((rsc_st0 & VENICE_RSCC_GEN8_ASLEEP) != 0u);
		if (stp->rsc_was_asleep) {
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_RSCC_CONTROL_REQ, 2u);
			(void)venice_adreno_wait_bits(ops, stp->gmu_va + VENICE_GMU_RSCC_CONTROL_ACK, 2u, 2u, 1000u, 100u);
			(void)venice_adreno_wait_bits(ops, stp->rscc_va + VENICE_RSCC_SEQ_BUSY_DRV0, ~0u, 0u, 1000u, 100u);
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_RSCC_CONTROL_REQ, 0u);
			stp->rsc_awake = true;
		} else {
			stp->rsc_awake = false;
		}

		venice_try_kgsl_init_regs(ops, stp, &local, "step=15");
		if ((stp->feature_flags & VENICE_ADRENO_F_GBIF) != 0u) {
			if (stp->gpu_va == 0u) {
				stp->gpu_va = ops->map(ops->ctx, VENICE_GPU_PHYS, VENICE_GPU_SIZE, false);
			}
			if (stp->gpu_va == 0u) {
				local.failed_step = 15u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=15 fail=map_gpu\n");
				goto teardown_fail;
			}
		}
		if (stp->cx_misc_va == 0u) {
			stp->cx_misc_va = ops->map(ops->ctx, VENICE_CX_MISC_PHYS, VENICE_CX_MISC_SIZE, false);
		}
		if (stp->cx_misc_va != 0u) {
			/* gen8_cx_timer_init (0x4ced8): sync 64-bit 19.2 MHz CNTVCT before CM3 reset release */
			venice_sync_cx_cntvct(ops, stp);
		}
		/* gen8_gmu_register_config verified from msm_kgsl.ko (0x54b7c + adreno_gpu_core_gen8_14_0) */
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_RPMH_POWER_STATE, 0xfu);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CX_FALNEXT_INTF, 1u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CX_FAL_INTF, 1u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_FW_INIT_RESULT, 0u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_BOOT_CONFIG, 2u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_HFI_QTBL_ADDR, VENICE_GMU_HFI_VA);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_HFI_QTBL_INFO, 1u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_AHB_FENCE_RANGE_0, 0x80c808c0u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_CFG, 0x4052u);
		if ((stp->feature_flags & VENICE_ADRENO_F_GBIF) != 0u) {
			/* gen8_14_0 reg table (.rodata+0x9378) + 0x3c45 (default 8 per gen8_gmu_register_config; 0 when adreno_gbif_unhalt=2) */
			uint32_t pre_ha = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT_ACK);
			uint32_t pre_4a = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_REINIT_ACK);
			uint32_t s15_halt = ((stp->feature_flags & VENICE_ADRENO_F_GBIF_NO8_S15) != 0u) ? 0u : 0x00000008u;
			ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_QSB_SIDE0, 0x00071e20u);
			ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_QSB_SIDE1, 0x00071e20u);
			ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_QSB_SIDE2, 0x00071e20u);
			ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_QSB_SIDE3, 0x00071e20u);
			ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_CX_CONFIG, 0x20023020u);
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_CFG_EXTRA, 0x00000033u);
			ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT, s15_halt);
			uint32_t post_h = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT);
			uint32_t post_ha = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT_ACK);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=15 gbif pre_ha=0x%x h=0x%x ha=0x%x pre_4a=0x%x\n",
			    pre_ha, post_h, post_ha, pre_4a);
			venice_adreno_emit_line(ops, buf);
		}
		if (stp->vrb_block_idx < stp->gmu_block_count) {
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GENERAL_11, VENICE_GMU_VRB_VA);
		}
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GENERAL_9, 0u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GENERAL_10, VENICE_ADRENO_CHIP_ID << 8);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GENERAL_8,
		    (VENICE_GMU_LOG_VA & 0xfffff000u) | ((VENICE_GMU_LOG_SIZE / 4096u) - 1u));
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_SYS_BUS_CONFIG, 1u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_ICACHE_CONFIG, 1u);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_DCACHE_CONFIG, 1u);
		if ((stp->feature_flags & VENICE_ADRENO_F_GBIF) != 0u) {
			uint32_t g8 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_FEATURE_REG);
			ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_FEATURE_REG, (g8 & 0x000000ffu) | 0x19171300u);
		}
		/* gen8_gmu_irq_enable (0x541c0): clear & unmask GMU2HOST + AO_HOST interrupts */
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GMU2HOST_INTR_CLR, 0xffffffffu);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_HOST_INTR_CLR, 0xffffffffu);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GMU2HOST_INTR_MASK, VENICE_GMU_GMU2HOST_INTR_MASK_INIT);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_HOST_INTR_MASK, VENICE_GMU_AO_HOST_INTR_MASK_INIT);

		/* Release CM3 out of reset & poll CM3_FW_INIT_RESULT */
		stp->gmu_runs = true;
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_SYSRESET, 0u);
		uint32_t res = 0u;
		for (uint32_t i = 0u; i < 5000u; i++) {
			res = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_FW_INIT_RESULT);
			if ((res & VENICE_GMU_STARTED_MASK) == VENICE_GMU_STARTED_VAL ||
			    res == 0xbabefaceu ||
			    (res & VENICE_GMU_FAILED_MASK) == VENICE_GMU_FAILED_VAL) {
				break;
			}
			venice_adreno_wait_us(ops, 100u);
		}
		local.gmu_fw_init_result = res;
		local.gmu_started_out_of_reset =
		    ((res & VENICE_GMU_STARTED_MASK) == VENICE_GMU_STARTED_VAL || res == 0xbabefaceu);

		uintptr_t cb1 = (uintptr_t)(stp->smmu_pages + VENICE_SMMU_GMU_CTX) * (uintptr_t)stp->smmu_page;
		uint32_t cb1_fsr = ops->rd32(ops->ctx, stp->smmu_va + cb1 + VENICE_SMMU_CB_FSR);
		uint32_t cb1_flt = ((cb1_fsr & VENICE_SMMU_FSR_FAULT_MASK) != 0u) ? 1u : 0u;
		uint32_t sgfsr = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SGFSR);
		uint32_t intr_info = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO);
		uint32_t busy = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS);

		if (cb1_flt != 0u) {
			uint32_t cb1_far_lo = ops->rd32(ops->ctx, stp->smmu_va + cb1 + VENICE_SMMU_CB_FAR);
			uint32_t cb1_far_hi = ops->rd32(ops->ctx, stp->smmu_va + cb1 + VENICE_SMMU_CB_FAR + 4u);
			uint32_t cb1_fsynr0 = ops->rd32(ops->ctx, stp->smmu_va + cb1 + VENICE_SMMU_CB_FSYNR0);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=15 fw_init=0x%x ok=%u gmu2host=0x%x cx_busy=0x%x cb1_fsr=0x%x cb1_flt=1 cb1_far=0x%x:%08x cb1_fsynr0=0x%x sgfsr=0x%x\n",
			    res, local.gmu_started_out_of_reset ? 1u : 0u, intr_info, busy,
			    cb1_fsr, cb1_far_hi, cb1_far_lo, cb1_fsynr0, sgfsr);
		} else {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=15 fw_init=0x%x ok=%u gmu2host=0x%x cx_busy=0x%x cb1_fsr=0x%x cb1_flt=0 sgfsr=0x%x\n",
			    res, local.gmu_started_out_of_reset ? 1u : 0u, intr_info, busy,
			    cb1_fsr, sgfsr);
		}
		venice_adreno_emit_line(ops, buf);
		if (!local.gmu_started_out_of_reset) {
			uint32_t boot_cfg = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_BOOT_CONFIG);
			uint32_t dtcm_boot = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + VENICE_GMU_DTCM_BOOT_STATUS_OFF);
			uint32_t dtcm_cnt = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + VENICE_GMU_DTCM_BOOT_CNT_OFF);
			uint32_t sys_bus = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_SYS_BUS_CONFIG);
			uint32_t gbif_cx = stp->gpu_va != 0u ? ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_CX_CONFIG) : 0u;
			uint32_t ao_intr = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_HOST_INTR_STATUS);
			uint32_t fence_st = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AHB_FENCE_STATUS);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=15 diag boot_cfg=0x%x dtcm_boot=0x%x dtcm_cnt=0x%x sys_bus=0x%x gbif_cx=0x%x ao_intr=0x%x fence_st=0x%x\n",
			    boot_cfg, dtcm_boot, dtcm_cnt, sys_bus, gbif_cx, ao_intr, fence_st);
			venice_adreno_emit_line(ops, buf);
			local.failed_step = 15u;
			goto teardown_fail;
		}
		/* gen8_hwsched_spel_handshake (0x5edd0): write 1 to spel_gfx+0x280, poll +0x284==1 */
		if (stp->spel_va == 0u && ops->map != NULL) {
			stp->spel_va = ops->map(ops->ctx, VENICE_SPEL_PHYS, VENICE_SPEL_SIZE, false);
		}
		if (stp->spel_va != 0u) {
			ops->wr32(ops->ctx, stp->spel_va + VENICE_SPEL_HANDSHAKE_REQ, 1u);
			bool spel_ok = venice_adreno_wait_bits(ops, stp->spel_va + VENICE_SPEL_HANDSHAKE_ACK,
			    ~0u, 1u, 1000u, 10u);
			uint32_t spel_val = ops->rd32(ops->ctx, stp->spel_va + VENICE_SPEL_HANDSHAKE_ACK);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=15 spel ok=%u val=0x%x\n",
			    spel_ok ? 1u : 0u, spel_val);
			venice_adreno_emit_line(ops, buf);
		}
		local.steps_completed = 15u;
	}
	if (max_step < 16u) {
		goto finish_or_keep;
	}

	/* Step 16: GMU HFI handshake & GX 3D rail/clock power-up */
	if ((skip_mask & (1u << 16)) == 0u) {
		if (!venice_adreno_cx_ready(ops, gcc_va, gpucc_va, 16u, NULL, true) ||
		    !stp->gmu_runs || stp->hfi_block_idx >= stp->gmu_block_count) {
			local.failed_step = 16u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 fail=precond\n");
			goto teardown_fail;
		}
		if (stp->gpu_va == 0u) {
			stp->gpu_va = ops->map(ops->ctx, VENICE_GPU_PHYS, VENICE_GPU_SIZE, false);
		}
		if (stp->cx_misc_va == 0u) {
			stp->cx_misc_va = ops->map(ops->ctx, VENICE_CX_MISC_PHYS, VENICE_CX_MISC_SIZE, false);
		}
		if (stp->gpu_va == 0u || stp->cx_misc_va == 0u) {
			local.failed_step = 16u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 fail=map_gx\n");
			goto teardown_fail;
		}

		/* gen8_gmu_hfi_start: write 1 to HFI_CTRL_INIT (0x1f986), poll HFI_CTRL_STATUS (0x1f980) bit 0 */
		venice_sync_cx_cntvct(ops, stp);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_HFI_CTRL_INIT, 1u);
		if (!venice_adreno_wait_bits(ops, stp->gmu_va + VENICE_GMU_HFI_CTRL_STATUS, 1u, 1u, 1000u, 100u)) {
			local.failed_step = 16u;
			stp->hfi_broken = true;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=16 fail=hfi_ctrl_timeout(0x%x)\n",
			    ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_HFI_CTRL_STATUS));
			venice_adreno_emit_line(ops, buf);
			venice_dump_gmu_diag(ops, stp, "step=16");
			goto teardown_fail;
		}
		stp->hfi_started = true;
		local.hfi_started = true;
		local.hfi_ver = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_HFI_VERSION_INFO);

		/*
		 * Lookup gfx.lvl / gmxc.lvl / cx.lvl / mx.lvl / gbx.lvl from cmd-db per msm_kgsl.ko:
		 * - setup_gx_arc_votes (0x6c84c) packs 3 words per GX vote:
		 *     word0 = (gfx_vlvl << 16) | (gmxc_for_gfx_idx << 8) | gfx_idx
		 *     word1 = 0xfc0fc000u | ((gbx_for_gfx_idx & 0x3f) << 20) | ((mx_for_gx_idx & 0x3f) << 8) | cx_for_gx_idx
		 *     word2 = gpu_freq_khz (222000 for qcom,gpu-pwrlevel@22: qcom,level=0x34=52, qcom,cx-level=-1)
		 * - gen8_build_rpmh_tables (0x6c344) packs 2 words per CX vote (qcom,gmu-freq-table[0]=788 MHz, vlvl=0x40=64):
		 *     word0 = (cx_vlvl << 16) | (mx_for_cx_idx << 8) | cx_idx
		 *     word1 = 788000u
		 */
		static const uint32_t ddr_bw[12] = {
			0u, 2136718u, 5285156u, 6074218u, 6671875u, 8171875u,
			10687500u, 12449218u, 14398437u, 16500000u, 18671875u, 20832031u,
		};
		static const struct {
			uint32_t khz;
			uint16_t vlvl;
		} cx_opps[4] = {
			{ 788000u,  64u },
			{ 825000u, 192u },
			{ 880000u, 384u },
			{ 917000u, 416u },
		};
		uint16_t gfx_lvls[VENICE_RAIL_MAX] = {0}, gmxc_lvls[VENICE_RAIL_MAX] = {0};
		uint16_t cx_lvls[VENICE_RAIL_MAX] = {0}, mx_lvls[VENICE_RAIL_MAX] = {0}, gbx_lvls[VENICE_RAIL_MAX] = {0};
		unsigned gfx_cnt = 0u, gmxc_cnt = 0u, cx_cnt = 0u, mx_cnt = 0u, gbx_cnt = 0u;
		uintptr_t cmddb_va = 0u;
		if (ops->cmd_db_levels != NULL || ops->cmd_db_bcm != NULL) {
			cmddb_va = ops->map(ops->ctx, VENICE_CMD_DB_PHYS, VENICE_CMD_DB_SIZE, true);
		}
		if (ops->cmd_db_levels != NULL && cmddb_va != 0u) {
			(void)ops->cmd_db_levels(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
			    "gfx.lvl", gfx_lvls, VENICE_RAIL_MAX, &gfx_cnt);
			(void)ops->cmd_db_levels(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
			    "gmxc.lvl", gmxc_lvls, VENICE_RAIL_MAX, &gmxc_cnt);
			(void)ops->cmd_db_levels(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
			    "cx.lvl", cx_lvls, VENICE_RAIL_MAX, &cx_cnt);
			(void)ops->cmd_db_levels(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
			    "mx.lvl", mx_lvls, VENICE_RAIL_MAX, &mx_cnt);
			(void)ops->cmd_db_levels(ops->ctx, cmddb_va, VENICE_CMD_DB_SIZE,
			    "gbx.lvl", gbx_lvls, VENICE_RAIL_MAX, &gbx_cnt);
		}

		venice_log_rail(ops, "gfx", gfx_lvls, gfx_cnt);
		venice_log_rail(ops, "gmxc", gmxc_lvls, gmxc_cnt);
		venice_log_rail(ops, "cx", cx_lvls, cx_cnt);
		venice_log_rail(ops, "mx", mx_lvls, mx_cnt);
		venice_log_rail(ops, "gbx", gbx_lvls, gbx_cnt);
		/* 1. HFI_MSG_PERF_TABLE (15): OFF + 26 DTS GX votes, OFF + 4 DTS CX votes (98 dwords) */
		uint32_t perf_tbl[98] = {0};
		perf_tbl[1] = 0u;
		perf_tbl[2] = 1u;
		perf_tbl[3] = 27u; /* OFF + 26 OPPs */
		perf_tbl[4] = 3u;
		perf_tbl[5] = 0u;
		perf_tbl[6] = 0xffffffffu;
		perf_tbl[7] = 0u;
		for (unsigned opp = 0u; opp < 26u; opp++) {
			uint32_t want_vlvl = venice_sm8950_opps[opp].vlvl;
			uint32_t g_idx = 1u, g_vlvl = want_vlvl;
			if (gfx_cnt > 1u) {
				g_idx = gfx_cnt - 1u;
				g_vlvl = gfx_lvls[g_idx];
				for (unsigned i = 1u; i < gfx_cnt && i < VENICE_RAIL_MAX; i++) {
					if (gfx_lvls[i] >= want_vlvl) {
						g_idx = i;
						g_vlvl = gfx_lvls[i];
						break;
					}
				}
			}
			uint32_t gm_idx = 1u;
			if (gmxc_cnt > 1u) {
				gm_idx = gmxc_cnt - 1u;
				for (unsigned i = 1u; i < gmxc_cnt && i < VENICE_RAIL_MAX; i++) {
					if (gmxc_lvls[i] >= g_vlvl) {
						gm_idx = i;
						break;
					}
				}
			}
			uint32_t mx_g_idx = 1u;
			if (mx_cnt > 1u) {
				mx_g_idx = mx_cnt - 1u;
				for (unsigned i = 1u; i < mx_cnt && i < VENICE_RAIL_MAX; i++) {
					if (mx_lvls[i] >= g_vlvl) {
						mx_g_idx = i;
						break;
					}
				}
			}
			uint32_t gbx_g_idx = 0u;
			if (gbx_cnt > 0u) {
				gbx_g_idx = gbx_cnt - 1u;
				for (unsigned i = 0u; i < gbx_cnt && i < VENICE_RAIL_MAX; i++) {
					if (gbx_lvls[i] >= g_vlvl) {
						gbx_g_idx = i;
						break;
					}
				}
			}
			size_t off = 5u + ((size_t)(opp + 1u) * 3u);
			perf_tbl[off + 0u] = ((g_vlvl & 0xffffu) << 16) | ((gm_idx & 0xffu) << 8) | (g_idx & 0xffu);
			perf_tbl[off + 1u] = 0xfc0fc000u | ((gbx_g_idx & 0x3fu) << 20) | ((mx_g_idx & 0x3fu) << 8) | 0xffu;
			perf_tbl[off + 2u] = venice_sm8950_opps[opp].freq_khz;
		}
		perf_tbl[86] = 5u; /* OFF + 4 GMU CX OPPs */
		perf_tbl[87] = 2u;
		perf_tbl[88] = 0u;
		perf_tbl[89] = 0u;
		for (unsigned c = 0u; c < 4u; c++) {
			uint32_t want_cx = cx_opps[c].vlvl;
			uint32_t c_idx = 1u, c_vlvl = want_cx;
			if (cx_cnt > 1u) {
				c_idx = cx_cnt - 1u;
				c_vlvl = cx_lvls[c_idx];
				for (unsigned i = 1u; i < cx_cnt && i < VENICE_RAIL_MAX; i++) {
					if (cx_lvls[i] >= want_cx) {
						c_idx = i;
						c_vlvl = cx_lvls[i];
						break;
					}
				}
			}
			uint32_t mx_c_idx = 1u;
			if (mx_cnt > 1u) {
				mx_c_idx = mx_cnt - 1u;
				for (unsigned i = 1u; i < mx_cnt && i < VENICE_RAIL_MAX; i++) {
					if (mx_lvls[i] >= c_vlvl) {
						mx_c_idx = i;
						break;
					}
				}
			}
			size_t coff = 90u + ((size_t)c * 2u);
			perf_tbl[coff + 0u] = ((c_vlvl & 0xffffu) << 16) | ((mx_c_idx & 0xffu) << 8) | (c_idx & 0xffu);
			perf_tbl[coff + 1u] = cx_opps[c].khz;
		}
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=16 perf opps=26 gx4=[0x%x 0x%x %u] cx1=[0x%x %u] gx26=[0x%x %u]\n",
		    perf_tbl[17], perf_tbl[18], perf_tbl[19], perf_tbl[90], perf_tbl[91], perf_tbl[83], perf_tbl[85]);
		venice_adreno_emit_line(ops, buf);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=16 votes opp1=[0x%x 0x%x] opp2=[0x%x 0x%x] opp8=[0x%x 0x%x] opp20=[0x%x 0x%x] opp26=[0x%x 0x%x]\n",
		    perf_tbl[8], perf_tbl[9], perf_tbl[11], perf_tbl[12], perf_tbl[29], perf_tbl[30],
		    perf_tbl[65], perf_tbl[66], perf_tbl[83], perf_tbl[84]);
		venice_adreno_emit_line(ops, buf);

		/* Build matching GMU DCVS perf table (106 dwords: 11 hdr + 27*3 GPU entries + 2 DDR hdr + 12 DDR levels) */
		uint32_t dcvs_tbl[106] = {0};
		dcvs_tbl[2] = 7u;  dcvs_tbl[3] = 1u;  dcvs_tbl[4] = 4u;  dcvs_tbl[5] = 27u;
		/* gen8_hfi_send_gmu_dcvs_req (0x633cc..0x633dc):
		 * 26 DT levels - initial level 22 = GMU index 4 (222 MHz).
		 * GMU index 0 is OFF. Word 7 (bus width) stays unchanged. */
		dcvs_tbl[6] = venice_resolve_init_opp(ops);
		dcvs_tbl[7] = 1u;  dcvs_tbl[8] = 4u;  dcvs_tbl[9] = 27u;
		dcvs_tbl[10] = 3u;
		for (unsigned opp = 0u; opp < 26u; opp++) {
			size_t doff = 14u + ((size_t)opp * 3u);
			dcvs_tbl[doff + 0u] = venice_sm8950_opps[opp].bus_freq;
			dcvs_tbl[doff + 1u] = venice_sm8950_opps[opp].bus_min;
			dcvs_tbl[doff + 2u] = venice_sm8950_opps[opp].bus_max;
		}
		dcvs_tbl[92] = 1u;
		dcvs_tbl[93] = 12u;
		for (unsigned b = 0u; b < 12u; b++) {
			dcvs_tbl[94u + b] = ddr_bw[b];
		}

		/* 2. HFI_MSG_BW_TABLE (3): SM8950 gen8 0x280-byte (160 dword) BW table with SH0/MC0/ACV + CN0 */
		uint32_t bw_tbl[160];
		uint32_t bw_wait_mask = 0u;
		venice_build_sm8950_bw_table(ops, cmddb_va, bw_tbl, &bw_wait_mask);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=16 bw SH0=0x%x MC0=0x%x ACV=0x%x CN0=0x%x wait=0x%x\n",
		    bw_tbl[24], bw_tbl[25], bw_tbl[26], bw_tbl[6], bw_wait_mask);
		venice_adreno_emit_line(ops, buf);

		/* 3..5. GMU DCVS tables, feature_ctrl, CORE_FW_START, START, and default votes */
		uint32_t gx_vote[4] = { 0u, 4u, 1u, 1u }; /* v31 default parity */
		if ((stp->feature_flags & VENICE_ADRENO_F_MSG30_V2) != 0u) {
			/* v32 opt-in: gen8_gmu_dcvs_set (0x58a94) / gen8_hwsched_dcvs_set (0x5f134): {hdr, 1, opp=4, bus=0xffff0001} */
			gx_vote[1] = 1u;
			gx_vote[2] = VENICE_HFI_INIT_OPP_LEVEL;
			gx_vote[3] = VENICE_HFI_INIT_BUS_VOTE;
		}
		if (!venice_step16_hfi_boot(ops, stp, &local, perf_tbl, 98u, dcvs_tbl, 106u, bw_tbl)) {
			goto teardown_fail;
		}
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=16 pre_oob msgs=%u acks=%u mem_allocs=%u intr=0x%x busy=0x%x gfx_vote=0x%x\n",
		    local.hfi_msgs_sent, local.hfi_acks_recv, stp->hfi_mem_alloc_count,
		    ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO),
		    ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS),
		    ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_RPMH_GFX_VOTE));
		venice_adreno_emit_line(ops, buf);
		ops->wr32(ops->ctx, stp->gmu_va + VENICE_GMU_GMU2HOST_INTR_MASK, VENICE_GMU_GMU2HOST_INTR_MASK_START);

		/* Assert OOB_BOOT_SLUMBER (oob=0) after gen8_hwsched_hfi_start per gen8_hwsched_gpu_boot (0x5e254) */
		if (ops->mmu_first && max_step >= 17u) {
			/* gen8_hwsched_gpu_boot 0x5e244..0x5e254 starts the MMU
			 * after HFI has assigned rings, before requesting OOB. */
			const char *reason = venice_pre_oob_mmu_gate(ops, stp);
			if (reason != NULL || !venice_step17_prepare_cb0(ops, stp, hfi_ring, cp_page)) {
				local.failed_step = 17u;
				(void)snprintf(buf, sizeof(buf), "VENICE-ADRENO: step=17 fail=pre_oob_cb0 reason=%s\n",
				    reason != NULL ? reason : "prepare");
				venice_adreno_emit_line(ops, buf);
				goto teardown_fail;
			}
			venice_cp_posted_write_sync();
			local.core_cb0_configured = true;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 pre_oob_cb0=1\n");
		}
		stp->oob_requested = true;
		if (!venice_gmu_oob_set(ops, stp, 0u, true)) {
			local.failed_step = 16u;
			stp->hfi_broken = true;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 fail=oob_slumber_timeout\n");
			venice_dump_gmu_diag(ops, stp, "step=16");
			goto teardown_fail;
		}
		stp->oob_gx_held = true;
		for (uint32_t i = 0u; i < 500u && !venice_gx_is_on(ops, stp); i++) {
			venice_adreno_wait_us(ops, 100u);
		}
		local.gx_powered_on = venice_gx_is_on(ops, stp);
		stp->gx_on = local.gx_powered_on;
		local.gx_gdscr = (local.gx_powered_on && stp->gx_clkctl_va != 0u)
		    ? ops->rd32(ops->ctx, stp->gx_clkctl_va + VENICE_GX_CLKCTL_GDSCR_OFF) : 0u;
		local.cx_misc_gx = ops->rd32(ops->ctx, stp->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=16 post_oob gx_on=%u gx_gdscr=0x%x cx_misc=0x%x\n",
		    local.gx_powered_on ? 1u : 0u, local.gx_gdscr, local.cx_misc_gx);
		venice_adreno_emit_line(ops, buf);

		if (local.gx_powered_on && (stp->feature_flags & VENICE_ADRENO_F_MSG30_SKIP) != 0u) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 gx_vote skipped=1\n");
		} else if (local.gx_powered_on && ops->late_vote) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 gx_vote deferred=1\n");
		} else if (local.gx_powered_on) {
			/* gen8_boot calls gen8_gmu_dcvs_set / gen8_hwsched_dcvs_set (HFI_MSG_GX_BW_PERF_VOTE=30) after gen8_gpu_boot */
			uint32_t ack_err = 0u;
			local.hfi_msgs_sent++;
			bool vote_ok = venice_hfi_send_and_ack(ops, stp, VENICE_HFI_MSG_GX_BW_PERF_VOTE, gx_vote, 4u, &ack_err);
			local.dcvs_ack = vote_ok;
			if (vote_ok) {
				local.hfi_acks_recv++;
			}
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=16 gx_vote opp=%u bus=0x%x ok=%u err=0x%x\n",
			    gx_vote[2], gx_vote[3], vote_ok ? 1u : 0u, ack_err);
			venice_adreno_emit_line(ops, buf);
			if (!vote_ok) {
				if (stp->gmu_va != 0u) {
					uint32_t intr_m = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO);
					uint32_t gvote_m = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_RPMH_GFX_VOTE);
					uint32_t dcvs_bc = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0xbcu);
					uint32_t dcvs_c4 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0xc4u);
					uint32_t dcvs_c8 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0xc8u);
					uint32_t dcvs_f4 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0xf4u);
					uint32_t dcvs_fc = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0xfcu);
					uint32_t dcvs_100 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0x100u);
					uint32_t dcvs_104 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0x104u);
					uint32_t dcvs_5d2c = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0x1d2cu);
					uint32_t dcvs_5d34 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_DTCM + 0x1d34u);
					uint32_t g7dfa0 = ops->rd32(ops->ctx, stp->gmu_va + (0x03d7dfa0u - VENICE_GMU_PHYS));
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=16 msg30_dcvs intr=0x%x gfx_vote=0x%x f_bc=0x%x c4=0x%x c8=0x%x s_f4=0x%x inflight_fc=0x%x d100=0x%x d104=0x%x w5d2c=0x%x w5d34=0x%x g7dfa0=0x%x\n",
					    intr_m, gvote_m, dcvs_bc, dcvs_c4, dcvs_c8, dcvs_f4, dcvs_fc,
					    dcvs_100, dcvs_104, dcvs_5d2c, dcvs_5d34, g7dfa0);
					venice_adreno_emit_line(ops, buf);
				}
				venice_dump_gmu_diag(ops, stp, "msg30");
			}
			local.gx_powered_on = venice_gx_is_on(ops, stp);
			stp->gx_on = local.gx_powered_on;
			if (local.gx_powered_on && stp->gx_clkctl_va != 0u) {
				local.gx_gdscr = ops->rd32(ops->ctx, stp->gx_clkctl_va + VENICE_GX_CLKCTL_GDSCR_OFF);
			}
			local.cx_misc_gx = ops->rd32(ops->ctx, stp->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF);
		}

		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=16 hfi_ver=0x%x msgs=%u acks=%u gx_on=%u gx_gdscr=0x%x cx_misc_gx=0x%x\n",
		    local.hfi_ver, local.hfi_msgs_sent, local.hfi_acks_recv,
		    local.gx_powered_on ? 1u : 0u, local.gx_gdscr, local.cx_misc_gx);
		venice_adreno_emit_line(ops, buf);
		if (ops->cdc_flush_ms != 0u) {
			uint32_t ms = (ops->cdc_flush_ms > 500u) ? 500u : ops->cdc_flush_ms;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=16 post_msg30\n");
			venice_adreno_wait_us(ops, ms * 1000u);
		}
		if (!local.gx_powered_on) {
			local.failed_step = 16u;
			venice_dump_gmu_diag(ops, stp, "step=16");
			goto teardown_fail;
		}
		local.steps_completed = 16u;
	}
	if (max_step < 17u) {
		goto finish_or_keep;
	}

	/* Step 17: 3D Context Bank CB0 + CP gen81100_sqe.fw / gen81100_aqe.fw microcode load */
	if ((skip_mask & (1u << 17)) == 0u) {
		if (!stp->gx_on || !venice_gpu_reg_ready(ops, stp) || stp->smmu_va == 0u) {
			local.failed_step = 17u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=precond\n");
			goto teardown_fail;
		}
		if (!local.core_cb0_configured && !venice_step17_prepare_cb0(ops, stp, hfi_ring, cp_page)) {
			local.failed_step = 17u;
			goto teardown_fail;
		}
		local.core_cb0_configured = true;
		{
			uintptr_t cb0_p = (uintptr_t)(stp->smmu_pages + VENICE_SMMU_CORE_CTX) * (uintptr_t)stp->smmu_page;
			uint32_t p_fsr = ops->rd32(ops->ctx, stp->smmu_va + cb0_p + VENICE_SMMU_CB_FSR);
			uint32_t p_far_lo = ops->rd32(ops->ctx, stp->smmu_va + cb0_p + VENICE_SMMU_CB_FAR);
			uint32_t p_far_hi = ops->rd32(ops->ctx, stp->smmu_va + cb0_p + VENICE_SMMU_CB_FAR + 4u);
			uint32_t p_fsynr0 = ops->rd32(ops->ctx, stp->smmu_va + cb0_p + VENICE_SMMU_CB_FSYNR0);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=17 cb0_post fsr=0x%x far=0x%x:%08x fsynr0=0x%x\n",
			    p_fsr, p_far_hi, p_far_lo, p_fsynr0);
			venice_adreno_emit_line(ops, buf);
		}
		if (stp->gpu_va != 0u) {
			uint32_t pre_h = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT);
			uint32_t pre_ha = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT_ACK);
			if ((stp->feature_flags & (VENICE_ADRENO_F_GBIF_REINIT_S17 | VENICE_ADRENO_F_GBIF_PULSE_S17)) != 0u) {
				bool do_clr = (stp->feature_flags & VENICE_ADRENO_F_GBIF_PULSE_S17) != 0u;
				ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_REINIT, 1u);
				ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_REINIT_ACK, 0u);
				bool reinit_ok = venice_adreno_wait_bits(ops,
				    stp->gpu_va + VENICE_GPU_GBIF_REINIT_ACK, 1u, 1u, 1000u, 100u);
				uint32_t ack4a = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_REINIT_ACK);
				if (do_clr) {
					ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_REINIT, 0u);
				}
				ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT, 0u);
				uint32_t post_h = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT);
				uint32_t post_ha = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT_ACK);
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=17 gbif_unhalt mode=%u reinit_ok=%u ack4a=0x%x pre=0x%x:0x%x post=0x%x:0x%x\n",
				    do_clr ? 4u : 3u, reinit_ok ? 1u : 0u, ack4a, pre_h, pre_ha, post_h, post_ha);
				venice_adreno_emit_line(ops, buf);
			} else if ((stp->feature_flags & (VENICE_ADRENO_F_GBIF_UNHALT_S17 | VENICE_ADRENO_F_GBIF_NO8_S15)) != 0u) {
				uint32_t mode = ((stp->feature_flags & VENICE_ADRENO_F_GBIF_NO8_S15) != 0u) ? 2u : 1u;
				ops->wr32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT, 0u);
				uint32_t post_h = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT);
				uint32_t post_ha = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_GBIF_HALT_ACK);
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=17 gbif_unhalt mode=%u pre=0x%x:0x%x post=0x%x:0x%x\n",
				    mode, pre_h, pre_ha, post_h, post_ha);
				venice_adreno_emit_line(ops, buf);
			} else {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=17 gbif_pre h=0x%x ha=0x%x\n",
				    pre_h, pre_ha);
				venice_adreno_emit_line(ops, buf);
			}
		}

		if (!venice_gpu_reg_ready(ops, stp)) {
			local.failed_step = 17u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=gx_down_before_regs\n");
			goto teardown_fail;
		}

		/* Baseline Gen8 RBBM / UCHE / CP register setup from msm_kgsl.ko gen8_start & gen8_hwsched_init_ucode_regs */
		const bool ucode_after = cp_page || (stp->feature_flags & VENICE_ADRENO_F_UCODE_AFTER) != 0u;
		/* v93: read slice_info before gen8_start so venice_aperture_host_all() matches SM8950 mask=0x7 (0x0). */
		venice_v87_read_slice_info(ops, stp);
		const uint32_t apr_all = venice_aperture_host_all(stp);
		const struct {
			uint32_t reg_off;
			uint32_t val;
		} step17_regs_base[] = {
			{ VENICE_GPU_CP_APERTURE_CNTL_HOST,     apr_all },
			{ VENICE_GPU_UCHE_TRAP_BASE,            0xfffff000u },
			{ VENICE_GPU_UCHE_TRAP_BASE + 4u,       0x0001ffffu },
			{ VENICE_GPU_UCHE_WRITE_THRU_BASE,      0xfffff000u },
			{ VENICE_GPU_UCHE_WRITE_THRU_BASE + 4u, 0x0001ffffu },
			{ VENICE_GPU_UCHE_CCHE_TRAP_BASE,       0xfffff000u },
			{ VENICE_GPU_UCHE_CCHE_TRAP_BASE + 4u,  0x0001ffffu },
			{ VENICE_GPU_UCHE_CCHE_WR_THRU_BASE,    0xfffff000u },
			{ VENICE_GPU_UCHE_CCHE_WR_THRU_BASE + 4u, 0x0001ffffu },
			{ VENICE_GPU_CP_APERTURE_CNTL_HOST,     VENICE_APERTURE_PIPE0 },
			{ VENICE_GPU_CP_PROTECT_CNTL_PIPE,      0xffff000bu },
			{ VENICE_GPU_CP_APERTURE_CNTL_HOST,     apr_all },
		};
		const struct {
			uint32_t reg_off;
			uint32_t val;
		} step17_regs_ucode[] = {
			{ VENICE_GPU_CP_RB_RPTR_ADDR,           VENICE_CORE_SCRATCH_VA },
			{ VENICE_GPU_CP_RB_RPTR_ADDR_HI,        0u },
			{ VENICE_GPU_CP_RB_RPTR_ADDR_BV,        VENICE_CORE_SCRATCH_VA + 4u },
			{ VENICE_GPU_CP_RB_RPTR_ADDR_BV_HI,     0u },
			{ VENICE_GPU_CP_RB_CNTL,                VENICE_CORE_RB_CNTL_VAL },
			{ VENICE_GPU_CP_RB_BASE,                VENICE_CORE_RB_VA },
			{ VENICE_GPU_CP_RB_BASE_HI,             0u },
			{ VENICE_GPU_CP_SQE_INSTR_BASE,         VENICE_CORE_SQE_VA },
			{ VENICE_GPU_CP_SQE_INSTR_BASE_HI,      0u },
		};
		for (size_t i = 0u; i < sizeof(step17_regs_base) / sizeof(step17_regs_base[0]); i++) {
			if (!venice_gpu_wr32(ops, stp, step17_regs_base[i].reg_off, step17_regs_base[i].val)) {
				local.failed_step = 17u;
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=17 fail=gx_dropped(off=0x%x)\n", step17_regs_base[i].reg_off);
				venice_adreno_emit_line(ops, buf);
				goto teardown_fail;
			}
		}
		if (ops->pipe12_prot != 0u) {
			/* msm_kgsl gen8_start (0x4f0b8..0x4f130): program CP_PROTECT_CNTL_PIPE (0x84e=0xffff000b) on PIPE1 & PIPE2 too */
			if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE1) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_PROTECT_CNTL_PIPE, 0xffff000bu) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE2) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_PROTECT_CNTL_PIPE, 0xffff000bu) ||
			    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all)) {
				local.failed_step = 17u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=gx_dropped(pipe12_prot)\n");
				goto teardown_fail;
			}
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 pipe12_prot=1\n");
		}
		if (!ucode_after) {
			for (size_t i = 0u; i < sizeof(step17_regs_ucode) / sizeof(step17_regs_ucode[0]); i++) {
				if (!venice_gpu_wr32(ops, stp, step17_regs_ucode[i].reg_off, step17_regs_ucode[i].val)) {
					local.failed_step = 17u;
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=17 fail=gx_dropped(off=0x%x)\n", step17_regs_ucode[i].reg_off);
					venice_adreno_emit_line(ops, buf);
					goto teardown_fail;
				}
			}
			if (stp->aqe_va != 0u) {
				bool aqe1_en = (stp->feature_flags & VENICE_ADRENO_F_AQE1) != 0u;
				if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_0, VENICE_CORE_AQE_VA) ||
				    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_0_HI, 0u) ||
				    (aqe1_en && (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_1, VENICE_CORE_AQE_VA) ||
				                 !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_1_HI, 0u)))) {
					local.failed_step = 17u;
					venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=gx_dropped(aqe)\n");
					goto teardown_fail;
				}
			}
		}
		if ((stp->feature_flags & VENICE_ADRENO_F_GEN8_START) != 0u) {
			uint32_t gs_regs = 0u;
			bool gs_hwcg = false, gs_hwcg_tx = false;
			if (!venice_step17_apply_gen8_start(ops, stp, &gs_regs, &gs_hwcg, &gs_hwcg_tx)) {
				local.failed_step = 17u;
				venice_adreno_emit_line(ops, ops->p2s_spin_us ?
				    "VENICE-ADRENO: step=17 fail=gen8_start_or_p2s\n" :
				    "VENICE-ADRENO: step=17 fail=gx_dropped(gen8_start)\n");
				goto teardown_fail;
			}
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=17 gen8_start regs=%u hwcg=%u aqe1_base=0x%x pipes=%u extra=%u hwcg_tx=%u ucode_after=%u\n",
			    gs_regs, gs_hwcg ? 1u : 0u,
			    (stp->aqe_va != 0u && (stp->feature_flags & VENICE_ADRENO_F_AQE1) != 0u) ? VENICE_CORE_AQE_VA : 0u,
			    (stp->feature_flags & VENICE_ADRENO_F_GEN8_PIPES) != 0u ? 1u : 0u,
			    (stp->feature_flags & VENICE_ADRENO_F_GEN8_EXTRA) != 0u ? 1u : 0u,
			    gs_hwcg_tx ? 1u : 0u,
			    ucode_after ? 1u : 0u);
			venice_adreno_emit_line(ops, buf);
		}
		if (ucode_after) {
			/* gen8_hwsched_init_ucode_regs programs 0x816..0x81b only.
			 * Direct RB0 setup belongs exclusively to gen8_rb_start. */
			for (size_t i = 0u; i < sizeof(step17_regs_ucode) / sizeof(step17_regs_ucode[0]); i++) {
				if (hfi_ring && step17_regs_ucode[i].reg_off < VENICE_GPU_CP_SQE_INSTR_BASE) {
					continue;
				}
				if (!venice_gpu_wr32(ops, stp, step17_regs_ucode[i].reg_off, step17_regs_ucode[i].val)) {
					local.failed_step = 17u;
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=17 fail=gx_dropped(off=0x%x)\n", step17_regs_ucode[i].reg_off);
					venice_adreno_emit_line(ops, buf);
					goto teardown_fail;
				}
			}
			if (stp->aqe_va != 0u) {
				bool aqe1_en = (stp->feature_flags & VENICE_ADRENO_F_AQE1) != 0u;
				if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_0, VENICE_CORE_AQE_VA) ||
				    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_0_HI, 0u) ||
				    (aqe1_en && (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_1, VENICE_CORE_AQE_VA) ||
				                 !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_1_HI, 0u)))) {
					local.failed_step = 17u;
					venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=gx_dropped(aqe)\n");
					goto teardown_fail;
				}
			}
		}

		if (ops->mmu_first) {
			venice_cp_posted_write_sync();
		}
		uint32_t rb_sqe_lo = 0u;
		uint32_t rb_aqe_lo = (stp->aqe_va != 0u) ? VENICE_CORE_AQE_VA : 0u;
		uint32_t rb_cntl = 0u;
		if (!venice_gpu_rd32(ops, stp, VENICE_GPU_CP_SQE_INSTR_BASE, &rb_sqe_lo) ||
		    (!hfi_ring && !venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_CNTL, &rb_cntl)) ||
		    (cp_page && stp->aqe_va != 0u &&
		        !venice_gpu_rd32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_0, &rb_aqe_lo))) {
			local.failed_step = 17u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=gx_dropped(readback)\n");
			goto teardown_fail;
		}
		uintptr_t cb0_off = (uintptr_t)(stp->smmu_pages + VENICE_SMMU_CORE_CTX) * (uintptr_t)stp->smmu_page;
		uint32_t cb0_fsr = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FSR);
		uint32_t cb0_flt = ((cb0_fsr & VENICE_SMMU_FSR_FAULT_MASK) != 0u) ? 1u : 0u;

		/* Keep teardown ownership separate from probe acceptance. */
		stp->core_ucode_loaded = (rb_sqe_lo == VENICE_CORE_SQE_VA);
		local.cp_ucode_loaded = stp->core_ucode_loaded && (hfi_ring || rb_cntl == VENICE_CORE_RB_CNTL_VAL) &&
		    (stp->aqe_va == 0u || rb_aqe_lo == VENICE_CORE_AQE_VA) &&
		    cb0_flt == 0u && !stp->hfi_gpu_fault_seen;
		local.sqe_fw_bytes = stp->sqe_size;
		local.aqe_fw_bytes = stp->aqe_size;

		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=17 cb0_root=0x%llx sqe=%u aqe=%u sqe_base=0x%x aqe_base=0x%x rb_cntl=0x%x cb0_fsr=0x%x cb0_flt=%u\n",
		    (unsigned long long)stp->core_smmu.tables[0].phys, stp->sqe_size, stp->aqe_size,
		    rb_sqe_lo, rb_aqe_lo, rb_cntl, cb0_fsr, cb0_flt);
		venice_adreno_emit_line(ops, buf);
		if (ops->cdc_flush_ms != 0u) {
			uint32_t ms = (ops->cdc_flush_ms > 500u) ? 500u : ops->cdc_flush_ms;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 post_s17\n");
			venice_adreno_wait_us(ops, ms * 1000u);
		}
		if (!local.cp_ucode_loaded) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 fail=core_readback_or_fault\n");
			local.failed_step = 17u;
			goto teardown_fail;
		}
		local.steps_completed = 17u;
	}
	if (max_step < 18u) {
		goto finish_or_keep;
	}

	/* Step 18: CP bring-up via either hwsched HFI 0x83 CP_INIT or direct RB0 selftest */
	if ((skip_mask & (1u << 18)) == 0u) {
		if (!stp->core_space_is_on || !stp->core_ucode_loaded || !stp->gx_on ||
		    !venice_gpu_reg_ready(ops, stp) || (!hfi_ring && stp->rb_va == 0u) || stp->scratch_va == 0u ||
		    (cp_page && (stp->pwrup_va == 0u || stp->pwrup_alloc_size != VENICE_CORE_PWRUP_PAGE_BYTES))) {
			local.failed_step = 18u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 fail=precond\n");
			goto teardown_fail;
		}
		if ((stp->feature_flags & VENICE_ADRENO_F_HWSCHED_CP) != 0u) {
			/* gen8_hwsched_boot_gpu (0x62248..0x62358) & gen8_hwsched_cp_init (0x6418c..0x64210) */
			if (stp->warmboot_supported &&
			    !venice_hfi_warmboot(ops, stp, &local, VENICE_WB_GPU, VENICE_WB_SET)) {
				local.failed_step = 18u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 fail=warmboot_set\n");
				goto teardown_fail;
			}
			uint32_t pwrup_va = cp_page ? VENICE_CORE_PWRUP_PAGE_VA :
			    ((stp->feature_flags & VENICE_ADRENO_F_CP_FIX) != 0u ? VENICE_CORE_PWRUP_REGLIST_VA :
			    (stp->aqe_va != 0u ? VENICE_CORE_AQE_VA : 0u));
			if (!cp_page && pwrup_va == VENICE_CORE_PWRUP_REGLIST_VA) {
				uintptr_t prl = stp->scratch_va + VENICE_CORE_PWRUP_REGLIST_OFF;
				uint32_t size = VENICE_CORE_SCRATCH_SIZE - VENICE_CORE_PWRUP_REGLIST_OFF;
				memset((void *)prl, 0, size);
				if (ops->cache_flush != NULL) {
					ops->cache_flush(ops->ctx, prl, size);
				}
			}
			uint32_t cp_init[1u + VENICE_CP_INIT_WORDS] = {0};
			venice_cp_init_words(cp_init + 1, pwrup_va);
			uint32_t cp_err = 0u;
			if (ops->cdc_flush_ms != 0u) {
				uint32_t ms = (ops->cdc_flush_ms > 500u) ? 500u : ops->cdc_flush_ms;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 pre_cp_init\n");
				venice_adreno_wait_us(ops, ms * 1000u);
			}
			local.hfi_msgs_sent++;
			bool cp_ack = venice_hfi_send_and_ack(ops, stp, VENICE_HFI_MSG_CP_INIT, cp_init, 11u, &cp_err);
			if (cp_ack) {
				local.hfi_acks_recv++;
			}
			/* R627: the 50 ms CDC delay after ACK hid even the first
			 * sample. Keep the markers but never sleep for logging while
			 * CP_INIT is in flight. No other GPU register is polled here. */
			uint32_t flush_ms = (ops->cdc_flush_ms > 500u) ? 500u : ops->cdc_flush_ms;
			if (flush_ms != 0u) {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=18 post_cp_ack ok=%u err=0x%x\n",
				    cp_ack ? 1u : 0u, cp_err);
				venice_adreno_emit_line(ops, buf);
			}
			bool busy_clr = false, queue_ok = !stp->hfi_gpu_fault_seen;
			uint32_t cx_busy = 0u, samples = 0u;
			if (ops->skip_cp_poll != 0u) {
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 cp_poll skipped=1\n");
			} else if (cp_ack && queue_ok) {
				if (flush_ms != 0u) {
					venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 pre_cp_poll_rd\n");
				}
				for (uint32_t i = 0u; i < 2000u; i++) {
					cx_busy = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS);
					samples++;
					if (i == 0u && flush_ms != 0u) {
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: step=18 post_cp_poll_rd i=0 val=0x%x\n", cx_busy);
						venice_adreno_emit_line(ops, buf);
					}
					busy_clr = (cx_busy & VENICE_GMU_CX_BUSY_CP_INIT_MASK) == 0u;
					/* Look for asynchronous faults at entry, every 1 ms
					 * and on completion, without ringing the HFI doorbell. */
					if (busy_clr || i % 10u == 0u || i == 1999u) {
						queue_ok = venice_cp_queue_ok(ops, stp);
					}
					if (busy_clr || !queue_ok) {
						break;
					}
					venice_adreno_wait_us(ops, 100u);
				}
			}
			if (flush_ms != 0u || !queue_ok) {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=18 post_cp_poll clr=%u busy=0x%x samples=%u queue_ok=%u\n",
				    busy_clr ? 1u : 0u, cx_busy, samples, queue_ok ? 1u : 0u);
				venice_adreno_emit_line(ops, buf);
			}
			if (cp_page) {
				const struct venice_hfi_mem_alloc *rb3 = venice_cp_rb3(ops, stp);
				if (rb3) {
					if (ops->cache_flush != NULL) {
						ops->cache_flush(ops->ctx, rb3->host_va, 4u * VENICE_CP_INIT_WORDS);
					}
					const volatile uint32_t *rb3_words = (const volatile uint32_t *)rb3->host_va;
					uint32_t diff = 0u;
					for (uint32_t word = 0u; word < VENICE_CP_INIT_WORDS; word++) {
						if (rb3_words[word] != cp_init[word + 1u]) diff |= 1u << word;
					}
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=18 rb3=0x%llx diff=0x%x list=0x%x\n",
					    (unsigned long long)rb3->gpu_va, diff, rb3_words[7]);
					venice_adreno_emit_line(ops, buf);
				}
			}
			if (!queue_ok) {
				stp->hfi_broken = true;
				if (ops->mmu_first) {
					/* No GX reads on the fault path. Read the existing CB0
					 * and GMU always-on evidence before slumber. */
					uintptr_t cb0 = stp->smmu_va + (uintptr_t)(stp->smmu_pages +
					    VENICE_SMMU_CORE_CTX) * stp->smmu_page;
					uint32_t fsr = ops->rd32(ops->ctx, cb0 + VENICE_SMMU_CB_FSR);
					uint32_t sg = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SGFSR);
					uint32_t fence = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AHB_FENCE_STATUS);
					uint32_t pwr = ops->rd32(ops->ctx, stp->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF);
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=18 cp_abort cb0_fsr=0x%x cb0_flt=%u sgfsr=0x%x fence=0x%x cx20c=0x%x\n",
					    fsr, (fsr & VENICE_SMMU_FSR_FAULT_MASK) != 0u ? 1u : 0u, sg, fence, pwr);
					venice_adreno_emit_line(ops, buf);
				}
				local.failed_step = 18u;
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 fail=cp_queue_or_fault\n");
				goto teardown_fail;
			}
			if (stp->warmboot_supported) {
				if (!venice_hfi_warmboot(ops, stp, &local, VENICE_WB_GPU, VENICE_WB_QUERY)) {
					local.failed_step = 18u;
					venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 fail=warmboot_query\n");
					goto teardown_fail;
				}
				if (flush_ms != 0u) {
					venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 post_trace2\n");
					venice_adreno_wait_us(ops, flush_ms * 1000u);
				}
			}
			uintptr_t cb0_off = (uintptr_t)(stp->smmu_pages + VENICE_SMMU_CORE_CTX) * (uintptr_t)stp->smmu_page;
			uint32_t cb0_fsr = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FSR);
			uint32_t cb0_flt = ((cb0_fsr & VENICE_SMMU_FSR_FAULT_MASK) != 0u) ? 1u : 0u;
			uint32_t rbbm_st = 0u, int0_st = 0u, gstat = 0u;
			if (flush_ms != 0u) {
				venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 pre_rbbm_st\n");
				venice_adreno_wait_us(ops, flush_ms * 1000u);
			}
			bool status_ok = venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_STATUS, &rbbm_st) &&
			    venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_INT_0_STATUS, &int0_st) &&
			    venice_gpu_rd32(ops, stp, VENICE_GPU_CP_GLOBAL_STATUS, &gstat);
			/* An idle CP is not proof of an RB0 scratch write. R603
			 * saw CP_GLOBAL_STATUS bit 16 with GMU error 0x25e. */
			local.hwsched_cp_idle = cp_ack && busy_clr && status_ok && cb0_flt == 0u &&
			    (gstat & 0x10000u) == 0u && venice_cp_queue_ok(ops, stp);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 hwsched_cp ack_ok=%u err=0x%x busy_clr=%u cx_busy=0x%x rbbm=0x%x int0=0x%x gstat=0x%x cb0_fsr=0x%x cb0_flt=%u ok=%u\n",
			    cp_ack ? 1u : 0u, cp_err, busy_clr ? 1u : 0u, cx_busy, rbbm_st, int0_st, gstat,
			    cb0_fsr, cb0_flt, local.hwsched_cp_idle ? 1u : 0u);
			venice_adreno_emit_line(ops, buf);
			if (!local.hwsched_cp_idle) {
				if (stp->smmu_va != 0u && stp->smmu_page != 0u) {
					(void)venice_smmu_log_and_clear_fault(ops, stp, VENICE_SMMU_CORE_CTX, "step18_cb0");
					(void)venice_smmu_log_and_clear_fault(ops, stp, VENICE_SMMU_GMU_CTX, "step18_cb1");
					if (stp->lpac_ctx < VENICE_SMMU_AUDIT_CBS) {
						(void)venice_smmu_log_and_clear_fault(ops, stp, stp->lpac_ctx, "step18_cb2");
					}
					if (stp->sec_ctx < VENICE_SMMU_AUDIT_CBS) {
						(void)venice_smmu_log_and_clear_fault(ops, stp, stp->sec_ctx, "step18_cb3");
					}
				}
				if (venice_gpu_reg_ready(ops, stp)) {
					uint32_t orig_apr = 0u, sqe_cntl = 0u, sqe_lo = 0u, sqe_hi = 0u, aqe0_lo = 0u;
					uint32_t rb_lo = 0u, rb_hi = 0u, rb_c = 0u, rptr_a = 0u, rptr_v = 0u, wptr_v = 0u;
					uint32_t int_m = 0u, hwflt0 = 0u, hwflt1 = 0u;
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, &orig_apr);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_SQE_CNTL, &sqe_cntl);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_SQE_INSTR_BASE, &sqe_lo);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_SQE_INSTR_BASE_HI, &sqe_hi);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_AQE_INSTR_BASE_0, &aqe0_lo);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_BASE, &rb_lo);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_BASE_HI, &rb_hi);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_CNTL, &rb_c);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_RPTR_ADDR, &rptr_a);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_RPTR, &rptr_v);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_WPTR, &wptr_v);
					(void)venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_INT_0_MASK, &int_m);
					if (venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE0)) {
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_HW_FAULT_PIPE, &hwflt0);
					}
					if (venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE1)) {
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_HW_FAULT_PIPE, &hwflt1);
					}
					(void)venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, orig_apr);
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=18 hwsched_diag apr=0x%x sqe_cntl=0x%x sqe_base=0x%x:%x aqe0=0x%x rb_base=0x%x:%x rb_cntl=0x%x rptr_a=0x%x rptr=%u wptr=%u int_m=0x%x hwflt0=0x%x hwflt1=0x%x\n",
					    orig_apr, sqe_cntl, sqe_hi, sqe_lo, aqe0_lo, rb_hi, rb_lo, rb_c,
					    rptr_a, rptr_v, wptr_v, int_m, hwflt0, hwflt1);
					venice_adreno_emit_line(ops, buf);
					{
						uint32_t gbif_cx = 0u, gbif_h = 0u, gbif_ha = 0u;
						uint32_t sec3 = 0u, sec0 = 0u, b8b6 = 0u, b8b4 = 0u, b8b8 = 0u, b84e = 0u;
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_GBIF_CX_CONFIG, &gbif_cx);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_GBIF_HALT, &gbif_h);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_GBIF_HALT_ACK, &gbif_ha);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0f803u), &sec3);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0f800u), &sec0);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b6u), &b8b6);
						if (venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE0)) {
							(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b4u), &b8b4);
							(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b8u), &b8b8);
							(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_PROTECT_CNTL_PIPE, &b84e);
						}
						(void)venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, orig_apr);
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: step=18 hwsched_cp_dbg sqe_r=0x%x sqe_w=0x%x gbif_cx=0x%x gbif_h=0x%x gbif_ha=0x%x secvid=0x%x,0x%x b8b6=0x%x b8b4=0x%x b8b8=0x%x b84e=0x%x\n",
						    rptr_v, wptr_v, gbif_cx, gbif_h, gbif_ha, sec3, sec0, b8b6, b8b4, b8b8, b84e);
						venice_adreno_emit_line(ops, buf);
						uint32_t c40 = 0u, c41 = 0u, c42 = 0u, c49 = 0u, c4a = 0u;
						uint32_t r44e = 0u, r0b = 0u, r13 = 0u, r15 = 0u, r16 = 0u;
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_GBIF_CLIENT_HALT, &c40);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_GBIF_CLIENT_HALT_ACK, &c41);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_GBIF_ST, &c42);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_GBIF_REINIT, &c49);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_GBIF_REINIT_ACK, &c4a);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_GBIF_RESET_STATUS, &r44e);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_BLOCK_SW_RESET_ST, &r0b);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_STATUS1, &r13);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_STATUS2, &r15);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_STATUS3, &r16);
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: step=18 hwsched_gbif c40=0x%x c41=0x%x c42=0x%x c49=0x%x c4a=0x%x r44e=0x%x r0b=0x%x r13=0x%x r15=0x%x r16=0x%x\n",
						    c40, c41, c42, c49, c4a, r44e, r0b, r13, r15, r16);
						venice_adreno_emit_line(ops, buf);
						uint32_t c47 = 0u, c48 = 0u, c4b = 0u, c4c = 0u, c4d = 0u, c4e = 0u;
						uint32_t c01 = 0u, c02 = 0u, r80a = 0u, r80b = 0u;
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x03c47u), &c47);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x03c48u), &c48);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x03c4bu), &c4b);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x03c4cu), &c4c);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x03c4du), &c4d);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x03c4eu), &c4e);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x03c01u), &c01);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x03c02u), &c02);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0080au), &r80a);
						(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0080bu), &r80b);
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: step=18 hwsched_gbif2 c47=0x%x c48=0x%x c4b=0x%x c4c=0x%x c4d=0x%x c4e=0x%x c01=0x%x c02=0x%x r80a=0x%x r80b=0x%x\n",
						    c47, c48, c4b, c4c, c4d, c4e, c01, c02, r80a, r80b);
						venice_adreno_emit_line(ops, buf);
						if (stp->gmu_va != 0u) {
							uint32_t r23b30 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_CP_INIT_DONE_23B30);
							uint32_t f40 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_FEATURE_REG);
							uint32_t f41 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_FEATURE_REG_1);
							uint32_t f10 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_GEN8_PWR_CLK_REG);
							uint32_t f800 = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_CM3_SYSRESET);
							uint32_t cb1_sctlr = 0u, cb1_cbar = 0u, cb1_fsr = 0u;
							if (stp->smmu_va != 0u && stp->smmu_page != 0u) {
								uintptr_t cb1_off = (uintptr_t)(stp->smmu_pages + VENICE_SMMU_GMU_CTX) * (uintptr_t)stp->smmu_page;
								cb1_sctlr = ops->rd32(ops->ctx, stp->smmu_va + cb1_off + VENICE_SMMU_CB_SCTLR);
								cb1_cbar = ops->rd32(ops->ctx, stp->smmu_va + stp->smmu_page + VENICE_SMMU_CBAR(VENICE_SMMU_GMU_CTX));
								cb1_fsr = ops->rd32(ops->ctx, stp->smmu_va + cb1_off + VENICE_SMMU_CB_FSR);
							}
							uint32_t r2f = 0u;
							(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0002fu), &r2f);
							uint32_t r23b0e = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_MASK);
							(void)snprintf(buf, sizeof(buf),
							    "VENICE-ADRENO: step=18 hwsched_gmu2 r23b30=0x%x f40=0x%x f41=0x%x f10=0x%x f800=0x%x cb1_sctlr=0x%x cb1_cbar=0x%x cb1_fsr=0x%x r2f=0x%x r23b0e=0x%x\n",
							    r23b30, f40, f41, f10, f800, cb1_sctlr, cb1_cbar, cb1_fsr, r2f, r23b0e);
							venice_adreno_emit_line(ops, buf);
						}
						{
							/* v42 opt-in step=18 RBBM/CP status dumps (default 0 = v40/R578 MMIO parity).
							 * 0x0fc00/0x0fc01 removed (gen8_11_0_ahb_secure_gpu_registers, TSB IRQ 0x1c only). */
							uint32_t dr = ops->diag_rbbm_mask & VENICE_DIAG_RBBM_ALL_MASK;
							uint32_t dc = ops->diag_cp_mask & VENICE_DIAG_CP_ALL_MASK;
							if ((dr & VENICE_DIAG_RBBM_IRQ) != 0u) {
								uint32_t r2f_s = 0u, r65 = 0u, r6a = 0u, r6d = 0u;
								venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 diag_rbbm_begin g=0x1\n");
								(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0002fu), &r2f_s);
								(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00065u), &r65);
								(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0006au), &r6a);
								(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0006du), &r6d);
								(void)snprintf(buf, sizeof(buf),
								    "VENICE-ADRENO: step=18 hwsched_rbbm r2f=0x%x r65=0x%x r6a=0x%x r6d=0x%x\n",
								    r2f_s, r65, r6a, r6d);
								venice_adreno_emit_line(ops, buf);
							}
							if ((dr & VENICE_DIAG_RBBM_58F) != 0u) {
								uint32_t r58f = 0u;
								uint32_t apr_all18 = venice_aperture_host_all(stp);
								venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 diag_rbbm_begin g=0x2\n");
								if (orig_apr == apr_all18 ||
								    venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all18)) {
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0058fu), &r58f);
									if (orig_apr != apr_all18) {
										(void)venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, orig_apr);
									}
								}
								(void)snprintf(buf, sizeof(buf),
								    "VENICE-ADRENO: step=18 hwsched_rbbm_58f r58f=0x%x\n", r58f);
								venice_adreno_emit_line(ops, buf);
							}
							if ((dr & VENICE_DIAG_RBBM_84X) != 0u) {
								uint32_t r840 = 0u, r841 = 0u;
								uint32_t apr_all18 = venice_aperture_host_all(stp);
								venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 diag_rbbm_begin g=0x4\n");
								if (orig_apr == apr_all18 ||
								    venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all18)) {
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00840u), &r840);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00841u), &r841);
									if (orig_apr != apr_all18) {
										(void)venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, orig_apr);
									}
								}
								(void)snprintf(buf, sizeof(buf),
								    "VENICE-ADRENO: step=18 hwsched_rbbm_84x r840=0x%x r841=0x%x\n", r840, r841);
								venice_adreno_emit_line(ops, buf);
							}
							if ((dc & VENICE_DIAG_CP_NONE) != 0u) {
								uint32_t r806 = 0u, r807 = 0u, r808 = 0u, r809 = 0u;
								uint32_t r820 = 0u, r821 = 0u, r822 = 0u, r823 = 0u, r824 = 0u;
								uint32_t r8c0 = 0u, r8cb = 0u;
								venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 diag_cp_begin g=0x1\n");
								if (venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(stp))) {
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_RPTR, &r806);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_WPTR, &r807);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_RPTR_ADDR_BV, &r808);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_RPTR_ADDR_BV_HI, &r809);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00820u), &r820);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00821u), &r821);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00822u), &r822);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00823u), &r823);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x00824u), &r824);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008c0u), &r8c0);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008cbu), &r8cb);
								}
								(void)venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, orig_apr);
								(void)snprintf(buf, sizeof(buf),
								    "VENICE-ADRENO: step=18 hwsched_cp_stat r806=0x%x r807=0x%x r808=0x%x r809=0x%x r820=0x%x r821=0x%x r822=0x%x r823=0x%x r824=0x%x r8c0=0x%x r8cb=0x%x\n",
								    r806, r807, r808, r809, r820, r821, r822, r823, r824, r8c0, r8cb);
								venice_adreno_emit_line(ops, buf);
							}
							if ((dc & VENICE_DIAG_CP_BR_ALL) != 0u) {
								uint32_t r8b7 = 0u, r8b9 = 0u, r8f1 = 0u;
								uint32_t apr_all18 = venice_aperture_host_all(stp);
								venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 diag_cp_begin g=0x2\n");
								if (venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_all18)) {
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b7u), &r8b7);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b9u), &r8b9);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008f1u), &r8f1);
								}
								(void)venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, orig_apr);
								(void)snprintf(buf, sizeof(buf),
								    "VENICE-ADRENO: step=18 hwsched_cp_br apr=0x%x r8b7=0x%x r8b9=0x%x r8f1=0x%x\n",
								    apr_all18, r8b7, r8b9, r8f1);
								venice_adreno_emit_line(ops, buf);
							}
							if ((dc & VENICE_DIAG_CP_BR_P0) != 0u) {
								uint32_t apr_p0 = venice_aperture_host_all(stp) | VENICE_APERTURE_PIPE0;
								uint32_t r8b7 = 0u, r8b9 = 0u, r8f1 = 0u;
								venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 diag_cp_begin g=0x4\n");
								if (venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, apr_p0)) {
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b7u), &r8b7);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b9u), &r8b9);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008f1u), &r8f1);
								}
								(void)venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, orig_apr);
								(void)snprintf(buf, sizeof(buf),
								    "VENICE-ADRENO: step=18 hwsched_cp_br apr=0x%x r8b7=0x%x r8b9=0x%x r8f1=0x%x\n",
								    apr_p0, r8b7, r8b9, r8f1);
								venice_adreno_emit_line(ops, buf);
							}
							if ((dc & VENICE_DIAG_CP_BR_GMU) != 0u) {
								uint32_t r8b7 = 0u, r8b9 = 0u, r84f = 0u, r8f1 = 0u;
								venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 diag_cp_begin g=0x8\n");
								if (venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE0)) {
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b7u), &r8b7);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008b9u), &r8b9);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x0084fu), &r84f);
									(void)venice_gpu_rd32(ops, stp, VENICE_GPU_REG_OFF(0x008f1u), &r8f1);
								}
								(void)venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, orig_apr);
								(void)snprintf(buf, sizeof(buf),
								    "VENICE-ADRENO: step=18 hwsched_cp_br apr=0x%x r8b7=0x%x r8b9=0x%x r84f=0x%x r8f1=0x%x\n",
								    VENICE_APERTURE_PIPE0, r8b7, r8b9, r84f, r8f1);
								venice_adreno_emit_line(ops, buf);
							}
						}
					}
				}
				if (stp->smmu_va != 0u && stp->smmu_page != 0u) {
					uint32_t smr0 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SMR(VENICE_SMMU_CORE_MATCH));
					uint32_t s2cr0 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_S2CR(VENICE_SMMU_CORE_MATCH));
					uint32_t cbar0 = ops->rd32(ops->ctx, stp->smmu_va + stp->smmu_page + VENICE_SMMU_CBAR(VENICE_SMMU_CORE_CTX));
					uint32_t cba2r0 = ops->rd32(ops->ctx, stp->smmu_va + stp->smmu_page + VENICE_SMMU_CBA2R(VENICE_SMMU_CORE_CTX));
					uint32_t sctlr0 = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_SCTLR);
					uint32_t tcr0 = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_TCR);
					uint32_t tt0_lo = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_TTBR0);
					uint32_t tt0_hi = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_TTBR0 + 4u);
					uint32_t sgfsr = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SGFSR);
					uint32_t sgfsynr0 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SGFSYNR0);
					uint32_t sgfsynr1 = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SGFSYNR1);
					uint32_t actlr0 = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_ACTLR);
					uint32_t mair0 = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_MAIR0);
					uint32_t tcr2 = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_TCR2);
					uint32_t far_lo = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FAR);
					uint32_t far_hi = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FAR + 4u);
					uint32_t fsynr0 = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FSYNR0);
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=18 hwsched_smmu smr0=0x%x s2cr0=0x%x cbar0=0x%x cba2r0=0x%x sctlr0=0x%x tcr0=0x%x ttbr0=0x%x:%08x\n",
					    smr0, s2cr0, cbar0, cba2r0, sctlr0, tcr0, tt0_hi, tt0_lo);
					venice_adreno_emit_line(ops, buf);
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=18 hwsched_smmu2 sgfsr=0x%x sgfsynr0=0x%x sgfsynr1=0x%x actlr0=0x%x mair0=0x%x tcr2=0x%x cb0_far=0x%x:%08x cb0_fsynr0=0x%x\n",
					    sgfsr, sgfsynr0, sgfsynr1, actlr0, mair0, tcr2, far_hi, far_lo, fsynr0);
					venice_adreno_emit_line(ops, buf);
				}
				if (stp->qtb_va != 0u) {
					uint32_t q_halt_lo = ops->rd32(ops->ctx, stp->qtb_va + VENICE_QTB_HALT_STATUS_LO);
					uint32_t q_halt_hi = ops->rd32(ops->ctx, stp->qtb_va + VENICE_QTB_HALT_STATUS_HI);
					uint32_t q_tx_lo = ops->rd32(ops->ctx, stp->qtb_va + VENICE_QTB_OUTSTANDING_TX_LO);
					uint32_t q_tx_hi = ops->rd32(ops->ctx, stp->qtb_va + VENICE_QTB_OUTSTANDING_TX_HI);
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=18 hwsched_qtb halt=0x%x:%08x tx=0x%x:%08x\n",
					    q_halt_hi, q_halt_lo, q_tx_hi, q_tx_lo);
					venice_adreno_emit_line(ops, buf);
				}
				{
					uint32_t rptr_a_val = 0u, sqe0 = 0u, sqe1 = 0u, aqe0 = 0u, aqe1 = 0u;
					uint64_t rb3_gpu = 0ULL, rptra_gpu = 0ULL;
					if (stp->sqe_va != 0u && stp->sqe_size >= 8u) {
						const uint32_t *sw = (const uint32_t *)stp->sqe_va;
						sqe0 = sw[0];
						sqe1 = sw[1];
					}
					if (stp->aqe_va != 0u && stp->aqe_size >= 8u) {
						const uint32_t *aw = (const uint32_t *)stp->aqe_va;
						aqe0 = aw[0];
						aqe1 = aw[1];
					}
					for (uint32_t mi = 0u; mi < stp->hfi_mem_alloc_count && mi < VENICE_MAX_HFI_MEM_ALLOCS; mi++) {
						const struct venice_hfi_mem_alloc *ma = &stp->hfi_mem_allocs[mi];
						if (ma->valid && ma->id == 2u && ma->host_va != 0u && ma->size >= 16u) {
							if (ops->cache_flush != NULL) {
								ops->cache_flush(ops->ctx, ma->host_va, 64u < ma->size ? 64u : ma->size);
							}
							rptr_a_val = ((const uint32_t *)ma->host_va)[3];
							rptra_gpu = ma->gpu_va + 0xcULL;
						} else if (ma->valid && ma->id == 29u) {
							rb3_gpu = ma->gpu_va;
						}
					}
					uint64_t pt_sqe = venice_smmu_lookup_pte(&stp->core_smmu, VENICE_CORE_SQE_VA);
					uint64_t pt_rb3 = rb3_gpu != 0ULL ? venice_smmu_lookup_pte(&stp->core_smmu, rb3_gpu & ~UINT64_C(0xfff)) : 0ULL;
					uint64_t pt_rptra = rptra_gpu != 0ULL ? venice_smmu_lookup_pte(&stp->core_smmu, rptra_gpu & ~UINT64_C(0xfff)) : 0ULL;
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=18 hwsched_mem rptr_a_val=0x%x sqe=[0x%08x 0x%08x] aqe=[0x%08x 0x%08x] pt_sqe=0x%llx pt_rb3=0x%llx pt_rptra=0x%llx\n",
					    rptr_a_val, sqe0, sqe1, aqe0, aqe1,
					    (unsigned long long)pt_sqe, (unsigned long long)pt_rb3, (unsigned long long)pt_rptra);
					venice_adreno_emit_line(ops, buf);
				}
				for (uint32_t mi = 0u; mi < stp->hfi_mem_alloc_count && mi < VENICE_MAX_HFI_MEM_ALLOCS; mi++) {
					const struct venice_hfi_mem_alloc *ma = &stp->hfi_mem_allocs[mi];
					if (ma->valid && ma->id == 29u && ma->host_va != 0u && ma->size >= 16u) {
						if (ops->cache_flush != NULL) {
							ops->cache_flush(ops->ctx, ma->host_va, 64u < ma->size ? 64u : ma->size);
						}
						const uint32_t *rw = (const uint32_t *)ma->host_va;
						(void)snprintf(buf, sizeof(buf),
						    "VENICE-ADRENO: step=18 hwsched_rb3 gpu=0x%llx w=[0x%08x 0x%08x 0x%08x 0x%08x]\n",
						    (unsigned long long)ma->gpu_va, rw[0], rw[1], rw[2], rw[3]);
						venice_adreno_emit_line(ops, buf);
						if (ma->size >= 40u) {
							(void)snprintf(buf, sizeof(buf),
							    "VENICE-ADRENO: step=18 hwsched_rb3_tail w4=[0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x]\n",
							    rw[4], rw[5], rw[6], rw[7], rw[8], rw[9]);
							venice_adreno_emit_line(ops, buf);
						}
						break;
					}
				}
				/* Capture post-0x259 GMU log tail (incl. 0x10184 fault arg r2) and dbgq */
				venice_dump_gmu_diag(ops, stp, "step=18");
				local.failed_step = 18u;
				goto teardown_fail;
			}
			local.steps_completed = 18u;
			goto finish_or_keep;
		}
		uint32_t *rb = (uint32_t *)stp->rb_va;
		volatile uint32_t *scratch = (volatile uint32_t *)stp->scratch_va;
		memset((void *)stp->scratch_va, 0, VENICE_CORE_SCRATCH_SIZE);
		memset(rb, 0, VENICE_CORE_RB_SIZE);

		/* Release CP SQE out of reset (gen8_rb_start: G8_CP_SQE_CNTL = 1) */
		stp->cp_runs = true;
		if (!venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(stp)) ||
		    !venice_gpu_wr32(ops, stp, VENICE_GPU_CP_SQE_CNTL, 1u)) {
			local.failed_step = 18u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 fail=gx_dropped_start\n");
			goto teardown_fail;
		}

		/* gen8_rb_start CP_ME_INIT preamble + CP_NOP + CP_MEM_WRITE -> SCRATCH+0x100 = 0x600dc0de */
		uint32_t w = VENICE_CP_INIT_WORDS;
		venice_cp_init_words(rb, cp_page ? VENICE_CORE_PWRUP_PAGE_VA :
		    ((stp->feature_flags & VENICE_ADRENO_F_CP_FIX) != 0u ? VENICE_CORE_PWRUP_REGLIST_VA :
		    (stp->aqe_va != 0u ? VENICE_CORE_AQE_VA : 0u)));
		if (cp_page) {
			/* gen8_rb_start publishes exactly ten words, then waits for idle.
			 * Never append the scratch selftest while CP_INIT is stalled. */
			stp->rb_wptr = w;
			if (ops->cache_flush != NULL) {
				ops->cache_flush(ops->ctx, stp->scratch_va, VENICE_CORE_SCRATCH_SIZE);
				ops->cache_flush(ops->ctx, stp->rb_va, w * 4u);
			}
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 rb0 pre_init wptr=10\n");
			bool sent = venice_gen8_fenced_wr32(ops, stp, VENICE_GPU_CP_RB_WPTR, w);
			uint32_t rp = 0u, busy = UINT32_MAX;
			bool idle = false;
			for (uint32_t poll = 0u; sent && poll < 2000u; poll++) {
				if (!venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_RPTR, &rp)) break;
				busy = ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS);
				if (rp == w && (busy & VENICE_GMU_CX_BUSY_CP_INIT_MASK) == 0u) {
					idle = venice_cp_queue_ok(ops, stp);
					break;
				}
				if (poll % 10u == 0u && !venice_cp_queue_ok(ops, stp)) break;
				venice_adreno_wait_us(ops, 100u);
			}
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 rb0 sent=%u wptr=%u rptr=%u busy=0x%x idle=%u\n",
			    sent ? 1u : 0u, w, rp, busy, idle ? 1u : 0u);
			venice_adreno_emit_line(ops, buf);
			if (!idle) {
				local.rb_wptr = w;
				local.rb_rptr = rp;
				local.failed_step = 18u;
				goto teardown_fail;
			}
		}
		rb[w++] = venice_pm4_type7(VENICE_CP_NOP, 1u);
		rb[w++] = 0xfeedfaceu;
		rb[w++] = venice_pm4_type7(VENICE_CP_MEM_WRITE, 3u);
		rb[w++] = VENICE_CORE_SCRATCH_VA + VENICE_CORE_SCRATCH_DONE_OFF;
		rb[w++] = 0u;
		rb[w++] = VENICE_CORE_SCRATCH_MAGIC;
		rb[w++] = venice_pm4_type7(VENICE_CP_WAIT_FOR_IDLE, 0u);
		stp->rb_wptr = w;

		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, stp->scratch_va, VENICE_CORE_SCRATCH_SIZE);
			ops->cache_flush(ops->ctx, stp->rb_va, VENICE_CORE_RB_SIZE);
		}
		if (!venice_gen8_fenced_wr32(ops, stp, VENICE_GPU_CP_RB_WPTR, stp->rb_wptr)) {
			local.failed_step = 18u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 fail=fenced_wptr_timeout\n");
			goto teardown_fail;
		}

		uint32_t rptr = 0u, got_word = 0u;
		bool gx_dropped = false;
		for (uint32_t i = 0u; i < 5000u; i++) {
			if (!venice_gpu_reg_ready(ops, stp)) {
				gx_dropped = true;
				break;
			}
			if (ops->cache_flush != NULL) {
				ops->cache_flush(ops->ctx, stp->scratch_va, VENICE_CORE_SCRATCH_SIZE);
			}
			rptr = ops->rd32(ops->ctx, stp->gpu_va + VENICE_GPU_CP_RB_RPTR);
			got_word = scratch[VENICE_CORE_SCRATCH_DONE_OFF / 4u];
			if (rptr == stp->rb_wptr && got_word == VENICE_CORE_SCRATCH_MAGIC) {
				break;
			}
			venice_adreno_wait_us(ops, 100u);
		}
		uintptr_t cb0_off = (uintptr_t)(stp->smmu_pages + VENICE_SMMU_CORE_CTX) * (uintptr_t)stp->smmu_page;
		uint32_t cb0_fsr = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FSR);
		uint32_t cb0_flt = ((cb0_fsr & VENICE_SMMU_FSR_FAULT_MASK) != 0u) ? 1u : 0u;
		uint32_t rbbm_st = 0u, hw_flt = 0u;
		uint32_t int0_st = 0u, gstat = 0u, sqe_cntl = 0u, rb_base = 0u, rptr_addr = 0u, rb_wptr_hw = 0u;
		bool status_ok = !gx_dropped && venice_gpu_reg_ready(ops, stp);
		if (status_ok) {
			(void)venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_STATUS, &rbbm_st);
			(void)venice_gpu_rd32(ops, stp, VENICE_GPU_RBBM_INT_0_STATUS, &int0_st);
			status_ok = venice_gpu_rd32(ops, stp, VENICE_GPU_CP_GLOBAL_STATUS, &gstat);
			(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_SQE_CNTL, &sqe_cntl);
			(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_BASE, &rb_base);
			(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_RPTR_ADDR, &rptr_addr);
			(void)venice_gpu_rd32(ops, stp, VENICE_GPU_CP_RB_WPTR, &rb_wptr_hw);
			if (venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE0)) {
				bool fault_read = venice_gpu_rd32(ops, stp, VENICE_GPU_CP_HW_FAULT_PIPE, &hw_flt);
				status_ok = venice_gpu_wr32(ops, stp, VENICE_GPU_CP_APERTURE_CNTL_HOST,
				    venice_aperture_host_all(stp)) && status_ok && fault_read;
			} else {
				status_ok = false;
			}
		}

		local.rb_wptr = stp->rb_wptr;
		local.rb_rptr = rptr;
		local.scratch_word = got_word;
		local.rb_selftest_passed = (rptr == stp->rb_wptr && got_word == VENICE_CORE_SCRATCH_MAGIC &&
		    status_ok && cb0_flt == 0u && hw_flt == 0u &&
		    (gstat & 0x10000u) == 0u && venice_cp_queue_ok(ops, stp));

		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 wptr=%u rptr=%u scratch=0x%x rbbm=0x%x hw_flt=0x%x cb0_fsr=0x%x cb0_flt=%u ok=%u\n",
		    local.rb_wptr, local.rb_rptr, local.scratch_word, rbbm_st, hw_flt, cb0_fsr, cb0_flt,
		    local.rb_selftest_passed ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
		if (!local.rb_selftest_passed) {
			uint32_t cx_busy = stp->gmu_va != 0u ? ops->rd32(ops->ctx, stp->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS) : 0u;
			uint32_t sgfsr = ops->rd32(ops->ctx, stp->smmu_va + VENICE_SMMU_SGFSR);
			if (cb0_flt != 0u) {
				uint32_t cb0_far_lo = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FAR);
				uint32_t cb0_far_hi = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FAR + 4u);
				uint32_t cb0_fsynr0 = ops->rd32(ops->ctx, stp->smmu_va + cb0_off + VENICE_SMMU_CB_FSYNR0);
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=18 diag int0=0x%x gstat=0x%x sqe_cntl=0x%x rb_base=0x%x rptr_addr=0x%x wptr_hw=%u cx_busy=0x%x cb0_flt=1 far=0x%x:%x fsynr0=0x%x sgfsr=0x%x\n",
				    int0_st, gstat, sqe_cntl, rb_base, rptr_addr, rb_wptr_hw, cx_busy,
				    cb0_far_hi, cb0_far_lo, cb0_fsynr0, sgfsr);
			} else {
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=18 diag int0=0x%x gstat=0x%x sqe_cntl=0x%x rb_base=0x%x rptr_addr=0x%x wptr_hw=%u cx_busy=0x%x cb0_flt=0 sgfsr=0x%x\n",
				    int0_st, gstat, sqe_cntl, rb_base, rptr_addr, rb_wptr_hw, cx_busy, sgfsr);
			}
			venice_adreno_emit_line(ops, buf);
			local.failed_step = 18u;
			goto teardown_fail;
		}
		local.steps_completed = 18u;
	}

finish_or_keep:
	/* Stock msm_kgsl.ko gen8_hwsched_cp_init (0x64274..0x642f4): load ZAP (PAS 13)
	 * and send HFI 0x83 {0x70e60001, 0} to exit trusted mode before OOB_CLEAR(0).
	 * NEVER read or write the XPU-protected secvid trust control reg from EL1! */
	if (local.steps_completed == 18u && local.hwsched_cp_idle &&
	    !stp->hfi_gpu_fault_seen && !stp->hfi_broken) {
		(void)venice_v80_load_zap_and_exit_trust(ops, stp, &local);
		if (!venice_v93_set_gmem_protect(ops, stp)) {
			local.failed_step = 18u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 fail=gmem_prot\n");
			goto teardown_fail;
		}
		if (!venice_v102_patch_pwrup_reglist(ops, stp)) {
			local.failed_step = 18u;
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 fail=pwrup_reglist\n");
			goto teardown_fail;
		}
		if (venice_gx_is_on(ops, stp) && ops->rd32 != NULL && stp->gmu_va != 0u) {
			uintptr_t pll0 = stp->gmu_va + (0x03d64000u - VENICE_GMU_PHYS);
			uintptr_t gxc  = stp->gmu_va + (0x03d80000u - VENICE_GMU_PHYS);
			uint32_t p_mode   = ops->rd32(ops->ctx, pll0 + VENICE_GPUCC_PLL0_MODE);
			uint32_t p_opmode = ops->rd32(ops->ctx, pll0 + VENICE_GPUCC_PLL0_OPMODE);
			uint32_t p_stat   = ops->rd32(ops->ctx, pll0 + VENICE_GPUCC_PLL0_STATUS);
			uint32_t p_lreg   = ops->rd32(ops->ctx, pll0 + VENICE_GPUCC_PLL0_L);
			uint32_t p_alph   = ops->rd32(ops->ctx, pll0 + VENICE_GPUCC_PLL0_ALPHA);
			uint32_t p_uctl   = ops->rd32(ops->ctx, pll0 + VENICE_GPUCC_PLL0_USER_CTL);
			uint32_t l_val    = p_lreg & 0xffu;
			uint64_t vco_khz  = (uint64_t)l_val * 19200ULL +
			    (((uint64_t)(p_alph & 0xffffu) * 19200ULL) >> 16);
			uint32_t vco_mhz  = (uint32_t)(vco_khz / 1000ULL);
			uint32_t c_40     = ops->rd32(ops->ctx, gxc + 0x40u);
			uint32_t c_70     = ops->rd32(ops->ctx, gxc + 0x70u);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 gx_pll opp=%u target_khz=%u mode=0x%x op=0x%x st=0x%x l=0x%x(L=%u) alpha=0x%x uctl=0x%x vco_mhz=%u c40=0x%x c70=0x%x\n",
			    stp->current_opp,
			    stp->current_opp >= 1u && stp->current_opp <= 26u ? venice_sm8950_opps[stp->current_opp - 1u].freq_khz : 0u,
			    p_mode, p_opmode, p_stat, p_lreg, l_val, p_alph, p_uctl, vco_mhz, c_40, c_70);
			venice_adreno_emit_line(ops, buf);
		}
		venice_v72_clear_oob_post_cp_init(ops, stp);
		if (stp->gpu_slice_mask == 0u) {
			venice_v87_read_slice_info(ops, stp);
		}
		/* SM8950 uses GMU-based DCVS via SET_VALUE(108/105) + dcvs_tbl[6]; do not send dead async msg=30 here. */
	}
	/* gen8_hwsched_dcvs_set calls gen8_hfi_send_cmd_async. When CP_INIT is
	 * already idle and queues remain healthy, a silent msg=30 timeout is
	 * logged with dbgq diagnostics and treated as non-fatal so the real
	 * post-CP_INIT HWSCHED GPU execution selftest can run. */
	if (ops->late_vote && local.steps_completed == 18u &&
	    (local.hwsched_cp_idle || local.rb_selftest_passed) &&
	    (stp->feature_flags & VENICE_ADRENO_F_MSG30_SKIP) == 0u) {
		uint32_t vote[4] = {0u, 1u, VENICE_HFI_INIT_OPP_LEVEL, VENICE_HFI_INIT_BUS_VOTE};
		uint32_t err = UINT32_MAX;
		local.hfi_msgs_sent++;
		local.dcvs_ack = venice_hfi_send_and_ack(ops, stp, VENICE_HFI_MSG_GX_BW_PERF_VOTE,
		    vote, 4u, &err);
		if (local.dcvs_ack) {
			local.hfi_acks_recv++;
		}
		bool q_ok = venice_gpu_reg_ready(ops, stp) && venice_cp_queue_ok(ops, stp) && !stp->hfi_gpu_fault_seen;
		bool valid = local.dcvs_ack && q_ok;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 msg30 opp=%u bus=0x%x ack=%u err=0x%x ready=%u nonfatal=%u\n",
		    vote[2], vote[3], local.dcvs_ack ? 1u : 0u, err, valid ? 1u : 0u,
		    (!valid && q_ok && local.hwsched_cp_idle) ? 1u : 0u);
		venice_adreno_emit_line(ops, buf);
		if (!local.dcvs_ack) {
			venice_dump_gmu_diag(ops, stp, "msg30");
		}
		if (!valid && !(q_ok && local.hwsched_cp_idle)) {
			local.failed_step = 18u;
			local.steps_completed = 17u;
			goto teardown_fail;
		}
	}
	if (local.steps_completed == 18u && local.hwsched_cp_idle &&
	    !stp->hfi_gpu_fault_seen && !stp->hfi_broken && !stp->dma_retained) {
		if (ops->skip_submit) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v86_submit skipped=1\n");
			venice_adreno_wait_us(ops, 30000u);
		} else if (venice_v86_hwsched_selftest_ex(ops, stp, &local, keep) && keep) {
			stp->cp_runs = true;
		}
	}
	if (!keep) {
		local.torn_down = (stp != NULL ? venice_adreno_teardown(ops, stp, true) : false);
	}
	goto out;

teardown_fail:
	local.torn_down = (stp != NULL ? venice_adreno_teardown(ops, stp, true) : false);

out:
	if (sum_out != NULL) {
		*sum_out = local;
	}
	return local.steps_completed;
}

static inline uint32_t
venice_adreno_probe_steps_ex(uint32_t max_step, uint32_t skip_mask, bool keep,
    const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *state_out, struct venice_adreno_probe_summary *sum_out)
{
	struct venice_adreno_state *stp = state_out;
	bool allocated = false;
	if (stp == NULL && max_step > 3u && ops != NULL &&
	    ops->alloc_mem != NULL && ops->free_mem != NULL) {
		stp = (struct venice_adreno_state *)ops->alloc_mem(ops->ctx, (uint32_t)sizeof(*stp));
		if (stp == NULL) {
			if (sum_out != NULL) {
				memset(sum_out, 0, sizeof(*sum_out));
			}
			return 0u;
		}
		allocated = true;
	}
	/* A temporary state has no persistent owner for a kept GPU. */
	uint32_t ret = venice_adreno_probe_steps_impl(max_step, skip_mask, keep && !allocated, ops, stp, sum_out);
	if (allocated) {
		ops->free_mem(ops->ctx, (uintptr_t)stp, (uint32_t)sizeof(*stp));
	}
	return ret;
}

static inline uint32_t
venice_adreno_probe_steps(uint32_t max_step, bool keep, const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *state_out, struct venice_adreno_probe_summary *sum_out)
{
	return venice_adreno_probe_steps_ex(max_step, 0u, keep, ops, state_out, sum_out);
}

static inline uint32_t
venice_adreno_probe_steps_ro(uint32_t max_step, const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_probe_summary *out)
{
	if (max_step > 3u) {
		max_step = 3u;
	}
	return venice_adreno_probe_steps_ex(max_step, 0u, false, ops, NULL, out);
}

#endif /* VENICE_ADRENO_PROBE_CORE_H */
