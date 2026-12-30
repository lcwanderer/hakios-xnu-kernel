/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * mpss_transport.h -- SM8950 ("venice") MPSS PAS SMC, IPCC (ESPI 0x136),
 * SMP2P (435/428), GLINK/QRTR ("IPCRTR"), and memshare (client_id
 * 0,1,2,5,6,7,8) transport state machine.
 *
 * Safety invariants:
 *   - ZERO MMIO/SMC side effects when `armed == false` (default `cellular=0`).
 *   - ZERO PMIC/RPMh voltage-rail mutation pointers exist in `mpss_hw_ops`.
 *   - MPSS PAS segments strictly validated against DTS 230 MiB carveout
 *     `0x89e00000..0x98400000` (and DTB 512 KiB `0x98400000..0x98480000`).
 *   - Fail-closed if hardware ops are absent or TrustZone reports unsupported.
 */
#ifndef VENICE_MPSS_TRANSPORT_H
#define VENICE_MPSS_TRANSPORT_H

#include "cellular_sm.h"
#include "venice_cellular_dt.h"

/* ---- PAS SMC State Machine ---- */
enum mpss_pas_state {
	MPSS_PAS_IDLE = 0,
	MPSS_PAS_HEADER_INITED,
	MPSS_PAS_MEM_READY,
	MPSS_PAS_AUTH_RUNNING,
	MPSS_PAS_STOPPING,
	MPSS_PAS_SHUT_DOWN,
	MPSS_PAS_FAULT
};

/* ---- GLINK/QRTR State Machine ---- */
enum mpss_glink_state {
	MPSS_GLINK_DOWN = 0,
	MPSS_GLINK_VERSION_SENT,
	MPSS_GLINK_VERSION_ACKED,
	MPSS_GLINK_OPEN_SENT,
	MPSS_GLINK_OPEN_ACKED,
	MPSS_GLINK_INTENTS_POSTED,
	MPSS_GLINK_READY,
	MPSS_GLINK_CLOSED,
	MPSS_GLINK_ERROR
};

/* GLINK command IDs (matching HakiOS board/glink_queue.h) */
enum {
	MPSS_GLINK_CMD_VERSION          = 0u,
	MPSS_GLINK_CMD_VERSION_ACK      = 1u,
	MPSS_GLINK_CMD_OPEN             = 2u,
	MPSS_GLINK_CMD_CLOSE            = 3u,
	MPSS_GLINK_CMD_OPEN_ACK         = 4u,
	MPSS_GLINK_CMD_INTENT           = 5u,
	MPSS_GLINK_CMD_DONE             = 6u,
	MPSS_GLINK_CMD_INTENT_REQ       = 7u,
	MPSS_GLINK_CMD_INTENT_REQ_ACK   = 8u,
	MPSS_GLINK_CMD_DATA             = 9u,
	MPSS_GLINK_CMD_CLOSE_ACK        = 11u,
	MPSS_GLINK_CMD_DATA_MORE        = 12u,
	MPSS_GLINK_CMD_READ_NOTIFY      = 13u,
	MPSS_GLINK_CMD_DONE_REUSE       = 14u,
	MPSS_GLINK_CMD_SIGNALS          = 15u
};

#define MPSS_GLINK_VERSION_1            1u
#define MPSS_GLINK_MAX_INTENTS          10u /* DTS: 5x2048 + 3x8192 + 2x17408 */
#define MPSS_QRTR_MAX_SERVICES          16u
#define MPSS_MEMSHARE_NUM_CLIENTS       7u  /* DTS client IDs: 0,1,2,5,6,7,8 */

/* Hardware operations callback table.
 * Deliberately contains ZERO PMIC/RPMh voltage-rail mutation callbacks. */
struct mpss_hw_ops {
	void *ctx;
	int (*smc_call)(void *ctx, uint64_t fn_id, uint64_t arg_info,
			uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *answer);
	int (*mmio_read32)(void *ctx, uint64_t phys, uint32_t *out_val);
	int (*mmio_write32)(void *ctx, uint64_t phys, uint32_t val);
	int (*smem_write)(void *ctx, uint32_t smem_item_id, const void *src, uint32_t len);
	int (*smem_read)(void *ctx, uint32_t smem_item_id, void *dst, uint32_t cap, uint32_t *out_len);
	int (*irq_enable)(void *ctx, uint32_t intid);
	int (*irq_disable)(void *ctx, uint32_t intid);
	int (*memshare_alloc)(void *ctx, uint32_t client_id, uint32_t bytes, uint64_t *out_pa);
	void (*memshare_free)(void *ctx, uint32_t client_id, uint64_t pa, uint32_t bytes);
	/* Optional TrustZone QCOM_SCM_MP_ASSIGN callback for DSM regions (dsm_part1/dsm_part2). */
	int (*mp_assign)(void *ctx, uint64_t region_pa, uint64_t region_size,
			 uint32_t src_vmid, uint32_t dst_vmid, uint32_t dst_perm);
	int (*glink_tx_frame)(void *ctx, const uint8_t *frame, uint32_t len);
};

