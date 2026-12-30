/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure, host-testable scheduling, coherence, memory-pressure, and telemetry helpers for
 * drivers/xnu-venice-boardgpu-v7 (Row 1104, BoardGPU.cpo).
 */
#ifndef BOARDGPU_POLICY_H
#define BOARDGPU_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if !defined(KERNEL)
#include <stdio.h>
#endif
#include <string.h>

#define BOARDGPU_MAP_NC                (1u << 0)
#define BOARDGPU_BO_GPU_READONLY       0x00000002u   /* matches MSM_BO_GPU_READONLY */
#define BOARDGPU_BO_GPU_ONLY           0x20000000u   /* matches kBoGpuOnly: skip CPU mmap and CPU->GPU flush */
#define BOARDGPU_SMMU_WB_BO_MODE       2u
#define BOARDGPU_FAIR_MS_DEFAULT       8u
#define BOARDGPU_COMPOSITOR_ACTIVE_NS  (150000000ULL) /* 150 ms foreground window */
#define BOARDGPU_FENCE_WAKE_US         200u           /* IRQ wakeup fallback deadline */
#define BOARDGPU_COMP_YIELD_MAX_MS     8u             /* max wait while compositor submits */
#define BOARDGPU_COMP_YIELD_MAX_RETRIES 2u            /* bounded yield passes per submit */

/*
 * v6-v11 idle-buffer / SMMU-table pressure caps:
 * Under adreno-v112, v6 tightened 192->64 MiB/client and 128 MiB global to prevent SMMU table
 * exhaustion during boot. With v9's spare-miss guard eliminating stray NC spare allocations, r1113
 * still saw backboardd pe=47 and iconservicesagent pe=30 pool evictions at 112 MiB because
 * CoreAnimation memoryless multi-RT sets burst ~140-170 MiB (while free RAM > 2.2 GiB / avail=4.3 GiB).
 * v11 raises kept caps to 192 MiB/client and 320 MiB global (matching metal-v59 kMaxPoolBytes = 192 MiB)
 * while keeping BOARDGPU_SPARE_MAX_BYTES = 32 MiB, v9 bo_nc/sp_nc accounting, and hakios_gpu_trim_all().
 */
#define BOARDGPU_KEPT_CLIENT_MAX       (192ull << 20) /* 192 MiB per client (was 112 MiB) */
#define BOARDGPU_KEPT_GLOBAL_MAX       (320ull << 20) /* 320 MiB across all clients (was 224 MiB) */
#define BOARDGPU_SPARE_MAX_BYTES       (32ull << 20)  /* 32 MiB global pre-allocated spares (was 96 MiB) */
#define BOARDGPU_SPARE_EACH_MAX        1u             /* 1 spare per hot size (was 2) */
#define BOARDGPU_REFUSAL_TL_MAX        32u            /* rate limit hakios_tl refusal lines per boot */

enum boardgpu_retry_action {
	BOARDGPU_RETRY_NONE = 0,
	BOARDGPU_RETRY_AFTER_TRIM = 1,
};

static inline bool
boardgpu_kept_exceeds_caps(uint64_t client_kept, uint64_t global_kept, uint64_t add_size,
    uint64_t client_max, uint64_t global_max)
{
	if (add_size > client_max || add_size > global_max) {
		return true;
	}
	return (client_kept > client_max - add_size) || (global_kept > global_max - add_size);
}

static inline enum boardgpu_retry_action
boardgpu_alloc_retry_decision(uint32_t attempt, bool phys_missing, uint64_t trimmed_bytes)
{
	if (attempt != 0u || phys_missing || trimmed_bytes == 0u) {
		return BOARDGPU_RETRY_NONE;
	}
	return BOARDGPU_RETRY_AFTER_TRIM;
}

static inline bool
boardgpu_refusal_tl_allowed(volatile uint32_t *counter)
{
	if (counter == NULL) {
		return false;
	}
	uint32_t prev = __atomic_fetch_add(counter, 1u, __ATOMIC_RELAXED);
	return prev < BOARDGPU_REFUSAL_TL_MAX;
}

