/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * cellular_pdp_ifnet.h -- XNU `pdp_ip0` Raw-IP ifnet data-path adapter
 * bridging QMAP v5 muxed IPA3 buffers to XNU BSD `ifnet` (provider-callback
 * style matching drivers/venice-fig-ifnet conventions).
 */
#ifndef VENICE_CELLULAR_PDP_IFNET_H
#define VENICE_CELLULAR_PDP_IFNET_H

#include "qmap_v5.h"

#define PDP_IFNAME              "pdp_ip0"
#define PDP_DEFAULT_MTU         1500u
#define PDP_MIN_MTU             1280u
#define PDP_MAX_MTU             1500u
#define PDP_TX_BUF_MAX          (PDP_MAX_MTU + QMAP_HDR_LEN + QMAP_V5_EXT_HDR_LEN + 4u)

struct pdp_ifnet_ops {
	void *ctx;
	/* Transmit encoded QMAP v5 wire frame to IPA3 TX ring. */
	int (*ipa_tx)(void *ctx, const uint8_t *qmap_buf, uint32_t qmap_len);
	/* Deliver validated Raw-IP packet (no Ethernet header!) to XNU pdp_ip0 ifnet. */
	int (*ifnet_rx)(void *ctx, const uint8_t *ip_pkt, uint32_t ip_len, uint8_t ip_ver);
};

struct pdp_ifnet_stats {
	uint64_t tx_ok;
	uint64_t tx_bytes;
	uint64_t tx_drop_down;
	uint64_t tx_drop_mtu;
	uint64_t tx_drop_proto;
	uint64_t tx_drop_err;
	uint64_t rx_ok;
	uint64_t rx_bytes;
	uint64_t rx_cmd_seen;
	uint64_t rx_drop_down;
	uint64_t rx_drop_mux;
	uint64_t rx_drop_malformed;
};

struct pdp_ifnet {
	struct pdp_ifnet_ops   ops;
	struct pdp_ifnet_stats stats;
	uint8_t                mux_id;
	uint16_t               mtu;
	bool                   wda_qmap_v5_ready;
	bool                   carrier_up;
	bool                   use_v5_csum_hdr;
};

int pdp_ifnet_init(struct pdp_ifnet *dev, const struct pdp_ifnet_ops *ops,
		   uint8_t mux_id, uint16_t mtu, bool use_v5_csum_hdr);

/* Link state gate: carrier_up requires wda_qmap_v5_ready == true. */
int pdp_ifnet_set_link(struct pdp_ifnet *dev, bool wda_qmap_v5_ready, bool carrier_up);

/* TX path: wrap a Raw-IPv4/IPv6 packet from XNU `pdp_ip0` into QMAP v5 and submit to IPA3. */
int pdp_ifnet_tx_ip(struct pdp_ifnet *dev, const uint8_t *ip_pkt, uint32_t ip_len);

/* RX path: demux an aggregated IPA3 QMAP v5 buffer and deliver matching `mux_id` frames to `pdp_ip0`. */
int pdp_ifnet_rx_ipa_buf(struct pdp_ifnet *dev, const uint8_t *buf, uint32_t len,
			 uint32_t *delivered_out);

/* Multi-PDN RX path: demux a single aggregated IPA3 QMAP v5 buffer across
 * `num_devs` instances (e.g. pdp_ip0 data mux_id=1 + pdp_ip1 IMS mux_id=2). */
int pdp_ifnet_rx_ipa_multi(struct pdp_ifnet **devs, uint32_t num_devs,
			   const uint8_t *buf, uint32_t len,
			   uint32_t *delivered_total_out);

#endif /* VENICE_CELLULAR_PDP_IFNET_H */
