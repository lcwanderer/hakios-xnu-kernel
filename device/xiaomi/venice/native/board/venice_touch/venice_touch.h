/* SPDX-License-Identifier: MIT
 *
 * SM8950 ("venice", Xiaomi 18 M261DB) Stage D3b-v8 Goodix GT9926 SPI Probe & HID Bridge
 *
 * Extends D3b-v7 in an isolated package:
 *   - Fixes TLMM EGPIO ownership polarity per pinctrl-msm.ko / pinctrl-pebble.ko:
 *       gpio48..51 have bit 11 (0x800 EGPIO_PRESENT) = 1; bit 12 (0x1000 EGPIO_ENABLE)
 *       must be 1 for qcom,apps (APPS TLMM/QUP owns pad) and 0 for qcom,remote (eGPIO).
 *       v7 left bit 12=0, keeping gpio48..51 under remote ownership (io=(0,0,0,0)).
 *   - Adds CS output/input loopback check (CS_OUT=1 -> IN, CS_OUT=0 -> IN) and full hex
 *     io=(0x%x,0x%x,0x%x,0x%x) in VENICE-TOUCH-BB: telemetry.
 *   - Adds bounded non-DMA GENI SE FIFO ID-probe path when probe_id=1 && if_dis==0 &&
 *     SMMU blocks GPI DMA, with full SE register + TLMM restore and bit-bang fallback.
 *   - Keeps default Mode 1 and Mode 2 100% read-only.
 */
#ifndef HAKIOS_VENICE_TOUCH_H
#define HAKIOS_VENICE_TOUCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "venice_touch_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* 1. SM8950 Hardware Addresses & Live R207 / R240 / FDT Pinout               */
/* ========================================================================== */

#define VENICE_TOUCH_PHYS_QUP4_SE0      UINT64_C(0x00880000)
#define VENICE_TOUCH_PHYS_QUP4_SE0_FDT  UINT64_C(0x01a80000) /* android.fdt spi19@01a80000 (qupv3_id_4 SE0) */
#define VENICE_TOUCH_PHYS_QUP1_SE0_FDT  UINT64_C(0x00a80000)
#define VENICE_TOUCH_QUP_SE_SIZE        UINT64_C(0x00004000)

#define VENICE_TOUCH_PHYS_QUP1_WRAP     UINT64_C(0x00ac0000)
#define VENICE_TOUCH_PHYS_QUP2_WRAP     UINT64_C(0x008c0000)
#define VENICE_TOUCH_PHYS_QUP4_WRAP     UINT64_C(0x01ac0000)
#define VENICE_TOUCH_QUP_WRAP_SIZE      UINT64_C(0x00002000)

#define VENICE_TOUCH_PHYS_GPI_DMA4      UINT64_C(0x01a00000) /* android.fdt gpi_dma4: dma-controller@1a00000 */
#define VENICE_TOUCH_GPI_DMA4_SIZE      UINT64_C(0x00060000)
#define VENICE_TOUCH_PHYS_SMMU          UINT64_C(0x02e00000) /* android.fdt apps_smmu: apps-smmu@2e00000 */
#define VENICE_TOUCH_SMMU_SIZE          UINT64_C(0x00100000) /* 1 MiB covers num_pages(128)+num_cbs(87) = 0xd7000 */

#define VENICE_TOUCH_PHYS_CMD_DB        UINT64_C(0x81c60000) /* android.fdt aop_cmd_db_region@81c60000 */
#define VENICE_TOUCH_CMD_DB_SIZE        UINT64_C(0x00020000)
#define VENICE_TOUCH_PHYS_APPS_RSC_DRV2 UINT64_C(0x18920000) /* android.fdt apps_rsc drv-2 */
#define VENICE_TOUCH_APPS_RSC_SIZE      UINT64_C(0x00010000)
#define VENICE_TOUCH_RSC_TCS_OFFSET     0x0d00u              /* qcom,tcs-offset = <0xd00> */
#define VENICE_TOUCH_RSC_TCS_DISTANCE   0x02a0u              /* qcom,tcs-distance = <0x2a0> */

#define VENICE_TOUCH_PHYS_TLMM          UINT64_C(0x0f100000)
#define VENICE_TOUCH_TLMM_SIZE          UINT64_C(0x00200000)
#define VENICE_TOUCH_TLMM_STRIDE        0x00001000u

#define VENICE_TOUCH_PHYS_GCC           UINT64_C(0x00100000)
#define VENICE_TOUCH_GCC_SIZE           UINT64_C(0x001f4200)

/* Live R207 vs FDT / R240 TLMM pins (pinctrl-pebble.ko + pinctrl-msm.ko) */
#define VENICE_TOUCH_R207_GPIO_INT      121u
#define VENICE_TOUCH_R207_GPIO_RST      210u
#define VENICE_TOUCH_FDT_GPIO_RST       122u /* android.fdt goodix,reset-gpio */
#define VENICE_TOUCH_FDT_GPIO_INT       158u /* android.fdt goodix,irq-gpio */
#define VENICE_TOUCH_GPIO_SPI_MISO      48u  /* qup4_se0_l0 (func_sel=1) */
#define VENICE_TOUCH_GPIO_SPI_MOSI      49u  /* qup4_se0_l1 (func_sel=1) */
#define VENICE_TOUCH_GPIO_SPI_CLK       50u  /* qup4_se0_l2 (func_sel=1) */
#define VENICE_TOUCH_GPIO_SPI_CS        51u  /* qup4_se0_l3 (func_sel=1) */

#define VENICE_TLMM_PULL_NONE           0u
#define VENICE_TLMM_PULL_DOWN           1u
#define VENICE_TLMM_PULL_UP             3u
#define VENICE_TLMM_CFG_FUNC(f)         (((uint32_t)(f) & 0xfu) << 2)
#define VENICE_TLMM_CFG_DRIVE_MA(ma)    (((uint32_t)(((ma) / 2u) - 1u) & 0x7u) << 6)
#define VENICE_TLMM_CFG_OUTPUT          (1u << 9)
#define VENICE_TLMM_CFG_EGPIO_CAPABLE   (1u << 11) /* HW EGPIO_PRESENT (ro=1 on gpio48..51) */
#define VENICE_TLMM_CFG_EGPIO_ENABLE    (1u << 12) /* pinctrl-msm: 1=qcom,apps, 0=qcom,remote */

/* v50: SM8950 ("pebble") TLMM per-pin IRQ registers verified from shipping pinctrl-pebble.ko
 * (pebble_groups[158]) and pinctrl-msm.ko (msm_gpio_irq_set_type):
 *   - intr_target_bit = 8 (BITS[10:8] = 0x700), NOT bit 5! (r1018/r1019 bug left target=7!)
 *   - intr_target_kpss_val = 3 (3 << 8 = 0x300 = APPS/KPSS).
 *   - bits[7:5] are NOT intr_target on SM8950 and must be preserved untouched (0x040 in 0x742).
 *   - intr_polarity_bit = 1: 0=LEVEL_LOW; 1=LEVEL_HIGH, EDGE_RISING, EDGE_FALLING, EDGE_BOTH!
 *     (r1018/r1019 bug cleared bit 1 to 0 for EDGE_FALLING!) */
#define VENICE_TLMM_REG_CFG             0x0000u
#define VENICE_TLMM_REG_INOUT           0x0004u
#define VENICE_TLMM_REG_INTR_CFG        0x0008u
#define VENICE_TLMM_REG_INTR_STATUS     0x000cu
#define VENICE_TLMM_INTR_ENABLE         (1u << 0)
#define VENICE_TLMM_INTR_POL_CTL        (1u << 1) /* 0=level-low; 1=level-high / ALL edge modes */
#define VENICE_TLMM_INTR_DECT_SHIFT     2u
#define VENICE_TLMM_INTR_DECT_MASK      (3u << VENICE_TLMM_INTR_DECT_SHIFT)
#define VENICE_TLMM_INTR_DECT_LEVEL     0u
#define VENICE_TLMM_INTR_DECT_POSEDGE   1u
#define VENICE_TLMM_INTR_DECT_NEGEDGE   2u
#define VENICE_TLMM_INTR_DECT_DUALEDGE  3u
#define VENICE_TLMM_INTR_RAW_STATUS_EN  (1u << 4)
#define VENICE_TLMM_INTR_TARGET_SHIFT   8u
#define VENICE_TLMM_INTR_TARGET_MASK    (7u << VENICE_TLMM_INTR_TARGET_SHIFT)
#define VENICE_TLMM_INTR_TARGET_APPS    3u
#define VENICE_TLMM_INTR_STATUS_BIT     (1u << 0) /* W0C per pinctrl-msm.c */

