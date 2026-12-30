// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Strictly read-only SM8950 (Venice / M261DB) UFSHCI 5.0 host controller
 * driver over SDB / UTRD mode (MEM_CFG=0).
 */
#ifndef HAKIOS_UFS5_HC_H
#define HAKIOS_UFS5_HC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ufs5_regs.h"
#include "ufs5_smmu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum single-command transfer (64 PRDT entries * 256 KiB ceiling, capped conservatively). */
#define UFS5_MAX_XFER_BYTES             (4u * 1024u * 1024u)
#define UFS5_HW_QUEUE_DEPTH             8u
#define UFS5_DMA_WS_MIN_BYTES           4096u
#define UFS5_DMA_WS_QD8_MIN_BYTES       0x4800u /* UTRL + UCD0 + scratch + UCD1..UCD7 */
#define UFS5_DMA_WS_QD8_BYTES           0x8000u /* 32 KiB (2 x 16 KiB XNU pages) */
#define UFS5_DMA_WS_UTRL_OFF            0u
#define UFS5_DMA_WS_UCD_OFF             1024u
#define UFS5_DMA_WS_SCRATCH_OFF         3072u
#define UFS5_DMA_WS_SCRATCH_LEN         1024u
#define UFS5_DMA_WS_UCD1_OFF            4096u

static inline size_t
ufs5_hc_slot_ucd_off(uint32_t slot)
{
	return (slot == 0u) ? (size_t)UFS5_DMA_WS_UCD_OFF :
	    (size_t)(UFS5_DMA_WS_UCD1_OFF + (slot - 1u) * UFS5_UCD_BYTES);
}

struct ufs5_link_info {
	uint32_t tx_gear;
	uint32_t rx_gear;
	uint32_t hs_series;
	uint32_t active_tx_lanes;
	uint32_t active_rx_lanes;
	uint32_t conn_tx_lanes;
	uint32_t conn_rx_lanes;
	uint32_t local_max_hs_gear;
	uint32_t peer_max_hs_gear;
	uint32_t pwr_mode;
	uint32_t tx_term;
	uint32_t rx_term;
	uint32_t hclkdiv;
	uint32_t sys1clk_1us;
	uint32_t err_mask;
};

struct ufs5_gear_result {
	bool attempted;
	bool already_max;
	bool upgraded;
	uint32_t target_gear;
	uint32_t target_series;
	uint32_t target_tx_lanes;
	uint32_t target_rx_lanes;
	uint32_t failed_step;
	int32_t rc;
	int32_t rollback_rc;
};

struct ufs5_dma_seg {
	void *va;       /* Optional in host/SG tests when caller manages VA cache ops */
	uint64_t pa;    /* 36-bit physical address (< UFS5_IOVA_LIMIT) */
	uint32_t len;   /* Byte length (1 .. UFS5_PRD_MAX_BYTES) */
};

struct ufs5_hc_slot {
	uint8_t utrd_stage[UFS5_UTRD_BYTES];
	uint8_t ucd_stage[UFS5_UCD_BYTES];
	uint8_t rsp_stage[UFS5_UCD_RESPONSE_LEN];
	struct ufs5_dma_seg chunk_segs_stage[UFS5_PRDT_MAX_ENTRIES];
	uint64_t ucd_pa;
	uint32_t last_stage;
	uint32_t last_ocs;
};

struct ufs5_ro_cmd {
	uint8_t lun;
	uint8_t opcode;
	uint8_t cdb_len;
	uint8_t cdb[16];
	uint32_t data_len;
	uint8_t sense[32];
	uint8_t sense_len;
	uint8_t scsi_status;
	uint8_t response_code;
	uint8_t ocs;
	uint32_t residual;
};

/*
 * Compile-time checked command initializer: guarantees at compile time that
 * only the 6 whitelisted read-only opcodes (and only SA=0x10 for 0x9E) can be
 * instantiated through this macro.
 */
