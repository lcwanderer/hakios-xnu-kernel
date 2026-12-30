/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * qmap_v5.c -- Overflow-safe pure-integer QMAP v5 framing codec.
 */
#include "qmap_v5.h"
#include "qrtr_qmi_codec.h"

static int qmap_validate_raw_ip_ext(const uint8_t *pkt, uint32_t len,
				    uint8_t *ip_ver_out, uint32_t *ip_exact_len_out)
{
	uint8_t ver;
	uint32_t exact_len;

	if (!pkt || len == 0u) {
		return CELL_EBADMSG;
	}
	ver = (uint8_t)((pkt[0] >> 4) & 0x0fu);
	if (ver == 4u) {
		uint32_t ihl;
		uint32_t total_len;
		if (len < 20u) {
			return CELL_EBADMSG;
		}
		ihl = (uint32_t)(pkt[0] & 0x0fu) * 4u;
		total_len = (uint32_t)cell_rd_be16(pkt + 2);
		if (ihl < 20u || total_len < ihl || total_len > len) {
			return CELL_EBADMSG;
		}
		exact_len = total_len;
	} else if (ver == 6u) {
		uint32_t pay_len;
		if (len < 40u) {
			return CELL_EBADMSG;
		}
		pay_len = (uint32_t)cell_rd_be16(pkt + 4);
		if (pay_len > len - 40u) {
			return CELL_EBADMSG;
		}
		exact_len = 40u + pay_len;
	} else {
		return CELL_EPROTO;
	}
	if (ip_ver_out) {
		*ip_ver_out = ver;
	}
	if (ip_exact_len_out) {
		*ip_exact_len_out = exact_len;
	}
	return CELL_OK;
}

int qmap_validate_raw_ip(const uint8_t *pkt, uint32_t len, uint8_t *ip_ver_out)
{
	return qmap_validate_raw_ip_ext(pkt, len, ip_ver_out, NULL);
}

int qmap_v5_encode(uint8_t mux_id, bool is_cmd, bool use_v5_csum_hdr,
		   bool csum_offload_req, const uint8_t *payload,
		   uint32_t payload_len, uint8_t *out, uint32_t out_cap,
		   uint32_t *out_len)
{
	uint32_t hdr_len;
	uint32_t pad_len;
	uint32_t wire_pkt_len;

	if (!payload || !out || !out_len || payload_len == 0u) {
		return CELL_EINVAL;
	}
	if (mux_id < QMAP_MUX_ID_MIN || mux_id > QMAP_MUX_ID_MAX) {
		return CELL_EINVAL;
	}
	if (!is_cmd) {
		int rc = qmap_validate_raw_ip(payload, payload_len, NULL);
		if (rc != CELL_OK) {
			return rc;
		}
	}
	/* Pad to 4-byte boundary (matching rmnet_map TX alignment) */
	pad_len = (4u - (payload_len & 3u)) & 3u;
	if (payload_len > 0xffffu - pad_len) {
		return CELL_ENOSPC;
	}
	wire_pkt_len = payload_len + pad_len;
	hdr_len = QMAP_HDR_LEN + (use_v5_csum_hdr ? QMAP_V5_EXT_HDR_LEN : 0u);
	if (out_cap < hdr_len || wire_pkt_len > out_cap - hdr_len) {
		return CELL_ENOSPC;
	}

	out[0] = (uint8_t)((is_cmd ? QMAP_F_CD : 0u) |
			   (use_v5_csum_hdr ? QMAP_F_NEXT_HDR : 0u) |
			   (pad_len & QMAP_F_PAD_MASK));
	out[1] = mux_id;
	cell_wr_be16(out + 2, (uint16_t)wire_pkt_len);

	if (use_v5_csum_hdr) {
		/* next_hdr=0 (bit 7), header_type=CSUM (1) in bits 6..0 */
		out[4] = (uint8_t)(QMAP_V5_HDR_CSUM << 1);
		out[5] = (uint8_t)(csum_offload_req ? QMAP_V5_CSUM_FLAG : 0u);
		out[6] = 0u;
		out[7] = 0u;
	}

	cell_memcpy(out + hdr_len, payload, payload_len);
	if (pad_len > 0u) {
		cell_memset(out + hdr_len + payload_len, 0u, pad_len);
	}
	*out_len = hdr_len + wire_pkt_len;
	return CELL_OK;
}

