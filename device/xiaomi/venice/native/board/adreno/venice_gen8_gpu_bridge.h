// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * SM8950 (Adreno Gen8 / gen8_14_0, chip_id 0x00080e00) bridge connecting
 * venice_adreno_state / venice_adreno_probe_core.h (Steps 1-18) to
 * iokit/Kernel/BoardGPU.cpp (HakiosGPU / HakiosGPUUserClient).
 */
#ifndef VENICE_GEN8_GPU_BRIDGE_H
#define VENICE_GEN8_GPU_BRIDGE_H

#if !defined(VENICE_ADRENO_PROBE_CORE_H)
#include "venice_adreno_probe_core.h"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if !defined(KERNEL)
#include <stdio.h>
#endif

/* ---- SM8950 Gen8 / BoardGPU constants ---- */
#define VENICE_GEN8_GPU_ADDRESSES_START    UINT64_C(0x20000000) /* above 0x00100000..0x00501000 fixed core IOVAs */
#define VENICE_GEN8_GPU_ADDRESSES_SIZE     UINT64_C(0xe0000000) /* [0x20000000, 0x100000000) */
#define VENICE_GEN8_GPU_ADDRESS_GRANULE    UINT64_C(0x10000)    /* 64 KiB allocation granule */
#define VENICE_GEN8_FREE_LIST_CAP          1024u

#define VENICE_GEN8_GMEM_BASE              UINT64_C(0x04000000)
#define VENICE_GEN8_GMEM_BYTES             (12ULL * 1024ULL * 1024ULL) /* 12 MiB GMEM (gen8_14_0) */
#define VENICE_GEN8_HIGHEST_BANK_BIT       16u
#define VENICE_GEN8_UBWC_SWIZZLE           6u
#define VENICE_GEN8_MACROTILE_MODE         1u
#define VENICE_GEN8_DEFAULT_FREQ_HZ        UINT64_C(222000000)  /* KGSL initial OPP 22 = 222 MHz */

#define VENICE_GEN8_CP_INDIRECT_BUFFER     0x3fu
#define VENICE_GEN8_GPU_TIMES              64u
#define VENICE_GEN8_SCRATCH_TIMES_OFF      0x400u

/* Stage-1 SMMU CB0 PTE permissions matching adreno.c */
#define VENICE_GEN8_PTE_UNPRIVILEGED       (UINT64_C(1) << 6)
#define VENICE_GEN8_PTE_READ_ONLY          (UINT64_C(1) << 7)
#define VENICE_GEN8_PTE_CORE               (VENICE_PTE_GMU | VENICE_GEN8_PTE_UNPRIVILEGED)

/* v110: per-mapping cacheability flag for hakios_gpu_map_ex / venice_gen8_gpu_map_ex */
#define HAKIOS_GPU_MAP_NC                  (1u << 0) /* Force NC (VENICE_PTE_GMU) e.g. direct-scanout scanoutPhys slots */
#define VENICE_GEN8_WB_TRACK_SLOTS         256u      /* fastsubmit-v1: WB BO dirty/clean & gpu_written range state slots */

struct venice_gen8_free_range {
	uint64_t start;
	uint64_t size;
};

struct venice_gen8_wb_bo_entry {
	uint64_t iova;
	uintptr_t host_va;
	uint64_t size;
	uint64_t dirty_lo;
	uint64_t dirty_hi;
	bool active;
	bool read_only;
	bool cpu_dirty;
	bool gpu_written;
};

struct venice_gen8_gpu_bridge {
	const struct venice_adreno_probe_ops *ops;
	struct venice_adreno_state *st;

	bool gpu_kept;
	bool gpu_exact;
	bool gpu_log;
	bool gx_lost;
	bool core_stuck;
	bool hwsched_mode;
	bool fast_submit;

	uint32_t gpu_va;
	uint32_t speed_bin;
	uint32_t highest_bank_bit;
	uint64_t core_hz;
	uint64_t gmem_base;
	uint64_t gmem_bytes;

	uint32_t gpu_fence;
	uint32_t gpu_timed;
	uint64_t gpu_ticks;
	uint32_t gpu_timed_count;
	uint32_t gpu_timed_by[7];
	uint64_t submit_begin_ns[VENICE_GEN8_GPU_TIMES];

	uint32_t rb_at;
	uint32_t rb_sent;

	struct venice_gen8_free_range free_ranges[VENICE_GEN8_FREE_LIST_CAP];
	uint32_t free_count;
	uint64_t va_used;
	uint64_t va_lost;
	uint32_t va_live;
	uint32_t va_holes;
	uint32_t va_refused;

	/* v106: IFPC lost-doorbell re-kick (r970 fence 2088, r971 fence 2600: no answer with gx_on=0) */
	uint64_t rw_progress_ns;   /* when the retired ts last moved, or the idle GPU was given work */
	uint32_t rw_progress_ts;   /* the retired ts seen then */
	uint32_t rw_kicks;         /* re-kicks for the ts now stalled */
	bool v109_report_dumped; /* v109: gmu_diag + hwsched dump done once at report why=no answer */
	uint32_t rw_total;         /* re-kicks this run */
	uint32_t rw_recovered;     /* stalls that moved on after a re-kick */
	uint32_t rw_busy_skips;    /* >45 ms frames skipped because GX is on and CP SOP > EOP */
	bool rw_stall_said;        /* the stall's state was put down once */

	/* v110: GMU2HOST fence-retirement IRQ (GIC ESPI #368 / INTID 4464) state */
	uint32_t smmu_wb_mode;
	volatile uint32_t irq_active;
	volatile uint32_t irq_storm_masked;
	volatile uint32_t irq_since_drain;
	uint32_t irq_storm_count;
	volatile uint64_t irq_count;
	volatile uint32_t irq_last_bits;
	void (*fence_wake_cb)(void *ctx);
	void *fence_wake_ctx;
	void (*spi_mask_cb)(uint32_t intid);
	void (*spi_unmask_cb)(uint32_t intid);
	uint64_t wb_bo_pages;
	uint64_t nc_bo_pages;

	/* fastsubmit-v1: SMMU dirty-PT & generation elision + WB BO dirty/clean/gpu_written tracker */
	uint64_t smmu_pt_flushes;
	uint64_t smmu_tlbi_issued;
	uint64_t smmu_tlbi_elided;
	uint64_t submit_smmu_elided;
	uint64_t done_fast_hits;
	uint32_t wb_track_count;
	bool wb_sync_pending;
	uint64_t wb_clean_calls;
	uint64_t wb_clean_bytes;
	uint64_t wb_elided_calls;
	uint64_t wb_elided_bytes;
	uint64_t wb_inval_calls;
	uint64_t wb_inval_bytes;
	struct venice_gen8_wb_bo_entry wb_bos[VENICE_GEN8_WB_TRACK_SLOTS];

	/* fastsubmit-v3/v10: non-destructive GX IFPC / Slumber screen-off sleep state */
	volatile uint32_t sleep_state; /* 0=AWAKE, 1=ASLEEP, 2=ENTERING, 3=EXITING */
	volatile uint32_t active_submits; /* fastsubmit-v7: Dekker submit-vs-sleep drain counter */
	volatile uint32_t sleep_epoch; /* monotonic epoch bumped on every sleep_state transition */
	volatile uint32_t wake_abort_req; /* rapid <50 ms wake preemption signal to enter_sleep */
	volatile uint32_t wake_retry_needed; /* latched on transient -16 exit_sleep so retry re-runs wake */
	bool gx_sleeping;
	bool sleep_gated_cbcr70;
	uint32_t sleep_saved_opp;
	uint32_t sleep_enter_count;
	uint32_t sleep_wake_count;
	uint32_t sleep_busy_aborts;
	uint32_t sleep_error_count;

	/* fastsubmit-v4: doorbell batching, DCVS governor state, concurrent rewake guard, UBWC info */
	uint64_t doorbells_batched;
	uint64_t doorbells_saved;
	volatile uint32_t rw_lock;
	uint32_t ubwc_cfg;
	struct venice_dcvs_ctrl dcvs;
};

#define VENICE_V106_REWAKE_NS       45000000ull /* 45 ms without the retired ts moving */
#define VENICE_V106_REWAKE_MAX      4u          /* re-kicks per stalled ts: 45/90/135/180 ms */

#define VENICE_GPU_SLEEP_AWAKE      0u
#define VENICE_GPU_SLEEP_ASLEEP     1u
#define VENICE_GPU_SLEEP_ENTERING   2u
#define VENICE_GPU_SLEEP_EXITING    3u

static inline bool
venice_gen8_gpu_bridge_init(struct venice_gen8_gpu_bridge *b,
    const struct venice_adreno_probe_ops *ops, struct venice_adreno_state *st,
    uint32_t speed_bin, uint64_t core_hz, uint32_t va_mode)
{
	bool hwsched_ok = (st != NULL && st->hwsched_ctx_live &&
	    st->v70_ctxq_va != 0u && st->v70_memstore_va != 0u && st->v70_ib_va != 0u);
	bool legacy_ok = (st != NULL && st->rb_va != 0u && st->scratch_va != 0u);
	if (b == NULL || ops == NULL || st == NULL || !st->active ||
	    !st->core_space_is_on || !st->cp_runs || st->hfi_broken ||
	    st->hfi_gpu_fault_seen || st->dma_retained || (!hwsched_ok && !legacy_ok) ||
	    st->smmu_va == 0u || st->gmu_va == 0u || (!hwsched_ok && !venice_gpu_reg_ready(ops, st))) {
		return false;
	}

	memset(b, 0, sizeof(*b));
	b->ops = ops;
	b->st = st;
	b->hwsched_mode = hwsched_ok;
	b->fast_submit = (ops->fast_submit != 0u) || st->fast_submit;
	st->fast_submit = b->fast_submit;
	b->gpu_exact = true;
	b->gpu_va = va_mode;
	b->speed_bin = speed_bin;
	b->highest_bank_bit = VENICE_GEN8_HIGHEST_BANK_BIT;
	b->core_hz = core_hz != 0u ? core_hz : VENICE_GEN8_DEFAULT_FREQ_HZ;
	b->gmem_base = VENICE_GEN8_GMEM_BASE;
	b->gmem_bytes = VENICE_GEN8_GMEM_BYTES;

	if (hwsched_ok) {
		/* Keep memstore sop/eop monotonic past the selftest fence. */
		b->gpu_fence = st->hwsched_last_ts;
		b->gpu_timed = st->hwsched_retired_ts;
	} else {
		b->rb_at = st->rb_wptr % VENICE_CORE_RB_WORDS;
		b->rb_sent = b->rb_at;
		/* Reset fence & timestamp slots inside the 4 KiB scratch page while preserving RB0 rptr shadow at [0..8). */
		memset((void *)(st->scratch_va + VENICE_CORE_SCRATCH_DONE_OFF), 0,
		    VENICE_CORE_SCRATCH_SIZE - VENICE_CORE_SCRATCH_DONE_OFF);
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, st->scratch_va, VENICE_CORE_SCRATCH_SIZE);
		}
	}

	b->free_ranges[0].start = VENICE_GEN8_GPU_ADDRESSES_START;
	b->free_ranges[0].size = VENICE_GEN8_GPU_ADDRESSES_SIZE;
	b->free_count = 1u;
	venice_smmu_reset_dirty_tracking(&st->core_smmu);
	st->core_smmu.tlbi_synced_gen = st->core_smmu.pt_tlbi_gen;
	b->smmu_wb_mode = st->smmu_wb_mode;
	if (b->smmu_wb_mode == 0u && (st->feature_flags & VENICE_ADRENO_F_SMMU_WB) != 0u) {
		b->smmu_wb_mode = 1u;
	}
	uint32_t init_opp = (st->current_opp >= 1u && st->current_opp <= 26u) ? st->current_opp : VENICE_DCVS_OPP_BOOT;
	uint32_t min_opp = (st->dcvs_min_opp >= 1u && st->dcvs_min_opp <= 26u) ? st->dcvs_min_opp : init_opp;
	uint32_t max_opp = (st->dcvs_max_opp >= 1u && st->dcvs_max_opp <= 26u) ? st->dcvs_max_opp : VENICE_DCVS_OPP_MAX_HW;
	venice_dcvs_init(&b->dcvs, ops->dcvs_mode, init_opp, min_opp, max_opp, ops->dcvs_therm);
	b->ubwc_cfg = ops->ubwc_cfg;

	b->gpu_kept = true;
	return true;
}

static inline bool
venice_gen8_gpu_sleeping(const struct venice_gen8_gpu_bridge *b)
{
	return b != NULL &&
	       (__atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE) != VENICE_GPU_SLEEP_AWAKE ||
	        b->gx_sleeping ||
	        (b->st != NULL && __atomic_load_n(&b->st->gx_sleeping, __ATOMIC_ACQUIRE) != 0u));
}

static inline bool
venice_gen8_gpu_waking(const struct venice_gen8_gpu_bridge *b)
{
	if (b == NULL) {
		return false;
	}
	uint32_t st = __atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE);
	return st == VENICE_GPU_SLEEP_EXITING ||
	       (st != VENICE_GPU_SLEEP_AWAKE &&
	        __atomic_load_n(&b->wake_abort_req, __ATOMIC_ACQUIRE) != 0u);
}

static inline uint32_t
venice_gen8_gpu_sleep_epoch(const struct venice_gen8_gpu_bridge *b)
{
	return b != NULL ? __atomic_load_n(&b->sleep_epoch, __ATOMIC_ACQUIRE) : 0u;
}

static inline void
venice_gen8_gpu_set_sleep_state(struct venice_gen8_gpu_bridge *b, uint32_t next)
{
	(void)__atomic_fetch_add(&b->sleep_epoch, 1u, __ATOMIC_SEQ_CST);
	__atomic_store_n(&b->sleep_state, next, __ATOMIC_SEQ_CST);
}

static inline void
venice_v106_reset_progress(struct venice_gen8_gpu_bridge *b, uint32_t ts, uint64_t now_ns)
{
	if (b == NULL) {
		return;
	}
	uint32_t spins = 0u;
	while (__atomic_exchange_n(&b->rw_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
		if (++spins > 2048u) {
			return;
		}
	}
	b->rw_progress_ns = now_ns;
	b->rw_progress_ts = ts;
	b->rw_kicks = 0u;
	b->rw_stall_said = false;
	__atomic_store_n(&b->rw_lock, 0u, __ATOMIC_RELEASE);
}

static inline bool
venice_gen8_gpu_hw_ready(const struct venice_gen8_gpu_bridge *b)
{
	return b != NULL && b->gpu_kept && !b->gx_lost && !b->core_stuck &&
	       b->st != NULL && b->st->active && b->st->core_space_is_on &&
	       !__atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE) &&
	       !b->st->hfi_broken && !b->st->hfi_gpu_fault_seen && !b->st->dma_retained &&
	       b->st->cp_runs &&
	       (b->st->gx_on || venice_gen8_gpu_sleeping(b) ||
	        __atomic_load_n(&b->wake_retry_needed, __ATOMIC_ACQUIRE) != 0u) &&
	       (!b->hwsched_mode || b->st->hwsched_ctx_live);
}

static inline bool
venice_gen8_gpu_ready(const struct venice_gen8_gpu_bridge *b)
{
	return venice_gen8_gpu_hw_ready(b) && b->st->gx_on && !venice_gen8_gpu_sleeping(b);
}

