/* SPDX-License-Identifier: APSL-2.0 */
/*
 * xnu-venice-p4-camss-rdi-v1: Mainline qcom-camss RDI prototype for SM8950 (venice / pebble)
 *
 * Strictly follows the postmarketOS + libcamera SimplePipelineHandler / SoftISP shortcut:
 *   CCI (or QUPv3 GENI I2C) -> CSIPHY v2.5.0 -> CSID1190/Lite1080 -> VFE/IFE-Lite1190 RDI AXI DMA
 * Dumps Bayer RAW10/RAW12 frames directly to memory; NO closed-source CamX/ICP firmware.
 *
 * Hardware addresses, IRQs (GICv3.1 ESPI = 4096 + DT num), SMMU SIDs, clocks, and sensor
 * bindings are taken verbatim from inputs/xiaomi/dt/vendor_boot-0-merged.dts/.dtb.
 */
#ifndef _VENICE_CAMSS_RDI_H_
#define _VENICE_CAMSS_RDI_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Return codes (freestanding integer status, no floating point)
 * ========================================================================= */
#define CAMSS_OK               0
#define CAMSS_ERR_INVAL       (-1)
#define CAMSS_ERR_RANGE       (-2)
#define CAMSS_ERR_ALIGN       (-3)
#define CAMSS_ERR_OVERFLOW    (-4)
#define CAMSS_ERR_TIMEOUT     (-5)
#define CAMSS_ERR_NACK        (-6)
#define CAMSS_ERR_STATE       (-7)
#define CAMSS_ERR_BUSY        (-8)
#define CAMSS_ERR_NOMEM       (-9)
#define CAMSS_ERR_IO          (-10)
#define CAMSS_ERR_PERM        (-11)
#define CAMSS_ERR_MISMATCH    (-12)

/* =========================================================================
 * GICv3.1 Extended SPI helper (DT interrupt type = 0x02)
 * ========================================================================= */
#define VENICE_GIC_ESPI_BASE   4096u
#define VENICE_ESPI(num)       (VENICE_GIC_ESPI_BASE + (num))

/* =========================================================================
 * SM8950 (venice / pebble) Camera Subsystem Physical Base Addresses & Sizes
 * Source: vendor_boot-0-merged.dts/.dtb
 * ========================================================================= */
#define VENICE_CAM_CPAS_BASE        0x0900b000ULL
#define VENICE_CAM_CPAS_SIZE        0x00001000ULL
#define VENICE_CAMNOC_NRT_BASE      0x09117000ULL
#define VENICE_CAMNOC_NRT_SIZE      0x00010000ULL
#define VENICE_CAMNOC_RT_BASE       0x09405000ULL
#define VENICE_CAMNOC_RT_SIZE       0x00010000ULL
#define VENICE_CAMNOC_PDX_BASE      0x09415000ULL
#define VENICE_CAMNOC_PDX_SIZE      0x00004000ULL

#define VENICE_CAM_CC_BASE          0x0956d000ULL
#define VENICE_CAM_CC_SIZE          0x00080000ULL
#define VENICE_CAM_BIST_MCLK_BASE   0x01760000ULL
#define VENICE_CAM_BIST_MCLK_SIZE   0x00006000ULL

#define VENICE_CAM_CCI0_BASE        0x0941b000ULL
#define VENICE_CAM_CCI1_BASE        0x0941c000ULL
#define VENICE_CAM_CCI_SIZE         0x00001000ULL
#define VENICE_CAM_CCI0_IRQ         VENICE_ESPI(0x1eau) /* 4586 */
#define VENICE_CAM_CCI1_IRQ         VENICE_ESPI(0x1ebu) /* 4587 */

#define VENICE_CAM_CSIPHY0_BASE     0x09523000ULL
#define VENICE_CAM_CSIPHY1_BASE     0x09525000ULL
#define VENICE_CAM_CSIPHY2_BASE     0x09527000ULL
#define VENICE_CAM_CSIPHY3_BASE     0x09529000ULL
#define VENICE_CAM_CSIPHY4_BASE     0x0952b000ULL
#define VENICE_CAM_CSIPHY_SIZE      0x00002000ULL

#define VENICE_CAM_CSIPHY0_IRQ      VENICE_ESPI(0x21du) /* 4637 */
#define VENICE_CAM_CSIPHY1_IRQ      VENICE_ESPI(0x21eu) /* 4638 */
#define VENICE_CAM_CSIPHY2_IRQ      VENICE_ESPI(0x21fu) /* 4639 */
#define VENICE_CAM_CSIPHY3_IRQ      VENICE_ESPI(0x200u) /* 4608 */
#define VENICE_CAM_CSIPHY4_IRQ      VENICE_ESPI(0x0bau) /* 4282 */

#define VENICE_CAM_CSID0_BASE       0x09253000ULL
#define VENICE_CAM_CSID1_BASE       0x09263000ULL
#define VENICE_CAM_CSID2_BASE       0x09273000ULL
#define VENICE_CAM_CSID_SIZE        0x00005e80ULL
#define VENICE_CAM_CSID0_IRQ        VENICE_ESPI(0x299u) /* 4761 */
#define VENICE_CAM_CSID1_IRQ        VENICE_ESPI(0x29bu) /* 4763 */
#define VENICE_CAM_CSID2_IRQ        VENICE_ESPI(0x1efu) /* 4591 */

#define VENICE_CAM_IFE0_BASE        0x09151000ULL
#define VENICE_CAM_IFE1_BASE        0x09171000ULL
#define VENICE_CAM_IFE2_BASE        0x09191000ULL
#define VENICE_CAM_IFE_SIZE         0x00020000ULL
#define VENICE_CAM_IFE0_IRQ         VENICE_ESPI(0x1f1u) /* 4593 */
#define VENICE_CAM_IFE1_IRQ         VENICE_ESPI(0x1f4u) /* 4596 */
#define VENICE_CAM_IFE2_IRQ         VENICE_ESPI(0x209u) /* 4617 */

#define VENICE_CAM_CSID_LITE0_BASE  0x092d3000ULL
#define VENICE_CAM_CSID_LITE1_BASE  0x092e7000ULL
#define VENICE_CAM_CSID_LITE_SIZE   0x00003880ULL
#define VENICE_CAM_CSID_LITE0_IRQ   VENICE_ESPI(0x29du) /* 4765 */
#define VENICE_CAM_CSID_LITE1_IRQ   VENICE_ESPI(0x1b8u) /* 4536 */

