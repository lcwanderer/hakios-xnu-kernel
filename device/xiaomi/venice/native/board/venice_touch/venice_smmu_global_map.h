/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * venice_smmu_global_map.h -- Global Lock-Safe SMMU Context Bank & SMR
 * Partition Table, Ternary-CAM Multi-Match Verifier, and Atomic Allocator
 * for SM8950 ("venice").
 *
 * Covers both physically isolated QSMMU-v500 instances in vendor_boot-0-merged.dts:
 *   1. apps-smmu@02e00000 (phandle 0x22): 0x02e00000, size 0x00100000 (1 MiB)
 *      Live IDR0=0x4d017e8c -> 140 SMRs (0..139)
 *      Live IDR1=0x60000057 -> 87 CBs  (0..86), 4 KiB pages, 128 global pages
 *   2. kgsl-smmu@03da0000 (phandle 0x23): 0x03da0000, size 0x00040000 (256 KiB)
 *      Live IDR0=0x4c017e18 -> 24 SMRs (0..23)
 *      Live IDR1=0x40000015 -> 21 CBs  (0..20), 4 KiB pages, 32 global pages
 *
 * Pure freestanding C11: zero FP/SIMD, zero dc zva, XNU kernel & host testable.
 */

#ifndef VENICE_SMMU_GLOBAL_MAP_H
#define VENICE_SMMU_GLOBAL_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Physical Geometry & QSMMU-v500 Register Layout
 * ========================================================================= */

#define VENICE_APPS_SMMU_PHYS           0x02e00000ULL
#define VENICE_APPS_SMMU_SIZE           0x00100000ULL
#define VENICE_APPS_SMMU_NUM_SMRS       140u
#define VENICE_APPS_SMMU_NUM_CBS        87u
#define VENICE_APPS_SMMU_PAGE_SIZE      0x1000u
#define VENICE_APPS_SMMU_GLOBAL_PAGES   128u

#define VENICE_KGSL_SMMU_PHYS           0x03da0000ULL
#define VENICE_KGSL_SMMU_SIZE           0x00040000ULL
#define VENICE_KGSL_SMMU_NUM_SMRS       24u
#define VENICE_KGSL_SMMU_NUM_CBS        21u
#define VENICE_KGSL_SMMU_PAGE_SIZE      0x1000u
#define VENICE_KGSL_SMMU_GLOBAL_PAGES   32u

/* Stale SM7325 physical address rejected on SM8950 ("venice") */
#define VENICE_SMMU_LEGACY_SM7325_PHYS  0x15000000ULL

/* Compile-time physical isolation proof between apps_smmu and kgsl_smmu */
_Static_assert(
    (VENICE_APPS_SMMU_PHYS + VENICE_APPS_SMMU_SIZE <= VENICE_KGSL_SMMU_PHYS) ||
    (VENICE_KGSL_SMMU_PHYS + VENICE_KGSL_SMMU_SIZE <= VENICE_APPS_SMMU_PHYS),
    "apps_smmu and kgsl_smmu physical windows must be strictly disjoint");

/* GR0 register offsets (base + 0x00000) */
#define VSMMU_GR0_SCR0                  0x0000u
#define VSMMU_GR0_CR2                   0x0008u
#define VSMMU_GR0_IDR0                  0x0020u
#define VSMMU_GR0_IDR1                  0x0024u
#define VSMMU_GR0_IDR2                  0x0028u
#define VSMMU_GR0_SGFAR_LO              0x0040u
#define VSMMU_GR0_SGFAR_HI              0x0044u
#define VSMMU_GR0_SGFSR                 0x0048u
#define VSMMU_GR0_SGFSRRESTORE          0x004cu
#define VSMMU_GR0_SGFSYNR0              0x0050u
#define VSMMU_GR0_SGFSYNR1              0x0054u
#define VSMMU_GR0_TLBGSTATUS            0x0074u
#define VSMMU_GR0_SMR(n)                (0x0800u + 4u * (uint32_t)(n))
#define VSMMU_GR0_S2CR(n)               (0x0c00u + 4u * (uint32_t)(n))

/* GR1 register offsets (base + page_size) */
#define VSMMU_GR1_CBAR(cb)              (0x0000u + 4u * (uint32_t)(cb))
#define VSMMU_GR1_CBA2R(cb)             (0x0800u + 4u * (uint32_t)(cb))

/* Context Bank register offsets (base + (global_pages + cb) * page_size) */
#define VSMMU_CB_SCTLR                  0x0000u
#define VSMMU_CB_ACTLR                  0x0004u
#define VSMMU_CB_RESUME                 0x0008u
#define VSMMU_CB_TCR2                   0x0010u
#define VSMMU_CB_TTBR0_LO               0x0020u
#define VSMMU_CB_TTBR0_HI               0x0024u
#define VSMMU_CB_TTBR1_LO               0x0028u
#define VSMMU_CB_TTBR1_HI               0x002cu
#define VSMMU_CB_TCR                    0x0030u
#define VSMMU_CB_MAIR0                  0x0038u
#define VSMMU_CB_MAIR1                  0x003cu
#define VSMMU_CB_FSR                    0x0058u
#define VSMMU_CB_FAR_LO                 0x0060u
#define VSMMU_CB_FAR_HI                 0x0064u
#define VSMMU_CB_FSYNR0                 0x0068u
#define VSMMU_CB_TLBIASID               0x0610u
#define VSMMU_CB_TLBSYNC                0x07f0u
#define VSMMU_CB_TLBSTATUS              0x07f4u

/* Bitfields */
#define VSMMU_SCR0_CLIENTPD             (1u << 0)
#define VSMMU_SCR0_EXIDENABLE           (1u << 3)
#define VSMMU_SCR0_USFCFG               (1u << 10)

#define VSMMU_SGFSR_ICF                 (1u << 0)
#define VSMMU_SGFSR_USF                 (1u << 1)
#define VSMMU_SGFSR_SMCF                (1u << 2)
#define VSMMU_SGFSR_MULTI               (1u << 31) /* Architectural / QSMMU multi-match */

#define VSMMU_SMR_VALID                 (1u << 31)
#define VSMMU_SMR_ID_MASK               0x7fffu
#define VSMMU_SMR_MASK_SHIFT            16u
#define VSMMU_SMR_MASK_MASK             0x7fffu

#define VSMMU_S2CR_CBNDX_MASK           0x000000ffu
#define VSMMU_S2CR_TYPE_SHIFT           16u
#define VSMMU_S2CR_TYPE_MASK            0x00030000u
#define VSMMU_S2CR_TYPE_TRANS           0x00000000u
#define VSMMU_S2CR_TYPE_BYPASS          0x00010000u
#define VSMMU_S2CR_TYPE_FAULT           0x00020000u

#define VSMMU_CBAR_TYPE_MASK            0x00030000u
#define VSMMU_CBAR_TYPE_S2              0x00000000u
#define VSMMU_CBAR_TYPE_S1_BYPASS_S2    0x00010000u
#define VSMMU_CBAR_TYPE_FAULT           0x00020000u
#define VSMMU_CBAR_TYPE_S1_S2           0x00030000u
#define VSMMU_CBAR_STAGE1_DEFAULT       0x0001f300u
#define VSMMU_CBAR_BYPASS_S1_DEFAULT    0x0001f000u

#define VSMMU_CBA2R_VA64                0x00000001u

#define VSMMU_CB_SCTLR_M                (1u << 0)
#define VSMMU_CB_SCTLR_TRE              (1u << 1)
#define VSMMU_CB_SCTLR_AFE              (1u << 2)
#define VSMMU_CB_SCTLR_CFRE             (1u << 5)
#define VSMMU_CB_SCTLR_CFIE             (1u << 6)
#define VSMMU_CB_SCTLR_CFCFG            (1u << 7)
#define VSMMU_CB_SCTLR_HUPCF            (1u << 8)
#define VSMMU_CB_SCTLR_ASIDPNE          (1u << 12)
#define VSMMU_CB_SCTLR_S1_DEFAULT       0x00001127u
#define VSMMU_CB_SCTLR_BYP_DEFAULT      0x000000e0u
#define VSMMU_CB_FSR_ALL                0x400005feu

/* PCIe0 vs PCIe1 stream bounds (vendor_boot-0-merged.dts:25537, 25762) */
#define VSMMU_PCIE0_SID_RC              0x1000u
#define VSMMU_PCIE0_SID_EP              0x1001u
#define VSMMU_PCIE0_MAX_SAFE_MASK       0x0001u
#define VSMMU_PCIE1_SID_RC              0x1080u
#define VSMMU_PCIE1_SID_EP              0x1081u

/* TZ-owned VIDC secure SIDs strictly rejected in AP EL1 */
#define VSMMU_VIDC_SEC_SID0             0x1541u
#define VSMMU_VIDC_SEC_SID1             0x1621u
#define VSMMU_VIDC_SEC_PXL_SID          0x1545u
#define VSMMU_VIDC_SEC_BS_SID           0x1546u
#define VSMMU_VIDC_SEC_BS_MASK          0x0004u

/* =========================================================================
 * 2. SMMU Instances, Clients, Error Codes, and Disjoint Static Partitions
 * ========================================================================= */

enum venice_smmu_instance_id {
	VENICE_SMMU_INST_APPS = 0, /* apps-smmu@02e00000 (140 SMRs, 87 CBs) */
	VENICE_SMMU_INST_KGSL = 1, /* kgsl-smmu@03da0000 (24 SMRs, 21 CBs) */
	VENICE_SMMU_INST_COUNT = 2
};

