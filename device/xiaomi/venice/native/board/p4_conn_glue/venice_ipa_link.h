/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * venice_ipa_link.h -- Stable C ABI contract between:
 *   - Worker C-A (`drivers/xnu-venice-p4-conn-v5/`): MPSS PAS/SMP2P/IPCC/
 *     GLINK/QRTR/RMTFS-RO/memshare + `qmap_v5` + `cellular_pdp_ifnet`
 *   - Worker C-B (`p4-ipa-v5/`): SM8950 IPA3/GSI v5+ (`qcom,ipa@3e00000`,
 *     hw-ver `0x1b`) hardware TX/RX ring and SMMU DMA provider.
 *
 * Ownership & handoff rules:
 *   1. Data-plane framing is strictly Raw-IP (IPv4/IPv6, NO Ethernet header)
 *      encapsulated in QMAP v5 (4-byte header + optional 4-byte csum ext hdr).
 *   2. Default Internet PDN uses `mux_id = 1` (`pdp_ip0`).
 *      IMS / VoLTE PDN uses `mux_id = 2` (`pdp_ip1` with P-CSCF TLV 0x29/0x2a).
 *   3. No TX or RX frame may cross this boundary until `QMI_WDA_SET_DATA_FORMAT`
 *      confirms Raw-IP (0x02) + QMAP v5 (0x09) for both UL and DL.
 *   4. Zero MMIO/DMA side effects when unregistered or when `cellular=0`.
 *   5. Strictly integer C11 ABI (no FP/SIMD, no heap ownership transfer).
 */
#ifndef HAKIOS_VENICE_IPA_LINK_H
#define HAKIOS_VENICE_IPA_LINK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VENICE_IPA_LINK_ABI_VERSION     1u

/* Canonical QMAP v5 mux IDs shared with Worker C-B and userspace */
#define VENICE_IPA_MUX_MIN              1u
#define VENICE_IPA_MUX_DATA_DEFAULT     1u      /* pdp_ip0 (default IPv4/IPv6 data) */
#define VENICE_IPA_MUX_IMS_VOLTE        2u      /* pdp_ip1 (IMS/VoLTE PDN) */
#define VENICE_IPA_MUX_MAX              254u
#define VENICE_IPA_MAX_MUX_BINDINGS     4u

/* Link capability & negotiated feature flags */
#define VENICE_IPA_LINK_F_RAW_IP        (1u << 0)
#define VENICE_IPA_LINK_F_QMAP_V5       (1u << 1)
#define VENICE_IPA_LINK_F_CSUM_EXT      (1u << 2)
#define VENICE_IPA_LINK_F_MULTI_PDN     (1u << 3)
#define VENICE_IPA_LINK_F_HW_READY      (1u << 4)

/* SM8950 DT quick-reference constants for Worker C-B alignment */
#define VENICE_IPA_LINK_DT_REG_PA       0x03e00000ULL
#define VENICE_IPA_LINK_DT_HW_VER       0x1bu
#define VENICE_IPA_LINK_DT_PAS_ID       15u
#define VENICE_IPA_LINK_DT_FW_PA        0x99580000ULL
#define VENICE_IPA_LINK_DT_FW_SIZE      0x00010000u
#define VENICE_IPA_LINK_DT_GSI_FW_PA    0x99590000ULL
#define VENICE_IPA_LINK_DT_GSI_FW_SIZE  0x0000c000u
#define VENICE_IPA_LINK_DT_IPA_ESPI     0x2cfu
#define VENICE_IPA_LINK_DT_GSI_ESPI     0x1f0u

/* Error codes (aligned with CELL_* negative errno values) */
#define VENICE_IPA_OK                   0
#define VENICE_IPA_EINVAL               (-22)
#define VENICE_IPA_ENOENT               (-2)
#define VENICE_IPA_EBUSY                (-16)
#define VENICE_IPA_ENOSPC               (-28)
#define VENICE_IPA_EPROTO               (-71)
#define VENICE_IPA_ESTATE               (-107)

struct venice_ipa_link_caps {
	uint32_t abi_version;           /* MUST be VENICE_IPA_LINK_ABI_VERSION */
	uint32_t flags;                 /* VENICE_IPA_LINK_F_* */
	uint32_t ep_type;               /* QMI WDA EP type (1 = embedded) */
	uint32_t iface_id;              /* QMI WDA iface ID */
	uint32_t dl_max_dgrams;         /* Negotiated QMAP v5 DL max datagrams */
	uint32_t dl_max_size;           /* Negotiated QMAP v5 DL max agg bytes */
	uint16_t max_mtu;               /* <= 1500 */
	uint16_t reserved;
};

