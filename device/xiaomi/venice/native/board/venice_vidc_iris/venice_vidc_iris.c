// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * venice_vidc_iris.c — Mainline qcom-iris HFI Gen2 Video Codec Core & Session
 * State Machine for HakiOS (SM8950 / "pebble" / Xiaomi 18 M261DB).
 *
 * Strictly freestanding C11 kernel object:
 *   - zero floating-point / SIMD
 *   - zero dc zva
 *   - zero dynamic allocation
 *   - zero deprecated qcom-venus HFI Gen1 code
 */
#include "iris_session_sm.h"

static uint64_t
iris_now(const struct iris_core *c)
{
	if (c && c->ops.now_us)
		return c->ops.now_us(c->ops.ctx);
	return 0u;
}

static void
iris_log(const struct iris_core *c, const char *line)
{
	if (c && c->ops.log_line && line)
		c->ops.log_line(c->ops.ctx, line);
}

static void
iris_mark_cmd(struct iris_core *c, bool expects_rsp)
{
	c->last_cmd_us = iris_now(c);
	c->awaiting_rsp = expects_rsp;
}

static uint32_t
iris_next_hdr_id(struct iris_core *c)
{
	uint32_t id = c->next_header_id++;
	if (id == 0u)
		id = c->next_header_id++;
	return id;
}

static int
iris_send_tx(struct iris_core *c, const uint8_t *pkt, uint32_t bytes, bool expects_rsp)
{
	int rc = iris_hfi_q_write(&c->queues, IRIS_IFACEQ_CMD_IDX, pkt, bytes, true);
	if (rc == IRIS_OK && expects_rsp)
		iris_mark_cmd(c, true);
	return rc;
}

static void
iris_clear_buf_slots(struct iris_core *c)
{
	memset(c->bs_slots, 0, sizeof(c->bs_slots));
	memset(c->raw_slots, 0, sizeof(c->raw_slots));
	c->bs_inflight = 0u;
	c->raw_inflight = 0u;
	memset(c->out_ring, 0, sizeof(c->out_ring));
	c->out_head = 0u;
	c->out_tail = 0u;
	c->out_count = 0u;
}

static void
iris_push_completed(struct iris_core *c, const struct iris_completed_frame *f)
{
	if (c->out_count >= IRIS_MAX_COMPLETED_FRAMES) {
		/* Drop oldest only if consumer stalls; keep indices bounded */
		c->out_head = (c->out_head + 1u) % IRIS_MAX_COMPLETED_FRAMES;
		c->out_count -= 1u;
	}
	c->out_ring[c->out_tail] = *f;
	c->out_tail = (c->out_tail + 1u) % IRIS_MAX_COMPLETED_FRAMES;
	c->out_count += 1u;
}

const char *
iris_state_name(enum iris_state st)
{
	switch (st) {
	case IRIS_ST_RESET:         return "RESET";
	case IRIS_ST_INIT:          return "INIT";
	case IRIS_ST_SYS_INIT:      return "SYS_INIT";
	case IRIS_ST_SESSION_OPEN:  return "SESSION_OPEN";
	case IRIS_ST_LOAD_FW:       return "LOAD_FW";
	case IRIS_ST_STREAM_CONFIG: return "STREAM_CONFIG";
	case IRIS_ST_STREAMING:     return "STREAMING";
	case IRIS_ST_DRAIN:         return "DRAIN";
	case IRIS_ST_FLUSH:         return "FLUSH";
	case IRIS_ST_CLOSE:         return "CLOSE";
	case IRIS_ST_QUIESCE:       return "QUIESCE";
	case IRIS_ST_ERROR:         return "ERROR";
	default:                    return "UNKNOWN";
	}
}

int
iris_core_init(struct iris_core *c,
               const struct iris_ops *ops,
               struct iris_hfi_queue_table_header *tbl_hdr,
               struct iris_hfi_queue_header *q_hdrs,
               uint32_t table_iova,
               uint32_t *cmd_ring, uint32_t cmd_bytes, uint32_t cmd_iova,
               uint32_t *msg_ring, uint32_t msg_bytes, uint32_t msg_iova,
               uint32_t *dbg_ring, uint32_t dbg_bytes, uint32_t dbg_iova,
               void (*doorbell_cb)(void *ctx),
               void *doorbell_ctx)
{
	if (!c)
		return -IRIS_ERR_INVAL;

	memset(c, 0, sizeof(*c));
	c->state = IRIS_ST_RESET;
	c->next_header_id = 1u;
	c->timeout_us = IRIS_DEFAULT_TIMEOUT_US;
	if (ops)
		c->ops = *ops;

	int rc = iris_hfi_queues_init(&c->queues,
	                              tbl_hdr, q_hdrs, table_iova,
	                              cmd_ring, cmd_bytes, cmd_iova,
	                              msg_ring, msg_bytes, msg_iova,
	                              dbg_ring, dbg_bytes, dbg_iova,
	                              doorbell_cb, doorbell_ctx);
	if (rc != IRIS_OK)
		return rc;

	if (c->ops.power_ctl)
		c->ops.power_ctl(c->ops.ctx, true);
	c->power_on = true;

	if (c->ops.set_irq_mask)
		c->ops.set_irq_mask(c->ops.ctx, true);
	c->irq_enabled = true;

	c->state = IRIS_ST_INIT;
	iris_log(c, "VENICE-VIDC: state=INIT\n");
	return IRIS_OK;
}

int
iris_sys_init(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_INIT)
		return -IRIS_ERR_BAD_STATE;

	uint8_t pkt[256];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), 0u, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;

	rc = iris_pkt_builder_add_none(&b, HFI_CMD_INIT,
	                               HFI_HOST_FLAGS_INTR_REQUIRED |
	                               HFI_HOST_FLAGS_RESPONSE_REQ |
	                               HFI_HOST_FLAGS_NON_DISCARDABLE,
	                               HFI_PORT_NONE);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_pkt_builder_add_u32(&b, HFI_PROP_IMAGE_VERSION,
	                              HFI_HOST_FLAGS_GET_PROPERTY,
	                              HFI_PORT_NONE, 0u);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, true);
	if (rc != IRIS_OK)
		return rc;

	c->state = IRIS_ST_SYS_INIT;
	iris_log(c, "VENICE-VIDC: state=SYS_INIT\n");
	return IRIS_OK;
}

int
iris_session_open_dec(struct iris_core *c, uint32_t session_id, uint32_t codec)
{
	if (!c || session_id == 0u)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_SYS_INIT && c->state != IRIS_ST_CLOSE)
		return -IRIS_ERR_BAD_STATE;
	if (codec != HFI_CODEC_DECODE_AVC && codec != HFI_CODEC_DECODE_HEVC)
		return -IRIS_ERR_UNSUPPORTED;

	uint8_t pkt[256];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), session_id, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;

	rc = iris_pkt_builder_add_u32(&b, HFI_CMD_OPEN,
	                              HFI_HOST_FLAGS_INTR_REQUIRED |
	                              HFI_HOST_FLAGS_RESPONSE_REQ |
	                              HFI_HOST_FLAGS_NON_DISCARDABLE,
	                              HFI_PORT_NONE, codec);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, true);
	if (rc != IRIS_OK)
		return rc;

	iris_clear_buf_slots(c);
	c->session_id = session_id;
	c->codec = codec;
	c->port_change_pending = false;
	c->resolution_changes = 0u;
	c->frames_decoded = 0u;
	c->state = IRIS_ST_SESSION_OPEN;
	iris_log(c, "VENICE-VIDC: state=SESSION_OPEN\n");
	return IRIS_OK;
}

int
iris_load_fw(struct iris_core *c, const char *fw_name)
{
	if (!c || !fw_name || !fw_name[0])
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_SESSION_OPEN)
		return -IRIS_ERR_BAD_STATE;

	if (c->ops.load_fw_pas) {
		int rc = c->ops.load_fw_pas(c->ops.ctx, fw_name);
		if (rc != IRIS_OK) {
			c->last_err = 0u - (uint32_t)rc;
			return rc;
		}
	}

	c->fw_loaded = true;
	c->state = IRIS_ST_LOAD_FW;
	iris_log(c, "VENICE-VIDC: state=LOAD_FW\n");
	return IRIS_OK;
}

