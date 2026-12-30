/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * qrtr_qmi_codec.c -- Pure-integer freestanding QRTR v1/v2 & QMI TLV codec.
 */
#include "qrtr_qmi_codec.h"

void cell_memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0; i < n; i++) {
		d[i] = s[i];
	}
}

void cell_memset(void *dst, uint8_t val, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	for (size_t i = 0; i < n; i++) {
		d[i] = val;
	}
}

int cell_memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *pa = (const uint8_t *)a;
	const uint8_t *pb = (const uint8_t *)b;
	for (size_t i = 0; i < n; i++) {
		if (pa[i] != pb[i]) {
			return (int)pa[i] - (int)pb[i];
		}
	}
	return 0;
}

size_t cell_strnlen(const char *s, size_t max_len)
{
	size_t i = 0;
	while (i < max_len && s[i] != '\0') {
		i++;
	}
	return i;
}

int cell_qrtr_encode_v1(const struct cell_qrtr_hdr *h, const uint8_t *payload,
			uint8_t *out, uint32_t cap, uint32_t *out_len)
{
	if (!h || !out || !out_len) {
		return CELL_EINVAL;
	}
	if (h->size > 0u && !payload) {
		return CELL_EINVAL;
	}
	if (cap < QRTR_HDR_V1_LEN || h->size > cap - QRTR_HDR_V1_LEN) {
		return CELL_ENOSPC;
	}
	if (h->size == 0u) {
		return CELL_EINVAL;
	}
	cell_wr_le32(out + 0, 1u);
	cell_wr_le32(out + 4, h->type);
	cell_wr_le32(out + 8, h->src_node);
	cell_wr_le32(out + 12, h->src_port);
	cell_wr_le32(out + 16, h->confirm_rx ? 1u : 0u);
	cell_wr_le32(out + 20, h->size);
	cell_wr_le32(out + 24, h->dst_node);
	cell_wr_le32(out + 28, h->dst_port);
	cell_memcpy(out + QRTR_HDR_V1_LEN, payload, h->size);
	*out_len = QRTR_HDR_V1_LEN + h->size;
	return CELL_OK;
}

int cell_qrtr_decode(const uint8_t *in, uint32_t len, struct cell_qrtr_hdr *h,
		     uint32_t *payload_off)
{
	uint32_t at;

	if (!in || !h || !payload_off) {
		return CELL_EINVAL;
	}
	if (len >= QRTR_HDR_V1_LEN && in[0] == 1u &&
	    in[1] == 0u && in[2] == 0u && in[3] == 0u) {
		h->version    = 1u;
		h->type       = cell_rd_le32(in + 4);
		h->src_node   = cell_rd_le32(in + 8);
		h->src_port   = cell_rd_le32(in + 12);
		h->confirm_rx = cell_rd_le32(in + 16);
		h->size       = cell_rd_le32(in + 20);
		h->dst_node   = cell_rd_le32(in + 24);
		h->dst_port   = cell_rd_le32(in + 28);
		at = QRTR_HDR_V1_LEN;
	} else if (len >= QRTR_HDR_V2_MIN_LEN && in[0] == 3u) {
		/* Match adsp/src/board/qrtr_frame.h v2 decoding */
		cell_memset(h, 0, sizeof(*h));
		h->version    = 2u;
		h->type       = (uint32_t)in[1];
		h->confirm_rx = (uint32_t)(in[2] & 1u);
		h->size       = cell_rd_le32(in + 4);
		h->src_node   = (uint32_t)cell_rd_le16(in + 8);
		h->src_port   = (uint32_t)cell_rd_le16(in + 10);
		h->dst_node   = (uint32_t)cell_rd_le16(in + 12);
		h->dst_port   = (uint32_t)cell_rd_le16(in + 14);
		if (h->src_port == 0xfffeu) {
			h->src_port = QRTR_PORT_CTRL;
		}
		if (h->dst_port == 0xfffeu) {
			h->dst_port = QRTR_PORT_CTRL;
		}
		at = QRTR_HDR_V2_MIN_LEN + (uint32_t)in[3];
	} else {
		return CELL_EPROTO;
	}

	if (h->size == 0u || at > len || h->size > len - at) {
		return CELL_EBADMSG;
	}
	*payload_off = at;
	return CELL_OK;
}

