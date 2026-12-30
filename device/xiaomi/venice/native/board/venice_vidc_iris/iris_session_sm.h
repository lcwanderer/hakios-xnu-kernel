// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * iris_session_sm.h — Mainline qcom-iris HFI Gen2 Device & Session State Machine.
 *
 * Lifecycle states:
 *   RESET -> INIT -> SYS_INIT -> SESSION_OPEN -> LOAD_FW -> STREAM_CONFIG
 *         -> STREAMING -> DRAIN / FLUSH -> CLOSE -> QUIESCE
 *   (plus ERROR -> RESET recovery path)
 *
 * Full H.264 & HEVC decode orchestration + validated encode interface stubs.
 */
#ifndef HAKIOS_IRIS_SESSION_SM_H
#define HAKIOS_IRIS_SESSION_SM_H

#include "iris_hfi_gen2_proto.h"
#include "iris_hfi_gen2_queue.h"
#include "iris_hw_pebble.h"
#include "iris_minisurf_bridge.h"

#define IRIS_MAX_BUF_SLOTS              16u
#define IRIS_MAX_COMPLETED_FRAMES       16u
#define IRIS_DEFAULT_TIMEOUT_US         1500000u  /* 1.5s command/response timeout */

enum iris_state {
	IRIS_ST_RESET         = 0,
	IRIS_ST_INIT          = 1,
	IRIS_ST_SYS_INIT      = 2,
	IRIS_ST_SESSION_OPEN  = 3,
	IRIS_ST_LOAD_FW       = 4,
	IRIS_ST_STREAM_CONFIG = 5,
	IRIS_ST_STREAMING     = 6,
	IRIS_ST_DRAIN         = 7,
	IRIS_ST_FLUSH         = 8,
	IRIS_ST_CLOSE         = 9,
	IRIS_ST_QUIESCE       = 10,
	IRIS_ST_ERROR         = 11,
};

struct iris_buf_slot {
	bool     in_use;
	uint32_t type;          /* HFI_BUFFER_BITSTREAM or HFI_BUFFER_RAW */
	uint32_t slot_idx;
	uint64_t iova;
	uint32_t size;
	uint32_t data_size;
	uint64_t timestamp;
	uint32_t sid;           /* MiniIOSurface sid for NV12 output slots */
	uint32_t flags;
};

struct iris_completed_frame {
	uint32_t slot_idx;
	uint32_t sid;
	uint32_t data_size;
	uint64_t timestamp;
	uint32_t fw_flags;
	struct iris_hfi_color_info color;
	uint8_t  cv_matrix;
};

struct iris_enc_config {
	uint32_t codec;         /* HFI_CODEC_ENCODE_AVC or HFI_CODEC_ENCODE_HEVC */
	uint32_t width;
	uint32_t height;
	uint32_t fps;
	uint32_t bitrate_bps;
	uint32_t gop_size;
	uint32_t profile;
	uint32_t level;
};

struct iris_ops {
	void     *ctx;
	uint64_t (*now_us)(void *ctx);
	int      (*load_fw_pas)(void *ctx, const char *fw_name);
	void     (*set_irq_mask)(void *ctx, bool enabled);
	void     (*power_ctl)(void *ctx, bool on);
	void     (*log_line)(void *ctx, const char *line);
};

struct iris_core {
	enum iris_state             state;
	struct iris_hfi_queues      queues;
	struct iris_ops             ops;

	/* Session identity & sequence tracking */
	uint32_t                    next_header_id;
	uint32_t                    session_id;
	uint32_t                    codec;
	uint32_t                    profile;
	uint32_t                    level;
	bool                        fw_loaded;
	bool                        power_on;
	bool                        irq_enabled;

	/* Stream geometry & color info */
	struct iris_hfi_stream_info stream;
	bool                        port_change_pending;
	uint32_t                    resolution_changes;

	/* In-flight buffer tracking */
	struct iris_buf_slot        bs_slots[IRIS_MAX_BUF_SLOTS];
	struct iris_buf_slot        raw_slots[IRIS_MAX_BUF_SLOTS];
	uint32_t                    bs_inflight;
	uint32_t                    raw_inflight;

	/* Completed output ring for videocodecd */
	struct iris_completed_frame out_ring[IRIS_MAX_COMPLETED_FRAMES];
	uint32_t                    out_head;
	uint32_t                    out_tail;
	uint32_t                    out_count;

	/* Timeout & error diagnostics */
	uint64_t                    last_cmd_us;
	uint32_t                    timeout_us;
	uint32_t                    last_err;
	uint32_t                    sys_errors;
	uint32_t                    session_errors;
	uint32_t                    resets;
	uint32_t                    frames_decoded;
	bool                        awaiting_rsp;

	/* Reusable RX scratch buffer (avoids 4 KiB kernel stack allocation / __chkstk_darwin) */
	uint8_t                     rx_scratch[IRIS_HFI_MAX_PKT_BYTES] __attribute__((aligned(8)));
};

