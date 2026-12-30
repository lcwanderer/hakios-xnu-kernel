/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "st21nfc_nci_probe.h"

static void
nfc_zero(void *ptr, uint32_t n)
{
	uint8_t *p = (uint8_t *)ptr;
	for (uint32_t i = 0u; i < n; i++) {
		p[i] = 0u;
	}
}

static uint32_t
rd32_le(const uint8_t *p)
{
	return ((uint32_t)p[0]) |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

void
nfc_st21_get_hw_plan(struct nfc_st21_hw_plan *out)
{
	if (out == (struct nfc_st21_hw_plan *)0) {
		return;
	}
	nfc_zero(out, (uint32_t)sizeof(*out));
	out->tlmm_pa = NFC_ST21_TLMM_PA;
	out->qup_wrapper_pa = NFC_ST21_QUP_WRAPPER_PA;
	out->i2c_pa = NFC_ST21_I2C21_PA;
	out->i2c_size = NFC_ST21_I2C21_SIZE;
	out->i2c_clk_hz = NFC_ST21_I2C21_CLK_HZ;
	out->gic_espi = NFC_ST21_I2C21_GIC_ESPI;
	out->gcc_se_clk_id = NFC_ST21_GCC_SE_CLK_ID;
	out->i2c_addr = NFC_ST21_I2C_ADDR;
	out->gpio_sda = NFC_ST21_GPIO_SDA;
	out->gpio_scl = NFC_ST21_GPIO_SCL;
	out->gpio_reset = NFC_ST21_GPIO_RESET;
	out->gpio_clkreq = NFC_ST21_GPIO_CLKREQ;
	out->gpio_irq = NFC_ST21_GPIO_IRQ;
	out->gpio_st54_pwr_nreset = NFC_ST21_GPIO_ST54_PWR_NRESET;
	out->nfcd_conclave_gated = 1u;
}

void
nfc_st21_probe_init(struct nfc_st21_probe_ctx *ctx, uint32_t nfc_probe_boot_arg,
                    uint8_t reset_cfg)
{
	if (ctx == (struct nfc_st21_probe_ctx *)0) {
		return;
	}
	nfc_zero(ctx, (uint32_t)sizeof(*ctx));
	nfc_st21_get_hw_plan(&ctx->hw_plan);
	ctx->reset_cfg = (reset_cfg != 0u) ? NFC_NCI_RESET_RESET_CFG : NFC_NCI_RESET_KEEP_CFG;
	if (nfc_probe_boot_arg == 0u) {
		/* Default safe gate: zero MMIO, fail-closed disabled. */
		ctx->gate_enabled = 0u;
		ctx->state = NFC_PROBE_DISABLED;
		ctx->last_err = NFC_PROBE_ERR_DISABLED;
		return;
	}
	ctx->gate_enabled = 1u;
	ctx->state = NFC_PROBE_GATED_IDLE;
	ctx->last_err = NFC_PROBE_OK;
}

int
nfc_st21_probe_is_mmio_allowed(const struct nfc_st21_probe_ctx *ctx)
{
	if (ctx == (const struct nfc_st21_probe_ctx *)0) {
		return 0;
	}
	return (ctx->gate_enabled != 0u &&
	        ctx->state != NFC_PROBE_DISABLED &&
	        ctx->state != NFC_PROBE_FAILED) ? 1 : 0;
}

static int
probe_fail(struct nfc_st21_probe_ctx *ctx, int err)
{
	ctx->state = NFC_PROBE_FAILED;
	ctx->last_err = err;
	return err;
}

int
nfc_st21_probe_next_cmd(struct nfc_st21_probe_ctx *ctx,
                        uint8_t *out, uint32_t cap, uint32_t *out_len)
{
	if (ctx == (struct nfc_st21_probe_ctx *)0 ||
	    out == (uint8_t *)0 || out_len == (uint32_t *)0) {
		return NFC_PROBE_ERR_EINVAL;
	}
	*out_len = 0u;
	if (ctx->gate_enabled == 0u || ctx->state == NFC_PROBE_DISABLED) {
		ctx->last_err = NFC_PROBE_ERR_DISABLED;
		return NFC_PROBE_ERR_DISABLED;
	}

	if (ctx->state == NFC_PROBE_GATED_IDLE) {
		if (cap < 4u) {
			return NFC_PROBE_ERR_NOSPC;
		}
		/* NCI CORE_RESET_CMD: MT=1, PBF=0, GID=0, OID=0, len=1, ResetType */
		out[0] = (uint8_t)((NFC_NCI_MT_CMD << 5) | NFC_NCI_GID_CORE);
		out[1] = NFC_NCI_OID_CORE_RESET;
		out[2] = 0x01u;
		out[3] = ctx->reset_cfg;
		*out_len = 4u;
		ctx->state = NFC_PROBE_RESET_CMD_BUILT;
		ctx->last_err = NFC_PROBE_OK;
		return NFC_PROBE_OK;
	}

	if (ctx->state == NFC_PROBE_INIT_CMD_BUILT) {
		if (ctx->nci_version >= NFC_NCI_VER_2_0) {
			if (cap < 5u) {
				return NFC_PROBE_ERR_NOSPC;
			}
			/* NCI 2.0 CORE_INIT_CMD: FeatureEnable = 0x0000 */
			out[0] = (uint8_t)((NFC_NCI_MT_CMD << 5) | NFC_NCI_GID_CORE);
			out[1] = NFC_NCI_OID_CORE_INIT;
			out[2] = 0x02u;
			out[3] = 0x00u;
			out[4] = 0x00u;
			*out_len = 5u;
		} else {
			if (cap < 3u) {
				return NFC_PROBE_ERR_NOSPC;
			}
			/* NCI 1.x CORE_INIT_CMD: empty payload */
			out[0] = (uint8_t)((NFC_NCI_MT_CMD << 5) | NFC_NCI_GID_CORE);
			out[1] = NFC_NCI_OID_CORE_INIT;
			out[2] = 0x00u;
			*out_len = 3u;
		}
		ctx->last_err = NFC_PROBE_OK;
		return NFC_PROBE_OK;
	}

	return NFC_PROBE_ERR_STATE;
}

int
nfc_st21_probe_on_rx(struct nfc_st21_probe_ctx *ctx,
                     const uint8_t *pkt, uint32_t len)
{
	uint8_t mt, pbf, gid, oid, plen;
	const uint8_t *pl;

	if (ctx == (struct nfc_st21_probe_ctx *)0 || pkt == (const uint8_t *)0) {
		return NFC_PROBE_ERR_EINVAL;
	}
	if (ctx->gate_enabled == 0u || ctx->state == NFC_PROBE_DISABLED) {
		ctx->last_err = NFC_PROBE_ERR_DISABLED;
		return NFC_PROBE_ERR_DISABLED;
	}
	if (len < NFC_NCI_HDR_LEN) {
		return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
	}
	plen = pkt[2];
	if (len != NFC_NCI_HDR_LEN + (uint32_t)plen) {
		return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
	}
	mt = (uint8_t)((pkt[0] >> 5) & 0x7u);
	pbf = (uint8_t)((pkt[0] >> 4) & 0x1u);
	gid = (uint8_t)(pkt[0] & 0xfu);
	oid = (uint8_t)(pkt[1] & 0x3fu);
	pl = pkt + NFC_NCI_HDR_LEN;
	if (pbf != 0u || gid != NFC_NCI_GID_CORE) {
		return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
	}

	ctx->rx_pkts++;

	if (ctx->state == NFC_PROBE_WAIT_RESET_RSP || ctx->state == NFC_PROBE_RESET_CMD_BUILT) {
		if (mt != NFC_NCI_MT_RSP || oid != NFC_NCI_OID_CORE_RESET || plen < 1u) {
			return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
		}
		ctx->last_status = pl[0];
		if (pl[0] != NFC_NCI_STATUS_OK) {
			return probe_fail(ctx, NFC_PROBE_ERR_STATUS);
		}
		if (plen >= 3u) {
			/* NCI 1.x CORE_RESET_RSP carries [status, nci_ver, cfg_status] directly. */
			ctx->nci_version = pl[1];
			ctx->cfg_status = pl[2];
			if (ctx->nci_version < NFC_NCI_VER_1_X_MIN) {
				return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
			}
			ctx->state = NFC_PROBE_INIT_CMD_BUILT;
		} else {
			/* NCI 2.0 CORE_RESET_RSP carries [status] and awaits CORE_RESET_NTF. */
			ctx->state = NFC_PROBE_WAIT_RESET_NTF;
		}
		ctx->last_err = NFC_PROBE_OK;
		return NFC_PROBE_OK;
	}

	if (ctx->state == NFC_PROBE_WAIT_RESET_NTF) {
		/* NCI 2.0 Table 6 CORE_RESET_NTF:
		 *   [0] Reset Trigger
		 *   [1] Configuration Status
		 *   [2] NCI Version (>= 0x20)
		 *   [3] Manufacturer ID (0x06 = STMicroelectronics)
		 *   [4] Manufacturer Specific Information Length L
		 *   [5..5+L-1] Manufacturer Specific Information */
		if (mt != NFC_NCI_MT_NTF || oid != NFC_NCI_OID_CORE_RESET || plen < 5u) {
			return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
		}
		if ((uint32_t)plen != 5u + (uint32_t)pl[4]) {
			return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
		}
		ctx->reset_reason = pl[0];
		ctx->cfg_status = pl[1];
		ctx->nci_version = pl[2];
		ctx->mfg_id = pl[3];
		ctx->mfg_info_len = pl[4];
		if (ctx->nci_version < NFC_NCI_VER_2_0) {
			return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
		}
		ctx->state = NFC_PROBE_INIT_CMD_BUILT;
		ctx->last_err = NFC_PROBE_OK;
		return NFC_PROBE_OK;
	}

	if (ctx->state == NFC_PROBE_WAIT_INIT_RSP) {
		if (mt != NFC_NCI_MT_RSP || oid != NFC_NCI_OID_CORE_INIT || plen < 14u) {
			return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
		}
		ctx->last_status = pl[0];
		if (pl[0] != NFC_NCI_STATUS_OK) {
			return probe_fail(ctx, NFC_PROBE_ERR_STATUS);
		}
		ctx->nfcc_features = rd32_le(pl + 1);
		if (ctx->nci_version >= NFC_NCI_VER_2_0) {
			/* NCI 2.0 Table 9 CORE_INIT_RSP:
			 *   [0]      Status
			 *   [1..4]   NFCC Features
			 *   [5]      Max Logical Connections
			 *   [6..7]   Max Routing Table Size
			 *   [8]      Max Control Packet Payload Size
			 *   [9]      Max Data Packet Payload Size of Static HCI Conn
			 *   [10]     Number of Credits of Static HCI Conn
			 *   [11..12] Max NFC-V RF Frame Size
			 *   [13]     Number of Supported RF Interfaces (N)
			 *   followed by N variable-length records: { rf_intf(1), num_ext(1), ext[num_ext] } */
			uint8_t n_rf = pl[13];
			uint32_t pos = 14u;
			for (uint8_t i = 0u; i < n_rf; i++) {
				if ((uint32_t)plen - pos < 2u) {
					return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
				}
				uint8_t ext_cnt = pl[pos + 1u];
				pos += 2u;
				if ((uint32_t)plen - pos < (uint32_t)ext_cnt) {
					return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
				}
				pos += (uint32_t)ext_cnt;
			}
			if (pos != (uint32_t)plen) {
				return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
			}
			ctx->max_la_cnt = pl[5];
			ctx->max_ctrl_pkt_len = pl[8];
			ctx->num_rf_intf = n_rf;
		} else {
			/* NCI 1.x Table 7 CORE_INIT_RSP:
			 *   [0] Status, [1..4] NFCC Features, [5] Num RF Intf (N),
			 *   [6..6+N-1] RF Intfs, [6+N] Max Logical Conns, [7+N..8+N] Max Routing,
			 *   [9+N] Max Ctrl Pkt Payload, [10+N..11+N] Max Large Params,
			 *   [12+N] Mfg ID, [13+N..16+N] Mfg Info => total 17 + N bytes! */
			if (plen < 17u) {
				return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
			}
			uint8_t n_rf = pl[5];
			if ((uint32_t)plen != 17u + (uint32_t)n_rf) {
				return probe_fail(ctx, NFC_PROBE_ERR_BAD_PKT);
			}
			ctx->num_rf_intf = n_rf;
			ctx->max_la_cnt = pl[6u + (uint32_t)n_rf];
			ctx->max_ctrl_pkt_len = pl[9u + (uint32_t)n_rf];
			ctx->mfg_id = pl[12u + (uint32_t)n_rf];
		}
		ctx->state = NFC_PROBE_READY;
		ctx->last_err = NFC_PROBE_OK;
		return NFC_PROBE_OK;
	}

	return NFC_PROBE_ERR_STATE;
}

int
nfc_st21_probe_run_step(struct nfc_st21_probe_ctx *ctx,
                        const struct nfc_probe_i2c_ops *ops)
{
	uint8_t buf[258];
	uint32_t tx_len = 0u;
	uint32_t rx_len = 0u;
	int rc;

	if (ctx == (struct nfc_st21_probe_ctx *)0) {
		return NFC_PROBE_ERR_EINVAL;
	}
	if (ctx->gate_enabled == 0u || ctx->state == NFC_PROBE_DISABLED) {
		ctx->last_err = NFC_PROBE_ERR_DISABLED;
		return NFC_PROBE_ERR_DISABLED;
	}
	if (ops == (const struct nfc_probe_i2c_ops *)0 ||
	    ops->write_fn == (int (*)(void *, uint8_t, const uint8_t *, uint32_t))0 ||
	    ops->read_fn == (int (*)(void *, uint8_t, uint8_t *, uint32_t, uint32_t *))0) {
		ctx->last_err = NFC_PROBE_ERR_NO_TRANSPORT;
		return NFC_PROBE_ERR_NO_TRANSPORT;
	}

	if (ctx->state == NFC_PROBE_GATED_IDLE) {
		rc = nfc_st21_probe_next_cmd(ctx, buf, (uint32_t)sizeof(buf), &tx_len);
		if (rc != NFC_PROBE_OK) {
			return rc;
		}
		rc = ops->write_fn(ops->ctx, (uint8_t)ctx->hw_plan.i2c_addr, buf, tx_len);
		ctx->mmio_ops++;
		ctx->tx_cmds++;
		if (rc != 0) {
			return probe_fail(ctx, NFC_PROBE_ERR_STATUS);
		}
		ctx->state = NFC_PROBE_WAIT_RESET_RSP;
		return NFC_PROBE_OK;
	}

	if (ctx->state == NFC_PROBE_INIT_CMD_BUILT) {
		rc = nfc_st21_probe_next_cmd(ctx, buf, (uint32_t)sizeof(buf), &tx_len);
		if (rc != NFC_PROBE_OK) {
			return rc;
		}
		rc = ops->write_fn(ops->ctx, (uint8_t)ctx->hw_plan.i2c_addr, buf, tx_len);
		ctx->mmio_ops++;
		ctx->tx_cmds++;
		if (rc != 0) {
			return probe_fail(ctx, NFC_PROBE_ERR_STATUS);
		}
		ctx->state = NFC_PROBE_WAIT_INIT_RSP;
		return NFC_PROBE_OK;
	}

	if (ctx->state == NFC_PROBE_WAIT_RESET_RSP ||
	    ctx->state == NFC_PROBE_WAIT_RESET_NTF ||
	    ctx->state == NFC_PROBE_WAIT_INIT_RSP) {
		if (ops->get_irq_fn != (int (*)(void *))0 && ops->get_irq_fn(ops->ctx) <= 0) {
			ctx->timeouts++;
			ctx->last_err = NFC_PROBE_ERR_TIMEOUT;
			return NFC_PROBE_ERR_TIMEOUT;
		}
		rc = ops->read_fn(ops->ctx, (uint8_t)ctx->hw_plan.i2c_addr,
		                  buf, (uint32_t)sizeof(buf), &rx_len);
		ctx->mmio_ops++;
		if (rc != 0) {
			return probe_fail(ctx, NFC_PROBE_ERR_STATUS);
		}
		return nfc_st21_probe_on_rx(ctx, buf, rx_len);
	}

	if (ctx->state == NFC_PROBE_READY) {
		return NFC_PROBE_OK;
	}
	return NFC_PROBE_ERR_STATE;
}

void
nfc_st21_probe_reset(struct nfc_st21_probe_ctx *ctx)
{
	if (ctx == (struct nfc_st21_probe_ctx *)0) {
		return;
	}
	if (ctx->gate_enabled == 0u) {
		ctx->state = NFC_PROBE_DISABLED;
		ctx->last_err = NFC_PROBE_ERR_DISABLED;
		return;
	}
	ctx->state = NFC_PROBE_GATED_IDLE;
	ctx->nci_version = 0u;
	ctx->reset_reason = 0u;
	ctx->cfg_status = 0u;
	ctx->mfg_id = 0u;
	ctx->mfg_info_len = 0u;
	ctx->max_la_cnt = 0u;
	ctx->max_ctrl_pkt_len = 0u;
	ctx->num_rf_intf = 0u;
	ctx->last_status = 0u;
	ctx->nfcc_features = 0u;
	ctx->last_err = NFC_PROBE_OK;
}

int
nfc_st21_geni_preflight(struct nfc_st21_probe_ctx *ctx,
                        const struct nfc_geni_mmio_ops *mmio,
                        uint32_t *out_tx_fifo_depth)
{
	if (ctx == (struct nfc_st21_probe_ctx *)0) {
		return NFC_PROBE_ERR_EINVAL;
	}
	if (!nfc_st21_probe_is_mmio_allowed(ctx)) {
		ctx->last_err = NFC_PROBE_ERR_DISABLED;
		return NFC_PROBE_ERR_DISABLED;
	}
	if (mmio == (const struct nfc_geni_mmio_ops *)0 ||
	    mmio->read_gcc_cbcr == (uint32_t (*)(void *, uint32_t))0 ||
	    mmio->read_se_reg32 == (uint32_t (*)(void *, uint32_t, uint32_t))0) {
		ctx->last_err = NFC_PROBE_ERR_NO_TRANSPORT;
		return NFC_PROBE_ERR_NO_TRANSPORT;
	}

	/* Verify qupv3_id_4 m-ahb (0xa3), s-ahb (0xa4), and i2c21 se (0x90) clocks are ON
	 * BEFORE reading 0x01a88000 SE MMIO (prevents synchronous SError!). */
	const uint32_t clk_ids[3] = {
		NFC_ST21_QUP_M_AHB_CLK_ID,
		NFC_ST21_QUP_S_AHB_CLK_ID,
		NFC_ST21_GCC_SE_CLK_ID,
	};
	for (uint32_t i = 0u; i < 3u; i++) {
		uint32_t cbcr = mmio->read_gcc_cbcr(mmio->ctx, clk_ids[i]);
		if ((cbcr & NFC_GCC_CBCR_CLK_ENABLE) == 0u ||
		    (cbcr & NFC_GCC_CBCR_CLK_OFF) != 0u) {
			ctx->last_err = NFC_PROBE_ERR_CLK_UNGATED;
			return NFC_PROBE_ERR_CLK_UNGATED;
		}
	}

	/* Safe to access i2c21@0x1a88000 SE MMIO */
	uint32_t fw_rev = mmio->read_se_reg32(mmio->ctx, ctx->hw_plan.i2c_pa, NFC_GENI_FW_REV_RO_OFF);
	uint32_t hw_p0  = mmio->read_se_reg32(mmio->ctx, ctx->hw_plan.i2c_pa, NFC_GENI_HW_PARAM_0_OFF);
	uint32_t status = mmio->read_se_reg32(mmio->ctx, ctx->hw_plan.i2c_pa, NFC_GENI_STATUS_OFF);
	ctx->mmio_ops += 3u;

	uint32_t proto = (fw_rev >> NFC_GENI_FW_PROTO_SHIFT) & NFC_GENI_FW_PROTO_MASK;
	uint32_t tx_depth = (hw_p0 >> 16) & 0x3fu;
	if (proto != NFC_GENI_PROTO_I2C || tx_depth == 0u) {
		return probe_fail(ctx, NFC_PROBE_ERR_STATE);
	}
	if ((status & NFC_GENI_M_CMD_ACTIVE) != 0u) {
		ctx->last_err = NFC_PROBE_ERR_TIMEOUT;
		return NFC_PROBE_ERR_TIMEOUT;
	}
	if (out_tx_fifo_depth != (uint32_t *)0) {
		*out_tx_fifo_depth = tx_depth;
	}
	return NFC_PROBE_OK;
}
