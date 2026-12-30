/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * venice_ipa_v8.h -- Qualcomm IPA v7.0 (SM8950 hw_ver=0x1b, Table 25,
 * 0x03e00000, PAS ID 15 "ipa_fws") + GSI v3.0+ (gsi_ver=0x0f, EE0=+0x18000,
 * stride=0x12000) DMA TRE/Event ring engine (ESPI 4592 / 4815) +
 * global conflict-free APPS SMMU partition (SMR[22..25], CB[22..25],
 * SIDs 0x01c0/0x01c1/0x01c2/0x01c4 via venice_smmu_global_map.h) +
 * QMAP v5 TX/RX demux + real XNU ifnet_allocate/ifnet_attach adapter for
 * pdp_ip0 (mux_id=1) & pdp_ip1 (mux_id=2) + venice_ipa_link.h ABI v1 wiring
 * into p4-conn-v7 + /dev/hakios_cellular & dynamic sysctl bridge.
 *
 * v8 fixes:
 *   - Root-cause fix for r1362/r1363/r1375/r1376 early reboot (42.1..42.7s,
 *     cdc_bytes=0 B): hakios_cellular_kbridge.c no longer calls
 *     sysctl_register_oid() on immutable __DATA_CONST _sysctl__kern_hakios_children
 *     (no OID_MUTABLE_ANCHOR); falls back to mutable kern.hakios_cellular.*
 *     under _sysctl__kern_children -> _sysctl__kern_children_mutable.
 *   - All 9 SM8950 IPA v7.0 (hw_ver=0x1b, Table 25) + GSI v3.0+ (gsi_ver=0x0f)
 *     silicon fixes (BUG-IPA-01..09) verified against stock ipam.ko & gsim.ko.
 *   - mode=1 apps_smmu@0x02e00000 audit restricted to strictly 16 KiB-aligned
 *     0x4000 GR0+GR1 window (SCR0/IDR0/IDR1/SMR/S2CR/CBAR/CBA2R); ZERO blind
 *     CB[22..25].SCTLR reads in mode=1 RO probe.
 *   - Retains v7 ipa_clk=off gate: ZERO IPA_CFG/GSI MMIO reads/writes unless
 *     mode>=2 && ipa_clk_gate_verified && GDSC PWR_ON(bit31)==1 && CBCR CLK_OFF(bit31)==0.
 *   - /dev/hakios_cellular starts whenever cellular>=1 (even when cellular_ipa==0).
 *   - Exported symbol _hakios_p4_ipa_v6_probe_start (+ quiesce/attach) kept
 *     compatible with bsd_init_v5/v6.
 */
#ifndef _VENICE_IPA_V9_H_
#define _VENICE_IPA_V9_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hakios_cell_kabi.h"
#include "venice_ipa_link.h"
#include "venice_smmu_global_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Error codes (errno-aligned negative ints, matching p4-conn-v5/v6)
 * ========================================================================= */
#define IPA_OK                      0
#define IPA_ENOENT                  (-2)
#define IPA_EIO                     (-5)
#define IPA_EBUSY                   (-16)
#define IPA_EINVAL                  (-22)
#define IPA_ENOSPC                  (-28)
#define IPA_EROFS                   (-30)
#define IPA_EPROTO                  (-71)
#define IPA_EBADMSG                 (-74)
#define IPA_EOPNOTSUPP              (-95)
#define IPA_ESTATE                  (-107)
#define IPA_ETIMEDOUT               (-110)

/* =========================================================================
 * 2. [DT] SM8950 ("venice") Hardware Constants (vendor_boot-{0,1}-merged.dtb)
 * ========================================================================= */
#define VENICE_GIC_ESPI_BASE        4096u
#define VENICE_IPA_ESPI(n)          (VENICE_GIC_ESPI_BASE + (n))

#define VENICE_IPA_BASE_PA          0x03e00000ULL
#define VENICE_IPA_REG_SIZE         0x000ec000u
#define VENICE_IPA_GSI_BASE_PA      0x03e00000ULL
#define VENICE_IPA_GSI_SIZE         0x00100000u
#define VENICE_IPA_CFG_OFFSET       0x00114000u
#define VENICE_IPA_CFG_BASE_PA      (VENICE_IPA_BASE_PA + VENICE_IPA_CFG_OFFSET)
#define VENICE_IPA_BLOCK_SIZE       0x00200000u
#define VENICE_IPA_HW_VER_DT        0x1bu
#define VENICE_IPA_HW_MODE_DT       0x00u
#define VENICE_IPA_EE_DT            0x00u

/* GICv3.1 Extended SPIs (DT type=0x02, flags=0x04 LEVEL_HIGH) */
#define VENICE_IPA_IRQ_ESPI_NUM     0x2cfu          /* 719 */
#define VENICE_IPA_IRQ_INTID        VENICE_IPA_ESPI(VENICE_IPA_IRQ_ESPI_NUM) /* 4815 */
#define VENICE_GSI_IRQ_ESPI_NUM     0x1f0u          /* 496 */
#define VENICE_GSI_IRQ_INTID        VENICE_IPA_ESPI(VENICE_GSI_IRQ_ESPI_NUM) /* 4592 */

/* /soc/qcom,ipa_fws + ipa_hw.pas-ids / memory-regions=<0x3a4> */
#define VENICE_IPA_PAS_ID           15u             /* 0x0f */
#define VENICE_IPA_FW_NAME          "ipa_fws"
#define VENICE_IPA_FW_MEM_PA        0x99580000ULL   /* 64 KiB, no-map */
#define VENICE_IPA_FW_MEM_SIZE      0x00010000u
#define VENICE_IPA_GSI_MEM_PA       0x99590000ULL   /* 48 KiB, no-map */
#define VENICE_IPA_GSI_MEM_SIZE     0x0000c000u