static inline bool
venice_gen8_gpu_parameter(const struct venice_gen8_gpu_bridge *b, uint32_t which, uint64_t *value)
{
	if (!venice_gen8_gpu_hw_ready(b) || value == NULL) {
		return false;
	}
	switch (which) {
	case 0x01u: /* MSM_PARAM_GPU_ID */
	case 0x08u: /* MSM_PARAM_PP_PGTABLE */
	case 0x09u: /* MSM_PARAM_FAULTS */
	case 0x0au: /* MSM_PARAM_SUSPENDS */
	case 0x11u: /* MSM_PARAM_RAYTRACING */
		*value = 0u;
		return true;
	case 0x02u: /* MSM_PARAM_GMEM_SIZE */
		*value = b->gmem_bytes;
		return true;
	case 0x03u: /* MSM_PARAM_CHIP_ID */
		*value = (uint64_t)VENICE_ADRENO_CHIP_ID | ((uint64_t)b->speed_bin << 32);
		return true;
	case 0x04u: /* MSM_PARAM_MAX_FREQ */
		*value = (b->st != NULL && b->st->current_core_hz != 0ULL) ? b->st->current_core_hz : b->core_hz;
		return true;
	case 0x05u: /* MSM_PARAM_TIMESTAMP */
		*value = (b->ops != NULL && b->ops->now_ns != NULL) ? b->ops->now_ns(b->ops->ctx) : 0u;
		return true;
	case 0x06u: /* MSM_PARAM_GMEM_PHYS_BASE */
		*value = b->gmem_base;
		return true;
	case 0x07u: /* MSM_PARAM_PRIORITIES */
		*value = 1u;
		return true;
	case 0x10u: /* MSM_PARAM_HIGHEST_BANK_BIT */
		*value = b->highest_bank_bit;
		return true;
	case 0x12u: /* MSM_PARAM_UBWC_SWIZZLE */
		*value = VENICE_GEN8_UBWC_SWIZZLE;
		return true;
	case 0x13u: /* MSM_PARAM_MACROTILE_MODE */
		*value = VENICE_GEN8_MACROTILE_MODE;
		return true;
	case VENICE_PARAM_UBWC_MODE:
		*value = VENICE_M261DB_UBWC_MODE;
		return true;
	case VENICE_PARAM_MIN_ACCESS_LEN:
		*value = VENICE_M261DB_MIN_ACCESS_LEN;
		return true;
	case VENICE_PARAM_GSL_UBWC_ENUM:
		*value = VENICE_M261DB_GSL_UBWC_ENUM;
		return true;
	case VENICE_PARAM_UBWC_RT_ENABLED:
		*value = 0u; /* Strictly gated off until live M261DB PM4 IB capture */
		return true;
	case 0x0eu: /* MSM_PARAM_VA_START */
	case 0x0fu: /* MSM_PARAM_VA_SIZE */
		if (b->gpu_va == 0u) {
			return false;
		}
		*value = (which == 0x0eu) ? VENICE_GEN8_GPU_ADDRESSES_START : VENICE_GEN8_GPU_ADDRESSES_SIZE;
		return true;
	default:
		return false;
	}
}

static inline uint64_t
venice_gen8_gpu_address_span(const struct venice_gen8_gpu_bridge *b, uint64_t size)
{
	uint64_t span = (size + (VENICE_GEN8_GPU_ADDRESS_GRANULE - 1u)) &
	    ~(VENICE_GEN8_GPU_ADDRESS_GRANULE - 1u);
	return (b->gpu_va >= 2u) ? (span + VENICE_GEN8_GPU_ADDRESS_GRANULE) : span;
}

static inline uint64_t
venice_gen8_gpu_address(struct venice_gen8_gpu_bridge *b, uint64_t size)
{
	if (!venice_gen8_gpu_hw_ready(b) || size == 0u || size > UINT64_MAX - 2u * VENICE_GEN8_GPU_ADDRESS_GRANULE) {
		if (b != NULL) {
			b->va_refused++;
		}
		return 0u;
	}
	uint64_t span = venice_gen8_gpu_address_span(b, size);
	for (uint32_t i = 0u; i < b->free_count; i++) {
		if (b->free_ranges[i].size >= span) {
			uint64_t addr = b->free_ranges[i].start;
			b->free_ranges[i].start += span;
			b->free_ranges[i].size -= span;
			if (b->free_ranges[i].size == 0u) {
				b->free_count--;
				if (i < b->free_count) {
					memmove(&b->free_ranges[i], &b->free_ranges[i + 1u],
					    (b->free_count - i) * sizeof(b->free_ranges[0]));
				}
			}
			b->va_used += span;
			b->va_live++;
			return addr;
		}
	}
	b->va_refused++;
	return 0u;
}

static inline void
venice_gen8_wb_bo_unregister_range(struct venice_gen8_gpu_bridge *b, uint64_t address, uint64_t size)
{
	if (b == NULL || b->wb_track_count == 0u || size == 0u) {
		return;
	}
	uint64_t end = (address <= UINT64_MAX - size) ? (address + size) : UINT64_MAX;
	for (uint32_t i = 0u; i < VENICE_GEN8_WB_TRACK_SLOTS && b->wb_track_count > 0u; i++) {
		struct venice_gen8_wb_bo_entry *e = &b->wb_bos[i];
		if (!e->active) {
			continue;
		}
		uint64_t e_end = (e->iova <= UINT64_MAX - e->size) ? (e->iova + e->size) : UINT64_MAX;
		if (e->iova < end && address < e_end) {
			memset(e, 0, sizeof(*e));
			b->wb_track_count--;
		}
	}
}

static inline void
venice_gen8_gpu_address_free(struct venice_gen8_gpu_bridge *b, uint64_t address, uint64_t size)
{
	if (b == NULL || size == 0u || size > UINT64_MAX - 2u * VENICE_GEN8_GPU_ADDRESS_GRANULE) {
		return;
	}
	uint64_t span = venice_gen8_gpu_address_span(b, size);
	venice_gen8_wb_bo_unregister_range(b, address, span);
	uint32_t at = 0u;
	while (at < b->free_count && b->free_ranges[at].start < address) {
		at++;
	}
	if ((at > 0u && b->free_ranges[at - 1u].start + b->free_ranges[at - 1u].size > address) ||
	    (at < b->free_count && address + span > b->free_ranges[at].start)) {
		return;
	}
	b->va_used -= span;
	b->va_live--;
	if (at > 0u && b->free_ranges[at - 1u].start + b->free_ranges[at - 1u].size == address) {
		b->free_ranges[at - 1u].size += span;
		if (at < b->free_count && address + span == b->free_ranges[at].start) {
			b->free_ranges[at - 1u].size += b->free_ranges[at].size;
			b->free_count--;
			if (at < b->free_count) {
				memmove(&b->free_ranges[at], &b->free_ranges[at + 1u],
				    (b->free_count - at) * sizeof(b->free_ranges[0]));
			}
		}
	} else if (at < b->free_count && address + span == b->free_ranges[at].start) {
		b->free_ranges[at].start = address;
		b->free_ranges[at].size += span;
	} else if (b->free_count < VENICE_GEN8_FREE_LIST_CAP) {
		if (at < b->free_count) {
			memmove(&b->free_ranges[at + 1u], &b->free_ranges[at],
			    (b->free_count - at) * sizeof(b->free_ranges[0]));
		}
		b->free_ranges[at].start = address;
		b->free_ranges[at].size = span;
		b->free_count++;
	} else {
		b->va_lost += span;
	}
	if (b->free_count > b->va_holes) {
		b->va_holes = b->free_count;
	}
}

static inline void
venice_gen8_gpu_space(const struct venice_gen8_gpu_bridge *b, uint64_t *used, uint32_t *live,
    uint64_t *largest, unsigned *holes, unsigned *most, uint64_t *lost, uint32_t *refused)
{
	uint64_t max_run = 0u;
	if (b != NULL) {
		for (uint32_t i = 0u; i < b->free_count; i++) {
			if (b->free_ranges[i].size > max_run) {
				max_run = b->free_ranges[i].size;
			}
		}
	}
	if (used != NULL) *used = b ? b->va_used : 0u;
	if (live != NULL) *live = b ? b->va_live : 0u;
	if (largest != NULL) *largest = max_run;
	if (holes != NULL) *holes = b ? (unsigned)b->free_count : 0u;
	if (most != NULL) *most = b ? (unsigned)b->va_holes : 0u;
	if (lost != NULL) *lost = b ? b->va_lost : 0u;
	if (refused != NULL) *refused = b ? b->va_refused : 0u;
}

static inline uint32_t
venice_gen8_gpu_smmu_wb_mode(const struct venice_gen8_gpu_bridge *b)
{
	if (b == NULL) {
		return 0u;
	}
	if (b->smmu_wb_mode != 0u) {
		return b->smmu_wb_mode;
	}
	if (b->st != NULL) {
		if (b->st->smmu_wb_mode != 0u) {
			return b->st->smmu_wb_mode;
		}
		if ((b->st->feature_flags & VENICE_ADRENO_F_SMMU_WB) != 0u) {
			return 1u;
		}
	}
	return 0u;
}

static inline uint64_t
venice_gen8_select_pte_attrs(uint32_t smmu_wb_mode, uint32_t feature_flags,
    bool read_only, uint32_t map_flags)
{
	uint64_t base = VENICE_PTE_GMU;
	bool force_nc = (map_flags & HAKIOS_GPU_MAP_NC) != 0u;
	if (!force_nc) {
		if (smmu_wb_mode == 2u || smmu_wb_mode == 1u ||
		    (feature_flags & VENICE_ADRENO_F_SMMU_WB) != 0u) {
			base = VENICE_PTE_CORE_WB;
		}
	}
	return base | VENICE_GEN8_PTE_UNPRIVILEGED | (read_only ? VENICE_GEN8_PTE_READ_ONLY : 0ULL);
}

static inline bool
venice_gen8_gpu_map_ex(struct venice_gen8_gpu_bridge *b, uint64_t address,
    uint64_t phys, bool read_only, uint32_t map_flags)
{
	if (!venice_gen8_gpu_hw_ready(b) || b->ops == NULL) {
		return false;
	}
	uint32_t wb_mode = venice_gen8_gpu_smmu_wb_mode(b);
	uint64_t attrs = venice_gen8_select_pte_attrs(wb_mode, b->st->feature_flags, read_only, map_flags);
	if (!venice_smmu_map_4k(b->ops, &b->st->core_smmu, address, phys, attrs)) {
		return false;
	}
	if ((attrs & VENICE_PTE_ATTR_WB) != 0ULL) {
		b->wb_bo_pages++;
	} else {
		b->nc_bo_pages++;
	}
	return true;
}

static inline bool
venice_gen8_gpu_map(struct venice_gen8_gpu_bridge *b, uint64_t address, uint64_t phys, bool read_only)
{
	return venice_gen8_gpu_map_ex(b, address, phys, read_only, 0u);
}

/*
 * v110: Lock-free hard-IRQ service for GMU2HOST HFI interrupt (GIC ESPI #368 / INTID 4464).
 * Safe in interrupt context: no locks, no allocations, no printf, no DBGQ pointer deref.
 * Clears MSGQ (bit 0) and DBGQ (bit 2) W1C status latch bits, guards against level-high
 * IRQ storms by temporarily masking INTID 4464 until venice_hfi_drain_msgq() completes,
 * and invokes the registered fence wakeup callback (IOLockWakeup).
 */
