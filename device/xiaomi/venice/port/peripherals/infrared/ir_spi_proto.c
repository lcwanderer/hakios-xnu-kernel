/* SPDX-License-Identifier: MIT */
#include "ir_spi_proto.h"

static void
zero_bytes(void *ptr, uint32_t n)
{
	uint8_t *p = (uint8_t *)ptr;
	for (uint32_t i = 0u; i < n; i++) {
		p[i] = 0u;
	}
}

static int
bs_push_bit(struct ir_bitstream *bs, uint32_t bit)
{
	uint32_t byte_idx = bs->bit_pos >> 3;
	if (byte_idx >= bs->cap_bytes) {
		return IR_ERR_NOSPC;
	}
	if (bit != 0u) {
		bs->buf[byte_idx] |= (uint8_t)(1u << (7u - (bs->bit_pos & 7u)));
	}
	bs->bit_pos++;
	return IR_OK;
}

void
ir_spi_init(struct ir_spi_state *st, const struct ir_spi_cfg *cfg)
{
	if (st == (struct ir_spi_state *)0) {
		return;
	}
	zero_bytes(st, (uint32_t)sizeof(*st));
	if (cfg != (const struct ir_spi_cfg *)0) {
		st->cfg = *cfg;
	}
	if (st->cfg.spi_freq_hz == 0u || st->cfg.spi_freq_hz > IR_SPI_MAX_FREQ_HZ) {
		st->cfg.spi_freq_hz = IR_SPI_DEFAULT_FREQ_HZ;
	}
	if (st->cfg.carrier_hz == 0u) {
		st->cfg.carrier_hz = IR_SPI_DEFAULT_CARRIER;
	}
	if (st->cfg.duty_pct < 10u || st->cfg.duty_pct > 50u) {
		st->cfg.duty_pct = 33u;
	}
	if (st->cfg.max_burst_us == 0u || st->cfg.max_burst_us > IR_SPI_MAX_BURST_US) {
		st->cfg.max_burst_us = IR_SPI_MAX_BURST_US;
	}
	if (st->cfg.cooldown_ms == 0u) {
		st->cfg.cooldown_ms = IR_SPI_COOLDOWN_MS;
	}
}

static int
validate_cfg(const struct ir_spi_cfg *cfg)
{
	if (cfg == (const struct ir_spi_cfg *)0) {
		return IR_ERR_EINVAL;
	}
	if (cfg->spi_freq_hz == 0u || cfg->spi_freq_hz > IR_SPI_MAX_FREQ_HZ) {
		return IR_ERR_EINVAL;
	}
	if (cfg->carrier_hz < 10000u || cfg->carrier_hz > 100000u) {
		return IR_ERR_EINVAL;
	}
	if (cfg->spi_freq_hz < cfg->carrier_hz * 4u) {
		return IR_ERR_EINVAL;
	}
	if (cfg->duty_pct < 10u || cfg->duty_pct > 50u) {
		return IR_ERR_EINVAL;
	}
	return IR_OK;
}