/* vendor_boot-0-merged.dts: tlmm interrupts = <0x02 0x110 0x04> = GIC_ESPI #272 (LEVEL_HIGH) */
#define VENICE_TOUCH_TLMM_ESPI_NUM      272u
#define VENICE_TOUCH_GIC_ESPI_BASE      4096u
#define VENICE_TOUCH_TLMM_ESPI_INTID    (VENICE_TOUCH_GIC_ESPI_BASE + VENICE_TOUCH_TLMM_ESPI_NUM) /* 4368 */

/* pinctrl-pebble.ko pebble_pdc_map[69]: GPIO 158 -> PDC pin 126 -> GIC SPI 382 (INTID 414) */
#define VENICE_TOUCH_PHYS_PDC           UINT64_C(0x0b220000)
#define VENICE_TOUCH_PDC_SIZE           UINT64_C(0x00010000)
#define VENICE_TOUCH_GPIO158_PDC_PIN    126u
#define VENICE_TOUCH_GPIO158_PDC_SPI    (0x100u + VENICE_TOUCH_GPIO158_PDC_PIN) /* 382 */
#define VENICE_TOUCH_GPIO158_PDC_INTID  (32u + VENICE_TOUCH_GPIO158_PDC_SPI)    /* 414 */
#define VENICE_PDC_ENABLE_BANK(pin)     (0x10u + 4u * ((pin) / 32u)) /* legacy <0x110: NEVER access on SM8950 */
#define VENICE_PDC_VERSION_REG          0x1000u
#define VENICE_PDC_VERSION_3_2          0x00030200u
#define VENICE_PDC_IRQ_ENABLE_BIT       (1u << 3)
#define VENICE_PDC_IRQ_CFG(pin)         (0x110u + 4u * (pin))
#define VENICE_PDC_TYPE_LEVEL_LOW       0u /* qcom-pdc.ko .rodata+0x44c */
#define VENICE_PDC_TYPE_EDGE_FALLING    2u
#define VENICE_PDC_TYPE_LEVEL_HIGH      4u
#define VENICE_PDC_TYPE_EDGE_RISING     6u
#define VENICE_PDC_TYPE_EDGE_BOTH       7u

/* Read-only GICD peek base for VENICE-TOUCH-IRQ-DIAG telemetry (never written by touch driver) */
#define VENICE_TOUCH_PHYS_GICD          UINT64_C(0x17000000)
#define VENICE_TOUCH_GICD_SIZE          UINT64_C(0x00010000)

#define VENICE_TOUCH_IRQ_MODE_OFF       0u /* default: exact v47 polling */
#define VENICE_TOUCH_IRQ_MODE_ACTIVE    1u /* opt-in GPIO 158 IRQ-woken (+ TLMM latch fallback) */
#define VENICE_TOUCH_IRQ_MODE_RO        2u /* strict read-only GPIO 158 TLMM IRQ register audit */
#define VENICE_TOUCH_IRQ_TRIG_LEVEL_LOW 0u /* DT goodix,irq-gpio = <&tlmm 158 0x2008> */
#define VENICE_TOUCH_IRQ_TRIG_FALLING   1u /* DT goodix,irq-flags = <0x02> (default) */

/* ========================================================================== */
/* 2. SM8950 SPMI V8 PMIC Arbiter & Exact PMH0101 LDO PIDs (R240 Verified)    */
/* ========================================================================== */

#define VENICE_SPMI_PHYS_CORE           UINT64_C(0x0c400000)
#define VENICE_SPMI_PHYS_CHNL_MAP       UINT64_C(0x0c403000)
#define VENICE_SPMI_PHYS_OBSERVER       UINT64_C(0x0c4c0000)
#define VENICE_SPMI_CORE_SIZE           UINT64_C(0x00003000)
#define VENICE_SPMI_CHNL_MAP_SIZE       UINT64_C(0x00008000)
#define VENICE_SPMI_OBSERVER_SIZE       UINT64_C(0x00010000)

#define VENICE_SPMI_ARB_VERSION         0x0000u
#define VENICE_SPMI_ARB_VERSION_V8      0x80000000u
#define VENICE_SPMI_ARB_FEATURES        0x0004u
#define VENICE_SPMI_MAX_CHANNELS        2048u
#define VENICE_SPMI_V8_OBS_STRIDE       0x0020u
#define VENICE_SPMI_MAX_SID_PROBES      64u
#define VENICE_SPMI_MAX_LDO_LIST        24u

#define VENICE_SPMI_OBS_COMMAND         0x0000u
#define VENICE_SPMI_OBS_STATUS          0x0008u
#define VENICE_SPMI_OBS_DATA0           0x0018u
#define VENICE_SPMI_OBS_DATA1           0x001cu

#define VENICE_SPMI_CMD_READ            (1u << 27)
#define VENICE_SPMI_STATUS_DONE         (1u << 0)
#define VENICE_SPMI_STATUS_FAILURE      (1u << 1)
#define VENICE_SPMI_STATUS_DENIED       (1u << 2)
#define VENICE_SPMI_STATUS_DROPPED      (1u << 3)
#define VENICE_SPMI_POLL_ITERS          200u
#define VENICE_SPMI_POLL_STEP_US        10u

#define VENICE_PMIC_SID_PMH0101         0x01u
#define VENICE_PMIC_PID_L2B_AVDD        0xc2u
#define VENICE_PMIC_PID_L10B_IOVDD      0xcau
#define VENICE_PMIC_VREG_TYPE_REG       0x04u
#define VENICE_PMIC_VREG_STATUS1_REG    0x08u
#define VENICE_PMIC_VREG_VSET_LB_REG    0x40u
#define VENICE_PMIC_VREG_MODE_REG       0x45u
#define VENICE_PMIC_VREG_ENABLE_REG     0x46u
#define VENICE_PMIC_VREG_TYPE_LDO       0x04u
#define VENICE_PMIC_VREG_READY_BIT      (1u << 7)
#define VENICE_PMIC_VREG_ENABLE_BIT     (1u << 7)

/* ========================================================================== */
/* 3. SM8950 cmd-db (0x81c60000) & RPMh apps_rsc_drv2 (0x18920000)            */
/* ========================================================================== */

#define VENICE_CMD_DB_SLAVES            8u
#define VENICE_CMD_DB_MAX_ENTRIES       512u
#define VENICE_CMD_DB_KIND_VRM          4u
#define VENICE_VRM_VOLTAGE_OFF          0x0u
#define VENICE_VRM_ENABLE_OFF           0x4u
#define VENICE_VRM_MODE_OFF             0x8u
#define VENICE_PMIC5_LDO_MODE_HPM       7u

#define VENICE_RSC_DRV_ID               0x0000u
#define VENICE_TCS_IRQ_ENABLE           0x0000u
#define VENICE_TCS_IRQ_STATUS           0x0004u
#define VENICE_TCS_IRQ_CLEAR            0x0008u
#define VENICE_TCS_CONTROL_ENABLE       (1u << 16)
#define VENICE_TCS_CONTROL_TRIGGER      (1u << 24)
#define VENICE_TCS_MSGID_WRITE4         0x10108u /* MSGID_WRITE_4_BYTES | MSGID_RESPONSE */
#define VENICE_RPMH_MAX_CMDS            16u
#define VENICE_RPMH_POLL_ITERS          2000u

/* ========================================================================== */
/* 4. SM8950 gpi_dma4 @ 0x01a00000 (sm6350-gpi-dma) & APPS SMMU @ 0x02e00000   */
/* ========================================================================== */

/* gpi.ko subtracts ee_offset=0x10000 from 0x20000 => GPII(n) base is 0x10000 + 0x4000*n */
#define VENICE_GPI_GPII_BASE(n)         (0x10000u + 0x4000u * (n)) /* 0x10000 for GPII0 */
#define VENICE_GPI_CH_CNTXT_REG(n, k, r) (VENICE_GPI_GPII_BASE(n) + 0x0000u + 0x80u * (k) + 4u * (r)) /* gpi.c:71 */
#define VENICE_GPI_CH_CNTXT_0(n, k)     VENICE_GPI_CH_CNTXT_REG(n, k, 0u)
#define VENICE_GPI_CH_QOS(n, k)         (VENICE_GPI_GPII_BASE(n) + 0x005cu + 0x80u * (k)) /* gpi.c:206 */
#define VENICE_GPI_CH_SCRATCH_0(n, k)   (VENICE_GPI_GPII_BASE(n) + 0x0060u + 0x80u * (k)) /* gpi.c:209 */
#define VENICE_GPI_CH_SCRATCH(n, k, s)  (VENICE_GPI_GPII_BASE(n) + 0x0060u + 0x80u * (k) + 4u * (s)) /* gpi.c:209,217-219 */
#define VENICE_GPI_EV_CNTXT_REG(n, e, r) (VENICE_GPI_GPII_BASE(n) + 0x1000u + 0x80u * (e) + 4u * (r)) /* gpi.c:107 */
#define VENICE_GPI_EV_CNTXT_0(n, e)     VENICE_GPI_EV_CNTXT_REG(n, e, 0u)
/* v43: every GPI offset below is cited against Linux source/gpi.c (commit 19ccdec1) with the
 * 0x10000 sm6350 ee_offset already subtracted (gpi.c:71 GPII_n_CH_k_CNTXT_0_OFFS = 0x20000+...). */