static inline void
venice_gmu_hfi_irq_service(struct venice_gen8_gpu_bridge *b)
{
	if (b == NULL || !__atomic_load_n(&b->irq_active, __ATOMIC_ACQUIRE) ||
	    b->ops == NULL || b->st == NULL || b->st->gmu_va == 0u ||
	    b->ops->rd32 == NULL || b->ops->wr32 == NULL) {
		return;
	}
	uint32_t intr = b->ops->rd32(b->ops->ctx, b->st->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO);
	uint32_t clr_mask = b->fast_submit ?
	    (VENICE_HFI_IRQ_MSGQ_MASK | VENICE_HFI_IRQ_DSPQ_MASK | VENICE_HFI_IRQ_DBGQ_MASK) :
	    (VENICE_HFI_IRQ_MSGQ_MASK | VENICE_HFI_IRQ_DBGQ_MASK);
	uint32_t clr = intr & clr_mask;
	uint32_t post_intr = intr;
	if (clr != 0u) {
		b->ops->wr32(b->ops->ctx, b->st->gmu_va + VENICE_GMU_GMU2HOST_INTR_CLR, clr);
		/* Posted-write flush readback ensures level-high INTID 4464 deasserts before GIC EOI. */
		post_intr = b->ops->rd32(b->ops->ctx, b->st->gmu_va + VENICE_GMU_GMU2HOST_INTR_INFO);
	}
	(void)__atomic_fetch_add(&b->irq_count, 1ULL, __ATOMIC_RELAXED);
	(void)__atomic_fetch_or(&b->irq_last_bits, intr, __ATOMIC_RELAXED);
	if (b->fast_submit && intr == VENICE_HFI_IRQ_DBGQ_MASK &&
	    (post_intr & VENICE_HFI_IRQ_DBGQ_MASK) == 0u) {
		/* Pure debug-queue trace notification cleared cleanly by W1C: mark 1 pending drain
		 * without waking fence waiters or escalating idle trace pings into a false storm. */
		uint32_t zero = 0u;
		(void)__atomic_compare_exchange_n(&b->irq_since_drain, &zero, 1u, false,
		    __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		return;
	}
	uint32_t limit = b->fast_submit ? VENICE_GMU_IRQ_STORM_LIMIT_FAST : VENICE_GMU_IRQ_STORM_LIMIT;
	uint32_t streak = __atomic_fetch_add(&b->irq_since_drain, 1u, __ATOMIC_RELAXED) + 1u;
	if (streak >= limit &&
	    __atomic_exchange_n(&b->irq_storm_masked, 1u, __ATOMIC_ACQ_REL) == 0u) {
		b->irq_storm_count++;
		if (b->spi_mask_cb != NULL) {
			b->spi_mask_cb(VENICE_GMU_HFI_INTID);
		}
	}
	if (b->fast_submit && intr == VENICE_HFI_IRQ_DBGQ_MASK) {
		/* Pure debug-queue trace notification: avoid false fence-waiter wakeup contention. */
		return;
	}
	void (*cb)(void *) = __atomic_load_n(&b->fence_wake_cb, __ATOMIC_ACQUIRE);
	if (cb != NULL) {
		cb(__atomic_load_n(&b->fence_wake_ctx, __ATOMIC_ACQUIRE));
	}
}

static inline void
venice_gmu_irq_after_drain(struct venice_gen8_gpu_bridge *b)
{
	if (b == NULL) {
		return;
	}
	__atomic_store_n(&b->irq_since_drain, 0u, __ATOMIC_RELEASE);
	if (__atomic_exchange_n(&b->irq_storm_masked, 0u, __ATOMIC_ACQ_REL) != 0u &&
	    __atomic_load_n(&b->irq_active, __ATOMIC_ACQUIRE) && b->spi_unmask_cb != NULL) {
		b->spi_unmask_cb(VENICE_GMU_HFI_INTID);
	}
}

static inline void
venice_gmu_irq_set_wake_cb(struct venice_gen8_gpu_bridge *b, void (*cb)(void *ctx), void *ctx)
{
	if (b == NULL) {
		return;
	}
	__atomic_store_n(&b->fence_wake_ctx, ctx, __ATOMIC_RELEASE);
	__atomic_store_n(&b->fence_wake_cb, cb, __ATOMIC_RELEASE);
}

static inline void
venice_gen8_gpu_mapped(struct venice_gen8_gpu_bridge *b)
{
	if (b == NULL || b->ops == NULL || b->st == NULL) {
		return;
	}
	struct venice_smmu_space *sp = &b->st->core_smmu;
	bool sleeping = venice_gen8_gpu_sleeping(b);
	bool can_tlbi = venice_gen8_gpu_hw_ready(b) && !sleeping &&
	    b->st->smmu_va != 0u && b->st->smmu_pages != 0u && b->st->smmu_page != 0u;
	if (b->fast_submit) {
		b->smmu_pt_flushes += venice_smmu_flush_dirty_tables(b->ops, sp);
		if (can_tlbi && !venice_gen8_gpu_sleeping(b)) {
			if (sp->pt_tlbi_gen != sp->tlbi_synced_gen) {
				if (venice_smmu_tlbi_cb(b->ops, b->st, VENICE_SMMU_CORE_CTX)) {
					sp->tlbi_synced_gen = sp->pt_tlbi_gen;
				}
				b->smmu_tlbi_issued++;
			} else {
				/* Pure 0 -> valid mappings: architectural ARM SMMU never caches invalid PTEs. */
				b->smmu_tlbi_elided++;
			}
		}
		return;
	}
	if (b->ops->cache_flush != NULL) {
		for (uint32_t i = 0u; i < sp->table_count; i++) {
			if (sp->tables[i].host_va != 0u &&
			    sp->tables[i].pt_state == VENICE_SMMU_PT_ACTIVE) {
				b->ops->cache_flush(b->ops->ctx, sp->tables[i].host_va, 4096u);
			}
		}
	}
	venice_smmu_reset_dirty_tracking(sp);
	if (can_tlbi && !venice_gen8_gpu_sleeping(b)) {
		if (venice_smmu_tlbi_cb(b->ops, b->st, VENICE_SMMU_CORE_CTX)) {
			sp->tlbi_synced_gen = sp->pt_tlbi_gen;
		}
	}
}

static inline bool
venice_gen8_smmu_unmap_4k(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint64_t iova, uintptr_t *l3_page_out)
{
	if (l3_page_out != NULL) {
		*l3_page_out = 0u;
	}
	if (sp == NULL || sp->table_count == 0u || (iova >> 39) != 0u || (iova & 4095u) != 0u ||
	    sp->tables[0].pt_state != VENICE_SMMU_PT_ACTIVE || sp->tables[0].host_va == 0u) {
		return false;
	}
	const uint64_t *l1 = (const uint64_t *)sp->tables[0].host_va;
	uint64_t e1 = l1[(iova >> 30) & 0x1ffu];
	if ((e1 & 1ULL) == 0ULL) {
		return true;
	}
	const uint64_t *l2 = (const uint64_t *)venice_smmu_find_table(sp, e1 & VENICE_PTE_ADDR_MASK);
	if (l2 == NULL) {
		return false;
	}
	uint64_t e2 = l2[(iova >> 21) & 0x1ffu];
	if ((e2 & 1ULL) == 0ULL) {
		return true;
	}
	uint64_t *l3 = (uint64_t *)venice_smmu_find_table(sp, e2 & VENICE_PTE_ADDR_MASK);
	if (l3 == NULL) {
		return false;
	}
	l3[(iova >> 12) & 0x1ffu] = 0ULL;
	if (l3_page_out != NULL) {
		*l3_page_out = (uintptr_t)l3;
	}
	(void)ops;
	/* Never unlink/free/reuse l3 here: caller must complete TLBIASID+TLBSYNC first. */
	return true;
}

static inline bool
venice_smmu_l3_is_empty(const uint64_t *l3)
{
	for (uint32_t i = 0u; i < 512u; i++) {
		if (l3[i] != 0ULL) {
			return false;
		}
	}
	return true;
}

/*
 * Unlink an all-zero L3 page table from L2 and move it to VENICE_SMMU_PT_PENDING.
 * It is NOT returned to the free-list until TLBIASID+TLBSYNC completes!
 * Never touches L1 (slot 0), L2, active non-empty L3, or secure CB3 tables.
 */
static inline bool
venice_gen8_smmu_detach_empty_l3_ex(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint64_t iova, bool fast_nb)
{
	if (ops == NULL || sp == NULL || sp->is_secure || sp->table_count == 0u ||
	    (iova >> 39) != 0u || sp->tables[0].pt_state != VENICE_SMMU_PT_ACTIVE ||
	    sp->tables[0].host_va == 0u) {
		return false;
	}
	const uint64_t *l1 = (const uint64_t *)sp->tables[0].host_va;
	uint64_t e1 = l1[(iova >> 30) & 0x1ffu];
	if ((e1 & 1ULL) == 0ULL) {
		return false;
	}
	uint32_t l2_idx = venice_smmu_find_table_idx(sp, e1 & VENICE_PTE_ADDR_MASK);
	if (l2_idx == UINT32_MAX || l2_idx == 0u) {
		return false;
	}
	uint64_t *l2 = (uint64_t *)sp->tables[l2_idx].host_va;
	uint32_t idx2 = (uint32_t)((iova >> 21) & 0x1ffu);
	uint64_t e2 = l2[idx2];
	if ((e2 & 3ULL) != VENICE_PTE_TABLE) {
		return false;
	}
	uint32_t l3_idx = venice_smmu_find_table_idx(sp, e2 & VENICE_PTE_ADDR_MASK);
	if (l3_idx == UINT32_MAX || l3_idx == 0u || l3_idx == l2_idx ||
	    l3_idx >= sp->table_count) {
		return false;
	}
	struct venice_smmu_table *t = &sp->tables[l3_idx];
	if (t->pt_state != VENICE_SMMU_PT_ACTIVE || t->pt_level != 3u ||
	    t->assigned_sec_pt || t->quarantined || t->host_va == 0u) {
		return false;
	}
	if (!venice_smmu_l3_is_empty((const uint64_t *)t->host_va)) {
		return false;
	}
	venice_smmu_clear_table_dirty(sp, l3_idx);
	l2[idx2] = 0ULL;
	venice_smmu_clear_table_dirty(sp, l2_idx);
	sp->last_l3_phys = 0ULL;
	sp->last_l3_idx = UINT32_MAX;
	uint32_t cslot = (uint32_t)((t->phys >> 12) ^ (t->phys >> 18)) & 63u;
	if (sp->pt_cache_idx[cslot] == (uint16_t)(l3_idx + 1u)) {
		sp->pt_cache_idx[cslot] = 0u;
	}
	t->pt_state = VENICE_SMMU_PT_PENDING;
	t->next_plus1 = (uint16_t)sp->pending_head_plus1;
	sp->pending_head_plus1 = l3_idx + 1u;
	if (sp->active_l3_count > 0u) {
		sp->active_l3_count--;
	}
	if (fast_nb) {
		venice_cache_flush_nb(ops, (uintptr_t)&l2[idx2], 8u);
	} else if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)l2, 4096u);
	}
	return true;
}

static inline bool
venice_gen8_smmu_detach_empty_l3(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint64_t iova)
{
	return venice_gen8_smmu_detach_empty_l3_ex(ops, sp, iova, false);
}

static inline void
venice_gen8_smmu_commit_pending(struct venice_smmu_space *sp)
{
	if (sp == NULL || sp->is_secure) {
		return;
	}
	while (sp->pending_head_plus1 != 0u) {
		uint32_t idx = sp->pending_head_plus1 - 1u;
		if (idx == 0u || idx >= sp->table_count) {
			sp->pending_head_plus1 = 0u;
			break;
		}
		struct venice_smmu_table *t = &sp->tables[idx];
		sp->pending_head_plus1 = t->next_plus1;
		t->next_plus1 = 0u;
		if (t->pt_state != VENICE_SMMU_PT_PENDING || t->pt_level != 3u ||
		    t->assigned_sec_pt || t->quarantined || t->host_va == 0u) {
			continue;
		}
		t->pt_state = VENICE_SMMU_PT_FREE;
		t->next_plus1 = (uint16_t)sp->free_head_plus1;
		sp->free_head_plus1 = idx + 1u;
		sp->free_table_count++;
		sp->reclaim_total++;
	}
}

static inline void
venice_gen8_smmu_quarantine_pending(struct venice_smmu_space *sp)
{
	if (sp == NULL) {
		return;
	}
	while (sp->pending_head_plus1 != 0u) {
		uint32_t idx = sp->pending_head_plus1 - 1u;
		if (idx == 0u || idx >= sp->table_count) {
			sp->pending_head_plus1 = 0u;
			break;
		}
		struct venice_smmu_table *t = &sp->tables[idx];
		sp->pending_head_plus1 = t->next_plus1;
		t->next_plus1 = 0u;
		t->quarantined = true;
		t->pt_state = VENICE_SMMU_PT_QUARANTINED;
	}
}

static inline bool
venice_gen8_gpu_unmap(struct venice_gen8_gpu_bridge *b, uint64_t address, uint64_t size)
{
	if (b == NULL || b->ops == NULL || b->st == NULL || (address & 4095u) != 0u) {
		return false;
	}
	if (size == 0u) {
		return true;
	}
	if (size > UINT64_MAX - 4095u) {
		return false;
	}
	uint64_t aligned = (size + 4095u) & ~4095u;
	if (address > UINT64_MAX - aligned) {
		return false;
	}
	venice_gen8_wb_bo_unregister_range(b, address, aligned);
	struct venice_smmu_space *sp = &b->st->core_smmu;
	bool live_smmu = venice_gen8_gpu_hw_ready(b) &&
	    b->st->smmu_va != 0u && b->st->smmu_pages != 0u && b->st->smmu_page != 0u;
	bool do_tlbi = live_smmu && !venice_gen8_gpu_sleeping(b);
	bool fast = b->fast_submit;
	uintptr_t last_l3 = 0u;
	uint64_t last_iova = 0u;
	uint32_t min_idx3 = 512u, max_idx3 = 0u;
	bool any_unmapped = false;
	for (uint64_t off = 0u; off < aligned; off += 4096u) {
		uintptr_t l3_va = 0u;
		uint64_t cur_va = address + off;
		if (fast && last_l3 != 0u && (cur_va >> 21) == (last_iova >> 21)) {
			/* Same 2 MiB L3 table: zero leaf PTE directly in O(1) without re-walking L1/L2. */
			uint32_t idx3 = (uint32_t)((cur_va >> 12) & 0x1ffu);
			((uint64_t *)last_l3)[idx3] = 0ULL;
			if (idx3 < min_idx3) min_idx3 = idx3;
			if (idx3 > max_idx3) max_idx3 = idx3;
			last_iova = cur_va;
			any_unmapped = true;
			continue;
		}
		if (venice_gen8_smmu_unmap_4k(b->ops, sp, cur_va, &l3_va) && l3_va != 0u) {
			any_unmapped = true;
			uint32_t idx3 = (uint32_t)((cur_va >> 12) & 0x1ffu);
			if (l3_va != last_l3) {
				if (last_l3 != 0u) {
					if (fast) {
						venice_cache_flush_nb(b->ops,
						    last_l3 + (uintptr_t)(min_idx3 * 8u),
						    (max_idx3 - min_idx3 + 1u) * 8u);
					} else if (b->ops->cache_flush != NULL) {
						b->ops->cache_flush(b->ops->ctx, last_l3, 4096u);
					}
					if (do_tlbi && !venice_gen8_gpu_sleeping(b)) {
						(void)venice_gen8_smmu_detach_empty_l3_ex(b->ops, sp, last_iova, fast);
					}
				}
				last_l3 = l3_va;
				last_iova = cur_va;
				min_idx3 = idx3;
				max_idx3 = idx3;
			} else {
				if (idx3 < min_idx3) min_idx3 = idx3;
				if (idx3 > max_idx3) max_idx3 = idx3;
			}
		}
	}
	if (last_l3 != 0u) {
		if (fast) {
			venice_cache_flush_nb(b->ops,
			    last_l3 + (uintptr_t)(min_idx3 * 8u),
			    (max_idx3 - min_idx3 + 1u) * 8u);
		} else if (b->ops->cache_flush != NULL) {
			b->ops->cache_flush(b->ops->ctx, last_l3, 4096u);
		}
		if (do_tlbi && !venice_gen8_gpu_sleeping(b)) {
			(void)venice_gen8_smmu_detach_empty_l3_ex(b->ops, sp, last_iova, fast);
		}
	}
	if (fast && any_unmapped) {
		/* Flush any pending map dirty lines as well before issuing unified TLBIASID+TLBSYNC. */
		b->smmu_pt_flushes += venice_smmu_flush_dirty_tables(b->ops, sp);
		venice_cache_sync(b->ops);
	}
	if (any_unmapped) {
		sp->pt_map_gen++;
		sp->pt_tlbi_gen++;
	}
	/* Defer SMMU TLBI while sleeping/draining: leave pt_tlbi_gen != tlbi_synced_gen for post-wake submit_inner. */
	if (!do_tlbi || venice_gen8_gpu_sleeping(b)) {
		return true;
	}
	uintptr_t cb0_off = (uintptr_t)(b->st->smmu_pages + VENICE_SMMU_CORE_CTX) * (uintptr_t)b->st->smmu_page;
	b->ops->wr32(b->ops->ctx, b->st->smmu_va + cb0_off + VENICE_SMMU_CB_TLBIASID, VENICE_SMMU_CORE_CTX);
	b->ops->wr32(b->ops->ctx, b->st->smmu_va + cb0_off + VENICE_SMMU_CB_TLBSYNC, 1u);
	if (!venice_adreno_wait_bits(b->ops,
	    b->st->smmu_va + cb0_off + VENICE_SMMU_CB_TLBSTATUS, 1u, 0u, 1000u, 10u)) {
		/* Never reuse pending L3 pages if TLBSYNC timed out. */
		venice_gen8_smmu_quarantine_pending(sp);
		venice_adreno_emit_line(b->ops, "VENICE-ADRENO: gpu_unmap tlbsync_timeout\n");
		return false;
	}
	/* Safe: TLBIASID+TLBSYNC completed, so pending all-zero L3 pages may enter the free-list. */
	venice_gen8_smmu_commit_pending(sp);
	sp->tlbi_synced_gen = sp->pt_tlbi_gen;
	b->smmu_tlbi_issued++;
	return true;
}

static inline void
venice_gen8_flush_range_64(const struct venice_adreno_probe_ops *ops,
    uintptr_t va, uint64_t size, bool clean_only, bool with_barrier)
{
	if (ops == NULL || size == 0ULL) {
		if (with_barrier) {
			venice_cache_sync(ops);
		}
		return;
	}
	const uint64_t max_chunk = UINT64_C(0x40000000); /* 1 GiB 64B-aligned chunks avoid 32-bit truncation */
	uint64_t rem = size;
	uintptr_t cur = va;
	while (rem > 0ULL) {
		uint32_t chunk = (rem > max_chunk) ? (uint32_t)max_chunk : (uint32_t)rem;
		if (clean_only) {
			venice_cache_clean_nb(ops, cur, chunk);
		} else {
			venice_cache_flush_nb(ops, cur, chunk);
		}
		cur += (uintptr_t)chunk;
		rem -= (uint64_t)chunk;
	}
	if (with_barrier) {
		venice_cache_sync(ops);
	}
}

