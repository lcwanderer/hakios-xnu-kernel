/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * st21nfc_nci_probe.h -- Gated (nfc_probe=, default 0 = ZERO MMIO) ST21NFC
 * I2C/NCI CORE_RESET/INIT probe state machine for SM8950 ("venice").
 *
 * DTS evidence verified read-only across:
 *   - inputs/xiaomi/dt/vendor_boot-{0..3}-merged.dts
 *   - inputs/xiaomi/dt/dtbo-0.dts (fragment@430, fragment@431, fragment@432)
 * Verified hardware nodes:
 *   - Parent QUP wrapper: qupv3_id_4: geniqup@1ac0000
 *       reg = <0x0 0x1ac0000 0x0 0x2000>, m-ahb=<gcc 0xa3>, s-ahb=<gcc 0xa4>, iommus=<0x22 0x123 0>
 *   - I2C controller: i2c21: i2c@1a88000 (alias i2c21)
 *       reg = <0x0 0x1a88000 0x0 0x4000>, clock-frequency = <0xf4240> (1,000,000 Hz)
 *       interrupts = <GIC_ESPI 0x39a (922) LEVEL_HIGH>, clocks = <gcc 0x90 (144)> ("se")
 *       dmas = gpi_dma4 (phandle 0x16c, tx ch0 / rx ch1, se=2, proto=3)
 *       pinctrl: gpio32 (qup4_se2_l0 SDA, pull-up, 2 mA), gpio33 (qup4_se2_l1 SCL, pull-up, 2 mA)
 *   - NFC device: st21nfc: st21nfc@08
 *       compatible = "st,st21nfc", reg = <0x08>
 *       reset-gpios  = tlmm 34 (0x22) [nfc_enable_active, bias-disable, 2 mA]
 *       clkreq-gpios = tlmm 35 (0x23) [nfc_enable_active, bias-disable, 2 mA]
 *       irq-gpios    = tlmm 61 (0x3d) [nfc_int_active, bias-pull-down, 2 mA, "nfc_irq"]
 *   - Companion SE GPIO: st54spi_gpio ("st,st54spi_gpio")
 *       gpio-power_nreset = tlmm 124 (0x7c)
 *   - TLMM controller: pinctrl@f000000 (reg = <0x0 0xf000000 0x0 0x1000000>)
 *
 * Naming note: uses nfc_st21_probe_* prefix so it has ZERO symbol collisions with
 * drivers/xnu-venice-p4-conn-v4/out/typec_nfc_venice.o (hakios_nfc_*).
 *
 * Safety invariants:
 *   - nfc_probe= defaults to 0 (ZERO MMIO, fail-closed disabled).
 *   - Zero PMIC voltage rail mutations.
 *   - Strictly freestanding, zero FP/SIMD, zero dc zva, zero startup sections.
 */
#ifndef ST21NFC_NCI_PROBE_H
#define ST21NFC_NCI_PROBE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* DT-verified ST21NFC / i2c21 constants */
#define NFC_ST21_TLMM_PA                0x0f000000u
#define NFC_ST21_QUP_WRAPPER_PA         0x01ac0000u
#define NFC_ST21_QUP_WRAPPER_SIZE       0x00002000u
#define NFC_ST21_QUP_M_AHB_CLK_ID       0xa3u
#define NFC_ST21_QUP_S_AHB_CLK_ID       0xa4u
#define NFC_ST21_I2C21_PA               0x01a88000u
#define NFC_ST21_I2C21_SIZE             0x00004000u
#define NFC_ST21_I2C21_CLK_HZ           1000000u     /* 0xf4240 */
#define NFC_ST21_I2C21_GIC_ESPI         0x39au       /* 922, LEVEL_HIGH */
#define NFC_ST21_GCC_SE_CLK_ID          0x90u        /* 144 */
#define NFC_ST21_I2C_ADDR               0x08u
#define NFC_ST21_GPIO_SDA               32u
#define NFC_ST21_GPIO_SCL               33u
#define NFC_ST21_GPIO_RESET             34u          /* 0x22 */
#define NFC_ST21_GPIO_CLKREQ            35u          /* 0x23 */
#define NFC_ST21_GPIO_IRQ               61u          /* 0x3d */
#define NFC_ST21_GPIO_ST54_PWR_NRESET   124u         /* 0x7c */

/* NCI 2.0 / 1.x frame constants */
#define NFC_NCI_HDR_LEN                 3u
#define NFC_NCI_MT_CMD                  1u
#define NFC_NCI_MT_RSP                  2u
#define NFC_NCI_MT_NTF                  3u
#define NFC_NCI_GID_CORE                0x0u
#define NFC_NCI_OID_CORE_RESET          0x00u
#define NFC_NCI_OID_CORE_INIT           0x01u
#define NFC_NCI_STATUS_OK               0x00u
#define NFC_NCI_RESET_KEEP_CFG          0x00u
#define NFC_NCI_RESET_RESET_CFG         0x01u
#define NFC_NCI_VER_2_0                 0x20u
#define NFC_NCI_VER_1_X_MIN             0x10u

/* QUPv3 GENI SE register offsets & clock-gate SError preflight constants
 * (verified against SM8950 i2c-qcom-geni.ko / qcom-geni-se-msm.ko) */