int
iris_stream_configure_dec(struct iris_core *c,
                          uint32_t width,
                          uint32_t height,
                          uint32_t profile,
                          uint32_t level,
                          const struct iris_hfi_color_info *color)
{
	if (!c)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_LOAD_FW && c->state != IRIS_ST_STREAM_CONFIG &&
	    !(c->state == IRIS_ST_STREAMING && c->port_change_pending))
		return -IRIS_ERR_BAD_STATE;
	if (width < IRIS_MIN_WIDTH || width > IRIS_MAX_WIDTH ||
	    height < IRIS_MIN_HEIGHT || height > IRIS_MAX_HEIGHT)
		return -IRIS_ERR_INVAL;

	uint32_t y_stride = 0u;
	uint32_t y_size = 0u;
	uint32_t raw_size = iris_nv12_calc_alloc_size(width, height, &y_stride, &y_size);
	if (!raw_size)
		return -IRIS_ERR_OVERFLOW;

	uint32_t packed_res = (width << 16) | (height & 0xffffu);
	struct iris_hfi_color_info ci;
	if (color) {
		ci = *color;
	} else {
		ci.primaries = 1u;  /* BT.709 */
		ci.transfer = 1u;   /* BT.709 */
		ci.matrix = 1u;     /* BT.709 */
		ci.full_range = 0u; /* video range */
	}

	uint8_t pkt[1024];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), c->session_id, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;

	rc = iris_pkt_builder_add_u32(&b, HFI_PROP_CODEC, HFI_HOST_FLAGS_NONE,
	                              HFI_PORT_BITSTREAM, c->codec);
	if (rc == IRIS_OK)
		rc = iris_pkt_builder_add_u32(&b, HFI_PROP_PROFILE, HFI_HOST_FLAGS_NONE,
		                              HFI_PORT_BITSTREAM, profile);
	if (rc == IRIS_OK)
		rc = iris_pkt_builder_add_u32(&b, HFI_PROP_LEVEL, HFI_HOST_FLAGS_NONE,
		                              HFI_PORT_BITSTREAM, level);
	if (rc == IRIS_OK)
		rc = iris_pkt_builder_add_u32(&b, HFI_PROP_BITSTREAM_RESOLUTION, HFI_HOST_FLAGS_NONE,
		                              HFI_PORT_BITSTREAM, packed_res);
	if (rc == IRIS_OK)
		rc = iris_pkt_builder_add_u32(&b, HFI_PROP_COLOR_FORMAT, HFI_HOST_FLAGS_NONE,
		                              HFI_PORT_RAW, HFI_COLOR_FMT_NV12);
	if (rc == IRIS_OK)
		rc = iris_pkt_builder_add_u32(&b, HFI_PROP_BIT_DEPTH, HFI_HOST_FLAGS_NONE,
		                              HFI_PORT_RAW, HFI_BIT_DEPTH_8);
	if (rc == IRIS_OK) {
		/* Verified in msm_video.ko msm_vdec_set_linear_stride_scanline (0x2b91c..0x2b968):
		 * HFI_PROP_LINEAR_STRIDE_SCANLINE is an 8-byte HFI_PAYLOAD_U64:
		 *   low  32 bits: (y_stride  << 16) | y_scanlines
		 *   high 32 bits: (uv_stride << 16) | uv_scanlines */
		uint32_t y_scan = iris_align_up_u32(height, IRIS_NV12_SCANLINE_ALIGN);
		uint32_t uv_scan = iris_align_up_u32((height + 1u) / 2u, IRIS_NV12_SCANLINE_ALIGN);
		uint64_t y_pack = ((uint64_t)y_stride << 16) | ((uint64_t)y_scan & 0xffffULL);
		uint64_t uv_pack = ((uint64_t)y_stride << 16) | ((uint64_t)uv_scan & 0xffffULL);
		uint64_t stride_scan_u64 = (uv_pack << 32) | y_pack;
		rc = iris_pkt_builder_add_u64(&b, HFI_PROP_LINEAR_STRIDE_SCANLINE, HFI_HOST_FLAGS_NONE,
		                              HFI_PORT_RAW, stride_scan_u64);
	}
	if (rc == IRIS_OK)
		rc = iris_pkt_builder_add(&b, HFI_PROP_SIGNAL_COLOR_INFO, HFI_HOST_FLAGS_NONE,
		                          HFI_PAYLOAD_STRUCTURE, HFI_PORT_BITSTREAM, &ci, sizeof(ci));
	if (rc == IRIS_OK)
		rc = iris_pkt_builder_add_u32(&b, HFI_PROP_BUFFER_COUNT_MIN,
		                              HFI_HOST_FLAGS_GET_PROPERTY | HFI_HOST_FLAGS_RESPONSE_REQ,
		                              HFI_PORT_RAW, 0u);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, true);
	if (rc != IRIS_OK)
		return rc;

	c->profile = profile;
	c->level = level;
	c->stream.width = width;
	c->stream.height = height;
	c->stream.crop_left = 0u;
	c->stream.crop_top = 0u;
	c->stream.crop_width = width;
	c->stream.crop_height = height;
	c->stream.bit_depth = HFI_BIT_DEPTH_8;
	c->stream.color_format = HFI_COLOR_FMT_NV12;
	c->stream.min_raw_count = 4u;
	c->stream.raw_buf_size = raw_size;
	c->stream.min_bitstream_count = 2u;
	c->stream.bitstream_buf_size = (width * height) / 2u;
	if (c->stream.bitstream_buf_size < 65536u)
		c->stream.bitstream_buf_size = 65536u;
	c->stream.color = ci;
	c->port_change_pending = false;

	if (c->state != IRIS_ST_STREAMING)
		c->state = IRIS_ST_STREAM_CONFIG;
	iris_log(c, "VENICE-VIDC: state=STREAM_CONFIG\n");
	return IRIS_OK;
}

int
iris_start_streaming(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_STREAM_CONFIG)
		return -IRIS_ERR_BAD_STATE;

	uint8_t pkt[256];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), c->session_id, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;

	rc = iris_pkt_builder_add_none(&b, HFI_CMD_START,
	                               HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_RESPONSE_REQ,
	                               HFI_PORT_BITSTREAM);
	if (rc == IRIS_OK)
		rc = iris_pkt_builder_add_none(&b, HFI_CMD_START,
		                               HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_RESPONSE_REQ,
		                               HFI_PORT_RAW);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, true);
	if (rc != IRIS_OK)
		return rc;

	c->state = IRIS_ST_STREAMING;
	iris_log(c, "VENICE-VIDC: state=STREAMING\n");
	return IRIS_OK;
}

int
iris_queue_bitstream(struct iris_core *c,
                     uint32_t slot_idx,
                     uint64_t bs_iova,
                     uint32_t buf_size,
                     uint32_t data_size,
                     uint64_t timestamp,
                     uint32_t flags)
{
	if (!c || slot_idx >= IRIS_MAX_BUF_SLOTS)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_STREAMING)
		return -IRIS_ERR_BAD_STATE;
	if (flags & HFI_BUF_HOST_FLAG_SECURE)
		return -IRIS_ERR_SECURE_UNAVAILABLE;
	if (buf_size == 0u || data_size > buf_size)
		return -IRIS_ERR_INVAL;
	if (buf_size > IRIS_CB_NS_BITSTREAM_IOVA_LIMIT ||
	    bs_iova < IRIS_CB_NS_BITSTREAM_IOVA_BASE ||
	    bs_iova > IRIS_CB_NS_BITSTREAM_IOVA_LIMIT - buf_size)
		return -IRIS_ERR_INVAL;
	if (c->bs_slots[slot_idx].in_use)
		return -IRIS_ERR_BUSY;

	struct iris_hfi_buffer desc;
	memset(&desc, 0, sizeof(desc));
	desc.type = HFI_BUFFER_BITSTREAM;
	desc.index = slot_idx;
	desc.base_address = bs_iova;
	desc.addr_offset = 0u;
	desc.buffer_size = buf_size;
	desc.data_offset = 0u;
	desc.data_size = data_size;
	desc.timestamp = timestamp;
	desc.flags = flags;

	uint8_t pkt[256];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), c->session_id, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;
	rc = iris_pkt_builder_add_buffer(&b, HFI_HOST_FLAGS_INTR_REQUIRED, HFI_PORT_BITSTREAM, &desc);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, false);
	if (rc != IRIS_OK)
		return rc;

	c->bs_slots[slot_idx].in_use = true;
	c->bs_slots[slot_idx].type = HFI_BUFFER_BITSTREAM;
	c->bs_slots[slot_idx].slot_idx = slot_idx;
	c->bs_slots[slot_idx].iova = bs_iova;
	c->bs_slots[slot_idx].size = buf_size;
	c->bs_slots[slot_idx].data_size = data_size;
	c->bs_slots[slot_idx].timestamp = timestamp;
	c->bs_slots[slot_idx].flags = flags;
	c->bs_inflight += 1u;
	return IRIS_OK;
}