static inline struct venice_gen8_wb_bo_entry *
venice_gen8_wb_bo_find_iova(struct venice_gen8_gpu_bridge *b, uint64_t iova)
{
	if (b == NULL || iova == 0ULL || b->wb_track_count == 0u) {
		return NULL;
	}
	uint32_t start = (uint32_t)((iova >> 16) ^ (iova >> 28)) & (VENICE_GEN8_WB_TRACK_SLOTS - 1u);
	for (uint32_t step = 0u; step < VENICE_GEN8_WB_TRACK_SLOTS; step++) {
		struct venice_gen8_wb_bo_entry *e = &b->wb_bos[(start + step) & (VENICE_GEN8_WB_TRACK_SLOTS - 1u)];
		if (e->active && e->iova == iova) {
			return e;
		}
	}
	return NULL;
}

static inline struct venice_gen8_wb_bo_entry *
venice_gen8_wb_bo_find_host_va(struct venice_gen8_gpu_bridge *b, uintptr_t host_va, uint64_t size)
{
	if (b == NULL || host_va == 0u || b->wb_track_count == 0u) {
		return NULL;
	}
	for (uint32_t i = 0u; i < VENICE_GEN8_WB_TRACK_SLOTS; i++) {
		struct venice_gen8_wb_bo_entry *e = &b->wb_bos[i];
		if (e->active && e->host_va == host_va && (size == 0ULL || size <= e->size)) {
			return e;
		}
	}
	return NULL;
}

static inline bool
venice_gen8_wb_bo_register(struct venice_gen8_gpu_bridge *b,
    uint64_t iova, uintptr_t host_va, uint64_t size, bool read_only)
{
	if (b == NULL || iova == 0ULL || host_va == 0u || size == 0ULL) {
		return false;
	}
	struct venice_gen8_wb_bo_entry *e = venice_gen8_wb_bo_find_iova(b, iova);
	if (e == NULL) {
		uint32_t start = (uint32_t)((iova >> 16) ^ (iova >> 28)) & (VENICE_GEN8_WB_TRACK_SLOTS - 1u);
		for (uint32_t step = 0u; step < VENICE_GEN8_WB_TRACK_SLOTS; step++) {
			struct venice_gen8_wb_bo_entry *cand = &b->wb_bos[(start + step) & (VENICE_GEN8_WB_TRACK_SLOTS - 1u)];
			if (!cand->active) {
				e = cand;
				b->wb_track_count++;
				break;
			}
		}
	}
	if (e == NULL) {
		return false;
	}
	e->iova = iova;
	e->host_va = host_va;
	e->size = size;
	e->dirty_lo = 0ULL;
	e->dirty_hi = size;
	e->active = true;
	e->read_only = read_only;
	e->cpu_dirty = true;
	e->gpu_written = false;
	return true;
}

static inline bool
venice_gen8_wb_bo_mark_dirty(struct venice_gen8_gpu_bridge *b,
    uint64_t iova, uint64_t offset, uint64_t length)
{
	struct venice_gen8_wb_bo_entry *e = venice_gen8_wb_bo_find_iova(b, iova);
	if (e == NULL || offset >= e->size) {
		return false;
	}
	if (length == 0ULL) {
		return true;
	}
	uint64_t hi = (length > e->size - offset) ? e->size : (offset + length);
	if (!e->cpu_dirty) {
		e->dirty_lo = offset;
		e->dirty_hi = hi;
		e->cpu_dirty = true;
	} else {
		if (offset < e->dirty_lo) e->dirty_lo = offset;
		if (hi > e->dirty_hi) e->dirty_hi = hi;
	}
	return true;
}

static inline bool
venice_gen8_wb_bo_prepare_gpu(struct venice_gen8_gpu_bridge *b, uint64_t iova, bool gpu_will_write)
{
	struct venice_gen8_wb_bo_entry *e = venice_gen8_wb_bo_find_iova(b, iova);
	if (e == NULL || b->ops == NULL) {
		return false;
	}
	if (!b->fast_submit) {
		venice_gen8_flush_range_64(b->ops, e->host_va, e->size, false, true);
		b->wb_clean_calls++;
		b->wb_clean_bytes += e->size;
		if (gpu_will_write && !e->read_only) {
			e->gpu_written = true;
		}
		return true;
	}
	if (e->cpu_dirty && e->dirty_hi > e->dirty_lo) {
		uint64_t lo = e->dirty_lo & ~UINT64_C(63);
		uint64_t max_aligned = (e->size <= UINT64_MAX - 63ULL) ? ((e->size + 63ULL) & ~UINT64_C(63)) : e->size;
		uint64_t hi = (e->dirty_hi <= UINT64_MAX - 63ULL) ? ((e->dirty_hi + 63ULL) & ~UINT64_C(63)) : e->dirty_hi;
		if (hi > max_aligned) {
			hi = max_aligned;
		}
		uint64_t len = (hi > lo) ? (hi - lo) : 0ULL;
		if (len > 0ULL) {
			venice_gen8_flush_range_64(b->ops, e->host_va + (uintptr_t)lo, len, true, false);
			b->wb_sync_pending = true;
			b->wb_clean_calls++;
			b->wb_clean_bytes += len;
		}
		e->cpu_dirty = false;
		e->dirty_lo = e->size;
		e->dirty_hi = 0ULL;
	} else {
		/* Clean/immutable WB texture, shader, AFSC, or glyph atlas: zero dc cvac across frames! */
		b->wb_elided_calls++;
		b->wb_elided_bytes += e->size;
	}
	if (gpu_will_write && !e->read_only) {
		e->gpu_written = true;
	}
	return true;
}

static inline bool
venice_gen8_wb_bo_prepare_cpu(struct venice_gen8_gpu_bridge *b, uint64_t iova)
{
	struct venice_gen8_wb_bo_entry *e = venice_gen8_wb_bo_find_iova(b, iova);
	if (e == NULL || b->ops == NULL) {
		return false;
	}
	if (!b->fast_submit) {
		venice_gen8_flush_range_64(b->ops, e->host_va, e->size, false, true);
		e->gpu_written = false;
		b->wb_inval_calls++;
		b->wb_inval_bytes += e->size;
		return true;
	}
	if (b->wb_sync_pending) {
		b->wb_sync_pending = false;
		venice_cache_sync(b->ops);
	}
	if (e->gpu_written) {
		/* Strict post-GPU invalidation (dc civac + dsb sy) so CPU never reads stale cache lines. */
		venice_gen8_flush_range_64(b->ops, e->host_va, e->size, false, true);
		e->gpu_written = false;
		b->wb_inval_calls++;
		b->wb_inval_bytes += e->size;
	}
	return true;
}

static inline void
venice_gen8_gpu_to_memory(struct venice_gen8_gpu_bridge *b, void *start, uint64_t size)
{
	if (b == NULL || b->ops == NULL) {
		return;
	}
	if (!b->fast_submit) {
		if (b->ops->cache_flush != NULL) {
			if (size == 0ULL) {
				b->ops->cache_flush(b->ops->ctx, (uintptr_t)start, 0u);
			} else {
				const uint64_t max_chunk = UINT64_C(0x40000000);
				uint64_t rem = size;
				uintptr_t cur = (uintptr_t)start;
				while (rem > 0ULL) {
					uint32_t chunk = (rem > max_chunk) ? (uint32_t)max_chunk : (uint32_t)rem;
					b->ops->cache_flush(b->ops->ctx, cur, chunk);
					cur += (uintptr_t)chunk;
					rem -= (uint64_t)chunk;
				}
			}
		}
		return;
	}
	if (start == NULL || size == 0ULL) {
		b->wb_sync_pending = false;
		if (b->ops->cache_barrier != NULL) {
			b->ops->cache_barrier(b->ops->ctx);
		} else if (b->ops->cache_flush != NULL) {
			b->ops->cache_flush(b->ops->ctx, (uintptr_t)start, 0u);
		}
		return;
	}
	struct venice_gen8_wb_bo_entry *tracked = venice_gen8_wb_bo_find_host_va(b, (uintptr_t)start, size);
	if (tracked != NULL) {
		if (tracked->gpu_written) {
			(void)venice_gen8_wb_bo_prepare_cpu(b, tracked->iova);
		} else {
			(void)venice_gen8_wb_bo_prepare_gpu(b, tracked->iova, false);
			if (b->wb_sync_pending) {
				b->wb_sync_pending = false;
				venice_cache_sync(b->ops);
			}
		}
		return;
	}
	venice_gen8_flush_range_64(b->ops, (uintptr_t)start, size, false, true);
}

static inline void
venice_gen8_rb_emit(struct venice_gen8_gpu_bridge *b, uint32_t word)
{
	uint32_t *rb = (uint32_t *)b->st->rb_va;
	rb[b->rb_at] = word;
	b->rb_at = (b->rb_at + 1u) % VENICE_CORE_RB_WORDS;
}

static inline void
venice_gen8_rb_cmd(struct venice_gen8_gpu_bridge *b, uint32_t opcode, uint32_t words)
{
	venice_gen8_rb_emit(b, venice_pm4_type7(opcode, words));
}

static inline bool
venice_gen8_rb_send(struct venice_gen8_gpu_bridge *b)
{
	if (b->ops->cache_flush != NULL) {
		if (b->rb_at >= b->rb_sent) {
			b->ops->cache_flush(b->ops->ctx,
			    b->st->rb_va + 4u * b->rb_sent, 4u * (b->rb_at - b->rb_sent));
		} else {
			b->ops->cache_flush(b->ops->ctx,
			    b->st->rb_va + 4u * b->rb_sent, 4u * (VENICE_CORE_RB_WORDS - b->rb_sent));
			if (b->rb_at > 0u) {
				b->ops->cache_flush(b->ops->ctx, b->st->rb_va, 4u * b->rb_at);
			}
		}
	}
	if (!venice_gen8_fenced_wr32(b->ops, b->st, VENICE_GPU_CP_RB_WPTR, b->rb_at)) {
		/* Hardware may have seen the write. Do not reuse this ring. */
		b->core_stuck = true;
		return false;
	}
	b->rb_sent = b->rb_at;
	b->st->rb_wptr = b->rb_at;
	return true;
}

static inline uint32_t
venice_gen8_gpu_read_done_fence_ex_opt(struct venice_gen8_gpu_bridge *b,
    bool have_target, uint32_t target_fence, bool allow_sleep_drain)
{
	if (!venice_gen8_gpu_hw_ready(b)) {
		return 0u;
	}
	uint32_t slp = __atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE);
	bool gx_slp = b->gx_sleeping || (__atomic_load_n(&b->st->gx_sleeping, __ATOMIC_ACQUIRE) != 0u);
	if (slp != 0u || gx_slp) {
		if (!allow_sleep_drain || gx_slp || slp != 2u) {
			return b->hwsched_mode
			    ? __atomic_load_n(&b->st->hwsched_retired_ts, __ATOMIC_ACQUIRE)
			    : 0u;
		}
	}
	if (b->hwsched_mode) {
		if (b->st->v70_memstore_va == 0u) {
			return 0u;
		}
		if (b->fast_submit) {
			/* Fast EOP check: invalidate only the single 64B cache line containing SOP/EOP (+0x00/+0x08). */
			venice_cache_flush_nb(b->ops, b->st->v70_memstore_va, 64u);
			venice_cache_sync(b->ops);
			const volatile uint32_t *ms = (const volatile uint32_t *)b->st->v70_memstore_va;
			uint32_t eop = ms[VENICE_MEMSTORE_EOP_OFF / 4u];
			__atomic_store_n(&b->st->hwsched_retired_ts, eop, __ATOMIC_RELEASE);
			uint32_t want = have_target ? target_fence : __atomic_load_n(&b->gpu_fence, __ATOMIC_ACQUIRE);
			bool target_met = ((int32_t)(eop - want) >= 0);
			uint32_t irq_pend = __atomic_load_n(&b->irq_since_drain, __ATOMIC_ACQUIRE);
			bool irq_on = (__atomic_load_n(&b->irq_active, __ATOMIC_ACQUIRE) != 0u);
			if (target_met && irq_on && irq_pend == 0u) {
				b->done_fast_hits++;
				return eop;
			}
			venice_hfi_drain_msgq(b->ops, b->st);
			venice_gmu_irq_after_drain(b);
			if (!target_met) {
				venice_cache_flush_nb(b->ops, b->st->v70_memstore_va, 64u);
				venice_cache_sync(b->ops);
				eop = ms[VENICE_MEMSTORE_EOP_OFF / 4u];
				__atomic_store_n(&b->st->hwsched_retired_ts, eop, __ATOMIC_RELEASE);
			}
			return eop;
		}
		venice_hfi_drain_msgq(b->ops, b->st);
		venice_gmu_irq_after_drain(b);
		if (b->ops != NULL && b->ops->cache_flush != NULL) {
			b->ops->cache_flush(b->ops->ctx, b->st->v70_memstore_va, 0x120u);
		}
		const volatile uint32_t *ms = (const volatile uint32_t *)b->st->v70_memstore_va;
		uint32_t eop = ms[VENICE_MEMSTORE_EOP_OFF / 4u];
		__atomic_store_n(&b->st->hwsched_retired_ts, eop, __ATOMIC_RELEASE);
		return eop;
	}
	if (b->st->scratch_va == 0u) {
		return 0u;
	}
	uintptr_t fence_va = b->st->scratch_va + VENICE_CORE_SCRATCH_DONE_OFF;
	if (b->ops != NULL && b->ops->cache_flush != NULL) {
		b->ops->cache_flush(b->ops->ctx, fence_va, 4u);
	}
	return *(volatile const uint32_t *)fence_va;
}

static inline uint32_t
venice_gen8_gpu_read_done_fence_ex(struct venice_gen8_gpu_bridge *b, bool have_target, uint32_t target_fence)
{
	return venice_gen8_gpu_read_done_fence_ex_opt(b, have_target, target_fence, false);
}

static inline uint32_t
venice_gen8_gpu_read_done_fence(struct venice_gen8_gpu_bridge *b)
{
	return venice_gen8_gpu_read_done_fence_ex(b, false, 0u);
}

static inline void
venice_gen8_gpu_account_done_at(struct venice_gen8_gpu_bridge *b, uint32_t done)
{
	if ((int32_t)(done - b->gpu_timed) <= 0) {
		return;
	}
	if ((uint32_t)(done - b->gpu_timed) > VENICE_GEN8_GPU_TIMES) {
		b->gpu_timed = done - VENICE_GEN8_GPU_TIMES;
	}
	uint64_t now_ns = (b->ops != NULL && b->ops->now_ns != NULL) ? b->ops->now_ns(b->ops->ctx) : 0u;
	while (b->gpu_timed != done) {
		uint32_t f = ++b->gpu_timed;
		uint32_t slot = f % VENICE_GEN8_GPU_TIMES;
		uint64_t begin_ns = b->submit_begin_ns[slot];
		if (f != 0u && now_ns >= begin_ns && begin_ns != 0u) {
			static const uint64_t under_us[6] = { 100u, 250u, 500u, 1000u, 2000u, 4000u };
			uint64_t us = (now_ns - begin_ns) / 1000u;
			uint64_t ticks_19m2 = (us * 192u) / 10u;
			unsigned by = 0u;
			while (by < 6u && us >= under_us[by]) {
				by++;
			}
			b->gpu_timed_by[by]++;
			b->gpu_ticks += ticks_19m2;
			b->gpu_timed_count++;
			venice_dcvs_note_retire_ns(&b->dcvs, now_ns - begin_ns);
		}
	}
}