#define UFS5_CMD_INIT_STATIC(cmd_ptr, lun_val, op_const, sa_const, cdb_len_val, data_len_val) \
	do { \
		UFS5_STATIC_ASSERT_RO_OPCODE(op_const); \
		_Static_assert(((unsigned)(op_const) != UFS5_SCSI_SERVICE_ACTION_IN_16) || \
		    ((unsigned)(sa_const) == UFS5_SCSI_SA_READ_CAPACITY_16), \
		    "SERVICE ACTION IN(16) only permits SA 0x10 READ CAPACITY(16)"); \
		struct ufs5_ro_cmd *_c = (cmd_ptr); \
		for (size_t _i = 0; _i < sizeof(*_c); _i++) { \
			((uint8_t *)_c)[_i] = 0; \
		} \
		_c->lun = (uint8_t)(lun_val); \
		_c->opcode = (uint8_t)(op_const); \
		_c->cdb_len = (uint8_t)(cdb_len_val); \
		_c->cdb[0] = (uint8_t)(op_const); \
		if ((unsigned)(op_const) == UFS5_SCSI_SERVICE_ACTION_IN_16) { \
			_c->cdb[1] = (uint8_t)(sa_const); \
		} \
		_c->data_len = (uint32_t)(data_len_val); \
	} while (0)

struct ufs5_hc_probe_info {
	uint32_t cap;
	uint32_t mcqcap;
	uint32_t ver;
	uint32_t hcddid;
	uint32_t hcpmid;
	uint32_t is;
	uint32_t ie;
	uint32_t hcs;
	uint32_t hce;
	uint64_t utrlba;
	uint32_t utrldbr;
	uint32_t utrlrsr;
	uint32_t utrlcnr;
	uint64_t utmrlba;
	uint32_t utmrldbr;
	uint32_t utmrlrsr;
	uint32_t mem_cfg;
	uint32_t nutrs;
	uint32_t nutmrs;
	bool handoff_ready;
};

struct ufs5_hc {
	uintptr_t mmio_base;
	uint64_t phys_base;
	uint32_t mmio_size;
	struct ufs5_smmu_ctx *smmu;

	/* 4096-byte (minimum) contiguous workspace holding UTRL + UCD0 + scratch */
	uint8_t *ws_va;
	uint64_t ws_pa;
	size_t ws_size;

	/*
	 * True when ws/bounce DMA memory is a non-cacheable Device-GRE mapping
	 * (ml_io_map_wcomb): cache maintenance becomes a plain barrier and ALL
	 * accesses to DMA memory use ufs5_dma_* (aligned volatile) helpers.
	 */
	bool dma_nc;

	/* Normal-RAM staging of slot-0 UTRD/UCD/response (keeps r180 ufs5_gpt.o offsets exact) */
	uint8_t utrd_stage[UFS5_UTRD_BYTES];
	uint8_t ucd_stage[UFS5_UCD_BYTES];
	uint8_t rsp_stage[UFS5_UCD_RESPONSE_LEN];

	/* Link Hibern8-exit diagnostics (ABL leaves UniPro in manual Hibern8) */
	uint32_t h8_exit_attempted;
	int32_t h8_exit_rc;
	uint32_t h8_uic_before;
	uint32_t h8_arg2;
	uint32_t h8_is;
	uint32_t h8_hcs;

	/* Device Active power-mode wakeup diagnostics (ABL puts w-LUN 0xD0 in PowerDown 0x30) */
	uint32_t pwr_wake_attempted;
	int32_t pwr_wake_rc;
	uint8_t pwr_wake_ocs;
	uint8_t pwr_wake_rsp0;
	uint8_t pwr_wake_rsp6;
	uint8_t pwr_wake_rsp7;
	uint16_t pwr_wake_dseg_len;
	uint8_t pwr_wake_rsp_raw[52];