static inline int
boardgpu_format_refusal_line(char *buf, size_t cap,
    const char *op, const char *stage, uint64_t size, uint64_t off,
    uint64_t used_mb, uint32_t live, uint64_t largest_mb, unsigned holes,
    uint64_t lost_kb, uint32_t refused, uint64_t trimmed_kb, bool recovered)
{
	if (buf == NULL || cap == 0u || op == NULL || stage == NULL) {
		return 0;
	}
	int n = snprintf(buf, cap,
	    "HakiosGPU: %s op=%s stage=%s sz=%llu off=%llu used_mb=%llu live=%u "
	    "largest_mb=%llu holes=%u lost_kb=%llu ref=%u trim_kb=%llu\n",
	    recovered ? "recovered" : "refuse", op, stage,
	    (unsigned long long)size, (unsigned long long)off,
	    (unsigned long long)used_mb, live,
	    (unsigned long long)largest_mb, holes,
	    (unsigned long long)lost_kb, refused,
	    (unsigned long long)trimmed_kb);
	return n < 0 ? 0 : n;
}

/*
 * Compositor / foreground priority clients on rb[3] (no HW preemption on Gen8).
 * backboardd and SpringBoard bypass background max_inflight=1 throttling.
 */
static inline bool
boardgpu_is_compositor_name(const char *name)
{
	if (name == NULL) {
		return false;
	}
	return strcmp(name, "backboardd") == 0 || strcmp(name, "SpringBoard") == 0;
}

/*
 * v7 SMMU cacheability policy (fixes r1074 CPU WC/WB vs GPU VENICE_PTE_CORE_WB alias corruption,
 * where wb_pg=3296244 vs nc_pg=18864):
 * - ONLY BOs carrying BOARDGPU_BO_GPU_ONLY (0x20000000u, CPU mmap refused) use VENICE_PTE_CORE_WB (0u).
 * - ALL CPU-mappable BOs (including kBoWriteCombined 0x00020000u, GPU_BUFFER_HOST, slab_ descriptors/
 *   vertices/PM4) and ALL IOSurfaces (scanout or non-scanout) are forced to BOARDGPU_MAP_NC (VENICE_PTE_GMU).
 * - Pre-allocated spares are mapped BOARDGPU_MAP_NC and handed out only to CPU-mappable BOs.
 * - userBuffer() strips BOARDGPU_BO_GPU_ONLY because those pages are always CPU-mapped in the client.
 */
static inline uint32_t
boardgpu_map_flags_for_surface(bool is_scanout)
{
	(void)is_scanout;
	return BOARDGPU_MAP_NC;
}

static inline uint32_t
boardgpu_map_flags_for_bo(uint32_t bo_flags)
{
	return ((bo_flags & BOARDGPU_BO_GPU_ONLY) != 0u) ? 0u : BOARDGPU_MAP_NC;
}

static inline uint32_t
boardgpu_map_flags_for_spare(void)
{
	return BOARDGPU_MAP_NC;
}

static inline uint32_t
boardgpu_sanitize_user_bo_flags(uint32_t bo_flags)
{
	return bo_flags & ~BOARDGPU_BO_GPU_ONLY;
}

static inline bool
boardgpu_spare_eligible_for_bo(uint32_t bo_flags)
{
	return (bo_flags & BOARDGPU_BO_GPU_ONLY) == 0u;
}

static inline bool
boardgpu_should_record_spare_miss(uint32_t bo_flags)
{
	return boardgpu_spare_eligible_for_bo(bo_flags) &&
	       ((bo_flags & BOARDGPU_BO_GPU_READONLY) == 0u);
}

static inline bool
boardgpu_map_is_wb(uint32_t smmu_wb_mode, uint32_t map_flags)
{
	return smmu_wb_mode != 0u && (map_flags & BOARDGPU_MAP_NC) == 0u;
}

/*
 * v5 CPU->GPU coherency policy under adreno_smmu_wb=2:
 * - SMMU PTEs for non-scanout BOs still use VENICE_PTE_CORE_WB (Normal WBWA, CB_ACTLR=0x32b).
 * - Because AP CPU L1/L2 caches are NOT proven hardware-snooped by Adreno SID 0 (r1067 saw
 *   frequent rendering errors with wb_skip_kb=110240), skip per-submit flush_dcache64 /
 *   hakios_gpu_to_memory ONLY when a BO is strictly GPU-only (BOARDGPU_BO_GPU_ONLY, CPU mmap
 *   refused) or a direct-scanout slot with unchanged seed and !seen (handled by
 *   boardgpu_surface_flush_decision).
 * - CPU-writable b->client, GPU_BUFFER_HOST, and non-scanout / seed-bumped IOSurfaces MUST flush.
 */
static inline bool
boardgpu_bo_allow_cpu_map(uint32_t bo_flags)
{
	return (bo_flags & BOARDGPU_BO_GPU_ONLY) == 0u;
}