/* /soc/apps-smmu@2e00000 (qcom,qsmmu-v500) -- global conflict-free map */
#define VENICE_IPA_SMMU_PA          VENICE_APPS_SMMU_PHYS
#define VENICE_IPA_SMMU_SIZE        ((uint32_t)VENICE_APPS_SMMU_SIZE)
#define VENICE_IPA_SMMU_GR_MAP_SIZE 0x00004000u     /* 16 KiB-aligned GR0+GR1 window for mode=1 RO probe */
#define VENICE_IPA_SMMU_SID_AP      0x01c0u         /* SMR[22], CB[22] */
#define VENICE_IPA_SMMU_SID_WLAN    0x01c1u         /* SMR[23], CB[23] */
#define VENICE_IPA_SMMU_SID_UC      0x01c2u         /* SMR[24], CB[24] */
#define VENICE_IPA_SMMU_SID_11AD    0x01c4u         /* SMR[25], CB[25] */
#define VENICE_IPA_SMMU_SID_MASK    0x0000u
#define VENICE_IPA_SMMU_SID_COUNT   4u
#define VENICE_IPA_SMMU_HANDOFF_SID 0x0400u
#define VENICE_IPA_SMMU_HANDOFF_CNT 2u
#define VENICE_IPA_SMMU_DMA_POOL_PA 0x20000000ULL
#define VENICE_IPA_SMMU_DMA_POOL_SZ 0x20000000u
#define VENICE_IPA_SMMU_Q6_SMEM_SZ  0x00019000u
#define VENICE_IPA_SMMU_EXTRA_PA    0x14683000ULL
#define VENICE_IPA_SMMU_EXTRA_SZ    0x00002000u

#define VENICE_IPA_SMMU_SMR_BASE    VSMMU_APPS_IPA_SMR_BASE /* 22 */
#define VENICE_IPA_SMMU_SMR_CNT     VSMMU_APPS_IPA_SMR_CNT  /* 4  */
#define VENICE_IPA_SMMU_CB_BASE     VSMMU_APPS_IPA_CB_BASE  /* 22 */
#define VENICE_IPA_SMMU_CB_CNT      VSMMU_APPS_IPA_CB_CNT   /* 4  */
#define VENICE_IPA_SMMU_MAX_SMRS    VENICE_APPS_SMMU_NUM_SMRS /* 140 */
#define VENICE_IPA_SMMU_MAX_CBS     VENICE_APPS_SMMU_NUM_CBS  /* 87  */
#define VENICE_IPA_SMMU_PAGE_SZ_4K  0x1000u
#define VENICE_IPA_SMMU_PAGE_SZ_64K 0x10000u
#define VENICE_IPA_SMMU_L1_SHIFT    30u
#define VENICE_IPA_SMMU_L2_SHIFT    21u
#define VENICE_IPA_SMMU_L3_SHIFT    12u
#define VENICE_IPA_SMMU_MAX_MAP_PGS 64u

/* =========================================================================
 * 3. [STOCK-KO] SM8950 IPA hw_ver=0x1b (IPA v7.0, Table 25) Register Offsets
 *    (relative to ipa_cfg_base = 0x03e00000 + 0x00114000 = 0x03f14000)
 *    Verified directly against stock ipam.ko ipahal_reg_objs[0x1b].
 * ========================================================================= */
#define IPA_V5_REG_FLAVOR_0             0x0000u
#define IPA_V5_REG_COMP_HW_VERSION      0x0040u
#define IPA_V5_REG_VERSION              0x0044u
#define IPA_V5_REG_COMP_CFG             0x0048u
#define IPA_V5_REG_CLKON_CFG            0x0050u
#define IPA_V5_REG_ROUTE                0x0054u
#define IPA_V5_REG_SHARED_MEM_SIZE      0x005cu
#define IPA_V5_REG_QSB_MAX_WRITES       0x0070u
#define IPA_V5_REG_QSB_MAX_READS        0x0074u
#define IPA_V5_REG_STATE_TX0            0x00b4u
#define IPA_V5_REG_STATE_AGGR_ACT_N(k)  (0x0120u + 4u * (k))
#define IPA_V5_REG_STATE_AGGR_ACT       IPA_V5_REG_STATE_AGGR_ACT_N(0u)
#define IPA_V5_REG_FILT_ROUT_CACHE_FLSH 0x0404u
#define IPA_V5_REG_IPA_TX_CFG           0x0488u
#define IPA_V5_REG_IDLE_IND_CFG         0x04a8u
#define IPA_V5_REG_QTIME_TS_CFG         0x04acu
#define IPA_V5_REG_TIMERS_XO_DIV        0x04b0u
#define IPA_V5_REG_TIMERS_PULSE         0x04b4u

/* Endpoint registers (hw_ver=0x1b base = 0x1000, stride = 0x100) */
#define IPA_V5_ENDP_BASE                0x1000u
#define IPA_V5_ENDP_STRIDE              0x0100u
#define IPA_V5_REG_ENDP_CTRL(n)         (IPA_V5_ENDP_BASE + 0x0000u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_CTRL_SCND(n)    (IPA_V5_ENDP_BASE + 0x0004u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_CFG(n)          (IPA_V5_ENDP_BASE + 0x0008u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_HDR(n)          (IPA_V5_ENDP_BASE + 0x0010u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_HDR_EXT(n)      (IPA_V5_ENDP_BASE + 0x0014u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_HDR_META_MSK(n) (IPA_V5_ENDP_BASE + 0x0018u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_HDR_META(n)     (IPA_V5_ENDP_BASE + 0x001cu + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_MODE(n)         (IPA_V5_ENDP_BASE + 0x0020u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_AGGR(n)         (IPA_V5_ENDP_BASE + 0x0024u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_HOL_EN(n)       (IPA_V5_ENDP_BASE + 0x002cu + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_HOL_TIMER(n)    (IPA_V5_ENDP_BASE + 0x0030u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_DEAGGR(n)       (IPA_V5_ENDP_BASE + 0x0034u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_RSRC_GRP(n)     (IPA_V5_ENDP_BASE + 0x0038u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_SEQ(n)          (IPA_V5_ENDP_BASE + 0x003cu + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_STATUS(n)       (IPA_V5_ENDP_BASE + 0x0040u + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_FILT_CACHE(n)   (IPA_V5_ENDP_BASE + 0x005cu + IPA_V5_ENDP_STRIDE * (n))
#define IPA_V5_REG_ENDP_ROUT_CACHE(n)   (IPA_V5_ENDP_BASE + 0x0060u + IPA_V5_ENDP_STRIDE * (n))