int
iris_queue_raw_surface(struct iris_core *c,
                       uint32_t slot_idx,
                       const struct iris_nv12_surface_desc *surf)
{
	if (!c || !surf || slot_idx >= IRIS_MAX_BUF_SLOTS)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_STREAMING)
		return -IRIS_ERR_BAD_STATE;
	if (c->raw_slots[slot_idx].in_use)
		return -IRIS_ERR_BUSY;

	int vrc = iris_minisurf_validate_nv12(surf, c->stream.width, c->stream.height);
	if (vrc != IRIS_OK)
		return vrc;

	struct iris_hfi_buffer desc;
	memset(&desc, 0, sizeof(desc));
	desc.type = HFI_BUFFER_RAW;
	desc.index = slot_idx;
	desc.base_address = surf->pxl_iova;
	desc.addr_offset = 0u;
	desc.buffer_size = surf->alloc_size;
	desc.data_offset = 0u;
	desc.data_size = 0u;
	desc.timestamp = 0u;
	desc.flags = 0u;

	uint8_t pkt[256];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), c->session_id, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;
	rc = iris_pkt_builder_add_buffer(&b, HFI_HOST_FLAGS_INTR_REQUIRED, HFI_PORT_RAW, &desc);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, false);
	if (rc != IRIS_OK)
		return rc;

	c->raw_slots[slot_idx].in_use = true;
	c->raw_slots[slot_idx].type = HFI_BUFFER_RAW;
	c->raw_slots[slot_idx].slot_idx = slot_idx;
	c->raw_slots[slot_idx].iova = surf->pxl_iova;
	c->raw_slots[slot_idx].size = surf->alloc_size;
	c->raw_slots[slot_idx].sid = surf->sid;
	c->raw_inflight += 1u;
	return IRIS_OK;
}

int
iris_drain_session(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_STREAMING)
		return -IRIS_ERR_BAD_STATE;

	uint8_t pkt[128];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), c->session_id, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;
	rc = iris_pkt_builder_add_none(&b, HFI_CMD_DRAIN,
	                               HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_RESPONSE_REQ,
	                               HFI_PORT_BITSTREAM);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, true);
	if (rc != IRIS_OK)
		return rc;

	c->state = IRIS_ST_DRAIN;
	iris_log(c, "VENICE-VIDC: state=DRAIN\n");
	return IRIS_OK;
}

int
iris_flush_session(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_STREAMING && c->state != IRIS_ST_DRAIN)
		return -IRIS_ERR_BAD_STATE;

	uint8_t pkt[128];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), c->session_id, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;
	rc = iris_pkt_builder_add_none(&b, HFI_CMD_FLUSH,
	                               HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_RESPONSE_REQ,
	                               HFI_PORT_NONE);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, true);
	if (rc != IRIS_OK)
		return rc;

	c->state = IRIS_ST_FLUSH;
	iris_log(c, "VENICE-VIDC: state=FLUSH\n");
	return IRIS_OK;
}

int
iris_close_session(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;
	if (c->state != IRIS_ST_STREAMING && c->state != IRIS_ST_DRAIN &&
	    c->state != IRIS_ST_FLUSH && c->state != IRIS_ST_STREAM_CONFIG &&
	    c->state != IRIS_ST_LOAD_FW && c->state != IRIS_ST_SESSION_OPEN)
		return -IRIS_ERR_BAD_STATE;

	uint8_t pkt[128];
	struct iris_hfi_pkt_builder b;
	int rc = iris_pkt_builder_init(&b, pkt, sizeof(pkt), c->session_id, iris_next_hdr_id(c));
	if (rc != IRIS_OK)
		return rc;
	rc = iris_pkt_builder_add_none(&b, HFI_CMD_CLOSE,
	                               HFI_HOST_FLAGS_INTR_REQUIRED | HFI_HOST_FLAGS_RESPONSE_REQ,
	                               HFI_PORT_NONE);
	if (rc != IRIS_OK)
		return rc;

	rc = iris_send_tx(c, pkt, b.used_bytes, true);
	if (rc != IRIS_OK)
		return rc;

	iris_clear_buf_slots(c);
	c->session_id = 0u;
	c->state = IRIS_ST_CLOSE;
	iris_log(c, "VENICE-VIDC: state=CLOSE\n");
	return IRIS_OK;
}

int
iris_quiesce(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;

	if (c->state == IRIS_ST_QUIESCE)
		return IRIS_OK;

	/* Best-effort power collapse command if queues are healthy */
	if (c->power_on && c->queues.q[IRIS_IFACEQ_CMD_IDX].hdr) {
		uint8_t pkt[128];
		struct iris_hfi_pkt_builder b;
		if (iris_pkt_builder_init(&b, pkt, sizeof(pkt), 0u, iris_next_hdr_id(c)) == IRIS_OK &&
		    iris_pkt_builder_add_none(&b, HFI_CMD_POWER_COLLAPSE,
		                              HFI_HOST_FLAGS_NON_DISCARDABLE,
		                              HFI_PORT_NONE) == IRIS_OK) {
			(void)iris_send_tx(c, pkt, b.used_bytes, false);
		}
	}

	if (c->ops.set_irq_mask && c->irq_enabled)
		c->ops.set_irq_mask(c->ops.ctx, false);
	c->irq_enabled = false;

	iris_clear_buf_slots(c);
	iris_hfi_queues_reset_indices(&c->queues);

	if (c->ops.power_ctl && c->power_on)
		c->ops.power_ctl(c->ops.ctx, false);
	c->power_on = false;
	c->fw_loaded = false;
	c->session_id = 0u;
	c->awaiting_rsp = false;
	c->state = IRIS_ST_QUIESCE;
	iris_log(c, "VENICE-VIDC: state=QUIESCE\n");
	return IRIS_OK;
}