/* Note: DT reg property for ife-lite covers [csid-lite base, +0x12000];
 * ife-lite node unit-address is csid-lite + 0x9000. */
#define VENICE_CAM_IFE_LITE0_BASE   0x092dc000ULL
#define VENICE_CAM_IFE_LITE1_BASE   0x092f0000ULL
#define VENICE_CAM_IFE_LITE_SPAN    0x00012000ULL
#define VENICE_CAM_IFE_LITE0_IRQ    VENICE_ESPI(0x29eu) /* 4766 */
#define VENICE_CAM_IFE_LITE1_IRQ    VENICE_ESPI(0x1b9u) /* 4537 */

/* QSMMU-v500 camera stream IDs, ACTLRs & IOVA window (msm_cam_smmu_ife)
 * Verified from inputs/xiaomi/dt/vendor_boot-0-merged.dts (apps_smmu@2e00000 L2808). */
#define VENICE_QSMMU_BASE           0x02e00000ULL
#define VENICE_CAM_SMMU_SID_IFE     0x1800u
#define VENICE_CAM_SMMU_ACTLR_IFE   0x0001u
#define VENICE_CAM_SMMU_SID_JPEG    0x14a0u
#define VENICE_CAM_SMMU_ACTLR_JPEG  0x0103u
#define VENICE_CAM_SMMU_SID_ICP0    0x1420u
#define VENICE_CAM_SMMU_SID_ICP1    0x1400u /* mask 0xc0 */
#define VENICE_CAM_SMMU_SID_ICP2    0x1580u
#define VENICE_CAM_SMMU_ACTLR_ICP   0x0001u
#define VENICE_CAM_SMMU_SID_CDM_RT  0x1460u
#define VENICE_CAM_SMMU_SID_CDM_PP  0x1600u
#define VENICE_CAM_SMMU_ACTLR_CDM   0x0103u
#define VENICE_CAM_SMMU_SID_PP      0x15e0u
#define VENICE_CAM_SMMU_ACTLR_PP    0x0103u

/* Reserved 1 MiB at bottom and 1 MiB at top of 36-bit (64 GiB) IOVA space */
#define VENICE_IFE_IOVA_START       0x0000000000100000ULL
#define VENICE_IFE_IOVA_END         0x0000000ffff00000ULL /* exclusive */
#define VENICE_IFE_DMA_ALIGN        64u
#define VENICE_IFE_PAGE_ALIGN       4096u

/* SM8950 4-Bank 12 GB Physical DRAM Ranges (excludes 30 GiB MMIO/PCIe hole [4 GiB, 34 GiB)) */
#define VENICE_DRAM_LOW_BASE        0x0000000080000000ULL /* Bank 0: 2 GiB */
#define VENICE_DRAM_LOW_END         0x0000000100000000ULL
#define VENICE_DRAM_HIGH_BASE       0x0000000880000000ULL /* Banks 1..3: 10 GiB */
#define VENICE_DRAM_HIGH_END        0x0000000b00000000ULL

/* Iris4 VPU40/VPU50 zero-copy linear NV12 alignment contract */
#define CAMSS_VPU_NV12_STRIDE_ALIGN   128u
#define CAMSS_VPU_NV12_SCANLINE_ALIGN 32u
#define CAMSS_VPU_NV12_DMA_ALIGN      4096u

/* QUPv3 GENI I2C buses used by the 4 board sensors (qcom,cam-i2c-sensor) */
#define VENICE_I2C8_BASE            0x00880000ULL /* sensor2: ultrawide */
#define VENICE_I2C9_BASE            0x00884000ULL /* sensor1: front */
#define VENICE_I2C14_BASE           0x01984000ULL /* sensor0: rear wide */
#define VENICE_I2C15_BASE           0x01988000ULL /* sensor3: rear tele */

/* =========================================================================
 * Register Offsets (qcom-camss mainline layout parameterized for SM8950)
 * ========================================================================= */

/* CCI v1.x/v2.x registers (relative to cam_cciX base) */
#define CCI_HW_VERSION              0x000u
#define CCI_RESET_CMD               0x004u
#define CCI_I2C_M0_SCL_CTL          0x100u
#define CCI_I2C_M0_SDA_CTL_0        0x104u
#define CCI_I2C_M0_SDA_CTL_1        0x108u
#define CCI_I2C_M0_SDA_CTL_2        0x10cu
#define CCI_I2C_M0_MISC_CTL         0x110u
#define CCI_I2C_M1_SCL_CTL          0x200u
#define CCI_I2C_M1_SDA_CTL_0        0x204u
#define CCI_I2C_M1_SDA_CTL_1        0x208u
#define CCI_I2C_M1_SDA_CTL_2        0x20cu
#define CCI_I2C_M1_MISC_CTL         0x210u
#define CCI_I2C_M0_Q0_EXEC_WORD_CNT 0x300u
#define CCI_I2C_M0_Q0_CUR_WORD_CNT  0x304u
#define CCI_I2C_M0_Q0_CUR_CMD       0x308u
#define CCI_I2C_M0_Q0_REPORT_STATUS 0x30cu
#define CCI_I2C_M0_Q0_LOAD_DATA     0x310u
#define CCI_I2C_M0_Q0_LOAD_VAL      0x314u
#define CCI_I2C_M0_Q0_REPORT_ID     0x318u
#define CCI_I2C_M1_Q0_EXEC_WORD_CNT 0x500u
#define CCI_I2C_M1_Q0_LOAD_DATA     0x510u
#define CCI_QUEUE_START             0x704u
#define CCI_HALT_REQ                0x708u
#define CCI_IRQ_MASK_0              0x710u
#define CCI_IRQ_CLEAR_0             0x714u
#define CCI_IRQ_STATUS_0            0x718u
#define CCI_IRQ_GLOBAL_CLEAR_CMD    0x71cu
#define CCI_I2C_M0_READ_DATA        0x800u
#define CCI_I2C_M0_READ_BUF_LEVEL   0x804u
#define CCI_I2C_M1_READ_DATA        0x80cu
#define CCI_I2C_M1_READ_BUF_LEVEL   0x810u