/* ---- SMEM Partition TOC (0x82700000, 4 MiB; Linux drivers/soc/qcom/smem.c & adsp-v75/smem.h) ---- */
#define MPSS_SMEM_PTABLE_MAGIC          0x434f5424u /* "$TOC" */
#define MPSS_SMEM_PARTITION_MAGIC       0x54525024u /* "$PRT" */
#define MPSS_SMEM_PTABLE_HDR_SIZE       32u         /* magic[4]+ver+count+reserved[5] */
#define MPSS_SMEM_PTABLE_ENT_SIZE       48u         /* off+sz+flags+h0+h1+cl+reserved[7] */
#define MPSS_SMEM_PTABLE_MAX_ENTRIES    64u         /* matches SMEM_MOST_PARTITIONS */
#define MPSS_SMEM_PARTITION_HDR_SIZE    32u         /* magic[4]+h0+h1+sz+free_u+free_c+rsvd[3] */
#define MPSS_SMEM_ENTRY_HDR_SIZE        16u         /* canary+item+sz+pad_d+pad_h+rsvd */

struct mpss_smem_item_desc {
	bool     found;
	uint32_t item_id;
	uint32_t offset;
	uint32_t size;
};

struct mpss_smem_toc_info {
	bool     valid;
	uint32_t version;
	uint32_t num_entries;
	uint32_t total_size;
	bool     part_01_found;
	uint32_t part_01_offset;
	uint32_t part_01_size;
	uint32_t part_01_cacheline;
	uint32_t part_01_item_count;
	uint32_t items_mask; /* bit0=428 (ours), bit1=435 (theirs), bit2=478 (glink) */
	struct mpss_smem_item_desc item_smp2p_theirs; /* 435 */
	struct mpss_smem_item_desc item_smp2p_ours;   /* 428 */
	struct mpss_smem_item_desc item_glink_desc;   /* 478 */
};

struct mpss_glink_wire_cmd {
	uint16_t cmd;
	uint16_t param1;
	uint32_t param2;
};

struct mpss_smp2p_state {
	bool     local_inited;
	bool     remote_valid;
	uint32_t local_flags;
	uint32_t remote_flags;
	uint32_t local_bits;        /* master-kernel (item 428) */
	uint32_t remote_bits;       /* slave-kernel (item 435) */
	bool     fatal_seen;
	bool     ready_seen;
	bool     handover_seen;
	bool     stop_ack_seen;
	bool     shutdown_seen;
};

struct mpss_ipcc_state {
	bool     enabled;
	uint64_t glink_tx_rings;
	uint64_t smp2p_tx_rings;
	uint64_t glink_rx_irqs;
	uint64_t smp2p_rx_irqs;
	uint64_t foreign_ignored;
};

struct mpss_qrtr_svc_entry {
	bool     valid;
	uint32_t service;
	uint32_t instance;
	uint32_t node;
	uint32_t port;
};

struct mpss_glink_ctx {
	enum mpss_glink_state      state;
	uint16_t                   local_cid;
	uint16_t                   remote_cid;
	uint32_t                   negotiated_version;
	uint32_t                   intents_posted;
	bool                       qrtr_hello_sent;
	bool                       qrtr_hello_rx;
	uint32_t                   qrtr_rx_packets;
	uint32_t                   qrtr_rx_malformed;
	struct mpss_qrtr_svc_entry services[MPSS_QRTR_MAX_SERVICES];
};

struct mpss_memshare_client {
	uint32_t client_id;
	char     name[12];
	uint32_t max_bytes;
	bool     alloc_boot_time;
	bool     alloc_on_request;
	bool     shared;
	bool     allocated;
	uint64_t alloc_pa;
	uint32_t alloc_bytes;
};

struct mpss_transport_stats {
	uint64_t smc_calls;
	uint64_t smc_failures;
	uint64_t mmio_reads;
	uint64_t mmio_writes;
	uint64_t smem_reads;
	uint64_t smem_writes;
	uint64_t memshare_allocs;
	uint64_t memshare_frees;
	uint64_t memshare_rejected;
	uint64_t dsm_assigns;
	uint64_t dsm_unassigns;
	uint64_t xpu_blocked_accesses;
	uint64_t pmic_writes;       /* HARD INVARIANT: ALWAYS 0 */
};