static inline bool
boardgpu_bo_is_coherent_ex(uint32_t smmu_wb_mode, bool is_gpu_only, bool is_scanout, bool is_cpu_writable)
{
	return smmu_wb_mode == BOARDGPU_SMMU_WB_BO_MODE && is_gpu_only && !is_scanout && !is_cpu_writable;
}

static inline bool
boardgpu_bo_is_coherent(uint32_t smmu_wb_mode, bool is_scanout, bool is_cpu_cached_bo)
{
	(void)is_cpu_cached_bo;
	return boardgpu_bo_is_coherent_ex(smmu_wb_mode, false, is_scanout, true);
}

enum boardgpu_surface_flush_action {
	BOARDGPU_FLUSH_SKIP = 0,
	BOARDGPU_FLUSH_DO_FLUSH = 1,
};

/*
 * Seed-gated check when GPU_SUBMIT_BO_TRACK (0x8000) is set:
 * - No attached IOSurface: skip kernel cache flush.
 * - Brand-new scanout64 slot (!has_seeded): do NOT skip initial flush so any
 *   initial CPU memset is flushed once even when shared()->seed == 0.
 * - Otherwise skip iff cur_seed == last_seed (a CPU writer bumping seed flushes cleanly).
 */
static inline bool
boardgpu_bo_should_skip_track(bool track_only, bool has_surface, bool is_scanout,
    bool has_seeded, uint32_t cur_seed, uint32_t last_seed)
{
	if (!track_only) {
		return false;
	}
	if (!has_surface) {
		return true;
	}
	if (is_scanout && !has_seeded) {
		return false;
	}
	return cur_seed == last_seed;
}

/*
 * Seed-gated surface cache flush decision:
 * - Brand-new / unseeded buffer (!has_seeded): always flush once and record seed.
 * - Direct-scanout slot (is_scanout, scanoutPhys != 0): skip the 16 ms timer
 *   re-flush whenever cur_seed == last_seed && !seen; flush once and update
 *   seed whenever cur_seed != last_seed (or buffer is CPU-mapped via seen).
 * - Non-scanout surface: preserve legacy 16 ms timer re-flush safety net.
 */
static inline enum boardgpu_surface_flush_action
boardgpu_surface_flush_decision(bool is_scanout, bool has_seeded,
    uint32_t cur_seed, uint32_t last_seed, bool seen,
    uint64_t began_ticks, uint64_t last_pushed_ticks, uint64_t again_ticks)
{
	if (!has_seeded) {
		return BOARDGPU_FLUSH_DO_FLUSH;
	}
	if (is_scanout && cur_seed == last_seed && !seen) {
		return BOARDGPU_FLUSH_SKIP;
	}
	if (cur_seed == last_seed && !seen && (began_ticks - last_pushed_ticks) < again_ticks) {
		return BOARDGPU_FLUSH_SKIP;
	}
	return BOARDGPU_FLUSH_DO_FLUSH;
}

/*
 * v12 CPU<->GPU coherency fix for WB IOSurfaces mapped NC into Adreno SMMU (BOARDGPU_MAP_NC):
 * - Closes the b->seen==false + 16 ms BOARDGPU_FLUSH_SKIP hole: non-scanout WB IOSurfaces
 *   must ALWAYS be flushed (dc civac) before GPU submit unless proven WC (e.g. s->snapshot).
 * - Direct-scanout64 slots (GPU-written) still skip redundant flushes when cur_seed == last_seed
 *   and !seen (minisurf-v7 trapUnlock also flushes CPU writes before bumping seed).
 */
static inline enum boardgpu_surface_flush_action
boardgpu_surface_flush_decision_v12(bool is_scanout, bool is_wc_proven, bool has_seeded,
    uint32_t cur_seed, uint32_t last_seed, bool seen)
{
	if (!has_seeded) {
		return BOARDGPU_FLUSH_DO_FLUSH;
	}
	if (is_wc_proven) {
		return BOARDGPU_FLUSH_SKIP;
	}
	if (is_scanout && cur_seed == last_seed && !seen) {
		return BOARDGPU_FLUSH_SKIP;
	}
	return BOARDGPU_FLUSH_DO_FLUSH;
}

static inline bool
boardgpu_surface_needs_post_gpu_invalidate(bool has_surface, bool is_client_wrapped,
    bool is_read_only, bool is_wc_proven, bool is_gpu_coherent,
    uint32_t drawn_fence, bool gpu_done)
{
	if (!gpu_done || !has_surface || is_client_wrapped || is_read_only ||
	    is_wc_proven || is_gpu_coherent || drawn_fence == 0u) {
		return false;
	}
	return true;
}

