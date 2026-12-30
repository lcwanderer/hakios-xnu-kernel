/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * venice_cellular_dt.h -- Verified SM8950 ("venice" / Xiaomi 18) modem,
 * SMP2P, GLINK/QRTR, RMTFS, memshare, and IPA3 hardware constants extracted
 * strictly offline from inputs/xiaomi/dt/vendor_boot-0-merged.dts.
 */
#ifndef VENICE_CELLULAR_DT_H
#define VENICE_CELLULAR_DT_H

#include <stdint.h>

/* ---- Reserved Memory Carveouts (no-map unless noted) ---- */
#define VENICE_MPSS_MEM_PA              0x89e00000ULL
#define VENICE_MPSS_MEM_SIZE            0x0e600000ULL   /* 230 MiB */

#define VENICE_MPSS_DTB_MEM_PA          0x98400000ULL
#define VENICE_MPSS_DTB_MEM_SIZE        0x00080000ULL   /* 512 KiB */

#define VENICE_DSM_PART1_MEM_PA         0x83500000ULL
#define VENICE_DSM_PART1_MEM_SIZE       0x05180000ULL   /* 81.5 MiB */

#define VENICE_DSM_PART2_MEM_PA         0x88680000ULL
#define VENICE_DSM_PART2_MEM_SIZE       0x01700000ULL   /* 23 MiB */

#ifndef VENICE_IPA_FW_MEM_PA
#define VENICE_IPA_FW_MEM_PA            0x99580000ULL
#endif
#ifndef VENICE_IPA_FW_MEM_SIZE
#define VENICE_IPA_FW_MEM_SIZE          0x00010000ULL   /* 64 KiB */
#endif

#ifndef VENICE_IPA_GSI_MEM_PA
#define VENICE_IPA_GSI_MEM_PA           0x99590000ULL
#endif
#ifndef VENICE_IPA_GSI_MEM_SIZE
#define VENICE_IPA_GSI_MEM_SIZE         0x0000c000ULL   /* 48 KiB */
#endif

#define VENICE_SYSTEM_CMA_SIZE          0x02400000ULL   /* 36 MiB, reusable */
#define VENICE_QMC_DMA_SIZE             0x01000000ULL   /* 16 MiB, reusable */

/* ---- Shared Memory (SMEM) (qcom,smem @ line 511) ---- */
#define VENICE_SMEM_PHYS_PA             0x82700000ULL
#define VENICE_SMEM_SIZE                0x00400000u     /* 4 MiB */
#define VENICE_SMEM_HWLOCK_ID           3u              /* hwlocks = <0x18 0x03> */

/* ---- Modem PAS Remoteproc (qcom,pebble-modem-pas @ line 17758) ---- */
#define VENICE_MPSS_REG_PA              0x04000000ULL
#define VENICE_MPSS_REG_SIZE            0x00010000ULL
#define VENICE_MPSS_FW_MAIN             "modem.mdt"
#define VENICE_MPSS_FW_DTB              "modem_dtb.mdt"
/* Note: vendor_boot-0-merged.dts omits qcom,pas-id on remoteproc-mss@04000000;
 * both PAS IDs and DSM MP_ASSIGN descriptors are defined in stock vendor_dlkm
 * qcom_q6v5_pas.ko (pebble_mpss_resource @ .rodata+32296):
 *   pas_id = 4 ("modem.mdt"), dtb_pas_id = 38 (0x26, "modem_dtb.mdt"),
 *   crash_reason_smem = 421, minidump_id = 3,
 *   region_assign_idx = 3, count = 2 (dsm_part1 + dsm_part2), vmid = 15 (MSS_MSA). */
#define VENICE_MPSS_PAS_ID              4u
#define VENICE_MPSS_PAS_ID_IN_DTS       0u
#define VENICE_MPSS_DTB_PAS_ID          38u             /* 0x26 (pebble_mpss_resource) */
#define VENICE_MPSS_CRASH_REASON_SMEM   421u
#define VENICE_MPSS_MINIDUMP_ID         3u
/* Read-only DTS power-rail metadata (ZERO PMIC mutations allowed). */
#define VENICE_MPSS_CX_LVL              0x180u          /* 384 (pmh0110_f_s5_level) */
#define VENICE_MPSS_CX_UA               100000u
#define VENICE_MPSS_MX_LVL              0x180u          /* 384 (pmh0110_i_s7_level) */
#define VENICE_MPSS_MX_UA               100000u

