/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * qrtr_qmi_codec.h -- Pure-integer freestanding QRTR v1/v2 framing and QMI
 * message/TLV codec matching HakiOS adsp/src/board/qrtr_frame.h (32-byte v1
 * header) and Linux af_qrtr / qmi_helpers wire formats.
 *
 * Zero floating point, zero SIMD, zero dynamic allocation, zero dc zva.
 */
#ifndef VENICE_QRTR_QMI_CODEC_H
#define VENICE_QRTR_QMI_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Error codes (errno-aligned negative ints) */
#define CELL_OK                 0
#define CELL_EINVAL             (-22)
#define CELL_ENOENT             (-2)
#define CELL_EACCES             (-13)
#define CELL_EBUSY              (-16)
#define CELL_ENOSPC             (-28)
#define CELL_EROFS              (-30)
#define CELL_EPROTO             (-71)
#define CELL_EBADMSG            (-74)
#define CELL_EOPNOTSUPP         (-95)
#define CELL_ESTATE             (-107)

/* ---- QRTR protocol constants (matching adsp/src/board/qrtr_frame.h) ---- */
#define QRTR_NODE_AP            1u
#define QRTR_NODE_MODEM         0u
#define QRTR_PORT_CTRL          0xfffffffeu
#define QRTR_HDR_V1_LEN         32u
#define QRTR_HDR_V2_MIN_LEN     16u
#define QRTR_CTRL_PKT_LEN       20u

enum {
	QRTR_PKT_DATA       = 1u,
	QRTR_PKT_HELLO      = 2u,
	QRTR_PKT_BYE        = 3u,
	QRTR_PKT_NEW_SERVER = 4u,
	QRTR_PKT_DEL_SERVER = 5u,
	QRTR_PKT_DEL_CLIENT = 6u,
	QRTR_PKT_RESUME_TX  = 7u,
	QRTR_PKT_NEW_LOOKUP = 10u,
	QRTR_PKT_DEL_LOOKUP = 11u
};

struct cell_qrtr_hdr {
	uint32_t version;
	uint32_t type;
	uint32_t src_node;
	uint32_t src_port;
	uint32_t confirm_rx;
	uint32_t size;
	uint32_t dst_node;
	uint32_t dst_port;
};

struct cell_qrtr_ctrl {
	uint32_t cmd;
	uint32_t service;
	uint32_t instance;
	uint32_t node;
	uint32_t port;
};

/* ---- QMI protocol constants ---- */
#define QMI_HDR_LEN             7u
#define QMI_TLV_HDR_LEN         3u
#define QMI_TLV_RESULT          0x02u

#define QMI_TYPE_REQUEST        0x00u
#define QMI_TYPE_RESPONSE       0x02u
#define QMI_TYPE_INDICATION     0x04u

#define QMI_RESULT_SUCCESS      0x0000u
#define QMI_RESULT_FAILURE      0x0001u

#define QMI_ERR_NONE            0x0000u
#define QMI_ERR_MALFORMED_MSG   0x0001u
#define QMI_ERR_NO_MEMORY       0x0002u
#define QMI_ERR_INTERNAL        0x0003u
#define QMI_ERR_INVALID_ARG     0x0030u
#define QMI_ERR_ACCESS_DENIED   0x0033u
#define QMI_ERR_MISSING_ARG     0x0011u
#define QMI_ERR_OP_MODE_UNSUP   0x001au
#define QMI_ERR_NOT_SUPPORTED   0x005eu

/* Standard QMI service IDs */
#define QMI_SVC_WDS             0x01u
#define QMI_SVC_DMS             0x02u
#define QMI_SVC_NAS             0x03u
#define QMI_SVC_WMS             0x05u
#define QMI_SVC_UIM             0x0bu
#define QMI_SVC_RMTFS           0x0eu
#define QMI_SVC_LOC             0x10u
#define QMI_SVC_IMSD            0x12u
#define QMI_SVC_WDA             0x1au
#define QMI_SVC_SERVREG_LOC     0x42u

struct cell_qmi_hdr {
	uint8_t  type;
	uint16_t txn_id;
	uint16_t msg_id;
	uint16_t msg_len;
};