	/* Saved pre-handoff ABL controller state for clean quiesce restore */
	struct ufs5_hc_probe_info probe;
	bool probed;
	bool switched_in;
	bool quiesced;
	uint64_t saved_utrlba;
	uint32_t saved_utrlrsr;
	uint32_t saved_utrlcnr;
	uint32_t saved_ie;
	uint8_t next_tag;

	/* LUN geometry learned via READ CAPACITY(10)/(16) */
	bool capacity_valid;
	uint32_t block_size;
	uint64_t total_blocks;
	char vendor[9];
	char product[17];
	char rev[5];

	/* Safety / audit counters */
	uint64_t ro_commands_ok;
	uint64_t refused_commands;

	/* Failure diagnostics captured before quiesce / restore */
	uint32_t last_stage;   /* 1=rsr_stop, 2=utrlba_rb, 3=rsr_start, 4=tur, 5=smmu_post, 6=exec_fatal, 7=exec_timeout, 8=exec_smmu, 9=exec_ocs */
	uint32_t last_is;
	uint32_t last_hcs;
	uint32_t last_dbr;
	uint32_t last_rsr;
	uint32_t last_cnr;
	uint32_t last_ahit;
	uint32_t last_ocs;
	uint32_t last_sgfsr;
	uint32_t last_sgfsynr1;
	uint32_t last_cb_fsr;
	uint64_t last_cb_far;
	uint8_t last_rsp0;
	uint8_t last_rsp1;
	uint8_t last_rsp2;
	uint8_t last_rsp3;
	uint8_t last_rsp6;
	uint8_t last_rsp7;
	uint8_t last_sense_key;
	uint8_t last_asc;
	uint8_t last_ascq;
	uint32_t last_residual;
	uint16_t last_dseg_len;
	uint8_t last_rsp_raw[52];

	/* TUR fallback diagnostics when initial TEST UNIT READY returns CHECK CONDITION */
	uint8_t tur_fallback_used;
	int32_t tur_last_rc;
	uint16_t tur_dseg_len;
	uint8_t tur_rsp_raw[52];

	/* Opt-in ufs5_fast=1 policy & audit counters */
	bool fast_mode;
	bool fast_recheck;
	uint64_t ro_verify_count;
	uint64_t smmu_check_count;

	/* Hardware-fenced write window (opt-in ufs5_rw=1, strictly LUN 0) */
	bool write_window_enabled;
	uint8_t write_window_lun;
	uint64_t write_first_lba;
	uint64_t write_end_lba;
	uint64_t rw_commands_ok;
	uint64_t rw_refused_commands;

	/* Multi-slot concurrent SDB state (QD up to UFS5_HW_QUEUE_DEPTH == 8) */
	uint32_t max_slots;
	uint32_t active_slot_mask;
	uint32_t multi_slot_peak;
	bool dma_coherent;
	uint64_t coh_data_skip_count;
	struct ufs5_link_info link_info;
	struct ufs5_gear_result gear_res;
	struct ufs5_hc_slot slots[UFS5_HW_QUEUE_DEPTH];
};

/* ABI safety: r180 ufs5_gpt.o reads capacity_valid (0xb35), block_size (0xb38), total_blocks (0xb40). */
_Static_assert(offsetof(struct ufs5_hc, capacity_valid) == 0xb35u,
    "struct ufs5_hc capacity_valid offset must match frozen r180 ufs5_gpt.o");
_Static_assert(offsetof(struct ufs5_hc, block_size) == 0xb38u,
    "struct ufs5_hc block_size offset must match frozen r180 ufs5_gpt.o");
_Static_assert(offsetof(struct ufs5_hc, total_blocks) == 0xb40u,
    "struct ufs5_hc total_blocks offset must match frozen r180 ufs5_gpt.o");

/* Verify 36-bit SM8950 IORT DMA eligibility and reserved window exclusion. */
bool ufs5_dma_addr_valid(uint64_t pa, size_t len, uint32_t align);