enum venice_smmu_client_id {
	VENICE_SMMU_CLIENT_NONE             = 0,
	/* Tier 0: XBL / Bootloader Handoff & In-Place Upgrade Tier (SMR 0..7, CB 0..5) */
	VENICE_SMMU_CLIENT_XBL_SDHC2        = 1,  /* SID 0x0140/0x0000 -> SMR[0], CB[0] */
	VENICE_SMMU_CLIENT_XBL_BOOT         = 2,  /* SID 0x0080/0x0000 -> SMR[1], CB[1] */
	VENICE_SMMU_CLIENT_UFS5             = 3,  /* SID 0x0060/0x0000 -> SMR[2], CB[2] */
	VENICE_SMMU_CLIENT_BT_UART_HANDOFF  = 4,  /* SID 0x00d6,0x00c3 -> SMR[3..4], CB[3] */
	VENICE_SMMU_CLIENT_DISP_SDE         = 5,  /* SID 0x0400/2,0x15a4 -> SMR[5..6], CB[4] */
	VENICE_SMMU_CLIENT_USB_HANDOFF      = 6,  /* SID 0x0040/0x0000 -> SMR[7], CB[5] */
	/* Tier 1: Static Conflict-Free Per-Driver Partitions (SMR 8..37, CB 6..33) */
	VENICE_SMMU_CLIENT_ADSP_AUDIO       = 7,  /* SID 0x0c01/0x0080 -> SMR[8..9], CB[6] */
	VENICE_SMMU_CLIENT_FASTRPC          = 8,  /* SID 0x0c04/0x80,0x0c44/0x20 -> SMR[10..11], CB[7..8] */
	VENICE_SMMU_CLIENT_DISP_HFI         = 9,  /* SID 0x15a3/0x0000 -> SMR[12], CB[9] */
	VENICE_SMMU_CLIENT_WIFI_PCIE0       = 10, /* SID 0x1001,0x1000,0x0c0f -> SMR[13..15], CB[12..13] */
	VENICE_SMMU_CLIENT_USB_COLD         = 11, /* SID 0x0040/0x0000 -> SMR[16], CB[16] */
	VENICE_SMMU_CLIENT_TOUCH_GPI        = 12, /* SID 0x0136,0x0123 -> SMR[17..19], CB[17..19] */
	VENICE_SMMU_CLIENT_BT_GPI_COLD      = 13, /* SID 0x00d6,0x00c3 -> SMR[20..21], CB[20] */
	VENICE_SMMU_CLIENT_IPA              = 14, /* SID 0x01c0..0x01c4 -> SMR[22..25], CB[22..25] */
	VENICE_SMMU_CLIENT_CAMSS            = 15, /* 8 CAMSS SIDs -> SMR[26..33], CB[26..30] */
	VENICE_SMMU_CLIENT_VIDC             = 16, /* 4 NS VIDC SIDs -> SMR[34..37], CB[31..33] */
	/* Separate KGSL SMMU @ 0x03da0000 */
	VENICE_SMMU_CLIENT_ADRENO_KGSL      = 17, /* SID 0,5,1,2 -> KGSL SMR[0..3], CB[0..3] */
	/* Tier 2: Dynamic Overflow Pool (apps_smmu SMR 48..135, CB 36..83) */
	VENICE_SMMU_CLIENT_DYNAMIC_EXT      = 18,
	/* Tier 3: TZ / Hypervisor High Guard (apps_smmu SMR 136..139, CB 84..86) */
	VENICE_SMMU_CLIENT_TZ_HYP_RSVD      = 19,
	VENICE_SMMU_CLIENT_COUNT            = 20
};

enum venice_smmu_err {
	VENICE_SMMU_OK                      = 0,
	VENICE_SMMU_ERR_INVAL               = -1,
	VENICE_SMMU_ERR_BAD_PHYS            = -2,
	VENICE_SMMU_ERR_SECURE_SID          = -3,
	VENICE_SMMU_ERR_WIDE_PCIE_MASK      = -4,
	VENICE_SMMU_ERR_MULTI_MATCH         = -5,
	VENICE_SMMU_ERR_NO_FREE_SMR         = -6,
	VENICE_SMMU_ERR_NO_FREE_CB          = -7,
	VENICE_SMMU_ERR_HV_DENIED           = -8,
	VENICE_SMMU_ERR_NOT_OWNER           = -9,
	VENICE_SMMU_ERR_HW_MISMATCH         = -10,
	VENICE_SMMU_ERR_TLB_TIMEOUT         = -11
};

/* Apps-SMMU static partition boundaries (compile-time disjointness verified below) */
#define VSMMU_APPS_XBL_SDHC2_SMR_BASE       0u
#define VSMMU_APPS_XBL_SDHC2_SMR_CNT        1u
#define VSMMU_APPS_XBL_SDHC2_CB_BASE        0u
#define VSMMU_APPS_XBL_SDHC2_CB_CNT         1u

#define VSMMU_APPS_XBL_BOOT_SMR_BASE        1u
#define VSMMU_APPS_XBL_BOOT_SMR_CNT         1u
#define VSMMU_APPS_XBL_BOOT_CB_BASE         1u
#define VSMMU_APPS_XBL_BOOT_CB_CNT          1u

#define VSMMU_APPS_UFS5_SMR_BASE            2u
#define VSMMU_APPS_UFS5_SMR_CNT             1u
#define VSMMU_APPS_UFS5_CB_BASE             2u
#define VSMMU_APPS_UFS5_CB_CNT              1u

#define VSMMU_APPS_BT_HANDOFF_SMR_BASE      3u
#define VSMMU_APPS_BT_HANDOFF_SMR_CNT       2u
#define VSMMU_APPS_BT_HANDOFF_CB_BASE       3u
#define VSMMU_APPS_BT_HANDOFF_CB_CNT        1u

#define VSMMU_APPS_DISP_SDE_SMR_BASE        5u
#define VSMMU_APPS_DISP_SDE_SMR_CNT         2u
#define VSMMU_APPS_DISP_SDE_CB_BASE         4u
#define VSMMU_APPS_DISP_SDE_CB_CNT          1u

#define VSMMU_APPS_USB_HANDOFF_SMR_BASE     7u
#define VSMMU_APPS_USB_HANDOFF_SMR_CNT      1u
#define VSMMU_APPS_USB_HANDOFF_CB_BASE      5u
#define VSMMU_APPS_USB_HANDOFF_CB_CNT       1u

#define VSMMU_APPS_HANDOFF_SMR_LIMIT        8u  /* SMR[0..7] XBL handoff protected */
#define VSMMU_APPS_HANDOFF_CB_LIMIT         6u  /* CB[0..5]  XBL handoff protected */

#define VSMMU_APPS_ADSP_SMR_BASE            8u
#define VSMMU_APPS_ADSP_SMR_CNT             2u  /* SMR[8..9] */
#define VSMMU_APPS_ADSP_CB_BASE             6u
#define VSMMU_APPS_ADSP_CB_CNT              1u  /* CB[6] */

#define VSMMU_APPS_FASTRPC_SMR_BASE         10u
#define VSMMU_APPS_FASTRPC_SMR_CNT          2u  /* SMR[10..11] */
#define VSMMU_APPS_FASTRPC_CB_BASE          7u
#define VSMMU_APPS_FASTRPC_CB_CNT           2u  /* CB[7..8] */

#define VSMMU_APPS_DISP_HFI_SMR_BASE        12u
#define VSMMU_APPS_DISP_HFI_SMR_CNT         1u  /* SMR[12] */
#define VSMMU_APPS_DISP_HFI_CB_BASE         9u
#define VSMMU_APPS_DISP_HFI_CB_CNT          1u  /* CB[9]; CB[10..11] guard */

#define VSMMU_APPS_WIFI_SMR_BASE            13u
#define VSMMU_APPS_WIFI_SMR_CNT             3u  /* SMR[13..15]: EP, optional BDF/RC, 0xc0f DL */
#define VSMMU_APPS_WIFI_CB_BASE             12u
#define VSMMU_APPS_WIFI_CB_CNT              2u  /* CB[12..13]; CB[14..15] PCIe1 guard */

#define VSMMU_APPS_USB_COLD_SMR_BASE        16u
#define VSMMU_APPS_USB_COLD_SMR_CNT         1u  /* SMR[16] */
#define VSMMU_APPS_USB_COLD_CB_BASE         16u
#define VSMMU_APPS_USB_COLD_CB_CNT          1u  /* CB[16] -- strictly disjoint from Touch! */

#define VSMMU_APPS_TOUCH_SMR_BASE           17u
#define VSMMU_APPS_TOUCH_SMR_CNT            3u  /* SMR[17..19] */
#define VSMMU_APPS_TOUCH_CB_BASE            17u
#define VSMMU_APPS_TOUCH_CB_CNT             3u  /* CB[17..19] */

#define VSMMU_APPS_BT_COLD_SMR_BASE         20u
#define VSMMU_APPS_BT_COLD_SMR_CNT          2u  /* SMR[20..21] */
#define VSMMU_APPS_BT_COLD_CB_BASE          20u
#define VSMMU_APPS_BT_COLD_CB_CNT           1u  /* CB[20]; CB[21] guard */

#define VSMMU_APPS_IPA_SMR_BASE             22u
#define VSMMU_APPS_IPA_SMR_CNT              4u  /* SMR[22..25] */
#define VSMMU_APPS_IPA_CB_BASE              22u
#define VSMMU_APPS_IPA_CB_CNT               4u  /* CB[22..25] */

#define VSMMU_APPS_CAMSS_SMR_BASE           26u
#define VSMMU_APPS_CAMSS_SMR_CNT            8u  /* SMR[26..33] */
#define VSMMU_APPS_CAMSS_CB_BASE            26u
#define VSMMU_APPS_CAMSS_CB_CNT             5u  /* CB[26..30] */

#define VSMMU_APPS_VIDC_SMR_BASE            34u
#define VSMMU_APPS_VIDC_SMR_CNT             4u  /* SMR[34..37] */
#define VSMMU_APPS_VIDC_CB_BASE             31u
#define VSMMU_APPS_VIDC_CB_CNT              3u  /* CB[31..33] */

/* Dynamic overflow pool (strictly above all static partitions and below TZ/HYP guard) */
#define VSMMU_APPS_DYN_SMR_BASE             48u
#define VSMMU_APPS_DYN_SMR_LIMIT            136u /* SMR[48..135] (88 dynamic SMRs) */
#define VSMMU_APPS_DYN_CB_BASE              36u
#define VSMMU_APPS_DYN_CB_LIMIT             84u  /* CB[36..83]   (48 dynamic CBs) */

/* TZ / Hypervisor permanently protected high pool (includes cb86=0:0:31f4631c) */
#define VSMMU_APPS_TZ_HYP_SMR_BASE          136u /* SMR[136..139] */
#define VSMMU_APPS_TZ_HYP_CB_BASE           84u  /* CB[84..86] */

/* KGSL-SMMU @ 0x03da0000 static & dynamic layout */
#define VSMMU_KGSL_ADRENO_SMR_BASE          0u
#define VSMMU_KGSL_ADRENO_SMR_CNT           4u   /* SMR[0..3]: user(0), gmu(5), lpac(1), sec(2) */
#define VSMMU_KGSL_ADRENO_CB_BASE           0u
#define VSMMU_KGSL_ADRENO_CB_CNT            4u   /* CB[0..3] */
#define VSMMU_KGSL_DYN_SMR_BASE             4u
#define VSMMU_KGSL_DYN_SMR_LIMIT            23u  /* SMR[4..22] */
#define VSMMU_KGSL_DYN_CB_BASE              4u
#define VSMMU_KGSL_DYN_CB_LIMIT             20u  /* CB[4..19] */
#define VSMMU_KGSL_TZ_HYP_SMR_BASE          23u  /* SMR[23] */
#define VSMMU_KGSL_TZ_HYP_CB_BASE           20u  /* CB[20] */