/* CH ctx gpi.c:71, QOS gpi.c:206, SCRATCH_0..3 gpi.c:209,217-219, EV ctx gpi.c:107,
 * CNTXT_n register index = byte offset / 4 (gpi.c:121-136, CNTXT_4_RING_RP_LSB = 0x10). */
#define VENICE_GPI_CNTXT_RING_RP_LSB    4u  /* gpi.c:126 CNTXT_4_RING_RP_LSB = 0x10 */
#define VENICE_GPI_CH_DOORBELL(n, k)    (VENICE_GPI_GPII_BASE(n) + 0x2000u + 0x08u * (k)) /* gpi.c:89 */
/* DB_HI = DB + (CNTXT_5 - CNTXT_4) = DB + 4 (gpi.c:1276 ch, gpi.c:1310 ev) */
#define VENICE_GPI_CH_DOORBELL_HI(n, k) (VENICE_GPI_CH_DOORBELL(n, k) + 4u)
#define VENICE_GPI_EV_DOORBELL(n, e)    (VENICE_GPI_GPII_BASE(n) + 0x2100u + 0x08u * (e)) /* gpi.c:138 (v42 used 0x10 stride) */
#define VENICE_GPI_EV_DOORBELL_HI(n, e) (VENICE_GPI_EV_DOORBELL(n, e) + 4u)
/* v43: GSI_STATUS (+0x3000), SRC_IEOB_STATUS (+0x30b0) and ERROR_LOG_CLR (+0x3210) removed: they are
 * UNSOURCED for QUP GPI (only IPA GSI defines them). Never read or written in v43. */
#define VENICE_GPI_CH_CMD(n)            (VENICE_GPI_GPII_BASE(n) + 0x3008u) /* gpi.c:90 */
#define VENICE_GPI_EV_CH_CMD(n)         (VENICE_GPI_GPII_BASE(n) + 0x3010u) /* gpi.c:139 */
#define VENICE_GPI_TYPE_IRQ(n)          (VENICE_GPI_GPII_BASE(n) + 0x3080u) /* gpi.c:150 */
#define VENICE_GPI_TYPE_IRQ_MSK(n)      (VENICE_GPI_GPII_BASE(n) + 0x3088u) /* gpi.c:153 */
#define VENICE_GPI_SRC_GPII_CH_IRQ(n)   (VENICE_GPI_GPII_BASE(n) + 0x3090u) /* gpi.c:161 */
#define VENICE_GPI_SRC_EV_CH_IRQ(n)     (VENICE_GPI_GPII_BASE(n) + 0x3094u) /* gpi.c:162 */
#define VENICE_GPI_SRC_CH_IRQ_MSK(n)    (VENICE_GPI_GPII_BASE(n) + 0x3098u) /* gpi.c:165 */
#define VENICE_GPI_SRC_EV_IRQ_MSK(n)    (VENICE_GPI_GPII_BASE(n) + 0x309cu) /* gpi.c:169 */
#define VENICE_GPI_SRC_CH_IRQ_CLR(n)    (VENICE_GPI_GPII_BASE(n) + 0x30a0u) /* gpi.c:172 */
#define VENICE_GPI_SRC_EV_IRQ_CLR(n)    (VENICE_GPI_GPII_BASE(n) + 0x30a4u) /* gpi.c:173 */
#define VENICE_GPI_SRC_IEOB_MSK(n)      (VENICE_GPI_GPII_BASE(n) + 0x30b8u) /* gpi.c:176 */
#define VENICE_GPI_SRC_IEOB_CLR(n)      (VENICE_GPI_GPII_BASE(n) + 0x30c0u) /* gpi.c:179 */
#define VENICE_GPI_SRC_IEOB_CLR_BIT     (1u << 0)                           /* gpi.c:740,1125 BIT(0) */
#define VENICE_GPI_GLOB_IRQ_STTS(n)     (VENICE_GPI_GPII_BASE(n) + 0x3100u) /* gpi.c:180 */
#define VENICE_GPI_GLOB_IRQ_EN(n)       (VENICE_GPI_GPII_BASE(n) + 0x3108u) /* gpi.c:184 */
#define VENICE_GPI_GLOB_IRQ_CLR(n)      (VENICE_GPI_GPII_BASE(n) + 0x3110u) /* gpi.c:185 */
/* v42 named these GSI_IRQ_*; upstream names them GPII_IRQ_* (gpi.c:186,189,192). */
#define VENICE_GPI_GPII_IRQ_STTS(n)     (VENICE_GPI_GPII_BASE(n) + 0x3118u) /* gpi.c:186 */
#define VENICE_GPI_GPII_IRQ_EN(n)       (VENICE_GPI_GPII_BASE(n) + 0x3120u) /* gpi.c:189 */
#define VENICE_GPI_GPII_IRQ_CLR(n)      (VENICE_GPI_GPII_BASE(n) + 0x3128u) /* gpi.c:192 */
#define VENICE_GPI_CNTXT_INTSET(n)      (VENICE_GPI_GPII_BASE(n) + 0x3180u) /* gpi.c:195 */
#define VENICE_GPI_MSI_BASE_LSB(n)      (VENICE_GPI_GPII_BASE(n) + 0x3188u) /* gpi.c:198 */
#define VENICE_GPI_MSI_BASE_MSB(n)      (VENICE_GPI_GPII_BASE(n) + 0x318cu) /* gpi.c:199 */
#define VENICE_GPI_ERROR_LOG(n)         (VENICE_GPI_GPII_BASE(n) + 0x3200u) /* gpi.c:203; cleared by writing 0 (gpi.c:661,819) */
#define VENICE_GPI_CNTXT_SCRATCH_0(n)   (VENICE_GPI_GPII_BASE(n) + 0x3400u) /* gpi.c:200 */
#define VENICE_GPI_CNTXT_SCRATCH_1(n)   (VENICE_GPI_GPII_BASE(n) + 0x3404u) /* gpi.c:201 */
#define VENICE_GPI_RO_PROBE_GPII_MAX    5u  /* design §4.3: GPII n = 0..4 (mask 0x1f) */

#define VENICE_GSI_CH_CMD_ALLOC         0x00u /* gpi.c:97,146 */
#define VENICE_GSI_CH_CMD_START         0x01u /* gpi.c:98 */
#define VENICE_GSI_CH_CMD_STOP          0x02u /* gpi.c:99 */
#define VENICE_GSI_CH_CMD_RESET         0x09u /* gpi.c:100,147 */
#define VENICE_GSI_CH_CMD_DEALLOC       0x0au /* gpi.c:101,148 */
#define VENICE_GSI_STATE_NOT_ALLOC      0u
#define VENICE_GSI_STATE_ALLOCATED      1u
#define VENICE_GSI_STATE_STARTED        2u
#define VENICE_GSI_STATE_STOPPED        3u

/* TRE dword3 flags, gpi.c:26-31 (v42 had IEOB=b9, IEOT=b10, "EOT"=b11: all off by one / misnamed) */
#define VENICE_GPI_TRE_CHAIN            (1u << 0)     /* gpi.c:26 TRE_FLAGS_CHAIN */
#define VENICE_GPI_TRE_IEOB             (1u << 8)     /* gpi.c:27 TRE_FLAGS_IEOB */
#define VENICE_GPI_TRE_IEOT             (1u << 9)     /* gpi.c:28 TRE_FLAGS_IEOT */
#define VENICE_GPI_TRE_BEI              (1u << 10)    /* gpi.c:29 TRE_FLAGS_BEI */
#define VENICE_GPI_TRE_LINK             (1u << 11)    /* gpi.c:30 TRE_FLAGS_LINK */
#define VENICE_GPI_TRE_TYPE_DMA         (0x10u << 16) /* gpi.c:20, TYPE field GENMASK(23,16) gpi.c:31 */
#define VENICE_GPI_TRE_TYPE_DMA_IMM     (0x11u << 16) /* gpi.c:21 */
#define VENICE_GPI_TRE_TYPE_GO          (0x20u << 16) /* gpi.c:22 */
#define VENICE_GPI_TRE_TYPE_CONFIG0     (0x22u << 16) /* gpi.c:23 */
#define VENICE_GPI_SPI_GO_CMD_TX        1u            /* SPI_TX=1 qcom-gpi-dma.h:15 */
#define VENICE_GPI_SPI_GO_CMD_DUPLEX    3u            /* GO dw0 CMD GENMASK(4,0) gpi.c:47; SPI_DUPLEX=3 qcom-gpi-dma.h:16-18 */