int cell_qrtr_encode_ctrl(const struct cell_qrtr_ctrl *c, uint8_t out[QRTR_CTRL_PKT_LEN])
{
	if (!c || !out) {
		return CELL_EINVAL;
	}
	cell_wr_le32(out + 0, c->cmd);
	cell_wr_le32(out + 4, c->service);
	cell_wr_le32(out + 8, c->instance);
	cell_wr_le32(out + 12, c->node);
	cell_wr_le32(out + 16, c->port);
	return CELL_OK;
}

int cell_qrtr_decode_ctrl(const uint8_t *in, uint32_t len, struct cell_qrtr_ctrl *c)
{
	if (!in || !c) {
		return CELL_EINVAL;
	}
	if (len < QRTR_CTRL_PKT_LEN) {
		return CELL_EBADMSG;
	}
	c->cmd      = cell_rd_le32(in + 0);
	c->service  = cell_rd_le32(in + 4);
	c->instance = cell_rd_le32(in + 8);
	c->node     = cell_rd_le32(in + 12);
	c->port     = cell_rd_le32(in + 16);
	return CELL_OK;
}

int cell_qmi_decode_hdr(const uint8_t *in, uint32_t len, struct cell_qmi_hdr *h,
			struct cell_qmi_reader *rd)
{
	if (!in || !h || !rd) {
		return CELL_EINVAL;
	}
	if (len < QMI_HDR_LEN) {
		return CELL_EBADMSG;
	}
	h->type    = in[0];
	h->txn_id  = cell_rd_le16(in + 1);
	h->msg_id  = cell_rd_le16(in + 3);
	h->msg_len = cell_rd_le16(in + 5);
	if (h->msg_len > len - QMI_HDR_LEN) {
		return CELL_EBADMSG;
	}
	rd->buf = in + QMI_HDR_LEN;
	rd->len = h->msg_len;
	rd->pos = 0u;
	return CELL_OK;
}

int cell_qmi_tlv_next(struct cell_qmi_reader *rd, struct cell_qmi_tlv *tlv)
{
	uint16_t tlen;

	if (!rd || !tlv || !rd->buf) {
		return CELL_EINVAL;
	}
	if (rd->pos == rd->len) {
		return 0; /* end of TLVs */
	}
	if (rd->pos > rd->len || rd->len - rd->pos < QMI_TLV_HDR_LEN) {
		return CELL_EBADMSG;
	}
	tlv->tag = rd->buf[rd->pos];
	tlen = cell_rd_le16(rd->buf + rd->pos + 1);
	rd->pos += QMI_TLV_HDR_LEN;
	if ((uint32_t)tlen > rd->len - rd->pos) {
		return CELL_EBADMSG;
	}
	tlv->len = tlen;
	tlv->val = rd->buf + rd->pos;
	rd->pos += tlen;
	return 1;
}

int cell_qmi_find_tlv(const uint8_t *msg, uint32_t msg_len, uint8_t tag,
		      struct cell_qmi_tlv *out)
{
	struct cell_qmi_hdr h;
	struct cell_qmi_reader rd;
	struct cell_qmi_tlv tlv;
	int rc;

	if (!out) {
		return CELL_EINVAL;
	}
	rc = cell_qmi_decode_hdr(msg, msg_len, &h, &rd);
	if (rc != CELL_OK) {
		return rc;
	}
	while ((rc = cell_qmi_tlv_next(&rd, &tlv)) > 0) {
		if (tlv.tag == tag) {
			*out = tlv;
			return CELL_OK;
		}
	}
	return (rc < 0) ? rc : CELL_ENOENT;
}

int cell_qmi_parse_result(const uint8_t *msg, uint32_t msg_len,
			  uint16_t *result, uint16_t *error)
{
	struct cell_qmi_tlv tlv;
	int rc;

	if (!result || !error) {
		return CELL_EINVAL;
	}
	rc = cell_qmi_find_tlv(msg, msg_len, QMI_TLV_RESULT, &tlv);
	if (rc != CELL_OK) {
		return rc;
	}
	if (tlv.len != 4u) {
		return CELL_EBADMSG;
	}
	*result = cell_rd_le16(tlv.val);
	*error  = cell_rd_le16(tlv.val + 2);
	return CELL_OK;
}