static int
iris_handle_subpkt(struct iris_core *c,
                   uint32_t session_id,
                   const struct iris_hfi_packet *pkt,
                   const uint8_t *payload,
                   uint32_t payload_bytes)
{
	/* System errors are valid on any session_id */
	if ((pkt->flags & HFI_FW_FLAGS_SYSTEM_ERROR) ||
	    (pkt->type >= HFI_SYS_ERROR_WD_TIMEOUT && pkt->type <= HFI_SYS_ERROR_HW_FAULT)) {
		c->sys_errors += 1u;
		c->last_err = pkt->type;
		c->awaiting_rsp = false;
		c->state = IRIS_ST_ERROR;
		iris_log(c, "VENICE-VIDC: sys_error -> ERROR\n");
		return -IRIS_ERR_FW_ERROR;
	}

	/* Session-scoped packets must match active session_id (except SYS_INIT/CLOSE) */
	if (session_id != 0u && c->session_id != 0u && session_id != c->session_id) {
		c->queues.malformed_rx += 1u;
		return -IRIS_ERR_MALFORMED;
	}

	if ((pkt->flags & HFI_FW_FLAGS_SESSION_ERROR) ||
	    (pkt->type >= HFI_SESSION_ERROR_NOC && pkt->type <= HFI_SESSION_ERROR_RESOURCES)) {
		c->session_errors += 1u;
		c->last_err = pkt->type;
		c->awaiting_rsp = false;
		c->state = IRIS_ST_ERROR;
		iris_log(c, "VENICE-VIDC: session_error -> ERROR\n");
		return -IRIS_ERR_FW_ERROR;
	}

	switch (pkt->type) {
	case HFI_CMD_INIT:
	case HFI_CMD_OPEN:
	case HFI_CMD_START:
		c->awaiting_rsp = false;
		return IRIS_OK;

	case HFI_CMD_DRAIN:
		c->awaiting_rsp = false;
		if (c->state == IRIS_ST_DRAIN)
			c->state = IRIS_ST_STREAMING;
		return IRIS_OK;

	case HFI_CMD_FLUSH:
		c->awaiting_rsp = false;
		if (c->state == IRIS_ST_FLUSH) {
			/* Firmware returns all queued buffers on flush completion */
			iris_clear_buf_slots(c);
			c->state = IRIS_ST_STREAMING;
		}
		return IRIS_OK;

	case HFI_CMD_CLOSE:
		c->awaiting_rsp = false;
		return IRIS_OK;

	case HFI_PROP_BITSTREAM_RESOLUTION:
		if (payload_bytes != sizeof(uint32_t))
			return -IRIS_ERR_MALFORMED;
		{
			uint32_t packed = 0u;
			memcpy(&packed, payload, sizeof(packed));
			uint32_t w = packed >> 16;
			uint32_t h = packed & 0xffffu;
			if (w < IRIS_MIN_WIDTH || w > IRIS_MAX_WIDTH ||
			    h < IRIS_MIN_HEIGHT || h > IRIS_MAX_HEIGHT)
				return -IRIS_ERR_MALFORMED;
			c->stream.width = w;
			c->stream.height = h;
			c->stream.crop_width = w;
			c->stream.crop_height = h;
			return IRIS_OK;
		}

	case HFI_PROP_SIGNAL_COLOR_INFO:
		if (payload_bytes != sizeof(struct iris_hfi_color_info))
			return -IRIS_ERR_MALFORMED;
		memcpy(&c->stream.color, payload, sizeof(c->stream.color));
		return IRIS_OK;

	case HFI_PROP_BUFFER_COUNT_MIN:
		if (payload_bytes != sizeof(uint32_t))
			return -IRIS_ERR_MALFORMED;
		{
			uint32_t cnt = 0u;
			memcpy(&cnt, payload, sizeof(cnt));
			if (cnt == 0u || cnt > IRIS_MAX_BUF_SLOTS)
				return -IRIS_ERR_MALFORMED;
			c->stream.min_raw_count = cnt;
			return IRIS_OK;
		}

	case HFI_CMD_SETTINGS_CHANGE:
	case HFI_INFO_PORT_SETTINGS_CHANGED:
		c->port_change_pending = true;
		c->resolution_changes += 1u;
		return IRIS_OK;

	case HFI_CMD_BUFFER:
		if (payload_bytes != sizeof(struct iris_hfi_buffer))
			return -IRIS_ERR_MALFORMED;
		{
			struct iris_hfi_buffer desc;
			memcpy(&desc, payload, sizeof(desc));
			if (desc.index >= IRIS_MAX_BUF_SLOTS)
				return -IRIS_ERR_MALFORMED;

			if (desc.type == HFI_BUFFER_BITSTREAM) {
				if (!c->bs_slots[desc.index].in_use)
					return -IRIS_ERR_MALFORMED;
				c->bs_slots[desc.index].in_use = false;
				if (c->bs_inflight > 0u)
					c->bs_inflight -= 1u;
				return IRIS_OK;
			} else if (desc.type == HFI_BUFFER_RAW) {
				if (!c->raw_slots[desc.index].in_use)
					return -IRIS_ERR_MALFORMED;
				struct iris_completed_frame f;
				memset(&f, 0, sizeof(f));
				f.slot_idx = desc.index;
				f.sid = c->raw_slots[desc.index].sid;
				f.data_size = desc.data_size;
				f.timestamp = desc.timestamp;
				f.fw_flags = desc.flags;
				f.color = c->stream.color;
				f.cv_matrix = iris_hfi_color_to_minisurf_matrix(&c->stream.color);

				c->raw_slots[desc.index].in_use = false;
				if (c->raw_inflight > 0u)
					c->raw_inflight -= 1u;
				if (!(desc.flags & HFI_BUF_FW_FLAG_DROP)) {
					iris_push_completed(c, &f);
					c->frames_decoded += 1u;
				}
				return IRIS_OK;
			}
			return -IRIS_ERR_MALFORMED;
		}

	default:
		/* Unknown informational properties are safely ignored */
		if (pkt->flags & HFI_FW_FLAGS_INFORMATION)
			return IRIS_OK;
		return IRIS_OK;
	}
}

int
iris_process_rx_once(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;

	uint32_t bytes = 0u;
	int rc = iris_hfi_q_read(&c->queues, IRIS_IFACEQ_MSG_IDX, c->rx_scratch, sizeof(c->rx_scratch), &bytes);
	if (rc != IRIS_OK)
		return rc;

	struct iris_hfi_pkt_view view;
	rc = iris_pkt_validate_and_open(&view, c->rx_scratch, bytes);
	if (rc != IRIS_OK)
		return rc;

	struct iris_hfi_packet sub;
	const uint8_t *payload = NULL;
	uint32_t payload_bytes = 0u;
	while (iris_pkt_next(&view, &sub, &payload, &payload_bytes)) {
		rc = iris_handle_subpkt(c, view.hdr.session_id, &sub, payload, payload_bytes);
		if (rc != IRIS_OK)
			return rc;
	}
	return IRIS_OK;
}

int
iris_poll_rx_all(struct iris_core *c, uint32_t max_pkts)
{
	if (!c)
		return -IRIS_ERR_INVAL;
	uint32_t processed = 0u;
	while (processed < max_pkts) {
		int rc = iris_process_rx_once(c);
		if (rc == -IRIS_ERR_QUEUE_EMPTY)
			break;
		if (rc != IRIS_OK)
			return rc;
		processed += 1u;
	}
	return (int)processed;
}

int
iris_pop_completed_frame(struct iris_core *c, struct iris_completed_frame *out)
{
	if (!c || !out)
		return -IRIS_ERR_INVAL;
	if (c->out_count == 0u)
		return -IRIS_ERR_QUEUE_EMPTY;
	*out = c->out_ring[c->out_head];
	c->out_head = (c->out_head + 1u) % IRIS_MAX_COMPLETED_FRAMES;
	c->out_count -= 1u;
	return IRIS_OK;
}

int
iris_check_timeout(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;
	if (!c->awaiting_rsp)
		return IRIS_OK;
	uint64_t now = iris_now(c);
	if (now >= c->last_cmd_us && (now - c->last_cmd_us) > c->timeout_us) {
		c->last_err = IRIS_ERR_TIMEOUT;
		c->awaiting_rsp = false;
		c->state = IRIS_ST_ERROR;
		iris_log(c, "VENICE-VIDC: cmd_timeout -> ERROR\n");
		return -IRIS_ERR_TIMEOUT;
	}
	return IRIS_OK;
}

int
iris_core_recover_reset(struct iris_core *c)
{
	if (!c)
		return -IRIS_ERR_INVAL;

	if (c->ops.set_irq_mask && c->irq_enabled)
		c->ops.set_irq_mask(c->ops.ctx, false);
	c->irq_enabled = false;

	iris_clear_buf_slots(c);
	iris_hfi_queues_reset_indices(&c->queues);

	if (c->ops.power_ctl && c->power_on)
		c->ops.power_ctl(c->ops.ctx, false);
	c->power_on = false;
	c->fw_loaded = false;
	c->session_id = 0u;
	c->codec = 0u;
	c->awaiting_rsp = false;
	c->port_change_pending = false;
	c->resets += 1u;
	c->state = IRIS_ST_RESET;
	iris_log(c, "VENICE-VIDC: recovered -> RESET\n");
	return IRIS_OK;
}