struct boardgpu_admission {
	bool wait_compositor;
	bool wait_self;
	uint32_t target_fence;
	uint32_t max_wait_ms;
};

static inline bool
boardgpu_compositor_active(uint64_t now_ns, uint64_t comp_last_ns)
{
	return (comp_last_ns != 0u) && (now_ns >= comp_last_ns) &&
	    ((now_ns - comp_last_ns) <= BOARDGPU_COMPOSITOR_ACTIVE_NS);
}

static inline bool
boardgpu_should_yield_to_compositor(bool is_compositor, uint32_t compositor_waiting)
{
	return !is_compositor && (compositor_waiting > 0u);
}

static inline uint32_t
boardgpu_comp_yield_timeout_ms(uint32_t fair_ms)
{
	return (fair_ms > 0u && fair_ms < BOARDGPU_COMP_YIELD_MAX_MS) ?
	    fair_ms : BOARDGPU_COMP_YIELD_MAX_MS;
}

static inline uint32_t
boardgpu_comp_enter(volatile uint32_t *waiting)
{
	return __atomic_fetch_add(waiting, 1u, __ATOMIC_ACQ_REL) + 1u;
}

static inline bool
boardgpu_comp_leave(volatile uint32_t *waiting, volatile uint64_t *done_seq)
{
	uint32_t prev = __atomic_fetch_sub(waiting, 1u, __ATOMIC_RELEASE);
	if (done_seq != NULL) {
		(void)__atomic_fetch_add(done_seq, 1ULL, __ATOMIC_RELEASE);
	}
	return prev == 1u;
}

/*
 * Soft admission priority decision on rb[3] (cid=1, never touching ctxt_flags).
 * - Compositor (backboardd / SpringBoard): zero admission wait.
 * - Background client when fair_ms > 0:
 *     1. If compositor submitted within BOARDGPU_COMPOSITOR_ACTIVE_NS (150 ms) and
 *        has an in-flight fence, yield to it first (wait_compositor).
 *     2. Otherwise enforce max_inflight=1 on client's own previous fence (wait_self),
 *        bounded by fair_ms.
 */
static inline struct boardgpu_admission
boardgpu_admission_decision(bool is_compositor, uint32_t fair_ms,
    uint32_t self_last_fence, bool self_done,
    uint32_t comp_last_fence, bool comp_done,
    uint64_t now_ns, uint64_t comp_last_ns)
{
	struct boardgpu_admission out;
	out.wait_compositor = false;
	out.wait_self = false;
	out.target_fence = 0u;
	out.max_wait_ms = 0u;

	if (is_compositor || fair_ms == 0u) {
		return out;
	}
	bool comp_active = boardgpu_compositor_active(now_ns, comp_last_ns);
	if (comp_active && comp_last_fence != 0u && !comp_done) {
		out.wait_compositor = true;
		out.target_fence = comp_last_fence;
		out.max_wait_ms = fair_ms;
		return out;
	}
	if (self_last_fence != 0u && !self_done) {
		out.wait_self = true;
		out.target_fence = self_last_fence;
		out.max_wait_ms = fair_ms;
	}
	return out;
}

/*
 * v8 (V54-4): Compact histogram format dropping redundant wb_pg= (== bo_wb) and nc_pg= (== bo_nc + iosurf_nc)
 * so 7-digit counts stay under 180 bytes (well below hakios_tl()'s 191-byte cap), keeping bo_wb=, bo_nc=,
 * and iosurf_nc= untruncated.
 * Fields: <ms> <sub/worked> <avg_us/total_ms> [<by0..6>] f=<flush_us> w=<wb_mode> sk=<wb_skip_kb>
 *         iq=<irq> fw=<fair_waits> c=<comp> bo_wb=<pg> bo_nc=<pg> iosurf_nc=<pg>
 */
/*
 * v9: Split spare NC page accounting (sp_nc=) from client CPU-mappable BO NC pages (bo_nc=),
 * and shorten iosurf_nc= to is_nc= so 7-digit counts (and realistic 8-digit page counts) stay
 * strictly < 190 bytes (below hakios_tl()'s 191-byte cap) with zero truncation.
 */
