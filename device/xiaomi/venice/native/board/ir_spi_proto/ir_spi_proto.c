/* SPDX-License-Identifier: APSL-2.0 */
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
ir_spi_build_hw_plan(const struct ir_spi_cfg *cfg, struct ir_spi_hw_plan *out)
{
	int rc = validate_cfg(cfg);
	if (rc != IR_OK || out == (struct ir_spi_hw_plan *)0) {
		return IR_ERR_EINVAL;
	}
	out->qup_wrapper_pa = IR_SPI_QUP_WRAPPER_PA;
	out->spi_se3_pa = IR_SPI_SE3_PA;
	out->gic_espi = IR_SPI_SE3_GIC_ESPI;
	out->gcc_se_clk_id = IR_SPI_GCC_SE_CLK_ID;
	out->mosi_gpio = IR_SPI_TLMM_MOSI_GPIO;
	out->pmic_ls_1p2_gpio = IR_SPI_PMIC_LS_1P2_GPIO;
	out->pmic_ls_1p8_gpio = IR_SPI_PMIC_LS_1P8_GPIO;
	out->spi_freq_hz = cfg->spi_freq_hz;
	out->chip_select = 0u;
	out->tx_only = 1u;
	out->reserved[0] = 0u;
	out->reserved[1] = 0u;
	return IR_OK;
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

void
ir_probe_init(struct ir_probe_ctx *ctx, uint32_t ir_probe_boot_arg,
              const struct ir_spi_cfg *cfg)
{
	if (ctx == (struct ir_probe_ctx *)0) {
		return;
	}
	zero_bytes(ctx, (uint32_t)sizeof(*ctx));
	ir_spi_init(&ctx->tx_state, cfg);
	if (ir_probe_boot_arg == 0u) {
		/* Default safe gate: zero MMIO, fail-closed disabled. */
		ctx->gate_enabled = 0u;
		ctx->state = IR_PROBE_DISABLED;
		ctx->last_err = IR_ERR_DISABLED;
		return;
	}
	ctx->gate_enabled = 1u;
	ctx->state = IR_PROBE_GATED_IDLE;
	ctx->last_err = IR_OK;
}

int
ir_probe_is_mmio_allowed(const struct ir_probe_ctx *ctx)
{
	if (ctx == (const struct ir_probe_ctx *)0) {
		return 0;
	}
	return (ctx->gate_enabled != 0u && ctx->hw_bound != 0u &&
	        ctx->state != IR_PROBE_DISABLED && ctx->state != IR_PROBE_FAILED) ? 1 : 0;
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

int
ir_probe_step(struct ir_probe_ctx *ctx, uint64_t now_ms, uint32_t burst_us)
{
	int rc;

	if (ctx == (struct ir_probe_ctx *)0) {
		return IR_ERR_EINVAL;
	}
	if (ctx->gate_enabled == 0u || ctx->state == IR_PROBE_DISABLED) {
		ctx->last_err = IR_ERR_DISABLED;
		return IR_ERR_DISABLED;
	}
	if (ctx->state == IR_PROBE_FAILED) {
		return ctx->last_err;
	}

	switch (ctx->state) {
	case IR_PROBE_GATED_IDLE:
		rc = ir_spi_build_hw_plan(&ctx->tx_state.cfg, &ctx->hw_plan);
		if (rc != IR_OK) {
			ctx->state = IR_PROBE_FAILED;
			ctx->last_err = rc;
			return rc;
		}
		ctx->state = IR_PROBE_HW_PLAN_READY;
		ctx->last_err = IR_OK;
		return IR_OK;

	case IR_PROBE_HW_PLAN_READY:
		rc = ir_probe_compute_timing(&ctx->tx_state.cfg, &ctx->timing);
		if (rc != IR_OK) {
			ctx->state = IR_PROBE_FAILED;
			ctx->last_err = rc;
			return rc;
		}
		ctx->state = IR_PROBE_TIMING_CHECKED;
		ctx->last_err = IR_OK;
		return IR_OK;

	case IR_PROBE_TIMING_CHECKED:
		rc = ir_spi_can_tx(&ctx->tx_state, now_ms, burst_us);
		if (rc != IR_OK) {
			/* Stay in TIMING_CHECKED so caller can retry after cooldown. */
			ctx->last_err = rc;
			return rc;
		}
		ctx->state = IR_PROBE_ARMED_TX;
		ctx->last_err = IR_OK;
		return IR_OK;

	case IR_PROBE_ARMED_TX:
		/* No live MMIO backend bound in periph_ext_v4; record ceiling-ms end timestamp honestly. */
		ir_spi_record_tx(&ctx->tx_state, now_ms + (((uint64_t)burst_us + 999ULL) / 1000ULL));
		ctx->state = IR_PROBE_TIMING_CHECKED;
		ctx->last_err = IR_OK;
		return IR_OK;

	default:
		ctx->state = IR_PROBE_FAILED;
		ctx->last_err = IR_ERR_STATE;
		return IR_ERR_STATE;
	}
}

void
ir_probe_reset(struct ir_probe_ctx *ctx)
{
	if (ctx == (struct ir_probe_ctx *)0) {
		return;
	}
	if (ctx->gate_enabled == 0u) {
		ctx->state = IR_PROBE_DISABLED;
		ctx->last_err = IR_ERR_DISABLED;
		return;
	}
	ctx->state = IR_PROBE_GATED_IDLE;
	ctx->last_err = IR_OK;
}

int
ir_spi_geni_preflight(struct ir_probe_ctx *ctx,
                      const struct ir_geni_mmio_ops *mmio,
                      uint32_t *out_tx_fifo_depth)
{
	if (ctx == (struct ir_probe_ctx *)0) {
		return IR_ERR_EINVAL;
	}
	if (!ir_probe_is_mmio_allowed(ctx)) {
		ctx->last_err = IR_ERR_DISABLED;
		return IR_ERR_DISABLED;
	}
	if (mmio == (const struct ir_geni_mmio_ops *)0 ||
	    mmio->read_gcc_cbcr == (uint32_t (*)(void *, uint32_t))0 ||
	    mmio->read_se_reg32 == (uint32_t (*)(void *, uint32_t, uint32_t))0) {
		ctx->last_err = IR_ERR_EINVAL;
		return IR_ERR_EINVAL;
	}

	/* Verify qupv3_id_2 m-ahb (0x9f), s-ahb (0xa0), and spi11 se (0x75) clocks are ON
	 * BEFORE reading 0x0088c000 SE MMIO (prevents synchronous SError!). */
	const uint32_t clk_ids[3] = {
		IR_SPI_QUP_M_AHB_CLK_ID,
		IR_SPI_QUP_S_AHB_CLK_ID,
		IR_SPI_GCC_SE_CLK_ID,
	};
	for (uint32_t i = 0u; i < 3u; i++) {
		uint32_t cbcr = mmio->read_gcc_cbcr(mmio->ctx, clk_ids[i]);
		if ((cbcr & IR_GCC_CBCR_CLK_ENABLE) == 0u ||
		    (cbcr & IR_GCC_CBCR_CLK_OFF) != 0u) {
			ctx->last_err = IR_ERR_CLK_UNGATED;
			return IR_ERR_CLK_UNGATED;
		}
	}

	uint32_t fw_rev = mmio->read_se_reg32(mmio->ctx, IR_SPI_SE3_PA, IR_GENI_FW_REV_RO_OFF);
	uint32_t hw_p0  = mmio->read_se_reg32(mmio->ctx, IR_SPI_SE3_PA, IR_GENI_HW_PARAM_0_OFF);
	uint32_t status = mmio->read_se_reg32(mmio->ctx, IR_SPI_SE3_PA, IR_GENI_STATUS_OFF);
	ctx->mmio_ops += 3u;

	uint32_t proto = (fw_rev >> 8) & 0xffu;
	uint32_t tx_depth = (hw_p0 >> 16) & 0x3fu;
	if (proto != IR_GENI_PROTO_SPI || tx_depth == 0u) {
		ctx->state = IR_PROBE_FAILED;
		ctx->last_err = IR_ERR_STATE;
		return IR_ERR_STATE;
	}
	if ((status & IR_GENI_M_CMD_ACTIVE) != 0u) {
		ctx->last_err = IR_ERR_THERMAL_CAP;
		return IR_ERR_THERMAL_CAP;
	}
	if (out_tx_fifo_depth != (uint32_t *)0) {
		*out_tx_fifo_depth = tx_depth;
	}
	return IR_OK;
}