/* Compile-time disjointness assertions across all static partitions */
_Static_assert(VSMMU_APPS_XBL_SDHC2_SMR_BASE + VSMMU_APPS_XBL_SDHC2_SMR_CNT <= VSMMU_APPS_XBL_BOOT_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_XBL_BOOT_SMR_BASE + VSMMU_APPS_XBL_BOOT_SMR_CNT <= VSMMU_APPS_UFS5_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_UFS5_SMR_BASE + VSMMU_APPS_UFS5_SMR_CNT <= VSMMU_APPS_BT_HANDOFF_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_BT_HANDOFF_SMR_BASE + VSMMU_APPS_BT_HANDOFF_SMR_CNT <= VSMMU_APPS_DISP_SDE_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_DISP_SDE_SMR_BASE + VSMMU_APPS_DISP_SDE_SMR_CNT <= VSMMU_APPS_USB_HANDOFF_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_USB_HANDOFF_SMR_BASE + VSMMU_APPS_USB_HANDOFF_SMR_CNT <= VSMMU_APPS_ADSP_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_ADSP_SMR_BASE + VSMMU_APPS_ADSP_SMR_CNT <= VSMMU_APPS_FASTRPC_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_FASTRPC_SMR_BASE + VSMMU_APPS_FASTRPC_SMR_CNT <= VSMMU_APPS_DISP_HFI_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_DISP_HFI_SMR_BASE + VSMMU_APPS_DISP_HFI_SMR_CNT <= VSMMU_APPS_WIFI_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_WIFI_SMR_BASE + VSMMU_APPS_WIFI_SMR_CNT <= VSMMU_APPS_USB_COLD_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_USB_COLD_SMR_BASE + VSMMU_APPS_USB_COLD_SMR_CNT <= VSMMU_APPS_TOUCH_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_TOUCH_SMR_BASE + VSMMU_APPS_TOUCH_SMR_CNT <= VSMMU_APPS_BT_COLD_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_BT_COLD_SMR_BASE + VSMMU_APPS_BT_COLD_SMR_CNT <= VSMMU_APPS_IPA_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_IPA_SMR_BASE + VSMMU_APPS_IPA_SMR_CNT <= VSMMU_APPS_CAMSS_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_CAMSS_SMR_BASE + VSMMU_APPS_CAMSS_SMR_CNT <= VSMMU_APPS_VIDC_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_VIDC_SMR_BASE + VSMMU_APPS_VIDC_SMR_CNT <= VSMMU_APPS_DYN_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_DYN_SMR_LIMIT <= VSMMU_APPS_TZ_HYP_SMR_BASE, "SMR overlap");
_Static_assert(VSMMU_APPS_TZ_HYP_SMR_BASE < VENICE_APPS_SMMU_NUM_SMRS, "SMR out of range");

_Static_assert(VSMMU_APPS_XBL_SDHC2_CB_BASE + VSMMU_APPS_XBL_SDHC2_CB_CNT <= VSMMU_APPS_XBL_BOOT_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_XBL_BOOT_CB_BASE + VSMMU_APPS_XBL_BOOT_CB_CNT <= VSMMU_APPS_UFS5_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_UFS5_CB_BASE + VSMMU_APPS_UFS5_CB_CNT <= VSMMU_APPS_BT_HANDOFF_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_BT_HANDOFF_CB_BASE + VSMMU_APPS_BT_HANDOFF_CB_CNT <= VSMMU_APPS_DISP_SDE_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_DISP_SDE_CB_BASE + VSMMU_APPS_DISP_SDE_CB_CNT <= VSMMU_APPS_USB_HANDOFF_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_USB_HANDOFF_CB_BASE + VSMMU_APPS_USB_HANDOFF_CB_CNT <= VSMMU_APPS_ADSP_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_ADSP_CB_BASE + VSMMU_APPS_ADSP_CB_CNT <= VSMMU_APPS_FASTRPC_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_FASTRPC_CB_BASE + VSMMU_APPS_FASTRPC_CB_CNT <= VSMMU_APPS_DISP_HFI_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_DISP_HFI_CB_BASE + VSMMU_APPS_DISP_HFI_CB_CNT <= VSMMU_APPS_WIFI_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_WIFI_CB_BASE + VSMMU_APPS_WIFI_CB_CNT <= VSMMU_APPS_USB_COLD_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_USB_COLD_CB_BASE + VSMMU_APPS_USB_COLD_CB_CNT <= VSMMU_APPS_TOUCH_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_TOUCH_CB_BASE + VSMMU_APPS_TOUCH_CB_CNT <= VSMMU_APPS_BT_COLD_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_BT_COLD_CB_BASE + VSMMU_APPS_BT_COLD_CB_CNT <= VSMMU_APPS_IPA_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_IPA_CB_BASE + VSMMU_APPS_IPA_CB_CNT <= VSMMU_APPS_CAMSS_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_CAMSS_CB_BASE + VSMMU_APPS_CAMSS_CB_CNT <= VSMMU_APPS_VIDC_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_VIDC_CB_BASE + VSMMU_APPS_VIDC_CB_CNT <= VSMMU_APPS_DYN_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_DYN_CB_LIMIT <= VSMMU_APPS_TZ_HYP_CB_BASE, "CB overlap");
_Static_assert(VSMMU_APPS_TZ_HYP_CB_BASE < VENICE_APPS_SMMU_NUM_CBS, "CB out of range");

/* =========================================================================
 * 3. Descriptors, Hardware MMIO Callbacks, Lease & Global Atomic State
 * ========================================================================= */

#define VSMMU_MAX_SMRS                  140u
#define VSMMU_MAX_CBS                   87u
#define VSMMU_MAX_BUNDLE_STREAMS        8u
#define VSMMU_MAX_BUNDLE_CBS            5u

struct venice_smmu_partition_desc {
	enum venice_smmu_client_id      client;
	enum venice_smmu_instance_id    inst;
	const char                     *name;
	uint32_t                        smr_base;
	uint32_t                        smr_count;
	uint32_t                        cb_base;
	uint32_t                        cb_count;
	bool                            is_handoff;
	bool                            allow_dyn_fallback;
};

struct venice_smmu_stream_spec {
	uint16_t sid;
	uint16_t mask;
	uint8_t  cb_rel_idx; /* 0..num_cbs_wanted-1 within the client's bundle */
};

struct venice_smmu_hw_ops {
	void     *ctx;
	uint32_t (*rd32)(void *ctx, uint32_t byte_offset);
	void     (*wr32)(void *ctx, uint32_t byte_offset, uint32_t val);
	void     (*udelay)(void *ctx, uint32_t usec); /* optional */
};

struct venice_smmu_lease {
	bool                            active;
	bool                            is_handoff;
	enum venice_smmu_instance_id    inst;
	enum venice_smmu_client_id      client;
	uint32_t                        generation;
	uint32_t                        smmu_pgsz;
	uint32_t                        global_pages;
	uint32_t                        num_cbs;
	uint32_t                        cbs[VSMMU_MAX_BUNDLE_CBS];
	uint32_t                        orig_cb_sctlr[VSMMU_MAX_BUNDLE_CBS];
	uint32_t                        orig_cbar[VSMMU_MAX_BUNDLE_CBS];
	uint32_t                        orig_cba2r[VSMMU_MAX_BUNDLE_CBS];
	uint32_t                        num_smrs;
	uint32_t                        smrs[VSMMU_MAX_BUNDLE_STREAMS];
	uint16_t                        sids[VSMMU_MAX_BUNDLE_STREAMS];
	uint16_t                        masks[VSMMU_MAX_BUNDLE_STREAMS];
	uint8_t                         smr_cb_rel[VSMMU_MAX_BUNDLE_STREAMS];
	uint32_t                        orig_smr_val[VSMMU_MAX_BUNDLE_STREAMS];
	uint32_t                        orig_s2cr_val[VSMMU_MAX_BUNDLE_STREAMS];
};

struct venice_smmu_inst_state {
	uint32_t spinlock;          /* Atomic CAS spinlock (0=unlocked, 1=locked) */
	uint32_t initialized;
	uint32_t generation_seq;
	uint64_t smr_active_bmap[3]; /* 192 bits covering SMR[0..139] */
	uint64_t cb_active_bmap[2];  /* 128 bits covering CB[0..86] */
	uint8_t  smr_owner[VSMMU_MAX_SMRS];      /* Active owner client ID */
	uint8_t  smr_home_owner[VSMMU_MAX_SMRS]; /* Static partition home owner */
	uint16_t smr_sid[VSMMU_MAX_SMRS];
	uint16_t smr_mask[VSMMU_MAX_SMRS];
	uint32_t smr_gen[VSMMU_MAX_SMRS];
	uint8_t  cb_owner[VSMMU_MAX_CBS];        /* Active owner client ID */
	uint8_t  cb_home_owner[VSMMU_MAX_CBS];   /* Static partition home owner */
	uint32_t cb_gen[VSMMU_MAX_CBS];
	/* Telemetry counters */
	uint32_t claim_ok_cnt;
	uint32_t claim_fail_cnt;
	uint32_t release_ok_cnt;
	uint32_t multi_match_prevented_cnt;
	uint32_t foreign_teardown_prevented_cnt;
};

struct venice_smmu_global_state {
	struct venice_smmu_inst_state inst[VENICE_SMMU_INST_COUNT];
};

/* Coalesced weak singleton across linked XNU kernel objects + host tests */
__attribute__((weak)) struct venice_smmu_global_state g_venice_smmu_global_state;

/* =========================================================================
 * 4. Static Partition Lookup Table (All 12 Drivers + XBL Handoff)
 * ========================================================================= */