/* Core API declarations (implemented in venice_vidc_iris.c) */
const char *iris_state_name(enum iris_state st);
int iris_core_init(struct iris_core *c,
                   const struct iris_ops *ops,
                   struct iris_hfi_queue_table_header *tbl_hdr,
                   struct iris_hfi_queue_header *q_hdrs,
                   uint32_t table_iova,
                   uint32_t *cmd_ring, uint32_t cmd_bytes, uint32_t cmd_iova,
                   uint32_t *msg_ring, uint32_t msg_bytes, uint32_t msg_iova,
                   uint32_t *dbg_ring, uint32_t dbg_bytes, uint32_t dbg_iova,
                   void (*doorbell_cb)(void *ctx),
                   void *doorbell_ctx);

int iris_sys_init(struct iris_core *c);
int iris_session_open_dec(struct iris_core *c, uint32_t session_id, uint32_t codec);
int iris_load_fw(struct iris_core *c, const char *fw_name);
int iris_stream_configure_dec(struct iris_core *c,
                              uint32_t width,
                              uint32_t height,
                              uint32_t profile,
                              uint32_t level,
                              const struct iris_hfi_color_info *color);
int iris_start_streaming(struct iris_core *c);

int iris_queue_bitstream(struct iris_core *c,
                         uint32_t slot_idx,
                         uint64_t bs_iova,
                         uint32_t buf_size,
                         uint32_t data_size,
                         uint64_t timestamp,
                         uint32_t flags);

int iris_queue_raw_surface(struct iris_core *c,
                           uint32_t slot_idx,
                           const struct iris_nv12_surface_desc *surf);

int iris_drain_session(struct iris_core *c);
int iris_flush_session(struct iris_core *c);
int iris_close_session(struct iris_core *c);
int iris_quiesce(struct iris_core *c);

int iris_process_rx_once(struct iris_core *c);
int iris_poll_rx_all(struct iris_core *c, uint32_t max_pkts);
int iris_pop_completed_frame(struct iris_core *c, struct iris_completed_frame *out);

int iris_check_timeout(struct iris_core *c);
int iris_core_recover_reset(struct iris_core *c);

/* Encode interface stubs (validates parameters, returns -IRIS_ERR_UNSUPPORTED) */
int iris_enc_open_stub(struct iris_core *c, const struct iris_enc_config *cfg);
int iris_enc_submit_stub(struct iris_core *c, const struct iris_nv12_surface_desc *raw);

/* =========================================================================
 * v2: VPU40/VPU50 SKU Metadata + Pure-Integer Iris H.264/HEVC Encode Session
 * ========================================================================= */
enum iris_vpu_sku {
	IRIS_SKU_VPU40 = 40,
	IRIS_SKU_VPU50 = 50,
};

struct iris_sku_info {
	enum iris_vpu_sku sku;
	const char       *fw_name;
	uint64_t          mmio_base;
	uint32_t          mmio_size;
	uint32_t          gic_espi_intid;
	uint64_t          video_mem_base;
	uint32_t          video_mem_size;
	uint32_t          smmu_actlr;
	uint8_t           pd_count;         /* iris-ctl, vcodec, vpp0 */
	uint8_t           fw_extracted;     /* 0 until OTA payload extracted */
	uint8_t           reserved[2];
};

struct iris_enc_session {
	bool                    open;
	struct iris_enc_config  cfg;
	uint32_t                session_id;
	uint32_t                frames_submitted;
	uint32_t                frames_emitted;
	uint32_t                idr_interval;
	uint32_t                last_bs_size;
	uint64_t                last_pts;
	uint8_t                 last_is_idr;
	uint8_t                 reserved[3];
};

int iris_get_sku_info(enum iris_vpu_sku sku, struct iris_sku_info *out);
int iris_validate_fw_carveout(uint64_t paddr, uint64_t size_bytes);
int iris_enc_open_v2(struct iris_core *c, struct iris_enc_session *enc,
                     uint32_t session_id, const struct iris_enc_config *cfg);
int iris_enc_submit_frame_v2(struct iris_core *c, struct iris_enc_session *enc,
                             const struct iris_nv12_surface_desc *raw,
                             uint64_t pts, uint32_t *out_bs_size, uint8_t *out_is_idr);
int iris_enc_close_v2(struct iris_enc_session *enc);

/* =========================================================================
 * v3: Boot-arg Gated (iris_probe=) Mainline qcom-iris PAS Auth/Init +
 *     Guarded Wrapper MMIO + VideoToolbox HFI Ring Delivery Skeleton
 *
 * SAFETY INVARIANTS:
 *   - Default iris_probe=0: ZERO MMIO, ZERO PAS SMCs.
 *   - EL1 MMIO guard permits ONLY non-secure CPU_CS/CPU_IC [0xa0000, 0xa1000)
 *     and WRAPPER [0xb0000, 0xc0000) windows (excludes lower offsets).
 *   - Secure SMMU SIDs (VMID 9/10/11) rejected cleanly in EL1.
 *   - Fails closed with -IRIS_ERR_NO_FW when firmware is not extracted.
 * ========================================================================= */