/* CCI FIFO command opcodes (bits [3:0] of 32-bit FIFO word) */
#define CCI_CMD_SET_PARAM           0u
#define CCI_CMD_WAIT                1u
#define CCI_CMD_WAIT_SYNC           2u
#define CCI_CMD_WAIT_GPIO_EVENT     3u
#define CCI_CMD_I2C_WRITE           4u
#define CCI_CMD_I2C_READ            5u
#define CCI_CMD_I2C_WRITE_DISABLE_P 6u
#define CCI_CMD_I2C_READ_FIFO_TH    7u
#define CCI_CMD_I2C_WRITE_ASYNC     8u
#define CCI_CMD_I2C_STOP            9u
#define CCI_CMD_REPORT              10u
#define CCI_CMD_I2C_WRITE_SYNC      11u
#define CCI_CMD_MAX_WORDS           64u
#define CCI_I2C_MAX_DATA_BYTES      12u

/* CCI IRQ_STATUS_0 bits */
#define CCI_IRQ_M0_RD_DONE          (1u << 0)
#define CCI_IRQ_M0_Q0_REPORT        (1u << 4)
#define CCI_IRQ_M1_RD_DONE          (1u << 12)
#define CCI_IRQ_M1_Q0_REPORT        (1u << 16)
#define CCI_IRQ_RST_DONE_ACK        (1u << 24)
#define CCI_IRQ_M0_Q0_NACK_ERR      (1u << 25)
#define CCI_IRQ_M1_Q0_NACK_ERR      (1u << 26)
#define CCI_IRQ_ERROR_MASK          (CCI_IRQ_M0_Q0_NACK_ERR | CCI_IRQ_M1_Q0_NACK_ERR | (1u << 27) | (1u << 28))

/* CSIPHY v2.5.0 registers (relative to cam_csiphyX base, 8 KiB MMIO;
 * verified against SM8950 camera.ko csiphy_common_reg_2_5_0 / csiphy_irq_reg_2_5_0) */
#define CSIPHY_CMN_BASE             0x1000u
#define CSIPHY_CMN_CTRL_REG         0x1000u /* CSIPHY_CMN_CTRL0 */
#define CSIPHY_CMN_GLBL_RESET       0x1004u /* CSIPHY_CMN_CTRL1 / SW_RESET */
#define CSIPHY_CMN_CLK_CFG          0x1008u
#define CSIPHY_CMN_LANE_ENABLE      0x1014u /* CSIPHY_CMN_CTRL5 (csiphy_lane_en_reg_2_5_0) */
#define CSIPHY_CMN_GLBL_PWR_CFG     0x1018u /* CSIPHY_CMN_CTRL6 */
#define CSIPHY_CMN_COMMON_CFG       0x101cu /* CSIPHY_CMN_CTRL7 (0x7a) */
#define CSIPHY_CMN_IRQ_STATUS0      0x102cu /* csiphy_irq_reg_2_5_0 status[0..3] = 0x102c..0x1038 */
#define CSIPHY_CMN_IRQ_MASK0        0x103cu /* mask[0..3]  = 0x103c..0x1048 */
#define CSIPHY_CMN_IRQ_CLEAR0       0x104cu /* clear[0..3] = 0x104c..0x1058 */
#define CSIPHY_CMN_IRQ_CMD          0x105cu
#define CSIPHY_CMN_HW_VERSION       0x1080u
#define CSIPHY_CMN_LANE_ASSIGN      0x1084u /* CSIPHY_CMN_SHD0 */
#define CSIPHY_CMN_PHY_MODE         0x108cu /* 0: D-PHY, 1: C-PHY */
#define CSIPHY_LANE_STRIDE          0x0100u
#define CSIPHY_LN_CFG1              0x0004u
#define CSIPHY_LN_CFG2              0x0008u
#define CSIPHY_LN_CFG3              0x000cu /* settle_cnt */
#define CSIPHY_LN_CFG4              0x0010u
#define CSIPHY_LN_TIMING_CTRL_0     0x0040u
#define CSIPHY_LN_TIMING_CTRL_1     0x0044u
#define CSIPHY_LN_MAX_LANES         5u /* 4 data + 1 clk for D-PHY */

/* CSID1190 / CSID-Lite1080 registers (relative to cam_csidX base;
 * verified against SM8950 camera.ko cam_ife_csid_lite_common_reg_v1_*, span 0x3880) */
#define CSID_HW_VERSION             0x0000u
#define CSID_CFG0                   0x0100u
#define CSID_CTRL                   0x0104u
#define CSID_RST_CFG                0x0108u
#define CSID_RST_CMD                0x010cu
#define CSID_IRQ_CMD                0x0110u
#define CSID_REG_UPDATE_CMD         0x0114u
#define CSID_TOP_IRQ_STATUS         0x0180u
#define CSID_RST_DONE_IRQ_STATUS    CSID_TOP_IRQ_STATUS /* bit 0 = RST_DONE */
#define CSID_TOP_IRQ_MASK           0x0184u
#define CSID_TOP_IRQ_CLEAR          0x0188u
#define CSID_CSI2_RX_IRQ_STATUS     0x01b0u
#define CSID_CSI2_RX_IRQ_MASK       0x01b4u
#define CSID_CSI2_RX_IRQ_CLEAR      0x01b8u
#define CSID_RDI_IRQ_STATUS_REG(p)  (0x0224u + (uint32_t)(p) * 0x10u)
#define CSID_RDI_IRQ_MASK_REG(p)    (0x0228u + (uint32_t)(p) * 0x10u)
#define CSID_RDI_IRQ_CLEAR_REG(p)   (0x022cu + (uint32_t)(p) * 0x10u)
#define CSID_CSI2_RX_CFG0           0x0880u
#define CSID_CSI2_RX_CFG1           0x0884u
#define CSID_CSI2_RX_CAPTURE_CTRL   0x0888u
#define CSID_RDI_BASE(path)         (0x3000u + (uint32_t)(path) * 0x0200u)
#define CSID_RDI_CFG0               0x0080u
#define CSID_RDI_CFG1               0x0084u
#define CSID_RDI_CTRL               0x0088u
#define CSID_RDI_CROP_V             0x00a8u
#define CSID_RDI_CROP_H             0x00acu
#define CSID_RDI_FRM_DROP_PATTERN   0x00b0u
#define CSID_RDI_FRM_DROP_PERIOD    0x00b4u
#define CSID_RDI_IRQ_SUBSAMPLE_PAT  0x00b8u
#define CSID_RDI_IRQ_SUBSAMPLE_PER  0x00bcu
#define CSID_RDI_RUP_PATH_BIT(path) (1u << (8u + (uint32_t)(path)))
#define CSID_RDI_MAX_PATHS          4u