static inline const struct venice_smmu_partition_desc *
venice_smmu_get_partition_desc(enum venice_smmu_client_id client)
{
	static const struct venice_smmu_partition_desc k_table[VENICE_SMMU_CLIENT_COUNT] = {
		[VENICE_SMMU_CLIENT_NONE] = {
			VENICE_SMMU_CLIENT_NONE, VENICE_SMMU_INST_APPS, "none",
			0u, 0u, 0u, 0u, false, false
		},
		[VENICE_SMMU_CLIENT_XBL_SDHC2] = {
			VENICE_SMMU_CLIENT_XBL_SDHC2, VENICE_SMMU_INST_APPS, "xbl_sdhc2",
			VSMMU_APPS_XBL_SDHC2_SMR_BASE, VSMMU_APPS_XBL_SDHC2_SMR_CNT,
			VSMMU_APPS_XBL_SDHC2_CB_BASE,  VSMMU_APPS_XBL_SDHC2_CB_CNT,
			true, false
		},
		[VENICE_SMMU_CLIENT_XBL_BOOT] = {
			VENICE_SMMU_CLIENT_XBL_BOOT, VENICE_SMMU_INST_APPS, "xbl_boot",
			VSMMU_APPS_XBL_BOOT_SMR_BASE, VSMMU_APPS_XBL_BOOT_SMR_CNT,
			VSMMU_APPS_XBL_BOOT_CB_BASE,  VSMMU_APPS_XBL_BOOT_CB_CNT,
			true, false
		},
		[VENICE_SMMU_CLIENT_UFS5] = {
			VENICE_SMMU_CLIENT_UFS5, VENICE_SMMU_INST_APPS, "ufs5_hc",
			VSMMU_APPS_UFS5_SMR_BASE, VSMMU_APPS_UFS5_SMR_CNT,
			VSMMU_APPS_UFS5_CB_BASE,  VSMMU_APPS_UFS5_CB_CNT,
			true, false
		},
		[VENICE_SMMU_CLIENT_BT_UART_HANDOFF] = {
			VENICE_SMMU_CLIENT_BT_UART_HANDOFF, VENICE_SMMU_INST_APPS, "bt_uart_handoff",
			VSMMU_APPS_BT_HANDOFF_SMR_BASE, VSMMU_APPS_BT_HANDOFF_SMR_CNT,
			VSMMU_APPS_BT_HANDOFF_CB_BASE,  VSMMU_APPS_BT_HANDOFF_CB_CNT,
			true, false
		},
		[VENICE_SMMU_CLIENT_DISP_SDE] = {
			VENICE_SMMU_CLIENT_DISP_SDE, VENICE_SMMU_INST_APPS, "disp_sde",
			VSMMU_APPS_DISP_SDE_SMR_BASE, VSMMU_APPS_DISP_SDE_SMR_CNT,
			VSMMU_APPS_DISP_SDE_CB_BASE,  VSMMU_APPS_DISP_SDE_CB_CNT,
			true, false
		},
		[VENICE_SMMU_CLIENT_USB_HANDOFF] = {
			VENICE_SMMU_CLIENT_USB_HANDOFF, VENICE_SMMU_INST_APPS, "usb_handoff",
			VSMMU_APPS_USB_HANDOFF_SMR_BASE, VSMMU_APPS_USB_HANDOFF_SMR_CNT,
			VSMMU_APPS_USB_HANDOFF_CB_BASE,  VSMMU_APPS_USB_HANDOFF_CB_CNT,
			true, false
		},
		[VENICE_SMMU_CLIENT_ADSP_AUDIO] = {
			VENICE_SMMU_CLIENT_ADSP_AUDIO, VENICE_SMMU_INST_APPS, "adsp_audio",
			VSMMU_APPS_ADSP_SMR_BASE, VSMMU_APPS_ADSP_SMR_CNT,
			VSMMU_APPS_ADSP_CB_BASE,  VSMMU_APPS_ADSP_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_FASTRPC] = {
			VENICE_SMMU_CLIENT_FASTRPC, VENICE_SMMU_INST_APPS, "fastrpc_sensors",
			VSMMU_APPS_FASTRPC_SMR_BASE, VSMMU_APPS_FASTRPC_SMR_CNT,
			VSMMU_APPS_FASTRPC_CB_BASE,  VSMMU_APPS_FASTRPC_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_DISP_HFI] = {
			VENICE_SMMU_CLIENT_DISP_HFI, VENICE_SMMU_INST_APPS, "disp_hfi",
			VSMMU_APPS_DISP_HFI_SMR_BASE, VSMMU_APPS_DISP_HFI_SMR_CNT,
			VSMMU_APPS_DISP_HFI_CB_BASE,  VSMMU_APPS_DISP_HFI_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_WIFI_PCIE0] = {
			VENICE_SMMU_CLIENT_WIFI_PCIE0, VENICE_SMMU_INST_APPS, "wifi_pcie0",
			VSMMU_APPS_WIFI_SMR_BASE, VSMMU_APPS_WIFI_SMR_CNT,
			VSMMU_APPS_WIFI_CB_BASE,  VSMMU_APPS_WIFI_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_USB_COLD] = {
			VENICE_SMMU_CLIENT_USB_COLD, VENICE_SMMU_INST_APPS, "usb_cold",
			VSMMU_APPS_USB_COLD_SMR_BASE, VSMMU_APPS_USB_COLD_SMR_CNT,
			VSMMU_APPS_USB_COLD_CB_BASE,  VSMMU_APPS_USB_COLD_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_TOUCH_GPI] = {
			VENICE_SMMU_CLIENT_TOUCH_GPI, VENICE_SMMU_INST_APPS, "touch_gpidma",
			VSMMU_APPS_TOUCH_SMR_BASE, VSMMU_APPS_TOUCH_SMR_CNT,
			VSMMU_APPS_TOUCH_CB_BASE,  VSMMU_APPS_TOUCH_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_BT_GPI_COLD] = {
			VENICE_SMMU_CLIENT_BT_GPI_COLD, VENICE_SMMU_INST_APPS, "bt_gpi_cold",
			VSMMU_APPS_BT_COLD_SMR_BASE, VSMMU_APPS_BT_COLD_SMR_CNT,
			VSMMU_APPS_BT_COLD_CB_BASE,  VSMMU_APPS_BT_COLD_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_IPA] = {
			VENICE_SMMU_CLIENT_IPA, VENICE_SMMU_INST_APPS, "ipa_cellular",
			VSMMU_APPS_IPA_SMR_BASE, VSMMU_APPS_IPA_SMR_CNT,
			VSMMU_APPS_IPA_CB_BASE,  VSMMU_APPS_IPA_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_CAMSS] = {
			VENICE_SMMU_CLIENT_CAMSS, VENICE_SMMU_INST_APPS, "camss_rdi",
			VSMMU_APPS_CAMSS_SMR_BASE, VSMMU_APPS_CAMSS_SMR_CNT,
			VSMMU_APPS_CAMSS_CB_BASE,  VSMMU_APPS_CAMSS_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_VIDC] = {
			VENICE_SMMU_CLIENT_VIDC, VENICE_SMMU_INST_APPS, "vidc_iris",
			VSMMU_APPS_VIDC_SMR_BASE, VSMMU_APPS_VIDC_SMR_CNT,
			VSMMU_APPS_VIDC_CB_BASE,  VSMMU_APPS_VIDC_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_ADRENO_KGSL] = {
			VENICE_SMMU_CLIENT_ADRENO_KGSL, VENICE_SMMU_INST_KGSL, "adreno_kgsl",
			VSMMU_KGSL_ADRENO_SMR_BASE, VSMMU_KGSL_ADRENO_SMR_CNT,
			VSMMU_KGSL_ADRENO_CB_BASE,  VSMMU_KGSL_ADRENO_CB_CNT,
			false, true
		},
		[VENICE_SMMU_CLIENT_DYNAMIC_EXT] = {
			VENICE_SMMU_CLIENT_DYNAMIC_EXT, VENICE_SMMU_INST_APPS, "dynamic_ext",
			VSMMU_APPS_DYN_SMR_BASE, VSMMU_APPS_DYN_SMR_LIMIT - VSMMU_APPS_DYN_SMR_BASE,
			VSMMU_APPS_DYN_CB_BASE,  VSMMU_APPS_DYN_CB_LIMIT - VSMMU_APPS_DYN_CB_BASE,
			false, true
		},
		[VENICE_SMMU_CLIENT_TZ_HYP_RSVD] = {
			VENICE_SMMU_CLIENT_TZ_HYP_RSVD, VENICE_SMMU_INST_APPS, "tz_hyp_rsvd",
			VSMMU_APPS_TZ_HYP_SMR_BASE, VENICE_APPS_SMMU_NUM_SMRS - VSMMU_APPS_TZ_HYP_SMR_BASE,
			VSMMU_APPS_TZ_HYP_CB_BASE,  VENICE_APPS_SMMU_NUM_CBS - VSMMU_APPS_TZ_HYP_CB_BASE,
			false, false
		}
	};

	if ((uint32_t)client >= (uint32_t)VENICE_SMMU_CLIENT_COUNT) {
		return NULL;
	}
	return &k_table[(uint32_t)client];
}

/* =========================================================================
 * 5. Pure Helpers: Physical Base Validation, Ternary-CAM Overlap & Guards
 * ========================================================================= */

static inline void
vsmmu_memzero(void *dst, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;
	for (size_t i = 0; i < len; i++) {
		p[i] = 0u;
	}
}

static inline void
vsmmu_spin_lock(uint32_t *lock_word)
{
	while (__atomic_exchange_n(lock_word, 1u, __ATOMIC_ACQUIRE) != 0u) {
		while (__atomic_load_n(lock_word, __ATOMIC_RELAXED) != 0u) {
#if defined(__aarch64__)
			__asm__ volatile("yield" ::: "memory");
#else
			__asm__ volatile("" ::: "memory");
#endif
		}
	}
}

static inline void
vsmmu_spin_unlock(uint32_t *lock_word)
{
	__atomic_store_n(lock_word, 0u, __ATOMIC_RELEASE);
}

static inline void
vsmmu_bmap_set(uint64_t *bmap, uint32_t bit)
{
	__atomic_fetch_or(&bmap[bit >> 6], (1ULL << (bit & 63u)), __ATOMIC_ACQ_REL);
}

static inline void
vsmmu_bmap_clear(uint64_t *bmap, uint32_t bit)
{
	__atomic_fetch_and(&bmap[bit >> 6], ~(1ULL << (bit & 63u)), __ATOMIC_ACQ_REL);
}

static inline bool
vsmmu_bmap_test(const uint64_t *bmap, uint32_t bit)
{
	uint64_t word = __atomic_load_n(&bmap[bit >> 6], __ATOMIC_ACQUIRE);
	return ((word >> (bit & 63u)) & 1ULL) != 0ULL;
}

static inline bool
venice_smmu_validate_phys(enum venice_smmu_instance_id inst, uint64_t phys)
{
	if (phys == VENICE_SMMU_LEGACY_SM7325_PHYS) {
		return false;
	}
	if (inst == VENICE_SMMU_INST_APPS) {
		return phys == VENICE_APPS_SMMU_PHYS;
	}
	if (inst == VENICE_SMMU_INST_KGSL) {
		return phys == VENICE_KGSL_SMMU_PHYS;
	}
	return false;
}

