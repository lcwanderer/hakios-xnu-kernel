/* SPDX-License-Identifier: APSL-2.0 */
/*
 * ir_spi_proto.h -- IR Blaster (ir-spi on QUPv3_2 SE3 spi11@88c000)
 * carrier modulator, NEC/RC-5 encoder & gated ir_probe= timing state machine
 * for SM8950 ("venice").
 *
 * DTS evidence verified read-only across inputs/xiaomi/dt/vendor_boot-{0..3}-merged.dts:
 *   - Parent wrapper: qupv3_id_2: geniqup@8c0000 (L3994-4007, m-ahb=0x9f, s-ahb=0xa0, iommus=0x23)
 *   - Controller: spi11: spi@88c000 (L4362-4378, phandle 0x3e9)
 *       compatible = "qcom,geni-spi"
 *       reg        = <0x0 0x88c000 0x0 0x4000>
 *       interrupts = <GIC_ESPI 0x1a4 (420) LEVEL_HIGH>
 *       clocks     = <gcc 0x75 (117)> ("se")
 *       dmas       = gpi_dma2 (phandle 0xb4, tx ch0 / rx ch1, se=3, proto=1)
 *       status     = "ok"
 *   - Child node: ir-spi@0 (L4380-4385)
 *       compatible        = "ir-spi"
 *       reg               = <0>
 *       spi-max-frequency = <0x124f800>  // 19,200,000 Hz (19.2 MHz)
 *       status            = "ok"
 *   - TLMM pinctrl@f000000 (L8725-8755):
 *       active: gpio123, func="qup2_se3_l1" (MOSI TX), bias-disable, 6 mA, output-low
 *       sleep:  gpio123, func="gpio", bias-disable, 2 mA
 *   - PMIC level-shifter (pmh0110@3/pinctrl@8800, L18468-18486, read-only metadata):
 *       ir_spi_ls_1p2_active: gpio5, power-source=2, input, paired
 *       ir_spi_ls_1p8_active: gpio6, power-source=1, output, paired
 *
 * Safety invariant: ir_probe= defaults to 0 (ZERO MMIO, fail-closed disabled).
 * Zero PMIC voltage rail mutations; zero FP/SIMD; zero dc zva; zero startup sections.
 */
#ifndef IR_SPI_PROTO_H
#define IR_SPI_PROTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IR_SPI_TLMM_PA          0x0f000000u
#define IR_SPI_QUP_WRAPPER_PA   0x008c0000u
#define IR_SPI_QUP_WRAPPER_SIZE 0x00002000u
#define IR_SPI_QUP_M_AHB_CLK_ID 0x9fu
#define IR_SPI_QUP_S_AHB_CLK_ID 0xa0u
#define IR_SPI_SE3_PA           0x0088c000u
#define IR_SPI_SE3_SIZE         0x00004000u
#define IR_SPI_SE3_GIC_ESPI     0x1a4u      /* 420, LEVEL_HIGH */
#define IR_SPI_GCC_SE_CLK_ID    0x75u       /* 117 */
#define IR_SPI_TLMM_MOSI_GPIO   123u        /* qup2_se3_l1, 6 mA */
#define IR_SPI_PMIC_LS_1P2_GPIO 5u
#define IR_SPI_PMIC_LS_1P8_GPIO 6u
#define IR_SPI_MAX_FREQ_HZ      19200000u   /* 0x124f800 */
#define IR_SPI_DEFAULT_CARRIER  38000u      /* NEC/consumer IR standard */
#define IR_SPI_DEFAULT_FREQ_HZ  3800000u    /* 100 SPI bits per 38 kHz period */
#define IR_SPI_MAX_BURST_US     200000u     /* 200 ms thermal cap */
#define IR_SPI_COOLDOWN_MS      100u
#define IR_SPI_MAX_FREQ_ERR_PPM 50000u      /* 5.0% carrier accuracy limit */

/* QUPv3 GENI SPI register offsets & clock-gate SError preflight constants */
#define IR_GENI_STATUS_OFF      0x0040u
#define IR_GENI_M_CMD_ACTIVE    (1u << 0)
#define IR_GENI_FW_REV_RO_OFF   0x0068u
#define IR_GENI_PROTO_SPI       1u
#define IR_GENI_HW_PARAM_0_OFF  0x0e24u
#define IR_GCC_CBCR_CLK_ENABLE  (1u << 0)
#define IR_GCC_CBCR_CLK_OFF     (1u << 31)

#define IR_OK                   0
#define IR_ERR_EINVAL           (-22)
#define IR_ERR_NOSPC            (-28)
#define IR_ERR_THERMAL_CAP      (-16)
#define IR_ERR_DISABLED         (-19)       /* -ENODEV: ir_probe=0 gate active */
#define IR_ERR_STATE            (-71)       /* -EPROTO: invalid probe state step */
#define IR_ERR_TOLERANCE        (-34)       /* -ERANGE: carrier timing err > 5% */
#define IR_ERR_CLK_UNGATED      (-11)       /* -EAGAIN: QUP SE/AHB clk OFF (SError guard) */