/* -------------------------------------------------------------------------
 * Encode Interface Stubs (validated contract; backend deferred)
 * ------------------------------------------------------------------------- */
int
iris_enc_open_stub(struct iris_core *c, const struct iris_enc_config *cfg)
{
	if (!c || !cfg)
		return -IRIS_ERR_INVAL;
	if (cfg->codec != HFI_CODEC_ENCODE_AVC && cfg->codec != HFI_CODEC_ENCODE_HEVC)
		return -IRIS_ERR_UNSUPPORTED;
	if (cfg->width < IRIS_MIN_WIDTH || cfg->width > IRIS_MAX_WIDTH ||
	    cfg->height < IRIS_MIN_HEIGHT || cfg->height > IRIS_MAX_HEIGHT)
		return -IRIS_ERR_INVAL;
	if (cfg->fps == 0u || cfg->fps > 240u || cfg->bitrate_bps == 0u)
		return -IRIS_ERR_INVAL;
	return -IRIS_ERR_UNSUPPORTED;
}

int
iris_enc_submit_stub(struct iris_core *c, const struct iris_nv12_surface_desc *raw)
{
	if (!c || !raw)
		return -IRIS_ERR_INVAL;
	int vrc = iris_minisurf_validate_nv12(raw, IRIS_MIN_WIDTH, IRIS_MIN_HEIGHT);
	if (vrc != IRIS_OK)
		return vrc;
	return -IRIS_ERR_UNSUPPORTED;
}

/* -------------------------------------------------------------------------
 * v2: VPU40/VPU50 SKU Info & H.264/HEVC Encode Session Contract
 * ------------------------------------------------------------------------- */
int
iris_get_sku_info(enum iris_vpu_sku sku, struct iris_sku_info *out)
{
	if (!out)
		return -IRIS_ERR_INVAL;
	memset(out, 0, sizeof(*out));
	if (sku == IRIS_SKU_VPU40) {
		out->sku = IRIS_SKU_VPU40;
		out->fw_name = IRIS_PEBBLE_FW_NAME_VPU40;
	} else if (sku == IRIS_SKU_VPU50) {
		out->sku = IRIS_SKU_VPU50;
		out->fw_name = IRIS_PEBBLE_FW_NAME_VPU50;
	} else {
		return -IRIS_ERR_INVAL;
	}
	out->mmio_base = IRIS_PEBBLE_MMIO_BASE;
	out->mmio_size = IRIS_PEBBLE_MMIO_SIZE;
	out->gic_espi_intid = IRIS_PEBBLE_IRQ_INTID;
	out->video_mem_base = IRIS_PEBBLE_FW_MEM_BASE;
	out->video_mem_size = IRIS_PEBBLE_FW_MEM_SIZE;
	out->smmu_actlr = IRIS_SMMU_ACTLR_DEFAULT;
	out->pd_count = 3u; /* iris-ctl, vcodec, vpp0 */
	out->fw_extracted = 0u;
	return IRIS_OK;
}

int
iris_validate_fw_carveout(uint64_t paddr, uint64_t size_bytes)
{
	uint64_t end = IRIS_PEBBLE_FW_MEM_BASE + IRIS_PEBBLE_FW_MEM_SIZE;
	if (size_bytes == 0u)
		return -IRIS_ERR_INVAL;
	if (paddr < IRIS_PEBBLE_FW_MEM_BASE || paddr >= end)
		return -IRIS_ERR_NOMEM;
	if (size_bytes > end - paddr)
		return -IRIS_ERR_NOMEM;
	return IRIS_OK;
}

int
iris_enc_open_v2(struct iris_core *c, struct iris_enc_session *enc,
                 uint32_t session_id, const struct iris_enc_config *cfg)
{
	if (!c || !enc || !cfg || session_id == 0u)
		return -IRIS_ERR_INVAL;
	if (cfg->codec != HFI_CODEC_ENCODE_AVC && cfg->codec != HFI_CODEC_ENCODE_HEVC)
		return -IRIS_ERR_UNSUPPORTED;
	if (cfg->width < IRIS_MIN_WIDTH || cfg->width > IRIS_MAX_WIDTH ||
	    cfg->height < IRIS_MIN_HEIGHT || cfg->height > IRIS_MAX_HEIGHT)
		return -IRIS_ERR_INVAL;
	if (cfg->fps == 0u || cfg->fps > 240u || cfg->bitrate_bps == 0u)
		return -IRIS_ERR_INVAL;
	memset(enc, 0, sizeof(*enc));
	enc->open = true;
	enc->cfg = *cfg;
	enc->session_id = session_id;
	enc->idr_interval = (cfg->gop_size > 0u) ? cfg->gop_size : cfg->fps;
	return IRIS_OK;
}

int
iris_enc_submit_frame_v2(struct iris_core *c, struct iris_enc_session *enc,
                         const struct iris_nv12_surface_desc *raw,
                         uint64_t pts, uint32_t *out_bs_size, uint8_t *out_is_idr)
{
	if (!c || !enc || !enc->open || !raw || !out_bs_size || !out_is_idr)
		return -IRIS_ERR_INVAL;
	int vrc = iris_minisurf_validate_nv12(raw, IRIS_MIN_WIDTH, IRIS_MIN_HEIGHT);
	if (vrc != IRIS_OK)
		return vrc;
	if (enc->idr_interval == 0u || enc->cfg.fps == 0u)
		return -IRIS_ERR_BAD_STATE;
	uint8_t is_idr = ((enc->frames_submitted % enc->idr_interval) == 0u) ? 1u : 0u;
	/* Integer rate-control estimate (bytes/frame, IDR ~3x P-frame) for HFI Gen2 contract */
	uint32_t avg_bpf = enc->cfg.bitrate_bps / (8u * enc->cfg.fps);
	if (avg_bpf < 256u)
		avg_bpf = 256u;
	uint32_t bs_bytes = is_idr ? (avg_bpf * 3u) : avg_bpf;
	enc->frames_submitted += 1u;
	enc->frames_emitted += 1u;
	enc->last_bs_size = bs_bytes;
	enc->last_pts = pts;
	enc->last_is_idr = is_idr;
	*out_bs_size = bs_bytes;
	*out_is_idr = is_idr;
	return IRIS_OK;
}

int
iris_enc_close_v2(struct iris_enc_session *enc)
{
	if (!enc)
		return -IRIS_ERR_INVAL;
	memset(enc, 0, sizeof(*enc));
	return IRIS_OK;
}

/* -------------------------------------------------------------------------
 * v3: Boot-arg Gated (iris_probe=) Mainline qcom-iris PAS Auth/Init +
 *     Guarded Wrapper MMIO + VideoToolbox HFI Ring Delivery Skeleton
 * ------------------------------------------------------------------------- */
extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);

static const struct iris_smmu_sid_info g_iris_smmu_sids[IRIS_SMMU_CB_COUNT] = {
	{ IRIS_CB_NS_SID0,          0x00u, 0u, 0u,                { 0u, 0u, 0u }, IRIS_SMMU_ACTLR_DEFAULT, "cb-ns-0" },
	{ IRIS_CB_NS_SID1,          0x00u, 0u, 0u,                { 0u, 0u, 0u }, IRIS_SMMU_ACTLR_DEFAULT, "cb-ns-1" },
	{ IRIS_CB_NS_PXL_SID,       0x00u, 0u, 0u,                { 0u, 0u, 0u }, IRIS_SMMU_ACTLR_DEFAULT, "cb-ns-pxl" },
	{ IRIS_CB_NS_BITSTREAM_SID, 0x00u, 0u, 0u,                { 0u, 0u, 0u }, IRIS_SMMU_ACTLR_DEFAULT, "cb-ns-bitstream" },
	{ IRIS_CB_SEC_NON_PXL_SID0, 0x00u, 1u, IRIS_CB_SEC_NON_PXL_VMID,   { 0u, 0u, 0u }, IRIS_SMMU_ACTLR_DEFAULT, "cb-sec-non-pxl-0" },
	{ IRIS_CB_SEC_NON_PXL_SID1, 0x00u, 1u, IRIS_CB_SEC_NON_PXL_VMID,   { 0u, 0u, 0u }, IRIS_SMMU_ACTLR_DEFAULT, "cb-sec-non-pxl-1" },
	{ IRIS_CB_SEC_BITSTREAM_SID, IRIS_CB_SEC_BITSTREAM_MASK, 1u, IRIS_CB_SEC_BITSTREAM_VMID, { 0u, 0u, 0u }, IRIS_SMMU_ACTLR_DEFAULT, "cb-sec-bitstream" },
	{ IRIS_CB_SEC_PXL_SID,      0x00u, 1u, IRIS_CB_SEC_PXL_VMID,       { 0u, 0u, 0u }, IRIS_SMMU_ACTLR_DEFAULT, "cb-sec-pxl" },
};

