// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * SM8950 (Venice / M261DB) UFSHCI 5.0 + apps-smmu@2e00000 definitions and
 * compile-time strictly read-only SCSI opcode whitelist.
 */
#ifndef HAKIOS_UFS5_REGS_H
#define HAKIOS_UFS5_REGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Strictly read-only build invariant: never permit write/erase/unmap/flush. */
#define UFS5_ALLOW_WRITES               0
_Static_assert(UFS5_ALLOW_WRITES == 0, "UFSHCI 5.0 driver must be strictly read-only");

/* SM8950 physical MMIO windows */
#define UFS5_UFSHC_PHYS                 UINT64_C(0x01d84000)
#define UFS5_UFSHC_MMIO_SIZE            0x3000u
#define UFS5_SMMU_PHYS                  UINT64_C(0x02e00000)
#define UFS5_SMMU_MMIO_SIZE             0x100000u

/* IORT / DT constraints for SM8950 UFS 5.0 */
#define UFS5_UFS_SID                    0x60u
#define UFS5_UFS_SID_MASK               0x00u
#define UFS5_SMMU_HANDOFF_SMR_ID        0x400u
#define UFS5_SMMU_HANDOFF_SMR_MASK      0x02u
#define UFS5_IOVA_MAX_BITS              36u
#define UFS5_IOVA_LIMIT                 (UINT64_C(1) << UFS5_IOVA_MAX_BITS)
#define UFS5_RESV_ZERO_END              UINT64_C(0x1000)
#define UFS5_RESV_MSI_START             UINT64_C(0x08000000)
#define UFS5_RESV_MSI_END               UINT64_C(0x08100000)

/* Expected Venice UFSHCI 5.0 live profile (confirmed in SEC & XNU R178) */
#define UFS5_VER_500                    0x00000500u
#define UFS5_EXPECTED_CAP               0xd5c7071fu
#define UFS5_EXPECTED_MCQCAP            0x20e0071fu
#define UFS5_EXPECTED_HCS               0x0000010fu

/*
 * UFSHCI 5.0 register offsets (JESD223E).
 * Note: 0x38..0x48 (UECPA, UECDL, UECN, UECT, UECDME) are clear-on-read and
 * MUST NEVER be read during non-destructive probe.
 */
#define UFS5_REG_CAP                    0x000u
#define UFS5_REG_MCQCAP                 0x004u
#define UFS5_REG_VER                    0x008u
#define UFS5_REG_HCDDID                 0x010u
#define UFS5_REG_HCPMID                 0x014u
#define UFS5_REG_AHIT                   0x018u
#define UFS5_REG_IS                     0x020u
#define UFS5_REG_IE                     0x024u
#define UFS5_REG_HCS                    0x030u
#define UFS5_REG_HCE                    0x034u
#define UFS5_REG_UTRIACR                0x04cu
#define UFS5_REG_UTRLBA                 0x050u
#define UFS5_REG_UTRLBAU                0x054u
#define UFS5_REG_UTRLDBR                0x058u
#define UFS5_REG_UTRLCLR                0x05cu
#define UFS5_REG_UTRLRSR                0x060u
#define UFS5_REG_UTRLCNR                0x064u
#define UFS5_REG_UTMRLBA                0x070u
#define UFS5_REG_UTMRLBAU               0x074u
#define UFS5_REG_UTMRLDBR               0x078u
#define UFS5_REG_UTMRLCLR               0x07cu
#define UFS5_REG_UTMRLRSR               0x080u
#define UFS5_REG_MEM_CFG                0x300u

/* UIC command interface (JESD223E Table 5-27) */
#define UFS5_REG_UICCMD                 0x090u
#define UFS5_REG_UICCMDARG1             0x094u
#define UFS5_REG_UICCMDARG2             0x098u
#define UFS5_REG_UICCMDARG3             0x09cu
#define UFS5_REG_SYS1CLK_1US            0x0c0u /* qcom core clock cycles per 1 us (MHz) */
#define UFS5_REG_HCLKDIV                0x0fcu /* JESD223 HCLKDIV (vendor-aliased on qcom v5+) */
#define UFS5_UIC_DME_GET                0x01u
#define UFS5_UIC_DME_SET                0x02u
#define UFS5_UIC_DME_PEER_GET           0x03u  /* NOTE: 0x16 is DME_LINK_STARTUP, NOT PEER_GET! */
#define UFS5_UIC_DME_LINK_STARTUP       0x16u
#define UFS5_UIC_DME_HIBERNATE_ENTER    0x17u
#define UFS5_UIC_DME_HIBERNATE_EXIT     0x18u