/* ---- SCM PAS & MP_ASSIGN Call Convention (matches HakiOS board/scm.h & qcom-scm.ko) ---- */
#define VENICE_SCM_FAST                 (1ULL << 31)
#define VENICE_SCM_64                   (1ULL << 30)
#define VENICE_SCM_SIP                  (2ULL << 24)
#define VENICE_SCM_CALL(svc, cmd)       (((uint64_t)(svc) << 8) | (uint64_t)(cmd))
#define VENICE_SCM_IS_CALL_AVAILABLE    VENICE_SCM_CALL(6u, 1u)
#define VENICE_SCM_PAS_INIT_IMAGE       VENICE_SCM_CALL(2u, 1u)
#define VENICE_SCM_PAS_MEM_SETUP        VENICE_SCM_CALL(2u, 2u)
#define VENICE_SCM_PAS_AUTH_AND_RESET   VENICE_SCM_CALL(2u, 5u)
#define VENICE_SCM_PAS_SHUTDOWN         VENICE_SCM_CALL(2u, 6u)
#define VENICE_SCM_PAS_IS_SUPPORTED     VENICE_SCM_CALL(2u, 7u)
#define VENICE_SCM_MP_ASSIGN            VENICE_SCM_CALL(0x0cu, 0x16u)
#define VENICE_SCM_ONE_VALUE            1ULL
#define VENICE_SCM_THREE_VALUES         3ULL
#define VENICE_SCM_VALUE_AND_BUFFER     (2ULL | (2ULL << 6))

/* TrustZone Memory Protection VMIDs & permissions for DSM regions */
#define VENICE_SCM_VMID_HLOS            3u
#define VENICE_SCM_VMID_MSS_MSA         15u
#define VENICE_SCM_PERM_RO              4u
#define VENICE_SCM_PERM_RW              6u
#define VENICE_SCM_PERM_RWX             7u

/* ---- IPCC, SMP2P, and GLINK/QRTR Edge (lines 7840, 17296, 17780) ---- */
#define VENICE_IPCC_MPROC_PA            0x01106000ULL
#define VENICE_IPCC_MPROC_SIZE          0x00001000ULL
#define VENICE_IPCC_ESPI                0x136u          /* 310 -> INTID 4406 */
#define VENICE_IPCC_INTID               (4096u + VENICE_IPCC_ESPI)
#define VENICE_IPCC_SEND_OFF            0x0cu
#define VENICE_IPCC_RECV_OFF            0x10u
#define VENICE_IPCC_ENABLE_OFF          0x14u
#define VENICE_IPCC_DISABLE_OFF         0x18u
#define VENICE_IPCC_CLEAR_OFF           0x1cu
#define VENICE_IPCC_NOBODY              0xffffffffu

#define VENICE_MPSS_REMOTE_PID          1u
#define VENICE_AP_LOCAL_PID             0u
#define VENICE_MPSS_IPCC_CLIENT         2u
#define VENICE_MPSS_GLINK_SIGNAL        0u
#define VENICE_MPSS_SMP2P_SIGNAL        2u

/* DTS qcom,smp2p-modem: qcom,smem = <0x1b3 0x1ac> = <435 428>.
 * Matches HakiOS mpss.c / venice_adsp_pil.h: first item (435) is remote->AP
 * ("THEIRS", modem out / slave-kernel), second item (428) is AP->remote
 * ("OURS", modem in / master-kernel). Keep legacy names for compatibility. */
#define VENICE_MPSS_SMP2P_SMEM_OUT      435u            /* 0x1b3 (modem out -> AP) */
#define VENICE_MPSS_SMP2P_SMEM_IN       428u            /* 0x1ac (AP -> modem in) */
#define VENICE_MPSS_SMP2P_SMEM_THEIRS   435u            /* 0x1b3 */
#define VENICE_MPSS_SMP2P_SMEM_OURS     428u            /* 0x1ac */
#define VENICE_MPSS_GLINK_DESC_ITEM     478u
#define VENICE_MPSS_GLINK_CH_QRTR       "IPCRTR"
#define VENICE_MPSS_GLINK_CH_DS         "DS"

#define VENICE_SMP2P_MAGIC              0x504d5324u     /* "$SMP" */
#define VENICE_SMP2P_VERSION            1u
#define VENICE_SMP2P_RESTART_ACKS       1u
#define VENICE_SMP2P_RESTART_DONE       (1u << 0)
#define VENICE_SMP2P_RESTART_ACK        (1u << 1)
#define VENICE_SMP2P_MAX_ENTRIES        16u