int
ir_spi_encode_raw(const struct ir_spi_cfg *cfg, const uint32_t *pulses_us,
                  uint32_t count, struct ir_bitstream *out)
{
	int rc = validate_cfg(cfg);
	if (rc != IR_OK || pulses_us == (const uint32_t *)0 || out == (struct ir_bitstream *)0 ||
	    out->buf == (uint8_t *)0 || out->cap_bytes == 0u || count == 0u) {
		return IR_ERR_EINVAL;
	}
	zero_bytes(out->buf, out->cap_bytes);
	out->bit_pos = 0u;
	out->total_us = 0u;

	uint32_t max_burst = (cfg->max_burst_us > 0u && cfg->max_burst_us <= IR_SPI_MAX_BURST_US)
	    ? cfg->max_burst_us : IR_SPI_MAX_BURST_US;
	uint32_t sum_us = 0u;
	for (uint32_t i = 0u; i < count; i++) {
		if (pulses_us[i] > max_burst || sum_us > max_burst - pulses_us[i]) {
			return IR_ERR_THERMAL_CAP;
		}
		sum_us += pulses_us[i];
	}

	/* Integer-only carrier timing + 5% tolerance & [1, bpc-1] high_bits clamp */
	struct ir_carrier_timing timing;
	rc = ir_probe_compute_timing(cfg, &timing);
	if (rc != IR_OK) {
		return rc;
	}
	uint32_t bits_per_cycle = timing.spi_bits_per_cycle;
	uint32_t high_bits = timing.high_bits;

	for (uint32_t i = 0u; i < count; i++) {
		uint32_t us = pulses_us[i];
		uint64_t nbits_u64 = ((uint64_t)us * (uint64_t)cfg->spi_freq_hz) / 1000000ULL;
		if (nbits_u64 > (uint64_t)out->cap_bytes * 8ULL ||
		    (uint64_t)out->bit_pos + nbits_u64 > (uint64_t)out->cap_bytes * 8ULL) {
			return IR_ERR_NOSPC;
		}
		uint32_t nbits = (uint32_t)nbits_u64;
		uint32_t is_mark = ((i & 1u) == 0u) ? 1u : 0u;
		for (uint32_t b = 0u; b < nbits; b++) {
			uint32_t bit = 0u;
			if (is_mark) {
				bit = ((b % bits_per_cycle) < high_bits) ? 1u : 0u;
			}
			rc = bs_push_bit(out, bit);
			if (rc != IR_OK) {
				return rc;
			}
		}
		out->total_us += us;
	}
	return IR_OK;
}

int
ir_spi_encode_nec(const struct ir_spi_cfg *cfg, uint8_t addr, uint8_t cmd,
                  struct ir_bitstream *out)
{
	/* NEC frame: 9ms mark + 4.5ms space + 32 data bits (LSB first) + 562us stop mark */
	uint32_t pulses[2 + 64 + 1];
	uint32_t n = 0u;
	uint32_t frame = ((uint32_t)addr) |
	                 ((uint32_t)(uint8_t)(~addr) << 8) |
	                 ((uint32_t)cmd << 16) |
	                 ((uint32_t)(uint8_t)(~cmd) << 24);
	pulses[n++] = 9000u;
	pulses[n++] = 4500u;
	for (uint32_t i = 0u; i < 32u; i++) {
		pulses[n++] = 562u;
		pulses[n++] = ((frame >> i) & 1u) ? 1687u : 562u;
	}
	pulses[n++] = 562u;
	return ir_spi_encode_raw(cfg, pulses, n, out);
}

int
ir_spi_encode_nec_repeat(const struct ir_spi_cfg *cfg, struct ir_bitstream *out)
{
	/* NEC repeat frame: 9 ms mark + 2.25 ms space + 562 us mark */
	uint32_t pulses[3] = { 9000u, 2250u, 562u };
	return ir_spi_encode_raw(cfg, pulses, 3u, out);
}

int
ir_spi_encode_rc5(const struct ir_spi_cfg *cfg, uint8_t toggle, uint8_t addr,
                  uint8_t cmd, struct ir_bitstream *out)
{
	/* Philips RC-5: 14 bits (2 start + 1 toggle + 5 addr + 6 cmd), 889 us half-bit */
	uint32_t bits14;
	uint32_t pulses[28];
	uint32_t n = 0u;
	uint32_t half_val = 0u;

	if (addr > 31u || cmd > 63u) {
		return IR_ERR_EINVAL;
	}
	bits14 = (3u << 12) | ((uint32_t)(toggle & 1u) << 11) |
	         ((uint32_t)(addr & 0x1fu) << 6) | ((uint32_t)(cmd & 0x3fu));
	for (int i = 13; i >= 0; i--) {
		uint32_t b = (bits14 >> i) & 1u;
		uint32_t h0 = b ? 0u : 1u;
		uint32_t h1 = b ? 1u : 0u;
		uint32_t seq[2] = { h0, h1 };
		for (uint32_t j = 0u; j < 2u; j++) {
			if (n == 0u && seq[j] == 0u) {
				continue;
			}
			if (n == 0u) {
				pulses[n++] = 889u;
				half_val = 1u;
			} else if (seq[j] == half_val) {
				pulses[n - 1u] += 889u;
			} else {
				half_val = seq[j];
				if (n >= 28u) {
					return IR_ERR_NOSPC;
				}
				pulses[n++] = 889u;
			}
		}
	}
	return ir_spi_encode_raw(cfg, pulses, n, out);
}