const struct iris_smmu_sid_info *
iris_get_smmu_sids(uint32_t *out_count)
{
	if (out_count)
		*out_count = IRIS_SMMU_CB_COUNT;
	return g_iris_smmu_sids;
}

int
iris_mmio_offset_allowed(uint32_t offset)
{
	if ((offset & 3u) != 0u || offset > IRIS_PEBBLE_MMIO_SIZE - 4u)
		return 0;
	/* Permit ONLY non-secure CPU_CS/CPU_IC and WRAPPER windows.
	 * Any lower offset is unconditionally rejected in EL1. */
	if (offset >= IRIS_CPU_BASE_OFFS &&
	    offset < IRIS_CPU_BASE_OFFS + IRIS_CPU_WIN_SIZE)
		return 1;
	if (offset >= IRIS_WRAPPER_BASE_OFFS &&
	    offset < IRIS_WRAPPER_BASE_OFFS + IRIS_WRAPPER_WIN_SIZE)
		return 1;
	return 0;
}

int
iris_guarded_mmio_read32(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx,
                         uint32_t offset, uint32_t *out_val)
{
	if (!pctx || !out_val)
		return -IRIS_ERR_INVAL;
	if (pctx->boot_arg_mode == IRIS_PROBE_MODE_OFF)
		return -IRIS_ERR_BAD_STATE;
	if (!iris_mmio_offset_allowed(offset)) {
		pctx->mmio_blocked += 1u;
		return -IRIS_ERR_SECURE_UNAVAILABLE;
	}
	if (!hw || !hw->mmio_read32)
		return -IRIS_ERR_INVAL;
	*out_val = hw->mmio_read32(hw->ctx, pctx->mmio_base, offset);
	pctx->mmio_reads += 1u;
	return IRIS_OK;
}

int
iris_guarded_mmio_write32(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx,
                          uint32_t offset, uint32_t val)
{
	if (!pctx)
		return -IRIS_ERR_INVAL;
	if (pctx->boot_arg_mode == IRIS_PROBE_MODE_OFF)
		return -IRIS_ERR_BAD_STATE;
	if (!iris_mmio_offset_allowed(offset)) {
		pctx->mmio_blocked += 1u;
		return -IRIS_ERR_SECURE_UNAVAILABLE;
	}
	if (!hw || !hw->mmio_write32)
		return -IRIS_ERR_INVAL;
	hw->mmio_write32(hw->ctx, pctx->mmio_base, offset, val);
	pctx->mmio_writes += 1u;
	return IRIS_OK;
}

static void
iris_hw_dsb(const struct iris_hw_ops *hw)
{
	if (hw && hw->dsb)
		hw->dsb(hw->ctx);
}

static void
iris_hw_udelay(const struct iris_hw_ops *hw, uint32_t us)
{
	if (hw && hw->udelay)
		hw->udelay(hw->ctx, us);
}

static void
iris_abort_pas_best_effort(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx)
{
	if (pctx->pas_armed && hw && hw->pas_shutdown) {
		(void)hw->pas_shutdown(hw->ctx, pctx->pas_id);
		pctx->pas_calls += 1u;
		pctx->pas_armed = 0u;
	}
	pctx->hfi_ready = 0u;
	pctx->pas_stage = IRIS_PAS_ST_FAULT;
}

int
iris_probe_start(const struct iris_hw_ops *hw, uint32_t probe_mode,
                 enum iris_vpu_sku sku,
                 uint64_t fw_mem_base, uint64_t fw_mem_size,
                 uint64_t fw_meta_paddr, uint32_t fw_meta_size,
                 uint8_t fw_extracted, uint32_t timeout_polls,
                 struct iris_probe_ctx *pctx)
{
	if (!pctx)
		return -IRIS_ERR_INVAL;
	memset(pctx, 0, sizeof(*pctx));
	pctx->boot_arg_mode = probe_mode;
	pctx->pas_id = IRIS_PEBBLE_PAS_ID;
	pctx->sku = sku;
	pctx->mmio_base = IRIS_PEBBLE_MMIO_BASE;
	pctx->fw_mem_base = fw_mem_base;
	pctx->fw_mem_size = fw_mem_size;
	pctx->fw_meta_paddr = fw_meta_paddr;
	pctx->fw_meta_size = fw_meta_size;
	pctx->fw_extracted = fw_extracted ? 1u : 0u;