enum iris_pas_stage {
	IRIS_PAS_ST_IDLE            = 0,
	IRIS_PAS_ST_DISABLED        = 1,
	IRIS_PAS_ST_AUDITED         = 2,
	IRIS_PAS_ST_SUPPORTED_CHECK = 3,
	IRIS_PAS_ST_INIT_IMAGE      = 4,
	IRIS_PAS_ST_MEM_SETUP       = 5,
	IRIS_PAS_ST_AUTH_AND_RESET  = 6,
	IRIS_PAS_ST_WAIT_INIT_DONE  = 7,
	IRIS_PAS_ST_READY           = 8,
	IRIS_PAS_ST_SHUTDOWN        = 9,
	IRIS_PAS_ST_FAULT           = 10,
};

struct iris_smmu_sid_info {
	uint16_t sid;
	uint8_t  mask;
	uint8_t  is_secure;
	uint8_t  vmid;              /* 0 for non-secure; 9/10/11 for TZ-owned */
	uint8_t  reserved[3];
	uint32_t actlr;             /* verified DT qcom,actlr = 0x103 */
	const char *cb_name;
};

struct iris_hw_ops {
	void     *ctx;
	uint32_t (*mmio_read32)(void *ctx, uint64_t base, uint32_t offset);
	void     (*mmio_write32)(void *ctx, uint64_t base, uint32_t offset, uint32_t val);
	int      (*pas_is_supported)(void *ctx, uint32_t pas_id);
	int      (*pas_init_image)(void *ctx, uint32_t pas_id, uint64_t meta_paddr, uint32_t meta_size);
	int      (*pas_mem_setup)(void *ctx, uint32_t pas_id, uint64_t mem_paddr, uint64_t mem_size);
	int      (*pas_auth_and_reset)(void *ctx, uint32_t pas_id);
	int      (*pas_shutdown)(void *ctx, uint32_t pas_id);
	void     (*udelay)(void *ctx, uint32_t usec);
	void     (*dsb)(void *ctx);
};

struct iris_probe_ctx {
	uint32_t            boot_arg_mode;
	uint32_t            pas_id;            /* IRIS_PEBBLE_PAS_ID = 9 */
	enum iris_vpu_sku   sku;
	const char         *fw_name;
	uint64_t            mmio_base;         /* IRIS_PEBBLE_MMIO_BASE = 0x02000000 */
	uint64_t            fw_mem_base;       /* IRIS_PEBBLE_FW_MEM_BASE = 0x9a600000 */
	uint64_t            fw_mem_size;       /* IRIS_PEBBLE_FW_MEM_SIZE = 0x00800000 */
	uint64_t            fw_meta_paddr;
	uint32_t            fw_meta_size;
	uint8_t             fw_extracted;      /* 0 until extracted locally */
	uint8_t             hfi_ready;
	uint8_t             vt_contract_ready;
	uint8_t             pas_armed;         /* 1 once init_image/mem_setup succeeded */
	enum iris_pas_stage pas_stage;
	int32_t             last_rc;
	uint32_t            mmio_reads;
	uint32_t            mmio_writes;
	uint32_t            pas_calls;
	uint32_t            mmio_blocked;
	uint32_t            last_irq_status;
	uint32_t            watchdog_events;
	uint32_t            ns_sid_count;
	uint32_t            sec_sid_count;
};

const struct iris_smmu_sid_info *iris_get_smmu_sids(uint32_t *out_count);
int iris_mmio_offset_allowed(uint32_t offset);
int iris_guarded_mmio_read32(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx,
                             uint32_t offset, uint32_t *out_val);
int iris_guarded_mmio_write32(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx,
                              uint32_t offset, uint32_t val);
int iris_probe_start(const struct iris_hw_ops *hw, uint32_t probe_mode,
                     enum iris_vpu_sku sku,
                     uint64_t fw_mem_base, uint64_t fw_mem_size,
                     uint64_t fw_meta_paddr, uint32_t fw_meta_size,
                     uint8_t fw_extracted, uint32_t timeout_polls,
                     struct iris_probe_ctx *pctx);
int iris_boot_probe_from_args(const struct iris_hw_ops *hw, enum iris_vpu_sku sku,
                              uint64_t fw_mem_base, uint64_t fw_mem_size,
                              uint64_t fw_meta_paddr, uint32_t fw_meta_size,
                              uint8_t fw_extracted, uint32_t timeout_polls,
                              struct iris_probe_ctx *pctx);
int iris_ring_doorbell_h2a(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx);
int iris_ack_irq_a2h(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx,
                     uint32_t *out_status);
int iris_vt_ring_kick_and_drain(struct iris_core *c, const struct iris_hw_ops *hw,
                                struct iris_probe_ctx *pctx, uint32_t max_rx);
int iris_probe_shutdown(const struct iris_hw_ops *hw, struct iris_probe_ctx *pctx);

/* Round 2 Hardware Audit: VIDEO_CC (0x020f0000) GDSC/CBCR power-up & SError preflight */
int iris_videocc_enable_power(const struct iris_hw_ops *hw, uint32_t timeout_polls);
int iris_videocc_preflight_ready(const struct iris_hw_ops *hw);

#endif /* HAKIOS_IRIS_SESSION_SM_H */