void cell_qmi_writer_init(struct cell_qmi_writer *w, uint8_t *buf, uint32_t cap,
			  uint8_t type, uint16_t txn_id, uint16_t msg_id)
{
	if (!w) {
		return;
	}
	w->buf = buf;
	w->cap = cap;
	w->pos = QMI_HDR_LEN;
	w->failed = (!buf || cap < QMI_HDR_LEN);
	if (!w->failed) {
		buf[0] = type;
		cell_wr_le16(buf + 1, txn_id);
		cell_wr_le16(buf + 3, msg_id);
		cell_wr_le16(buf + 5, 0u);
	}
}

int cell_qmi_writer_tlv(struct cell_qmi_writer *w, uint8_t tag,
			const void *val, uint16_t len)
{
	if (!w || w->failed) {
		return CELL_ENOSPC;
	}
	if (len > 0u && !val) {
		w->failed = true;
		return CELL_EINVAL;
	}
	if (w->pos > w->cap || w->cap - w->pos < QMI_TLV_HDR_LEN + (uint32_t)len) {
		w->failed = true;
		return CELL_ENOSPC;
	}
	/* QMI msg_len is uint16_t */
	if ((w->pos - QMI_HDR_LEN) + QMI_TLV_HDR_LEN + (uint32_t)len > 0xffffu) {
		w->failed = true;
		return CELL_ENOSPC;
	}
	w->buf[w->pos] = tag;
	cell_wr_le16(w->buf + w->pos + 1, len);
	if (len > 0u) {
		cell_memcpy(w->buf + w->pos + QMI_TLV_HDR_LEN, val, len);
	}
	w->pos += QMI_TLV_HDR_LEN + (uint32_t)len;
	return CELL_OK;
}

int cell_qmi_writer_u8(struct cell_qmi_writer *w, uint8_t tag, uint8_t v)
{
	return cell_qmi_writer_tlv(w, tag, &v, 1u);
}

int cell_qmi_writer_u16(struct cell_qmi_writer *w, uint8_t tag, uint16_t v)
{
	uint8_t b[2];
	cell_wr_le16(b, v);
	return cell_qmi_writer_tlv(w, tag, b, 2u);
}

int cell_qmi_writer_u32(struct cell_qmi_writer *w, uint8_t tag, uint32_t v)
{
	uint8_t b[4];
	cell_wr_le32(b, v);
	return cell_qmi_writer_tlv(w, tag, b, 4u);
}

int cell_qmi_writer_u64(struct cell_qmi_writer *w, uint8_t tag, uint64_t v)
{
	uint8_t b[8];
	cell_wr_le64(b, v);
	return cell_qmi_writer_tlv(w, tag, b, 8u);
}

int cell_qmi_writer_result(struct cell_qmi_writer *w, uint16_t result, uint16_t error)
{
	uint8_t b[4];
	cell_wr_le16(b, result);
	cell_wr_le16(b + 2, error);
	return cell_qmi_writer_tlv(w, QMI_TLV_RESULT, b, 4u);
}

int cell_qmi_writer_finish(struct cell_qmi_writer *w, uint32_t *out_len)
{
	if (!w || !out_len) {
		return CELL_EINVAL;
	}
	if (w->failed || w->pos < QMI_HDR_LEN || (w->pos - QMI_HDR_LEN) > 0xffffu) {
		return CELL_ENOSPC;
	}
	cell_wr_le16(w->buf + 5, (uint16_t)(w->pos - QMI_HDR_LEN));
	*out_len = w->pos;
	return CELL_OK;
}

int cell_bcd_decode_swapped(const uint8_t *in, uint32_t in_len, char *out,
			    uint32_t out_cap, uint32_t *out_len)
{
	uint32_t n = 0u;

	if (!in || !out || !out_len || out_cap == 0u) {
		return CELL_EINVAL;
	}
	for (uint32_t i = 0u; i < in_len; i++) {
		uint8_t lo = (uint8_t)(in[i] & 0x0fu);
		uint8_t hi = (uint8_t)((in[i] >> 4) & 0x0fu);
		if (lo == 0x0fu) {
			break;
		}
		if (lo > 9u || n + 1u >= out_cap) {
			return (lo > 9u) ? CELL_EBADMSG : CELL_ENOSPC;
		}
		out[n++] = (char)('0' + lo);
		if (hi == 0x0fu) {
			break;
		}
		if (hi > 9u || n + 1u >= out_cap) {
			return (hi > 9u) ? CELL_EBADMSG : CELL_ENOSPC;
		}
		out[n++] = (char)('0' + hi);
	}
	out[n] = '\0';
	*out_len = n;
	return CELL_OK;
}