static inline void
venice_gen8_gpu_account_done(struct venice_gen8_gpu_bridge *b)
{
	if (!venice_gen8_gpu_ready(b) || (!b->hwsched_mode && b->st->scratch_va == 0u)) {
		return;
	}
	uint32_t done = venice_gen8_gpu_ready(b)
	    ? venice_gen8_gpu_read_done_fence(b)
	    : (b->hwsched_mode ? __atomic_load_n(&b->st->hwsched_retired_ts, __ATOMIC_ACQUIRE) : 0u);
	venice_gen8_gpu_account_done_at(b, done);
}

static inline uint32_t
venice_v91_read_va_u32(const struct venice_gen8_gpu_bridge *b, uint64_t va)
{
	uint64_t pte = venice_smmu_lookup_pte(&b->st->core_smmu, va & ~UINT64_C(0xfff));
	if ((pte & 1ULL) == 0ULL) {
		return 0xdead0000u;
	}
	return b->ops->read_phys_u32(b->ops->ctx, (pte & VENICE_PTE_ADDR_MASK) | (va & 0xfffULL));
}

static inline uint32_t
venice_gen8_gpu_submit_inner(struct venice_gen8_gpu_bridge *b, const uint64_t *addresses,
    const uint32_t *words, uint32_t count)
{
	if (!venice_gen8_gpu_hw_ready(b) || addresses == NULL || words == NULL || count == 0u) {
		return 0u;
	}
	if (b->hwsched_mode) {
		if (count > 64u) {
			return 0u;
		}
		for (uint32_t i = 0u; i < count; i++) {
			if (addresses[i] == 0ULL || words[i] == 0u || words[i] > (UINT32_MAX / 4u)) {
				return 0u;
			}
		}
		if (b->fast_submit) {
			if (b->wb_sync_pending) {
				b->wb_sync_pending = false;
				venice_cache_sync(b->ops);
			}
			struct venice_smmu_space *sp = &b->st->core_smmu;
			if (sp->dirty_table_count == 0u && sp->pt_tlbi_gen == sp->tlbi_synced_gen) {
				b->submit_smmu_elided++;
			} else {
				if (sp->dirty_table_count != 0u) {
					b->smmu_pt_flushes += venice_smmu_flush_dirty_tables(b->ops, sp);
				}
				if (sp->pt_tlbi_gen != sp->tlbi_synced_gen &&
				    b->gpu_kept && b->st->core_space_is_on && b->st->smmu_va != 0u &&
				    b->st->smmu_pages != 0u && b->st->smmu_page != 0u) {
					if (venice_smmu_tlbi_cb(b->ops, b->st, VENICE_SMMU_CORE_CTX)) {
						sp->tlbi_synced_gen = sp->pt_tlbi_gen;
					}
					b->smmu_tlbi_issued++;
				}
			}
		} else if (b->st->core_smmu.pt_tlbi_gen != b->st->core_smmu.tlbi_synced_gen &&
		    b->gpu_kept && b->st->core_space_is_on && b->st->smmu_va != 0u &&
		    b->st->smmu_pages != 0u && b->st->smmu_page != 0u) {
			/* Flush deferred SMMU TLBI left pending by sleep-time unmap/map_ex. */
			if (venice_smmu_tlbi_cb(b->ops, b->st, VENICE_SMMU_CORE_CTX)) {
				b->st->core_smmu.tlbi_synced_gen = b->st->core_smmu.pt_tlbi_gen;
			}
			b->smmu_tlbi_issued++;
		}
		venice_gen8_gpu_account_done(b);
		if (b->gpu_fence == 1u && !b->st->pre_dump_done && b->ops->read_phys_u32 != NULL) {
			b->st->pre_dump_done = true;
			uint64_t scan_va = UINT64_C(0x20090000);
			uint32_t scan_n = words[0] < 256u ? words[0] : 256u;
			uint64_t ib0_va = addresses[0];
			for (uint32_t k = 0u; k + 2u < scan_n; k++) {
				uint64_t va = ib0_va + ((uint64_t)k * 4ULL);
				uint64_t pte_ib = venice_smmu_lookup_pte(&b->st->core_smmu, va & ~UINT64_C(0xfff));
				if ((pte_ib & 1ULL) == 0ULL) {
					continue;
				}
				uint32_t w0 = b->ops->read_phys_u32(b->ops->ctx, (pte_ib & VENICE_PTE_ADDR_MASK) | (va & 0xfffULL));
				if (w0 == 0x408c1704u) {
					uint64_t va2 = va + 8ULL;
					uint64_t pte2 = venice_smmu_lookup_pte(&b->st->core_smmu, va2 & ~UINT64_C(0xfff));
					if ((pte2 & 1ULL) != 0ULL) {
						uint32_t lo = b->ops->read_phys_u32(b->ops->ctx, (pte2 & VENICE_PTE_ADDR_MASK) | (va2 & 0xfffULL));
						if (lo != 0u) {
							scan_va = (uint64_t)lo;
							b->st->ib0_dst_va = scan_va;
						}
					}
					break;
				}
			}
			uint64_t pte_d = venice_smmu_lookup_pte(&b->st->core_smmu, scan_va & ~UINT64_C(0xfff));
			uint32_t dw[4] = {0};
			if ((pte_d & 1ULL) != 0ULL) {
				uint64_t pa = (pte_d & VENICE_PTE_ADDR_MASK) | (scan_va & 0xfffULL);
				for (uint32_t k = 0u; k < 4u; k++) {
					dw[k] = b->ops->read_phys_u32(b->ops->ctx, pa + (uint64_t)k * 4ULL);
				}
			}
			char pbuf[160];
			(void)snprintf(pbuf, sizeof(pbuf),
			    "VENICE-ADRENO: v90_pre ts=2 va=0x%llx pte=0x%llx dw=[%08x %08x %08x %08x]\n",
			    (unsigned long long)scan_va, (unsigned long long)pte_d,
			    dw[0], dw[1], dw[2], dw[3]);
			venice_adreno_emit_line(b->ops, pbuf);
		}
		uint64_t begin_ns = b->ops->now_ns != NULL ? b->ops->now_ns(b->ops->ctx) : 0u;
		uint32_t last_ts = 0u;
		uint32_t ib_bytes[64];
		for (uint32_t i = 0u; i < count; i++) {
			uint32_t next_ts = b->st->hwsched_last_ts + 1u + i;
			if (next_ts == 0u) {
				next_ts = 1u;
			}
			ib_bytes[i] = words[i] * 4u;
			b->st->last_ib0_va = addresses[i];
			b->st->last_ib0_dw = words[i];
			b->st->last_ib_ts = next_ts;
			uint32_t slot = b->st->recent_ib_idx & (VENICE_RECENT_IB_SLOTS - 1u);
			b->st->recent_ib[slot].va = addresses[i];
			b->st->recent_ib[slot].dw = words[i];
			b->st->recent_ib[slot].ts = next_ts;
			b->st->recent_ib_idx++;
		}
		uint32_t db_used = 0u;
		if (!venice_v86_hwsched_submit_batch(b->ops, b->st, addresses, ib_bytes, count, &last_ts, &db_used)) {
			b->core_stuck = true;
			char sbuf[128];
			(void)snprintf(sbuf, sizeof(sbuf),
			    "VENICE-ADRENO: v87_submit cid=%u ts=0 n_ibs=%u ib0_va=0x%llx ib0_dw=%u rc=0\n",
			    VENICE_HWSCHED_CTXT_ID, count,
			    (unsigned long long)addresses[0], words[0]);
			venice_adreno_emit_line(b->ops, sbuf);
			return 0u;
		}
		if (count > db_used) {
			b->doorbells_batched++;
			b->doorbells_saved += (uint64_t)(count - db_used);
		}
		venice_dcvs_note_submit(&b->dcvs, begin_ns);
		b->submit_begin_ns[last_ts % VENICE_GEN8_GPU_TIMES] = begin_ns;
		/* v106: an idle GPU given work starts the re-kick clock now, not at the last retire */
		uint32_t cur_ret = __atomic_load_n(&b->st->hwsched_retired_ts, __ATOMIC_ACQUIRE);
		if ((int32_t)(cur_ret - b->gpu_fence) >= 0) {
			venice_v106_reset_progress(b, cur_ret, begin_ns);
		}
		__atomic_store_n(&b->gpu_fence, last_ts, __ATOMIC_RELEASE);
		if (b->ops->log_all != 0u || last_ts <= 16u ||
		    (!b->fast_submit && (last_ts % 100u) == 0u)) {
			char sbuf[128];
			(void)snprintf(sbuf, sizeof(sbuf),
			    "VENICE-ADRENO: v87_submit cid=%u ts=%u n_ibs=%u ib0_va=0x%llx ib0_dw=%u rc=1\n",
			    VENICE_HWSCHED_CTXT_ID, last_ts, count,
			    (unsigned long long)addresses[0], words[0]);
			venice_adreno_emit_line(b->ops, sbuf);
		}
		if (b->ops->dump_ib && !b->st->ib0_dump_done && last_ts == 2u &&
		    b->ops->read_phys_u32 != NULL) {
			b->st->ib0_dump_done = true;
			uint32_t dump_n = words[0] < 256u ? words[0] : 256u;
			uint64_t ib0_va = addresses[0];
			for (uint32_t off = 0u; off < dump_n; off += 8u) {
				uint32_t dw[8] = {0};
				uint32_t cnt = (dump_n - off < 8u) ? (dump_n - off) : 8u;
				for (uint32_t k = 0u; k < cnt; k++) {
					uint64_t va = ib0_va + ((uint64_t)(off + k) * 4ULL);
					uint64_t pte = venice_smmu_lookup_pte(&b->st->core_smmu, va & ~UINT64_C(0xfff));
					if ((pte & 1ULL) != 0ULL) {
						uint64_t pa = (pte & VENICE_PTE_ADDR_MASK) | (va & 0xfffULL);
						dw[k] = b->ops->read_phys_u32(b->ops->ctx, pa);
					} else {
						dw[k] = 0xdead0000u;
					}
				}
				/* Capture RB_A2D_DEST_BUFFER_BASE (0x408c1704 +1/+2) for post-ts=2 DRAM check. */
				if (b->st->ib0_dst_va == 0ULL) {
					for (uint32_t k = 0u; k + 2u < cnt; k++) {
						if (dw[k] == 0x408c1704u) {
							b->st->ib0_dst_va = (uint64_t)dw[k + 2u];
						}
					}
				}
				char lbuf[160];
				(void)snprintf(lbuf, sizeof(lbuf),
				    "VENICE-ADRENO: v88_ib0[%03u]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
				    off, dw[0], dw[1], dw[2], dw[3], dw[4], dw[5], dw[6], dw[7]);
				venice_adreno_emit_line(b->ops, lbuf);
			}
		}
		if (b->ops->dump_ib && !b->st->gfx_dump_done && last_ts == 6u &&
		    b->ops->read_phys_u32 != NULL) {
			b->st->gfx_dump_done = true;
			uint64_t ib0_va = addresses[0];
			uint32_t scan_n = words[0] < 384u ? words[0] : 384u;
			uint64_t ib2_va = 0ULL;
			uint32_t ib2_dw = 0u;
			for (uint32_t k = 0u; k + 3u < scan_n; k++) {
				uint32_t w = venice_v91_read_va_u32(b, ib0_va + (uint64_t)k * 4ULL);
				if ((w & 0xffff0000u) == 0x70bf0000u) {
					uint32_t lo = venice_v91_read_va_u32(b, ib0_va + (uint64_t)(k + 1u) * 4ULL);
					uint32_t hi = venice_v91_read_va_u32(b, ib0_va + (uint64_t)(k + 2u) * 4ULL);
					ib2_dw = venice_v91_read_va_u32(b, ib0_va + (uint64_t)(k + 3u) * 4ULL);
					ib2_va = ((uint64_t)hi << 32) | (uint64_t)lo;
					break;
				}
			}
			/* Capture RB_MRT[0].BASE (0x8825) for 1-shot v91_dst_gfx readback. */
			if (ib2_va != 0ULL && ib2_dw != 0u) {
				uint32_t ib2_scan = ib2_dw < 512u ? ib2_dw : 512u;
				for (uint32_t k = 0u; k + 1u < ib2_scan; k++) {
					uint32_t w = venice_v91_read_va_u32(b, ib2_va + (uint64_t)k * 4ULL);
					if ((w >> 28) == 7u && ((w >> 16) & 0x7fu) == 0x43u) {
						k += (w & 0x7fffu);
					} else if (w == 0x00008825u) {
						uint32_t lo = venice_v91_read_va_u32(b, ib2_va + (uint64_t)(k + 1u) * 4ULL);
						if (lo != 0u) {
							b->st->gfx_dst_va = (uint64_t)lo;
							break;
						}
					}
				}
			}
		}
		return last_ts;
	}
	if (count > (VENICE_CORE_RB_WORDS - 6u) / 4u) {
		return 0u;
	}
	if (!venice_gpu_reg_ready(b->ops, b->st)) {
		b->gx_lost = true;
		venice_adreno_emit_line(b->ops, "VENICE-ADRENO: gpu_submit gx_lost=1\n");
		return 0u;
	}
	/* One empty slot is already reserved in room. Reject impossible
	 * counts above before entering the 2 second hardware wait. */
	uint32_t wanted = 4u * count + 4u + (b->gpu_exact ? 1u : 0u);
	uint32_t room = 0u;
	for (uint32_t i = 0u; i < 20000u; i++) {
		if (!venice_gpu_reg_ready(b->ops, b->st)) {
			b->gx_lost = true;
			venice_adreno_emit_line(b->ops, "VENICE-ADRENO: gpu_submit gx_lost_poll=1\n");
			return 0u;
		}
		uint32_t rptr = b->ops->rd32(b->ops->ctx, b->st->gpu_va + VENICE_GPU_CP_RB_RPTR) % VENICE_CORE_RB_WORDS;
		room = (rptr + VENICE_CORE_RB_WORDS - b->rb_at - 1u) % VENICE_CORE_RB_WORDS;
		if (room >= wanted) {
			break;
		}
		venice_adreno_wait_us(b->ops, 100u);
	}
	if (room < wanted) {
		return 0u;
	}

	venice_gen8_gpu_account_done(b);
	uint32_t next = b->gpu_fence + 1u;
	if (next == 0u) {
		next = 1u;
	}
	uint64_t begin_ns = b->ops->now_ns != NULL ? b->ops->now_ns(b->ops->ctx) : 0u;

	for (uint32_t i = 0u; i < count; i++) {
		venice_gen8_rb_cmd(b, VENICE_GEN8_CP_INDIRECT_BUFFER, 3u);
		venice_gen8_rb_emit(b, (uint32_t)addresses[i]);
		venice_gen8_rb_emit(b, (uint32_t)(addresses[i] >> 32));
		venice_gen8_rb_emit(b, words[i]);
	}
	if (b->gpu_exact) {
		venice_gen8_rb_cmd(b, VENICE_CP_WAIT_FOR_IDLE, 0u);
	}
	venice_gen8_rb_cmd(b, VENICE_CP_MEM_WRITE, 3u);
	venice_gen8_rb_emit(b, VENICE_CORE_SCRATCH_VA + VENICE_CORE_SCRATCH_DONE_OFF);
	venice_gen8_rb_emit(b, 0u);
	venice_gen8_rb_emit(b, next);

	if (!venice_gen8_rb_send(b)) {
		venice_adreno_emit_line(b->ops, "VENICE-ADRENO: gpu_submit fail=fenced_wptr_timeout\n");
		return 0u;
	}
	b->submit_begin_ns[next % VENICE_GEN8_GPU_TIMES] = begin_ns;
	__atomic_store_n(&b->gpu_fence, next, __ATOMIC_RELEASE);
	return next;
}