/* EE interrupt registers (hw_ver=0x1b base = 0x1b008, EE stride = 0x1000) */
#define IPA_V5_REG_IRQ_STTS(ee)         (0x1b008u + 0x1000u * (ee))
#define IPA_V5_REG_IRQ_EN(ee)           (0x1b00cu + 0x1000u * (ee))
#define IPA_V5_REG_IRQ_CLR(ee)          (0x1b010u + 0x1000u * (ee))
#define IPA_V5_REG_IRQ_UC(ee)           (0x1b01cu + 0x1000u * (ee))
#define IPA_V5_REG_SUSPEND_IRQ_EN(ee,k) (0x1b050u + 0x1000u * (ee) + 4u * (k))
#define IPA_V5_REG_SUSPEND_IRQ_CLR(ee,k) (0x1b070u + 0x1000u * (ee) + 4u * (k))

#define IPA_V5_COMP_CFG_ENABLE          (1u << 0)
/* ipa3_get_num_pipes on hw_ver >= 0x15 reads full 8-bit FLAVOR_0[7:0] */
#define IPA_V5_FLAVOR0_MAX_PIPES(v)     ((v) & 0xffu)

/* SM8950 hw_ver=0x1b Table-25 hardwired APPS EE0 pipe & GSI channel map */
#define VENICE_IPA_EP_AP_WAN_TX         2u      /* IPA_CLIENT_APPS_WAN_PROD */
#define VENICE_IPA_EP_AP_CMD_TX         11u     /* IPA_CLIENT_APPS_CMD_PROD */
#define VENICE_IPA_EP_AP_WAN_COAL_RX    20u     /* IPA_CLIENT_APPS_WAN_COAL_CONS */
#define VENICE_IPA_EP_AP_WAN_RX         21u     /* IPA_CLIENT_APPS_WAN_CONS */

#define VENICE_GSI_CH_AP_WAN_TX         0u      /* EE0 ch 0 -> IPA ep 2 */
#define VENICE_GSI_CH_AP_CMD_TX         1u      /* EE0 ch 1 -> IPA ep 11 (TX cmd, NOT RX!) */
#define VENICE_GSI_CH_AP_WAN_COAL_RX    11u     /* EE0 ch 11 -> IPA ep 20 */
#define VENICE_GSI_CH_AP_WAN_RX         12u     /* EE0 ch 12 -> IPA ep 21 */

/* Qualcomm GCC GDSC PWR_ON & CBCR CLK_OFF architectural bits.
 * NOTE: SM8950 ipa_gdsc / gcc_ipa_clk offsets are NOT confirmed in
 * vendor_boot-0-merged.dts (ipa@3e00000 uses rpmhcc <0x23d 0x0c>, no
 * power-domains). Mode 1 never touches IPA_CFG/GSI MMIO. */
#define VENICE_IPA_GDSC_PWR_ON_BIT      (1u << 31)
#define VENICE_IPA_CBCR_CLK_OFF_BIT     (1u << 31)

/* =========================================================================
 * 4. [STOCK-KO] SM8950 GSI gsi_ver=0x0f (GSI v3.0+) Register Offsets
 *    (relative to gsi_base = 0x03e00000)
 *    Verified directly against stock gsim.ko gsihal_reg_objs[0x0f].
 * ========================================================================= */
#define GSI_V5_HW_VER_SM8950            0x0fu
#define GSI_V5_EE_BASE_DEFAULT          0x00018000u     /* EE0 = +0x18000 */
#define GSI_V5_EE_STRIDE                0x00012000u     /* 72 KiB per EE */
#define GSI_V5_EE_OFF(ee_base, ee)      ((ee_base) + GSI_V5_EE_STRIDE * (ee))

#define GSI_V5_CH_CNTXT(b, k, r)        ((b) + 0x00000u + 0x80u * (k) + 4u * (r))
#define GSI_V5_CH_QOS(b, k)             ((b) + 0x00048u + 0x80u * (k))
#define GSI_V5_CH_SCRATCH(b, k, s)      ((b) + 0x0004cu + 0x80u * (k) + 4u * (s))

#define GSI_V5_EV_CNTXT(b, e, r)        ((b) + 0x08000u + 0x80u * (e) + 4u * (r))
#define GSI_V5_EV_SCRATCH(b, e, s)      ((b) + 0x08048u + 0x80u * (e) + 4u * (s))

#define GSI_V5_CH_DB_LO(b, k)           ((b) + 0x10000u + 0x08u * (k))
#define GSI_V5_CH_DB_HI(b, k)           (GSI_V5_CH_DB_LO((b), (k)) + 4u)
#define GSI_V5_EV_DB_LO(b, e)           ((b) + 0x10800u + 0x08u * (e))
#define GSI_V5_EV_DB_HI(b, e)           (GSI_V5_EV_DB_LO((b), (e)) + 4u)

#define GSI_V5_STATUS(b)                ((b) + 0x11000u)
#define GSI_V5_CH_CMD(b)                ((b) + 0x11008u)
#define GSI_V5_EV_CH_CMD(b)             ((b) + 0x11010u)
#define GSI_V5_GENERIC_CMD(b)           ((b) + 0x11018u)
#define GSI_V5_TYPE_IRQ(b)              ((b) + 0x11080u)
#define GSI_V5_TYPE_IRQ_MSK(b)          ((b) + 0x11088u)

/* Banked channel / event / IEOB IRQ registers (bank stride = 0x24) */
#define GSI_V5_IRQ_BANK_STRIDE          0x24u
#define GSI_V5_SRC_CH_IRQ_K(b, k)       ((b) + 0x11090u + GSI_V5_IRQ_BANK_STRIDE * (k))
#define GSI_V5_SRC_CH_IRQ_MSK_K(b, k)   ((b) + 0x11094u + GSI_V5_IRQ_BANK_STRIDE * (k))
#define GSI_V5_SRC_CH_IRQ_CLR_K(b, k)   ((b) + 0x11098u + GSI_V5_IRQ_BANK_STRIDE * (k))
#define GSI_V5_SRC_EV_IRQ_K(b, k)       ((b) + 0x1109cu + GSI_V5_IRQ_BANK_STRIDE * (k))
#define GSI_V5_SRC_EV_IRQ_MSK_K(b, k)   ((b) + 0x110a0u + GSI_V5_IRQ_BANK_STRIDE * (k))
#define GSI_V5_SRC_EV_IRQ_CLR_K(b, k)   ((b) + 0x110a4u + GSI_V5_IRQ_BANK_STRIDE * (k))
#define GSI_V5_SRC_IEOB_IRQ_K(b, k)     ((b) + 0x110a8u + GSI_V5_IRQ_BANK_STRIDE * (k))
#define GSI_V5_SRC_IEOB_MSK_K(b, k)     ((b) + 0x110acu + GSI_V5_IRQ_BANK_STRIDE * (k))
#define GSI_V5_SRC_IEOB_CLR_K(b, k)     ((b) + 0x110b0u + GSI_V5_IRQ_BANK_STRIDE * (k))

