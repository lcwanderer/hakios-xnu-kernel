/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * cellular_pdp_ifnet.c -- XNU `pdp_ip0` Raw-IP QMAP v5 adapter.
 */
#include "cellular_pdp_ifnet.h"
#include "qrtr_qmi_codec.h"

int pdp_ifnet_init(struct pdp_ifnet *dev, const struct pdp_ifnet_ops *ops,
		   uint8_t mux_id, uint16_t mtu, bool use_v5_csum_hdr)
{
	if (!dev || !ops || !ops->ipa_tx || !ops->ifnet_rx) {
		return CELL_EINVAL;
	}
	if (mux_id < QMAP_MUX_ID_MIN || mux_id > QMAP_MUX_ID_MAX) {
		return CELL_EINVAL;
	}
	if (mtu < PDP_MIN_MTU || mtu > PDP_MAX_MTU) {
		return CELL_EINVAL;
	}
	cell_memset(dev, 0, sizeof(*dev));
	dev->ops = *ops;
	dev->mux_id = mux_id;
	dev->mtu = mtu;
	dev->use_v5_csum_hdr = use_v5_csum_hdr;
	return CELL_OK;
}

int pdp_ifnet_set_link(struct pdp_ifnet *dev, bool wda_qmap_v5_ready, bool carrier_up)
{
	if (!dev) {
		return CELL_EINVAL;
	}
	if (carrier_up && !wda_qmap_v5_ready) {
		dev->wda_qmap_v5_ready = false;
		dev->carrier_up = false;
		return CELL_ESTATE;
	}
	dev->wda_qmap_v5_ready = wda_qmap_v5_ready;
	dev->carrier_up = carrier_up;
	return CELL_OK;
}

int pdp_ifnet_tx_ip(struct pdp_ifnet *dev, const uint8_t *ip_pkt, uint32_t ip_len)
{
	uint8_t wire[PDP_TX_BUF_MAX];
	uint32_t wire_len = 0u;
	int rc;

	if (!dev || !ip_pkt || ip_len == 0u) {
		return CELL_EINVAL;
	}
	if (!dev->carrier_up || !dev->wda_qmap_v5_ready) {
		dev->stats.tx_drop_down++;
		return CELL_ESTATE;
	}
	if (ip_len > dev->mtu) {
		dev->stats.tx_drop_mtu++;
		return CELL_ENOSPC;
	}
	rc = qmap_v5_encode(dev->mux_id, false, dev->use_v5_csum_hdr,
			    dev->use_v5_csum_hdr, ip_pkt, ip_len,
			    wire, (uint32_t)sizeof(wire), &wire_len);
	if (rc != CELL_OK) {
		dev->stats.tx_drop_proto++;
		return rc;
	}
	rc = dev->ops.ipa_tx(dev->ops.ctx, wire, wire_len);
	if (rc != CELL_OK) {
		dev->stats.tx_drop_err++;
		return rc;
	}
	dev->stats.tx_ok++;
	dev->stats.tx_bytes += ip_len;
	return CELL_OK;
}

int pdp_ifnet_rx_ipa_buf(struct pdp_ifnet *dev, const uint8_t *buf, uint32_t len,
			 uint32_t *delivered_out)
{
	struct qmap_v5_frame frames[QMAP_MAX_AGG_FRAMES];
	uint32_t count = 0u;
	uint32_t delivered = 0u;
	int rc;

	if (!dev || !buf || len == 0u) {
		return CELL_EINVAL;
	}
	if (!dev->carrier_up || !dev->wda_qmap_v5_ready) {
		dev->stats.rx_drop_down++;
		return CELL_ESTATE;
	}
	rc = qmap_v5_decode_agg(buf, len, frames, QMAP_MAX_AGG_FRAMES, &count);
	if (rc != CELL_OK) {
		dev->stats.rx_drop_malformed++;
		return rc;
	}
	for (uint32_t i = 0u; i < count; i++) {
		if (frames[i].is_cmd && frames[i].mux_id == 0u) {
			dev->stats.rx_cmd_seen++;
			continue;
		}
		if (frames[i].mux_id != dev->mux_id) {
			dev->stats.rx_drop_mux++;
			continue;
		}
		if (frames[i].is_cmd) {
			dev->stats.rx_cmd_seen++;
			continue;
		}
		if (frames[i].payload_len > dev->mtu) {
			dev->stats.rx_drop_malformed++;
			continue;
		}
		rc = dev->ops.ifnet_rx(dev->ops.ctx, frames[i].payload,
				       frames[i].payload_len, frames[i].ip_version);
		if (rc == CELL_OK) {
			dev->stats.rx_ok++;
			dev->stats.rx_bytes += frames[i].payload_len;
			delivered++;
		} else {
			dev->stats.rx_drop_malformed++;
		}
	}
	if (delivered_out) {
		*delivered_out = delivered;
	}
	return CELL_OK;
}

int pdp_ifnet_rx_ipa_multi(struct pdp_ifnet **devs, uint32_t num_devs,
			   const uint8_t *buf, uint32_t len,
			   uint32_t *delivered_total_out)
{
	struct qmap_v5_frame frames[QMAP_MAX_AGG_FRAMES];
	uint32_t count = 0u;
	uint32_t delivered = 0u;
	int rc;

	if (!devs || num_devs == 0u || !buf || len == 0u) {
		return CELL_EINVAL;
	}
	rc = qmap_v5_decode_agg(buf, len, frames, QMAP_MAX_AGG_FRAMES, &count);
	if (rc != CELL_OK) {
		if (devs[0]) {
			devs[0]->stats.rx_drop_malformed++;
		}
		return rc;
	}
	for (uint32_t i = 0u; i < count; i++) {
		struct pdp_ifnet *target = NULL;
		if (frames[i].is_cmd && frames[i].mux_id == 0u) {
			if (devs[0]) {
				devs[0]->stats.rx_cmd_seen++;
			}
			continue;
		}
		for (uint32_t j = 0u; j < num_devs; j++) {
			if (devs[j] && devs[j]->mux_id == frames[i].mux_id) {
				target = devs[j];
				break;
			}
		}
		if (!target) {
			if (devs[0]) {
				devs[0]->stats.rx_drop_mux++;
			}
			continue;
		}
		if (!target->carrier_up || !target->wda_qmap_v5_ready) {
			target->stats.rx_drop_down++;
			continue;
		}
		if (frames[i].is_cmd) {
			target->stats.rx_cmd_seen++;
			continue;
		}
		if (frames[i].payload_len > target->mtu) {
			target->stats.rx_drop_malformed++;
			continue;
		}
		rc = target->ops.ifnet_rx(target->ops.ctx, frames[i].payload,
					  frames[i].payload_len, frames[i].ip_version);
		if (rc == CELL_OK) {
			target->stats.rx_ok++;
			target->stats.rx_bytes += frames[i].payload_len;
			delivered++;
		} else {
			target->stats.rx_drop_malformed++;
		}
	}
	if (delivered_total_out) {
		*delivered_total_out = delivered;
	}
	return CELL_OK;
}