#define CSID_RST_STROBE             (1u << 0)
#define CSID_RST_SW_RESET           (1u << 1)
#define CSID_RDI_CTRL_ENABLE        (1u << 0)
#define CSID_RDI_CTRL_HALT_REQ      (1u << 1)
#define CSID_RDI_CTRL_HALT_AT_EOF   (1u << 2)
#define CSID_IRQ_RST_DONE           (1u << 0)
#define CSID_IRQ_HALT_DONE          (1u << 1)
#define CSID_IRQ_SOF                (1u << 2)
#define CSID_IRQ_EOF                (1u << 3)
#define CSID_IRQ_OVERFLOW           (1u << 6)

/* MIPI CSI-2 Data Types */
#define MIPI_CSI2_DT_RAW8           0x2au
#define MIPI_CSI2_DT_RAW10          0x2bu
#define MIPI_CSI2_DT_RAW12          0x2cu

/* VFE / IFE-Lite 1190 Top & Bus-WR (RDI AXI DMA) registers (relative to IFE base;
 * verified against SM8950 camera.ko cam_vfe_bus_ver3 & vfe_lite_common_reg_v1_*) */
#define IFE_RDI_HW_VERSION          0x0000u
#define IFE_RDI_GLOBAL_RESET_CMD    0x0104u
#define IFE_RDI_MODULE_CFG          0x0108u
#define IFE_RDI_REG_UPDATE_CMD      0x0114u
#define IFE_RDI_TOP_IRQ_MASK        0x0154u
#define IFE_RDI_TOP_IRQ_STATUS      0x0164u
#define IFE_RDI_TOP_IRQ_CLEAR       0x0174u
#define IFE_RDI_IRQ_CMD             0x0188u

#define IFE_BUS_WR_BASE             0x0800u /* matches DT bus_wr = ife_base + 0x0800 */
#define IFE_BUS_WR_IRQ_CMD          (IFE_BUS_WR_BASE + 0x000cu)
#define IFE_BUS_WR_IRQ_MASK0        (IFE_BUS_WR_BASE + 0x0010u)
#define IFE_BUS_WR_IRQ_MASK1        (IFE_BUS_WR_BASE + 0x0014u)
#define IFE_BUS_WR_IRQ_CLEAR0       (IFE_BUS_WR_BASE + 0x0024u)
#define IFE_BUS_WR_IRQ_CLEAR1       (IFE_BUS_WR_BASE + 0x0028u)
#define IFE_BUS_WR_IRQ_STATUS0      (IFE_BUS_WR_BASE + 0x0038u)
#define IFE_BUS_WR_IRQ_STATUS1      (IFE_BUS_WR_BASE + 0x003cu)
#define IFE_BUS_WR_WM_BASE(wm)      (IFE_BUS_WR_BASE + 0x1000u + (uint32_t)(wm) * 0x0200u)

/* cam_vfe_bus_ver3 WM registers (36-bit expanded_memory SMMU IOVA:
 * IMAGE_ADDR = iova >> 8; ADDR_CFG = iova & 0xff; 4-deep HW shadow FIFO) */
#define IFE_WM_CFG                  0x0000u
#define IFE_WM_IMAGE_ADDR           0x0004u /* bits [35:8] of 36-bit IOVA (iova >> 8) */
#define IFE_WM_FRAME_INCR           0x0008u
#define IFE_WM_IMAGE_CFG_0          0x000cu /* (height << 16) | width_cfg */
#define IFE_WM_IMAGE_CFG_1          0x0010u
#define IFE_WM_STRIDE               0x0014u /* IMAGE_CFG_2: byte stride */
#define IFE_WM_PACKER_CFG           0x0018u
#define IFE_WM_IRQ_SUBSAMPLE_PERIOD 0x0030u
#define IFE_WM_IRQ_SUBSAMPLE_PAT    0x0034u
#define IFE_WM_SYSTEM_CACHE_CFG     0x0064u
#define IFE_WM_STATUS               0x0068u /* ADDR_FIFO_STATUS */
#define IFE_WM_CORE_CFG             0x006cu
#define IFE_WM_ADDR_CFG             0x0070u /* bits [7:0] of 36-bit IOVA (iova & 0xff) */
#define IFE_WM_ADDR_STATUS_0        0x008cu

/* SM8950 CAM_CC (0x0956d000) GDSC & CBCR offsets (verified against camcc-pebble.ko) */
#define CAMCC_GDSCR_SW_COLLAPSE     (1u << 0)
#define CAMCC_GDSCR_PWR_ON          (1u << 31)
#define CAMCC_CBCR_CLK_ENABLE       (1u << 0)
#define CAMCC_CBCR_CLK_OFF          (1u << 31)

#define CAMCC_CSIPHY0_CBCR          0x2001cu
#define CAMCC_CSIPHY1_CBCR          0x20040u
#define CAMCC_CSIPHY2_CBCR          0x20060u
#define CAMCC_CSIPHY3_CBCR          0x20080u
#define CAMCC_CSIPHY4_CBCR          0x200a0u
#define CAMCC_TFE_0_GDSCR           0x21004u
#define CAMCC_TFE_1_GDSCR           0x21080u
#define CAMCC_TFE_2_GDSCR           0x210e4u
#define CAMCC_IFE_LITE_CLK_CBCR     0x2115cu
#define CAMCC_IFE_LITE_CSID_CBCR    0x21188u
#define CAMCC_IFE_LITE_AHB_CBCR     0x2119cu
#define CAMCC_CCI_0_CBCR            0x21268u
#define CAMCC_CCI_1_CBCR            0x21284u
#define CAMCC_CAMNOC_RT_AXI_CBCR    0x212e4u
#define CAMCC_CAMNOC_NRT_AXI_CBCR   0x212f8u
#define CAMCC_TITAN_TOP_GDSCR       0x21330u
#define CAMCC_TOP_FAST_AHB_CBCR     0x21368u
#define CAMCC_TITAN_TOP_CX_GDSCR    0x21388u

#define IFE_WM_CFG_EN               (1u << 0)
#define IFE_WM_CFG_MODE_FRAME       (1u << 1)
#define IFE_WM_STATUS_IDLE          (1u << 0)
#define IFE_WM_STATUS_ACTIVE_PONG   (1u << 1)
#define IFE_BUS_WR_IRQ_BUF_DONE(wm) (1u << (uint32_t)(wm))
#define IFE_BUS_WR_IRQ_OVERFLOW(wm) (1u << (16u + (uint32_t)(wm)))
#define IFE_RDI_MAX_WMS             4u
#define IFE_RDI_MAX_WIDTH           16384u
#define IFE_RDI_MAX_HEIGHT          16384u