#define GSI_V5_SRC_CH_IRQ(b)            GSI_V5_SRC_CH_IRQ_K((b), 0u)
#define GSI_V5_SRC_CH_IRQ_MSK(b)        GSI_V5_SRC_CH_IRQ_MSK_K((b), 0u)
#define GSI_V5_SRC_CH_IRQ_CLR(b)        GSI_V5_SRC_CH_IRQ_CLR_K((b), 0u)
#define GSI_V5_SRC_EV_IRQ(b)            GSI_V5_SRC_EV_IRQ_K((b), 0u)
#define GSI_V5_SRC_EV_IRQ_MSK(b)        GSI_V5_SRC_EV_IRQ_MSK_K((b), 0u)
#define GSI_V5_SRC_EV_IRQ_CLR(b)        GSI_V5_SRC_EV_IRQ_CLR_K((b), 0u)
#define GSI_V5_SRC_IEOB_IRQ(b)          GSI_V5_SRC_IEOB_IRQ_K((b), 0u)
#define GSI_V5_SRC_IEOB_MSK(b)          GSI_V5_SRC_IEOB_MSK_K((b), 0u)
#define GSI_V5_SRC_IEOB_CLR(b)          GSI_V5_SRC_IEOB_CLR_K((b), 0u)

#define GSI_V5_GLOB_IRQ_STTS(b)         ((b) + 0x11200u)
#define GSI_V5_GLOB_IRQ_EN(b)           ((b) + 0x11204u)
#define GSI_V5_GLOB_IRQ_CLR(b)          ((b) + 0x11208u)
#define GSI_V5_IRQ_STTS(b)              ((b) + 0x1120cu)
#define GSI_V5_IRQ_EN(b)                ((b) + 0x11210u)
#define GSI_V5_IRQ_CLR(b)               ((b) + 0x11214u)
#define GSI_V5_CNTXT_INTSET(b)          ((b) + 0x11220u)
#define GSI_V5_MSI_BASE_LSB(b)          ((b) + 0x11230u)
#define GSI_V5_MSI_BASE_MSB(b)          ((b) + 0x11234u)
#define GSI_V5_ERROR_LOG(b)             ((b) + 0x11240u)
#define GSI_V5_ERROR_LOG_CLR(b)         ((b) + 0x11244u)

#define GSI_STATUS_ENABLED              (1u << 0)

#define GSI_CNTXT_0                     0u
#define GSI_CNTXT_1_R_LENGTH            1u
#define GSI_CNTXT_2_R_BASE_LSB          2u
#define GSI_CNTXT_3_R_BASE_MSB          3u
#define GSI_CNTXT_4_RP_LSB              4u
#define GSI_CNTXT_5_RP_MSB              5u
#define GSI_CNTXT_6_WP_LSB              6u
#define GSI_CNTXT_7_WP_MSB              7u

/* GSI hardware transfer direction (gsim.ko gsi_chan_dir):
 *   0 = FROM_GSI / INBOUND  (IPA -> AP RX)
 *   1 = TO_GSI   / OUTBOUND (AP -> IPA TX) */
#define GSI_CH_DIR_INBOUND              0u
#define GSI_CH_DIR_OUTBOUND             1u
#define GSI_CH_PROTO_GPI                1u

/* CH_CNTXT_0 & CH_CNTXT_1 fields (gsireg_construct_ch_k_cntxt_{0,1}_v3_0, gsi_ver >= 0x0a) */
#define GSI_CH_CNTXT0_PROTO_SHIFT       0u      /* [6:0] CHTYPE_PROTOCOL */
#define GSI_CH_CNTXT0_PROTO_MASK        0x7fu
#define GSI_CH_CNTXT0_DIR_SHIFT         7u      /* [7] CHTYPE_DIR: 0=RX (IPA->AP), 1=TX (AP->IPA) */
#define GSI_CH_CNTXT0_STATE_SHIFT       20u     /* [23:20] CHSTATE */
#define GSI_CH_CNTXT0_STATE_MASK        0x0fu
#define GSI_CH_CNTXT0_ESIZE_SHIFT       24u     /* [31:24] ELEMENT_SIZE (16) */

#define GSI_CH_CNTXT1_RLEN_MASK         0x00ffffffu /* [23:0] R_LENGTH */
#define GSI_CH_CNTXT1_ERINDEX_SHIFT     24u         /* [31:24] ERINDEX (ev_id moved to CNTXT_1!) */

/* EV_CNTXT_0 & EV_CNTXT_1 fields (gsireg_construct_ev_ch_k_cntxt_{0,1}_v3_0) */
#define GSI_EV_CNTXT0_TYPE_SHIFT        0u      /* [6:0] CHTYPE (1 = GPI_EV) */
#define GSI_EV_CNTXT0_INTYPE_SHIFT      16u     /* [19:16] INTYPE (1 = IRQ) */
#define GSI_EV_CNTXT0_STATE_SHIFT       20u     /* [23:20] EVCHSTATE */
#define GSI_EV_CNTXT0_STATE_MASK        0x0fu
#define GSI_EV_CNTXT0_ESIZE_SHIFT       24u     /* [31:24] ELEMENT_SIZE (16) */
#define GSI_EV_CNTXT0_SE_SHIFT          GSI_EV_CNTXT0_ESIZE_SHIFT
#define GSI_EV_CNTXT1_RLEN_MASK         0x00ffffffu

#define GSI_CH_CMD_ALLOCATE             0x00u
#define GSI_CH_CMD_START                0x01u
#define GSI_CH_CMD_STOP                 0x02u
#define GSI_CH_CMD_RESET                0x09u
#define GSI_CH_CMD_DE_ALLOC             0x0au
#define GSI_CH_CMD_DB_STOP              0x0bu
#define GSI_CMD_OPCODE_SHIFT            24u

enum gsi_ch_state {
	GSI_CH_STATE_NOT_ALLOCATED = 0x0u,
	GSI_CH_STATE_ALLOCATED     = 0x1u,
	GSI_CH_STATE_STARTED       = 0x2u,
	GSI_CH_STATE_STOPPED       = 0x3u,
	GSI_CH_STATE_STOP_IN_PROC  = 0x4u,
	GSI_CH_STATE_ERROR         = 0xfu
};

