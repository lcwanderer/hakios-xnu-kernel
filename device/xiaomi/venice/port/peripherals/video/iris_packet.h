// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_VIDEO_IRIS_PACKET_H
#define VENICE_VIDEO_IRIS_PACKET_H

/* Extracted from iris_hfi_gen2_queue.h, iris_hfi_gen2_proto.h and
 * iris_hw_pebble.h. Packet builder and cursor for a local byte buffer. */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#define IRIS_OK                         0
#define IRIS_ERR_INVAL                  1

#define IRIS_ERR_MALFORMED              6

#define IRIS_ERR_OVERFLOW               12

/* 5 x u32 = 20 bytes */
struct iris_hfi_header {
	uint32_t size;             /* Total packet bytes (header + all sub-packets) */
	uint32_t session_id;       /* 0 = system, >0 = session instance */
	uint32_t header_id;        /* Monotonic sequence ID */
	uint32_t reserved;
	uint32_t num_packets;      /* Count of embedded iris_hfi_packet entries */
};

/* 6 x u32 = 24 bytes */
struct iris_hfi_packet {
	uint32_t size;             /* Total sub-packet bytes (24 + payload bytes) */
	uint32_t type;             /* HFI_CMD_* / HFI_PROP_* / HFI_SYS_* / HFI_SESSION_* */
	uint32_t flags;            /* HFI_HOST_FLAGS_* or HFI_FW_FLAGS_* */
	uint32_t payload_info;     /* HFI_PAYLOAD_* */
	uint32_t port;             /* HFI_PORT_NONE / BITSTREAM / RAW */
	uint32_t packet_id;        /* Unique sub-packet sequence ID */
};

_Static_assert(sizeof(struct iris_hfi_header) == 20u, "hfi gen2 header size");
_Static_assert(sizeof(struct iris_hfi_packet) == 24u, "hfi gen2 packet size");

#define HFI_PAYLOAD_NONE                0u
#define HFI_PAYLOAD_U32                 1u
#define HFI_PAYLOAD_S32                 2u
#define HFI_PAYLOAD_U64                 3u
#define IRIS_HFI_MAX_PKT_BYTES          4096u
#define IRIS_HFI_MAX_SUBPKTS            32u
static inline uint32_t
iris_align_up_u32(uint32_t val, uint32_t align)
{
	if (!align)
		return val;
	uint32_t rem = val % align;
	if (!rem)
		return val;
	if (val > UINT32_MAX - (align - rem))
		return 0; /* Overflow sentinel */
	return val + (align - rem);
}

/* -------------------------------------------------------------------------
 * 2. Safe Packet Builder (Header + Variable-Length Sub-Packets)
 * ------------------------------------------------------------------------- */
struct iris_hfi_pkt_builder {
	uint8_t  *buf;
	uint32_t  cap_bytes;
	uint32_t  used_bytes;
	uint32_t  next_pkt_id;
};

static inline int
iris_pkt_builder_init(struct iris_hfi_pkt_builder *b,
                      void *buf,
                      uint32_t cap_bytes,
                      uint32_t session_id,
                      uint32_t header_id)
{
	if (!b || !buf || cap_bytes < sizeof(struct iris_hfi_header))
		return -IRIS_ERR_INVAL;
	if (((uintptr_t)buf & 3u) != 0u)
		return -IRIS_ERR_INVAL;

	b->buf = (uint8_t *)buf;
	b->cap_bytes = cap_bytes & ~3u;
	b->used_bytes = sizeof(struct iris_hfi_header);
	b->next_pkt_id = 1u;

	struct iris_hfi_header hdr;
	hdr.size = sizeof(hdr);
	hdr.session_id = session_id;
	hdr.header_id = header_id;
	hdr.reserved = 0u;
	hdr.num_packets = 0u;
	memcpy(b->buf, &hdr, sizeof(hdr));
	return IRIS_OK;
}

static inline int
iris_pkt_builder_add(struct iris_hfi_pkt_builder *b,
                     uint32_t type,
                     uint32_t flags,
                     uint32_t payload_info,
                     uint32_t port,
                     const void *payload,
                     uint32_t payload_bytes)
{
	if (!b || !b->buf || b->used_bytes < sizeof(struct iris_hfi_header))
		return -IRIS_ERR_INVAL;
	if (payload_bytes > 0u && !payload)
		return -IRIS_ERR_INVAL;

	uint32_t aligned_payload = iris_align_up_u32(payload_bytes, 4u);
	if (payload_bytes > 0u && aligned_payload == 0u)
		return -IRIS_ERR_OVERFLOW;
	if (aligned_payload > UINT32_MAX - (uint32_t)sizeof(struct iris_hfi_packet))
		return -IRIS_ERR_OVERFLOW;

	uint32_t sub_size = (uint32_t)sizeof(struct iris_hfi_packet) + aligned_payload;
	if (sub_size > b->cap_bytes - b->used_bytes)
		return -IRIS_ERR_OVERFLOW;
	if (b->used_bytes + sub_size > IRIS_HFI_MAX_PKT_BYTES)
		return -IRIS_ERR_OVERFLOW;

	struct iris_hfi_header hdr;
	memcpy(&hdr, b->buf, sizeof(hdr));
	if (hdr.num_packets >= IRIS_HFI_MAX_SUBPKTS)
		return -IRIS_ERR_OVERFLOW;

	struct iris_hfi_packet pkt;
	pkt.size = sub_size;
	pkt.type = type;
	pkt.flags = flags;
	pkt.payload_info = payload_info;
	pkt.port = port;
	pkt.packet_id = b->next_pkt_id++;

	uint8_t *dst = b->buf + b->used_bytes;
	memcpy(dst, &pkt, sizeof(pkt));
	if (payload_bytes > 0u) {
		memcpy(dst + sizeof(pkt), payload, payload_bytes);
		if (aligned_payload > payload_bytes)
			memset(dst + sizeof(pkt) + payload_bytes, 0, aligned_payload - payload_bytes);
	}

	b->used_bytes += sub_size;
	hdr.size = b->used_bytes;
	hdr.num_packets += 1u;
	memcpy(b->buf, &hdr, sizeof(hdr));
	return IRIS_OK;
}