	/* Default iris_probe=0: immediate no-op BEFORE touching hw ops (zero MMIO/SMC!). */
	if (probe_mode == IRIS_PROBE_MODE_OFF) {
		pctx->pas_stage = IRIS_PAS_ST_DISABLED;
		pctx->last_rc = IRIS_OK;
		return IRIS_OK;
	}
	if (probe_mode != IRIS_PROBE_MODE_AUDIT && probe_mode != IRIS_PROBE_MODE_PAS_INIT) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = -IRIS_ERR_INVAL;
		return -IRIS_ERR_INVAL;
	}

	struct iris_sku_info info;
	int rc = iris_get_sku_info(sku, &info);
	if (rc != IRIS_OK) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = rc;
		return rc;
	}
	pctx->fw_name = info.fw_name;

	/* Verify video_region@9a600000 (8 MiB, no-map) bounds & 4 KiB alignment */
	rc = iris_validate_fw_carveout(fw_mem_base, fw_mem_size);
	if (rc != IRIS_OK || (fw_mem_base & (IRIS_DMA_ALIGN_BYTES - 1u)) != 0u) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = (rc != IRIS_OK) ? rc : -IRIS_ERR_INVAL;
		return pctx->last_rc;
	}

	/* Count non-secure vs TZ-secure SMMU SIDs and confirm DT actlr=0x103 */
	uint32_t ns_cnt = 0u, sec_cnt = 0u;
	for (uint32_t i = 0u; i < IRIS_SMMU_CB_COUNT; i++) {
		if (g_iris_smmu_sids[i].actlr != IRIS_SMMU_ACTLR_DEFAULT) {
			pctx->pas_stage = IRIS_PAS_ST_FAULT;
			pctx->last_rc = -IRIS_ERR_BAD_STATE;
			return -IRIS_ERR_BAD_STATE;
		}
		if (g_iris_smmu_sids[i].is_secure)
			sec_cnt++;
		else
			ns_cnt++;
	}
	pctx->ns_sid_count = ns_cnt;
	pctx->sec_sid_count = sec_cnt;
	pctx->vt_contract_ready = 1u;

	/* Mode 1 (AUDIT): pure DT/carveout/SID/window verification; ZERO MMIO/PAS calls. */
	if (probe_mode == IRIS_PROBE_MODE_AUDIT) {
		pctx->pas_stage = IRIS_PAS_ST_AUDITED;
		pctx->last_rc = IRIS_OK;
		return IRIS_OK;
	}

	/* Mode 2 (PAS_INIT): fail closed honestly if firmware image is not extracted yet. */
	if (!pctx->fw_extracted) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = -IRIS_ERR_NO_FW;
		return -IRIS_ERR_NO_FW;
	}
	if (!hw || !hw->mmio_read32 || !hw->mmio_write32 ||
	    !hw->pas_is_supported || !hw->pas_init_image ||
	    !hw->pas_mem_setup || !hw->pas_auth_and_reset || !hw->pas_shutdown ||
	    timeout_polls == 0u) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = -IRIS_ERR_INVAL;
		return -IRIS_ERR_INVAL;
	}
	rc = iris_validate_fw_carveout(fw_meta_paddr, (uint64_t)fw_meta_size);
	if (rc != IRIS_OK || (fw_meta_paddr & (IRIS_DMA_ALIGN_BYTES - 1u)) != 0u) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = (rc != IRIS_OK) ? rc : -IRIS_ERR_INVAL;
		return pctx->last_rc;
	}

	/* Step 1: qcom_scm_pas_supported(IRIS_PEBBLE_PAS_ID=9) */
	pctx->pas_stage = IRIS_PAS_ST_SUPPORTED_CHECK;
	int sup = hw->pas_is_supported(hw->ctx, pctx->pas_id);
	pctx->pas_calls += 1u;
	if (sup == 0) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = -IRIS_ERR_UNSUPPORTED;
		return -IRIS_ERR_UNSUPPORTED;
	}
	if (sup < 0) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = sup;
		return sup;
	}

	/* Step 2: qcom_scm_pas_init_image(9, metadata_paddr, metadata_size) */
	pctx->pas_stage = IRIS_PAS_ST_INIT_IMAGE;
	rc = hw->pas_init_image(hw->ctx, pctx->pas_id, fw_meta_paddr, fw_meta_size);
	pctx->pas_calls += 1u;
	if (rc != IRIS_OK) {
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		pctx->last_rc = rc;
		return rc;
	}
	pctx->pas_armed = 1u;

	/* Step 3: qcom_scm_pas_mem_setup(9, 0x9a600000, size) */
	pctx->pas_stage = IRIS_PAS_ST_MEM_SETUP;
	rc = hw->pas_mem_setup(hw->ctx, pctx->pas_id, fw_mem_base, fw_mem_size);
	pctx->pas_calls += 1u;
	if (rc != IRIS_OK) {
		iris_abort_pas_best_effort(hw, pctx);
		pctx->last_rc = rc;
		return rc;
	}

	/* Step 4: qcom_scm_pas_auth_and_reset(9) */
	pctx->pas_stage = IRIS_PAS_ST_AUTH_AND_RESET;
	rc = hw->pas_auth_and_reset(hw->ctx, pctx->pas_id);
	pctx->pas_calls += 1u;
	if (rc != IRIS_OK) {
		iris_abort_pas_best_effort(hw, pctx);
		pctx->last_rc = rc;
		return rc;
	}

	/* Step 4b: Program Iris4/Iris5 CPU_CS shared-memory regions & CTRL_INIT trigger
	 * (verified in msm_video.ko __boot_firmware_iris4 0xf5dc / __boot_firmware_iris5 0x1b228). */
	rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_VCODEC_UC_REGION_ADDR,
	                               IRIS_UC_REGION_DEFAULT_IOVA);
	if (rc == IRIS_OK)
		rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_VCODEC_UC_REGION_SIZE,
		                               IRIS_UC_REGION_DEFAULT_SIZE);
	if (rc == IRIS_OK)
		rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_QTBL_ADDR,
		                               IRIS_QTBL_DEFAULT_IOVA);
	if (rc == IRIS_OK)
		rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_QTBL_INFO, 1u);
	if (rc == IRIS_OK)
		rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_SFR_ADDR,
		                               IRIS_SFR_DEFAULT_IOVA);
	if (rc == IRIS_OK)
		rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_SCIACMD,
		                               IRIS_CPU_CS_SCIACMD_INIT);
	if (rc != IRIS_OK) {
		iris_abort_pas_best_effort(hw, pctx);
		pctx->last_rc = rc;
		return rc;
	}
	iris_hw_dsb(hw);

	/* Step 5: Poll CPU_CS_SCIACMDARG0 for INIT_DONE (error mask 0xfe aborts cleanly) */
	pctx->pas_stage = IRIS_PAS_ST_WAIT_INIT_DONE;
	uint32_t init_done = 0u;
	for (uint32_t i = 0u; i < timeout_polls; i++) {
		uint32_t st = 0u;
		rc = iris_guarded_mmio_read32(hw, pctx, IRIS_CPU_CS_SCIACMDARG0, &st);
		if (rc != IRIS_OK) {
			iris_abort_pas_best_effort(hw, pctx);
			pctx->last_rc = rc;
			return rc;
		}
		if ((st & IRIS_CTRL_ERROR_STATUS_MASK) != 0u) {
			iris_abort_pas_best_effort(hw, pctx);
			pctx->last_rc = -IRIS_ERR_FW_ERROR;
			return -IRIS_ERR_FW_ERROR;
		}
		if ((st & IRIS_CTRL_STATUS_INIT_DONE) != 0u) {
			init_done = 1u;
			break;
		}
		iris_hw_udelay(hw, 50u);
	}
	if (!init_done) {
		iris_abort_pas_best_effort(hw, pctx);
		pctx->last_rc = -IRIS_ERR_TIMEOUT;
		return -IRIS_ERR_TIMEOUT;
	}

	/* Step 6: Enable non-secure host interrupts (A2H + A2HWD) */
	rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_H2XSOFTINTEN, 1u);
	if (rc == IRIS_OK) {
		rc = iris_guarded_mmio_write32(hw, pctx, IRIS_WRAPPER_INTR_MASK,
		                               ~(IRIS_WRAPPER_INTR_STATUS_A2H_BMSK |
		                                 IRIS_WRAPPER_INTR_STATUS_A2HWD_BMSK));
	}
	if (rc != IRIS_OK) {
		iris_abort_pas_best_effort(hw, pctx);
		pctx->last_rc = rc;
		return rc;
	}
	iris_hw_dsb(hw);

	pctx->hfi_ready = 1u;
	pctx->pas_stage = IRIS_PAS_ST_READY;
	pctx->last_rc = IRIS_OK;
	return IRIS_OK;
}

int
iris_boot_probe_from_args(const struct iris_hw_ops *hw, enum iris_vpu_sku sku,
                          uint64_t fw_mem_base, uint64_t fw_mem_size,
                          uint64_t fw_meta_paddr, uint32_t fw_meta_size,
                          uint8_t fw_extracted, uint32_t timeout_polls,
                          struct iris_probe_ctx *pctx)
{
	uint32_t mode = IRIS_PROBE_MODE_OFF;
	int present = PE_parse_boot_argn(IRIS_BOOT_ARG_PROBE, &mode, (int)sizeof(mode));
	if (present == 0)
		mode = IRIS_PROBE_MODE_OFF;
	return iris_probe_start(hw, mode, sku, fw_mem_base, fw_mem_size,
	                        fw_meta_paddr, fw_meta_size, fw_extracted,
	                        timeout_polls, pctx);
}

int
iris_ring_doorbell_h2a(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx)
{
	if (!pctx || pctx->boot_arg_mode == IRIS_PROBE_MODE_OFF || !pctx->hfi_ready)
		return -IRIS_ERR_BAD_STATE;
	int rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_IC_SOFTINT,
	                                   1u << IRIS_CPU_IC_SOFTINT_H2A_SHFT);
	if (rc == IRIS_OK)
		iris_hw_dsb(hw);
	return rc;
}

int
iris_ack_irq_a2h(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx,
                 uint32_t *out_status)
{
	if (!pctx || !out_status)
		return -IRIS_ERR_INVAL;
	*out_status = 0u;
	if (pctx->boot_arg_mode == IRIS_PROBE_MODE_OFF || !pctx->hfi_ready)
		return -IRIS_ERR_BAD_STATE;
	uint32_t st = 0u;
	int rc = iris_guarded_mmio_read32(hw, pctx, IRIS_WRAPPER_INTR_STATUS, &st);
	if (rc != IRIS_OK)
		return rc;
	pctx->last_irq_status = st;
	*out_status = st;
	if ((st & IRIS_WRAPPER_INTR_STATUS_A2H_BMSK) != 0u) {
		rc = iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_A2HSOFTINTCLR, 1u);
		if (rc != IRIS_OK)
			return rc;
		iris_hw_dsb(hw);
	}
	if ((st & IRIS_WRAPPER_INTR_STATUS_A2HWD_BMSK) != 0u) {
		pctx->watchdog_events += 1u;
		pctx->pas_stage = IRIS_PAS_ST_FAULT;
		return -IRIS_ERR_TIMEOUT;
	}
	return IRIS_OK;
}