struct ipa_gsi_tre {
	uint32_t addr_lo;
	uint32_t addr_hi;
	uint32_t len_resv;
	uint32_t ctrl;
};

/* Event Ring Element (16 bytes, little-endian; verified via gsim.ko gsi_process_evt_re):
 *   bytes  0..7 : uint64_t xfer_ptr
 *   bytes  8..9 : uint16_t len (len_code[15:0])
 *   byte   10   : uint8_t  resvd / imm_data (len_code[23:16])
 *   byte   11   : uint8_t  code / evt_status (len_code[31:24])
 *   bytes 12..13: uint16_t resvd (chid_type[15:0])
 *   byte   14   : uint8_t  re_type (chid_type[23:16]: 0x20=XFER, 0x28=IMMD_CMD)
 *   byte   15   : uint8_t  chid (chid_type[31:24])
 */
struct ipa_gsi_ev_elem {
	uint32_t xfer_ptr_lo;
	uint32_t xfer_ptr_hi;
	uint32_t len_code;      /* [15:0] length, [31:24] completion code */
	uint32_t chid_type;     /* [23:16] event re_type, [31:24] chid */
};

#define GSI_EV_ELEM_LEN(el)         ((uint16_t)((el)->len_code & 0xffffu))
#define GSI_EV_ELEM_CODE(el)        ((uint8_t)(((el)->len_code >> 24) & 0xffu))
#define GSI_EV_ELEM_TYPE(el)        ((uint8_t)(((el)->chid_type >> 16) & 0xffu))
#define GSI_EV_ELEM_CHID(el)        ((uint8_t)(((el)->chid_type >> 24) & 0xffu))
#define GSI_EV_ELEM_MAKE_CHID_TYPE(chid, etype) \
	((((uint32_t)(chid) & 0xffu) << 24) | (((uint32_t)(etype) & 0xffu) << 16))

#define GSI_TRE_TYPE_NOP            0x01u
#define GSI_TRE_TYPE_XFER           0x02u
#define GSI_TRE_TYPE_DMA            0x03u

#define GSI_TRE_FLAG_CHAIN          (1u << 0)
#define GSI_TRE_FLAG_IEOB           (1u << 8)
#define GSI_TRE_FLAG_IEOT           (1u << 9)
#define GSI_TRE_FLAG_BEI            (1u << 10)

/* GSI Event Ring Element re_type (byte 14, verified in gsim.ko gsi_process_evt_re @ 0xe3d8) */
#define GSI_EV_TYPE_XFER_COMP       0x20u
#define GSI_EV_TYPE_IMMD_CMD        0x28u

/* GSI transfer completion status codes (byte 11, verified in ipam.ko ipa_gsi_irq_*_notify_cb) */
#define GSI_EVT_CODE_INVALID        0x00u
#define GSI_EVT_CODE_SUCCESS        0x01u
#define GSI_EVT_CODE_EOT            0x02u
#define GSI_EVT_CODE_EOB            0x04u
#define GSI_EVT_CODE_OVERFLOW       0x10u
#define GSI_EVT_CODE_UNDEF          0x11u

#define IPA_POLL_LIMIT_DEFAULT      1024u
#define IPA_SMMU_TLB_POLL_DEFAULT   256u
#define IPA_GSI_RING_MIN_ELEMS      4u
#define IPA_GSI_RING_MAX_ELEMS      1024u

/* =========================================================================
 * 5. SMMU Page-Table & TCR Constants (register layout from venice_smmu_global_map.h)
 * ========================================================================= */
#define IPA_SMMU_TCR_39             (25u | (1u << 8) | (1u << 10) | (3u << 12) | (1u << 23))
#define IPA_SMMU_TCR2_36            (1u | (1u << 4) | (7u << 15))
#define IPA_SMMU_MAIR0_VAL          0xf404ff44u
#define IPA_SMMU_PTE_ATTR           (3ULL | (1ULL << 6) | (2ULL << 8) | (1ULL << 10) | (1ULL << 11))
#define IPA_SMMU_PTE_TABLE          3ULL

/* =========================================================================
 * 6. SCM / PAS ID 15 ("ipa_fws") Constants
 * ========================================================================= */
#define IPA_SCM_FAST                (1ull << 31)
#define IPA_SCM_64                  (1ull << 30)
#define IPA_SCM_SIP                 (2ull << 24)
#define IPA_SCM_CALL(svc, cmd)      (((uint64_t)(svc) << 8) | (cmd))
#define IPA_SCM_PAS_INIT_IMAGE      (IPA_SCM_64 | IPA_SCM_SIP | IPA_SCM_CALL(2u, 1u))
#define IPA_SCM_PAS_MEM_SETUP       (IPA_SCM_64 | IPA_SCM_SIP | IPA_SCM_CALL(2u, 2u))
#define IPA_SCM_PAS_AUTH_AND_RESET  (IPA_SCM_64 | IPA_SCM_SIP | IPA_SCM_CALL(2u, 5u))
#define IPA_SCM_PAS_SHUTDOWN        (IPA_SCM_64 | IPA_SCM_SIP | IPA_SCM_CALL(2u, 6u))
#define IPA_SCM_PAS_IS_SUPPORTED    (IPA_SCM_64 | IPA_SCM_SIP | IPA_SCM_CALL(2u, 7u))

#define IPA_SCM_ONE_VALUE           1u
#define IPA_SCM_THREE_VALUES        3u
#define IPA_SCM_VALUE_AND_BUFFER    (2u | (2u << 6))
#define IPA_SCM_INTERRUPTED         1
#define IPA_SCM_BUSY                (-12)
#define IPA_SCM_GAVE_UP             (-1000)
#define IPA_SCM_BUSY_TRIES          20u
#define IPA_SCM_BUSY_WAIT_MS        30u
#define IPA_SCM_RESUMES_MAX         (1u << 20)

/* =========================================================================
 * 7. QMAP v5 Wire Constants & XNU PDP ifnet Constants
 * ========================================================================= */