/* UniPro Physical Adapter (PA) MIB attributes */
#define UFS5_PA_ACTIVE_TX_DATA_LANES    0x1560u
#define UFS5_PA_CONNECTED_TX_DATA_LANES 0x1561u
#define UFS5_PA_TX_GEAR                 0x1568u
#define UFS5_PA_TX_TERMINATION          0x1569u
#define UFS5_PA_HS_SERIES               0x156au
#define UFS5_PA_PWR_MODE                0x1571u
#define UFS5_PA_ACTIVE_RX_DATA_LANES    0x1580u
#define UFS5_PA_CONNECTED_RX_DATA_LANES 0x1581u
#define UFS5_PA_RX_GEAR                 0x1583u
#define UFS5_PA_RX_TERMINATION          0x1584u
#define UFS5_PA_MAX_RX_HS_GEAR          0x1587u

/* UniPro link mode / gear constants */
#define UFS5_PA_PWR_MODE_FAST           0x01u
#define UFS5_PA_PWR_MODE_FAST_BOTH      0x11u  /* RX=FAST_MODE, TX=FAST_MODE */
#define UFS5_PA_HS_SERIES_A             1u
#define UFS5_PA_HS_SERIES_B             2u
#define UFS5_PA_MAX_SAFE_HS_GEAR        5u     /* Safe HS-G5 ceiling */
#define UFS5_PA_MAX_SAFE_LANES          2u

/* Dedicated non-media UFS Device W-LUN Active-power wakeup constants (never admitted to RO command executor) */
#define UFS5_WLUN_UFS_DEVICE            0xd0u
#define UFS5_SSU_OPCODE_WAKE_ONLY       0x1bu
#define UFS5_SSU_PC_ACTIVE              0x10u

/* CAP / HCS / IS bits */
#define UFS5_CAP_NUTRS(c)               (((c) & 0x1fu) + 1u)
#define UFS5_CAP_NUTMRS(c)              ((((c) >> 16) & 0x7u) + 1u)
#define UFS5_CAP_64AS                   (1u << 24)
#define UFS5_CAP_SDB_DIS                (1u << 29)
#define UFS5_CAP_MCQ_SUP                (1u << 30)

#define UFS5_HCE_ENABLE                 (1u << 0)
#define UFS5_HCS_DP                     (1u << 0)
#define UFS5_HCS_UTRLRDY                (1u << 1)
#define UFS5_HCS_UTMRLRDY               (1u << 2)
#define UFS5_HCS_UCRDY                  (1u << 3)
#define UFS5_HCS_UPMCRS_SHIFT           8u
#define UFS5_HCS_UPMCRS_MASK            (7u << 8)
#define UFS5_UPMCRS_PWR_LOCAL           1u
#define UFS5_IS_UPMS                    (1u << 4) /* UIC Power Mode Status (JESD223E) */
#define UFS5_IS_UHXS                    (1u << 5) /* UIC Hibernate Exit Status */
#define UFS5_IS_UHES                    (1u << 6) /* UIC Hibernate Enter Status */
#define UFS5_IS_UCCS                    (1u << 10)
#define UFS5_IS_UE                      (1u << 2)
#define UFS5_IS_DFES                    (1u << 11)
#define UFS5_IS_UTPES                   (1u << 12)
#define UFS5_IS_HCFES                   (1u << 16)
#define UFS5_IS_SBFES                   (1u << 17)
#define UFS5_IS_FATAL                   (UFS5_IS_UE | UFS5_IS_DFES | UFS5_IS_UTPES | UFS5_IS_HCFES | UFS5_IS_SBFES)
#define UFS5_MEM_CFG_MCQ                (1u << 0)