/* Transfer-completion event (struct xfer_compl_event, gpi.c:242-249), 16 B:
 *   dw0/dw1 = ptr, dw2 = length[23:0] | code[31:24], dw3 = status[15:0] | type[23:16] | chid[31:24]. */
#define VENICE_GPI_EV_TYPE_XFER_COMPL   0x22u /* gpi.c:276 XFER_COMPLETE_EV_TYPE */
#define VENICE_GPI_EV_TYPE_STALE        0xffu /* gpi.c:279 STALE_EV_TYPE */
#define VENICE_GPI_EV_CODE_SUCCESS      1u    /* gpi.c:226 MSM_GPI_TCE_SUCCESS */
#define VENICE_GPI_EV_CODE_EOT          2u    /* gpi.c:227 MSM_GPI_TCE_EOT */
#define VENICE_GPI_EV_CODE_EOB          4u    /* gpi.c:228 MSM_GPI_TCE_EOB */
#define VENICE_GPI_EV_CODE_UNEXP_ERR    16u   /* gpi.c:229 MSM_GPI_TCE_UNEXP_ERR */
#define VENICE_GPI_EV_DW2_CODE(d)       (((d) >> 24) & 0xffu)
#define VENICE_GPI_EV_DW2_LEN(d)        ((d) & 0xffffffu)
#define VENICE_GPI_EV_DW3_TYPE(d)       (((d) >> 16) & 0xffu)
#define VENICE_GPI_EV_DW3_CHID(d)       (((d) >> 24) & 0xffu)
#define VENICE_GPI_TX_CHID              0u    /* gpi.c:235 GPI_TX_CHAN */
#define VENICE_GPI_RX_CHID              1u    /* gpi.c:236 GPI_RX_CHAN */

#define VENICE_SMMU_SCR0                0x0000u
#define VENICE_SMMU_SCR0_CLIENTPD       (1u << 0)
#define VENICE_SMMU_SCR0_USFCFG         (1u << 10)
#define VENICE_SMMU_IDR0                0x0020u
#define VENICE_SMMU_IDR1                0x0024u
#define VENICE_SMMU_IDR2                0x0028u
#define VENICE_SMMU_SGFSR               0x0048u /* arm-smmu.h:83 */
#define VENICE_SMMU_SGFSYNR0            0x0050u /* arm-smmu.h:86 */
#define VENICE_SMMU_SGFSYNR1            0x0054u /* arm-smmu.h:87 */
#define VENICE_SMMU_SGFSYNR2            0x0058u /* arm-smmu.h:88 */
#define VENICE_SMMU_SMR(n)              (0x0800u + 4u * (n))
#define VENICE_SMMU_S2CR(n)             (0x0c00u + 4u * (n))
#define VENICE_SMMU_SMR_VALID           (1u << 31)
#define VENICE_SMMU_S2CR_TYPE_SHIFT     16u
#define VENICE_SMMU_S2CR_TYPE_MASK      (3u << 16)
#define VENICE_SMMU_S2CR_TYPE_TRANS     0u
#define VENICE_SMMU_S2CR_TYPE_BYPASS    1u
#define VENICE_SMMU_S2CR_TYPE_FAULT     2u
#define VENICE_SMMU_S2CR_CBNDX_MASK     0xffu
#define VENICE_SMMU_GR1_CBAR(cb)        (0x1000u + 4u * (cb))
#define VENICE_SMMU_GR1_CBA2R(cb)       (0x1800u + 4u * (cb))
#define VENICE_SMMU_CBAR_STAGE_1        0x0001f300u /* exact venice_hfi_disp / wifi Stage-1 */
#define VENICE_SMMU_CBAR_BYPASS_S1      0x0001f000u /* matches USB cb=5 / UFS cb=2 on anoc_1_qtb */
#define VENICE_SMMU_CBA2R_VA64          0x00000001u
#define VENICE_SMMU_CB_SCTLR            0x0000u
#define VENICE_SMMU_CB_TCR2             0x0010u
#define VENICE_SMMU_CB_TTBR0_LO         0x0020u
#define VENICE_SMMU_CB_TTBR0_HI         0x0024u
#define VENICE_SMMU_CB_TTBR1_LO         0x0028u
#define VENICE_SMMU_CB_TTBR1_HI         0x002cu
#define VENICE_SMMU_CB_TCR              0x0030u
#define VENICE_SMMU_CB_MAIR0            0x0038u
#define VENICE_SMMU_CB_MAIR1            0x003cu
#define VENICE_SMMU_CB_FSR              0x0058u /* arm-smmu.h:200 */
#define VENICE_SMMU_CB_FAR_LO           0x0060u /* arm-smmu.h:226 (64-bit FAR) */
#define VENICE_SMMU_CB_FAR_HI           0x0064u /* arm-smmu.h:226 upper half */
#define VENICE_SMMU_CB_FSYNR0           0x0068u /* arm-smmu.h:228 */
#define VENICE_SMMU_CB_TLBIASID         0x0610u
#define VENICE_SMMU_CB_TLBSYNC          0x07f0u
#define VENICE_SMMU_CB_TLBSTATUS        0x07f4u
#define VENICE_SMMU_CB_SCTLR_M          (1u << 0)
#define VENICE_SMMU_CB_SCTLR_EN_VAL     0x00001127u /* M|TRE|AFE|CFRE|HUPCF|SHCFG (CFIE=0, CFCFG=0) */
#define VENICE_SMMU_CB_SCTLR_BYP_VAL    0x00000020u /* CFRE=1, M=0 (non-translating bypass CB) */
#define VENICE_SMMU_TCR_T0SZ_36         28u
#define VENICE_SMMU_TCR_36_BITS         0x0080351cu /* T0SZ=28 (36-bit VA), 4 KiB granule */
#define VENICE_SMMU_TCR2_VAL            0x00038011u /* PS=1 36b, AS=1 16b ASID, SEP=7 */
#define VENICE_SMMU_MAIR0_VAL           0xf404ff44u /* Attr0=0x44 Normal-NC, Attr1=0xff WBWA, Attr2=0x04 Dev */
#define VENICE_SMMU_CB_FSR_ALL          0xc00001feu /* fault bits (excludes RO FORMAT=2 bit 10 = 0x400) */
#define VENICE_PTE_TABLE                UINT64_C(0x3)
#define VENICE_PTE_L3_NC_FLAGS          UINT64_C(0xe43) /* PAGE|Attr0(NC)|AP_RW_ALL|SH_OUTER|AF|nG */
#define VENICE_PTE_L3_WBWA_FLAGS        UINT64_C(0xf47) /* PAGE|Attr1(WBWA)|AP_RW_ALL|SH_INNER|AF|nG */
#define VENICE_TOUCH_GPI_IOVA_BASE      UINT64_C(0x96000000) /* 36b: L1=2, L2=176, L3=0..3; disjoint from HFI/Wi-Fi/USB */
#define VENICE_GPI_SPI_HZ_FAST          9600000u /* div=2 @ 19.2 MHz XO = 9.6 MHz (<= 15 MHz GT9926 max) */
#define VENICE_GPI_DMA_BUF_LEN          2048u
#define VENICE_GPI_DMA_CONSEC_ERR_MAX   3u
#define VENICE_GPI_CONFIG0_PACK_EN      ((1u << 24) | (1u << 25)) /* TX_PACK b24 | RX_PACK b25 (gpi.c:39-40) */
#define VENICE_SMMU_SID_GPI_DMA4        0x0136u
#define VENICE_SMMU_SID_QUP4_WRAP       0x0123u

/* ========================================================================== */
/* 5. SM8950 GCC (0x00100000) QUP Clock CBCR, Vote & RCG Offsets              */
/* ========================================================================== */