/*
 * Exact ARM SMMUv2 Ternary-CAM overlap predicate:
 * Stream s matches (sid, mask) iff ((s ^ sid) & ~mask) == 0.
 * Therefore (sid_a, mask_a) and (sid_b, mask_b) share at least one 15-bit SID s
 * iff ((sid_a ^ sid_b) & ~(mask_a | mask_b) & 0x7fff) == 0.
 */
static inline bool
venice_smmu_ternary_overlap(uint16_t sid_a, uint16_t mask_a, uint16_t sid_b, uint16_t mask_b)
{
	uint32_t diff = ((uint32_t)sid_a ^ (uint32_t)sid_b) & 0x7fffu;
	uint32_t wild = ((uint32_t)mask_a | (uint32_t)mask_b) & 0x7fffu;
	return (diff & ~wild) == 0u;
}

static inline uint32_t
venice_smmu_encode_smr(uint16_t sid, uint16_t mask)
{
	return VSMMU_SMR_VALID |
	       (((uint32_t)mask & VSMMU_SMR_MASK_MASK) << VSMMU_SMR_MASK_SHIFT) |
	       ((uint32_t)sid & VSMMU_SMR_ID_MASK);
}

static inline bool
venice_smmu_is_tz_secure_sid(enum venice_smmu_instance_id inst, uint16_t sid, uint16_t mask)
{
	if (inst != VENICE_SMMU_INST_APPS) {
		return false;
	}
	if (venice_smmu_ternary_overlap(sid, mask, VSMMU_VIDC_SEC_SID0, 0u) ||
	    venice_smmu_ternary_overlap(sid, mask, VSMMU_VIDC_SEC_SID1, 0u) ||
	    venice_smmu_ternary_overlap(sid, mask, VSMMU_VIDC_SEC_PXL_SID, 0u) ||
	    venice_smmu_ternary_overlap(sid, mask, VSMMU_VIDC_SEC_BS_SID, VSMMU_VIDC_SEC_BS_MASK)) {
		return true;
	}
	return false;
}

static inline bool
venice_smmu_pcie0_overlaps_pcie1(uint16_t sid, uint16_t mask)
{
	bool hits_pcie0 = venice_smmu_ternary_overlap(sid, mask, VSMMU_PCIE0_SID_RC, 0u) ||
			  venice_smmu_ternary_overlap(sid, mask, VSMMU_PCIE0_SID_EP, 0u);
	if (!hits_pcie0) {
		return false;
	}
	return venice_smmu_ternary_overlap(sid, mask, VSMMU_PCIE1_SID_RC, 0u) ||
	       venice_smmu_ternary_overlap(sid, mask, VSMMU_PCIE1_SID_EP, 0u);
}

/* =========================================================================
 * 6. State Initialization & Live Hardware Register Cross-Check
 * ========================================================================= */

static inline void
venice_smmu_init_inst_locked(struct venice_smmu_inst_state *st,
    enum venice_smmu_instance_id inst)
{
	if (st->initialized != 0u) {
		return;
	}
	st->generation_seq = 1u;
	for (uint32_t i = 0u; i < 3u; i++) {
		st->smr_active_bmap[i] = 0ULL;
	}
	for (uint32_t i = 0u; i < 2u; i++) {
		st->cb_active_bmap[i] = 0ULL;
	}
	for (uint32_t i = 0u; i < VSMMU_MAX_SMRS; i++) {
		st->smr_owner[i] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
		st->smr_home_owner[i] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
		st->smr_sid[i] = 0u;
		st->smr_mask[i] = 0u;
		st->smr_gen[i] = 0u;
	}
	for (uint32_t i = 0u; i < VSMMU_MAX_CBS; i++) {
		st->cb_owner[i] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
		st->cb_home_owner[i] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
		st->cb_gen[i] = 0u;
	}

	/* Populate static home owners for every dedicated client partition */
	for (uint32_t cid = 1u; cid < (uint32_t)VENICE_SMMU_CLIENT_DYNAMIC_EXT; cid++) {
		const struct venice_smmu_partition_desc *d =
		    venice_smmu_get_partition_desc((enum venice_smmu_client_id)cid);
		if (d == NULL || d->inst != inst) {
			continue;
		}
		for (uint32_t s = 0u; s < d->smr_count && (d->smr_base + s) < VSMMU_MAX_SMRS; s++) {
			st->smr_home_owner[d->smr_base + s] = (uint8_t)cid;
		}
		for (uint32_t c = 0u; c < d->cb_count && (d->cb_base + c) < VSMMU_MAX_CBS; c++) {
			st->cb_home_owner[d->cb_base + c] = (uint8_t)cid;
		}
	}

	/* Permanently mask off TZ / Hypervisor high SMRs and CBs (e.g. CB[84..86]) */
	if (inst == VENICE_SMMU_INST_APPS) {
		for (uint32_t s = VSMMU_APPS_TZ_HYP_SMR_BASE; s < VENICE_APPS_SMMU_NUM_SMRS; s++) {
			vsmmu_bmap_set(st->smr_active_bmap, s);
			st->smr_owner[s] = (uint8_t)VENICE_SMMU_CLIENT_TZ_HYP_RSVD;
			st->smr_home_owner[s] = (uint8_t)VENICE_SMMU_CLIENT_TZ_HYP_RSVD;
		}
		for (uint32_t c = VSMMU_APPS_TZ_HYP_CB_BASE; c < VENICE_APPS_SMMU_NUM_CBS; c++) {
			vsmmu_bmap_set(st->cb_active_bmap, c);
			st->cb_owner[c] = (uint8_t)VENICE_SMMU_CLIENT_TZ_HYP_RSVD;
			st->cb_home_owner[c] = (uint8_t)VENICE_SMMU_CLIENT_TZ_HYP_RSVD;
		}
	} else if (inst == VENICE_SMMU_INST_KGSL) {
		for (uint32_t s = VSMMU_KGSL_TZ_HYP_SMR_BASE; s < VENICE_KGSL_SMMU_NUM_SMRS; s++) {
			vsmmu_bmap_set(st->smr_active_bmap, s);
			st->smr_owner[s] = (uint8_t)VENICE_SMMU_CLIENT_TZ_HYP_RSVD;
			st->smr_home_owner[s] = (uint8_t)VENICE_SMMU_CLIENT_TZ_HYP_RSVD;
		}
		for (uint32_t c = VSMMU_KGSL_TZ_HYP_CB_BASE; c < VENICE_KGSL_SMMU_NUM_CBS; c++) {
			vsmmu_bmap_set(st->cb_active_bmap, c);
			st->cb_owner[c] = (uint8_t)VENICE_SMMU_CLIENT_TZ_HYP_RSVD;
			st->cb_home_owner[c] = (uint8_t)VENICE_SMMU_CLIENT_TZ_HYP_RSVD;
		}
	}
	st->initialized = 1u;
}

static inline void
venice_smmu_read_geometry(const struct venice_smmu_hw_ops *ops,
    enum venice_smmu_instance_id inst,
    uint32_t *out_num_smrs, uint32_t *out_num_cbs,
    uint32_t *out_page_size, uint32_t *out_global_pages)
{
	uint32_t idr0 = ops->rd32(ops->ctx, VSMMU_GR0_IDR0);
	uint32_t idr1 = ops->rd32(ops->ctx, VSMMU_GR0_IDR1);
	uint32_t nsmr = idr0 & 0xffu;
	uint32_t ncb  = idr1 & 0xffu;
	uint32_t pgsz = ((idr1 >> 31) != 0u) ? 0x10000u : 0x1000u;
	uint32_t gpgs = 2u << ((idr1 >> 28) & 7u);
	uint32_t max_smr = (inst == VENICE_SMMU_INST_KGSL) ?
	    VENICE_KGSL_SMMU_NUM_SMRS : VENICE_APPS_SMMU_NUM_SMRS;
	uint32_t max_cb = (inst == VENICE_SMMU_INST_KGSL) ?
	    VENICE_KGSL_SMMU_NUM_CBS : VENICE_APPS_SMMU_NUM_CBS;

	if (nsmr == 0u || nsmr > max_smr) {
		nsmr = max_smr;
	}
	if (ncb == 0u || ncb > max_cb) {
		ncb = max_cb;
	}
	*out_num_smrs = nsmr;
	*out_num_cbs = ncb;
	*out_page_size = pgsz;
	*out_global_pages = gpgs;
}

/*
 * Check whether ANY active hardware SMR[0..num_smrs-1] (excluding ignore_slots)
 * ternary-overlaps (req_sid, req_mask). Guarantees GFSR.MULTI == 0 across all
 * 0x0000..0x7fff SIDs before any SMR register is programmed.
 */
static inline bool
venice_smmu_find_hw_overlap(const struct venice_smmu_hw_ops *ops,
    uint32_t num_smrs, uint16_t req_sid, uint16_t req_mask,
    const uint32_t *ignore_slots, uint32_t num_ignore,
    uint32_t *out_conflict_slot, uint32_t *out_conflict_smr)
{
	for (uint32_t i = 0u; i < num_smrs && i < VSMMU_MAX_SMRS; i++) {
		bool ignored = false;
		for (uint32_t k = 0u; k < num_ignore; k++) {
			if (ignore_slots[k] == i) {
				ignored = true;
				break;
			}
		}
		if (ignored) {
			continue;
		}
		uint32_t hw_smr = ops->rd32(ops->ctx, VSMMU_GR0_SMR(i));
		if ((hw_smr & VSMMU_SMR_VALID) == 0u) {
			continue;
		}
		uint16_t hw_sid  = (uint16_t)(hw_smr & VSMMU_SMR_ID_MASK);
		uint16_t hw_mask = (uint16_t)((hw_smr >> VSMMU_SMR_MASK_SHIFT) & VSMMU_SMR_MASK_MASK);
		if (venice_smmu_ternary_overlap(req_sid, req_mask, hw_sid, hw_mask)) {
			if (out_conflict_slot != NULL) {
				*out_conflict_slot = i;
			}
			if (out_conflict_smr != NULL) {
				*out_conflict_smr = hw_smr;
			}
			return true;
		}
	}
	return false;
}