static inline uint32_t
venice_gen8_gpu_submit(struct venice_gen8_gpu_bridge *b, const uint64_t *addresses,
    const uint32_t *words, uint32_t count)
{
	if (b == NULL || b->st == NULL) {
		return 0u;
	}
	/* fastsubmit-v7: never enter submit while sleep/slumber transition is active or asleep. */
	if (__atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE) != 0u ||
	    b->gx_sleeping ||
	    __atomic_load_n(&b->st->gx_sleeping, __ATOMIC_ACQUIRE) != 0u) {
		return 0u;
	}
	/* Dekker SEQ_CST pair with venice_gen8_gpu_enter_sleep() setting sleep_state=2 -> reading active_submits. */
	(void)__atomic_fetch_add(&b->active_submits, 1u, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&b->sleep_state, __ATOMIC_SEQ_CST) != 0u ||
	    b->gx_sleeping ||
	    __atomic_load_n(&b->st->gx_sleeping, __ATOMIC_ACQUIRE) != 0u ||
	    !venice_gen8_gpu_hw_ready(b)) {
		(void)__atomic_fetch_sub(&b->active_submits, 1u, __ATOMIC_RELEASE);
		return 0u;
	}
	uint32_t fence = venice_gen8_gpu_submit_inner(b, addresses, words, count);
	(void)__atomic_fetch_sub(&b->active_submits, 1u, __ATOMIC_RELEASE);
	return fence;
}

/*
 * v106: IFPC lost-doorbell re-kick. r970 (fence 2088) and r971 (fence 2600, after ifpc=233128) both
 * ended with the last ISSUE_CMD in the ctxq, the retired ts one short, no GPU fault, and GX collapsed
 * (report: kept=1 gx_on=0) -- the GMU never woke the GPU for it. Here, from the fence poll: when work
 * is outstanding, the retired ts has not moved for 45 ms (x the re-kicks so far), the ctxq still holds
 * commands the GMU has not taken, no fault was seen and GX is off, the doorbell is rung again. At most
 * VENICE_V106_REWAKE_MAX times per stalled ts, all inside the 1 s BoardGPU.cpp gpuWait gives.
 */
static inline void
venice_v106_rewake_check(struct venice_gen8_gpu_bridge *b, uint32_t done)
{
	if (b->ops->now_ns == NULL || b->st->hfi_gpu_fault_seen || b->st->hfi_broken ||
	    __atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE) != 0u ||
	    b->gx_sleeping || __atomic_load_n(&b->st->gx_sleeping, __ATOMIC_ACQUIRE) != 0u) {
		return;
	}
	/* fastsubmit-v4: serialize concurrent gpuWaitUnlocked() callers so we never double-kick. */
	if (__atomic_exchange_n(&b->rw_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
		return;
	}
	uint64_t now = b->ops->now_ns(b->ops->ctx);
	if (done != b->rw_progress_ts || b->rw_progress_ns == 0u) {
		if (b->rw_kicks != 0u && done != b->rw_progress_ts) {
			b->rw_recovered++;
			char buf[128];
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: ifpc_rewake_ok ts=%u kicks=%u recovered=%u\n",
			    done, b->rw_kicks, b->rw_recovered);
			venice_adreno_emit_line(b->ops, buf);
		}
		b->rw_progress_ts = done;
		b->rw_progress_ns = now;
		b->rw_kicks = 0u;
		b->rw_stall_said = false;
		__atomic_store_n(&b->rw_lock, 0u, __ATOMIC_RELEASE);
		return;
	}
	if ((int32_t)(done - b->gpu_fence) >= 0 || b->rw_kicks >= VENICE_V106_REWAKE_MAX ||
	    now - b->rw_progress_ns < VENICE_V106_REWAKE_NS * (uint64_t)(b->rw_kicks + 1u)) {
		__atomic_store_n(&b->rw_lock, 0u, __ATOMIC_RELEASE);
		return;
	}
	bool gx = venice_gx_is_on(b->ops, b->st);
	uint32_t rptr = 0u, wptr = 0u;
	uint32_t sop = done;
	if (b->st->v70_memstore_va != 0u) {
		if (b->fast_submit) {
			venice_cache_flush_nb(b->ops, b->st->v70_memstore_va, 64u);
			venice_cache_sync(b->ops);
		} else if (b->ops->cache_flush != NULL) {
			b->ops->cache_flush(b->ops->ctx, b->st->v70_memstore_va, 64u);
		}
		const volatile uint32_t *ms = (const volatile uint32_t *)b->st->v70_memstore_va;
		sop = ms[VENICE_MEMSTORE_SOP_OFF / 4u];
	}
	if (gx) {
		/* GX is up (not in IFPC): never ring a doorbell. Suppress 45 ms log spam on normal
		 * multi-pass blur shaders (50..180 ms in r1356); emit diagnostic once only >= 225 ms. */
		b->rw_busy_skips++;
		if (!b->rw_stall_said && (now - b->rw_progress_ns) >= (5ULL * VENICE_V106_REWAKE_NS)) {
			b->rw_stall_said = true;
			(void)venice_v106_ctxq_state(b->ops, b->st, &rptr, &wptr);
			char buf[160];
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: ifpc_rewake skip=gx_on ts=%u sop=%u done=%u rptr=%u wptr=%u\n",
			    b->gpu_fence, sop, done, rptr, wptr);
			venice_adreno_emit_line(b->ops, buf);
		}
		__atomic_store_n(&b->rw_lock, 0u, __ATOMIC_RELEASE);
		return;
	}
	uint32_t raw = b->ops->rd32(b->ops->ctx, b->st->gmu_va + VENICE_GMU_HOST2GMU_INTR_RAW);
	bool kicked = venice_v106_hwsched_rekick(b->ops, b->st, &rptr, &wptr);
	if (!kicked) {
		if (!b->rw_stall_said) {
			b->rw_stall_said = true;
			char buf[160];
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: ifpc_rewake skip=ctxq_empty ts=%u done=%u rptr=%u wptr=%u raw=0x%x\n",
			    b->gpu_fence, done, rptr, wptr, raw);
			venice_adreno_emit_line(b->ops, buf);
		}
		__atomic_store_n(&b->rw_lock, 0u, __ATOMIC_RELEASE);
		return;
	}
	b->rw_kicks++;
	b->rw_total++;
	char buf[192];
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: ifpc_rewake ts=%u done=%u kick=%u/%u total=%u rptr=%u wptr=%u raw=0x%x stall_ms=%llu\n",
	    b->gpu_fence, done, b->rw_kicks, VENICE_V106_REWAKE_MAX, b->rw_total, rptr, wptr, raw,
	    (unsigned long long)((now - b->rw_progress_ns) / 1000000u));
	venice_adreno_emit_line(b->ops, buf);
	__atomic_store_n(&b->rw_lock, 0u, __ATOMIC_RELEASE);
}

static inline bool
venice_gen8_gpu_done(struct venice_gen8_gpu_bridge *b, uint32_t fence)
{
	if (b != NULL && b->hwsched_mode && b->st != NULL) {
		uint32_t slp = __atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE);
		bool gx_slp = b->gx_sleeping || (__atomic_load_n(&b->st->gx_sleeping, __ATOMIC_ACQUIRE) != 0u);
		if (slp != 0u || gx_slp) {
			if (!gx_slp && slp == 2u && b->st->v70_memstore_va != 0u && b->ops != NULL) {
				/* Sleep drain in progress: read EOP from system RAM memstore only (no GX MMIO, no rewake). */
				if (b->fast_submit) {
					venice_cache_flush_nb(b->ops, b->st->v70_memstore_va, 64u);
					venice_cache_sync(b->ops);
				} else if (b->ops->cache_flush != NULL) {
					b->ops->cache_flush(b->ops->ctx, b->st->v70_memstore_va, 0x120u);
				}
				const volatile uint32_t *ms = (const volatile uint32_t *)b->st->v70_memstore_va;
				uint32_t eop = ms[VENICE_MEMSTORE_EOP_OFF / 4u];
				uint32_t prev = __atomic_load_n(&b->st->hwsched_retired_ts, __ATOMIC_ACQUIRE);
				if ((int32_t)(eop - prev) > 0) {
					__atomic_store_n(&b->st->hwsched_retired_ts, eop, __ATOMIC_RELEASE);
				}
				return (int32_t)(eop - fence) >= 0;
			}
			uint32_t retired = __atomic_load_n(&b->st->hwsched_retired_ts, __ATOMIC_ACQUIRE);
			return (int32_t)(retired - fence) >= 0;
		}
		if (b->st->hfi_gpu_fault_seen && b->st->hwsched_retired_ts != 0u) {
			return (int32_t)(b->st->hwsched_retired_ts - fence) >= 0;
		}
	}
	if (!venice_gen8_gpu_ready(b) || (!b->hwsched_mode && b->st->scratch_va == 0u)) {
		return false;
	}
	uint32_t done = venice_gen8_gpu_read_done_fence_ex(b, true, fence);
	if (b->hwsched_mode) {
		venice_v106_rewake_check(b, done);
	}
	if (b->hwsched_mode && done >= 2u && !b->st->dst_dump_done && b->ops->read_phys_u32 != NULL) {
		uint64_t dst_va = b->st->ib0_dst_va != 0ULL ? b->st->ib0_dst_va : UINT64_C(0x20090000);
		uint64_t pte = venice_smmu_lookup_pte(&b->st->core_smmu, dst_va & ~UINT64_C(0xfff));
		uint32_t dw[4] = {0};
		b->st->dst_dump_done = true;
		if ((pte & 1ULL) != 0ULL) {
			uint64_t pa = (pte & VENICE_PTE_ADDR_MASK) | (dst_va & 0xfffULL);
			for (uint32_t k = 0u; k < 4u; k++) {
				dw[k] = b->ops->read_phys_u32(b->ops->ctx, pa + (uint64_t)k * 4ULL);
			}
		}
		char dbuf[160];
		(void)snprintf(dbuf, sizeof(dbuf),
		    "VENICE-ADRENO: v89_dst eop=%u va=0x%llx pte=0x%llx dw=[%08x %08x %08x %08x]\n",
		    done, (unsigned long long)dst_va, (unsigned long long)pte,
		    dw[0], dw[1], dw[2], dw[3]);
		venice_adreno_emit_line(b->ops, dbuf);
	}
	if (b->hwsched_mode && done >= 5u && !b->st->cs_dump_done && b->ops->read_phys_u32 != NULL) {
		uint64_t dst_va = b->st->ib0_dst_va != 0ULL ? b->st->ib0_dst_va : UINT64_C(0x20090000);
		uint64_t pte = venice_smmu_lookup_pte(&b->st->core_smmu, dst_va & ~UINT64_C(0xfff));
		uint32_t dw[4] = {0};
		b->st->cs_dump_done = true;
		if ((pte & 1ULL) != 0ULL) {
			uint64_t pa = (pte & VENICE_PTE_ADDR_MASK) | (dst_va & 0xfffULL);
			for (uint32_t k = 0u; k < 4u; k++) {
				dw[k] = b->ops->read_phys_u32(b->ops->ctx, pa + (uint64_t)k * 4ULL);
			}
		}
		char dbuf[160];
		(void)snprintf(dbuf, sizeof(dbuf),
		    "VENICE-ADRENO: v90_dst_cs eop=%u va=0x%llx pte=0x%llx dw=[%08x %08x %08x %08x]\n",
		    done, (unsigned long long)dst_va, (unsigned long long)pte,
		    dw[0], dw[1], dw[2], dw[3]);
		venice_adreno_emit_line(b->ops, dbuf);
	}
	if (b->hwsched_mode && done >= 6u && b->st->gfx_dst_va != 0ULL &&
	    b->ops->read_phys_u32 != NULL) {
		uint64_t dst_va = b->st->gfx_dst_va;
		b->st->gfx_dst_va = 0ULL; /* 1-shot */
		uint64_t pte = venice_smmu_lookup_pte(&b->st->core_smmu, dst_va & ~UINT64_C(0xfff));
		uint32_t dw[4] = {0};
		if ((pte & 1ULL) != 0ULL) {
			uint64_t pa = (pte & VENICE_PTE_ADDR_MASK) | (dst_va & 0xfffULL);
			for (uint32_t k = 0u; k < 4u; k++) {
				dw[k] = b->ops->read_phys_u32(b->ops->ctx, pa + (uint64_t)k * 4ULL);
			}
		}
		char dbuf[160];
		(void)snprintf(dbuf, sizeof(dbuf),
		    "VENICE-ADRENO: v91_dst_gfx eop=%u va=0x%llx pte=0x%llx dw=[%08x %08x %08x %08x]\n",
		    done, (unsigned long long)dst_va, (unsigned long long)pte,
		    dw[0], dw[1], dw[2], dw[3]);
		venice_adreno_emit_line(b->ops, dbuf);
	}
	bool ok = (int32_t)(done - fence) >= 0;
	if (ok) {
		if (b->fast_submit) {
			venice_gen8_gpu_account_done_at(b, done);
		} else {
			venice_gen8_gpu_account_done(b);
		}
	}
	return ok;
}

static inline uint32_t
venice_gen8_gpu_last(const struct venice_gen8_gpu_bridge *b)
{
	return b != NULL ? b->gpu_fence : 0u;
}

static inline void
venice_gen8_gpu_worked(struct venice_gen8_gpu_bridge *b, uint64_t *microseconds,
    uint32_t *submissions, uint32_t by[7])
{
	if (b == NULL) {
		if (microseconds != NULL) *microseconds = 0u;
		if (submissions != NULL) *submissions = 0u;
		if (by != NULL) memset(by, 0, 7u * sizeof(uint32_t));
		return;
	}
	venice_gen8_gpu_account_done(b);
	if (microseconds != NULL) {
		*microseconds = (b->gpu_ticks * 10u) / 192u;
	}
	if (submissions != NULL) {
		*submissions = b->gpu_timed_count;
	}
	if (by != NULL) {
		memcpy(by, b->gpu_timed_by, sizeof(b->gpu_timed_by));
	}
	memset(b->gpu_timed_by, 0, sizeof(b->gpu_timed_by));
	b->gpu_ticks = 0u;
	b->gpu_timed_count = 0u;
}

static inline void
venice_gen8_gpu_ib(const struct venice_gen8_gpu_bridge *b, uint64_t ib[2])
{
	if (ib == NULL) {
		return;
	}
	ib[0] = 0u;
	ib[1] = 0u;
	(void)b;
}