#define VENICE_GCC_CBCR_CLK_OFF         (1u << 31)
#define VENICE_GCC_RCG_CMD_UPDATE       (1u << 0)
#define VENICE_GCC_RCG_CMD_ROOT_OFF     (1u << 31)
#define VENICE_GCC_RCG_CFG_XO_19M2      0x00000000u
#define VENICE_GCC_RCG_CFG_MASK         0x0000371fu
#define VENICE_GCC_VOTE_POLL_ITERS      200u
#define VENICE_GCC_VOTE_POLL_STEP_US    10u

#define VENICE_GCC_QUP4_S0_CBCR         0x000a9004u
#define VENICE_GCC_QUP4_S0_CMD_RCGR     0x000a9014u
#define VENICE_GCC_QUP4_S0_CFG_RCGR     0x000a9018u
#define VENICE_GCC_QUP4_M_AHB_CBCR      0x00023548u
#define VENICE_GCC_QUP4_S_AHB_CBCR      0x0002354cu
#define VENICE_GCC_QUP4_CORE_CBCR       0x00023550u
#define VENICE_GCC_QUP4_CORE2X_CBCR     0x00023564u
#define VENICE_GCC_QUP4_VOTE_REG        0x00052018u
#define VENICE_GCC_QUP4_VOTE_M_AHB      (1u << 22)
#define VENICE_GCC_QUP4_VOTE_S_AHB      (1u << 23)
#define VENICE_GCC_QUP4_VOTE_CORE       (1u << 24)
#define VENICE_GCC_QUP4_VOTE_CORE2X     (1u << 25)
#define VENICE_GCC_QUP4_VOTE_S0         (1u << 26)
#define VENICE_GCC_QUP4_VOTE_MASK       (VENICE_GCC_QUP4_VOTE_M_AHB | \
                                         VENICE_GCC_QUP4_VOTE_S_AHB | \
                                         VENICE_GCC_QUP4_VOTE_CORE | \
                                         VENICE_GCC_QUP4_VOTE_CORE2X | \
                                         VENICE_GCC_QUP4_VOTE_S0)

#define VENICE_GCC_QUP1_S0_CBCR         0x00018004u
#define VENICE_GCC_QUP1_S0_CMD_RCGR     0x00018014u
#define VENICE_GCC_QUP1_S0_CFG_RCGR     0x00018018u
#define VENICE_GCC_QUP1_M_AXI_CBCR      0x00023140u
#define VENICE_GCC_QUP1_S_AHB_CBCR      0x00023144u
#define VENICE_GCC_QUP1_CORE_CBCR       0x00023148u
#define VENICE_GCC_QUP1_CORE2X_CBCR     0x0002315cu
#define VENICE_GCC_QUP1_VOTE_REG        0x00052008u
#define VENICE_GCC_QUP1_VOTE_MASK       0x007c0000u

#define VENICE_GCC_QUP2_S0_CBCR         0x0001e004u
#define VENICE_GCC_QUP2_S0_CMD_RCGR     0x0001e014u
#define VENICE_GCC_QUP2_S0_CFG_RCGR     0x0001e018u
#define VENICE_GCC_QUP2_M_AHB_CBCR      0x00023298u
#define VENICE_GCC_QUP2_S_AHB_CBCR      0x0002329cu
#define VENICE_GCC_QUP2_CORE_CBCR       0x000232a0u
#define VENICE_GCC_QUP2_CORE2X_CBCR     0x000232b4u
#define VENICE_GCC_QUP2_VOTE_REG        0x00052010u
#define VENICE_GCC_QUP2_VOTE_MASK       0x0000001fu

/* ========================================================================== */
/* 6. QUP Wrapper & GENI Serial Engine Register Map                           */
/* ========================================================================== */

#define VENICE_QUP_HW_VER_REG           0x0004u /* qcom-geni-se.c:188 QUPV3_HW_VER_REG (wrapper) */

#define VENICE_GENI_FORCE_DEFAULT       0x0020u
#define VENICE_GENI_OUTPUT_CTRL         0x0024u /* geni-se.h:87 */
#define VENICE_GENI_CGC_CTRL            0x0028u /* qcom-geni-se.c:205 */
#define VENICE_GENI_STATUS              0x0040u /* geni-se.h:88 */
#define VENICE_GENI_SER_M_CLK_CFG       0x0048u /* geni-se.h:89 */
#define VENICE_GENI_IF_DISABLE_RO       0x0064u /* geni-se.h:92 */
#define VENICE_GENI_FW_REVISION_RO      0x0068u /* geni-se.h:93 */
#define VENICE_GENI_S_FW_REVISION_RO    0x006cu
#define VENICE_GENI_CLK_SEL             0x007cu /* geni-se.h:95 */

#define VENICE_SPI_CPHA                 0x0224u
#define VENICE_SPI_LOOPBACK             0x022cu
#define VENICE_SPI_CPOL                 0x0230u
#define VENICE_SPI_DEMUX_OUTPUT_INV     0x024cu
#define VENICE_SPI_DEMUX_SEL            0x0250u
#define VENICE_GENI_BYTE_GRAN           0x0254u
#define VENICE_GENI_DMA_MODE_EN         0x0258u /* geni-se.h:97 */
#define VENICE_SPI_TRANS_CFG            0x025cu
#define VENICE_GENI_TX_PACKING_CFG0     0x0260u
#define VENICE_GENI_TX_PACKING_CFG1     0x0264u
#define VENICE_SPI_WORD_LEN             0x0268u
#define VENICE_SPI_TX_TRANS_LEN         0x026cu
#define VENICE_SPI_RX_TRANS_LEN         0x0270u
#define VENICE_SPI_DELAY_COUNTERS       0x0278u
#define VENICE_GENI_RX_PACKING_CFG0     0x0284u
#define VENICE_GENI_RX_PACKING_CFG1     0x0288u

#define VENICE_GENI_M_CMD0              0x0600u
#define VENICE_GENI_M_CMD_CTRL          0x0604u
#define VENICE_GENI_M_IRQ_STATUS        0x0610u
#define VENICE_GENI_M_IRQ_EN            0x0614u /* geni-se.h:101 */
#define VENICE_GENI_M_IRQ_CLEAR         0x0618u /* geni-se.h:102 */
#define VENICE_GENI_S_IRQ_CLEAR         0x0648u /* geni-se.h:111 */
/* M_IRQ_EN bits masked by geni_se_select_gpi_mode (qcom-geni-se.c:447-449) */
#define VENICE_GENI_M_CMD_DONE_EN       (1u << 0)  /* geni-se.h:214 */
#define VENICE_GENI_M_RX_FIFO_WM_EN     (1u << 26) /* geni-se.h:234 */
#define VENICE_GENI_M_RX_FIFO_LAST_EN   (1u << 27) /* geni-se.h:235 */
#define VENICE_GENI_M_TX_FIFO_WM_EN     (1u << 30) /* geni-se.h:238 */
#define VENICE_GENI_M_IRQ_GPI_MASK      (VENICE_GENI_M_CMD_DONE_EN | VENICE_GENI_M_RX_FIFO_WM_EN | \
                                         VENICE_GENI_M_RX_FIFO_LAST_EN | VENICE_GENI_M_TX_FIFO_WM_EN)

#define VENICE_GENI_TX_FIFO             0x0700u
#define VENICE_GENI_RX_FIFO             0x0780u
#define VENICE_GENI_TX_FIFO_STATUS      0x0800u
#define VENICE_GENI_RX_FIFO_STATUS      0x0804u
#define VENICE_GENI_TX_WATERMARK        0x080cu
#define VENICE_GENI_RX_WATERMARK        0x0810u
#define VENICE_GENI_RX_RFR_WATERMARK    0x0814u
#define VENICE_GENI_IOS                 0x0908u

#define VENICE_SE_DMA_TX_IRQ_CLR        0x0c44u /* geni-se.h:130 */
#define VENICE_SE_DMA_RX_IRQ_CLR        0x0d44u /* geni-se.h:143 */
#define VENICE_SE_GSI_EVENT_EN          0x0e18u /* geni-se.h:151 */
#define VENICE_SE_IRQ_EN                0x0e1cu /* geni-se.h:152 */
/* GSI_EVENT_EN bits DMA_RX|DMA_TX|GENI_M|GENI_S (qcom-geni-se.c:262-265) */
#define VENICE_SE_GSI_EVENT_EN_ALL      0x0fu
#define VENICE_GENI_DMA_MODE_EN_BIT     (1u << 0)  /* geni-se.h:191 */
#define VENICE_SE_DMA_IF_EN_RO          0x0e20u /* geni-se.h:153 (read-only; v43 RO probe only) */
#define VENICE_SE_HW_PARAM_0            0x0e24u /* geni-se.h:154 */
#define VENICE_SE_HW_PARAM_1            0x0e28u /* geni-se.h:155 */
#define VENICE_SE_DMA_GENERAL_CFG       0x0e30u

