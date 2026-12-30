/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * qmap_v5.h -- Qualcomm MAP v5 (rmnet-ipa3) framing, checksum/command
 * extension header codec, multi-frame aggregation decoder, and Raw-IP
 * IPv4/IPv6 header bounds verification.
 */
#ifndef VENICE_QMAP_V5_H
#define VENICE_QMAP_V5_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define QMAP_HDR_LEN            4u
#define QMAP_V5_EXT_HDR_LEN     4u

/* Main header byte 0 flags */
#define QMAP_F_CD               0x80u   /* Command/Control packet (not IP) */
#define QMAP_F_NEXT_HDR         0x40u   /* Followed by 4-byte ext header */
#define QMAP_F_PAD_MASK         0x3fu   /* Trailing pad bytes in pkt_len */

/* v5 extension header types (bits 7..1 of ext byte 0 per rmnet_map.h) */
#define QMAP_V5_HDR_COAL        0x00u
#define QMAP_V5_HDR_CSUM        0x01u

/* v5 csum ext byte 1 flags */
#define QMAP_V5_CSUM_FLAG       0x80u   /* RX: valid csum; TX: offload req */

#define QMAP_MUX_ID_MIN         1u
#define QMAP_MUX_ID_MAX         254u
#define QMAP_MAX_AGG_FRAMES     64u

struct qmap_v5_frame {
	uint8_t        mux_id;
	bool           is_cmd;
	bool           has_v5_csum;
	bool           csum_valid_or_req;
	uint8_t        pad_len;
	uint16_t       wire_pkt_len;    /* includes pad bytes */
	const uint8_t *payload;
	uint32_t       payload_len;     /* pad stripped */
	uint8_t        ip_version;      /* 4, 6, or 0 for cmd */
};

/* Validate Raw-IP IPv4/IPv6 header version and internal length consistency. */
int qmap_validate_raw_ip(const uint8_t *pkt, uint32_t len, uint8_t *ip_ver_out);

/* Encode a single Raw-IP or command packet into a QMAP v5 frame. */
int qmap_v5_encode(uint8_t mux_id, bool is_cmd, bool use_v5_csum_hdr,
		   bool csum_offload_req, const uint8_t *payload,
		   uint32_t payload_len, uint8_t *out, uint32_t out_cap,
		   uint32_t *out_len);

/* Decode one QMAP v5 frame from `in[0..len)`, advancing `*consumed`. */
int qmap_v5_decode_one(const uint8_t *in, uint32_t len,
		       struct qmap_v5_frame *frame, uint32_t *consumed);

/* Decode up to `max_frames` aggregated QMAP v5 frames from a single IPA RX buffer. */
int qmap_v5_decode_agg(const uint8_t *in, uint32_t len,
		       struct qmap_v5_frame *frames, uint32_t max_frames,
		       uint32_t *frame_count_out);

#endif /* VENICE_QMAP_V5_H */