static inline bool
venice_smmu_cb_referenced_by_other_smr(const struct venice_smmu_hw_ops *ops,
    uint32_t num_smrs, uint32_t cb,
    const uint32_t *ignore_slots, uint32_t num_ignore)
{
	for (uint32_t i = 0u; i < num_smrs && i < VSMMU_MAX_SMRS; i++) {
		bool ignored = false;
		for (uint32_t k = 0u; k < num_ignore; k++) {
			if (ignore_slots[k] == i) {
				ignored = true;
				break;
			}
		}
		if (ignored) {
			continue;
		}
		uint32_t hw_smr = ops->rd32(ops->ctx, VSMMU_GR0_SMR(i));
		if ((hw_smr & VSMMU_SMR_VALID) == 0u) {
			continue;
		}
		uint32_t hw_s2cr = ops->rd32(ops->ctx, VSMMU_GR0_S2CR(i));
		if ((hw_s2cr & VSMMU_S2CR_TYPE_MASK) == VSMMU_S2CR_TYPE_TRANS &&
		    (hw_s2cr & VSMMU_S2CR_CBNDX_MASK) == cb) {
			return true;
		}
	}
	return false;
}

static inline bool
venice_smmu_cb_selectable_locked(const struct venice_smmu_inst_state *st,
    const struct venice_smmu_hw_ops *ops,
    enum venice_smmu_instance_id inst,
    enum venice_smmu_client_id client,
    bool is_handoff_client,
    uint32_t num_smrs, uint32_t num_cbs,
    uint32_t smmu_pgsz, uint32_t global_pages,
    uint32_t cb,
    const uint32_t *handoff_slots, uint32_t num_handoff_slots)
{
	if (cb >= num_cbs || cb >= VSMMU_MAX_CBS) {
		return false;
	}
	/* Protect TZ/HYP high CBs unconditionally */
	if (inst == VENICE_SMMU_INST_APPS && cb >= VSMMU_APPS_TZ_HYP_CB_BASE) {
		return false;
	}
	if (inst == VENICE_SMMU_INST_KGSL && cb >= VSMMU_KGSL_TZ_HYP_CB_BASE) {
		return false;
	}
	/* Protect XBL handoff CB[0..5] from non-handoff drivers even when SMR[7] is cleared */
	if (inst == VENICE_SMMU_INST_APPS && cb < VSMMU_APPS_HANDOFF_CB_LIMIT && !is_handoff_client) {
		return false;
	}
	/* Software active bitmap & partition home-owner check */
	if (vsmmu_bmap_test(st->cb_active_bmap, cb)) {
		return false;
	}
	uint8_t home = st->cb_home_owner[cb];
	if (home != (uint8_t)VENICE_SMMU_CLIENT_NONE && home != (uint8_t)client) {
		return false;
	}

	/* Live hardware S2CR cross-check */
	if (venice_smmu_cb_referenced_by_other_smr(ops, num_smrs, cb,
	        handoff_slots, num_handoff_slots)) {
		return false;
	}

	uint32_t cb_off = (global_pages + cb) * smmu_pgsz;
	uint32_t sctlr  = ops->rd32(ops->ctx, cb_off + VSMMU_CB_SCTLR);
	if ((sctlr & VSMMU_CB_SCTLR_M) != 0u && !is_handoff_client) {
		return false;
	}
	/* If SCTLR.M == 0, power-on SRAM may hold random non-zero TTBR0 bits on uninitialized
	 * banks; however if CBAR is already configured AND TTBR0 holds a live ASID-tagged root
	 * while SCTLR.M == 1, we already rejected above. Check GR1_CBAR/CBA2R for EL2/Stage-2 lock: */
	uint32_t cbar  = ops->rd32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBAR(cb));
	uint32_t cba2r = ops->rd32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBA2R(cb));
	if (cbar == 0xffffffffu || (cba2r != 0u && (cba2r & ~VSMMU_CBA2R_VA64) != 0u)) {
		return false;
	}
	if (!is_handoff_client && cbar != 0u &&
	    (cbar & VSMMU_CBAR_TYPE_MASK) != VSMMU_CBAR_TYPE_S1_BYPASS_S2) {
		/* Non-zero Stage-2 VMID bank or Fault/S1+S2 bank owned by EL2/TZ: never touch!
		 * Note: Stage-1 (0x10000) left by THIS client's previous sleep/wake cycle IS allowed
		 * here because home == client and cb_active_bmap[cb] == 0, eliminating the v55 CB leak! */
		return false;
	}
	return true;
}

/* =========================================================================
 * 7. Atomic Bundle Claim & Ownership-Verified Teardown APIs
 * ========================================================================= */