/* =========================================================================
 * /dev/hakios-camera RWFRAME1 ABI (must match upstream include/board/camera.h)
 * ========================================================================= */
#define CAMSS_RWFRAME_MAGIC         "RWFRAME1"
#define CAMSS_FMT_RAW10_MIPI        1u
#define CAMSS_FMT_RAW12_MIPI        2u
#define CAMSS_BAYER_RGGB            0u
#define CAMSS_BAYER_GRBG            1u
#define CAMSS_BAYER_GBRG            2u
#define CAMSS_BAYER_BGGR            3u
#define CAMSS_NO_FOCUS              0xffffffffu
#define CAMSS_SENSOR_NONE           0xffu

struct camss_rwframe_hdr {
    char     magic[8];
    uint32_t header_bytes;
    uint32_t width, height;
    uint32_t stride;
    uint32_t format;
    uint32_t bayer;
    uint32_t black;
    uint64_t sequence;
    uint64_t time;
    uint32_t exposure_lines;
    uint32_t line_ns;
    uint32_t gain;
    uint32_t gain_unity;
    uint32_t gain_max;
    uint32_t frame_lines;
    uint32_t frame_lines_min;
    uint32_t frame_lines_max;
    uint32_t margin;
    uint32_t sensor;
    uint32_t focus;
    char     chip[12];
    uint8_t  upside_down;
    uint8_t  darwin_back;
    uint8_t  darwin_front;
    uint8_t  unused;
    uint32_t reserved;
};

struct camss_command_hdr {
    uint32_t command;
    uint32_t bytes;
    uint32_t a, b, c, d;
};

_Static_assert(sizeof(struct camss_rwframe_hdr) == 120, "RWFRAME1 header must be 120 bytes");
_Static_assert(sizeof(struct camss_command_hdr) == 24, "camera command must be 24 bytes");

/* =========================================================================
 * DT Sensor Descriptor Table (SM8950 venice board)
 * ========================================================================= */
#define VENICE_SENSOR_COUNT         4u

struct venice_sensor_dt_info {
    uint8_t  cell_index;
    uint8_t  i2c_bus_num;       /* QUPv3 GENI I2C index (8, 9, 14, 15) */
    uint8_t  i2c_addr_7bit;
    uint8_t  csiphy_index;
    uint8_t  mclk_tlmm_gpio;
    uint8_t  reset_tlmm_gpio;
    uint8_t  is_front;
    uint8_t  aon_camera_id;     /* 0xff if absent */
    uint16_t roll_deg;
    uint16_t yaw_deg;
    uint32_t mclk_hz;
    uint64_t i2c_base;
    uint64_t csiphy_base;
    uint32_t csiphy_espi_intid;
    const char *role;
};

const struct venice_sensor_dt_info *venice_camss_get_sensors(uint32_t *out_count);

/* =========================================================================
 * MMIO Transport Abstraction (host-testable, zero float/SIMD)
 * ========================================================================= */
struct camss_io_ops {
    uint32_t (*read32)(void *ctx, uint64_t base, uint32_t offset);
    void     (*write32)(void *ctx, uint64_t base, uint32_t offset, uint32_t val);
    void     (*udelay)(void *ctx, uint32_t usec);
    void     (*dsb)(void *ctx);
    void    *ctx;
};

/* =========================================================================
 * CCI Timing & Framing API
 * ========================================================================= */
enum camss_cci_mode {
    CAMSS_CCI_100KHZ = 0,
    CAMSS_CCI_400KHZ = 1,
    CAMSS_CCI_1MHZ   = 2,
    CAMSS_CCI_CUSTOM = 3,
};

struct camss_cci_timing {
    uint32_t clk_src_hz;
    uint16_t thigh, tlow, tsu_sto, tsu_sta, thd_dat, thd_sta, tbuf;
    uint8_t  scl_stretch_en, trdhld, tsp;
};

struct camss_cci_xfer {
    uint8_t  master;        /* 0 or 1 */
    uint8_t  slave_7bit;    /* 0x08..0x77 */
    uint8_t  addr_len;      /* 1 or 2 bytes (big-endian) */
    uint8_t  is_read;       /* 0 = write, 1 = read */
    uint16_t reg_addr;
    uint16_t data_len;      /* 1..CCI_I2C_MAX_DATA_BYTES */
    uint8_t  data[CCI_I2C_MAX_DATA_BYTES];
};

int camss_cci_get_timing(enum camss_cci_mode mode, struct camss_cci_timing *out);
int camss_cci_init(const struct camss_io_ops *io, uint64_t cci_base,
                   uint8_t master, enum camss_cci_mode mode);
int camss_cci_build_frame(const struct camss_cci_xfer *xfer,
                          uint32_t *out_words, uint32_t max_words,
                          uint32_t *out_count);
int camss_cci_exec(const struct camss_io_ops *io, uint64_t cci_base,
                   struct camss_cci_xfer *xfer, uint32_t timeout_polls);

/* =========================================================================
 * CSIPHY v2.5.0 Setup API
 * ========================================================================= */
enum camss_phy_mode {
    CAMSS_PHY_DPHY = 0,
    CAMSS_PHY_CPHY = 1,
};

struct camss_csiphy_cfg {
    enum camss_phy_mode mode;
    uint8_t  num_data_lanes;   /* D-PHY: 1..4; C-PHY: 1..3 */
    uint8_t  clk_lane_pos;     /* D-PHY clock lane slot (default 7 for auto) */
    uint16_t lane_assign;      /* 4-bit nibble per lane */
    uint32_t link_freq_mhz;    /* per-lane Mbps (D-PHY) or Msps (C-PHY) */
    uint32_t timer_clk_mhz;    /* csiphy timer clock (DT: 200..480 MHz) */
};

uint32_t camss_csiphy_calc_settle_cnt(enum camss_phy_mode mode,
                                      uint32_t link_freq_mhz,
                                      uint32_t timer_clk_mhz);
int camss_csiphy_start(const struct camss_io_ops *io, uint64_t phy_base,
                       const struct camss_csiphy_cfg *cfg);
int camss_csiphy_stop(const struct camss_io_ops *io, uint64_t phy_base);

/* =========================================================================
 * CSID1190 / CSID-Lite1080 RDI Path Routing API
 * ========================================================================= */