struct cell_qmi_tlv {
	uint8_t        tag;
	uint16_t       len;
	const uint8_t *val;
};

struct cell_qmi_reader {
	const uint8_t *buf;
	uint32_t       len;
	uint32_t       pos;
};

struct cell_qmi_writer {
	uint8_t *buf;
	uint32_t cap;
	uint32_t pos;
	bool     failed;
};

/* Pure-integer byte helpers (zero libc / zero SIMD / zero dc zva) */
void cell_memcpy(void *dst, const void *src, size_t n);
void cell_memset(void *dst, uint8_t val, size_t n);
int  cell_memcmp(const void *a, const void *b, size_t n);
size_t cell_strnlen(const char *s, size_t max_len);

/* Overflow-safe little-endian and big-endian scalar helpers */
static inline uint16_t cell_rd_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t cell_rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static inline uint64_t cell_rd_le64(const uint8_t *p)
{
	return (uint64_t)cell_rd_le32(p) |
	       ((uint64_t)cell_rd_le32(p + 4) << 32);
}

static inline void cell_wr_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void cell_wr_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void cell_wr_le64(uint8_t *p, uint64_t v)
{
	cell_wr_le32(p, (uint32_t)(v & 0xffffffffu));
	cell_wr_le32(p + 4, (uint32_t)(v >> 32));
}

static inline uint16_t cell_rd_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void cell_wr_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xffu);
	p[1] = (uint8_t)(v & 0xffu);
}

/* QRTR v1/v2 framing */
int cell_qrtr_encode_v1(const struct cell_qrtr_hdr *h, const uint8_t *payload,
			uint8_t *out, uint32_t cap, uint32_t *out_len);
int cell_qrtr_decode(const uint8_t *in, uint32_t len, struct cell_qrtr_hdr *h,
		     uint32_t *payload_off);
int cell_qrtr_encode_ctrl(const struct cell_qrtr_ctrl *c, uint8_t out[QRTR_CTRL_PKT_LEN]);
int cell_qrtr_decode_ctrl(const uint8_t *in, uint32_t len, struct cell_qrtr_ctrl *c);

/* QMI header + TLV reader/writer */
int cell_qmi_decode_hdr(const uint8_t *in, uint32_t len, struct cell_qmi_hdr *h,
			struct cell_qmi_reader *rd);
int cell_qmi_tlv_next(struct cell_qmi_reader *rd, struct cell_qmi_tlv *tlv);
int cell_qmi_find_tlv(const uint8_t *msg, uint32_t msg_len, uint8_t tag,
		      struct cell_qmi_tlv *tlv);
int cell_qmi_parse_result(const uint8_t *msg, uint32_t msg_len,
			  uint16_t *result, uint16_t *error);

void cell_qmi_writer_init(struct cell_qmi_writer *w, uint8_t *buf, uint32_t cap,
			  uint8_t type, uint16_t txn_id, uint16_t msg_id);
int  cell_qmi_writer_tlv(struct cell_qmi_writer *w, uint8_t tag,
			 const void *val, uint16_t len);
int  cell_qmi_writer_u8(struct cell_qmi_writer *w, uint8_t tag, uint8_t v);
int  cell_qmi_writer_u16(struct cell_qmi_writer *w, uint8_t tag, uint16_t v);
int  cell_qmi_writer_u32(struct cell_qmi_writer *w, uint8_t tag, uint32_t v);
int  cell_qmi_writer_u64(struct cell_qmi_writer *w, uint8_t tag, uint64_t v);
int  cell_qmi_writer_result(struct cell_qmi_writer *w, uint16_t result, uint16_t error);
int  cell_qmi_writer_finish(struct cell_qmi_writer *w, uint32_t *out_len);

/* Swapped-nibble BCD decoder (EF-ICCID / EF-IMSI) */
int cell_bcd_decode_swapped(const uint8_t *in, uint32_t in_len, char *out,
			    uint32_t out_cap, uint32_t *out_len);

#endif /* VENICE_QRTR_QMI_CODEC_H */