/* Runtime check of the strict 6-opcode read-only whitelist + CDB sanity. */
bool ufs5_hc_opcode_allowed_cdb(const uint8_t *cdb, uint8_t cdb_len, uint32_t data_len);

/* Validate an already-constructed read-only command descriptor before DMA. */
int ufs5_hc_validate_ro_cmd(const struct ufs5_ro_cmd *cmd);

/* Verify raw DMA-ready UTRD+UCD readback matches strict RO & JESD223E rules. */
int ufs5_hc_verify_dma_slot_ro_readback(const volatile uint8_t *utrd_v,
    const volatile uint8_t *ucd_v, uint8_t expected_len_cdb,
    uint32_t expected_data_len, uint32_t expected_nsegs);

/*
 * Non-destructive controller inspection (avoids clear-on-read 0x38..0x48).
 * Never writes MMIO or modifies ABL's UTRLBA/UTMRLBA state.
 */
int ufs5_hc_probe(struct ufs5_hc *hc, uintptr_t mmio_base, struct ufs5_hc_probe_info *out_info);

/*
 * Quiesce nothing belonging to ABL memory (never dereferences saved_utrlba),
 * temporarily install our 4 KiB UTRL+UCD0 workspace inside valid DMA memory,
 * and optionally run a Slot-0 TEST UNIT READY proof on LUN 0.
 */
int ufs5_hc_switch_in(struct ufs5_hc *hc, uintptr_t mmio_base,
    struct ufs5_smmu_ctx *smmu, void *ws_va, uint64_t ws_pa, size_t ws_size,
    bool run_tur_proof);

/*
 * Wait for active slot idle, clear only newly completed UTRLCNR bits, restore
 * ABL's exact UTRLBA/UTRLBAU/UTRLRSR/IE, and restore SMMU if modified.
 */
int ufs5_hc_quiesce(struct ufs5_hc *hc);

/*
 * Direct read-only command execution path. Enforces the 6-opcode whitelist,
 * reads back the DMA-ready UTRD+UPIU before ringing UTRLDBR, and rejects any
 * DD_OUT / UPIU write direction. Any non-whitelisted opcode returns -EPERM and
 * increments hc->refused_commands without touching hardware.
 */
int ufs5_hc_exec_ro_cmd(struct ufs5_hc *hc, struct ufs5_ro_cmd *cmd,
    const struct ufs5_dma_seg *segs, size_t nsegs);

/* Convenience strictly read-only SCSI helpers (each gated compile+runtime). */
int ufs5_hc_test_unit_ready(struct ufs5_hc *hc, uint8_t lun);
int ufs5_hc_inquiry(struct ufs5_hc *hc, uint8_t lun, uint8_t *out_buf, size_t out_len);
int ufs5_hc_read_capacity10(struct ufs5_hc *hc, uint8_t lun, uint64_t *out_blocks,
    uint32_t *out_block_size);
int ufs5_hc_read_capacity16(struct ufs5_hc *hc, uint8_t lun, uint64_t *out_blocks,
    uint32_t *out_block_size);

/*
 * Read 4096-byte logical blocks from LUN into caller scatter-gather segments
 * or contiguous DMA buffer. Selects READ(10) (0x28) when LBA fits 32 bits
 * unless force_read16 is true, otherwise uses READ(16) (0x88).
 */
int ufs5_hc_read_blocks_sg(struct ufs5_hc *hc, uint8_t lun, uint64_t lba,
    uint32_t block_count, const struct ufs5_dma_seg *segs, size_t nsegs,
    bool force_read16);
int ufs5_hc_read_blocks_contig(struct ufs5_hc *hc, uint8_t lun, uint64_t lba,
    uint32_t block_count, void *buf_va, uint64_t buf_pa, bool force_read16);