struct camss_csid_rdi_cfg {
    uint8_t  rdi_path;          /* 0..3 */
    uint8_t  vc;                /* virtual channel 0..3 */
    uint8_t  csi_dt;            /* MIPI_CSI2_DT_RAW8/10/12 */
    uint8_t  subsample_period;  /* 0 = disabled */
    uint32_t subsample_pattern;
    uint16_t crop_x, crop_y;
    uint16_t crop_w, crop_h;    /* 0 = no crop */
    uint8_t  enable_crop;
};

int camss_csid_reset(const struct camss_io_ops *io, uint64_t csid_base,
                     uint32_t timeout_polls);
int camss_csid_rdi_start(const struct camss_io_ops *io, uint64_t csid_base,
                         const struct camss_csid_rdi_cfg *cfg);
int camss_csid_rdi_stop(const struct camss_io_ops *io, uint64_t csid_base,
                        uint8_t rdi_path, uint32_t timeout_polls);

/* =========================================================================
 * VFE / IFE-Lite 1190 RDI AXI DMA Ping-Pong Ring Manager
 * ========================================================================= */
#define CAMSS_RING_MIN_SLOTS    2u
#define CAMSS_RING_MAX_SLOTS    8u

enum camss_slot_state {
    CAMSS_SLOT_FREE      = 0,
    CAMSS_SLOT_HW_PING   = 1,
    CAMSS_SLOT_HW_PONG   = 2,
    CAMSS_SLOT_READY     = 3,
    CAMSS_SLOT_CONSUMER  = 4,
};

struct camss_dma_slot {
    uint64_t iova;
    uint64_t size_bytes;
    uint64_t sequence;
    uint64_t timestamp;
    enum camss_slot_state state;
};

enum camss_pipeline_state {
    CAMSS_PIPE_IDLE      = 0,
    CAMSS_PIPE_CONFIGURED= 1,
    CAMSS_PIPE_STREAMING = 2,
    CAMSS_PIPE_QUIESCING = 3,
    CAMSS_PIPE_FAULT     = 4,
};

struct camss_rdi_ring {
    uint64_t ife_base;
    uint64_t iova_min;
    uint64_t iova_max;          /* exclusive */
    uint32_t wm_index;          /* 0..3 */
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;            /* CAMSS_FMT_RAW10_MIPI / RAW12_MIPI */
    uint64_t frame_bytes;
    uint32_t slot_count;
    struct camss_dma_slot slots[CAMSS_RING_MAX_SLOTS];
    uint32_t ping_idx;
    uint32_t pong_idx;
    uint32_t next_alloc_idx;
    uint32_t consumer_idx;
    uint32_t active_bank;       /* 0 = ping next to complete, 1 = pong next to complete */
    uint64_t next_seq;
    uint64_t frames_done;
    uint64_t frames_dropped;
    uint64_t overflow_irqs;
    enum camss_pipeline_state state;
};

/* Stride/byte calculation helpers with strict overflow checks */
int camss_calc_raw_stride(uint32_t width, uint32_t format,
                          uint32_t align, uint32_t *out_stride);
int camss_calc_frame_bytes(uint32_t width, uint32_t height, uint32_t format,
                           uint32_t align, uint32_t *out_stride,
                           uint64_t *out_bytes);

int camss_rdi_ring_init(struct camss_rdi_ring *ring,
                        uint64_t ife_base, uint32_t wm_index,
                        uint64_t iova_min, uint64_t iova_max,
                        uint32_t width, uint32_t height, uint32_t format,
                        const uint64_t *slot_iovas, const uint64_t *slot_sizes,
                        uint32_t slot_count);
int camss_rdi_ring_start(const struct camss_io_ops *io, struct camss_rdi_ring *ring);
int camss_rdi_ring_handle_irq(const struct camss_io_ops *io, struct camss_rdi_ring *ring,
                              uint64_t now_ts, uint32_t *out_ready_slot);
int camss_rdi_ring_acquire(struct camss_rdi_ring *ring, uint32_t *out_slot_idx);
int camss_rdi_ring_release(struct camss_rdi_ring *ring, uint32_t slot_idx);
int camss_rdi_ring_quiesce(const struct camss_io_ops *io, struct camss_rdi_ring *ring,
                           uint32_t timeout_polls);

/* Full pipeline helper: clean power-down/quiesce of IFE RDI -> CSID -> CSIPHY */
int camss_pipeline_quiesce(const struct camss_io_ops *io,
                           struct camss_rdi_ring *ring,
                           uint64_t csid_base, uint8_t rdi_path,
                           uint64_t phy_base, uint32_t timeout_polls);

/* Populate 120-byte /dev/hakios-camera RWFRAME1 header */
int camss_fill_rwframe_hdr(struct camss_rwframe_hdr *hdr,
                           const struct camss_rdi_ring *ring,
                           uint32_t slot_idx, uint8_t sensor_idx,
                           uint8_t bayer_order, uint32_t black_level,
                           const char *chip_name);

/* =========================================================================
 * v3: OTA-Verified Sensor Chip-ID Probe Table + RAW10 -> NV12 Preview Bridge
 * Source: platform/venice-camera-cellular-v1/stock.json (M261DB OTA)
 * ========================================================================= */
#define CAMSS_PREVIEW_NV12_ALIGN    64u
#define CAMSS_PREVIEW_FOURCC_420V   0x34323076u /* '420v' */
#define CAMSS_PREVIEW_MATRIX_709    1u

struct camss_sensor_id_spec {
    uint8_t  cell_index;
    uint8_t  i2c_addr_7bit;
    uint8_t  csiphy_index;
    uint8_t  requires_pmh0110_i3c_mux; /* 1 for rear_wide CAM_I3CSELECT */
    uint16_t chip_id_reg;
    uint16_t expected_chip_id;
    uint32_t csiphy_espi_intid;
    uint64_t i2c_base;
    const char *candidates; /* e.g. "wide_a|wide_b" (ambiguous A/B modules share ID) */
};

struct camss_preview_surface_desc {
    uint32_t pixel_format;   /* '420v' */
    uint32_t width;
    uint32_t height;
    uint32_t y_stride;       /* 64-byte aligned */
    uint32_t y_offset;
    uint32_t y_bytes;
    uint32_t uv_stride;      /* 64-byte aligned */
    uint32_t uv_offset;
    uint32_t uv_bytes;
    uint32_t total_bytes;
    uint8_t  ycbcr_matrix;   /* 1 = BT.709 */
    uint8_t  sensor_idx;
    uint8_t  reserved[2];
};