static inline int
iris_pkt_builder_add_u32(struct iris_hfi_pkt_builder *b,
                         uint32_t type,
                         uint32_t flags,
                         uint32_t port,
                         uint32_t val)
{
	return iris_pkt_builder_add(b, type, flags, HFI_PAYLOAD_U32, port, &val, sizeof(val));
}

static inline int
iris_pkt_builder_add_u64(struct iris_hfi_pkt_builder *b,
                         uint32_t type,
                         uint32_t flags,
                         uint32_t port,
                         uint64_t val)
{
	return iris_pkt_builder_add(b, type, flags, HFI_PAYLOAD_U64, port, &val, sizeof(val));
}

static inline int
iris_pkt_builder_add_none(struct iris_hfi_pkt_builder *b,
                          uint32_t type,
                          uint32_t flags,
                          uint32_t port)
{
	return iris_pkt_builder_add(b, type, flags, HFI_PAYLOAD_NONE, port, NULL, 0u);
}


struct iris_hfi_pkt_view {
	const uint8_t          *base;
	struct iris_hfi_header  hdr;
	uint32_t                offset;
	uint32_t                subpkt_idx;
};

static inline int
iris_pkt_validate_and_open(struct iris_hfi_pkt_view *v,
                           const void *data,
                           uint32_t avail_bytes)
{
	if (!v || !data || avail_bytes < sizeof(struct iris_hfi_header))
		return -IRIS_ERR_MALFORMED;

	struct iris_hfi_header hdr;
	memcpy(&hdr, data, sizeof(hdr));

	if (hdr.size < sizeof(struct iris_hfi_header))
		return -IRIS_ERR_MALFORMED;
	if ((hdr.size & 3u) != 0u)
		return -IRIS_ERR_MALFORMED;
	if (hdr.size > avail_bytes || hdr.size > IRIS_HFI_MAX_PKT_BYTES)
		return -IRIS_ERR_MALFORMED;
	if (hdr.num_packets == 0u || hdr.num_packets > IRIS_HFI_MAX_SUBPKTS)
		return -IRIS_ERR_MALFORMED;

	/* Pre-walk EVERY sub-packet so callers never see a half-valid frame. */
	const uint8_t *bytes = (const uint8_t *)data;
	uint32_t off = (uint32_t)sizeof(struct iris_hfi_header);
	for (uint32_t i = 0; i < hdr.num_packets; i++) {
		if (hdr.size - off < sizeof(struct iris_hfi_packet))
			return -IRIS_ERR_MALFORMED;
		struct iris_hfi_packet pkt;
		memcpy(&pkt, bytes + off, sizeof(pkt));
		if (pkt.size < sizeof(struct iris_hfi_packet))
			return -IRIS_ERR_MALFORMED;
		if ((pkt.size & 3u) != 0u)
			return -IRIS_ERR_MALFORMED;
		if (pkt.size > hdr.size - off)
			return -IRIS_ERR_MALFORMED;
		off += pkt.size;
	}
	if (off != hdr.size)
		return -IRIS_ERR_MALFORMED;

	v->base = bytes;
	v->hdr = hdr;
	v->offset = (uint32_t)sizeof(struct iris_hfi_header);
	v->subpkt_idx = 0u;
	return IRIS_OK;
}

static inline bool
iris_pkt_next(struct iris_hfi_pkt_view *v,
              struct iris_hfi_packet *out_pkt,
              const uint8_t **out_payload,
              uint32_t *out_payload_bytes)
{
	if (!v || !out_pkt || !out_payload || !out_payload_bytes)
		return false;
	if (v->subpkt_idx >= v->hdr.num_packets)
		return false;
	if (v->hdr.size - v->offset < sizeof(struct iris_hfi_packet))
		return false;

	struct iris_hfi_packet pkt;
	memcpy(&pkt, v->base + v->offset, sizeof(pkt));
	if (pkt.size < sizeof(struct iris_hfi_packet) || pkt.size > v->hdr.size - v->offset)
		return false;

	*out_pkt = pkt;
	*out_payload = v->base + v->offset + sizeof(struct iris_hfi_packet);
	*out_payload_bytes = pkt.size - (uint32_t)sizeof(struct iris_hfi_packet);
	v->offset += pkt.size;
	v->subpkt_idx += 1u;
	return true;
}

#endif