/* UTRD / UCD / PRDT geometry (matches JESD223E SDB mode & HakiOS common) */
#define UFS5_SLOTS                      32u
#define UFS5_SLOT_PROOF                 0u
#define UFS5_UTRD_BYTES                 32u
#define UFS5_LIST_BYTES                 (UFS5_SLOTS * UFS5_UTRD_BYTES) /* 1024 B */
#define UFS5_UCD_BYTES                  2048u
#define UFS5_UCD_RESPONSE_OFF           512u
#define UFS5_UCD_RESPONSE_LEN           512u
#define UFS5_UCD_PRDT_OFF               1024u
#define UFS5_PRD_BYTES                  16u
#define UFS5_PRDT_MAX_ENTRIES           ((UFS5_UCD_BYTES - UFS5_UCD_PRDT_OFF) / UFS5_PRD_BYTES) /* 64 */
#define UFS5_PRD_MAX_BYTES              (256u * 1024u)
#define UFS5_BLOCK_BYTES                4096u

/* UTRD DW0 & DW2 */
#define UFS5_UTRD_CT_MASK               0xf0000000u
#define UFS5_UTRD_CT_UFS                (1u << 28)
#define UFS5_UTRD_DD_MASK               (3u << 25)
#define UFS5_UTRD_DD_NONE               (0u << 25)
#define UFS5_UTRD_DD_OUT                (1u << 25) /* Host -> Device: FORBIDDEN */
#define UFS5_UTRD_DD_IN                 (2u << 25) /* Device -> Host */
#define UFS5_UTRD_INT                   (1u << 24)
#define UFS5_UTRD_RESERVED_MASK         (~(UFS5_UTRD_CT_MASK | UFS5_UTRD_DD_MASK | UFS5_UTRD_INT))

#define UFS5_OCS_SUCCESS                0x00u
#define UFS5_OCS_INVALID                0x0fu

/* UPIU constants */
#define UFS5_UPIU_COMMAND               0x01u
#define UFS5_UPIU_RESPONSE              0x21u
#define UFS5_UPIU_FLAG_READ             0x40u
#define UFS5_UPIU_FLAG_WRITE            0x20u /* Host -> Device: FORBIDDEN */
#define UFS5_UPIU_RSP_OVERFLOW          0x40u
#define UFS5_UPIU_RSP_UNDERFLOW         0x20u
#define UFS5_LUN_WELL_KNOWN             0x80u
#define UFS5_SCSI_CMD_SET               0x00u

/*
 * Compile-time strictly read-only SCSI opcode whitelist:
 * ONLY:
 *   0x00 TEST UNIT READY
 *   0x12 INQUIRY
 *   0x25 READ CAPACITY(10)
 *   0x28 READ(10)
 *   0x88 READ(16)
 *   0x9E SERVICE ACTION IN(16) [SA 0x10 READ CAPACITY(16) only]
 */
#define UFS5_SCSI_TEST_UNIT_READY       0x00u
#define UFS5_SCSI_INQUIRY               0x12u
#define UFS5_SCSI_READ_CAPACITY_10      0x25u
#define UFS5_SCSI_READ_10               0x28u
#define UFS5_SCSI_WRITE_10              0x2au
#define UFS5_SCSI_SYNC_CACHE_10         0x35u
#define UFS5_SCSI_READ_16               0x88u
#define UFS5_SCSI_WRITE_16              0x8au
#define UFS5_SCSI_SERVICE_ACTION_IN_16  0x9eu
#define UFS5_SCSI_SA_READ_CAPACITY_16   0x10u

#define UFS5_SCSI_OPCODE_ALLOWED(op) \
    (((unsigned)(op) == UFS5_SCSI_TEST_UNIT_READY) || \
     ((unsigned)(op) == UFS5_SCSI_INQUIRY) || \
     ((unsigned)(op) == UFS5_SCSI_READ_CAPACITY_10) || \
     ((unsigned)(op) == UFS5_SCSI_READ_10) || \
     ((unsigned)(op) == UFS5_SCSI_READ_16) || \
     ((unsigned)(op) == UFS5_SCSI_SERVICE_ACTION_IN_16))

/* Compile-time verification of the opcode whitelist and refusal of destructive opcodes */
_Static_assert(UFS5_SCSI_OPCODE_ALLOWED(0x00u), "TUR must be allowed");
_Static_assert(UFS5_SCSI_OPCODE_ALLOWED(0x12u), "INQUIRY must be allowed");
_Static_assert(UFS5_SCSI_OPCODE_ALLOWED(0x25u), "READ CAPACITY(10) must be allowed");
_Static_assert(UFS5_SCSI_OPCODE_ALLOWED(0x28u), "READ(10) must be allowed");
_Static_assert(UFS5_SCSI_OPCODE_ALLOWED(0x88u), "READ(16) must be allowed");
_Static_assert(UFS5_SCSI_OPCODE_ALLOWED(0x9eu), "SERVICE ACTION IN(16) must be allowed");