#define VENICE_GENI_PROTO_SPI           1u
#define VENICE_GENI_STATUS_M_ACTIVE     (1u << 0)
#define VENICE_GENI_IF_DISABLE_FIFO     (1u << 0)
#define VENICE_GENI_SER_CLK_EN          (1u << 0)

#define VENICE_GENI_M_CMD_DONE          (1u << 0)
#define VENICE_GENI_M_CMD_CANCEL        (1u << 4)
#define VENICE_GENI_M_CMD_ABORT         (1u << 5)
#define VENICE_GENI_M_ERRORS            ((1u << 1) | (1u << 2) | (1u << 3) | \
                                         (1u << 24) | (1u << 25) | (1u << 28) | (1u << 29))
#define VENICE_GENI_SPI_FULL_DUPLEX     (3u << 27)
#define VENICE_GENI_SPI_RX_ONLY         (2u << 27)

/* ========================================================================== */
/* 7. Goodix GT9926 Probe Registers & Bridge Constants                        */
/* ========================================================================== */

#define GT9926_REG_CHIP_ID_PROBE        0x00010010u
#define GT9926_CHIP_ID_PROBE_LEN        16u
#define GT9926_IC_INFO_MISC_MIN_LEN     40u
#define GT9926_MAX_SPI_XFER_BYTES       (GT9926_SPI_READ_HDR_LEN + GT9926_IC_INFO_MAX_LEN)

/* Stage D3b-v15 THP raw capacitive frame constants (goodix_core_9926.ko brld_get_framedata) */
#define GT9926_THP_MAX_FRAME_LEN        2500u
#define GT9926_THP_MAX_SPI_XFER_BYTES   (GT9926_SPI_READ_HDR_LEN + GT9926_THP_MAX_FRAME_LEN) /* 2508 */
#define GT9926_THP_SPI_BUF_BYTES        2560u
#define GT9926_THP_MAX_DRV              32u
#define GT9926_THP_MAX_SEN              64u
#define GT9926_THP_MAX_CELLS            1024u
#define GT9926_THP_MAX_PEAKS            5u
#define GT9926_THP_DEFAULT_DRV          16u
#define GT9926_THP_DEFAULT_SEN          35u
#define GT9926_THP_DEFAULT_HEAD_LEN     16u
#define GT9926_THP_SUB_HDR_LEN          8u
#define GT9926_THP_CAL_FRAMES           8u
#define GT9926_THP_MIN_THRESH           120
#define GT9926_THP_AUTO_MAX_THRESH      220
#define GT9926_THP_MDIFF_THRESH         80
#define GT9926_THP_NMS_RADIUS           3
#define GT9926_THP_MERGE_DIST_SQ_Q4     3136 /* (3.5 * 16)^2 = 56^2 = 3136 */
#define GT9926_THP_MATCH_RADIUS         18000u
/* v47: recalibrated high-speed (~1.09 ms @ 9.6 MHz GPI DMA) THP defaults */
#define GT9926_THP_DMA_MIN_TH           70
#define GT9926_THP_DMA_MIN_TH_DN        38
#define GT9926_THP_DMA_EDGE_ENE         180
#define GT9926_THP_DMA_PALM_AREA        36u
#define GT9926_THP_DMA_DEB_MS           10u
#define GT9926_THP_DMA_JITTER           44u
#define GT9926_THP_DMA_MAX_RETRIES      2u
#define GT9926_THP_DMA_FAST_BIRTH_ENE   380
#define GT9926_THP_DMA_FAST_BIRTH_AREA  3u
#define GT9926_CMD_HTC_IDLE_CTRL        0x9fu

/* goodix_core_9926.ko brl_send_cmd (0x6728) & goodix_htc_enable_touch_coord (0x25a18) */
#define GT9926_CMD_BUF_LEN              16u
#define GT9926_CMD_MAX_DATA_LEN         10u /* 2B state/ack + 1B len + 1B cmd + <=10B data + 2B cksum */
#define GT9926_CMD_HTC_TOUCH_RAW        0x90u
#define GT9926_CMD_HTC_TOUCH_COORD      0x91u
#define GT9926_CMD_HTC_EMPTY_INT        0x8eu
#define GT9926_CMD_HTC_SCAN_RATE        0x9du
#define GT9926_CMD_ACK_IDLE             0x00u
#define GT9926_CMD_ACK_ERROR            0x01u
#define GT9926_CMD_ACK_BUF_OVERFLOW     0x02u
#define GT9926_CMD_ACK_BUSY             0x03u
#define GT9926_CMD_ACK_OK               0x80u
#define GT9926_CMD_RETRY_MAX            6u
#define GT9926_CMD_ACK_POLL_MAX         6u
#define GT9926_ZERO_IRQ_REASSERT_THRESH 4u

#define VENICE_TOUCH_MAX_POLL_ITERS     500u
#define VENICE_TOUCH_MAX_READ_FAILS     32u
#define VENICE_TOUCH_SILENT_MOST_US     250000u

#define VENICE_TOUCH_FLIP_X             (1u << 0)
#define VENICE_TOUCH_FLIP_Y             (1u << 1)

#define VENICE_HAKIOS_HID_ADD           1u
#define VENICE_HAKIOS_HID_REPORT        2u
#define VENICE_HAKIOS_HID_REMOVE        3u
#define VENICE_TOUCH_HID_DEVICE_ID      0x99260001u
#define VENICE_TOUCH_HID_REPORT_ID      0x01u
#define VENICE_TOUCH_HID_REPORT_BYTES   (2u + 5u * GT9926_MAX_TOUCHES)

#define VENICE_TOUCH_OK                 0
#define VENICE_TOUCH_ERR_INVAL          (-22)
#define VENICE_TOUCH_ERR_ACCES          (-13)
#define VENICE_TOUCH_ERR_NODEV          (-19)
#define VENICE_TOUCH_ERR_BUSY           (-16)
#define VENICE_TOUCH_ERR_IO             (-5)
#define VENICE_TOUCH_ERR_TIMEDOUT       (-60)

enum venice_touch_mode {
	VENICE_TOUCH_MODE_DISABLED  = 0,
	VENICE_TOUCH_MODE_TLMM_ONLY = 1,
	VENICE_TOUCH_MODE_QUP_RO    = 2,
	VENICE_TOUCH_MODE_ID_PROBE  = 3,
	VENICE_TOUCH_MODE_ACTIVE    = 4,
};

enum venice_touch_fail_stage {
	VENICE_TOUCH_STAGE_OK = 0,
	VENICE_TOUCH_STAGE_GATING,
	VENICE_TOUCH_STAGE_MAP,
	VENICE_TOUCH_STAGE_TLMM,
	VENICE_TOUCH_STAGE_CLOCK,
	VENICE_TOUCH_STAGE_QUP_RO,
	VENICE_TOUCH_STAGE_QUP_INIT,
	VENICE_TOUCH_STAGE_CHIP_ID,
	VENICE_TOUCH_STAGE_FW_VER,
	VENICE_TOUCH_STAGE_IC_INFO,
	VENICE_TOUCH_STAGE_REPORT,
};

enum venice_touch_drop_reason {
	VENICE_TOUCH_DROP_NONE       = 0,
	VENICE_TOUCH_DROP_HDR_CKSUM  = 1,
	VENICE_TOUCH_DROP_BODY_CKSUM = 2,
	VENICE_TOUCH_DROP_TOO_MANY   = 3,
	VENICE_TOUCH_DROP_REQUEST    = 4,
	VENICE_TOUCH_DROP_NON_TOUCH  = 5,
	VENICE_TOUCH_DROP_ZERO_TOUCH = 6,
	VENICE_TOUCH_DROP_BAD_ID     = 7,
};

struct venice_touch_pmic_rail {
	bool     found;
	bool     valid;
	uint8_t  sid;
	uint8_t  pid;
	uint16_t channel;
	uint8_t  type;
	uint8_t  subtype;
	uint8_t  status1;
	uint8_t  enable_ctl;
	uint8_t  mode;
	uint16_t vset_mv;
	bool     enabled;
	bool     ready;
};