struct mpss_transport {
	bool                        initialized;
	bool                        armed;       /* false when cellular=0 -> ZERO side effects */
	bool                        ops_attached;
	bool                        pas_supported;
	bool                        dtb_pas_supported;
	bool                        meta_pinned;
	bool                        dtb_meta_pinned;
	bool                        main_xpu_locked;
	bool                        dtb_xpu_locked;
	bool                        require_dtb_before_main;
	bool                        dsm_assigned_to_mss;
	uint32_t                    dsm_owner_vmid;
	uint32_t                    mpss_pas_id; /* 4 (modem.mdt) */
	uint32_t                    dtb_pas_id;  /* 38 / 0x26 (modem_dtb.mdt, pebble_mpss_resource) */
	enum mpss_pas_state         pas_state;
	enum mpss_pas_state         dtb_pas_state;
	uint64_t                    main_mem_min_pa;
	uint64_t                    main_mem_span_4k;
	uint64_t                    dtb_mem_min_pa;
	uint64_t                    dtb_mem_span_4k;
	int                         last_smc_rc;
	uint64_t                    last_smc_answer;
	struct mpss_hw_ops          ops;
	struct mpss_ipcc_state      ipcc;
	struct mpss_smp2p_state     smp2p;
	struct mpss_glink_ctx       glink;
	struct mpss_memshare_client memshare[MPSS_MEMSHARE_NUM_CLIENTS];
	struct mpss_transport_stats stats;
};

/* Initialize state machine strictly offline (armed = false, zero HW access). */
void mpss_transport_init(struct mpss_transport *t);

/* Attach HW ops & arm gating (requires armed=true from cellular boot-arg). */
int mpss_transport_attach_ops(struct mpss_transport *t,
			      const struct mpss_hw_ops *ops,
			      bool armed);

/* Disarm and quiesce cleanly (never touches PMIC rails). */
void mpss_transport_quiesce(struct mpss_transport *t);

/* ---- PAS SMC Operations (all fail closed when !armed or !ops_attached) ---- */
int mpss_pas_check_supported(struct mpss_transport *t);
/* Stage 1: modem_dtb.mdt (PAS ID 38, 0x98400000..0x98480000) MUST boot before PAS ID 4 */
int mpss_dtb_pas_init_image(struct mpss_transport *t, uint64_t mdt_pa, uint32_t mdt_size);
int mpss_dtb_pas_mem_setup(struct mpss_transport *t, const struct cell_pas_seg *segs, uint32_t count);
int mpss_dtb_pas_auth_and_reset(struct mpss_transport *t);
int mpss_dtb_pas_shutdown(struct mpss_transport *t);
/* DSM Carveout XPU MP_ASSIGN (HLOS VMID 3 <-> MSS_MSA VMID 15) */
int mpss_dsm_assign_to_mss(struct mpss_transport *t);
int mpss_dsm_reclaim_to_hlos(struct mpss_transport *t);
/* Stage 2: modem.mdt (PAS ID 4, 0x89e00000..0x98400000) */
int mpss_pas_init_image(struct mpss_transport *t, uint64_t mdt_pa, uint32_t mdt_size);
int mpss_pas_mem_setup(struct mpss_transport *t, const struct cell_pas_seg *segs, uint32_t count);
int mpss_pas_auth_and_reset(struct mpss_transport *t);
int mpss_pas_shutdown(struct mpss_transport *t);
int mpss_pas_validate_dtb_segs(const struct cell_pas_seg *segs, uint32_t count);
/* XPU Host-Access Guard: returns CELL_OK ONLY while carveout is unlocked & within [min_pa, min_pa+span_4k)! */
int mpss_pas_check_host_write_allowed(struct mpss_transport *t,
				      enum cell_pas_region region,
				      uint64_t pa, uint64_t len);

/* ---- IPCC Operations ---- */
int mpss_ipcc_enable(struct mpss_transport *t);
int mpss_ipcc_disable(struct mpss_transport *t);
int mpss_ipcc_ring(struct mpss_transport *t, uint32_t signal);
int mpss_ipcc_drain_irqs(struct mpss_transport *t, uint32_t max_iters);

/* ---- SMP2P (435 / 428) Operations ---- */
int mpss_smp2p_init_local(struct mpss_transport *t);
int mpss_smp2p_parse_remote(struct mpss_transport *t, const uint8_t *raw, uint32_t len);
int mpss_smp2p_set_stop(struct mpss_transport *t, bool asserted);

/* ---- GLINK / QRTR ("IPCRTR") State Machine ---- */
int mpss_glink_start_handshake(struct mpss_transport *t);
int mpss_glink_process_cmd(struct mpss_transport *t, uint16_t cmd,
			   uint16_t param1, uint32_t param2,
			   const uint8_t *payload, uint32_t payload_len);