static inline void
venice_gen8_gpu_report(struct venice_gen8_gpu_bridge *b, const char *why)
{
	char buf[256];
	if (b == NULL || b->ops == NULL || b->st == NULL) {
		return;
	}
	uint32_t slp = __atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE);
	bool gx_slp = b->gx_sleeping || (__atomic_load_n(&b->st->gx_sleeping, __ATOMIC_ACQUIRE) != 0u);
	if (slp != 0u || gx_slp) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: report skipped=sleeping why=%s state=%u gx_sleep=%u fence=%u done=%u\n",
		    why ? why : "?", slp, gx_slp ? 1u : 0u,
		    __atomic_load_n(&b->gpu_fence, __ATOMIC_ACQUIRE),
		    __atomic_load_n(&b->st->hwsched_retired_ts, __ATOMIC_ACQUIRE));
		venice_adreno_emit_line(b->ops, buf);
		return;
	}
	if (!b->gpu_kept || !venice_gpu_reg_ready(b->ops, b->st)) {
		uint32_t rptr = 0u, wptr = 0u, raw = 0u;
		bool q = venice_v106_ctxq_state(b->ops, b->st, &rptr, &wptr);
		if (b->st->gmu_va != 0u && b->ops->rd32 != NULL) {
			raw = b->ops->rd32(b->ops->ctx, b->st->gmu_va + VENICE_GMU_HOST2GMU_INTR_RAW);
		}
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: report why=%s kept=%u gx_on=0 fence=%u done=%u ctxq=%u rptr=%u wptr=%u raw=0x%x rewake=%u/%u ok=%u\n",
		    why ? why : "?", b->gpu_kept ? 1u : 0u, b->gpu_fence, b->st->hwsched_retired_ts,
		    q ? 1u : 0u, rptr, wptr, raw, b->rw_kicks, b->rw_total, b->rw_recovered);
		venice_adreno_emit_line(b->ops, buf);
		/* v109: the stall's own GMU state, at the report (teardown may run with wait_hw=false) */
		if (!b->v109_report_dumped) {
			b->v109_report_dumped = true;
			venice_dump_gmu_diag(b->ops, b->st, "report");
			venice_v72_dump_hwsched_state(b->ops, b->st, 1u, "report");
		}
		return;
	}
	uintptr_t cb0_off = (uintptr_t)(b->st->smmu_pages + VENICE_SMMU_CORE_CTX) * (uintptr_t)b->st->smmu_page;
	uint32_t fsr = b->ops->rd32(b->ops->ctx, b->st->smmu_va + cb0_off + VENICE_SMMU_CB_FSR);
	uint64_t far = ((uint64_t)b->ops->rd32(b->ops->ctx, b->st->smmu_va + cb0_off + VENICE_SMMU_CB_FAR + 4u) << 32) |
	    b->ops->rd32(b->ops->ctx, b->st->smmu_va + cb0_off + VENICE_SMMU_CB_FAR);
	if ((fsr & VENICE_SMMU_FSR_FAULT_MASK) != 0u) {
		b->ops->wr32(b->ops->ctx, b->st->smmu_va + cb0_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_FSR_CLEAR_ALL);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: report why=%s fence=%u cb0_fsr=0x%x far=0x%llx gx_skipped=1\n",
		    why ? why : "?", b->gpu_fence, fsr, (unsigned long long)far);
		venice_adreno_emit_line(b->ops, buf);
		return;
	}
	uint32_t done = venice_gen8_gpu_ready(b)
	    ? venice_gen8_gpu_read_done_fence(b)
	    : (b->hwsched_mode ? __atomic_load_n(&b->st->hwsched_retired_ts, __ATOMIC_ACQUIRE) : 0u);
	uint32_t rptr = b->ops->rd32(b->ops->ctx, b->st->gpu_va + VENICE_GPU_CP_RB_RPTR);
	uint32_t rbbm = b->ops->rd32(b->ops->ctx, b->st->gpu_va + VENICE_GPU_RBBM_STATUS);
	uint32_t intr = b->ops->rd32(b->ops->ctx, b->st->gpu_va + VENICE_GPU_RBBM_INT_0_STATUS);
	uint32_t hwflt = 0u;
	if (!venice_gpu_wr32(b->ops, b->st, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE0)) {
		return;
	}
	bool fault_read = venice_gpu_rd32(b->ops, b->st, VENICE_GPU_CP_HW_FAULT_PIPE, &hwflt);
	if (!venice_gpu_wr32(b->ops, b->st, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(b->st)) ||
	    !fault_read) {
		return;
	}
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: report why=%s fence=%u done=%u rptr=%u wptr=%u rbbm=0x%x intr=0x%x hwflt=0x%x cb0_fsr=0x%x far=0x%llx\n",
	    why ? why : "?", b->gpu_fence, done, rptr, b->rb_at, rbbm, intr, hwflt, fsr, (unsigned long long)far);
	venice_adreno_emit_line(b->ops, buf);
}

static inline bool
venice_gen8_gpu_uses_gmu_dcvs_opp(const struct venice_gen8_gpu_bridge *b)
{
	return b != NULL && b->st != NULL &&
	       ((b->st->feature_flags & VENICE_ADRENO_F_MSG30_SKIP) != 0u ||
	        b->st->dcvs_mode != 0u);
}

static inline void
venice_gen8_gpu_hfi_wait_idle_and_drain(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	if (ops == NULL || st == NULL) {
		return;
	}
	for (uint32_t i = 0u; i < 500u; i++) {
		if (__atomic_load_n(&st->hfi_cmd_busy, __ATOMIC_ACQUIRE) == 0u &&
		    __atomic_load_n(&st->hfi_drain_busy, __ATOMIC_ACQUIRE) == 0u) {
			break;
		}
		venice_adreno_wait_us(ops, 100u);
	}
	venice_hfi_drain_msgq(ops, st);
}

static inline bool
venice_gen8_gpu_set_opp_sleep_path(struct venice_gen8_gpu_bridge *b, uint32_t opp)
{
	if (b == NULL || b->ops == NULL || b->st == NULL || opp < 1u || opp > 26u) {
		return false;
	}
	venice_gen8_gpu_hfi_wait_idle_and_drain(b->ops, b->st);
	uint32_t cmd[4] = { 0u, VENICE_HFI_PROP_INIT_OPP, 0u, opp };
	uint32_t err = UINT32_MAX;
	enum venice_hfi_cmd_status rc = venice_hfi_send_and_ack_status_ex(
	    b->ops, b->st, VENICE_HFI_MSG_SET_VALUE, cmd, 4u, &err, false, false);
	bool ok = (rc == VENICE_HFI_CMD_OK && err == 0u);
	if (ok) {
		b->st->current_opp = opp;
		b->st->current_core_hz = (uint64_t)venice_sm8950_opps[opp - 1u].freq_khz * 1000ULL;
	}
	char vbuf[144];
	(void)snprintf(vbuf, sizeof(vbuf),
	    "VENICE-ADRENO: gx_opp_set prop=%u idx=%u khz=%u ack=%u rc=%u err=0x%x\n",
	    VENICE_HFI_PROP_INIT_OPP, opp, venice_sm8950_opps[opp - 1u].freq_khz,
	    ok ? 1u : 0u, (uint32_t)rc, err);
	venice_adreno_emit_line(b->ops, vbuf);
	return ok;
}

static inline int
venice_gen8_gpu_enter_sleep(struct venice_gen8_gpu_bridge *b)
{
	if (b == NULL || b->ops == NULL || b->st == NULL || !b->gpu_kept || !b->hwsched_mode ||
	    !b->st->active || !b->st->hfi_started || b->st->gmu_va == 0u ||
	    b->gx_lost || b->core_stuck || b->st->hfi_broken || b->st->hfi_gpu_fault_seen ||
	    b->st->dma_retained || __atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE)) {
		return -19; /* ENODEV */
	}
	if (__atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE) == VENICE_GPU_SLEEP_ASLEEP && b->gx_sleeping) {
		return 0;
	}
	__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);
	uint32_t expected = VENICE_GPU_SLEEP_AWAKE;
	if (!__atomic_compare_exchange_n(&b->sleep_state, &expected, VENICE_GPU_SLEEP_ENTERING, false,
	    __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
		return (expected == VENICE_GPU_SLEEP_ASLEEP && b->gx_sleeping) ? 0 : -16; /* EBUSY */
	}
	__atomic_store_n(&b->wake_retry_needed, 0u, __ATOMIC_RELEASE);
	(void)__atomic_fetch_add(&b->sleep_epoch, 1u, __ATOMIC_SEQ_CST);

	/* fastsubmit-v5: pause runtime DCVS BEFORE waiting/entering GX Slumber. */
	venice_dcvs_set_paused(&b->dcvs, true);
	__atomic_store_n(&b->st->dcvs_paused, 1u, __ATOMIC_RELEASE);

	/* fastsubmit-v7: loop until active_submits == 0 AND all fences retired AND gpu_fence unchanged. */
	uint32_t target = 0u;
	uint32_t done = 0u;
	bool quiesced = false;
	for (uint32_t waited = 0u; waited < 5000u; waited++) {
		if (b->gx_lost || b->core_stuck || b->st->hfi_broken || b->st->hfi_gpu_fault_seen ||
		    __atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE)) {
			__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);
			venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_AWAKE);
			return -19;
		}
		if (__atomic_load_n(&b->wake_abort_req, __ATOMIC_ACQUIRE) != 0u) {
			break;
		}
		if (__atomic_load_n(&b->active_submits, __ATOMIC_SEQ_CST) != 0u) {
			venice_adreno_wait_us(b->ops, 100u);
			continue;
		}
		target = __atomic_load_n(&b->gpu_fence, __ATOMIC_ACQUIRE);
		done = venice_gen8_gpu_read_done_fence_ex_opt(b, true, target, true);
		if ((int32_t)(done - target) >= 0 &&
		    __atomic_load_n(&b->active_submits, __ATOMIC_SEQ_CST) == 0u &&
		    __atomic_load_n(&b->gpu_fence, __ATOMIC_ACQUIRE) == target &&
		    !b->st->hfi_broken && !b->st->hfi_gpu_fault_seen &&
		    !__atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE)) {
			quiesced = true;
			break;
		}
		venice_adreno_wait_us(b->ops, 100u);
	}
	if (!quiesced || __atomic_load_n(&b->wake_abort_req, __ATOMIC_ACQUIRE) != 0u) {
		b->sleep_busy_aborts++;
		venice_dcvs_set_paused(&b->dcvs, false);
		__atomic_store_n(&b->st->dcvs_paused, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);
		venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_AWAKE);
		return -16; /* EBUSY: in-flight submit, wake preemption, or GPU work did not retire */
	}

	uint32_t saved_opp = (b->dcvs.mode != 0u && b->dcvs.cur_opp >= 1u && b->dcvs.cur_opp <= 26u)
	    ? b->dcvs.cur_opp
	    : ((b->st->current_opp >= 1u && b->st->current_opp <= 26u)
	        ? b->st->current_opp
	        : ((b->ops->dcvs_level != 0u) ? b->ops->dcvs_level : VENICE_HFI_INIT_OPP_LEVEL));

	/* Block new submissions before dropping OPP/keepalive and entering IFPC sleep (or legacy slumber). */
	b->gx_sleeping = true;
	__atomic_store_n(&b->st->gx_sleeping, 1u, __ATOMIC_RELEASE);

	bool use_set108 = venice_gen8_gpu_uses_gmu_dcvs_opp(b);
	uint32_t sleep_opp = VENICE_HFI_INIT_OPP_LEVEL;
	uint32_t sleep_bus = VENICE_HFI_INIT_BUS_VOTE;
	if (use_set108) {
		sleep_opp = (b->dcvs.min_opp >= 1u && b->dcvs.min_opp <= 26u)
		    ? b->dcvs.min_opp : VENICE_HFI_INIT_OPP_LEVEL;
		if (saved_opp > sleep_opp) {
			bool dropped_opp = venice_gen8_gpu_set_opp_sleep_path(b, sleep_opp);
			if (b->st->hfi_broken || b->st->hfi_gpu_fault_seen ||
			    __atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE)) {
				b->gx_sleeping = false;
				__atomic_store_n(&b->st->gx_sleeping, 0u, __ATOMIC_RELEASE);
				__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);
				venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_AWAKE);
				return -19;
			}
			if (!dropped_opp) {
				b->sleep_error_count++;
				b->gx_sleeping = false;
				__atomic_store_n(&b->st->gx_sleeping, 0u, __ATOMIC_RELEASE);
				venice_dcvs_set_paused(&b->dcvs, false);
				__atomic_store_n(&b->st->dcvs_paused, 0u, __ATOMIC_RELEASE);
				__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);
				venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_AWAKE);
				return -16;
			}
		}
		bool was_oob_held = (b->st->oob_gx_held || b->st->oob_requested);
		if (was_oob_held) {
			(void)venice_gmu_oob_set(b->ops, b->st, 0u, false);
			b->st->oob_gx_held = false;
			b->st->oob_requested = false;
		}
		venice_gen8_gpu_hfi_wait_idle_and_drain(b->ops, b->st);
		/*
		 * SM8950 (gen8_14_0): DO NOT send VENICE_HFI_MSG_PREPARE_SLUMBER here — it shuts
		 * down GMU CM3's HFI command loop permanently until full GMU reboot (r1350).
		 * DO NOT clear PWR_CLK_REG or gate cbcr70; hardware IFPC collapses GX automatically
		 * once fences drain and INIT_OPP drops to sleep_opp.
		 */
		b->sleep_gated_cbcr70 = false;
		bool gx_off = false;
		if (b->st->cx_misc_va != 0u) {
			uintptr_t st_va = b->st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF;
			for (uint32_t i = 0u; i < 500u; i++) {
				uint32_t val = b->ops->rd32(b->ops->ctx, st_va);
				if (val != UINT32_MAX && (val & VENICE_CX_MISC_GX_STATUS_DOWN_MASK) != 0u) {
					gx_off = true;
					break;
				}
				if (__atomic_load_n(&b->wake_abort_req, __ATOMIC_ACQUIRE) != 0u) {
					break;
				}
				venice_adreno_wait_us(b->ops, 100u);
			}
		}
		b->sleep_saved_opp = saved_opp;
		b->st->gx_on = !gx_off;
		b->sleep_enter_count++;
		venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_ASLEEP);

		char sbuf[160];
		(void)snprintf(sbuf, sizeof(sbuf),
		    "VENICE-ADRENO: gx_sleep ok=1 fence=%u done=%u gx_off=%u gated=0 opp=%u sleep_opp=%u mode=ifpc\n",
		    target, done, gx_off ? 1u : 0u, b->sleep_saved_opp, sleep_opp);
		venice_adreno_emit_line(b->ops, sbuf);
		return 0;
	}

	venice_gen8_gpu_hfi_wait_idle_and_drain(b->ops, b->st);
	bool was_oob_held = (b->st->oob_gx_held || b->st->oob_requested);
	if (was_oob_held) {
		(void)venice_gmu_oob_set(b->ops, b->st, 0u, false);
		b->st->oob_gx_held = false;
		b->st->oob_requested = false;
	}
	bool cleared_pwrclk = false;
	if ((b->st->feature_flags & VENICE_ADRENO_F_PWRCLK_OFF) != 0u) {
		b->ops->wr32(b->ops->ctx, b->st->gmu_va + VENICE_GMU_GEN8_PWR_CLK_REG, 0u);
		cleared_pwrclk = true;
	}
	uint32_t slumber[3] = { 0u, sleep_bus, sleep_opp };
	uint32_t slumber_err = UINT32_MAX;
	bool ack = venice_hfi_send_and_ack(b->ops, b->st, VENICE_HFI_MSG_PREPARE_SLUMBER,
	    slumber, 3u, &slumber_err);
	if (!ack) {
		b->sleep_error_count++;
		if (cleared_pwrclk && !b->st->hfi_broken) {
			b->ops->wr32(b->ops->ctx, b->st->gmu_va + VENICE_GMU_GEN8_PWR_CLK_REG, 1u);
		}
		if (was_oob_held && !b->st->hfi_broken) {
			bool restored = venice_gmu_oob_set(b->ops, b->st, 0u, true);
			b->st->oob_gx_held = restored;
			b->st->oob_requested = restored;
		}
		b->gx_sleeping = false;
		__atomic_store_n(&b->st->gx_sleeping, 0u, __ATOMIC_RELEASE);
		if (!b->st->hfi_broken && !b->st->hfi_gpu_fault_seen &&
		    !__atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE)) {
			venice_dcvs_set_paused(&b->dcvs, false);
			__atomic_store_n(&b->st->dcvs_paused, 0u, __ATOMIC_RELEASE);
		}
		__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);
		venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_AWAKE);
		return -16;
	}

	bool slumber_idle = venice_adreno_wait_bits(b->ops, b->st->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS,
	    VENICE_GMU_BUSY_BIT, 0u, 1000u, 100u);

	b->sleep_gated_cbcr70 = false;
	if (slumber_idle && b->st->gx_poke_cbcr70_ours && b->st->gx_clkctl_va != 0u &&
	    venice_gpu_reg_ready(b->ops, b->st)) {
		uintptr_t branch = b->st->gx_clkctl_va + VENICE_GX_CLKCTL_CBCR70_OFF;
		uint32_t cbcr = b->ops->rd32(b->ops->ctx, branch);
		if (cbcr != UINT32_MAX && (cbcr & VENICE_CBCR_ENABLE) != 0u) {
			b->ops->wr32(b->ops->ctx, branch, cbcr & ~VENICE_CBCR_ENABLE);
			b->sleep_gated_cbcr70 = true;
		}
	}

	bool gx_off = false;
	if (b->st->cx_misc_va != 0u) {
		uintptr_t st_va = b->st->cx_misc_va + VENICE_CX_MISC_GFX_PWR_CLK_OFF;
		for (uint32_t i = 0u; i < 500u; i++) {
			uint32_t val = b->ops->rd32(b->ops->ctx, st_va);
			if (val != UINT32_MAX && (val & VENICE_CX_MISC_GX_STATUS_DOWN_MASK) != 0u) {
				gx_off = true;
				break;
			}
			if (__atomic_load_n(&b->wake_abort_req, __ATOMIC_ACQUIRE) != 0u) {
				break;
			}
			venice_adreno_wait_us(b->ops, 100u);
		}
	}
	b->sleep_saved_opp = saved_opp;
	b->st->gx_on = false;
	b->sleep_enter_count++;
	venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_ASLEEP);

	char sbuf[160];
	(void)snprintf(sbuf, sizeof(sbuf),
	    "VENICE-ADRENO: gx_sleep ok=1 fence=%u done=%u gx_off=%u gated=%u opp=%u sleep_opp=%u\n",
	    target, done, gx_off ? 1u : 0u, b->sleep_gated_cbcr70 ? 1u : 0u,
	    b->sleep_saved_opp, sleep_opp);
	venice_adreno_emit_line(b->ops, sbuf);
	return 0;
}