static inline int
boardgpu_format_hist_line_v9(char *buf, size_t cap,
    uint64_t window_ms, uint32_t submissions, uint32_t timed,
    uint64_t worked_us, const uint32_t by[7],
    uint64_t flush_us_avg, uint32_t wb_mode,
    uint64_t irq_count, uint64_t fair_waits, uint32_t comp_submits,
    uint64_t wb_skipped_bytes,
    uint64_t bo_wb_pg, uint64_t bo_nc_pg, uint64_t sp_nc_pg, uint64_t is_nc_pg)
{
	if (buf == NULL || cap == 0u || by == NULL) {
		return 0;
	}
	uint64_t avg_us = timed ? (worked_us / timed) : 0u;
	int n = snprintf(buf, cap,
	    "HakiosGPU: hist %llu %u/%u %llu/%llu [%u,%u,%u,%u,%u,%u,%u] "
	    "f=%llu w=%u sk=%llu iq=%llu fw=%llu c=%u bo_wb=%llu bo_nc=%llu sp_nc=%llu is_nc=%llu\n",
	    (unsigned long long)window_ms, submissions, timed,
	    (unsigned long long)avg_us, (unsigned long long)(worked_us / 1000u),
	    by[0], by[1], by[2], by[3], by[4], by[5], by[6],
	    (unsigned long long)flush_us_avg, wb_mode,
	    (unsigned long long)(wb_skipped_bytes >> 10),
	    (unsigned long long)irq_count, (unsigned long long)fair_waits, comp_submits,
	    (unsigned long long)bo_wb_pg, (unsigned long long)bo_nc_pg,
	    (unsigned long long)sp_nc_pg, (unsigned long long)is_nc_pg);
	return n < 0 ? 0 : n;
}

static inline int
boardgpu_format_hist_line_v7(char *buf, size_t cap,
    uint64_t window_ms, uint32_t submissions, uint32_t timed,
    uint64_t worked_us, const uint32_t by[7],
    uint64_t flush_us_avg, uint32_t wb_mode,
    uint64_t irq_count, uint64_t fair_waits, uint32_t comp_submits,
    uint64_t wb_skipped_bytes,
    uint64_t bo_wb_pg, uint64_t bo_nc_pg, uint64_t iosurf_nc_pg)
{
	if (buf == NULL || cap == 0u || by == NULL) {
		return 0;
	}
	uint64_t avg_us = timed ? (worked_us / timed) : 0u;
	int n = snprintf(buf, cap,
	    "HakiosGPU: hist %llu %u/%u %llu/%llu [%u,%u,%u,%u,%u,%u,%u] "
	    "f=%llu w=%u sk=%llu iq=%llu fw=%llu c=%u bo_wb=%llu bo_nc=%llu iosurf_nc=%llu\n",
	    (unsigned long long)window_ms, submissions, timed,
	    (unsigned long long)avg_us, (unsigned long long)(worked_us / 1000u),
	    by[0], by[1], by[2], by[3], by[4], by[5], by[6],
	    (unsigned long long)flush_us_avg, wb_mode,
	    (unsigned long long)(wb_skipped_bytes >> 10),
	    (unsigned long long)irq_count, (unsigned long long)fair_waits, comp_submits,
	    (unsigned long long)bo_wb_pg, (unsigned long long)bo_nc_pg,
	    (unsigned long long)iosurf_nc_pg);
	return n < 0 ? 0 : n;
}

static inline int
boardgpu_format_hist_line(char *buf, size_t cap,
    uint64_t window_ms, uint32_t submissions, uint32_t timed,
    uint64_t worked_us, const uint32_t by[7],
    uint64_t flush_us_avg, uint32_t wb_mode,
    uint64_t irq_count, uint64_t fair_waits, uint32_t comp_submits,
    uint64_t wb_skipped_bytes)
{
	if (buf == NULL || cap == 0u || by == NULL) {
		return 0;
	}
	uint64_t avg_us = timed ? (worked_us / timed) : 0u;
	int n = snprintf(buf, cap,
	    "HakiosGPU: hist ms=%llu sub=%u worked=%u avg_us=%llu total_ms=%llu "
	    "by=[%u,%u,%u,%u,%u,%u,%u] flush_us=%llu wb=%u wb_skip_kb=%llu irq=%llu fair_w=%llu comp=%u\n",
	    (unsigned long long)window_ms, submissions, timed,
	    (unsigned long long)avg_us, (unsigned long long)(worked_us / 1000u),
	    by[0], by[1], by[2], by[3], by[4], by[5], by[6],
	    (unsigned long long)flush_us_avg, wb_mode,
	    (unsigned long long)(wb_skipped_bytes >> 10),
	    (unsigned long long)irq_count, (unsigned long long)fair_waits, comp_submits);
	return n < 0 ? 0 : n;
}

#endif /* BOARDGPU_POLICY_H */