static inline int
venice_smmu_claim_bundle_ex(struct venice_smmu_global_state *gstate,
    enum venice_smmu_instance_id inst,
    uint64_t smmu_phys,
    enum venice_smmu_client_id client,
    const struct venice_smmu_hw_ops *ops,
    const struct venice_smmu_stream_spec *streams,
    uint32_t num_streams,
    uint32_t num_cbs_wanted,
    bool probe_gr1_stage1,
    struct venice_smmu_lease *out_lease)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL ||
	    out_lease == NULL || streams == NULL ||
	    num_streams == 0u || num_streams > VSMMU_MAX_BUNDLE_STREAMS ||
	    num_cbs_wanted == 0u || num_cbs_wanted > VSMMU_MAX_BUNDLE_CBS) {
		return VENICE_SMMU_ERR_INVAL;
	}
	vsmmu_memzero(out_lease, sizeof(*out_lease));
	if (!venice_smmu_validate_phys(inst, smmu_phys)) {
		return VENICE_SMMU_ERR_BAD_PHYS;
	}

	const struct venice_smmu_partition_desc *desc = venice_smmu_get_partition_desc(client);
	if (desc == NULL || client == VENICE_SMMU_CLIENT_NONE ||
	    client == VENICE_SMMU_CLIENT_TZ_HYP_RSVD || desc->inst != inst) {
		return VENICE_SMMU_ERR_INVAL;
	}

	/* Validate every requested stream for 15-bit bounds, TZ secure SID policy,
	 * PCIe0 vs PCIe1 wide-mask hazard, and intra-bundle ternary disjointness. */
	for (uint32_t i = 0u; i < num_streams; i++) {
		if (streams[i].sid > VSMMU_SMR_ID_MASK ||
		    streams[i].mask > VSMMU_SMR_MASK_MASK ||
		    streams[i].cb_rel_idx >= num_cbs_wanted) {
			return VENICE_SMMU_ERR_INVAL;
		}
		if (venice_smmu_is_tz_secure_sid(inst, streams[i].sid, streams[i].mask)) {
			return VENICE_SMMU_ERR_SECURE_SID;
		}
		if (inst == VENICE_SMMU_INST_APPS &&
		    venice_smmu_pcie0_overlaps_pcie1(streams[i].sid, streams[i].mask)) {
			return VENICE_SMMU_ERR_WIDE_PCIE_MASK;
		}
		for (uint32_t j = i + 1u; j < num_streams; j++) {
			if (venice_smmu_ternary_overlap(streams[i].sid, streams[i].mask,
			        streams[j].sid, streams[j].mask)) {
				return VENICE_SMMU_ERR_MULTI_MATCH;
			}
		}
	}

	if (gstate == NULL) {
		gstate = &g_venice_smmu_global_state;
	}
	struct venice_smmu_inst_state *st = &gstate->inst[(uint32_t)inst];
	vsmmu_spin_lock(&st->spinlock);
	venice_smmu_init_inst_locked(st, inst);

	uint32_t hw_num_smrs = 0u, hw_num_cbs = 0u, smmu_pgsz = 0u, global_pages = 0u;
	venice_smmu_read_geometry(ops, inst, &hw_num_smrs, &hw_num_cbs, &smmu_pgsz, &global_pages);

	/* Select SMR slots: first from client's dedicated static partition, then dynamic pool */
	uint32_t chosen_smrs[VSMMU_MAX_BUNDLE_STREAMS];
	uint32_t num_chosen_smrs = 0u;
	for (uint32_t k = 0u; k < num_streams; k++) {
		uint32_t found_slot = ~0u;

		/* If handoff client, allow matching existing XBL SMR in its own partition */
		for (uint32_t s = 0u; s < desc->smr_count; s++) {
			uint32_t cand = desc->smr_base + s;
			bool dup = false;
			for (uint32_t p = 0u; p < num_chosen_smrs; p++) {
				if (chosen_smrs[p] == cand) {
					dup = true;
					break;
				}
			}
			if (dup || cand >= hw_num_smrs || vsmmu_bmap_test(st->smr_active_bmap, cand)) {
				continue;
			}
			uint32_t hw_smr = ops->rd32(ops->ctx, VSMMU_GR0_SMR(cand));
			if ((hw_smr & VSMMU_SMR_VALID) != 0u) {
				if (desc->is_handoff &&
				    hw_smr == venice_smmu_encode_smr(streams[k].sid, streams[k].mask)) {
					found_slot = cand;
					break;
				}
				continue;
			}
			if (!desc->is_handoff) {
				found_slot = cand;
				break;
			}
		}
		/* Handoff client fallback if XBL left slot invalid (e.g. cold boot UFS5/Display) */
		if (found_slot == ~0u && desc->is_handoff) {
			for (uint32_t s = 0u; s < desc->smr_count; s++) {
				uint32_t cand = desc->smr_base + s;
				bool dup = false;
				for (uint32_t p = 0u; p < num_chosen_smrs; p++) {
					if (chosen_smrs[p] == cand) {
						dup = true;
						break;
					}
				}
				if (dup || cand >= hw_num_smrs || vsmmu_bmap_test(st->smr_active_bmap, cand)) {
					continue;
				}
				uint32_t hw_smr = ops->rd32(ops->ctx, VSMMU_GR0_SMR(cand));
				if ((hw_smr & VSMMU_SMR_VALID) == 0u) {
					found_slot = cand;
					break;
				}
			}
		}
		/* Dynamic overflow pool fallback if static partition exhausted */
		if (found_slot == ~0u && desc->allow_dyn_fallback) {
			uint32_t dyn_base = (inst == VENICE_SMMU_INST_KGSL) ?
			    VSMMU_KGSL_DYN_SMR_BASE : VSMMU_APPS_DYN_SMR_BASE;
			uint32_t dyn_lim = (inst == VENICE_SMMU_INST_KGSL) ?
			    VSMMU_KGSL_DYN_SMR_LIMIT : VSMMU_APPS_DYN_SMR_LIMIT;
			if (dyn_lim > hw_num_smrs) {
				dyn_lim = hw_num_smrs;
			}
			for (uint32_t cand = dyn_base; cand < dyn_lim; cand++) {
				bool dup = false;
				for (uint32_t p = 0u; p < num_chosen_smrs; p++) {
					if (chosen_smrs[p] == cand) {
						dup = true;
						break;
					}
				}
				if (dup || vsmmu_bmap_test(st->smr_active_bmap, cand)) {
					continue;
				}
				uint32_t hw_smr = ops->rd32(ops->ctx, VSMMU_GR0_SMR(cand));
				if ((hw_smr & VSMMU_SMR_VALID) == 0u) {
					found_slot = cand;
					break;
				}
			}
		}
		if (found_slot == ~0u) {
			st->claim_fail_cnt++;
			vsmmu_spin_unlock(&st->spinlock);
			return VENICE_SMMU_ERR_NO_FREE_SMR;
		}
		chosen_smrs[num_chosen_smrs++] = found_slot;
	}

	/* Full 140-SMR Ternary-CAM overlap check against ALL other live hardware SMRs */
	for (uint32_t k = 0u; k < num_streams; k++) {
		if (venice_smmu_find_hw_overlap(ops, hw_num_smrs,
		        streams[k].sid, streams[k].mask,
		        chosen_smrs, num_chosen_smrs, NULL, NULL)) {
			st->multi_match_prevented_cnt++;
			st->claim_fail_cnt++;
			vsmmu_spin_unlock(&st->spinlock);
			return VENICE_SMMU_ERR_MULTI_MATCH;
		}
	}

	/* Select Context Banks: first from client's static partition, then dynamic pool */
	uint32_t chosen_cbs[VSMMU_MAX_BUNDLE_CBS];
	uint32_t num_chosen_cbs = 0u;
	for (uint32_t c = 0u; c < num_cbs_wanted; c++) {
		uint32_t found_cb = ~0u;

		for (uint32_t idx = 0u; idx < desc->cb_count; idx++) {
			uint32_t cand = desc->cb_base + idx;
			bool dup = false;
			for (uint32_t p = 0u; p < num_chosen_cbs; p++) {
				if (chosen_cbs[p] == cand) {
					dup = true;
					break;
				}
			}
			if (dup || !venice_smmu_cb_selectable_locked(st, ops, inst, client,
			        desc->is_handoff, hw_num_smrs, hw_num_cbs,
			        smmu_pgsz, global_pages, cand,
			        desc->is_handoff ? chosen_smrs : NULL,
			        desc->is_handoff ? num_chosen_smrs : 0u)) {
				continue;
			}
			if (probe_gr1_stage1 && !desc->is_handoff) {
				uint32_t cb_off = (global_pages + cand) * smmu_pgsz;
				ops->wr32(ops->ctx, cb_off + VSMMU_CB_SCTLR, 0u);
				ops->wr32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBA2R(cand), VSMMU_CBA2R_VA64);
				ops->wr32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBAR(cand), VSMMU_CBAR_STAGE1_DEFAULT);
				uint32_t rb_cba2r = ops->rd32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBA2R(cand));
				uint32_t rb_cbar  = ops->rd32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBAR(cand));
				if ((rb_cba2r & VSMMU_CBA2R_VA64) == 0u ||
				    (rb_cbar & VSMMU_CBAR_TYPE_MASK) != VSMMU_CBAR_TYPE_S1_BYPASS_S2) {
					continue;
				}
			}
			found_cb = cand;
			break;
		}

		if (found_cb == ~0u && desc->allow_dyn_fallback) {
			uint32_t dyn_base = (inst == VENICE_SMMU_INST_KGSL) ?
			    VSMMU_KGSL_DYN_CB_BASE : VSMMU_APPS_DYN_CB_BASE;
			uint32_t dyn_lim = (inst == VENICE_SMMU_INST_KGSL) ?
			    VSMMU_KGSL_DYN_CB_LIMIT : VSMMU_APPS_DYN_CB_LIMIT;
			if (dyn_lim > hw_num_cbs) {
				dyn_lim = hw_num_cbs;
			}
			for (uint32_t cand = dyn_base; cand < dyn_lim; cand++) {
				bool dup = false;
				for (uint32_t p = 0u; p < num_chosen_cbs; p++) {
					if (chosen_cbs[p] == cand) {
						dup = true;
						break;
					}
				}
				if (dup || !venice_smmu_cb_selectable_locked(st, ops, inst, client,
				        false, hw_num_smrs, hw_num_cbs,
				        smmu_pgsz, global_pages, cand, NULL, 0u)) {
					continue;
				}
				if (probe_gr1_stage1) {
					uint32_t cb_off = (global_pages + cand) * smmu_pgsz;
					ops->wr32(ops->ctx, cb_off + VSMMU_CB_SCTLR, 0u);
					ops->wr32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBA2R(cand), VSMMU_CBA2R_VA64);
					ops->wr32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBAR(cand), VSMMU_CBAR_STAGE1_DEFAULT);
					uint32_t rb_cba2r = ops->rd32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBA2R(cand));
					uint32_t rb_cbar  = ops->rd32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBAR(cand));
					if ((rb_cba2r & VSMMU_CBA2R_VA64) == 0u ||
					    (rb_cbar & VSMMU_CBAR_TYPE_MASK) != VSMMU_CBAR_TYPE_S1_BYPASS_S2) {
						continue;
					}
				}
				found_cb = cand;
				break;
			}
		}

		if (found_cb == ~0u) {
			st->claim_fail_cnt++;
			vsmmu_spin_unlock(&st->spinlock);
			return VENICE_SMMU_ERR_NO_FREE_CB;
		}
		chosen_cbs[num_chosen_cbs++] = found_cb;
	}

	/* Commit atomic reservation & populate lease baseline */
	uint32_t gen = st->generation_seq++;
	if (gen == 0u) {
		gen = st->generation_seq++;
	}

	out_lease->active       = true;
	out_lease->is_handoff   = desc->is_handoff;
	out_lease->inst         = inst;
	out_lease->client       = client;
	out_lease->generation   = gen;
	out_lease->smmu_pgsz    = smmu_pgsz;
	out_lease->global_pages = global_pages;
	out_lease->num_cbs      = num_chosen_cbs;
	out_lease->num_smrs     = num_chosen_smrs;

	for (uint32_t c = 0u; c < num_chosen_cbs; c++) {
		uint32_t cb = chosen_cbs[c];
		uint32_t cb_off = (global_pages + cb) * smmu_pgsz;
		vsmmu_bmap_set(st->cb_active_bmap, cb);
		st->cb_owner[cb] = (uint8_t)client;
		st->cb_gen[cb]   = gen;

		out_lease->cbs[c] = cb;
		out_lease->orig_cbar[c]  = ops->rd32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBAR(cb));
		out_lease->orig_cba2r[c] = ops->rd32(ops->ctx, smmu_pgsz + VSMMU_GR1_CBA2R(cb));
		/* Never save uninitialized power-on SRAM garbage for non-handoff CBs (>= 6)! */
		out_lease->orig_cb_sctlr[c] = desc->is_handoff ?
		    ops->rd32(ops->ctx, cb_off + VSMMU_CB_SCTLR) : 0u;
	}

	for (uint32_t k = 0u; k < num_chosen_smrs; k++) {
		uint32_t slot = chosen_smrs[k];
		vsmmu_bmap_set(st->smr_active_bmap, slot);
		st->smr_owner[slot] = (uint8_t)client;
		st->smr_sid[slot]   = streams[k].sid;
		st->smr_mask[slot]  = streams[k].mask;
		st->smr_gen[slot]   = gen;

		out_lease->smrs[k]       = slot;
		out_lease->sids[k]       = streams[k].sid;
		out_lease->masks[k]      = streams[k].mask;
		out_lease->smr_cb_rel[k] = streams[k].cb_rel_idx;
		out_lease->orig_smr_val[k]  = desc->is_handoff ?
		    ops->rd32(ops->ctx, VSMMU_GR0_SMR(slot)) : 0u;
		out_lease->orig_s2cr_val[k] = desc->is_handoff ?
		    ops->rd32(ops->ctx, VSMMU_GR0_S2CR(slot)) : VSMMU_S2CR_TYPE_FAULT;
	}

	st->claim_ok_cnt++;
	vsmmu_spin_unlock(&st->spinlock);
	return VENICE_SMMU_OK;
}

static inline int
venice_smmu_claim_bundle(enum venice_smmu_instance_id inst,
    uint64_t smmu_phys,
    enum venice_smmu_client_id client,
    const struct venice_smmu_hw_ops *ops,
    const struct venice_smmu_stream_spec *streams,
    uint32_t num_streams,
    uint32_t num_cbs_wanted,
    bool probe_gr1_stage1,
    struct venice_smmu_lease *out_lease)
{
	return venice_smmu_claim_bundle_ex(&g_venice_smmu_global_state, inst, smmu_phys,
	    client, ops, streams, num_streams, num_cbs_wanted, probe_gr1_stage1, out_lease);
}

/*
 * Program Stage-1 translation (or Stage-1 M=0 bypass when bypass_mode == true)
 * onto an already-claimed lease and verify hardware/hypervisor acceptance.
 */