#define IPA_QMAP_HDR_LEN            4u
#define IPA_QMAP_V5_EXT_LEN         4u
#define IPA_QMAP_F_CD               0x80u
#define IPA_QMAP_F_NEXT_HDR         0x40u
#define IPA_QMAP_F_PAD_MASK         0x3fu
#define IPA_QMAP_V5_HDR_COAL        0x00u
#define IPA_QMAP_V5_HDR_CSUM        0x01u
#define IPA_QMAP_V5_CSUM_FLAG       0x80u

#define IPA_QMAP_MUX_PDP0           VENICE_IPA_MUX_DATA_DEFAULT /* 1 */
#define IPA_QMAP_MUX_IMS            VENICE_IPA_MUX_IMS_VOLTE    /* 2 */
#define IPA_QMAP_MUX_MIN            VENICE_IPA_MUX_MIN
#define IPA_QMAP_MUX_MAX            VENICE_IPA_MUX_MAX
#define IPA_QMAP_MAX_AGG_FRAMES     64u
#define IPA_QMAP_DEFAULT_MTU        1500u
#define IPA_QMAP_MIN_MTU            1280u
#define IPA_QMAP_MAX_MTU            1500u
#define IPA_QMAP_TX_BUF_MAX         (IPA_QMAP_MAX_MTU + IPA_QMAP_HDR_LEN + IPA_QMAP_V5_EXT_LEN + 4u)

#define VENICE_PDP_IF_COUNT         2u      /* pdp_ip0 (unit 0), pdp_ip1 (unit 1) */
#define VENICE_PDP_IF_FAMILY_NAME   "pdp_ip"
#define VENICE_PDP_IFNET_FAMILY     15u     /* IFNET_FAMILY_CELLULAR */
#define VENICE_PDP_IFT_CELLULAR     0xffu   /* IFT_CELLULAR */
#define VENICE_PDP_IFF_UP           0x0001u
#define VENICE_PDP_IFF_POINTOPOINT  0x0010u
#define VENICE_PDP_IFF_RUNNING      0x0040u
#define VENICE_PDP_IFF_NOARP        0x0080u

/* =========================================================================
 * 8. Hardware Abstraction Callbacks
 * ========================================================================= */
struct venice_ipa_ops {
	void *ctx;
	uint32_t (*rd32)(void *ctx, uint64_t phys_addr);
	void (*wr32)(void *ctx, uint64_t phys_addr, uint32_t val);
	int (*scm_call)(void *ctx, uint64_t fn, uint64_t args,
			uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *ans);
	void (*cache_clean)(void *ctx, uintptr_t start, uintptr_t end);
	void (*cache_inval)(void *ctx, uintptr_t start, uintptr_t end);
	void (*barrier)(void *ctx);
	void (*delay_ms)(void *ctx, uint32_t ms);
	uint64_t (*virt_to_phys)(void *ctx, const void *va);
	void (*log)(void *ctx, const char *msg);
	/* Optional: check confirmed GDSC PWR_ON (bit31==1) && CBCR CLK_OFF (bit31==0).
	 * NULL => treated as OFF/unverified (ipa_clk=off, zero IPA/GSI MMIO reads). */
	bool (*is_ipa_powered_and_clocked)(void *ctx, uint32_t *gdsc_out, uint32_t *cbcr_out);
};

/* =========================================================================
 * 9. State Structures
 * ========================================================================= */
struct ipa_pas_seg {
	uint64_t paddr;
	uint64_t memsz;
	uint64_t filesz;
	uint32_t flags;
};

struct ipa_pas_state {
	uint32_t pas_id;
	bool     supported_checked;
	bool     supported;
	bool     inited;
	bool     mem_setup_done;
	bool     running;
	bool     xpu_locked;
	bool     shut_down;
	uint64_t carveout_pa;
	uint32_t carveout_sz;
	uint32_t span_4k;
	uint32_t seg_count;
	int      last_rc;
	uint64_t last_ans;
};

struct ipa_smmu_state {
	bool                     probed;
	bool                     bound;
	bool                     restored;
	uint32_t                 page_size;
	uint32_t                 global_pages;
	uint32_t                 num_smrs;
	uint32_t                 num_cbs;
	uint32_t                 scr0;
	uint32_t                 idr0;
	uint32_t                 idr1;
	uint32_t                 sgfsr;
	uint32_t                 cb_fsr;
	uint64_t                 cb_far;
	uint32_t                 cb_fsynr0;
	uint32_t                 smr_idx;
	uint32_t                 cb_idx;
	uint32_t                 bound_sid_count;
	uint16_t                 bound_sids[VENICE_IPA_SMMU_SID_COUNT];
	uint64_t                 tbl_pa;
	uint64_t                 iova_base;
	uint32_t                 mapped_pages;
	struct venice_smmu_lease lease;
	bool                     aux_bound;
	struct venice_smmu_lease aux_lease;
	int                      last_rc;
};

struct ipa_gsi_ev_ring {
	uint8_t  ev_id;
	bool     allocated;
	bool     started;
	struct ipa_gsi_ev_elem *elems;
	uint64_t ring_iova;
	uint32_t num_elems;
	uint32_t ring_bytes;
	uint64_t rp;
	uint64_t wp;
	uint32_t poll_limit;
	uint64_t completions;
	uint64_t errors;
};

struct ipa_gsi_ch_ring {
	uint8_t  ch_id;
	uint8_t  ev_id;
	uint8_t  dir;               /* 0=INBOUND/RX (IPA->AP), 1=OUTBOUND/TX (AP->IPA) */
	bool     allocated;
	bool     started;
	struct ipa_gsi_tre *tres;
	uint64_t ring_iova;
	uint32_t num_elems;
	uint32_t ring_bytes;
	uint64_t rp;
	uint64_t wp;
	uint32_t in_flight;
	uint32_t poll_limit;
	uint64_t submitted;
	uint64_t completed;
	uint64_t full_drops;
	uint64_t wraps;
};

struct ipa_qmap_frame {
	uint8_t        mux_id;
	bool           is_cmd;
	bool           has_v5_csum;
	bool           csum_valid_or_req;
	uint8_t        pad_len;
	uint16_t       wire_pkt_len;
	const uint8_t *payload;
	uint32_t       payload_len;
	uint8_t        ip_version;
};

struct ipa_qmap_demux_stats {
	uint64_t tx_ok;
	uint64_t tx_bytes;
	uint64_t tx_drop_gate;
	uint64_t tx_drop_mtu;
	uint64_t tx_drop_err;
	uint64_t rx_ok;
	uint64_t rx_bytes;
	uint64_t rx_cmd;
	uint64_t rx_drop_gate;
	uint64_t rx_drop_mux;
	uint64_t rx_drop_bad;
};

