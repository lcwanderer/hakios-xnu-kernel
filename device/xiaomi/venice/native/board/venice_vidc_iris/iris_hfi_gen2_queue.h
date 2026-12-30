// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * iris_hfi_gen2_queue.h — Lock-friendly HFI Gen2 Shared-Memory Ring Queues,
 * Safe Packet Builder, and Strict Firmware Packet Validator/Deserializer.
 *
 * Pure freestanding C11 (zero float/SIMD, zero libc heap, zero UB).
 */
#ifndef HAKIOS_IRIS_HFI_GEN2_QUEUE_H
#define HAKIOS_IRIS_HFI_GEN2_QUEUE_H

#include "iris_hfi_gen2_proto.h"
#include "iris_hw_pebble.h"
#include <stdbool.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * 1. Atomic / Barrier Helpers (works on both XNU arm64e and host clang)
 * ------------------------------------------------------------------------- */
static inline uint32_t
iris_ld_acq_u32(const uint32_t *p)
{
	return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline void
iris_st_rel_u32(uint32_t *p, uint32_t v)
{
	__atomic_store_n(p, v, __ATOMIC_RELEASE);
}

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

static inline int
iris_pkt_builder_add_buffer(struct iris_hfi_pkt_builder *b,
                            uint32_t flags,
                            uint32_t port,
                            const struct iris_hfi_buffer *buf_desc)
{
	if (!buf_desc)
		return -IRIS_ERR_INVAL;
	return iris_pkt_builder_add(b, HFI_CMD_BUFFER, flags, HFI_PAYLOAD_STRUCTURE,
	                            port, buf_desc, (uint32_t)sizeof(*buf_desc));
}

/* -------------------------------------------------------------------------
 * 3. Strict Packet Validator & Sub-Packet Cursor (zero-trust FW parsing)
 * ------------------------------------------------------------------------- */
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

/* -------------------------------------------------------------------------
 * 4. Shared-Memory HFI Gen2 3-Queue Ring Table
 * ------------------------------------------------------------------------- */
struct iris_hfi_queue_desc {
	struct iris_hfi_queue_header *hdr;
	uint32_t                     *ring_words;
	uint32_t                      q_dwords;
	uint32_t                      iova;
};

struct iris_hfi_queues {
	struct iris_hfi_queue_table_header *tbl_hdr;
	struct iris_hfi_queue_desc          q[IRIS_IFACEQ_NUM_Q];
	uint32_t                            table_iova;
	uint64_t                            doorbell_kicks;
	uint64_t                            tx_packets;
	uint64_t                            rx_packets;
	uint64_t                            dbg_packets;
	uint64_t                            malformed_rx;
	void                              (*doorbell_cb)(void *ctx);
	void                               *doorbell_ctx;
};

static inline int
iris_hfi_queues_init(struct iris_hfi_queues *qs,
                     struct iris_hfi_queue_table_header *tbl_hdr,
                     struct iris_hfi_queue_header *q_hdrs,
                     uint32_t table_iova,
                     uint32_t *cmd_ring, uint32_t cmd_bytes, uint32_t cmd_iova,
                     uint32_t *msg_ring, uint32_t msg_bytes, uint32_t msg_iova,
                     uint32_t *dbg_ring, uint32_t dbg_bytes, uint32_t dbg_iova,
                     void (*doorbell_cb)(void *ctx),
                     void *doorbell_ctx)
{
	if (!qs || !tbl_hdr || !q_hdrs || !cmd_ring || !msg_ring || !dbg_ring)
		return -IRIS_ERR_INVAL;
	if (cmd_bytes < 64u || msg_bytes < 64u || dbg_bytes < 64u)
		return -IRIS_ERR_INVAL;
	if ((cmd_bytes & 3u) || (msg_bytes & 3u) || (dbg_bytes & 3u))
		return -IRIS_ERR_INVAL;

	memset(qs, 0, sizeof(*qs));
	memset(tbl_hdr, 0, sizeof(*tbl_hdr));
	memset(q_hdrs, 0, IRIS_IFACEQ_NUM_Q * sizeof(*q_hdrs));
	memset(cmd_ring, 0, cmd_bytes);
	memset(msg_ring, 0, msg_bytes);
	memset(dbg_ring, 0, dbg_bytes);

	tbl_hdr->version = IRIS_IFACEQ_TABLE_VERSION;
	tbl_hdr->size = (uint32_t)sizeof(*tbl_hdr) + IRIS_IFACEQ_NUM_Q * (uint32_t)sizeof(*q_hdrs);
	tbl_hdr->qhdr0_offset = (uint32_t)sizeof(*tbl_hdr);
	tbl_hdr->qhdr_size = (uint32_t)sizeof(*q_hdrs);
	tbl_hdr->num_q = IRIS_IFACEQ_NUM_Q;
	tbl_hdr->num_active_q = IRIS_IFACEQ_NUM_Q;

	struct {
		uint32_t *ring;
		uint32_t  bytes;
		uint32_t  iova;
		uint32_t  type;
		uint32_t  rx_wm;
		uint32_t  tx_wm;
	} spec[IRIS_IFACEQ_NUM_Q] = {
		{ cmd_ring, cmd_bytes, cmd_iova, IRIS_QHDR_TYPE_CMD, 1u, 1u },
		{ msg_ring, msg_bytes, msg_iova, IRIS_QHDR_TYPE_MSG, 1u, 1u },
		{ dbg_ring, dbg_bytes, dbg_iova, IRIS_QHDR_TYPE_DBG, 1u, 1u },
	};

	for (uint32_t i = 0; i < IRIS_IFACEQ_NUM_Q; i++) {
		q_hdrs[i].status = IRIS_QHDR_STATUS_ENABLED;
		q_hdrs[i].start_addr = spec[i].iova;
		/* Verified in msm_video.ko venus_hfi_queue_init (0x67194..0x671dc):
		 *   type   = 0x01010000 | q_id
		 *   q_size = bytes / 4 (32-bit DWORDS, NOT bytes!)
		 *   rx_req = 1 on CMD/MSG so firmware asserts A2H IRQ; 0 on DBG. */
		q_hdrs[i].type = IRIS_QHDR_TX_RX_TYPE_MASK | spec[i].type;
		q_hdrs[i].q_size = spec[i].bytes / 4u;
		q_hdrs[i].pkt_size = 0u; /* Variable-length Gen2 packets */
		q_hdrs[i].rx_wm = spec[i].rx_wm;
		q_hdrs[i].tx_wm = spec[i].tx_wm;
		q_hdrs[i].rx_req = (i != IRIS_IFACEQ_DBG_IDX) ? 1u : 0u;
		q_hdrs[i].tx_req = 0u;
		q_hdrs[i].read_idx = 0u;
		q_hdrs[i].write_idx = 0u;

		qs->q[i].hdr = &q_hdrs[i];
		qs->q[i].ring_words = spec[i].ring;
		qs->q[i].q_dwords = spec[i].bytes / 4u;
		qs->q[i].iova = spec[i].iova;
	}

	qs->tbl_hdr = tbl_hdr;
	qs->table_iova = table_iova;
	qs->doorbell_cb = doorbell_cb;
	qs->doorbell_ctx = doorbell_ctx;
	return IRIS_OK;
}

static inline uint32_t
iris_q_used_dwords(uint32_t ridx, uint32_t widx, uint32_t cap)
{
	if (widx >= ridx)
		return widx - ridx;
	return cap - (ridx - widx);
}

static inline uint32_t
iris_q_free_dwords(uint32_t ridx, uint32_t widx, uint32_t cap)
{
	/* Leave 1 sentinel dword unused to distinguish full from empty. */
	uint32_t used = iris_q_used_dwords(ridx, widx, cap);
	return (cap > used + 1u) ? (cap - used - 1u) : 0u;
}

/* Write a complete dword-aligned packet into a ring with two-slice wraparound. */
static inline int
iris_hfi_q_write(struct iris_hfi_queues *qs,
                 uint32_t q_idx,
                 const void *pkt_data,
                 uint32_t pkt_bytes,
                 bool ring_doorbell)
{
	if (!qs || q_idx >= IRIS_IFACEQ_NUM_Q || !pkt_data)
		return -IRIS_ERR_INVAL;
	if (pkt_bytes < sizeof(struct iris_hfi_header) || (pkt_bytes & 3u) != 0u)
		return -IRIS_ERR_INVAL;
	if (pkt_bytes > IRIS_HFI_MAX_PKT_BYTES)
		return -IRIS_ERR_OVERFLOW;

	struct iris_hfi_queue_desc *qd = &qs->q[q_idx];
	if (!qd->hdr || !qd->ring_words || qd->q_dwords < 16u)
		return -IRIS_ERR_BAD_STATE;

	uint32_t ridx = iris_ld_acq_u32(&qd->hdr->read_idx);
	uint32_t widx = qd->hdr->write_idx;
	if (ridx >= qd->q_dwords || widx >= qd->q_dwords)
		return -IRIS_ERR_MALFORMED;

	uint32_t pkt_words = pkt_bytes / 4u;
	if (pkt_words > iris_q_free_dwords(ridx, widx, qd->q_dwords))
		return -IRIS_ERR_QUEUE_FULL;

	/* Two-slice wrap-safe copy into ring_words */
	uint32_t first_words = qd->q_dwords - widx;
	if (first_words >= pkt_words) {
		memcpy(&qd->ring_words[widx], pkt_data, pkt_bytes);
	} else {
		uint32_t first_bytes = first_words * 4u;
		memcpy(&qd->ring_words[widx], pkt_data, first_bytes);
		memcpy(&qd->ring_words[0], (const uint8_t *)pkt_data + first_bytes, pkt_bytes - first_bytes);
	}

	uint32_t new_widx = widx + pkt_words;
	if (new_widx >= qd->q_dwords)
		new_widx -= qd->q_dwords;

	iris_st_rel_u32(&qd->hdr->write_idx, new_widx);

	if (q_idx == IRIS_IFACEQ_CMD_IDX) {
		qs->tx_packets += 1u;
		if (ring_doorbell && qs->doorbell_cb) {
			qs->doorbell_kicks += 1u;
			qs->doorbell_cb(qs->doorbell_ctx);
		}
	}
	return IRIS_OK;
}

/* Peek first dword across ring wrap, copy full packet safely, validate before advancing read_idx. */
static inline int
iris_hfi_q_read(struct iris_hfi_queues *qs,
                uint32_t q_idx,
                void *out_buf,
                uint32_t out_cap_bytes,
                uint32_t *out_bytes)
{
	if (!qs || q_idx >= IRIS_IFACEQ_NUM_Q || !out_buf || !out_bytes)
		return -IRIS_ERR_INVAL;
	uint32_t min_hdr_bytes = (q_idx == IRIS_IFACEQ_DBG_IDX)
		? (uint32_t)sizeof(struct iris_hfi_debug_header)
		: (uint32_t)sizeof(struct iris_hfi_header);
	if (out_cap_bytes < min_hdr_bytes)
		return -IRIS_ERR_INVAL;

	struct iris_hfi_queue_desc *qd = &qs->q[q_idx];
	if (!qd->hdr || !qd->ring_words || qd->q_dwords < 16u)
		return -IRIS_ERR_BAD_STATE;

	uint32_t ridx = qd->hdr->read_idx;
	uint32_t widx = iris_ld_acq_u32(&qd->hdr->write_idx);
	if (ridx >= qd->q_dwords || widx >= qd->q_dwords) {
		qs->malformed_rx += 1u;
		return -IRIS_ERR_MALFORMED;
	}
	if (ridx == widx)
		return -IRIS_ERR_QUEUE_EMPTY;

	uint32_t used_words = iris_q_used_dwords(ridx, widx, qd->q_dwords);
	uint32_t pkt_bytes = qd->ring_words[ridx];
	if (pkt_bytes < min_hdr_bytes ||
	    (pkt_bytes & 3u) != 0u ||
	    pkt_bytes > IRIS_HFI_MAX_PKT_BYTES ||
	    pkt_bytes > out_cap_bytes) {
		qs->malformed_rx += 1u;
		return -IRIS_ERR_MALFORMED;
	}

	uint32_t pkt_words = pkt_bytes / 4u;
	if (pkt_words > used_words) {
		qs->malformed_rx += 1u;
		return -IRIS_ERR_MALFORMED;
	}

	/* Two-slice wrap-safe read */
	uint32_t first_words = qd->q_dwords - ridx;
	if (first_words >= pkt_words) {
		memcpy(out_buf, &qd->ring_words[ridx], pkt_bytes);
	} else {
		uint32_t first_bytes = first_words * 4u;
		memcpy(out_buf, &qd->ring_words[ridx], first_bytes);
		memcpy((uint8_t *)out_buf + first_bytes, &qd->ring_words[0], pkt_bytes - first_bytes);
	}

	/* Validate entire packet structure BEFORE advancing read_idx (for MSG queue). */
	if (q_idx == IRIS_IFACEQ_MSG_IDX) {
		struct iris_hfi_pkt_view view;
		if (iris_pkt_validate_and_open(&view, out_buf, pkt_bytes) != IRIS_OK) {
			qs->malformed_rx += 1u;
			return -IRIS_ERR_MALFORMED;
		}
		qs->rx_packets += 1u;
	} else if (q_idx == IRIS_IFACEQ_DBG_IDX) {
		qs->dbg_packets += 1u;
	}

	uint32_t new_ridx = ridx + pkt_words;
	if (new_ridx >= qd->q_dwords)
		new_ridx -= qd->q_dwords;
	iris_st_rel_u32(&qd->hdr->read_idx, new_ridx);

	*out_bytes = pkt_bytes;
	return IRIS_OK;
}

/* Drain up to max_pkts from DBG queue (16-byte hfi_debug_header, up to 4096-byte payload)
 * using a 512-byte stack window (zero __chkstk_darwin) without wedging on >512B debug packets. */
static inline uint32_t
iris_hfi_q_drain_dbg(struct iris_hfi_queues *qs,
                     void (*on_dbg)(void *ctx, const uint8_t *pkt, uint32_t bytes),
                     void *ctx,
                     uint32_t max_pkts)
{
	if (!qs)
		return 0u;
	struct iris_hfi_queue_desc *qd = &qs->q[IRIS_IFACEQ_DBG_IDX];
	if (!qd->hdr || !qd->ring_words || qd->q_dwords < 16u)
		return 0u;

	uint8_t scratch[512];
	uint32_t drained = 0u;
	while (drained < max_pkts) {
		uint32_t ridx = qd->hdr->read_idx;
		uint32_t widx = iris_ld_acq_u32(&qd->hdr->write_idx);
		if (ridx >= qd->q_dwords || widx >= qd->q_dwords) {
			qs->malformed_rx += 1u;
			break;
		}
		if (ridx == widx)
			break;

		uint32_t used_words = iris_q_used_dwords(ridx, widx, qd->q_dwords);
		uint32_t pkt_bytes = qd->ring_words[ridx];
		uint32_t pkt_words = pkt_bytes / 4u;
		if (pkt_bytes < sizeof(struct iris_hfi_debug_header) ||
		    (pkt_bytes & 3u) != 0u ||
		    pkt_bytes > IRIS_HFI_MAX_PKT_BYTES ||
		    pkt_words > used_words) {
			qs->malformed_rx += 1u;
			/* Reset corrupted DBG ring to empty so debug logging cannot wedge VPU */
			iris_st_rel_u32(&qd->hdr->read_idx, widx);
			break;
		}

		uint32_t copy_bytes = (pkt_bytes <= sizeof(scratch)) ? pkt_bytes : (uint32_t)sizeof(scratch);
		if (on_dbg) {
			uint32_t first_bytes = (qd->q_dwords - ridx) * 4u;
			if (first_bytes >= copy_bytes) {
				memcpy(scratch, &qd->ring_words[ridx], copy_bytes);
			} else {
				memcpy(scratch, &qd->ring_words[ridx], first_bytes);
				memcpy(scratch + first_bytes, &qd->ring_words[0], copy_bytes - first_bytes);
			}
		}

		uint32_t new_ridx = ridx + pkt_words;
		if (new_ridx >= qd->q_dwords)
			new_ridx -= qd->q_dwords;
		iris_st_rel_u32(&qd->hdr->read_idx, new_ridx);
		qs->dbg_packets += 1u;

		if (on_dbg)
			on_dbg(ctx, scratch, copy_bytes);
		drained += 1u;
	}
	return drained;
}

static inline void
iris_hfi_queues_reset_indices(struct iris_hfi_queues *qs)
{
	if (!qs)
		return;
	for (uint32_t i = 0; i < IRIS_IFACEQ_NUM_Q; i++) {
		if (qs->q[i].hdr) {
			iris_st_rel_u32(&qs->q[i].hdr->read_idx, 0u);
			iris_st_rel_u32(&qs->q[i].hdr->write_idx, 0u);
		}
	}
}

#endif /* HAKIOS_IRIS_HFI_GEN2_QUEUE_H */