int
ir_spi_can_tx(struct ir_spi_state *st, uint64_t now_ms, uint32_t burst_us)
{
	if (st == (struct ir_spi_state *)0) {
		return IR_ERR_EINVAL;
	}
	uint32_t eff_max_burst = (st->cfg.max_burst_us > 0u && st->cfg.max_burst_us <= IR_SPI_MAX_BURST_US)
	    ? st->cfg.max_burst_us : IR_SPI_MAX_BURST_US;
	if (burst_us == 0u || burst_us > eff_max_burst) {
		return IR_ERR_THERMAL_CAP;
	}
	/* Block TX both while a previous burst is still in-flight (now_ms < last_tx_end_ms)
	 * AND throughout the mandatory thermal cooldown window after last_tx_end_ms! */
	if (st->tx_count > 0u &&
	    (now_ms < st->last_tx_end_ms ||
	     (now_ms - st->last_tx_end_ms) < (uint64_t)st->cfg.cooldown_ms)) {
		st->tx_blocked_cooldown++;
		return IR_ERR_THERMAL_CAP;
	}
	return IR_OK;
}

void
ir_spi_record_tx(struct ir_spi_state *st, uint64_t end_ms)
{
	if (st != (struct ir_spi_state *)0) {
		st->last_tx_end_ms = end_ms;
		st->tx_count++;
	}
}

int
ir_probe_compute_timing(const struct ir_spi_cfg *cfg,
                        struct ir_carrier_timing *out)
{
	int rc = validate_cfg(cfg);
	if (rc != IR_OK || out == (struct ir_carrier_timing *)0) {
		return IR_ERR_EINVAL;
	}
	zero_bytes(out, (uint32_t)sizeof(*out));

	uint32_t bpc = (cfg->spi_freq_hz + (cfg->carrier_hz / 2u)) / cfg->carrier_hz;
	if (bpc < 4u) {
		return IR_ERR_EINVAL;
	}
	uint32_t high_bits = (bpc * cfg->duty_pct) / 100u;
	if (high_bits == 0u) {
		high_bits = 1u;
	}
	if (high_bits >= bpc) {
		high_bits = bpc - 1u;
	}
	uint32_t low_bits = bpc - high_bits;
	uint32_t actual_hz = (cfg->spi_freq_hz + (bpc / 2u)) / bpc;
	int64_t diff = (int64_t)actual_hz - (int64_t)cfg->carrier_hz;
	int64_t err_ppm = (diff * 1000000LL) / (int64_t)cfg->carrier_hz;
	uint64_t abs_ppm = (err_ppm < 0) ? (uint64_t)(-err_ppm) : (uint64_t)err_ppm;
	if (abs_ppm > (uint64_t)IR_SPI_MAX_FREQ_ERR_PPM) {
		return IR_ERR_TOLERANCE;
	}

	out->target_carrier_hz = cfg->carrier_hz;
	out->spi_freq_hz = cfg->spi_freq_hz;
	out->spi_bits_per_cycle = bpc;
	out->high_bits = high_bits;
	out->low_bits = low_bits;
	out->actual_carrier_hz = actual_hz;
	out->period_ns = (uint32_t)((1000000000ULL + (uint64_t)(actual_hz / 2u)) / (uint64_t)actual_hz);
	out->high_ns = (uint32_t)(((uint64_t)out->period_ns * (uint64_t)high_bits) / (uint64_t)bpc);
	out->low_ns = out->period_ns - out->high_ns;
	out->duty_actual_pct = (high_bits * 100u) / bpc;
	out->freq_err_ppm = (int32_t)err_ppm;
	out->max_frame_us = (cfg->max_burst_us > 0u && cfg->max_burst_us <= IR_SPI_MAX_BURST_US)
	    ? cfg->max_burst_us : IR_SPI_MAX_BURST_US;
	return IR_OK;
}