struct ir_spi_cfg {
	uint32_t spi_freq_hz;     /* <= IR_SPI_MAX_FREQ_HZ */
	uint32_t carrier_hz;      /* typically 36000/38000/40000/56000 */
	uint32_t duty_pct;        /* 10..50 (typically 33) */
	uint32_t max_burst_us;    /* <= IR_SPI_MAX_BURST_US */
	uint32_t cooldown_ms;
};

struct ir_spi_state {
	struct ir_spi_cfg cfg;
	uint64_t          last_tx_end_ms;
	uint32_t          tx_count;
	uint32_t          tx_blocked_cooldown;
};

struct ir_bitstream {
	uint8_t  *buf;
	uint32_t  cap_bytes;
	uint32_t  bit_pos;
	uint32_t  total_us;
};

struct ir_spi_hw_plan {
	uint32_t qup_wrapper_pa;
	uint32_t spi_se3_pa;
	uint32_t gic_espi;
	uint32_t gcc_se_clk_id;
	uint32_t mosi_gpio;
	uint32_t pmic_ls_1p2_gpio;
	uint32_t pmic_ls_1p8_gpio;
	uint32_t spi_freq_hz;
	uint8_t  chip_select;
	uint8_t  tx_only;
	uint8_t  reserved[2];
};

enum ir_probe_state {
	IR_PROBE_DISABLED = 0,
	IR_PROBE_GATED_IDLE,
	IR_PROBE_HW_PLAN_READY,
	IR_PROBE_TIMING_CHECKED,
	IR_PROBE_ARMED_TX,
	IR_PROBE_FAILED
};

/* Integer-only carrier timing descriptor (zero FP/SIMD). */
struct ir_carrier_timing {
	uint32_t target_carrier_hz;
	uint32_t spi_freq_hz;
	uint32_t spi_bits_per_cycle;
	uint32_t high_bits;
	uint32_t low_bits;
	uint32_t actual_carrier_hz;
	uint32_t period_ns;
	uint32_t high_ns;
	uint32_t low_ns;
	uint32_t duty_actual_pct;
	int32_t  freq_err_ppm;
	uint32_t max_frame_us;
};

struct ir_probe_ctx {
	enum ir_probe_state      state;
	uint8_t                  gate_enabled;   /* 1 only when ir_probe != 0 */
	uint8_t                  hw_bound;       /* 0 in offline/software-only mode */
	uint8_t                  reserved[2];
	int32_t                  last_err;
	uint32_t                 mmio_ops;       /* strictly 0 when gate_enabled == 0 */
	struct ir_spi_state      tx_state;
	struct ir_spi_hw_plan    hw_plan;
	struct ir_carrier_timing timing;
};

void ir_spi_init(struct ir_spi_state *st, const struct ir_spi_cfg *cfg);
int  ir_spi_encode_raw(const struct ir_spi_cfg *cfg, const uint32_t *pulses_us,
                       uint32_t count, struct ir_bitstream *out);
int  ir_spi_encode_nec(const struct ir_spi_cfg *cfg, uint8_t addr, uint8_t cmd,
                       struct ir_bitstream *out);
int  ir_spi_encode_nec_repeat(const struct ir_spi_cfg *cfg, struct ir_bitstream *out);
int  ir_spi_encode_rc5(const struct ir_spi_cfg *cfg, uint8_t toggle, uint8_t addr,
                       uint8_t cmd, struct ir_bitstream *out);
int  ir_spi_build_hw_plan(const struct ir_spi_cfg *cfg, struct ir_spi_hw_plan *out);
int  ir_spi_can_tx(struct ir_spi_state *st, uint64_t now_ms, uint32_t burst_us);
void ir_spi_record_tx(struct ir_spi_state *st, uint64_t end_ms);

/* Gated ir_probe= (default 0 = ZERO MMIO) carrier timing state machine. */
void ir_probe_init(struct ir_probe_ctx *ctx, uint32_t ir_probe_boot_arg,
                   const struct ir_spi_cfg *cfg);
int  ir_probe_is_mmio_allowed(const struct ir_probe_ctx *ctx);
int  ir_probe_compute_timing(const struct ir_spi_cfg *cfg,
                             struct ir_carrier_timing *out);
int  ir_probe_step(struct ir_probe_ctx *ctx, uint64_t now_ms, uint32_t burst_us);
void ir_probe_reset(struct ir_probe_ctx *ctx);

/* QUPv3 GENI SPI clock-gate & FW-protocol SError preflight:
 * Refuses to read spi11@0x88c000 MMIO unless m-ahb, s-ahb, and se CBCRs report ON! */
struct ir_geni_mmio_ops {
	void     *ctx;
	uint32_t (*read_gcc_cbcr)(void *ctx, uint32_t clk_id);
	uint32_t (*read_se_reg32)(void *ctx, uint32_t se_pa, uint32_t reg_off);
};
int  ir_spi_geni_preflight(struct ir_probe_ctx *ctx,
                           const struct ir_geni_mmio_ops *mmio,
                           uint32_t *out_tx_fifo_depth);

#ifdef __cplusplus
}
#endif

#endif /* IR_SPI_PROTO_H */