static inline int
venice_gen8_gpu_exit_sleep(struct venice_gen8_gpu_bridge *b)
{
	if (b == NULL || b->ops == NULL || b->st == NULL) {
		return -19;
	}
	uint32_t cur_st = __atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE);
	uint32_t retry_pend = __atomic_load_n(&b->wake_retry_needed, __ATOMIC_ACQUIRE);
	if (cur_st == VENICE_GPU_SLEEP_AWAKE && !b->gx_sleeping && retry_pend == 0u) {
		return 0;
	}
	if (cur_st == VENICE_GPU_SLEEP_ENTERING) {
		/* Rapid <50 ms sleep->wake preemption: signal enter_sleep to cut drain/poll short and wait. */
		__atomic_store_n(&b->wake_abort_req, 1u, __ATOMIC_SEQ_CST);
		for (uint32_t w = 0u; w < 1000u; w++) {
			cur_st = __atomic_load_n(&b->sleep_state, __ATOMIC_ACQUIRE);
			if (cur_st != VENICE_GPU_SLEEP_ENTERING) {
				break;
			}
			venice_adreno_wait_us(b->ops, 100u);
		}
		retry_pend = __atomic_load_n(&b->wake_retry_needed, __ATOMIC_ACQUIRE);
		if (cur_st == VENICE_GPU_SLEEP_AWAKE && !b->gx_sleeping && retry_pend == 0u) {
			__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);
			return 0;
		}
	}
	uint32_t expected = (cur_st == VENICE_GPU_SLEEP_AWAKE && (b->gx_sleeping || retry_pend != 0u))
	    ? VENICE_GPU_SLEEP_AWAKE : VENICE_GPU_SLEEP_ASLEEP;
	if (!__atomic_compare_exchange_n(&b->sleep_state, &expected, VENICE_GPU_SLEEP_EXITING, false,
	    __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
		retry_pend = __atomic_load_n(&b->wake_retry_needed, __ATOMIC_ACQUIRE);
		return (expected == VENICE_GPU_SLEEP_AWAKE && !b->gx_sleeping && retry_pend == 0u) ? 0 : -16;
	}
	(void)__atomic_fetch_add(&b->sleep_epoch, 1u, __ATOMIC_SEQ_CST);
	if (!b->st->active || b->st->gmu_va == 0u || b->st->hfi_broken ||
	    b->st->hfi_gpu_fault_seen || b->st->dma_retained ||
	    __atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE)) {
		b->gx_sleeping = false;
		__atomic_store_n(&b->st->gx_sleeping, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&b->wake_retry_needed, 0u, __ATOMIC_RELEASE);
		venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_AWAKE);
		return -19;
	}

	bool use_set108 = venice_gen8_gpu_uses_gmu_dcvs_opp(b);
	bool oob_ok = false;
	uint32_t opp = 0u;
	bool vote_ok = false;
	if (use_set108) {
		/*
		 * SM8950 (gen8_14_0): GMU CM3 HFI stays alive across IFPC sleep (no PREPARE_SLUMBER,
		 * no PWR_CLK_REG=0, no cbcr70 gate). Restore INIT_OPP via SET_VALUE(108) clamped to
		 * [min_opp .. min(cap_opp, boot OPP 20)], then pulse OOB_GPU_SET around gx_up wait.
		 */
		uint32_t saved_opp = (b->sleep_saved_opp >= 1u && b->sleep_saved_opp <= 26u)
		    ? b->sleep_saved_opp : VENICE_DCVS_OPP_BOOT;
		uint32_t min_opp = (b->dcvs.min_opp >= 1u && b->dcvs.min_opp <= 26u)
		    ? b->dcvs.min_opp : VENICE_HFI_INIT_OPP_LEVEL;
		uint32_t cap_opp = (b->dcvs.cap_opp >= 1u && b->dcvs.cap_opp <= 26u)
		    ? b->dcvs.cap_opp : VENICE_DCVS_OPP_MAX_HW;
		uint32_t hi = (cap_opp < VENICE_DCVS_OPP_BOOT) ? cap_opp : VENICE_DCVS_OPP_BOOT;
		if (hi < min_opp) {
			hi = min_opp;
		}
		opp = venice_dcvs_clamp_opp(saved_opp, min_opp, hi);
		vote_ok = venice_gen8_gpu_set_opp_sleep_path(b, opp);
		if (vote_ok && b->dcvs.mode != 0u) {
			b->dcvs.cur_opp = opp;
		}
		oob_ok = venice_gmu_oob_set(b->ops, b->st, 0u, true);
	} else {
		if ((b->st->feature_flags & VENICE_ADRENO_F_PWRCLK_OFF) != 0u) {
			b->ops->wr32(b->ops->ctx, b->st->gmu_va + VENICE_GMU_GEN8_PWR_CLK_REG, 1u);
		}
		oob_ok = venice_gmu_oob_set(b->ops, b->st, 0u, true);
		opp = (b->sleep_saved_opp != 0u) ? b->sleep_saved_opp : VENICE_HFI_INIT_OPP_LEVEL;
		if (oob_ok) {
			venice_gen8_gpu_hfi_wait_idle_and_drain(b->ops, b->st);
			vote_ok = venice_v87_dcvs_vote(b->ops, b->st, opp, NULL);
		}
	}
	bool gx_up = false;
	for (uint32_t i = 0u; i < 500u; i++) {
		if (venice_gx_is_on(b->ops, b->st)) {
			gx_up = true;
			break;
		}
		venice_adreno_wait_us(b->ops, 100u);
	}
	if (!use_set108 && gx_up && b->sleep_gated_cbcr70 && b->st->gx_clkctl_va != 0u) {
		uintptr_t branch = b->st->gx_clkctl_va + VENICE_GX_CLKCTL_CBCR70_OFF;
		uint32_t cbcr = b->ops->rd32(b->ops->ctx, branch);
		if (cbcr != UINT32_MAX) {
			b->ops->wr32(b->ops->ctx, branch, cbcr | VENICE_CBCR_ENABLE);
		}
		b->sleep_gated_cbcr70 = false;
	}
	if (oob_ok) {
		(void)venice_gmu_oob_set(b->ops, b->st, 0u, false);
	}
	b->st->oob_gx_held = false;
	b->st->oob_requested = false;
	b->st->gx_on = gx_up;

	b->gx_sleeping = false;
	__atomic_store_n(&b->st->gx_sleeping, 0u, __ATOMIC_RELEASE);
	venice_v106_reset_progress(b,
	    __atomic_load_n(&b->st->hwsched_retired_ts, __ATOMIC_ACQUIRE), 0ULL);
	b->sleep_wake_count++;
	__atomic_store_n(&b->wake_abort_req, 0u, __ATOMIC_RELEASE);

	int rc = (oob_ok && vote_ok && gx_up) ? 0 : -16;
	if (rc == 0) {
		__atomic_store_n(&b->wake_retry_needed, 0u, __ATOMIC_RELEASE);
		if (!b->st->hfi_broken && !b->st->hfi_gpu_fault_seen &&
		    !__atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE)) {
			/* fastsubmit-v5: resume runtime DCVS strictly AFTER HFI/CX/GX are restored. */
			venice_dcvs_set_paused(&b->dcvs, false);
			__atomic_store_n(&b->st->dcvs_paused, 0u, __ATOMIC_RELEASE);
		}
	} else {
		b->sleep_error_count++;
		if (b->st->hfi_broken || b->st->hfi_gpu_fault_seen ||
		    __atomic_load_n(&b->st->teardown_started, __ATOMIC_ACQUIRE)) {
			__atomic_store_n(&b->wake_retry_needed, 0u, __ATOMIC_RELEASE);
			rc = -19;
		} else {
			/* Preserve v6..v9 contract (gx_sleeping=0, sleep_state=AWAKE, dcvs_paused=1)
			 * while latching wake_retry_needed=1 so vsm_retry_gpu_sleep(sm, 0u) re-runs wake! */
			__atomic_store_n(&b->wake_retry_needed, 1u, __ATOMIC_RELEASE);
		}
	}
	venice_gen8_gpu_set_sleep_state(b, VENICE_GPU_SLEEP_AWAKE);
	char wbuf[160];
	(void)snprintf(wbuf, sizeof(wbuf),
	    "VENICE-ADRENO: gx_wake ok=%u oob=%u vote=%u gx_up=%u opp=%u via=%s wake_cnt=%u\n",
	    rc == 0 ? 1u : 0u, oob_ok ? 1u : 0u, vote_ok ? 1u : 0u, gx_up ? 1u : 0u,
	    opp, use_set108 ? "set108_ifpc" : "msg30", b->sleep_wake_count);
	venice_adreno_emit_line(b->ops, wbuf);
	return rc;
}

static inline void
venice_gen8_gpu_stop(struct venice_gen8_gpu_bridge *b)
{
	if (b == NULL || !b->gpu_kept) {
		return;
	}
	if (b->gx_sleeping) {
		(void)venice_gen8_gpu_exit_sleep(b);
	}
	uint32_t waited = 0u;
	while (!b->core_stuck && !b->gx_lost && b->gpu_fence != 0u && waited < 5000u && !venice_gen8_gpu_done(b, b->gpu_fence)) {
		venice_adreno_wait_us(b->ops, 100u);
		waited++;
	}
	b->core_stuck = b->core_stuck || (b->gpu_fence != 0u && !venice_gen8_gpu_done(b, b->gpu_fence));
	b->gpu_kept = false;
	if (b->hwsched_mode) {
		char rbuf[192];
		(void)snprintf(rbuf, sizeof(rbuf),
		    "VENICE-ADRENO: v106_rewake_stats total=%u recovered=%u stuck=%u v110_wb=%u wb_pg=%llu nc_pg=%llu irq=%llu storms=%u\n",
		    b->rw_total, b->rw_recovered, b->core_stuck ? 1u : 0u,
		    venice_gen8_gpu_smmu_wb_mode(b),
		    (unsigned long long)b->wb_bo_pages, (unsigned long long)b->nc_bo_pages,
		    (unsigned long long)__atomic_load_n(&b->irq_count, __ATOMIC_RELAXED),
		    b->irq_storm_count);
		venice_adreno_emit_line(b->ops, rbuf);
		if (b->fast_submit) {
			char fbuf[240];
			(void)snprintf(fbuf, sizeof(fbuf),
			    "VENICE-ADRENO: fastsubmit_v1 pt_fl=%llu tlbi=%llu/%llu sub_elide=%llu done_fast=%llu f2h_133=%u wb_cl=%llu/%llu wb_el=%llu/%llu wb_inv=%llu\n",
			    (unsigned long long)b->smmu_pt_flushes,
			    (unsigned long long)b->smmu_tlbi_issued,
			    (unsigned long long)b->smmu_tlbi_elided,
			    (unsigned long long)b->submit_smmu_elided,
			    (unsigned long long)b->done_fast_hits,
			    b->st != NULL ? b->st->ts_retire_f2h_count : 0u,
			    (unsigned long long)b->wb_clean_calls,
			    (unsigned long long)b->wb_clean_bytes,
			    (unsigned long long)b->wb_elided_calls,
			    (unsigned long long)b->wb_elided_bytes,
			    (unsigned long long)b->wb_inval_calls);
			venice_adreno_emit_line(b->ops, fbuf);
		}
		if (b->st != NULL) {
			char v4buf[256];
			(void)snprintf(v4buf, sizeof(v4buf),
			    "VENICE-ADRENO: fastsubmit_v4 dcvs=%u opp=[%u..%u] peak=%u low=%u up=%u dn=%u th=%u ok=%u retry=%u fail=%u db_batch=%llu db_save=%llu ubwc=%u/%u/rt=0\n",
			    b->dcvs.mode, b->dcvs.min_opp, b->dcvs.max_opp,
			    b->dcvs.peak_opp, b->dcvs.low_opp,
			    b->dcvs.up_votes, b->dcvs.down_votes, b->dcvs.therm_throttles,
			    b->dcvs.set_ok, b->dcvs.set_busy_retry, b->dcvs.set_fail,
			    (unsigned long long)b->doorbells_batched,
			    (unsigned long long)b->doorbells_saved,
			    VENICE_M261DB_UBWC_MODE, VENICE_M261DB_GSL_UBWC_ENUM);
			venice_adreno_emit_line(b->ops, v4buf);
		}
	}
	if (b->hwsched_mode && b->st != NULL) {
		venice_v86_hwsched_unreg_ctx(b->ops, b->st, !b->core_stuck && !b->gx_lost);
	}
	if (b->st != NULL && b->st->active) {
		(void)venice_adreno_teardown(b->ops, b->st, !b->core_stuck);
	}
}

#endif /* VENICE_GEN8_GPU_BRIDGE_H */