const struct camss_sensor_id_spec *camss_get_sensor_id_specs(uint32_t *out_count);
/* Ambiguity-safe lookup by (i2c_base, 7-bit addr, chip_id). Returns matching slot or CAMSS_ERR_INVAL. */
int camss_lookup_sensor_by_id(uint64_t i2c_base, uint8_t addr_7bit, uint16_t chip_id,
                              const struct camss_sensor_id_spec **out_spec);
/* Compute 64B-aligned NV12 MiniIOSurface descriptor for cameracaptured live preview. */
int camss_build_preview_surface_desc(uint32_t width, uint32_t height, uint8_t sensor_idx,
                                     struct camss_preview_surface_desc *out);
/* Pure-integer MIPI RAW10 packed Bayer -> NV12 ('420v') preview frame converter (zero FP/SIMD). */
int camss_raw10_to_nv12_preview(const uint8_t *raw10, uint32_t raw_stride,
                                uint32_t width, uint32_t height, uint8_t bayer_order,
                                const struct camss_preview_surface_desc *surf,
                                uint8_t *nv12_out, uint32_t nv12_cap);

/* =========================================================================
 * v4: Boot-arg Gated (camss_probe=) CCI Sensor-ID Probe & RDI0->NV12 Contract
 *
 * SAFETY INVARIANTS:
 *   - Default camss_probe=0: ZERO MMIO, ZERO CCI/CSIPHY/CSID/IFE accesses.
 *   - ZERO PMIC voltage rail mutations (read-only audit only; pmic_writes == 0).
 *   - DT note: vendor_boot-0-merged.dts binds qcom,cam-sensor0..3 as
 *     compatible="qcom,cam-i2c-sensor" under QUPv3 GENI I2C (14/9/8/15), while
 *     cam_cci0@0x0941b000 and cam_cci1@0x0941c000 are also enabled (37.5 MHz).
 *   - rear_wide (0xbf89) requires external PMH0110 GPIO13 CAM_I3CSELECT mux;
 *     fails closed as CAMSS_PROBE_ST_MUX_REQUIRED unless caller confirms ready.
 *   - live_hw_verified stays 0 until real on-device RDI frames are confirmed.
 * ========================================================================= */
#define CAMSS_BOOT_ARG_PROBE            "camss_probe"
#define CAMSS_PROBE_MODE_OFF            0u
#define CAMSS_PROBE_MODE_ID_SCAN        1u
#define CAMSS_PROBE_MODE_RDI0_CONTRACT  2u
#define CAMSS_SENSOR_MASK_ALL           0x0fu

#define CAMSS_RDI0_DELIV_MAGIC          0x3231564e30494452ULL /* "RDI0NV12" LE */
#define CAMSS_RDI0_DELIV_VERSION        1u
#define CAMSS_DELIV_FLAG_CONTRACT_ONLY  (1u << 0)
#define CAMSS_DELIV_FLAG_LIVE_HW        (1u << 1)
#define CAMSS_DELIV_FLAG_OVERFLOW_SEEN  (1u << 2)
#define CAMSS_DELIV_FLAG_AMBIGUOUS_MOD  (1u << 3)

enum camss_probe_state {
    CAMSS_PROBE_ST_UNPROBED     = 0,
    CAMSS_PROBE_ST_DISABLED     = 1,
    CAMSS_PROBE_ST_MATCHED      = 2,
    CAMSS_PROBE_ST_MISMATCH     = 3,
    CAMSS_PROBE_ST_NACK_ABSENT  = 4,
    CAMSS_PROBE_ST_TIMEOUT      = 5,
    CAMSS_PROBE_ST_MUX_REQUIRED  = 6,
    CAMSS_PROBE_ST_ERROR         = 7,
    CAMSS_PROBE_ST_COMPLETE      = 8,
    CAMSS_PROBE_ST_BUS_COLLISION = 9,
};

struct camss_sensor_probe_meta {
    uint8_t  cell_index;
    uint8_t  i2c_bus_num;             /* QUPv3 GENI I2C index (14, 9, 8, 15) */
    uint8_t  i2c_addr_7bit;
    uint8_t  i2c_addr_8bit;
    uint8_t  addr_type;               /* bytes: 2 */
    uint8_t  data_type;               /* bytes: 2 */
    uint8_t  dt_i2c_mode;             /* stock.json i2c_mode (3 = custom 1 MHz) */
    uint8_t  csiphy_index;
    uint8_t  mclk_tlmm_gpio;
    uint8_t  reset_tlmm_gpio;
    uint8_t  requires_pmh0110_i3c_mux;
    uint8_t  is_ambiguous_ab;         /* 1 for wide_a|wide_b and tele_a|tele_b */
    uint16_t chip_id_reg;
    uint16_t expected_chip_id;
    uint16_t id_mask;                 /* effective 16-bit comparison mask */
    uint16_t reserved;
    uint32_t csiphy_espi_intid;
    uint64_t i2c_base;
    uint64_t csiphy_base;
    const char *candidates;
};

struct camss_sensor_probe_result {
    uint8_t  cell_index;
    uint8_t  i2c_bus_num;
    uint8_t  slave_7bit;
    uint8_t  matched;
    uint8_t  pmh0110_mux_blocked;
    uint8_t  reserved[3];
    uint16_t chip_id_reg;
    uint16_t expected_id;
    uint16_t read_id;
    uint16_t id_mask;
    int32_t  cci_rc;
    enum camss_probe_state state;
    const char *candidates;
};

struct camss_probe_ctx {
    uint32_t boot_arg_mode;
    uint64_t cci_base;
    uint8_t  cci_master;
    uint8_t  pmh0110_mux_ready;
    uint8_t  sensor_mask;
    uint8_t  pmic_rail_mutations;     /* hard invariant: always 0 */
    enum camss_cci_mode cci_mode;
    enum camss_probe_state state;
    uint32_t sensors_probed;
    uint32_t sensors_matched;
    uint32_t sensors_mismatch;
    uint32_t sensors_nack;
    uint32_t sensors_timeout;
    uint32_t sensors_mux_blocked;
    uint32_t mmio_ops_issued;
    struct camss_sensor_probe_result results[VENICE_SENSOR_COUNT];
};