typedef int (*ipa_ifnet_rx_fn)(void *ctx, uint8_t mux_id,
			       const uint8_t *ip_pkt, uint32_t ip_len,
			       uint8_t ip_ver);

struct ipa_qmap_mux {
	uint8_t                     mux_id;
	uint16_t                    mtu;
	bool                        use_v5_csum;
	bool                        wda_qmap_v5_ready;
	bool                        carrier_up;
	ipa_ifnet_rx_fn             rx_cb;
	void                       *rx_ctx;
	struct ipa_qmap_demux_stats stats;
};

struct venice_ipa_pdp_if_stats {
	uint64_t tx_packets;
	uint64_t tx_bytes;
	uint64_t tx_errors;
	uint64_t tx_drops;
	uint64_t rx_packets;
	uint64_t rx_bytes;
	uint64_t rx_errors;
	uint64_t rx_drops;
};

struct venice_ipa_pdp_if {
	struct venice_ipa_dev         *owner;
	void                          *xnu_ifp; /* opaque ifnet_t in kernel */
	bool                           attached;
	bool                           is_ims;
	uint8_t                        mux_id;
	uint32_t                       unit;
	uint16_t                       mtu;
	uint16_t                       flags;   /* VENICE_PDP_IFF_* */
	char                           ifname[16];
	struct venice_ipa_pdp_if_stats stats;
};

struct venice_ipa_config {
	uint32_t boot_cellular;
	uint32_t boot_cellular_ipa;
	bool     hw_ver_verified;
	bool     ipa_clk_gate_verified;
	uint32_t hw_ver;
	uint32_t ee;
	uint32_t gsi_ee_base_off;
	uint32_t poll_limit;
	uint32_t tlb_poll_limit;
	uint8_t  tx_ch_id;
	uint8_t  rx_ch_id;
	uint8_t  tx_ev_id;
	uint8_t  rx_ev_id;
};

struct venice_ipa_ro_info {
	bool     ipa_clk_on;
	bool     ipa_mmio_probed;
	bool     smmu_cb_sctlr_probed;
	uint32_t ipa_gdsc_val;
	uint32_t ipa_cbcr_val;
	uint32_t ipa_comp_hw_ver;
	uint32_t ipa_version;
	uint32_t ipa_flavor_0;
	uint32_t ipa_max_pipes;
	uint32_t gsi_status;
	uint32_t smmu_scr0;
	uint32_t smmu_idr0;
	uint32_t smmu_idr1;
	uint32_t smmu_sid_matches;
	bool     smmu_handoff_intact;
	uint32_t smmu_ipa_smr[VENICE_IPA_SMMU_SMR_CNT];
	uint32_t smmu_ipa_s2cr[VENICE_IPA_SMMU_SMR_CNT];
	uint32_t smmu_ipa_cbar[VENICE_IPA_SMMU_CB_CNT];
	uint32_t smmu_ipa_cba2r[VENICE_IPA_SMMU_CB_CNT];
	uint32_t smmu_ipa_cb_sctlr[VENICE_IPA_SMMU_CB_CNT];
	bool     pas15_supported;
	int      pas15_rc;
};

struct venice_ipa_dev {
	struct venice_ipa_config         cfg;
	struct venice_ipa_ops            ops;
	struct venice_smmu_global_state *smmu_gstate; /* NULL -> global singleton */
	bool                             initialized;
	bool                             active;
	bool                             ro_probed;
	bool                             quiesced;
	bool                             link_registered;
	uint8_t                         *tx_stage_buf;
	uint32_t                         tx_stage_cap;
	uint64_t                         tx_stage_iova;
	struct venice_ipa_ro_info        ro;
	struct ipa_pas_state             pas;
	struct ipa_smmu_state            smmu;
	struct ipa_gsi_ev_ring           tx_ev;
	struct ipa_gsi_ev_ring           rx_ev;
	struct ipa_gsi_ch_ring           tx_ch;
	struct ipa_gsi_ch_ring           rx_ch;
	struct ipa_qmap_mux              mux_pdp0;
	struct ipa_qmap_mux              mux_ims;
	struct venice_ipa_pdp_if         pdp[VENICE_PDP_IF_COUNT];
	int                              last_rc;
};

/* =========================================================================
 * 10. Public API
 * ========================================================================= */
void venice_ipa_default_config(struct venice_ipa_config *cfg);
int  venice_ipa_eval_gate(uint32_t cellular_arg, uint32_t cellular_ipa_arg);
int  venice_ipa_eval_startup_plan(uint32_t cellular_arg, uint32_t cellular_ipa_arg,
				  bool *start_kbridge_out, int *ipa_mode_out);
bool venice_ipa_check_clk_pwr(const struct venice_ipa_dev *dev, int mode,
			      uint32_t *gdsc_out, uint32_t *cbcr_out);
int  venice_ipa_init(struct venice_ipa_dev *dev,
		     const struct venice_ipa_config *cfg,
		     const struct venice_ipa_ops *ops);
void venice_ipa_set_smmu_global_state(struct venice_ipa_dev *dev,
				      struct venice_smmu_global_state *gstate);
int  venice_ipa_probe_ro(struct venice_ipa_dev *dev);

/* PAS ID 15 ("ipa_fws") */
int  venice_ipa_pas_validate_segs(const struct ipa_pas_seg *segs,
				  uint32_t count,
				  uint64_t carveout_pa,
				  uint32_t carveout_sz,
				  uint32_t *span_4k_out);
int  venice_ipa_pas_parse_mdt_elf(const uint8_t *elf_buf, uint32_t elf_len,
				  struct ipa_pas_seg *segs_out,
				  uint32_t max_segs,
				  uint32_t *seg_count_out);
int  venice_ipa_pas_boot(struct venice_ipa_dev *dev,
			 const uint8_t *mdt_hdr, uint32_t mdt_hdr_len,
			 uint64_t hdr_pa,
			 const struct ipa_pas_seg *segs, uint32_t seg_count);
int  venice_ipa_pas_shutdown(struct venice_ipa_dev *dev);

