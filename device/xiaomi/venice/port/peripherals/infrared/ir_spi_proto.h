/* SPDX-License-Identifier: MIT */
#ifndef VENICE_INFRARED_IR_SPI_PROTO_H
#define VENICE_INFRARED_IR_SPI_PROTO_H

#include <stdint.h>
#define IR_SPI_MAX_FREQ_HZ      19200000u   /* 0x124f800 */
#define IR_SPI_DEFAULT_CARRIER  38000u      /* NEC/consumer IR standard */
#define IR_SPI_DEFAULT_FREQ_HZ  3800000u    /* 100 SPI bits per 38 kHz period */
#define IR_SPI_MAX_BURST_US     200000u     /* 200 ms thermal cap */
#define IR_SPI_COOLDOWN_MS      100u
#define IR_SPI_MAX_FREQ_ERR_PPM 50000u      /* 5.0% carrier accuracy limit */

#define IR_OK                   0
#define IR_ERR_EINVAL           (-22)
#define IR_ERR_NOSPC            (-28)
#define IR_ERR_THERMAL_CAP      (-16)

#define IR_ERR_TOLERANCE        (-34)       /* -ERANGE: carrier timing err > 5% */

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

void ir_spi_init(struct ir_spi_state *st, const struct ir_spi_cfg *cfg);
int  ir_spi_encode_raw(const struct ir_spi_cfg *cfg, const uint32_t *pulses_us,
                       uint32_t count, struct ir_bitstream *out);
int  ir_spi_encode_nec(const struct ir_spi_cfg *cfg, uint8_t addr, uint8_t cmd,
                       struct ir_bitstream *out);
int  ir_spi_encode_nec_repeat(const struct ir_spi_cfg *cfg, struct ir_bitstream *out);
int  ir_spi_encode_rc5(const struct ir_spi_cfg *cfg, uint8_t toggle, uint8_t addr,
                       uint8_t cmd, struct ir_bitstream *out);

int  ir_spi_can_tx(struct ir_spi_state *st, uint64_t now_ms, uint32_t burst_us);
void ir_spi_record_tx(struct ir_spi_state *st, uint64_t end_ms);

int  ir_probe_compute_timing(const struct ir_spi_cfg *cfg,
                             struct ir_carrier_timing *out);

#endif