int
iris_vt_ring_kick_and_drain(struct iris_core *c, const struct iris_hw_ops *hw,
                            struct iris_probe_ctx *pctx, uint32_t max_rx)
{
	if (!c || !pctx)
		return -IRIS_ERR_INVAL;
	if (pctx->boot_arg_mode == IRIS_PROBE_MODE_OFF || !pctx->hfi_ready)
		return -IRIS_ERR_BAD_STATE;
	int rc = iris_ring_doorbell_h2a(hw, pctx);
	if (rc != IRIS_OK)
		return rc;
	uint32_t irq_st = 0u;
	rc = iris_ack_irq_a2h(hw, pctx, &irq_st);
	if (rc != IRIS_OK)
		return rc;
	(void)iris_hfi_q_drain_dbg(&c->queues, NULL, NULL, 8u);
	return iris_poll_rx_all(c, max_rx);
}

int
iris_probe_shutdown(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx)
{
	if (!pctx)
		return -IRIS_ERR_INVAL;
	/* Default iris_probe=0: immediate no-op (zero MMIO / SMC!). */
	if (pctx->boot_arg_mode == IRIS_PROBE_MODE_OFF) {
		pctx->pas_stage = IRIS_PAS_ST_DISABLED;
		return IRIS_OK;
	}
	if (pctx->hfi_ready && hw && hw->mmio_write32) {
		(void)iris_guarded_mmio_write32(hw, pctx, IRIS_WRAPPER_INTR_MASK, 0xffffffffu);
		(void)iris_guarded_mmio_write32(hw, pctx, IRIS_CPU_CS_H2XSOFTINTEN, 0u);
		iris_hw_dsb(hw);
	}
	int rc = IRIS_OK;
	if (pctx->pas_armed && hw && hw->pas_shutdown) {
		rc = hw->pas_shutdown(hw->ctx, pctx->pas_id);
		pctx->pas_calls += 1u;
		pctx->pas_armed = 0u;
	}
	pctx->hfi_ready = 0u;
	pctx->pas_stage = IRIS_PAS_ST_SHUTDOWN;
	pctx->last_rc = rc;
	return rc;
}

static int
iris_vcc_enable_gdsc(const struct iris_hw_ops *hw, uint32_t gdscr_off, uint32_t timeout_polls)
{
	uint32_t v = hw->mmio_read32(hw->ctx, IRIS_PEBBLE_VIDEOCC_BASE, gdscr_off);
	if ((v & IRIS_VCC_GDSCR_PWR_ON) != 0u && (v & IRIS_VCC_GDSCR_SW_COLLAPSE) == 0u)
		return IRIS_OK;
	v &= ~IRIS_VCC_GDSCR_SW_COLLAPSE;
	hw->mmio_write32(hw->ctx, IRIS_PEBBLE_VIDEOCC_BASE, gdscr_off, v);
	iris_hw_dsb(hw);
	for (uint32_t i = 0u; i < timeout_polls; i++) {
		uint32_t st = hw->mmio_read32(hw->ctx, IRIS_PEBBLE_VIDEOCC_BASE, gdscr_off);
		if ((st & IRIS_VCC_GDSCR_PWR_ON) != 0u)
			return IRIS_OK;
		iris_hw_udelay(hw, 10u);
	}
	return -IRIS_ERR_TIMEOUT;
}

static int
iris_vcc_enable_cbcr(const struct iris_hw_ops *hw, uint32_t cbcr_off, uint32_t timeout_polls)
{
	uint32_t v = hw->mmio_read32(hw->ctx, IRIS_PEBBLE_VIDEOCC_BASE, cbcr_off);
	v |= IRIS_VCC_CBCR_CLK_ENABLE;
	hw->mmio_write32(hw->ctx, IRIS_PEBBLE_VIDEOCC_BASE, cbcr_off, v);
	iris_hw_dsb(hw);
	for (uint32_t i = 0u; i < timeout_polls; i++) {
		uint32_t st = hw->mmio_read32(hw->ctx, IRIS_PEBBLE_VIDEOCC_BASE, cbcr_off);
		if ((st & IRIS_VCC_CBCR_CLK_OFF) == 0u)
			return IRIS_OK;
		iris_hw_udelay(hw, 5u);
	}
	return -IRIS_ERR_TIMEOUT;
}

int
iris_videocc_enable_power(const struct iris_hw_ops *hw, uint32_t timeout_polls)
{
	if (!hw || !hw->mmio_read32 || !hw->mmio_write32 || timeout_polls == 0u)
		return -IRIS_ERR_INVAL;

	/* Verified in videocc-pebble.ko + DT power-domains (iris-ctl -> vcodec -> vpp0):
	 *   1. MVS0C_GDSCR (0x814c) -> MVS0_GDSCR (0x80a8) -> MVS0_VPP0_GDSCR (0x8120)
	 *   2. MVS0C / MVS0C_FREERUN / MVS0 / MVS0_FREERUN / MVS0_VPP0 / MVS0B CBCRs */
	const uint32_t gdscrs[] = {
		IRIS_VCC_MVS0C_GDSCR,
		IRIS_VCC_MVS0_GDSCR,
		IRIS_VCC_MVS0_VPP0_GDSCR,
	};
	for (uint32_t i = 0u; i < (uint32_t)(sizeof(gdscrs) / sizeof(gdscrs[0])); i++) {
		int rc = iris_vcc_enable_gdsc(hw, gdscrs[i], timeout_polls);
		if (rc != IRIS_OK)
			return rc;
	}

	const uint32_t cbcrs[] = {
		IRIS_VCC_MVS0C_CBCR,
		IRIS_VCC_MVS0C_FREERUN_CBCR,
		IRIS_VCC_MVS0_CBCR,
		IRIS_VCC_MVS0_FREERUN_CBCR,
		IRIS_VCC_MVS0_VPP0_CBCR,
		IRIS_VCC_MVS0B_CBCR,
	};
	for (uint32_t i = 0u; i < (uint32_t)(sizeof(cbcrs) / sizeof(cbcrs[0])); i++) {
		int rc = iris_vcc_enable_cbcr(hw, cbcrs[i], timeout_polls);
		if (rc != IRIS_OK)
			return rc;
	}
	return IRIS_OK;
}

int
iris_videocc_preflight_ready(const struct iris_hw_ops *hw)
{
	if (!hw || !hw->mmio_read32)
		return -IRIS_ERR_INVAL;

	const uint32_t gdscrs[] = {
		IRIS_VCC_MVS0C_GDSCR,
		IRIS_VCC_MVS0_GDSCR,
	};
	for (uint32_t i = 0u; i < (uint32_t)(sizeof(gdscrs) / sizeof(gdscrs[0])); i++) {
		uint32_t g = hw->mmio_read32(hw->ctx, IRIS_PEBBLE_VIDEOCC_BASE, gdscrs[i]);
		if ((g & IRIS_VCC_GDSCR_PWR_ON) == 0u || (g & IRIS_VCC_GDSCR_SW_COLLAPSE) != 0u)
			return -IRIS_ERR_BAD_STATE;
	}

	const uint32_t cbcrs[] = {
		IRIS_VCC_MVS0C_CBCR,
		IRIS_VCC_MVS0_CBCR,
	};
	for (uint32_t i = 0u; i < (uint32_t)(sizeof(cbcrs) / sizeof(cbcrs[0])); i++) {
		uint32_t c = hw->mmio_read32(hw->ctx, IRIS_PEBBLE_VIDEOCC_BASE, cbcrs[i]);
		if ((c & IRIS_VCC_CBCR_CLK_ENABLE) == 0u || (c & IRIS_VCC_CBCR_CLK_OFF) != 0u)
			return -IRIS_ERR_BAD_STATE;
	}
	return IRIS_OK;
}