/*
 * Arm only the configured HKLOGV01 window (M261DB LUN 0, half-open LBA
 * range [abs_first_lba, abs_end_lba)). All WRITE(10)/(16) and SYNCHRONIZE
 * CACHE(10) commands are refused with -EROFS unless armed and strictly in bounds.
 */
int ufs5_hc_set_write_window(struct ufs5_hc *hc, uint8_t lun,
    uint64_t abs_first_lba, uint64_t abs_end_lba);

/*
 * Write 4096-byte logical blocks to LUN 0 within the armed write window using
 * WRITE(10) (0x2A) or WRITE(16) (0x8A), cleaning outbound D-cache before DMA.
 */
int ufs5_hc_write_blocks_sg(struct ufs5_hc *hc, uint8_t lun, uint64_t lba,
    uint32_t block_count, const struct ufs5_dma_seg *segs, size_t nsegs,
    bool force_write16);
int ufs5_hc_write_blocks_contig(struct ufs5_hc *hc, uint8_t lun, uint64_t lba,
    uint32_t block_count, const void *buf_va, uint64_t buf_pa, bool force_write16);

/* Flush volatile device write cache on LUN 0 via SYNCHRONIZE CACHE(10) (0x35). */
int ufs5_hc_sync_cache10(struct ufs5_hc *hc, uint8_t lun);

/* Multi-slot concurrent SDB helpers (slot in [0, hc->max_slots)). */
int ufs5_hc_set_slot_ucd_pa(struct ufs5_hc *hc, uint32_t slot, uint64_t ucd_pa);
int ufs5_hc_exec_ro_cmd_slot(struct ufs5_hc *hc, uint32_t slot,
    struct ufs5_ro_cmd *cmd, const struct ufs5_dma_seg *segs, size_t nsegs);
int ufs5_hc_read_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t block_count, const struct ufs5_dma_seg *segs,
    size_t nsegs, bool force_read16);
int ufs5_hc_write_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t block_count, const struct ufs5_dma_seg *segs,
    size_t nsegs, bool force_write16);
int ufs5_hc_sync_cache10_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun);

/* UniPro DME attribute access (JESD223E UIC commands 0x01/0x03/0x02). */
int ufs5_hc_dme_get(struct ufs5_hc *hc, uint16_t mib_attr, uint16_t gen_sel,
    uint32_t *out_val);
int ufs5_hc_dme_peer_get(struct ufs5_hc *hc, uint16_t mib_attr, uint16_t gen_sel,
    uint32_t *out_val);
int ufs5_hc_dme_set(struct ufs5_hc *hc, uint16_t mib_attr, uint16_t gen_sel,
    uint32_t val);

/* Read-only UniPro link gear/lane/clock probe and opt-in max HS-Gear upgrade. */
int ufs5_hc_link_probe(struct ufs5_hc *hc, struct ufs5_link_info *out);
int ufs5_hc_gear_upgrade_max(struct ufs5_hc *hc,
    const struct ufs5_link_info *before, struct ufs5_link_info *after,
    struct ufs5_gear_result *res);

/*
 * Boot-time read-only multi-block CRC32 coherency self-test on private High-RAM.
 * Enables hc->dma_coherent ONLY if all poison-dirty reads match the cache-flushed
 * reference buffer byte-for-byte; otherwise forces hc->dma_coherent=false.
 */
int ufs5_hc_coherent_selftest(struct ufs5_hc *hc, uint8_t lun, uint64_t abs_lba,
    uint32_t blocks, void *test_va, const struct ufs5_dma_seg *test_segs,
    size_t test_nsegs, void *ref_va, uint32_t *out_ref_crc,
    uint32_t *out_got_crc);

static inline void
ufs5_hc_set_fast_mode(struct ufs5_hc *hc, bool enabled)
{
	if (hc != NULL) {
		hc->fast_mode = enabled;
	}
}

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_UFS5_HC_H */