_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x03u), "REQUEST SENSE excluded from strict 6-opcode whitelist");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x04u), "FORMAT UNIT must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x0au), "WRITE(6) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x15u), "MODE SELECT(6) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x1bu), "START STOP UNIT must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x2au), "WRITE(10) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x2eu), "WRITE AND VERIFY(10) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x2fu), "VERIFY(10) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x35u), "SYNCHRONIZE CACHE(10) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x3bu), "WRITE BUFFER must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x41u), "WRITE SAME(10) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x42u), "UNMAP must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x48u), "SANITIZE must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x55u), "MODE SELECT(10) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x83u), "EXTENDED COPY must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x8au), "WRITE(16) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x8eu), "WRITE AND VERIFY(16) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x91u), "SYNCHRONIZE CACHE(16) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x93u), "WRITE SAME(16) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0x9fu), "SERVICE ACTION OUT(16) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0xaau), "WRITE(12) must be refused");
_Static_assert(!UFS5_SCSI_OPCODE_ALLOWED(0xb5u), "SECURITY PROTOCOL OUT must be refused");

_Static_assert(UFS5_UTRD_DD_IN != UFS5_UTRD_DD_OUT, "DD_IN and DD_OUT must differ");
_Static_assert((UFS5_UTRD_DD_OUT & UFS5_UTRD_DD_MASK) == UFS5_UTRD_DD_OUT, "DD_OUT mask");
_Static_assert((UFS5_UTRD_DD_IN & UFS5_UTRD_DD_MASK) == UFS5_UTRD_DD_IN, "DD_IN mask");

/* Compile-time checked command-build gate: fails compilation on disallowed constant opcodes */
#define UFS5_STATIC_ASSERT_RO_OPCODE(op) \
    ((void)sizeof(struct { _Static_assert(UFS5_SCSI_OPCODE_ALLOWED(op), "forbidden SCSI opcode"); int ok; }))

/* Arm MMU-500 (qcom,qsmmu-v500) registers for apps-smmu@2e00000 */
#define UFS5_SMMU_SCR0                  0x000u
#define UFS5_SMMU_IDR0                  0x020u
#define UFS5_SMMU_IDR1                  0x024u
#define UFS5_SMMU_IDR2                  0x028u
#define UFS5_SMMU_IDR7                  0x03cu
#define UFS5_SMMU_SGFSR                 0x048u
#define UFS5_SMMU_SGFSYNR1              0x054u
#define UFS5_SMMU_SMR(n)                (0x800u + 4u * (uint32_t)(n))
#define UFS5_SMMU_S2CR(n)               (0xc00u + 4u * (uint32_t)(n))

#define UFS5_SMMU_SCR0_CLIENTPD         (1u << 0)
#define UFS5_SMMU_SCR0_EXIDENABLE       (1u << 3)
#define UFS5_SMMU_SCR0_USFCFG           (1u << 10)

#define UFS5_SMMU_SMR_VALID             (1u << 31)
#define UFS5_SMMU_S2CR_TYPE_SHIFT       16u
#define UFS5_SMMU_S2CR_TYPE_MASK        (3u << 16)
#define UFS5_SMMU_S2CR_TYPE_TRANS       0u
#define UFS5_SMMU_S2CR_TYPE_BYPASS      1u
#define UFS5_SMMU_S2CR_TYPE_FAULT       2u

#define UFS5_SMMU_CBAR(n)               (4u * (uint32_t)(n))
#define UFS5_SMMU_CBA2R(n)              (0x800u + 4u * (uint32_t)(n))
#define UFS5_SMMU_CB_SCTLR              0x000u
#define UFS5_SMMU_CB_TCR2               0x010u
#define UFS5_SMMU_CB_TTBR0_LO           0x020u
#define UFS5_SMMU_CB_TTBR0_HI           0x024u
#define UFS5_SMMU_CB_TCR                0x030u
#define UFS5_SMMU_CB_FSR                0x058u
#define UFS5_SMMU_CB_FAR_LO             0x060u
#define UFS5_SMMU_CB_FAR_HI             0x064u
#define UFS5_SMMU_CB_FSYNR0             0x068u

#endif /* HAKIOS_UFS5_REGS_H */