int qmap_v5_decode_one(const uint8_t *in, uint32_t len,
		       struct qmap_v5_frame *frame, uint32_t *consumed)
{
	uint8_t  b0;
	uint8_t  mux_id;
	uint8_t  pad_len;
	uint16_t wire_pkt_len;
	bool     is_cmd;
	bool     next_hdr;
	uint32_t offset = QMAP_HDR_LEN;
	bool     has_csum = false;
	bool     csum_flag = false;
	uint8_t  ip_ver = 0u;

	if (!in || !frame || !consumed) {
		return CELL_EINVAL;
	}
	if (len < QMAP_HDR_LEN) {
		return CELL_EBADMSG;
	}

	b0           = in[0];
	is_cmd       = ((b0 & QMAP_F_CD) != 0u);
	next_hdr     = ((b0 & QMAP_F_NEXT_HDR) != 0u);
	pad_len      = (uint8_t)(b0 & QMAP_F_PAD_MASK);
	mux_id       = in[1];
	wire_pkt_len = cell_rd_be16(in + 2);

	/* Data frames require mux_id in [1..254]; in-band QMAP command frames (CD=1)
	 * also allow mux_id == 0 for pipe-level flow control without dropping DL agg batches. */
	if ((!is_cmd && mux_id < QMAP_MUX_ID_MIN) || mux_id > QMAP_MUX_ID_MAX) {
		return CELL_EPROTO;
	}

	/* Walk chained extension headers (bounded to prevent DoS loops) */
	if (next_hdr) {
		uint32_t ext_count = 0u;
		bool more = true;
		while (more) {
			uint8_t ext_b0;
			uint8_t hdr_type;
			if (ext_count >= 4u) {
				return CELL_EPROTO;
			}
			if (offset > len || len - offset < QMAP_V5_EXT_HDR_LEN) {
				return CELL_EBADMSG;
			}
			ext_b0   = in[offset];
			more     = ((ext_b0 & 0x01u) != 0u); /* rmnet_map v5 next_hdr bit */
			hdr_type = (uint8_t)((ext_b0 >> 1) & 0x7fu);
			if (hdr_type == QMAP_V5_HDR_CSUM) {
				has_csum  = true;
				csum_flag = ((in[offset + 1] & QMAP_V5_CSUM_FLAG) != 0u);
			}
			offset += QMAP_V5_EXT_HDR_LEN;
			ext_count++;
		}
	}

	if (wire_pkt_len == 0u || wire_pkt_len > len - offset) {
		return CELL_EBADMSG;
	}
	if ((uint32_t)pad_len >= (uint32_t)wire_pkt_len) {
		return CELL_EBADMSG;
	}

	uint32_t eff_payload_len = (uint32_t)wire_pkt_len - (uint32_t)pad_len;
	if (!is_cmd) {
		int rc = qmap_validate_raw_ip_ext(in + offset, eff_payload_len,
						  &ip_ver, &eff_payload_len);
		if (rc != CELL_OK) {
			return rc;
		}
	}

	frame->mux_id            = mux_id;
	frame->is_cmd            = is_cmd;
	frame->has_v5_csum       = has_csum;
	frame->csum_valid_or_req = csum_flag;
	frame->pad_len           = pad_len;
	frame->wire_pkt_len      = wire_pkt_len;
	frame->payload           = in + offset;
	frame->payload_len       = eff_payload_len;
	frame->ip_version        = ip_ver;
	*consumed                = offset + (uint32_t)wire_pkt_len;
	return CELL_OK;
}

int qmap_v5_decode_agg(const uint8_t *in, uint32_t len,
		       struct qmap_v5_frame *frames, uint32_t max_frames,
		       uint32_t *frame_count_out)
{
	uint32_t pos = 0u;
	uint32_t count = 0u;

	if (!in || !frames || !frame_count_out || max_frames == 0u) {
		return CELL_EINVAL;
	}
	while (pos < len) {
		uint32_t step = 0u;
		int rc;
		if (count >= max_frames) {
			return CELL_ENOSPC;
		}
		rc = qmap_v5_decode_one(in + pos, len - pos, &frames[count], &step);
		if (rc != CELL_OK || step == 0u) {
			return (rc != CELL_OK) ? rc : CELL_EBADMSG;
		}
		pos += step;
		count++;
	}
	*frame_count_out = count;
	return CELL_OK;
}