/* Global SMMU Partition (SMR[22..25], CB[22..25], SIDs 0x01c0/0x01c1/0x01c2/0x01c4) */
int  venice_ipa_smmu_build_l3_pt(uint8_t *pt_buf_16k, uint32_t pt_buf_sz,
				 const struct venice_ipa_ops *ops,
				 uint64_t iova_base,
				 const uint64_t *phys_pages, uint32_t num_pages,
				 uint64_t *tbl_pa_out);
int  venice_ipa_smmu_bind_sid(struct venice_ipa_dev *dev,
			      uint64_t tbl_pa, uint64_t iova_base,
			      uint32_t num_pages);
int  venice_ipa_smmu_bind_partition(struct venice_ipa_dev *dev,
				    const uint64_t ttbr0_pa_per_cb[VENICE_IPA_SMMU_SID_COUNT],
				    uint64_t iova_base,
				    uint32_t num_pages,
				    bool bypass_aux_sids);
int  venice_ipa_smmu_check_faults(struct venice_ipa_dev *dev,
				  uint32_t *sgfsr_out, uint32_t *cb_fsr_out,
				  uint64_t *cb_far_out);
int  venice_ipa_smmu_restore(struct venice_ipa_dev *dev);

/* GSI DMA Rings (ESPI 4592 / 4815) */
int  venice_ipa_gsi_ev_init(struct ipa_gsi_ev_ring *ev, uint8_t ev_id,
			    struct ipa_gsi_ev_elem *elems, uint32_t num_elems,
			    uint64_t ring_iova, uint32_t poll_limit);
int  venice_ipa_gsi_ch_init(struct ipa_gsi_ch_ring *ch, uint8_t ch_id,
			    uint8_t ev_id, uint8_t dir,
			    struct ipa_gsi_tre *tres, uint32_t num_elems,
			    uint64_t ring_iova, uint32_t poll_limit);
int  venice_ipa_gsi_ev_hw_start(struct venice_ipa_dev *dev, struct ipa_gsi_ev_ring *ev);
int  venice_ipa_gsi_ch_hw_start(struct venice_ipa_dev *dev, struct ipa_gsi_ch_ring *ch);
int  venice_ipa_gsi_ch_hw_stop(struct venice_ipa_dev *dev, struct ipa_gsi_ch_ring *ch);
int  venice_ipa_gsi_ev_hw_stop(struct venice_ipa_dev *dev, struct ipa_gsi_ev_ring *ev);
int  venice_ipa_gsi_submit_tre(struct venice_ipa_dev *dev,
			       struct ipa_gsi_ch_ring *ch,
			       uint64_t buf_iova, uint16_t len,
			       uint8_t tre_type, uint16_t flags,
			       void *cpu_buf_for_clean);
int  venice_ipa_gsi_poll_ev(struct venice_ipa_dev *dev,
			    struct ipa_gsi_ev_ring *ev,
			    struct ipa_gsi_ch_ring *ch,
			    struct ipa_gsi_ev_elem *elem_out,
			    void *cpu_buf_for_inval, uint32_t inval_len);

/* QMAP v5 Codec & Dual-PDN Demux */
int  venice_ipa_qmap_validate_ip(const uint8_t *pkt, uint32_t len, uint8_t *ip_ver_out);
int  venice_ipa_qmap_encode(uint8_t mux_id, bool is_cmd, bool use_v5_csum,
			    bool csum_req, const uint8_t *payload,
			    uint32_t payload_len, uint8_t *out,
			    uint32_t out_cap, uint32_t *out_len);
int  venice_ipa_qmap_decode_one(const uint8_t *in, uint32_t len,
				struct ipa_qmap_frame *frame, uint32_t *consumed);
int  venice_ipa_qmap_decode_agg(const uint8_t *in, uint32_t len,
				struct ipa_qmap_frame *frames, uint32_t max_frames,
				uint32_t *count_out);
int  venice_ipa_mux_set_link(struct ipa_qmap_mux *mux,
			     bool wda_qmap_v5_ready, bool carrier_up);
int  venice_ipa_tx_pdp(struct venice_ipa_dev *dev, uint8_t mux_id,
		       const uint8_t *ip_pkt, uint32_t ip_len,
		       uint8_t *dma_tx_buf, uint32_t dma_tx_cap,
		       uint64_t dma_tx_iova);
int  venice_ipa_rx_demux(struct venice_ipa_dev *dev,
			 const uint8_t *agg_buf, uint32_t agg_len,
			 uint32_t *delivered_out);

/* PDP ifnet helpers (pdp_ip0 mux_id=1, pdp_ip1 mux_id=2) */
int  venice_ipa_pdp_if_init_state(struct venice_ipa_dev *dev, uint32_t unit,
				  uint8_t mux_id, bool is_ims, uint16_t mtu);
int  venice_ipa_pdp_if_set_carrier(struct venice_ipa_dev *dev, uint8_t mux_id,
				   bool up);
int  venice_ipa_pdp_if_tx_raw(struct venice_ipa_dev *dev, uint8_t mux_id,
			      const uint8_t *ip_pkt, uint32_t ip_len);
int  venice_ipa_pdp_if_rx_inject(struct venice_ipa_dev *dev, uint8_t mux_id,
				 const uint8_t *ip_pkt, uint32_t ip_len,
				 uint8_t ip_ver);

/* venice_ipa_link.h ABI v1 provider wiring to p4-conn-v5/v6 */
void venice_ipa_set_tx_stage(struct venice_ipa_dev *dev, uint8_t *buf,
			     uint32_t cap, uint64_t iova);
int  venice_ipa_link_build_ops(struct venice_ipa_dev *dev,
			       struct venice_ipa_link_ops *ops_out,
			       struct venice_ipa_link_caps *caps_out);
int  venice_ipa_link_attach(struct venice_ipa_dev *dev,
			    const struct venice_ipa_link_caps *caps);
void venice_ipa_link_detach(struct venice_ipa_dev *dev);

/* Full quiesce */
int  venice_ipa_quiesce(struct venice_ipa_dev *dev);

/* Kernel boot entry points (gated on cellular= and cellular_ipa=) */
int  hakios_p4_ipa_v6_probe_start(void);
int  hakios_p4_ipa_v6_quiesce(void);
int  hakios_p4_ipa_v6_attach_conn_link(void);
int  hakios_p4_ipa_v6_attach_pdp_ifnets(void);

#ifdef __cplusplus
}
#endif

#endif /* _VENICE_IPA_V9_H_ */