struct venice_ipa_mux_binding {
	uint8_t  mux_id;                /* 1 = pdp_ip0 data, 2 = pdp_ip1 IMS */
	uint8_t  is_ims;                /* 1 for IMS/VoLTE PDN, 0 otherwise */
	uint8_t  use_v5_csum_hdr;       /* 1 to emit 4B QMAP v5 csum ext hdr */
	uint8_t  active;                /* 1 = bound and carrier up */
	uint16_t mtu;                   /* [1280..1500] */
	uint16_t reserved;
	char     ifname[16];            /* "pdp_ip0", "pdp_ip1", etc. */
};

struct venice_ipa_tx_desc {
	uint8_t        mux_id;
	uint8_t        flags;           /* bit0: is_cmd, bit1: csum_offload_req */
	uint16_t       reserved;
	const uint8_t *qmap_buf;        /* Encoded QMAP v5 wire frame */
	uint32_t       qmap_len;        /* Exact wire byte count */
	uint32_t       pkt_id;          /* Monotonic TX correlation ID */
};

struct venice_ipa_rx_batch {
	const uint8_t *qmap_agg_buf;    /* Aggregated QMAP v5 RX buffer from IPA */
	uint32_t       qmap_agg_len;    /* Byte count of valid frames in buffer */
	uint32_t       mux_hint_mask;   /* Optional bitmask of mux IDs < 32 */
	uint64_t       timestamp_ns;    /* Monotonic RX completion timestamp */
};

struct venice_ipa_link_stats {
	uint64_t tx_submitted;
	uint64_t tx_bytes;
	uint64_t tx_errors;
	uint64_t rx_batches;
	uint64_t rx_frames_delivered;
	uint64_t rx_bytes;
	uint64_t rx_drops;
};

struct venice_ipa_link_status {
	uint32_t                     abi_version;
	uint8_t                      registered;
	uint8_t                      wda_qmap_v5_ready;
	uint8_t                      hw_ready;
	uint8_t                      bound_mux_count;
	uint32_t                     active_flags;
	struct venice_ipa_mux_binding muxes[VENICE_IPA_MAX_MUX_BINDINGS];
	struct venice_ipa_link_stats stats;
};

/* Callback table supplied by Worker C-B (IPA3/GSI provider).
 * All pointers remain owned by Worker C-B until unregister returns. */
struct venice_ipa_link_ops {
	void *ctx;
	/* Submit one encoded QMAP v5 frame to IPA3 TX pipe. */
	int (*tx_submit)(void *ctx, const struct venice_ipa_tx_desc *desc);
	/* Optional: notify Worker C-B of a mux bind/unbind change. */
	int (*mux_configure)(void *ctx, const struct venice_ipa_mux_binding *binding);
	/* Optional: deliver a validated Raw-IP packet (no Ethernet hdr) to ifnet.
	 * If NULL, Worker C-A uses its own registered pdp_ifnet sink. */
	int (*ifnet_rx_override)(void *ctx, uint8_t mux_id,
				 const uint8_t *ip_pkt, uint32_t ip_len,
				 uint8_t ip_ver);
	/* Optional: query Worker C-B hardware readiness and counters. */
	bool (*is_hw_ready)(void *ctx);
};

/* ---- Exported Worker C-A Registration & Handoff API ---- */
int  hakios_venice_ipa_link_register(const struct venice_ipa_link_ops *ops,
				     const struct venice_ipa_link_caps *caps);
void hakios_venice_ipa_link_unregister(void);
int  hakios_venice_ipa_link_set_wda_ready(bool raw_ip_ok, bool qmap_v5_ok);
int  hakios_venice_ipa_link_bind_mux(const struct venice_ipa_mux_binding *binding);
int  hakios_venice_ipa_link_tx_raw_ip(uint8_t mux_id, const uint8_t *ip_pkt,
				      uint32_t ip_len);
int  hakios_venice_ipa_link_rx_batch(const struct venice_ipa_rx_batch *batch,
				     uint32_t *delivered_out);
int  hakios_venice_ipa_link_get_status(struct venice_ipa_link_status *out);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_VENICE_IPA_LINK_H */
