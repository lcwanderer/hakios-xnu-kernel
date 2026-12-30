/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 (venice, M261DB) Wi-Fi (WCN8841 / cnss-fig + pcie0) probe, RC/PHY bring-up & EP CFG0 core.
 *
 * Verified hardware parameters (android.fdt, gcc-pebble.ko, pci-msm-drv.ko, cnss2.ko):
 *   - Wireless architecture: discrete WCN8841 ("Fig", supported-ids 0x1111) behind pcie0@1c00000;
 *     wpss_pas@9e300000 and pcie1@1c18000 are status="disabled".
 *   - GCC (0x00100000, size 0x70000): noc_vote0 +0x52000 (anoc_ahb bit20, aggre_axi bit24),
 *     noc_vote2 +0x52008 (cnoc_sf bit6), vote +0x52020 (bits 0..8), collapse +0x52154 (bits 0..1),
 *     pcie_0_gdsc +0x6b004 (BCR +0x6b000), pcie_0_phy_gdsc +0x6c000 (BCR +0x6c01c),
 *     CBCRs: slv_q2a 0x6b01c, slv_axi 0x6b020, mstr_axi 0x6b030, cfg_ahb 0x6b040,
 *            aux 0x6b044 (rcgr 0x6b0ac), phy_aux 0x6b054 (rcgr 0x6b0c4), pipe_div2 0x6b064,
 *            pipe 0x6b074 (mux 0x6b0a8), phy_rchng 0x6b084 (rcgr 0x6b08c).
 *   - PCIe0 PARF (0x01c00000, size 0x4000): gated by pcie_0_gdsc + cfg_ahb + aux.
 *     SYS_CTRL +0x00, PM_STTS +0x24, PM_STTS_1 +0x28, PHY_CTRL +0x40, VERSION +0x170,
 *     MHI_CLK_RST +0x174, LTSSM +0x1b0 ([5:0]: 0x11=L0, 0x12=L0s), INT_ALL_MASK +0x22c,
 *     LTSSM_LEGACY +0x2c4, DEVICE_TYPE +0x1000.
 *   - PCIe0 QMP PHY (0x01c06000 via 16K-aligned 0x01c04000 + 0x2000): gated by pcie_0_phy_gdsc + cfg_ahb + phy_aux.
 *     PHY_START +0x400, PHY_STATUS +0x414 (bit 6 == 0 means ready per pcie_phy_is_ready),
 *     PHY_POWER_DOWN +0x440, PHY_PCS_MISC +0x444.
 *   - PCIe0 dm_core/DBI & ELBI (0x0400000000, size 0x4000): gated by all controller clocks (incl. pipe) +
 *     phy_ready + LTSSM L0/L0s. ELBI_SYS_STTS +0xf28 ([17:12] LTSSM), DBI_ID +0x00, LINK_CAP +0x7c,
 *     LINK_CTRL_STATUS +0x80 (bit 29 DLL_ACTIVE, [19:16] speed, [25:20] width).
 *   - TLMM active tile (0x0f100000): gpio102 perst, 103 clkreq, 104 wake, 18 sw_ctrl, 19 wlan_sw_ctrl,
 *     155 sw_ctrl_d0, 156 sw_ctrl_d1, 204 host_sol_init.
 *   - SPMI PMH0104 (SID 2): PPID 0x28e GPIO 7 (wlan-en), PPID 0x28d GPIO 6 (bt-en).
 *   - RPMh cmd_db (0x81c60000): S3C_E0, S4C_E0, S7G_E0, S1J_E1, L2D_E0, L4G_E0, L3K_E1, vrm.wcal.
 *   - apps_smmu (0x02e00000): SID 0x1000 (pcie0 RP/EP), 0x1001 (EP fn1), 0x0c0f (cnss-direct-link).
 */
#ifndef HAKIOS_VENICE_WIFI_CORE_H
#define HAKIOS_VENICE_WIFI_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include "fig_evaluation.h"
#include "fig_board_power.h"
#include "cache.h"
#include "ipc.h"
#include "smmu.h"
#include "spmi.h"

extern lck_mtx_t hakios_aop_mailbox_lock;
extern lck_mtx_t hakios_smmu_lock;

#define VENICE_WIFI_GCC_BASE            0x00100000ULL
#define VENICE_WIFI_GCC_MAP_SIZE        0x00070000u
#define VENICE_GCC_NOC_VOTE0            0x00052000u
#define VENICE_GCC_NOC_CFG_AHB_BIT      (1u << 20)
#define VENICE_GCC_NOC_AGGRE_AXI_BIT    (1u << 24)
#define VENICE_GCC_NOC_VOTE2            0x00052008u
#define VENICE_GCC_NOC_CNOC_SF_BIT      (1u << 6)
#define VENICE_GCC_CFG_NOC_AHB_CBCR     0x00010050u
#define VENICE_GCC_CNOC_SF_AXI_CBCR     0x00010058u
#define VENICE_GCC_AGGRE_NOC_AXI_CBCR   0x00010068u
#define VENICE_GCC_NOC_VOTE0_MASK       (VENICE_GCC_NOC_CFG_AHB_BIT | VENICE_GCC_NOC_AGGRE_AXI_BIT)
#define VENICE_GCC_NOC_VOTE2_MASK       VENICE_GCC_NOC_CNOC_SF_BIT
#define VENICE_GCC_PCIE0_VOTE           0x00052020u
#define VENICE_GCC_PCIE0_CORE_VOTE_MASK 0x0000003fu
#define VENICE_GCC_PCIE0_PIPE_VOTE_MASK 0x000000c0u
#define VENICE_GCC_PCIE0_ALL_VOTE_MASK  0x000001ffu
#define VENICE_GCC_PCIE0_COLLAPSE       0x00052154u
#define VENICE_GCC_PCIE0_GDSC_COL_BIT   (1u << 0)
#define VENICE_GCC_PCIE0_PHY_COL_BIT    (1u << 1)
#define VENICE_GCC_PCIE0_BOTH_COL_MASK  (VENICE_GCC_PCIE0_GDSC_COL_BIT | VENICE_GCC_PCIE0_PHY_COL_BIT)
#define VENICE_GCC_PCIE0_BCR            0x0006b000u
#define VENICE_GCC_PCIE0_GDSC           0x0006b004u
#define VENICE_GCC_PCIE0_PHY_GDSC       0x0006c000u
#define VENICE_GCC_PCIE0_LINK_DOWN_BCR  0x0006c014u
#define VENICE_GCC_PCIE0_PHY_BCR        0x0006c01cu
#define VENICE_GCC_PCIE0_PHY_NOCSR_BCR  0x0006c020u
#define VENICE_GCC_PCIE0_PHY_PIPE_BCR   0x0006c028u
#define VENICE_GCC_PCIE0_SLV_Q2A_CBCR   0x0006b01cu
#define VENICE_GCC_PCIE0_SLV_AXI_CBCR   0x0006b020u
#define VENICE_GCC_PCIE0_MSTR_AXI_CBCR  0x0006b030u
#define VENICE_GCC_PCIE0_CFG_AHB_CBCR   0x0006b040u
#define VENICE_GCC_PCIE0_AUX_CBCR       0x0006b044u
#define VENICE_GCC_PCIE0_PHY_AUX_CBCR   0x0006b054u
#define VENICE_GCC_PCIE0_PIPE_DIV2_CBCR 0x0006b064u
#define VENICE_GCC_PCIE0_PIPE_CBCR      0x0006b074u
#define VENICE_GCC_PCIE0_PHY_RCHNG_CBCR 0x0006b084u
#define VENICE_GCC_PCIE0_RCHNG_CMD      0x0006b08cu
#define VENICE_GCC_PCIE0_RCHNG_CFG      0x0006b090u
#define VENICE_GCC_PCIE0_PIPE_DIV_CMD   0x0006b0a4u
#define VENICE_GCC_PCIE0_PIPE_MUX       0x0006b0a8u
#define VENICE_GCC_PCIE0_AUX_CMD        0x0006b0acu
#define VENICE_GCC_PCIE0_AUX_CFG        0x0006b0b0u
#define VENICE_GCC_PCIE0_PHY_AUX_CMD    0x0006b0c4u
#define VENICE_GCC_PCIE0_PHY_AUX_CFG    0x0006b0c8u
#define VENICE_GCC_RCG_UPDATE_BIT       (1u << 0)
#define VENICE_GCC_RCG_SRC_DIV_MASK     0x0000071fu
#define VENICE_GCC_CLK_OFF              (1u << 31)
#define VENICE_GCC_GDSC_PWR_ON          (1u << 31)

#define VENICE_TCSRCC_PAGE_BASE         0x03b10000ULL
#define VENICE_TCSRCC_PAGE_SIZE         0x00004000u
#define VENICE_TCSR_PCIE0_CLKREF_OFF    0x0000308cu   /* tcsrcc@3b13040 + 0x4c = 0x03b1308c */
#define VENICE_TCSR_CLKREF_EN_BIT       (1u << 0)

#define VENICE_PCIE_CRM_SM_PAGE_BASE    0x01d04000ULL
#define VENICE_PCIE_CRM_SM_PAGE_SIZE    0x00008000u   /* covers crm_common 0x1d05e00 & pcie_sm 0x1d07000..0x1d0bfff */
#define VENICE_CRM_COMMON_VER_OFF       0x00001e0cu   /* 0x1d05e00 + 0x0c */
#define VENICE_PCIE_SM_PWR_CTRL_OFF     0x00004040u   /* pcie_sm 0x1d07000 + 0x1040 */
#define VENICE_PCIE_SM_PWR_MASK_OFF     0x00004048u   /* pcie_sm 0x1d07000 + 0x1048 */
#define VENICE_PCIE_SM_START_OFF        0x00004090u   /* pcie_sm 0x1d07000 + 0x1090 */
#define VENICE_PCIE_SM_STATUS_OFF       0x00004094u   /* pcie_sm 0x1d07000 + 0x1094 */

#define VENICE_PCIE0_PARF_BASE          0x01c00000ULL
#define VENICE_PCIE0_PARF_SIZE          0x00004000u
#define VENICE_PARF_SYS_CTRL            0x0000u
#define VENICE_PARF_SYS_CTRL_INIT       0x365eu
#define VENICE_PARF_SYS_CTRL_ECAM_SHIFT (1u << 26)
#define VENICE_PARF_SYS_CTRL_BIT28      (1u << 28)
#define VENICE_PARF_PM_CTRL             0x0020u
#define VENICE_PARF_PM_STTS             0x0024u
#define VENICE_PARF_PM_STTS_1           0x0028u
#define VENICE_PARF_PHY_CTRL            0x0040u
#define VENICE_PARF_VERSION             0x0170u
#define VENICE_PARF_MHI_CLK_RST         0x0174u
#define VENICE_PARF_AXI_HALT_V2         0x01a8u
#define VENICE_PARF_LTSSM               0x01b0u
#define VENICE_PARF_LTSSM_EN            (1u << 8)
#define VENICE_PARF_INT_ALL_MASK        0x022cu
#define VENICE_PARF_INT_ALL_MASK_INIT   0x7f80d202u
#define VENICE_PARF_LTSSM_LEGACY        0x02c4u
#define VENICE_PARF_LTSSM_LEGACY_MAX_VER 0x146u
#define VENICE_PARF_DBI_BASE_ADDR       0x0350u
#define VENICE_PARF_DBI_BASE_ADDR_HI    0x0354u
#define VENICE_PARF_CESTA_358           0x0358u
#define VENICE_PARF_CESTA_35C           0x035cu
#define VENICE_PARF_ECAM_B0_LO          0x0360u
#define VENICE_PARF_ECAM_B0_HI          0x0364u
#define VENICE_PARF_ECAM_L0_LO          0x0368u
#define VENICE_PARF_ECAM_L0_HI          0x036cu
#define VENICE_PARF_ECAM_B1_LO          0x0370u
#define VENICE_PARF_ECAM_B1_HI          0x0374u
#define VENICE_PARF_ECAM_L1_LO          0x0378u
#define VENICE_PARF_ECAM_L1_HI          0x037cu
#define VENICE_PARF_ECAM_BASE           0x0380u
#define VENICE_PARF_ECAM_BASE_HI        0x0384u
#define VENICE_PARF_INT_ALL_2_TYPE      0x050cu
#define VENICE_PARF_IATU_BASE_ADDR      0x0634u
#define VENICE_PARF_IATU_BASE_ADDR_HI   0x0638u
#define VENICE_PARF_BDF_CFG             0x0640u
#define VENICE_PARF_BDF_CLR_0           0x064cu
#define VENICE_PARF_BDF_CLR_1           0x0650u
#define VENICE_PARF_BDF_CLR_2           0x2da8u
#define VENICE_PARF_BDF_CLR_3           0x2dacu
#define VENICE_PARF_BDF_CLR_4           0x2db0u
#define VENICE_PARF_BDF_CLR_5           0x2db4u
#define VENICE_PARF_DEVICE_TYPE         0x1000u
#define VENICE_PARF_CLKREQ_CESTA        0x2c70u
#define VENICE_PARF_CLKREQ_CESTA_EN     0x00000009u
#define VENICE_PARF_CLKREQ_CESTA_SW_CLR 0x00000001u
#define VENICE_PARF_DEV_TYPE_RC         0x4u
#define VENICE_LTSSM_MASK               0x3fu
/* Qualcomm ELBI[17:12] / DesignWare LTSSM (linux drivers/pci/controller/dwc). */
#define VENICE_LTSSM_RCVRY_LOCK         0x0du
#define VENICE_LTSSM_RCVRY_IDLE         0x10u
#define VENICE_LTSSM_L1_IDLE            0x14u
#define VENICE_LTSSM_RCVRY_EQ0          0x20u
#define VENICE_LTSSM_RCVRY_EQ3          0x23u
#define VENICE_LTSSM_L0                 0x11u
#define VENICE_LTSSM_L0S                0x12u
#define VENICE_GCC_PCIE0_PIPE_MUX_MASK  0x2u
#define VENICE_GCC_PCIE0_PIPE_MUX_PHY   0x0u
#define VENICE_GCC_PCIE0_PIPE_MUX_TCXO  0x2u

#define VENICE_PCIE0_PHY_PAGE_BASE      0x01c04000ULL
#define VENICE_PCIE0_PHY_PAGE_SIZE      0x00004000u
#define VENICE_PCIE0_PHY_OFFSET         0x00002000u   /* 0x01c06000 inside 16K page */
#define VENICE_PHY_START_CTRL_OFF       0x0400u
#define VENICE_PHY_STATUS_OFF           0x0414u
#define VENICE_PHY_STATUS_READY_BIT     (1u << 6)     /* active low: 0 = ready (cset w0, eq) */
#define VENICE_PHY_PWR_DOWN_OFF         0x0440u
#define VENICE_PHY_PCS_MISC_OFF         0x0444u

#define VENICE_PCIE0_DBI_BASE           0x0400000000ULL
#define VENICE_PCIE0_DBI_SIZE           0x00004000u
#define VENICE_DBI_VENDOR_DEVICE        0x0000u
#define VENICE_DBI_CLASS_REV            0x0008u
#define VENICE_DBI_LINK_CAP             0x007cu
#define VENICE_DBI_DEV_CTRL_STATUS      0x0078u
#define VENICE_DBI_LINK_CTRL_STATUS     0x0080u
#define VENICE_DBI_DLL_ACTIVE_BIT       (1u << 29)
#define VENICE_DBI_EXT_CAP_START        0x0100u
#define VENICE_PCI_EXT_CAP_ID_SECPCI    0x0019u
#define VENICE_DBI_ACK_F_ASPM_CTRL      0x070cu
#define VENICE_DBI_PORT_LINK_CTRL       0x0710u
#define VENICE_DBI_LWS_CTRL             0x0714u
#define VENICE_DBI_GEN2_CTRL            0x080cu
#define VENICE_DBI_GEN3_RELATED         0x0890u
#define VENICE_DBI_GEN3_EQ_CTRL2        0x08a8u
#define VENICE_DBI_MISC_CTRL_1          0x08bcu
#define VENICE_ELBI_SYS_STTS            0x0f28u       /* 0x04_00000f20 + 0x08 */
#define VENICE_ELBI_XMLH_LINK_UP        (1u << 10)

#define VENICE_TLMM_PIN_SW_CTRL         18u
#define VENICE_TLMM_PIN_WLAN_SW         19u
#define VENICE_TLMM_PIN_PERST           102u
#define VENICE_TLMM_PIN_CLKREQ          103u
#define VENICE_TLMM_PIN_WAKE            104u
#define VENICE_TLMM_PIN_SW_D0           155u
#define VENICE_TLMM_PIN_SW_D1           156u
#define VENICE_TLMM_PIN_HOST_SOL        204u
#define VENICE_TLMM_IO_OUT_HIGH         2u            /* TLMM GPIO_IN_OUT bit 1 = GPIO_OUT */
#define VENICE_TLMM_CFG_EGPIO_PRESENT   (1u << 11)    /* TLMM CFG bit 11: eGPIO supported */
#define VENICE_TLMM_CFG_EGPIO_ENABLE    (1u << 12)    /* TLMM CFG bit 12: 1 = APPS TLMM owns pin when func=gpio */
#define VENICE_WIFI_RF_CLK_NAME         "C1A_E0"      /* cnss-fig clocks=<&rpmhcc 6> */
#define VENICE_AOSS_QMP_BASE            0x0c300000ULL
#define VENICE_AOSS_QMP_SIZE            0x00004000u   /* 16 KiB aligned; 0x400 mailbox window */
#define VENICE_AOSS_QMP_WIN_BYTES       0x00000400u
#define VENICE_IPCC_MPROC_BASE          0x01106000ULL /* 0x2000 into 16 KiB page 0x01104000 */

#define VENICE_PCIE0_CFG0_BASE          0x0400100000ULL
#define VENICE_PCIE0_CFG0_SIZE          0x00004000u
#define VENICE_PCIE0_IATU_BASE          0x0410000000ULL
#define VENICE_PCIE0_IATU_SIZE          0x00004000u
#define VENICE_IATU_R1_OFF              0x0200u
#define VENICE_IATU_REGION_CTRL_1       0x0000u
#define VENICE_IATU_REGION_CTRL_2       0x0004u
#define VENICE_IATU_LBAR                0x0008u
#define VENICE_IATU_UBAR                0x000cu
#define VENICE_IATU_LAR                 0x0010u
#define VENICE_IATU_LTAR                0x0014u
#define VENICE_IATU_UTAR                0x0018u
#define VENICE_IATU_TYPE_MEM            0x0u
#define VENICE_IATU_TYPE_CFG0           0x4u
#define VENICE_IATU_REGION_ENABLE       0x80000000u
#define VENICE_IATU_CFG_SHIFT_ENABLE    0x90000000u   /* REGION_EN(31) | CFG_SHIFT_MODE(28) */

#define VENICE_DBI_COMMAND              0x0004u
#define VENICE_DBI_BAR0                 0x0010u
#define VENICE_DBI_BAR1                 0x0014u
#define VENICE_DBI_BUS_NUMBERS          0x0018u
#define VENICE_DBI_MEM_BASE_LIMIT       0x0020u
#define VENICE_DBI_PREF_BASE_LIMIT      0x0024u
#define VENICE_DBI_PREF_BASE_UPPER      0x0028u
#define VENICE_DBI_PREF_LIMIT_UPPER     0x002cu
#define VENICE_DBI_BRIDGE_CTRL          0x003cu
#define VENICE_PCI_COMMAND              0x0004u
#define VENICE_PCI_BAR0                 0x0010u
#define VENICE_PCI_BAR0_HI              0x0014u
#define VENICE_PCI_CMD_MEMORY           (1u << 1)
#define VENICE_PCI_CMD_MASTER           (1u << 2)
#define VENICE_PCI_EXP_DEVCTL_NOSNOOP   (1u << 11)

#define VENICE_SMMU_IDR2                0x028u
#define VENICE_SMMU_SGFAR               0x040u
#define VENICE_SMMU_SGFSYNR0            0x050u
#define VENICE_SMMU_S2CR_TYPE_SHIFT     16u
#define VENICE_SMMU_S2CR_TYPE_MASK      0x30000u
#define VENICE_SMMU_S2CR_TYPE_TRANS     0x00000u
#define VENICE_SMMU_S2CR_TYPE_BYPASS    0x10000u
#define VENICE_SMMU_CBAR_BYPASS_S2      (1u << 16)
#define VENICE_SMMU_QTB_PCIE0_MASK      0x03ffu
#define VENICE_SMMU_QTB_MASK_101        0x0101u
#define VENICE_SMMU_QTB_MASK_07F        0x007fu
#define VENICE_SMMU_QTB_MASK_001        0x0001u
#define VENICE_WIFI_SID_PCIE1_RP        0x1080u
#define VENICE_WIFI_SID_PCIE1_END       0x1081u
#define VENICE_SMMU_TCR_SH_SHIFT        12u
#define VENICE_SMMU_TCR_36_BITS         (28u | (1u << 8) | (1u << 10) | (2u << 12) | (1u << 23))

#define VENICE_WIFI_OPT_BDF2SID         (1u << 0)
#define VENICE_WIFI_OPT_SMMU_S1         (1u << 1)
#define VENICE_WIFI_OPT_SMMU_BYPASS     (1u << 2)
#define VENICE_WIFI_OPT_BHI_FORCE       (1u << 3)
#define VENICE_WIFI_OPT_EMBED_FW        (1u << 4)
#define VENICE_WIFI_OPT_SMMU_RO_CB      (1u << 5)
#define VENICE_WIFI_OPT_BHI_NOTX        (1u << 6)
#define VENICE_WIFI_OPT_KEEP_MHI        (1u << 7)
#define VENICE_WIFI_OPT_SMMU_CB_BYPASS  (1u << 8)
#define VENICE_WIFI_OPT_SMMU_CB6_BYP    (1u << 9)
#define VENICE_WIFI_OPT_SMR_100         (1u << 10)
#define VENICE_WIFI_OPT_SMR_EXACT       (1u << 11)
#define VENICE_WIFI_OPT_RESTORE_WLEN    (1u << 12)
#define VENICE_WIFI_OPT_SMR_SAFE        (1u << 13)
#define VENICE_WIFI_OPT_TRACE_TD        (1u << 14)
#define VENICE_WIFI_OPT_NO_PARF_B28     (1u << 15)
#define VENICE_WIFI_OPT_CB5_FB          (1u << 16)
#define VENICE_WIFI_OPT_SMMU_NC         (1u << 17)
#define VENICE_WIFI_OPT_SBL_PAD         (1u << 18)
#define VENICE_WIFI_OPT_S1_LOW32        (1u << 19)
#define VENICE_WIFI_OPT_KEEP_NOSNOOP    (1u << 20)
#define VENICE_WIFI_OPT_WCN_DBG         (1u << 21)
#define VENICE_WIFI_OPT_WCN_DBG_FORCE   (1u << 22)
#define VENICE_WIFI_OPT_SMMU_BYP_RAW    (1u << 23)
#define VENICE_WIFI_OPT_WCN_PRE         (1u << 24)
#define VENICE_WIFI_OPT_WLFW_MISSION    (1u << 25)
#define VENICE_WIFI_OPT_PCI_NO_L1       (1u << 26)
#define VENICE_WIFI_OPT_KEEP_WLEN       (1u << 27)
#define VENICE_DBI_IO_BASE_LIMIT_SEC_STS 0x01cu
#define VENICE_DBI_AER_UNCORR_STS       0x104u
#define VENICE_DBI_AER_COMP_TIMEOUT     (1u << 14) /* PCI_ERR_UNC_COMP_TIME */
#define VENICE_DBI_AER_CORR_STS         0x110u
#define VENICE_PARF_BDF_CHANGE_HALT     0x04a0u
#define VENICE_IATU_IN_OFF(r)           (0x0100u + ((uint32_t)(r) * 0x0200u))
#define VENICE_PCI_CAP_ID_MSI           0x05u
#define VENICE_PCI_CAP_ID_MSIX          0x11u
#define VENICE_PCI_EXP_LNKCTL_OFF       0x10u
#define VENICE_PCI_EXP_LNKCTL_ASPM_MASK 0x03u
#define VENICE_PCI_EXP_DEVCTL2_OFF      0x28u
#define VENICE_PCI_EXP_DEVCTL2_LTR_EN   (1u << 10)
#define VENICE_PCI_EXT_CAP_ID_L1SS      0x001eu
#define VENICE_PCI_L1SS_CTL1_OFF        0x08u
#define VENICE_PCI_L1SS_CTL1_MASK       0x0fu
#define VENICE_WCN_REG_WLAON_PWR_CTRL   0x01f8031cu
#define VENICE_WIFI_STEP_S4A            41u
#define VENICE_WIFI_STEP_S4B            42u
#define VENICE_WIFI_STEP_S4C            43u
#define VENICE_WIFI_STEP_S4D            44u
#define VENICE_WIFI_STEP_S4P            45u
#define VENICE_WIFI_STEP_S5A            51u
#define VENICE_WIFI_STEP_S5B            52u
#define VENICE_WIFI_STEP_S5C            53u
#define VENICE_WIFI_STEP_S7             70u
#define VENICE_PCI_CAP_ID_PM            0x01u
#define VENICE_PCI_CAP_ID_PCIE          0x10u

/* WCN8841 BAR0 window debug registers (verified from cnss2.ko select_window/reg_read/cnss_pci_dump_bl_sram_mem) */
#define VENICE_WCN_REMAP_BAR_CTRL_REG        0x3278u
#define VENICE_WCN_BAR_WIN_BASE              0x00080000ULL
#define VENICE_WCN_BAR_WIN_MAP_SIZE          0x00080000u
#define VENICE_WCN_REG_PBL_BOOTSTRAP         0x01a10008u
#define VENICE_WCN_REG_TCSR_PBL_LOG          0x01b000f8u
#define VENICE_WCN_REG_TCSR_SPARE_REG2       0x01b00408u
#define VENICE_WCN_REG_TCSR_SPARE_REG3       0x01b0040cu
#define VENICE_WCN_REG_PCIE_SCRATCH_0        0x01e04040u
#define VENICE_WCN_REG_PCIE_SCRATCH_1        0x01e04044u
#define VENICE_WCN_REG_PCIE_SCRATCH_2        0x01e0405cu
#define VENICE_WCN_REG_PCIE_BHIE_DBG0        0x01e0e1c0u
#define VENICE_WCN_REG_PCIE_BHI_ERRDBG_START 0x01e0e238u
#define VENICE_WCN_REG_PCIE_BHI_ERRDBG_SIZE  0x01e0e23cu
#define VENICE_WCN_REG_PBL_BOOT_CFG          0x01e22b34u
#define VENICE_WCN_SRAM_MAGIC                0xaabbccddu

struct venice_wifi_link_report;
#define VENICE_WIFI_DEFAULT_LOW_PA      0x00000000c8100000ULL
#define VENICE_WIFI_LOW_PA_LIMIT        0x0000000100000000ULL
#define VENICE_WIFI_REUSE_BYPASS_CB     5u
#define VENICE_UFS5_LOW_PA_BASE         0x00000000c8000000ULL
#define VENICE_UFS5_LOW_PA_SIZE         0x0000000000040000ULL
#define VENICE_USB_LOW_PA_BASE          0x00000000c8080000ULL
#define VENICE_USB_LOW_PA_SIZE          0x0000000000004000ULL
#define VENICE_PCIE0_MEM32_BASE         0x0040300000ULL
#define VENICE_PCIE0_MEM32_SIZE         0x0003d00000ULL
#define VENICE_PCIE0_MEM64_BASE         0x0410100000ULL
#define VENICE_PCIE0_MEM64_SIZE         0x016ff00000ULL
#define VENICE_BAR_PROBE_MAP_SIZE       0x00004000u

/* Qualcomm MHI / BHI BAR0 registers (verified from SM8950 mhi.ko & cnss2.ko) */
#define VENICE_MHI_REGLEN               0x0000u
#define VENICE_MHI_VER                  0x0008u
#define VENICE_MHI_CFG                  0x0010u
#define VENICE_MHI_CHDBOFF              0x0018u
#define VENICE_MHI_ERDBOFF              0x0020u
#define VENICE_MHI_BHIOFF               0x0028u
#define VENICE_MHI_BHIEOFF              0x002cu
#define VENICE_MHI_CTRL                 0x0038u
#define VENICE_MHI_STATUS               0x0048u
#define VENICE_WCN_SOC_HW_VERSION       0x0224u
#define VENICE_MHI_CTRL_RESET_BIT       (1u << 1)
#define VENICE_MHI_CTRL_MHISTATE_MASK   0x0000ff00u
#define VENICE_MHI_CTRL_MHISTATE_SHIFT  8u
#define VENICE_MHI_STATUS_MHISTATE_SHIFT 8u
#define VENICE_MHI_STATUS_MHISTATE_MASK 0xffu
#define VENICE_MHI_STATUS_READY_BIT     (1u << 0)
#define VENICE_MHI_STATUS_SYSERR_BIT    (1u << 2)
#define VENICE_MHI_CFG_NER_MASK         0x00ff0000u
#define VENICE_MHI_CFG_NER_SHIFT        16u
#define VENICE_MHI_CFG_NHWER_MASK       0xff000000u
#define VENICE_MHI_CFG_NHWER_SHIFT      24u
#define VENICE_MHI_CCABAP_LOW           0x0058u
#define VENICE_MHI_CCABAP_HIGH          0x005cu
#define VENICE_MHI_ECABAP_LOW           0x0060u
#define VENICE_MHI_ECABAP_HIGH          0x0064u
#define VENICE_MHI_CRCBAP_LOW           0x0068u
#define VENICE_MHI_CRCBAP_HIGH          0x006cu
#define VENICE_MHI_CRDB_LOW             0x0070u
#define VENICE_MHI_CRDB_HIGH            0x0074u
#define VENICE_MHI_CTRLBASE_LOW         0x0080u
#define VENICE_MHI_CTRLBASE_HIGH        0x0084u
#define VENICE_MHI_CTRLLIMIT_LOW        0x0088u
#define VENICE_MHI_CTRLLIMIT_HIGH       0x008cu
#define VENICE_MHI_DATABASE_LOW         0x0098u
#define VENICE_MHI_DATABASE_HIGH        0x009cu
#define VENICE_MHI_DATALIMIT_LOW        0x00a0u
#define VENICE_MHI_DATALIMIT_HIGH       0x00a4u
#define VENICE_MHI_STATE_RESET          0u
#define VENICE_MHI_STATE_READY          1u
#define VENICE_MHI_STATE_M0             2u
#define VENICE_MHI_STATE_M1             3u
#define VENICE_MHI_STATE_M2             4u
#define VENICE_MHI_STATE_M3             5u
#define VENICE_MHI_CH_IPCR_OUT          20u
#define VENICE_MHI_CH_IPCR_IN           21u
#define VENICE_MHI_CMD_NOP              0u
#define VENICE_MHI_CMD_RESET_CHAN       16u
#define VENICE_MHI_CMD_STOP_CHAN        17u
#define VENICE_MHI_CMD_START_CHAN       18u
#define VENICE_MHI_EV_STATE_CHANGE      0x20u
#define VENICE_MHI_EV_CMD_COMPLETE      0x21u
#define VENICE_MHI_EV_XFER              0x22u
/* MHI execution environment and state changes have distinct packet types.
 * See Linux drivers/bus/mhi/common.h (mhi_pkt_type) and include/linux/mhi.h. */
#define VENICE_MHI_EV_EE                0x40u
#define VENICE_MHI_EE_RDDM              0x03u
#define VENICE_MHI_STATE_SYS_ERR        0xffu
#define VENICE_MHI_CC_SUCCESS           1u
#define VENICE_MHI_CC_EOT               2u
#define VENICE_MHI_CC_OVERFLOW          3u
#define VENICE_MHI_CC_EOB               4u
#define VENICE_MHI_PKT_TYPE_TRANSFER    2u
#define VENICE_MHI_TRE_IEOT_BIT         (1u << 9)
#define VENICE_MHI_ER_TYPE_VALID        1u
#define VENICE_MHI_CH_STATE_DISABLED    0u
#define VENICE_MHI_CH_STATE_ENABLED     1u
#define VENICE_MHI_CH_STATE_RUNNING     2u
#define VENICE_MHI_DB_BRST_DISABLE      2u
#define VENICE_MHI_CH_TYPE_OUT          1u
#define VENICE_MHI_CH_TYPE_IN           2u
#define VENICE_BHI_VERSION_MINOR        0x0000u
#define VENICE_BHI_VERSION_MAJOR        0x0004u
#define VENICE_BHI_IMGADDR_LOW          0x0008u
#define VENICE_BHI_IMGADDR_HIGH         0x000cu
#define VENICE_BHI_IMGSIZE              0x0010u
#define VENICE_BHI_RSVD1                0x0014u
#define VENICE_BHI_IMGTXDB              0x0018u
#define VENICE_BHI_INTVEC               0x0020u
#define VENICE_BHI_EXECENV              0x0028u
#define VENICE_BHI_STATUS               0x002cu
#define VENICE_BHI_ERRCODE              0x0030u
#define VENICE_BHI_ERRDBG1              0x0034u
#define VENICE_BHI_ERRDBG2              0x0038u
#define VENICE_BHI_ERRDBG3              0x003cu
#define VENICE_BHI_STATUS_MASK          0xc0000000u
#define VENICE_BHI_STATUS_SHIFT         30u
#define VENICE_BHI_STATUS_RESET         0u
#define VENICE_BHI_STATUS_BUSY          1u
#define VENICE_BHI_STATUS_SUCCESS       2u
#define VENICE_BHI_STATUS_ERROR         3u
#define VENICE_BHI_EXECENV_PBL          0u
#define VENICE_BHI_EXECENV_SBL          1u
#define VENICE_BHI_EXECENV_AMSS         2u

/* BHIe FBC AMSS scatter-gather vector registers (BAR0 + BHIEOFF) */
#define VENICE_BHIE_TXVECADDR_LOW       0x002cu
#define VENICE_BHIE_TXVECADDR_HIGH      0x0030u
#define VENICE_BHIE_TXVECSIZE           0x0034u
#define VENICE_BHIE_TXVECDB             0x003cu
#define VENICE_BHIE_TXVECSTATUS         0x0044u
#define VENICE_BHIE_RXVECADDR_LOW       0x0060u
#define VENICE_BHIE_RXVECADDR_HIGH      0x0064u
#define VENICE_BHIE_RXVECSIZE           0x0068u
#define VENICE_BHIE_RXVECDB             0x0070u
#define VENICE_BHIE_RXVECSTATUS         0x0078u
#define VENICE_BHIE_TXVEC_STATUS_MASK   0xc0000000u
#define VENICE_BHIE_TXVEC_STATUS_SHIFT  30u
#define VENICE_BHIE_TXVEC_COMPLETE      2u
#define VENICE_BHIE_TXVEC_ERROR         3u
#define VENICE_BHIE_RXVEC_REGS          3u

/* PARF BDF-to-SID lookup table (pci-msm-drv.ko msm_pcie_config_sid) */
#define VENICE_PARF_BDF_TO_SID_TABLE    0x2000u
#define VENICE_PARF_BDF_TO_SID_SLOTS    256u
#define VENICE_PARF_BDF_TO_SID_CFG      0x2c00u

/* cnss_fig_iommu_group & WCN8841 FBC/MHI layout (Stage-1 32-bit IOVA 0x90000000..0x901fffff + AMSS) */
#define VENICE_WIFI_IOVA_BASE           0x90000000ULL
#define VENICE_WIFI_IOVA_VEC_BASE       0x90100000ULL
#define VENICE_WIFI_IOVA_MHI_BASE       0x90180000ULL
#define VENICE_WIFI_IOVA_IPCR_BASE      0x90190000ULL
#define VENICE_WIFI_IOVA_AMSS_BASE      0x90200000ULL
#define VENICE_WIFI_IOVA_WLFW_BASE      0x91000000ULL
#define VENICE_IPCR_RX_SLOTS            16u
#define VENICE_IPCR_TX_SLOTS            4u
/* Stock cnss_mhi_config_no_diag.buf_len is 0x4000. mhi_prepare_channel
 * advertises that length on each incoming TRE. TX remains byte-counted. */
#define VENICE_IPCR_RX_SLOT_BYTES       0x4000u
#define VENICE_IPCR_TX_SLOT_BYTES       0x2000u
#define VENICE_IPCR_RX_BYTES            (VENICE_IPCR_RX_SLOTS * VENICE_IPCR_RX_SLOT_BYTES)
#define VENICE_IPCR_DMA_BYTES           (VENICE_IPCR_RX_BYTES + VENICE_IPCR_TX_SLOTS * VENICE_IPCR_TX_SLOT_BYTES)
_Static_assert(VENICE_WIFI_IOVA_IPCR_BASE + VENICE_IPCR_DMA_BYTES <= VENICE_WIFI_IOVA_AMSS_BASE,
    "IPCR DMA overlaps the AMSS image");
_Static_assert((VENICE_IPCR_DMA_BYTES & 0x3fffu) == 0u, "IPCR must cover whole XNU pages");
#define VENICE_MHI_DMA_BYTES            0x00010000u
#define VENICE_MHI_MAX_CHANNELS         72u
#define VENICE_MHI_MAX_EVENTS           4u
#define VENICE_MHI_CMD_ELEMS            128u
#define VENICE_MHI_EV0_ELEMS            32u
#define VENICE_MHI_EV1_ELEMS            256u
#define VENICE_MHI_EV2_ELEMS            32u
#define VENICE_MHI_DIAG_EVS             4u
#define VENICE_MHI_ER0_HIST_MAX         8u
#define VENICE_MHI_DIAG_RX              2u
#define VENICE_MHI_DIAG_RX_BYTES        32u
#define VENICE_MHI_CHAN_ELEMS           64u
#define VENICE_MHI_OFF_CCABAP           0x0000u
#define VENICE_MHI_OFF_ECABAP           0x2000u
#define VENICE_MHI_OFF_CRCBAP           0x3800u
#define VENICE_MHI_OFF_CRING            0x4000u
#define VENICE_MHI_OFF_CH20             0x5000u
#define VENICE_MHI_OFF_CH21             0x6000u
#define VENICE_MHI_OFF_ER0              0x7000u
#define VENICE_MHI_OFF_ER1              0x8000u
#define VENICE_MHI_OFF_ER2              0x9000u
#define VENICE_WCN_SBL_SIZE             0x00080000u
#define VENICE_WCN_AMSS_SEG_SIZE        0x00080000u
#define VENICE_WCN_MAX_FW_SIZE          (12u * 1024u * 1024u)
#define VENICE_WCN_MAX_PT_PAGES         12u
#define VENICE_WCN_MAX_L3_TABLES        46u
#define VENICE_WCN_MAX_WLFW_SEGS        24u
/* qcom,iommu-faults = "stall-disable", "HUPCF", "non-fatal" -> CFCFG(bit 5)=0, HUPCF(bit 8)=1; arm_smmu.ko coherent=0x0a5f0000 */
#define VENICE_SMMU_SCTLR_COHERENT_ATTR 0x0a5f0000u
#define VENICE_SMMU_SCTLR_NC_ON         (1u << 0 | 1u << 1 | 1u << 2 | 1u << 6 | 1u << 8 | 1u << 12)
#define VENICE_SMMU_SCTLR_ON            (VENICE_SMMU_SCTLR_NC_ON | VENICE_SMMU_SCTLR_COHERENT_ATTR)
#define VENICE_SMMU_SCTLR_BYPASS_HUPCF  (1u << 8)
#define VENICE_SMMU_SCTLR_BYP_COHERENT  (VENICE_SMMU_SCTLR_COHERENT_ATTR | VENICE_SMMU_SCTLR_BYPASS_HUPCF)
/* qcom_arm_lpae_alloc_pgtable_s1 (qcom_iommu_util.ko) + MAIR0=0xf404ff44: AttrIndx=1 (0xff WB-RWA), SH=2 (OSH) */
#define VENICE_SMMU_PTE_PAGE            (3ULL | (1ULL << 2) | (1ULL << 6) | (2ULL << 8) | (1ULL << 10) | (1ULL << 11))
#define VENICE_SMMU_PTE_PAGE_NC         (3ULL | (1ULL << 6) | (2ULL << 8) | (1ULL << 10) | (1ULL << 11))

static inline uint32_t
venice_wifi_smmu_tcr(uint32_t t0sz, uint32_t sh)
{
	return (t0sz & 0x3fu) | (1u << 8) | (1u << 10) | ((sh & 3u) << VENICE_SMMU_TCR_SH_SHIFT) | (1u << 23);
}

static inline uint64_t
venice_wifi_smmu_pte(uint32_t sh, bool nc)
{
	return 3ULL | (nc ? 0ULL : (1ULL << 2)) | (1ULL << 6) | (((uint64_t)(sh) & 3ULL) << 8) |
	    (1ULL << 10) | (1ULL << 11);
}

static inline bool
venice_wifi_stock_cx_flags_ok(uint32_t got, uint32_t expected)
{
	return (got & ~VENICE_WIFI_OPT_KEEP_WLEN) == expected;
}

#define VENICE_APPS_RSC_DRV2_BASE       0x18920000ULL
#define VENICE_APPS_RSC_SIZE            0x00010000u
#define VENICE_APPS_RSC_TCS_OFFSET      0x0d00u

#define VENICE_WIFI_TLMM_BASE           0x0f100000ULL
#define VENICE_TLMM_PAGE_MASK           0x3fffULL
#define VENICE_TLMM_PAGE_SIZE           0x4000u

#define VENICE_WIFI_SMMU_BASE           0x02e00000ULL
#define VENICE_WIFI_SMMU_SIZE           0x00004000u
#define VENICE_WIFI_SMMU_MAP_SIZE       0x00100000u
#define VENICE_WIFI_SMMU_MAX_SMRS       140u
#define VENICE_WIFI_SID_PCIE0_RP        0x1000u
#define VENICE_WIFI_SID_PCIE0_FN1       0x1001u
#define VENICE_WIFI_SID_DIRECT_LINK     0x0c0fu

#define VENICE_WIFI_PPID_BT_EN          0x28du        /* PMH0104 SID 2 GPIO 6 */
#define VENICE_WIFI_PPID_WLAN_EN        0x28eu        /* PMH0104 SID 2 GPIO 7 */
#define VENICE_WIFI_PPID_SDAM2          0x071u        /* PMK8850 SID 0 sdam@7100 */
#define VENICE_WIFI_SDAM2_XO_CALIB_REG  0x59u         /* xo_calib_data */
#define VENICE_WIFI_PPID_PMH_S3C        0x2a1u        /* PMH0104_C SID 2 SMPS3 (S3C) */
#define VENICE_WIFI_PMH_S3C_REG_A1A0    0xa0u         /* pdc_init_msgs[11] 0xA1A0 = 0x88 */
#define VENICE_TLMM_CFG_FUNC_OE_MASK    0x23cu        /* OE (bit 9) | func (bits [5:2]) */

#define VENICE_WIFI_CMD_DB_BASE         0x81c60000ULL
#define VENICE_WIFI_CMD_DB_SIZE         0x00020000u
#define VENICE_WIFI_BCM_CN0             0u
#define VENICE_WIFI_BCM_SN3             1u
#define VENICE_WIFI_BCM_COUNT           2u
#define VENICE_RPMH_BCM_VOTE_ACTIVE     0x60000001u
#define VENICE_RPMH_BCM_VOTE_CLEAR      0x60000000u

enum venice_wifi_pin_idx {
	VP_PERST = 0,
	VP_CLKREQ,
	VP_WAKE,
	VP_SW_CTRL,
	VP_WLAN_SW_CTRL,
	VP_SW_D0,
	VP_SW_D1,
	VP_HOST_SOL,
	VP_PIN_COUNT
};

enum venice_wifi_clk_idx {
	VC_SLV_Q2A = 0,
	VC_SLV_AXI,
	VC_MSTR_AXI,
	VC_CFG_AHB,
	VC_AUX,
	VC_PHY_AUX,
	VC_PIPE_DIV2,
	VC_PIPE,
	VC_PHY_RCHNG,
	VC_CLK_COUNT
};

enum venice_wifi_sid_idx {
	VS_PCIE0_RP = 0,
	VS_PCIE0_FN1,
	VS_DIRECT_LINK,
	VS_SID_COUNT
};

struct venice_wifi_pin_state {
	uint32_t pin;
	uint32_t cfg;
	uint32_t in;
};

struct venice_wifi_sid_state {
	uint32_t sid;
	bool     mapped;
	uint32_t smr_idx;
	uint32_t smr;
	uint32_t s2cr;
};

struct venice_wifi_cdb_rail {
	const char *name;
	uint32_t    addr;
	uint16_t    aux_len;
	uint16_t    aux_w0;
};

struct venice_wifi_probe_report {
	/* GCC & Power */
	bool     gcc_mapped;
	uint32_t gcc_vote;
	uint32_t gcc_collapse;
	uint32_t gdsc_pcie;
	uint32_t gdsc_phy;
	bool     gdsc_pcie_on;
	bool     gdsc_phy_on;
	uint32_t cbcr[VC_CLK_COUNT];
	bool     clk_on[VC_CLK_COUNT];
	uint32_t clk_on_mask;

	/* PARF (gated by pcie_0_gdsc + cfg_ahb + aux) */
	bool     parf_mapped;
	uint32_t parf_ver;
	uint32_t parf_sys_ctrl;
	uint32_t parf_pm_stts;
	uint32_t parf_pm_stts_1;
	uint32_t parf_phy_ctrl;
	uint32_t parf_ltssm;
	uint32_t parf_ltssm_legacy;
	uint32_t ltssm_state;
	uint32_t parf_dev_type;
	uint32_t parf_int_mask;

	/* QMP PHY (gated by pcie_0_phy_gdsc + cfg_ahb + phy_aux) */
	bool     phy_mapped;
	uint32_t phy_start_ctrl;
	uint32_t phy_status;
	uint32_t phy_pwr_down;
	uint32_t phy_pcs_misc;
	bool     phy_ready;

	/* DBI / ELBI (gated by all clocks + phy_ready + LTSSM L0/L0s) */
	bool     dbi_mapped;
	const char *dbi_skip_reason;
	uint32_t elbi_sys_stts;
	uint32_t elbi_ltssm;
	uint32_t dbi_dev_id;
	uint32_t dbi_link_cap;
	uint32_t dbi_link_ctrl_stts;
	bool     dll_active;
	uint32_t link_speed;
	uint32_t link_width;

	/* TLMM pins */
	struct venice_wifi_pin_state pins[VP_PIN_COUNT];

	/* SPMI PMH0104 GPIOs */
	bool     wlan_en_ok, bt_en_ok;
	uint8_t  wlan_st, wlan_en, bt_st, bt_en;

	/* RPMh cmd_db regulators */
	bool     cdb_ok;
	unsigned cdb_hits;
	struct venice_wifi_cdb_rail rails[8];

	/* apps_smmu StreamIDs */
	bool     smmu_mapped;
	uint32_t smmu_scr0;
	uint32_t smmu_idr0;
	uint32_t smmu_nsmrg;
	uint32_t smmu_valid_smrs;
	struct venice_wifi_sid_state sids[VS_SID_COUNT];
};

struct venice_wifi_gcc_snapshot {
	uint32_t noc_vote0;
	uint32_t noc_vote2;
	uint32_t vote;
	uint32_t collapse;
	uint32_t gdsc_pcie;
	uint32_t gdsc_phy;
	uint32_t bcr_pcie;
	uint32_t bcr_phy;
	uint32_t pipe_mux;
	uint32_t clk_mask;
	bool     noc_ahb_on;
	bool     noc_axi_on;
	bool     noc_sf_on;
	bool     gdsc_pcie_on;
	bool     gdsc_phy_on;
};

struct venice_wifi_power_saved {
	bool        active;
	bool        did_teardown;
	vm_offset_t gcc_va;
	uint32_t    orig_noc_vote0;
	uint32_t    orig_noc_vote2;
	uint32_t    orig_vote;
	uint32_t    orig_collapse;
};

/* Keep consecutive equal RC samples as a timestamp range. The first
 * Recovery/down observation bounds survive even when the ring wraps. */
#define VENICE_CAP_SPANS 12u
#define VENICE_CAP_BASELINE 1u
#define VENICE_CAP_TIMER 2u
#define VENICE_CAP_POST_GUARD 4u
#define VENICE_CAP_FINE 8u

struct venice_cap_span {
	uint32_t first_us, last_us, samples;
	uint32_t elbi, lctl, sources;
};

/* Host-only metadata. No packet bytes or DMA addresses are retained here.
 * Only derived counts and elapsed time reach the final report. */
struct venice_er1_audit {
	const char *issue;
	bool enabled, armed, complete, pending, has_tx;
	bool baseline_known, resume_before, prior_pending;
	uint32_t first_sw, first_done, first_sent, first_resume;
	int32_t credit_us;
	uint32_t first_rp, first_wp, last_rp, last_wp, start_us, end_us;
	uint32_t first_nonzero, first_used[8], rx_tag[VENICE_IPCR_RX_SLOTS], request_tag;
	uint32_t published[3], outside[3];
	uint32_t changed, frames, replies, cap_shapes, matching, indications;
};

struct venice_cap_timing {
	bool active;
	bool blank;
	uint64_t start_us, tx_tre;
	int32_t posted_us, tx_event_us, tx_cc;
	int32_t previous_us, recovery_before_us, recovery_us, down_before_us, down_us;
	uint32_t samples, runs, max_gap_us;
	struct venice_cap_span span[VENICE_CAP_SPANS];
	struct venice_er1_audit er1;
	struct {
		bool enabled, unreadable;
		uint32_t early, late, max_read_us;
	} fine;
};

/* Passive view of ER2. The controller owns EC.rp and writes TREs before
 * advancing it. This observer has no consumer index in shared DMA memory. */
#define VENICE_MHI_EV_BW_REQ 0x50u
struct venice_er2_obs {
	bool enabled;
	const char *issue;
	uint64_t start_us;
	uint32_t reads, prev_us, first_rp, last_rp, wp, seen, bw, msi;
	int32_t cap_us, posted_us;
	struct {
		int32_t before_us;
		uint32_t seen_us, dw0, dw1;
	} events[VENICE_MHI_EV2_ELEMS];
};

/* Only the CAP baseline and the existing 10 ms RC poll can sample GPIO102.
 * Store the first observation and up to eight transitions. No callbacks. */
#define VENICE_PERST_EDGES 8u
struct venice_cap_perst {
	bool enabled;
	const char *unavailable;
	uint32_t count, first, last, first_us, last_us, max_gap_us, changes;
	struct {
		uint32_t before_us, after_us, from, to, elbi, lctl;
	} edge[VENICE_PERST_EDGES];
};

enum venice_qmp_point {
	VENICE_Q_PRE, VENICE_Q_LINK, VENICE_Q_PEER, VENICE_Q_ACK, VENICE_Q_FIRST,
	VENICE_Q_INIT, VENICE_Q_HCAP, VENICE_Q_FINISH, VENICE_Q_EXIT,
	VENICE_Q_POINTS, VENICE_Q_CHECK
};

#include "fig_aop_window.h"
struct venice_qmp_audit {
	struct fig_aop_window elapsed;
	bool enabled;
	bool stock, target, managed, auto_armed, retiring;
	bool perst_low, collapse_done, sol_low, outstanding, retained;
	bool wlan_error, wlan_release_error, unvote_error;
	bool fig_board, dyn_init_done, dyn_cpr_done;
	bool (*cancelled)(void);
	uint32_t queued;
	const char *failure;
	uint32_t box, bytes, peer, peer_bytes;
	uint32_t valid, published, cleared;
	uint32_t dyn_published, dyn_queued, dyn_cleared, dyn_init_mask, dyn_cpr_count;
	uint32_t dyn_max_us, dyn_sum_us, dyn_slow;
	uint8_t up[VENICE_Q_POINTS], idle[VENICE_Q_POINTS];
};

/* Same monotonic now_us() as bt_uart_v10. The single deferred worker
 * saves both passes in BSS and logs after teardown. Zero means absent. */
#include "venice_fig_mhi_exit.h"
struct venice_cbc_clock {
	struct venice_mhi_exit mhi_exit;
	uint64_t start, rst_low, voted, legacy_req, legacy_ack, cx_ack, sol_high;
	uint64_t wl_low, wl_high, ref, release, link_end;
	uint64_t cal, off_req, off_end, down_rst, down_cx, down_sol, down_ref;
	uint64_t handed, exit, gap_start, gap_end;
	uint64_t begin[10], end[10];
	uint32_t observed, ok, full_ok;
	/* Only a normal paired first pass with implicit trace defaults gets a
	 * read-only eligibility callback. No earlier ownership transfer. */
	bool (*bt_ready)(uint32_t, uint32_t, uint32_t, const uint32_t *);
	bool keep_trace_wait;
};

#include "venice_fig_p175.h"
#include "venice_fig_p180.h"
#include "venice_fig_p187.h"

struct venice_wifi_link_saved {
	struct venice_cbc_clock *cbc_clock;
	bool                         active;
	bool                         endpoint_retired;
	bool                         qrtr_timeout; /* hold DMA for this boot, never recycle into a new probe */
	bool                         did_teardown;
	struct venice_wifi_power_saved power;
	bool                         bcr_saved;
	uint32_t                     orig_bcr_pcie;
	uint32_t                     orig_bcr_phy;
	uint32_t                     orig_bcr_ldn;
	uint32_t                     orig_bcr_nocsr;
	uint32_t                     orig_bcr_pipe;
	bool                         tcsr_saved;
	vm_offset_t                  tcsr_va;
	uint32_t                     orig_tcsr_clkref;
	bool                         aux_rcg_saved;
	bool                         aux_cfg_modified;
	bool                         phy_aux_cfg_modified;
	uint32_t                     orig_aux_cfg;
	uint32_t                     orig_phy_aux_cfg;
	bool                         pipe_mux_saved;
	uint32_t                     orig_pipe_mux;
	bool                         perst_saved;
	bool                         perst_keep_bias;
	vm_offset_t                  perst_va;
	uint32_t                     orig_perst_cfg;
	uint32_t                     orig_perst_io;
	bool                         clkreq_saved;
	vm_offset_t                  clkreq_va;
	uint32_t                     orig_clkreq_cfg;
	uint32_t                     orig_clkreq_io;
	bool                         sol_saved;
	vm_offset_t                  sol_va;
	uint32_t                     orig_sol_cfg;
	uint32_t                     orig_sol_io;
	vm_offset_t                  sw_va;
	vm_offset_t                  wsw_va;
	vm_offset_t                  wake_va;
	vm_offset_t                  d0_va;
	vm_offset_t                  d1_va;
	bool                         parf_active;
	vm_offset_t                  parf_va;
	uint32_t                     orig_parf_dev_type;
	uint32_t                     orig_parf_pm_ctrl;
	uint32_t                     orig_parf_phy_ctrl;
	uint32_t                     orig_parf_sys_ctrl;
	uint32_t                     orig_parf_mhi_clk;
	uint32_t                     orig_parf_int_mask;
	uint32_t                     orig_parf_350;
	uint32_t                     orig_parf_354;
	uint32_t                     orig_parf_358;
	uint32_t                     orig_parf_35c;
	uint32_t                     orig_parf_634;
	uint32_t                     orig_parf_638;
	bool                         ecam_blocker_saved;
	uint32_t                     orig_parf_ecam[10];
	uint32_t                     orig_parf_axi_halt;
	uint32_t                     orig_parf_int2_type;
	uint32_t                     orig_parf_cesta;
	uint32_t                     orig_parf_ltssm_legacy;
	uint32_t                     orig_parf_ltssm;
	bool                         phy_active;
	vm_offset_t                  phy_va;
	bool                         iatu_active;
	vm_offset_t                  iatu_va;
	uint32_t                     orig_iatu_ctrl1;
	uint32_t                     orig_iatu_ctrl2;
	vm_offset_t                  mhi_bar_va;
	vm_offset_t                  mhi_win_va;
	uint32_t                     mhi_win_sz;
	uint64_t                     mhi_bar_pa;
	uint64_t                     mhi_bar_size;
	vm_offset_t                  bhi_va;
	bool                         bdf_sid_saved;
	uint32_t                     orig_bdf_cfg;
	uint32_t                     orig_bdf_table[VENICE_PARF_BDF_TO_SID_SLOTS];
	bool                         smmu_active;
	bool                         smmu_active2;
	bool                         smmu_active_dl;
	bool                         smmu_cb_programmed;
	bool                         smmu_mode_bypass;
	vm_offset_t                  smmu_va;
	vm_offset_t                  smmu_cb_va;
	uint32_t                     smmu_pages_bytes;
	uint32_t                     smmu_pages_cnt;
	uint32_t                     smmu_match;
	uint32_t                     smmu_match2;
	uint32_t                     smmu_match_dl;
	uint32_t                     smmu_cb;
	uint32_t                     orig_smr;
	uint32_t                     orig_s2cr;
	uint32_t                     orig_smr2;
	uint32_t                     orig_s2cr2;
	uint32_t                     orig_smr_dl;
	uint32_t                     orig_s2cr_dl;
	uint32_t                     owned_smr;
	uint32_t                     owned_smr2;
	uint32_t                     owned_smr_dl;
	uint32_t                     orig_cbar;
	uint32_t                     orig_cba2r;
	uint32_t                     orig_cb_sctlr;
	uint32_t                     orig_cb_actlr;
	bool                         smmu_actlr_wr;
	uint32_t                     orig_cb_tcr;
	uint32_t                     orig_cb_tcr2;
	uint32_t                     orig_cb_mair0;
	uint32_t                     orig_cb_ttbr0_lo;
	uint32_t                     orig_cb_ttbr0_hi;
	bool                         bhi_regs_modified;
	bool                         bhie_regs_modified;
	bool                         bhi_tx_done;
	bool                         bhi_cold_keep_wlan_en;
	bool                         restore_wlan_en;
	bool                         fig_resident_keep;
	vm_offset_t                  bhie_va;
	uint32_t                     orig_bhi_intvec;
	uint32_t                     orig_bhi_img_lo;
	uint32_t                     orig_bhi_img_hi;
	uint32_t                     orig_bhi_imgsz;
	uint32_t                     orig_bhi_status;
	uint32_t                     orig_bhie_tx_lo;
	uint32_t                     orig_bhie_tx_hi;
	uint32_t                     orig_bhie_tx_sz;
	uint32_t                     orig_bhie_rx[VENICE_BHIE_RXVEC_REGS];
	bool                         bhi5_teardown_mismatch;
	void                       (*dma_free_fn)(void *, size_t);
	void                       (*contig_free_fn)(void *, size_t);
	void                        *pt_pages[VENICE_WCN_MAX_PT_PAGES];
	size_t                       pt_sizes[VENICE_WCN_MAX_PT_PAGES];
	bool                         pt_is_contig[VENICE_WCN_MAX_PT_PAGES];
	unsigned                     pt_page_cnt;
	void                        *vec_page;
	size_t                       vec_page_sz;
	bool                         vec_is_contig;
	bool                         vec_is_low_io;
	uint64_t                     vec_dma_pa;
	bool                         sbl_is_contig;
	bool                         sbl_is_low_io;
	void                        *sbl_buf;
	size_t                       sbl_buf_sz;
	uint64_t                     sbl_dma_pa;
	bool                         amss_is_contig;
	bool                         amss_is_low_io;
	void                        *amss_buf;
	size_t                       amss_buf_sz;
	uint64_t                     amss_dma_pa;
	bool                         mhi_dma_is_contig;
	bool                         mhi_dma_is_low_io;
	void                        *mhi_dma_buf;
	size_t                       mhi_dma_sz;
	uint64_t                     mhi_dma_pa;
	uint64_t                     mhi_iova_base;
	bool                         ipcr_dma_is_contig;
	bool                         ipcr_dma_is_low_io;
	void                        *ipcr_dma_buf;
	size_t                       ipcr_dma_sz;
	uint64_t                     ipcr_dma_pa;
	uint64_t                     ipcr_dma_iova;
	uint32_t                     mhi_er_rp_idx[VENICE_MHI_MAX_EVENTS];
	uint32_t                     mhi_er_wp_idx[VENICE_MHI_MAX_EVENTS];
	uint32_t                     mhi_er_ev_cnt[VENICE_MHI_MAX_EVENTS];
	uint32_t                     mhi_ner_used;
	uint32_t                     mhi_ipcr_er_used;
	uint32_t                     mhi_cmd_wp_idx;
	uint32_t                     mhi_ch20_wp_idx;
	uint32_t                     mhi_ch20_rp_idx;
	uint32_t                     mhi_ch21_wp_idx;
	uint32_t                     mhi_ch21_rp_idx;
	bool                         ipcr_rx_queued;
	struct venice_er2_obs        er2_obs;
	/* First failing IPCR transaction. Access under venice_mhi_io_lock while running. */
	const char                  *ipcr_fault;
	uint32_t                     ipcr_elbi;
	uint32_t                     ipcr_mhi;
	bool                         ipcr_bar_lost;
	bool                         ipcr_ep_lost;
	bool                         ipcr_posted;
	/* Serialized by venice_mhi_io_lock. The newest WP covers all previously
	 * consumed events on that ring. No device-owned RP is changed here. */
	uint64_t                     ipcr_deferred_wp[3];
	uint8_t                      ipcr_rx_requeue[VENICE_IPCR_RX_SLOTS];
	uint32_t                     ipcr_rx_requeue_count;
	uint64_t                     ipcr_busy_start_us;
	uint64_t                     ipcr_recheck_us;
	struct venice_wifi_cap_watch {
		struct venice_cap_post {
			const char *issue;
			bool enabled, active, passed;
			uint64_t start_us, next_us;
			uint32_t samples, last_us, gap, first_link, last_link, aer, corr;
			uint32_t tx, rx, er0, er1, er2, bw, tx_end, rx_end, er0_end, er1_end, er2_end, bw_end;
		} post;
		struct venice_cx_reply {
			uint32_t peer, service, local;
			uint16_t id, txn;
			bool seen, ok;
		} cx_reply;
		struct venice_wlfw_cap_wire {
			uint64_t epoch, floor, ingress;
			uint32_t peer, service, local;
			uint16_t txn;
			bool armed, seen, result_present, cx_present, features_present, cpr_present;
			uint8_t cx, cpr_count;
			const char *issue;
			bool summarize;
			uint32_t types, widths, repeats, unknown;
			uint16_t lengths[29];
			uint16_t labels, active_labels, repeated_labels;
			uint8_t unknown_labels, invalid_labels, duplicate_names, active_rows;
			uint16_t nonzero[5];
			uint8_t active_order[10];
			struct fig_eval_report evaluation;
			struct fig_cpr_raw cpr_raw;
		} wire;
		struct venice_resume_split {
			const char *issue;
			uint64_t start;
			uint32_t before_sw, before_wp, goal, tx, rx, ctrl;
			uint32_t worker_us, wait_us;
			bool enabled, verified, waiting, worker, ready, submitted;
		} split;
		struct venice_cap_perst perst;
		struct venice_cap_timing timing;
		uint64_t next_us;
		uint32_t polls;
		uint32_t blank_tx, blank_rx, blank_rx_end, blank_good, blank_end_us;
		uint32_t aer_initial;
		uint32_t aer_now;
		uint32_t elbi;
		uint32_t lctl;
		uint32_t bad_dll_samples;
		uint32_t recover_polls;
		uint32_t recovery, l1_idle, other, resumed;
		uint32_t max_busy_ms, busy_elbi, busy_lctl, busy_aer, busy_corr;
		uint64_t state_history;
		uint32_t last_xfer[3]; /* channel:8, completion:8, bytes:16 */
		uint32_t resume_count, resume_local, resume_peer;
		uint32_t last_rx_qmi; /* message ID only, no payload */
	}                            cap_watch;
	uint32_t                     mhi_xfer_tx_cnt;
	uint32_t                     mhi_xfer_rx_cnt;
	uint32_t                     mhi_ch20_tx_done;
	uint32_t                     mhi_ch21_rx_done;
	uint32_t                     mhi_ch20_last_cc;
	uint32_t                     mhi_ch21_last_cc;
	uint32_t                     mhi_ev_log_cnt;
	uint32_t                     mhi_ev_er0_logged;
	uint32_t                     mhi_ev_erx_logged;
	struct {
		uint8_t  er;
		uint8_t  ev_type;
		uint8_t  ch_id;
		uint8_t  cc;
		uint32_t dw0;
	}                            mhi_ev_log[VENICE_MHI_DIAG_EVS];
	uint32_t                     mhi_er0_hist_head;
	uint32_t                     mhi_er0_hist_cnt;
	uint32_t                     mhi_er0_hist_total;
	struct {
		uint8_t  ev_type;
		uint8_t  ch_id;
		uint8_t  cc;
		uint32_t dw0;
	}                            mhi_er0_hist[VENICE_MHI_ER0_HIST_MAX];
	uint32_t                     mhi_rx_diag_cnt;
	const char                  *mhi_rx_drop_reason;
	struct {
		uint32_t ptr32;
		uint32_t len;
		uint32_t slot;
		uint8_t  cc;
		uint8_t  bytes_len;
		uint8_t  bytes[VENICE_MHI_DIAG_RX_BYTES];
	}                            mhi_rx_diag[VENICE_MHI_DIAG_RX];
	bool                         s1_active;
	unsigned                     pt_used_l3_cnt;
	uint64_t                     s1_iova_root;
	uint64_t                     s1_pte_attr;
	uint64_t                     wlfw_next_iova;
	void                        *wlfw_seg_bufs[VENICE_WCN_MAX_WLFW_SEGS];
	size_t                       wlfw_seg_sz[VENICE_WCN_MAX_WLFW_SEGS];
	uint64_t                     wlfw_seg_pa[VENICE_WCN_MAX_WLFW_SEGS];
	uint64_t                     wlfw_seg_iova[VENICE_WCN_MAX_WLFW_SEGS];
	bool                         wlfw_seg_is_contig[VENICE_WCN_MAX_WLFW_SEGS];
	bool                         wlfw_seg_is_low_io[VENICE_WCN_MAX_WLFW_SEGS];
	unsigned                     wlfw_seg_cnt;
	bool                         mhi6_active;
	bool                         mhi6_kept;
	bool                         mhi_mmio_modified;
	uint32_t                     orig_mhi_cfg;
	uint32_t                     orig_mhi_ctrl;
	uint32_t                     mhi_chdboff;
	uint32_t                     mhi_erdboff;
	uint64_t                     orig_mhi_ccabap;
	uint64_t                     orig_mhi_ecabap;
	uint64_t                     orig_mhi_crcbap;
	uint64_t                     orig_mhi_ctrlbase;
	uint64_t                     orig_mhi_ctrllimit;
	uint64_t                     orig_mhi_database;
	uint64_t                     orig_mhi_datalimit;
	bool                         mhi_probe_active;
	vm_offset_t                  dbi_va;
	vm_offset_t                  cfg0_va;
	bool                         orig_ep_bar0_64;
	uint32_t                     orig_ep_cmd;
	uint32_t                     orig_ep_bar0_lo;
	uint32_t                     orig_ep_bar0_hi;
	uint32_t                     orig_rc_cmd;
	bool                         rc_bctl_saved;
	uint32_t                     orig_rc_bar0;
	uint32_t                     orig_rc_bar1;
	uint32_t                     orig_rc_bctl;
	uint32_t                     orig_rc_devctl;
	bool                         ep_devctl_saved;
	uint32_t                     ep_pcie_cap_off;
	uint32_t                     orig_ep_devctl;
	bool                         rc_ack_aspm_saved;
	uint32_t                     orig_rc_ack_aspm;
	uint32_t                     orig_rc_bus;
	uint32_t                     orig_rc_mem;
	uint32_t                     orig_rc_pref;
	uint32_t                     orig_rc_pref_bu;
	uint32_t                     orig_rc_pref_lu;
	uint32_t                     orig_iatu1_ctrl1;
	uint32_t                     orig_iatu1_ctrl2;
	uint32_t                     orig_iatu1_lbar;
	uint32_t                     orig_iatu1_ubar;
	uint32_t                     orig_iatu1_lar;
	uint32_t                     orig_iatu1_ltar;
	uint32_t                     orig_iatu1_utar;
	bool                         vrm_ok;
	uint32_t                     vrm_cfg;
	uint32_t                     vrm_voted_mask;
	uint32_t                     vrm_addrs[8];
	uint32_t                     vrm_l6k_addr;
	bool                         vrm_l6k_voted;
	bool                         vrm_post_unvoted;
	uint32_t                     p171_flags;
	uint32_t                     p172_flags;
	uint32_t                     p173_mask;
	bool                         p171_l3k_npm;
	bool                         p173_did_hold;
	struct venice_p173_held     *p173_held;
	struct venice_p175_bten_state p175_bten;
	struct venice_p180_bten_state p180_bten;
	bool                         p180_keep_bt;
	bool                         p180_rearm_wlen;
	uint8_t                      p180_pass;
	void                       (*p180_btstep_cb)(struct venice_wifi_link_saved *saved, uint8_t step, bool allow_sleep);
	bool                         cbc_rsc_match;
	bool                         cbc_held;
	bool                         cbc_rearmed;
	uint8_t                      cbc_vote_phase;
	bool                         (*cbc_vote_owner)(unsigned, uint32_t, uint32_t, uint32_t, const uint32_t *);
	uint32_t                     bcm_voted_mask;
	uint32_t                     bcm_addrs[VENICE_WIFI_BCM_COUNT];
	uint32_t                     rf_clk_addr;
	bool                         rf_clk_voted;
	vm_offset_t                  rsc_va;
	uint32_t                     tcs_offset;
	bool                         wlan_en_modified;
	bool                         keep_wlen;
	bool                         wlan_en_kept;
	bool                         d01_gpio_in;
	bool                         restore_gpio18;
	uint8_t                      d01_saved_mask;
	uint32_t                     orig_d0_cfg;
	uint32_t                     orig_d1_cfg;
	struct hakios_spmi           spmi_arb;
	vm_offset_t                  wlan_wr_va;
	uint8_t                      orig_wlan_mode;
	uint8_t                      orig_wlan_vin;
	uint8_t                      orig_wlan_out;
	uint8_t                      orig_wlan_en;
	bool                         qmp_ok;
	bool                         qmp_cxpc_on;
	struct venice_qmp_audit      qmp_audit;
	vm_offset_t                  aoss_va;
	vm_offset_t                  ipcc_va;
	uint32_t                     aoss_box;
	void                       (*trace_td_stage)(unsigned stage, const struct venice_wifi_link_report *rep, uint32_t aux0, uint64_t aux1);
	bool                       (*trace_td_stop)(void);
	uint32_t                     trace_td_ms;
	void                       (*trace_smmu_wr)(const char *reg, uint32_t off, uint32_t val, uint32_t id, uint32_t wait_ms);
	uint32_t                     trace_smmu_wr_ms;
	bool                         disable_parf_b28;
	bool                         iatu_in_saved;
	uint32_t                     orig_iatu_in_ctrl1[4];
	uint32_t                     orig_iatu_in_ctrl2[4];
	uint32_t                     orig_iatu_in_lbar[4];
	uint32_t                     orig_iatu_in_ubar[4];
	uint32_t                     orig_iatu_in_lar[4];
	uint32_t                     orig_iatu_in_ltar[4];
	uint32_t                     orig_iatu_in_utar[4];
	bool                         parf_4a0_saved;
	uint32_t                     orig_parf_4a0;
	bool                         ep_msi_saved;
	uint32_t                     ep_msi_cap_off;
	uint32_t                     orig_ep_msi_ctrl;
	uint32_t                     orig_ep_msi_addr_lo;
	uint32_t                     orig_ep_msi_addr_hi;
	uint32_t                     orig_ep_msi_data;
	bool                         wlaon_pwr_saved;
	uint32_t                     orig_wlaon_pwr;
	struct venice_wifi_l1_saved {
		bool     saved;
		uint32_t pcie_off;
		uint32_t orig_lnkctl;
		uint32_t orig_devctl2;
		uint32_t l1ss_off;
		uint32_t orig_l1ss_ctl1;
	}                            rc_l1, ep_l1;
};

struct venice_wifi_link_report;

#include "venice_fig_train.h"
#include "venice_fig_p171.h"
#include "venice_fig_p172.h"
#include "venice_fig_p173.h"

struct venice_wifi_bhi_ops {
	const uint8_t *(*find_image)(const char *dir, const char *name, uint64_t *size_out);
	const uint8_t *(*find_fw)(const char *name, uint64_t *size_out, bool *owned_out, const char **src_out);
	void *(*alloc_zero)(size_t size);
	void (*free_mem)(void *ptr, size_t size);
	uint64_t (*virt_to_phys)(vm_offset_t va);
	void *(*alloc_contig_zero)(size_t size);
	void *(*alloc_contig_low32)(size_t size);
	void *(*map_low_pa)(uint64_t pa, size_t size);
	void (*free_contig)(void *ptr, size_t size);
	bool has_low_pa_override;
	uint64_t low_pa_override;
	uint32_t bhi_flags;
	uint32_t bhi_step;
	uint32_t trace_ms;
	void (*trace_stage)(unsigned stage, const struct venice_wifi_link_report *rep, uint32_t aux0, uint64_t aux1);
	bool (*should_stop)(void);
	uint32_t low_wimg_mode;
	void (*trace_smmu_wr)(const char *reg, uint32_t off, uint32_t val, uint32_t id, uint32_t wait_ms);
	uint32_t smmu_wr_ms;
	void (*trace_mmio_acc)(bool is_write, const char *reg, uint32_t off, uint32_t val, uint32_t wait_ms);
	uint32_t bhi_wr_ms;
	uint32_t bhi_txdb_val;
	bool has_smmu_sh;
	uint32_t smmu_sh;
	bool has_smmu_t0sz;
	uint32_t smmu_t0sz;
	bool has_smmu_actlr;
	uint32_t smmu_actlr;
	bool has_smmu_cbar;
	uint32_t smmu_cbar;
	bool has_smmu_s2cr_shcfg;
	uint32_t smmu_s2cr_shcfg;
	uint64_t iova_base_override;
	bool has_smmu_cba2r;
	uint32_t smmu_cba2r;
	bool has_smmu_tcr2;
	uint32_t smmu_tcr2;
	uint32_t iatu_in_mode;
	uint32_t ep_msi_mode;
	bool has_bhi_intvec;
	uint32_t bhi_intvec;
	uint32_t bhi_order_mode;
	uint32_t wlaon_pwr_mode;
	uint32_t parf_4a0_mode;
	uint32_t pci_clr_err;
	uint32_t mhi_reset_mode;
	uint32_t mhi_order_mode;
	bool has_mhi_msivec;
	uint32_t mhi_msivec;
	bool has_ep_msi_mme;
	uint32_t ep_msi_mme;
	uint32_t amss_txdb_val;
	uint32_t mhi_limits_mode;
	uint32_t mhi_chan_pre;
	uint32_t mhi_wake_mode;
	bool     has_mhi_ner;
	uint32_t mhi_ner;
	bool     has_ipcr_er;
	uint32_t ipcr_er;
	bool     wlfw_enable;
	uint32_t rc_watch;
	bool perst_trace;
	bool inspect_mhi_caps;
	bool audit_er2;
	bool inspect_m3;
	bool inspect_mlo;
	bool sample_cap;
	bool blank_cap;
	bool audit_er1;
	bool split_resume;
	bool trace_qmp;
	bool stock_cx;
	bool cbc_wlan_edge;
	bool cbc_board_perst;
	bool p182_retained_order;
	bool cbc_pre_perst_wait;
	struct venice_fig_train *train;
	struct venice_cbc_clock *cbc_clock;
	bool post_cap;
	struct venice_fig_session *fig;
	bool (*fig_guard)(struct venice_fig_session *);
	const uint8_t *m3_cache;
	uint64_t m3_cache_bytes;
	uint32_t wlfw_smmu_wr_ms;
	bool     wlfw_hcap_ext;
	bool     has_wlfw_feat;
	uint64_t wlfw_feat;
	uint32_t vrm_cfg;
	uint32_t p171_flags;
	uint32_t p172_flags;
	uint32_t p173_mask;
	struct venice_p173_held *p173_held;
	bool     p175_bten_allow;
	bool     p180_bten_allow;
	bool     p180_keep_bt;
	bool     p180_rearm_wlen;
	bool     p187_no_retry;
	uint8_t  p180_pass;
	void   (*p180_btstep_cb)(struct venice_wifi_link_saved *saved, uint8_t step, bool allow_sleep);
	bool     d01_gpio_in;
	bool     restore_gpio18;
	bool     dl_smr_0c0f;
	void   (*after_mhi_ready)(struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep,
	    const struct venice_wifi_bhi_ops *ops, bool keep_mhi);
};

struct venice_bhie_vec_entry {
	uint64_t dma_addr;
	uint64_t size;
};

/* Packed 44-byte MHI v1.0 Contexts & 16-byte Ring Elements (verified from SM8950 mhi.ko) */
struct __attribute__((packed)) venice_mhi_chan_ctxt {
	uint32_t chcfg;
	uint32_t chtype;
	uint32_t erindex;
	uint64_t rbase;
	uint64_t rlen;
	uint64_t rp;
	uint64_t wp;
};

struct __attribute__((packed)) venice_mhi_event_ctxt {
	uint32_t intmod;
	uint32_t ertype;
	uint32_t msivec;
	uint64_t rbase;
	uint64_t rlen;
	uint64_t rp;
	uint64_t wp;
};

struct __attribute__((packed)) venice_mhi_cmd_ctxt {
	uint32_t rsvd[3];
	uint64_t rbase;
	uint64_t rlen;
	uint64_t rp;
	uint64_t wp;
};

struct __attribute__((packed)) venice_mhi_tre {
	uint64_t ptr;
	uint32_t dword[2];
};

_Static_assert(sizeof(struct venice_mhi_chan_ctxt) == 44u, "MHI chan ctxt must be 44B");
_Static_assert(sizeof(struct venice_mhi_event_ctxt) == 44u, "MHI event ctxt must be 44B");
_Static_assert(sizeof(struct venice_mhi_cmd_ctxt) == 44u, "MHI cmd ctxt must be 44B");
_Static_assert(sizeof(struct venice_mhi_tre) == 16u, "MHI TRE must be 16B");

struct venice_wifi_pmic_ro_slot {
	int     ch;
	bool    wr;
	bool    ok;
	uint8_t val;
};

struct venice_wifi_pmic_ro_snap {
	bool                            mapped;
	struct venice_wifi_pmic_ro_slot xo;
	struct venice_wifi_pmic_ro_slot s3c_a1a0;
};

struct venice_wifi_rfclk_ro {
	bool     cdb_ok;
	uint16_t c1a_slave;
	uint32_t c1a_addr;
	uint16_t c1a_aux_len;
	uint16_t c1a_aux_w0;
	bool     c1a_voted;
	bool     c1a_ack;
	uint16_t l3k_slave;
	uint32_t l3k_addr;
	uint16_t l3k_mv;
	uint32_t wcal_addr;
	bool     wcal_voted;
	bool     rsc_mapped;
	uint32_t rsc_drv_id;
	uint32_t tcs_off;
	uint32_t tcs_status;
	uint32_t tcs_control;
	uint32_t tcs_irq_status;
	uint32_t tcs_cmd_enable;
};

struct venice_wifi_link_report {
	bool                            bhi5_probe_ran;
	const char                     *fw_state;
	const char                     *fw_src;
	const char                     *fw_name;
	uint64_t                        fw_size;
	uint32_t                        sbl_entry;
	uint32_t                        sbl_phnum;
	uint32_t                        amss_entry;
	uint32_t                        amss_phnum;
	uint32_t                        amss_segs;
	bool                            bdf_sid_ok;
	bool                            bdf_write_mode;
	bool                            bdf_bypass;
	bool                            bdf_ep_found;
	bool                            bdf_all_ff;
	uint32_t                        bdf_nz_cnt;
	uint32_t                        bdf_ro_sid;
	uint32_t                        bdf_slot_ep;
	uint32_t                        bdf_val_ep;
	uint32_t                        pre_bdf_val;
	uint32_t                        parf_bdf_cfg;
	uint32_t                        pre_bdf_cfg;
	const char                     *smmu_state;
	uint32_t                        smmu_mode_req;
	bool                            smmu_hv_grant;
	bool                            smmu_wide_qtb;
	const char                     *smmu_smr_tag;
	uint32_t                        smmu_rd0;
	uint32_t                        smmu_rd1;
	bool                            smmu_smr2_ok;
	bool                            smmu_dl_ok;
	bool                            smmu_dl_conflict;
	bool                            smmu_dl_nofree;
	uint32_t                        smmu_dl_match;
	uint32_t                        smmu_match;
	uint32_t                        smmu_cb;
	uint32_t                        smmu_sgfsr;
	uint32_t                        smmu_sgfsynr0;
	uint32_t                        smmu_sgfsynr1;
	uint64_t                        smmu_sgfar;
	uint32_t                        smmu_cb_fsr;
	uint32_t                        smmu_cb_fsynr0;
	uint64_t                        smmu_cb_far;
	uint64_t                        smmu_iova_end;
	uint32_t                        smmu_scr0;
	uint32_t                        smmu_idr0;
	uint32_t                        smmu_idr1;
	uint32_t                        smmu_idr2;
	uint32_t                        smmu_nsmrg;
	uint32_t                        smmu_ncb;
	uint32_t                        smr_valid_cnt;
	bool                            sid_p1000_hit;
	uint32_t                        sid_p1000_val;
	uint32_t                        sid_p1000_slot;
	uint32_t                        sid_p1000_s2cr;
	bool                            sid_p1c00_hit;
	uint32_t                        sid_p1c00_val;
	uint32_t                        sid_p1c00_slot;
	uint32_t                        sid_p1c00_s2cr;
	uint32_t                        smmu_tcr_used;
	uint32_t                        smmu_sh_used;
	uint32_t                        smr_log_cnt;
	struct {
		uint16_t slot;
		uint16_t sid;
		uint16_t mask;
		uint32_t s2cr;
		uint8_t  cb_valid;
		uint8_t  cb_m;
	}                               smr_log[16];
	uint32_t                        cb_scan_max;
	uint32_t                        cb_first_free;
	uint32_t                        cb_first_free_va64;
	uint32_t                        cb_free_va64_cnt;
	uint32_t                        cb_va64_mask[3];
	uint32_t                        cb6_cbar;
	uint32_t                        cb6_cba2r;
	uint32_t                        cb6_sctlr;
	uint32_t                        cb6_actlr;
	uint32_t                        cb_first_free_s1;
	uint32_t                        cb_s1_cnt;
	bool                            cb05_dumped;
	struct {
		uint32_t cbar;
		uint32_t cba2r;
		uint32_t sctlr;
		uint32_t tcr2;
		uint32_t actlr;
	}                               cb05[6];
	uint32_t                        cb86_cbar;
	uint32_t                        cb86_cba2r;
	uint32_t                        cb86_sctlr;
	bool                            smmu_auto_cb5;
	uint32_t                        s4a_parf_sys;
	uint32_t                        s4a_rc_cmd;
	uint32_t                        s4a_rc_devctl;
	uint32_t                        s4a_rc_bar0;
	uint32_t                        s4a_rc_bar1;
	uint32_t                        s4a_rc_bctl;
	uint32_t                        s4a_ep_cmd;
	uint32_t                        s4a_ep_devctl;
	uint32_t                        s4a_bhi_exec;
	uint32_t                        s4a_bhi_st;
	uint32_t                        s4a_smr;
	uint32_t                        s4a_s2cr;
	uint32_t                        s4a_cb_cbar;
	uint32_t                        s4a_cb_cba2r;
	uint32_t                        s4a_cb_sctlr;
	uint32_t                        s4a_cb_actlr;
	uint32_t                        s4a_cb_fsr;
	bool                            s4a_low_pa_ok;
	uint32_t                        s4a_ep_pmcsr;
	bool                            s4a_pt_ok;
	uint64_t                        s4a_pt_pa;
	uint64_t                        s4a_pt_pte;
	uint32_t                        s4a_sbl_w[4];
	uint32_t                        s4b_bhi_st;
	uint32_t                        s4b_bhi_exec;
	uint32_t                        s4b_img_sz;
	uint64_t                        s4b_img_addr;
	uint32_t                        s4c_txdb_rd;
	uint32_t                        s4c_bhi_exec;
	uint32_t                        s4c_bhi_st;
	uint32_t                        s4c_bhi_err;
	uint32_t                        s4c_bhi_dbg1;
	uint32_t                        s4c_bhi_dbg2;
	uint32_t                        s4c_bhi_dbg3;
	uint32_t                        s4c_sgfsr;
	uint32_t                        s4c_sgfsynr0;
	uint32_t                        s4c_sgfsynr1;
	uint64_t                        s4c_sgfar;
	uint32_t                        s4c_cb_fsr;
	uint32_t                        s4c_cb_fsynr0;
	uint64_t                        s4c_cb_far;
	uint32_t                        s4c_parf_ltssm;
	uint32_t                        s4c_elbi_stts;
	uint32_t                        s4a_rc_cls;
	uint32_t                        s4a_rc_bus;
	uint32_t                        s4a_rc_sec;
	uint32_t                        s4a_rc_mem;
	uint32_t                        s4a_rc_pref;
	uint32_t                        s4a_rc_aer_u;
	uint32_t                        s4a_rc_aer_c;
	uint32_t                        s4a_ep_msi_off;
	uint32_t                        s4a_ep_msi_ctl;
	uint32_t                        s4a_ep_msix_off;
	uint32_t                        s4a_ep_msix_ctl;
	uint32_t                        s4a_iatu_in_ctrl1[4];
	uint32_t                        s4a_iatu_in_ctrl2[4];
	uint32_t                        s4a_iatu_in_lbar[4];
	uint32_t                        s4a_iatu_in_lar[4];
	uint32_t                        s4a_parf_4a0;
	uint32_t                        s4a_wlaon_pwr;
	bool                            s4a_wlaon_valid;
	uint32_t                        s4a_msi_scratch_val;
	bool                            s4d_wcn_dbg_ran;
	uint32_t                        s4d_remap_orig;
	uint32_t                        s4d_tcsr_log;
	uint32_t                        s4d_pbl_cfg;
	uint32_t                        s4d_boot_status;
	uint32_t                        s4d_errdbg_start;
	uint32_t                        s4d_errdbg_size;
	uint32_t                        s4d_spare_reg2;
	uint32_t                        s4d_spare_reg3;
	uint32_t                        s4d_sram_hdr_addr;
	uint32_t                        s4d_sram_magic;
	uint32_t                        s4d_sram_max;
	uint32_t                        s4d_sram_start;
	uint32_t                        s4d_sram_hdr_extra[3];
	uint32_t                        s4a_low_wimg;
	bool                            s4p_wcn_dbg_ran;
	uint32_t                        s4p_tcsr_log;
	uint32_t                        s4p_pbl_cfg;
	uint32_t                        s4p_boot_status;
	uint32_t                        s4p_errdbg_start;
	uint32_t                        s4p_errdbg_size;
	uint32_t                        s4p_spare_reg2;
	uint32_t                        s4p_spare_reg3;
	uint32_t                        s4p_pcie_scr[3];
	uint32_t                        s4p_sram_hdr_addr;
	uint32_t                        s4p_sram_magic;
	uint32_t                        s4p_sram_max;
	uint32_t                        s4p_sram_start;
	uint32_t                        s4p_sram_hdr_extra[3];
	uint32_t                        s4p_word_cnt;
	uint32_t                        s4p_words[8];
	uint32_t                        s4s_word_cnt;
	uint32_t                        s4s_words[16];
	char                            s4s_ascii[160];
	uint32_t                        s4e_word_cnt;
	uint32_t                        s4e_words[8];
	char                            s4e_ascii[160];
	uint32_t                        s4d_pcie_scr[3];
	uint32_t                        s4d_bhie_dbg[10];
	bool                            s4d_bhie_dbg_ran;
	uint32_t                        s4p_bhie_dbg[10];
	bool                            s4p_bhie_dbg_ran;
	bool                            s4d_pci_captured;
	uint32_t                        s4d_rc_cmd_sts;
	uint32_t                        s4d_rc_sec_sts;
	uint32_t                        s4d_rc_dev_sts;
	uint32_t                        s4d_rc_aer_u;
	uint32_t                        s4d_rc_aer_c;
	uint32_t                        s4d_ep_cmd_sts;
	uint32_t                        s4d_ep_dev_sts;
	uint32_t                        s4d_wlaon_pwr;
	uint32_t                        s4d_msi_scratch_val;
	uint64_t                        low_pa_used;
	const char                     *low_pa_src;
	uint32_t                        bhie_pre_txsts;
	uint32_t                        bhie_post_txsts;
	uint64_t                        bhie_txvec_pa;
	uint32_t                        bhie_txvec_sz;
	const char                     *bhi5_status;
	const char                     *bhi5_mode;
	uint32_t                        bhi_pre_exec;
	uint32_t                        bhi_post_exec;
	uint32_t                        bhi_post_st;
	uint32_t                        bhi_post_err;
	uint32_t                        bhi_dbg1;
	uint32_t                        bhi_dbg2;
	uint32_t                        bhi_dbg3;
	uint32_t                        mhi_pre_st;
	uint32_t                        mhi_post_st;
	uint32_t                        sbl_tx_ms;
	uint32_t                        amss_tx_ms;
	bool                            mhi6_probe_ran;
	struct venice_mhi_cap_view {
		const char *status;
		uint32_t head, count, bw_off, invalid_off;
		uint32_t offset[8], word[8];
	}                               mhi_caps;
	struct venice_er2_audit {
		const char *state;
		uint32_t samples;
		struct {
			uint32_t us, rp, nonzero, shape;
		} point[3];
	}                               er2_audit;
	const char                     *bhie6_status;
	uint32_t                        bhie_rxvec_st;
	const char                     *mhi6_status;
	bool                            mhi6_ready;
	bool                            mhi6_m0_ok;
	bool                            mhi6_kept;
	uint32_t                        mhi6_ver;
	uint32_t                        mhi6_pre_cfg;
	uint32_t                        mhi6_post_cfg;
	uint32_t                        mhi6_pre_st;
	uint32_t                        mhi6_post_st;
	uint32_t                        mhi6_cmd20_cc;
	uint32_t                        mhi6_cmd21_cc;
	uint32_t                        mhi6_ev_cnt;
	uint64_t                        mhi6_ccabap_iova;
	uint64_t                        mhi6_ecabap_iova;
	uint64_t                        mhi6_crcbap_iova;
	bool                            mhi6_m0_attempted;
	bool                            mhi6_s5c_enter_m0;
	uint32_t                        mhi6_post_ctrl;
	uint32_t                        mhi6_pre_ch20_cfg;
	uint32_t                        mhi6_pre_ec0_cfg;
	uint64_t                        mhi6_rd_ccabap;
	uint64_t                        mhi6_rd_ecabap;
	uint64_t                        mhi6_rd_crcbap;
	uint64_t                        mhi6_rd_ctrlbase;
	uint64_t                        mhi6_rd_ctrllimit;
	uint64_t                        mhi6_rd_database;
	uint64_t                        mhi6_rd_datalimit;
	uint32_t                        mhi6_bhi_exec;
	uint32_t                        mhi6_bhi_st;
	uint32_t                        mhi6_bhi_err;
	uint32_t                        mhi6_bhi_dbg1;
	uint32_t                        mhi6_smmu_sgfsr;
	uint32_t                        mhi6_smmu_cb_fsr;
	uint32_t                        ep_msi_mode_used;
	uint32_t                        ep_msi_mme_used;
	uint32_t                        mhi_msivec_used;
	uint32_t                        mhi_pre_amss_used;
	uint32_t                        s5_mhi_st_pre;
	uint32_t                        s5_mhi_st_post;
	bool                            gcc_mapped;
	bool                            vrm_ok;
	uint32_t                        vrm_voted_mask;
	uint32_t                        bcm_voted_mask;
	uint32_t                        bcm_cn0_addr;
	uint32_t                        bcm_sn3_addr;
	bool                            rf_clk_ok;
	uint32_t                        rf_clk_addr;
	bool                            bt_en_ok;
	uint8_t                         bt_st;
	uint8_t                         bt_mode;
	uint8_t                         bt_out;
	uint8_t                         bt_en_pre;
	bool                            wlan_en_ok;
	bool                            wlan_en_wr;
	uint8_t                         wlan_st;
	uint8_t                         wlan_mode;
	uint8_t                         wlan_out;
	uint8_t                         wlan_en_pre;
	uint8_t                         wlan_en_post;
	uint32_t                        pre_perst_in;
	uint32_t                        pre_perst_cfg;
	uint32_t                        step_perst_io;
	uint64_t                        cbc_wlen_at, cbc_ref_at, cbc_release_at;
	uint32_t                        cbc_wait_us, cbc_after_us, cbc_train_us;
	bool                            cbc_wait_started;
	uint32_t                        p171_post_us, p171_retry_ran, p171_retry_tries;
	uint32_t                        p171_retry_elbi, p171_retry_lctl, p171_retry_wake;
	bool                            p171_retry_up;
	uint8_t                         p187_retry_ran, p187_retry_wk0, p187_retry_wk1;
	uint8_t                         p187_retry_sw, p187_retry_wsw, p187_retry_boot_ms;
	uint8_t                         p187_retry_tries, p187_retry_err;
	bool                            p187_retry_up;
	uint32_t                        p187_retry_elbi, p187_retry_lctl;
	struct venice_p172_trace        p172_trace;
	uint32_t                        step_perst_cfg;
	uint32_t                        post_perst_in;
	uint32_t                        post_perst_cfg;
	uint32_t                        pre_sol_in;
	uint32_t                        step_sol_io;
	uint32_t                        post_sol_in;
	uint32_t                        pre_sol_cfg;
	uint32_t                        step_sol_cfg;
	uint32_t                        post_sol_cfg;
	uint32_t                        pre_clkreq_cfg;
	uint32_t                        pre_clkreq_in;
	uint32_t                        step_clkreq_cfg;
	uint32_t                        step_clkreq_in;
	uint32_t                        post_clkreq_cfg;
	uint32_t                        post_clkreq_in;
	bool                            qmp_ok;
	struct venice_wifi_pmic_ro_snap pmic_pre;
	struct venice_wifi_pmic_ro_snap pmic_post;
	struct venice_wifi_rfclk_ro     rfclk_ro;
	bool                            d01_applied;
	uint32_t                        pre_d0_cfg;
	uint32_t                        pre_d1_cfg;
	uint32_t                        post_d0_cfg;
	uint32_t                        post_d1_cfg;
	bool                            gpio18_checked;
	uint32_t                        pre_gpio18_cfg;
	uint32_t                        post_gpio18_cfg;
	uint32_t                        qmp_magic;
	uint32_t                        qmp_ver;
	uint32_t                        qmp_sent;
	uint32_t                        qmp_fail_idx;
	uint32_t                        qmp_cxpc_off;
	uint32_t                        pre_sw;
	uint32_t                        post_sw;
	uint32_t                        pre_wsw;
	uint32_t                        post_wsw;
	uint32_t                        pre_wake;
	uint32_t                        post_wake;
	unsigned                        wcn_boot_ms;
	unsigned                        phy_seq_written;
	bool                            phy_ready;
	bool                            pipe_reset_retried;
	uint32_t                        phy_status_pre_pipe;
	uint32_t                        phy_status;
	uint32_t                        phy_pwr_down;
	uint32_t                        phy_start_ctrl;
	uint32_t                        phy_pcs_misc;
	bool                            tcsr_ok;
	uint32_t                        pre_tcsr_clkref;
	uint32_t                        step_tcsr_clkref;
	uint32_t                        post_tcsr_clkref;
	uint32_t                        pre_aux_cfg;
	uint32_t                        step_aux_cfg;
	uint32_t                        pre_phy_aux_cfg;
	uint32_t                        step_phy_aux_cfg;
	uint32_t                        pre_pipe_div;
	uint32_t                        pre_pipe_mux;
	uint32_t                        active_pipe_mux;
	uint32_t                        step_vote;
	uint32_t                        step_clk_mask;
	uint32_t                        bcr_pcie;
	uint32_t                        bcr_phy;
	uint32_t                        pre_bcr_ldn;
	uint32_t                        pre_bcr_nocsr;
	uint32_t                        pre_bcr_pipe;
	uint32_t                        bcr_ldn;
	uint32_t                        bcr_nocsr;
	uint32_t                        bcr_pipe;
	bool                            cesta_ro_ok;
	uint32_t                        crm_common_ver;
	uint32_t                        sm_pwr_ctrl;
	uint32_t                        sm_pwr_mask;
	uint32_t                        sm_start;
	uint32_t                        sm_status;
	uint32_t                        parf_ver;
	uint32_t                        parf_sys_ctrl;
	uint32_t                        parf_pm_stts;
	uint32_t                        parf_pm_stts1;
	uint32_t                        pre_parf_cesta;
	uint32_t                        parf_cesta;
	uint32_t                        pre_parf_350;
	uint32_t                        pre_parf_354;
	uint32_t                        step_parf_350;
	uint32_t                        step_parf_354;
	uint32_t                        step_parf_634;
	uint32_t                        step_parf_638;
	uint32_t                        parf_ltssm;
	uint32_t                        pre_dbi_id;
	uint32_t                        dbi_dev_id;
	uint32_t                        pre_lcap;
	uint32_t                        step_lcap;
	uint32_t                        pre_pctl;
	uint32_t                        step_pctl;
	uint32_t                        dbi_78;
	uint32_t                        dbi_80c;
	uint32_t                        dbi_890;
	uint32_t                        dbi_8a8;
	uint32_t                        secpci_cap;
	uint32_t                        secpci_eq;
	uint8_t                         ltssm_hist_len;
	uint8_t                         ltssm_hist_try[12];
	uint8_t                         ltssm_hist_state[12];
	bool                            link_up;
	bool                            dll_active;
	unsigned                        link_tries;
	uint32_t                        link_speed;
	uint32_t                        link_width;
	uint32_t                        elbi_ltssm;
	uint32_t                        elbi_raw;
	uint32_t                        dbi_link_ctrl_stts;
	const char                     *ep_status;
	uint32_t                        ep_id;
	uint32_t                        ep_cmd_sts;
	uint32_t                        ep_class_rev;
	uint32_t                        ep_subsys_id;
	bool                            mhi_probe_ran;
	const char                     *bar_status;
	const char                     *bar_type;
	uint32_t                        bar0_mask_raw;
	uint64_t                        bar0_size;
	uint64_t                        bar0_pa;
	uint32_t                        ep_cmd_post;
	uint32_t                        rc_cmd_pre;
	uint32_t                        rc_cmd_post;
	uint32_t                        iatu1_ctrl2;
	const char                     *mhi_status_str;
	uint32_t                        mhi_reglen;
	uint32_t                        mhi_ver;
	uint32_t                        mhi_cfg;
	uint32_t                        mhi_chdboff;
	uint32_t                        mhi_erdboff;
	uint32_t                        mhi_bhioff;
	uint32_t                        mhi_bhieoff;
	uint32_t                        mhi_ctrl;
	uint32_t                        mhi_status;
	uint32_t                        wcn_soc_ver;
	const char                     *bhi_status_str;
	uint32_t                        bhi_ver_minor;
	uint32_t                        bhi_ver_major;
	uint64_t                        bhi_imgaddr;
	uint32_t                        bhi_execenv;
	uint32_t                        bhi_status;
	uint32_t                        bhi_errcode;
	struct venice_wifi_gcc_snapshot pre;
	struct venice_wifi_gcc_snapshot post;
	const char                     *teardown_status;
	bool                            wlfw_ran;
	const char                     *wlfw_state;
	bool                            qrtr_hello_ok;
	bool                            wlfw_srv_ok;
	bool                            wlfw_ind_ok;
	bool                            wlfw_hcap_ok;
	bool                            wlfw_ddr_valid;
	bool                            wlfw_m3_advertised;
	bool                            wlfw_mlo_advertised;
	bool                            wlfw_mem_ok;
	bool                            wlfw_tcap_ok;
	bool                            wlfw_regdb_ok;
	bool                            wlfw_bdf_ok;
	bool                            wlfw_m3_ok;
	bool                            wlfw_aux_ok;
	bool                            wlfw_init_done;
	bool                            wlfw_ini_ok;
	bool                            wlfw_cfg_ok;
	bool                            wlfw_fw_ready_ok;
	bool                            wlfw_mission_ok;
	uint32_t                        wlfw_init_status;
	uint16_t                        wlfw_init_ext_status;
	uint64_t                        wlfw_init_sku;
	uint32_t                        qrtr_tx_cnt;
	uint32_t                        qrtr_rx_cnt;
	uint32_t                        wlfw_node;
	uint32_t                        wlfw_port;
	uint32_t                        wlfw_mem_segs;
	uint64_t                        wlfw_mem_bytes;
	uint32_t                        wlfw_chip_id;
	uint32_t                        wlfw_board_id;
	uint32_t                        wlfw_soc_id;
	uint8_t                         wlfw_aux_sup;
	uint8_t                         wlfw_cx_requested;
	bool                            wlfw_aux_known;
	int32_t                         wlfw_last_err;
	char                            wlfw_fw_build[64];
	bool                            ipcr_diag_ran;
	struct venice_er2_obs           er2_obs;
	uint32_t                        ipcr_er_idx;
	uint32_t                        ipcr_ner;
	uint32_t                        ipcr_c20_sw_wp;
	uint32_t                        ipcr_c20_sw_rp;
	uint32_t                        ipcr_c20_hw_wp;
	uint32_t                        ipcr_c20_hw_rp;
	uint32_t                        ipcr_c20_cfg;
	uint32_t                        ipcr_c21_sw_wp;
	uint32_t                        ipcr_c21_sw_rp;
	uint32_t                        ipcr_c21_hw_wp;
	uint32_t                        ipcr_c21_hw_rp;
	uint32_t                        ipcr_c21_cfg;
	uint32_t                        ipcr_er0_wp_off;
	uint32_t                        ipcr_er0_rp_off;
	uint32_t                        ipcr_er0_cnt;
	uint32_t                        ipcr_er1_wp_off;
	uint32_t                        ipcr_er1_rp_off;
	uint32_t                        ipcr_er1_cnt;
	uint32_t                        ipcr_c20_last_cc;
	uint32_t                        ipcr_c21_last_cc;
	uint32_t                        ipcr_tx_done;
	uint32_t                        ipcr_rx_done;
	uint32_t                        ipcr_qrtr_rx_pkts;
	uint32_t                        ipcr_qrtr_ctrl_pkts;
	uint32_t                        ipcr_ev_log_cnt;
	struct {
		uint8_t  er;
		uint8_t  ev_type;
		uint8_t  ch_id;
		uint8_t  cc;
		uint32_t dw0;
	}                               ipcr_ev_log[VENICE_MHI_DIAG_EVS];
	uint32_t                        ipcr_er0_hist_cnt;
	uint32_t                        ipcr_er0_hist_total;
	struct {
		uint8_t  ev_type;
		uint8_t  ch_id;
		uint8_t  cc;
		uint32_t dw0;
	}                               ipcr_er0_hist[VENICE_MHI_ER0_HIST_MAX];
	uint32_t                        ipcr_rx_diag_cnt;
	const char                     *ipcr_rx_drop_reason;
	struct {
		uint32_t ptr32;
		uint32_t len;
		uint32_t slot;
		uint8_t  cc;
		uint8_t  bytes_len;
		uint8_t  bytes[VENICE_MHI_DIAG_RX_BYTES];
	}                               ipcr_rx_diag[VENICE_MHI_DIAG_RX];
	uint32_t                        ipcr_mscr;
	uint32_t                        ipcr_bhi_st;
	uint32_t                        ipcr_bhi_exec;
	uint32_t                        ipcr_bhi_err;
	uint32_t                        ipcr_bhi_dbg1;
	uint32_t                        ipcr_bhi_dbg2;
	uint32_t                        ipcr_bhi_dbg3;
	uint32_t                        ipcr_mhi_st;
	uint32_t                        ipcr_smmu_sgfsr;
	uint32_t                        ipcr_smmu_sid;
	uint32_t                        ipcr_smmu_cb_fsr;
	uint32_t                        wlfw_wait_ms;
	uint32_t                        qrtr_dst_used;
	uint32_t                        s4a_rc_lctl;
	uint32_t                        s4a_ep_lctl;
	uint32_t                        s4a_rc_l1ss;
	uint32_t                        s4a_ep_l1ss;
	bool                            pci_no_l1_used;
	bool                            wlfw_hcap_ext_used;
	uint64_t                        wlfw_hcap_feat_used;
	uint32_t                        wlfw_mem_seg_diag_cnt;
	struct {
		int32_t  type;
		uint32_t size;
		uint32_t cfg_len;
		uint64_t iova;
		uint64_t pte;
		uint32_t pages;
		uint32_t bad_pte;
		uint32_t nz_u64;
		bool     ddr_preferred;
		bool     ddr_contig;
	}                               wlfw_mem_seg_diag[6];
	struct venice_wlfw_hw_snap {
		bool     valid;
		uint32_t parf_ltssm;
		uint32_t elbi_stts;
		uint32_t parf_pm_stts;
		uint32_t rc_cmd;
		uint32_t rc_aer_u;
		uint32_t rc_aer_c;
		uint32_t rc_lctl;
		uint32_t rc_l1ss;
		uint32_t ep_cmd;
		uint32_t ep_pmcsr;
		uint32_t ep_lctl;
		uint32_t ep_l1ss;
		uint32_t mhi_st;
		uint32_t bhi_exec;
		uint32_t bhi_st;
		uint32_t bhi_err;
		uint32_t bhi_dbg1;
		uint32_t bhi_dbg2;
		uint32_t bhi_dbg3;
		uint32_t sgfsr;
		uint32_t cb_fsr;
		uint32_t cb_fsynr0;
		uint64_t cb_far;
	}                               wlfw_hw_mem, wlfw_hw_end, wlfw_hw_die;
	const char                     *ipcr_fault;
	uint32_t                        ipcr_elbi;
	uint32_t                        wlfw_mem_ms;
	uint32_t                        wlfw_cap_ms;
	uint32_t                        wlfw_cap_tx;
	uint32_t                        wlfw_cap_tx_done;
	int                             wlfw_cap_rc;
	struct venice_wifi_cap_watch    cap_watch;
};

struct venice_phy_seq_entry {
	uint16_t off;
	uint8_t  val;
	uint8_t  delay_us;
};

struct venice_wifi_bringup_report {
	bool                            gcc_mapped;
	struct venice_wifi_gcc_snapshot pre;
	struct venice_wifi_gcc_snapshot step_core;
	uint32_t                        pipe_clk_mask;
	struct venice_wifi_probe_report rc;
	struct venice_wifi_gcc_snapshot post;
	const char                     *teardown_status;
};

static const uint32_t venice_wifi_clk_offs[VC_CLK_COUNT] __attribute__((unused)) = {
	[VC_SLV_Q2A]   = VENICE_GCC_PCIE0_SLV_Q2A_CBCR,
	[VC_SLV_AXI]   = VENICE_GCC_PCIE0_SLV_AXI_CBCR,
	[VC_MSTR_AXI]  = VENICE_GCC_PCIE0_MSTR_AXI_CBCR,
	[VC_CFG_AHB]   = VENICE_GCC_PCIE0_CFG_AHB_CBCR,
	[VC_AUX]       = VENICE_GCC_PCIE0_AUX_CBCR,
	[VC_PHY_AUX]   = VENICE_GCC_PCIE0_PHY_AUX_CBCR,
	[VC_PIPE_DIV2] = VENICE_GCC_PCIE0_PIPE_DIV2_CBCR,
	[VC_PIPE]      = VENICE_GCC_PCIE0_PIPE_CBCR,
	[VC_PHY_RCHNG] = VENICE_GCC_PCIE0_PHY_RCHNG_CBCR,
};

static const uint32_t venice_wifi_pin_nums[VP_PIN_COUNT] __attribute__((unused)) = {
	[VP_PERST]        = 102u,
	[VP_CLKREQ]       = 103u,
	[VP_WAKE]         = 104u,
	[VP_SW_CTRL]      = 18u,
	[VP_WLAN_SW_CTRL] = 19u,
	[VP_SW_D0]        = 155u,
	[VP_SW_D1]        = 156u,
	[VP_HOST_SOL]     = 204u,
};

static const char *const venice_wifi_rail_names[8] __attribute__((unused)) = {
	"S3C_E0", "S4C_E0", "S7G_E0", "S1J_E1", "L2D_E0", "L4G_E0", "L3K_E1", "vrm.wcal",
};

/*
 * Boot/connect order & active min mV from dtbo-0.dts cnss-fig:
 *   vdd-wlan-aon(L2D_E0=1800), vdd-wlan-io12(L4G_E0=1200), vdd-wlan-cx(S3C_E0=865),
 *   vdd-wlan-dig(S1J_E1=892), vdd-wlan-rfa1(S4C_E0=1876), vdd-wlan-rfa2(S7G_E0=1328),
 *   vdd-wlan-ant-share(L3K_E1=1256), wcal-pbs(vrm.wcal=en only).
 */
static const uint16_t venice_wifi_rail_mv[8] __attribute__((unused)) = {
	865u, 1876u, 1328u, 892u, 1800u, 1200u, 1256u, 0u,
};
static const unsigned venice_wifi_rail_order[8] __attribute__((unused)) = {
	4u, 5u, 0u, 3u, 1u, 2u, 6u, 7u,
};

/* Exact 128-entry QMP PCIe0 PHY sequence from SM8950 vendor_boot-0-merged.dts pcie0 qcom,phy-sequence. */
static const struct venice_phy_seq_entry venice_pcie0_phy_seq[128] __attribute__((unused)) = {
	{ 0x0440u, 0x03u, 0u }, { 0x00c0u, 0x01u, 0u }, { 0x00ccu, 0x62u, 0u }, { 0x00d0u, 0x02u, 0u },
	{ 0x0060u, 0xf8u, 0u }, { 0x0064u, 0x01u, 0u }, { 0x0000u, 0x93u, 0u }, { 0x0004u, 0x01u, 0u },
	{ 0x00e0u, 0x90u, 0u }, { 0x00e4u, 0x82u, 0u }, { 0x00f4u, 0x07u, 0u }, { 0x0070u, 0x02u, 0u },
	{ 0x0010u, 0x02u, 0u }, { 0x0074u, 0x16u, 0u }, { 0x0014u, 0x16u, 0u }, { 0x0078u, 0x36u, 0u },
	{ 0x0018u, 0x36u, 0u }, { 0x0110u, 0x08u, 0u }, { 0x00bcu, 0x0au, 0u }, { 0x0120u, 0x46u, 0u },
	{ 0x0080u, 0x04u, 0u }, { 0x0084u, 0x0du, 0u }, { 0x0020u, 0x0au, 0u }, { 0x0024u, 0x1au, 0u },
	{ 0x0088u, 0x41u, 0u }, { 0x0028u, 0x34u, 0u }, { 0x0090u, 0xabu, 0u }, { 0x0094u, 0xaau, 0u },
	{ 0x0098u, 0x01u, 0u }, { 0x0030u, 0x55u, 0u }, { 0x0034u, 0x55u, 0u }, { 0x0038u, 0x01u, 0u },
	{ 0x0140u, 0x14u, 0u }, { 0x0164u, 0x34u, 0u }, { 0x003cu, 0x01u, 0u }, { 0x001cu, 0x04u, 0u },
	{ 0x0174u, 0x16u, 0u }, { 0x01bcu, 0x0fu, 0u }, { 0x0170u, 0xa0u, 0u }, { 0x13a4u, 0x38u, 0u },
	{ 0x12dcu, 0x11u, 0u }, { 0x1360u, 0xbfu, 0u }, { 0x1364u, 0xbfu, 0u }, { 0x1368u, 0xb7u, 0u },
	{ 0x136cu, 0xedu, 0u }, { 0x135cu, 0x3fu, 0u }, { 0x1374u, 0x09u, 0u }, { 0x1378u, 0x49u, 0u },
	{ 0x137cu, 0x1bu, 0u }, { 0x1380u, 0x9cu, 0u }, { 0x1370u, 0xd1u, 0u }, { 0x1388u, 0x09u, 0u },
	{ 0x138cu, 0x49u, 0u }, { 0x1390u, 0x1bu, 0u }, { 0x1394u, 0x9cu, 0u }, { 0x1384u, 0xd1u, 0u },
	{ 0x12c4u, 0x3eu, 0u }, { 0x12c8u, 0x1eu, 0u }, { 0x12ccu, 0xd2u, 0u }, { 0x1208u, 0x09u, 0u },
	{ 0x1214u, 0x05u, 0u }, { 0x124cu, 0x08u, 0u }, { 0x1250u, 0x08u, 0u }, { 0x12d8u, 0x09u, 0u },
	{ 0x1318u, 0x1cu, 0u }, { 0x131cu, 0x60u, 0u }, { 0x12f8u, 0x07u, 0u }, { 0x13f8u, 0x08u, 0u },
	{ 0x1800u, 0x00u, 0u }, { 0x1084u, 0x25u, 0u }, { 0x108cu, 0x10u, 0u }, { 0x1090u, 0x31u, 0u },
	{ 0x1094u, 0x7du, 0u }, { 0x10e4u, 0x02u, 0u }, { 0x1040u, 0x08u, 0u }, { 0x103cu, 0x13u, 0u },
	{ 0x1ba4u, 0x38u, 0u }, { 0x1adcu, 0x11u, 0u }, { 0x1b60u, 0xbfu, 0u }, { 0x1b64u, 0xbfu, 0u },
	{ 0x1b68u, 0xb7u, 0u }, { 0x1b6cu, 0xedu, 0u }, { 0x1b5cu, 0x3fu, 0u }, { 0x1b74u, 0x09u, 0u },
	{ 0x1b78u, 0x49u, 0u }, { 0x1b7cu, 0x1bu, 0u }, { 0x1b80u, 0x9cu, 0u }, { 0x1b70u, 0xd1u, 0u },
	{ 0x1b88u, 0x09u, 0u }, { 0x1b8cu, 0x49u, 0u }, { 0x1b90u, 0x1bu, 0u }, { 0x1b94u, 0x9cu, 0u },
	{ 0x1b84u, 0xd1u, 0u }, { 0x1ac4u, 0x3eu, 0u }, { 0x1ac8u, 0x1eu, 0u }, { 0x1accu, 0xd2u, 0u },
	{ 0x1a08u, 0x09u, 0u }, { 0x1a14u, 0x05u, 0u }, { 0x1a4cu, 0x08u, 0u }, { 0x1a50u, 0x08u, 0u },
	{ 0x1ad8u, 0x09u, 0u }, { 0x1b18u, 0x1cu, 0u }, { 0x1b1cu, 0x60u, 0u }, { 0x1af8u, 0x07u, 0u },
	{ 0x1bf8u, 0x08u, 0u }, { 0x1884u, 0x25u, 0u }, { 0x188cu, 0x10u, 0u }, { 0x1890u, 0x31u, 0u },
	{ 0x1894u, 0x7du, 0u }, { 0x18e4u, 0x02u, 0u }, { 0x1840u, 0x08u, 0u }, { 0x183cu, 0x13u, 0u },
	{ 0x04dcu, 0x05u, 0u }, { 0x0588u, 0x77u, 0u }, { 0x0598u, 0x0bu, 0u }, { 0x08a4u, 0x1eu, 0u },
	{ 0x08f4u, 0x27u, 0u }, { 0x05e4u, 0x0fu, 0u }, { 0x080cu, 0x1du, 0u }, { 0x0814u, 0x07u, 0u },
	{ 0x08f8u, 0x1fu, 0u }, { 0x0820u, 0xc1u, 0u }, { 0x0894u, 0x00u, 0u }, { 0x05d0u, 0x8cu, 0u },
	{ 0x0568u, 0x17u, 0u }, { 0x0570u, 0x2eu, 0u }, { 0x0400u, 0x00u, 0u }, { 0x0444u, 0x03u, 0u },
};

static const uint32_t venice_wifi_sid_list[VS_SID_COUNT] __attribute__((unused)) = {
	[VS_PCIE0_RP]    = VENICE_WIFI_SID_PCIE0_RP,
	[VS_PCIE0_FN1]   = VENICE_WIFI_SID_PCIE0_FN1,
	[VS_DIRECT_LINK] = VENICE_WIFI_SID_DIRECT_LINK,
};

static inline void
venice_wifi_zero(void *dst, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;

	for (size_t i = 0; i < len; i++) {
		p[i] = 0u;
	}
}

static inline bool
venice_wifi_low_pa_valid(uint64_t base, uint64_t bytes)
{
	uint64_t end;

	if (base == 0ULL || (base & VENICE_TLMM_PAGE_MASK) != 0ULL ||
	    bytes == 0ULL || bytes > VENICE_WIFI_LOW_PA_LIMIT ||
	    base > VENICE_WIFI_LOW_PA_LIMIT - bytes) {
		return false;
	}
	end = base + bytes;
	if (end > VENICE_UFS5_LOW_PA_BASE && base < VENICE_UFS5_LOW_PA_BASE + VENICE_UFS5_LOW_PA_SIZE) {
		return false;
	}
	if (end > VENICE_USB_LOW_PA_BASE && base < VENICE_USB_LOW_PA_BASE + VENICE_USB_LOW_PA_SIZE) {
		return false;
	}
	return true;
}

static inline void
venice_wifi_io_zero(void *dst, size_t len)
{
	uintptr_t addr = (uintptr_t)dst;
	size_t i = 0u;

	while (i < len && ((addr + i) & 3u) != 0u) {
		*(volatile uint8_t *)(addr + i) = 0u;
		i++;
	}
	while (i + 4u <= len) {
		*(volatile uint32_t *)(addr + i) = 0u;
		i += 4u;
	}
	while (i < len) {
		*(volatile uint8_t *)(addr + i) = 0u;
		i++;
	}
}

static inline void
venice_wifi_io_copy(void *dst, const void *src, size_t len)
{
	uintptr_t daddr = (uintptr_t)dst;
	const uint8_t *s = (const uint8_t *)src;
	size_t i = 0u;

	while (i < len && ((daddr + i) & 3u) != 0u) {
		*(volatile uint8_t *)(daddr + i) = s[i];
		i++;
	}
	while (i + 4u <= len) {
		uint32_t w = (uint32_t)s[i] |
		    ((uint32_t)s[i + 1u] << 8) |
		    ((uint32_t)s[i + 2u] << 16) |
		    ((uint32_t)s[i + 3u] << 24);

		*(volatile uint32_t *)(daddr + i) = w;
		i += 4u;
	}
	while (i < len) {
		*(volatile uint8_t *)(daddr + i) = s[i];
		i++;
	}
}

static inline bool
venice_wifi_reg_on(uint32_t val, uint32_t mask, uint32_t expect)
{
	return val != 0xffffffffu && (val & mask) == expect;
}

static inline bool
venice_wifi_ltssm_is_l0(uint32_t ltssm)
{
	return ltssm == VENICE_LTSSM_L0 || ltssm == VENICE_LTSSM_L0S;
}

static inline vm_offset_t
venice_wifi_map_gcc(const struct hakios_board *board)
{
	uint64_t gcc_pa = board != NULL && board->clocks.gcc != 0 ? (uint64_t)board->clocks.gcc : VENICE_WIFI_GCC_BASE;

	return ml_io_map((vm_offset_t)gcc_pa, VENICE_WIFI_GCC_MAP_SIZE);
}

extern void hakios_rpmh_lock(void);
extern void hakios_rpmh_unlock(void);

static inline void
venice_wifi_wait_us(uint32_t us, bool allow_sleep)
{
	if (us == 0u) {
		return;
	}
	if (allow_sleep) {
		sleep_us(us);
	} else {
		spin_us(us);
	}
}

/* Stock boot 746 PERST assert to release was 16548 us. Use that
 * duration only as the scale of one controlled pre-release test. */
#define VENICE_CBC_SETTLE_US 16548u
static inline uint32_t
venice_cbc_delta_us(uint64_t start, uint64_t end)
{
	return start != 0u && end >= start && end - start <= UINT32_MAX ?
	    (uint32_t)(end - start) : 0u;
}

static inline bool
venice_cbc_settle(const struct venice_wifi_bhi_ops *ops,
    const struct venice_wifi_link_saved *s, struct venice_wifi_link_report *r,
    uint64_t (*clock_us)(void), void (*pause_us)(uint32_t, bool))
{
	if (!ops || !ops->cbc_pre_perst_wait || !ops->cbc_wlan_edge || !s->cbc_rearmed)
		return true;
	/* Never retry the delay, retry training or force reset high if the
	 * session is stopping. Existing link and device guards stay in place. */
	if (!ops->should_stop || ops->should_stop() || !s->perst_saved ||
	    !s->qmp_audit.stock || !s->wlan_en_modified || r->cbc_wait_started)
		return false;
	r->cbc_wait_started = true;
	uint64_t before = clock_us();
	pause_us(venice_p171_pre_perst_wait_us(s->p171_flags, VENICE_CBC_SETTLE_US), true);
	r->cbc_wait_us = venice_cbc_delta_us(before, clock_us());
	return r->cbc_wait_us != 0u && !ops->should_stop();
}

/* Match the local pci-msm-drv.ko read sequence (0xc0f8..0xc220)
 * only in the second post-CBC training window. No extra link retries. */
static inline bool
venice_train_enable_ack(struct venice_fig_train *v, vm_offset_t parf)
{
	v->ordered = true;
	v->lt_ack = rd(parf + VENICE_PARF_LTSSM);
	return v->lt_ack != UINT32_MAX && (v->lt_ack & VENICE_PARF_LTSSM_EN) != 0u;
}

static inline bool
venice_train_ordered_read(struct venice_fig_train *v, vm_offset_t dbi,
    bool (*should_stop)(void), void (*pause_us)(uint32_t, bool), uint32_t *elbi, uint32_t *lctl)
{
	if (!v->ordered || v->waits >= 40u || !should_stop || should_stop()) return false;
	v->waits++;
	pause_us(5000u, true);
	if (should_stop()) return false;
	*elbi = rd(dbi + VENICE_ELBI_SYS_STTS);
	*lctl = UINT32_MAX; /* no DBI sample without an observed ELBI link */
	if (*elbi == UINT32_MAX || !(*elbi & VENICE_ELBI_XMLH_LINK_UP)) return true;
	uint32_t active = rd(dbi + VENICE_DBI_LINK_CTRL_STATUS);
	v->dll_reads++;
	*lctl = active;
	if (active != UINT32_MAX && (active & VENICE_DBI_DLL_ACTIVE_BIT)) {
		*lctl = rd(dbi + VENICE_DBI_LINK_CTRL_STATUS);
		v->dll_reads++;
		v->dll_confirm++;
		if (*lctl == UINT32_MAX || !(*lctl & VENICE_DBI_DLL_ACTIVE_BIT)) v->dll_disagree++;
	}
	return true;
}

static inline vm_offset_t
venice_wifi_map_16k(uint64_t pa, vm_offset_t *page_va_out)
{
	uint64_t page_pa = pa & ~VENICE_TLMM_PAGE_MASK;
	vm_offset_t page_va = ml_io_map((vm_offset_t)page_pa, VENICE_TLMM_PAGE_SIZE);

	if (page_va_out != NULL) {
		*page_va_out = page_va;
	}
	return page_va != 0 ? page_va + (vm_offset_t)(pa - page_pa) : 0;
}

/* Bounded, quiesce-safe RPMh TCS0 sender (supports v2 and SM8950 v3 DRV layouts). */
static inline bool
venice_wifi_rpmh_send(vm_offset_t rsc_va, uint32_t tcs_offset, const uint32_t *addrs,
    const uint32_t *vals, unsigned count, bool allow_sleep)
{
	vm_offset_t tcs;
	uint32_t drv_id, irq_en;
	uint32_t o_wait, o_ctl, o_st, o_cmd_en, o_msgid, stride;
	bool done = false;

	if (rsc_va == 0 || addrs == NULL || vals == NULL || count == 0u || count > 16u) {
		return false;
	}
	drv_id = rd(rsc_va);
	if (drv_id == 0u || drv_id == 0xffffffffu || ((drv_id >> 16) & 0xffu) == 0u) {
		return false;
	}
	if (((drv_id >> 16) & 0xffu) >= 3u) {
		o_wait = 0x20u; o_ctl = 0x24u; o_st = 0x28u; o_cmd_en = 0x2cu; o_msgid = 0x34u; stride = 24u;
	} else {
		o_wait = 0x10u; o_ctl = 0x14u; o_st = 0x18u; o_cmd_en = 0x1cu; o_msgid = 0x30u; stride = 20u;
	}
	tcs = rsc_va + tcs_offset;
	if (allow_sleep) {
		hakios_rpmh_lock();
	}
	for (unsigned i = 0u; i < 200u && rd(tcs + o_st) == 0u; i++) {
		venice_wifi_wait_us(100u, allow_sleep);
	}
	if (rd(tcs + o_st) == 0u) {
		if (allow_sleep) {
			hakios_rpmh_unlock();
		}
		return false;
	}
	irq_en = rd(tcs + 0x00u);
	wr(tcs + o_ctl, rd(tcs + o_ctl) & ~(1u << 24));
	wr(tcs + o_ctl, rd(tcs + o_ctl) & ~(1u << 16));
	wr(tcs + 0x08u, 1u);
	for (unsigned i = 0u; i < count; i++) {
		wr(tcs + o_msgid + stride * i, 0x10108u);
		wr(tcs + o_msgid + stride * i + 4u, addrs[i]);
		wr(tcs + o_msgid + stride * i + 8u, vals[i]);
	}
	wr(tcs + o_wait, (uint32_t)((1ull << count) - 1u));
	wr(tcs + o_cmd_en, (uint32_t)((1ull << count) - 1u));
	wr(tcs + 0x00u, irq_en | 1u);
	wr(tcs + o_ctl, (1u << 16));
	wr(tcs + o_ctl, (1u << 16) | (1u << 24));
	for (unsigned i = 0u; i < 500u && !done; i++) {
		done = (rd(tcs + 0x04u) & 1u) != 0u;
		if (!done) {
			venice_wifi_wait_us(100u, allow_sleep);
		}
	}
	wr(tcs + o_ctl, rd(tcs + o_ctl) & ~(1u << 24));
	wr(tcs + o_ctl, rd(tcs + o_ctl) & ~(1u << 16));
	wr(tcs + o_cmd_en, 0u);
	wr(tcs + o_wait, 0u);
	wr(tcs + 0x08u, 1u);
	wr(tcs + 0x00u, irq_en);
	if (allow_sleep) {
		hakios_rpmh_unlock();
	}
	return done;
}

static inline void
venice_wifi_read_gcc_snapshot(vm_offset_t gcc_va, struct venice_wifi_gcc_snapshot *snap)
{
	snap->noc_vote0 = rd(gcc_va + VENICE_GCC_NOC_VOTE0);
	snap->noc_vote2 = rd(gcc_va + VENICE_GCC_NOC_VOTE2);
	snap->vote = rd(gcc_va + VENICE_GCC_PCIE0_VOTE);
	snap->collapse = rd(gcc_va + VENICE_GCC_PCIE0_COLLAPSE);
	snap->gdsc_pcie = rd(gcc_va + VENICE_GCC_PCIE0_GDSC);
	snap->gdsc_phy = rd(gcc_va + VENICE_GCC_PCIE0_PHY_GDSC);
	snap->bcr_pcie = rd(gcc_va + VENICE_GCC_PCIE0_BCR);
	snap->bcr_phy = rd(gcc_va + VENICE_GCC_PCIE0_PHY_BCR);
	snap->pipe_mux = rd(gcc_va + VENICE_GCC_PCIE0_PIPE_MUX);
	snap->gdsc_pcie_on = venice_wifi_reg_on(snap->gdsc_pcie, VENICE_GCC_GDSC_PWR_ON, VENICE_GCC_GDSC_PWR_ON);
	snap->gdsc_phy_on = venice_wifi_reg_on(snap->gdsc_phy, VENICE_GCC_GDSC_PWR_ON, VENICE_GCC_GDSC_PWR_ON);
	snap->noc_ahb_on = venice_wifi_reg_on(rd(gcc_va + VENICE_GCC_CFG_NOC_AHB_CBCR), VENICE_GCC_CLK_OFF, 0u);
	snap->noc_axi_on = venice_wifi_reg_on(rd(gcc_va + VENICE_GCC_AGGRE_NOC_AXI_CBCR), VENICE_GCC_CLK_OFF, 0u);
	snap->noc_sf_on = venice_wifi_reg_on(rd(gcc_va + VENICE_GCC_CNOC_SF_AXI_CBCR), VENICE_GCC_CLK_OFF, 0u);
	snap->clk_mask = 0u;
	for (unsigned i = 0; i < VC_CLK_COUNT; i++) {
		if (venice_wifi_reg_on(rd(gcc_va + venice_wifi_clk_offs[i]), VENICE_GCC_CLK_OFF, 0u)) {
			snap->clk_mask |= (1u << i);
		}
	}
}

static inline void
venice_wifi_probe_gcc_va(vm_offset_t gcc_va, struct venice_wifi_probe_report *rep)
{
	if (gcc_va == 0) {
		return;
	}
	rep->gcc_mapped = true;
	rep->gcc_vote = rd(gcc_va + VENICE_GCC_PCIE0_VOTE);
	rep->gcc_collapse = rd(gcc_va + VENICE_GCC_PCIE0_COLLAPSE);
	rep->gdsc_pcie = rd(gcc_va + VENICE_GCC_PCIE0_GDSC);
	rep->gdsc_phy = rd(gcc_va + VENICE_GCC_PCIE0_PHY_GDSC);
	rep->gdsc_pcie_on = venice_wifi_reg_on(rep->gdsc_pcie, VENICE_GCC_GDSC_PWR_ON, VENICE_GCC_GDSC_PWR_ON);
	rep->gdsc_phy_on = venice_wifi_reg_on(rep->gdsc_phy, VENICE_GCC_GDSC_PWR_ON, VENICE_GCC_GDSC_PWR_ON);
	for (unsigned i = 0; i < VC_CLK_COUNT; i++) {
		rep->cbcr[i] = rd(gcc_va + venice_wifi_clk_offs[i]);
		rep->clk_on[i] = venice_wifi_reg_on(rep->cbcr[i], VENICE_GCC_CLK_OFF, 0u);
		if (rep->clk_on[i]) {
			rep->clk_on_mask |= (1u << i);
		}
	}
}

static inline void
venice_wifi_probe_gcc(const struct hakios_board *board, struct venice_wifi_probe_report *rep)
{
	venice_wifi_probe_gcc_va(venice_wifi_map_gcc(board), rep);
}

static inline bool
venice_wifi_poll_mask(vm_offset_t reg_va, uint32_t mask, uint32_t expect, uint32_t timeout_us)
{
	uint64_t start = mach_absolute_time(), limit;

	if (venice_wifi_reg_on(rd(reg_va), mask, expect)) {
		return true;
	}
	nanoseconds_to_absolutetime((uint64_t)timeout_us * (uint64_t)NSEC_PER_USEC, &limit);
	do {
		spin_us(10u);
		if (venice_wifi_reg_on(rd(reg_va), mask, expect)) {
			return true;
		}
	} while (mach_absolute_time() - start < limit);
	return false;
}

static inline void
venice_wifi_probe_pcie_rc(struct venice_wifi_probe_report *rep)
{
	/* PARF requires PCIe0 GDSC PWR_ON + cfg_ahb + aux unhalted */
	if (rep->gdsc_pcie_on && rep->clk_on[VC_CFG_AHB] && rep->clk_on[VC_AUX]) {
		vm_offset_t parf_va = ml_io_map((vm_offset_t)VENICE_PCIE0_PARF_BASE, VENICE_PCIE0_PARF_SIZE);

		if (parf_va != 0) {
			rep->parf_mapped = true;
			rep->parf_ver = rd(parf_va + VENICE_PARF_VERSION);
			rep->parf_sys_ctrl = rd(parf_va + VENICE_PARF_SYS_CTRL);
			rep->parf_pm_stts = rd(parf_va + VENICE_PARF_PM_STTS);
			rep->parf_pm_stts_1 = rd(parf_va + VENICE_PARF_PM_STTS_1);
			rep->parf_phy_ctrl = rd(parf_va + VENICE_PARF_PHY_CTRL);
			rep->parf_ltssm = rd(parf_va + VENICE_PARF_LTSSM);
			rep->parf_ltssm_legacy = rd(parf_va + VENICE_PARF_LTSSM_LEGACY);
			rep->ltssm_state = ((rep->parf_ver != 0u && (rep->parf_ver >> 4) <= 0x146u) ?
			    rep->parf_ltssm_legacy : rep->parf_ltssm) & VENICE_LTSSM_MASK;
			rep->parf_dev_type = rd(parf_va + VENICE_PARF_DEVICE_TYPE);
			rep->parf_int_mask = rd(parf_va + VENICE_PARF_INT_ALL_MASK);
		}
	}

	/* QMP PHY requires phy GDSC PWR_ON + cfg_ahb + phy_aux unhalted; bit 6 == 0 means ready */
	if (rep->gdsc_phy_on && rep->clk_on[VC_CFG_AHB] && rep->clk_on[VC_PHY_AUX]) {
		vm_offset_t phy_page_va = ml_io_map((vm_offset_t)VENICE_PCIE0_PHY_PAGE_BASE, VENICE_PCIE0_PHY_PAGE_SIZE);

		if (phy_page_va != 0) {
			vm_offset_t phy_va = phy_page_va + VENICE_PCIE0_PHY_OFFSET;

			rep->phy_mapped = true;
			rep->phy_start_ctrl = rd(phy_va + VENICE_PHY_START_CTRL_OFF);
			rep->phy_status = rd(phy_va + VENICE_PHY_STATUS_OFF);
			rep->phy_pwr_down = rd(phy_va + VENICE_PHY_PWR_DOWN_OFF);
			rep->phy_pcs_misc = rd(phy_va + VENICE_PHY_PCS_MISC_OFF);
			rep->phy_ready = venice_wifi_reg_on(rep->phy_status, VENICE_PHY_STATUS_READY_BIT, 0u);
		}
	}

	/* dm_core/DBI & ELBI strictly require all RC clocks, PHY ready, and LTSSM in L0/L0s */
	if (!rep->gdsc_pcie_on || !rep->clk_on[VC_CFG_AHB] || !rep->clk_on[VC_AUX] ||
	    !rep->clk_on[VC_MSTR_AXI] || !rep->clk_on[VC_SLV_AXI] || !rep->clk_on[VC_PIPE]) {
		rep->dbi_skip_reason = "clk_off";
		return;
	}
	if (!rep->phy_ready) {
		rep->dbi_skip_reason = "phy_off";
		return;
	}
	if (!rep->parf_mapped || !venice_wifi_ltssm_is_l0(rep->ltssm_state)) {
		rep->dbi_skip_reason = "link_down";
		return;
	}

	{
		vm_offset_t dbi_va = ml_io_map((vm_offset_t)VENICE_PCIE0_DBI_BASE, VENICE_PCIE0_DBI_SIZE);

		if (dbi_va != 0) {
			rep->dbi_mapped = true;
			rep->dbi_skip_reason = "ok";
			rep->elbi_sys_stts = rd(dbi_va + VENICE_ELBI_SYS_STTS);
			rep->elbi_ltssm = (rep->elbi_sys_stts >> 12) & VENICE_LTSSM_MASK;
			rep->dbi_dev_id = rd(dbi_va + VENICE_DBI_VENDOR_DEVICE);
			rep->dbi_link_cap = rd(dbi_va + VENICE_DBI_LINK_CAP);
			rep->dbi_link_ctrl_stts = rd(dbi_va + VENICE_DBI_LINK_CTRL_STATUS);
			rep->dll_active = venice_wifi_reg_on(rep->dbi_link_ctrl_stts,
			    VENICE_DBI_DLL_ACTIVE_BIT, VENICE_DBI_DLL_ACTIVE_BIT);
			rep->link_speed = (rep->dbi_link_ctrl_stts >> 16) & 0xfu;
			rep->link_width = (rep->dbi_link_ctrl_stts >> 20) & 0x3fu;
		} else {
			rep->dbi_skip_reason = "map_fail";
		}
	}
}

static inline void
venice_wifi_teardown_gcc(struct venice_wifi_power_saved *saved)
{
	vm_offset_t gcc_va;

	if (saved == NULL || !saved->active || saved->gcc_va == 0) {
		return;
	}
	gcc_va = saved->gcc_va;

	/* 1. Disable pipe / pipe_div2 votes first before core clocks */
	wr(gcc_va + VENICE_GCC_PCIE0_VOTE,
	    (rd(gcc_va + VENICE_GCC_PCIE0_VOTE) & ~VENICE_GCC_PCIE0_PIPE_VOTE_MASK) |
	    (saved->orig_vote & VENICE_GCC_PCIE0_PIPE_VOTE_MASK));
	spin_us(10u);

	/* 2. Restore PCIe0 clock vote register to exact original PCIe0 vote bits */
	wr(gcc_va + VENICE_GCC_PCIE0_VOTE,
	    (rd(gcc_va + VENICE_GCC_PCIE0_VOTE) & ~VENICE_GCC_PCIE0_ALL_VOTE_MASK) |
	    (saved->orig_vote & VENICE_GCC_PCIE0_ALL_VOTE_MASK));
	spin_us(10u);

	/* 3. Reverse-collapse PHY GDSC first, then PCIe0 controller GDSC */
	wr(gcc_va + VENICE_GCC_PCIE0_COLLAPSE,
	    (rd(gcc_va + VENICE_GCC_PCIE0_COLLAPSE) & ~VENICE_GCC_PCIE0_PHY_COL_BIT) |
	    (saved->orig_collapse & VENICE_GCC_PCIE0_PHY_COL_BIT));
	if ((saved->orig_collapse & VENICE_GCC_PCIE0_PHY_COL_BIT) != 0u) {
		(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PHY_GDSC, VENICE_GCC_GDSC_PWR_ON, 0u, 1000u);
	}
	wr(gcc_va + VENICE_GCC_PCIE0_COLLAPSE,
	    (rd(gcc_va + VENICE_GCC_PCIE0_COLLAPSE) & ~VENICE_GCC_PCIE0_GDSC_COL_BIT) |
	    (saved->orig_collapse & VENICE_GCC_PCIE0_GDSC_COL_BIT));
	if ((saved->orig_collapse & VENICE_GCC_PCIE0_GDSC_COL_BIT) != 0u) {
		(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_GDSC, VENICE_GCC_GDSC_PWR_ON, 0u, 1000u);
	}

	/* 4. Restore NOC vote bits touched for PCIe0 */
	wr(gcc_va + VENICE_GCC_NOC_VOTE2,
	    (rd(gcc_va + VENICE_GCC_NOC_VOTE2) & ~VENICE_GCC_NOC_VOTE2_MASK) |
	    (saved->orig_noc_vote2 & VENICE_GCC_NOC_VOTE2_MASK));
	wr(gcc_va + VENICE_GCC_NOC_VOTE0,
	    (rd(gcc_va + VENICE_GCC_NOC_VOTE0) & ~VENICE_GCC_NOC_VOTE0_MASK) |
	    (saved->orig_noc_vote0 & VENICE_GCC_NOC_VOTE0_MASK));
	spin_us(10u);

	saved->active = false;
	saved->did_teardown = true;
}

static inline void
venice_wifi_probe_pcie0_power(const struct hakios_board *board, struct venice_wifi_power_saved *saved,
    struct venice_wifi_bringup_report *rep)
{
	vm_offset_t gcc_va = venice_wifi_map_gcc(board);

	venice_wifi_zero(rep, sizeof(*rep));
	if (gcc_va == 0) {
		rep->teardown_status = "gcc_map_fail";
		return;
	}
	rep->gcc_mapped = true;

	/* Step 0: snapshot initial GCC & NOC state */
	venice_wifi_read_gcc_snapshot(gcc_va, &rep->pre);
	saved->gcc_va = gcc_va;
	saved->orig_noc_vote0 = rep->pre.noc_vote0;
	saved->orig_noc_vote2 = rep->pre.noc_vote2;
	saved->orig_vote = rep->pre.vote;
	saved->orig_collapse = rep->pre.collapse;
	saved->did_teardown = false;
	saved->active = true;

	/* Step 1: enable PCIe NOC votes and uncollapse controller + PHY GDSCs */
	wr(gcc_va + VENICE_GCC_NOC_VOTE0, saved->orig_noc_vote0 | VENICE_GCC_NOC_VOTE0_MASK);
	wr(gcc_va + VENICE_GCC_NOC_VOTE2, saved->orig_noc_vote2 | VENICE_GCC_NOC_VOTE2_MASK);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_CFG_NOC_AHB_CBCR, VENICE_GCC_CLK_OFF, 0u, 500u);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_AGGRE_NOC_AXI_CBCR, VENICE_GCC_CLK_OFF, 0u, 500u);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_CNOC_SF_AXI_CBCR, VENICE_GCC_CLK_OFF, 0u, 500u);

	wr(gcc_va + VENICE_GCC_PCIE0_COLLAPSE, saved->orig_collapse & ~VENICE_GCC_PCIE0_GDSC_COL_BIT);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_GDSC, VENICE_GCC_GDSC_PWR_ON, VENICE_GCC_GDSC_PWR_ON, 2000u);
	wr(gcc_va + VENICE_GCC_PCIE0_COLLAPSE,
	    rd(gcc_va + VENICE_GCC_PCIE0_COLLAPSE) & ~VENICE_GCC_PCIE0_BOTH_COL_MASK);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PHY_GDSC, VENICE_GCC_GDSC_PWR_ON, VENICE_GCC_GDSC_PWR_ON, 2000u);

	/* Step 2: vote PCIe0 core/aux/axi clocks [5:0] and poll CBCRs */
	wr(gcc_va + VENICE_GCC_PCIE0_VOTE, saved->orig_vote | VENICE_GCC_PCIE0_CORE_VOTE_MASK);
	for (unsigned i = 0; i <= VC_PHY_AUX; i++) {
		(void)venice_wifi_poll_mask(gcc_va + venice_wifi_clk_offs[i], VENICE_GCC_CLK_OFF, 0u, 1000u);
	}
	venice_wifi_read_gcc_snapshot(gcc_va, &rep->step_core);

	/* Step 3: briefly vote pipe/pipe_div2 if core+cfg+aux are up, then snapshot gated RC state */
	if (rep->step_core.gdsc_pcie_on &&
	    (rep->step_core.clk_mask & (1u << VC_CFG_AHB)) != 0u &&
	    (rep->step_core.clk_mask & (1u << VC_AUX)) != 0u) {
		wr(gcc_va + VENICE_GCC_PCIE0_VOTE,
		    rd(gcc_va + VENICE_GCC_PCIE0_VOTE) | VENICE_GCC_PCIE0_PIPE_VOTE_MASK);
		(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PIPE_DIV2_CBCR, VENICE_GCC_CLK_OFF, 0u, 250u);
		(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PIPE_CBCR, VENICE_GCC_CLK_OFF, 0u, 250u);
	}
	venice_wifi_probe_gcc_va(gcc_va, &rep->rc);
	rep->pipe_clk_mask = rep->rc.clk_on_mask;
	venice_wifi_probe_pcie_rc(&rep->rc);

	/* Step 4: clean reverse-teardown back to original boot state */
	venice_wifi_teardown_gcc(saved);
	venice_wifi_read_gcc_snapshot(gcc_va, &rep->post);
	if ((rep->post.vote & VENICE_GCC_PCIE0_ALL_VOTE_MASK) == (saved->orig_vote & VENICE_GCC_PCIE0_ALL_VOTE_MASK) &&
	    (rep->post.collapse & VENICE_GCC_PCIE0_BOTH_COL_MASK) == (saved->orig_collapse & VENICE_GCC_PCIE0_BOTH_COL_MASK) &&
	    (rep->post.noc_vote0 & VENICE_GCC_NOC_VOTE0_MASK) == (saved->orig_noc_vote0 & VENICE_GCC_NOC_VOTE0_MASK) &&
	    (rep->post.noc_vote2 & VENICE_GCC_NOC_VOTE2_MASK) == (saved->orig_noc_vote2 & VENICE_GCC_NOC_VOTE2_MASK) &&
	    rep->post.gdsc_pcie_on == rep->pre.gdsc_pcie_on &&
	    rep->post.gdsc_phy_on == rep->pre.gdsc_phy_on) {
		rep->teardown_status = "restored";
	} else {
		rep->teardown_status = "mismatch";
	}
}

static inline void
venice_wifi_probe_tlmm(const struct hakios_board *board, struct venice_wifi_probe_report *rep)
{
	uint64_t tlmm_pa = board->pins.tlmm != 0 ? (uint64_t)board->pins.tlmm : VENICE_WIFI_TLMM_BASE;

	for (unsigned i = 0; i < VP_PIN_COUNT; i++) {
		uint64_t pin_pa = tlmm_pa + (uint64_t)venice_wifi_pin_nums[i] * 0x1000ULL;
		uint64_t page_pa = pin_pa & ~VENICE_TLMM_PAGE_MASK;
		vm_offset_t va = ml_io_map((vm_offset_t)page_pa, VENICE_TLMM_PAGE_SIZE);

		rep->pins[i].pin = venice_wifi_pin_nums[i];
		if (va != 0) {
			vm_offset_t reg_va = va + (vm_offset_t)(pin_pa - page_pa);

			rep->pins[i].cfg = rd(reg_va);
			rep->pins[i].in = rd(reg_va + 4u) & 1u;
		}
	}
}

static inline void
venice_wifi_probe_cmd_db(const struct hakios_board *board, struct venice_wifi_probe_report *rep)
{
	uint64_t cdb_pa = board->rpmh.cmd_db != 0 ? (uint64_t)board->rpmh.cmd_db : VENICE_WIFI_CMD_DB_BASE;
	uint32_t cdb_sz = board->rpmh.cmd_db_size != 0 ? board->rpmh.cmd_db_size : VENICE_WIFI_CMD_DB_SIZE;
	const struct cmd_db_header *cdb =
	    (const struct cmd_db_header *)ml_io_map_unmappable((vm_offset_t)cdb_pa, cdb_sz, VM_WIMG_WCOMB);

	rep->cdb_ok = hakios_cmd_db_valid(cdb);
	for (unsigned i = 0; i < 8u; i++) {
		rep->rails[i].name = venice_wifi_rail_names[i];
		if (!rep->cdb_ok) {
			continue;
		}
		unsigned slave = 0u, aux_len = 0u;
		const struct cmd_db_entry *ent =
		    hakios_cmd_db_find(cdb, cdb_sz, venice_wifi_rail_names[i], CMD_DB_ANY, &slave);

		if (ent != NULL && ent->address != 0u) {
			const uint8_t *data = hakios_cmd_db_data(cdb, cdb_sz, slave, ent, &aux_len);

			rep->rails[i].addr = ent->address;
			rep->rails[i].aux_len = (uint16_t)(aux_len > 0xffffu ? 0xffffu : aux_len);
			if (data != NULL && aux_len >= 2u) {
				rep->rails[i].aux_w0 = (uint16_t)((uint32_t)data[0] | ((uint32_t)data[1] << 8));
			}
			rep->cdb_hits++;
		}
	}
}

static inline void
venice_wifi_probe_smmu(const struct hakios_board *board, struct venice_wifi_probe_report *rep)
{
	uint64_t smmu_pa = board->smmu.apps != 0 ? (uint64_t)board->smmu.apps : VENICE_WIFI_SMMU_BASE;
	vm_offset_t smmu_va = ml_io_map((vm_offset_t)smmu_pa, VENICE_WIFI_SMMU_SIZE);

	for (unsigned k = 0; k < VS_SID_COUNT; k++) {
		rep->sids[k].sid = venice_wifi_sid_list[k];
	}
	if (smmu_va == 0) {
		return;
	}
	rep->smmu_scr0 = rd(smmu_va + SMMU_SCR0);
	rep->smmu_idr0 = rd(smmu_va + SMMU_IDR0);
	if (rep->smmu_scr0 == 0xffffffffu || rep->smmu_idr0 == 0xffffffffu) {
		return;
	}
	rep->smmu_mapped = true;
	rep->smmu_nsmrg = rep->smmu_idr0 & 0xffu;
	if (rep->smmu_nsmrg > VENICE_WIFI_SMMU_MAX_SMRS) {
		rep->smmu_nsmrg = VENICE_WIFI_SMMU_MAX_SMRS;
	}
	for (uint32_t i = 0u; i < rep->smmu_nsmrg; i++) {
		uint32_t smr = rd(smmu_va + (uint32_t)SMMU_SMR(i));

		if ((smr & (1u << 31)) == 0u) {
			continue;
		}
		rep->smmu_valid_smrs++;
		uint32_t id = smr & 0x7fffu;
		uint32_t mask = (smr >> 16) & 0x7fffu;

		for (unsigned k = 0; k < VS_SID_COUNT; k++) {
			uint32_t target = rep->sids[k].sid;

			if ((target & ~mask) == (id & ~mask)) {
				if (!rep->sids[k].mapped || mask == 0u) {
					rep->sids[k].mapped = true;
					rep->sids[k].smr_idx = i;
					rep->sids[k].smr = smr;
					rep->sids[k].s2cr = rd(smmu_va + (uint32_t)SMMU_S2CR(i));
				}
			}
		}
	}
}

static inline bool
venice_wifi_spmi_read1(const struct hakios_spmi *spmi_arb, vm_offset_t obs, uint8_t reg, uint8_t *out, bool lock_bus)
{
	const char *err;

	if (lock_bus) {
		hakios_spmi_lock();
	}
	err = hakios_spmi_read_arb(spmi_arb, obs, reg, out, 1u);
	if (lock_bus) {
		hakios_spmi_unlock();
	}
	return err == NULL;
}

static inline bool
venice_wifi_spmi_write1(const struct hakios_spmi *spmi_arb, vm_offset_t wr_va, uint8_t reg, uint8_t val, bool lock_bus)
{
	const char *err;

	if (wr_va == 0) {
		return false;
	}
	if (lock_bus) {
		hakios_spmi_lock();
	}
	err = hakios_spmi_write_arb(spmi_arb, wr_va, reg, val);
	if (lock_bus) {
		hakios_spmi_unlock();
	}
	return err == NULL;
}

static inline uint8_t
venice_wifi_spmi_rc_code(const char *err)
{
	if (err == NULL) {
		return VENICE_P180_SPMI_RC_OK;
	}
	if (strcmp(err, SPMI_SAYS_DENIED) == 0) {
		return VENICE_P180_SPMI_RC_DENIED;
	}
	if (strcmp(err, SPMI_SAYS_FAILED) == 0) {
		return VENICE_P180_SPMI_RC_FAILED;
	}
	if (strcmp(err, SPMI_SAYS_DROPPED) == 0) {
		return VENICE_P180_SPMI_RC_DROPPED;
	}
	if (strcmp(err, SPMI_SAYS_NO_ANSWER) == 0) {
		return VENICE_P180_SPMI_RC_TIMEOUT;
	}
	if (strcmp(err, SPMI_SAYS_NOT_ONE) == 0) {
		return VENICE_P180_SPMI_RC_NOT_ONE;
	}
	return VENICE_P180_SPMI_RC_OTHER;
}

static inline uint8_t
venice_wifi_spmi_write1_rc(const struct hakios_spmi *spmi_arb, vm_offset_t wr_va,
    uint8_t reg, uint8_t val, bool lock_bus)
{
	const char *err;

	if (wr_va == 0) {
		return VENICE_P180_SPMI_RC_OTHER;
	}
	if (lock_bus) {
		hakios_spmi_lock();
	}
	err = hakios_spmi_write_arb(spmi_arb, wr_va, reg, val);
	if (lock_bus) {
		hakios_spmi_unlock();
	}
	return venice_wifi_spmi_rc_code(err);
}

static inline bool
venice_wifi_spmi_read_bten6(const struct hakios_spmi *spmi_arb, vm_offset_t obs,
    struct venice_p180_bten_regs *out, bool lock_bus)
{
	if (out == NULL) {
		return false;
	}
	out->ok = false;
	out->r08 = 0u;
	out->r40 = 0u;
	out->r41 = 0u;
	out->r42 = 0u;
	out->r44 = 0u;
	out->r46 = 0u;
	if (spmi_arb == NULL || obs == 0) {
		return false;
	}
	bool ok =
	    venice_wifi_spmi_read1(spmi_arb, obs, 0x08u, &out->r08, lock_bus) &&
	    venice_wifi_spmi_read1(spmi_arb, obs, 0x40u, &out->r40, lock_bus) &&
	    venice_wifi_spmi_read1(spmi_arb, obs, 0x41u, &out->r41, lock_bus) &&
	    venice_wifi_spmi_read1(spmi_arb, obs, 0x42u, &out->r42, lock_bus) &&
	    venice_wifi_spmi_read1(spmi_arb, obs, 0x44u, &out->r44, lock_bus) &&
	    venice_wifi_spmi_read1(spmi_arb, obs, 0x46u, &out->r46, lock_bus);
	out->ok = ok;
	return ok;
}

static inline void
venice_wifi_lookup_cmd_db_addrs(const struct cmd_db_header *cdb, uint32_t cdb_sz,
    const char *const *names, unsigned count, uint32_t *addrs_out)
{
	if (!hakios_cmd_db_valid(cdb)) {
		return;
	}
	for (unsigned i = 0u; i < count; i++) {
		unsigned slave = 0u;
		const struct cmd_db_entry *ent =
		    hakios_cmd_db_find(cdb, cdb_sz, names[i], CMD_DB_ANY, &slave);

		if (ent != NULL && ent->address != 0u) {
			addrs_out[i] = ent->address;
		}
	}
}

static inline void
venice_wifi_rfclk_ro_capture(const struct cmd_db_header *cdb, uint32_t cdb_sz,
    vm_offset_t rsc_va, uint32_t tcs_off, const struct venice_wifi_link_saved *saved,
    bool c1a_ack, struct venice_wifi_rfclk_ro *out)
{
	if (!out) {
		return;
	}
	memset(out, 0, sizeof(*out));
	out->cdb_ok = hakios_cmd_db_valid(cdb);
	out->l3k_mv = venice_wifi_rail_mv[6];
	out->tcs_off = tcs_off;
	if (saved != NULL) {
		out->c1a_addr = saved->rf_clk_addr;
		out->c1a_voted = saved->rf_clk_voted;
		out->l3k_addr = saved->vrm_addrs[6];
		out->wcal_addr = saved->vrm_addrs[7];
		out->wcal_voted = (saved->vrm_voted_mask & (1u << 7)) != 0u;
	}
	out->c1a_ack = c1a_ack;
	if (out->cdb_ok) {
		unsigned slave = 0u, aux_len = 0u;
		const struct cmd_db_entry *ent =
		    hakios_cmd_db_find(cdb, cdb_sz, VENICE_WIFI_RF_CLK_NAME, CMD_DB_ANY, &slave);
		if (ent != NULL) {
			const uint8_t *d = hakios_cmd_db_data(cdb, cdb_sz, slave, ent, &aux_len);
			out->c1a_slave = (uint16_t)cdb->slave[slave].id;
			out->c1a_addr = ent->address;
			out->c1a_aux_len = (uint16_t)(aux_len > 0xffffu ? 0xffffu : aux_len);
			if (d != NULL && aux_len >= 2u) {
				out->c1a_aux_w0 = (uint16_t)((uint32_t)d[0] | ((uint32_t)d[1] << 8));
			}
		}
		slave = 0u;
		ent = hakios_cmd_db_find(cdb, cdb_sz, venice_wifi_rail_names[6], CMD_DB_ANY, &slave);
		if (ent != NULL) {
			out->l3k_slave = (uint16_t)cdb->slave[slave].id;
			out->l3k_addr = ent->address;
		}
	}
	if (rsc_va != 0) {
		vm_offset_t tcs = rsc_va + tcs_off;
		uint32_t id = rd(rsc_va);
		bool v3 = (((id >> 16) & 0xffu) >= 3u);
		out->rsc_mapped = true;
		out->rsc_drv_id = id;
		out->tcs_irq_status = rd(tcs + 0x04u);
		out->tcs_control = rd(tcs + (v3 ? 0x24u : 0x14u));
		out->tcs_status = rd(tcs + (v3 ? 0x28u : 0x18u));
		out->tcs_cmd_enable = rd(tcs + (v3 ? 0x2cu : 0x1cu));
	}
}

static inline void
venice_wifi_vrm_power(const struct hakios_board *board, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep)
{
	static const char *const bcm_names[VENICE_WIFI_BCM_COUNT] = { "CN0", "SN3" };
	static const char *const rf_clk_name = VENICE_WIFI_RF_CLK_NAME;
	static const char *const l6k_name = "L6K_E1";
	uint64_t cdb_pa = board != NULL && board->rpmh.cmd_db != 0 ? (uint64_t)board->rpmh.cmd_db : VENICE_WIFI_CMD_DB_BASE;
	uint32_t cdb_sz = board != NULL && board->rpmh.cmd_db_size != 0 ? board->rpmh.cmd_db_size : VENICE_WIFI_CMD_DB_SIZE;
	const struct cmd_db_header *cdb =
	    (const struct cmd_db_header *)ml_io_map_unmappable((vm_offset_t)cdb_pa, cdb_sz, VM_WIMG_WCOMB);
	uint64_t rsc_pa = board != NULL && board->rpmh.rsc != 0 ? (uint64_t)board->rpmh.rsc : VENICE_APPS_RSC_DRV2_BASE;
	bool cdb_ok = hakios_cmd_db_valid(cdb);
	uint32_t vrm_cfg = saved->vrm_cfg;

	venice_wifi_lookup_cmd_db_addrs(cdb, cdb_sz, venice_wifi_rail_names, 8u, saved->vrm_addrs);
	venice_wifi_lookup_cmd_db_addrs(cdb, cdb_sz, bcm_names, VENICE_WIFI_BCM_COUNT, saved->bcm_addrs);
	venice_wifi_lookup_cmd_db_addrs(cdb, cdb_sz, &rf_clk_name, 1u, &saved->rf_clk_addr);
	if ((vrm_cfg & 8u) != 0u) {
		venice_wifi_lookup_cmd_db_addrs(cdb, cdb_sz, &l6k_name, 1u, &saved->vrm_l6k_addr);
	}
	rep->bcm_cn0_addr = saved->bcm_addrs[VENICE_WIFI_BCM_CN0];
	rep->bcm_sn3_addr = saved->bcm_addrs[VENICE_WIFI_BCM_SN3];
	rep->rf_clk_addr = saved->rf_clk_addr;
	saved->tcs_offset = board != NULL && board->rpmh.tcs_offset != 0 ? board->rpmh.tcs_offset : VENICE_APPS_RSC_TCS_OFFSET;
	saved->cbc_rsc_match = rsc_pa == VENICE_APPS_RSC_DRV2_BASE;
	saved->rsc_va = ml_io_map((vm_offset_t)rsc_pa, VENICE_APPS_RSC_SIZE);
	if (!cdb_ok || saved->rsc_va == 0) {
		return;
	}
	rep->vrm_ok = true;
	for (unsigned i = 0u; i < VENICE_WIFI_BCM_COUNT; i++) {
		uint32_t addr = saved->bcm_addrs[i];
		uint32_t val = VENICE_RPMH_BCM_VOTE_ACTIVE;

		if (addr == 0u) {
			continue;
		}
		if (!venice_wifi_rpmh_send(saved->rsc_va, saved->tcs_offset, &addr, &val, 1u, true)) {
			rep->vrm_ok = false;
			break;
		}
		saved->bcm_voted_mask |= (1u << i);
	}
	for (unsigned slot = 0u; slot < 8u && rep->vrm_ok; slot++) {
		unsigned idx = venice_wifi_rail_order[slot];
		uint32_t addr = saved->vrm_addrs[idx];
		uint32_t a[3], v[3];
		unsigned cnt;

		if (addr == 0u) {
			continue;
		}
		if (idx == 0u && (vrm_cfg & 0x20u) == 0u) {
			/*
			 * SM8950 cnss-fig (device_id 0x1111) skips HLOS VRM voting for
			 * vdd-wlan-cx (S3C_E0) and drives S3C0 exclusively via wlan_pdc QMP.
			 * Opt-in wifi_vrm_cfg bit 5 (0x20) enables an HLOS S3C_E0 vote.
			 */
			continue;
		}
		if (idx == 7u) {
			/*
			 * Stock cnss2.ko NEVER puts wcal-pbs (vrm.wcal) in cnss_vreg_list;
			 * it is pulsed only inside cnss_xo_trim_perform() on WLFW_XO_TRIM_IND.
			 * wifi_vrm_cfg bit 0 skips holding vrm.wcal ON across boot/mission.
			 */
			if ((vrm_cfg & 1u) != 0u) {
				continue;
			}
			a[0] = addr + 4u; v[0] = 1u;
			cnt = 1u;
		} else {
			a[0] = addr; v[0] = venice_wifi_rail_mv[idx];
			a[1] = addr + 4u; v[1] = 1u;
			a[2] = addr + 8u; v[2] = 7u;
			/* L3K_E1 (vdd-wlan-ant-share) has 25 uA LPM DTS load; bit 2 skips mode=7. */
			if (idx == 6u && (vrm_cfg & 4u) != 0u) {
				cnt = 2u;
			} else {
				cnt = venice_wifi_rail_names[idx][0] == 'L' ? 3u : 2u;
			}
		}
		saved->vrm_voted_mask |= (1u << idx);
		if (!venice_wifi_rpmh_send(saved->rsc_va, saved->tcs_offset, a, v, cnt, true)) {
			rep->vrm_ok = false;
			break;
		}
		/* Match cnss-fig DT regulator ramp delays: L2D_E0 & L4G_E0 30ms, L3K_E1 25us */
		if (idx == 4u || idx == 5u) {
			venice_wifi_wait_us(30000u, true);
		} else if (idx == 6u) {
			venice_wifi_wait_us(25u, true);
		}
	}
	/* Optional diagnostic (wifi_vrm_cfg bit 3): vote bt_fig shared antenna LDO L6K_E1 to 1800 mV.
	 * Bit 4 (0x10) additionally votes RPMh mode=7 (NPM/HPM) instead of leaving DTS init-mode=4 (LPM). */
	if (rep->vrm_ok && (vrm_cfg & 8u) != 0u && saved->vrm_l6k_addr != 0u) {
		uint32_t a[3] = { saved->vrm_l6k_addr, saved->vrm_l6k_addr + 4u, saved->vrm_l6k_addr + 8u };
		uint32_t v[3] = { 1800u, 1u, 7u };
		unsigned lcnt = (vrm_cfg & 0x10u) != 0u ? 3u : 2u;
		if (venice_wifi_rpmh_send(saved->rsc_va, saved->tcs_offset, a, v, lcnt, true)) {
			saved->vrm_l6k_voted = true;
		} else {
			rep->vrm_ok = false;
		}
	}
	if (rep->vrm_ok && saved->rf_clk_addr != 0u) {
		uint32_t rf_addr = saved->rf_clk_addr + 4u;
		uint32_t rf_val = 1u;

		if (venice_wifi_rpmh_send(saved->rsc_va, saved->tcs_offset, &rf_addr, &rf_val, 1u, true)) {
			saved->rf_clk_voted = true;
			rep->rf_clk_ok = true;
		} else {
			rep->vrm_ok = false;
		}
	}
	venice_wifi_rfclk_ro_capture(cdb, cdb_sz, saved->rsc_va, saved->tcs_offset,
	    saved, rep->rf_clk_ok, &rep->rfclk_ro);
	saved->vrm_ok = rep->vrm_ok;
	rep->vrm_voted_mask = saved->vrm_voted_mask;
	rep->bcm_voted_mask = saved->bcm_voted_mask;
	if ((saved->vrm_voted_mask != 0u || saved->bcm_voted_mask != 0u || saved->rf_clk_voted) && rep->vrm_ok) {
		venice_wifi_wait_us(5000u, true);
	}
}

/* Match stock cnss2.ko:cnss_vreg_unvote_type(0) (0x2a264..0x2a568, called post-FW_INIT_DONE):
 * clear HLOS voltage/mode floors (addr+0=0, addr+8=0) while keeping enable (addr+4=1) on
 * wlan_pdc-managed rails (S4C_E0, S7G_E0, S1J_E1, L3K_E1) so WCN PDC drives dynamic corners. */
static inline bool
venice_wifi_vrm_post_init_unvote(struct venice_wifi_link_saved *saved, bool allow_sleep)
{
	static const unsigned pdc_rails[4] = { 1u, 2u, 3u, 6u };
	if (!saved || saved->rsc_va == 0 || saved->vrm_post_unvoted) {
		return false;
	}
	bool all_ok = true;
	for (unsigned i = 0u; i < 4u; i++) {
		unsigned idx = pdc_rails[i];
		uint32_t addr = saved->vrm_addrs[idx];
		uint32_t a[2], v[2];
		unsigned cnt = 1u;

		if ((saved->vrm_voted_mask & (1u << idx)) == 0u || addr == 0u) {
			continue;
		}
		a[0] = addr;
		v[0] = 0u;
		if (venice_wifi_rail_names[idx][0] == 'L') {
			a[1] = addr + 8u;
			v[1] = (idx == 6u) ? venice_p171_l3k_post_unvote_mode(saved->p171_flags) : 0u;
			cnt = 2u;
		}
		if (!venice_wifi_rpmh_send(saved->rsc_va, saved->tcs_offset, a, v, cnt, allow_sleep)) {
			all_ok = false;
		} else if (idx == 6u && cnt == 2u && v[1] == VENICE_P171_L3K_MODE_NPM) {
			saved->p171_l3k_npm = true;
		}
	}
	if (all_ok) {
		saved->vrm_post_unvoted = true;
	}
	return all_ok;
}

static inline bool
venice_timed_release(struct venice_cbc_clock *clock, unsigned key, vm_offset_t driver_va,
    uint32_t offset, const uint32_t *addresses, const uint32_t *values,
    unsigned count, bool allow_sleep)
{
	if (!clock || !allow_sleep || key >= 10u)
		return venice_wifi_rpmh_send(driver_va, offset, addresses, values, count, allow_sleep);
	clock->begin[key] = now_us();
	bool ok = venice_wifi_rpmh_send(driver_va, offset, addresses, values, count, allow_sleep);
	clock->end[key] = now_us();
	clock->observed |= 1u << key;
	if (ok) {
		clock->ok |= 1u << key;
		if (count > 1u) clock->full_ok |= 1u << key;
	}
	return ok;
}

static inline bool
venice_wifi_p173_drain_held(struct venice_p173_held *h, struct venice_cbc_clock *clock, bool allow_sleep)
{
	if (!h || !h->active) {
		return true;
	}
	bool all_ok = true;
	vm_offset_t rsc_va = (vm_offset_t)h->rsc_va;
	if (rsc_va == 0) {
		h->active = false;
		return false;
	}
	if ((h->held_mask & VENICE_P173_KEEP_C1A) != 0u && h->rf_clk_addr != 0u) {
		uint32_t rf_addr = h->rf_clk_addr + 4u;
		uint32_t rf_val = 0u;
		if (!venice_timed_release(clock, 0u, rsc_va, h->tcs_offset, &rf_addr, &rf_val, 1u, allow_sleep)) {
			all_ok = false;
		}
	}
	if ((h->held_mask & VENICE_P173_KEEP_L6K) != 0u && h->vrm_l6k_addr != 0u) {
		uint32_t a[3] = { h->vrm_l6k_addr + 4u, h->vrm_l6k_addr, h->vrm_l6k_addr + 8u };
		uint32_t v[3] = { 0u, 0u, 0u };
		if (!venice_timed_release(clock, 1u, rsc_va, h->tcs_offset, a, v, 3u, allow_sleep)) {
			all_ok = false;
		}
	}
	for (unsigned slot = 8u; slot > 0u; slot--) {
		unsigned idx = venice_wifi_rail_order[slot - 1u];
		if (idx < 1u || idx > 5u) {
			continue;
		}
		uint32_t addr = h->vrm_addrs[idx];
		if ((h->vrm_mask & (1u << idx)) == 0u || addr == 0u) {
			continue;
		}
		uint32_t a[3] = { addr + 4u, addr, addr + 8u };
		uint32_t v[3] = { 0u, 0u, 0u };
		unsigned cnt = venice_wifi_rail_names[idx][0] == 'L' ? 3u : 2u;
		static const uint8_t keys[] = { 7u, 3u, 2u, 4u, 6u, 5u, 8u, 9u };
		if (!venice_timed_release(clock, keys[idx], rsc_va, h->tcs_offset, a, v, cnt, allow_sleep)) {
			all_ok = false;
		}
	}
	h->active = false;
	return all_ok;
}

static inline void
venice_wifi_vrm_unvote(struct venice_wifi_link_saved *saved, bool allow_sleep)
{
	/* Merge any shared rails retained during non-handoff (!keep) p=1 so p=2
	 * (including early failure before vrm_power completes) always unvotes them. */
	if (saved->p173_held && saved->p173_held->active && !saved->p173_did_hold) {
		struct venice_p173_held *h = saved->p173_held;
		bool tcs_compat = (saved->tcs_offset == 0u || h->tcs_offset == 0u ||
		    saved->tcs_offset == h->tcs_offset);
		if (tcs_compat) {
			if (saved->rsc_va == 0 && h->rsc_va != 0u) {
				saved->rsc_va = (vm_offset_t)h->rsc_va;
			}
			if (saved->tcs_offset == 0u && h->tcs_offset != 0u) {
				saved->tcs_offset = h->tcs_offset;
			}
			if (saved->rsc_va != 0) {
				if (!saved->rf_clk_voted && (h->held_mask & VENICE_P173_KEEP_C1A) != 0u &&
				    h->rf_clk_addr != 0u) {
					if (saved->rf_clk_addr == 0u) saved->rf_clk_addr = h->rf_clk_addr;
					saved->rf_clk_voted = true;
				}
				if (!saved->vrm_l6k_voted && (h->held_mask & VENICE_P173_KEEP_L6K) != 0u &&
				    h->vrm_l6k_addr != 0u) {
					if (saved->vrm_l6k_addr == 0u) saved->vrm_l6k_addr = h->vrm_l6k_addr;
					saved->vrm_l6k_voted = true;
				}
				for (unsigned idx = 1u; idx <= 5u; idx++) {
					if ((h->vrm_mask & (1u << idx)) != 0u && h->vrm_addrs[idx] != 0u) {
						if (saved->vrm_addrs[idx] == 0u) saved->vrm_addrs[idx] = h->vrm_addrs[idx];
						saved->vrm_voted_mask |= (1u << idx);
					}
				}
				h->active = false;
			}
		}
	}
	if ((saved->vrm_voted_mask == 0u && saved->bcm_voted_mask == 0u &&
	    !saved->rf_clk_voted && !saved->vrm_l6k_voted) || saved->rsc_va == 0) {
		return;
	}
	/* Pass one can hand off only the already active shared resources.
	 * Never suppress L3K, BCM, WLAN_EN, teardown or the post-init sequence. */
	bool exact = allow_sleep && saved->cbc_vote_owner && saved->cbc_rsc_match &&
	    saved->qmp_audit.stock && saved->vrm_ok && saved->vrm_cfg == 31u &&
	    saved->vrm_voted_mask == 0x7eu && saved->vrm_post_unvoted &&
	    saved->keep_wlen && ((saved->wlan_en_kept && !saved->wlan_en_modified) ||
	        (saved->cbc_vote_phase == 2u && saved->cbc_rearmed && saved->wlan_en_modified &&
	         !saved->wlan_en_kept && !saved->qmp_audit.wlan_error && !saved->qmp_audit.wlan_release_error)) &&
	    saved->rf_clk_voted && saved->vrm_l6k_voted;
	bool keep = exact && saved->cbc_vote_phase == 1u &&
	    saved->cbc_vote_owner(1u, saved->tcs_offset, saved->rf_clk_addr,
	        saved->vrm_l6k_addr, saved->vrm_addrs);
	if (keep) {
		if (saved->cbc_clock) saved->cbc_clock->handed = now_us();
		saved->cbc_held = true;
		saved->rf_clk_voted = false;
		saved->vrm_l6k_voted = false;
		saved->vrm_voted_mask &= ~0x3eu; /* S4C, S7G, S1J, L2D, L4G now BT-owned */
	} else if (saved->cbc_vote_phase == 1u && saved->p173_held != NULL &&
	    (venice_p173_sanitize(saved->p173_mask) != 0u || saved->p180_keep_bt)) {
		/* Opt-in non-handoff (!keep) p=1 retention: never claims VBT_VOTES_HELD,
		 * never suppresses L3K/wcal/BCM/WLAN_EN/PCIe teardown, and always records
		 * retained rails in *saved->p173_held for mandatory p=2 / fallback unvote.
		 * When p180_keep_bt is set, hold all 7 shared BT/WLAN rails even if
		 * vrm_cfg=25 (!vrm_post_unvoted). */
		struct venice_p173_held *h = saved->p173_held;
		uint32_t req = saved->p180_keep_bt
		    ? VENICE_P173_MASK : venice_p173_sanitize(saved->p173_mask);
		uint32_t held = 0u, dropped = 0u;
		(void)venice_p173_compute(req, saved->vrm_voted_mask, saved->vrm_addrs,
		    saved->vrm_l6k_voted, saved->vrm_l6k_addr,
		    saved->rf_clk_voted, saved->rf_clk_addr, &held, &dropped);
		bool unvote_gate = saved->p180_keep_bt ? true : saved->vrm_post_unvoted;
		h->ran = true;
		h->keep_mask = req;
		if (allow_sleep && saved->cbc_rsc_match && saved->vrm_ok && unvote_gate &&
		    !saved->qmp_audit.failure && !saved->qmp_audit.wlan_error &&
		    !saved->qmp_audit.wlan_release_error && !saved->qrtr_timeout && held != 0u) {
			h->active = true;
			h->held_mask = held;
			h->dropped_mask = dropped;
			h->vrm_mask = venice_p173_vrm_bits(held);
			for (unsigned i = 0u; i < 8u; i++) {
				h->vrm_addrs[i] = saved->vrm_addrs[i];
			}
			h->vrm_l6k_addr = saved->vrm_l6k_addr;
			h->rf_clk_addr = saved->rf_clk_addr;
			h->tcs_offset = saved->tcs_offset;
			h->rsc_va = (uint64_t)saved->rsc_va;
			saved->p173_did_hold = true;
			saved->vrm_voted_mask &= ~h->vrm_mask;
			if ((held & VENICE_P173_KEEP_L6K) != 0u) {
				saved->vrm_l6k_voted = false;
			}
			if ((held & VENICE_P173_KEEP_C1A) != 0u) {
				saved->rf_clk_voted = false;
			}
		} else {
			h->active = false;
			h->held_mask = 0u;
			h->dropped_mask = held | dropped;
		}
	}
	if (saved->rf_clk_voted && saved->rf_clk_addr != 0u) {
		uint32_t rf_addr = saved->rf_clk_addr + 4u;
		uint32_t rf_val = 0u;

		if (!venice_timed_release(saved->cbc_clock, 0u, saved->rsc_va, saved->tcs_offset, &rf_addr, &rf_val, 1u, allow_sleep) && saved->qmp_audit.stock)
			saved->qmp_audit.unvote_error = true;
		saved->rf_clk_voted = false;
	}
	if (saved->vrm_l6k_voted && saved->vrm_l6k_addr != 0u) {
		uint32_t a[3] = { saved->vrm_l6k_addr + 4u, saved->vrm_l6k_addr, saved->vrm_l6k_addr + 8u };
		uint32_t v[3] = { 0u, 0u, 0u };

		if (!venice_timed_release(saved->cbc_clock, 1u, saved->rsc_va, saved->tcs_offset, a, v, 3u, allow_sleep) && saved->qmp_audit.stock)
			saved->qmp_audit.unvote_error = true;
		saved->vrm_l6k_voted = false;
	}
	for (unsigned slot = 8u; slot > 0u; slot--) {
		unsigned idx = venice_wifi_rail_order[slot - 1u];
		uint32_t addr = saved->vrm_addrs[idx];
		uint32_t a[3], v[3];
		unsigned cnt;

		if ((saved->vrm_voted_mask & (1u << idx)) == 0u || addr == 0u) {
			continue;
		}
		if (idx == 7u) {
			a[0] = addr + 4u; v[0] = 0u;
			cnt = 1u;
		} else {
			a[0] = addr + 4u; v[0] = 0u;
			a[1] = addr; v[1] = 0u;
			a[2] = addr + 8u; v[2] = 0u;
			cnt = venice_wifi_rail_names[idx][0] == 'L' ? 3u : 2u;
		}
		/* Bits 0..7 match BT. 8 is WLAN-only L3K, 9 is WCAL. */
		static const uint8_t keys[] = { 7u, 3u, 2u, 4u, 6u, 5u, 8u, 9u };
		if (!venice_timed_release(saved->cbc_clock, keys[idx], saved->rsc_va, saved->tcs_offset, a, v, cnt, allow_sleep) && saved->qmp_audit.stock)
			saved->qmp_audit.unvote_error = true;
	}
	for (unsigned i = VENICE_WIFI_BCM_COUNT; i > 0u; i--) {
		unsigned idx = i - 1u;
		uint32_t addr = saved->bcm_addrs[idx];
		uint32_t val = VENICE_RPMH_BCM_VOTE_CLEAR;

		if ((saved->bcm_voted_mask & (1u << idx)) == 0u || addr == 0u) {
			continue;
		}
		if (!venice_wifi_rpmh_send(saved->rsc_va, saved->tcs_offset, &addr, &val, 1u, allow_sleep) && saved->qmp_audit.stock)
			saved->qmp_audit.unvote_error = true;
	}
	/* Confirm only after all ordinary pass-two releases were acknowledged.
	 * Any failure leaves the BT fallback responsible for final cleanup. */
	if (exact && saved->cbc_vote_phase == 2u && !saved->qmp_audit.unvote_error)
		(void)saved->cbc_vote_owner(2u, saved->tcs_offset, saved->rf_clk_addr,
		    saved->vrm_l6k_addr, saved->vrm_addrs);
	saved->cbc_vote_owner = NULL;
	saved->cbc_vote_phase = 0u;
	saved->vrm_voted_mask = 0u;
	saved->bcm_voted_mask = 0u;
	saved->vrm_post_unvoted = false;
}

static const char *const venice_wcn_pdc_init_msgs[14] = {
	" {class: wlan_pdc, ss: rf, res: S7G0.v, upval: 1328}",
	" {class: wlan_pdc, ss: rf, res: S7G0.v, dwnval: 1248}",
	" {class: wlan_pdc, ss: rf, res: S4C0.v, upval: 1876}",
	" {class: wlan_pdc, ss: rf, res: S4C0.v, dwnval: 1824}",
	" {class: wlan_pdc, ss: rf, res: S9D0.m, enable: 0}",
	" {class: wlan_pdc, ss: rf, res: S9D0.v, enable: 0}",
	" {class: wlan_pdc, ss: rf, res: S3C0.e, enable: 0}",
	" {class: wlan_pdc, ss: rf, res: S1J1.m, enable: 1}",
	" {class: wlan_pdc, ss: rf, res: S1J1.v, enable: 1}",
	" {class: wlan_pdc, ss: rf, res: L3K1.m, dwnval: 3}",
	" {class: wlan_pdc, ss: bb, res: pdc, enable: 1}",
	" {class: pmic, bid: 0, sid: 2, addr: 0xA1A0, value: 0x88}",
	"{class: wlan_pdc, ss: bb, res: scaling, enable: 0}",
	"{class: wlan_pdc, ss: bb, res: S3C0.e, enable: 1, vlvl: 16}",
};

static inline bool
venice_wifi_qmp_wait(vm_offset_t aoss_va, uint32_t off, uint32_t expect, uint32_t ms, bool allow_sleep)
{
	for (uint32_t i = 0u; i < ms * 10u; i++) {
		if (rd(aoss_va + off) == expect) {
			return true;
		}
		venice_wifi_wait_us(100u, allow_sleep);
	}
	return rd(aoss_va + off) == expect;
}

/* The caller already holds hakios_aop_mailbox_lock. These reads do not
 * open a link, acknowledge a channel, or touch either message payload.
 * The eight bits use the same order as the R716 read-only observation. */
static bool __attribute__((noinline, unused))
venice_qmp_checkpoint_locked(struct venice_wifi_link_saved *s,
    enum venice_qmp_point point, uint32_t required, bool idle)
{
	struct venice_qmp_audit *a = &s->qmp_audit;
	if (!a->enabled) return true;
	if (a->failure) return false;
	static const uint32_t bits[] = {
		QMP_OUR_LINK, QMP_OUR_LINK_ACK, QMP_THEIR_LINK, QMP_THEIR_LINK_ACK,
		QMP_OUR_CHANNEL, QMP_OUR_CHANNEL_ACK, QMP_THEIR_CHANNEL, QMP_THEIR_CHANNEL_ACK
	};
	const vm_offset_t v = s->aoss_va;
	const uint32_t size = VENICE_AOSS_QMP_WIN_BYTES;
	uint32_t mask = 0u;
	if (!v || !s->ipcc_va || !s->active || s->did_teardown) {
		a->failure = "inactive";
		return false;
	}
	for (unsigned pass = 0u; pass < 2u; pass++) {
		if (rd(v + QMP_MAGIC) != QMP_MAGIC_VALUE || rd(v + QMP_VERSION) != 1u) {
			a->failure = "header";
			return false;
		}
		uint32_t box = rd(v + QMP_OUR_BOX), bytes = rd(v + QMP_OUR_BOX_SIZE);
		uint32_t peer = rd(v + QMP_THEIR_BOX), peer_bytes = rd(v + QMP_THEIR_BOX_SIZE);
		if (!qmp_box_usable(box, bytes, size) || (bytes & 3u) || (peer & 3u) ||
		    peer < QMP_BOXES_FROM || peer > size || peer_bytes < 4u || (peer_bytes & 3u) ||
		    peer_bytes > size - peer || (box < peer + peer_bytes && peer < box + bytes) ||
		    (s->aoss_box && s->aoss_box != box)) {
			a->failure = "geometry";
			return false;
		}
		if (point == VENICE_Q_PRE && !pass) {
			a->box = box;
			a->bytes = bytes;
			a->peer = peer;
			a->peer_bytes = peer_bytes;
		} else if (box != a->box || bytes != a->bytes || peer != a->peer || peer_bytes != a->peer_bytes) {
			a->failure = "changed";
			return false;
		}
		uint32_t seen = 0u;
		for (unsigned i = 0; i < 8u; i++) {
			uint32_t word = rd(v + bits[i]);
			if (word == QMP_UP) seen |= 1u << i;
			else if (word != 0u && word != QMP_DOWN) {
				a->failure = "invalid";
				return false;
			}
		}
		if (pass && seen != mask) {
			a->failure = "unstable";
			return false;
		}
		mask = seen;
	}
	if ((mask & required) != required || (idle && mask != 0xffu)) {
		a->failure = "partial";
		return false;
	}
	if (a->stock && (a->bytes != 728u || (point == VENICE_Q_PRE && mask != 0x4fu && mask != 0xffu))) {
		a->failure = "identity";
		return false;
	}
	if (idle && rd(v + a->box) != 0u) {
		a->failure = "occupied";
		return false;
	}
	if (point < VENICE_Q_POINTS) {
		a->up[point] = (uint8_t)mask;
		a->idle[point] = idle ? 1u : 0u;
		a->valid |= 1u << point;
	}
	return true;
}

/* Only fixed messages from the matched Fig platform. The same CXPC(1)
 * string used at initialization is also used to request collapse at exit.
 * There is no interface for setting a clock or a voltage corner. */
#define VENICE_FIG_QMP_BYTES 100u
static const char venice_fig_auto[] = "{class: wlan_pdc, ss: bb, res: scaling, enable: 1}";

#include "venice_fig_p182.h"

/* GPIO102 stock pinctrl state 0x377: GPIO, 2 mA, pull-down.
 * The initial-pins gate still requires exact 0x201 with both IO bits low.
 * Pick ONE required value before asserting reset; never learn it from
 * a later readback or accept a set of possible configurations. */
static inline bool
venice_perst_keep_board_bias(const struct venice_wifi_link_saved *s,
    const struct venice_wifi_bhi_ops *ops, const struct venice_wifi_link_report *r)
{
	return ops && ops->cbc_board_perst && ops->cbc_wlan_edge && ops->cbc_pre_perst_wait &&
	    ops->fig && ops->fig_guard && ops->train && ops->should_stop && s->cbc_clock &&
	    s->qmp_audit.stock && s->qmp_audit.enabled && s->qmp_audit.target &&
	    s->qmp_audit.fig_board && s->keep_wlen && venice_p182_vrm_for_bias(s,ops) &&
	    s->perst_saved && s->perst_va && s->orig_perst_cfg == 0x201u && !s->orig_perst_io &&
	    s->sol_saved && s->orig_sol_cfg == 0x801u && !s->orig_sol_io &&
	    s->sw_va && s->wsw_va && r->pre_sw == 1u && !r->pre_wsw;
}

static inline uint32_t
venice_perst_exact_cfg(const struct venice_wifi_link_saved *s)
{
	return s->perst_keep_bias ? 0x201u : 0x200u;
}

static bool
venice_cx_perst(const struct venice_wifi_link_saved *s, bool high)
{
	if (!s->perst_saved || !s->perst_va) return false;
	uint32_t cfg = rd(s->perst_va), io = rd(s->perst_va + 4u);
	return cfg == venice_perst_exact_cfg(s) && io == (high ? 3u : 0u);
}

static bool
venice_cx_stop(struct venice_qmp_audit *a, const char *reason)
{
	if (!a->failure) a->failure = reason;
	return false;
}

/* Caller holds the existing APSS mailbox mutex. On an ambiguous publication
 * the message is never reissued or cleared locally. The failed phase stays
 * latched across cleanup and the probe itself cannot be re-entered. */
static bool __attribute__((noinline, unused))
venice_cx_frame_locked(struct venice_wifi_link_saved *s, const char *text, size_t n)
{
	struct venice_qmp_audit *a = &s->qmp_audit;
	uint32_t words[VENICE_FIG_QMP_BYTES / 4u] = { 0 };
	uint32_t i = a->cleared;
	enum venice_qmp_point point = !i ? VENICE_Q_FIRST : VENICE_Q_CHECK;
	if (!a->stock || !a->enabled || a->failure || !s->active || !s->aoss_box ||
	    a->outstanding || a->published != i || a->queued != i || !n || n >= 64u ||
	    a->collapse_done || !a->cancelled) return venice_cx_stop(a, "sequence");
	if (a->retiring) {
		if (!a->perst_low || !s->qmp_cxpc_on || !s->qmp_ok ||
		    text != venice_wcn_pdc_init_msgs[13] || i != 14u + (uint32_t)a->managed ||
		    !venice_cx_perst(s, false)) return venice_cx_stop(a, "no_reset");
		point = VENICE_Q_FINISH;
	} else if (i < 14u) {
		if (text != venice_wcn_pdc_init_msgs[i] || a->auto_armed || s->qmp_ok ||
		    !venice_cx_perst(s, false)) return venice_cx_stop(a, "init_order");
	} else {
		if (i != 14u || !a->target || !a->auto_armed || a->managed || text != venice_fig_auto ||
		    !s->qmp_ok || !s->qmp_cxpc_on || !venice_cx_perst(s, true) ||
		    !s->sol_saved || !s->sol_va || rd(s->sol_va) != 0x1a00u ||
		    rd(s->sol_va + 4u) != 3u || (!s->wlan_en_modified && !(s->keep_wlen && s->wlan_en_kept)))
			return venice_cx_stop(a, "handoff_order");
		point = VENICE_Q_HCAP;
	}
	if (!a->retiring && a->cancelled()) return venice_cx_stop(a, "cancelled");
	if (!venice_qmp_checkpoint_locked(s, point, 0xffu, true)) return false;
	vm_offset_t slot = s->aoss_va + a->box;
	for (size_t j = 0; j < n; j++) ((uint8_t *)words)[j] = (uint8_t)text[j];
	for (unsigned j = 0; j < VENICE_FIG_QMP_BYTES / 4u; j++) wr(slot + 4u + 4u*j, words[j]);
	hakios_barrier();
	if (!venice_qmp_checkpoint_locked(s, VENICE_Q_CHECK, 0xffu, true)) return false;
	if (!a->retiring && a->cancelled()) return venice_cx_stop(a, "cancelled");
	a->outstanding = true;
	a->published++;
	wr(slot, VENICE_FIG_QMP_BYTES);
	if (rd(slot) != VENICE_FIG_QMP_BYTES) return venice_cx_stop(a, "publication");
	if (!venice_qmp_checkpoint_locked(s, VENICE_Q_CHECK, 0xffu, false)) return false;
	wr(s->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
	a->queued++;
	const uint64_t start = now_us();
	for (unsigned tick = 0u; tick <= FIG_WAIT_US/FIG_AOP_POLL_US; tick++) {
		uint32_t elapsed;
		if (!fig_aop_elapsed(start,now_us(),&elapsed)) break;
		uint32_t len = rd(slot);
		if (len == 0u) {
			point = a->retiring ? VENICE_Q_EXIT : i == 13u ? VENICE_Q_INIT : VENICE_Q_CHECK;
			if (!venice_qmp_checkpoint_locked(s, point, 0xffu, true)) return false;
			if (!fig_aop_done(&a->elapsed,false,i,start,now_us())) break;
			a->outstanding = false;
			a->cleared++;
			if (a->retiring) a->collapse_done = true;
			else if (i == 14u) a->managed = true;
			return true;
		}
		if (len != VENICE_FIG_QMP_BYTES) return venice_cx_stop(a, "length");
		if (elapsed<FIG_WAIT_US && tick<FIG_WAIT_US/FIG_AOP_POLL_US) venice_wifi_wait_us(FIG_AOP_POLL_US, true);
	}
	return venice_cx_stop(a, "timeout");
}

/* Only use the longer, sleepable deadline for the verified Fig profile.
 * No handshake is issued from a panic or already-retiring client. */
static bool
venice_open_wait(struct venice_wifi_link_saved *s,unsigned step_nr,uint32_t off,bool can_sleep)
{
	struct venice_qmp_audit *a=&s->qmp_audit;
	if (!a->stock) return venice_wifi_qmp_wait(s->aoss_va,off,QMP_UP,250u,can_sleep);
	if (!can_sleep || !a->cancelled || a->retiring || step_nr>=FIG_AOP_WAITS) return false;
	const uint64_t start=now_us();
	for (unsigned tick=0; tick<=FIG_WAIT_US/FIG_AOP_POLL_US; tick++) {
		uint32_t elapsed;
		if (a->cancelled() || !fig_aop_elapsed(start,now_us(),&elapsed)) return false;
		if (rd(s->aoss_va+off)==QMP_UP)
			return fig_aop_done(&a->elapsed,true,step_nr,start,now_us());
		if (elapsed==FIG_WAIT_US || tick==FIG_WAIT_US/FIG_AOP_POLL_US) break;
		venice_wifi_wait_us(FIG_AOP_POLL_US,true);
	}
	return false;
}

static inline bool
venice_wifi_qmp_send(struct venice_wifi_link_saved *saved, const char *text, bool allow_sleep)
{
	uint32_t words[QMP_MESSAGE / 4] = { 0 };
	size_t n = 0u;
	bool sent = false;

	if (saved == NULL || saved->aoss_va == 0 || saved->ipcc_va == 0 || text == NULL) {
		return false;
	}
	while (text[n] != '\0') {
		n++;
	}
	if (n == 0u || n >= sizeof(words)) {
		return false;
	}
	struct venice_qmp_audit *audit = &saved->qmp_audit;
	if (audit->stock && (!allow_sleep || !audit->enabled || !audit->cancelled))
		return venice_cx_stop(audit, "no_context");
	if (audit->enabled && (!allow_sleep || audit->failure)) return false;
	if (allow_sleep) {
		lck_mtx_lock(&hakios_aop_mailbox_lock);
	}
	if (saved->aoss_box == 0u) {
		if (audit->stock && (audit->cancelled() || !venice_cx_perst(saved, false))) {
			(void)venice_cx_stop(audit, "preflight");
			goto out;
		}
		if (audit->enabled && !venice_qmp_checkpoint_locked(saved, VENICE_Q_PRE, 4u, false)) goto out;
		if (rd(saved->aoss_va + QMP_MAGIC) != QMP_MAGIC_VALUE ||
		    rd(saved->aoss_va + QMP_VERSION) != 1u) {
			goto out;
		}
		uint32_t box = rd(saved->aoss_va + QMP_OUR_BOX);
		uint32_t bsz = rd(saved->aoss_va + QMP_OUR_BOX_SIZE);
		if (!qmp_box_usable(box, bsz, VENICE_AOSS_QMP_WIN_BYTES) ||
		    (audit->enabled && (box != audit->box || bsz != audit->bytes))) {
			goto out;
		}
		if (!(rd(saved->aoss_va + QMP_OUR_LINK) == QMP_UP &&
		      rd(saved->aoss_va + QMP_OUR_LINK_ACK) == QMP_UP &&
		      rd(saved->aoss_va + QMP_OUR_CHANNEL) == QMP_UP &&
		      rd(saved->aoss_va + QMP_THEIR_CHANNEL) == QMP_UP &&
		      rd(saved->aoss_va + QMP_OUR_CHANNEL_ACK) == QMP_UP)) {
			wr(saved->aoss_va + QMP_THEIR_LINK_ACK, rd(saved->aoss_va + QMP_THEIR_LINK));
			wr(saved->aoss_va + QMP_OUR_LINK, QMP_UP);
			wr(saved->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
			if (!venice_open_wait(saved, 0u, QMP_OUR_LINK_ACK, allow_sleep)) {
				if (audit->stock) {
					(void)venice_cx_stop(audit, "link_ack");
					goto out;
				}
				wr(saved->aoss_va + QMP_OUR_LINK, QMP_DOWN);
				wr(saved->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
				goto out;
			}
			if (audit->enabled && !venice_qmp_checkpoint_locked(saved, VENICE_Q_LINK, 0x0fu, false)) goto out;
			wr(saved->aoss_va + QMP_OUR_CHANNEL, QMP_UP);
			wr(saved->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
			if (!venice_open_wait(saved, 1u, QMP_THEIR_CHANNEL, allow_sleep)) {
				if (audit->stock) {
					(void)venice_cx_stop(audit, "peer_channel");
					goto out;
				}
				wr(saved->aoss_va + QMP_OUR_CHANNEL, QMP_DOWN);
				wr(saved->aoss_va + QMP_OUR_LINK, QMP_DOWN);
				wr(saved->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
				goto out;
			}
			if (audit->enabled && !venice_qmp_checkpoint_locked(saved, VENICE_Q_PEER, 0x5fu, false)) goto out;
			wr(saved->aoss_va + QMP_THEIR_CHANNEL_ACK, QMP_UP);
			wr(saved->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
			if (!venice_open_wait(saved, 2u, QMP_OUR_CHANNEL_ACK, allow_sleep)) {
				if (audit->stock) {
					(void)venice_cx_stop(audit, "channel_ack");
					goto out;
				}
				wr(saved->aoss_va + QMP_OUR_CHANNEL, QMP_DOWN);
				wr(saved->aoss_va + QMP_OUR_LINK, QMP_DOWN);
				wr(saved->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
				goto out;
			}
			if (audit->enabled && !venice_qmp_checkpoint_locked(saved, VENICE_Q_ACK, 0xffu, false)) goto out;
		}
		saved->aoss_box = box;
	}
	if (audit->stock) {
		sent = venice_cx_frame_locked(saved, text, n);
		goto out;
	}
	if (audit->enabled) {
		enum venice_qmp_point p = !audit->cleared ? VENICE_Q_FIRST :
		    (audit->cleared == 14u ? VENICE_Q_FINISH : VENICE_Q_CHECK);
		if (audit->published != audit->cleared || audit->cleared >= 15u ||
		    !venice_qmp_checkpoint_locked(saved, p, 0xffu, true)) goto out;
	}
	if (rd(saved->aoss_va + saved->aoss_box) != 0u) {
		goto out;
	}
	for (size_t i = 0u; i < n; i++) {
		((uint8_t *)words)[i] = (uint8_t)text[i];
	}
	for (uint32_t i = 0u; i < (uint32_t)(sizeof(words) / sizeof(words[0])); i++) {
		wr(saved->aoss_va + saved->aoss_box + 4u + 4u * i, words[i]);
	}
	hakios_barrier();
	wr(saved->aoss_va + saved->aoss_box, QMP_MESSAGE);
	if (audit->enabled) audit->published++;
	(void)rd(saved->aoss_va + saved->aoss_box);
	wr(saved->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
	sent = venice_wifi_qmp_wait(saved->aoss_va, saved->aoss_box, 0u, 250u, allow_sleep);
	if (!sent && !audit->enabled) {
		wr(saved->aoss_va + saved->aoss_box, 0u);
	}
	if (audit->enabled) {
		if (!sent) audit->failure = "timeout";
		else {
			audit->cleared++;
			if (audit->cleared == 14u || audit->cleared == 15u) {
				sent = venice_qmp_checkpoint_locked(saved,
				    audit->cleared == 14u ? VENICE_Q_INIT : VENICE_Q_EXIT, 0xffu, true);
			}
		}
	}
out:
	if (audit->enabled && !sent && !audit->failure) audit->failure = "handshake_or_busy";
	if (allow_sleep) {
		lck_mtx_unlock(&hakios_aop_mailbox_lock);
	}
	return sent;
}

/* Caller holds hakios_aop_mailbox_lock. Dynamic Fig board power frame
 * (4 initial CX voltage corners before PCIe power-on, or 8 post-CAP CPR
 * frames after venice_fig_auto). Reuses the same mailbox, length=100,
 * 1000 ms timeout, and strict single-outstanding-message invariant:
 * on timeout or unexpected length, latches failure and leaves
 * a->outstanding set; NEVER locally clears length or reissues. */
static bool __attribute__((noinline, unused))
venice_cx_dyn_frame_locked(struct venice_wifi_link_saved *s, const char *text, size_t n,
    uint32_t *elapsed_us)
{
	struct venice_qmp_audit *a = &s->qmp_audit;
	uint32_t words[VENICE_FIG_QMP_BYTES / 4u] = { 0 };
	if (elapsed_us) *elapsed_us = 0u;
	if (!a->stock || !a->enabled || !a->fig_board || a->failure || !s->active ||
	    !s->aoss_box || a->outstanding || a->dyn_published != a->dyn_cleared ||
	    a->dyn_queued != a->dyn_cleared || !n || n >= VENICE_FIG_QMP_BYTES ||
	    a->collapse_done || a->retiring || !a->cancelled) {
		return venice_cx_stop(a, "dyn_sequence");
	}
	if (!a->dyn_init_done) {
		if (a->managed || a->cleared != 14u || a->dyn_cleared >= FIG_BP_CX_INIT_COUNT ||
		    !s->qmp_ok || !s->qmp_cxpc_on || !venice_cx_perst(s, false)) {
			return venice_cx_stop(a, "dyn_init_order");
		}
	} else {
		if (!a->managed || a->cleared != 15u || a->dyn_cleared < FIG_BP_CX_INIT_COUNT ||
		    a->dyn_cleared >= FIG_BP_CX_INIT_COUNT + FIG_BP_CPR_EXPECTED ||
		    !s->qmp_ok || !s->qmp_cxpc_on || !venice_cx_perst(s, true)) {
			return venice_cx_stop(a, "dyn_cpr_order");
		}
	}
	if (a->cancelled()) return venice_cx_stop(a, "cancelled");
	if (!venice_qmp_checkpoint_locked(s, VENICE_Q_CHECK, 0xffu, true)) return false;
	vm_offset_t slot = s->aoss_va + a->box;
	for (size_t j = 0u; j < n; j++) ((uint8_t *)words)[j] = (uint8_t)text[j];
	for (unsigned j = 0u; j < VENICE_FIG_QMP_BYTES / 4u; j++) wr(slot + 4u + 4u * j, words[j]);
	hakios_barrier();
	if (!venice_qmp_checkpoint_locked(s, VENICE_Q_CHECK, 0xffu, true)) return false;
	if (a->cancelled()) return venice_cx_stop(a, "cancelled");
	a->outstanding = true;
	a->dyn_published++;
	wr(slot, VENICE_FIG_QMP_BYTES);
	if (rd(slot) != VENICE_FIG_QMP_BYTES) return venice_cx_stop(a, "publication");
	if (!venice_qmp_checkpoint_locked(s, VENICE_Q_CHECK, 0xffu, false)) return false;
	wr(s->ipcc_va + IPCC_SEND, (IPCC_AOP << 16) | 0u);
	a->dyn_queued++;
	const uint64_t start = now_us();
	for (unsigned tick = 0u; tick <= FIG_WAIT_US / FIG_AOP_POLL_US; tick++) {
		uint32_t elapsed;
		if (!fig_aop_elapsed(start, now_us(), &elapsed)) break;
		uint32_t len = rd(slot);
		if (len == 0u) {
			if (!venice_qmp_checkpoint_locked(s, VENICE_Q_CHECK, 0xffu, true)) return false;
			if (!fig_aop_elapsed(start, now_us(), &elapsed)) break;
			a->outstanding = false;
			a->dyn_cleared++;
			a->dyn_sum_us += elapsed;
			if (elapsed > a->dyn_max_us) a->dyn_max_us = elapsed;
			if (elapsed > 250000u) a->dyn_slow++;
			if (elapsed_us) *elapsed_us = elapsed;
			return true;
		}
		if (len != VENICE_FIG_QMP_BYTES) return venice_cx_stop(a, "length");
		if (elapsed < FIG_WAIT_US && tick < FIG_WAIT_US / FIG_AOP_POLL_US)
			venice_wifi_wait_us(FIG_AOP_POLL_US, true);
	}
	return venice_cx_stop(a, "timeout");
}

static inline int
venice_wifi_qmp_send_dyn(struct venice_wifi_link_saved *saved, const char *text, size_t n,
    bool allow_sleep, uint32_t *elapsed_us)
{
	if (!saved || !saved->aoss_va || !saved->ipcc_va || !text || !n || n >= VENICE_FIG_QMP_BYTES) {
		return -EINVAL;
	}
	struct venice_qmp_audit *a = &saved->qmp_audit;
	if (!allow_sleep || !a->stock || !a->enabled || !a->fig_board || !a->cancelled) {
		return -ENXIO;
	}
	if (a->failure) {
		return -EIO;
	}
	if (a->cancelled()) {
		return -ECANCELED;
	}
	lck_mtx_lock(&hakios_aop_mailbox_lock);
	bool ok = venice_cx_dyn_frame_locked(saved, text, n, elapsed_us);
	const char *fail = a->failure;
	bool was_cancelled = a->cancelled && a->cancelled();
	lck_mtx_unlock(&hakios_aop_mailbox_lock);
	if (ok) {
		return 0;
	}
	if (fail && !strcmp(fail, "timeout")) {
		return -ETIMEDOUT;
	}
	if (was_cancelled || (fail && !strcmp(fail, "cancelled"))) {
		return -ECANCELED;
	}
	return -EIO;
}

/* cnss2.ko:cnss_cx_voltage_corners_init (0x9300..0x9360).
 * Sends NOM, RET, SVS, SVSL1 on S3C0.v before PCIe power-on / host_sol / wlan_en.
 * Stops immediately on the first error. */
static inline int
venice_wifi_cx_corners_init(struct venice_wifi_link_saved *saved)
{
	struct venice_qmp_audit *a = &saved->qmp_audit;
	char msg[FIG_BP_QMP_TEXT_MAX];
	size_t len = 0u;
	if (!saved || !a->fig_board || !saved->qmp_ok) {
		return -ENXIO;
	}
	for (unsigned i = 0u; i < FIG_BP_CX_INIT_COUNT; i++) {
		int rc = fig_bp_format_cx_init(i, msg, &len);
		if (rc) {
			(void)venice_cx_stop(a, "cx_init_fmt");
			return rc;
		}
		rc = venice_wifi_qmp_send_dyn(saved, msg, len, true, NULL);
		if (rc) {
			return rc;
		}
		a->dyn_init_mask |= (1u << i);
	}
	if (a->dyn_init_mask != 0x0fu || a->dyn_cleared != FIG_BP_CX_INIT_COUNT) {
		(void)venice_cx_stop(a, "cx_init_incomplete");
		return -EIO;
	}
	a->dyn_init_done = true;
	return 0;
}

static inline void
venice_wifi_qmp_prepare_wcn(const struct hakios_board *board, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep)
{
	uint64_t aoss_pa = board != NULL && board->ipc.aoss != 0 ? (uint64_t)board->ipc.aoss : VENICE_AOSS_QMP_BASE;
	uint64_t ipcc_pa = board != NULL && board->ipc.ipcc != 0 ? (uint64_t)board->ipc.ipcc : VENICE_IPCC_MPROC_BASE;

	saved->aoss_va = ml_io_map((vm_offset_t)aoss_pa, VENICE_AOSS_QMP_SIZE);
	saved->ipcc_va = venice_wifi_map_16k(ipcc_pa, NULL);
	if (saved->aoss_va == 0 || saved->ipcc_va == 0) {
		return;
	}
	rep->qmp_magic = rd(saved->aoss_va + QMP_MAGIC);
	rep->qmp_ver = rd(saved->aoss_va + QMP_VERSION);
	if (rep->qmp_magic != QMP_MAGIC_VALUE || rep->qmp_ver != 1u) {
		return;
	}
	for (unsigned i = 0u; i < 14u; i++) {
		if (saved->cbc_clock && i == 12u) saved->cbc_clock->legacy_req = now_us();
		if (!venice_wifi_qmp_send(saved, venice_wcn_pdc_init_msgs[i], true)) {
			rep->qmp_fail_idx = i + 1u;
			return;
		}
		if (saved->cbc_clock && i == 12u) saved->cbc_clock->legacy_ack = now_us();
		if (saved->cbc_clock && i == 13u) saved->cbc_clock->cx_ack = now_us();
		rep->qmp_sent++;
	}
	saved->qmp_ok = true;
	saved->qmp_cxpc_on = true;
	rep->qmp_ok = true;
}

static inline void
venice_wifi_spmi_ro_slot(const struct hakios_spmi *spmi_arb, uint16_t ppid, uint8_t reg,
    struct venice_wifi_pmic_ro_slot *out)
{
	bool wr_ok = false;
	uint8_t val = 0u;
	int ch;

	out->ch = -1;
	out->wr = false;
	out->ok = false;
	out->val = 0u;
	ch = hakios_spmi_find(spmi_arb, ppid, &wr_ok);
	if (ch < 0) {
		return;
	}
	out->ch = ch;
	out->wr = wr_ok;
	vm_offset_t obs = hakios_spmi_observer(spmi_arb, (uint32_t)ch);
	if (venice_wifi_spmi_read1(spmi_arb, obs, reg, &val, true)) {
		out->ok = true;
		out->val = val;
	}
}

static inline void
venice_wifi_spmi_ro_audit(const struct hakios_spmi *spmi_arb, struct venice_wifi_pmic_ro_snap *out)
{
	out->mapped = false;
	out->xo.ch = -1; out->xo.wr = false; out->xo.ok = false; out->xo.val = 0u;
	out->s3c_a1a0.ch = -1; out->s3c_a1a0.wr = false; out->s3c_a1a0.ok = false; out->s3c_a1a0.val = 0u;
	if (spmi_arb == NULL || spmi_arb->map == 0 || spmi_arb->observer == 0) {
		return;
	}
	out->mapped = true;
	venice_wifi_spmi_ro_slot(spmi_arb, VENICE_WIFI_PPID_SDAM2, VENICE_WIFI_SDAM2_XO_CALIB_REG, &out->xo);
	venice_wifi_spmi_ro_slot(spmi_arb, VENICE_WIFI_PPID_PMH_S3C, VENICE_WIFI_PMH_S3C_REG_A1A0, &out->s3c_a1a0);
}

static inline void
venice_wifi_d01_apply_gpio_in(struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep)
{
	if (!saved->d01_gpio_in) {
		return;
	}
	if (saved->d0_va != 0) {
		saved->orig_d0_cfg = rd(saved->d0_va);
		saved->d01_saved_mask |= 1u;
		rep->pre_d0_cfg = saved->orig_d0_cfg;
		wr(saved->d0_va, saved->orig_d0_cfg & ~VENICE_TLMM_CFG_FUNC_OE_MASK);
		rep->post_d0_cfg = rd(saved->d0_va);
	}
	if (saved->d1_va != 0) {
		saved->orig_d1_cfg = rd(saved->d1_va);
		saved->d01_saved_mask |= 2u;
		rep->pre_d1_cfg = saved->orig_d1_cfg;
		wr(saved->d1_va, saved->orig_d1_cfg & ~VENICE_TLMM_CFG_FUNC_OE_MASK);
		rep->post_d1_cfg = rd(saved->d1_va);
	}
	rep->d01_applied = saved->d01_saved_mask != 0u;
}

static inline void
venice_wifi_d01_restore(struct venice_wifi_link_saved *saved)
{
	if ((saved->d01_saved_mask & 1u) != 0u && saved->d0_va != 0) {
		wr(saved->d0_va, saved->orig_d0_cfg);
	}
	if ((saved->d01_saved_mask & 2u) != 0u && saved->d1_va != 0) {
		wr(saved->d1_va, saved->orig_d1_cfg);
	}
	saved->d01_saved_mask = 0u;
}

static inline void
venice_wifi_maybe_restore_gpio18(struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep)
{
	if (!saved || !rep || !saved->restore_gpio18) {
		return;
	}
	uint32_t before = 0u, after = 0u;
	if (saved->sw_va != 0) {
		before = rd(saved->sw_va);
		after = before;
		if ((before & 0x3cu) != 0x4u) {
			wr(saved->sw_va, (before & ~0x3cu) | 0x4u);
			after = rd(saved->sw_va);
		}
	}
	rep->gpio18_checked = true;
	rep->pre_gpio18_cfg = before;
	rep->post_gpio18_cfg = after;
}

static inline uint8_t
venice_wifi_p172_read_pin(vm_offset_t va)
{
	return va != 0 ? (uint8_t)(rd(va + 4u) & 1u) : VENICE_P172_PIN_UNSET;
}

static inline void
venice_wifi_p172_assert_sol(struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, bool pin_trace)
{
	/*
	 * Assert host_sol (GPIO 204) HIGH.
	 * On SM8950 TLMM, GPIO 204 has EGPIO_PRESENT (bit 11): bit 12 (EGPIO_ENABLE) MUST be set
	 * when selecting func=gpio so APPS TLMM owns the pin instead of eGPIO (msm_pinmux_set_mux).
	 */
	if (saved->sol_saved && saved->sol_va != 0) {
		uint32_t egpio = (saved->orig_sol_cfg & VENICE_TLMM_CFG_EGPIO_PRESENT) != 0u
		    ? VENICE_TLMM_CFG_EGPIO_ENABLE : 0u;

		wr(saved->sol_va, (saved->orig_sol_cfg & ~0x3ffu) | (1u << 9) | egpio);
		(void)rd(saved->sol_va);
		wr(saved->sol_va + 4u, VENICE_TLMM_IO_OUT_HIGH);
		rep->step_sol_cfg = rd(saved->sol_va);
		rep->step_sol_io = rd(saved->sol_va + 4u) & 1u;
		if (saved->cbc_clock && rep->step_sol_io) saved->cbc_clock->sol_high = now_us();
	}
	if (pin_trace) {
		rep->p172_trace.wk_sol = venice_wifi_p172_read_pin(saved->wake_va);
	}
}

static inline bool
venice_wifi_wlan_en_read_and_check(const struct hakios_board *board,
    struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep,
    const struct venice_wifi_bhi_ops *ops, bool defer_sol, vm_offset_t *obs_out)
{
	bool wr_ok = false;
	int ch, bt_ch;
	vm_offset_t obs;

	if ((saved->spmi_arb.map == 0 || saved->spmi_arb.observer == 0) &&
	    !hakios_spmi_map(&saved->spmi_arb)) {
		return false;
	}
	bt_ch = hakios_spmi_find(&saved->spmi_arb, VENICE_WIFI_PPID_BT_EN, NULL);
	if (bt_ch >= 0) {
		vm_offset_t bt_obs = hakios_spmi_observer(&saved->spmi_arb, (uint32_t)bt_ch);

		if (venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x08u, &rep->bt_st, true) &&
		    venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x40u, &rep->bt_mode, true) &&
		    venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x44u, &rep->bt_out, true) &&
		    venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x46u, &rep->bt_en_pre, true)) {
			rep->bt_en_ok = true;
		}
	}
	ch = hakios_spmi_find(&saved->spmi_arb, VENICE_WIFI_PPID_WLAN_EN, &wr_ok);
	if (ch < 0) {
		return false;
	}
	obs = hakios_spmi_observer(&saved->spmi_arb, (uint32_t)ch);
	if (!venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x08u, &rep->wlan_st, true) ||
	    !venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x40u, &rep->wlan_mode, true) ||
	    !venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x41u, &saved->orig_wlan_vin, true) ||
	    !venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x44u, &rep->wlan_out, true) ||
	    !venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x46u, &rep->wlan_en_pre, true)) {
		return false;
	}
	rep->wlan_en_ok = true;
	rep->wlan_en_wr = wr_ok;
	rep->wlan_en_post = rep->wlan_en_pre;
	if (!wr_ok || saved->spmi_arb.map == 0 || board == NULL || board->spmi.channels == 0) {
		return false;
	}
	saved->orig_wlan_mode = rep->wlan_mode;
	saved->orig_wlan_out = rep->wlan_out;
	saved->orig_wlan_en = rep->wlan_en_pre;
	saved->wlan_wr_va = venice_wifi_map_16k(
	    (uint64_t)board->spmi.channels + (uint64_t)ARB_V8_WRITE_CHANNEL * (uint32_t)ch, NULL);
	if (saved->wlan_wr_va == 0) {
		return false;
	}
	/* The second pass can arrive with BT awake but WLAN still asleep
	 * after CBC OFF. Only the exact R1171 state may use the existing
	 * GPIO7 transition. Leave BT_EN, SW_CTRL and all power votes alone. */
	if (ops && (ops->cbc_wlan_edge || ops->p180_rearm_wlen) && saved->keep_wlen) {
		bool sol_ok = defer_sol
		    ? (saved->sol_saved && saved->sol_va != 0 &&
		       saved->orig_sol_cfg == 0x801u && saved->orig_sol_io == 0u)
		    : (rep->step_sol_cfg == 0x1a00u && rep->step_sol_io == 1u);
		bool vrm_ok_edge = ops->p180_rearm_wlen
		    ? (saved->vrm_ok && (saved->vrm_cfg == 31u || saved->vrm_cfg == 25u) &&
		       saved->vrm_voted_mask == 0x7eu)
		    : (saved->vrm_ok && saved->vrm_cfg == 31u && saved->vrm_voted_mask == 0x7eu);
		if (!saved->qmp_audit.stock || !saved->cbc_rsc_match || !ops->fig ||
		    !ops->fig_guard || !ops->should_stop || ops->should_stop() ||
		    !vrm_ok_edge ||
		    !saved->rf_clk_voted || !saved->vrm_l6k_voted ||
		    !saved->sw_va || !saved->wsw_va || !rep->pre_sw ||
		    !rep->bt_en_ok || rep->bt_st != 0x80u || rep->bt_mode != 1u ||
		    rep->bt_out != 0x80u || rep->bt_en_pre != 0x80u ||
		    rep->wlan_st != 0x80u || rep->wlan_mode != 1u ||
		    rep->wlan_out != 0x80u || rep->wlan_en_pre != 0x80u ||
		    !sol_ok) {
			saved->qmp_audit.wlan_error = true;
			return false;
		}
		saved->cbc_rearmed = rep->pre_wsw == 0u;
	}
	*obs_out = obs;
	return true;
}

static inline void
venice_wifi_wlan_en_drive_low(struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, bool pin_trace)
{
	saved->wlan_en_modified = true;
	saved->wlan_en_kept = false;
	if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x44u, 0x00u, true) && saved->qmp_audit.stock)
		saved->qmp_audit.wlan_error = true;
	if (saved->cbc_clock && !saved->qmp_audit.wlan_error) saved->cbc_clock->wl_low = now_us();
	if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x40u, 0x01u, true) && saved->qmp_audit.stock)
		saved->qmp_audit.wlan_error = true;
	if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x41u, 0x01u, true) && saved->qmp_audit.stock)
		saved->qmp_audit.wlan_error = true;
	if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x46u, 0x80u, true) && saved->qmp_audit.stock)
		saved->qmp_audit.wlan_error = true;
	if (pin_trace) {
		rep->p172_trace.wk_lo = venice_wifi_p172_read_pin(saved->wake_va);
		rep->p172_trace.wsw_lo = venice_wifi_p172_read_pin(saved->wsw_va);
		rep->p172_trace.clkreq_lo = venice_wifi_p172_read_pin(saved->clkreq_va);
	}
}

static inline bool
venice_wifi_p175_bten_drive_low(const struct hakios_board *board,
    struct venice_wifi_link_saved *saved, const struct venice_wifi_bhi_ops *ops)
{
	if (ops == NULL || !ops->p175_bten_allow || saved == NULL || saved->p175_bten.attempted) {
		return false;
	}
	struct venice_p175_bten_state *b = &saved->p175_bten;
	b->attempted = true;
	if ((saved->spmi_arb.map == 0 || saved->spmi_arb.observer == 0) &&
	    !hakios_spmi_map(&saved->spmi_arb)) {
		return false;
	}
	bool wr_ok = false;
	int bt_ch = hakios_spmi_find(&saved->spmi_arb, VENICE_WIFI_PPID_BT_EN, &wr_ok);
	if (bt_ch < 0 || !wr_ok || saved->spmi_arb.map == 0 ||
	    board == NULL || board->spmi.channels == 0) {
		return false;
	}
	vm_offset_t bt_obs = hakios_spmi_observer(&saved->spmi_arb, (uint32_t)bt_ch);
	if (!venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x08u, &b->pre_st, true) ||
	    !venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x40u, &b->orig_mode, true) ||
	    !venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x44u, &b->orig_out, true) ||
	    !venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x46u, &b->orig_en, true)) {
		return false;
	}
	vm_offset_t bt_wr_va = venice_wifi_map_16k(
	    (uint64_t)board->spmi.channels + (uint64_t)ARB_V8_WRITE_CHANNEL * (uint32_t)bt_ch, NULL);
	if (bt_wr_va == 0) {
		return false;
	}
	b->obs_va = (uint64_t)bt_obs;
	b->wr_va = (uint64_t)bt_wr_va;
	b->modified = true;
	/* Match PMH0104 GPIO deassert convention in venice_wifi_wlan_en_drive_low. */
	bool w44 = venice_wifi_spmi_write1(&saved->spmi_arb, bt_wr_va, 0x44u, 0x00u, true);
	bool w40 = venice_wifi_spmi_write1(&saved->spmi_arb, bt_wr_va, 0x40u, 0x01u, true);
	bool w46 = venice_wifi_spmi_write1(&saved->spmi_arb, bt_wr_va, 0x46u, 0x80u, true);
	bool r08 = venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x08u, &b->post_st, true);
	bool r44 = venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x44u, &b->post_out, true);
	bool r46 = venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x46u, &b->post_en, true);
	b->drive_ok = w44 && w40 && w46 && r08 && r44 && r46 &&
	    b->post_out == 0x00u && b->post_en == 0x80u && (b->post_st & 0x80u) == 0u;
	return b->drive_ok;
}

static inline void
venice_wifi_p175_bten_restore(struct venice_wifi_link_saved *saved, bool lock_bus)
{
	if (saved == NULL || !saved->p175_bten.modified) {
		return;
	}
	struct venice_p175_bten_state *b = &saved->p175_bten;
	vm_offset_t bt_wr_va = (vm_offset_t)b->wr_va;
	vm_offset_t bt_obs = (vm_offset_t)b->obs_va;
	if (bt_wr_va == 0) {
		b->modified = false;
		b->restored = true;
		b->ok = false;
		return;
	}
	bool w40 = venice_wifi_spmi_write1(&saved->spmi_arb, bt_wr_va, 0x40u, b->orig_mode, lock_bus);
	bool w44 = venice_wifi_spmi_write1(&saved->spmi_arb, bt_wr_va, 0x44u, b->orig_out, lock_bus);
	bool w46 = venice_wifi_spmi_write1(&saved->spmi_arb, bt_wr_va, 0x46u, b->orig_en, lock_bus);
	bool r08 = false, r40 = false, r44 = false, r46 = false;
	if (bt_obs != 0) {
		r08 = venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x08u, &b->rest_st, lock_bus);
		r40 = venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x40u, &b->rest_mode, lock_bus);
		r44 = venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x44u, &b->rest_out, lock_bus);
		r46 = venice_wifi_spmi_read1(&saved->spmi_arb, bt_obs, 0x46u, &b->rest_en, lock_bus);
	}
	bool rest_ok = w40 && w44 && w46 && r08 && r40 && r44 && r46 &&
	    b->rest_mode == b->orig_mode && b->rest_out == b->orig_out &&
	    b->rest_en == b->orig_en;
	b->ok = b->drive_ok && rest_ok;
	b->modified = false;
	b->restored = true;
}

static inline bool
venice_wifi_p180_bten_drive_low(const struct hakios_board *board,
    struct venice_wifi_link_saved *saved, const struct venice_wifi_bhi_ops *ops)
{
	if (ops == NULL || !ops->p180_bten_allow || saved == NULL || saved->p180_bten.attempted) {
		return false;
	}
	struct venice_p180_bten_state *b = &saved->p180_bten;
	b->attempted = true;
	b->bt_ch = -1;
	b->rc44 = VENICE_P180_SPMI_RC_SKIP;
	b->rc40 = VENICE_P180_SPMI_RC_SKIP;
	b->rc41 = VENICE_P180_SPMI_RC_SKIP;
	b->rc46 = VENICE_P180_SPMI_RC_SKIP;
	b->rrc40 = VENICE_P180_SPMI_RC_SKIP;
	b->rrc41 = VENICE_P180_SPMI_RC_SKIP;
	b->rrc44 = VENICE_P180_SPMI_RC_SKIP;
	b->rrc46 = VENICE_P180_SPMI_RC_SKIP;
	if ((saved->spmi_arb.map == 0 || saved->spmi_arb.observer == 0) &&
	    !hakios_spmi_map(&saved->spmi_arb)) {
		return false;
	}
	b->spmi_ver = saved->spmi_arb.version;
	bool wr_ok = false;
	int bt_ch = hakios_spmi_find(&saved->spmi_arb, VENICE_WIFI_PPID_BT_EN, &wr_ok);
	b->bt_ch = (int32_t)bt_ch;
	b->wr_ok = wr_ok;
	if (bt_ch < 0 || !wr_ok || saved->spmi_arb.map == 0 ||
	    board == NULL || board->spmi.channels == 0) {
		return false;
	}
	vm_offset_t bt_obs = hakios_spmi_observer(&saved->spmi_arb, (uint32_t)bt_ch);
	b->obs_va = (uint64_t)bt_obs;
	if (!venice_wifi_spmi_read_bten6(&saved->spmi_arb, bt_obs, &b->pre, true)) {
		return false;
	}
	vm_offset_t bt_wr_va = venice_wifi_map_16k(
	    (uint64_t)board->spmi.channels + (uint64_t)ARB_V8_WRITE_CHANNEL * (uint32_t)bt_ch, NULL);
	if (bt_wr_va == 0) {
		return false;
	}
	b->wr_va = (uint64_t)bt_wr_va;
	b->modified = true;
	/* Match bt_uwb_en DTS (power-source = <0x01>) and venice_wifi_wlan_en_drive_low. */
	b->rc44 = venice_wifi_spmi_write1_rc(&saved->spmi_arb, bt_wr_va, 0x44u, 0x00u, true);
	b->rc40 = venice_wifi_spmi_write1_rc(&saved->spmi_arb, bt_wr_va, 0x40u, 0x01u, true);
	b->rc41 = venice_wifi_spmi_write1_rc(&saved->spmi_arb, bt_wr_va, 0x41u, 0x01u, true);
	b->rc46 = venice_wifi_spmi_write1_rc(&saved->spmi_arb, bt_wr_va, 0x46u, 0x80u, true);
	venice_wifi_wait_us(VENICE_P180_BTEN_SETTLE_US, true);
	(void)venice_wifi_spmi_read_bten6(&saved->spmi_arb, bt_obs, &b->post, true);
	b->drive_ok = venice_p180_bten_drive_ok(b->rc44, b->rc40, b->rc41, b->rc46, &b->post);
	return b->drive_ok;
}

static inline void
venice_wifi_p180_bten_restore(struct venice_wifi_link_saved *saved, bool lock_bus)
{
	if (saved == NULL || !saved->p180_bten.modified) {
		return;
	}
	struct venice_p180_bten_state *b = &saved->p180_bten;
	vm_offset_t bt_wr_va = (vm_offset_t)b->wr_va;
	vm_offset_t bt_obs = (vm_offset_t)b->obs_va;
	if (bt_wr_va == 0) {
		b->modified = false;
		b->restored = true;
		b->rest_ok = false;
		b->ok = false;
		return;
	}
	b->rrc44 = venice_wifi_spmi_write1_rc(&saved->spmi_arb, bt_wr_va, 0x44u, b->pre.r44, lock_bus);
	b->rrc41 = venice_wifi_spmi_write1_rc(&saved->spmi_arb, bt_wr_va, 0x41u, b->pre.r41, lock_bus);
	b->rrc40 = venice_wifi_spmi_write1_rc(&saved->spmi_arb, bt_wr_va, 0x40u, b->pre.r40, lock_bus);
	b->rrc46 = venice_wifi_spmi_write1_rc(&saved->spmi_arb, bt_wr_va, 0x46u, b->pre.r46, lock_bus);
	if (lock_bus) {
		venice_wifi_wait_us(VENICE_P180_BTEN_REST_US, true);
	}
	(void)venice_wifi_spmi_read_bten6(&saved->spmi_arb, bt_obs, &b->rest, lock_bus);
	b->rest_ok = venice_p180_bten_rest_ok(b->rrc40, b->rrc41, b->rrc44, b->rrc46, &b->pre, &b->rest);
	b->ok = b->drive_ok && b->rest_ok;
	b->modified = false;
	b->restored = true;
}

static inline void
venice_wifi_prepare_wlan_en(const struct hakios_board *board, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, const struct venice_wifi_bhi_ops *ops)
{
	uint32_t p172 = (ops != NULL && ops->cbc_wlan_edge) ? venice_p172_sanitize(ops->p172_flags) : 0u;
	bool defer_sol = venice_p172_defer_sol(p172);
	bool low_pre_qmp = venice_p172_low_pre_qmp(p172);
	bool pin_trace = venice_p172_trace_on(p172);
	bool pre_qmp_checked = false;
	bool pre_qmp_low_done = false;
	vm_offset_t obs = 0;

	saved->p172_flags = p172;
	if (pin_trace) {
		if (!rep->p172_trace.initialized) {
			venice_p172_trace_init(&rep->p172_trace);
		}
		if (rep->p172_trace.wk_pre == VENICE_P172_PIN_UNSET) {
			rep->p172_trace.wk_pre = venice_wifi_p172_read_pin(saved->wake_va);
		}
	}

	rep->pmic_pre.xo.ch = -1;
	rep->pmic_pre.s3c_a1a0.ch = -1;
	rep->pmic_post.xo.ch = -1;
	rep->pmic_post.s3c_a1a0.ch = -1;
	if (hakios_spmi_map(&saved->spmi_arb)) {
		venice_wifi_spmi_ro_audit(&saved->spmi_arb, &rep->pmic_pre);
	}

	/* opt-in p172 bit 1: drop WLAN_EN=0x00 before QMP+CX corners (while SOL=0 & S3C0.e=0). */
	if (low_pre_qmp) {
		if (!venice_wifi_wlan_en_read_and_check(board, saved, rep, ops, true, &obs)) {
			if (saved->qmp_audit.stock) {
				saved->qmp_audit.wlan_error = true;
			}
			return;
		}
		pre_qmp_checked = true;
		if (ops != NULL && ops->p180_bten_allow) {
			(void)venice_wifi_p180_bten_drive_low(board, saved, ops);
		} else {
			(void)venice_wifi_p175_bten_drive_low(board, saved, ops);
		}
		if (!(saved->keep_wlen && !saved->cbc_rearmed &&
		      rep->wlan_out == 0x80u && rep->wlan_en_pre == 0x80u)) {
			if (ops && ops->fig && (!ops->fig_guard || !ops->fig_guard(ops->fig))) {
				saved->qmp_audit.wlan_error = true;
				return;
			}
			venice_wifi_wlan_en_drive_low(saved, rep, pin_trace);
			if (saved->qmp_audit.wlan_error) {
				return;
			}
			pre_qmp_low_done = true;
		}
	}

	/* Replicate cnss_aop_pdc_reconfig + cnss_set_cx_mode(0) + cnss_set_cxpc_pdc(1) before host_sol/wlan_en */
	venice_wifi_qmp_prepare_wcn(board, saved, rep);
	if (saved->qmp_audit.enabled && !saved->qmp_ok) return;
	/* Replicate cnss_cx_voltage_corners_init (4 corners on S3C0.v) before host_sol/wlan_en/PCIe power-on */
	if (saved->qmp_audit.fig_board && saved->qmp_ok) {
		if (venice_wifi_cx_corners_init(saved) != 0) {
			saved->qmp_ok = false;
			rep->qmp_ok = false;
			return;
		}
	}
	if (pin_trace) {
		rep->p172_trace.wk_qmp = venice_wifi_p172_read_pin(saved->wake_va);
	}

	if (ops && ops->fig && (!ops->fig_guard || !ops->fig_guard(ops->fig))) {
		saved->qmp_audit.wlan_error = true;
		return;
	}

	if (!defer_sol) {
		venice_wifi_p172_assert_sol(saved, rep, pin_trace);
	}
	if ((saved->spmi_arb.map == 0 || saved->spmi_arb.observer == 0) &&
	    !hakios_spmi_map(&saved->spmi_arb)) {
		return;
	}
	venice_wifi_spmi_ro_audit(&saved->spmi_arb, &rep->pmic_post);
	if (!pre_qmp_checked &&
	    !venice_wifi_wlan_en_read_and_check(board, saved, rep, ops, defer_sol, &obs)) {
		return;
	}
	if (ops != NULL && ops->p180_bten_allow) {
		(void)venice_wifi_p180_bten_drive_low(board, saved, ops);
	} else {
		(void)venice_wifi_p175_bten_drive_low(board, saved, ops);
	}
	if (!pre_qmp_low_done && saved->keep_wlen && !saved->cbc_rearmed &&
	    rep->wlan_out == 0x80u && rep->wlan_en_pre == 0x80u) {
		saved->wlan_en_modified = false;
		saved->wlan_en_kept = true;
		rep->wlan_en_post = rep->wlan_en_pre;
	} else {
		if (!pre_qmp_low_done) {
			venice_wifi_wlan_en_drive_low(saved, rep, pin_trace);
		}
		venice_wifi_wait_us(100000u, true);
		if (ops && ops->fig && (!ops->fig_guard || !ops->fig_guard(ops->fig))) {
			saved->qmp_audit.wlan_error = true;
			return;
		}
		if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x44u, 0x80u, true) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_error = true;
		if (saved->cbc_rearmed && ops && ops->cbc_pre_perst_wait) rep->cbc_wlen_at = now_us();
		if (saved->cbc_clock && !saved->qmp_audit.wlan_error) saved->cbc_clock->wl_high = rep->cbc_wlen_at;
		if (pin_trace) {
			rep->p172_trace.wk_hi = venice_wifi_p172_read_pin(saved->wake_va);
			rep->p172_trace.wsw_hi = venice_wifi_p172_read_pin(saved->wsw_va);
			rep->p172_trace.clkreq_hi = venice_wifi_p172_read_pin(saved->clkreq_va);
		}
		if (!venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x08u, &rep->wlan_st, true) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_error = true;
		if (!venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x40u, &rep->wlan_mode, true) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_error = true;
		if (!venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x44u, &rep->wlan_out, true) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_error = true;
		if (!venice_wifi_spmi_read1(&saved->spmi_arb, obs, 0x46u, &rep->wlan_en_post, true) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_error = true;
	}
	if (defer_sol) {
		venice_wifi_p172_assert_sol(saved, rep, pin_trace);
		if (saved->qmp_audit.stock && (rep->step_sol_cfg != 0x1a00u || rep->step_sol_io != 1u)) {
			saved->qmp_audit.wlan_error = true;
		}
	}
	for (unsigned tick = 0u; tick < 20u; tick++) {
		venice_wifi_wait_us(5000u, true);
		rep->wcn_boot_ms = (tick + 1u) * 5u;
		if (saved->sw_va != 0) {
			rep->post_sw = rd(saved->sw_va + 4u) & 1u;
		}
		if (saved->wsw_va != 0) {
			rep->post_wsw = rd(saved->wsw_va + 4u) & 1u;
		}
		if (tick >= 3u && (saved->qmp_audit.stock ? (rep->post_sw && rep->post_wsw) :
		    (rep->post_sw || rep->post_wsw))) {
			break;
		}
	}
}

static inline uint64_t
venice_wifi_mhi_rd64(vm_offset_t base, uint32_t lo_off, uint32_t hi_off)
{
	uint32_t lo = rd(base + lo_off);
	uint32_t hi = rd(base + hi_off);

	return (uint64_t)lo | ((uint64_t)hi << 32);
}

static inline void
venice_wifi_mhi_wr64(vm_offset_t base, uint32_t lo_off, uint32_t hi_off, uint64_t val)
{
	wr(base + hi_off, (uint32_t)(val >> 32));
	wr(base + lo_off, (uint32_t)val);
}

static inline void
venice_wifi_mhi_wr_db(vm_offset_t db_va, uint64_t val)
{
	hakios_barrier();
	wr(db_va + 4u, (uint32_t)(val >> 32));
	wr(db_va + 0u, (uint32_t)val);
	hakios_barrier();
}

static inline void
venice_wifi_teardown_mhi_regs(struct venice_wifi_link_saved *saved, bool is_leaving,
    struct venice_mhi_exit *trace_exit)
{
	if (saved == NULL || !saved->mhi_mmio_modified || saved->mhi_bar_va == 0) {
		return;
	}
	wr(saved->mhi_bar_va + VENICE_MHI_CTRL, saved->orig_mhi_ctrl | VENICE_MHI_CTRL_RESET_BIT);
	(void)venice_mhi_exit_note(trace_exit, 4u, rd(saved->mhi_bar_va + VENICE_MHI_CTRL));
	for (unsigned ms = 0u; ms < 25u; ms++) {
		if ((venice_mhi_exit_note(trace_exit, 5u, rd(saved->mhi_bar_va + VENICE_MHI_CTRL)) & VENICE_MHI_CTRL_RESET_BIT) == 0u) {
			break;
		}
		if (is_leaving) {
			break;
		}
		venice_wifi_wait_us(1000u, true);
	}
	venice_wifi_mhi_wr64(saved->mhi_bar_va, VENICE_MHI_CCABAP_LOW, VENICE_MHI_CCABAP_HIGH, saved->orig_mhi_ccabap);
	venice_wifi_mhi_wr64(saved->mhi_bar_va, VENICE_MHI_ECABAP_LOW, VENICE_MHI_ECABAP_HIGH, saved->orig_mhi_ecabap);
	venice_wifi_mhi_wr64(saved->mhi_bar_va, VENICE_MHI_CRCBAP_LOW, VENICE_MHI_CRCBAP_HIGH, saved->orig_mhi_crcbap);
	venice_wifi_mhi_wr64(saved->mhi_bar_va, VENICE_MHI_CTRLBASE_LOW, VENICE_MHI_CTRLBASE_HIGH, saved->orig_mhi_ctrlbase);
	venice_wifi_mhi_wr64(saved->mhi_bar_va, VENICE_MHI_CTRLLIMIT_LOW, VENICE_MHI_CTRLLIMIT_HIGH, saved->orig_mhi_ctrllimit);
	venice_wifi_mhi_wr64(saved->mhi_bar_va, VENICE_MHI_DATABASE_LOW, VENICE_MHI_DATABASE_HIGH, saved->orig_mhi_database);
	venice_wifi_mhi_wr64(saved->mhi_bar_va, VENICE_MHI_DATALIMIT_LOW, VENICE_MHI_DATALIMIT_HIGH, saved->orig_mhi_datalimit);
	wr(saved->mhi_bar_va + VENICE_MHI_CFG, saved->orig_mhi_cfg);
	wr(saved->mhi_bar_va + VENICE_MHI_CTRL, saved->orig_mhi_ctrl & ~VENICE_MHI_CTRL_RESET_BIT);
	(void)venice_mhi_exit_note(trace_exit, 6u, rd(saved->mhi_bar_va + VENICE_MHI_STATUS));
	saved->mhi_mmio_modified = false;
	saved->mhi6_active = false;
	saved->mhi6_kept = false;
}

static inline void
venice_wifi_teardown_bhi5_regs(struct venice_wifi_link_saved *saved,
    struct venice_mhi_exit *trace_exit)
{
	if (saved == NULL) {
		return;
	}
	if (saved->bhie_regs_modified) {
		if (saved->bhie_va != 0) {
			for (unsigned i = 0u; i < VENICE_BHIE_RXVEC_REGS; i++) {
				wr(saved->bhie_va + VENICE_BHIE_RXVECADDR_LOW + i * 4u, saved->orig_bhie_rx[i]);
			}
			wr(saved->bhie_va + VENICE_BHIE_TXVECADDR_LOW, saved->orig_bhie_tx_lo);
			wr(saved->bhie_va + VENICE_BHIE_TXVECADDR_HIGH, saved->orig_bhie_tx_hi);
			wr(saved->bhie_va + VENICE_BHIE_TXVECSIZE, saved->orig_bhie_tx_sz);
			(void)rd(saved->bhie_va + VENICE_BHIE_TXVECSTATUS);
		}
		saved->bhie_regs_modified = false;
	}
	if (saved->bhi_regs_modified) {
		if (saved->bhi_va != 0) {
			wr(saved->bhi_va + VENICE_BHI_INTVEC, saved->orig_bhi_intvec);
			wr(saved->bhi_va + VENICE_BHI_IMGADDR_LOW, saved->orig_bhi_img_lo);
			wr(saved->bhi_va + VENICE_BHI_IMGADDR_HIGH, saved->orig_bhi_img_hi);
			wr(saved->bhi_va + VENICE_BHI_IMGSIZE, saved->orig_bhi_imgsz);
			if (!saved->bhi_tx_done) {
				wr(saved->bhi_va + VENICE_BHI_STATUS, saved->orig_bhi_status);
			}
			uint32_t vec_readback = venice_mhi_exit_note(trace_exit, 7u, rd(saved->bhi_va + VENICE_BHI_INTVEC));
			if (trace_exit) {
				trace_exit->vec_saved_ones = saved->orig_bhi_intvec == UINT32_MAX;
				trace_exit->vec_match = saved->orig_bhi_intvec == vec_readback;
			}
		}
		saved->bhi_regs_modified = false;
	}
}

struct venice_wifi_smmu_wr_ctx {
	void   (*trace_wr)(const char *reg, uint32_t off, uint32_t val, uint32_t id, uint32_t wait_ms);
	uint32_t wait_ms;
	struct venice_wifi_link_saved *cbc_td;
};

static inline bool
venice_cbc_delay_default(bool explicit_smmu, bool explicit_bhi, bool explicit_td,
    uint32_t smmu_ms, uint32_t bhi_ms, uint32_t trace_ms, uint32_t trace_step_opt)
{
	return !explicit_smmu && !explicit_bhi && !explicit_td &&
	    smmu_ms == 25u && bhi_ms == 25u && trace_ms == 50u && !trace_step_opt;
}

static inline uint32_t
venice_cbc_td_trace_wait(const struct venice_wifi_smmu_wr_ctx *ctx)
{
	struct venice_wifi_link_saved *s = ctx->cbc_td;
	if (!s || !s->cbc_clock || !s->cbc_clock->bt_ready || s->cbc_clock->keep_trace_wait)
		return ctx->wait_ms;
	struct venice_cbc_clock *clock = s->cbc_clock;
	const struct venice_qmp_audit *q = &s->qmp_audit;
	/* A failure at any point latches the original delay for the remainder
	 * of this teardown. The real claim remains after all SMMU cleanup. */
	if (ctx->wait_ms != 25u || s->cbc_vote_phase != 1u || !s->cbc_vote_owner || s->cbc_held ||
	    !clock->cal || !clock->off_req || !clock->off_end || !clock->down_rst ||
	    !clock->down_cx || !clock->down_sol || !s->active ||
	    !s->smmu_active || s->smmu_active2 || s->smmu_active_dl || !s->smmu_cb_programmed ||
	    !s->smmu_va || !s->smmu_cb_va || s->smmu_mode_bypass || s->smmu_actlr_wr ||
	    s->smmu_match != 8u || s->smmu_cb != 6u || s->bhi5_teardown_mismatch || s->qrtr_timeout ||
	    !s->vrm_ok || s->vrm_cfg != 31u || s->vrm_voted_mask != 0x7eu || !s->vrm_post_unvoted ||
	    !s->rf_clk_voted || !s->vrm_l6k_voted || !s->cbc_rsc_match || !s->keep_wlen ||
	    !s->wlan_en_kept || s->wlan_en_modified ||
	    !q->enabled || !q->stock || !q->fig_board || !q->managed ||
	    !q->perst_low || !q->sol_low || !q->collapse_done || q->outstanding || q->retained ||
	    q->failure || q->wlan_error || q->wlan_release_error || q->unvote_error ||
	    !q->cancelled || q->cancelled() ||
	    !clock->bt_ready(s->tcs_offset, s->rf_clk_addr, s->vrm_l6k_addr, s->vrm_addrs)) {
		clock->keep_trace_wait = true;
		return ctx->wait_ms;
	}
	return 0u;
}

static inline uint32_t
venice_wifi_smmu_rd(vm_offset_t addr)
{
	uint32_t val;

	hakios_barrier();
	val = rd(addr);
	hakios_barrier();
	return val;
}

static inline void
venice_wifi_smmu_wr(vm_offset_t addr, uint32_t val)
{
	hakios_barrier();
	wr(addr, val);
	hakios_barrier();
}

struct venice_wifi_mmio_trace_ctx {
	void   (*trace_acc)(bool is_write, const char *reg, uint32_t off, uint32_t val, uint32_t wait_ms);
	uint32_t wait_ms;
	bool     trace_reads;
};

static inline void
venice_wifi_traced_wr32(const struct venice_wifi_mmio_trace_ctx *ctx, vm_offset_t addr,
    const char *reg_name, uint32_t off, uint32_t val)
{
	if (ctx != NULL && ctx->trace_acc != NULL) {
		ctx->trace_acc(true, reg_name, off, val, ctx->wait_ms);
	}
	hakios_barrier();
	wr(addr, val);
	hakios_barrier();
}

static inline uint32_t
venice_wifi_traced_rd32(const struct venice_wifi_mmio_trace_ctx *ctx, vm_offset_t addr,
    const char *reg_name, uint32_t off)
{
	uint32_t val;

	if (ctx != NULL && ctx->trace_reads && ctx->trace_acc != NULL) {
		ctx->trace_acc(false, reg_name, off, 0u, ctx->wait_ms);
	}
	hakios_barrier();
	val = rd(addr);
	hakios_barrier();
	return val;
}

static inline void
venice_wifi_smmu_wr_traced(const struct venice_wifi_smmu_wr_ctx *ctx, vm_offset_t addr,
    const char *reg_name, uint32_t id, uint32_t off, uint32_t val)
{
	if (ctx != NULL && ctx->trace_wr != NULL) {
		ctx->trace_wr(reg_name, off, val, id, venice_cbc_td_trace_wait(ctx));
	}
	venice_wifi_smmu_wr(addr, val);
}

static inline void
venice_wifi_smmu_cb_tbi_sync(const struct venice_wifi_smmu_wr_ctx *ctx, vm_offset_t cb_va,
    uint32_t cb, uint32_t cb_off_base, bool poll_sync, bool is_teardown)
{
	venice_wifi_smmu_wr_traced(ctx, cb_va + SMMU_CB_FSR,
	    is_teardown ? "td_cb_fsr" : "cb_fsr", cb, cb_off_base + SMMU_CB_FSR, SMMU_FSR_ALL);
	venice_wifi_smmu_wr_traced(ctx, cb_va + SMMU_CB_TLBIASID,
	    is_teardown ? "td_cb_tlbiasid" : "cb_tlbiasid", cb, cb_off_base + SMMU_CB_TLBIASID, cb);
	venice_wifi_smmu_wr_traced(ctx, cb_va + SMMU_CB_TLBSYNC,
	    is_teardown ? "td_cb_tlbsync" : "cb_tlbsync", cb, cb_off_base + SMMU_CB_TLBSYNC, 1u);
	if (poll_sync) {
		bool done = venice_wifi_poll_mask(cb_va + SMMU_CB_TLBSTATUS, 1u, 0u, 1000u);
		if (!done && is_teardown && ctx && ctx->cbc_td && ctx->cbc_td->cbc_clock)
			ctx->cbc_td->cbc_clock->keep_trace_wait = true;
	}
}

static inline bool
venice_wifi_smmu_setup_gr1_stage1(const struct venice_wifi_smmu_wr_ctx *ctx, vm_offset_t smmu_va,
    uint32_t page, uint32_t cb, bool allow_s2_cbar_fb, bool has_cbar_ovr, uint32_t cbar_ovr,
    bool has_cba2r_ovr, uint32_t cba2r_ovr, uint32_t *rd_cbar_out, uint32_t *rd_cba2r_out)
{
	uint32_t rd_cba2r, rd_cbar;
	uint32_t cba2r_val = has_cba2r_ovr ? cba2r_ovr : SMMU_CBA2R_64_BIT;
	uint32_t cbar_val = has_cbar_ovr ? cbar_ovr : SMMU_CBAR_STAGE_1;

	venice_wifi_smmu_wr_traced(ctx, smmu_va + page + (uint32_t)SMMU_CBA2R(cb),
	    "gr1_cba2r", cb, page + (uint32_t)SMMU_CBA2R(cb), cba2r_val);
	venice_wifi_smmu_wr_traced(ctx, smmu_va + page + (uint32_t)SMMU_CBAR(cb),
	    "gr1_cbar", cb, page + (uint32_t)SMMU_CBAR(cb), cbar_val);
	rd_cba2r = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBA2R(cb));
	rd_cbar = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBAR(cb));
	if (allow_s2_cbar_fb && !has_cbar_ovr &&
	    (rd_cba2r & SMMU_CBA2R_64_BIT) != 0u && (rd_cbar & 0x30000u) != 0x10000u) {
		venice_wifi_smmu_wr_traced(ctx, smmu_va + page + (uint32_t)SMMU_CBAR(cb),
		    "gr1_cbar_s2", cb, page + (uint32_t)SMMU_CBAR(cb), VENICE_SMMU_CBAR_BYPASS_S2);
		rd_cbar = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBAR(cb));
	}
	if (rd_cbar_out != NULL) {
		*rd_cbar_out = rd_cbar;
	}
	if (rd_cba2r_out != NULL) {
		*rd_cba2r_out = rd_cba2r;
	}
	return (rd_cba2r & SMMU_CBA2R_64_BIT) != 0u && (rd_cbar & 0x30000u) == 0x10000u;
}

static inline void
venice_wifi_smmu_handle_cb_deny(bool in_gr1_pass, uint32_t cb, uint32_t scan_max,
    bool *gr1_skip_to_last, bool *need_abort)
{
	if (!in_gr1_pass) {
		return;
	}
	if (scan_max > 1u && cb != scan_max - 1u) {
		*gr1_skip_to_last = true;
	} else {
		*need_abort = true;
	}
}

/** Free host/low_io DMA data buffers (SBL/vec/MHI/AMSS) while preserving SMMU page tables. */
static inline void
venice_wifi_release_dma_slot(struct venice_wifi_link_saved *saved, void **buf_p, size_t *sz_p,
    bool *contig_p, bool *low_io_p, uint64_t *pa_p)
{
	if (*buf_p != NULL) {
		if (low_io_p != NULL && *low_io_p) {
			venice_wifi_io_zero(*buf_p, *sz_p);
		} else if (contig_p != NULL && *contig_p && saved->contig_free_fn != NULL) {
			saved->contig_free_fn(*buf_p, *sz_p);
		} else if (saved->dma_free_fn != NULL) {
			saved->dma_free_fn(*buf_p, *sz_p);
		}
		*buf_p = NULL;
	}
	if (sz_p != NULL) {
		*sz_p = 0u;
	}
	if (contig_p != NULL) {
		*contig_p = false;
	}
	if (low_io_p != NULL) {
		*low_io_p = false;
	}
	if (pa_p != NULL) {
		*pa_p = 0ULL;
	}
}

static inline void
venice_wifi_free_dma_bufs_only(struct venice_wifi_link_saved *saved)
{
	if (saved == NULL) {
		return;
	}
	for (unsigned i = 0u; i < saved->wlfw_seg_cnt && i < VENICE_WCN_MAX_WLFW_SEGS; i++) {
		venice_wifi_release_dma_slot(saved, &saved->wlfw_seg_bufs[i], &saved->wlfw_seg_sz[i],
		    &saved->wlfw_seg_is_contig[i], &saved->wlfw_seg_is_low_io[i], &saved->wlfw_seg_pa[i]);
		saved->wlfw_seg_iova[i] = 0ULL;
	}
	saved->wlfw_seg_cnt = 0u;
	saved->wlfw_next_iova = 0ULL;
	saved->s1_active = false;
	saved->pt_used_l3_cnt = 0u;
	saved->s1_iova_root = 0ULL;
	saved->s1_pte_attr = 0ULL;
	venice_wifi_release_dma_slot(saved, &saved->amss_buf, &saved->amss_buf_sz,
	    &saved->amss_is_contig, &saved->amss_is_low_io, &saved->amss_dma_pa);
	venice_wifi_release_dma_slot(saved, &saved->sbl_buf, &saved->sbl_buf_sz,
	    &saved->sbl_is_contig, &saved->sbl_is_low_io, &saved->sbl_dma_pa);
	venice_wifi_release_dma_slot(saved, &saved->vec_page, &saved->vec_page_sz,
	    &saved->vec_is_contig, &saved->vec_is_low_io, &saved->vec_dma_pa);
	venice_wifi_release_dma_slot(saved, &saved->mhi_dma_buf, &saved->mhi_dma_sz,
	    &saved->mhi_dma_is_contig, &saved->mhi_dma_is_low_io, &saved->mhi_dma_pa);
	saved->mhi_iova_base = 0ULL;
	venice_wifi_release_dma_slot(saved, &saved->ipcr_dma_buf, &saved->ipcr_dma_sz,
	    &saved->ipcr_dma_is_contig, &saved->ipcr_dma_is_low_io, &saved->ipcr_dma_pa);
	saved->ipcr_dma_iova = 0ULL;
	saved->ipcr_rx_queued = false;
}

static inline void
venice_wifi_teardown_bhi5_smmu_and_mem(struct venice_wifi_link_saved *saved, bool is_leaving)
{
	bool allow_sleep = !is_leaving;

	if (saved == NULL) {
		return;
	}
	if (saved->smmu_active || saved->smmu_active2 || saved->smmu_active_dl) {
		struct venice_wifi_smmu_wr_ctx td_ctx = {
			.trace_wr = saved->trace_smmu_wr,
			.wait_ms  = is_leaving ? 0u : saved->trace_smmu_wr_ms,
			.cbc_td = allow_sleep ? saved : NULL,
		};

		if (!is_leaving) {
			lck_mtx_lock(&hakios_smmu_lock);
		}
		if (saved->smmu_va != 0) {
			uint32_t page = saved->smmu_pages_bytes != 0u ? saved->smmu_pages_bytes : 4096u;
			uint32_t pages = saved->smmu_pages_cnt != 0u ? saved->smmu_pages_cnt : 128u;
			bool primary_taken_over = false;

			if (saved->smmu_active_dl) {
				bool dl_foreign = false;
				if (saved->owned_smr_dl != 0u) {
					uint32_t cur_dl = venice_wifi_smmu_rd(
					    saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match_dl));
					if ((cur_dl & (1u << 31)) != 0u && cur_dl != saved->owned_smr_dl) {
						dl_foreign = true;
						saved->bhi5_teardown_mismatch = true;
					}
				}
				if (!dl_foreign) {
					venice_wifi_smmu_wr_traced(&td_ctx,
					    saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match_dl),
					    "td_smr", saved->smmu_match_dl, (uint32_t)SMMU_SMR(saved->smmu_match_dl),
					    saved->orig_smr_dl);
					venice_wifi_smmu_wr_traced(&td_ctx,
					    saved->smmu_va + (uint32_t)SMMU_S2CR(saved->smmu_match_dl),
					    "td_s2cr", saved->smmu_match_dl, (uint32_t)SMMU_S2CR(saved->smmu_match_dl),
					    saved->orig_s2cr_dl);
					if (venice_wifi_smmu_rd(saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match_dl)) !=
					    saved->orig_smr_dl) {
						saved->bhi5_teardown_mismatch = true;
					}
					hakios_barrier();
				}
			}
			if (saved->smmu_active2) {
				bool s2_foreign = false;
				if (saved->owned_smr2 != 0u) {
					uint32_t cur2 = venice_wifi_smmu_rd(
					    saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match2));
					if ((cur2 & (1u << 31)) != 0u && cur2 != saved->owned_smr2) {
						s2_foreign = true;
						saved->bhi5_teardown_mismatch = true;
					}
				}
				if (!s2_foreign) {
					venice_wifi_smmu_wr_traced(&td_ctx,
					    saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match2),
					    "td_smr", saved->smmu_match2, (uint32_t)SMMU_SMR(saved->smmu_match2),
					    saved->orig_smr2);
					venice_wifi_smmu_wr_traced(&td_ctx,
					    saved->smmu_va + (uint32_t)SMMU_S2CR(saved->smmu_match2),
					    "td_s2cr", saved->smmu_match2, (uint32_t)SMMU_S2CR(saved->smmu_match2),
					    saved->orig_s2cr2);
					if (venice_wifi_smmu_rd(saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match2)) !=
					    saved->orig_smr2) {
						saved->bhi5_teardown_mismatch = true;
					}
					hakios_barrier();
				}
			}
			if (saved->smmu_active) {
				if (saved->owned_smr != 0u) {
					uint32_t cur = venice_wifi_smmu_rd(
					    saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match));
					if ((cur & (1u << 31)) != 0u && cur != saved->owned_smr) {
						primary_taken_over = true;
						saved->bhi5_teardown_mismatch = true;
					}
				}
				if (!primary_taken_over) {
					venice_wifi_smmu_wr_traced(&td_ctx,
					    saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match),
					    "td_smr", saved->smmu_match, (uint32_t)SMMU_SMR(saved->smmu_match),
					    saved->orig_smr);
					venice_wifi_smmu_wr_traced(&td_ctx,
					    saved->smmu_va + (uint32_t)SMMU_S2CR(saved->smmu_match),
					    "td_s2cr", saved->smmu_match, (uint32_t)SMMU_S2CR(saved->smmu_match),
					    saved->orig_s2cr);
					if (venice_wifi_smmu_rd(saved->smmu_va + (uint32_t)SMMU_SMR(saved->smmu_match)) !=
					    saved->orig_smr) {
						saved->bhi5_teardown_mismatch = true;
					}
					hakios_barrier();
				}
			}
			if (saved->smmu_cb_programmed && !primary_taken_over) {
				if (saved->smmu_cb_va != 0) {
					uint32_t cb_off_base = (pages + saved->smmu_cb) * page;

					/* Zero GR1 writes on teardown (d1y parity: restore only CB + SMR/S2CR) */
					venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_SCTLR,
					    "td_cb_sctlr", saved->smmu_cb, cb_off_base + SMMU_CB_SCTLR,
					    0u);
					if (saved->smmu_actlr_wr) {
						venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_ACTLR,
						    "td_cb_actlr", saved->smmu_cb, cb_off_base + SMMU_CB_ACTLR,
						    saved->orig_cb_actlr);
					}
					if (!saved->smmu_mode_bypass) {
						venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_TTBR0,
						    "td_cb_ttbr0_lo", saved->smmu_cb, cb_off_base + SMMU_CB_TTBR0,
						    saved->orig_cb_ttbr0_lo);
						venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_TTBR0 + 4u,
						    "td_cb_ttbr0_hi", saved->smmu_cb, cb_off_base + SMMU_CB_TTBR0 + 4u,
						    saved->orig_cb_ttbr0_hi);
						venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_TTBR1,
						    "td_cb_ttbr1_lo", saved->smmu_cb, cb_off_base + SMMU_CB_TTBR1, 0u);
						venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_TTBR1 + 4u,
						    "td_cb_ttbr1_hi", saved->smmu_cb, cb_off_base + SMMU_CB_TTBR1 + 4u, 0u);
						venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_TCR,
						    "td_cb_tcr", saved->smmu_cb, cb_off_base + SMMU_CB_TCR,
						    saved->orig_cb_tcr);
						venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_TCR2,
						    "td_cb_tcr2", saved->smmu_cb, cb_off_base + SMMU_CB_TCR2,
						    saved->orig_cb_tcr2);
						venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_MAIR0,
						    "td_cb_mair0", saved->smmu_cb, cb_off_base + SMMU_CB_MAIR0,
						    saved->orig_cb_mair0);
					}
					venice_wifi_smmu_cb_tbi_sync(&td_ctx, saved->smmu_cb_va, saved->smmu_cb,
					    cb_off_base, !is_leaving, true);
					venice_wifi_smmu_wr_traced(&td_ctx, saved->smmu_cb_va + SMMU_CB_SCTLR,
					    "td_cb_sctlr", saved->smmu_cb, cb_off_base + SMMU_CB_SCTLR,
					    saved->orig_cb_sctlr);
					if (venice_wifi_smmu_rd(saved->smmu_cb_va + SMMU_CB_SCTLR) != saved->orig_cb_sctlr) {
						saved->bhi5_teardown_mismatch = true;
					}
					hakios_barrier();
				}
			}
			(void)page;
		}
		saved->smmu_active = false;
		saved->smmu_active2 = false;
		saved->smmu_active_dl = false;
		saved->smmu_cb_programmed = false;
		saved->smmu_mode_bypass = false;
		saved->smmu_actlr_wr = false;
		if (!is_leaving) {
			lck_mtx_unlock(&hakios_smmu_lock);
		}
	}
	if (saved->bdf_sid_saved && saved->parf_va != 0) {
		for (uint32_t i = 0u; i < VENICE_PARF_BDF_TO_SID_SLOTS; i++) {
			wr(saved->parf_va + VENICE_PARF_BDF_TO_SID_TABLE + i * 4u,
			    saved->orig_bdf_table[i]);
		}
		wr(saved->parf_va + VENICE_PARF_BDF_TO_SID_CFG, saved->orig_bdf_cfg);
		(void)rd(saved->parf_va + VENICE_PARF_BDF_TO_SID_CFG);
		saved->bdf_sid_saved = false;
	}
	/* An unjoined QRTR worker cannot justify releasing backing or page tables.
	 * PERST, translation restoration, QMP and rail cleanup still follow their
	 * normal paths. Do not treat a late worker exit as a release receipt. */
	if (!is_leaving && !saved->qrtr_timeout && (saved->dma_free_fn != NULL || saved->contig_free_fn != NULL ||
	    saved->sbl_is_low_io || saved->amss_is_low_io || saved->vec_is_low_io ||
	    saved->mhi_dma_is_low_io)) {
		venice_wifi_free_dma_bufs_only(saved);
		for (unsigned i = 0u; i < saved->pt_page_cnt && i < VENICE_WCN_MAX_PT_PAGES; i++) {
			if (saved->pt_pages[i] != NULL) {
				if (saved->pt_is_contig[i] && saved->contig_free_fn != NULL) {
					saved->contig_free_fn(saved->pt_pages[i], saved->pt_sizes[i]);
				} else if (saved->dma_free_fn != NULL) {
					saved->dma_free_fn(saved->pt_pages[i], saved->pt_sizes[i]);
				}
				saved->pt_pages[i] = NULL;
				saved->pt_sizes[i] = 0u;
				saved->pt_is_contig[i] = false;
			}
		}
		saved->pt_page_cnt = 0u;
	}
	(void)allow_sleep;
}

static inline void
venice_wifi_teardown_bhi5(struct venice_wifi_link_saved *saved, bool is_leaving)
{
	venice_wifi_teardown_mhi_regs(saved, is_leaving, NULL);
	venice_wifi_teardown_bhi5_regs(saved, NULL);
	venice_wifi_teardown_bhi5_smmu_and_mem(saved, is_leaving);
}

static inline bool
venice_wifi_should_stop(bool (*stop_fn)(void))
{
	return stop_fn != NULL && stop_fn();
}

static inline void
venice_wifi_pause_stoppable(uint32_t ms, bool (*stop_fn)(void))
{
	for (uint32_t waited = 0u; waited < ms; ) {
		uint32_t chunk = (ms - waited) > 20u ? 20u : (ms - waited);

		if (venice_wifi_should_stop(stop_fn)) {
			return;
		}
		venice_wifi_wait_us(chunk * 1000u, true);
		waited += chunk;
	}
}

static inline void
venice_wifi_emit_stage(void (*trace_stage)(unsigned, const struct venice_wifi_link_report *, uint32_t, uint64_t),
    uint32_t ms, bool (*stop_fn)(void), unsigned stage, const struct venice_wifi_link_report *rep,
    uint32_t aux0, uint64_t aux1)
{
	if (trace_stage != NULL) {
		trace_stage(stage, rep, aux0, aux1);
	}
	if (ms != 0u) {
		venice_wifi_pause_stoppable(ms, stop_fn);
	}
}

static inline void
venice_wifi_restore_iatu_in(struct venice_wifi_link_saved *saved)
{
	if (saved == NULL || !saved->iatu_in_saved || saved->iatu_va == 0) {
		return;
	}
	for (unsigned r = 0u; r < 4u; r++) {
		vm_offset_t reg = saved->iatu_va + VENICE_IATU_IN_OFF(r);

		wr(reg + VENICE_IATU_REGION_CTRL_2, 0u);
		(void)rd(reg + VENICE_IATU_REGION_CTRL_2);
		wr(reg + VENICE_IATU_LBAR, saved->orig_iatu_in_lbar[r]);
		wr(reg + VENICE_IATU_UBAR, saved->orig_iatu_in_ubar[r]);
		wr(reg + VENICE_IATU_LAR, saved->orig_iatu_in_lar[r]);
		wr(reg + VENICE_IATU_LTAR, saved->orig_iatu_in_ltar[r]);
		wr(reg + VENICE_IATU_UTAR, saved->orig_iatu_in_utar[r]);
		wr(reg + VENICE_IATU_REGION_CTRL_1, saved->orig_iatu_in_ctrl1[r]);
		wr(reg + VENICE_IATU_REGION_CTRL_2, saved->orig_iatu_in_ctrl2[r]);
		(void)rd(reg + VENICE_IATU_REGION_CTRL_2);
	}
	saved->iatu_in_saved = false;
}

static inline void
venice_wifi_restore_ep_msi_and_parf4a0(struct venice_wifi_link_saved *saved, bool ep_alive,
    struct venice_mhi_exit *trace_exit)
{
	if (saved == NULL) {
		return;
	}
	if (saved->ep_msi_saved && ep_alive && saved->cfg0_va != 0 && saved->ep_msi_cap_off != 0u) {
		uint32_t off = saved->ep_msi_cap_off;
		bool is_64 = ((saved->orig_ep_msi_ctrl >> 16) & (1u << 7)) != 0u;

		wr(saved->cfg0_va + off, saved->orig_ep_msi_ctrl & ~(1u << 16));
		wr(saved->cfg0_va + off + 0x04u, saved->orig_ep_msi_addr_lo);
		if (is_64) {
			wr(saved->cfg0_va + off + 0x08u, saved->orig_ep_msi_addr_hi);
			wr(saved->cfg0_va + off + 0x0cu, saved->orig_ep_msi_data);
		} else {
			wr(saved->cfg0_va + off + 0x08u, saved->orig_ep_msi_data);
		}
		wr(saved->cfg0_va + off, saved->orig_ep_msi_ctrl);
		(void)venice_mhi_exit_note(trace_exit, 3u, rd(saved->cfg0_va + off));
	}
	saved->ep_msi_saved = false;
	if (saved->parf_4a0_saved && saved->parf_va != 0) {
		wr(saved->parf_va + VENICE_PARF_BDF_CHANGE_HALT, saved->orig_parf_4a0);
		(void)rd(saved->parf_va + VENICE_PARF_BDF_CHANGE_HALT);
		saved->parf_4a0_saved = false;
	}
	if (saved->wlaon_pwr_saved && ep_alive && !saved->ipcr_bar_lost && saved->mhi_bar_va != 0 && saved->mhi_win_va != 0) {
		uint32_t orig_rm = rd(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG);
		uint32_t win = VENICE_WCN_REG_WLAON_PWR_CTRL >> 19;
		uint32_t off = VENICE_WCN_REG_WLAON_PWR_CTRL & 0x7ffffu;

		if (orig_rm != 0xffffffffu) {
			wr(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG, 0x40000000u | win);
			(void)rd(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG);
			wr(saved->mhi_win_va + off, saved->orig_wlaon_pwr);
			(void)rd(saved->mhi_win_va + off);
			wr(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG, orig_rm);
			(void)rd(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG);
		}
		saved->wlaon_pwr_saved = false;
	}
}

static inline void
venice_wifi_restore_l1_side(vm_offset_t cfg_va, struct venice_wifi_l1_saved *l1, bool alive)
{
	if (l1 == NULL || !l1->saved) {
		return;
	}
	if (alive && cfg_va != 0) {
		if (l1->l1ss_off != 0u) {
			wr(cfg_va + l1->l1ss_off + VENICE_PCI_L1SS_CTL1_OFF, l1->orig_l1ss_ctl1);
		}
		if (l1->pcie_off != 0u) {
			wr(cfg_va + l1->pcie_off + VENICE_PCI_EXP_DEVCTL2_OFF, l1->orig_devctl2);
			wr(cfg_va + l1->pcie_off + VENICE_PCI_EXP_LNKCTL_OFF, l1->orig_lnkctl);
		}
		(void)rd(cfg_va + VENICE_PCI_COMMAND);
	}
	l1->saved = false;
}

static inline void
venice_wifi_teardown_link(struct venice_wifi_link_saved *saved, bool is_leaving)
{
	bool allow_sleep = !is_leaving;

	bool link_alive_td = true;

	if (saved == NULL || !saved->active) {
		if (saved != NULL && saved->p175_bten.modified) {
			venice_wifi_p175_bten_restore(saved, allow_sleep);
		}
		if (saved != NULL && saved->p180_bten.modified) {
			venice_wifi_p180_bten_restore(saved, allow_sleep);
		}
		return;
	}
	if (is_leaving && __atomic_load_n(&saved->endpoint_retired,__ATOMIC_ACQUIRE)) goto endpoint_done;
	struct venice_mhi_exit *trace_exit = (!is_leaving && saved->cbc_clock) ?
	    &saved->cbc_clock->mhi_exit : NULL;
	if (saved->dbi_va != 0) {
		uint32_t elbi_td = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);

		if (elbi_td == 0xffffffffu || (elbi_td & VENICE_ELBI_XMLH_LINK_UP) == 0u) {
			link_alive_td = false;
		}
	}
	if (saved->ipcr_ep_lost) {
		/* An endpoint completion timeout can occur with ELBI LINK_UP still set.
		 * Leave the endpoint alone. PERST# precedes releasing DMA buffers below. */
		link_alive_td = false;
	}
	/* 1. Clear EP Bus Master Enable before MHI/BHI cleanup so EP halts all DMA cleanly */
	if (link_alive_td && saved->mhi_probe_active && saved->cfg0_va != 0) {
		uint32_t cmd_now = venice_mhi_exit_note(trace_exit, 1u, rd(saved->cfg0_va + VENICE_PCI_COMMAND));

		if (cmd_now == 0xffffffffu) {
			link_alive_td = false;
		} else if ((cmd_now & VENICE_PCI_CMD_MASTER) != 0u) {
			wr(saved->cfg0_va + VENICE_PCI_COMMAND, cmd_now & ~VENICE_PCI_CMD_MASTER);
			(void)venice_mhi_exit_note(trace_exit, 2u, rd(saved->cfg0_va + VENICE_PCI_COMMAND));
		}
	}
	venice_wifi_restore_l1_side(saved->cfg0_va, &saved->ep_l1, link_alive_td);
	venice_wifi_restore_l1_side(saved->dbi_va, &saved->rc_l1, saved->dbi_va != 0);
	venice_wifi_restore_ep_msi_and_parf4a0(saved, link_alive_td, trace_exit);
	venice_wifi_restore_iatu_in(saved);
	/* A live root port can outlast the BAR. Still stop DMA and restore reachable
	 * PCI configuration, but do not reset MHI or restore BHI through a lost BAR. */
	if (trace_exit)
		trace_exit->skip = (uint8_t)((!link_alive_td ? 1u : 0u) | (saved->ipcr_bar_lost ? 2u : 0u) |
		    (!saved->mhi_mmio_modified ? 4u : 0u) | (!saved->mhi_bar_va ? 8u : 0u) |
		    (saved->ipcr_ep_lost ? 16u : 0u));
	if (link_alive_td && !saved->ipcr_bar_lost) {
		venice_wifi_teardown_mhi_regs(saved, is_leaving, trace_exit);
	} else {
		saved->mhi_mmio_modified = false;
		saved->mhi6_active = false;
		saved->mhi6_kept = false;
	}
	if (saved->bhi_regs_modified) {
		bool ep_alive = link_alive_td && !saved->ipcr_bar_lost;

		if (ep_alive && saved->mhi_probe_active && saved->cfg0_va != 0) {
			uint32_t cmd_chk = rd(saved->cfg0_va + VENICE_PCI_COMMAND);

			if (cmd_chk == 0xffffffffu || (cmd_chk & VENICE_PCI_CMD_MEMORY) == 0u) {
				ep_alive = false;
			}
		}
		if (ep_alive) {
			venice_wifi_teardown_bhi5_regs(saved, trace_exit);
		} else {
			saved->bhi_regs_modified = false;
			saved->bhie_regs_modified = false;
		}
	}
	if (allow_sleep && saved->p180_pass == 1u && saved->p180_btstep_cb != NULL) {
		saved->p180_btstep_cb(saved, VENICE_P180_STEP_POST_MHI_RST, allow_sleep);
	}
	if (saved->mhi_probe_active) {
		if (link_alive_td && saved->cfg0_va != 0) {
			/* Restore EP DEVCTL, BAR0 & disable EP PCI_COMMAND = 0 before PERST# LOW */
			if (saved->ep_devctl_saved && saved->ep_pcie_cap_off != 0u) {
				wr(saved->cfg0_va + saved->ep_pcie_cap_off + 0x08u, saved->orig_ep_devctl);
				saved->ep_devctl_saved = false;
			}
			wr(saved->cfg0_va + VENICE_PCI_BAR0, saved->orig_ep_bar0_lo);
			if (saved->orig_ep_bar0_64) {
				wr(saved->cfg0_va + VENICE_PCI_BAR0_HI, saved->orig_ep_bar0_hi);
			}
			wr(saved->cfg0_va + VENICE_PCI_COMMAND, 0u);
			(void)venice_mhi_exit_note(trace_exit, 8u, rd(saved->cfg0_va + VENICE_PCI_COMMAND));
		}
		saved->ep_devctl_saved = false;
		if (saved->dbi_va != 0) {
			if (saved->rc_bctl_saved) {
				wr(saved->dbi_va + VENICE_DBI_BAR0, saved->orig_rc_bar0);
				wr(saved->dbi_va + VENICE_DBI_BAR1, saved->orig_rc_bar1);
				wr(saved->dbi_va + VENICE_DBI_BRIDGE_CTRL, saved->orig_rc_bctl);
				wr(saved->dbi_va + VENICE_DBI_DEV_CTRL_STATUS, saved->orig_rc_devctl);
				saved->rc_bctl_saved = false;
			}
			if (saved->rc_ack_aspm_saved) {
				wr(saved->dbi_va + VENICE_DBI_ACK_F_ASPM_CTRL, saved->orig_rc_ack_aspm);
				saved->rc_ack_aspm_saved = false;
			}
			wr(saved->dbi_va + VENICE_DBI_COMMAND, saved->orig_rc_cmd);
			wr(saved->dbi_va + VENICE_DBI_BUS_NUMBERS, saved->orig_rc_bus);
			wr(saved->dbi_va + VENICE_DBI_MEM_BASE_LIMIT, saved->orig_rc_mem);
			wr(saved->dbi_va + VENICE_DBI_PREF_BASE_LIMIT, saved->orig_rc_pref);
			wr(saved->dbi_va + VENICE_DBI_PREF_BASE_UPPER, saved->orig_rc_pref_bu);
			wr(saved->dbi_va + VENICE_DBI_PREF_LIMIT_UPPER, saved->orig_rc_pref_lu);
			(void)rd(saved->dbi_va + VENICE_DBI_COMMAND);
		}
		saved->rc_bctl_saved = false;
		if (saved->iatu_va != 0) {
			vm_offset_t r1 = saved->iatu_va + VENICE_IATU_R1_OFF;

			wr(r1 + VENICE_IATU_REGION_CTRL_2, 0u);
			(void)rd(r1 + VENICE_IATU_REGION_CTRL_2);
			wr(r1 + VENICE_IATU_REGION_CTRL_1, saved->orig_iatu1_ctrl1);
			wr(r1 + VENICE_IATU_LBAR, saved->orig_iatu1_lbar);
			wr(r1 + VENICE_IATU_UBAR, saved->orig_iatu1_ubar);
			wr(r1 + VENICE_IATU_LAR, saved->orig_iatu1_lar);
			wr(r1 + VENICE_IATU_LTAR, saved->orig_iatu1_ltar);
			wr(r1 + VENICE_IATU_UTAR, saved->orig_iatu1_utar);
			wr(r1 + VENICE_IATU_REGION_CTRL_2, saved->orig_iatu1_ctrl2);
			(void)rd(r1 + VENICE_IATU_REGION_CTRL_2);
		}
		saved->mhi_probe_active = false;
	}
	if (saved->iatu_active && saved->iatu_va != 0) {
		wr(saved->iatu_va + VENICE_IATU_REGION_CTRL_2, saved->orig_iatu_ctrl2);
		wr(saved->iatu_va + VENICE_IATU_REGION_CTRL_1, saved->orig_iatu_ctrl1);
		saved->iatu_active = false;
	}
	/* Assert PERST# LOW + 5 ms settle BEFORE restoring S2CR/SMR and disabling CB_SCTLR/CBAR */
	if (saved->perst_saved && saved->perst_va != 0) {
		wr(saved->perst_va + 4u, 0u);
		if (saved->cbc_clock && allow_sleep) saved->cbc_clock->down_rst = now_us();
		venice_wifi_wait_us(5000u, allow_sleep);
	}
	if (saved->qmp_audit.stock) {
		/* Observe the original assertion before restoring any pin or DMA
		 * state. No reset retries and no endpoint access from here. */
		struct venice_qmp_audit *a = &saved->qmp_audit;
		a->perst_low = venice_cx_perst(saved, false);
		if (!a->perst_low) {
			(void)venice_cx_stop(a, "reset_unconfirmed");
			/* DMA quiescence cannot be established. Keep the backing
			 * allocation and translation intact for this boot. */
			a->retained = true;
			venice_wifi_p175_bten_restore(saved, allow_sleep);
			venice_wifi_p180_bten_restore(saved, allow_sleep);
			saved->active = false;
			return;
		}
		if (saved->qmp_cxpc_on && !a->failure && !a->outstanding) {
			a->retiring = true;
			if (allow_sleep && venice_wifi_qmp_send(saved, venice_wcn_pdc_init_msgs[13], true)) {
				saved->qmp_cxpc_on = false;
				if (saved->cbc_clock && allow_sleep) saved->cbc_clock->down_cx = now_us();
			} else if (!allow_sleep) {
				(void)venice_cx_stop(a, "no_sleep");
			}
		}
		/* SOL is host-owned after the ordinary WLAN enable. Keep the
		 * existing low restore value and wait while reset remains low. */
		if (saved->sol_saved && saved->sol_va && saved->qmp_ok) {
			if (rd(saved->sol_va) == 0x1a00u && saved->orig_sol_io == 0u) {
				wr(saved->sol_va + 4u, saved->orig_sol_io);
				if (saved->cbc_clock && allow_sleep) saved->cbc_clock->down_sol = now_us();
				venice_wifi_wait_us(2000u, allow_sleep);
				a->sol_low = rd(saved->sol_va) == 0x1a00u && rd(saved->sol_va + 4u) == 0u;
				if (a->sol_low) wr(saved->sol_va, saved->orig_sol_cfg);
			}
			if (!a->sol_low) (void)venice_cx_stop(a, "sol_unconfirmed");
			saved->sol_saved = false;
		}
	}
	if (!is_leaving && saved->trace_td_stage != NULL) {
		venice_wifi_emit_stage(saved->trace_td_stage, saved->trace_td_ms, saved->trace_td_stop,
		    101u, NULL, 0u, 0ULL);
	}
	venice_wifi_teardown_bhi5_smmu_and_mem(saved, is_leaving);
	__atomic_store_n(&saved->endpoint_retired,true,__ATOMIC_RELEASE);
endpoint_done:
	/* Power down QMP PHY BEFORE PARF_PHY_CTRL isolation (matching msm_pcie_disable) */
	if (saved->phy_active && saved->phy_va != 0) {
		wr(saved->phy_va + VENICE_PHY_PWR_DOWN_OFF, 0u);
		saved->phy_active = false;
	}
	if (saved->parf_active && saved->parf_va != 0) {
		wr(saved->parf_va + VENICE_PARF_LTSSM, saved->orig_parf_ltssm);
		wr(saved->parf_va + VENICE_PARF_LTSSM_LEGACY, saved->orig_parf_ltssm_legacy | 1u);
		if (saved->ecam_blocker_saved) {
			for (unsigned i = 0u; i < 10u; i++) {
				wr(saved->parf_va + VENICE_PARF_ECAM_B0_LO + i * 4u, saved->orig_parf_ecam[i]);
			}
			saved->ecam_blocker_saved = false;
		}
		wr(saved->parf_va + VENICE_PARF_CLKREQ_CESTA, saved->orig_parf_cesta);
		wr(saved->parf_va + VENICE_PARF_INT_ALL_2_TYPE, saved->orig_parf_int2_type);
		wr(saved->parf_va + VENICE_PARF_INT_ALL_MASK, saved->orig_parf_int_mask);
		wr(saved->parf_va + VENICE_PARF_IATU_BASE_ADDR_HI, saved->orig_parf_638);
		wr(saved->parf_va + VENICE_PARF_IATU_BASE_ADDR, saved->orig_parf_634);
		wr(saved->parf_va + VENICE_PARF_CESTA_35C, saved->orig_parf_35c);
		wr(saved->parf_va + VENICE_PARF_CESTA_358, saved->orig_parf_358);
		wr(saved->parf_va + VENICE_PARF_DBI_BASE_ADDR_HI, saved->orig_parf_354);
		wr(saved->parf_va + VENICE_PARF_DBI_BASE_ADDR, saved->orig_parf_350);
		wr(saved->parf_va + VENICE_PARF_AXI_HALT_V2, saved->orig_parf_axi_halt);
		wr(saved->parf_va + VENICE_PARF_MHI_CLK_RST, saved->orig_parf_mhi_clk);
		wr(saved->parf_va + VENICE_PARF_SYS_CTRL, saved->orig_parf_sys_ctrl);
		wr(saved->parf_va + VENICE_PARF_PM_CTRL, saved->orig_parf_pm_ctrl);
		wr(saved->parf_va + VENICE_PARF_PHY_CTRL, saved->orig_parf_phy_ctrl | 1u);
		wr(saved->parf_va + VENICE_PARF_DEVICE_TYPE, saved->orig_parf_dev_type);
		saved->parf_active = false;
	}
	if (saved->pipe_mux_saved && saved->power.gcc_va != 0) {
		wr(saved->power.gcc_va + VENICE_GCC_PCIE0_PIPE_MUX, saved->orig_pipe_mux);
		saved->pipe_mux_saved = false;
	}
	if (saved->aux_rcg_saved && saved->power.gcc_va != 0) {
		if (saved->phy_aux_cfg_modified) {
			wr(saved->power.gcc_va + VENICE_GCC_PCIE0_PHY_AUX_CFG, saved->orig_phy_aux_cfg);
			wr(saved->power.gcc_va + VENICE_GCC_PCIE0_PHY_AUX_CMD,
			    rd(saved->power.gcc_va + VENICE_GCC_PCIE0_PHY_AUX_CMD) | VENICE_GCC_RCG_UPDATE_BIT);
			(void)venice_wifi_poll_mask(saved->power.gcc_va + VENICE_GCC_PCIE0_PHY_AUX_CMD,
			    VENICE_GCC_RCG_UPDATE_BIT, 0u, 500u);
			saved->phy_aux_cfg_modified = false;
		}
		if (saved->aux_cfg_modified) {
			wr(saved->power.gcc_va + VENICE_GCC_PCIE0_AUX_CFG, saved->orig_aux_cfg);
			wr(saved->power.gcc_va + VENICE_GCC_PCIE0_AUX_CMD,
			    rd(saved->power.gcc_va + VENICE_GCC_PCIE0_AUX_CMD) | VENICE_GCC_RCG_UPDATE_BIT);
			(void)venice_wifi_poll_mask(saved->power.gcc_va + VENICE_GCC_PCIE0_AUX_CMD,
			    VENICE_GCC_RCG_UPDATE_BIT, 0u, 500u);
			saved->aux_cfg_modified = false;
		}
		saved->aux_rcg_saved = false;
	}
	/* Pulse GCC_PCIE0_BCR reset BEFORE collapsing clocks/GDSCs (msm_pcie_disable cleanup) */
	if (!is_leaving && saved->trace_td_stage != NULL) {
		venice_wifi_emit_stage(saved->trace_td_stage, saved->trace_td_ms, saved->trace_td_stop,
		    102u, NULL, 0u, 0ULL);
	}
	if (saved->bcr_saved && saved->power.gcc_va != 0) {
		wr(saved->power.gcc_va + VENICE_GCC_PCIE0_BCR, saved->orig_bcr_pcie | 1u);
		(void)rd(saved->power.gcc_va + VENICE_GCC_PCIE0_BCR);
		venice_wifi_wait_us(20u, allow_sleep);
		wr(saved->power.gcc_va + VENICE_GCC_PCIE0_BCR, saved->orig_bcr_pcie);
		wr(saved->power.gcc_va + VENICE_GCC_PCIE0_PHY_PIPE_BCR, saved->orig_bcr_pipe);
		wr(saved->power.gcc_va + VENICE_GCC_PCIE0_PHY_BCR, saved->orig_bcr_phy);
		wr(saved->power.gcc_va + VENICE_GCC_PCIE0_PHY_NOCSR_BCR, saved->orig_bcr_nocsr);
		wr(saved->power.gcc_va + VENICE_GCC_PCIE0_LINK_DOWN_BCR, saved->orig_bcr_ldn);
		saved->bcr_saved = false;
	}
	venice_wifi_teardown_gcc(&saved->power);
	if (!is_leaving && saved->trace_td_stage != NULL) {
		venice_wifi_emit_stage(saved->trace_td_stage, saved->trace_td_ms, saved->trace_td_stop,
		    103u, NULL, 0u, 0ULL);
	}
	if (saved->tcsr_saved && saved->tcsr_va != 0) {
		wr(saved->tcsr_va + VENICE_TCSR_PCIE0_CLKREF_OFF, saved->orig_tcsr_clkref);
		(void)rd(saved->tcsr_va + VENICE_TCSR_PCIE0_CLKREF_OFF);
		if (saved->cbc_clock && allow_sleep) saved->cbc_clock->down_ref = now_us();
		saved->tcsr_saved = false;
	}
	if (saved->perst_saved && saved->perst_va != 0) {
		wr(saved->perst_va + 4u, saved->orig_perst_io);
		wr(saved->perst_va, saved->orig_perst_cfg);
		saved->perst_saved = false;
	}
	if (saved->clkreq_saved && saved->clkreq_va != 0) {
		wr(saved->clkreq_va + 4u, saved->orig_clkreq_io);
		wr(saved->clkreq_va, saved->orig_clkreq_cfg);
		saved->clkreq_saved = false;
	}
	venice_wifi_d01_restore(saved);
	/* Retain the pre-existing cleanup exclusively on the legacy path. */
	if (!saved->qmp_audit.stock && saved->qmp_cxpc_on) {
		bool cleared = venice_wifi_qmp_send(saved, "{class: wlan_pdc, ss: bb, res: S3C0.e, enable: 0, vlvl: 16}",
		    allow_sleep);
		if (!saved->qmp_audit.enabled || cleared) saved->qmp_cxpc_on = false;
	}
	if (!saved->qmp_audit.stock && saved->sol_saved && saved->sol_va != 0) {
		wr(saved->sol_va + 4u, saved->orig_sol_io);
		wr(saved->sol_va, saved->orig_sol_cfg);
		saved->sol_saved = false;
		venice_wifi_wait_us(2000u, allow_sleep);
	}
	if (saved->wlan_en_modified && saved->wlan_wr_va != 0) {
		if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x44u, 0x00u, allow_sleep) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_release_error = true;
		if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x46u, 0x00u, allow_sleep) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_release_error = true;
		venice_wifi_wait_us(allow_sleep ? 15000u : 2000u, allow_sleep);
	}
	if (allow_sleep && saved->p180_pass == 1u && saved->p180_btstep_cb != NULL) {
		saved->p180_btstep_cb(saved, VENICE_P180_STEP_POST_PCIE_PERST, allow_sleep);
	}
	venice_wifi_vrm_unvote(saved, allow_sleep);
	venice_wifi_p175_bten_restore(saved, allow_sleep);
	venice_wifi_p180_bten_restore(saved, allow_sleep);
	/* Keep WLAN_EN LOW after BHI upload unless wifi_restore_wlan_en=1; and only restore after rails are off */
	if (saved->wlan_en_modified && saved->wlan_wr_va != 0) {
		if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x40u, saved->orig_wlan_mode, allow_sleep) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_release_error = true;
		if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x41u, saved->orig_wlan_vin, allow_sleep) && saved->qmp_audit.stock)
			saved->qmp_audit.wlan_release_error = true;
		if (!saved->bhi_cold_keep_wlan_en || saved->restore_wlan_en) {
			if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x44u, saved->orig_wlan_out, allow_sleep) && saved->qmp_audit.stock)
				saved->qmp_audit.wlan_release_error = true;
			if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x46u, saved->orig_wlan_en, allow_sleep) && saved->qmp_audit.stock)
				saved->qmp_audit.wlan_release_error = true;
		}
		saved->wlan_en_modified = false;
		venice_wifi_wait_us(1000u, allow_sleep);
	}
	if (allow_sleep && saved->p180_pass == 1u && saved->p180_btstep_cb != NULL) {
		saved->p180_btstep_cb(saved, VENICE_P180_STEP_POST_VRM_OFF, allow_sleep);
	}
	saved->p180_btstep_cb = NULL;
	saved->trace_td_stage = NULL;
	saved->trace_td_stop = NULL;
	saved->trace_td_ms = 0u;
	saved->active = false;
	saved->did_teardown = true;
}

static inline void
venice_wifi_program_parf_iatu_cfg0(vm_offset_t parf_va, vm_offset_t iatu_va, struct venice_wifi_link_saved *saved)
{
	uint64_t blocker_b = VENICE_PCIE0_DBI_BASE + 0x1000ULL;
	uint64_t blocker_l = VENICE_PCIE0_DBI_BASE + 0x0fffffULL;

	saved->iatu_va = iatu_va;
	saved->orig_iatu_ctrl1 = rd(iatu_va + VENICE_IATU_REGION_CTRL_1);
	saved->orig_iatu_ctrl2 = rd(iatu_va + VENICE_IATU_REGION_CTRL_2);
	saved->iatu_active = true;
	for (unsigned i = 0u; i < 10u; i++) {
		saved->orig_parf_ecam[i] = rd(parf_va + VENICE_PARF_ECAM_B0_LO + i * 4u);
	}
	saved->ecam_blocker_saved = true;

	wr(iatu_va + VENICE_IATU_REGION_CTRL_2, 0u);
	(void)rd(iatu_va + VENICE_IATU_REGION_CTRL_2);
	wr(iatu_va + VENICE_IATU_REGION_CTRL_1, VENICE_IATU_TYPE_CFG0);
	wr(iatu_va + VENICE_IATU_LBAR, (uint32_t)VENICE_PCIE0_CFG0_BASE);
	wr(iatu_va + VENICE_IATU_UBAR, (uint32_t)(VENICE_PCIE0_CFG0_BASE >> 32));
	wr(iatu_va + VENICE_IATU_LAR, 0x001fffffu);
	wr(iatu_va + VENICE_IATU_REGION_CTRL_2, VENICE_IATU_CFG_SHIFT_ENABLE);
	(void)rd(iatu_va + VENICE_IATU_REGION_CTRL_2);

	wr(parf_va + VENICE_PARF_ECAM_BASE, (uint32_t)VENICE_PCIE0_DBI_BASE);
	wr(parf_va + VENICE_PARF_ECAM_BASE_HI, (uint32_t)(VENICE_PCIE0_DBI_BASE >> 32));
	wr(parf_va + VENICE_PARF_ECAM_B0_LO, (uint32_t)blocker_b);
	wr(parf_va + VENICE_PARF_ECAM_B0_HI, (uint32_t)(blocker_b >> 32));
	wr(parf_va + VENICE_PARF_ECAM_B1_LO, (uint32_t)blocker_b);
	wr(parf_va + VENICE_PARF_ECAM_B1_HI, (uint32_t)(blocker_b >> 32));
	wr(parf_va + VENICE_PARF_ECAM_L0_LO, (uint32_t)blocker_l);
	wr(parf_va + VENICE_PARF_ECAM_L0_HI, (uint32_t)(blocker_l >> 32));
	wr(parf_va + VENICE_PARF_ECAM_L1_LO, (uint32_t)blocker_l);
	wr(parf_va + VENICE_PARF_ECAM_L1_HI, (uint32_t)(blocker_l >> 32));
	wr(parf_va + VENICE_PARF_SYS_CTRL,
	    rd(parf_va + VENICE_PARF_SYS_CTRL) | VENICE_PARF_SYS_CTRL_ECAM_SHIFT |
	    (saved->disable_parf_b28 ? 0u : VENICE_PARF_SYS_CTRL_BIT28));
	(void)rd(parf_va + VENICE_PARF_SYS_CTRL);
}

static inline uint32_t
venice_wifi_find_ep_cap_off(vm_offset_t cfg0_va, uint8_t target_cap)
{
	uint32_t cap_off;

	if (cfg0_va == 0) {
		return 0u;
	}
	cap_off = rd(cfg0_va + 0x34u) & 0xfcu;
	for (unsigned i = 0u; i < 48u && cap_off >= 0x40u && cap_off <= 0xf4u; i++) {
		uint32_t hdr = rd(cfg0_va + cap_off);
		uint32_t next;

		if (hdr == 0u || hdr == 0xffffffffu) {
			return 0u;
		}
		if ((hdr & 0xffu) == target_cap) {
			return cap_off;
		}
		next = (hdr >> 8) & 0xfcu;
		if (next == 0u || next == cap_off) {
			return 0u;
		}
		cap_off = next;
	}
	return 0u;
}

static inline uint32_t
venice_wifi_find_ep_pcie_devctl(vm_offset_t cfg0_va)
{
	uint32_t cap_off = venice_wifi_find_ep_cap_off(cfg0_va, VENICE_PCI_CAP_ID_PCIE);

	return (cap_off != 0u) ? rd(cfg0_va + cap_off + 0x08u) : 0u;
}

static inline void
venice_wifi_ensure_tcxo_rcg(vm_offset_t cmd_va, vm_offset_t cfg_va, uint32_t *orig_cfg_out,
    uint32_t *step_cfg_out, bool *modified_out)
{
	uint32_t orig_cfg = rd(cfg_va);

	*orig_cfg_out = orig_cfg;
	*step_cfg_out = orig_cfg;
	*modified_out = false;
	if ((orig_cfg & VENICE_GCC_RCG_SRC_DIV_MASK) != 0u) {
		wr(cfg_va, orig_cfg & ~VENICE_GCC_RCG_SRC_DIV_MASK);
		wr(cmd_va, rd(cmd_va) | VENICE_GCC_RCG_UPDATE_BIT);
		(void)venice_wifi_poll_mask(cmd_va, VENICE_GCC_RCG_UPDATE_BIT, 0u, 500u);
		*modified_out = true;
		*step_cfg_out = rd(cfg_va);
	}
}

static inline void
venice_wifi_dbi_pre_perst_class_rev(vm_offset_t dbi_va)
{
	wr(dbi_va + VENICE_DBI_MISC_CTRL_1, rd(dbi_va + VENICE_DBI_MISC_CTRL_1) | 1u);
	wr(dbi_va + VENICE_DBI_CLASS_REV, (rd(dbi_va + VENICE_DBI_CLASS_REV) & 0xffu) | 0x06040000u);
	wr(dbi_va + VENICE_DBI_MISC_CTRL_1, rd(dbi_va + VENICE_DBI_MISC_CTRL_1) & ~1u);
}

static inline void
venice_wifi_dbi_pre_perst_lws(vm_offset_t dbi_va)
{
	wr(dbi_va + VENICE_DBI_LWS_CTRL, rd(dbi_va + VENICE_DBI_LWS_CTRL) | 0x20u);
}

static inline void
venice_wifi_dbi_pre_perst_init(vm_offset_t dbi_va)
{
	/* Match msm_pcie_enable_link pre-PERST sequence: only DBI+0x008 (CLASS_REV) and DBI+0x714 |= 0x20 */
	venice_wifi_dbi_pre_perst_class_rev(dbi_va);
	venice_wifi_dbi_pre_perst_lws(dbi_va);
}

static inline uint32_t
venice_wifi_find_ext_cap_win(vm_offset_t cfg_base, uint32_t win_sz, uint16_t cap_id)
{
	uint32_t off = VENICE_DBI_EXT_CAP_START;

	if (cfg_base == 0) {
		return 0u;
	}
	for (unsigned i = 0u; i < 480u && off >= VENICE_DBI_EXT_CAP_START && off + 4u <= win_sz; i++) {
		uint32_t hdr = rd(cfg_base + off);
		uint32_t next;

		if (hdr == 0u || hdr == 0xffffffffu) {
			return 0u;
		}
		if ((hdr & 0xffffu) == cap_id) {
			return off;
		}
		next = (hdr >> 20) & 0xffcu;
		if (next == 0u || next == off) {
			return 0u;
		}
		off = next;
	}
	return 0u;
}

static inline uint32_t
venice_wifi_find_ext_cap(vm_offset_t dbi_va, uint16_t cap_id)
{
	return venice_wifi_find_ext_cap_win(dbi_va, VENICE_PCIE0_DBI_SIZE, cap_id);
}

static inline void
venice_wifi_apply_no_l1_side(const struct venice_wifi_mmio_trace_ctx *ctx, vm_offset_t cfg_va,
    uint32_t win_sz, struct venice_wifi_l1_saved *l1, bool disable_l1, const char *tag_prefix,
    uint32_t *lctl_out, uint32_t *l1ss_out)
{
	uint32_t pcie_off, l1ss_off;

	if (lctl_out != NULL) {
		*lctl_out = 0u;
	}
	if (l1ss_out != NULL) {
		*l1ss_out = 0u;
	}
	if (cfg_va == 0) {
		return;
	}
	pcie_off = venice_wifi_find_ep_cap_off(cfg_va, VENICE_PCI_CAP_ID_PCIE);
	l1ss_off = venice_wifi_find_ext_cap_win(cfg_va, win_sz, VENICE_PCI_EXT_CAP_ID_L1SS);
	if (disable_l1 && l1 != NULL && (pcie_off != 0u || l1ss_off != 0u)) {
		if (!l1->saved) {
			l1->pcie_off = pcie_off;
			l1->l1ss_off = l1ss_off;
			l1->orig_lnkctl = (pcie_off != 0u) ? rd(cfg_va + pcie_off + VENICE_PCI_EXP_LNKCTL_OFF) : 0u;
			l1->orig_devctl2 = (pcie_off != 0u) ? rd(cfg_va + pcie_off + VENICE_PCI_EXP_DEVCTL2_OFF) : 0u;
			l1->orig_l1ss_ctl1 = (l1ss_off != 0u) ? rd(cfg_va + l1ss_off + VENICE_PCI_L1SS_CTL1_OFF) : 0u;
			l1->saved = true;
		}
		if (l1ss_off != 0u && l1->orig_l1ss_ctl1 != 0xffffffffu &&
		    (l1->orig_l1ss_ctl1 & VENICE_PCI_L1SS_CTL1_MASK) != 0u) {
			char nbuf[24];

			snprintf(nbuf, sizeof(nbuf), "%s_l1ss", tag_prefix);
			venice_wifi_traced_wr32(ctx, cfg_va + l1ss_off + VENICE_PCI_L1SS_CTL1_OFF,
			    nbuf, l1ss_off + VENICE_PCI_L1SS_CTL1_OFF,
			    l1->orig_l1ss_ctl1 & ~VENICE_PCI_L1SS_CTL1_MASK);
		}
		if (pcie_off != 0u && l1->orig_devctl2 != 0xffffffffu &&
		    (l1->orig_devctl2 & VENICE_PCI_EXP_DEVCTL2_LTR_EN) != 0u) {
			char nbuf[24];

			snprintf(nbuf, sizeof(nbuf), "%s_ltr", tag_prefix);
			venice_wifi_traced_wr32(ctx, cfg_va + pcie_off + VENICE_PCI_EXP_DEVCTL2_OFF,
			    nbuf, pcie_off + VENICE_PCI_EXP_DEVCTL2_OFF,
			    l1->orig_devctl2 & ~VENICE_PCI_EXP_DEVCTL2_LTR_EN);
		}
		if (pcie_off != 0u && l1->orig_lnkctl != 0xffffffffu &&
		    (l1->orig_lnkctl & VENICE_PCI_EXP_LNKCTL_ASPM_MASK) != 0u) {
			char nbuf[24];

			snprintf(nbuf, sizeof(nbuf), "%s_lctl", tag_prefix);
			venice_wifi_traced_wr32(ctx, cfg_va + pcie_off + VENICE_PCI_EXP_LNKCTL_OFF,
			    nbuf, pcie_off + VENICE_PCI_EXP_LNKCTL_OFF,
			    l1->orig_lnkctl & ~VENICE_PCI_EXP_LNKCTL_ASPM_MASK);
		}
		(void)rd(cfg_va + VENICE_PCI_COMMAND);
	}
	if (lctl_out != NULL && pcie_off != 0u) {
		*lctl_out = rd(cfg_va + pcie_off + VENICE_PCI_EXP_LNKCTL_OFF);
	}
	if (l1ss_out != NULL && l1ss_off != 0u) {
		*l1ss_out = rd(cfg_va + l1ss_off + VENICE_PCI_L1SS_CTL1_OFF);
	}
}

static inline void
venice_wifi_dbi_post_perst_init(vm_offset_t dbi_va, struct venice_wifi_link_report *rep)
{
	uint32_t lcap = rd(dbi_va + VENICE_DBI_LINK_CAP);
	uint32_t max_speed = lcap & 0xfu;
	uint32_t secpci;

	/* Match msm_pcie_enable_link post-PERST sequence */
	wr(dbi_va + VENICE_DBI_GEN2_CTRL, (rd(dbi_va + VENICE_DBI_GEN2_CTRL) & ~0x1f00u) | 0x100u);
	if (max_speed >= 3u) {
		for (uint32_t gen = 2u; gen < max_speed && gen <= 5u; gen++) {
			uint32_t rate_bits = (gen - 2u) << 24;

			wr(dbi_va + VENICE_DBI_GEN3_RELATED,
			    (rd(dbi_va + VENICE_DBI_GEN3_RELATED) & ~0x03000000u) | rate_bits);
			wr(dbi_va + VENICE_DBI_GEN3_EQ_CTRL2, rd(dbi_va + VENICE_DBI_GEN3_EQ_CTRL2) & 0xff0000ffu);
			wr(dbi_va + VENICE_DBI_GEN3_RELATED, rd(dbi_va + VENICE_DBI_GEN3_RELATED) & ~1u);
		}
		secpci = venice_wifi_find_ext_cap(dbi_va, VENICE_PCI_EXT_CAP_ID_SECPCI);
		if (secpci != 0u) {
			wr(dbi_va + VENICE_DBI_MISC_CTRL_1, rd(dbi_va + VENICE_DBI_MISC_CTRL_1) | 1u);
			wr(dbi_va + secpci + 0x0cu, 0x55555555u);
			if (((lcap >> 4) & 0x3fu) >= 3u) {
				wr(dbi_va + secpci + 0x10u, 0x55555555u);
			}
			wr(dbi_va + VENICE_DBI_MISC_CTRL_1, rd(dbi_va + VENICE_DBI_MISC_CTRL_1) & ~1u);
			rep->secpci_cap = secpci;
			rep->secpci_eq = rd(dbi_va + secpci + 0x0cu);
		}
	}
	/*
	 * SM8950 DT has no qcom,target-link-width, so msm_pcie_enable_link preserves
	 * PORT_LINK_CTRL[21:16]=3 (x2 / auto-lane-flip capable) and LINK_CAP[9:4]=2.
	 * Only apply MAX_READ_REQ_SIZE=5 in DEV_CTRL_STATUS[14:12].
	 */
	wr(dbi_va + VENICE_DBI_DEV_CTRL_STATUS, (rd(dbi_va + VENICE_DBI_DEV_CTRL_STATUS) & ~0x7000u) | 0x5000u);

	rep->step_lcap = rd(dbi_va + VENICE_DBI_LINK_CAP);
	rep->step_pctl = rd(dbi_va + VENICE_DBI_PORT_LINK_CTRL);
	rep->dbi_78 = rd(dbi_va + VENICE_DBI_DEV_CTRL_STATUS);
	rep->dbi_80c = rd(dbi_va + VENICE_DBI_GEN2_CTRL);
	rep->dbi_890 = rd(dbi_va + VENICE_DBI_GEN3_RELATED);
	rep->dbi_8a8 = rd(dbi_va + VENICE_DBI_GEN3_EQ_CTRL2);
}

static inline void
venice_wifi_probe_cesta_ro(struct venice_wifi_link_report *rep)
{
	vm_offset_t va = ml_io_map((vm_offset_t)VENICE_PCIE_CRM_SM_PAGE_BASE, VENICE_PCIE_CRM_SM_PAGE_SIZE);

	if (va == 0) {
		return;
	}
	rep->cesta_ro_ok = true;
	rep->crm_common_ver = rd(va + VENICE_CRM_COMMON_VER_OFF);
	rep->sm_pwr_ctrl = rd(va + VENICE_PCIE_SM_PWR_CTRL_OFF);
	rep->sm_pwr_mask = rd(va + VENICE_PCIE_SM_PWR_MASK_OFF);
	rep->sm_start = rd(va + VENICE_PCIE_SM_START_OFF);
	rep->sm_status = rd(va + VENICE_PCIE_SM_STATUS_OFF);
}

static inline void
venice_wifi_probe_bar0_mhi(struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep)
{
	vm_offset_t dbi_va = saved->dbi_va;
	vm_offset_t cfg0_va = saved->cfg0_va;
	vm_offset_t iatu_va = saved->iatu_va;
	vm_offset_t r1 = iatu_va + VENICE_IATU_R1_OFF;
	uint32_t mask_lo, mask_hi = 0xffffffffu;
	bool is_64, is_pref;
	uint64_t mask64, bar_size, bar_pa = 0ULL, bar_end;
	uint32_t win16;
	vm_offset_t bar_va;

	rep->mhi_probe_ran = true;
	rep->bar_status = "not_run";
	rep->bar_type = "none";
	rep->mhi_status_str = "skipped";
	rep->bhi_status_str = "skipped";

	if (dbi_va == 0 || cfg0_va == 0 || iatu_va == 0) {
		rep->bar_status = "missing_va";
		return;
	}

	/* Save original EP BAR0/CMD, RC bridge windows/CMD, and iATU Region 1 before touching anything */
	saved->orig_ep_cmd = rep->ep_cmd_sts & 0xffffu;
	saved->orig_ep_bar0_lo = rd(cfg0_va + VENICE_PCI_BAR0);
	saved->orig_ep_bar0_hi = rd(cfg0_va + VENICE_PCI_BAR0_HI);
	saved->orig_rc_cmd = rd(dbi_va + VENICE_DBI_COMMAND) & 0xffffu;
	rep->rc_cmd_pre = saved->orig_rc_cmd;
	saved->orig_rc_bus = rd(dbi_va + VENICE_DBI_BUS_NUMBERS);
	saved->orig_rc_mem = rd(dbi_va + VENICE_DBI_MEM_BASE_LIMIT);
	saved->orig_rc_pref = rd(dbi_va + VENICE_DBI_PREF_BASE_LIMIT);
	saved->orig_rc_pref_bu = rd(dbi_va + VENICE_DBI_PREF_BASE_UPPER);
	saved->orig_rc_pref_lu = rd(dbi_va + VENICE_DBI_PREF_LIMIT_UPPER);
	saved->orig_iatu1_ctrl1 = rd(r1 + VENICE_IATU_REGION_CTRL_1);
	saved->orig_iatu1_ctrl2 = rd(r1 + VENICE_IATU_REGION_CTRL_2);
	saved->orig_iatu1_lbar = rd(r1 + VENICE_IATU_LBAR);
	saved->orig_iatu1_ubar = rd(r1 + VENICE_IATU_UBAR);
	saved->orig_iatu1_lar = rd(r1 + VENICE_IATU_LAR);
	saved->orig_iatu1_ltar = rd(r1 + VENICE_IATU_LTAR);
	saved->orig_iatu1_utar = rd(r1 + VENICE_IATU_UTAR);

	/* Ensure EP memory decode is disabled while sizing BAR0 */
	wr(cfg0_va + VENICE_PCI_COMMAND, saved->orig_ep_cmd & ~VENICE_PCI_CMD_MEMORY);
	(void)rd(cfg0_va + VENICE_PCI_COMMAND);
	wr(cfg0_va + VENICE_PCI_BAR0, 0xffffffffu);
	mask_lo = rd(cfg0_va + VENICE_PCI_BAR0);
	rep->bar0_mask_raw = mask_lo;

	if (mask_lo == 0u || mask_lo == 0xffffffffu || (mask_lo & 1u) != 0u) {
		wr(cfg0_va + VENICE_PCI_BAR0, saved->orig_ep_bar0_lo);
		wr(cfg0_va + VENICE_PCI_COMMAND, saved->orig_ep_cmd);
		rep->bar_status = "bar0_invalid";
		return;
	}

	is_64 = ((mask_lo & 0x6u) == 0x4u);
	is_pref = ((mask_lo & 0x8u) != 0u);
	saved->orig_ep_bar0_64 = is_64;
	rep->bar_type = is_64 ? (is_pref ? "mem64p" : "mem64") : (is_pref ? "mem32p" : "mem32");

	if (is_64) {
		wr(cfg0_va + VENICE_PCI_BAR0_HI, 0xffffffffu);
		mask_hi = rd(cfg0_va + VENICE_PCI_BAR0_HI);
	}
	mask64 = ((uint64_t)mask_hi << 32) | (uint64_t)(mask_lo & ~0xfull);
	bar_size = (~mask64) + 1ULL;
	rep->bar0_size = bar_size;

	if (bar_size < VENICE_BAR_PROBE_MAP_SIZE || (bar_size & (bar_size - 1ULL)) != 0ULL) {
		wr(cfg0_va + VENICE_PCI_BAR0, saved->orig_ep_bar0_lo);
		if (is_64) {
			wr(cfg0_va + VENICE_PCI_BAR0_HI, saved->orig_ep_bar0_hi);
		}
		wr(cfg0_va + VENICE_PCI_COMMAND, saved->orig_ep_cmd);
		rep->bar_status = "bar0_bad_size";
		return;
	}

	/* Place BAR0 in SM8950 PCIe0 DT aperture matching BAR type: MEM64 for 64-bit prefetchable, else MEM32 */
	if (is_64 && is_pref) {
		uint64_t cand64 = (VENICE_PCIE0_MEM64_BASE + bar_size - 1ULL) & ~(bar_size - 1ULL);

		if (cand64 >= VENICE_PCIE0_MEM64_BASE &&
		    cand64 + bar_size <= VENICE_PCIE0_MEM64_BASE + VENICE_PCIE0_MEM64_SIZE) {
			bar_pa = cand64;
		}
	}
	if (bar_pa == 0ULL) {
		uint64_t cand32 = (VENICE_PCIE0_MEM32_BASE + bar_size - 1ULL) & ~(bar_size - 1ULL);

		if (cand32 >= VENICE_PCIE0_MEM32_BASE &&
		    cand32 + bar_size <= VENICE_PCIE0_MEM32_BASE + VENICE_PCIE0_MEM32_SIZE) {
			bar_pa = cand32;
		} else if (is_64) {
			uint64_t cand64 = (VENICE_PCIE0_MEM64_BASE + bar_size - 1ULL) & ~(bar_size - 1ULL);

			if (cand64 >= VENICE_PCIE0_MEM64_BASE &&
			    cand64 + bar_size <= VENICE_PCIE0_MEM64_BASE + VENICE_PCIE0_MEM64_SIZE) {
				bar_pa = cand64;
			}
		}
	}
	if (bar_pa == 0ULL) {
		wr(cfg0_va + VENICE_PCI_BAR0, saved->orig_ep_bar0_lo);
		if (is_64) {
			wr(cfg0_va + VENICE_PCI_BAR0_HI, saved->orig_ep_bar0_hi);
		}
		wr(cfg0_va + VENICE_PCI_COMMAND, saved->orig_ep_cmd);
		rep->bar_status = "bar0_no_space";
		return;
	}

	rep->bar0_pa = bar_pa;
	bar_end = bar_pa + bar_size - 1ULL;
	saved->mhi_probe_active = true;

	/* Assign EP BAR0 */
	wr(cfg0_va + VENICE_PCI_BAR0, (uint32_t)bar_pa);
	if (is_64) {
		wr(cfg0_va + VENICE_PCI_BAR0_HI, (uint32_t)(bar_pa >> 32));
	}
	(void)rd(cfg0_va + VENICE_PCI_BAR0);

	/* Configure RC Type 1 bridge bus numbers & memory window covering BAR0 */
	wr(dbi_va + VENICE_DBI_BUS_NUMBERS, (saved->orig_rc_bus & 0xff000000u) | 0x00010100u);
	win16 = ((uint32_t)((bar_end >> 16) & 0xfff0u) << 16) | (uint32_t)((bar_pa >> 16) & 0xfff0u);
	if (is_pref) {
		wr(dbi_va + VENICE_DBI_MEM_BASE_LIMIT, 0x0000fff0u);
		wr(dbi_va + VENICE_DBI_PREF_BASE_LIMIT, win16 | (is_64 ? 0x00010001u : 0u));
		wr(dbi_va + VENICE_DBI_PREF_BASE_UPPER, (uint32_t)(bar_pa >> 32));
		wr(dbi_va + VENICE_DBI_PREF_LIMIT_UPPER, (uint32_t)(bar_end >> 32));
	} else {
		wr(dbi_va + VENICE_DBI_MEM_BASE_LIMIT, win16);
		wr(dbi_va + VENICE_DBI_PREF_BASE_LIMIT, 0x0000fff0u);
		wr(dbi_va + VENICE_DBI_PREF_BASE_UPPER, 0u);
		wr(dbi_va + VENICE_DBI_PREF_LIMIT_UPPER, 0u);
	}

	/* Program iATU Outbound Region 1 for 1:1 MEM translation to BAR0 */
	wr(r1 + VENICE_IATU_REGION_CTRL_2, 0u);
	(void)rd(r1 + VENICE_IATU_REGION_CTRL_2);
	wr(r1 + VENICE_IATU_REGION_CTRL_1, VENICE_IATU_TYPE_MEM);
	wr(r1 + VENICE_IATU_LBAR, (uint32_t)bar_pa);
	wr(r1 + VENICE_IATU_UBAR, (uint32_t)(bar_pa >> 32));
	wr(r1 + VENICE_IATU_LAR, (uint32_t)bar_end);
	wr(r1 + VENICE_IATU_LTAR, (uint32_t)bar_pa);
	wr(r1 + VENICE_IATU_UTAR, (uint32_t)(bar_pa >> 32));
	wr(r1 + VENICE_IATU_REGION_CTRL_2, VENICE_IATU_REGION_ENABLE);
	rep->iatu1_ctrl2 = rd(r1 + VENICE_IATU_REGION_CTRL_2);

	/* Match msm_pcie_config_controller ACK_F_ASPM_CTRL + enable MEMORY|MASTER on RC & EP */
	saved->orig_rc_ack_aspm = rd(dbi_va + VENICE_DBI_ACK_F_ASPM_CTRL);
	saved->rc_ack_aspm_saved = true;
	wr(dbi_va + VENICE_DBI_ACK_F_ASPM_CTRL, saved->orig_rc_ack_aspm | 0x8000u);
	(void)rd(dbi_va + VENICE_DBI_ACK_F_ASPM_CTRL);
	wr(dbi_va + VENICE_DBI_COMMAND, saved->orig_rc_cmd | VENICE_PCI_CMD_MEMORY | VENICE_PCI_CMD_MASTER);
	rep->rc_cmd_post = rd(dbi_va + VENICE_DBI_COMMAND);
	wr(cfg0_va + VENICE_PCI_COMMAND, saved->orig_ep_cmd | VENICE_PCI_CMD_MEMORY | VENICE_PCI_CMD_MASTER);
	rep->ep_cmd_post = rd(cfg0_va + VENICE_PCI_COMMAND);
	rep->bar_status = "ok";

	/* Strictly read-only MHI/BHI probe via 16 KiB aligned permanent mapping */
	bar_va = ml_io_map((vm_offset_t)bar_pa, VENICE_BAR_PROBE_MAP_SIZE);
	if (bar_va == 0) {
		rep->mhi_status_str = "map_fail";
		return;
	}
	saved->mhi_bar_va = bar_va;
	saved->mhi_bar_pa = bar_pa;
	saved->mhi_bar_size = bar_size;
	rep->mhi_reglen = rd(bar_va + VENICE_MHI_REGLEN);
	rep->mhi_ver = rd(bar_va + VENICE_MHI_VER);
	rep->mhi_cfg = rd(bar_va + VENICE_MHI_CFG);
	rep->mhi_chdboff = rd(bar_va + VENICE_MHI_CHDBOFF);
	rep->mhi_erdboff = rd(bar_va + VENICE_MHI_ERDBOFF);
	rep->mhi_bhioff = rd(bar_va + VENICE_MHI_BHIOFF);
	rep->mhi_bhieoff = rd(bar_va + VENICE_MHI_BHIEOFF);
	rep->mhi_ctrl = rd(bar_va + VENICE_MHI_CTRL);
	rep->mhi_status = rd(bar_va + VENICE_MHI_STATUS);
	rep->wcn_soc_ver = rd(bar_va + VENICE_WCN_SOC_HW_VERSION);

	if (rep->mhi_reglen == 0u || rep->mhi_reglen == 0xffffffffu ||
	    rep->mhi_ver == 0u || rep->mhi_ver == 0xffffffffu) {
		rep->mhi_status_str = "dead";
		return;
	}
	rep->mhi_status_str = "ok";

	if (rep->mhi_bhioff == 0u || rep->mhi_bhioff == 0xffffffffu ||
	    (rep->mhi_bhioff & 3u) != 0u || (uint64_t)rep->mhi_bhioff + 0x48ULL > bar_size) {
		rep->bhi_status_str = "bad_bhioff";
		return;
	}

	{
		vm_offset_t bhi_va = 0;

		if ((uint64_t)rep->mhi_bhioff + 0x48ULL <= VENICE_BAR_PROBE_MAP_SIZE) {
			bhi_va = bar_va + (vm_offset_t)rep->mhi_bhioff;
		} else {
			uint64_t bhi_pa = bar_pa + (uint64_t)rep->mhi_bhioff;
			uint64_t page_pa = bhi_pa & ~VENICE_TLMM_PAGE_MASK;
			uint32_t map_sz = (bhi_pa + 0x48ULL - page_pa > VENICE_TLMM_PAGE_SIZE)
			    ? (VENICE_TLMM_PAGE_SIZE * 2u) : VENICE_TLMM_PAGE_SIZE;
			vm_offset_t page_va = ml_io_map((vm_offset_t)page_pa, map_sz);

			if (page_va != 0) {
				bhi_va = page_va + (vm_offset_t)(bhi_pa - page_pa);
			}
		}
		if (bhi_va == 0) {
			rep->bhi_status_str = "map_fail";
			return;
		}
		rep->bhi_ver_minor = rd(bhi_va + VENICE_BHI_VERSION_MINOR);
		rep->bhi_ver_major = rd(bhi_va + VENICE_BHI_VERSION_MAJOR);
		rep->bhi_imgaddr = ((uint64_t)rd(bhi_va + VENICE_BHI_IMGADDR_HIGH) << 32) |
		    (uint64_t)rd(bhi_va + VENICE_BHI_IMGADDR_LOW);
		rep->bhi_execenv = rd(bhi_va + VENICE_BHI_EXECENV);
		rep->bhi_status = rd(bhi_va + VENICE_BHI_STATUS);
		rep->bhi_errcode = rd(bhi_va + VENICE_BHI_ERRCODE);
		saved->bhi_va = bhi_va;
		rep->bhi_status_str = (rep->bhi_ver_major != 0xffffffffu && rep->bhi_execenv != 0xffffffffu)
		    ? "ok" : "dead";
	}
}

static inline uint16_t
venice_wifi_rd_le16(const uint8_t *p)
{
	return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static inline uint32_t
venice_wifi_rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint8_t
venice_wifi_crc8_bdf(uint16_t bdf)
{
	uint8_t bytes[2];
	uint8_t crc = 0u;

	bytes[0] = (uint8_t)(bdf >> 8);
	bytes[1] = (uint8_t)(bdf & 0xffu);
	for (unsigned i = 0u; i < 2u; i++) {
		crc ^= bytes[i];
		for (unsigned b = 0u; b < 8u; b++) {
			if ((crc & 0x80u) != 0u) {
				crc = (uint8_t)(((uint32_t)crc << 1) ^ 0x07u);
			} else {
				crc = (uint8_t)((uint32_t)crc << 1);
			}
		}
	}
	return crc;
}

static inline bool
venice_wifi_parse_elf32(const uint8_t *buf, uint64_t len, uint16_t expected_machine,
    uint32_t *entry_out, uint32_t *phnum_out)
{
	uint16_t e_machine, e_phentsize, e_phnum;
	uint32_t e_phoff, e_entry;

	if (buf == NULL || len < 52ULL) {
		return false;
	}
	if (buf[0] != 0x7fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F' ||
	    buf[4] != 1u || buf[5] != 1u) {
		return false;
	}
	e_machine = venice_wifi_rd_le16(buf + 18);
	e_entry = venice_wifi_rd_le32(buf + 24);
	e_phoff = venice_wifi_rd_le32(buf + 28);
	e_phentsize = venice_wifi_rd_le16(buf + 42);
	e_phnum = venice_wifi_rd_le16(buf + 44);
	if (e_machine != expected_machine || e_phentsize != 32u || e_phnum == 0u || e_phnum > 64u) {
		return false;
	}
	if ((uint64_t)e_phoff > len || (uint64_t)e_phnum * 32ULL > len - (uint64_t)e_phoff) {
		return false;
	}
	for (uint16_t i = 0u; i < e_phnum; i++) {
		const uint8_t *ph = buf + e_phoff + (size_t)i * 32u;
		uint32_t p_type = venice_wifi_rd_le32(ph + 0);
		uint32_t p_offset = venice_wifi_rd_le32(ph + 4);
		uint32_t p_filesz = venice_wifi_rd_le32(ph + 16);

		if (p_type != 1u) {
			continue;
		}
		if ((uint64_t)p_offset > len || (uint64_t)p_filesz > len - (uint64_t)p_offset) {
			return false;
		}
	}
	*entry_out = e_entry;
	*phnum_out = (uint32_t)e_phnum;
	return true;
}

static inline size_t
venice_wifi_round_16k(size_t sz)
{
	return (sz + 0x3fffu) & ~(size_t)0x3fffu;
}

static inline void *
venice_wifi_alloc_s1_buf(const struct venice_wifi_bhi_ops *ops, size_t alloc_sz, bool try_low32,
    bool prefer_contig, bool *is_contig_out)
{
	void *p = NULL;

	*is_contig_out = false;
	if (ops == NULL || alloc_sz == 0u) {
		return NULL;
	}
	if (try_low32) {
		if (ops->alloc_contig_low32 != NULL && ops->virt_to_phys != NULL) {
			p = ops->alloc_contig_low32(alloc_sz);
			if (p != NULL) {
				uint64_t pa = ops->virt_to_phys((vm_offset_t)p);

				if (pa != 0ULL && pa + (uint64_t)alloc_sz <= VENICE_WIFI_LOW_PA_LIMIT) {
					*is_contig_out = true;
					return p;
				}
				if (ops->free_contig != NULL) {
					ops->free_contig(p, alloc_sz);
				}
			}
		}
		return NULL;
	}
	if (prefer_contig && ops->alloc_contig_zero != NULL) {
		p = ops->alloc_contig_zero(alloc_sz);
		if (p != NULL) {
			*is_contig_out = true;
			return p;
		}
	}
	if (ops->alloc_zero != NULL) {
		p = ops->alloc_zero(alloc_sz);
	}
	return p;
}

static inline bool
venice_wifi_smmu_map_buf(uint64_t **l3_tables, unsigned l3_cnt, uint64_t (*v2p)(vm_offset_t),
    uint64_t fixed_pa, uint64_t iova_root, uint64_t iova_base, const void *buf, size_t alloc_sz,
    uint64_t pte_attr)
{
	const uint8_t *p = (const uint8_t *)buf;

	for (size_t chunk_off = 0u; chunk_off < alloc_sz; chunk_off += 0x4000u) {
		uint64_t pa16 = (fixed_pa != 0ULL) ? (fixed_pa + (uint64_t)chunk_off)
		    : v2p((vm_offset_t)(p + chunk_off));

		if (pa16 == 0ULL || (pa16 & 0xfffULL) != 0ULL) {
			return false;
		}
		for (size_t sub = 0u; sub < 0x4000u; sub += 0x1000u) {
			uint64_t rel = (iova_base + (uint64_t)(chunk_off + sub)) - iova_root;
			unsigned l3_idx = (unsigned)(rel >> 21);
			unsigned pte_idx = (unsigned)((rel >> 12) & 0x1ffu);

			if (l3_idx >= l3_cnt || l3_tables[l3_idx] == NULL) {
				return false;
			}
			l3_tables[l3_idx][pte_idx] = (pa16 + (uint64_t)sub) | pte_attr;
		}
	}
	return true;
}

static inline bool
venice_wifi_check_pa_contig(uint64_t (*v2p)(vm_offset_t), const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	uint64_t base_pa;

	if (v2p == NULL || buf == NULL || len == 0u) {
		return false;
	}
	base_pa = v2p((vm_offset_t)p);
	if (base_pa == 0ULL || (base_pa & 0xfffULL) != 0ULL) {
		return false;
	}
	for (size_t off = 0x4000u; off < len; off += 0x4000u) {
		if (v2p((vm_offset_t)(p + off)) != base_pa + (uint64_t)off) {
			return false;
		}
	}
	return true;
}

static inline const uint64_t *
venice_wifi_find_pt_subpage(const struct venice_wifi_link_saved *saved,
    uint64_t (*v2p)(vm_offset_t), uint64_t target_pa)
{
	uint64_t phys_key = target_pa & 0x0000fffffffff000ULL;

	if (saved == NULL || v2p == NULL || phys_key == 0ULL) {
		return NULL;
	}
	for (unsigned p = 0u; p < saved->pt_page_cnt && p < VENICE_WCN_MAX_PT_PAGES; p++) {
		const uint64_t *tbl = (const uint64_t *)saved->pt_pages[p];

		if (tbl == NULL || saved->pt_sizes[p] < 0x1000u) {
			continue;
		}
		for (size_t sub = 0u; (sub + 1u) * 0x1000u <= saved->pt_sizes[p]; sub++) {
			const uint64_t *subptr = tbl + sub * 512u;

			if (v2p((vm_offset_t)subptr) == phys_key) {
				return subptr;
			}
		}
	}
	return NULL;
}

static inline bool
venice_wifi_verify_s1_sbl_buf(const struct venice_wifi_link_saved *saved,
    const struct venice_wifi_bhi_ops *ops, unsigned smmu_mode, uint64_t iova_base,
    uint32_t sbl_len, uint64_t pte_attr, uint64_t *pt_pa_out, uint64_t *pt_pte_out,
    uint32_t sbl_w_out[4])
{
	uint64_t (*v2p)(vm_offset_t) = (ops != NULL) ? ops->virt_to_phys : NULL;
	bool ok = true;

	*pt_pa_out = 0ULL;
	*pt_pte_out = 0ULL;
	for (unsigned i = 0u; i < 4u; i++) {
		sbl_w_out[i] = 0u;
	}
	if (saved == NULL || saved->sbl_buf == NULL || sbl_len < 16u || saved->sbl_buf_sz < sbl_len) {
		return false;
	}
	{
		const uint8_t *b = (const uint8_t *)saved->sbl_buf;
		for (unsigned i = 0u; i < 4u; i++) {
			sbl_w_out[i] = venice_wifi_rd_le32(b + (size_t)i * 4u);
		}
		if (sbl_w_out[0] != 0x464c457fu) {
			ok = false;
		}
	}
	if (smmu_mode == 1u) {
		uint64_t ttbr0_pa = (saved->smmu_cb_va != 0)
		    ? ((uint64_t)venice_wifi_smmu_rd(saved->smmu_cb_va + SMMU_CB_TTBR0) |
		       ((uint64_t)venice_wifi_smmu_rd(saved->smmu_cb_va + SMMU_CB_TTBR0 + 4u) << 32))
		    : ((v2p != NULL && saved->pt_pages[0] != NULL) ? v2p((vm_offset_t)saved->pt_pages[0]) : 0ULL);
		const uint64_t *l1 = venice_wifi_find_pt_subpage(saved, v2p, ttbr0_pa);

		if (l1 == NULL) {
			return false;
		}
		for (uint32_t off = 0u; off < sbl_len; off += 0x1000u) {
			uint64_t va = iova_base + (uint64_t)off;
			uint64_t l1e = l1[(va >> 30) & 0x1ffu];
			const uint64_t *l2 = ((l1e & 3ULL) == 3ULL) ? venice_wifi_find_pt_subpage(saved, v2p, l1e) : NULL;
			uint64_t l2e = (l2 != NULL) ? l2[(va >> 21) & 0x1ffu] : 0ULL;
			const uint64_t *l3 = ((l2e & 3ULL) == 3ULL) ? venice_wifi_find_pt_subpage(saved, v2p, l2e) : NULL;
			uint64_t l3e = (l3 != NULL) ? l3[(va >> 12) & 0x1ffu] : 0ULL;
			uint64_t exp_pa = saved->sbl_is_low_io ? (saved->sbl_dma_pa + (uint64_t)off)
			    : v2p((vm_offset_t)((const uint8_t *)saved->sbl_buf + off));

			if (off == 0u) {
				*pt_pte_out = l3e;
				*pt_pa_out = l3e & 0x0000fffffffff000ULL;
			}
			if (exp_pa == 0ULL || (l3e & 3ULL) != 3ULL || l3e != (exp_pa | pte_attr)) {
				ok = false;
			}
		}
		return ok;
	}
	if (saved->sbl_is_low_io) {
		*pt_pa_out = saved->sbl_dma_pa;
		return ok && (saved->sbl_dma_pa == iova_base);
	}
	if (v2p == NULL) {
		return false;
	}
	*pt_pa_out = v2p((vm_offset_t)saved->sbl_buf);
	return ok && (*pt_pa_out == iova_base) && venice_wifi_check_pa_contig(v2p, saved->sbl_buf, sbl_len);
}

static inline bool
venice_wifi_setup_bdf2sid_ep(vm_offset_t parf_va, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, bool write_enable)
{
	uint8_t hash = venice_wifi_crc8_bdf(0x0100u);
	uint32_t target = (0x0100u << 16) | (1u << 8);
	bool all_ff = true;
	uint32_t nz = 0u;
	uint32_t ep_slot = hash;
	uint32_t ep_val = 0u;
	bool ep_found = false;
	uint32_t ro_sid = VENICE_WIFI_SID_PCIE0_FN1;

	rep->bdf_write_mode = write_enable;
	if (parf_va == 0) {
		return false;
	}
	saved->orig_bdf_cfg = rd(parf_va + VENICE_PARF_BDF_TO_SID_CFG);
	rep->pre_bdf_cfg = saved->orig_bdf_cfg;
	rep->parf_bdf_cfg = saved->orig_bdf_cfg;
	rep->bdf_bypass = (saved->orig_bdf_cfg != 0xffffffffu) && ((saved->orig_bdf_cfg & 1u) != 0u);

	for (uint32_t i = 0u; i < VENICE_PARF_BDF_TO_SID_SLOTS; i++) {
		uint32_t v = rd(parf_va + VENICE_PARF_BDF_TO_SID_TABLE + i * 4u);

		if (write_enable) {
			saved->orig_bdf_table[i] = v;
		}
		if (v != 0xffffffffu) {
			all_ff = false;
		}
		if (v != 0u && v != 0xffffffffu) {
			nz++;
			if ((v >> 16) == 0x0100u && (!ep_found || i == hash)) {
				ep_found = true;
				ep_slot = i;
				ep_val = v;
				ro_sid = VENICE_WIFI_SID_PCIE0_RP + ((v >> 8) & 0xffu);
			}
		}
		if (i == hash) {
			rep->pre_bdf_val = v;
			if (!ep_found) {
				ep_val = v;
			}
		}
	}
	rep->bdf_all_ff = all_ff;
	rep->bdf_nz_cnt = nz;
	rep->bdf_ep_found = ep_found;
	rep->bdf_ro_sid = ro_sid;

	if (!write_enable) {
		/* Strictly read-only default: ZERO writes to PARF_BDF_TO_SID_CFG/TABLE */
		rep->bdf_slot_ep = ep_slot;
		rep->bdf_val_ep = ep_val;
		rep->bdf_sid_ok = ep_found || rep->bdf_bypass;
		return rep->bdf_sid_ok;
	}

	saved->bdf_sid_saved = true;

	/* Opt-in only: match pci-msm-drv.ko msm_pcie_config_sid(): enable BDF2SID, clear table, install EP 0x0100 -> SID off 1 */
	wr(parf_va + VENICE_PARF_BDF_TO_SID_CFG, saved->orig_bdf_cfg & ~1u);
	rep->parf_bdf_cfg = rd(parf_va + VENICE_PARF_BDF_TO_SID_CFG);
	for (uint32_t i = 0u; i < VENICE_PARF_BDF_TO_SID_SLOTS; i++) {
		wr(parf_va + VENICE_PARF_BDF_TO_SID_TABLE + i * 4u, 0u);
	}
	wr(parf_va + VENICE_PARF_BDF_TO_SID_TABLE + (uint32_t)hash * 4u, target);
	rep->bdf_slot_ep = hash;
	rep->bdf_val_ep = rd(parf_va + VENICE_PARF_BDF_TO_SID_TABLE + (uint32_t)hash * 4u);
	rep->bdf_sid_ok = (rep->bdf_val_ep == target) && ((rep->parf_bdf_cfg & 1u) == 0u);
	return rep->bdf_sid_ok;
}

static inline const uint8_t *
venice_wifi_lookup_fw_blob(const struct venice_wifi_bhi_ops *ops, const char *name,
    uint64_t *size_out, bool *owned_out, const char **src_out)
{
	if (ops == NULL) {
		return NULL;
	}
	if (ops->find_fw != NULL) {
		const uint8_t *d = ops->find_fw(name, size_out, owned_out, src_out);
		if (d != NULL && *size_out != 0ULL) {
			return d;
		}
	}
	if (ops->find_image != NULL) {
		static const char *const dirs[2] = { "fw", "fw-wifi" };
		static const char *const tags[2] = { "mdev_fw", "mdev_fwwifi" };

		for (unsigned d = 0u; d < 2u; d++) {
			const uint8_t *data = ops->find_image(dirs[d], name, size_out);

			if (data != NULL && *size_out != 0ULL) {
				if (owned_out != NULL) {
					*owned_out = false;
				}
				if (src_out != NULL) {
					*src_out = tags[d];
				}
				return data;
			}
		}
	}
	return NULL;
}

static inline bool
venice_wifi_smr_match_range(uint32_t sid, uint32_t mask, uint32_t base, uint32_t prefer_sid,
    uint32_t *matched_sid_out)
{
	if (((sid ^ prefer_sid) & ~mask) == 0u) {
		*matched_sid_out = prefer_sid;
		return true;
	}
	if (((sid ^ base) & ~mask) == 0u) {
		*matched_sid_out = base;
		return true;
	}
	for (uint32_t off = 0u; off < 16u; off++) {
		uint32_t cand = base + off;

		if (((sid ^ cand) & ~mask) == 0u) {
			*matched_sid_out = cand;
			return true;
		}
	}
	return false;
}

static inline vm_offset_t
venice_wifi_map_cb(vm_offset_t smmu_va, uint64_t smmu_pa, uint32_t pages, uint32_t page,
    uint32_t cb, bool smmu_full_map)
{
	uint64_t off = (uint64_t)(pages + cb) * (uint64_t)page;

	if (smmu_full_map && off + (uint64_t)page <= (uint64_t)VENICE_WIFI_SMMU_MAP_SIZE) {
		return smmu_va + (vm_offset_t)off;
	}
	return venice_wifi_map_16k(smmu_pa + off, NULL);
}

static inline void
venice_wifi_capture_smmu_faults(vm_offset_t smmu_va, vm_offset_t cb_va, struct venice_wifi_link_report *rep)
{
	if (smmu_va != 0) {
		rep->smmu_sgfsr = venice_wifi_smmu_rd(smmu_va + SMMU_SGFSR);
		rep->smmu_sgfsynr0 = venice_wifi_smmu_rd(smmu_va + VENICE_SMMU_SGFSYNR0);
		rep->smmu_sgfsynr1 = venice_wifi_smmu_rd(smmu_va + SMMU_SGFSYNR1);
		rep->smmu_sgfar = (uint64_t)venice_wifi_smmu_rd(smmu_va + VENICE_SMMU_SGFAR) |
		    ((uint64_t)venice_wifi_smmu_rd(smmu_va + VENICE_SMMU_SGFAR + 4u) << 32);
	}
	if (cb_va != 0) {
		rep->smmu_cb_fsr = venice_wifi_smmu_rd(cb_va + SMMU_CB_FSR);
		rep->smmu_cb_fsynr0 = venice_wifi_smmu_rd(cb_va + SMMU_CB_FSYNR0);
		rep->smmu_cb_far = (uint64_t)venice_wifi_smmu_rd(cb_va + SMMU_CB_FAR) |
		    ((uint64_t)venice_wifi_smmu_rd(cb_va + SMMU_CB_FAR + 4u) << 32);
	}
}

struct venice_wifi_smr_cand {
	uint32_t    smr;
	const char *tag;
	bool        wide;
};

static inline bool
venice_wifi_smr_overlaps_active(uint32_t sid, uint32_t mask, const uint16_t *act_sids,
    const uint16_t *act_masks, unsigned act_cnt)
{
	for (unsigned i = 0u; i < act_cnt; i++) {
		if ((((uint32_t)act_sids[i] ^ sid) & ~((uint32_t)act_masks[i] | mask)) == 0u) {
			return true;
		}
	}
	return false;
}

static inline unsigned
venice_wifi_build_smr_cands_ex(bool know_exact_ep, bool prefer_exact, bool avoid_pcie1, uint32_t target_sid,
    const uint16_t *act_sids, const uint16_t *act_masks, unsigned act_cnt,
    struct venice_wifi_smr_cand *out, unsigned max_out)
{
	unsigned n = 0u;

	if (max_out == 0u) {
		return 0u;
	}
	if (know_exact_ep) {
		out[n].smr = (1u << 31) | (target_sid & 0x7fffu);
		out[n].tag = "";
		out[n].wide = false;
		return 1u;
	}
	{
		static const struct {
			uint32_t    mask;
			const char *tag;
			bool        wide;
		} wide_tbl[4] = {
			{ VENICE_SMMU_QTB_PCIE0_MASK, "*", true  },
			{ VENICE_SMMU_QTB_MASK_101,   "q", false },
			{ VENICE_SMMU_QTB_MASK_001,   "n", false },
			{ 0u,                         "",  false },
		};
		static const struct {
			uint32_t    mask;
			const char *tag;
			bool        wide;
		} exact_tbl[4] = {
			{ 0u,                         "",  false },
			{ VENICE_SMMU_QTB_MASK_001,   "n", false },
			{ VENICE_SMMU_QTB_MASK_101,   "q", false },
			{ VENICE_SMMU_QTB_PCIE0_MASK, "*", true  },
		};
		static const struct {
			uint32_t    mask;
			const char *tag;
			bool        wide;
		} safe_wide_tbl[4] = {
			{ VENICE_SMMU_QTB_MASK_101,   "q", false },
			{ VENICE_SMMU_QTB_MASK_07F,   "p", false },
			{ VENICE_SMMU_QTB_MASK_001,   "n", false },
			{ 0u,                         "",  false },
		};
		static const struct {
			uint32_t    mask;
			const char *tag;
			bool        wide;
		} safe_exact_tbl[4] = {
			{ 0u,                         "",  false },
			{ VENICE_SMMU_QTB_MASK_001,   "n", false },
			{ VENICE_SMMU_QTB_MASK_101,   "q", false },
			{ VENICE_SMMU_QTB_MASK_07F,   "p", false },
		};

		for (unsigned i = 0u; i < 4u && n < max_out; i++) {
			uint32_t m = avoid_pcie1
			    ? (prefer_exact ? safe_exact_tbl[i].mask : safe_wide_tbl[i].mask)
			    : (prefer_exact ? exact_tbl[i].mask : wide_tbl[i].mask);
			const char *t = avoid_pcie1
			    ? (prefer_exact ? safe_exact_tbl[i].tag : safe_wide_tbl[i].tag)
			    : (prefer_exact ? exact_tbl[i].tag : wide_tbl[i].tag);
			bool w = avoid_pcie1
			    ? (prefer_exact ? safe_exact_tbl[i].wide : safe_wide_tbl[i].wide)
			    : (prefer_exact ? exact_tbl[i].wide : wide_tbl[i].wide);

			if (avoid_pcie1 && m != 0u &&
			    ((((VENICE_WIFI_SID_PCIE0_RP ^ VENICE_WIFI_SID_PCIE1_RP) & ~m) == 0u) ||
			     (((VENICE_WIFI_SID_PCIE0_RP ^ VENICE_WIFI_SID_PCIE1_END) & ~m) == 0u))) {
				continue;
			}
			if (m != 0u &&
			    venice_wifi_smr_overlaps_active(VENICE_WIFI_SID_PCIE0_RP, m,
			        act_sids, act_masks, act_cnt)) {
				continue;
			}
			out[n].smr = (1u << 31) | (m << 16) | VENICE_WIFI_SID_PCIE0_RP;
			out[n].tag = t;
			out[n].wide = w;
			n++;
		}
	}
	return n;
}

static inline unsigned
venice_wifi_build_smr_cands(bool know_exact_ep, bool prefer_exact, uint32_t target_sid,
    const uint16_t *act_sids, const uint16_t *act_masks, unsigned act_cnt,
    struct venice_wifi_smr_cand *out, unsigned max_out)
{
	return venice_wifi_build_smr_cands_ex(know_exact_ep, prefer_exact, false, target_sid,
	    act_sids, act_masks, act_cnt, out, max_out);
}

static inline unsigned
venice_wifi_build_cb_cands(uint32_t num_cb, const bool *used_cb, uint32_t *out_cbs, unsigned max_out)
{
	unsigned n = 0u;
	uint32_t limit = num_cb < 96u ? num_cb : 96u;
	uint32_t last_cb;

	if (limit == 0u || max_out == 0u) {
		return 0u;
	}
	/* Scan ALL 0..num_cb-1 (up to 87 on QSMMU-v500) matching d1y; prefer 6..limit-2 before 0..5 & bypass_cbndx (limit-1) */
	last_cb = limit - 1u;
	for (uint32_t cb = 6u; cb < last_cb && n < max_out; cb++) {
		if (!used_cb[cb]) {
			out_cbs[n++] = cb;
		}
	}
	for (uint32_t cb = 0u; cb < 6u && cb < last_cb && n < max_out; cb++) {
		if (!used_cb[cb]) {
			out_cbs[n++] = cb;
		}
	}
	if (last_cb < limit && !used_cb[last_cb] && n < max_out) {
		out_cbs[n++] = last_cb;
	}
	return n;
}

/* Re-scan live SMR/S2CR state under hakios_smmu_lock to eliminate the
 * Step-1 -> Step-4 TOCTOU window (auditfix-smmu-cb-map-v1). */
static inline void
venice_wifi_rescan_live_smmu_locked(vm_offset_t smmu_va, uint32_t num_smrg,
    uint32_t target_sid, struct venice_wifi_link_saved *saved,
    uint16_t *act_sids, uint16_t *act_masks, unsigned *act_cnt_out,
    bool used_cb[256], bool *ep_matched_out, bool *rp_matched_out,
    bool *bdf100_overlap_out, bool *dl_overlap_out,
    uint32_t *free_smr_out, uint32_t *free_smr2_out, uint32_t *free_smr_dl_out)
{
	unsigned act_cnt = 0u;
	bool ep_m = false, rp_m = false, b100 = false, dl_ov = false;
	uint32_t f0 = ~0u, f1 = ~0u, fdl = ~0u;

	for (uint32_t c = 0u; c < 256u; c++) {
		used_cb[c] = false;
	}
	for (uint32_t i = 0u; i < num_smrg && (uint32_t)SMMU_SMR(i) < 0xc00u &&
	    (uint32_t)SMMU_S2CR(i) < 0x1000u; i++) {
		uint32_t smr = venice_wifi_smmu_rd(smmu_va + (uint32_t)SMMU_SMR(i));
		uint32_t s2cr = venice_wifi_smmu_rd(smmu_va + (uint32_t)SMMU_S2CR(i));

		if ((smr & (1u << 31)) != 0u) {
			uint32_t sid = smr & 0x7fffu;
			uint32_t mask = (smr >> 16) & 0x7fffu;
			uint32_t s2type = s2cr & VENICE_SMMU_S2CR_TYPE_MASK;
			uint32_t cb = s2cr & 0xffu;

			if (act_cnt < VENICE_WIFI_SMMU_MAX_SMRS) {
				act_sids[act_cnt] = (uint16_t)sid;
				act_masks[act_cnt] = (uint16_t)mask;
				act_cnt++;
			}
			if (s2type == VENICE_SMMU_S2CR_TYPE_TRANS && cb < 256u) {
				used_cb[cb] = true;
			}
			if (((sid ^ target_sid) & ~mask) == 0u) {
				ep_m = true;
			}
			if (((sid ^ 0x0100u) & ~mask) == 0u) {
				b100 = true;
			}
			if (((sid ^ VENICE_WIFI_SID_DIRECT_LINK) & ~mask) == 0u) {
				dl_ov = true;
			}
			if (((sid ^ VENICE_WIFI_SID_PCIE0_RP) & ~mask) == 0u) {
				rp_m = true;
			}
		} else if (f0 == ~0u) {
			f0 = i;
			saved->orig_smr = smr;
			saved->orig_s2cr = s2cr;
		} else if (f1 == ~0u) {
			f1 = i;
			saved->orig_smr2 = smr;
			saved->orig_s2cr2 = s2cr;
		} else if (fdl == ~0u) {
			fdl = i;
			saved->orig_smr_dl = smr;
			saved->orig_s2cr_dl = s2cr;
		}
	}
	*act_cnt_out = act_cnt;
	*ep_matched_out = ep_m;
	*rp_matched_out = rp_m;
	*bdf100_overlap_out = b100;
	*dl_overlap_out = dl_ov;
	*free_smr_out = f0;
	*free_smr2_out = f1;
	*free_smr_dl_out = fdl;
}

static inline bool
venice_wifi_try_install_smr_slot(const struct venice_wifi_smmu_wr_ctx *wr_ctx,
    vm_offset_t smmu_va, uint32_t slot, uint32_t orig_smr, uint32_t orig_s2cr,
    uint32_t smr_val, uint32_t s2cr_val, uint32_t s2cr_mask, uint32_t s2cr_expect, uint32_t pre_sgfsr,
    uint32_t *rd_smr_out, uint32_t *rd_s2cr_out, uint32_t *post_sgfsr_out, const char **fail_state_out)
{
	uint32_t rd_smr, rd_s2cr, post_sgfsr;
	const char *err = NULL;

	venice_wifi_smmu_wr_traced(wr_ctx, smmu_va + (uint32_t)SMMU_S2CR(slot),
	    "s2cr", slot, (uint32_t)SMMU_S2CR(slot), s2cr_val);
	venice_wifi_smmu_wr_traced(wr_ctx, smmu_va + (uint32_t)SMMU_SMR(slot),
	    "smr", slot, (uint32_t)SMMU_SMR(slot), smr_val);
	rd_smr = venice_wifi_smmu_rd(smmu_va + (uint32_t)SMMU_SMR(slot));
	rd_s2cr = venice_wifi_smmu_rd(smmu_va + (uint32_t)SMMU_S2CR(slot));
	post_sgfsr = venice_wifi_smmu_rd(smmu_va + SMMU_SGFSR);
	if (rd_smr_out != NULL) {
		*rd_smr_out = rd_smr;
	}
	if (rd_s2cr_out != NULL) {
		*rd_s2cr_out = rd_s2cr;
	}
	if (post_sgfsr_out != NULL) {
		*post_sgfsr_out = post_sgfsr;
	}
	if ((post_sgfsr & ~pre_sgfsr) != 0u) {
		err = "hv_sgfsr";
	} else if ((rd_s2cr & s2cr_mask) != s2cr_expect) {
		err = "hv_s2cr_deny";
	} else if (rd_smr != smr_val) {
		err = "hv_smr_deny";
	}
	if (err != NULL) {
		venice_wifi_smmu_wr_traced(wr_ctx, smmu_va + (uint32_t)SMMU_SMR(slot),
		    "rb_smr", slot, (uint32_t)SMMU_SMR(slot), orig_smr);
		venice_wifi_smmu_wr_traced(wr_ctx, smmu_va + (uint32_t)SMMU_S2CR(slot),
		    "rb_s2cr", slot, (uint32_t)SMMU_S2CR(slot), orig_s2cr);
		if (fail_state_out != NULL) {
			*fail_state_out = err;
		}
		return false;
	}
	return true;
}

static inline void
venice_wifi_try_secondary_smr(const struct venice_wifi_smmu_wr_ctx *wr_ctx,
    vm_offset_t smmu_va, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, bool want_bdf100, uint32_t free_smr2,
    uint32_t s2cr_val, uint32_t s2cr_mask, uint32_t s2cr_expect, uint32_t pre_sgfsr)
{
	const char *unused_fail = NULL;

	if (!want_bdf100 || free_smr2 == ~0u) {
		return;
	}
	if (venice_wifi_try_install_smr_slot(wr_ctx, smmu_va, free_smr2, saved->orig_smr2, saved->orig_s2cr2,
	        (1u << 31) | 0x0100u, s2cr_val, s2cr_mask, s2cr_expect, pre_sgfsr,
	        NULL, NULL, NULL, &unused_fail)) {
		saved->smmu_match2 = free_smr2;
		saved->owned_smr2 = (1u << 31) | 0x0100u;
		saved->smmu_active2 = true;
		rep->smmu_smr2_ok = true;
	}
}

#define VENICE_WIFI_SID_DIRECT_LINK 0x0c0fu

/* Mirror qcom,cnss-direct-link SID 0xc0f (mask 0) onto the same SMMU CB as primary 0x1001.
 * Fails safe without disturbing primary 0x1001 if already covered/owned or no third free SMR. */
static inline bool
venice_wifi_try_dl_smr(const struct venice_wifi_smmu_wr_ctx *wr_ctx,
    vm_offset_t smmu_va, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, bool want_dl, bool dl_overlap,
    uint32_t free_smr_dl, uint32_t s2cr_val, uint32_t s2cr_mask,
    uint32_t s2cr_expect, uint32_t pre_sgfsr)
{
	const char *unused_fail = NULL;

	if (!want_dl) {
		return false;
	}
	if (dl_overlap) {
		rep->smmu_dl_conflict = true;
		return false;
	}
	if (free_smr_dl == ~0u ||
	    (saved->smmu_active && free_smr_dl == saved->smmu_match) ||
	    (saved->smmu_active2 && free_smr_dl == saved->smmu_match2)) {
		rep->smmu_dl_nofree = true;
		return false;
	}
	if (venice_wifi_try_install_smr_slot(wr_ctx, smmu_va, free_smr_dl,
	        saved->orig_smr_dl, saved->orig_s2cr_dl,
	        (1u << 31) | VENICE_WIFI_SID_DIRECT_LINK,
	        s2cr_val, s2cr_mask, s2cr_expect, pre_sgfsr,
	        NULL, NULL, NULL, &unused_fail)) {
		saved->smmu_match_dl = free_smr_dl;
		saved->owned_smr_dl = (1u << 31) | VENICE_WIFI_SID_DIRECT_LINK;
		saved->smmu_active_dl = true;
		rep->smmu_dl_ok = true;
		rep->smmu_dl_match = free_smr_dl;
		return true;
	}
	return false;
}

static inline bool
venice_wifi_install_cb5_bypass(const struct venice_wifi_smmu_wr_ctx *wr_ctx,
    vm_offset_t smmu_va, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, uint32_t free_smr, uint32_t free_smr2,
    uint32_t free_smr_dl, const struct venice_wifi_smr_cand *smr_cands, unsigned n_smr,
    bool want_bdf100, bool want_dl, bool dl_overlap,
    uint32_t pre_sgfsr, const char *ok_state, const char **fail_state_out,
    uint32_t *fail_rd0_out, uint32_t *fail_rd1_out)
{
	/* ZERO GR1 writes and ZERO CB[5] writes: only SMR[free] + S2CR[free] = 0x00000005 */
	for (unsigned sc = 0u; sc < n_smr; sc++) {
		uint32_t rd_smr = 0u, rd_s2cr = 0u, post_sgfsr = 0u;
		const char *step_fail = NULL;

		if (venice_wifi_try_install_smr_slot(wr_ctx, smmu_va, free_smr,
		        saved->orig_smr, saved->orig_s2cr,
		        smr_cands[sc].smr, VENICE_WIFI_REUSE_BYPASS_CB, 0x300ffu,
		        VENICE_WIFI_REUSE_BYPASS_CB, pre_sgfsr,
		        &rd_smr, &rd_s2cr, &post_sgfsr, &step_fail)) {
			saved->smmu_match = free_smr;
			saved->owned_smr = smr_cands[sc].smr;
			saved->smmu_cb = VENICE_WIFI_REUSE_BYPASS_CB;
			saved->smmu_cb_va = 0;
			saved->smmu_cb_programmed = false;
			saved->smmu_mode_bypass = true;
			saved->smmu_active = true;
			rep->smmu_wide_qtb = smr_cands[sc].wide;
			rep->smmu_smr_tag = smr_cands[sc].tag;
			rep->smmu_rd0 = rd_smr;
			rep->smmu_rd1 = rd_s2cr;
			venice_wifi_try_secondary_smr(wr_ctx, smmu_va, saved, rep, want_bdf100,
			    free_smr2, VENICE_WIFI_REUSE_BYPASS_CB, 0x300ffu,
			    VENICE_WIFI_REUSE_BYPASS_CB, pre_sgfsr);
			(void)venice_wifi_try_dl_smr(wr_ctx, smmu_va, saved, rep, want_dl,
			    dl_overlap, free_smr_dl, VENICE_WIFI_REUSE_BYPASS_CB, 0x300ffu,
			    VENICE_WIFI_REUSE_BYPASS_CB, pre_sgfsr);
			rep->smmu_match = free_smr;
			rep->smmu_cb = VENICE_WIFI_REUSE_BYPASS_CB;
			rep->smmu_hv_grant = true;
			rep->smmu_state = ok_state;
			return true;
		}
		if (fail_state_out != NULL) {
			*fail_state_out = step_fail != NULL ? step_fail : "hv_denied";
		}
		if (fail_rd0_out != NULL) {
			*fail_rd0_out = rd_smr;
		}
		if (fail_rd1_out != NULL) {
			*fail_rd1_out = rd_s2cr;
		}
		if (step_fail != NULL && step_fail[3] == 's' && step_fail[4] == '2') {
			break;
		}
	}
	return false;
}

struct venice_wifi_cb_orig {
	uint32_t sctlr;
	uint32_t actlr;
	uint32_t cbar;
	uint32_t cba2r;
	uint32_t tcr;
	uint32_t tcr2;
	uint32_t mair0;
	uint32_t ttlo;
	uint32_t tthi;
};

static inline void
venice_wifi_save_cb_orig(vm_offset_t smmu_va, uint32_t page, uint32_t cb, vm_offset_t cb_va,
    struct venice_wifi_cb_orig *o)
{
	o->sctlr = venice_wifi_smmu_rd(cb_va + SMMU_CB_SCTLR);
	o->actlr = venice_wifi_smmu_rd(cb_va + SMMU_CB_ACTLR);
	o->cbar = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBAR(cb));
	o->cba2r = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBA2R(cb));
	o->tcr = venice_wifi_smmu_rd(cb_va + SMMU_CB_TCR);
	o->tcr2 = venice_wifi_smmu_rd(cb_va + SMMU_CB_TCR2);
	o->mair0 = venice_wifi_smmu_rd(cb_va + SMMU_CB_MAIR0);
	o->ttlo = venice_wifi_smmu_rd(cb_va + SMMU_CB_TTBR0);
	o->tthi = venice_wifi_smmu_rd(cb_va + SMMU_CB_TTBR0 + 4u);
}

static inline void
venice_wifi_restore_cb_orig(const struct venice_wifi_smmu_wr_ctx *wr_ctx,
    vm_offset_t smmu_va, uint32_t pages, uint32_t page, uint32_t cb, vm_offset_t cb_va,
    const struct venice_wifi_cb_orig *o, bool bypass_only, bool restore_actlr)
{
	uint32_t cb_off_base = (pages + cb) * page;

	(void)smmu_va;
	/* Zero GR1 writes on rollback (d1y parity: restore only CB + FSR/TLB) */
	venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_SCTLR,
	    "rb_cb_sctlr", cb, cb_off_base + SMMU_CB_SCTLR, 0u);
	if (restore_actlr) {
		venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_ACTLR,
		    "rb_cb_actlr", cb, cb_off_base + SMMU_CB_ACTLR, o->actlr);
	}
	if (!bypass_only) {
		venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_TTBR0,
		    "rb_cb_ttbr0_lo", cb, cb_off_base + SMMU_CB_TTBR0, o->ttlo);
		venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_TTBR0 + 4u,
		    "rb_cb_ttbr0_hi", cb, cb_off_base + SMMU_CB_TTBR0 + 4u, o->tthi);
		venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_TTBR1,
		    "rb_cb_ttbr1_lo", cb, cb_off_base + SMMU_CB_TTBR1, 0u);
		venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_TTBR1 + 4u,
		    "rb_cb_ttbr1_hi", cb, cb_off_base + SMMU_CB_TTBR1 + 4u, 0u);
		venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_TCR,
		    "rb_cb_tcr", cb, cb_off_base + SMMU_CB_TCR, o->tcr);
		venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_TCR2,
		    "rb_cb_tcr2", cb, cb_off_base + SMMU_CB_TCR2, o->tcr2);
		venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_MAIR0,
		    "rb_cb_mair0", cb, cb_off_base + SMMU_CB_MAIR0, o->mair0);
	}
	venice_wifi_smmu_cb_tbi_sync(wr_ctx, cb_va, cb, cb_off_base, true, false);
	venice_wifi_smmu_wr_traced(wr_ctx, cb_va + SMMU_CB_SCTLR,
	    "rb_cb_sctlr", cb, cb_off_base + SMMU_CB_SCTLR, o->sctlr);
}

static inline void
venice_wifi_commit_cb_orig(struct venice_wifi_link_saved *saved, uint32_t free_smr, uint32_t cb,
    vm_offset_t cb_va, const struct venice_wifi_cb_orig *o, bool mode_bypass, bool actlr_wr)
{
	saved->smmu_match = free_smr;
	saved->smmu_cb = cb;
	saved->smmu_cb_va = cb_va;
	saved->orig_cbar = o->cbar;
	saved->orig_cba2r = o->cba2r;
	saved->orig_cb_sctlr = o->sctlr;
	saved->orig_cb_actlr = o->actlr;
	saved->smmu_actlr_wr = actlr_wr;
	saved->orig_cb_tcr = o->tcr;
	saved->orig_cb_tcr2 = o->tcr2;
	saved->orig_cb_mair0 = o->mair0;
	saved->orig_cb_ttbr0_lo = o->ttlo;
	saved->orig_cb_ttbr0_hi = o->tthi;
	saved->smmu_cb_programmed = true;
	saved->smmu_mode_bypass = mode_bypass;
	saved->smmu_active = true;
}

static inline void
venice_wifi_mhi_er_geom(uint32_t er_idx, uint32_t ner_used, uint32_t msivec0, uint32_t max_msi,
    uint32_t *off_out, uint32_t *elems_out, uint32_t *msivec_out)
{
	uint32_t off = VENICE_MHI_OFF_ER0;
	uint32_t elems = VENICE_MHI_EV0_ELEMS;
	uint32_t vec = msivec0;

	if (er_idx == 1u) {
		off = VENICE_MHI_OFF_ER1;
		elems = VENICE_MHI_EV1_ELEMS;
		vec = 2u;
	} else if (er_idx == 2u) {
		off = VENICE_MHI_OFF_ER2;
		elems = VENICE_MHI_EV2_ELEMS;
		vec = 1u;
	} else if (ner_used >= 3u && msivec0 == 0u) {
		/* Match cnss2.ko: ER0 (CTRL) uses MSI vector 1, ER1 (DATA) uses MSI vector 2. */
		vec = 1u;
	}
	if (max_msi != 0u && vec >= max_msi) {
		vec = 0u;
	}
	if (off_out != NULL) {
		*off_out = off;
	}
	if (elems_out != NULL) {
		*elems_out = elems;
	}
	if (msivec_out != NULL) {
		*msivec_out = vec;
	}
}

static inline void
venice_wifi_mhi_record_ev(struct venice_wifi_link_saved *saved, uint32_t er_idx,
    uint32_t ev_type, uint32_t ch_id, uint32_t dw0)
{
	uint32_t idx;

	/* Always retain the last 8 ER0 events so SYS_ERR/RDDM are never truncated. */
	if (er_idx == 0u) {
		uint32_t h = saved->mhi_er0_hist_head;
		saved->mhi_er0_hist[h].ev_type = (uint8_t)(ev_type & 0xffu);
		saved->mhi_er0_hist[h].ch_id = (uint8_t)(ch_id & 0xffu);
		saved->mhi_er0_hist[h].cc = (uint8_t)((dw0 >> 24) & 0xffu);
		saved->mhi_er0_hist[h].dw0 = dw0;
		saved->mhi_er0_hist_head = (h + 1u) % VENICE_MHI_ER0_HIST_MAX;
		if (saved->mhi_er0_hist_cnt < VENICE_MHI_ER0_HIST_MAX) {
			saved->mhi_er0_hist_cnt++;
		}
		saved->mhi_er0_hist_total++;
	}
	if (saved->mhi_ev_log_cnt >= VENICE_MHI_DIAG_EVS) {
		return;
	}
	/* Keep up to 2 ER0 events + 2 non-ER0 (ER1 DATA) events when IPCR uses ER != 0 */
	if (saved->mhi_ipcr_er_used != 0u) {
		if (er_idx == 0u) {
			if (saved->mhi_ev_er0_logged >= 2u) {
				return;
			}
			saved->mhi_ev_er0_logged++;
		} else {
			if (saved->mhi_ev_erx_logged >= 2u) {
				return;
			}
			saved->mhi_ev_erx_logged++;
		}
	}
	idx = saved->mhi_ev_log_cnt++;
	saved->mhi_ev_log[idx].er = (uint8_t)er_idx;
	saved->mhi_ev_log[idx].ev_type = (uint8_t)ev_type;
	saved->mhi_ev_log[idx].ch_id = (uint8_t)ch_id;
	saved->mhi_ev_log[idx].cc = (uint8_t)((dw0 >> 24) & 0xffu);
	saved->mhi_ev_log[idx].dw0 = dw0;
}

struct venice_mhi_ipcr_rx_pkt {
	uint32_t len;
	uint8_t  data[VENICE_IPCR_RX_SLOT_BYTES];
};

/*
 * Caller serializes against the IPCR worker. Only inspect the fixed backing
 * memory. Never follow a DMA pointer or advance a shared ring. The ordinary
 * pump has already invalidated EC; standalone snapshots refresh EC here.
 */
static inline void
venice_wifi_observe_er2(struct venice_wifi_link_saved *saved, bool ec_fresh)
{
	struct venice_er2_obs *o = &saved->er2_obs;
	const uint8_t *dma = (const uint8_t *)saved->mhi_dma_buf;
	const volatile struct venice_mhi_event_ctxt *ec;
	const volatile struct venice_mhi_tre *ring;
	const uint64_t bytes = VENICE_MHI_EV2_ELEMS * sizeof(*ring);
	const uint64_t base = saved->mhi_iova_base + VENICE_MHI_OFF_ER2;
	uint64_t rp, wp;
	uint32_t next, elapsed;

	if (!o->enabled || o->issue != NULL) {
		return;
	}
	if (saved->mhi_ner_used < 3u || !saved->mhi6_active) {
		o->issue = "inactive";
		return;
	}
	if (saved->mhi_ipcr_er_used == 2u || saved->mhi_er_rp_idx[2] != 0u ||
	    saved->mhi_er_wp_idx[2] != VENICE_MHI_EV2_ELEMS - 1u || saved->ipcr_deferred_wp[2] != 0ULL) {
		o->issue = "owned";
		return;
	}
	if (!dma || saved->mhi_dma_sz < VENICE_MHI_OFF_ER2 + bytes ||
	    saved->mhi_iova_base == 0ULL || base < saved->mhi_iova_base || base + bytes < base) {
		o->issue = "bounds";
		return;
	}
	ec = (const volatile struct venice_mhi_event_ctxt *)(dma + VENICE_MHI_OFF_ECABAP) + 2;
	if (!ec_fresh) {
		hakios_cache_invalidate((uintptr_t)ec, (uintptr_t)ec + sizeof(*ec));
		hakios_barrier();
	}
	rp = ec->rp;
	wp = ec->wp;
	if (ec->ertype != VENICE_MHI_ER_TYPE_VALID || ec->rbase != base || ec->rlen != bytes ||
	    rp < base || rp - base >= bytes || ((rp - base) % sizeof(*ring)) != 0u ||
	    wp != base + bytes - sizeof(*ring)) {
		o->issue = "bad_ctx";
		return;
	}
	next = (uint32_t)((rp - base) / sizeof(*ring));
	if (next < o->seen) {
		/* ER2 has not been credited by this host. A wrap implies ownership
		 * changed or it was reset. Do not decode stale slots. */
		o->issue = "rp_backwards";
		return;
	}
	if (o->reads == 0u) {
		o->first_rp = next;
		o->wp = (uint32_t)((wp - base) / sizeof(*ring));
		o->msi = ec->msivec;
	}
	o->last_rp = next;
	elapsed = (uint32_t)(now_us() - o->start_us);
	if (next != o->seen) {
		ring = (const volatile struct venice_mhi_tre *)(dma + VENICE_MHI_OFF_ER2);
		hakios_cache_invalidate((uintptr_t)&ring[o->seen], (uintptr_t)&ring[next]);
		hakios_barrier();
		while (o->seen < next) {
			uint32_t i = o->seen++;
			o->events[i].before_us = o->reads ? (int32_t)o->prev_us : -1;
			o->events[i].seen_us = elapsed;
			o->events[i].dw0 = ring[i].dword[0];
			o->events[i].dw1 = ring[i].dword[1];
			if (((o->events[i].dw1 >> 16) & 0xffu) == VENICE_MHI_EV_BW_REQ) {
				o->bw++;
			}
		}
	}
	o->prev_us = elapsed;
	o->reads++;
}

static inline bool
venice_wifi_ltssm_is_recovery(uint32_t state)
{
	return (state >= VENICE_LTSSM_RCVRY_LOCK && state <= VENICE_LTSSM_RCVRY_IDLE) ||
	    (state >= VENICE_LTSSM_RCVRY_EQ0 && state <= VENICE_LTSSM_RCVRY_EQ3);
}

/* All calls are serialized by venice_mhi_io_lock. No reads of the
 * controller or endpoint are performed by the recorder. */
static inline void
venice_cap_timing_begin(struct venice_cap_timing *t, uint64_t start_us)
{
	venice_wifi_zero(t, sizeof(*t));
	t->start_us = start_us;
	t->posted_us = t->tx_event_us = t->tx_cc = -1;
	t->previous_us = t->recovery_before_us = t->recovery_us = -1;
	t->down_before_us = t->down_us = -1;
	t->active = true;
}

static inline void
venice_cap_record_link(struct venice_cap_timing *t, uint64_t now, uint32_t source,
    uint32_t elbi, uint32_t lctl)
{
	int32_t delta = (int32_t)(now - t->start_us);
	struct venice_cap_span *span = t->runs ? &t->span[(t->runs - 1u) % VENICE_CAP_SPANS] : NULL;

	if (!t->active || now < t->start_us || now - t->start_us > 0x7fffffffULL ||
	    delta < t->previous_us) {
		return;
	}
	if (t->previous_us >= 0 && (uint32_t)(delta - t->previous_us) > t->max_gap_us) {
		t->max_gap_us = (uint32_t)(delta - t->previous_us);
	}
	if (elbi != 0xffffffffu) {
		if (t->recovery_us < 0 && venice_wifi_ltssm_is_recovery((elbi >> 12) & VENICE_LTSSM_MASK)) {
			t->recovery_before_us = t->previous_us;
			t->recovery_us = delta;
		}
		if (t->down_us < 0 && (elbi & VENICE_ELBI_XMLH_LINK_UP) == 0u) {
			t->down_before_us = t->previous_us;
			t->down_us = delta;
		}
	}
	t->previous_us = delta;
	t->samples++;
	if (span == NULL || span->elbi != elbi || span->lctl != lctl) {
		span = &t->span[t->runs++ % VENICE_CAP_SPANS];
		span->elbi = elbi;
		span->lctl = lctl;
		span->first_us = (uint32_t)delta;
		span->samples = 0u;
		span->sources = 0u;
	}
	span->last_us = (uint32_t)delta;
	span->samples++;
	span->sources |= source;
}

static inline bool
venice_wifi_ipcr_credits_pending(const struct venice_wifi_link_saved *saved)
{
	return saved->ipcr_rx_requeue_count != 0u || saved->ipcr_deferred_wp[0] != 0ULL ||
	    saved->ipcr_deferred_wp[1] != 0ULL || saved->ipcr_deferred_wp[2] != 0ULL;
}

/* Optional, diagnostic only. The normal transport guard keeps its own
 * 10 ms deadline, counters, AER sampling and failure decisions. Reuse a
 * worker wake only between guards and after the matching CH20 completion.
 * Delayed workers skip samples, never try to catch up. */
static inline unsigned
venice_cap_fine_due(const struct venice_cap_timing *t, uint64_t now)
{
	if (!t->fine.enabled || t->fine.unreadable || !t->active ||
	    t->down_us >= 0 || now < t->start_us) {
		return 0u;
	}
	/* Blank control has no transaction, TRE or EOT. Its time origin is
	 * the common software entry immediately before the CAP decision. */
	uint32_t anchor = 0u;
	if (t->blank) {
		if (t->posted_us != -1 || t->tx_tre || t->tx_event_us != -1 || t->tx_cc != -1)
			return 0u;
	} else {
		if (t->posted_us < 0 || t->tx_tre == 0ULL || t->tx_event_us < t->posted_us ||
		    t->tx_cc != VENICE_MHI_CC_EOT) return 0u;
		anchor = (uint32_t)t->tx_event_us;
	}
	uint64_t delta = now - t->start_us;
	if (delta < anchor || t->previous_us < 0 ||
	    delta < (uint64_t)t->previous_us + 1000ULL) {
		return 0u;
	}
	uint64_t age = delta - anchor;
	if (age < 10000ULL && t->fine.early < 10u) {
		return 1u;
	}
	return age >= 40000ULL && age < 55000ULL && t->fine.late < 15u ? 2u : 0u;
}

/* Called under the existing MHI IO lock. No endpoint access, no GPIO,
 * no posting or waiting, and no writes outside the timing report. */
static inline void
venice_cap_fine_sample(struct venice_wifi_link_saved *saved)
{
	struct venice_cap_timing *t = &saved->cap_watch.timing;
	if (!t->fine.enabled || !saved->active || saved->did_teardown ||
	    !saved->power.active || !saved->parf_active || !saved->phy_active ||
	    !saved->dbi_va || !saved->mhi_probe_active || !saved->mhi6_active ||
	    !saved->ipcr_posted || saved->ipcr_fault || saved->ipcr_ep_lost ||
	    saved->ipcr_bar_lost || venice_wifi_ipcr_credits_pending(saved)) {
		return;
	}
	uint64_t before = now_us();
	unsigned window = venice_cap_fine_due(t, before);
	if (!window || before >= saved->cap_watch.next_us ||
	    saved->cap_watch.next_us - before < 100ULL) {
		return;
	}
	uint32_t elbi = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
	if (elbi == ~0u || elbi == 0xdeadbeefu) {
		t->fine.unreadable = true;
		return;
	}
	uint32_t lctl = rd(saved->dbi_va + VENICE_DBI_LINK_CTRL_STATUS);
	uint64_t after = now_us();
	if (lctl == ~0u || lctl == 0xdeadbeefu || after < before ||
	    after - before > 0x7fffffffULL) {
		t->fine.unreadable = true;
		return;
	}
	if (after - before > t->fine.max_read_us) {
		t->fine.max_read_us = (uint32_t)(after - before);
	}
	if (window == 1u) {
		t->fine.early++;
	} else {
		t->fine.late++;
	}
	venice_cap_record_link(t, after, VENICE_CAP_FINE, elbi, lctl);
}

/*
 * R636 stopped producing CH20 completions during WLFW_CAP. On that path an
 * empty event ring gives no reason to touch the endpoint. Sample only local
 * PCIe controller registers, never BAR0/CFG0. AER is sticky: compare against
 * the pre-CAP sample, without writing status back. Permit transient recovery
 * with LINK_UP asserted but DLL_ACTIVE clear for one sample.
 */
static inline bool
venice_wifi_cap_check_root(struct venice_wifi_link_saved *saved, bool start)
{
	struct venice_wifi_cap_watch *watch = &saved->cap_watch;
	vm_offset_t dbi = saved->dbi_va;

	if (saved->ipcr_fault != NULL) {
		return false;
	}
	if (dbi == 0) {
		return true;
	}
	watch->elbi = rd(dbi + VENICE_ELBI_SYS_STTS);
	watch->lctl = rd(dbi + VENICE_DBI_LINK_CTRL_STATUS);
	watch->aer_now = rd(dbi + VENICE_DBI_AER_UNCORR_STS);
	if (watch->timing.active) {
		venice_cap_record_link(&watch->timing, now_us(),
		    start ? VENICE_CAP_BASELINE : VENICE_CAP_TIMER, watch->elbi, watch->lctl);
	}
	if (start) {
		watch->aer_initial = watch->aer_now;
	} else {
		watch->polls++;
	}
	if (!venice_wifi_reg_on(watch->elbi, VENICE_ELBI_XMLH_LINK_UP, VENICE_ELBI_XMLH_LINK_UP) ||
	    watch->lctl == 0xffffffffu || watch->aer_now == 0xffffffffu) {
		saved->ipcr_fault = "link_down";
	} else if ((watch->aer_now & ~watch->aer_initial & VENICE_DBI_AER_COMP_TIMEOUT) != 0u) {
		saved->ipcr_fault = "pcie_cpl_timeout";
	} else if ((watch->lctl & VENICE_DBI_DLL_ACTIVE_BIT) == 0u &&
	    !venice_wifi_ltssm_is_recovery((watch->elbi >> 12) & VENICE_LTSSM_MASK) &&
	    ((watch->elbi >> 12) & VENICE_LTSSM_MASK) != VENICE_LTSSM_L1_IDLE) {
		if (++watch->bad_dll_samples >= 2u) {
			saved->ipcr_fault = "dll_down";
		}
	} else {
		watch->bad_dll_samples = 0u;
	}
	if (saved->ipcr_fault != NULL) {
		saved->ipcr_elbi = watch->elbi;
		saved->ipcr_ep_lost = true;
		saved->ipcr_bar_lost = true;
		return false;
	}
	return true;
}

/* R628: after FW_MEM_READY a CAP request timed out and both BHI and MHI
 * read back all ones. Latch the first failure until the next full probe.
 * Always check the host-side link before reading BAR0. */
static inline bool
venice_wifi_ipcr_accessible(struct venice_wifi_link_saved *saved)
{
	if (saved->ipcr_fault != NULL || saved->mhi_bar_va == 0) {
		return false;
	}
	if (saved->dbi_va != 0) {
		saved->ipcr_elbi = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
		if (saved->ipcr_elbi == 0xffffffffu || !(saved->ipcr_elbi & VENICE_ELBI_XMLH_LINK_UP)) {
			saved->ipcr_fault = "link_down";
			saved->ipcr_bar_lost = true;
			saved->ipcr_ep_lost = true;
			return false;
		}
	}
	saved->ipcr_mhi = rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
	if (saved->ipcr_mhi == 0xffffffffu) {
		saved->ipcr_fault = "bar_unreadable";
		saved->ipcr_bar_lost = true;
	} else if ((saved->ipcr_mhi & VENICE_MHI_STATUS_SYSERR_BIT) != 0u ||
	    ((saved->ipcr_mhi >> VENICE_MHI_STATUS_MHISTATE_SHIFT) & VENICE_MHI_STATUS_MHISTATE_MASK)
	        == VENICE_MHI_STATE_SYS_ERR) {
		saved->ipcr_fault = "mhi_syserr";
#ifdef VENICE_FIG_LATE_H
        vl_first(VL_IPCR_SYS);
#endif
	}
	return saved->ipcr_fault == NULL;
}

/*
 * R649 reached Recovery.RcvrLock with XMLH_LINK_UP still asserted. The old
 * 10-poll loop ran with venice_mhi_io_lock held and aborted before CAP could
 * make progress. Use the same 200 ms observation budget as link bring-up
 * (40 x 5 ms), measured with the monotonic clock. The QRTR worker retries
 * from its normal pump, so DMA consumption continues during recovery.
 * No BAR reads, retrain requests or link power changes are issued here.
 */
#define VENICE_IPCR_LINK_BUDGET_US 200000ULL

static inline bool
venice_wifi_ipcr_can_post(struct venice_wifi_link_saved *saved)
{
	struct venice_wifi_cap_watch *w = &saved->cap_watch;
	uint64_t now, elapsed;
	uint32_t elbi, lctl, state;
	bool active;

	if (!saved->ipcr_posted) {
		return venice_wifi_ipcr_accessible(saved);
	}
	if (saved->ipcr_fault != NULL || saved->mhi_bar_va == 0 || saved->dbi_va == 0) {
		return false;
	}
	now = now_us();
	if (now < saved->ipcr_recheck_us) {
		return false;
	}
	elbi = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
	lctl = rd(saved->dbi_va + VENICE_DBI_LINK_CTRL_STATUS);
	if (w->timing.active) {
		venice_cap_record_link(&w->timing, now_us(), VENICE_CAP_POST_GUARD, elbi, lctl);
	}
	state = (elbi >> 12) & VENICE_LTSSM_MASK;
	active = venice_wifi_ltssm_is_l0(state) && (lctl & VENICE_DBI_DLL_ACTIVE_BIT) != 0u;
	saved->ipcr_elbi = elbi;
	if (!venice_wifi_reg_on(elbi, VENICE_ELBI_XMLH_LINK_UP, VENICE_ELBI_XMLH_LINK_UP) ||
	    lctl == 0xffffffffu) {
		saved->ipcr_fault = "link_down";
		goto fail;
	}
	if (active && saved->ipcr_busy_start_us == 0ULL) {
		return true;
	}
	if (saved->ipcr_busy_start_us == 0ULL) {
		saved->ipcr_busy_start_us = now;
	}
	elapsed = now - saved->ipcr_busy_start_us;
	if (elapsed / 1000ULL > w->max_busy_ms) {
		w->max_busy_ms = (uint32_t)(elapsed / 1000ULL);
	}
	if ((w->state_history & 0xffULL) != state) {
		w->state_history = (w->state_history << 8) | state;
	}
	w->busy_aer = rd(saved->dbi_va + VENICE_DBI_AER_UNCORR_STS);
	w->busy_corr = rd(saved->dbi_va + VENICE_DBI_AER_CORR_STS);
	if (w->busy_aer == 0xffffffffu || w->busy_corr == 0xffffffffu) {
		saved->ipcr_fault = "link_down";
		goto fail;
	}
	if ((w->busy_aer & ~w->aer_initial & VENICE_DBI_AER_COMP_TIMEOUT) != 0u) {
		saved->ipcr_fault = "pcie_cpl_timeout";
		goto fail;
	}
	if (active) {
		w->resumed++;
		saved->ipcr_busy_start_us = 0ULL;
		saved->ipcr_recheck_us = 0ULL;
		return true;
	}
	w->busy_elbi = elbi;
	w->busy_lctl = lctl;
	if (venice_wifi_ltssm_is_recovery(state)) {
		w->recovery++;
	} else if (state == VENICE_LTSSM_L1_IDLE) {
		w->l1_idle++;
	} else {
		w->other++;
	}
	if (elapsed < VENICE_IPCR_LINK_BUDGET_US) {
		w->recover_polls++;
		saved->ipcr_recheck_us = now + 1000ULL;
		return false;
	}
	saved->ipcr_fault = venice_wifi_ltssm_is_recovery(state) ? "recovery_timeout" :
	    (state == VENICE_LTSSM_L1_IDLE ? "l1_idle_timeout" : "ltssm_busy");
fail:
	saved->ipcr_bar_lost = true;
	saved->ipcr_ep_lost = true;
	return false;
}

static inline void
venice_wifi_mhi_ipcr_submit_rx_slot(struct venice_wifi_link_saved *saved, uint32_t slot, bool ring_db);

static uint32_t __attribute__((noinline, unused))
venice_wifi_mhi_drain_er(struct venice_wifi_link_saved *saved, uint32_t er_idx,
    uint32_t *ev_cnt, uint64_t wait_cmd_iova, bool *matched_out,
    struct venice_mhi_ipcr_rx_pkt *out_pkts, unsigned max_pkts, unsigned *out_cnt, bool *out_syserr)
{
	vm_offset_t mhi_va = saved->mhi_bar_va;
	vm_offset_t erdb_va = (saved->mhi_erdboff != 0u) ? (mhi_va + saved->mhi_erdboff + er_idx * 8u) : 0;
	uint8_t *mhi_dma = (uint8_t *)saved->mhi_dma_buf;
	struct venice_mhi_event_ctxt *ec;
	uint32_t er_off = 0u, elems = 0u, cmd_ret = 0u, consumed = 0u;
	struct venice_mhi_tre *er;
	uint64_t er_base, dev_rp;
	uint32_t er_bytes, rp_idx, dev_idx;
	uint32_t requeue_slots[VENICE_IPCR_RX_SLOTS];
	unsigned requeue_cnt = 0u;

	if (matched_out != NULL) {
		*matched_out = false;
	}
	if (mhi_va == 0 || erdb_va == 0 || mhi_dma == NULL || saved->mhi_iova_base == 0ULL || er_idx >= 3u) {
		return 0u;
	}
	venice_wifi_mhi_er_geom(er_idx, saved->mhi_ner_used, 0u, 32u, &er_off, &elems, NULL);
	ec = (struct venice_mhi_event_ctxt *)(mhi_dma + VENICE_MHI_OFF_ECABAP);
	er = (struct venice_mhi_tre *)(mhi_dma + er_off);
	er_base = saved->mhi_iova_base + (uint64_t)er_off;
	er_bytes = elems * (uint32_t)sizeof(struct venice_mhi_tre);

	hakios_cache_invalidate((uintptr_t)ec, (uintptr_t)(ec + VENICE_MHI_MAX_EVENTS));
	hakios_barrier();
	dev_rp = ec[er_idx].rp;
	if (er_idx == saved->mhi_ipcr_er_used && saved->er2_obs.enabled) {
		venice_wifi_observe_er2(saved, true);
	}
	rp_idx = saved->mhi_er_rp_idx[er_idx];
	if (dev_rp < er_base || dev_rp >= er_base + (uint64_t)er_bytes || ((dev_rp - er_base) & 0xfULL) != 0ULL) {
		return 0u;
	}
	dev_idx = (uint32_t)((dev_rp - er_base) / 16ULL);
	if (rp_idx == dev_idx) {
		return 0u;
	}
	/* Before the firmware handoff keep the initial endpoint liveness check. */
	if (saved->ipcr_rx_queued && !saved->ipcr_posted && !venice_wifi_ipcr_accessible(saved)) {
		if (out_syserr != NULL) {
			*out_syserr = true;
		}
		return 0u;
	}

	/* Invalidate device-written ER entries once before scanning; never write back to er[] at runtime. */
	hakios_cache_invalidate((uintptr_t)er, (uintptr_t)er + er_bytes);
	hakios_barrier();
	for (unsigned guard = 0u; guard < elems && rp_idx != dev_idx; guard++) {
		uint32_t dw0 = er[rp_idx].dword[0];
		uint32_t dw1 = er[rp_idx].dword[1];
		uint64_t ptr = er[rp_idx].ptr;
		uint32_t ev_type = (dw1 >> 16) & 0xffu;
		uint32_t ch_id = (dw1 >> 24) & 0xffu;
		uint32_t cc_code = (dw0 >> 24) & 0xffu;

		/* Pause draining before consuming an RX event if the caller's scratch array is full. */
		if (ev_type == VENICE_MHI_EV_XFER && ch_id == VENICE_MHI_CH_IPCR_IN &&
		    out_pkts != NULL && out_cnt != NULL && max_pkts != 0u && *out_cnt >= max_pkts) {
			break;
		}
		consumed++;
		saved->mhi_er_ev_cnt[er_idx]++;
		if (ev_cnt != NULL) {
			(*ev_cnt)++;
		}
		venice_wifi_mhi_record_ev(saved, er_idx, ev_type, ch_id, dw0);
		rp_idx = (rp_idx + 1u) % elems;

		if ((ev_type == VENICE_MHI_EV_STATE_CHANGE && cc_code == VENICE_MHI_STATE_SYS_ERR) ||
		    (ev_type == VENICE_MHI_EV_EE && cc_code == VENICE_MHI_EE_RDDM)) {
			saved->ipcr_fault = ev_type == VENICE_MHI_EV_EE ? "mhi_rddm" : "mhi_syserr";
#ifdef VENICE_FIG_LATE_H
            vl_first(ev_type==VENICE_MHI_EV_EE?VL_ER_DUMP:VL_ER_SYS);
#endif
			if (out_syserr != NULL) {
				*out_syserr = true;
			}
			if (matched_out != NULL) {
				*matched_out = true;
			}
			return 0xeeu;
		} else if (wait_cmd_iova != 0ULL && ev_type == VENICE_MHI_EV_CMD_COMPLETE && ptr == wait_cmd_iova) {
			if (matched_out != NULL) {
				*matched_out = true;
				cmd_ret = cc_code;
			}
		} else if (ev_type == VENICE_MHI_EV_XFER) {
			if (saved->ipcr_posted) {
				uint32_t *tail = saved->cap_watch.last_xfer;
				tail[0] = tail[1];
				tail[1] = tail[2];
				tail[2] = (ch_id << 24) | (cc_code << 16) | (dw0 & 0xffffu);
			}
			if (ch_id == VENICE_MHI_CH_IPCR_OUT) {
				uint64_t ch20_rbase = saved->mhi_iova_base + VENICE_MHI_OFF_CH20;
				uint64_t ch20_rlen = (uint64_t)VENICE_MHI_CHAN_ELEMS *
				    (uint64_t)sizeof(struct venice_mhi_tre);

				if (ptr >= ch20_rbase && ptr < ch20_rbase + ch20_rlen &&
				    ((ptr - ch20_rbase) & 0xfULL) == 0ULL) {
					uint32_t tre_idx = (uint32_t)((ptr - ch20_rbase) / 16ULL);

					saved->mhi_ch20_rp_idx = (tre_idx + 1u) % VENICE_MHI_CHAN_ELEMS;
				} else {
					saved->mhi_ch20_rp_idx =
					    (saved->mhi_ch20_rp_idx + 1u) % VENICE_MHI_CHAN_ELEMS;
				}
				struct venice_cap_timing *t = &saved->cap_watch.timing;
				if (t->active && t->posted_us >= 0 && t->tx_event_us < 0 && ptr == t->tx_tre) {
					t->tx_event_us = (int32_t)(now_us() - t->start_us);
					t->tx_cc = (int32_t)cc_code;
				}
				saved->mhi_ch20_tx_done++;
				saved->mhi_ch20_last_cc = cc_code;
			} else if (ch_id == VENICE_MHI_CH_IPCR_IN && saved->ipcr_dma_buf != NULL &&
			    saved->ipcr_dma_iova != 0ULL) {
				uint32_t xfer_len = dw0 & 0xffffu;
				uint64_t base = saved->ipcr_dma_iova;
				uint64_t ch21_rbase = saved->mhi_iova_base + VENICE_MHI_OFF_CH21;
				uint64_t ch21_rlen = (uint64_t)VENICE_MHI_CHAN_ELEMS *
				    (uint64_t)sizeof(struct venice_mhi_tre);
				struct venice_mhi_tre *rx_ring =
				    (struct venice_mhi_tre *)(mhi_dma + VENICE_MHI_OFF_CH21);
				uint64_t buf_iova = ptr;
				uint32_t slot = ~0u;
				const char *drop = NULL;
				uint8_t *rx_buf = NULL;

				/* MHI XFER event ptr points to the channel TRE IOVA; resolve RX buffer via ring TRE */
				if (ptr >= ch21_rbase && ptr < ch21_rbase + ch21_rlen &&
				    ((ptr - ch21_rbase) & 0xfULL) == 0ULL) {
					uint32_t tre_idx = (uint32_t)((ptr - ch21_rbase) / 16ULL);

					saved->mhi_ch21_rp_idx = (tre_idx + 1u) % VENICE_MHI_CHAN_ELEMS;
					buf_iova = rx_ring[tre_idx].ptr;
				} else {
					saved->mhi_ch21_rp_idx =
					    (saved->mhi_ch21_rp_idx + 1u) % VENICE_MHI_CHAN_ELEMS;
				}
				if (buf_iova >= base) {
					uint64_t rel = buf_iova - base;

					if (rel < (uint64_t)VENICE_IPCR_RX_BYTES &&
					    rel + VENICE_IPCR_RX_SLOT_BYTES <= saved->ipcr_dma_sz &&
					    (rel % VENICE_IPCR_RX_SLOT_BYTES) == 0ULL) {
						slot = (uint32_t)(rel / VENICE_IPCR_RX_SLOT_BYTES);
						rx_buf = (uint8_t *)saved->ipcr_dma_buf +
						    (size_t)slot * VENICE_IPCR_RX_SLOT_BYTES;
						hakios_cache_invalidate((uintptr_t)rx_buf,
						    (uintptr_t)rx_buf + VENICE_IPCR_RX_SLOT_BYTES);
						hakios_barrier();
					}
				}

				saved->mhi_ch21_rx_done++;
				saved->mhi_ch21_last_cc = cc_code;
				if (slot >= VENICE_IPCR_RX_SLOTS) {
					drop = "bad_ptr";
				} else if (cc_code == VENICE_MHI_CC_OVERFLOW) {
					drop = "overflow";
				} else if (cc_code != VENICE_MHI_CC_SUCCESS &&
				    cc_code != VENICE_MHI_CC_EOT &&
				    cc_code != VENICE_MHI_CC_EOB) {
					drop = "bad_cc";
				} else if (xfer_len == 0u) {
					drop = "zero_len";
				} else if (xfer_len > VENICE_IPCR_RX_SLOT_BYTES) {
					drop = "bad_len";
				} else if (out_pkts == NULL || out_cnt == NULL) {
					drop = "no_buf";
				} else if (*out_cnt >= max_pkts) {
					drop = "q_full";
				} else {
					memcpy(out_pkts[*out_cnt].data, rx_buf, xfer_len);
					out_pkts[*out_cnt].len = xfer_len;
					(*out_cnt)++;
					saved->mhi_xfer_rx_cnt++;
				}
				if (drop != NULL && saved->mhi_rx_drop_reason == NULL) {
					saved->mhi_rx_drop_reason = drop;
				}
				if (saved->mhi_rx_diag_cnt < VENICE_MHI_DIAG_RX) {
					uint32_t d_idx = saved->mhi_rx_diag_cnt++;
					uint32_t dump_len = 0u;

					saved->mhi_rx_diag[d_idx].ptr32 = (uint32_t)ptr;
					saved->mhi_rx_diag[d_idx].len = xfer_len;
					saved->mhi_rx_diag[d_idx].slot = slot;
					saved->mhi_rx_diag[d_idx].cc = (uint8_t)cc_code;
					if (rx_buf != NULL && xfer_len != 0u) {
						dump_len = (xfer_len < VENICE_MHI_DIAG_RX_BYTES)
						    ? xfer_len : VENICE_MHI_DIAG_RX_BYTES;
						memcpy(saved->mhi_rx_diag[d_idx].bytes, rx_buf, dump_len);
					}
					saved->mhi_rx_diag[d_idx].bytes_len = (uint8_t)dump_len;
				}
				if (slot < VENICE_IPCR_RX_SLOTS && requeue_cnt < VENICE_IPCR_RX_SLOTS) {
					requeue_slots[requeue_cnt++] = slot;
				}
			}
		}
	}

	if (consumed != 0u) {
		uint32_t last_idx = (rp_idx + elems - 1u) % elems;
		uint64_t new_wp = er_base + (uint64_t)last_idx * (uint64_t)sizeof(struct venice_mhi_tre);

		saved->mhi_er_rp_idx[er_idx] = rp_idx;
		if (saved->ipcr_posted) {
			/* Keep both the latest ER credit and the exact RX buffers to return.
			 * The host can continue consuming DMA, but cannot reuse an RX slot
			 * until the corresponding transfer has been copied out. */
			saved->ipcr_deferred_wp[er_idx] = new_wp;
			for (unsigned r = 0u; r < requeue_cnt; r++) {
				if (saved->ipcr_rx_requeue_count >= VENICE_IPCR_RX_SLOTS) {
					saved->ipcr_fault = "rx_credit_overflow";
					break;
				}
				saved->ipcr_rx_requeue[saved->ipcr_rx_requeue_count++] = (uint8_t)requeue_slots[r];
			}
			return cmd_ret;
		}
		saved->mhi_er_wp_idx[er_idx] = last_idx;
		ec[er_idx].wp = new_wp;
		hakios_cache_clean((uintptr_t)&ec[er_idx].wp, (uintptr_t)&ec[er_idx].wp + sizeof(uint64_t));
		hakios_barrier();
		venice_wifi_mhi_wr_db(erdb_va, new_wp);
		if (saved->ipcr_rx_queued) {
			if (!saved->ipcr_posted && !venice_wifi_ipcr_accessible(saved)) {
				if (out_syserr != NULL) {
					*out_syserr = true;
				}
				return cmd_ret;
			}
		} else {
			(void)rd(mhi_va + VENICE_MHI_STATUS);
		}
	}
	for (unsigned r = 0u; r < requeue_cnt; r++) {
		venice_wifi_mhi_ipcr_submit_rx_slot(saved, requeue_slots[r], r + 1u == requeue_cnt);
	}
	return cmd_ret;
}

static inline uint32_t
venice_wifi_mhi_send_cmd_sync(struct venice_wifi_link_saved *saved, uint32_t *ev_cnt,
    uint32_t cmd_code, uint32_t ch_id)
{
	vm_offset_t mhi_va = saved->mhi_bar_va;
	uint8_t *mhi_dma = (uint8_t *)saved->mhi_dma_buf;
	uint64_t mhi_iova = saved->mhi_iova_base;
	struct venice_mhi_cmd_ctxt *cc =
	    (struct venice_mhi_cmd_ctxt *)(mhi_dma + VENICE_MHI_OFF_CRCBAP);
	struct venice_mhi_tre *cring = (struct venice_mhi_tre *)(mhi_dma + VENICE_MHI_OFF_CRING);
	const uint64_t cr_base = mhi_iova + VENICE_MHI_OFF_CRING;
	uint32_t idx = saved->mhi_cmd_wp_idx;
	uint64_t cmd_iova = cr_base + (uint64_t)idx * (uint64_t)sizeof(struct venice_mhi_tre);
	uint32_t next_idx = (idx + 1u) % VENICE_MHI_CMD_ELEMS;

	if (saved->ipcr_fault != NULL) {
		return 0xeeu;
	}
	cring[idx].ptr = 0ULL;
	cring[idx].dword[0] = 0u;
	cring[idx].dword[1] = (ch_id << 24) | (cmd_code << 16);
	saved->mhi_cmd_wp_idx = next_idx;
	cc->wp = cr_base + (uint64_t)next_idx * (uint64_t)sizeof(struct venice_mhi_tre);
	hakios_cache_flush((uintptr_t)&cring[idx], (uintptr_t)&cring[idx] + sizeof(struct venice_mhi_tre));
	hakios_cache_flush((uintptr_t)cc, (uintptr_t)cc + sizeof(struct venice_mhi_cmd_ctxt));
	venice_wifi_mhi_wr_db(mhi_va + VENICE_MHI_CRDB_LOW, cc->wp);

	for (unsigned ms = 0u; ms < 250u; ms++) {
		bool matched = false;
		uint32_t cc_code = venice_wifi_mhi_drain_er(saved, 0u, ev_cnt, cmd_iova,
		    &matched, NULL, 0u, NULL, NULL);

		if (matched) {
			return cc_code;
		}
		venice_wifi_wait_us(1000u, true);
	}
	return 0u;
}

static inline void
venice_wifi_mhi_cfg_ipcr_chans(uint8_t *mhi_dma, uint64_t mhi_dma_addr, uint32_t erindex, bool enable)
{
	struct venice_mhi_chan_ctxt *ccabap =
	    (struct venice_mhi_chan_ctxt *)(mhi_dma + VENICE_MHI_OFF_CCABAP);
	static const struct {
		uint32_t id;
		uint32_t type;
		uint32_t ring_off;
	} chans[2] = {
		{ VENICE_MHI_CH_IPCR_OUT, VENICE_MHI_CH_TYPE_OUT, VENICE_MHI_OFF_CH20 },
		{ VENICE_MHI_CH_IPCR_IN, VENICE_MHI_CH_TYPE_IN, VENICE_MHI_OFF_CH21 },
	};
	uint32_t chcfg = (enable ? VENICE_MHI_CH_STATE_ENABLED : VENICE_MHI_CH_STATE_DISABLED) |
	    (VENICE_MHI_DB_BRST_DISABLE << 8);

	for (unsigned i = 0u; i < 2u; i++) {
		uint32_t cid = chans[i].id;

		ccabap[cid].chcfg = chcfg;
		ccabap[cid].chtype = chans[i].type;
		ccabap[cid].erindex = erindex;
		if (enable) {
			uint64_t rbase = mhi_dma_addr + (uint64_t)chans[i].ring_off;

			ccabap[cid].rbase = rbase;
			ccabap[cid].rlen = (uint64_t)VENICE_MHI_CHAN_ELEMS * 16ULL;
			ccabap[cid].rp = rbase;
			ccabap[cid].wp = rbase;
		} else {
			ccabap[cid].rbase = 0ULL;
			ccabap[cid].rlen = 0ULL;
			ccabap[cid].rp = 0ULL;
			ccabap[cid].wp = 0ULL;
		}
	}
}

/*
 * Stock mhi.ko mhi_get_capability_offset looks up ID 3 from MHI+0x24
 * during mhi_misc_init_mmio. Only read published headers. Never access
 * the capability control word or issue a bandwidth request/response.
 * Use only the already mapped BAR, before M0 and before the QRTR worker.
 */
static inline bool
venice_wifi_cap_read_ready(const struct venice_wifi_link_saved *saved)
{
	uint32_t elbi = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
	uint32_t lctl = rd(saved->dbi_va + VENICE_DBI_LINK_CTRL_STATUS);

	return venice_wifi_reg_on(elbi, VENICE_ELBI_XMLH_LINK_UP, VENICE_ELBI_XMLH_LINK_UP) &&
	    venice_wifi_ltssm_is_l0((elbi >> 12) & VENICE_LTSSM_MASK) &&
	    venice_wifi_reg_on(lctl, VENICE_DBI_DLL_ACTIVE_BIT | (1u << 27), VENICE_DBI_DLL_ACTIVE_BIT);
}

static bool __attribute__((noinline, unused))
venice_wifi_mhi_cap_headers(struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, const struct venice_wifi_bhi_ops *ops)
{
	struct venice_mhi_cap_view *v = &rep->mhi_caps;
	uint32_t off;

	if (v->status != NULL || ops == NULL || !ops->inspect_mhi_caps) {
		return true;
	}
	v->status = "not_ready";
	if (!ops->perst_trace || !ops->rc_watch || !ops->wlfw_enable || !saved->active ||
	    !saved->power.active || !saved->phy_active || !saved->parf_active ||
	    !saved->dbi_va || !saved->mhi_bar_va || !saved->mhi_probe_active ||
	    saved->mhi6_active || saved->ipcr_ep_lost || saved->ipcr_bar_lost ||
	    rep->dbi_dev_id != 0x012c17cbu || rep->ep_id != 0x111117cbu ||
	    rep->wcn_soc_ver != 0x402b0200u || saved->mhi_bar_pa != 0x40400000ULL ||
	    saved->mhi_bar_size < 0x1000u || VENICE_BAR_PROBE_MAP_SIZE < 0x1000u ||
	    rep->mhi_reglen != 0x100u || rep->mhi6_ver != 0x01000000u ||
	    rep->mhi_bhioff != 0x100u || rep->mhi_bhieoff != 0x224u ||
	    rep->mhi6_pre_st != 0x101u || rep->bhi_post_exec != VENICE_BHI_EXECENV_SBL ||
	    !rep->mhi_pre_amss_used || saved->mhi_chdboff != 0x300u || saved->mhi_erdboff != 0x700u ||
	    saved->mhi_ner_used != 4u || saved->mhi_ipcr_er_used != 1u) {
		return true;
	}
	if (venice_wifi_should_stop(ops->should_stop) || !venice_wifi_cap_read_ready(saved)) {
		goto unavailable;
	}
	off = rd(saved->mhi_bar_va + 0x24u);
	v->head = off;
	if (off == ~0u || off == 0xdeadbeefu) {
		goto unavailable;
	}
	while (off != 0u) {
		uint32_t raw, id;

		/* Restrict to aligned headers in the first 4 KiB, excluding base
		 * registers, BHI/BHIE, and the channel/event doorbell windows. */
		if (off < 0xa8u || off > 0xffcu || (off & 3u) ||
		    (off >= 0x100u && off < 0x180u) || (off >= 0x224u && off < 0x2a4u) ||
		    (off >= 0x300u && off < 0x800u)) {
			v->status = "excluded";
			v->invalid_off = off;
			return true;
		}
		if (v->count >= sizeof(v->offset) / sizeof(v->offset[0])) {
			v->status = "bounded";
			v->invalid_off = off;
			return true;
		}
		for (uint32_t i = 0u; i < v->count; i++) {
			if (off == v->offset[i]) {
				v->status = "cycle";
				v->invalid_off = off;
				return true;
			}
		}
		if (venice_wifi_should_stop(ops->should_stop) || !venice_wifi_cap_read_ready(saved)) {
			goto unavailable;
		}
		raw = rd(saved->mhi_bar_va + off);
		v->offset[v->count] = off;
		v->word[v->count++] = raw;
		if (raw == ~0u || raw == 0xdeadbeefu) {
			goto unavailable;
		}
		id = raw >> 24;
		if (id == 3u) {
			v->status = "bw_cap";
			v->bw_off = off;
			return true;
		}
		if (!id || id > 7u) {
			v->status = "unknown";
			return true;
		}
		off = (raw >> 12) & 0xfffu;
	}
	v->status = v->count ? "no_bw" : "empty";
	return true;
unavailable:
	v->status = "unavailable";
	saved->ipcr_bar_lost = true;
	saved->ipcr_ep_lost = true;
	return false;
}

static inline void
venice_wifi_mhi_enter_m0(struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep,
    const struct venice_wifi_bhi_ops *ops, uint64_t mhi_dma_addr, uint32_t msivec)
{
	vm_offset_t mhi_va = saved->mhi_bar_va;
	uint8_t *mhi_dma = (uint8_t *)saved->mhi_dma_buf;
	uint32_t reglen, chdboff, erdboff, st, new_cfg, ctrl_pre;
	uint32_t limits_mode = (ops != NULL) ? ops->mhi_limits_mode : 0u;
	bool wlfw_on = (ops != NULL) && ops->wlfw_enable;
	bool chan_pre = (ops != NULL) && (ops->mhi_chan_pre != 0u);
	uint32_t wake_mode = (ops != NULL) ? ops->mhi_wake_mode : 0u;
	uint32_t ner_used = (ops != NULL && ops->has_mhi_ner) ? ops->mhi_ner : 4u;
	uint32_t active_ers, ipcr_er, max_msi;
	struct venice_mhi_chan_ctxt *ccabap;
	struct venice_mhi_event_ctxt *ecabap;
	struct venice_mhi_cmd_ctxt *crcbap;
	uint64_t data_lo, data_hi, ctrl_lo, ctrl_hi, end_max, base_root;
	bool m0_ok = false, syserr = false;

	if (ner_used < 1u) {
		ner_used = 1u;
	} else if (ner_used > VENICE_MHI_MAX_EVENTS) {
		ner_used = VENICE_MHI_MAX_EVENTS;
	}
	active_ers = (ner_used >= 3u) ? 3u : 1u;
	ipcr_er = (ops != NULL && ops->has_ipcr_er) ? ops->ipcr_er : ((ner_used >= 2u) ? 1u : 0u);
	if (ipcr_er >= active_ers) {
		ipcr_er = 0u;
	}
	max_msi = (rep->ep_msi_mode_used != 0u) ? (1u << rep->ep_msi_mme_used) : 1u;

	rep->mhi_msivec_used = (msivec == 0u && ner_used >= 3u && max_msi > 1u) ? 1u : msivec;
	if (rep->mhi_msivec_used >= max_msi) {
		rep->mhi_msivec_used = 0u;
	}
	rep->mhi6_ev_cnt = 0u;
	saved->mhi_iova_base = mhi_dma_addr;
	saved->mhi_ner_used = ner_used;
	saved->mhi_ipcr_er_used = ipcr_er;
	for (unsigned e = 0u; e < VENICE_MHI_MAX_EVENTS; e++) {
		saved->mhi_er_rp_idx[e] = 0u;
		saved->mhi_er_wp_idx[e] = 0u;
		saved->mhi_er_ev_cnt[e] = 0u;
	}
	saved->mhi_cmd_wp_idx = 0u;
	saved->mhi_ch20_wp_idx = 0u;
	saved->mhi_ch20_rp_idx = 0u;
	saved->mhi_ch21_wp_idx = 0u;
	saved->mhi_ch21_rp_idx = 0u;
	saved->ipcr_rx_queued = false;
	saved->mhi_xfer_tx_cnt = 0u;
	saved->mhi_xfer_rx_cnt = 0u;
	saved->mhi_ch20_tx_done = 0u;
	saved->mhi_ch21_rx_done = 0u;
	saved->mhi_ch20_last_cc = 0u;
	saved->mhi_ch21_last_cc = 0u;
	saved->mhi_ev_log_cnt = 0u;
	saved->mhi_ev_er0_logged = 0u;
	saved->mhi_ev_erx_logged = 0u;
	saved->mhi_er0_hist_head = 0u;
	saved->mhi_er0_hist_cnt = 0u;
	saved->mhi_er0_hist_total = 0u;
	bzero(saved->mhi_er0_hist, sizeof(saved->mhi_er0_hist));
	saved->mhi_ev_erx_logged = 0u;
	saved->mhi_rx_diag_cnt = 0u;
	saved->mhi_rx_drop_reason = NULL;
	venice_wifi_io_zero(saved->mhi_ev_log, sizeof(saved->mhi_ev_log));
	venice_wifi_io_zero(saved->mhi_rx_diag, sizeof(saved->mhi_rx_diag));
	if (mhi_va == 0 || rep->bar0_size < 0x1000u || mhi_dma == NULL || mhi_dma_addr == 0ULL) {
		rep->mhi6_status = "mhi_prereq_skip";
		rep->mhi6_m0_ok = false;
		return;
	}
	reglen = rd(mhi_va + VENICE_MHI_REGLEN);
	rep->mhi6_ver = rd(mhi_va + VENICE_MHI_VER);
	if (!saved->mhi_mmio_modified) {
		rep->mhi6_pre_cfg = rd(mhi_va + VENICE_MHI_CFG);
	}
	chdboff = rd(mhi_va + VENICE_MHI_CHDBOFF);
	erdboff = rd(mhi_va + VENICE_MHI_ERDBOFF);
	if (reglen == 0u || reglen == 0xffffffffu || chdboff == 0u || erdboff == 0u ||
	    (uint64_t)chdboff + (uint64_t)VENICE_MHI_MAX_CHANNELS * 8ULL > rep->bar0_size ||
	    (uint64_t)erdboff + (uint64_t)VENICE_MHI_MAX_EVENTS * 8ULL > rep->bar0_size) {
		rep->mhi6_status = "bad_mhi_regs";
		rep->mhi6_m0_ok = false;
		return;
	}

	if (!saved->mhi_mmio_modified) {
		saved->orig_mhi_cfg = rep->mhi6_pre_cfg;
		saved->orig_mhi_ctrl = rd(mhi_va + VENICE_MHI_CTRL);
		saved->orig_mhi_ccabap = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_CCABAP_LOW, VENICE_MHI_CCABAP_HIGH);
		saved->orig_mhi_ecabap = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_ECABAP_LOW, VENICE_MHI_ECABAP_HIGH);
		saved->orig_mhi_crcbap = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_CRCBAP_LOW, VENICE_MHI_CRCBAP_HIGH);
		saved->orig_mhi_ctrlbase = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_CTRLBASE_LOW, VENICE_MHI_CTRLBASE_HIGH);
		saved->orig_mhi_ctrllimit = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_CTRLLIMIT_LOW, VENICE_MHI_CTRLLIMIT_HIGH);
		saved->orig_mhi_database = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_DATABASE_LOW, VENICE_MHI_DATABASE_HIGH);
		saved->orig_mhi_datalimit = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_DATALIMIT_LOW, VENICE_MHI_DATALIMIT_HIGH);
		saved->mhi_chdboff = chdboff;
		saved->mhi_erdboff = erdboff;
	}

	for (unsigned ms = 0u; ms < 250u; ms++) {
		if ((rd(mhi_va + VENICE_MHI_CTRL) & VENICE_MHI_CTRL_RESET_BIT) == 0u) {
			break;
		}
		venice_wifi_wait_us(1000u, true);
	}
	if ((rd(mhi_va + VENICE_MHI_CTRL) & VENICE_MHI_CTRL_RESET_BIT) != 0u) {
		rep->mhi6_pre_st = rd(mhi_va + VENICE_MHI_STATUS);
		rep->mhi6_status = "reset_stuck";
		rep->mhi6_m0_ok = false;
		return;
	}
	for (unsigned ms = 0u; ms < 500u; ms++) {
		st = rd(mhi_va + VENICE_MHI_STATUS);
		rep->mhi6_pre_st = st;
		if ((st & VENICE_MHI_STATUS_SYSERR_BIT) != 0u) {
			rep->mhi6_status = "mhi_syserr";
			rep->mhi6_m0_ok = false;
			return;
		}
		if ((st & VENICE_MHI_STATUS_READY_BIT) != 0u) {
			break;
		}
		venice_wifi_wait_us(1000u, true);
	}
	if ((rep->mhi6_pre_st & VENICE_MHI_STATUS_READY_BIT) == 0u) {
		rep->mhi6_status = "not_ready";
		rep->mhi6_m0_ok = false;
		return;
	}

	venice_wifi_io_zero(mhi_dma, saved->mhi_dma_sz);
	ccabap = (struct venice_mhi_chan_ctxt *)(mhi_dma + VENICE_MHI_OFF_CCABAP);
	ecabap = (struct venice_mhi_event_ctxt *)(mhi_dma + VENICE_MHI_OFF_ECABAP);
	crcbap = (struct venice_mhi_cmd_ctxt *)(mhi_dma + VENICE_MHI_OFF_CRCBAP);

	/* Match mhi_init_dev_ctxt: leave CCABAP CHSTATE=0 (DISABLED) until START_CHAN unless opt-in */
	venice_wifi_mhi_cfg_ipcr_chans(mhi_dma, mhi_dma_addr, ipcr_er, chan_pre);
	rep->mhi6_pre_ch20_cfg = ccabap[VENICE_MHI_CH_IPCR_OUT].chcfg;

	for (uint32_t e = 0u; e < active_ers; e++) {
		uint32_t er_off = 0u, elems = 0u, er_vec = 0u;
		uint64_t er_base, er_wp;

		venice_wifi_mhi_er_geom(e, ner_used, msivec, max_msi, &er_off, &elems, &er_vec);
		er_base = mhi_dma_addr + (uint64_t)er_off;
		er_wp = er_base + (uint64_t)(elems - 1u) * 16ULL;
		ecabap[e].intmod = 0u;
		ecabap[e].ertype = VENICE_MHI_ER_TYPE_VALID;
		ecabap[e].msivec = er_vec;
		ecabap[e].rbase = er_base;
		ecabap[e].rlen = (uint64_t)elems * 16ULL;
		ecabap[e].rp = er_base;
		ecabap[e].wp = er_wp;
		saved->mhi_er_rp_idx[e] = 0u;
		saved->mhi_er_wp_idx[e] = elems - 1u;
	}
	rep->mhi6_pre_ec0_cfg = ecabap[0].ertype | ((ecabap[0].msivec & 0xffu) << 16);

	crcbap->rbase = mhi_dma_addr + VENICE_MHI_OFF_CRING;
	crcbap->rlen = (uint64_t)VENICE_MHI_CMD_ELEMS * 16ULL;
	crcbap->rp = crcbap->rbase;
	crcbap->wp = crcbap->rbase;

	hakios_cache_flush((uintptr_t)mhi_dma, (uintptr_t)mhi_dma + saved->mhi_dma_sz);
	hakios_barrier();

	rep->mhi6_ccabap_iova = mhi_dma_addr + VENICE_MHI_OFF_CCABAP;
	rep->mhi6_ecabap_iova = mhi_dma_addr + VENICE_MHI_OFF_ECABAP;
	rep->mhi6_crcbap_iova = mhi_dma_addr + VENICE_MHI_OFF_CRCBAP;
	rep->mhi6_m0_attempted = true;

	base_root = (mhi_dma_addr == VENICE_WIFI_IOVA_MHI_BASE) ? VENICE_WIFI_IOVA_BASE : mhi_dma_addr;
	data_lo = base_root;
	end_max = mhi_dma_addr + (uint64_t)saved->mhi_dma_sz;
	if (rep->smmu_iova_end > end_max) {
		end_max = rep->smmu_iova_end;
	}
	if (wlfw_on || limits_mode == 2u) {
		uint64_t min_end = saved->s1_active
		    ? (saved->s1_iova_root + ((uint64_t)VENICE_WCN_MAX_L3_TABLES << 21))
		    : VENICE_WIFI_LOW_PA_LIMIT;

		if (min_end > end_max) {
			end_max = min_end;
		}
	}
	data_hi = end_max - 1ULL;
	/* Match mhi_init_mmio: CTRLBASE/LIMIT and DATABASE/LIMIT cover unified [iova_start..iova_stop] by default */
	ctrl_lo = (limits_mode == 1u) ? mhi_dma_addr : data_lo;
	ctrl_hi = (limits_mode == 1u) ? (mhi_dma_addr + (uint64_t)saved->mhi_dma_sz - 1ULL) : data_hi;

	saved->mhi_mmio_modified = true;
	venice_wifi_mhi_wr64(mhi_va, VENICE_MHI_CCABAP_LOW, VENICE_MHI_CCABAP_HIGH, rep->mhi6_ccabap_iova);
	venice_wifi_mhi_wr64(mhi_va, VENICE_MHI_ECABAP_LOW, VENICE_MHI_ECABAP_HIGH, rep->mhi6_ecabap_iova);
	venice_wifi_mhi_wr64(mhi_va, VENICE_MHI_CRCBAP_LOW, VENICE_MHI_CRCBAP_HIGH, rep->mhi6_crcbap_iova);
	venice_wifi_mhi_wr64(mhi_va, VENICE_MHI_CTRLBASE_LOW, VENICE_MHI_CTRLBASE_HIGH, ctrl_lo);
	venice_wifi_mhi_wr64(mhi_va, VENICE_MHI_CTRLLIMIT_LOW, VENICE_MHI_CTRLLIMIT_HIGH, ctrl_hi);
	venice_wifi_mhi_wr64(mhi_va, VENICE_MHI_DATABASE_LOW, VENICE_MHI_DATABASE_HIGH, data_lo);
	venice_wifi_mhi_wr64(mhi_va, VENICE_MHI_DATALIMIT_LOW, VENICE_MHI_DATALIMIT_HIGH, data_hi);

	new_cfg = (saved->orig_mhi_cfg & ~(VENICE_MHI_CFG_NER_MASK | VENICE_MHI_CFG_NHWER_MASK)) |
	    ((ner_used & 0xffu) << VENICE_MHI_CFG_NER_SHIFT);
	wr(mhi_va + VENICE_MHI_CFG, new_cfg);
	rep->mhi6_post_cfg = rd(mhi_va + VENICE_MHI_CFG);

	if (rep->mhi6_post_cfg == new_cfg && !venice_wifi_mhi_cap_headers(saved, rep, ops)) {
		rep->mhi6_status = "caps_unavailable";
		rep->mhi6_m0_ok = false;
		return;
	}
	for (uint32_t e = 0u; e < active_ers; e++) {
		venice_wifi_mhi_wr_db(mhi_va + erdboff + e * 8u, ecabap[e].wp);
	}
	if (wake_mode == 1u && (uint64_t)chdboff + 0x400ULL <= rep->bar0_size) {
		venice_wifi_mhi_wr_db(mhi_va + chdboff + 0x3f8u, 1ULL);
	}
	ctrl_pre = rd(mhi_va + VENICE_MHI_CTRL);
	wr(mhi_va + VENICE_MHI_CTRL,
	    (ctrl_pre & ~(VENICE_MHI_CTRL_RESET_BIT | VENICE_MHI_CTRL_MHISTATE_MASK)) |
	    (VENICE_MHI_STATE_M0 << VENICE_MHI_CTRL_MHISTATE_SHIFT));
	(void)rd(mhi_va + VENICE_MHI_CTRL);

	for (unsigned ms = 0u; ms < 250u; ms++) {
		st = rd(mhi_va + VENICE_MHI_STATUS);
		rep->mhi6_post_st = st;
		if ((st & VENICE_MHI_STATUS_SYSERR_BIT) != 0u) {
			syserr = true;
			break;
		}
		if (((st >> VENICE_MHI_STATUS_MHISTATE_SHIFT) & VENICE_MHI_STATUS_MHISTATE_MASK) ==
		    VENICE_MHI_STATE_M0) {
			m0_ok = true;
			break;
		}
		venice_wifi_wait_us(1000u, true);
	}
	if (m0_ok && wake_mode == 2u && (uint64_t)chdboff + 0x400ULL <= rep->bar0_size) {
		venice_wifi_mhi_wr_db(mhi_va + chdboff + 0x3f8u, 1ULL);
	}

	rep->mhi6_post_ctrl = rd(mhi_va + VENICE_MHI_CTRL);
	rep->mhi6_rd_ccabap = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_CCABAP_LOW, VENICE_MHI_CCABAP_HIGH);
	rep->mhi6_rd_ecabap = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_ECABAP_LOW, VENICE_MHI_ECABAP_HIGH);
	rep->mhi6_rd_crcbap = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_CRCBAP_LOW, VENICE_MHI_CRCBAP_HIGH);
	rep->mhi6_rd_ctrlbase = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_CTRLBASE_LOW, VENICE_MHI_CTRLBASE_HIGH);
	rep->mhi6_rd_ctrllimit = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_CTRLLIMIT_LOW, VENICE_MHI_CTRLLIMIT_HIGH);
	rep->mhi6_rd_database = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_DATABASE_LOW, VENICE_MHI_DATABASE_HIGH);
	rep->mhi6_rd_datalimit = venice_wifi_mhi_rd64(mhi_va, VENICE_MHI_DATALIMIT_LOW, VENICE_MHI_DATALIMIT_HIGH);
	if (saved->bhi_va != 0) {
		rep->mhi6_bhi_exec = rd(saved->bhi_va + VENICE_BHI_EXECENV);
		rep->mhi6_bhi_st = rd(saved->bhi_va + VENICE_BHI_STATUS);
		rep->mhi6_bhi_err = rd(saved->bhi_va + VENICE_BHI_ERRCODE);
		rep->mhi6_bhi_dbg1 = rd(saved->bhi_va + VENICE_BHI_ERRDBG1);
	}
	venice_wifi_capture_smmu_faults(saved->smmu_va, saved->smmu_cb_va, rep);
	rep->mhi6_smmu_sgfsr = rep->smmu_sgfsr;
	rep->mhi6_smmu_cb_fsr = rep->smmu_cb_fsr;

	rep->mhi6_m0_ok = m0_ok;
	if (!m0_ok) {
		rep->mhi6_status = syserr ? "m0_syserr" : "m0_timeout";
		return;
	}
	rep->mhi6_status = "m0_ok";
	saved->mhi6_active = true;
	(void)venice_wifi_mhi_drain_er(saved, 0u, &rep->mhi6_ev_cnt, 0ULL, NULL, NULL, 0u, NULL, NULL);
	if (saved->ipcr_fault != NULL) {
		rep->mhi6_m0_ok = false;
		rep->mhi6_status = saved->ipcr_fault;
	}
}

static inline void
venice_wifi_mhi_start_ipcr_chans(struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep,
    uint64_t mhi_dma_addr)
{
	vm_offset_t mhi_va = saved->mhi_bar_va;
	uint8_t *mhi_dma = (uint8_t *)saved->mhi_dma_buf;
	uint32_t erdboff = saved->mhi_erdboff;

	if (mhi_va == 0 || mhi_dma == NULL || mhi_dma_addr == 0ULL || erdboff == 0u || !rep->mhi6_m0_ok) {
		return;
	}
	venice_wifi_mhi_cfg_ipcr_chans(mhi_dma, mhi_dma_addr, saved->mhi_ipcr_er_used, true);
	hakios_cache_flush((uintptr_t)(mhi_dma + VENICE_MHI_OFF_CCABAP),
	    (uintptr_t)(mhi_dma + VENICE_MHI_OFF_CCABAP +
	    (VENICE_MHI_CH_IPCR_IN + 1u) * (uint32_t)sizeof(struct venice_mhi_chan_ctxt)));
	hakios_barrier();
	(void)venice_wifi_mhi_drain_er(saved, 0u, &rep->mhi6_ev_cnt, 0ULL, NULL, NULL, 0u, NULL, NULL);
	rep->mhi6_cmd20_cc = venice_wifi_mhi_send_cmd_sync(saved, &rep->mhi6_ev_cnt,
	    VENICE_MHI_CMD_START_CHAN, VENICE_MHI_CH_IPCR_OUT);
	rep->mhi6_cmd21_cc = venice_wifi_mhi_send_cmd_sync(saved, &rep->mhi6_ev_cnt,
	    VENICE_MHI_CMD_START_CHAN, VENICE_MHI_CH_IPCR_IN);

	rep->mhi6_post_st = rd(mhi_va + VENICE_MHI_STATUS);
	venice_wifi_capture_smmu_faults(saved->smmu_va, saved->smmu_cb_va, rep);
	rep->mhi6_ready = rep->mhi6_m0_ok &&
	    rep->mhi6_cmd20_cc == VENICE_MHI_CC_SUCCESS &&
	    rep->mhi6_cmd21_cc == VENICE_MHI_CC_SUCCESS;
	if (saved->ipcr_fault != NULL) {
		rep->mhi6_ready = false;
		rep->mhi6_status = saved->ipcr_fault;
	} else if (rep->mhi6_ready) {
		rep->mhi6_status = "mhi_ok";
	} else if (rep->mhi6_cmd20_cc == 0u || rep->mhi6_cmd21_cc == 0u) {
		rep->mhi6_status = "cmd_timeout";
	} else {
		rep->mhi6_status = "cmd_err";
	}
}

static inline void
venice_wifi_mhi_setup(struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep,
    const struct venice_wifi_bhi_ops *ops, uint64_t mhi_dma_addr, uint32_t msivec)
{
	venice_wifi_mhi_enter_m0(saved, rep, ops, mhi_dma_addr, msivec);
	if (rep->mhi6_m0_ok) {
		venice_wifi_mhi_start_ipcr_chans(saved, rep, mhi_dma_addr);
	}
}

static inline bool
venice_wifi_smmu_map_dyn(struct venice_wifi_link_saved *saved, const struct venice_wifi_bhi_ops *ops,
    size_t req_bytes, bool prefer_contig, uint64_t *iova_out, void **buf_out, size_t *alloc_sz_out)
{
	size_t alloc_sz;
	void *buf = NULL;
	bool is_contig = false;
	uint64_t iova = 0ULL;

	if (saved == NULL || ops == NULL || req_bytes == 0u ||
	    saved->wlfw_seg_cnt >= VENICE_WCN_MAX_WLFW_SEGS || ops->virt_to_phys == NULL) {
		return false;
	}
	alloc_sz = venice_wifi_round_16k(req_bytes);
	if (alloc_sz == 0u) {
		return false;
	}
	if (saved->s1_active) {
		uint64_t *l1 = (uint64_t *)saved->pt_pages[0];
		uint64_t *l2 = (l1 != NULL) ? (l1 + 512u) : NULL;
		uint64_t *l3_tables[VENICE_WCN_MAX_L3_TABLES];
		unsigned need_l3;

		if (l1 == NULL || l2 == NULL || saved->pt_page_cnt == 0u || saved->wlfw_next_iova == 0ULL) {
			return false;
		}
		iova = saved->wlfw_next_iova;
		if (((iova + (uint64_t)alloc_sz - 1ULL) >> 30) != (saved->s1_iova_root >> 30)) {
			return false;
		}
		need_l3 = (unsigned)((((iova + (uint64_t)alloc_sz) - saved->s1_iova_root) + 0x1fffffULL) >> 21);
		if (need_l3 > VENICE_WCN_MAX_L3_TABLES) {
			return false;
		}
		/* cnss_wlfw_request_mem_ind_cb requests DMA_ATTR_FORCE_CONTIGUOUS
		 * only for type 1. cnss_pci_alloc_fw_mem falls back to a normal
		 * allocation on failure. Neither path changes the advertised IOVA. */
		bool low32 = (ops->bhi_flags & VENICE_WIFI_OPT_S1_LOW32) != 0u;
		prefer_contig = prefer_contig && !low32 && ops->free_contig != NULL &&
		    saved->contig_free_fn != NULL;
		buf = venice_wifi_alloc_s1_buf(ops, alloc_sz, low32, prefer_contig, &is_contig);
		if (buf != NULL && prefer_contig && is_contig &&
		    !venice_wifi_check_pa_contig(ops->virt_to_phys, buf, alloc_sz)) {
			ops->free_contig(buf, alloc_sz);
			buf = venice_wifi_alloc_s1_buf(ops, alloc_sz, false, false, &is_contig);
		}
		if (buf == NULL) {
			return false;
		}
		for (unsigned k = 0u; k < VENICE_WCN_MAX_L3_TABLES; k++) {
			l3_tables[k] = NULL;
		}
		for (unsigned k = (unsigned)((iova - saved->s1_iova_root) >> 21); k < need_l3; k++) {
			unsigned l2_slot = (unsigned)((saved->s1_iova_root >> 21) & 0x1ffu) + k;

			if (l2_slot >= 512u) {
				venice_wifi_release_dma_slot(saved, &buf, &alloc_sz, &is_contig, NULL, NULL);
				return false;
			}
			if ((l2[l2_slot] & 3ULL) == 3ULL) {
				l3_tables[k] = (uint64_t *)(uintptr_t)venice_wifi_find_pt_subpage(saved,
				    ops->virt_to_phys, l2[l2_slot]);
				if (l3_tables[k] == NULL) {
					venice_wifi_release_dma_slot(saved, &buf, &alloc_sz, &is_contig, NULL, NULL);
					return false;
				}
			} else {
				unsigned alloc_idx = saved->pt_used_l3_cnt;
				unsigned p_idx = (alloc_idx < 2u) ? 0u : (1u + ((alloc_idx - 2u) >> 2));
				unsigned sub = (alloc_idx < 2u) ? (2u + alloc_idx) : ((alloc_idx - 2u) & 3u);
				uint64_t p_pa;

				if (alloc_idx >= VENICE_WCN_MAX_L3_TABLES || p_idx >= VENICE_WCN_MAX_PT_PAGES) {
					venice_wifi_release_dma_slot(saved, &buf, &alloc_sz, &is_contig, NULL, NULL);
					return false;
				}
				if (p_idx >= saved->pt_page_cnt) {
					saved->pt_pages[p_idx] = venice_wifi_alloc_s1_buf(ops, 0x4000u,
					    false, false, &saved->pt_is_contig[p_idx]);
					saved->pt_sizes[p_idx] = 0x4000u;
					if (saved->pt_pages[p_idx] == NULL) {
						venice_wifi_release_dma_slot(saved, &buf, &alloc_sz, &is_contig, NULL, NULL);
						return false;
					}
					saved->pt_page_cnt = p_idx + 1u;
				}
				p_pa = ops->virt_to_phys((vm_offset_t)saved->pt_pages[p_idx]);
				if (p_pa == 0ULL || (p_pa & 0xfffULL) != 0ULL) {
					venice_wifi_release_dma_slot(saved, &buf, &alloc_sz, &is_contig, NULL, NULL);
					return false;
				}
				l3_tables[k] = ((uint64_t *)saved->pt_pages[p_idx]) + (size_t)sub * 512u;
				l2[l2_slot] = (p_pa + (uint64_t)sub * 0x1000ULL) | 3ULL;
				saved->pt_used_l3_cnt = alloc_idx + 1u;
			}
		}
		if (!venice_wifi_smmu_map_buf(l3_tables, need_l3, ops->virt_to_phys, 0ULL,
		        saved->s1_iova_root, iova, buf, alloc_sz, saved->s1_pte_attr)) {
			venice_wifi_release_dma_slot(saved, &buf, &alloc_sz, &is_contig, NULL, NULL);
			return false;
		}
		hakios_cache_flush((uintptr_t)buf, (uintptr_t)buf + alloc_sz);
		for (unsigned p = 0u; p < saved->pt_page_cnt; p++) {
			hakios_cache_flush((uintptr_t)saved->pt_pages[p],
			    (uintptr_t)saved->pt_pages[p] + saved->pt_sizes[p]);
		}
		hakios_barrier();
		if (saved->smmu_cb_va != 0 && saved->smmu_pages_cnt != 0u && saved->smmu_pages_bytes != 0u) {
			struct venice_wifi_smmu_wr_ctx ctx = {
				.trace_wr = ops->trace_smmu_wr,
				/* Keep TLBSYNC + TLBSTATUS polling. Trace delays must be explicit
				 * during the firmware's active REQUEST_MEM exchange. */
				.wait_ms  = ops->wlfw_smmu_wr_ms,
			};
			uint32_t cb_off_base = (saved->smmu_pages_cnt + saved->smmu_cb) * saved->smmu_pages_bytes;

			lck_mtx_lock(&hakios_smmu_lock);
			venice_wifi_smmu_cb_tbi_sync(&ctx, saved->smmu_cb_va, saved->smmu_cb, cb_off_base, true, false);
			lck_mtx_unlock(&hakios_smmu_lock);
		}
		saved->wlfw_next_iova = iova + (uint64_t)alloc_sz;
	} else {
		uint64_t pa;

		if (ops->alloc_contig_low32 == NULL) {
			return false;
		}
		buf = ops->alloc_contig_low32(alloc_sz);
		if (buf == NULL) {
			return false;
		}
		is_contig = true;
		pa = ops->virt_to_phys((vm_offset_t)buf);
		if (pa == 0ULL || pa + (uint64_t)alloc_sz > VENICE_WIFI_LOW_PA_LIMIT ||
		    !venice_wifi_check_pa_contig(ops->virt_to_phys, buf, alloc_sz)) {
			venice_wifi_release_dma_slot(saved, &buf, &alloc_sz, &is_contig, NULL, NULL);
			return false;
		}
		venice_wifi_io_zero(buf, alloc_sz);
		hakios_cache_flush((uintptr_t)buf, (uintptr_t)buf + alloc_sz);
		hakios_barrier();
		iova = pa;
	}
	{
		unsigned si = saved->wlfw_seg_cnt++;

		saved->wlfw_seg_bufs[si] = buf;
		saved->wlfw_seg_sz[si] = alloc_sz;
		saved->wlfw_seg_iova[si] = iova;
		saved->wlfw_seg_pa[si] = ops->virt_to_phys((vm_offset_t)buf);
		saved->wlfw_seg_is_contig[si] = is_contig;
		saved->wlfw_seg_is_low_io[si] = false;
	}
	if (iova_out != NULL) {
		*iova_out = iova;
	}
	if (buf_out != NULL) {
		*buf_out = buf;
	}
	if (alloc_sz_out != NULL) {
		*alloc_sz_out = alloc_sz;
	}
	return true;
}

static inline void
venice_wifi_mhi_ipcr_submit_rx_slot(struct venice_wifi_link_saved *saved, uint32_t slot, bool ring_db)
{
	uint8_t *mhi_dma;
	struct venice_mhi_chan_ctxt *cc;
	struct venice_mhi_tre *rx_ring;
	size_t slot_off;
	uint8_t *rx_buf;
	uint32_t wp, next_wp;
	uint64_t next_wp_iova;

	if (saved == NULL || saved->mhi_dma_buf == NULL || saved->ipcr_dma_buf == NULL ||
	    saved->mhi_bar_va == 0 || slot >= VENICE_IPCR_RX_SLOTS || saved->ipcr_fault != NULL) {
		return;
	}
	slot_off = (size_t)slot * VENICE_IPCR_RX_SLOT_BYTES;
	if (slot_off + VENICE_IPCR_RX_SLOT_BYTES > saved->ipcr_dma_sz) {
		return;
	}
	mhi_dma = (uint8_t *)saved->mhi_dma_buf;
	cc = (struct venice_mhi_chan_ctxt *)(mhi_dma + VENICE_MHI_OFF_CCABAP);
	rx_ring = (struct venice_mhi_tre *)(mhi_dma + VENICE_MHI_OFF_CH21);
	rx_buf = (uint8_t *)saved->ipcr_dma_buf + slot_off;
	wp = saved->mhi_ch21_wp_idx % VENICE_MHI_CHAN_ELEMS;
	next_wp = (wp + 1u) % VENICE_MHI_CHAN_ELEMS;
	next_wp_iova = saved->mhi_iova_base + VENICE_MHI_OFF_CH21 +
	    (uint64_t)next_wp * (uint64_t)sizeof(struct venice_mhi_tre);

	rx_ring[wp].ptr = saved->ipcr_dma_iova + (uint64_t)slot * (uint64_t)VENICE_IPCR_RX_SLOT_BYTES;
	rx_ring[wp].dword[0] = VENICE_IPCR_RX_SLOT_BYTES;
	rx_ring[wp].dword[1] = (VENICE_MHI_PKT_TYPE_TRANSFER << 16) | VENICE_MHI_TRE_IEOT_BIT;
	saved->mhi_ch21_wp_idx = next_wp;
	cc[VENICE_MHI_CH_IPCR_IN].wp = next_wp_iova;
	/* Flush rx_buf + TRE + cc[21].wp ONLY (avoids dirtying line 0x380 shared with cc[21].rp). */
	hakios_cache_flush((uintptr_t)rx_buf, (uintptr_t)rx_buf + VENICE_IPCR_RX_SLOT_BYTES);
	hakios_cache_clean((uintptr_t)&rx_ring[wp], (uintptr_t)&rx_ring[wp] + sizeof(struct venice_mhi_tre));
	hakios_cache_clean((uintptr_t)&cc[VENICE_MHI_CH_IPCR_IN].wp,
	    (uintptr_t)&cc[VENICE_MHI_CH_IPCR_IN].wp + sizeof(uint64_t));
	hakios_barrier();
	if (ring_db) {
		if (saved->ipcr_posted && !venice_wifi_ipcr_can_post(saved)) {
			return;
		}
		venice_wifi_mhi_wr_db(saved->mhi_bar_va + saved->mhi_chdboff + VENICE_MHI_CH_IPCR_IN * 8u,
		    next_wp_iova);
		if (!saved->ipcr_posted) {
			(void)venice_wifi_ipcr_accessible(saved);
		}
	}
}

static inline bool
venice_wifi_mhi_ipcr_prequeue_rx(struct venice_wifi_link_saved *saved)
{
	if (saved == NULL || !saved->mhi6_active || saved->mhi_bar_va == 0 ||
	    saved->mhi_dma_buf == NULL || saved->ipcr_dma_buf == NULL || saved->ipcr_dma_iova == 0ULL) {
		return false;
	}
	if (saved->ipcr_dma_sz < (size_t)VENICE_IPCR_RX_BYTES ||
	    saved->ipcr_fault != NULL) {
		return false;
	}
	if (saved->ipcr_rx_queued) {
		return true;
	}
	if (!venice_wifi_ipcr_accessible(saved)) {
		return false;
	}
	for (uint32_t s = 0u; s < VENICE_IPCR_RX_SLOTS; s++) {
		venice_wifi_mhi_ipcr_submit_rx_slot(saved, s, s + 1u == VENICE_IPCR_RX_SLOTS);
	}
	saved->ipcr_rx_queued = saved->ipcr_fault == NULL;
	return saved->ipcr_rx_queued;
}

/* Called once per pump, including when the DMA ring is now empty. A failed
 * readiness check leaves each pending item untouched until the next pump. */
static inline void
venice_wifi_ipcr_return_credits(struct venice_wifi_link_saved *saved)
{
	uint8_t *dma = (uint8_t *)saved->mhi_dma_buf;
	struct venice_mhi_event_ctxt *ec = (struct venice_mhi_event_ctxt *)(dma + VENICE_MHI_OFF_ECABAP);

	for (unsigned e = 0u; e < 3u; e++) {
		uint64_t wp = saved->ipcr_deferred_wp[e];
		uint32_t off;

		if (wp == 0ULL) {
			continue;
		}
		if (!venice_wifi_ipcr_can_post(saved)) {
			return;
		}
		venice_wifi_mhi_er_geom(e, saved->mhi_ner_used, 0u, 32u, &off, NULL, NULL);
		saved->mhi_er_wp_idx[e] = (uint32_t)((wp - saved->mhi_iova_base - off) / sizeof(struct venice_mhi_tre));
		ec[e].wp = wp;
		hakios_cache_clean((uintptr_t)&ec[e].wp, (uintptr_t)&ec[e].wp + sizeof(uint64_t));
		hakios_barrier();
		venice_wifi_mhi_wr_db(saved->mhi_bar_va + saved->mhi_erdboff + e * 8u, wp);
		saved->ipcr_deferred_wp[e] = 0ULL;
	}
	if (saved->ipcr_rx_requeue_count != 0u && venice_wifi_ipcr_can_post(saved)) {
		struct venice_mhi_chan_ctxt *cc = (struct venice_mhi_chan_ctxt *)(dma + VENICE_MHI_OFF_CCABAP);

		for (unsigned i = 0u; i < saved->ipcr_rx_requeue_count; i++) {
			venice_wifi_mhi_ipcr_submit_rx_slot(saved, saved->ipcr_rx_requeue[i], false);
		}
		venice_wifi_mhi_wr_db(saved->mhi_bar_va + saved->mhi_chdboff + VENICE_MHI_CH_IPCR_IN * 8u,
		    cc[VENICE_MHI_CH_IPCR_IN].wp);
		saved->ipcr_rx_requeue_count = 0u;
	}
}

static inline void
venice_wifi_mhi_ipcr_pump(struct venice_wifi_link_saved *saved, struct venice_mhi_ipcr_rx_pkt *out_pkts,
    unsigned max_pkts, unsigned *out_cnt, bool *out_syserr)
{
	uint32_t er_idx;

	if (out_cnt != NULL) {
		*out_cnt = 0u;
	}
	if (out_syserr != NULL) {
		*out_syserr = false;
	}
	if (saved == NULL || !saved->mhi6_active || saved->mhi_bar_va == 0 || saved->mhi_dma_buf == NULL) {
		return;
	}
	if (saved->ipcr_fault != NULL) {
		if (out_syserr != NULL) {
			*out_syserr = true;
		}
		return;
	}
	er_idx = saved->mhi_ipcr_er_used;
	(void)venice_wifi_mhi_drain_er(saved, er_idx, NULL, 0ULL, NULL, out_pkts, max_pkts, out_cnt, out_syserr);
	if (er_idx != 0u && saved->ipcr_fault == NULL) {
		(void)venice_wifi_mhi_drain_er(saved, 0u, NULL, 0ULL, NULL, out_pkts, max_pkts, out_cnt, out_syserr);
	}
	if (saved->ipcr_posted && saved->ipcr_fault == NULL && venice_wifi_ipcr_credits_pending(saved)) {
		venice_wifi_ipcr_return_credits(saved);
	}
	if (saved->ipcr_fault != NULL && out_syserr != NULL) {
		*out_syserr = true;
	}
}

static inline bool
venice_wifi_mhi_ipcr_tx(struct venice_wifi_link_saved *saved, const void *data, size_t len)
{
	uint8_t *mhi_dma;
	struct venice_mhi_chan_ctxt *cc;
	struct venice_mhi_tre *tx_ring;
	uint32_t wp, next_wp, tx_slot;
	size_t slot_off;
	uint8_t *tx_buf;
	uint64_t next_wp_iova;

	if (saved == NULL || !saved->mhi6_active || saved->mhi_bar_va == 0 ||
	    saved->mhi_dma_buf == NULL || saved->ipcr_dma_buf == NULL || saved->ipcr_dma_iova == 0ULL ||
	    data == NULL || len == 0u || len > VENICE_IPCR_TX_SLOT_BYTES) {
		return false;
	}
	mhi_dma = (uint8_t *)saved->mhi_dma_buf;
	wp = saved->mhi_ch20_wp_idx % VENICE_MHI_CHAN_ELEMS;
	next_wp = (wp + 1u) % VENICE_MHI_CHAN_ELEMS;
	tx_slot = wp % VENICE_IPCR_TX_SLOTS;
	slot_off = VENICE_IPCR_RX_BYTES + (size_t)tx_slot * VENICE_IPCR_TX_SLOT_BYTES;
	if (slot_off + len > saved->ipcr_dma_sz || !venice_wifi_ipcr_can_post(saved)) {
		return false;
	}
	cc = (struct venice_mhi_chan_ctxt *)(mhi_dma + VENICE_MHI_OFF_CCABAP);
	tx_ring = (struct venice_mhi_tre *)(mhi_dma + VENICE_MHI_OFF_CH20);
	tx_buf = (uint8_t *)saved->ipcr_dma_buf + slot_off;
	next_wp_iova = saved->mhi_iova_base + VENICE_MHI_OFF_CH20 +
	    (uint64_t)next_wp * (uint64_t)sizeof(struct venice_mhi_tre);

	memcpy(tx_buf, data, len);
	tx_ring[wp].ptr = saved->ipcr_dma_iova + (uint64_t)slot_off;
	tx_ring[wp].dword[0] = (uint32_t)len & 0xffffu;
	tx_ring[wp].dword[1] = (VENICE_MHI_PKT_TYPE_TRANSFER << 16) | VENICE_MHI_TRE_IEOT_BIT;
	saved->mhi_ch20_wp_idx = next_wp;
	cc[VENICE_MHI_CH_IPCR_OUT].wp = next_wp_iova;
	saved->mhi_xfer_tx_cnt++;
	/* Flush only the actual payload inside this 8 KiB slot; rounding up to 16 KiB overruns ipcr_dma_buf on slot 3. */
	hakios_cache_flush((uintptr_t)tx_buf, (uintptr_t)tx_buf + len);
	hakios_cache_clean((uintptr_t)&tx_ring[wp], (uintptr_t)&tx_ring[wp] + sizeof(struct venice_mhi_tre));
	hakios_cache_clean((uintptr_t)&cc[VENICE_MHI_CH_IPCR_OUT].wp,
	    (uintptr_t)&cc[VENICE_MHI_CH_IPCR_OUT].wp + sizeof(uint64_t));
	hakios_barrier();
	venice_wifi_mhi_wr_db(saved->mhi_bar_va + saved->mhi_chdboff + VENICE_MHI_CH_IPCR_OUT * 8u,
	    next_wp_iova);
	/* Posted is not completed. Only CH20 completion events advance tx_done. */
	return saved->ipcr_posted || venice_wifi_ipcr_accessible(saved);
}

static inline uint32_t
venice_wifi_mhi_ring_idx(uint64_t ptr, uint64_t base, uint32_t elems)
{
	if (ptr < base) {
		return 0xffffu;
	}
	uint64_t off = ptr - base;
	if ((off & 0xfULL) != 0ULL || off >= (uint64_t)elems * 16ULL) {
		return 0xffffu;
	}
	return (uint32_t)(off / 16ULL);
}

static inline void
venice_wifi_mhi_capture_ipcr_diag(struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep,
    uint32_t qrtr_rx_pkts, uint32_t qrtr_ctrl_pkts, uint32_t wait_ms, uint32_t qrtr_dst,
    const char *qrtr_drop)
{
	if (saved == NULL || rep == NULL) {
		return;
	}
	rep->ipcr_diag_ran = true;
	rep->ipcr_er_idx = saved->mhi_ipcr_er_used;
	rep->ipcr_ner = saved->mhi_ner_used;
	rep->ipcr_c20_sw_wp = saved->mhi_ch20_wp_idx;
	rep->ipcr_c20_sw_rp = saved->mhi_ch20_rp_idx;
	rep->ipcr_c21_sw_wp = saved->mhi_ch21_wp_idx;
	rep->ipcr_c21_sw_rp = saved->mhi_ch21_rp_idx;
	rep->ipcr_er0_cnt = saved->mhi_er_ev_cnt[0];
	rep->ipcr_er1_cnt = saved->mhi_er_ev_cnt[1];
	rep->ipcr_c20_last_cc = saved->mhi_ch20_last_cc;
	rep->ipcr_c21_last_cc = saved->mhi_ch21_last_cc;
	rep->ipcr_tx_done = saved->mhi_ch20_tx_done;
	rep->ipcr_rx_done = saved->mhi_ch21_rx_done;
	rep->ipcr_qrtr_rx_pkts = qrtr_rx_pkts;
	rep->ipcr_qrtr_ctrl_pkts = qrtr_ctrl_pkts;
	rep->wlfw_wait_ms = wait_ms;
	rep->qrtr_dst_used = qrtr_dst;
	rep->ipcr_ev_log_cnt = saved->mhi_ev_log_cnt;
	for (unsigned i = 0u; i < saved->mhi_ev_log_cnt && i < VENICE_MHI_DIAG_EVS; i++) {
		rep->ipcr_ev_log[i].er = saved->mhi_ev_log[i].er;
		rep->ipcr_ev_log[i].ev_type = saved->mhi_ev_log[i].ev_type;
		rep->ipcr_ev_log[i].ch_id = saved->mhi_ev_log[i].ch_id;
		rep->ipcr_ev_log[i].cc = saved->mhi_ev_log[i].cc;
		rep->ipcr_ev_log[i].dw0 = saved->mhi_ev_log[i].dw0;
	}
	rep->ipcr_er0_hist_cnt = saved->mhi_er0_hist_cnt;
	rep->ipcr_er0_hist_total = saved->mhi_er0_hist_total;
	{
		uint32_t start = (saved->mhi_er0_hist_cnt == VENICE_MHI_ER0_HIST_MAX)
		    ? saved->mhi_er0_hist_head : 0u;
		for (unsigned i = 0u; i < saved->mhi_er0_hist_cnt && i < VENICE_MHI_ER0_HIST_MAX; i++) {
			unsigned src = (start + i) % VENICE_MHI_ER0_HIST_MAX;
			rep->ipcr_er0_hist[i].ev_type = saved->mhi_er0_hist[src].ev_type;
			rep->ipcr_er0_hist[i].ch_id = saved->mhi_er0_hist[src].ch_id;
			rep->ipcr_er0_hist[i].cc = saved->mhi_er0_hist[src].cc;
			rep->ipcr_er0_hist[i].dw0 = saved->mhi_er0_hist[src].dw0;
		}
	}
	rep->ipcr_rx_diag_cnt = saved->mhi_rx_diag_cnt;
	rep->ipcr_rx_drop_reason = (saved->mhi_rx_drop_reason != NULL) ? saved->mhi_rx_drop_reason : qrtr_drop;
	for (unsigned i = 0u; i < saved->mhi_rx_diag_cnt && i < VENICE_MHI_DIAG_RX; i++) {
		rep->ipcr_rx_diag[i].ptr32 = saved->mhi_rx_diag[i].ptr32;
		rep->ipcr_rx_diag[i].len = saved->mhi_rx_diag[i].len;
		rep->ipcr_rx_diag[i].slot = saved->mhi_rx_diag[i].slot;
		rep->ipcr_rx_diag[i].cc = saved->mhi_rx_diag[i].cc;
		rep->ipcr_rx_diag[i].bytes_len = saved->mhi_rx_diag[i].bytes_len;
		memcpy(rep->ipcr_rx_diag[i].bytes, saved->mhi_rx_diag[i].bytes,
		    saved->mhi_rx_diag[i].bytes_len <= VENICE_MHI_DIAG_RX_BYTES
		        ? saved->mhi_rx_diag[i].bytes_len : VENICE_MHI_DIAG_RX_BYTES);
	}
	if (saved->mhi_dma_buf != NULL && saved->mhi_dma_sz >= VENICE_MHI_DMA_BYTES) {
		uint8_t *mhi_dma = (uint8_t *)saved->mhi_dma_buf;
		struct venice_mhi_chan_ctxt *cc =
		    (struct venice_mhi_chan_ctxt *)(mhi_dma + VENICE_MHI_OFF_CCABAP);
		struct venice_mhi_event_ctxt *ec =
		    (struct venice_mhi_event_ctxt *)(mhi_dma + VENICE_MHI_OFF_ECABAP);

		hakios_cache_invalidate((uintptr_t)&cc[VENICE_MHI_CH_IPCR_OUT],
		    (uintptr_t)&cc[VENICE_MHI_CH_IPCR_IN] + sizeof(struct venice_mhi_chan_ctxt));
		hakios_cache_invalidate((uintptr_t)ec, (uintptr_t)(ec + VENICE_MHI_MAX_EVENTS));
		hakios_barrier();
		rep->ipcr_c20_cfg = cc[VENICE_MHI_CH_IPCR_OUT].chcfg;
		rep->ipcr_c20_hw_wp = venice_wifi_mhi_ring_idx(cc[VENICE_MHI_CH_IPCR_OUT].wp,
		    cc[VENICE_MHI_CH_IPCR_OUT].rbase, VENICE_MHI_CHAN_ELEMS);
		rep->ipcr_c20_hw_rp = venice_wifi_mhi_ring_idx(cc[VENICE_MHI_CH_IPCR_OUT].rp,
		    cc[VENICE_MHI_CH_IPCR_OUT].rbase, VENICE_MHI_CHAN_ELEMS);
		rep->ipcr_c21_cfg = cc[VENICE_MHI_CH_IPCR_IN].chcfg;
		rep->ipcr_c21_hw_wp = venice_wifi_mhi_ring_idx(cc[VENICE_MHI_CH_IPCR_IN].wp,
		    cc[VENICE_MHI_CH_IPCR_IN].rbase, VENICE_MHI_CHAN_ELEMS);
		rep->ipcr_c21_hw_rp = venice_wifi_mhi_ring_idx(cc[VENICE_MHI_CH_IPCR_IN].rp,
		    cc[VENICE_MHI_CH_IPCR_IN].rbase, VENICE_MHI_CHAN_ELEMS);
		rep->ipcr_er0_wp_off = (ec[0].wp >= ec[0].rbase && ec[0].wp - ec[0].rbase < 0x10000ULL)
		    ? (uint32_t)(ec[0].wp - ec[0].rbase) : 0xffffu;
		rep->ipcr_er0_rp_off = (ec[0].rp >= ec[0].rbase && ec[0].rp - ec[0].rbase < 0x10000ULL)
		    ? (uint32_t)(ec[0].rp - ec[0].rbase) : 0xffffu;
		rep->ipcr_er1_wp_off = (ec[1].wp >= ec[1].rbase && ec[1].wp - ec[1].rbase < 0x10000ULL)
		    ? (uint32_t)(ec[1].wp - ec[1].rbase) : 0xffffu;
		rep->ipcr_er1_rp_off = (ec[1].rp >= ec[1].rbase && ec[1].rp - ec[1].rbase < 0x10000ULL)
		    ? (uint32_t)(ec[1].rp - ec[1].rbase) : 0xffffu;
	}
	if (saved->ipcr_posted && saved->ipcr_fault == NULL &&
	    (venice_wifi_ipcr_credits_pending(saved) || !venice_wifi_ipcr_can_post(saved))) {
		/* The outer transaction ended before credit delivery (e.g. stop or
		 * shorter caller timeout). Never fall through to BAR teardown in recovery. */
		if (saved->ipcr_fault == NULL) {
			saved->ipcr_fault = "handoff_incomplete";
		}
		saved->ipcr_ep_lost = true;
		saved->ipcr_bar_lost = true;
	}
	bool bhi_can_read = saved->bhi_va != 0 && !saved->ipcr_bar_lost && !saved->ipcr_ep_lost;
	if (bhi_can_read && saved->dbi_va != 0) {
		uint32_t elbi_now = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
		saved->ipcr_elbi = elbi_now;
		if (elbi_now == 0xffffffffu || !(elbi_now & VENICE_ELBI_XMLH_LINK_UP)) {
			bhi_can_read = false;
		}
	}
	if (bhi_can_read && saved->mhi_bar_va != 0) {
		uint32_t mhi_now = rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
		if (mhi_now != 0xffffffffu) {
			saved->ipcr_mhi = mhi_now;
		}
	}
	if (bhi_can_read) {
		rep->ipcr_bhi_exec = rd(saved->bhi_va + VENICE_BHI_EXECENV);
		rep->ipcr_bhi_st = rd(saved->bhi_va + VENICE_BHI_STATUS);
		rep->ipcr_bhi_err = rd(saved->bhi_va + VENICE_BHI_ERRCODE);
		rep->ipcr_bhi_dbg1 = rd(saved->bhi_va + VENICE_BHI_ERRDBG1);
		rep->ipcr_bhi_dbg2 = rd(saved->bhi_va + VENICE_BHI_ERRDBG2);
		rep->ipcr_bhi_dbg3 = rd(saved->bhi_va + VENICE_BHI_ERRDBG3);
	}
	rep->ipcr_fault = saved->ipcr_fault;
	rep->ipcr_elbi = saved->ipcr_elbi;
	rep->ipcr_mhi_st = saved->ipcr_mhi;
	if (saved->ep_msi_saved && saved->vec_page != NULL && saved->vec_page_sz >= 0x4000u) {
		void *sc = (uint8_t *)saved->vec_page + 0x3000u;

		hakios_cache_invalidate((uintptr_t)sc, (uintptr_t)sc + 64u);
		hakios_barrier();
		rep->ipcr_mscr = *(volatile uint32_t *)sc;
		rep->s4d_msi_scratch_val = rep->ipcr_mscr;
	}
	venice_wifi_capture_smmu_faults(saved->smmu_va, saved->smmu_cb_va, rep);
	rep->ipcr_smmu_sgfsr = rep->smmu_sgfsr;
	rep->ipcr_smmu_sid = rep->smmu_sgfsynr1 & 0x7fffu;
	rep->ipcr_smmu_cb_fsr = rep->smmu_cb_fsr;
}

static inline void
venice_wifi_capture_wlfw_hw_snap(struct venice_wifi_link_saved *saved, struct venice_wlfw_hw_snap *snap)
{
	uint32_t rc_pcie_off, rc_l1ss_off, ep_pcie_off, ep_l1ss_off, ep_pm_off;

	if (saved == NULL || snap == NULL) {
		return;
	}
	venice_wifi_zero(snap, sizeof(*snap));
	snap->valid = true;
	if (saved->parf_va != 0) {
		snap->parf_ltssm = rd(saved->parf_va + VENICE_PARF_LTSSM);
		snap->parf_pm_stts = rd(saved->parf_va + VENICE_PARF_PM_STTS);
	}
	if (saved->dbi_va != 0) {
		snap->elbi_stts = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
		snap->rc_cmd = rd(saved->dbi_va + VENICE_DBI_COMMAND);
		snap->rc_aer_u = rd(saved->dbi_va + VENICE_DBI_AER_UNCORR_STS);
		snap->rc_aer_c = rd(saved->dbi_va + VENICE_DBI_AER_CORR_STS);
		rc_pcie_off = venice_wifi_find_ep_cap_off(saved->dbi_va, VENICE_PCI_CAP_ID_PCIE);
		rc_l1ss_off = venice_wifi_find_ext_cap_win(saved->dbi_va, VENICE_PCIE0_DBI_SIZE, VENICE_PCI_EXT_CAP_ID_L1SS);
		if (rc_pcie_off != 0u) {
			snap->rc_lctl = rd(saved->dbi_va + rc_pcie_off + VENICE_PCI_EXP_LNKCTL_OFF);
		}
		if (rc_l1ss_off != 0u) {
			snap->rc_l1ss = rd(saved->dbi_va + rc_l1ss_off + VENICE_PCI_L1SS_CTL1_OFF);
		}
	}
	snap->ep_cmd = 0xffffffffu;
	if (saved->cfg0_va != 0 && !saved->ipcr_bar_lost && snap->elbi_stts != 0xffffffffu &&
	    (snap->elbi_stts & VENICE_ELBI_XMLH_LINK_UP) != 0u) {
		snap->ep_cmd = rd(saved->cfg0_va + VENICE_PCI_COMMAND);
		if (snap->ep_cmd != 0xffffffffu) {
			ep_pcie_off = venice_wifi_find_ep_cap_off(saved->cfg0_va, VENICE_PCI_CAP_ID_PCIE);
			ep_l1ss_off = venice_wifi_find_ext_cap_win(saved->cfg0_va, VENICE_PCIE0_CFG0_SIZE, VENICE_PCI_EXT_CAP_ID_L1SS);
			ep_pm_off = venice_wifi_find_ep_cap_off(saved->cfg0_va, VENICE_PCI_CAP_ID_PM);
			if (ep_pcie_off != 0u) {
				snap->ep_lctl = rd(saved->cfg0_va + ep_pcie_off + VENICE_PCI_EXP_LNKCTL_OFF);
			}
			if (ep_l1ss_off != 0u) {
				snap->ep_l1ss = rd(saved->cfg0_va + ep_l1ss_off + VENICE_PCI_L1SS_CTL1_OFF);
			}
			if (ep_pm_off != 0u) {
				snap->ep_pmcsr = rd(saved->cfg0_va + ep_pm_off + 0x04u);
			}
		}
	}
	if (snap->ep_cmd != 0xffffffffu) {
		if (saved->mhi_bar_va != 0) {
			snap->mhi_st = rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
		}
		if (saved->bhi_va != 0 && snap->mhi_st != 0xffffffffu) {
			snap->bhi_exec = rd(saved->bhi_va + VENICE_BHI_EXECENV);
			snap->bhi_st = rd(saved->bhi_va + VENICE_BHI_STATUS);
			snap->bhi_err = rd(saved->bhi_va + VENICE_BHI_ERRCODE);
			snap->bhi_dbg1 = rd(saved->bhi_va + VENICE_BHI_ERRDBG1);
			snap->bhi_dbg2 = rd(saved->bhi_va + VENICE_BHI_ERRDBG2);
			snap->bhi_dbg3 = rd(saved->bhi_va + VENICE_BHI_ERRDBG3);
		}
	} else {
		snap->mhi_st = 0xffffffffu;
		snap->bhi_exec = 0xffffffffu;
		snap->bhi_st = 0xffffffffu;
		snap->bhi_err = 0xffffffffu;
	}
	if (saved->smmu_va != 0) {
		snap->sgfsr = venice_wifi_smmu_rd(saved->smmu_va + SMMU_SGFSR);
	}
	if (saved->smmu_cb_va != 0) {
		snap->cb_fsr = venice_wifi_smmu_rd(saved->smmu_cb_va + SMMU_CB_FSR);
		snap->cb_fsynr0 = venice_wifi_smmu_rd(saved->smmu_cb_va + SMMU_CB_FSYNR0);
		snap->cb_far = ((uint64_t)venice_wifi_smmu_rd(saved->smmu_cb_va + SMMU_CB_FAR + 4u) << 32) |
		    (uint64_t)venice_wifi_smmu_rd(saved->smmu_cb_va + SMMU_CB_FAR);
	}
}

static inline uint64_t
venice_wifi_lookup_s1_pte(const struct venice_wifi_link_saved *saved, uint64_t (*v2p)(vm_offset_t),
    uint64_t iova)
{
	uint64_t *l1, *l2;
	const uint64_t *l3;
	uint64_t rel, l2_pte;
	unsigned l2_slot, pte_idx;

	if (saved == NULL || !saved->s1_active || v2p == NULL || saved->pt_pages[0] == NULL ||
	    iova < saved->s1_iova_root) {
		return 0ULL;
	}
	rel = iova - saved->s1_iova_root;
	if (((iova >> 30) != (saved->s1_iova_root >> 30))) {
		return 0ULL;
	}
	l1 = (uint64_t *)saved->pt_pages[0];
	l2 = l1 + 512u;
	l2_slot = (unsigned)((iova >> 21) & 0x1ffu);
	if (l2_slot >= 512u) {
		return 0ULL;
	}
	l2_pte = l2[l2_slot];
	if ((l2_pte & 3ULL) != 3ULL) {
		return 0ULL;
	}
	l3 = venice_wifi_find_pt_subpage(saved, v2p, l2_pte);
	if (l3 == NULL) {
		return 0ULL;
	}
	pte_idx = (unsigned)((rel >> 12) & 0x1ffu);
	return l3[pte_idx];
}

/* R693 advertises ID3, but ER2.RP never moves. Inspect only the fixed
 * host allocation after the ordinary observer has validated the context.
 * Shapes in unpublished slots are not events. Do not decode or act on them.
 * Caller serializes against teardown and the IPCR worker. */
static inline void
venice_wifi_er2_audit(const struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, const struct venice_wifi_bhi_ops *ops, unsigned stage)
{
	struct venice_er2_audit *a = &rep->er2_audit;
	const struct venice_er2_obs *o = &saved->er2_obs;
	const uint8_t *dma = (const uint8_t *)saved->mhi_dma_buf;
	const volatile struct venice_mhi_event_ctxt *ec;
	const volatile struct venice_mhi_tre *ring;
	uint32_t nz = 0u, shape = 0u;
	const uint64_t base = VENICE_WIFI_IOVA_MHI_BASE;
	const uint32_t off[2] = { VENICE_MHI_OFF_ECABAP, VENICE_MHI_OFF_ER2 };

	if (!ops->audit_er2 || !ops->inspect_mhi_caps || !o->enabled ||
	    stage >= 3u || (a->samples & (1u << stage)) || a->state) {
		return;
	}
	if (rep->mhi_caps.count != 2u || rep->mhi_caps.head != 0xa20u ||
	    rep->mhi_caps.bw_off != 0xa30u || rep->mhi_caps.word[0] != 0x02a30000u ||
	    rep->mhi_caps.word[1] != 0x03a38000u || !saved->active || saved->did_teardown ||
	    !saved->mhi6_active || !saved->s1_active || !saved->smmu_active || !ops->virt_to_phys ||
	    !dma || saved->mhi_dma_sz < VENICE_MHI_DMA_BYTES || saved->mhi_dma_is_low_io ||
	    ((uintptr_t)dma & (HAKIOS_CACHE_LINE - 1u)) || saved->mhi_iova_base != base ||
	    rep->mhi6_rd_ecabap != base + off[0] ||
	    saved->mhi_ner_used != 4u || saved->mhi_ipcr_er_used != 1u) {
		a->state = "layout";
		return;
	}
	if (o->issue || !o->reads || o->msi != 1u || o->wp != 31u ||
	    o->last_rp >= VENICE_MHI_EV2_ELEMS || saved->mhi_er_rp_idx[2] ||
	    saved->mhi_er_wp_idx[2] != 31u || saved->ipcr_deferred_wp[2]) {
		a->state = "ownership";
		return;
	}
	/* Recheck the two existing S1 leaves against their host pages. */
	for (unsigned i = 0u; i < 2u; i++) {
		uint64_t pa = ops->virt_to_phys((vm_offset_t)(dma + off[i]));
		uint64_t leaf = venice_wifi_lookup_s1_pte(saved, ops->virt_to_phys, base + off[i]);

		if (!pa || (pa & 0xfffu) || (leaf & 3u) != 3u || leaf != (pa | saved->s1_pte_attr)) {
			a->state = "mapping";
			return;
		}
	}
	ec = (const volatile struct venice_mhi_event_ctxt *)(dma + off[0]) + 2;
	if (ec->intmod || ec->msivec != 1u || ec->ertype != VENICE_MHI_ER_TYPE_VALID ||
	    ec->rbase != base + off[1] || ec->rlen != 0x200u ||
	    ec->wp != base + off[1] + 0x1f0u || ec->rp != base + off[1] + 16u * o->last_rp) {
		a->state = "context_changed";
		return;
	}
	_Static_assert(VENICE_MHI_EV2_ELEMS == 32u, "one bit per ER2 slot");
	_Static_assert(VENICE_MHI_OFF_ER2 + 32u * 16u <= VENICE_MHI_DMA_BYTES, "ER2 fits");
	ring = (const volatile struct venice_mhi_tre *)(dma + off[1]);
	hakios_cache_invalidate((uintptr_t)ring, (uintptr_t)(ring + VENICE_MHI_EV2_ELEMS));
	hakios_barrier();
	for (unsigned i = 0; i < VENICE_MHI_EV2_ELEMS; i++) {
		uint64_t ptr = ring[i].ptr;
		uint32_t dw0 = ring[i].dword[0], dw1 = ring[i].dword[1];
		if (ptr || dw0 || dw1) nz |= 1u << i;
		if (((dw1 >> 16) & 0xffu) == VENICE_MHI_EV_BW_REQ) shape |= 1u << i;
	}
	a->point[stage].us = (uint32_t)(now_us() - o->start_us);
	a->point[stage].rp = o->last_rp;
	a->point[stage].nonzero = nz;
	a->point[stage].shape = shape;
	a->samples |= 1u << stage;
}

/** Return true when @addr falls within WCN8841 aligned SRAM/NOC window ranges (0x01400000..0x01bfffff). */
static inline bool
venice_wifi_wcn_sram_valid(uint32_t addr)
{
	return (addr & 3u) == 0u && (((addr >> 22) == 5u) || ((addr >> 22) == 6u));
}

/** Select the 512 KiB BAR0 remap window (0x3278) if needed and read a 32-bit WCN SoC register. */
static inline bool
venice_wifi_wcn_win_rd32(const struct venice_wifi_mmio_trace_ctx *trace_ctx,
    const struct venice_wifi_link_saved *saved, vm_offset_t win_va, uint32_t win_sz,
    uint32_t *cur_win, uint32_t soc_addr, const char *remap_name, const char *reg_name,
    bool silent, uint32_t *val_out)
{
	uint32_t win = (soc_addr >> 19) & 0x3fu;
	uint32_t off = soc_addr & 0x7ffffu;

	if (off + 4u > win_sz) {
		return false;
	}
	if (win != *cur_win) {
		venice_wifi_traced_wr32(trace_ctx, saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG,
		    remap_name != NULL ? remap_name : "wcn_remap",
		    VENICE_WCN_REMAP_BAR_CTRL_REG, 0x40000000u | win);
		(void)rd(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG);
		*cur_win = win;
	}
	*val_out = silent ? rd(win_va + off)
	    : venice_wifi_traced_rd32(trace_ctx, win_va + off,
	        reg_name != NULL ? reg_name : "wcn_reg",
	        (uint32_t)VENICE_WCN_BAR_WIN_BASE + off);
	return true;
}

/** Capture bounded little-endian dwords and collapsed printable ASCII from WCN8841 SRAM over BAR0+0x80000. */
static inline void
venice_wifi_wcn_dump_sram_log(const struct venice_wifi_mmio_trace_ctx *trace_ctx,
    const struct venice_wifi_link_saved *saved, vm_offset_t win_va, uint32_t win_sz,
    uint32_t *cur_win, const char *remap_name, uint32_t start_addr, uint32_t max_bytes,
    uint32_t *words_out, uint32_t max_words, uint32_t *word_cnt_out, char *ascii_out,
    size_t ascii_cap)
{
	uint32_t total_bytes = (max_bytes > 0x400u) ? 0x400u : (max_bytes & ~3u);
	uint32_t w_cnt = 0u;
	size_t a_pos = 0u;

	*word_cnt_out = 0u;
	if (ascii_out != NULL && ascii_cap > 0u) {
		ascii_out[0] = '\0';
	}
	for (uint32_t off = 0u; off < total_bytes; off += 4u) {
		uint32_t w = 0u;

		if (!venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_sz, cur_win,
		        start_addr + off, remap_name, NULL, true, &w)) {
			break;
		}
		if (w_cnt < max_words) {
			words_out[w_cnt++] = w;
		}
		if (ascii_out != NULL && ascii_cap > 1u && w != 0u) {
			for (unsigned b = 0u; b < 4u && a_pos + 1u < ascii_cap; b++) {
				uint8_t ch = (uint8_t)((w >> (b * 8u)) & 0xffu);

				if (ch >= 0x20u && ch <= 0x7eu) {
					if (ch != ' ' || (a_pos > 0u && ascii_out[a_pos - 1u] != ' ')) {
						ascii_out[a_pos++] = (char)ch;
					}
				} else if ((ch == 0u || ch == '\r' || ch == '\n' || ch == '\t') &&
				    a_pos > 0u && ascii_out[a_pos - 1u] != ' ') {
					ascii_out[a_pos++] = ' ';
				}
			}
		}
	}
	if (ascii_out != NULL && ascii_cap > 0u) {
		while (a_pos > 0u && ascii_out[a_pos - 1u] == ' ') {
			a_pos--;
		}
		ascii_out[a_pos] = '\0';
	}
	*word_cnt_out = w_cnt;
}

struct venice_wifi_wcn_snap {
	uint32_t *tcsr_log;
	uint32_t *spare_reg2;
	uint32_t *spare_reg3;
	uint32_t *boot_status;
	uint32_t *pcie_scr;
	uint32_t *errdbg_start;
	uint32_t *errdbg_size;
	uint32_t *pbl_cfg;
	uint32_t *bhie_dbg;
	uint32_t *sram_hdr_addr;
	uint32_t *sram_magic;
	uint32_t *sram_max;
	uint32_t *sram_start;
	uint32_t *sram_hdr_extra;
	uint32_t *sram_words;
	uint32_t  max_sram_words;
	uint32_t *sram_word_cnt;
	char     *sram_ascii;
	size_t    sram_ascii_cap;
	uint32_t *err_words;
	uint32_t  max_err_words;
	uint32_t *err_word_cnt;
	char     *err_ascii;
	size_t    err_ascii_cap;
};

/** Capture DID 0x1111 PBL/BHI diagnostic registers and dereference TCSR_SPARE_REG2 SRAM log via 512 KiB BAR0 window. */
static inline bool
venice_wifi_capture_wcn_snapshot(const struct venice_wifi_mmio_trace_ctx *trace_ctx,
    struct venice_wifi_link_saved *saved, const struct venice_wifi_link_report *rep,
    bool read_bhie_dbg, bool silent_regs, uint32_t *remap_orig_out, struct venice_wifi_wcn_snap *out)
{
	uint32_t orig_remap;
	uint32_t win_map_sz;
	uint32_t cur_win = ~0u;
	vm_offset_t win_va;

	if (saved == NULL || rep == NULL || out == NULL || saved->mhi_bar_va == 0 || saved->mhi_bar_pa == 0ULL ||
	    rep->bar0_size < (VENICE_WCN_BAR_WIN_BASE + 0x10000ULL)) {
		return false;
	}
	win_map_sz = (rep->bar0_size >= (VENICE_WCN_BAR_WIN_BASE + VENICE_WCN_BAR_WIN_MAP_SIZE))
	    ? VENICE_WCN_BAR_WIN_MAP_SIZE : (uint32_t)(rep->bar0_size - VENICE_WCN_BAR_WIN_BASE);
	if (saved->mhi_win_va == 0) {
		saved->mhi_win_va = ml_io_map((vm_offset_t)(saved->mhi_bar_pa + VENICE_WCN_BAR_WIN_BASE),
		    win_map_sz);
		if (saved->mhi_win_va != 0) {
			saved->mhi_win_sz = win_map_sz;
		}
	}
	win_va = saved->mhi_win_va;
	if (win_va == 0) {
		return false;
	}
	if (saved->mhi_win_sz != 0u && saved->mhi_win_sz < win_map_sz) {
		win_map_sz = saved->mhi_win_sz;
	}
	orig_remap = silent_regs
	    ? rd(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG)
	    : venice_wifi_traced_rd32(trace_ctx,
	        saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG, "wcn_remap_rd",
	        VENICE_WCN_REMAP_BAR_CTRL_REG);
	if (remap_orig_out != NULL) {
		*remap_orig_out = orig_remap;
	}
	if (orig_remap == 0xffffffffu) {
		return false;
	}

	/* Window 0x36 (0x01b00000..0x01b7ffff): TCSR_PBL_LOGGING + TCSR_SPARE_REG2/3 */
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_TCSR_PBL_LOG, "wcn_remap_36", "wcn_tcsr_log", silent_regs, out->tcsr_log);
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_TCSR_SPARE_REG2, "wcn_remap_36", "wcn_spare2", silent_regs, out->spare_reg2);
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_TCSR_SPARE_REG3, "wcn_remap_36", "wcn_spare3", silent_regs, out->spare_reg3);

	/* Window 0x34 (0x01a00000..0x01a7ffff): PBL_BOOTSTRAP_STATUS */
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_PBL_BOOTSTRAP, "wcn_remap_34", "wcn_boot_st", silent_regs, out->boot_status);

	/* Window 0x3c (0x01e00000..0x01e7ffff): PCIE_SCRATCH_0/1/2 + PCIE_BHI_ERRDBG + PBL_WLAN_BOOT_CFG */
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_PCIE_SCRATCH_0, "wcn_remap_3c", "wcn_scr0", silent_regs, &out->pcie_scr[0]);
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_PCIE_SCRATCH_1, "wcn_remap_3c", "wcn_scr1", silent_regs, &out->pcie_scr[1]);
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_PCIE_SCRATCH_2, "wcn_remap_3c", "wcn_scr2", silent_regs, &out->pcie_scr[2]);
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_PCIE_BHI_ERRDBG_START, "wcn_remap_3c", "wcn_edbg_st", silent_regs, out->errdbg_start);
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_PCIE_BHI_ERRDBG_SIZE, "wcn_remap_3c", "wcn_edbg_sz", silent_regs, out->errdbg_size);
	(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
	    VENICE_WCN_REG_PBL_BOOT_CFG, "wcn_remap_3c", "wcn_pbl_cfg", silent_regs, out->pbl_cfg);
	if (read_bhie_dbg && out->bhie_dbg != NULL) {
		for (unsigned i = 0u; i < 10u; i++) {
			(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
			    VENICE_WCN_REG_PCIE_BHIE_DBG0 + i * 4u, "wcn_remap_3c", "wcn_bhie_dbg",
			    silent_regs, &out->bhie_dbg[i]);
		}
	}

	/* cnss_pci_fetch_pbl_base_size: TCSR_SPARE_REG2 -> { magic=0xaabbccdd, max_size, sram_start, extra[3] } */
	if (venice_wifi_wcn_sram_valid(*out->spare_reg2)) {
		uint32_t hdr = *out->spare_reg2;

		*out->sram_hdr_addr = hdr;
		if (venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
		        hdr, "wcn_remap_sram", "wcn_sram_mag", silent_regs, out->sram_magic) &&
		    venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
		        hdr + 4u, "wcn_remap_sram", "wcn_sram_max", silent_regs, out->sram_max) &&
		    venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
		        hdr + 8u, "wcn_remap_sram", "wcn_sram_st", silent_regs, out->sram_start)) {
			if (out->sram_hdr_extra != NULL) {
				for (unsigned k = 0u; k < 3u; k++) {
					(void)venice_wifi_wcn_win_rd32(trace_ctx, saved, win_va, win_map_sz, &cur_win,
					    hdr + 0x0cu + k * 4u, "wcn_remap_sram", NULL, true,
					    &out->sram_hdr_extra[k]);
				}
			}
			if (*out->sram_magic == VENICE_WCN_SRAM_MAGIC &&
			    *out->sram_max >= 4u &&
			    venice_wifi_wcn_sram_valid(*out->sram_start)) {
				venice_wifi_wcn_dump_sram_log(trace_ctx, saved, win_va, win_map_sz, &cur_win,
				    "wcn_remap_pbl", *out->sram_start, *out->sram_max,
				    out->sram_words, out->max_sram_words, out->sram_word_cnt,
				    out->sram_ascii, out->sram_ascii_cap);
			} else {
				venice_wifi_wcn_dump_sram_log(trace_ctx, saved, win_va, win_map_sz, &cur_win,
				    "wcn_remap_sram", hdr, 16u,
				    out->sram_words, out->max_sram_words < 4u ? out->max_sram_words : 4u,
				    out->sram_word_cnt, NULL, 0u);
			}
		}
	}

	/* Also capture PCIE_BHI_ERRDBG SBL log SRAM buffer if populated and distinct from PBL log */
	if (out->err_words != NULL && out->err_word_cnt != NULL &&
	    *out->errdbg_size >= 4u && *out->errdbg_size <= 0x1000u &&
	    venice_wifi_wcn_sram_valid(*out->errdbg_start) &&
	    *out->errdbg_start != *out->sram_start) {
		venice_wifi_wcn_dump_sram_log(trace_ctx, saved, win_va, win_map_sz, &cur_win,
		    "wcn_remap_sbl", *out->errdbg_start, *out->errdbg_size,
		    out->err_words, out->max_err_words, out->err_word_cnt,
		    out->err_ascii, out->err_ascii_cap);
	}

	if (silent_regs) {
		wr(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG, orig_remap);
	} else {
		venice_wifi_traced_wr32(trace_ctx, saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG,
		    "wcn_remap_rst", VENICE_WCN_REMAP_BAR_CTRL_REG, orig_remap);
	}
	(void)rd(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG);
	return true;
}

static inline void
venice_wifi_capture_wcn_pre_dbg(const struct venice_wifi_mmio_trace_ctx *trace_ctx,
    struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep)
{
	struct venice_wifi_wcn_snap snap = {
		.tcsr_log       = &rep->s4p_tcsr_log,
		.spare_reg2     = &rep->s4p_spare_reg2,
		.spare_reg3     = &rep->s4p_spare_reg3,
		.boot_status    = &rep->s4p_boot_status,
		.pcie_scr       = rep->s4p_pcie_scr,
		.errdbg_start   = &rep->s4p_errdbg_start,
		.errdbg_size    = &rep->s4p_errdbg_size,
		.pbl_cfg        = &rep->s4p_pbl_cfg,
		.bhie_dbg       = rep->s4p_bhie_dbg,
		.sram_hdr_addr  = &rep->s4p_sram_hdr_addr,
		.sram_magic     = &rep->s4p_sram_magic,
		.sram_max       = &rep->s4p_sram_max,
		.sram_start     = &rep->s4p_sram_start,
		.sram_hdr_extra = rep->s4p_sram_hdr_extra,
		.sram_words     = rep->s4p_words,
		.max_sram_words = 8u,
		.sram_word_cnt  = &rep->s4p_word_cnt,
	};

	if (venice_wifi_capture_wcn_snapshot(trace_ctx, saved, rep, true, true, NULL, &snap)) {
		rep->s4p_wcn_dbg_ran = true;
		rep->s4p_bhie_dbg_ran = true;
	}
}

static inline void
venice_wifi_capture_wcn_dbg(const struct venice_wifi_mmio_trace_ctx *trace_ctx,
    struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep)
{
	struct venice_wifi_wcn_snap snap = {
		.tcsr_log       = &rep->s4d_tcsr_log,
		.spare_reg2     = &rep->s4d_spare_reg2,
		.spare_reg3     = &rep->s4d_spare_reg3,
		.boot_status    = &rep->s4d_boot_status,
		.pcie_scr       = rep->s4d_pcie_scr,
		.errdbg_start   = &rep->s4d_errdbg_start,
		.errdbg_size    = &rep->s4d_errdbg_size,
		.pbl_cfg        = &rep->s4d_pbl_cfg,
		.bhie_dbg       = rep->s4d_bhie_dbg,
		.sram_hdr_addr  = &rep->s4d_sram_hdr_addr,
		.sram_magic     = &rep->s4d_sram_magic,
		.sram_max       = &rep->s4d_sram_max,
		.sram_start     = &rep->s4d_sram_start,
		.sram_hdr_extra = rep->s4d_sram_hdr_extra,
		.sram_words     = rep->s4s_words,
		.max_sram_words = 16u,
		.sram_word_cnt  = &rep->s4s_word_cnt,
		.sram_ascii     = rep->s4s_ascii,
		.sram_ascii_cap = sizeof(rep->s4s_ascii),
		.err_words      = rep->s4e_words,
		.max_err_words  = 8u,
		.err_word_cnt   = &rep->s4e_word_cnt,
		.err_ascii      = rep->s4e_ascii,
		.err_ascii_cap  = sizeof(rep->s4e_ascii),
	};

	if (venice_wifi_capture_wcn_snapshot(trace_ctx, saved, rep,
	        true, false, &rep->s4d_remap_orig, &snap)) {
		rep->s4d_wcn_dbg_ran = true;
		rep->s4d_bhie_dbg_ran = true;
	}
}

static inline void
venice_wifi_save_and_apply_iatu_in(const struct venice_wifi_mmio_trace_ctx *ctx,
    struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep, uint32_t mode)
{
	if (saved == NULL || rep == NULL || saved->iatu_va == 0) {
		return;
	}
	for (unsigned r = 0u; r < 4u; r++) {
		vm_offset_t reg = saved->iatu_va + VENICE_IATU_IN_OFF(r);
		uint32_t c1 = rd(reg + VENICE_IATU_REGION_CTRL_1);
		uint32_t c2 = rd(reg + VENICE_IATU_REGION_CTRL_2);
		uint32_t lbar = rd(reg + VENICE_IATU_LBAR);
		uint32_t ubar = rd(reg + VENICE_IATU_UBAR);
		uint32_t lar = rd(reg + VENICE_IATU_LAR);
		uint32_t ltar = rd(reg + VENICE_IATU_LTAR);
		uint32_t utar = rd(reg + VENICE_IATU_UTAR);

		if (!saved->iatu_in_saved) {
			saved->orig_iatu_in_ctrl1[r] = c1;
			saved->orig_iatu_in_ctrl2[r] = c2;
			saved->orig_iatu_in_lbar[r] = lbar;
			saved->orig_iatu_in_ubar[r] = ubar;
			saved->orig_iatu_in_lar[r] = lar;
			saved->orig_iatu_in_ltar[r] = ltar;
			saved->orig_iatu_in_utar[r] = utar;
		}
		rep->s4a_iatu_in_ctrl1[r] = c1;
		rep->s4a_iatu_in_ctrl2[r] = c2;
		rep->s4a_iatu_in_lbar[r] = lbar;
		rep->s4a_iatu_in_lar[r] = lar;
	}
	if (mode == 0u) {
		return;
	}
	saved->iatu_in_saved = true;
	for (unsigned r = 0u; r < 4u; r++) {
		uint32_t base_off = VENICE_IATU_IN_OFF(r);
		vm_offset_t reg = saved->iatu_va + base_off;

		if (mode == 1u) {
			if ((rep->s4a_iatu_in_ctrl2[r] & VENICE_IATU_REGION_ENABLE) != 0u) {
				venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_REGION_CTRL_2,
				    "iatu_in_c2", base_off + VENICE_IATU_REGION_CTRL_2, 0u);
				(void)rd(reg + VENICE_IATU_REGION_CTRL_2);
			}
		} else if (mode == 2u) {
			venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_REGION_CTRL_2,
			    "iatu_in_c2", base_off + VENICE_IATU_REGION_CTRL_2, 0u);
			(void)rd(reg + VENICE_IATU_REGION_CTRL_2);
			if (r == 0u) {
				venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_LBAR,
				    "iatu_in_lbar", base_off + VENICE_IATU_LBAR, 0u);
				venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_UBAR,
				    "iatu_in_ubar", base_off + VENICE_IATU_UBAR, 0u);
				venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_LAR,
				    "iatu_in_lar", base_off + VENICE_IATU_LAR, 0xffffffffu);
				venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_LTAR,
				    "iatu_in_ltar", base_off + VENICE_IATU_LTAR, 0u);
				venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_UTAR,
				    "iatu_in_utar", base_off + VENICE_IATU_UTAR, 0u);
				venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_REGION_CTRL_1,
				    "iatu_in_c1", base_off + VENICE_IATU_REGION_CTRL_1, VENICE_IATU_TYPE_MEM);
				venice_wifi_traced_wr32(ctx, reg + VENICE_IATU_REGION_CTRL_2,
				    "iatu_in_c2", base_off + VENICE_IATU_REGION_CTRL_2, VENICE_IATU_REGION_ENABLE);
				(void)rd(reg + VENICE_IATU_REGION_CTRL_2);
			}
		}
		rep->s4a_iatu_in_ctrl1[r] = rd(reg + VENICE_IATU_REGION_CTRL_1);
		rep->s4a_iatu_in_ctrl2[r] = rd(reg + VENICE_IATU_REGION_CTRL_2);
		rep->s4a_iatu_in_lbar[r] = rd(reg + VENICE_IATU_LBAR);
		rep->s4a_iatu_in_lar[r] = rd(reg + VENICE_IATU_LAR);
	}
}

static inline void
venice_wifi_probe_and_apply_msi_parf_wlaon(const struct venice_wifi_mmio_trace_ctx *ctx,
    struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep,
    const struct venice_wifi_bhi_ops *ops, uint64_t msi_dma_addr, void *msi_scratch_va)
{
	if (saved == NULL || rep == NULL) {
		return;
	}
	if (saved->dbi_va != 0) {
		if (ops != NULL && ops->pci_clr_err != 0u) {
			uint32_t sec = rd(saved->dbi_va + VENICE_DBI_IO_BASE_LIMIT_SEC_STS);
			uint32_t dcs = rd(saved->dbi_va + VENICE_DBI_DEV_CTRL_STATUS);
			uint32_t aer_u = rd(saved->dbi_va + VENICE_DBI_AER_UNCORR_STS);
			uint32_t aer_c = rd(saved->dbi_va + VENICE_DBI_AER_CORR_STS);

			if (sec != 0xffffffffu && (sec & 0xffff0000u) != 0u) {
				venice_wifi_traced_wr32(ctx, saved->dbi_va + VENICE_DBI_IO_BASE_LIMIT_SEC_STS,
				    "rc_sec_clr", VENICE_DBI_IO_BASE_LIMIT_SEC_STS, sec);
			}
			if (dcs != 0xffffffffu && (dcs & 0x000f0000u) != 0u) {
				venice_wifi_traced_wr32(ctx, saved->dbi_va + VENICE_DBI_DEV_CTRL_STATUS,
				    "rc_dcs_clr", VENICE_DBI_DEV_CTRL_STATUS, dcs);
			}
			if (aer_u != 0u && aer_u != 0xffffffffu) {
				venice_wifi_traced_wr32(ctx, saved->dbi_va + VENICE_DBI_AER_UNCORR_STS,
				    "rc_aeru_clr", VENICE_DBI_AER_UNCORR_STS, aer_u);
			}
			if (aer_c != 0u && aer_c != 0xffffffffu) {
				venice_wifi_traced_wr32(ctx, saved->dbi_va + VENICE_DBI_AER_CORR_STS,
				    "rc_aerc_clr", VENICE_DBI_AER_CORR_STS, aer_c);
			}
			(void)rd(saved->dbi_va + VENICE_DBI_COMMAND);
		}
		rep->s4a_rc_cls = rd(saved->dbi_va + VENICE_DBI_CLASS_REV);
		rep->s4a_rc_bus = rd(saved->dbi_va + VENICE_DBI_BUS_NUMBERS);
		rep->s4a_rc_sec = rd(saved->dbi_va + VENICE_DBI_IO_BASE_LIMIT_SEC_STS);
		rep->s4a_rc_mem = rd(saved->dbi_va + VENICE_DBI_MEM_BASE_LIMIT);
		rep->s4a_rc_pref = rd(saved->dbi_va + VENICE_DBI_PREF_BASE_LIMIT);
		rep->s4a_rc_aer_u = rd(saved->dbi_va + VENICE_DBI_AER_UNCORR_STS);
		rep->s4a_rc_aer_c = rd(saved->dbi_va + VENICE_DBI_AER_CORR_STS);
		{
			bool no_l1 = (ops != NULL && (ops->bhi_flags & VENICE_WIFI_OPT_PCI_NO_L1) != 0u);

			rep->pci_no_l1_used = no_l1;
			venice_wifi_apply_no_l1_side(ctx, saved->dbi_va, VENICE_PCIE0_DBI_SIZE,
			    &saved->rc_l1, no_l1, "rc", &rep->s4a_rc_lctl, &rep->s4a_rc_l1ss);
		}
	}
	if (saved->parf_va != 0) {
		uint32_t p4a0 = rd(saved->parf_va + VENICE_PARF_BDF_CHANGE_HALT);

		if (ops != NULL && ops->parf_4a0_mode != 0u) {
			if (!saved->parf_4a0_saved) {
				saved->orig_parf_4a0 = p4a0;
				saved->parf_4a0_saved = true;
			}
			uint32_t nv = (ops->parf_4a0_mode == 1u) ? (p4a0 | 1u) : (p4a0 & ~1u);
			venice_wifi_traced_wr32(ctx, saved->parf_va + VENICE_PARF_BDF_CHANGE_HALT,
			    "parf_4a0", VENICE_PARF_BDF_CHANGE_HALT, nv);
			p4a0 = rd(saved->parf_va + VENICE_PARF_BDF_CHANGE_HALT);
		}
		rep->s4a_parf_4a0 = p4a0;
	}
	if (saved->cfg0_va != 0) {
		if (ops != NULL && ops->pci_clr_err != 0u) {
			uint32_t ep_cmd = rd(saved->cfg0_va + VENICE_PCI_COMMAND);
			if (ep_cmd != 0xffffffffu && (ep_cmd & 0xf9000000u) != 0u) {
				venice_wifi_traced_wr32(ctx, saved->cfg0_va + VENICE_PCI_COMMAND,
				    "ep_sts_clr", VENICE_PCI_COMMAND, ep_cmd);
			}
			uint32_t pcie_off = venice_wifi_find_ep_cap_off(saved->cfg0_va, VENICE_PCI_CAP_ID_PCIE);
			if (pcie_off != 0u) {
				uint32_t ep_dcs = rd(saved->cfg0_va + pcie_off + 0x08u);
				if (ep_dcs != 0xffffffffu && (ep_dcs & 0x000f0000u) != 0u) {
					venice_wifi_traced_wr32(ctx, saved->cfg0_va + pcie_off + 0x08u,
					    "ep_dcs_clr", pcie_off + 0x08u, ep_dcs);
				}
			}
		}
		rep->s4a_ep_msi_off = venice_wifi_find_ep_cap_off(saved->cfg0_va, VENICE_PCI_CAP_ID_MSI);
		rep->s4a_ep_msix_off = venice_wifi_find_ep_cap_off(saved->cfg0_va, VENICE_PCI_CAP_ID_MSIX);
		if (rep->s4a_ep_msi_off != 0u) {
			rep->s4a_ep_msi_ctl = rd(saved->cfg0_va + rep->s4a_ep_msi_off);
		}
		if (rep->s4a_ep_msix_off != 0u) {
			rep->s4a_ep_msix_ctl = rd(saved->cfg0_va + rep->s4a_ep_msix_off);
		}
		venice_wifi_apply_no_l1_side(ctx, saved->cfg0_va, VENICE_PCIE0_CFG0_SIZE,
		    &saved->ep_l1, (ops != NULL && (ops->bhi_flags & VENICE_WIFI_OPT_PCI_NO_L1) != 0u),
		    "ep", &rep->s4a_ep_lctl, &rep->s4a_ep_l1ss);
		if (ops != NULL && ops->ep_msi_mode != 0u && rep->s4a_ep_msi_off != 0u && msi_dma_addr != 0ULL) {
			uint32_t off = rep->s4a_ep_msi_off;
			uint32_t ctl = rd(saved->cfg0_va + off);
			bool is_64 = ((ctl >> 16) & (1u << 7)) != 0u;

			if (!saved->ep_msi_saved) {
				saved->ep_msi_cap_off = off;
				saved->orig_ep_msi_ctrl = ctl;
				saved->orig_ep_msi_addr_lo = rd(saved->cfg0_va + off + 0x04u);
				if (is_64) {
					saved->orig_ep_msi_addr_hi = rd(saved->cfg0_va + off + 0x08u);
					saved->orig_ep_msi_data = rd(saved->cfg0_va + off + 0x0cu);
				} else {
					saved->orig_ep_msi_addr_hi = 0u;
					saved->orig_ep_msi_data = rd(saved->cfg0_va + off + 0x08u);
				}
				saved->ep_msi_saved = true;
			}
			if (msi_scratch_va != NULL) {
				*(volatile uint32_t *)msi_scratch_va = 0u;
				hakios_cache_flush((uintptr_t)msi_scratch_va, (uintptr_t)msi_scratch_va + 64u);
				hakios_barrier();
				rep->s4a_msi_scratch_val = *(volatile uint32_t *)msi_scratch_va;
			}
			venice_wifi_traced_wr32(ctx, saved->cfg0_va + off + 0x04u,
			    "ep_msi_alo", off + 0x04u, (uint32_t)msi_dma_addr);
			if (is_64) {
				venice_wifi_traced_wr32(ctx, saved->cfg0_va + off + 0x08u,
				    "ep_msi_ahi", off + 0x08u, (uint32_t)(msi_dma_addr >> 32));
				venice_wifi_traced_wr32(ctx, saved->cfg0_va + off + 0x0cu,
				    "ep_msi_dat", off + 0x0cu, 0x55aau);
			} else {
				venice_wifi_traced_wr32(ctx, saved->cfg0_va + off + 0x08u,
				    "ep_msi_dat", off + 0x08u, 0x55aau);
			}
			uint32_t mmc = (ctl >> 17) & 7u;
			uint32_t mme = (ops->has_ep_msi_mme) ? ops->ep_msi_mme
			    : ((ops->ep_msi_mode >= 2u) ? (mmc > 5u ? 5u : mmc) : 0u);
			if (mme > mmc) {
				mme = mmc;
			}
			rep->ep_msi_mode_used = ops->ep_msi_mode;
			rep->ep_msi_mme_used = mme;
			venice_wifi_traced_wr32(ctx, saved->cfg0_va + off,
			    "ep_msi_ctl", off, (ctl & ~(0x71u << 16)) | ((mme & 7u) << 20) | (1u << 16));
			rep->s4a_ep_msi_ctl = rd(saved->cfg0_va + off);
		} else if (ops != NULL) {
			rep->ep_msi_mode_used = ops->ep_msi_mode;
		}
	}
	if (ops != NULL && ops->wlaon_pwr_mode != 0u && saved->mhi_bar_va != 0 && saved->mhi_bar_pa != 0ULL &&
	    rep->bar0_size >= (VENICE_WCN_BAR_WIN_BASE + 0x10000ULL)) {
		uint32_t win_map_sz = (rep->bar0_size >= (VENICE_WCN_BAR_WIN_BASE + VENICE_WCN_BAR_WIN_MAP_SIZE))
		    ? VENICE_WCN_BAR_WIN_MAP_SIZE : (uint32_t)(rep->bar0_size - VENICE_WCN_BAR_WIN_BASE);
		if (saved->mhi_win_va == 0) {
			saved->mhi_win_va = ml_io_map((vm_offset_t)(saved->mhi_bar_pa + VENICE_WCN_BAR_WIN_BASE),
			    win_map_sz);
		}
		if (saved->mhi_win_va != 0) {
			uint32_t orig_remap = rd(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG);
			uint32_t cur_win = ~0u;
			uint32_t wval = 0u;
			uint32_t win = VENICE_WCN_REG_WLAON_PWR_CTRL >> 19;
			uint32_t off = VENICE_WCN_REG_WLAON_PWR_CTRL & 0x7ffffu;

			if (orig_remap != 0xffffffffu &&
			    venice_wifi_wcn_win_rd32(ctx, saved, saved->mhi_win_va, win_map_sz, &cur_win,
			        VENICE_WCN_REG_WLAON_PWR_CTRL, "wcn_remap_3f", "wcn_wlaon_rd", false, &wval)) {
				rep->s4a_wlaon_valid = true;
				rep->s4a_wlaon_pwr = wval;
				if (ops->wlaon_pwr_mode >= 2u) {
					uint32_t nv = (ops->wlaon_pwr_mode == 2u) ? (wval | 0x10u)
					    : ((ops->wlaon_pwr_mode == 4u) ? (wval & ~0x5u) : ops->wlaon_pwr_mode);

					if (!saved->wlaon_pwr_saved) {
						saved->orig_wlaon_pwr = wval;
						saved->wlaon_pwr_saved = true;
					}
					if (off + 4u <= win_map_sz) {
						venice_wifi_traced_wr32(ctx, saved->mhi_win_va + off,
						    "wcn_wlaon_wr", (uint32_t)VENICE_WCN_BAR_WIN_BASE + off, nv);
						(void)rd(saved->mhi_win_va + off);
						rep->s4a_wlaon_pwr = rd(saved->mhi_win_va + off);
					}
				}
				(void)win;
				wr(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG, orig_remap);
				(void)rd(saved->mhi_bar_va + VENICE_WCN_REMAP_BAR_CTRL_REG);
			}
		}
	}
}

static inline void
venice_wifi_capture_post_pci_sts(const struct venice_wifi_mmio_trace_ctx *ctx,
    struct venice_wifi_link_saved *saved, struct venice_wifi_link_report *rep, bool ep_link_up)
{
	if (saved == NULL || rep == NULL) {
		return;
	}
	if (saved->dbi_va != 0) {
		uint32_t stts = venice_wifi_traced_rd32(ctx, saved->dbi_va + VENICE_ELBI_SYS_STTS,
		    "post_elbi_stts", VENICE_ELBI_SYS_STTS);

		if (stts != 0xffffffffu) {
			rep->s4d_pci_captured = true;
			rep->s4d_rc_cmd_sts = venice_wifi_traced_rd32(ctx, saved->dbi_va + VENICE_DBI_COMMAND,
			    "post_rc_cmd", VENICE_DBI_COMMAND);
			rep->s4d_rc_sec_sts = venice_wifi_traced_rd32(ctx,
			    saved->dbi_va + VENICE_DBI_IO_BASE_LIMIT_SEC_STS,
			    "post_rc_sec", VENICE_DBI_IO_BASE_LIMIT_SEC_STS);
			rep->s4d_rc_dev_sts = venice_wifi_traced_rd32(ctx, saved->dbi_va + VENICE_DBI_DEV_CTRL_STATUS,
			    "post_rc_dcs", VENICE_DBI_DEV_CTRL_STATUS);
			rep->s4d_rc_aer_u = venice_wifi_traced_rd32(ctx, saved->dbi_va + VENICE_DBI_AER_UNCORR_STS,
			    "post_rc_aeru", VENICE_DBI_AER_UNCORR_STS);
			rep->s4d_rc_aer_c = venice_wifi_traced_rd32(ctx, saved->dbi_va + VENICE_DBI_AER_CORR_STS,
			    "post_rc_aerc", VENICE_DBI_AER_CORR_STS);
		}
	}
	if (ep_link_up && saved->cfg0_va != 0) {
		uint32_t ep_cmd = venice_wifi_traced_rd32(ctx, saved->cfg0_va + VENICE_PCI_COMMAND,
		    "post_ep_cmd", VENICE_PCI_COMMAND);
		uint32_t pcie_off = venice_wifi_find_ep_cap_off(saved->cfg0_va, VENICE_PCI_CAP_ID_PCIE);

		rep->s4d_pci_captured = true;
		rep->s4d_ep_cmd_sts = ep_cmd;
		if (pcie_off != 0u) {
			rep->s4d_ep_dev_sts = venice_wifi_traced_rd32(ctx, saved->cfg0_va + pcie_off + 0x08u,
			    "post_ep_dcs", pcie_off + 0x08u);
		}
	}
	if (saved->ep_msi_saved && saved->vec_page != NULL && saved->vec_page_sz >= 0x4000u) {
		void *sc = (uint8_t *)saved->vec_page + 0x3000u;

		hakios_cache_flush((uintptr_t)sc, (uintptr_t)sc + 64u);
		hakios_barrier();
		rep->s4d_msi_scratch_val = *(volatile uint32_t *)sc;
	}
}

/** Return total contiguous low-PA DMA aperture needed for <4 GiB bypass modes. */
static inline size_t
venice_wifi_low_dma_total_bytes(uint32_t sbl_alloc_sz, bool start_mhi, bool fw_ready, size_t amss_alloc_sz)
{
	uint32_t vec_off = sbl_alloc_sz;
	uint32_t mhi_off = vec_off + 0x4000u;
	uint32_t amss_off = mhi_off + (start_mhi ? VENICE_MHI_DMA_BYTES : 0u);
	uint32_t ipcr_off = amss_off + (fw_ready ? (uint32_t)amss_alloc_sz : 0u);

	return (size_t)ipcr_off + (start_mhi ? VENICE_IPCR_DMA_BYTES : 0u);
}

/** Carve, zero, copy firmware, and PoC-flush DMA buffers inside a <4 GiB low_io PA aperture. */
static inline bool
venice_wifi_map_low_pa_buffers(struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, const struct venice_wifi_bhi_ops *ops,
    uint64_t req_low_pa, uint32_t sbl_alloc_sz, bool start_mhi, bool sbl_only,
    uint32_t sbl_copy_bytes, bool fw_ready, size_t amss_alloc_sz, uint32_t amss_bytes,
    const uint8_t *fw_data, const char *low_src_tag)
{
	uint32_t sbl_off = 0u;
	uint32_t vec_off = sbl_alloc_sz;
	uint32_t mhi_off = vec_off + 0x4000u;
	uint32_t amss_off = mhi_off + (start_mhi ? VENICE_MHI_DMA_BYTES : 0u);
	uint32_t ipcr_off = amss_off + (fw_ready ? (uint32_t)amss_alloc_sz : 0u);
	size_t total_low_sz = venice_wifi_low_dma_total_bytes(sbl_alloc_sz, start_mhi, fw_ready, amss_alloc_sz);
	uint8_t *low_base;

	if (ops == NULL || ops->map_low_pa == NULL || req_low_pa == 0ULL ||
	    !venice_wifi_low_pa_valid(req_low_pa, (uint64_t)total_low_sz)) {
		return false;
	}
	low_base = (uint8_t *)ops->map_low_pa(req_low_pa, total_low_sz);
	if (low_base == NULL) {
		return false;
	}
	venice_wifi_io_zero(low_base, total_low_sz);
	saved->sbl_buf = low_base + sbl_off;
	saved->sbl_buf_sz = sbl_alloc_sz;
	saved->sbl_is_low_io = true;
	saved->sbl_dma_pa = req_low_pa + sbl_off;
	saved->vec_page = low_base + vec_off;
	saved->vec_page_sz = 0x4000u;
	saved->vec_is_low_io = true;
	saved->vec_dma_pa = req_low_pa + vec_off;
	if (start_mhi) {
		saved->mhi_dma_buf = low_base + mhi_off;
		saved->mhi_dma_sz = VENICE_MHI_DMA_BYTES;
		saved->mhi_dma_is_low_io = true;
		saved->mhi_dma_pa = req_low_pa + mhi_off;
		saved->ipcr_dma_buf = low_base + ipcr_off;
		saved->ipcr_dma_sz = VENICE_IPCR_DMA_BYTES;
		saved->ipcr_dma_is_low_io = true;
		saved->ipcr_dma_pa = req_low_pa + ipcr_off;
		saved->ipcr_dma_iova = saved->ipcr_dma_pa;
	}
	if (fw_ready) {
		saved->amss_buf = low_base + amss_off;
		saved->amss_buf_sz = amss_alloc_sz;
		saved->amss_is_low_io = true;
		saved->amss_dma_pa = req_low_pa + amss_off;
	}
	if (sbl_only && fw_data != NULL) {
		venice_wifi_io_copy(saved->sbl_buf, fw_data, sbl_copy_bytes);
	}
	if (fw_ready && fw_data != NULL) {
		venice_wifi_io_copy(saved->sbl_buf, fw_data, VENICE_WCN_SBL_SIZE);
		venice_wifi_io_copy(saved->amss_buf, fw_data + VENICE_WCN_SBL_SIZE, amss_bytes);
	}
	hakios_cache_flush((uintptr_t)saved->sbl_buf, (uintptr_t)saved->sbl_buf + saved->sbl_buf_sz);
	if (saved->amss_buf != NULL) {
		hakios_cache_flush((uintptr_t)saved->amss_buf, (uintptr_t)saved->amss_buf + saved->amss_buf_sz);
	}
	if (saved->mhi_dma_buf != NULL) {
		hakios_cache_flush((uintptr_t)saved->mhi_dma_buf,
		    (uintptr_t)saved->mhi_dma_buf + saved->mhi_dma_sz);
	}
	if (saved->ipcr_dma_buf != NULL) {
		hakios_cache_flush((uintptr_t)saved->ipcr_dma_buf,
		    (uintptr_t)saved->ipcr_dma_buf + saved->ipcr_dma_sz);
	}
	hakios_barrier();
	rep->low_pa_used = req_low_pa;
	rep->low_pa_src = low_src_tag;
	return true;
}

static void __attribute__((noinline, unused))
venice_wifi_probe_bhi_transfer(const struct hakios_board *board, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, const struct venice_wifi_bhi_ops *ops, bool start_mhi)
{
	const uint8_t *fw_data = NULL;
	uint64_t fw_size = 0ULL;
	bool fw_owned = false;
	const char *fw_src = "none";
	uint32_t soc_major;
	const char *fw_sub;
	const char *fw_flat;
	const char *sbl_sub;
	const char *sbl_flat;
	bool fw_ready = false;
	bool sbl_only = false;
	uint32_t amss_bytes = 0u;
	uint32_t sbl_copy_bytes = 0u;
	size_t amss_alloc_sz = 0u;
	vm_offset_t bhie_va = 0;
	vm_offset_t bhi_va = saved->bhi_va;
	uint64_t smmu_pa;
	unsigned l3_need = 1u;
	unsigned pt_pages_need = 1u;
	uint32_t bhi_flags = (ops != NULL) ? ops->bhi_flags : 0u;
	bool opt_bdf2sid_wr = (bhi_flags & VENICE_WIFI_OPT_BDF2SID) != 0u;
	unsigned opt_smmu_mode = ((bhi_flags & VENICE_WIFI_OPT_SMMU_CB6_BYP) != 0u) ? 4u :
	    (((bhi_flags & VENICE_WIFI_OPT_SMMU_CB_BYPASS) != 0u) ? 3u :
	    (((bhi_flags & VENICE_WIFI_OPT_SMMU_BYPASS) != 0u) ? 2u :
	    (((bhi_flags & VENICE_WIFI_OPT_SMMU_S1) != 0u) ? 1u : 0u)));
	unsigned eff_smmu_mode = opt_smmu_mode;
	bool opt_bhi_force = (bhi_flags & VENICE_WIFI_OPT_BHI_FORCE) != 0u;
	bool opt_smmu_ro_cb = (bhi_flags & VENICE_WIFI_OPT_SMMU_RO_CB) != 0u;
	bool opt_bhi_notx = (bhi_flags & VENICE_WIFI_OPT_BHI_NOTX) != 0u;
	bool opt_smr_100 = (bhi_flags & VENICE_WIFI_OPT_SMR_100) != 0u;
	bool opt_smr_exact = (bhi_flags & VENICE_WIFI_OPT_SMR_EXACT) != 0u;
	bool opt_smr_safe = (bhi_flags & VENICE_WIFI_OPT_SMR_SAFE) != 0u;
	bool opt_cb5_fb = (bhi_flags & VENICE_WIFI_OPT_CB5_FB) != 0u;
	bool opt_smmu_nc = (bhi_flags & VENICE_WIFI_OPT_SMMU_NC) != 0u;
	bool opt_sbl_pad = (bhi_flags & VENICE_WIFI_OPT_SBL_PAD) != 0u;
	bool opt_s1_low32 = (bhi_flags & VENICE_WIFI_OPT_S1_LOW32) != 0u;
	bool opt_keep_nosnoop = (bhi_flags & VENICE_WIFI_OPT_KEEP_NOSNOOP) != 0u;
	bool opt_wcn_dbg = (bhi_flags & VENICE_WIFI_OPT_WCN_DBG) != 0u;
	bool opt_wcn_dbg_force = (bhi_flags & VENICE_WIFI_OPT_WCN_DBG_FORCE) != 0u;
	bool opt_smmu_byp_raw = (bhi_flags & VENICE_WIFI_OPT_SMMU_BYP_RAW) != 0u;
	bool opt_wcn_pre = (bhi_flags & VENICE_WIFI_OPT_WCN_PRE) != 0u;
	bool want_actlr_wr = (ops != NULL && ops->has_smmu_actlr);
	uint32_t actlr_wr_val = want_actlr_wr ? ops->smmu_actlr : 0u;
	bool has_cbar_ovr = (ops != NULL && ops->has_smmu_cbar);
	uint32_t cbar_ovr = has_cbar_ovr ? ops->smmu_cbar : SMMU_CBAR_STAGE_1;
	bool has_cba2r_ovr = (ops != NULL && ops->has_smmu_cba2r);
	uint32_t cba2r_ovr = has_cba2r_ovr ? ops->smmu_cba2r : SMMU_CBA2R_64_BIT;
	uint32_t tcr2_val = (ops != NULL && ops->has_smmu_tcr2) ? ops->smmu_tcr2 : SMMU_TCR2;
	uint32_t s2cr_shcfg = (ops != NULL && ops->has_smmu_s2cr_shcfg) ? (ops->smmu_s2cr_shcfg & 3u) : 0u;
	uint32_t s2cr_trans_mask = (s2cr_shcfg != 0u) ? 0x303ffu : 0x300ffu;
	uint32_t smmu_sh_val = (ops != NULL && ops->has_smmu_sh &&
	    (ops->smmu_sh == 0u || ops->smmu_sh == 2u || ops->smmu_sh == 3u))
	    ? ops->smmu_sh : 2u;
	uint64_t pte_attr = venice_wifi_smmu_pte(smmu_sh_val, opt_smmu_nc);
	uint32_t sctlr_s1_val = opt_smmu_nc ? VENICE_SMMU_SCTLR_NC_ON : VENICE_SMMU_SCTLR_ON;
	uint32_t sctlr_byp_val = opt_smmu_byp_raw ? VENICE_SMMU_SCTLR_BYPASS_HUPCF : VENICE_SMMU_SCTLR_BYP_COHERENT;
	uint64_t iova_sbl_base = (ops != NULL && ops->iova_base_override != 0ULL &&
	    (ops->iova_base_override & 0x1fffffULL) == 0ULL &&
	    ops->iova_base_override <= 0x1000000000ULL - 0x01000000ULL)
	    ? ops->iova_base_override : VENICE_WIFI_IOVA_BASE;
	uint64_t iova_vec_base = iova_sbl_base + (VENICE_WIFI_IOVA_VEC_BASE - VENICE_WIFI_IOVA_BASE);
	uint64_t iova_mhi_base = iova_sbl_base + (VENICE_WIFI_IOVA_MHI_BASE - VENICE_WIFI_IOVA_BASE);
	uint64_t iova_ipcr_base = iova_sbl_base + (VENICE_WIFI_IOVA_IPCR_BASE - VENICE_WIFI_IOVA_BASE);
	uint64_t iova_amss_base = iova_sbl_base + (VENICE_WIFI_IOVA_AMSS_BASE - VENICE_WIFI_IOVA_BASE);
	uint64_t iova_wlfw_base = iova_sbl_base + (VENICE_WIFI_IOVA_WLFW_BASE - VENICE_WIFI_IOVA_BASE);
	uint64_t iova_end = iova_vec_base + 0x4000ULL;
	uint32_t opt_bhi_step = (ops != NULL) ? ops->bhi_step : 0u;
	uint32_t opt_trace_ms = (ops != NULL) ? ops->trace_ms : 0u;
	void (*trace_stage)(unsigned, const struct venice_wifi_link_report *, uint32_t, uint64_t) =
	    (ops != NULL) ? ops->trace_stage : NULL;
	bool (*stop_fn)(void) = (ops != NULL) ? ops->should_stop : NULL;
	bool opt_trace_on = (trace_stage != NULL && (opt_trace_ms != 0u || opt_bhi_step != 0u));
	struct venice_wifi_smmu_wr_ctx smmu_wr_ctx = {
		.trace_wr = (ops != NULL) ? ops->trace_smmu_wr : NULL,
		.wait_ms  = (ops != NULL) ? ops->smmu_wr_ms : 0u,
	};
	saved->restore_wlan_en = (bhi_flags & VENICE_WIFI_OPT_RESTORE_WLEN) != 0u;
	bool need_dma_bufs;
	bool need_low_dma = false;
	bool smmu_dma_bypass = false;
	bool amss_dma_ok = false;
	bool pa_not_32bit = false;
	uint64_t sbl_dma_addr = 0ULL;
	uint64_t vec_dma_addr = 0ULL;
	uint64_t mhi_dma_addr = 0ULL;
	uint32_t mhi_msivec = (ops != NULL && ops->has_mhi_msivec) ? ops->mhi_msivec : 0u;
	bool mhi_pre_amss = start_mhi && (ops == NULL || ops->mhi_order_mode == 0u);
	uint32_t amss_txdb = (ops != NULL && ops->amss_txdb_val != 0u && ops->amss_txdb_val <= 0x3fffffffu)
	    ? ops->amss_txdb_val : 0x1a2b3c4du;
	bool mhi_s5a_failed = false;
	uint32_t target_sid;
	bool can_tx;
	bool smmu_full_map = false;
	vm_offset_t smmu_va = 0;
	bool used_cb[256];
	uint16_t act_sids[VENICE_WIFI_SMMU_MAX_SMRS];
	uint16_t act_masks[VENICE_WIFI_SMMU_MAX_SMRS];
	unsigned act_cnt = 0u;
	uint32_t scr0 = 0u, idr0 = 0u, idr1 = 0u, idr2 = 0u, num_smrg = 0u, num_cb = 0u;
	uint32_t page = 0u, pages = 0u, scan_max = 0u, pre_sgfsr = 0u, pre_cr2 = 0u;
	uint32_t free_smr = ~0u, free_smr2 = ~0u, free_smr_dl = ~0u;
	bool want_dl_0c0f = (ops != NULL && ops->dl_smr_0c0f);
	bool bdf100_overlap = false, dl_overlap = false, ep_matched = false, rp_matched = false;
	uint32_t ep_match_slot = ~0u, ep_match_s2cr = 0u, ep_match_smr = 0u;
	uint32_t rp_match_slot = ~0u, rp_match_s2cr = 0u, rp_match_smr = 0u;
	bool existing_bypass = false, existing_trans = false, global_bypass = false;
	uint32_t cb5_cbar = 0u, cb5_cba2r = 0u, cb5_sctlr = 1u;
	vm_offset_t cb5_va = 0;
	bool cb5_va64_byp = false;

	rep->bhi5_probe_ran = true;
	rep->smmu_sh_used = smmu_sh_val;
	rep->smmu_dl_match = ~0u;
	if (start_mhi) {
		rep->mhi6_probe_ran = true;
		rep->bhie6_status = "not_run";
		rep->mhi6_status = "skipped";
	}
	rep->cb_first_free = ~0u;
	rep->cb_first_free_va64 = ~0u;
	rep->cb_first_free_s1 = ~0u;
	rep->fw_state = "not_checked";
	rep->fw_src = "none";
	rep->fw_name = "none";
	rep->smmu_state = "not_run";
	rep->smmu_mode_req = opt_smmu_mode;
	rep->bhi5_status = "skipped";
	rep->bhi5_mode = "none";
	saved->dma_free_fn = (ops != NULL) ? ops->free_mem : NULL;
	saved->contig_free_fn = (ops != NULL) ? ops->free_contig : NULL;
	saved->trace_smmu_wr = smmu_wr_ctx.trace_wr;
	saved->trace_smmu_wr_ms = smmu_wr_ctx.wait_ms;

	if (rep->bar_status == NULL || rep->bar_status[0] != 'o' ||
	    rep->mhi_status_str == NULL || rep->mhi_status_str[0] != 'o' ||
	    rep->bhi_status_str == NULL || rep->bhi_status_str[0] != 'o' ||
	    bhi_va == 0) {
		rep->bhi5_status = "prereq_skip";
		return;
	}
	rep->mhi_pre_st = rep->mhi_status;
	rep->bhi_pre_exec = rep->bhi_execenv;

	if (rep->mhi_bhieoff == 0u || rep->mhi_bhieoff == 0xffffffffu ||
	    (rep->mhi_bhieoff & 3u) != 0u || (uint64_t)rep->mhi_bhieoff + 0x80ULL > rep->bar0_size) {
		rep->bhi5_status = "bad_bhieoff";
		return;
	}
	if ((uint64_t)rep->mhi_bhieoff + 0x80ULL <= VENICE_BAR_PROBE_MAP_SIZE && saved->mhi_bar_va != 0) {
		bhie_va = saved->mhi_bar_va + (vm_offset_t)rep->mhi_bhieoff;
	} else {
		uint64_t bhie_pa = rep->bar0_pa + (uint64_t)rep->mhi_bhieoff;
		uint64_t page_pa = bhie_pa & ~VENICE_TLMM_PAGE_MASK;
		uint32_t map_sz = (bhie_pa + 0x80ULL - page_pa > VENICE_TLMM_PAGE_SIZE)
		    ? (VENICE_TLMM_PAGE_SIZE * 2u) : VENICE_TLMM_PAGE_SIZE;
		vm_offset_t page_va = ml_io_map((vm_offset_t)page_pa, map_sz);

		if (page_va != 0) {
			bhie_va = page_va + (vm_offset_t)(bhie_pa - page_pa);
		}
	}
	if (bhie_va == 0) {
		rep->bhi5_status = "bhie_map_fail";
		return;
	}
	saved->bhie_va = bhie_va;
	rep->bhie_pre_txsts = rd(bhie_va + VENICE_BHIE_TXVECSTATUS);

	/* 1. Resolve WCN8841 FBC amss20.bin or compact sbl20.bin and validate ELF32 containers */
	soc_major = (rep->wcn_soc_ver >> 8) & 0xfu;
	fw_sub = (soc_major == 2u) ? "fig/amss20.bin" : "fig/amss.bin";
	fw_flat = (soc_major == 2u) ? "amss20.bin" : "amss.bin";
	sbl_sub = (soc_major == 2u) ? "fig/sbl20.bin" : "fig/sbl.bin";
	sbl_flat = (soc_major == 2u) ? "sbl20.bin" : "sbl.bin";
	rep->fw_name = fw_sub;
	fw_data = venice_wifi_lookup_fw_blob(ops, fw_sub, &fw_size, &fw_owned, &fw_src);
	if (fw_data == NULL) {
		fw_data = venice_wifi_lookup_fw_blob(ops, fw_flat, &fw_size, &fw_owned, &fw_src);
	}
	if (fw_data != NULL && fw_size != 0ULL) {
		rep->fw_src = fw_src;
		if (fw_size <= VENICE_WCN_SBL_SIZE || fw_size > VENICE_WCN_MAX_FW_SIZE) {
			rep->fw_size = fw_size;
			rep->fw_state = "bad_size";
		} else {
			rep->fw_size = fw_size;
			amss_bytes = (uint32_t)(fw_size - VENICE_WCN_SBL_SIZE);
			if (!venice_wifi_parse_elf32(fw_data, VENICE_WCN_SBL_SIZE, 40u,
			    &rep->sbl_entry, &rep->sbl_phnum)) {
				rep->fw_state = "bad_sbl_elf";
			} else if (!venice_wifi_parse_elf32(fw_data + VENICE_WCN_SBL_SIZE, amss_bytes, 164u,
			    &rep->amss_entry, &rep->amss_phnum)) {
				rep->fw_state = "bad_amss_elf";
			} else {
				rep->amss_segs = (amss_bytes + VENICE_WCN_AMSS_SEG_SIZE - 1u) / VENICE_WCN_AMSS_SEG_SIZE;
				if (rep->amss_segs == 0u || rep->amss_segs > 32u) {
					rep->fw_state = "bad_size";
				} else {
					rep->fw_state = "ready";
					fw_ready = true;
					sbl_copy_bytes = VENICE_WCN_SBL_SIZE;
				}
			}
		}
	} else {
		/* Compact SBL-only fallback (<= 512 KiB, e.g. 194 KiB trimmed ARM ELF32 SBL in md0) */
		fw_data = venice_wifi_lookup_fw_blob(ops, sbl_sub, &fw_size, &fw_owned, &fw_src);
		if (fw_data == NULL) {
			fw_data = venice_wifi_lookup_fw_blob(ops, sbl_flat, &fw_size, &fw_owned, &fw_src);
		}
		if (fw_data == NULL || fw_size == 0ULL) {
			rep->fw_state = "missing";
		} else {
			rep->fw_name = sbl_sub;
			rep->fw_src = fw_src;
			rep->fw_size = fw_size;
			if (fw_size > VENICE_WCN_SBL_SIZE) {
				rep->fw_state = "bad_size";
			} else if (!venice_wifi_parse_elf32(fw_data, fw_size, 40u,
			    &rep->sbl_entry, &rep->sbl_phnum)) {
				rep->fw_state = "bad_sbl_elf";
			} else {
				rep->fw_state = "sbl_only";
				sbl_only = true;
				sbl_copy_bytes = (uint32_t)fw_size;
			}
		}
	}

	/* 2. BDF-to-SID: strictly read-only unless wifi_bdf2sid=1 opt-in */
	(void)venice_wifi_setup_bdf2sid_ep(saved->parf_va, saved, rep, opt_bdf2sid_wr);
	target_sid = rep->bdf_write_mode ? VENICE_WIFI_SID_PCIE0_FN1 :
	    (rep->bdf_bypass ? VENICE_WIFI_SID_PCIE0_RP :
	    (rep->bdf_ep_found ? rep->bdf_ro_sid : VENICE_WIFI_SID_PCIE0_FN1));

	if (ops == NULL || ops->alloc_zero == NULL || ops->free_mem == NULL || ops->virt_to_phys == NULL) {
		if (fw_owned && fw_data != NULL && ops != NULL && ops->free_mem != NULL) {
			ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
		}
		rep->smmu_state = "no_alloc_ops";
		rep->bhi5_status = "no_alloc_ops";
		return;
	}

	/* 2b. Single read-only apps_smmu@2e00000 audit (SMR/S2CR, cb[0..86] VA64, cb[6] & cb[5] RO) before alloc */
	smmu_pa = (board != NULL && board->smmu.apps != 0) ? (uint64_t)board->smmu.apps : VENICE_WIFI_SMMU_BASE;
	for (unsigned i = 0u; i < 256u; i++) {
		used_cb[i] = false;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	smmu_va = ml_io_map((vm_offset_t)smmu_pa, VENICE_WIFI_SMMU_MAP_SIZE);
	if (smmu_va != 0) {
		smmu_full_map = true;
	} else {
		smmu_va = ml_io_map((vm_offset_t)smmu_pa, VENICE_WIFI_SMMU_SIZE);
	}
	if (smmu_va == 0) {
		lck_mtx_unlock(&hakios_smmu_lock);
		if (fw_owned && fw_data != NULL) {
			ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
		}
		rep->smmu_state = "map_fail";
		rep->bhi5_status = "smmu_map_fail";
		return;
	}
	saved->smmu_va = smmu_va;
	pre_sgfsr = venice_wifi_smmu_rd(smmu_va + SMMU_SGFSR);
	pre_cr2 = venice_wifi_smmu_rd(smmu_va + SMMU_CR2);
	scr0 = venice_wifi_smmu_rd(smmu_va + SMMU_SCR0);
	idr0 = venice_wifi_smmu_rd(smmu_va + SMMU_IDR0);
	idr1 = venice_wifi_smmu_rd(smmu_va + SMMU_IDR1);
	idr2 = venice_wifi_smmu_rd(smmu_va + VENICE_SMMU_IDR2);
	rep->smmu_sgfsr = pre_sgfsr;
	rep->smmu_scr0 = scr0;
	rep->smmu_idr0 = idr0;
	rep->smmu_idr1 = idr1;
	rep->smmu_idr2 = idr2;
	if (scr0 == 0xffffffffu || idr0 == 0xffffffffu || (scr0 & (1u << 3)) != 0u) {
		lck_mtx_unlock(&hakios_smmu_lock);
		if (fw_owned && fw_data != NULL) {
			ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
		}
		rep->smmu_state = "dead_or_exid";
		rep->bhi5_status = "smmu_bad";
		return;
	}
	page = (idr1 >> 31) != 0u ? 0x10000u : 0x1000u;
	pages = 2u << ((idr1 >> 28) & 7u);
	if (2u * pages * page != 0x100000u || page > 0x2000u) {
		lck_mtx_unlock(&hakios_smmu_lock);
		if (fw_owned && fw_data != NULL) {
			ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
		}
		rep->smmu_state = "bad_geom";
		rep->bhi5_status = "smmu_bad_geom";
		return;
	}
	saved->smmu_pages_bytes = page;
	saved->smmu_pages_cnt = pages;
	num_smrg = idr0 & 0xffu;
	if (num_smrg > VENICE_WIFI_SMMU_MAX_SMRS) {
		num_smrg = VENICE_WIFI_SMMU_MAX_SMRS;
	}
	num_cb = idr1 & 0xffu;
	rep->smmu_nsmrg = num_smrg;
	rep->smmu_ncb = num_cb;
	scan_max = num_cb < 96u ? num_cb : 96u;
	rep->cb_scan_max = scan_max;

	for (uint32_t i = 0u; i < num_smrg && (uint32_t)SMMU_SMR(i) < 0xc00u &&
	    (uint32_t)SMMU_S2CR(i) < 0x1000u; i++) {
		uint32_t smr = venice_wifi_smmu_rd(smmu_va + (uint32_t)SMMU_SMR(i));
		uint32_t s2cr = venice_wifi_smmu_rd(smmu_va + (uint32_t)SMMU_S2CR(i));

		if ((smr & (1u << 31)) != 0u) {
			uint32_t sid = smr & 0x7fffu;
			uint32_t mask = (smr >> 16) & 0x7fffu;
			uint32_t s2type = s2cr & VENICE_SMMU_S2CR_TYPE_MASK;
			uint32_t cb = s2cr & 0xffu;
			uint32_t cand_sid = 0u;

			rep->smr_valid_cnt++;
			if (act_cnt < VENICE_WIFI_SMMU_MAX_SMRS) {
				act_sids[act_cnt] = (uint16_t)sid;
				act_masks[act_cnt] = (uint16_t)mask;
				act_cnt++;
			}
			if (s2type == VENICE_SMMU_S2CR_TYPE_TRANS && cb < 256u) {
				used_cb[cb] = true;
			}
			if (rep->smr_log_cnt < 16u) {
				unsigned idx = rep->smr_log_cnt++;

				rep->smr_log[idx].slot = (uint16_t)i;
				rep->smr_log[idx].sid = (uint16_t)sid;
				rep->smr_log[idx].mask = (uint16_t)mask;
				rep->smr_log[idx].s2cr = s2cr;
				rep->smr_log[idx].cb_valid = 0u;
				rep->smr_log[idx].cb_m = 0u;
			}
			if (venice_wifi_smr_match_range(sid, mask, VENICE_WIFI_SID_PCIE0_RP, target_sid, &cand_sid)) {
				if (!rep->sid_p1000_hit || cand_sid == target_sid) {
					rep->sid_p1000_hit = true;
					rep->sid_p1000_val = cand_sid;
					rep->sid_p1000_slot = i;
					rep->sid_p1000_s2cr = s2cr;
				}
			}
			if (venice_wifi_smr_match_range(sid, mask, 0x1c00u, 0x1c01u, &cand_sid)) {
				if (!rep->sid_p1c00_hit || cand_sid == 0x1c01u) {
					rep->sid_p1c00_hit = true;
					rep->sid_p1c00_val = cand_sid;
					rep->sid_p1c00_slot = i;
					rep->sid_p1c00_s2cr = s2cr;
				}
			}
			if (((sid ^ target_sid) & ~mask) == 0u) {
				ep_matched = true;
				ep_match_slot = i;
				ep_match_smr = smr;
				ep_match_s2cr = s2cr;
			}
			if (((sid ^ 0x0100u) & ~mask) == 0u) {
				bdf100_overlap = true;
			}
			if (((sid ^ VENICE_WIFI_SID_DIRECT_LINK) & ~mask) == 0u) {
				dl_overlap = true;
			}
			if (((sid ^ VENICE_WIFI_SID_PCIE0_RP) & ~mask) == 0u) {
				rp_matched = true;
				rp_match_slot = i;
				rp_match_smr = smr;
				rp_match_s2cr = s2cr;
			}
		} else if (free_smr == ~0u) {
			free_smr = i;
			saved->orig_smr = smr;
			saved->orig_s2cr = s2cr;
		} else if (free_smr2 == ~0u) {
			free_smr2 = i;
			saved->orig_smr2 = smr;
			saved->orig_s2cr2 = s2cr;
		} else if (free_smr_dl == ~0u) {
			free_smr_dl = i;
			saved->orig_smr_dl = smr;
			saved->orig_s2cr_dl = s2cr;
		}
	}

	global_bypass = ((scr0 & 1u) != 0u) || ((scr0 & (1u << 10)) == 0u);
	{
		uint32_t chk_slot = ~0u, chk_s2cr = 0u, chk_smr = 0u;

		if (ep_matched) {
			chk_slot = ep_match_slot;
			chk_smr = ep_match_smr;
			chk_s2cr = ep_match_s2cr;
		} else if (rep->bdf_bypass && rp_matched) {
			chk_slot = rp_match_slot;
			chk_smr = rp_match_smr;
			chk_s2cr = rp_match_s2cr;
		}
		if (chk_slot != ~0u) {
			uint32_t s2type = chk_s2cr & VENICE_SMMU_S2CR_TYPE_MASK;

			rep->smmu_match = chk_slot;
			rep->smmu_rd0 = chk_smr;
			rep->smmu_rd1 = chk_s2cr;
			if (s2type == VENICE_SMMU_S2CR_TYPE_BYPASS) {
				existing_bypass = true;
				rep->smmu_cb = chk_s2cr & 0xffu;
			} else if (s2type == VENICE_SMMU_S2CR_TYPE_TRANS) {
				uint32_t mcb = chk_s2cr & 0xffu;

				rep->smmu_cb = mcb;
				if (mcb < num_cb) {
					vm_offset_t mcb_va = venice_wifi_map_cb(smmu_va, smmu_pa, pages, page,
					    mcb, smmu_full_map);

					if (mcb_va != 0) {
						uint32_t m_sctlr = venice_wifi_smmu_rd(mcb_va + SMMU_CB_SCTLR);
						uint8_t m_bit = (uint8_t)(m_sctlr & 1u);

						for (unsigned j = 0u; j < rep->smr_log_cnt; j++) {
							if (rep->smr_log[j].slot == (uint16_t)chk_slot) {
								rep->smr_log[j].cb_valid = 1u;
								rep->smr_log[j].cb_m = m_bit;
							}
						}
						if (m_bit == 0u) {
							existing_bypass = true;
						} else {
							existing_trans = true;
							saved->smmu_cb_va = mcb_va;
							rep->smmu_cb_fsr = venice_wifi_smmu_rd(mcb_va + SMMU_CB_FSR);
						}
					}
				}
			}
		}
	}

	/* Read-only full CB scan across 0..scan_max-1 + cb[6]/cb[last] RO dump + cb[5] bypass reuse eligibility */
	for (uint32_t cb = 0u; cb < scan_max; cb++) {
		uint32_t cbar_ro = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBAR(cb));
		uint32_t cbar_type_ro = (cbar_ro >> 16) & 3u;
		uint32_t cba2r_ro = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBA2R(cb));
		vm_offset_t scan_cb_va = venice_wifi_map_cb(smmu_va, smmu_pa, pages, page,
		    cb, smmu_full_map);
		uint32_t sctlr_ro = (scan_cb_va != 0)
		    ? venice_wifi_smmu_rd(scan_cb_va + SMMU_CB_SCTLR) : 1u;
		bool is_free = !used_cb[cb] && (sctlr_ro & 1u) == 0u;

		if (cb < 6u) {
			rep->cb05[cb].cbar = cbar_ro;
			rep->cb05[cb].cba2r = cba2r_ro;
			rep->cb05[cb].sctlr = sctlr_ro;
			rep->cb05[cb].tcr2 = (scan_cb_va != 0)
			    ? venice_wifi_smmu_rd(scan_cb_va + SMMU_CB_TCR2) : 0u;
			rep->cb05[cb].actlr = (scan_cb_va != 0)
			    ? venice_wifi_smmu_rd(scan_cb_va + SMMU_CB_ACTLR) : 0u;
			rep->cb05_dumped = true;
		}
		if (cb == VENICE_WIFI_REUSE_BYPASS_CB) {
			cb5_va = scan_cb_va;
			cb5_cbar = cbar_ro;
			cb5_cba2r = cba2r_ro;
			cb5_sctlr = sctlr_ro;
			cb5_va64_byp = (scan_cb_va != 0) &&
			    ((cb5_cba2r & SMMU_CBA2R_64_BIT) != 0u) &&
			    (((cb5_cbar >> 16) & 3u) == 1u || ((cb5_cbar >> 16) & 3u) == 3u) &&
			    ((cb5_sctlr & 1u) == 0u);
		}
		if (cb == 6u) {
			rep->cb6_cbar = cbar_ro;
			rep->cb6_cba2r = cba2r_ro;
			rep->cb6_sctlr = sctlr_ro;
			rep->cb6_actlr = (scan_cb_va != 0)
			    ? venice_wifi_smmu_rd(scan_cb_va + SMMU_CB_ACTLR) : 0u;
		}
		if (scan_max > 0u && cb == scan_max - 1u) {
			rep->cb86_cbar = cbar_ro;
			rep->cb86_cba2r = cba2r_ro;
			rep->cb86_sctlr = sctlr_ro;
		}
		if (cb >= 6u && is_free && (cbar_type_ro == 1u || cbar_type_ro == 3u)) {
			rep->cb_s1_cnt++;
			if (rep->cb_first_free_s1 == ~0u ||
			    (rep->cb_first_free_s1 == scan_max - 1u && cb < scan_max - 1u)) {
				rep->cb_first_free_s1 = cb;
			}
		}
		if ((cba2r_ro & SMMU_CBA2R_64_BIT) != 0u) {
			rep->cb_va64_mask[cb >> 5] |= (1u << (cb & 31u));
			if (is_free) {
				rep->cb_free_va64_cnt++;
				if (rep->cb_first_free_va64 == ~0u) {
					rep->cb_first_free_va64 = cb;
				}
			}
		}
		if (is_free && rep->cb_first_free == ~0u) {
			rep->cb_first_free = cb;
		}
	}
	lck_mtx_unlock(&hakios_smmu_lock);

	/* Only reuse CB[5] under mode=1 auto-fallback when explicitly opted in via wifi_smmu_cb5_fb=1 */
	if (opt_smmu_mode == 1u && opt_smmu_ro_cb && opt_cb5_fb &&
	    !global_bypass && !existing_bypass && !ep_matched &&
	    rep->cb_first_free_va64 == ~0u && cb5_va64_byp) {
		eff_smmu_mode = 3u;
		rep->smmu_auto_cb5 = true;
		rep->smmu_mode_req = 3u;
	}
	if (opt_trace_on) {
		venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, 1u, rep,
		    (opt_smmu_mode & 0xffu) | ((eff_smmu_mode & 0xffu) << 8) | ((rep->smr_valid_cnt & 0xffffu) << 16),
		    fw_size);
	}
	if (opt_bhi_step == 1u || venice_wifi_should_stop(stop_fn)) {
		if (fw_owned && fw_data != NULL) {
			ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
			fw_data = NULL;
			fw_owned = false;
		}
		rep->bhi5_status = (opt_bhi_step == 1u) ? "step1_ro_stop" : "stopped_s1";
		return;
	}

	/* 3. Stage DMA buffers (<4GiB low_pa / contig_lo32 for bypass modes; High-RAM + PT for Stage-1) */
	need_low_dma = (eff_smmu_mode == 2u || eff_smmu_mode == 3u || eff_smmu_mode == 4u ||
	    (eff_smmu_mode == 0u && (global_bypass || existing_bypass)));
	need_dma_bufs = fw_ready || sbl_only || (eff_smmu_mode == 1u);
	if (need_dma_bufs) {
		uint32_t low_sbl_sz = (fw_ready || start_mhi || sbl_copy_bytes == 0u)
		    ? VENICE_WCN_SBL_SIZE
		    : (uint32_t)venice_wifi_round_16k((size_t)sbl_copy_bytes);

		if (fw_ready) {
			amss_alloc_sz = venice_wifi_round_16k((size_t)amss_bytes);
			iova_end = iova_amss_base + (uint64_t)amss_alloc_sz;
			l3_need = (unsigned)(((iova_end - iova_sbl_base) + 0x1fffffULL) >> 21);
		} else {
			if (start_mhi) {
				iova_end = iova_ipcr_base + (uint64_t)VENICE_IPCR_DMA_BYTES;
			}
			l3_need = 1u;
		}

		if (need_low_dma && (fw_ready || sbl_only)) {
			uint64_t req_low_pa = ops->has_low_pa_override
			    ? ops->low_pa_override : VENICE_WIFI_DEFAULT_LOW_PA;
			size_t total_low_sz = venice_wifi_low_dma_total_bytes(low_sbl_sz,
			    start_mhi, fw_ready, amss_alloc_sz);

			if (req_low_pa != 0ULL) {
				if (!venice_wifi_low_pa_valid(req_low_pa, (uint64_t)total_low_sz)) {
					if (fw_owned && fw_data != NULL) {
						ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
					}
					rep->smmu_state = "bad_low_pa";
					rep->bhi5_status = "bad_low_pa";
					return;
				}
				(void)venice_wifi_map_low_pa_buffers(saved, rep, ops, req_low_pa,
				    low_sbl_sz, start_mhi, sbl_only, sbl_copy_bytes, fw_ready,
				    amss_alloc_sz, amss_bytes, fw_data, "low_io");
			}

			if (saved->sbl_buf == NULL && ops->alloc_contig_low32 != NULL) {
				saved->sbl_buf = ops->alloc_contig_low32(low_sbl_sz);
				if (saved->sbl_buf != NULL) {
					saved->sbl_is_contig = true;
					saved->sbl_buf_sz = low_sbl_sz;
					saved->sbl_dma_pa = ops->virt_to_phys((vm_offset_t)saved->sbl_buf);
				}
				saved->vec_page = ops->alloc_contig_low32(0x4000u);
				if (saved->vec_page != NULL) {
					saved->vec_page_sz = 0x4000u;
					saved->vec_dma_pa = ops->virt_to_phys((vm_offset_t)saved->vec_page);
				}
				if (start_mhi) {
					saved->mhi_dma_buf = ops->alloc_contig_low32(VENICE_MHI_DMA_BYTES);
					if (saved->mhi_dma_buf != NULL) {
						saved->mhi_dma_is_contig = true;
						saved->mhi_dma_sz = VENICE_MHI_DMA_BYTES;
						saved->mhi_dma_pa = ops->virt_to_phys((vm_offset_t)saved->mhi_dma_buf);
					}
					saved->ipcr_dma_buf = ops->alloc_contig_low32(VENICE_IPCR_DMA_BYTES);
					if (saved->ipcr_dma_buf != NULL) {
						saved->ipcr_dma_is_contig = true;
						saved->ipcr_dma_sz = VENICE_IPCR_DMA_BYTES;
						saved->ipcr_dma_pa = ops->virt_to_phys((vm_offset_t)saved->ipcr_dma_buf);
						saved->ipcr_dma_iova = saved->ipcr_dma_pa;
					}
				}
				if (fw_ready) {
					saved->amss_buf = ops->alloc_contig_low32(amss_alloc_sz);
					if (saved->amss_buf != NULL) {
						saved->amss_is_contig = true;
						saved->amss_buf_sz = amss_alloc_sz;
						saved->amss_dma_pa = ops->virt_to_phys((vm_offset_t)saved->amss_buf);
					}
				}
				if (saved->sbl_buf != NULL && saved->vec_page != NULL &&
				    (!start_mhi || (saved->mhi_dma_buf != NULL && saved->ipcr_dma_buf != NULL)) &&
				    (!fw_ready || saved->amss_buf != NULL) &&
				    saved->sbl_dma_pa != 0ULL &&
				    saved->sbl_dma_pa + (uint64_t)low_sbl_sz <= VENICE_WIFI_LOW_PA_LIMIT &&
				    saved->vec_dma_pa != 0ULL &&
				    saved->vec_dma_pa + 0x4000ULL <= VENICE_WIFI_LOW_PA_LIMIT &&
				    (!start_mhi || (saved->mhi_dma_pa != 0ULL &&
				        saved->mhi_dma_pa + VENICE_MHI_DMA_BYTES <= VENICE_WIFI_LOW_PA_LIMIT &&
				        saved->ipcr_dma_pa != 0ULL &&
				        saved->ipcr_dma_pa + VENICE_IPCR_DMA_BYTES <= VENICE_WIFI_LOW_PA_LIMIT)) &&
				    (!fw_ready || (saved->amss_dma_pa != 0ULL &&
				        saved->amss_dma_pa + amss_alloc_sz <= VENICE_WIFI_LOW_PA_LIMIT))) {
					rep->low_pa_used = saved->sbl_dma_pa;
					rep->low_pa_src = "contig_lo32";
				} else {
					saved->contig_free_fn = ops->free_contig;
					venice_wifi_teardown_bhi5_smmu_and_mem(saved, false);
				}
			}

			if (saved->sbl_buf == NULL) {
				if (fw_owned && fw_data != NULL) {
					ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
				}
				rep->smmu_state = "low_dma_fail";
				rep->bhi5_status = "low_dma_fail";
				return;
			}
			if (!saved->sbl_is_low_io) {
				if (sbl_only) {
					venice_wifi_io_copy(saved->sbl_buf, fw_data, sbl_copy_bytes);
				}
				if (fw_ready) {
					venice_wifi_io_copy(saved->sbl_buf, fw_data, VENICE_WCN_SBL_SIZE);
					venice_wifi_io_copy(saved->amss_buf, fw_data + VENICE_WCN_SBL_SIZE, amss_bytes);
				}
				hakios_cache_flush((uintptr_t)saved->sbl_buf, (uintptr_t)saved->sbl_buf + saved->sbl_buf_sz);
				if (saved->amss_buf != NULL) {
					hakios_cache_flush((uintptr_t)saved->amss_buf, (uintptr_t)saved->amss_buf + saved->amss_buf_sz);
				}
				if (saved->mhi_dma_buf != NULL) {
					hakios_cache_flush((uintptr_t)saved->mhi_dma_buf,
					    (uintptr_t)saved->mhi_dma_buf + saved->mhi_dma_sz);
				}
				if (saved->ipcr_dma_buf != NULL) {
					hakios_cache_flush((uintptr_t)saved->ipcr_dma_buf,
					    (uintptr_t)saved->ipcr_dma_buf + saved->ipcr_dma_sz);
				}
			}
			if (fw_owned && fw_data != NULL) {
				ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
				fw_data = NULL;
				fw_owned = false;
			}
		} else {
			bool s1_low32 = (eff_smmu_mode == 1u) && opt_s1_low32;

			if (eff_smmu_mode == 1u) {
				pt_pages_need = (l3_need <= 2u) ? 1u : (1u + (l3_need - 2u + 3u) / 4u);
				if (pt_pages_need > VENICE_WCN_MAX_PT_PAGES ||
				    ((iova_end - 1ULL) >> 30) != (iova_sbl_base >> 30)) {
					if (fw_owned && fw_data != NULL) {
						ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
					}
					rep->smmu_state = "pt_overflow";
					rep->bhi5_status = "pt_overflow";
					return;
				}
				/* Page tables use 64-bit CB_TTBR0 (CBA2R.VA64=1), never forced <4 GiB */
				for (unsigned p = 0u; p < pt_pages_need; p++) {
					saved->pt_pages[p] = venice_wifi_alloc_s1_buf(ops, 0x4000u,
					    false, false, &saved->pt_is_contig[p]);
					saved->pt_sizes[p] = 0x4000u;
					if (saved->pt_pages[p] == NULL) {
						if (fw_owned && fw_data != NULL) {
							ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
						}
						rep->smmu_state = "alloc_pt_fail";
						rep->bhi5_status = "alloc_fail";
						return;
					}
					saved->pt_page_cnt = p + 1u;
				}
			}

			saved->sbl_buf = venice_wifi_alloc_s1_buf(ops, VENICE_WCN_SBL_SIZE,
			    s1_low32, true, &saved->sbl_is_contig);
			saved->sbl_buf_sz = VENICE_WCN_SBL_SIZE;
			saved->vec_page = venice_wifi_alloc_s1_buf(ops, 0x4000u,
			    s1_low32, false, &saved->vec_is_contig);
			saved->vec_page_sz = 0x4000u;
			if (fw_ready && saved->sbl_buf != NULL && saved->vec_page != NULL) {
				saved->amss_buf = venice_wifi_alloc_s1_buf(ops, amss_alloc_sz,
				    s1_low32, eff_smmu_mode != 1u, &saved->amss_is_contig);
				saved->amss_buf_sz = amss_alloc_sz;
			}
			if (start_mhi && saved->sbl_buf != NULL && saved->vec_page != NULL &&
			    (!fw_ready || saved->amss_buf != NULL)) {
				saved->mhi_dma_buf = venice_wifi_alloc_s1_buf(ops, VENICE_MHI_DMA_BYTES,
				    s1_low32, eff_smmu_mode != 1u, &saved->mhi_dma_is_contig);
				saved->mhi_dma_sz = VENICE_MHI_DMA_BYTES;
				saved->ipcr_dma_buf = venice_wifi_alloc_s1_buf(ops, VENICE_IPCR_DMA_BYTES,
				    s1_low32, eff_smmu_mode != 1u, &saved->ipcr_dma_is_contig);
				saved->ipcr_dma_sz = VENICE_IPCR_DMA_BYTES;
			}
			if (s1_low32 && (saved->sbl_buf == NULL || saved->vec_page == NULL ||
			    (fw_ready && saved->amss_buf == NULL) ||
			    (start_mhi && (saved->mhi_dma_buf == NULL || saved->ipcr_dma_buf == NULL)))) {
				uint64_t req_low_pa = ops->has_low_pa_override
				    ? ops->low_pa_override : VENICE_WIFI_DEFAULT_LOW_PA;

				venice_wifi_free_dma_bufs_only(saved);
				if (!venice_wifi_map_low_pa_buffers(saved, rep, ops, req_low_pa,
				        VENICE_WCN_SBL_SIZE, start_mhi, sbl_only, sbl_copy_bytes,
				        fw_ready, amss_alloc_sz, amss_bytes, fw_data, "s1_low_io")) {
					if (fw_owned && fw_data != NULL) {
						ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
					}
					venice_wifi_teardown_bhi5_smmu_and_mem(saved, false);
					rep->smmu_state = "alloc_s1_low32_fail";
					rep->bhi5_status = "alloc_fail";
					return;
				}
			} else {
				if (saved->sbl_buf == NULL || saved->vec_page == NULL) {
					if (fw_owned && fw_data != NULL) {
						ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
					}
					rep->smmu_state = "alloc_buf_fail";
					rep->bhi5_status = "alloc_fail";
					return;
				}
				if (fw_ready && saved->amss_buf == NULL) {
					if (fw_owned && fw_data != NULL) {
						ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
					}
					rep->smmu_state = "alloc_amss_fail";
					rep->bhi5_status = "alloc_fail";
					return;
				}
				if (start_mhi && (saved->mhi_dma_buf == NULL || saved->ipcr_dma_buf == NULL)) {
					if (fw_owned && fw_data != NULL) {
						ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
					}
					rep->smmu_state = "alloc_mhi_fail";
					rep->bhi5_status = "alloc_fail";
					if (rep->mhi6_probe_ran) {
						rep->mhi6_status = "alloc_fail";
					}
					return;
				}
				if (sbl_only) {
					memcpy(saved->sbl_buf, fw_data, sbl_copy_bytes);
				}
				if (fw_ready) {
					memcpy(saved->sbl_buf, fw_data, VENICE_WCN_SBL_SIZE);
					memcpy(saved->amss_buf, fw_data + VENICE_WCN_SBL_SIZE, amss_bytes);
				}
				hakios_cache_flush((uintptr_t)saved->sbl_buf, (uintptr_t)saved->sbl_buf + saved->sbl_buf_sz);
				if (saved->amss_buf != NULL) {
					hakios_cache_flush((uintptr_t)saved->amss_buf, (uintptr_t)saved->amss_buf + saved->amss_buf_sz);
				}
				if (saved->mhi_dma_buf != NULL) {
					hakios_cache_flush((uintptr_t)saved->mhi_dma_buf,
					    (uintptr_t)saved->mhi_dma_buf + saved->mhi_dma_sz);
				}
				if (saved->ipcr_dma_buf != NULL) {
					hakios_cache_flush((uintptr_t)saved->ipcr_dma_buf,
					    (uintptr_t)saved->ipcr_dma_buf + saved->ipcr_dma_sz);
				}
			}
			if (fw_owned && fw_data != NULL) {
				ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
				fw_data = NULL;
				fw_owned = false;
			}
			if (eff_smmu_mode == 1u) {
				uint64_t *l1 = (uint64_t *)saved->pt_pages[0];
				uint64_t *l2 = l1 + 512u;
				uint64_t *l3_tables[VENICE_WCN_MAX_L3_TABLES];
				uint64_t pt0_pa = ops->virt_to_phys((vm_offset_t)saved->pt_pages[0]);

				for (unsigned i = 0u; i < VENICE_WCN_MAX_L3_TABLES; i++) {
					l3_tables[i] = NULL;
				}
				if (pt0_pa == 0ULL || (pt0_pa & 0xfffULL) != 0ULL ||
				    l3_need > VENICE_WCN_MAX_L3_TABLES) {
					rep->smmu_state = "pt_align_fail";
					rep->bhi5_status = "pt_align_fail";
					return;
				}
				l1[(iova_sbl_base >> 30) & 0x1ffu] = (pt0_pa + 0x1000ULL) | 3ULL;
				for (unsigned k = 0u; k < l3_need; k++) {
					uint64_t *tptr;
					uint64_t tpa;
					unsigned l2_slot = (unsigned)((iova_sbl_base >> 21) & 0x1ffu) + k;

					if (l2_slot >= 512u) {
						rep->smmu_state = "pt_overflow";
						rep->bhi5_status = "pt_overflow";
						return;
					}
					if (k < 2u) {
						tptr = l1 + (size_t)(2u + k) * 512u;
						tpa = pt0_pa + (uint64_t)(2u + k) * 0x1000ULL;
					} else {
						unsigned p_idx = 1u + ((k - 2u) >> 2);
						unsigned sub = (k - 2u) & 3u;
						uint64_t p_pa = ops->virt_to_phys((vm_offset_t)saved->pt_pages[p_idx]);

						if (p_pa == 0ULL || (p_pa & 0xfffULL) != 0ULL) {
							rep->smmu_state = "pt_align_fail";
							rep->bhi5_status = "pt_align_fail";
							return;
						}
						tptr = ((uint64_t *)saved->pt_pages[p_idx]) + (size_t)sub * 512u;
						tpa = p_pa + (uint64_t)sub * 0x1000ULL;
					}
					l3_tables[k] = tptr;
					l2[l2_slot] = tpa | 3ULL;
				}
				if (!venice_wifi_smmu_map_buf(l3_tables, l3_need, ops->virt_to_phys,
				        saved->sbl_is_low_io ? saved->sbl_dma_pa : 0ULL,
				        iova_sbl_base, iova_sbl_base, saved->sbl_buf, saved->sbl_buf_sz, pte_attr) ||
				    !venice_wifi_smmu_map_buf(l3_tables, l3_need, ops->virt_to_phys,
				        saved->vec_is_low_io ? saved->vec_dma_pa : 0ULL,
				        iova_sbl_base, iova_vec_base, saved->vec_page, saved->vec_page_sz, pte_attr) ||
				    (saved->mhi_dma_buf != NULL &&
				     !venice_wifi_smmu_map_buf(l3_tables, l3_need, ops->virt_to_phys,
				        saved->mhi_dma_is_low_io ? saved->mhi_dma_pa : 0ULL,
				        iova_sbl_base, iova_mhi_base, saved->mhi_dma_buf, saved->mhi_dma_sz, pte_attr)) ||
				    (saved->ipcr_dma_buf != NULL &&
				     !venice_wifi_smmu_map_buf(l3_tables, l3_need, ops->virt_to_phys,
				        saved->ipcr_dma_is_low_io ? saved->ipcr_dma_pa : 0ULL,
				        iova_sbl_base, iova_ipcr_base, saved->ipcr_dma_buf, saved->ipcr_dma_sz, pte_attr)) ||
				    (saved->amss_buf != NULL &&
				     !venice_wifi_smmu_map_buf(l3_tables, l3_need, ops->virt_to_phys,
				        saved->amss_is_low_io ? saved->amss_dma_pa : 0ULL,
				        iova_sbl_base, iova_amss_base, saved->amss_buf, saved->amss_buf_sz, pte_attr))) {
					rep->smmu_state = "pt_map_fail";
					rep->bhi5_status = "pt_map_fail";
					return;
				}
				rep->smmu_iova_end = iova_end;
				saved->s1_active = true;
				saved->pt_used_l3_cnt = l3_need;
				saved->s1_iova_root = iova_sbl_base;
				saved->s1_pte_attr = pte_attr;
				saved->wlfw_next_iova = iova_wlfw_base;
				if (saved->ipcr_dma_buf != NULL) {
					saved->ipcr_dma_iova = iova_ipcr_base;
				}
				for (unsigned p = 0u; p < saved->pt_page_cnt; p++) {
					hakios_cache_flush((uintptr_t)saved->pt_pages[p], (uintptr_t)saved->pt_pages[p] + saved->pt_sizes[p]);
				}
				hakios_barrier();
			}
		}
	} else if (fw_owned && fw_data != NULL) {
		ops->free_mem((void *)(uintptr_t)fw_data, (size_t)fw_size);
		fw_data = NULL;
		fw_owned = false;
	}
	{
		uint64_t dbg_sbl_pa = saved->sbl_is_low_io ? saved->sbl_dma_pa
		    : ((saved->sbl_buf != NULL && ops->virt_to_phys != NULL)
		        ? ops->virt_to_phys((vm_offset_t)saved->sbl_buf) : 0ULL);

		if (eff_smmu_mode == 1u && opt_s1_low32 && rep->low_pa_src == NULL) {
			rep->low_pa_src = "s1_low32";
		}
		if (rep->bhie_txvec_pa == 0ULL && saved->vec_dma_pa != 0ULL) {
			rep->bhie_txvec_pa = saved->vec_dma_pa;
		}
		if (opt_trace_on) {
			venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, 2u, rep,
			    ((uint32_t)saved->sbl_buf_sz & 0x00ffffffu) | ((saved->pt_page_cnt & 0xffu) << 24),
			    dbg_sbl_pa);
		}
		if (opt_bhi_step == 2u || venice_wifi_should_stop(stop_fn)) {
			rep->bhi5_status = (opt_bhi_step == 2u) ? "step2_dma_stop" : "stopped_s2";
			return;
		}
	}

	/* 4. Program apps_smmu@2e00000 for eff_smmu_mode (0=RO, 1=Stage-1, 2=bypass/cb_bypass, 3=reuse cb=5 bypass) */
	if (eff_smmu_mode == 0u) {
		if (global_bypass) {
			rep->smmu_state = "ro_global_byp";
			rep->smmu_hv_grant = true;
			smmu_dma_bypass = true;
		} else if (existing_bypass) {
			rep->smmu_state = "ro_bypass";
			rep->smmu_hv_grant = true;
			smmu_dma_bypass = true;
		} else if (existing_trans) {
			rep->smmu_state = "ro_trans";
			rep->smmu_hv_grant = false;
		} else if (rep->sid_p1000_hit || rep->sid_p1c00_hit) {
			rep->smmu_state = "ro_other_sid";
			rep->smmu_hv_grant = false;
		} else {
			rep->smmu_state = "ro_unmapped";
			rep->smmu_hv_grant = false;
		}
	} else {
		lck_mtx_lock(&hakios_smmu_lock);
		/* Refresh live SMR/S2CR & used_cb under hakios_smmu_lock (eliminates Step-1->Step-4 TOCTOU). */
		venice_wifi_rescan_live_smmu_locked(smmu_va, num_smrg, target_sid, saved,
		    act_sids, act_masks, &act_cnt, used_cb, &ep_matched, &rp_matched,
		    &bdf100_overlap, &dl_overlap, &free_smr, &free_smr2, &free_smr_dl);
		if (eff_smmu_mode != 3u && !global_bypass && !existing_bypass &&
		    !ep_matched && free_smr != ~0u && (pre_cr2 & (1u << 26)) != 0u) {
			/* Linux qsmmuv500_cfg_probe: clear GR0_CR2 bit 26 before configuring CB */
			venice_wifi_smmu_wr_traced(&smmu_wr_ctx, smmu_va + SMMU_CR2,
			    "cr2", 0u, SMMU_CR2, pre_cr2 & ~(1u << 26));
		}
		if (eff_smmu_mode == 3u) {
			uint32_t cb5_type = (cb5_cbar >> 16) & 3u;

			if (global_bypass || existing_bypass) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = global_bypass ? "ro_global_byp" : "ro_bypass";
				rep->smmu_hv_grant = true;
				smmu_dma_bypass = true;
			} else if (ep_matched || free_smr == ~0u) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = ep_matched ? "sid_in_use" : "no_smr";
				rep->smmu_hv_grant = false;
			} else if (scan_max <= VENICE_WIFI_REUSE_BYPASS_CB || cb5_va == 0) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = "no_cb5";
				rep->smmu_hv_grant = false;
			} else if ((cb5_cba2r & SMMU_CBA2R_64_BIT) == 0u) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = "cb5_not_va64";
				rep->smmu_rd0 = cb5_cbar;
				rep->smmu_rd1 = cb5_cba2r;
				rep->smmu_hv_grant = false;
			} else if (cb5_type == 2u || cb5_type == 0u) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = (cb5_type == 2u) ? "cb5_fault_type" : "cb5_stage2_type";
				rep->smmu_rd0 = cb5_cbar;
				rep->smmu_rd1 = cb5_cba2r;
				rep->smmu_hv_grant = false;
			} else if ((cb5_sctlr & 1u) != 0u) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = "cb5_busy_m";
				rep->smmu_rd0 = cb5_cbar;
				rep->smmu_rd1 = cb5_sctlr;
				rep->smmu_hv_grant = false;
			} else {
				struct venice_wifi_smr_cand smr_cands[4];
				bool know_exact_ep = rep->bdf_write_mode || rep->bdf_ep_found || rp_matched;
				unsigned n_smr = venice_wifi_build_smr_cands_ex(know_exact_ep, opt_smr_exact, opt_smr_safe,
				    target_sid, act_sids, act_masks, act_cnt, smr_cands, 4u);
				bool want_bdf100 = opt_smr_100 &&
				    (!rep->bdf_write_mode && !rep->bdf_ep_found && !bdf100_overlap && free_smr2 != ~0u);
				const char *fail_state = "hv_denied";
				uint32_t fail_rd0 = 0u, fail_rd1 = 0u;
				bool cb5_ok = venice_wifi_install_cb5_bypass(&smmu_wr_ctx, smmu_va, saved, rep,
				    free_smr, free_smr2, free_smr_dl, smr_cands, n_smr,
				    want_bdf100, want_dl_0c0f, dl_overlap, pre_sgfsr, "cb5_bypass",
				    &fail_state, &fail_rd0, &fail_rd1);

				venice_wifi_capture_smmu_faults(smmu_va, cb5_va, rep);
				if (cb5_ok) {
					smmu_dma_bypass = true;
				} else {
					rep->smmu_state = fail_state;
					rep->smmu_rd0 = fail_rd0;
					rep->smmu_rd1 = fail_rd1;
					rep->smmu_hv_grant = false;
				}
				lck_mtx_unlock(&hakios_smmu_lock);
			}
		} else if (eff_smmu_mode == 2u) {
			if (global_bypass || existing_bypass) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = global_bypass ? "ro_global_byp" : "ro_bypass";
				rep->smmu_hv_grant = true;
				smmu_dma_bypass = true;
			} else if (ep_matched || free_smr == ~0u) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = ep_matched ? "sid_in_use" : "no_smr";
				rep->smmu_hv_grant = false;
			} else {
				struct venice_wifi_smr_cand smr_cands[4];
				bool know_exact_ep = rep->bdf_write_mode || rep->bdf_ep_found || rp_matched;
				unsigned n_smr = venice_wifi_build_smr_cands_ex(know_exact_ep, opt_smr_exact, opt_smr_safe,
				    target_sid, act_sids, act_masks, act_cnt, smr_cands, 4u);
				bool want_bdf100 = opt_smr_100 &&
				    (!rep->bdf_write_mode && !rep->bdf_ep_found && !bdf100_overlap && free_smr2 != ~0u);
				bool raw_ok = false;
				bool s2cr_byp_denied = false;
				const char *fail_state = "hv_denied";
				uint32_t fail_rd0 = 0u, fail_rd1 = 0u;

				/* Step 4a: try raw S2CR_TYPE_BYPASS across ordered non-overlapping SMR candidates */
				for (unsigned sc = 0u; sc < n_smr; sc++) {
					uint32_t rd_smr = 0u, rd_s2cr = 0u, post_sgfsr = 0u;
					const char *step_fail = NULL;

					if (venice_wifi_try_install_smr_slot(&smmu_wr_ctx, smmu_va, free_smr,
					        saved->orig_smr, saved->orig_s2cr,
					        smr_cands[sc].smr, VENICE_SMMU_S2CR_TYPE_BYPASS,
					        VENICE_SMMU_S2CR_TYPE_MASK, VENICE_SMMU_S2CR_TYPE_BYPASS,
					        pre_sgfsr, &rd_smr, &rd_s2cr, &post_sgfsr, &step_fail)) {
						saved->smmu_match = free_smr;
						saved->owned_smr = smr_cands[sc].smr;
						saved->smmu_cb = 0u;
						saved->smmu_cb_va = 0;
						saved->smmu_cb_programmed = false;
						saved->smmu_mode_bypass = true;
						saved->smmu_active = true;
						rep->smmu_wide_qtb = smr_cands[sc].wide;
						rep->smmu_smr_tag = smr_cands[sc].tag;
						rep->smmu_rd0 = rd_smr;
						rep->smmu_rd1 = rd_s2cr;
						venice_wifi_try_secondary_smr(&smmu_wr_ctx, smmu_va, saved, rep,
						    want_bdf100, free_smr2,
						    VENICE_SMMU_S2CR_TYPE_BYPASS, VENICE_SMMU_S2CR_TYPE_MASK,
						    VENICE_SMMU_S2CR_TYPE_BYPASS, pre_sgfsr);
						(void)venice_wifi_try_dl_smr(&smmu_wr_ctx, smmu_va, saved, rep,
						    want_dl_0c0f, dl_overlap, free_smr_dl,
						    VENICE_SMMU_S2CR_TYPE_BYPASS, VENICE_SMMU_S2CR_TYPE_MASK,
						    VENICE_SMMU_S2CR_TYPE_BYPASS, pre_sgfsr);
						rep->smmu_match = free_smr;
						rep->smmu_cb = 0u;
						rep->smmu_hv_grant = true;
						rep->smmu_state = "s2cr_bypass";
						smmu_dma_bypass = true;
						raw_ok = true;
						break;
					}
					fail_state = step_fail != NULL ? step_fail : "hv_denied";
					fail_rd0 = rd_smr;
					fail_rd1 = rd_s2cr;
					if (step_fail != NULL && step_fail[3] == 's' && step_fail[4] == '2') {
						/* Qualcomm SM8950 Hyp rejects S2CR.TYPE=1 -> switch to qcom_smmu_cfg_probe CB-bypass */
						s2cr_byp_denied = true;
						break;
					}
				}

				/* Step 4b: qsmmu-v500 CB-bypass fallback (pre-VA64 first across 0..86, then GR1 Stage-1 install) */
				if (!raw_ok && s2cr_byp_denied) {
					uint32_t cb_cands[96];
					unsigned n_cb = venice_wifi_build_cb_cands(num_cb, used_cb, cb_cands, 96u);
					unsigned total_passes = opt_smmu_ro_cb ? 2u : 3u;
					unsigned fail_prio = 0u;
					bool cb_ok = false;

					if (n_cb == 0u) {
						fail_state = "no_cb";
						fail_prio = 4u;
					}
					for (unsigned pass = 0u; pass < total_passes && !cb_ok; pass++) {
						bool gr1_skip_to_last = false;

						if (pass == 2u && fail_prio >= 4u) {
							break;
						}
						for (unsigned ci = 0u; ci < n_cb && !cb_ok; ci++) {
							uint32_t cb = cb_cands[ci];
							uint32_t cbar_ro, cba2r_ro, cb_type, cb_off_base, rd_sctlr;
							vm_offset_t cb_va;
							struct venice_wifi_cb_orig orig;
							bool need_abort = false;

							if (pass == 2u && cb < 6u) {
								continue;
							}
							if (gr1_skip_to_last && cb != scan_max - 1u) {
								continue;
							}
							cbar_ro = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBAR(cb));
							cba2r_ro = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBA2R(cb));
							cb_type = (cbar_ro >> 16) & 3u;
							cb_va = venice_wifi_map_cb(smmu_va, smmu_pa, pages, page,
							    cb, smmu_full_map);
							if (cb_va == 0) {
								if (fail_prio < 4u) {
									fail_state = "cb_map_fail";
									fail_rd0 = cb;
									fail_rd1 = 0u;
									fail_prio = 4u;
								}
								continue;
							}
							venice_wifi_save_cb_orig(smmu_va, page, cb, cb_va, &orig);
							if ((orig.sctlr & 1u) != 0u) {
								if (fail_prio < 1u) {
									fail_state = "cb_busy_m";
									fail_rd0 = orig.cbar;
									fail_rd1 = orig.sctlr;
									fail_prio = 1u;
								}
								continue;
							}
							if (pass < 2u) {
								if ((cba2r_ro & SMMU_CBA2R_64_BIT) == 0u) {
									if (fail_prio < 2u) {
										fail_state = "cb_not_va64";
										fail_rd0 = cbar_ro;
										fail_rd1 = cba2r_ro;
										fail_prio = 2u;
									}
									continue;
								}
								if ((pass == 0u && cb_type != 1u) || (pass == 1u && cb_type == 2u)) {
									if (fail_prio < 3u) {
										fail_state = "cb_cbar_ro";
										fail_rd0 = cbar_ro;
										fail_rd1 = cba2r_ro;
										fail_prio = 3u;
									}
									continue;
								}
							}
							cb_off_base = (pages + cb) * page;
							venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_SCTLR,
							    "cb_sctlr", cb, cb_off_base + SMMU_CB_SCTLR, 0u);
							if (pass == 2u) {
								uint32_t rd_cbar = 0u, rd_cba2r = 0u;

								if (!venice_wifi_smmu_setup_gr1_stage1(&smmu_wr_ctx,
								        smmu_va, page, cb, false, has_cbar_ovr, cbar_ovr,
								        has_cba2r_ovr, cba2r_ovr, &rd_cbar, &rd_cba2r)) {
									venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
									    pages, page, cb, cb_va, &orig, true, false);
									fail_state = "hv_gr1_deny";
									fail_rd0 = rd_cbar;
									fail_rd1 = rd_cba2r;
									fail_prio = 4u;
									venice_wifi_smmu_handle_cb_deny(true, cb, scan_max,
									    &gr1_skip_to_last, &need_abort);
									if (need_abort) {
										break;
									}
									continue;
								}
							}
							venice_wifi_smmu_cb_tbi_sync(&smmu_wr_ctx, cb_va, cb,
							    cb_off_base, true, false);
							rd_sctlr = venice_wifi_smmu_rd(cb_va + SMMU_CB_SCTLR);
							if ((rd_sctlr & 1u) != 0u) {
								venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
								    pages, page, cb, cb_va, &orig, true, false);
								fail_state = "hv_cb_deny";
								fail_rd0 = cbar_ro;
								fail_rd1 = rd_sctlr;
								fail_prio = 4u;
								continue;
							}
							for (unsigned sc = 0u; sc < n_smr; sc++) {
								uint32_t rd_smr = 0u, rd_s2cr = 0u, post_sgfsr = 0u;
								uint32_t s2cr_want = cb | (s2cr_shcfg << 8);
								const char *step_fail = NULL;

								if (venice_wifi_try_install_smr_slot(&smmu_wr_ctx, smmu_va,
								        free_smr, saved->orig_smr, saved->orig_s2cr,
								        smr_cands[sc].smr, s2cr_want, s2cr_trans_mask, s2cr_want,
								        pre_sgfsr, &rd_smr, &rd_s2cr, &post_sgfsr, &step_fail)) {
									venice_wifi_commit_cb_orig(saved, free_smr, cb, cb_va, &orig, true, false);
									saved->owned_smr = smr_cands[sc].smr;
									rep->smmu_wide_qtb = smr_cands[sc].wide;
									rep->smmu_smr_tag = smr_cands[sc].tag;
									rep->smmu_rd0 = rd_smr;
									rep->smmu_rd1 = rd_s2cr;
									venice_wifi_try_secondary_smr(&smmu_wr_ctx, smmu_va,
									    saved, rep, want_bdf100, free_smr2, s2cr_want,
									    s2cr_trans_mask, s2cr_want, pre_sgfsr);
									(void)venice_wifi_try_dl_smr(&smmu_wr_ctx, smmu_va,
									    saved, rep, want_dl_0c0f, dl_overlap, free_smr_dl,
									    s2cr_want, s2cr_trans_mask, s2cr_want, pre_sgfsr);
									rep->smmu_match = free_smr;
									rep->smmu_cb = cb;
									rep->smmu_hv_grant = true;
									rep->smmu_state = "cb_bypass";
									smmu_dma_bypass = true;
									cb_ok = true;
									raw_ok = true;
									break;
								}
								fail_state = step_fail != NULL ? step_fail : "hv_denied";
								fail_rd0 = rd_smr;
								fail_rd1 = rd_s2cr;
								fail_prio = 4u;
								if (step_fail != NULL && step_fail[3] == 's' && step_fail[4] == '2') {
									venice_wifi_smmu_handle_cb_deny(pass == 2u, cb, scan_max,
									    &gr1_skip_to_last, &need_abort);
									break; /* Try another CB (bounded in GR1 pass) if Hyp rejected S2CR->cb */
								}
								if (step_fail != NULL && step_fail[3] == 's' && step_fail[4] == 'g') {
									need_abort = true;
									break;
								}
								if (sc + 1u == n_smr) {
									need_abort = true; /* Narrowest SMR itself rejected */
								}
							}
							if (!cb_ok) {
								venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
								    pages, page, cb, cb_va, &orig, true, false);
								if (need_abort) {
									break;
								}
							}
						}
					}
				}

				venice_wifi_capture_smmu_faults(smmu_va, saved->smmu_cb_va, rep);
				if (!raw_ok) {
					rep->smmu_state = fail_state;
					rep->smmu_rd0 = fail_rd0;
					rep->smmu_rd1 = fail_rd1;
					rep->smmu_hv_grant = false;
				}
				lck_mtx_unlock(&hakios_smmu_lock);
			}
		} else if (eff_smmu_mode == 4u) {
			if (global_bypass || existing_bypass) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = global_bypass ? "ro_global_byp" : "ro_bypass";
				rep->smmu_hv_grant = true;
				smmu_dma_bypass = true;
			} else if (ep_matched || free_smr == ~0u) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = ep_matched ? "sid_in_use" : "no_smr";
				rep->smmu_hv_grant = false;
			} else {
				struct venice_wifi_smr_cand smr_cands[4];
				bool know_exact_ep = rep->bdf_write_mode || rep->bdf_ep_found || rp_matched;
				unsigned n_smr = venice_wifi_build_smr_cands_ex(know_exact_ep, opt_smr_exact, opt_smr_safe,
				    target_sid, act_sids, act_masks, act_cnt, smr_cands, 4u);
				bool want_bdf100 = opt_smr_100 &&
				    (!rep->bdf_write_mode && !rep->bdf_ep_found && !bdf100_overlap && free_smr2 != ~0u);
				uint32_t cb_cands[96];
				unsigned n_cb = venice_wifi_build_cb_cands(num_cb, used_cb, cb_cands, 96u);
				unsigned total_passes = opt_smmu_ro_cb ? 1u : 2u;
				bool cb6_ok = false;
				unsigned fail_prio = 0u;
				const char *fail_state = "hv_denied";
				uint32_t fail_rd0 = 0u, fail_rd1 = 0u;

				/*
				 * Pass 0: use pre-existing Stage-1/S1+S2 CB >= 6 without GR1 writes.
				 * Pass 1 (!opt_smmu_ro_cb): Linux qsmmu-v500 direct GR1_CBA2R(1) + GR1_CBAR(STAGE_1/0x10000)
				 * on dedicated CB >= 6 (never shares USB CB[5] unless opt-in wifi_smmu_cb5_fb=1).
				 */
				for (unsigned pass = 0u; pass < total_passes && !cb6_ok; pass++) {
					bool gr1_skip_to_last = false;

					if (pass == 1u && fail_prio >= 4u) {
						break;
					}
					for (unsigned ci = 0u; ci < n_cb && !cb6_ok; ci++) {
						uint32_t cb = cb_cands[ci];
						uint32_t cbar_ro, cba2r_ro, cb_type, cb_off_base, rd_sctlr;
						vm_offset_t cb_va;
						struct venice_wifi_cb_orig orig;
						bool need_abort = false;

						if (cb < 6u) {
							continue;
						}
						if (gr1_skip_to_last && cb != scan_max - 1u) {
							continue;
						}
						cbar_ro = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBAR(cb));
						cba2r_ro = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBA2R(cb));
						cb_type = (cbar_ro >> 16) & 3u;
						if (pass == 0u) {
							if (cb_type == 0u) {
								if (fail_prio < 3u) {
									fail_state = "cb_stage2_ro";
									fail_rd0 = cbar_ro;
									fail_rd1 = cba2r_ro;
									fail_prio = 3u;
								}
								continue;
							}
							if (cb_type == 2u) {
								if (fail_prio < 2u) {
									fail_state = "cb_cbar_ro";
									fail_rd0 = cbar_ro;
									fail_rd1 = cb;
									fail_prio = 2u;
								}
								continue;
							}
						}
						cb_va = venice_wifi_map_cb(smmu_va, smmu_pa, pages, page,
						    cb, smmu_full_map);
						if (cb_va == 0) {
							if (fail_prio < 4u) {
								fail_state = "cb_map_fail";
								fail_rd0 = cb;
								fail_rd1 = 0u;
								fail_prio = 4u;
							}
							continue;
						}
						venice_wifi_save_cb_orig(smmu_va, page, cb, cb_va, &orig);
						if ((orig.sctlr & 1u) != 0u) {
							if (fail_prio < 1u) {
								fail_state = "cb_busy_m";
								fail_rd0 = orig.cbar;
								fail_rd1 = orig.sctlr;
								fail_prio = 1u;
							}
							continue;
						}
						cb_off_base = (pages + cb) * page;
						if (pass == 1u) {
							uint32_t rd_cbar = 0u, rd_cba2r = 0u;

							venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_SCTLR,
							    "cb_sctlr", cb, cb_off_base + SMMU_CB_SCTLR, 0u);
							if (!venice_wifi_smmu_setup_gr1_stage1(&smmu_wr_ctx,
							        smmu_va, page, cb, true, has_cbar_ovr, cbar_ovr,
							        has_cba2r_ovr, cba2r_ovr, &rd_cbar, &rd_cba2r)) {
								venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
								    pages, page, cb, cb_va, &orig, true, false);
								fail_state = "hv_gr1_deny";
								fail_rd0 = rd_cbar;
								fail_rd1 = rd_cba2r;
								fail_prio = 4u;
								venice_wifi_smmu_handle_cb_deny(true, cb, scan_max,
								    &gr1_skip_to_last, &need_abort);
								if (need_abort) {
									break;
								}
								continue;
							}
						}
						if (want_actlr_wr) {
							venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_ACTLR,
							    "cb_actlr", cb, cb_off_base + SMMU_CB_ACTLR, actlr_wr_val);
						}
						/* Coherent non-stalling M=0 bypass (0x0a5f0100; HUPCF=1, CFCFG=0) on Stage-1 CB >= 6 */
						venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_SCTLR,
						    "cb_sctlr", cb, cb_off_base + SMMU_CB_SCTLR, sctlr_byp_val);
						venice_wifi_smmu_cb_tbi_sync(&smmu_wr_ctx, cb_va, cb,
						    cb_off_base, true, false);
						rd_sctlr = venice_wifi_smmu_rd(cb_va + SMMU_CB_SCTLR);
						if ((rd_sctlr & 1u) != 0u) {
							venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
							    pages, page, cb, cb_va, &orig, true, want_actlr_wr);
							fail_state = "hv_cb_deny";
							fail_rd0 = cbar_ro;
							fail_rd1 = rd_sctlr;
							fail_prio = 4u;
							continue;
						}
						for (unsigned sc = 0u; sc < n_smr; sc++) {
							uint32_t rd_smr = 0u, rd_s2cr = 0u, post_sgfsr = 0u;
							uint32_t s2cr_want = cb | (s2cr_shcfg << 8);
							const char *step_fail = NULL;

							if (venice_wifi_try_install_smr_slot(&smmu_wr_ctx, smmu_va,
							        free_smr, saved->orig_smr, saved->orig_s2cr,
							        smr_cands[sc].smr, s2cr_want, s2cr_trans_mask, s2cr_want,
							        pre_sgfsr, &rd_smr, &rd_s2cr, &post_sgfsr, &step_fail)) {
								venice_wifi_commit_cb_orig(saved, free_smr, cb, cb_va, &orig,
								    true, want_actlr_wr);
								saved->owned_smr = smr_cands[sc].smr;
								rep->smmu_wide_qtb = smr_cands[sc].wide;
								rep->smmu_smr_tag = smr_cands[sc].tag;
								rep->smmu_rd0 = rd_smr;
								rep->smmu_rd1 = rd_s2cr;
								venice_wifi_try_secondary_smr(&smmu_wr_ctx, smmu_va,
								    saved, rep, want_bdf100, free_smr2, s2cr_want,
								    s2cr_trans_mask, s2cr_want, pre_sgfsr);
								(void)venice_wifi_try_dl_smr(&smmu_wr_ctx, smmu_va,
								    saved, rep, want_dl_0c0f, dl_overlap, free_smr_dl,
								    s2cr_want, s2cr_trans_mask, s2cr_want, pre_sgfsr);
								rep->smmu_match = free_smr;
								rep->smmu_cb = cb;
								rep->smmu_hv_grant = true;
								rep->smmu_state = "cb6_bypass";
								smmu_dma_bypass = true;
								cb6_ok = true;
								break;
							}
							fail_state = step_fail != NULL ? step_fail : "hv_denied";
							fail_rd0 = rd_smr;
							fail_rd1 = rd_s2cr;
							fail_prio = 4u;
							if (step_fail != NULL && step_fail[3] == 's' && step_fail[4] == '2') {
								venice_wifi_smmu_handle_cb_deny(pass == 1u, cb, scan_max,
								    &gr1_skip_to_last, &need_abort);
								break;
							}
							if (step_fail != NULL && step_fail[3] == 's' && step_fail[4] == 'g') {
								need_abort = true;
								break;
							}
							if (sc + 1u == n_smr) {
								need_abort = true;
							}
						}
						if (!cb6_ok) {
							venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
							    pages, page, cb, cb_va, &orig, true, want_actlr_wr);
							if (need_abort) {
								break;
							}
						}
					}
				}
				if (!cb6_ok && opt_cb5_fb && cb5_va64_byp) {
					const char *fb_fail = NULL;
					uint32_t fb_rd0 = 0u, fb_rd1 = 0u;

					if (venice_wifi_install_cb5_bypass(&smmu_wr_ctx, smmu_va, saved, rep,
					        free_smr, free_smr2, free_smr_dl, smr_cands, n_smr,
					        want_bdf100, want_dl_0c0f, dl_overlap,
					        pre_sgfsr, "cb5_byp_fb", &fb_fail, &fb_rd0, &fb_rd1)) {
						smmu_dma_bypass = true;
						cb6_ok = true;
					}
				}
				venice_wifi_capture_smmu_faults(smmu_va,
				    saved->smmu_cb_va != 0 ? saved->smmu_cb_va :
				    (rep->smmu_cb == VENICE_WIFI_REUSE_BYPASS_CB ? cb5_va : 0), rep);
				if (!cb6_ok) {
					rep->smmu_state = n_cb == 0u ? "no_cb" : fail_state;
					rep->smmu_rd0 = fail_rd0;
					rep->smmu_rd1 = fail_rd1;
					rep->smmu_hv_grant = false;
				}
				lck_mtx_unlock(&hakios_smmu_lock);
			}
		} else {
			struct venice_wifi_smr_cand smr_cands[4];
			bool know_exact_ep = rep->bdf_write_mode || rep->bdf_ep_found || rp_matched;
			unsigned n_smr = venice_wifi_build_smr_cands_ex(know_exact_ep, opt_smr_exact, opt_smr_safe,
			    target_sid, act_sids, act_masks, act_cnt, smr_cands, 4u);
			bool want_bdf100 = opt_smr_100 &&
			    (!rep->bdf_write_mode && !rep->bdf_ep_found && !bdf100_overlap && free_smr2 != ~0u);
			uint32_t def_t0sz = ((idr2 & 0xfu) <= 1u) ? 28u : 25u;
			uint32_t eff_t0sz = (ops != NULL && ops->has_smmu_t0sz &&
			    ops->smmu_t0sz >= 25u && ops->smmu_t0sz <= 33u) ? ops->smmu_t0sz : def_t0sz;
			uint32_t tcr_val = venice_wifi_smmu_tcr(eff_t0sz, smmu_sh_val);
			uint32_t cb_cands[96];
			unsigned n_cb;
			unsigned total_passes = opt_smmu_ro_cb ? 2u : 3u;
			unsigned fail_prio = 0u;
			uint32_t chosen_cb = ~0u;
			vm_offset_t chosen_cb_va = 0;
			const char *fail_state = "hv_denied";
			uint32_t fail_rd0 = 0u, fail_rd1 = 0u;

			rep->smmu_tcr_used = tcr_val;
			if (ep_matched || free_smr == ~0u) {
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = ep_matched ? "sid_in_use" : "no_smr";
				rep->bhi5_status = rep->smmu_state;
				return;
			}
			n_cb = venice_wifi_build_cb_cands(num_cb, used_cb, cb_cands, 96u);
			if (n_cb == 0u) {
				fail_state = "no_cb";
				fail_prio = 4u;
			}
			/* Passes 0..1 try pre-VA64 CBs across 0..86 without GR1 writes; Pass 2 matches Linux qsmmu-v500 */
			for (unsigned pass = 0u; pass < total_passes && !saved->smmu_active; pass++) {
				bool gr1_skip_to_last = false;

				if (pass == 2u && fail_prio >= 4u) {
					break;
				}
				for (unsigned ci = 0u; ci < n_cb && !saved->smmu_active; ci++) {
					uint32_t cb = cb_cands[ci];
					uint32_t cbar_ro, cba2r_ro, cb_type, cb_off_base;
					vm_offset_t cb_va;
					struct venice_wifi_cb_orig orig;
					uint64_t root;
					uint32_t rd_ttlo, rd_tcr, rd_sctlr;
					bool need_abort = false;

					if (pass == 2u && cb < 6u) {
						continue;
					}
					if (gr1_skip_to_last && cb != scan_max - 1u) {
						continue;
					}
					cbar_ro = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBAR(cb));
					cba2r_ro = venice_wifi_smmu_rd(smmu_va + page + (uint32_t)SMMU_CBA2R(cb));
					cb_type = (cbar_ro >> 16) & 3u;
					cb_va = venice_wifi_map_cb(smmu_va, smmu_pa, pages, page,
					    cb, smmu_full_map);
					if (cb_va == 0) {
						if (fail_prio < 4u) {
							fail_state = "cb_map_fail";
							fail_rd0 = cb;
							fail_rd1 = 0u;
							fail_prio = 4u;
						}
						continue;
					}
					venice_wifi_save_cb_orig(smmu_va, page, cb, cb_va, &orig);
					if ((orig.sctlr & 1u) != 0u) {
						if (fail_prio < 1u) {
							fail_state = "cb_busy_m";
							fail_rd0 = orig.cbar;
							fail_rd1 = orig.sctlr;
							fail_prio = 1u;
						}
						continue;
					}
					if (pass < 2u) {
						if ((cba2r_ro & SMMU_CBA2R_64_BIT) == 0u) {
							if (fail_prio < 2u) {
								fail_state = "cb_not_va64";
								fail_rd0 = cbar_ro;
								fail_rd1 = cba2r_ro;
								fail_prio = 2u;
							}
							continue;
						}
						if ((pass == 0u && cb_type != 1u) || (pass == 1u && cb_type != 3u)) {
							if (fail_prio < 3u) {
								fail_state = "cb_cbar_ro";
								fail_rd0 = cbar_ro;
								fail_rd1 = cba2r_ro;
								fail_prio = 3u;
							}
							continue;
						}
					}

					cb_off_base = (pages + cb) * page;
					root = ops->virt_to_phys((vm_offset_t)saved->pt_pages[0]) | ((uint64_t)cb << 48);
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_SCTLR,
					    "cb_sctlr", cb, cb_off_base + SMMU_CB_SCTLR, 0u);
					if (pass == 2u) {
						uint32_t rd_cba2r = 0u, rd_cbar = 0u;

						if (!venice_wifi_smmu_setup_gr1_stage1(&smmu_wr_ctx,
						        smmu_va, page, cb, false, has_cbar_ovr, cbar_ovr,
						        has_cba2r_ovr, cba2r_ovr, &rd_cbar, &rd_cba2r)) {
							venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
							    pages, page, cb, cb_va, &orig, false, false);
							fail_state = "hv_gr1_deny";
							fail_rd0 = rd_cbar;
							fail_rd1 = rd_cba2r;
							fail_prio = 4u;
							venice_wifi_smmu_handle_cb_deny(true, cb, scan_max,
							    &gr1_skip_to_last, &need_abort);
							if (need_abort) {
								break;
							}
							continue;
						}
					}
					if (want_actlr_wr) {
						venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_ACTLR,
						    "cb_actlr", cb, cb_off_base + SMMU_CB_ACTLR, actlr_wr_val);
					}
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_TCR2,
					    "cb_tcr2", cb, cb_off_base + SMMU_CB_TCR2, tcr2_val);
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_TCR,
					    "cb_tcr", cb, cb_off_base + SMMU_CB_TCR, tcr_val);
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_TTBR0,
					    "cb_ttbr0_lo", cb, cb_off_base + SMMU_CB_TTBR0, (uint32_t)root);
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_TTBR0 + 4u,
					    "cb_ttbr0_hi", cb, cb_off_base + SMMU_CB_TTBR0 + 4u,
					    (uint32_t)(root >> 32));
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_TTBR1,
					    "cb_ttbr1_lo", cb, cb_off_base + SMMU_CB_TTBR1, 0u);
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_TTBR1 + 4u,
					    "cb_ttbr1_hi", cb, cb_off_base + SMMU_CB_TTBR1 + 4u, 0u);
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_MAIR0,
					    "cb_mair0", cb, cb_off_base + SMMU_CB_MAIR0, SMMU_MAIR0);
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_MAIR1,
					    "cb_mair1", cb, cb_off_base + SMMU_CB_MAIR1, 0u);
					venice_wifi_smmu_cb_tbi_sync(&smmu_wr_ctx, cb_va, cb,
					    cb_off_base, true, false);
					venice_wifi_smmu_wr_traced(&smmu_wr_ctx, cb_va + SMMU_CB_SCTLR,
					    "cb_sctlr", cb, cb_off_base + SMMU_CB_SCTLR, sctlr_s1_val);

					rd_ttlo = venice_wifi_smmu_rd(cb_va + SMMU_CB_TTBR0);
					rd_tcr = venice_wifi_smmu_rd(cb_va + SMMU_CB_TCR);
					rd_sctlr = venice_wifi_smmu_rd(cb_va + SMMU_CB_SCTLR);
					if (rd_ttlo != (uint32_t)root || (rd_tcr & 0x3fu) != (tcr_val & 0x3fu) ||
					    (rd_sctlr & 1u) == 0u) {
						venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
						    pages, page, cb, cb_va, &orig, false, want_actlr_wr);
						fail_state = "hv_cb_deny";
						fail_rd0 = rd_ttlo;
						fail_rd1 = rd_sctlr;
						fail_prio = 4u;
						continue;
					}

					for (unsigned sc = 0u; sc < n_smr; sc++) {
						uint32_t rd_smr = 0u, rd_s2cr = 0u, post_sgfsr = 0u;
						uint32_t s2cr_want = cb | (s2cr_shcfg << 8);
						const char *step_fail = NULL;

						if (venice_wifi_try_install_smr_slot(&smmu_wr_ctx, smmu_va,
						        free_smr, saved->orig_smr, saved->orig_s2cr,
						        smr_cands[sc].smr, s2cr_want, s2cr_trans_mask, s2cr_want,
						        pre_sgfsr, &rd_smr, &rd_s2cr, &post_sgfsr, &step_fail)) {
							chosen_cb = cb;
							chosen_cb_va = cb_va;
							venice_wifi_commit_cb_orig(saved, free_smr, cb, cb_va, &orig,
							    false, want_actlr_wr);
							saved->owned_smr = smr_cands[sc].smr;
							rep->smmu_wide_qtb = smr_cands[sc].wide;
							rep->smmu_smr_tag = smr_cands[sc].tag;
							rep->smmu_rd0 = rd_smr;
							rep->smmu_rd1 = rd_s2cr;
							venice_wifi_try_secondary_smr(&smmu_wr_ctx, smmu_va, saved, rep,
							    want_bdf100, free_smr2, s2cr_want, s2cr_trans_mask,
							    s2cr_want, pre_sgfsr);
							(void)venice_wifi_try_dl_smr(&smmu_wr_ctx, smmu_va, saved, rep,
							    want_dl_0c0f, dl_overlap, free_smr_dl,
							    s2cr_want, s2cr_trans_mask, s2cr_want, pre_sgfsr);
							break;
						}
						fail_state = step_fail != NULL ? step_fail : "hv_denied";
						fail_rd0 = rd_smr;
						fail_rd1 = rd_s2cr;
						fail_prio = 4u;
						if (step_fail != NULL && step_fail[3] == 's' && step_fail[4] == '2') {
							venice_wifi_smmu_handle_cb_deny(pass == 2u, cb, scan_max,
							    &gr1_skip_to_last, &need_abort);
							break;
						}
						if (step_fail != NULL && step_fail[3] == 's' && step_fail[4] == 'g') {
							need_abort = true;
							break;
						}
						if (sc + 1u == n_smr) {
							need_abort = true;
						}
					}
					if (!saved->smmu_active) {
						venice_wifi_restore_cb_orig(&smmu_wr_ctx, smmu_va,
						    pages, page, cb, cb_va, &orig, false, want_actlr_wr);
						if (need_abort) {
							break;
						}
					}
				}
			}
			if (!saved->smmu_active) {
				venice_wifi_capture_smmu_faults(smmu_va, 0, rep);
				lck_mtx_unlock(&hakios_smmu_lock);
				rep->smmu_state = fail_state;
				rep->smmu_rd0 = fail_rd0;
				rep->smmu_rd1 = fail_rd1;
				rep->smmu_hv_grant = false;
				rep->bhi5_status = "smmu_hv_denied";
				if (opt_trace_on) {
					venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, 3u, rep, 0u, 0ULL);
				}
				return;
			}
			rep->smmu_match = chosen_cb == ~0u ? 0u : free_smr;
			rep->smmu_cb = chosen_cb;
			venice_wifi_capture_smmu_faults(smmu_va, chosen_cb_va, rep);
			rep->smmu_hv_grant = ((rep->smmu_sgfsr & ~pre_sgfsr) == 0u) && ((rep->smmu_cb_fsr & SMMU_FSR_ALL) == 0u);
			rep->smmu_state = rep->smmu_hv_grant ? "ok" : "init_fault";
			lck_mtx_unlock(&hakios_smmu_lock);
		}
	}

	/* 5. Compute DMA addresses (IOVA under Stage-1 or verified contiguous PA under bypass) */
	if (fw_ready || sbl_only) {
		struct venice_bhie_vec_entry *vecs = (struct venice_bhie_vec_entry *)saved->vec_page;

		if (eff_smmu_mode == 1u && rep->smmu_hv_grant && !smmu_dma_bypass) {
			sbl_dma_addr = iova_sbl_base;
			vec_dma_addr = iova_vec_base;
			if (start_mhi && saved->mhi_dma_buf != NULL) {
				mhi_dma_addr = iova_mhi_base;
				saved->mhi_iova_base = iova_mhi_base;
				if (saved->ipcr_dma_buf != NULL) {
					saved->ipcr_dma_iova = iova_ipcr_base;
				}
			}
			rep->bhie_txvec_pa = vec_dma_addr;
			if (fw_ready) {
				uint32_t rem = amss_bytes;
				uint32_t off = 0u;

				for (uint32_t seg = 0u; seg < rep->amss_segs; seg++) {
					uint32_t chunk = rem > VENICE_WCN_AMSS_SEG_SIZE ? VENICE_WCN_AMSS_SEG_SIZE : rem;

					vecs[seg].dma_addr = iova_amss_base + (uint64_t)off;
					vecs[seg].size = (uint64_t)chunk;
					off += chunk;
					rem -= chunk;
				}
				rep->bhie_txvec_sz = rep->amss_segs * (uint32_t)sizeof(struct venice_bhie_vec_entry);
				amss_dma_ok = true;
			} else {
				vecs[0].dma_addr = iova_sbl_base;
				vecs[0].size = VENICE_WCN_SBL_SIZE;
				rep->bhie_txvec_sz = (uint32_t)sizeof(struct venice_bhie_vec_entry);
			}
			hakios_cache_flush((uintptr_t)saved->vec_page, (uintptr_t)saved->vec_page + saved->vec_page_sz);
		} else if (smmu_dma_bypass || opt_bhi_force) {
			uint32_t chk_sbl_sz = saved->sbl_buf_sz != 0u
			    ? (uint32_t)saved->sbl_buf_sz : VENICE_WCN_SBL_SIZE;
			uint64_t sbl_pa = saved->sbl_is_low_io ? saved->sbl_dma_pa
			    : ops->virt_to_phys((vm_offset_t)saved->sbl_buf);
			uint64_t vec_pa = saved->vec_is_low_io ? saved->vec_dma_pa
			    : ops->virt_to_phys((vm_offset_t)saved->vec_page);
			bool need_32bit_pa = (smmu_dma_bypass && !opt_bhi_force);
			bool sbl_pa_ok = (sbl_pa != 0ULL) &&
			    (!need_32bit_pa || sbl_pa + (uint64_t)chk_sbl_sz <= VENICE_WIFI_LOW_PA_LIMIT);
			bool vec_pa_ok = (vec_pa != 0ULL) &&
			    (!need_32bit_pa || vec_pa + 0x4000ULL <= VENICE_WIFI_LOW_PA_LIMIT);

			if (need_32bit_pa &&
			    ((sbl_pa != 0ULL && !sbl_pa_ok) || (vec_pa != 0ULL && !vec_pa_ok))) {
				pa_not_32bit = true;
			}
			if (sbl_pa_ok && vec_pa_ok &&
			    (saved->sbl_is_low_io ||
			     venice_wifi_check_pa_contig(ops->virt_to_phys, saved->sbl_buf, chk_sbl_sz))) {
				sbl_dma_addr = sbl_pa;
				vec_dma_addr = vec_pa;
				rep->bhie_txvec_pa = vec_pa;
				rep->smmu_iova_end = sbl_pa + (uint64_t)chk_sbl_sz;
				if (fw_ready) {
					uint32_t rem = amss_bytes;
					uint32_t off = 0u;
					bool segs_ok = true;

					for (uint32_t seg = 0u; seg < rep->amss_segs; seg++) {
						uint32_t chunk = rem > VENICE_WCN_AMSS_SEG_SIZE
						    ? VENICE_WCN_AMSS_SEG_SIZE : rem;
						const uint8_t *seg_ptr = (const uint8_t *)saved->amss_buf + off;
						uint64_t seg_pa = saved->amss_is_low_io
						    ? (saved->amss_dma_pa + (uint64_t)off)
						    : ops->virt_to_phys((vm_offset_t)seg_ptr);

						if (seg_pa == 0ULL ||
						    (need_32bit_pa && seg_pa + (uint64_t)chunk > VENICE_WIFI_LOW_PA_LIMIT)) {
							pa_not_32bit = need_32bit_pa;
							segs_ok = false;
							break;
						}
						if (!saved->amss_is_low_io &&
						    !venice_wifi_check_pa_contig(ops->virt_to_phys, seg_ptr, chunk)) {
							segs_ok = false;
							break;
						}
						vecs[seg].dma_addr = seg_pa;
						vecs[seg].size = (uint64_t)chunk;
						off += chunk;
						rem -= chunk;
					}
					rep->bhie_txvec_sz = rep->amss_segs * (uint32_t)sizeof(struct venice_bhie_vec_entry);
					amss_dma_ok = segs_ok;
					if (segs_ok && rep->amss_segs != 0u) {
						rep->smmu_iova_end = vecs[rep->amss_segs - 1u].dma_addr +
						    vecs[rep->amss_segs - 1u].size;
					}
				} else {
					vecs[0].dma_addr = sbl_pa;
					vecs[0].size = VENICE_WCN_SBL_SIZE;
					rep->bhie_txvec_sz = (uint32_t)sizeof(struct venice_bhie_vec_entry);
				}
				if (start_mhi && saved->mhi_dma_buf != NULL) {
					uint64_t mhi_pa = saved->mhi_dma_is_low_io ? saved->mhi_dma_pa
					    : ops->virt_to_phys((vm_offset_t)saved->mhi_dma_buf);

					if (mhi_pa != 0ULL &&
					    (!need_32bit_pa || mhi_pa + (uint64_t)saved->mhi_dma_sz <= VENICE_WIFI_LOW_PA_LIMIT) &&
					    (saved->mhi_dma_is_low_io ||
					     venice_wifi_check_pa_contig(ops->virt_to_phys, saved->mhi_dma_buf, saved->mhi_dma_sz))) {
						mhi_dma_addr = mhi_pa;
						saved->mhi_iova_base = mhi_pa;
					}
					if (saved->ipcr_dma_buf != NULL) {
						uint64_t ipcr_pa = saved->ipcr_dma_is_low_io ? saved->ipcr_dma_pa
						    : ops->virt_to_phys((vm_offset_t)saved->ipcr_dma_buf);

						if (ipcr_pa != 0ULL &&
						    (!need_32bit_pa || ipcr_pa + (uint64_t)saved->ipcr_dma_sz <= VENICE_WIFI_LOW_PA_LIMIT) &&
						    (saved->ipcr_dma_is_low_io ||
						     venice_wifi_check_pa_contig(ops->virt_to_phys, saved->ipcr_dma_buf, saved->ipcr_dma_sz))) {
							saved->ipcr_dma_pa = ipcr_pa;
							saved->ipcr_dma_iova = ipcr_pa;
						}
					}
				}
				hakios_cache_flush((uintptr_t)saved->vec_page,
				    (uintptr_t)saved->vec_page + saved->vec_page_sz);
			} else if (smmu_dma_bypass && !opt_bhi_force) {
				rep->smmu_state = pa_not_32bit ? "pa_gt_4g" : "sbl_noncontig";
				rep->smmu_hv_grant = false;
			}
		}
	}

	can_tx = (fw_ready || sbl_only) &&
	    (rep->smmu_hv_grant || opt_bhi_force) &&
	    (!rep->bdf_write_mode || rep->bdf_sid_ok || opt_bhi_force) &&
	    rep->bhi_ver_major == 1u &&
	    rep->bhi_pre_exec == VENICE_BHI_EXECENV_PBL &&
	    sbl_dma_addr != 0ULL && vec_dma_addr != 0ULL &&
	    (!fw_ready || amss_dma_ok);
	if (opt_trace_on) {
		venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, 3u, rep,
		    can_tx ? 1u : 0u, sbl_dma_addr);
	}
	if (opt_bhi_step == 3u || venice_wifi_should_stop(stop_fn)) {
		rep->bhi5_status = (opt_bhi_step == 3u) ? "step3_smmu_stop" : "stopped_s3";
		return;
	}
	if (!can_tx || opt_bhi_notx) {
		if (can_tx && opt_bhi_notx) {
			rep->bhi5_mode = "smmu_only";
			rep->bhi5_status = "smmu_ready_notx";
		} else {
			rep->bhi5_mode = "prep_only";
			if (pa_not_32bit) {
				rep->bhi5_status = "pa_gt_4g";
			} else if (!rep->smmu_hv_grant && !opt_bhi_force) {
				rep->bhi5_status = "smmu_blocked";
			} else if (rep->bdf_write_mode && !rep->bdf_sid_ok && !opt_bhi_force) {
				rep->bhi5_status = "bdf_sid_blocked";
			} else if (!fw_ready && !sbl_only) {
				rep->bhi5_status = "fw_prep_ok";
			} else if (rep->bhi_pre_exec != VENICE_BHI_EXECENV_PBL) {
				rep->bhi5_status = "not_pbl";
			} else if (sbl_dma_addr == 0ULL || vec_dma_addr == 0ULL || (fw_ready && !amss_dma_ok)) {
				rep->bhi5_status = "pa_noncontig";
			} else {
				rep->bhi5_status = "gate_skip";
			}
		}
		rep->bhi_post_exec = rd(bhi_va + VENICE_BHI_EXECENV);
		rep->bhi_post_st = rd(bhi_va + VENICE_BHI_STATUS);
		rep->bhi_post_err = rd(bhi_va + VENICE_BHI_ERRCODE);
		rep->bhi_dbg1 = rd(bhi_va + VENICE_BHI_ERRDBG1);
		rep->bhi_dbg2 = rd(bhi_va + VENICE_BHI_ERRDBG2);
		rep->bhi_dbg3 = rd(bhi_va + VENICE_BHI_ERRDBG3);
		rep->bhie_post_txsts = rd(bhie_va + VENICE_BHIE_TXVECSTATUS);
		rep->mhi_post_st = rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
		venice_wifi_capture_smmu_faults(saved->smmu_va, saved->smmu_cb_va, rep);
		return;
	}

	/* 6. Snapshot & prepare BHI (and BHIE only for fw_ready FBC) transfer registers */
	{
		struct venice_wifi_mmio_trace_ctx bhi_wr_ctx = {
			.trace_acc   = (ops != NULL) ? ops->trace_mmio_acc : NULL,
			.wait_ms     = (ops != NULL) ? ops->bhi_wr_ms : 0u,
			.trace_reads = false,
		};
		struct venice_wifi_mmio_trace_ctx post_s4b_ctx = {
			.trace_acc   = (ops != NULL) ? ops->trace_mmio_acc : NULL,
			.wait_ms     = (ops != NULL) ? ops->bhi_wr_ms : 0u,
			.trace_reads = opt_trace_on,
		};
		uint32_t bhi_off_base = (uint32_t)rep->mhi_bhioff;
		uint32_t bhie_off_base = (uint32_t)rep->mhi_bhieoff;
		uint32_t bhi_sbl_sz = (fw_ready || opt_sbl_pad) ? VENICE_WCN_SBL_SIZE :
		    (sbl_copy_bytes != 0u ? sbl_copy_bytes : VENICE_WCN_SBL_SIZE);
		uint32_t txdb_val = (ops != NULL && ops->bhi_txdb_val != 0u && ops->bhi_txdb_val <= 0x3fffffffu)
		    ? ops->bhi_txdb_val : 1u;

		saved->orig_bhi_intvec = rd(bhi_va + VENICE_BHI_INTVEC);
		saved->orig_bhi_img_lo = rd(bhi_va + VENICE_BHI_IMGADDR_LOW);
		saved->orig_bhi_img_hi = rd(bhi_va + VENICE_BHI_IMGADDR_HIGH);
		saved->orig_bhi_imgsz = rd(bhi_va + VENICE_BHI_IMGSIZE);
		saved->orig_bhi_status = rd(bhi_va + VENICE_BHI_STATUS);
		if (fw_ready) {
			saved->orig_bhie_tx_lo = rd(bhie_va + VENICE_BHIE_TXVECADDR_LOW);
			saved->orig_bhie_tx_hi = rd(bhie_va + VENICE_BHIE_TXVECADDR_HIGH);
			saved->orig_bhie_tx_sz = rd(bhie_va + VENICE_BHIE_TXVECSIZE);
			for (unsigned i = 0u; i < VENICE_BHIE_RXVEC_REGS; i++) {
				saved->orig_bhie_rx[i] = rd(bhie_va + VENICE_BHIE_RXVECADDR_LOW + i * 4u);
				venice_wifi_traced_wr32(&bhi_wr_ctx, bhie_va + VENICE_BHIE_RXVECADDR_LOW + i * 4u,
				    "bhie_rxvec", bhie_off_base + VENICE_BHIE_RXVECADDR_LOW + i * 4u, 0u);
			}
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhie_va + VENICE_BHIE_TXVECADDR_HIGH,
			    "bhie_txvec_hi", bhie_off_base + VENICE_BHIE_TXVECADDR_HIGH,
			    (uint32_t)(vec_dma_addr >> 32));
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhie_va + VENICE_BHIE_TXVECADDR_LOW,
			    "bhie_txvec_lo", bhie_off_base + VENICE_BHIE_TXVECADDR_LOW, (uint32_t)vec_dma_addr);
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhie_va + VENICE_BHIE_TXVECSIZE,
			    "bhie_txvec_sz", bhie_off_base + VENICE_BHIE_TXVECSIZE, rep->bhie_txvec_sz);
			saved->bhie_regs_modified = true;
		}
		venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_INTVEC,
		    "bhi_intvec", bhi_off_base + VENICE_BHI_INTVEC, 0u);
		venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGADDR_HIGH,
		    "bhi_imgaddr_hi", bhi_off_base + VENICE_BHI_IMGADDR_HIGH, (uint32_t)(sbl_dma_addr >> 32));
		venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGADDR_LOW,
		    "bhi_imgaddr_lo", bhi_off_base + VENICE_BHI_IMGADDR_LOW, (uint32_t)sbl_dma_addr);
		venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGSIZE,
		    "bhi_imgsize", bhi_off_base + VENICE_BHI_IMGSIZE, bhi_sbl_sz);
		saved->bhi_regs_modified = true;
		if (opt_trace_on) {
			venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, 4u, rep,
			    bhi_sbl_sz, sbl_dma_addr);
		}
		if (opt_bhi_step == 4u || venice_wifi_should_stop(stop_fn)) {
			rep->bhi5_mode = "prep_step4";
			rep->bhi5_status = (opt_bhi_step == 4u) ? "step4_prep_stop" : "stopped_s4";
			goto capture_post;
		}

		/* Ensure RC & EP PCI_COMMAND, clear RC BAR0/1 + msm_pcie_config_controller (0x3c/0x78) + NoSnoop, EP D0 */
		if (saved->dbi_va != 0) {
			uint32_t rc_cmd_now = rd(saved->dbi_va + VENICE_DBI_COMMAND);
			uint32_t rc_bar0 = rd(saved->dbi_va + VENICE_DBI_BAR0);
			uint32_t rc_bar1 = rd(saved->dbi_va + VENICE_DBI_BAR1);
			uint32_t rc_bctl = rd(saved->dbi_va + VENICE_DBI_BRIDGE_CTRL);
			uint32_t rc_devctl = rd(saved->dbi_va + VENICE_DBI_DEV_CTRL_STATUS);
			uint32_t rc_devctl_new;

			saved->orig_rc_bar0 = rc_bar0;
			saved->orig_rc_bar1 = rc_bar1;
			saved->orig_rc_bctl = rc_bctl;
			saved->orig_rc_devctl = rc_devctl;
			saved->rc_bctl_saved = true;

			if (rc_bar0 != 0u) {
				venice_wifi_traced_wr32(&bhi_wr_ctx, saved->dbi_va + VENICE_DBI_BAR0,
				    "rc_bar0", VENICE_DBI_BAR0, 0u);
			}
			if (rc_bar1 != 0u) {
				venice_wifi_traced_wr32(&bhi_wr_ctx, saved->dbi_va + VENICE_DBI_BAR1,
				    "rc_bar1", VENICE_DBI_BAR1, 0u);
			}
			if ((rc_bctl & 0x30000u) != 0x30000u) {
				venice_wifi_traced_wr32(&bhi_wr_ctx, saved->dbi_va + VENICE_DBI_BRIDGE_CTRL,
				    "rc_bctl", VENICE_DBI_BRIDGE_CTRL, rc_bctl | 0x30000u);
			}
			rc_devctl_new = rc_devctl | 0x0fu;
			if (!opt_keep_nosnoop) {
				rc_devctl_new &= ~VENICE_PCI_EXP_DEVCTL_NOSNOOP;
			}
			if (rc_devctl_new != rc_devctl) {
				venice_wifi_traced_wr32(&bhi_wr_ctx, saved->dbi_va + VENICE_DBI_DEV_CTRL_STATUS,
				    "rc_devctl", VENICE_DBI_DEV_CTRL_STATUS, rc_devctl_new);
			}
			if ((rc_cmd_now & (VENICE_PCI_CMD_MEMORY | VENICE_PCI_CMD_MASTER)) !=
			    (VENICE_PCI_CMD_MEMORY | VENICE_PCI_CMD_MASTER)) {
				venice_wifi_traced_wr32(&bhi_wr_ctx, saved->dbi_va + VENICE_DBI_COMMAND,
				    "rc_cmd", VENICE_DBI_COMMAND,
				    rc_cmd_now | VENICE_PCI_CMD_MEMORY | VENICE_PCI_CMD_MASTER);
				(void)rd(saved->dbi_va + VENICE_DBI_COMMAND);
			}
			rep->s4a_rc_cmd = rd(saved->dbi_va + VENICE_DBI_COMMAND);
			rep->s4a_rc_devctl = rd(saved->dbi_va + VENICE_DBI_DEV_CTRL_STATUS);
			rep->s4a_rc_bar0 = rd(saved->dbi_va + VENICE_DBI_BAR0);
			rep->s4a_rc_bar1 = rd(saved->dbi_va + VENICE_DBI_BAR1);
			rep->s4a_rc_bctl = rd(saved->dbi_va + VENICE_DBI_BRIDGE_CTRL);
		}
		if (saved->cfg0_va != 0) {
			uint32_t ep_cmd_now = rd(saved->cfg0_va + VENICE_PCI_COMMAND);
			uint32_t pm_off = venice_wifi_find_ep_cap_off(saved->cfg0_va, VENICE_PCI_CAP_ID_PM);
			uint32_t pcie_off = venice_wifi_find_ep_cap_off(saved->cfg0_va, VENICE_PCI_CAP_ID_PCIE);

			if ((ep_cmd_now & (VENICE_PCI_CMD_MEMORY | VENICE_PCI_CMD_MASTER)) !=
			    (VENICE_PCI_CMD_MEMORY | VENICE_PCI_CMD_MASTER)) {
				venice_wifi_traced_wr32(&bhi_wr_ctx, saved->cfg0_va + VENICE_PCI_COMMAND,
				    "ep_cmd", VENICE_PCI_COMMAND,
				    ep_cmd_now | VENICE_PCI_CMD_MEMORY | VENICE_PCI_CMD_MASTER);
				(void)rd(saved->cfg0_va + VENICE_PCI_COMMAND);
			}
			if (pcie_off != 0u) {
				uint32_t ep_devctl = rd(saved->cfg0_va + pcie_off + 0x08u);

				saved->ep_pcie_cap_off = pcie_off;
				saved->orig_ep_devctl = ep_devctl;
				saved->ep_devctl_saved = true;
				if (!opt_keep_nosnoop && ep_devctl != 0xffffffffu &&
				    (ep_devctl & VENICE_PCI_EXP_DEVCTL_NOSNOOP) != 0u) {
					venice_wifi_traced_wr32(&bhi_wr_ctx, saved->cfg0_va + pcie_off + 0x08u,
					    "ep_devctl", pcie_off + 0x08u,
					    ep_devctl & ~VENICE_PCI_EXP_DEVCTL_NOSNOOP);
					(void)rd(saved->cfg0_va + pcie_off + 0x08u);
				}
			}
			if (pm_off != 0u) {
				uint32_t pmcsr = rd(saved->cfg0_va + pm_off + 0x04u);

				if (pmcsr != 0xffffffffu && (pmcsr & 3u) != 0u) {
					venice_wifi_traced_wr32(&bhi_wr_ctx, saved->cfg0_va + pm_off + 0x04u,
					    "ep_pmcsr", pm_off + 0x04u, pmcsr & ~3u);
					venice_wifi_wait_us(10000u, true);
					pmcsr = rd(saved->cfg0_va + pm_off + 0x04u);
				}
				rep->s4a_ep_pmcsr = pmcsr;
			}
			rep->s4a_ep_cmd = rd(saved->cfg0_va + VENICE_PCI_COMMAND);
			rep->s4a_ep_devctl = venice_wifi_find_ep_pcie_devctl(saved->cfg0_va);
		}
		if (saved->parf_va != 0) {
			rep->s4a_parf_sys = rd(saved->parf_va + VENICE_PARF_SYS_CTRL);
		}
		{
			uint64_t msi_dma_addr = (vec_dma_addr != 0ULL) ? (vec_dma_addr + 0x3000ULL) : 0ULL;
			void *msi_scratch_va = (saved->vec_page != NULL && saved->vec_page_sz >= 0x4000u)
			    ? (void *)((uint8_t *)saved->vec_page + 0x3000u) : NULL;

			venice_wifi_save_and_apply_iatu_in(&bhi_wr_ctx, saved, rep,
			    (ops != NULL) ? ops->iatu_in_mode : 0u);
			venice_wifi_probe_and_apply_msi_parf_wlaon(&bhi_wr_ctx, saved, rep, ops,
			    msi_dma_addr, msi_scratch_va);
		}
		rep->s4a_bhi_exec = rd(bhi_va + VENICE_BHI_EXECENV);
		rep->s4a_bhi_st = rd(bhi_va + VENICE_BHI_STATUS);
		rep->s4a_low_pa_ok = (sbl_dma_addr != 0ULL) &&
		    (!smmu_dma_bypass || opt_bhi_force ||
		     sbl_dma_addr + (uint64_t)bhi_sbl_sz <= VENICE_WIFI_LOW_PA_LIMIT);
		if (saved->smmu_va != 0) {
			uint32_t smmu_pg = saved->smmu_pages_bytes != 0u ? saved->smmu_pages_bytes : 4096u;
			uint32_t slot = saved->smmu_active ? saved->smmu_match : rep->smmu_match;
			uint32_t tcb = saved->smmu_active ? saved->smmu_cb : rep->smmu_cb;
			vm_offset_t tcb_va = (saved->smmu_cb_va != 0) ? saved->smmu_cb_va :
			    ((tcb == VENICE_WIFI_REUSE_BYPASS_CB && cb5_va != 0) ? cb5_va :
			     venice_wifi_map_cb(saved->smmu_va, smmu_pa, pages, smmu_pg, tcb, smmu_full_map));

			if (slot < num_smrg) {
				rep->s4a_smr = venice_wifi_smmu_rd(saved->smmu_va + (uint32_t)SMMU_SMR(slot));
				rep->s4a_s2cr = venice_wifi_smmu_rd(saved->smmu_va + (uint32_t)SMMU_S2CR(slot));
			}
			if (tcb < scan_max) {
				rep->s4a_cb_cbar = venice_wifi_smmu_rd(saved->smmu_va + smmu_pg + (uint32_t)SMMU_CBAR(tcb));
				rep->s4a_cb_cba2r = venice_wifi_smmu_rd(saved->smmu_va + smmu_pg + (uint32_t)SMMU_CBA2R(tcb));
			}
			if (tcb_va != 0) {
				rep->s4a_cb_sctlr = venice_wifi_smmu_rd(tcb_va + SMMU_CB_SCTLR);
				rep->s4a_cb_actlr = venice_wifi_smmu_rd(tcb_va + SMMU_CB_ACTLR);
				rep->s4a_cb_fsr = venice_wifi_smmu_rd(tcb_va + SMMU_CB_FSR);
			}
		}
		if (eff_smmu_mode == 1u) {
			for (unsigned p = 0u; p < saved->pt_page_cnt; p++) {
				if (saved->pt_pages[p] != NULL && saved->pt_sizes[p] != 0u) {
					hakios_cache_flush((uintptr_t)saved->pt_pages[p],
					    (uintptr_t)saved->pt_pages[p] + saved->pt_sizes[p]);
				}
			}
		}
		if (saved->sbl_buf != NULL && saved->sbl_buf_sz != 0u) {
			hakios_cache_flush((uintptr_t)saved->sbl_buf, (uintptr_t)saved->sbl_buf + saved->sbl_buf_sz);
		}
		if (saved->vec_page != NULL && saved->vec_page_sz != 0u) {
			hakios_cache_flush((uintptr_t)saved->vec_page,
			    (uintptr_t)saved->vec_page + saved->vec_page_sz);
		}
		hakios_barrier();
		rep->s4a_low_wimg = (ops != NULL) ? ops->low_wimg_mode : 0u;
		rep->s4a_pt_ok = venice_wifi_verify_s1_sbl_buf(saved, ops, eff_smmu_mode, sbl_dma_addr,
		    bhi_sbl_sz, pte_attr, &rep->s4a_pt_pa, &rep->s4a_pt_pte, rep->s4a_sbl_w);
		if (opt_trace_on) {
			venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, VENICE_WIFI_STEP_S4A, rep,
			    bhi_sbl_sz, sbl_dma_addr);
		}
		if (opt_wcn_pre) {
			venice_wifi_capture_wcn_pre_dbg(&bhi_wr_ctx, saved, rep);
			if (opt_trace_on && rep->s4p_wcn_dbg_ran) {
				venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn,
				    VENICE_WIFI_STEP_S4P, rep, 0u, 0ULL);
			}
		}
		if (opt_bhi_step == VENICE_WIFI_STEP_S4A || venice_wifi_should_stop(stop_fn)) {
			rep->bhi5_mode = "prep_step4a";
			rep->bhi5_status = (opt_bhi_step == VENICE_WIFI_STEP_S4A) ? "step4a_stop" : "stopped_s4a";
			goto capture_post;
		}

		/* 7. Safe bounded SBL BHI upload + S4b pre-doorbell / S4c post-doorbell checkpoints */
		if (saved->sbl_buf != NULL && saved->sbl_buf_sz != 0u) {
			hakios_cache_flush((uintptr_t)saved->sbl_buf, (uintptr_t)saved->sbl_buf + saved->sbl_buf_sz);
		}
		if (ops != NULL && ops->mhi_reset_mode == 1u && saved->mhi_bar_va != 0) {
			uint32_t mctrl = rd(saved->mhi_bar_va + VENICE_MHI_CTRL);

			venice_wifi_traced_wr32(&bhi_wr_ctx, saved->mhi_bar_va + VENICE_MHI_CTRL,
			    "mhi_ctrl_rst", VENICE_MHI_CTRL, mctrl | VENICE_MHI_CTRL_RESET_BIT);
			(void)venice_wifi_poll_mask(saved->mhi_bar_va + VENICE_MHI_CTRL,
			    VENICE_MHI_CTRL_RESET_BIT, 0u, 25000u);
			(void)rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
		}
		if (ops != NULL && ops->bhi_order_mode == 2u && bhie_va != 0) {
			for (unsigned r = 0u; r < 6u; r++) {
				venice_wifi_traced_wr32(&bhi_wr_ctx, bhie_va + VENICE_BHIE_RXVECADDR_LOW + r * 4u,
				    "bhie_rx_clr", bhie_off_base + VENICE_BHIE_RXVECADDR_LOW + r * 4u, 0u);
			}
		}
		if (ops != NULL && (ops->has_bhi_intvec || ops->bhi_order_mode == 2u)) {
			uint32_t ivec = ops->has_bhi_intvec ? ops->bhi_intvec : 0u;

			venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_INTVEC,
			    "bhi_intvec", bhi_off_base + VENICE_BHI_INTVEC, ivec);
		}
		rep->bhi5_mode = fw_ready ? "fbc_tx" : "sbl_tx";
		venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_STATUS,
		    "bhi_status", bhi_off_base + VENICE_BHI_STATUS, 0u);
		if (ops != NULL && ops->bhi_order_mode == 1u) {
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGSIZE,
			    "bhi_imgsize", bhi_off_base + VENICE_BHI_IMGSIZE, bhi_sbl_sz);
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGADDR_LOW,
			    "bhi_imgaddr_lo", bhi_off_base + VENICE_BHI_IMGADDR_LOW, (uint32_t)sbl_dma_addr);
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGADDR_HIGH,
			    "bhi_imgaddr_hi", bhi_off_base + VENICE_BHI_IMGADDR_HIGH, (uint32_t)(sbl_dma_addr >> 32));
		} else {
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGADDR_HIGH,
			    "bhi_imgaddr_hi", bhi_off_base + VENICE_BHI_IMGADDR_HIGH, (uint32_t)(sbl_dma_addr >> 32));
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGADDR_LOW,
			    "bhi_imgaddr_lo", bhi_off_base + VENICE_BHI_IMGADDR_LOW, (uint32_t)sbl_dma_addr);
			venice_wifi_traced_wr32(&bhi_wr_ctx, bhi_va + VENICE_BHI_IMGSIZE,
			    "bhi_imgsize", bhi_off_base + VENICE_BHI_IMGSIZE, bhi_sbl_sz);
		}
		hakios_barrier();
		rep->s4b_bhi_st = rd(bhi_va + VENICE_BHI_STATUS);
		rep->s4b_bhi_exec = rd(bhi_va + VENICE_BHI_EXECENV);
		rep->s4b_img_sz = rd(bhi_va + VENICE_BHI_IMGSIZE);
		rep->s4b_img_addr = ((uint64_t)rd(bhi_va + VENICE_BHI_IMGADDR_HIGH) << 32) |
		    (uint64_t)rd(bhi_va + VENICE_BHI_IMGADDR_LOW);
		if (opt_trace_on) {
			venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, VENICE_WIFI_STEP_S4B, rep,
			    rep->s4b_img_sz, rep->s4b_img_addr);
		}
		if (opt_bhi_step == VENICE_WIFI_STEP_S4B || venice_wifi_should_stop(stop_fn)) {
			rep->bhi5_mode = "prep_step4b";
			rep->bhi5_status = (opt_bhi_step == VENICE_WIFI_STEP_S4B) ? "step4b_stop" : "stopped_s4b";
			goto capture_post;
		}
		saved->bhi_tx_done = true;
		saved->bhi_cold_keep_wlan_en = true;
		venice_wifi_traced_wr32(&post_s4b_ctx, bhi_va + VENICE_BHI_IMGTXDB,
		    "bhi_imgtxdb", bhi_off_base + VENICE_BHI_IMGTXDB, txdb_val);
		{
			bool link_alive_post_db = true;

			/* Read apps_smmu global/CB fault status FIRST before touching PARF/DBI/BAR0 */
			if (saved->smmu_va != 0) {
				vm_offset_t post_cb_va = (saved->smmu_cb_va != 0) ? saved->smmu_cb_va :
				    (rep->smmu_cb == VENICE_WIFI_REUSE_BYPASS_CB ? cb5_va : 0);
				uint32_t post_smmu_pg = saved->smmu_pages_bytes != 0u ? saved->smmu_pages_bytes : 4096u;
				uint32_t post_cb = saved->smmu_active ? saved->smmu_cb : rep->smmu_cb;

				rep->s4c_sgfsr = venice_wifi_traced_rd32(&post_s4b_ctx,
				    saved->smmu_va + SMMU_SGFSR, "smmu_sgfsr", SMMU_SGFSR);
				rep->s4c_sgfsynr0 = venice_wifi_traced_rd32(&post_s4b_ctx,
				    saved->smmu_va + VENICE_SMMU_SGFSYNR0, "smmu_sgfsynr0", VENICE_SMMU_SGFSYNR0);
				rep->s4c_sgfsynr1 = venice_wifi_traced_rd32(&post_s4b_ctx,
				    saved->smmu_va + SMMU_SGFSYNR1, "smmu_sgfsynr1", SMMU_SGFSYNR1);
				if (rep->s4c_sgfsr != 0u) {
					uint32_t flo = venice_wifi_traced_rd32(&post_s4b_ctx,
					    saved->smmu_va + VENICE_SMMU_SGFAR, "smmu_sgfar_lo", VENICE_SMMU_SGFAR);
					uint32_t fhi = venice_wifi_traced_rd32(&post_s4b_ctx,
					    saved->smmu_va + VENICE_SMMU_SGFAR + 4u,
					    "smmu_sgfar_hi", VENICE_SMMU_SGFAR + 4u);
					rep->s4c_sgfar = (uint64_t)flo | ((uint64_t)fhi << 32);
				}
				if (post_cb_va != 0) {
					uint32_t cboff = (pages + post_cb) * post_smmu_pg;

					rep->s4c_cb_fsr = venice_wifi_traced_rd32(&post_s4b_ctx,
					    post_cb_va + SMMU_CB_FSR, "smmu_cb_fsr", cboff + SMMU_CB_FSR);
					rep->s4c_cb_fsynr0 = venice_wifi_traced_rd32(&post_s4b_ctx,
					    post_cb_va + SMMU_CB_FSYNR0, "smmu_cb_fsynr0", cboff + SMMU_CB_FSYNR0);
					if ((rep->s4c_cb_fsr & ~0x400u) != 0u) {
						uint32_t cflo = venice_wifi_traced_rd32(&post_s4b_ctx,
						    post_cb_va + SMMU_CB_FAR, "smmu_cb_far_lo", cboff + SMMU_CB_FAR);
						uint32_t cfhi = venice_wifi_traced_rd32(&post_s4b_ctx,
						    post_cb_va + SMMU_CB_FAR + 4u,
						    "smmu_cb_far_hi", cboff + SMMU_CB_FAR + 4u);
						rep->s4c_cb_far = (uint64_t)cflo | ((uint64_t)cfhi << 32);
					}
				}
			}
			if (saved->parf_va != 0) {
				rep->s4c_parf_ltssm = venice_wifi_traced_rd32(&post_s4b_ctx,
				    saved->parf_va + VENICE_PARF_LTSSM, "parf_ltssm", VENICE_PARF_LTSSM);
			}
			if (saved->dbi_va != 0) {
				rep->s4c_elbi_stts = venice_wifi_traced_rd32(&post_s4b_ctx,
				    saved->dbi_va + VENICE_ELBI_SYS_STTS, "elbi_stts", VENICE_ELBI_SYS_STTS);
				link_alive_post_db = (rep->s4c_elbi_stts != 0xffffffffu) &&
				    ((rep->s4c_elbi_stts & VENICE_ELBI_XMLH_LINK_UP) != 0u);
			}
			if (link_alive_post_db) {
				rep->s4c_txdb_rd = venice_wifi_traced_rd32(&post_s4b_ctx,
				    bhi_va + VENICE_BHI_IMGTXDB, "bhi_imgtxdb_rd", bhi_off_base + VENICE_BHI_IMGTXDB);
				rep->s4c_bhi_exec = venice_wifi_traced_rd32(&post_s4b_ctx,
				    bhi_va + VENICE_BHI_EXECENV, "bhi_execenv", bhi_off_base + VENICE_BHI_EXECENV);
				rep->s4c_bhi_st = venice_wifi_traced_rd32(&post_s4b_ctx,
				    bhi_va + VENICE_BHI_STATUS, "bhi_status", bhi_off_base + VENICE_BHI_STATUS);
				rep->s4c_bhi_err = venice_wifi_traced_rd32(&post_s4b_ctx,
				    bhi_va + VENICE_BHI_ERRCODE, "bhi_errcode", bhi_off_base + VENICE_BHI_ERRCODE);
				rep->s4c_bhi_dbg1 = venice_wifi_traced_rd32(&post_s4b_ctx,
				    bhi_va + VENICE_BHI_ERRDBG1, "bhi_errdbg1", bhi_off_base + VENICE_BHI_ERRDBG1);
				rep->s4c_bhi_dbg2 = venice_wifi_traced_rd32(&post_s4b_ctx,
				    bhi_va + VENICE_BHI_ERRDBG2, "bhi_errdbg2", bhi_off_base + VENICE_BHI_ERRDBG2);
				rep->s4c_bhi_dbg3 = venice_wifi_traced_rd32(&post_s4b_ctx,
				    bhi_va + VENICE_BHI_ERRDBG3, "bhi_errdbg3", bhi_off_base + VENICE_BHI_ERRDBG3);
				rep->bhi_dbg1 = rep->s4c_bhi_dbg1;
				rep->bhi_dbg2 = rep->s4c_bhi_dbg2;
				rep->bhi_dbg3 = rep->s4c_bhi_dbg3;
			}
			if (opt_trace_on) {
				venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, VENICE_WIFI_STEP_S4C, rep,
				    rep->s4c_txdb_rd, (uint64_t)rep->s4c_bhi_st);
			}
			if ((opt_wcn_dbg || opt_bhi_step == VENICE_WIFI_STEP_S4D) && link_alive_post_db &&
			    (opt_wcn_dbg_force || opt_bhi_step == VENICE_WIFI_STEP_S4D ||
			     rep->s4c_bhi_err != 0u ||
			     (rep->s4c_bhi_st & VENICE_BHI_STATUS_MASK) ==
			     (VENICE_BHI_STATUS_ERROR << VENICE_BHI_STATUS_SHIFT))) {
				venice_wifi_capture_wcn_dbg(&post_s4b_ctx, saved, rep);
				venice_wifi_capture_post_pci_sts(&post_s4b_ctx, saved, rep, link_alive_post_db);
				if (opt_trace_on && rep->s4d_wcn_dbg_ran) {
					venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn,
					    VENICE_WIFI_STEP_S4D, rep, 0u, 0ULL);
				}
			}
			if (!link_alive_post_db) {
				rep->bhi5_status = "link_lost_db";
				goto capture_smmu_only;
			}
			if (opt_bhi_step == VENICE_WIFI_STEP_S4C ||
			    opt_bhi_step == VENICE_WIFI_STEP_S4D ||
			    venice_wifi_should_stop(stop_fn)) {
				rep->bhi5_status = (opt_bhi_step == VENICE_WIFI_STEP_S4D)
				    ? "step4d_stop"
				    : ((opt_bhi_step == VENICE_WIFI_STEP_S4C) ? "step4c_stop" : "stopped_s4c");
				goto capture_post;
			}
		}
		{
			uint32_t st_bits = 0u;
			bool sbl_done = false;

			for (unsigned ms = 0u; ms < 500u; ms++) {
				rep->bhi_post_st = (ms == 0u)
				    ? venice_wifi_traced_rd32(&post_s4b_ctx, bhi_va + VENICE_BHI_STATUS,
				        "bhi_poll_st", bhi_off_base + VENICE_BHI_STATUS)
				    : rd(bhi_va + VENICE_BHI_STATUS);
				st_bits = (rep->bhi_post_st & VENICE_BHI_STATUS_MASK) >> VENICE_BHI_STATUS_SHIFT;
				if (ms == 0u && st_bits == VENICE_BHI_STATUS_ERROR) {
					venice_wifi_wait_us(20000u, true);
					if (saved->dbi_va != 0) {
						uint32_t stts_now = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
						if (stts_now == 0xffffffffu || (stts_now & VENICE_ELBI_XMLH_LINK_UP) == 0u) {
							rep->bhi5_status = "link_lost_db";
							goto capture_smmu_only;
						}
					}
					rep->bhi_post_st = rd(bhi_va + VENICE_BHI_STATUS);
					st_bits = (rep->bhi_post_st & VENICE_BHI_STATUS_MASK) >>
					    VENICE_BHI_STATUS_SHIFT;
				}
				if (st_bits == VENICE_BHI_STATUS_SUCCESS || st_bits == VENICE_BHI_STATUS_ERROR) {
					rep->sbl_tx_ms = ms;
					sbl_done = true;
					break;
				}
				venice_wifi_wait_us(1000u, true);
			}
			if (!sbl_done || st_bits != VENICE_BHI_STATUS_SUCCESS) {
				if (opt_wcn_dbg && !rep->s4d_wcn_dbg_ran) {
					bool lnk_up = true;
					if (saved->dbi_va != 0) {
						uint32_t stts_now = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
						lnk_up = (stts_now != 0xffffffffu) &&
						    ((stts_now & VENICE_ELBI_XMLH_LINK_UP) != 0u);
					}
					if (lnk_up) {
						venice_wifi_capture_wcn_dbg(&post_s4b_ctx, saved, rep);
						venice_wifi_capture_post_pci_sts(&post_s4b_ctx, saved, rep, lnk_up);
						if (opt_trace_on && rep->s4d_wcn_dbg_ran) {
							venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn,
							    VENICE_WIFI_STEP_S4D, rep, 0u, 0ULL);
						}
					}
				}
				rep->bhi5_status = sbl_done ? "sbl_err" : "sbl_timeout";
				goto capture_post;
			}
		}

		for (unsigned ms = 0u; ms < 250u; ms++) {
			rep->bhi_post_exec = (ms == 0u)
			    ? venice_wifi_traced_rd32(&post_s4b_ctx, bhi_va + VENICE_BHI_EXECENV,
			        "bhi_poll_exec", bhi_off_base + VENICE_BHI_EXECENV)
			    : rd(bhi_va + VENICE_BHI_EXECENV);
			if (rep->bhi_post_exec == VENICE_BHI_EXECENV_SBL) {
				break;
			}
			venice_wifi_wait_us(1000u, true);
		}
		if (rep->bhi_post_exec != VENICE_BHI_EXECENV_SBL) {
			rep->bhi5_status = "sbl_no_exec";
			goto capture_post;
		}
		if (start_mhi) {
			rep->mhi_msivec_used = mhi_msivec;
			rep->mhi_pre_amss_used = mhi_pre_amss ? 1u : 0u;
		}
		rep->bhi5_status = "sbl_ok";
		if (!fw_ready) {
			goto capture_post;
		}

		{
			uint32_t ctrl = rd(saved->mhi_bar_va + VENICE_MHI_CTRL);

			if ((ctrl & VENICE_MHI_CTRL_RESET_BIT) != 0u) {
				venice_wifi_traced_wr32(&bhi_wr_ctx, saved->mhi_bar_va + VENICE_MHI_CTRL,
				    "mhi_ctrl_clr", VENICE_MHI_CTRL, ctrl & ~VENICE_MHI_CTRL_RESET_BIT);
				(void)rd(saved->mhi_bar_va + VENICE_MHI_CTRL);
			}
		}
		rep->s5_mhi_st_pre = rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
		if (mhi_pre_amss && mhi_dma_addr != 0ULL) {
			venice_wifi_mhi_enter_m0(saved, rep, ops, mhi_dma_addr, mhi_msivec);
			if (opt_trace_on) {
				venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, VENICE_WIFI_STEP_S5A,
				    rep, rep->mhi6_m0_ok ? 1u : 0u, (uint64_t)rep->mhi6_post_st);
			}
			if (!rep->mhi6_m0_ok) {
				mhi_s5a_failed = true;
				if (saved->ipcr_bar_lost) {
					goto capture_smmu_only;
				}
				goto capture_post;
			}
		}
		if (saved->amss_buf != NULL && saved->amss_buf_sz != 0u) {
			hakios_cache_flush((uintptr_t)saved->amss_buf, (uintptr_t)saved->amss_buf + saved->amss_buf_sz);
		}
		if (saved->vec_page != NULL && saved->vec_page_sz != 0u) {
			hakios_cache_flush((uintptr_t)saved->vec_page, (uintptr_t)saved->vec_page + saved->vec_page_sz);
		}
		hakios_barrier();
		venice_wifi_traced_wr32(&bhi_wr_ctx, bhie_va + VENICE_BHIE_TXVECADDR_HIGH,
		    "bhie_txvec_hi", bhie_off_base + VENICE_BHIE_TXVECADDR_HIGH, (uint32_t)(vec_dma_addr >> 32));
		venice_wifi_traced_wr32(&bhi_wr_ctx, bhie_va + VENICE_BHIE_TXVECADDR_LOW,
		    "bhie_txvec_lo", bhie_off_base + VENICE_BHIE_TXVECADDR_LOW, (uint32_t)vec_dma_addr);
		venice_wifi_traced_wr32(&bhi_wr_ctx, bhie_va + VENICE_BHIE_TXVECSIZE,
		    "bhie_txvec_sz", bhie_off_base + VENICE_BHIE_TXVECSIZE, rep->bhie_txvec_sz);
		venice_wifi_traced_wr32(&post_s4b_ctx, bhie_va + VENICE_BHIE_TXVECDB,
		    "bhie_txvecdb", bhie_off_base + VENICE_BHIE_TXVECDB, start_mhi ? amss_txdb : 1u);
		{
			uint32_t tx_bits = 0u;
			bool amss_done = false;

			for (unsigned ms = 0u; ms < 2500u; ms++) {
				if ((ms % 50u) == 0u && venice_wifi_should_stop(stop_fn)) {
					break;
				}
				rep->bhie_post_txsts = (ms == 0u)
				    ? venice_wifi_traced_rd32(&post_s4b_ctx, bhie_va + VENICE_BHIE_TXVECSTATUS,
				        "bhie_poll_txsts", bhie_off_base + VENICE_BHIE_TXVECSTATUS)
				    : rd(bhie_va + VENICE_BHIE_TXVECSTATUS);
				tx_bits = (rep->bhie_post_txsts & VENICE_BHIE_TXVEC_STATUS_MASK) >>
				    VENICE_BHIE_TXVEC_STATUS_SHIFT;
				if (tx_bits == VENICE_BHIE_TXVEC_COMPLETE || tx_bits == VENICE_BHIE_TXVEC_ERROR) {
					rep->amss_tx_ms = ms;
					amss_done = true;
					break;
				}
				venice_wifi_wait_us(1000u, true);
			}
			if (!amss_done || tx_bits != VENICE_BHIE_TXVEC_COMPLETE) {
				rep->bhi5_status = amss_done ? "amss_err" : "amss_timeout";
				if (opt_trace_on) {
					venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, VENICE_WIFI_STEP_S5B,
					    rep, rep->bhie_post_txsts, (uint64_t)rd(bhi_va + VENICE_BHI_EXECENV));
				}
				goto capture_post;
			}
		}
		for (unsigned ms = 0u; ms < 1000u; ms++) {
			if ((ms % 50u) == 0u && venice_wifi_should_stop(stop_fn)) {
				break;
			}
			rep->bhi_post_exec = rd(bhi_va + VENICE_BHI_EXECENV);
			rep->mhi_post_st = rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
			if (rep->bhi_post_exec == VENICE_BHI_EXECENV_AMSS) {
				break;
			}
			venice_wifi_wait_us(1000u, true);
		}
		rep->bhi5_status = (rep->bhi_post_exec == VENICE_BHI_EXECENV_AMSS) ? "amss_ok" : "amss_sent";
		rep->s5_mhi_st_post = rep->mhi_post_st;
		if (opt_trace_on) {
			venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, VENICE_WIFI_STEP_S5B,
			    rep, rep->bhie_post_txsts, (uint64_t)rep->bhi_post_exec);
		}
	}

capture_post:
	if (saved->bhi_tx_done && !rep->s4d_pci_captured) {
		struct venice_wifi_mmio_trace_ctx post_pci_ctx = {
			.trace_acc   = (ops != NULL) ? ops->trace_mmio_acc : NULL,
			.wait_ms     = (ops != NULL) ? ops->bhi_wr_ms : 0u,
			.trace_reads = opt_trace_on,
		};
		bool lnk_post = true;

		if (saved->dbi_va != 0) {
			uint32_t stts_p = rd(saved->dbi_va + VENICE_ELBI_SYS_STTS);
			lnk_post = (stts_p != 0xffffffffu) && ((stts_p & VENICE_ELBI_XMLH_LINK_UP) != 0u);
		}
		venice_wifi_capture_post_pci_sts(&post_pci_ctx, saved, rep, lnk_post);
	} else if (saved->ep_msi_saved && saved->vec_page != NULL && saved->vec_page_sz >= 0x4000u) {
		void *sc = (uint8_t *)saved->vec_page + 0x3000u;

		hakios_cache_flush((uintptr_t)sc, (uintptr_t)sc + 64u);
		hakios_barrier();
		rep->s4d_msi_scratch_val = *(volatile uint32_t *)sc;
	}
	rep->bhi_post_exec = rd(bhi_va + VENICE_BHI_EXECENV);
	rep->bhi_post_st = rd(bhi_va + VENICE_BHI_STATUS);
	rep->bhi_post_err = rd(bhi_va + VENICE_BHI_ERRCODE);
	rep->bhi_dbg1 = rd(bhi_va + VENICE_BHI_ERRDBG1);
	rep->bhi_dbg2 = rd(bhi_va + VENICE_BHI_ERRDBG2);
	rep->bhi_dbg3 = rd(bhi_va + VENICE_BHI_ERRDBG3);
	rep->bhie_post_txsts = rd(bhie_va + VENICE_BHIE_TXVECSTATUS);
	if (start_mhi || fw_ready) {
		rep->bhie_rxvec_st = rd(bhie_va + VENICE_BHIE_RXVECSTATUS);
	}
	rep->mhi_post_st = rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
capture_smmu_only:
	venice_wifi_capture_smmu_faults(saved->smmu_va,
	    saved->smmu_cb_va != 0 ? saved->smmu_cb_va :
	    (rep->smmu_cb == VENICE_WIFI_REUSE_BYPASS_CB ? cb5_va : 0), rep);
	if (start_mhi) {
		if (!fw_ready) {
			rep->bhie6_status = sbl_only ? "no_amss" :
			    (rep->fw_state != NULL ? rep->fw_state : "no_fw");
			rep->mhi6_status = "no_amss";
		} else if (mhi_s5a_failed) {
			rep->bhie6_status = "pre_m0_fail";
		} else if (rep->bhi5_status != NULL && strcmp(rep->bhi5_status, "amss_ok") == 0) {
			rep->bhie6_status = "amss_ok";
			if (mhi_dma_addr != 0ULL) {
				uint32_t cur_mhi_st = rd(saved->mhi_bar_va + VENICE_MHI_STATUS);
				uint32_t cur_state = (cur_mhi_st >> VENICE_MHI_STATUS_MHISTATE_SHIFT) &
				    VENICE_MHI_STATUS_MHISTATE_MASK;

				if (!mhi_pre_amss || !rep->mhi6_m0_ok || cur_state != VENICE_MHI_STATE_M0) {
					rep->mhi6_s5c_enter_m0 = true;
					venice_wifi_mhi_setup(saved, rep, ops, mhi_dma_addr, mhi_msivec);
				} else {
					venice_wifi_mhi_start_ipcr_chans(saved, rep, mhi_dma_addr);
				}
				if (opt_trace_on) {
					venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn,
					    VENICE_WIFI_STEP_S5C, rep, rep->mhi6_ready ? 1u : 0u,
					    (uint64_t)rep->mhi6_post_st);
				}
				if (rep->mhi6_ready && ops != NULL && ops->after_mhi_ready != NULL) {
					bool keep_mhi = (ops->bhi_flags & VENICE_WIFI_OPT_KEEP_MHI) != 0u;

					rep->wlfw_hcap_ext_used = ops->wlfw_hcap_ext;
					rep->wlfw_hcap_feat_used = ops->has_wlfw_feat ? ops->wlfw_feat : 0x5ULL;
					ops->after_mhi_ready(saved, rep, ops, keep_mhi);
					if (opt_trace_on) {
						venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn,
						    VENICE_WIFI_STEP_S7, rep, rep->wlfw_init_done ? 1u : 0u,
						    rep->wlfw_mem_bytes);
					}
				}
			} else {
				rep->mhi6_status = "pa_noncontig";
			}
		} else {
			rep->bhie6_status = (rep->bhi5_status != NULL) ? rep->bhi5_status : "tx_failed";
			rep->mhi6_status = "bhie_failed";
		}
	}
	if (saved->bhi_tx_done && opt_trace_on) {
		venice_wifi_emit_stage(trace_stage, opt_trace_ms, stop_fn, 5u, rep,
		    start_mhi ? 1u : 0u, (uint64_t)rep->mhi_post_st);
	}
}

static void __attribute__((noinline, unused))
venice_wifi_probe_pcie0_link_ex(const struct hakios_board *board, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, unsigned probe_level, const struct venice_wifi_bhi_ops *bhi_ops)
{
	vm_offset_t gcc_va = venice_wifi_map_gcc(board);
	uint64_t tlmm_pa = board != NULL && board->pins.tlmm != 0 ? (uint64_t)board->pins.tlmm : VENICE_WIFI_TLMM_BASE;
	struct venice_wifi_probe_report rc_probe;

	venice_wifi_zero(rep, sizeof(*rep));
	venice_wifi_zero(saved, sizeof(*saved));
	saved->cbc_clock = bhi_ops ? bhi_ops->cbc_clock : NULL;
	if (saved->cbc_clock) saved->cbc_clock->start = now_us();
	venice_wifi_zero(&rc_probe, sizeof(rc_probe));
	rep->ep_status = "not_run";
	if (gcc_va == 0) {
		rep->teardown_status = "gcc_map_fail";
		return;
	}
	rep->gcc_mapped = true;
	saved->power.gcc_va = gcc_va;
	saved->active = true;
	saved->vrm_cfg = bhi_ops != NULL ? bhi_ops->vrm_cfg : 0u;
	saved->p171_flags = bhi_ops != NULL ? venice_p171_sanitize(bhi_ops->p171_flags) : 0u;
	saved->p172_flags = (bhi_ops != NULL && bhi_ops->cbc_wlan_edge) ? venice_p172_sanitize(bhi_ops->p172_flags) : 0u;
	saved->p173_mask = bhi_ops != NULL ? venice_p173_sanitize(bhi_ops->p173_mask) : 0u;
	saved->p173_held = bhi_ops != NULL ? bhi_ops->p173_held : NULL;
	saved->p180_keep_bt = bhi_ops != NULL && bhi_ops->p180_keep_bt;
	saved->p180_rearm_wlen = bhi_ops != NULL && bhi_ops->p180_rearm_wlen;
	saved->p180_pass = bhi_ops != NULL ? bhi_ops->p180_pass : 0u;
	saved->p180_btstep_cb = bhi_ops != NULL ? bhi_ops->p180_btstep_cb : NULL;
	if (venice_p172_trace_on(saved->p172_flags)) {
		venice_p172_trace_init(&rep->p172_trace);
	}
	saved->d01_gpio_in = bhi_ops != NULL && bhi_ops->d01_gpio_in;
	saved->restore_gpio18 = bhi_ops != NULL && bhi_ops->restore_gpio18;
	saved->qmp_audit.enabled = bhi_ops != NULL && bhi_ops->trace_qmp;
	if (bhi_ops && bhi_ops->stock_cx) {
		saved->qmp_audit.stock = true;
		saved->qmp_audit.target = probe_level == 3u;
		saved->qmp_audit.fig_board = bhi_ops->fig != NULL;
		saved->qmp_audit.cancelled = bhi_ops->should_stop;
	}
	saved->disable_parf_b28 = (bhi_ops != NULL && (bhi_ops->bhi_flags & VENICE_WIFI_OPT_NO_PARF_B28) != 0u);
	saved->keep_wlen = (bhi_ops != NULL && (bhi_ops->bhi_flags & VENICE_WIFI_OPT_KEEP_WLEN) != 0u);
	if (probe_level >= 2u && bhi_ops != NULL &&
	    (bhi_ops->bhi_flags & VENICE_WIFI_OPT_TRACE_TD) != 0u &&
	    (bhi_ops->trace_ms != 0u || bhi_ops->bhi_step != 0u)) {
		saved->trace_td_stage = bhi_ops->trace_stage;
		saved->trace_td_stop = bhi_ops->should_stop;
		saved->trace_td_ms = bhi_ops->trace_ms;
	}

	/* 0. Snapshot baseline GCC & TLMM (PERST# gpio102, CLKREQ# gpio103) */
	venice_wifi_read_gcc_snapshot(gcc_va, &rep->pre);
	saved->power.orig_noc_vote0 = rep->pre.noc_vote0;
	saved->power.orig_noc_vote2 = rep->pre.noc_vote2;
	saved->power.orig_vote = rep->pre.vote;
	saved->power.orig_collapse = rep->pre.collapse;
	saved->power.active = true;

	saved->perst_va = venice_wifi_map_16k(tlmm_pa + (uint64_t)VENICE_TLMM_PIN_PERST * 0x1000ULL, NULL);
	saved->clkreq_va = venice_wifi_map_16k(tlmm_pa + (uint64_t)VENICE_TLMM_PIN_CLKREQ * 0x1000ULL, NULL);
	saved->sol_va = venice_wifi_map_16k(tlmm_pa + (uint64_t)VENICE_TLMM_PIN_HOST_SOL * 0x1000ULL, NULL);
	saved->sw_va = venice_wifi_map_16k(tlmm_pa + (uint64_t)VENICE_TLMM_PIN_SW_CTRL * 0x1000ULL, NULL);
	saved->wsw_va = venice_wifi_map_16k(tlmm_pa + (uint64_t)VENICE_TLMM_PIN_WLAN_SW * 0x1000ULL, NULL);
	saved->wake_va = venice_wifi_map_16k(tlmm_pa + (uint64_t)VENICE_TLMM_PIN_WAKE * 0x1000ULL, NULL);
	saved->d0_va = venice_wifi_map_16k(tlmm_pa + (uint64_t)VENICE_TLMM_PIN_SW_D0 * 0x1000ULL, NULL);
	saved->d1_va = venice_wifi_map_16k(tlmm_pa + (uint64_t)VENICE_TLMM_PIN_SW_D1 * 0x1000ULL, NULL);
	if (saved->perst_va != 0) {
		saved->orig_perst_cfg = rd(saved->perst_va);
		saved->orig_perst_io = rd(saved->perst_va + 4u);
		saved->perst_saved = true;
		rep->pre_perst_cfg = saved->orig_perst_cfg;
		rep->pre_perst_in = saved->orig_perst_io & 1u;
	}
	if (saved->clkreq_va != 0) {
		saved->orig_clkreq_cfg = rd(saved->clkreq_va);
		saved->orig_clkreq_io = rd(saved->clkreq_va + 4u);
		saved->clkreq_saved = true;
		rep->pre_clkreq_cfg = saved->orig_clkreq_cfg;
		rep->pre_clkreq_in = saved->orig_clkreq_io & 1u;
	}
	if (saved->sol_va != 0) {
		saved->orig_sol_cfg = rd(saved->sol_va);
		saved->orig_sol_io = rd(saved->sol_va + 4u);
		saved->sol_saved = true;
		rep->pre_sol_cfg = saved->orig_sol_cfg;
		rep->pre_sol_in = saved->orig_sol_io & 1u;
	}
	if (saved->sw_va != 0) {
		rep->pre_sw = rd(saved->sw_va + 4u) & 1u;
	}
	if (saved->wsw_va != 0) {
		rep->pre_wsw = rd(saved->wsw_va + 4u) & 1u;
	}
	if (saved->wake_va != 0) {
		rep->pre_wake = rd(saved->wake_va + 4u) & 1u;
		if (venice_p172_trace_on(saved->p172_flags)) {
			rep->p172_trace.wk_pre = (uint8_t)rep->pre_wake;
		}
	}

	/* 1. Hold PERST# LOW + mux CLKREQ# (pcie0_clk_req_n func 1), then power WCN8841 VRM + rf_clk + sol + wlan_en */
	if (saved->qmp_audit.stock && (!saved->qmp_audit.enabled || !saved->qmp_audit.cancelled ||
	    saved->qmp_audit.cancelled() || !saved->perst_saved || !saved->sol_saved ||
	    saved->orig_perst_cfg != 0x201u || saved->orig_perst_io != 0u ||
	    saved->orig_sol_cfg != 0x801u || saved->orig_sol_io != 0u)) {
		(void)venice_cx_stop(&saved->qmp_audit, "initial_pins");
		saved->active = false;
		saved->power.active = false;
		rep->teardown_status = "not_started";
		return;
	}
	if (saved->perst_saved) {
		saved->perst_keep_bias = venice_perst_keep_board_bias(saved, bhi_ops, rep);
		wr(saved->perst_va, (saved->orig_perst_cfg & ~0x3ffu) | venice_perst_exact_cfg(saved));
		wr(saved->perst_va + 4u, 0u);
		if (saved->cbc_clock) saved->cbc_clock->rst_low = now_us();
	}
	if (saved->clkreq_saved) {
		wr(saved->clkreq_va, (saved->orig_clkreq_cfg & ~0x3ffu) | (1u << 2) | 0x3u);
		rep->step_clkreq_cfg = rd(saved->clkreq_va);
	}
	venice_wifi_d01_apply_gpio_in(saved, rep);
	venice_wifi_vrm_power(board, saved, rep);
	if (saved->cbc_clock && rep->vrm_ok) saved->cbc_clock->voted = now_us();
	uint32_t exp_vrm_mask = ((saved->vrm_cfg & 1u) != 0u ? 0x7eu : 0xfeu) |
	    ((saved->vrm_cfg & 0x20u) != 0u ? 1u : 0u);
	if (saved->qmp_audit.stock && (!rep->vrm_ok || !saved->rf_clk_voted ||
	    saved->vrm_voted_mask != exp_vrm_mask || saved->bcm_voted_mask != 3u ||
	    !venice_cx_perst(saved, false))) {
		(void)venice_cx_stop(&saved->qmp_audit, "initial_resources");
		rep->ep_status = "not_ready";
		goto out_teardown;
	}
	if (bhi_ops && bhi_ops->fig && (!bhi_ops->fig_guard || !bhi_ops->fig_guard(bhi_ops->fig))) {
		rep->ep_status = "fig_guard";
		goto out_teardown;
	}
	venice_wifi_maybe_restore_gpio18(saved, rep);
	venice_wifi_prepare_wlan_en(board, saved, rep, bhi_ops);
	if (saved->qmp_audit.enabled && !saved->qmp_ok) {
		rep->ep_status = "qmp_incomplete";
		goto out_teardown;
	}
	bool wlan_en_active = saved->wlan_en_modified ||
	    (saved->keep_wlen && saved->wlan_en_kept && rep->wlan_en_post == 0x80u && rep->wlan_out == 0x80u);
	if (saved->qmp_audit.stock && (saved->qmp_audit.wlan_error || !wlan_en_active || !rep->wlan_en_ok ||
	    !rep->wlan_en_wr || rep->wlan_en_post != 0x80u || rep->wlan_out != 0x80u ||
	    rep->wlan_mode != 1u || rep->step_sol_io != 1u ||
	    rep->step_sol_cfg != 0x1a00u || !rep->post_sw || !rep->post_wsw ||
	    saved->qmp_audit.cancelled())) {
		rep->ep_status = "wlan_not_ready";
		goto out_teardown;
	}
	if (saved->wake_va != 0) {
		rep->post_wake = rd(saved->wake_va + 4u) & 1u;
	}
	venice_wifi_wait_us(10000u, true);

	/* 3. Enable NOC + both PCIe0 GDSCs, pulse core/PHY BCR resets, enable core/rchng clocks */
	wr(gcc_va + VENICE_GCC_NOC_VOTE0, saved->power.orig_noc_vote0 | VENICE_GCC_NOC_VOTE0_MASK);
	wr(gcc_va + VENICE_GCC_NOC_VOTE2, saved->power.orig_noc_vote2 | VENICE_GCC_NOC_VOTE2_MASK);
	wr(gcc_va + VENICE_GCC_PCIE0_COLLAPSE, saved->power.orig_collapse & ~VENICE_GCC_PCIE0_GDSC_COL_BIT);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_GDSC, VENICE_GCC_GDSC_PWR_ON, VENICE_GCC_GDSC_PWR_ON, 2000u);
	wr(gcc_va + VENICE_GCC_PCIE0_COLLAPSE, rd(gcc_va + VENICE_GCC_PCIE0_COLLAPSE) & ~VENICE_GCC_PCIE0_BOTH_COL_MASK);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PHY_GDSC, VENICE_GCC_GDSC_PWR_ON, VENICE_GCC_GDSC_PWR_ON, 2000u);

	saved->orig_bcr_pcie = rd(gcc_va + VENICE_GCC_PCIE0_BCR);
	saved->orig_bcr_phy = rd(gcc_va + VENICE_GCC_PCIE0_PHY_BCR);
	saved->orig_bcr_ldn = rd(gcc_va + VENICE_GCC_PCIE0_LINK_DOWN_BCR);
	saved->orig_bcr_nocsr = rd(gcc_va + VENICE_GCC_PCIE0_PHY_NOCSR_BCR);
	saved->orig_bcr_pipe = rd(gcc_va + VENICE_GCC_PCIE0_PHY_PIPE_BCR);
	rep->pre_bcr_ldn = saved->orig_bcr_ldn;
	rep->pre_bcr_nocsr = saved->orig_bcr_nocsr;
	rep->pre_bcr_pipe = saved->orig_bcr_pipe;
	saved->bcr_saved = true;

	/* Deassert ancillary PHY NOCSR/link_down/pipe resets if held, and pulse DT core+PHY resets */
	if ((saved->orig_bcr_ldn & 1u) != 0u) {
		wr(gcc_va + VENICE_GCC_PCIE0_LINK_DOWN_BCR, saved->orig_bcr_ldn & ~1u);
	}
	if ((saved->orig_bcr_pipe & 1u) != 0u) {
		wr(gcc_va + VENICE_GCC_PCIE0_PHY_PIPE_BCR, saved->orig_bcr_pipe & ~1u);
	}
	wr(gcc_va + VENICE_GCC_PCIE0_BCR, saved->orig_bcr_pcie | 1u);
	wr(gcc_va + VENICE_GCC_PCIE0_PHY_BCR, saved->orig_bcr_phy | 1u);
	wr(gcc_va + VENICE_GCC_PCIE0_PHY_NOCSR_BCR, saved->orig_bcr_nocsr | 1u);
	venice_wifi_wait_us(1000u, true);
	wr(gcc_va + VENICE_GCC_PCIE0_PHY_NOCSR_BCR, saved->orig_bcr_nocsr & ~1u);
	wr(gcc_va + VENICE_GCC_PCIE0_PHY_BCR, saved->orig_bcr_phy & ~1u);
	wr(gcc_va + VENICE_GCC_PCIE0_BCR, saved->orig_bcr_pcie & ~1u);
	venice_wifi_wait_us(1000u, true);
	rep->bcr_pcie = rd(gcc_va + VENICE_GCC_PCIE0_BCR);
	rep->bcr_phy = rd(gcc_va + VENICE_GCC_PCIE0_PHY_BCR);
	rep->bcr_ldn = rd(gcc_va + VENICE_GCC_PCIE0_LINK_DOWN_BCR);
	rep->bcr_nocsr = rd(gcc_va + VENICE_GCC_PCIE0_PHY_NOCSR_BCR);
	rep->bcr_pipe = rd(gcc_va + VENICE_GCC_PCIE0_PHY_PIPE_BCR);

	/* Ensure aux & phy_aux RCGs run on bi_tcxo (src=0, div=1) and enable tcsr_pcie_0_clkref_en */
	rep->pre_pipe_div = rd(gcc_va + VENICE_GCC_PCIE0_PIPE_DIV_CMD);
	saved->aux_rcg_saved = true;
	venice_wifi_ensure_tcxo_rcg(gcc_va + VENICE_GCC_PCIE0_AUX_CMD, gcc_va + VENICE_GCC_PCIE0_AUX_CFG,
	    &saved->orig_aux_cfg, &rep->step_aux_cfg, &saved->aux_cfg_modified);
	venice_wifi_ensure_tcxo_rcg(gcc_va + VENICE_GCC_PCIE0_PHY_AUX_CMD, gcc_va + VENICE_GCC_PCIE0_PHY_AUX_CFG,
	    &saved->orig_phy_aux_cfg, &rep->step_phy_aux_cfg, &saved->phy_aux_cfg_modified);
	rep->pre_aux_cfg = saved->orig_aux_cfg;
	rep->pre_phy_aux_cfg = saved->orig_phy_aux_cfg;

	saved->tcsr_va = ml_io_map((vm_offset_t)VENICE_TCSRCC_PAGE_BASE, VENICE_TCSRCC_PAGE_SIZE);
	if (saved->tcsr_va != 0) {
		saved->orig_tcsr_clkref = rd(saved->tcsr_va + VENICE_TCSR_PCIE0_CLKREF_OFF);
		saved->tcsr_saved = true;
		rep->tcsr_ok = true;
		rep->pre_tcsr_clkref = saved->orig_tcsr_clkref;
		if ((saved->orig_tcsr_clkref & VENICE_TCSR_CLKREF_EN_BIT) == 0u) {
			wr(saved->tcsr_va + VENICE_TCSR_PCIE0_CLKREF_OFF, saved->orig_tcsr_clkref | VENICE_TCSR_CLKREF_EN_BIT);
			venice_wifi_wait_us(100u, true);
		}
		rep->step_tcsr_clkref = rd(saved->tcsr_va + VENICE_TCSR_PCIE0_CLKREF_OFF);
		if (saved->cbc_rearmed && bhi_ops && bhi_ops->cbc_pre_perst_wait &&
		    (rep->step_tcsr_clkref & VENICE_TCSR_CLKREF_EN_BIT)) rep->cbc_ref_at = now_us();
		if (saved->cbc_clock && (rep->step_tcsr_clkref & VENICE_TCSR_CLKREF_EN_BIT))
			saved->cbc_clock->ref = rep->cbc_ref_at ? rep->cbc_ref_at : now_us();
		if (venice_p172_trace_on(saved->p172_flags)) {
			rep->p172_trace.wk_ref = venice_wifi_p172_read_pin(saved->wake_va);
		}
		rep->post_tcsr_clkref = rep->pre_tcsr_clkref;
	}

	wr(gcc_va + VENICE_GCC_PCIE0_VOTE, saved->power.orig_vote | VENICE_GCC_PCIE0_CORE_VOTE_MASK | (1u << VC_PHY_RCHNG));
	for (unsigned i = 0u; i <= VC_PHY_AUX; i++) {
		(void)venice_wifi_poll_mask(gcc_va + venice_wifi_clk_offs[i], VENICE_GCC_CLK_OFF, 0u, 1000u);
	}
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PHY_RCHNG_CBCR, VENICE_GCC_CLK_OFF, 0u, 1000u);
	venice_wifi_probe_gcc_va(gcc_va, &rc_probe);
	if (!rc_probe.gdsc_pcie_on || !rc_probe.clk_on[VC_CFG_AHB] || !rc_probe.clk_on[VC_AUX]) {
		rep->ep_status = "core_clk_off";
		goto out_teardown;
	}
	venice_wifi_probe_cesta_ro(rep);

	/* 4. PARF RC initialization (matching SM8950 msm_pcie_enable_link + msm_pcie_parf_cesta_config) */
	saved->parf_va = ml_io_map((vm_offset_t)VENICE_PCIE0_PARF_BASE, VENICE_PCIE0_PARF_SIZE);
	if (saved->parf_va == 0) {
		rep->ep_status = "parf_map_fail";
		goto out_teardown;
	}
	rep->parf_ver = rd(saved->parf_va + VENICE_PARF_VERSION);
	if (rep->parf_ver == 0u || rep->parf_ver == 0xffffffffu) {
		rep->ep_status = "parf_dead";
		goto out_teardown;
	}
	saved->orig_parf_dev_type = rd(saved->parf_va + VENICE_PARF_DEVICE_TYPE);
	saved->orig_parf_pm_ctrl = rd(saved->parf_va + VENICE_PARF_PM_CTRL);
	saved->orig_parf_phy_ctrl = rd(saved->parf_va + VENICE_PARF_PHY_CTRL);
	saved->orig_parf_sys_ctrl = rd(saved->parf_va + VENICE_PARF_SYS_CTRL);
	saved->orig_parf_mhi_clk = rd(saved->parf_va + VENICE_PARF_MHI_CLK_RST);
	saved->orig_parf_int_mask = rd(saved->parf_va + VENICE_PARF_INT_ALL_MASK);
	saved->orig_parf_350 = rd(saved->parf_va + VENICE_PARF_DBI_BASE_ADDR);
	saved->orig_parf_354 = rd(saved->parf_va + VENICE_PARF_DBI_BASE_ADDR_HI);
	saved->orig_parf_358 = rd(saved->parf_va + VENICE_PARF_CESTA_358);
	saved->orig_parf_35c = rd(saved->parf_va + VENICE_PARF_CESTA_35C);
	saved->orig_parf_634 = rd(saved->parf_va + VENICE_PARF_IATU_BASE_ADDR);
	saved->orig_parf_638 = rd(saved->parf_va + VENICE_PARF_IATU_BASE_ADDR_HI);
	saved->orig_parf_axi_halt = rd(saved->parf_va + VENICE_PARF_AXI_HALT_V2);
	saved->orig_parf_int2_type = rd(saved->parf_va + VENICE_PARF_INT_ALL_2_TYPE);
	saved->orig_parf_cesta = rd(saved->parf_va + VENICE_PARF_CLKREQ_CESTA);
	saved->orig_parf_ltssm_legacy = rd(saved->parf_va + VENICE_PARF_LTSSM_LEGACY);
	saved->orig_parf_ltssm = rd(saved->parf_va + VENICE_PARF_LTSSM);
	rep->pre_parf_350 = saved->orig_parf_350;
	rep->pre_parf_354 = saved->orig_parf_354;
	rep->pre_parf_cesta = saved->orig_parf_cesta;
	saved->parf_active = true;

	/* Clear CESTA SM clkreq bit 0 when pcie_sm is inactive (msm_pcie_parf_cesta_config !sm path) */
	wr(saved->parf_va + VENICE_PARF_CLKREQ_CESTA, saved->orig_parf_cesta & ~VENICE_PARF_CLKREQ_CESTA_SW_CLR);
	wr(saved->parf_va + VENICE_PARF_DEVICE_TYPE, VENICE_PARF_DEV_TYPE_RC);
	wr(saved->parf_va + VENICE_PARF_PM_CTRL, saved->orig_parf_pm_ctrl & ~0x20u);
	wr(saved->parf_va + VENICE_PARF_PHY_CTRL, saved->orig_parf_phy_ctrl & ~1u);
	wr(saved->parf_va + VENICE_PARF_SYS_CTRL, VENICE_PARF_SYS_CTRL_INIT);
	wr(saved->parf_va + VENICE_PARF_MHI_CLK_RST, saved->orig_parf_mhi_clk | 0x10u);
	wr(saved->parf_va + VENICE_PARF_INT_ALL_MASK, 0u);
	wr(saved->parf_va + VENICE_PARF_INT_ALL_MASK, VENICE_PARF_INT_ALL_MASK_INIT);
	wr(saved->parf_va + VENICE_PARF_DBI_BASE_ADDR, (uint32_t)VENICE_PCIE0_DBI_BASE);
	wr(saved->parf_va + VENICE_PARF_DBI_BASE_ADDR_HI, (uint32_t)(VENICE_PCIE0_DBI_BASE >> 32));
	wr(saved->parf_va + VENICE_PARF_IATU_BASE_ADDR, (uint32_t)VENICE_PCIE0_IATU_BASE);
	wr(saved->parf_va + VENICE_PARF_IATU_BASE_ADDR_HI, (uint32_t)(VENICE_PCIE0_IATU_BASE >> 32));
	wr(saved->parf_va + VENICE_PARF_CESTA_358, 0u);
	wr(saved->parf_va + VENICE_PARF_CESTA_35C, 0x80000000u);
	uint32_t bdf_cfg = rd(saved->parf_va + VENICE_PARF_BDF_CFG);
	if ((bdf_cfg & 0x80000000u) != 0u) {
		wr(saved->parf_va + VENICE_PARF_BDF_CLR_0, 0xffffffffu);
		wr(saved->parf_va + VENICE_PARF_BDF_CLR_1, 0xffffffffu);
	}
	if ((bdf_cfg & 0x40000000u) != 0u) {
		wr(saved->parf_va + VENICE_PARF_BDF_CLR_2, 0xffffffffu);
		wr(saved->parf_va + VENICE_PARF_BDF_CLR_3, 0xffffffffu);
		wr(saved->parf_va + VENICE_PARF_BDF_CLR_4, 0xffffffffu);
		wr(saved->parf_va + VENICE_PARF_BDF_CLR_5, 0xffffffffu);
	}
	wr(saved->parf_va + VENICE_PARF_AXI_HALT_V2, saved->orig_parf_axi_halt | 0x80000000u);
	wr(saved->parf_va + VENICE_PARF_INT_ALL_2_TYPE, saved->orig_parf_int2_type & ~0x06000000u);
	rep->parf_sys_ctrl = rd(saved->parf_va + VENICE_PARF_SYS_CTRL);
	rep->parf_cesta = rd(saved->parf_va + VENICE_PARF_CLKREQ_CESTA);
	rep->step_parf_350 = rd(saved->parf_va + VENICE_PARF_DBI_BASE_ADDR);
	rep->step_parf_354 = rd(saved->parf_va + VENICE_PARF_DBI_BASE_ADDR_HI);
	rep->step_parf_634 = rd(saved->parf_va + VENICE_PARF_IATU_BASE_ADDR);
	rep->step_parf_638 = rd(saved->parf_va + VENICE_PARF_IATU_BASE_ADDR_HI);

	/* 5. QMP PHY sequence + pipe clock + ready poll (+ bounded pipe reset retry) + mux switch */
	if (!rc_probe.gdsc_phy_on || !rc_probe.clk_on[VC_PHY_AUX]) {
		rep->ep_status = "phy_clk_off";
		goto out_teardown;
	}
	{
		vm_offset_t phy_page_va = ml_io_map((vm_offset_t)VENICE_PCIE0_PHY_PAGE_BASE, VENICE_PCIE0_PHY_PAGE_SIZE);

		if (phy_page_va == 0) {
			rep->ep_status = "phy_map_fail";
			goto out_teardown;
		}
		saved->phy_va = phy_page_va + VENICE_PCIE0_PHY_OFFSET;
		saved->phy_active = true;
	}
	saved->orig_pipe_mux = rd(gcc_va + VENICE_GCC_PCIE0_PIPE_MUX);
	saved->pipe_mux_saved = true;
	rep->pre_pipe_mux = saved->orig_pipe_mux;

	/* Release power-down BEFORE QMP init sequence so 0x400=0 / 0x444=3 remain final triggers */
	wr(saved->phy_va + VENICE_PHY_PWR_DOWN_OFF, 0x3u);
	(void)rd(saved->phy_va + VENICE_PHY_PWR_DOWN_OFF);
	for (unsigned i = 0u; i < 128u; i++) {
		wr(saved->phy_va + venice_pcie0_phy_seq[i].off, venice_pcie0_phy_seq[i].val);
		(void)rd(saved->phy_va + venice_pcie0_phy_seq[i].off);
		if (venice_pcie0_phy_seq[i].delay_us != 0u) {
			venice_wifi_wait_us(venice_pcie0_phy_seq[i].delay_us, true);
		}
		rep->phy_seq_written++;
	}
	venice_wifi_wait_us(1000u, true);

	wr(gcc_va + VENICE_GCC_PCIE0_VOTE, rd(gcc_va + VENICE_GCC_PCIE0_VOTE) | VENICE_GCC_PCIE0_PIPE_VOTE_MASK);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PIPE_DIV2_CBCR, VENICE_GCC_CLK_OFF, 0u, 2000u);
	(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PIPE_CBCR, VENICE_GCC_CLK_OFF, 0u, 2000u);

	rep->phy_ready = venice_wifi_poll_mask(saved->phy_va + VENICE_PHY_STATUS_OFF,
	    VENICE_PHY_STATUS_READY_BIT, 0u, 10000u);
	rep->phy_status_pre_pipe = rd(saved->phy_va + VENICE_PHY_STATUS_OFF);
	if (!rep->phy_ready) {
		rep->pipe_reset_retried = true;
		wr(gcc_va + VENICE_GCC_PCIE0_PHY_PIPE_BCR, saved->orig_bcr_pipe | 1u);
		venice_wifi_wait_us(1000u, true);
		wr(gcc_va + VENICE_GCC_PCIE0_PHY_PIPE_BCR, saved->orig_bcr_pipe & ~1u);
		venice_wifi_wait_us(1000u, true);
		rep->bcr_pipe = rd(gcc_va + VENICE_GCC_PCIE0_PHY_PIPE_BCR);
		rep->phy_ready = venice_wifi_poll_mask(saved->phy_va + VENICE_PHY_STATUS_OFF,
		    VENICE_PHY_STATUS_READY_BIT, 0u, 10000u);
	}
	rep->phy_status = rd(saved->phy_va + VENICE_PHY_STATUS_OFF);
	rep->phy_pwr_down = rd(saved->phy_va + VENICE_PHY_PWR_DOWN_OFF);
	rep->phy_start_ctrl = rd(saved->phy_va + VENICE_PHY_START_CTRL_OFF);
	rep->phy_pcs_misc = rd(saved->phy_va + VENICE_PHY_PCS_MISC_OFF);

	if (rep->phy_ready) {
		wr(gcc_va + VENICE_GCC_PCIE0_PIPE_MUX,
		    (saved->orig_pipe_mux & ~VENICE_GCC_PCIE0_PIPE_MUX_MASK) | VENICE_GCC_PCIE0_PIPE_MUX_PHY);
		venice_wifi_wait_us(1000u, true);
		(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PIPE_DIV2_CBCR, VENICE_GCC_CLK_OFF, 0u, 1000u);
		(void)venice_wifi_poll_mask(gcc_va + VENICE_GCC_PCIE0_PIPE_CBCR, VENICE_GCC_CLK_OFF, 0u, 1000u);
	}
	rep->active_pipe_mux = rd(gcc_va + VENICE_GCC_PCIE0_PIPE_MUX);
	venice_wifi_probe_gcc_va(gcc_va, &rc_probe);
	rep->step_vote = rc_probe.gcc_vote;
	rep->step_clk_mask = rc_probe.clk_on_mask;

	if (!rep->phy_ready || !rc_probe.clk_on[VC_PIPE] || !rc_probe.clk_on[VC_MSTR_AXI] || !rc_probe.clk_on[VC_SLV_AXI]) {
		rep->ep_status = !rep->phy_ready ? "phy_not_ready" : "pipe_clk_off";
		goto out_teardown;
	}

	/* 6. RC DBI bridge init, release PERST#, post-PERST DBI setup, LTSSM_EN, poll link training */
	{
		vm_offset_t dbi_va = ml_io_map((vm_offset_t)VENICE_PCIE0_DBI_BASE, VENICE_PCIE0_DBI_SIZE);
		bool pre_dbi_alive, dbi_alive;

		if (dbi_va == 0) {
			rep->ep_status = "dbi_map_fail";
			goto out_teardown;
		}
		saved->dbi_va = dbi_va;
		rep->pre_dbi_id = rd(dbi_va + VENICE_DBI_VENDOR_DEVICE);
		pre_dbi_alive = (rep->pre_dbi_id != 0u && rep->pre_dbi_id != 0xffffffffu);
		struct venice_fig_train *train = bhi_ops && bhi_ops->fig && bhi_ops->stock_cx ?
		    bhi_ops->train : NULL;
		bool p171_stock_pre = bhi_ops && bhi_ops->cbc_pre_perst_wait &&
		    saved->cbc_rearmed &&
		    (saved->p171_flags & VENICE_P171_PCIE_PRE_PERST_ORDER) != 0u;
		if (p171_stock_pre) {
			if (train) train->pre = venice_train_gpio(train, saved);
			if (!venice_cbc_settle(bhi_ops, saved, rep, now_us, venice_wifi_wait_us)) {
				rep->ep_status = "settle_cancelled";
				goto out_teardown;
			}
			if (pre_dbi_alive) {
				rep->pre_lcap = rd(dbi_va + VENICE_DBI_LINK_CAP);
				rep->pre_pctl = rd(dbi_va + VENICE_DBI_PORT_LINK_CTRL);
				venice_wifi_dbi_pre_perst_class_rev(dbi_va);
			}
			{
				uint32_t leg = rd(saved->parf_va + VENICE_PARF_LTSSM_LEGACY) & ~1u;

				if ((rep->parf_ver >> 4) <= VENICE_PARF_LTSSM_LEGACY_MAX_VER) {
					leg |= 0x100u;
				}
				wr(saved->parf_va + VENICE_PARF_LTSSM_LEGACY, leg);
			}
			if (pre_dbi_alive) {
				venice_wifi_dbi_pre_perst_lws(dbi_va);
			}
		} else {
			if (pre_dbi_alive) {
				rep->pre_lcap = rd(dbi_va + VENICE_DBI_LINK_CAP);
				rep->pre_pctl = rd(dbi_va + VENICE_DBI_PORT_LINK_CTRL);
				venice_wifi_dbi_pre_perst_init(dbi_va);
			}
			{
				uint32_t leg = rd(saved->parf_va + VENICE_PARF_LTSSM_LEGACY) & ~1u;

				if ((rep->parf_ver >> 4) <= VENICE_PARF_LTSSM_LEGACY_MAX_VER) {
					leg |= 0x100u;
				}
				wr(saved->parf_va + VENICE_PARF_LTSSM_LEGACY, leg);
			}

			if (train) train->pre = venice_train_gpio(train, saved);
			if (!venice_cbc_settle(bhi_ops, saved, rep, now_us, venice_wifi_wait_us)) {
				rep->ep_status = "settle_cancelled";
				goto out_teardown;
			}
		}

		/* Deassert PERST# HIGH via TLMM GPIO_IN_OUT bit 1 (GPIO_OUT = 2u, NOT bit 0 GPIO_IN) */
		if (venice_p172_trace_on(saved->p172_flags)) {
			rep->p172_trace.wk_pre_p = venice_wifi_p172_read_pin(saved->wake_va);
		}
		if (saved->perst_saved) {
			if (rep->cbc_wait_started) rep->cbc_release_at = now_us();
			if (saved->cbc_clock) saved->cbc_clock->release =
			    rep->cbc_release_at ? rep->cbc_release_at : now_us();
			wr(saved->perst_va + 4u, VENICE_TLMM_IO_OUT_HIGH);
			rep->step_perst_cfg = rd(saved->perst_va);
			rep->step_perst_io = rd(saved->perst_va + 4u) & 1u;
		}
		uint32_t post_wait_us = (bhi_ops && bhi_ops->cbc_pre_perst_wait && saved->cbc_rearmed) ?
		    venice_p171_post_perst_wait_us(saved->p171_flags) : VENICE_P171_POST_PERST_DEFAULT_US;
		rep->p171_post_us = post_wait_us;
		venice_wifi_wait_us(post_wait_us, true);
		if (venice_p172_trace_on(saved->p172_flags)) {
			rep->p172_trace.wk_post_p = venice_wifi_p172_read_pin(saved->wake_va);
		}
		if (rep->cbc_wait_started)
			rep->cbc_after_us = venice_cbc_delta_us(rep->cbc_release_at, now_us());
		if (train) train->post = venice_train_gpio(train, saved);

		rep->dbi_dev_id = rd(dbi_va + VENICE_DBI_VENDOR_DEVICE);
		dbi_alive = (rep->dbi_dev_id != 0u && rep->dbi_dev_id != 0xffffffffu);
		if (dbi_alive) {
			if (!pre_dbi_alive) {
				rep->pre_lcap = rd(dbi_va + VENICE_DBI_LINK_CAP);
				rep->pre_pctl = rd(dbi_va + VENICE_DBI_PORT_LINK_CTRL);
				venice_wifi_dbi_pre_perst_init(dbi_va);
			}
			venice_wifi_dbi_post_perst_init(dbi_va, rep);
		}
		wr(saved->parf_va + VENICE_PARF_LTSSM, rd(saved->parf_va + VENICE_PARF_LTSSM) | VENICE_PARF_LTSSM_EN);

		/* phase 1, no actual GPIO7 edge and other profiles keep their original order. */
		bool ordered = train && bhi_ops->cbc_pre_perst_wait && saved->cbc_rearmed &&
		    rep->cbc_wait_started && saved->qmp_audit.stock;
		if (ordered && !venice_train_enable_ack(train, saved->parf_va)) {
			rep->ep_status = "ltssm_unconfirmed";
			goto out_teardown;
		}
		for (unsigned t = 0u; t < 40u; t++) {
			uint32_t elbi, lctl, lt;
			bool elbi_alive, lctl_alive;

			if (ordered) {
				if (!venice_train_ordered_read(train, dbi_va, bhi_ops->should_stop,
				    venice_wifi_wait_us, &elbi, &lctl)) {
					rep->ep_status = "training_cancelled";
					goto out_teardown;
				}
			} else {
				elbi = rd(dbi_va + VENICE_ELBI_SYS_STTS);
				lctl = rd(dbi_va + VENICE_DBI_LINK_CTRL_STATUS);
			}
			rep->link_tries = t + 1u;
			elbi_alive = (elbi != 0xffffffffu);
			lctl_alive = (lctl != 0xffffffffu);
			lt = elbi_alive ? ((elbi >> 12) & VENICE_LTSSM_MASK) : VENICE_LTSSM_MASK;
			if (rep->ltssm_hist_len < 12u &&
			    (rep->ltssm_hist_len == 0u || rep->ltssm_hist_state[rep->ltssm_hist_len - 1u] != (uint8_t)lt)) {
				rep->ltssm_hist_try[rep->ltssm_hist_len] = (uint8_t)t;
				rep->ltssm_hist_state[rep->ltssm_hist_len] = (uint8_t)lt;
				rep->ltssm_hist_len++;
			}
			rep->elbi_raw = elbi;
			rep->elbi_ltssm = lt;
			rep->dbi_link_ctrl_stts = lctl;
			rep->link_up = elbi_alive && ((elbi & VENICE_ELBI_XMLH_LINK_UP) != 0u);
			rep->dll_active = lctl_alive && venice_wifi_reg_on(lctl, VENICE_DBI_DLL_ACTIVE_BIT, VENICE_DBI_DLL_ACTIVE_BIT);
			if (train) venice_train_poll(train, saved, elbi, lctl, rep->link_up && rep->dll_active);
			if (rep->link_up && rep->dll_active) {
				break;
			}
			if (!ordered) venice_wifi_wait_us(5000u, true);
		}
		if (rep->cbc_wait_started)
			rep->cbc_train_us = venice_cbc_delta_us(rep->cbc_release_at, now_us());
		if (saved->cbc_clock) saved->cbc_clock->link_end = rep->cbc_train_us ?
		    rep->cbc_release_at + rep->cbc_train_us : now_us();
		if (saved->clkreq_va != 0) {
			rep->step_clkreq_in = rd(saved->clkreq_va + 4u) & 1u;
		}
		rep->parf_ltssm = rd(saved->parf_va + VENICE_PARF_LTSSM);
		rep->parf_pm_stts = rd(saved->parf_va + VENICE_PARF_PM_STTS);
		rep->parf_pm_stts1 = rd(saved->parf_va + VENICE_PARF_PM_STTS_1);
		if (rep->dbi_link_ctrl_stts != 0xffffffffu) {
			rep->link_speed = (rep->dbi_link_ctrl_stts >> 16) & 0xfu;
			rep->link_width = (rep->dbi_link_ctrl_stts >> 20) & 0x3fu;
		}
		if (venice_p171_should_retry_perst(saved->p171_flags, ordered, saved->perst_saved,
		    rep->link_up && rep->dll_active,
		    bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop(), false)) {
			uint32_t cur_lt = rd(saved->parf_va + VENICE_PARF_LTSSM);
			rep->p171_retry_ran = 1u;
			rep->p171_retry_wake = 0xffu;
			if (cur_lt != UINT32_MAX) {
				wr(saved->parf_va + VENICE_PARF_LTSSM, cur_lt & ~VENICE_PARF_LTSSM_EN);
			}
			wr(saved->perst_va + 4u, 0u);
			venice_wifi_wait_us(VENICE_P171_PERST_RETRY_LOW_US, true);
			if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
				rep->ep_status = "training_cancelled";
				goto out_teardown;
			}
			wr(saved->perst_va + 4u, VENICE_TLMM_IO_OUT_HIGH);
			rep->step_perst_cfg = rd(saved->perst_va);
			rep->step_perst_io = rd(saved->perst_va + 4u) & 1u;
			venice_wifi_wait_us(post_wait_us, true);
			if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
				rep->ep_status = "training_cancelled";
				goto out_teardown;
			}
			rep->dbi_dev_id = rd(dbi_va + VENICE_DBI_VENDOR_DEVICE);
			dbi_alive = (rep->dbi_dev_id != 0u && rep->dbi_dev_id != 0xffffffffu);
			if (dbi_alive) {
				if (!pre_dbi_alive) {
					rep->pre_lcap = rd(dbi_va + VENICE_DBI_LINK_CAP);
					rep->pre_pctl = rd(dbi_va + VENICE_DBI_PORT_LINK_CTRL);
					venice_wifi_dbi_pre_perst_init(dbi_va);
				}
				venice_wifi_dbi_post_perst_init(dbi_va, rep);
			}
			wr(saved->parf_va + VENICE_PARF_LTSSM, rd(saved->parf_va + VENICE_PARF_LTSSM) | VENICE_PARF_LTSSM_EN);
			uint32_t rack = rd(saved->parf_va + VENICE_PARF_LTSSM);
			if (rack == UINT32_MAX || (rack & VENICE_PARF_LTSSM_EN) == 0u) {
				rep->ep_status = "ltssm_unconfirmed";
				goto out_teardown;
			}
			for (unsigned rt = 0u; rt < 40u; rt++) {
				uint32_t elbi, lctl = UINT32_MAX, lt;
				bool elbi_alive, lctl_alive;

				venice_wifi_wait_us(5000u, true);
				if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
					rep->ep_status = "training_cancelled";
					goto out_teardown;
				}
				elbi = rd(dbi_va + VENICE_ELBI_SYS_STTS);
				elbi_alive = (elbi != 0xffffffffu);
				if (elbi_alive && (elbi & VENICE_ELBI_XMLH_LINK_UP) != 0u) {
					uint32_t active = rd(dbi_va + VENICE_DBI_LINK_CTRL_STATUS);
					lctl = active;
					if (active != UINT32_MAX && (active & VENICE_DBI_DLL_ACTIVE_BIT) != 0u) {
						lctl = rd(dbi_va + VENICE_DBI_LINK_CTRL_STATUS);
					}
				}
				lctl_alive = (lctl != 0xffffffffu);
				lt = elbi_alive ? ((elbi >> 12) & VENICE_LTSSM_MASK) : VENICE_LTSSM_MASK;
				rep->p171_retry_tries = rt + 1u;
				rep->p171_retry_elbi = elbi;
				rep->p171_retry_lctl = lctl;
				if (saved->wake_va != 0) {
					rep->p171_retry_wake = rd(saved->wake_va + 4u) & 1u;
				}
				rep->elbi_raw = elbi;
				rep->elbi_ltssm = lt;
				rep->dbi_link_ctrl_stts = lctl;
				rep->link_up = elbi_alive && ((elbi & VENICE_ELBI_XMLH_LINK_UP) != 0u);
				rep->dll_active = lctl_alive && venice_wifi_reg_on(lctl, VENICE_DBI_DLL_ACTIVE_BIT, VENICE_DBI_DLL_ACTIVE_BIT);
				rep->p171_retry_up = rep->link_up && rep->dll_active;
				rep->link_tries = rt + 1u;
				if (rep->p171_retry_up) {
					break;
				}
			}
			if (saved->clkreq_va != 0) {
				rep->step_clkreq_in = rd(saved->clkreq_va + 4u) & 1u;
			}
			rep->parf_ltssm = rd(saved->parf_va + VENICE_PARF_LTSSM);
			rep->parf_pm_stts = rd(saved->parf_va + VENICE_PARF_PM_STTS);
			rep->parf_pm_stts1 = rd(saved->parf_va + VENICE_PARF_PM_STTS_1);
			if (rep->dbi_link_ctrl_stts != 0xffffffffu) {
				rep->link_speed = (rep->dbi_link_ctrl_stts >> 16) & 0xfu;
				rep->link_width = (rep->dbi_link_ctrl_stts >> 20) & 0x3fu;
			}
		}
		if (!rep->link_up || !rep->dll_active) {
			uint32_t p187_wk = (saved->wake_va != 0) ? (rd(saved->wake_va + 4u) & 1u) : 0xffu;
			uint32_t p187_flags = (bhi_ops && bhi_ops->p187_no_retry) ? VENICE_P187_NO_P2_RETRY : 0u;
			if (venice_p187_should_retry_wlen_perst(p187_flags, ordered,
			    saved->cbc_rearmed, saved->p180_rearm_wlen, saved->perst_saved,
			    saved->wlan_wr_va != 0, saved->qmp_audit.stock,
			    saved->qmp_audit.wlan_error, saved->qmp_audit.failure != NULL,
			    rep->p171_retry_ran != 0u, rep->p187_retry_ran != 0u,
			    rep->link_up && rep->dll_active, p187_wk == 1u,
			    bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop())) {
				uint32_t cur_lt = rd(saved->parf_va + VENICE_PARF_LTSSM);
				bool r_stop = false;
				rep->p187_retry_ran = 1u;
				rep->p187_retry_wk0 = (uint8_t)p187_wk;
				rep->p187_retry_wk1 = 0xffu;
				if (cur_lt != UINT32_MAX) {
					wr(saved->parf_va + VENICE_PARF_LTSSM, cur_lt & ~VENICE_PARF_LTSSM_EN);
				}
				wr(saved->perst_va + 4u, 0u);
				venice_wifi_wait_us(VENICE_P187_PERST_LOW_US, true);
				if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
					rep->ep_status = "training_cancelled";
					goto out_teardown;
				}
				/* Pulse WLAN_EN LOW -> HIGH directly without altering orig_wlan_* or cbc_clock chronology. */
				saved->wlan_en_modified = true;
				saved->wlan_en_kept = false;
				if (!venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x44u, 0x00u, true) ||
				    !venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x40u, 0x01u, true) ||
				    !venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x41u, 0x01u, true) ||
				    !venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x46u, 0x80u, true)) {
					saved->qmp_audit.wlan_error = true;
					rep->p187_retry_err |= 1u;
				}
				for (unsigned c = 0u; c < 3u && rep->p187_retry_err == 0u; c++) {
					venice_wifi_wait_us(VENICE_P187_WLEN_RETRY_CHUNK_US, true);
					if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
						r_stop = true;
						break;
					}
				}
				if (r_stop) {
					rep->ep_status = "training_cancelled";
					goto out_teardown;
				}
				if (rep->p187_retry_err == 0u &&
				    !venice_wifi_spmi_write1(&saved->spmi_arb, saved->wlan_wr_va, 0x44u, 0x80u, true)) {
					saved->qmp_audit.wlan_error = true;
					rep->p187_retry_err |= 2u;
				}
				if (rep->p187_retry_err == 0u) {
					bool wr_chk = false;
					int wl_ch = hakios_spmi_find(&saved->spmi_arb, VENICE_WIFI_PPID_WLAN_EN, &wr_chk);
					if (wl_ch < 0 || !wr_chk || saved->spmi_arb.map == 0) {
						saved->qmp_audit.wlan_error = true;
						rep->p187_retry_err |= 2u;
					} else {
						vm_offset_t wl_obs = hakios_spmi_observer(&saved->spmi_arb, (uint32_t)wl_ch);
						if (!venice_wifi_spmi_read1(&saved->spmi_arb, wl_obs, 0x08u, &rep->wlan_st, true) ||
						    !venice_wifi_spmi_read1(&saved->spmi_arb, wl_obs, 0x40u, &rep->wlan_mode, true) ||
						    !venice_wifi_spmi_read1(&saved->spmi_arb, wl_obs, 0x44u, &rep->wlan_out, true) ||
						    !venice_wifi_spmi_read1(&saved->spmi_arb, wl_obs, 0x46u, &rep->wlan_en_post, true) ||
						    rep->wlan_out != 0x80u || rep->wlan_en_post != 0x80u || rep->wlan_mode != 1u) {
							saved->qmp_audit.wlan_error = true;
							rep->p187_retry_err |= 2u;
						}
					}
				}
				if (rep->p187_retry_err != 0u) {
					rep->ep_status = "wlan_not_ready";
					goto out_teardown;
				}
				for (unsigned tick = 0u; tick < 20u; tick++) {
					venice_wifi_wait_us(5000u, true);
					if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
						rep->ep_status = "training_cancelled";
						goto out_teardown;
					}
					rep->p187_retry_boot_ms = (uint8_t)((tick + 1u) * 5u);
					if (saved->sw_va != 0) {
						rep->p187_retry_sw = (uint8_t)(rd(saved->sw_va + 4u) & 1u);
						rep->post_sw = rep->p187_retry_sw;
					}
					if (saved->wsw_va != 0) {
						rep->p187_retry_wsw = (uint8_t)(rd(saved->wsw_va + 4u) & 1u);
						rep->post_wsw = rep->p187_retry_wsw;
					}
					if (tick >= 3u && rep->p187_retry_sw && rep->p187_retry_wsw) {
						break;
					}
				}
				if (!rep->p187_retry_sw || !rep->p187_retry_wsw) {
					rep->p187_retry_err |= 4u;
					rep->ep_status = "wlan_not_ready";
					goto out_teardown;
				}
				for (unsigned hc = 0u; hc < 3u; hc++) {
					venice_wifi_wait_us(VENICE_P187_WLEN_RETRY_HCHUNK_US, true);
					if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
						rep->ep_status = "training_cancelled";
						goto out_teardown;
					}
				}
				wr(saved->perst_va + 4u, VENICE_TLMM_IO_OUT_HIGH);
				rep->step_perst_cfg = rd(saved->perst_va);
				rep->step_perst_io = rd(saved->perst_va + 4u) & 1u;
				venice_wifi_wait_us(post_wait_us, true);
				if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
					rep->ep_status = "training_cancelled";
					goto out_teardown;
				}
				rep->dbi_dev_id = rd(dbi_va + VENICE_DBI_VENDOR_DEVICE);
				dbi_alive = (rep->dbi_dev_id != 0u && rep->dbi_dev_id != 0xffffffffu);
				if (dbi_alive) {
					if (!pre_dbi_alive) {
						rep->pre_lcap = rd(dbi_va + VENICE_DBI_LINK_CAP);
						rep->pre_pctl = rd(dbi_va + VENICE_DBI_PORT_LINK_CTRL);
						venice_wifi_dbi_pre_perst_init(dbi_va);
					}
					venice_wifi_dbi_post_perst_init(dbi_va, rep);
				}
				wr(saved->parf_va + VENICE_PARF_LTSSM, rd(saved->parf_va + VENICE_PARF_LTSSM) | VENICE_PARF_LTSSM_EN);
				uint32_t r2ack = rd(saved->parf_va + VENICE_PARF_LTSSM);
				if (r2ack == UINT32_MAX || (r2ack & VENICE_PARF_LTSSM_EN) == 0u) {
					rep->p187_retry_err |= 8u;
					rep->ep_status = "ltssm_unconfirmed";
					goto out_teardown;
				}
				for (unsigned rt = 0u; rt < 40u; rt++) {
					uint32_t elbi, lctl = UINT32_MAX, lt;
					bool elbi_alive, lctl_alive;

					venice_wifi_wait_us(5000u, true);
					if (bhi_ops && bhi_ops->should_stop && bhi_ops->should_stop()) {
						rep->ep_status = "training_cancelled";
						goto out_teardown;
					}
					elbi = rd(dbi_va + VENICE_ELBI_SYS_STTS);
					elbi_alive = (elbi != 0xffffffffu);
					if (elbi_alive && (elbi & VENICE_ELBI_XMLH_LINK_UP) != 0u) {
						uint32_t active = rd(dbi_va + VENICE_DBI_LINK_CTRL_STATUS);
						lctl = active;
						if (active != UINT32_MAX && (active & VENICE_DBI_DLL_ACTIVE_BIT) != 0u) {
							lctl = rd(dbi_va + VENICE_DBI_LINK_CTRL_STATUS);
						}
					}
					lctl_alive = (lctl != 0xffffffffu);
					lt = elbi_alive ? ((elbi >> 12) & VENICE_LTSSM_MASK) : VENICE_LTSSM_MASK;
					rep->p187_retry_tries = (uint8_t)(rt + 1u);
					rep->p187_retry_elbi = elbi;
					rep->p187_retry_lctl = lctl;
					if (saved->wake_va != 0) {
						rep->p187_retry_wk1 = (uint8_t)(rd(saved->wake_va + 4u) & 1u);
					}
					rep->elbi_raw = elbi;
					rep->elbi_ltssm = lt;
					rep->dbi_link_ctrl_stts = lctl;
					rep->link_up = elbi_alive && ((elbi & VENICE_ELBI_XMLH_LINK_UP) != 0u);
					rep->dll_active = lctl_alive && venice_wifi_reg_on(lctl, VENICE_DBI_DLL_ACTIVE_BIT, VENICE_DBI_DLL_ACTIVE_BIT);
					rep->p187_retry_up = rep->link_up && rep->dll_active;
					rep->link_tries = rt + 1u;
					if (rep->p187_retry_up) {
						break;
					}
				}
				if (saved->clkreq_va != 0) {
					rep->step_clkreq_in = rd(saved->clkreq_va + 4u) & 1u;
				}
				rep->parf_ltssm = rd(saved->parf_va + VENICE_PARF_LTSSM);
				rep->parf_pm_stts = rd(saved->parf_va + VENICE_PARF_PM_STTS);
				rep->parf_pm_stts1 = rd(saved->parf_va + VENICE_PARF_PM_STTS_1);
				if (rep->dbi_link_ctrl_stts != 0xffffffffu) {
					rep->link_speed = (rep->dbi_link_ctrl_stts >> 16) & 0xfu;
					rep->link_width = (rep->dbi_link_ctrl_stts >> 20) & 0x3fu;
				}
			}
		}
		if (!rep->link_up || !rep->dll_active) {
			rep->ep_status = !dbi_alive ? "dbi_dead" : "link_down";
			goto out_teardown;
		}
	}

	/* 7. ONLY if link up + DLL active: program iATU CFG0 & probe WCN8841 EP */
	{
		vm_offset_t iatu_va = ml_io_map((vm_offset_t)VENICE_PCIE0_IATU_BASE, VENICE_PCIE0_IATU_SIZE);
		vm_offset_t cfg0_va = ml_io_map((vm_offset_t)VENICE_PCIE0_CFG0_BASE, VENICE_PCIE0_CFG0_SIZE);

		if (iatu_va == 0 || cfg0_va == 0) {
			rep->ep_status = "cfg0_map_fail";
			goto out_teardown;
		}
		saved->cfg0_va = cfg0_va;
		venice_wifi_program_parf_iatu_cfg0(saved->parf_va, iatu_va, saved);
		rep->parf_sys_ctrl = rd(saved->parf_va + VENICE_PARF_SYS_CTRL);
		rep->ep_id = rd(cfg0_va + 0x00u);
		rep->ep_cmd_sts = rd(cfg0_va + 0x04u);
		rep->ep_class_rev = rd(cfg0_va + 0x08u);
		rep->ep_subsys_id = rd(cfg0_va + 0x2cu);
		rep->ep_status = (rep->ep_id != 0u && rep->ep_id != 0xffffffffu) ? "ok" : "crs_or_unplugged";
		if (saved->qmp_audit.stock && (rep->ep_id != 0x111117cbu ||
		    rep->dbi_dev_id != 0x012c17cbu || rep->parf_ver != 0x14c0u ||
		    !venice_cx_perst(saved, true) || saved->qmp_audit.cancelled())) {
			rep->ep_status = "identity_or_state";
			goto out_teardown;
		}
		if (probe_level >= 1u && rep->ep_id != 0u && rep->ep_id != 0xffffffffu) {
			if (saved->p180_pass == 2u && saved->p180_btstep_cb != NULL) {
				saved->p180_btstep_cb(saved, VENICE_P180_STEP_POST_P2_PWR, true);
			}
			venice_wifi_probe_bar0_mhi(saved, rep);
			if (probe_level >= 2u) {
				venice_wifi_probe_bhi_transfer(board, saved, rep, bhi_ops, probe_level >= 3u);
			}
		}
	}

out_teardown:
	if (saved->fig_resident_keep) {
		rep->teardown_status = "resident";
		return;
	}
	if (probe_level >= 3u && bhi_ops != NULL &&
	    (bhi_ops->bhi_flags & VENICE_WIFI_OPT_KEEP_MHI) != 0u && rep->mhi6_ready &&
	    !(rep->wlfw_ran && rep->wlfw_last_err < 0)) {
		saved->mhi6_kept = true;
		rep->mhi6_kept = true;
		rep->teardown_status = "kept";
		return;
	}
	{
		bool qmp_was_on = saved->qmp_cxpc_on;

		venice_wifi_teardown_link(saved, false);
		if (qmp_was_on && !saved->qmp_cxpc_on && !saved->qmp_audit.stock) {
			rep->qmp_cxpc_off = 1u;
		}
	}
	venice_wifi_read_gcc_snapshot(gcc_va, &rep->post);
	if (saved->tcsr_va != 0) {
		rep->post_tcsr_clkref = rd(saved->tcsr_va + VENICE_TCSR_PCIE0_CLKREF_OFF);
	}
	if (saved->perst_va != 0) {
		rep->post_perst_cfg = rd(saved->perst_va);
		rep->post_perst_in = rd(saved->perst_va + 4u) & 1u;
	}
	if (saved->clkreq_va != 0) {
		rep->post_clkreq_cfg = rd(saved->clkreq_va);
		rep->post_clkreq_in = rd(saved->clkreq_va + 4u) & 1u;
	}
	if (saved->sol_va != 0) {
		rep->post_sol_cfg = rd(saved->sol_va);
		rep->post_sol_in = rd(saved->sol_va + 4u) & 1u;
	}
	if ((rep->post.vote & VENICE_GCC_PCIE0_ALL_VOTE_MASK) == (saved->power.orig_vote & VENICE_GCC_PCIE0_ALL_VOTE_MASK) &&
	    (rep->post.collapse & VENICE_GCC_PCIE0_BOTH_COL_MASK) == (saved->power.orig_collapse & VENICE_GCC_PCIE0_BOTH_COL_MASK) &&
	    (rep->post.noc_vote0 & VENICE_GCC_NOC_VOTE0_MASK) == (saved->power.orig_noc_vote0 & VENICE_GCC_NOC_VOTE0_MASK) &&
	    (rep->post.noc_vote2 & VENICE_GCC_NOC_VOTE2_MASK) == (saved->power.orig_noc_vote2 & VENICE_GCC_NOC_VOTE2_MASK) &&
	    rep->post.gdsc_pcie_on == rep->pre.gdsc_pcie_on &&
	    rep->post.gdsc_phy_on == rep->pre.gdsc_phy_on &&
	    (!rep->tcsr_ok || rep->post_tcsr_clkref == rep->pre_tcsr_clkref) &&
	    rep->post_perst_cfg == rep->pre_perst_cfg &&
	    rep->post_perst_in == rep->pre_perst_in &&
	    rep->post_clkreq_cfg == rep->pre_clkreq_cfg &&
	    rep->post_sol_cfg == rep->pre_sol_cfg &&
	    rep->post_sol_in == rep->pre_sol_in &&
	    !saved->mhi_probe_active &&
	    !saved->mhi_mmio_modified &&
	    !saved->mhi6_active &&
	    saved->mhi_dma_buf == NULL &&
	    !saved->smmu_active &&
	    !saved->smmu_active2 &&
	    !saved->smmu_active_dl &&
	    !saved->bdf_sid_saved &&
	    !saved->bhi_regs_modified &&
	    !saved->bhi5_teardown_mismatch && !saved->qrtr_timeout &&
	    !saved->qmp_cxpc_on && (!saved->qmp_audit.enabled ||
	    (saved->qmp_audit.cleared == 15u + (uint32_t)saved->qmp_audit.managed &&
	    !saved->qmp_audit.outstanding && !saved->qmp_audit.failure && (!saved->qmp_audit.stock ||
	    (saved->qmp_audit.collapse_done && saved->qmp_audit.perst_low && saved->qmp_audit.sol_low &&
	    !saved->qmp_audit.wlan_error && !saved->qmp_audit.wlan_release_error && !saved->qmp_audit.unvote_error))))) {
		rep->teardown_status = "restored";
	} else {
		rep->teardown_status = "mismatch";
	}
	if (probe_level >= 2u && bhi_ops != NULL && bhi_ops->trace_stage != NULL &&
	    (bhi_ops->trace_ms != 0u || bhi_ops->bhi_step != 0u)) {
		venice_wifi_emit_stage(bhi_ops->trace_stage, bhi_ops->trace_ms, bhi_ops->should_stop,
		    6u, rep, rep->bhi5_probe_ran ? 1u : 0u,
		    (uint64_t)rep->post_perst_in | ((uint64_t)rep->wlan_en_post << 8));
	}
}

static inline void
venice_wifi_probe_pcie0_link(const struct hakios_board *board, struct venice_wifi_link_saved *saved,
    struct venice_wifi_link_report *rep, bool probe_mhi)
{
	venice_wifi_probe_pcie0_link_ex(board, saved, rep, probe_mhi ? 1u : 0u, NULL);
}

#endif /* HAKIOS_VENICE_WIFI_CORE_H */