struct camss_rdi0_delivery_desc {
    uint64_t magic;                   /* CAMSS_RDI0_DELIV_MAGIC */
    uint32_t version;                 /* CAMSS_RDI0_DELIV_VERSION */
    uint32_t flags;
    uint8_t  sensor_idx;
    uint8_t  rdi_path;                /* 0 for RDI0 */
    uint8_t  wm_index;                /* 0 for WM0 */
    uint8_t  vc;                      /* 0 */
    uint8_t  csi_dt;                  /* MIPI_CSI2_DT_RAW10 */
    uint8_t  bayer_order;
    uint16_t chip_id;
    uint64_t sequence;
    uint64_t timestamp;
    uint64_t raw_iova;
    uint32_t raw_stride;
    uint32_t reserved;
    uint64_t raw_bytes;
    struct camss_preview_surface_desc nv12_surf;
    struct camss_rwframe_hdr          rwframe;
    const char *candidates;
};

struct camss_rdi0_delivery_ring {
    struct camss_rdi_ring             rdi;
    struct camss_preview_surface_desc nv12_surf;
    struct camss_rdi0_delivery_desc   pending[CAMSS_RING_MAX_SLOTS];
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    uint32_t boot_arg_mode;
    uint64_t delivered;
    uint64_t dropped;
    uint64_t convert_errors;
    uint16_t chip_id;
    uint8_t  sensor_idx;
    uint8_t  bayer_order;
    uint8_t  live_hw_verified;        /* honestly 0 until on-device frames confirmed */
    uint8_t  reserved[3];
};

const struct camss_sensor_probe_meta *camss_get_sensor_probe_meta(uint32_t *out_count);
int camss_is_allowed_cci_base(uint64_t cci_base);
int camss_cci_build_id_read_frame(uint8_t slave_7bit, uint16_t reg_addr,
                                  uint32_t *out_words, uint32_t max_words,
                                  uint32_t *out_count);
int camss_cci_read_chip_id(const struct camss_io_ops *io, uint64_t cci_base,
                           uint8_t master, uint8_t slave_7bit,
                           uint16_t reg_addr, uint32_t timeout_polls,
                           uint16_t *out_chip_id);
int camss_probe_sensors_cci(const struct camss_io_ops *io, uint32_t probe_mode,
                            uint64_t cci_base, uint8_t cci_master,
                            enum camss_cci_mode cci_mode,
                            uint32_t timeout_polls, uint8_t pmh0110_mux_ready,
                            uint8_t sensor_mask, struct camss_probe_ctx *out);
int camss_boot_probe_from_args(const struct camss_io_ops *io, uint64_t cci_base,
                               uint8_t cci_master, uint32_t timeout_polls,
                               uint8_t pmh0110_mux_ready,
                               struct camss_probe_ctx *out);
int camss_raw10_to_nv12_preview_checked(const uint8_t *raw10, uint32_t raw_cap,
                                        uint32_t raw_stride, uint32_t width,
                                        uint32_t height, uint8_t bayer_order,
                                        const struct camss_preview_surface_desc *surf,
                                        uint8_t *nv12_out, uint32_t nv12_cap);
int camss_rdi0_build_csid_phy_plan(uint8_t cell_index,
                                   struct camss_csiphy_cfg *out_phy,
                                   struct camss_csid_rdi_cfg *out_csid,
                                   uint64_t *out_phy_base,
                                   uint64_t *out_csid_base,
                                   uint64_t *out_ife_base);
int camss_rdi0_delivery_init(struct camss_rdi0_delivery_ring *dr,
                             uint32_t probe_mode, uint8_t sensor_idx,
                             uint8_t bayer_order, uint64_t ife_base,
                             uint64_t iova_min, uint64_t iova_max,
                             uint32_t width, uint32_t height,
                             const uint64_t *slot_iovas,
                             const uint64_t *slot_sizes,
                             uint32_t slot_count);
int camss_rdi0_delivery_step_raw10(const struct camss_io_ops *io,
                                   struct camss_rdi0_delivery_ring *dr,
                                   const uint8_t *raw10_cpu_va, uint32_t raw_cap,
                                   uint8_t *nv12_out, uint32_t nv12_cap,
                                   uint64_t now_ts,
                                   struct camss_rdi0_delivery_desc *out_desc);
int camss_rdi0_delivery_pop(struct camss_rdi0_delivery_ring *dr,
                            struct camss_rdi0_delivery_desc *out_desc);
int camss_rdi0_delivery_quiesce(const struct camss_io_ops *io,
                                struct camss_rdi0_delivery_ring *dr,
                                uint64_t csid_base, uint8_t rdi_path,
                                uint64_t phy_base, uint32_t timeout_polls);

/* =========================================================================
 * Round 2 Hardware Audit Additions:
 *   - 36-bit expanded_memory SMMU IOVA -> WM IMAGE_ADDR (iova >> 8) + ADDR_CFG (iova & 0xff)
 *   - CAM_CC (0x0956d000) GDSC/CBCR power-up sequence & synchronous-SError preflight guard
 *   - Multi-bus sensor address collision validator (0x10 shared across i2c14 vs i2c9)
 * ========================================================================= */
int camss_format_wm_iova_36bit(uint64_t iova,
                               uint32_t *out_image_addr_reg,
                               uint32_t *out_addr_cfg_reg);
int camss_camcc_enable_rdi_power(const struct camss_io_ops *io,
                                 uint8_t csiphy_index,
                                 uint8_t enable_cci_mask,
                                 uint32_t timeout_polls);
int camss_camcc_preflight_ready(const struct camss_io_ops *io,
                                uint64_t target_mmio_base);
int camss_validate_sensor_bus_routing(uint8_t sensor_mask,
                                      const uint64_t *bus_bases,
                                      const uint8_t *bus_masters,
                                      uint8_t pmh0110_mux_per_sensor);

/* Round 5 Mission 5B Additions:
 *   - 4-Bank 12 GB High-DRAM 40-bit PA (excluding 30 GiB MMIO hole) -> 36-bit IFE SMMU Stage-1 validator
 *   - VPU40/VPU50-compatible 128B-stride / 32-row-scanline / 4K-DMA NV12 surface descriptor builder */
int camss_validate_dma_pa_and_iova(uint64_t phys_pa, uint64_t iova,
                                   uint64_t size_bytes, uint8_t smmu_s1_mapped);
int camss_build_vpu_nv12_surface_desc(uint32_t width, uint32_t height, uint8_t sensor_idx,
                                      struct camss_preview_surface_desc *out);

#ifdef __cplusplus
}
#endif

#endif /* _VENICE_CAMSS_RDI_H_ */