struct venice_touch_config {
	uint32_t mode;
	uint64_t se_phys;
	uint64_t qup_wrap_phys;
	uint64_t gpi_dma_phys;      /* 0x01a00000 (gpi_dma4, size 0x60000) */
	uint64_t smmu_phys;         /* 0x02e00000 (apps_smmu, read-only SCR0/SMR/S2CR audit) */
	uint64_t cmd_db_phys;       /* 0x81c60000 (qcom,cmd-db, size 0x20000) */
	uint64_t rsc_phys;          /* 0x18920000 (apps_rsc drv-2, size 0x10000) */
	uint32_t rsc_tcs_offset;    /* 0x0d00 */
	uint64_t tlmm_phys;
	uint64_t gcc_phys;
	uint64_t spmi_core_phys;
	uint64_t spmi_chnl_map_phys;
	uint64_t spmi_observer_phys;
	uint32_t gcc_se_cbcr_off;
	uint32_t gcc_m_ahb_cbcr_off;
	uint32_t gcc_s_ahb_cbcr_off;
	uint32_t gcc_cmd_rcgr_off;
	uint32_t gcc_vote_reg_off;
	uint32_t gcc_vote_mask;

	uint32_t gpio_int;
	uint32_t gpio_rst;
	uint32_t gpio_miso;
	uint32_t gpio_mosi;
	uint32_t gpio_clk;
	uint32_t gpio_cs;

	uint32_t se_src_hz;
	uint32_t spi_hz;
	uint32_t max_x;
	uint32_t max_y;
	uint8_t  flip_mask;

	bool     audit_spmi;
	bool     rpmh_audit;        /* Opt-in RO cmd-db + apps_rsc + apps_smmu SCR0 audit */
	uint32_t probe_id_mode;     /* 0=off, 1=RPMh+TLMM+GPII0 1-shot ID, 2=RPMh+TLMM+bitbang ID */
	bool     qup_mmio_armed;
	bool     require_clock_on;
	bool     vote_gcc;
	bool     gpi_probe;
	bool     allow_qup_config;
	bool     allow_spi_writes;
	bool     enable_hid_bridge;
	uint32_t poll_iters_limit;
	uint32_t poll_ms;
};

struct venice_touch_probe_info {
	uint32_t mode;
	uint32_t poll_ms;
	uint64_t se_phys;

	uint32_t tlmm_int_cfg;
	uint32_t tlmm_int_io;
	uint32_t tlmm_rst_cfg;
	uint32_t tlmm_rst_io;

	uint32_t fdt_rst_cfg;
	uint32_t fdt_rst_io;
	uint32_t fdt_irq_cfg;
	uint32_t fdt_irq_io;
	uint32_t fdt_spi_cfg[4];
	uint32_t fdt_spi_io[4];
	uint32_t r207_int_cfg;
	uint32_t r207_int_io;
	uint32_t r207_rst_cfg;
	uint32_t r207_rst_io;

	bool     spmi_probed;
	uint32_t spmi_version;
	uint32_t spmi_channels;
	uint32_t spmi_sid1_ldos;
	struct venice_touch_pmic_rail pmic_l10_iovdd;
	struct venice_touch_pmic_rail pmic_l2_avdd;
	struct venice_touch_pmic_rail sid1_ldo_list[VENICE_SPMI_MAX_LDO_LIST];

	/* Read-only cmd-db & apps_rsc_drv2 audit + opt-in RPMh power state */
	bool     rpmh_audited;
	bool     cmd_db_valid;
	uint32_t cmd_db_vrm_count;
	uint32_t cmd_db_l10_addr;
	uint32_t cmd_db_l2_addr;
	uint32_t rsc_drv_id;
	uint32_t rsc_major;
	uint32_t rsc_tcs_status;
	uint32_t rsc_tcs_control;
	uint32_t rsc_irq_enable;
	uint32_t rsc_irq_status;
	bool     rpmh_l10_voted;
	bool     rpmh_l2_voted;
	bool     rpmh_restored;
	bool     tlmm_active_applied;
	bool     tlmm_restored;

	uint32_t gcc_se_cbcr;
	uint32_t gcc_se_cbcr_voted;
	uint32_t gcc_qup4_s0_cbcr;
	uint32_t gcc_qup4_m_ahb_cbcr;
	uint32_t gcc_qup4_s_ahb_cbcr;
	uint32_t gcc_qup4_core_cbcr;
	uint32_t gcc_qup4_core2x_cbcr;
	uint32_t gcc_qup1_s0_cbcr;
	uint32_t gcc_qup1_m_axi_cbcr;
	uint32_t gcc_qup1_s_ahb_cbcr;
	uint32_t gcc_qup2_s0_cbcr;
	uint32_t gcc_qup2_m_ahb_cbcr;
	uint32_t gcc_qup2_s_ahb_cbcr;
	uint32_t gcc_vote_before;
	uint32_t gcc_vote_after;
	uint32_t gcc_cmd_rcgr_before;
	uint32_t gcc_cfg_rcgr_before;
	uint32_t gcc_cfg_rcgr_after;

	uint32_t qup_hw_ver;
	uint32_t geni_fw_rev;
	uint32_t geni_s_fw_rev;
	uint32_t geni_if_disable;
	uint32_t geni_if_disable_dma0;
	uint32_t geni_status;
	uint32_t geni_m_clk_cfg;
	uint32_t geni_dma_mode_en;
	uint32_t geni_ios;
	uint32_t geni_hw_param0;
	uint32_t geni_hw_param1;
	uint32_t geni_protocol;
	uint32_t tx_fifo_depth;
	uint32_t rx_fifo_depth;
	uint32_t tx_fifo_width;
	bool     dma_mode_tested;
	bool     fifo_unlocked_by_dma0;
	bool     dma_mode_restored;

	/* gpi_dma4 GPII0 (+0x10000) & apps_smmu SCR0/IDR1/SMR telemetry */
	bool     gpi_probed;
	uint32_t gpi_gsi_status;
	uint32_t gpi_error_log;
	uint32_t gpi_ch0_cntxt0;
	uint32_t gpi_ch1_cntxt0;
	uint32_t gpi_ev0_cntxt0;
	bool     gpi_xfer_attempted;
	bool     gpi_xfer_ok;
	bool     fifo_id_attempted;
	bool     fifo_id_ok;
	bool     bitbang_attempted;
	bool     bb_dev_confirm_ok;
	bool     bb_cs_loopback_ok;
	uint32_t bb_cs_hi_io;
	uint32_t bb_cs_lo_io;
	uint32_t bb_miso_idle;
	uint32_t bb_irq_post;
	uint32_t bb_spi_cfg_snap[4];
	uint32_t bb_spi_io_snap[4];
	uint8_t  bb_raw_10014[24];
	uint8_t  bb_raw_10010[24];
	uint8_t  bb_raw_10000[16];
	uint8_t  bb_rx_10014_h9[16];
	uint8_t  bb_hdr_used;
	bool     smmu_probed;
	uint32_t smmu_scr0;
	uint32_t smmu_idr1;
	uint32_t smmu_smr_count;
	bool     smmu_bypass_ready;
	int32_t  smmu_136_idx;
	uint32_t smmu_136_s2cr;
	int32_t  smmu_123_idx;
	uint32_t smmu_123_s2cr;

	uint8_t  chip_id_10010[GT9926_CHIP_ID_PROBE_LEN];
	uint8_t  fw_version[GT9926_FW_VERSION_LEN];
	bool     fw_checksum_ok;
	uint16_t ic_info_len;
	uint32_t cmd_addr;
	uint32_t touch_addr;
	uint32_t frame_addr;
	uint32_t mutual_addr;
	uint32_t max_x;
	uint32_t max_y;

	bool     tlmm_probed;
	bool     gcc_audit_probed;
	bool     clock_checked;
	bool     clock_on;
	bool     gcc_voted;
	bool     gcc_rcg_switched;
	bool     gcc_restored;
	bool     qup_ro_probed;
	bool     qup_ready;
	bool     use_bitbang;
	bool     chip_id_probed;
	bool     chip_ready;
	uint8_t  ic_info_ver;
	bool     coord_cmd_attempted;
	int32_t  coord_cmd_rc;
	uint8_t  coord_cmd_ack;
	uint8_t  coord_cmd_reasserts;
	uint8_t  sample_hdr[GT9926_REPORT_HDR_LEN];
	int32_t  last_err;
	uint32_t fail_stage;
};

struct venice_touch_bridge_stats {
	uint32_t polls;
	uint32_t irq_cnt;
	uint32_t reports;
	uint32_t bad_reports;
	uint32_t bad_hdr_cksum;
	uint32_t bad_body_cksum;
	uint32_t non_touch_frames;
	uint32_t zero_touch_frames;
	uint32_t dropped_contacts;
	uint32_t raw_touch_num;
	uint32_t max_raw_touch_num;
	uint32_t drop_reason;
	uint32_t consecutive_bad_irq;
	uint32_t zero_irq_streak;
	uint32_t coord_reasserts;
	uint32_t reset_requests;
	uint32_t spi_errors;
	uint32_t consecutive_fails;
	uint32_t events_down;
	uint32_t events_move;
	uint32_t events_up;
	uint32_t touch_posts;
	uint32_t hid_adds;
	uint32_t hid_reports;
	uint32_t hid_removes;
	uint32_t active_mask;
	uint64_t last_believed_us;
	uint8_t  last_hdr[GT9926_REPORT_HDR_LEN];
};