#define NFC_GENI_STATUS_OFF             0x0040u
#define NFC_GENI_M_CMD_ACTIVE           (1u << 0)
#define NFC_GENI_FW_REV_RO_OFF          0x0068u
#define NFC_GENI_FW_PROTO_SHIFT         8u
#define NFC_GENI_FW_PROTO_MASK          0xffu
#define NFC_GENI_PROTO_I2C              3u
#define NFC_GENI_HW_PARAM_0_OFF         0x0e24u
#define NFC_GCC_CBCR_CLK_ENABLE         (1u << 0)
#define NFC_GCC_CBCR_CLK_OFF            (1u << 31)

#define NFC_PROBE_OK                    0
#define NFC_PROBE_ERR_DISABLED          (-19)        /* -ENODEV: nfc_probe=0 */
#define NFC_PROBE_ERR_EINVAL            (-22)
#define NFC_PROBE_ERR_NOSPC             (-28)
#define NFC_PROBE_ERR_STATE             (-71)        /* -EPROTO */
#define NFC_PROBE_ERR_BAD_PKT           (-74)        /* -EBADMSG */
#define NFC_PROBE_ERR_STATUS            (-5)         /* -EIO */
#define NFC_PROBE_ERR_TIMEOUT           (-60)        /* -ETIMEDOUT */
#define NFC_PROBE_ERR_NO_TRANSPORT      (-6)         /* -ENXIO */
#define NFC_PROBE_ERR_CLK_UNGATED       (-11)        /* -EAGAIN: QUP SE/AHB clk OFF (SError guard) */

struct nfc_st21_hw_plan {
	uint32_t tlmm_pa;
	uint32_t qup_wrapper_pa;
	uint32_t i2c_pa;
	uint32_t i2c_size;
	uint32_t i2c_clk_hz;
	uint32_t gic_espi;
	uint32_t gcc_se_clk_id;
	uint32_t i2c_addr;
	uint32_t gpio_sda;
	uint32_t gpio_scl;
	uint32_t gpio_reset;
	uint32_t gpio_clkreq;
	uint32_t gpio_irq;
	uint32_t gpio_st54_pwr_nreset;
	uint8_t  nfcd_conclave_gated;
	uint8_t  reserved[3];
};

enum nfc_probe_state {
	NFC_PROBE_DISABLED = 0,
	NFC_PROBE_GATED_IDLE,
	NFC_PROBE_RESET_CMD_BUILT,
	NFC_PROBE_WAIT_RESET_RSP,
	NFC_PROBE_WAIT_RESET_NTF,
	NFC_PROBE_INIT_CMD_BUILT,
	NFC_PROBE_WAIT_INIT_RSP,
	NFC_PROBE_READY,
	NFC_PROBE_FAILED
};

struct nfc_probe_i2c_ops {
	void *ctx;
	int  (*write_fn)(void *ctx, uint8_t addr7, const uint8_t *buf, uint32_t len);
	int  (*read_fn)(void *ctx, uint8_t addr7, uint8_t *buf, uint32_t cap, uint32_t *out_len);
	int  (*get_irq_fn)(void *ctx);
};

struct nfc_st21_probe_ctx {
	enum nfc_probe_state state;
	uint8_t              gate_enabled;   /* 1 only when nfc_probe != 0 */
	uint8_t              reset_cfg;      /* 0=KeepConfig, 1=ResetConfig */
	uint8_t              nci_version;
	uint8_t              reset_reason;
	uint8_t              cfg_status;
	uint8_t              mfg_id;
	uint8_t              max_la_cnt;
	uint8_t              max_ctrl_pkt_len;
	uint8_t              num_rf_intf;
	uint8_t              last_status;
	uint8_t              mfg_info_len;
	uint8_t              reserved[1];
	uint32_t             nfcc_features;
	uint32_t             tx_cmds;
	uint32_t             rx_pkts;
	uint32_t             mmio_ops;       /* strictly 0 when gate_enabled == 0 */
	uint32_t             timeouts;
	int32_t              last_err;
	struct nfc_st21_hw_plan hw_plan;
};

void nfc_st21_get_hw_plan(struct nfc_st21_hw_plan *out);
void nfc_st21_probe_init(struct nfc_st21_probe_ctx *ctx, uint32_t nfc_probe_boot_arg,
                         uint8_t reset_cfg);
int  nfc_st21_probe_is_mmio_allowed(const struct nfc_st21_probe_ctx *ctx);
int  nfc_st21_probe_next_cmd(struct nfc_st21_probe_ctx *ctx,
                             uint8_t *out, uint32_t cap, uint32_t *out_len);
int  nfc_st21_probe_on_rx(struct nfc_st21_probe_ctx *ctx,
                          const uint8_t *pkt, uint32_t len);
int  nfc_st21_probe_run_step(struct nfc_st21_probe_ctx *ctx,
                             const struct nfc_probe_i2c_ops *ops);
void nfc_st21_probe_reset(struct nfc_st21_probe_ctx *ctx);

/* QUPv3 GENI I2C clock-gate & FW-protocol SError preflight:
 * Refuses to read i2c21@0x1a88000 MMIO unless m-ahb, s-ahb, and se CBCRs report ON! */
struct nfc_geni_mmio_ops {
	void     *ctx;
	uint32_t (*read_gcc_cbcr)(void *ctx, uint32_t clk_id);
	uint32_t (*read_se_reg32)(void *ctx, uint32_t se_pa, uint32_t reg_off);
};
int  nfc_st21_geni_preflight(struct nfc_st21_probe_ctx *ctx,
                             const struct nfc_geni_mmio_ops *mmio,
                             uint32_t *out_tx_fifo_depth);

#ifdef __cplusplus
}
#endif

#endif /* ST21NFC_NCI_PROBE_H */