static inline int
venice_smmu_program_lease(const struct venice_smmu_hw_ops *ops,
    const struct venice_smmu_lease *lease,
    const uint64_t *ttbr0_pa_per_cb,
    uint32_t tcr_val,
    uint32_t tcr2_val,
    uint32_t mair0_val,
    uint32_t actlr_val,
    bool write_actlr,
    bool bypass_mode)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL ||
	    lease == NULL || !lease->active) {
		return VENICE_SMMU_ERR_INVAL;
	}
	if (!bypass_mode && ttbr0_pa_per_cb == NULL) {
		return VENICE_SMMU_ERR_INVAL;
	}

	/* Clear GR0_CR2 bit 26 if set (Linux qsmmuv500_cfg_probe parity) */
	uint32_t cr2 = ops->rd32(ops->ctx, VSMMU_GR0_CR2);
	if ((cr2 & (1u << 26)) != 0u) {
		ops->wr32(ops->ctx, VSMMU_GR0_CR2, cr2 & ~(1u << 26));
	}

	for (uint32_t c = 0u; c < lease->num_cbs; c++) {
		uint32_t cb = lease->cbs[c];
		uint32_t cb_off = (lease->global_pages + cb) * lease->smmu_pgsz;
		uint32_t want_cbar = bypass_mode ?
		    VSMMU_CBAR_BYPASS_S1_DEFAULT : VSMMU_CBAR_STAGE1_DEFAULT;

		ops->wr32(ops->ctx, cb_off + VSMMU_CB_SCTLR, 0u);
		if (!lease->is_handoff) {
			ops->wr32(ops->ctx, lease->smmu_pgsz + VSMMU_GR1_CBA2R(cb), VSMMU_CBA2R_VA64);
			ops->wr32(ops->ctx, lease->smmu_pgsz + VSMMU_GR1_CBAR(cb), want_cbar);
			uint32_t rb_cba2r = ops->rd32(ops->ctx, lease->smmu_pgsz + VSMMU_GR1_CBA2R(cb));
			uint32_t rb_cbar  = ops->rd32(ops->ctx, lease->smmu_pgsz + VSMMU_GR1_CBAR(cb));
			if ((rb_cba2r & VSMMU_CBA2R_VA64) == 0u ||
			    (rb_cbar & VSMMU_CBAR_TYPE_MASK) != VSMMU_CBAR_TYPE_S1_BYPASS_S2) {
				return VENICE_SMMU_ERR_HV_DENIED;
			}
		}
		if (write_actlr) {
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_ACTLR, actlr_val);
		}
		if (bypass_mode) {
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TCR2, 0x60u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TCR, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR0_LO, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR0_HI, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR1_LO, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR1_HI, 0u);
		} else {
			uint64_t root = (ttbr0_pa_per_cb[c] & 0x0000fffffffff000ULL) |
					((uint64_t)cb << 48);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TCR2, tcr2_val);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TCR, tcr_val);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR0_LO, (uint32_t)root);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR0_HI, (uint32_t)(root >> 32));
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR1_LO, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR1_HI, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_MAIR0, mair0_val);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_MAIR1, 0u);
		}
		ops->wr32(ops->ctx, cb_off + VSMMU_CB_FSR, VSMMU_CB_FSR_ALL);
		ops->wr32(ops->ctx, cb_off + VSMMU_CB_TLBIASID, cb);
		ops->wr32(ops->ctx, cb_off + VSMMU_CB_TLBSYNC, 1u);
		for (uint32_t spin = 0u; spin < 5000u; spin++) {
			if ((ops->rd32(ops->ctx, cb_off + VSMMU_CB_TLBSTATUS) & 1u) == 0u) {
				break;
			}
			if (ops->udelay != NULL) {
				ops->udelay(ops->ctx, 1u);
			}
			if (spin + 1u == 5000u) {
				return VENICE_SMMU_ERR_TLB_TIMEOUT;
			}
		}

		uint32_t want_sctlr = bypass_mode ?
		    VSMMU_CB_SCTLR_BYP_DEFAULT : VSMMU_CB_SCTLR_S1_DEFAULT;
		ops->wr32(ops->ctx, cb_off + VSMMU_CB_SCTLR, want_sctlr);
		uint32_t got_sctlr = ops->rd32(ops->ctx, cb_off + VSMMU_CB_SCTLR);
		if (bypass_mode ? ((got_sctlr & VSMMU_CB_SCTLR_M) != 0u) :
		                  ((got_sctlr & VSMMU_CB_SCTLR_M) == 0u)) {
			return VENICE_SMMU_ERR_HV_DENIED;
		}
	}

	uint32_t pre_sgfsr = ops->rd32(ops->ctx, VSMMU_GR0_SGFSR);
	for (uint32_t k = 0u; k < lease->num_smrs; k++) {
		uint32_t slot = lease->smrs[k];
		uint32_t cb = lease->cbs[lease->smr_cb_rel[k]];
		uint32_t want_s2cr = VSMMU_S2CR_TYPE_TRANS | cb;
		uint32_t want_smr  = venice_smmu_encode_smr(lease->sids[k], lease->masks[k]);

		ops->wr32(ops->ctx, VSMMU_GR0_S2CR(slot), want_s2cr);
		ops->wr32(ops->ctx, VSMMU_GR0_SMR(slot), want_smr);

		uint32_t got_smr  = ops->rd32(ops->ctx, VSMMU_GR0_SMR(slot));
		uint32_t got_s2cr = ops->rd32(ops->ctx, VSMMU_GR0_S2CR(slot));
		uint32_t post_sgfsr = ops->rd32(ops->ctx, VSMMU_GR0_SGFSR);
		if (got_smr != want_smr ||
		    (got_s2cr & (VSMMU_S2CR_TYPE_MASK | VSMMU_S2CR_CBNDX_MASK)) != want_s2cr ||
		    ((post_sgfsr & ~pre_sgfsr) & VSMMU_SGFSR_MULTI) != 0u) {
			return VENICE_SMMU_ERR_HV_DENIED;
		}
	}
	return VENICE_SMMU_OK;
}

/*
 * Ownership-verified teardown of a client lease:
 *   - Verifies software owner + generation token AND live SMR register contents
 *     before touching any SMR, S2CR, or CB register!
 *   - Never faults or disables a slot owned by another driver!
 *   - Never writes uninitialized power-on SRAM garbage back to CB_SCTLR/TTBR0!
 *   - Never writes GR1_CBAR/CBA2R on teardown (EL2 Stage-2 safety).
 */
static inline int
venice_smmu_release_bundle_ex(struct venice_smmu_global_state *gstate,
    const struct venice_smmu_hw_ops *ops,
    struct venice_smmu_lease *lease,
    bool touch_hw)
{
	if (lease == NULL || !lease->active) {
		return VENICE_SMMU_OK;
	}
	if (touch_hw && (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL)) {
		return VENICE_SMMU_ERR_INVAL;
	}
	if ((uint32_t)lease->inst >= (uint32_t)VENICE_SMMU_INST_COUNT) {
		return VENICE_SMMU_ERR_INVAL;
	}
	if (gstate == NULL) {
		gstate = &g_venice_smmu_global_state;
	}
	struct venice_smmu_inst_state *st = &gstate->inst[(uint32_t)lease->inst];
	vsmmu_spin_lock(&st->spinlock);
	venice_smmu_init_inst_locked(st, lease->inst);

	int rc = VENICE_SMMU_OK;

	/* 1. Release SMR slots ONLY if both software lease AND live SMR match caller */
	for (uint32_t k = 0u; k < lease->num_smrs; k++) {
		uint32_t slot = lease->smrs[k];
		if (slot >= VSMMU_MAX_SMRS ||
		    st->smr_owner[slot] != (uint8_t)lease->client ||
		    st->smr_gen[slot] != lease->generation) {
			st->foreign_teardown_prevented_cnt++;
			rc = VENICE_SMMU_ERR_NOT_OWNER;
			continue;
		}
		if (touch_hw) {
			uint32_t hw_smr = ops->rd32(ops->ctx, VSMMU_GR0_SMR(slot));
			uint32_t expect_smr = venice_smmu_encode_smr(lease->sids[k], lease->masks[k]);
			if ((hw_smr & VSMMU_SMR_VALID) != 0u && hw_smr != expect_smr) {
				/* Live hardware register belongs to another SID! Refuse to clobber! */
				st->foreign_teardown_prevented_cnt++;
				rc = VENICE_SMMU_ERR_HW_MISMATCH;
				continue;
			}
			/* Invalidate SMR.VALID FIRST (or restore XBL handoff SMR), then S2CR */
			if (lease->is_handoff && (lease->orig_smr_val[k] & VSMMU_SMR_VALID) != 0u) {
				ops->wr32(ops->ctx, VSMMU_GR0_S2CR(slot), lease->orig_s2cr_val[k]);
				ops->wr32(ops->ctx, VSMMU_GR0_SMR(slot), lease->orig_smr_val[k]);
			} else {
				ops->wr32(ops->ctx, VSMMU_GR0_SMR(slot), 0u);
				ops->wr32(ops->ctx, VSMMU_GR0_S2CR(slot), 0u);
			}
		}
		st->smr_owner[slot] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
		st->smr_sid[slot]   = 0u;
		st->smr_mask[slot]  = 0u;
		st->smr_gen[slot]   = 0u;
		vsmmu_bmap_clear(st->smr_active_bmap, slot);
	}

	/* 2. Release Context Banks ONLY if owned by caller and unreferenced by other live SMRs */
	for (uint32_t c = 0u; c < lease->num_cbs; c++) {
		uint32_t cb = lease->cbs[c];
		if (cb >= VSMMU_MAX_CBS ||
		    st->cb_owner[cb] != (uint8_t)lease->client ||
		    st->cb_gen[cb] != lease->generation) {
			st->foreign_teardown_prevented_cnt++;
			rc = VENICE_SMMU_ERR_NOT_OWNER;
			continue;
		}
		if (touch_hw) {
			uint32_t hw_num_smrs = (lease->inst == VENICE_SMMU_INST_KGSL) ?
			    VENICE_KGSL_SMMU_NUM_SMRS : VENICE_APPS_SMMU_NUM_SMRS;
			bool still_ref = (!lease->is_handoff) &&
			    venice_smmu_cb_referenced_by_other_smr(ops, hw_num_smrs, cb, NULL, 0u);
			if (still_ref) {
				st->foreign_teardown_prevented_cnt++;
				rc = VENICE_SMMU_ERR_HW_MISMATCH;
				continue;
			}
			uint32_t cb_off = (lease->global_pages + cb) * lease->smmu_pgsz;
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_SCTLR, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR0_LO, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR0_HI, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR1_LO, 0u);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TTBR1_HI, 0u);
			if (!lease->is_handoff) {
				ops->wr32(ops->ctx, cb_off + VSMMU_CB_TCR, 0u);
				ops->wr32(ops->ctx, cb_off + VSMMU_CB_TCR2, 0u);
				ops->wr32(ops->ctx, cb_off + VSMMU_CB_MAIR0, 0u);
				ops->wr32(ops->ctx, cb_off + VSMMU_CB_MAIR1, 0u);
			}
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_FSR, VSMMU_CB_FSR_ALL);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TLBIASID, cb);
			ops->wr32(ops->ctx, cb_off + VSMMU_CB_TLBSYNC, 1u);
			for (uint32_t spin = 0u; spin < 5000u; spin++) {
				if ((ops->rd32(ops->ctx, cb_off + VSMMU_CB_TLBSTATUS) & 1u) == 0u) {
					break;
				}
				if (ops->udelay != NULL) {
					ops->udelay(ops->ctx, 1u);
				}
			}
			if (lease->is_handoff) {
				ops->wr32(ops->ctx, cb_off + VSMMU_CB_SCTLR, lease->orig_cb_sctlr[c]);
			}
		}
		st->cb_owner[cb] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
		st->cb_gen[cb]   = 0u;
		vsmmu_bmap_clear(st->cb_active_bmap, cb);
	}

	lease->active = false;
	if (rc == VENICE_SMMU_OK) {
		st->release_ok_cnt++;
	}
	vsmmu_spin_unlock(&st->spinlock);
	return rc;
}

static inline int
venice_smmu_release_bundle(const struct venice_smmu_hw_ops *ops,
    struct venice_smmu_lease *lease,
    bool touch_hw)
{
	return venice_smmu_release_bundle_ex(&g_venice_smmu_global_state, ops, lease, touch_hw);
}

#ifdef __cplusplus
}
#endif

#endif /* VENICE_SMMU_GLOBAL_MAP_H */