void   venice_touch_default_config(struct venice_touch_config *cfg);
void   venice_touch_fdt_config(struct venice_touch_config *cfg);
int    venice_touch_probe(const struct venice_touch_config *cfg, struct venice_touch_probe_info *out);
int    venice_touch_poll_once(uint64_t now_us);
int    venice_touch_ingest_report(const uint8_t *buf, size_t len, uint64_t now_us);
void   venice_touch_release_all(uint64_t now_us);
int    venice_touch_set_low_power(uint32_t low_power);
void   venice_touch_quiesce(void);
void   venice_touch_get_probe_info(struct venice_touch_probe_info *out);
void   venice_touch_get_stats(struct venice_touch_bridge_stats *out);
size_t venice_touch_build_brl_cmd(uint8_t cmd_id, const uint8_t *data, size_t data_len,
                                  uint8_t out_buf[GT9926_CMD_BUF_LEN]);
int    venice_touch_brl_send_cmd(uint8_t cmd_id, const uint8_t *data, size_t data_len,
                                 uint8_t *out_ack);
size_t venice_touch_format_hid_report(const struct gt9926_report_parsed *parsed,
                                      uint32_t max_x, uint32_t max_y, uint8_t flip_mask,
                                      uint8_t *out, size_t cap);
const char *venice_touch_hid_xml_props(size_t *out_len);

void   venice_touch_init(void);
void   venice_touch_selftest(void);

#ifdef VENICE_TOUCH_HOST_TEST
struct venice_touch_v14_diag {
	bool     raw_cmd_attempted;
	int32_t  raw_cmd_rc;
	uint8_t  raw_cmd_ack;
	bool     empty_int_attempted;
	int32_t  empty_int_rc;
	uint8_t  empty_int_ack;
	uint32_t recoveries;
	uint32_t alive_logs;
	uint32_t pt_logs;
	uint32_t raw_logs;
};
void     venice_touch_host_get_v14_diag(struct venice_touch_v14_diag *out);
struct venice_touch_v15_thp_diag {
	bool     thp_enabled;
	uint8_t  drv_num;
	uint8_t  sen_num;
	uint16_t frame_head_len;
	uint32_t mutual_diff_addr;
	uint32_t mutual_ref_addr;
	uint32_t self_raw_addr;
	uint32_t self_diff_addr;
	uint8_t  bb_delay_us;
	bool     bb_fast_ok;
	uint8_t  auto_pol;
	bool     cal_done;
	int32_t  noise_floor;
	uint32_t frames_ok;
	uint32_t frames_bad_hdr;
	uint32_t frames_bad_cksum;
	uint32_t stalls;
	uint32_t kicks;
	uint32_t last_read_us;
	bool     hdr_logged;
	uint32_t thp_logs;
	uint8_t  bb_mode;
	uint8_t  active_src;
	uint16_t mat_off;
	bool     loc_done;
	uint32_t torn_drops;
	uint32_t single_cell_drops;
	uint32_t row_tear_drops;
	uint32_t recal_count;
	uint32_t hdr_retries;
	uint32_t roi, expand, reject, stale, sparse, bus;
};
void     venice_touch_host_get_v15_thp_diag(struct venice_touch_v15_thp_diag *out);
struct venice_touch_host_cfg {
	uint32_t mode;
	uint32_t poll_ms;
	bool     enable_hid_bridge;
	bool     thp_enabled;
};
void     venice_touch_host_get_cfg(struct venice_touch_host_cfg *out);
uint32_t venice_touch_host_mmio_rd32(uint64_t phys_addr);
void     venice_touch_host_mmio_wr32(uint64_t phys_addr, uint32_t value);
const void *venice_touch_host_cmd_db_ptr(uint64_t phys_addr);
uint64_t venice_touch_host_kvtophys(const void *virt_ptr);
void     venice_touch_host_udelay(uint32_t us);
bool     venice_touch_host_boot_arg_u32(const char *name, uint32_t *out_val);
void     venice_touch_host_touch_post(uint32_t type, uint32_t finger, uint32_t x, uint32_t y);
struct venice_touch_v47_diag {
	uint32_t ck_retries;
	uint32_t ck_retry_ok;
	uint32_t ck_both_bad;
	uint32_t seq_mismatch;
	uint32_t xfer_max_us;
	int32_t  th_up;
	int32_t  th_dn;
	uint32_t jitter_suppressed;
	uint32_t palm_drops;
	uint32_t edge_deb_drops;
	uint32_t fast_birth_blocked;
};
void     venice_touch_host_get_v47_diag(struct venice_touch_v47_diag *out);
void     venice_touch_host_v47_set_dma_active(bool active);
/* v48 GPIO 158 IRQ host diagnostics & hooks (weak defaults if not overridden by test) */
struct venice_touch_v48_irq_diag {
	uint32_t irq_mode;
	uint32_t irq_trig;
	uint32_t irq_intid;
	bool     tlmm_saved;
	bool     tlmm_modified;
	bool     gic_attached;
	bool     hw_active;
	bool     fallback_latch;
	bool     quiesce_verified;
	bool     ro_ran;
	int32_t  attach_rc;
	uint32_t hw_cnt;
	uint32_t spurious_cnt;
	uint32_t wake_cnt;
	uint32_t saved_intr_cfg;
	uint32_t saved_intr_status;
	uint32_t ro_cfg;
	uint32_t ro_inout;
	uint32_t ro_intr_cfg;
	uint32_t ro_intr_st;
	/* v50: PDC direct-SPI + read-only GICD diagnostics */
	bool     use_pdc;
	bool     pdc_saved;
	bool     pdc_modified;
	uint32_t saved_pdc_en;
	uint32_t saved_pdc_cfg;
	uint32_t diag_first_done;
	uint32_t diag_timeout_done;
	uint32_t last_set_icfg;
};
void     venice_touch_host_get_v48_irq_diag(struct venice_touch_v48_irq_diag *out);
int      venice_touch_host_irq_attach(uint32_t intid, bool edge,
                                      void (*handler)(void *ctx, uint32_t intid), void *ctx);
void     venice_touch_host_irq_detach(uint32_t intid);
void     venice_touch_host_irq_wakeup(void);
void     venice_touch_host_irq_fire_for_test(uint32_t intid);
int      venice_touch_host_irq_setup_for_test(void);
void     venice_touch_host_irq_teardown_for_test(void);
bool     venice_touch_host_irq_check_latched_for_test(void);
void     venice_touch_host_hid_post(uint32_t type, uint32_t device, uint64_t time,
                                    const void *data, uint32_t length);
void     venice_touch_host_log(const char *line);
uint64_t venice_touch_host_now_us(void);
/* v52: venice_screen_sm=1 LP suspend/resume + PDC126/double-tap wake diagnostics */
struct venice_touch_v52_sm_diag {
	bool     enabled;
	bool     wake_on_tap;
	bool     lp_active;
	uint32_t enter_cnt;
	uint32_t exit_cnt;
	uint32_t suppressed_cnt;
	uint32_t wake_cnt;
	uint32_t pdc_wake_cnt;
	uint32_t dtap_cnt;
	uint32_t pdc_wake_pending;
	uint32_t pdc_version;
	bool     pdc_v32_ok;
};
void     venice_touch_host_get_v52_sm_diag(struct venice_touch_v52_sm_diag *out);
int      venice_screen_sm_event(uint32_t evt);
int      venice_screen_sm_is_screen_off(void);
/* v55: touch feel, full-scan, single-row tap, lift-off freeze/velhold, irq_ts diagnostics */
struct venice_touch_v55_diag {
	uint32_t full_scan_cnt;
	uint32_t single_row_births;
	uint32_t fast_single_row_births;
	uint32_t liftoff_freeze_cnt;
	uint32_t liftoff_velhold_cnt;
	uint32_t irq_ts_aligned_cnt;
	uint64_t last_irq_ts_abs;
	uint64_t last_hid_ts_abs;
	uint32_t smmu_cb_cbar_skipped;
};
void     venice_touch_host_get_v55_diag(struct venice_touch_v55_diag *out);
#endif

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_VENICE_TOUCH_H */