/* SMP2P modem in-bits (slave-kernel phandle 0x243) */
#define VENICE_MPSS_SMP2P_IN_FATAL      0u
#define VENICE_MPSS_SMP2P_IN_READY      1u
#define VENICE_MPSS_SMP2P_IN_HANDOVER   2u
#define VENICE_MPSS_SMP2P_IN_STOP_ACK   3u
#define VENICE_MPSS_SMP2P_IN_SHUTDOWN   7u

/* SMP2P modem out-bits (master-kernel phandle 0x244) */
#define VENICE_MPSS_SMP2P_OUT_STOP      0u

/* Modem WDOG interrupt: <intc 0x02 0x148 0x01> = GIC_ESPI #328 EDGE_RISING */
#define VENICE_MPSS_WDOG_ESPI           0x148u
#define VENICE_MPSS_WDOG_INTID          (4096u + VENICE_MPSS_WDOG_ESPI)

/* ---- RMTFS Shared Memory Carveout (qcom,rmtfs_sharedmem@0 @ line 20604) ---- */
#define VENICE_RMTFS_CARVEOUT_SIZE      0x00680000u     /* 6.5 MiB */
#define VENICE_RMTFS_CLIENT_ID          1u

/* ---- IPA v5+/v1b Hardware (qcom,ipa@3e00000 @ line 44085) ---- */
#define VENICE_IPA_REG_PA               0x03e00000ULL
#ifndef VENICE_IPA_REG_SIZE
#define VENICE_IPA_REG_SIZE             0x000ec000ULL
#endif
#define VENICE_IPA_GSI_REG_PA           0x03e00000ULL
#define VENICE_IPA_GSI_REG_SIZE         0x00100000ULL
#ifndef VENICE_IPA_CFG_OFFSET
#define VENICE_IPA_CFG_OFFSET           0x00114000u
#endif
#define VENICE_IPA_HW_VER               0x1bu           /* DT qcom,ipa-hw-ver */
#ifndef VENICE_IPA_PAS_ID
#define VENICE_IPA_PAS_ID               15u             /* 0x0f (ipa_fws) */
#endif
#ifndef VENICE_IPA_FW_NAME
#define VENICE_IPA_FW_NAME              "ipa_fws"
#endif
#ifndef VENICE_IPA_BLOCK_SIZE
#define VENICE_IPA_BLOCK_SIZE           0x00200000u     /* 2 MiB */
#endif

/* IPA & GSI interrupts (GICv3.1 ESPI!) */
#define VENICE_IPA_IRQ_ESPI             0x2cfu          /* 719 -> INTID 4815 */
#ifndef VENICE_IPA_IRQ_INTID
#define VENICE_IPA_IRQ_INTID            (4096u + VENICE_IPA_IRQ_ESPI)
#endif
#define VENICE_GSI_IRQ_ESPI             0x1f0u          /* 496 -> INTID 4592 */
#ifndef VENICE_GSI_IRQ_INTID
#define VENICE_GSI_IRQ_INTID            (4096u + VENICE_GSI_IRQ_ESPI)
#endif

/* APPS SMMU (qcom,qsmmu-v500 @ 0x2e00000, phandle 0x22) IPA Context Bank SIDs */
#define VENICE_APPS_SMMU_PA             0x02e00000ULL
#define VENICE_APPS_SMMU_SIZE           0x00100000ULL
#define VENICE_IPA_SMMU_AP_SID          0x01c0u
#define VENICE_IPA_SMMU_WLAN_SID        0x01c1u
#define VENICE_IPA_SMMU_UC_SID          0x01c2u
#define VENICE_IPA_SMMU_11AD_SID        0x01c4u
#define VENICE_IPA_DMA_POOL_BASE        0x20000000u
#define VENICE_IPA_DMA_POOL_SIZE        0x20000000u
#define VENICE_IPA_Q6_SMEM_SIZE         0x00019000u

/* Memshare client IDs (qcom,memshare @ line 17076) */
#define VENICE_MEMSHARE_GPS_ID          0u
#define VENICE_MEMSHARE_DIAG_ID         1u
#define VENICE_MEMSHARE_FTM_ID          2u
#define VENICE_MEMSHARE_QMC_DMA_ID      5u
#define VENICE_MEMSHARE_QMC_CMA_ID      6u
#define VENICE_MEMSHARE_IMS1_ID         7u
#define VENICE_MEMSHARE_IMS2_ID         8u

#endif /* VENICE_CELLULAR_DT_H */