int mpss_glink_post_dts_intents(struct mpss_transport *t);
int mpss_qrtr_process_rx(struct mpss_transport *t, const uint8_t *frame, uint32_t len);
const struct mpss_qrtr_svc_entry *mpss_qrtr_find_service(const struct mpss_transport *t,
							 uint32_t service_id);

/* ---- Memshare (client_id 0,1,2,5,6,7,8) ---- */
int mpss_memshare_alloc(struct mpss_transport *t, uint32_t client_id,
			uint32_t req_bytes, uint64_t *out_pa, uint32_t *out_bytes);
int mpss_memshare_free(struct mpss_transport *t, uint32_t client_id);
const struct mpss_memshare_client *mpss_memshare_lookup(const struct mpss_transport *t,
							uint32_t client_id);

/* Pure-integer overflow-safe GLINK message length (matches glink_queue.h). */
uint64_t mpss_glink_msg_len(uint16_t cmd, uint32_t param2, uint32_t piece);

/* Verified PAS boot sequence: checks BOTH MPSS (230 MiB) & optional DTB (512 KiB)
 * segments BEFORE calling IS_SUPPORTED -> INIT_IMAGE -> MEM_SETUP -> AUTH_AND_RESET.
 * Rolls back via PAS_SHUTDOWN on failure (keeps meta_pinned=true if shutdown fails). */
int mpss_pas_boot_verified(struct mpss_transport *t, uint64_t mdt_pa, uint32_t mdt_size,
			   const struct cell_pas_seg *main_segs, uint32_t main_count,
			   const struct cell_pas_seg *dtb_segs, uint32_t dtb_count);

/* Full two-phase verified PAS boot: DTB (PAS 38) -> optional DSM MP_ASSIGN -> Main (PAS 4),
 * rolling back strictly in reverse order (PAS 4 -> DSM reclaim -> PAS 38) on any failure. */
int mpss_pas_boot_two_phase_verified(struct mpss_transport *t,
				     uint64_t dtb_mdt_pa, uint32_t dtb_mdt_size,
				     const struct cell_pas_seg *dtb_segs, uint32_t dtb_count,
				     uint64_t main_mdt_pa, uint32_t main_mdt_size,
				     const struct cell_pas_seg *main_segs, uint32_t main_count);

/* Strictly read-only SMEM partition (0,1) item inventory & GLINK descriptor words. */
#define MPSS_SMEM_DIAG_MAX_ITEMS        8u

struct mpss_smem_p01_diag {
	bool                      valid;
	uint32_t                  item_count;
	uint32_t                  recorded;
	struct mpss_smem_item_desc items[MPSS_SMEM_DIAG_MAX_ITEMS];
	bool                      glink_desc_valid;
	uint32_t                  glink_desc_words[8]; /* raw LE32 peek of item 478 (tx/rx fifo/head/tail) */
};

/* SMEM v11/v12 TOC & partition item locator (strictly bounded inside 4 MiB). */
int mpss_smem_parse_toc(const uint8_t *smem_base, uint32_t smem_size,
			struct mpss_smem_toc_info *out);
int mpss_smem_find_item(const uint8_t *smem_base, uint32_t smem_size,
			uint32_t host0, uint32_t host1, uint32_t item_id,
			struct mpss_smem_item_desc *out);
int mpss_smem_inspect_p01_diag(const uint8_t *smem_base, uint32_t smem_size,
			       const struct mpss_smem_toc_info *toc,
			       struct mpss_smem_p01_diag *out);

/* GLINK wire command encode/decode & overflow-safe FIFO ring helpers. */
int mpss_glink_encode_cmd(const struct mpss_glink_wire_cmd *c,
			  const uint8_t *payload, uint32_t payload_len,
			  uint8_t *out, uint32_t cap, uint32_t *out_len);
int mpss_glink_decode_cmd(const uint8_t *in, uint32_t len,
			  struct mpss_glink_wire_cmd *out,
			  const uint8_t **payload_out, uint32_t *payload_len_out);
int mpss_glink_fifo_write(uint8_t *fifo, uint32_t fifo_size, uint32_t *head,
			  uint32_t tail, const uint8_t *src, uint32_t len);
int mpss_glink_fifo_read(const uint8_t *fifo, uint32_t fifo_size, uint32_t head,
			 uint32_t *tail, uint8_t *dst, uint32_t len);

/* Real QMI-over-QRTR transmit via discovered service table & GLINK TX callback. */
int mpss_qmi_send_over_qrtr(struct mpss_transport *t, uint32_t service_id,
			    uint32_t src_port, const uint8_t *qmi_msg, uint32_t qmi_len);

#endif /* VENICE_MPSS_TRANSPORT_H */
