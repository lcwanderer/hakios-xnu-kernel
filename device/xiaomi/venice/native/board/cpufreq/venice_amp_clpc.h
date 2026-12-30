/* SPDX-License-Identifier: APSL-2.0 */
/*
 * venice_amp_clpc.h -- Symbol-verified XNU 24C69 SCHED_EDGE / CLPC policy &
 * GICv3.1 IROUTER IRQ-affinity balancer for SM8950 ("venice", Xiaomi 18 M261DB).
 *
 * Every external kernel symbol referenced by venice_amp_clpc.c has been
 * verified in out/std-pac-24c69-d93ap-v453/mach.development.bcm2837.unstripped:
 *   - _sched_perfcontrol_edge_matrix_set       (0xfffffff00744dad4)
 *   - _sched_perfcontrol_edge_matrix_get       (0xfffffff00744d714)
 *   - _sched_perfcontrol_update_recommended_cores (0xfffffff00742010c)
 *   - _ml_get_topology_info                    (0xfffffff0075fa6b4)
 *   - _ml_io_map
 *
 * Verified packed union sched_clutch_edge ABI (64-bit, verified in
 * _sched_edge_matrix_set & _sched_edge_steal_thread):
 *   bit  0     : sce_migration_allowed
 *   bit  1     : sce_steal_allowed
 *   bits 31:2  : reserved (0)
 *   bits 63:32 : sce_migration_weight (uint32_t)
 *
 * Verified SM8950 live r1368 topology (VENICE-CPUMAP):
 *   aff=3,4,2,5,1,6,0,7 cluster=0,0,0,0,1,0,1,0 kind=1,1,1,1,2,1,2,1 pset=0,0,0,0,1,0,1,0
 *   - pset 0 (CLUSTER_TYPE_E=1, 6 Perf cores, aff=2..7, d1/d2 3.74/4.03 GHz)
 *   - pset 1 (CLUSTER_TYPE_P=2, 2 Prime cores, aff=0..1, d0 5.01 GHz)
 *
 * Root cause fixed: _sched_edge_pset_init zeroes all edge entries at boot
 * (migration_allowed=0, steal_allowed=0), leaving pset 1 (both 5.01 GHz Prime
 * cores) 100.00% idle for the entire 240s r1368 session because no Apple CLPC
 * kext exists on Venice to call sched_perfcontrol_edge_matrix_set().
 *
 * Pure integer C11: zero FP/SIMD, zero heap, zero startup initializers.
 * Compile with -DVENICE_AMP_EMBEDDED when included inside cpufreq.o so helpers
 * stay translation-unit local and avoid any duplicate symbol collision with
 * standalone venice_amp_clpc.o.
 */
#ifndef _VENICE_AMP_CLPC_H
#define _VENICE_AMP_CLPC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef VENICE_AMP_EMBEDDED
#define VENICE_AMP_API static __attribute__((unused))
#else
#define VENICE_AMP_API
#endif

/* XNU 24C69 SCHED_EDGE packed edge descriptor (8 bytes). */
#define VENICE_EDGE_MIGRATE_BIT     UINT64_C(0x1)
#define VENICE_EDGE_STEAL_BIT       UINT64_C(0x2)
#define VENICE_EDGE_MAX_ORDER       2u

static inline uint64_t __attribute__((unused))
venice_edge_pack(bool migrate_allowed, bool steal_allowed, uint32_t weight)
{
	return ((uint64_t)weight << 32) |
	       (steal_allowed ? VENICE_EDGE_STEAL_BIT : 0u) |
	       (migrate_allowed ? VENICE_EDGE_MIGRATE_BIT : 0u);
}

static inline bool __attribute__((unused))
venice_edge_migrate(uint64_t edge)
{
	return (edge & VENICE_EDGE_MIGRATE_BIT) != 0u;
}

static inline bool __attribute__((unused))
venice_edge_steal(uint64_t edge)
{
	return (edge & VENICE_EDGE_STEAL_BIT) != 0u;
}

static inline uint32_t __attribute__((unused))
venice_edge_weight(uint64_t edge)
{
	return (uint32_t)(edge >> 32);
}

/* Operating modes for SCHED_EDGE migration/steal matrix. */
enum venice_amp_edge_mode {
	VENICE_AMP_EDGE_RESTORE = 0u, /* Restore saved boot matrix (or all-closed) */
	VENICE_AMP_EDGE_TURBO   = 1u, /* heat < 2: open 0->1 (w=1) & 1->0 (w=10) */
	VENICE_AMP_EDGE_THERMAL = 2u, /* heat >= 2: restrict 0->1 (w=500), drain 1->0 (w=0) */
};

/* SM8950 GICv3.1 Distributor physical base (verified in venice_touch.h / gic-espi-v2). */
#define VENICE_SM8950_GICD_PA       UINT64_C(0x17000000)
#define VENICE_SM8950_GICD_SIZE     0x10000u

/*
 * SM8950 IRQ INTIDs verified in live v453 driver sources calling gic_v3_spi_attach:
 *   289  : SPMI buttons (level SPI, buttons_v6)
 *   414  : Touch GPIO158 PDC (SPI, venice_touch_v56)
 *   4368 : Touch TLMM ESPI (optional, venice_touch_v56)
 *   4406 : ADSP IPCC MPROC (level ESPI, xnu-venice-p2-adsp-v75)
 *   4464 : Adreno GMU HFI (level ESPI, xnu-venice-adreno-fastsubmit-v10)
 *   4465 : Adreno GMU IRQ (optional, xnu-venice-adreno-fastsubmit-v10)
 * Display (venice_hfi_disp), USB (usb_venice), and Wi-Fi (wifi) do not call
 * gic_v3_spi_attach in v453 (polled/IPC).
 */
#define VENICE_AMP_IRQ_SLOTS        6u
#define VENICE_AMP_MAX_CPUS         8u

struct venice_amp_cpu_desc {
	uint8_t  cpu_id;
	uint8_t  aff_id;      /* MPIDR Aff1 (0..7 on SM8950 Oryon) */
	uint8_t  cluster_id;
	uint8_t  cluster_type;/* 1=E/Perf, 2=P/Prime */
	uint8_t  pset_id;     /* 0=Perf, 1=Prime */
	uint8_t  pad[3];
	uint64_t mpidr_route; /* (Aff3[39:32]) | (Aff2.Aff1.Aff0[23:0]), IRM=0 */
};

struct venice_amp_topo {
	bool                       valid;
	uint32_t                   order;        /* Distinct pset count (must be 2) */
	uint32_t                   all_mask;     /* Bitmask of all 8 CPUs (0xff) */
	uint32_t                   pset0_mask;   /* Bitmask of pset 0 CPUs */
	uint32_t                   pset1_mask;   /* Bitmask of pset 1 CPUs */
	uint32_t                   ecore_mask;   /* Bitmask of Perf/E cores (aff >= 2, 0xaf on SM8950) */
	uint32_t                   pcore_mask;   /* Bitmask of Prime/P cores (aff < 2, 0x50 on SM8950) */
	uint32_t                   pset0_count;
	uint32_t                   pset1_count;
	uint8_t                    pset_e;       /* Live pset ID of Perf/E cluster (0 on SM8950) */
	uint8_t                    pset_p;       /* Live pset ID of Prime/P cluster (1 on SM8950) */
	uint8_t                    pad_topo[2];
	struct venice_amp_cpu_desc cpus[VENICE_AMP_MAX_CPUS];
	uint8_t                    pset0_order[VENICE_AMP_MAX_CPUS]; /* cpu_id list ordered to alternate d1/d2 */
};

struct venice_amp_irq_save {
	uint32_t intid;
	uint64_t orig_route;
	uint64_t new_route;
	uint8_t  target_cpu;
	uint8_t  is_espi;
	uint8_t  active;
	uint8_t  mismatch;
};

struct venice_amp_metrics {
	uint32_t edge_enabled;
	uint32_t edge_mode;
	uint32_t edge_updates;
	uint32_t edge_orig_saved;
	uint32_t rec_mask;
	uint32_t rec_updates;
	uint32_t irq_bal_enabled;
	uint32_t irq_moved;
	uint32_t irq_skipped;
	uint32_t irq_ro;
	uint32_t irq_mismatch;
	uint32_t irq_restored;
	uint32_t pset0_busy_pct;
	uint32_t pset1_busy_pct;
	uint32_t pset0_mask;
	uint32_t pset1_mask;
	uint32_t d_busy_pct[3];
	uint32_t d_khz[3];
	uint32_t fc_sets;
	uint32_t fc_gets;
	uint32_t fc_fallbacks;
	uint32_t mbox_sets;
	uint32_t turbo_ms;
};

struct venice_amp_state {
	bool                       initialized;
	bool                       edge_active;
	bool                       edge_orig_valid;
	bool                       irq_active;
	bool                       gic_ready;
	uint64_t                   gicd_va;
	struct venice_amp_topo     topo;
	uint64_t                   edge_orig[4];
	uint64_t                   edge_cur[4];
	uint32_t                   edge_mode;
	uint32_t                   edge_updates;
	uint32_t                   rec_mask;
	uint32_t                   rec_updates;
	uint32_t                   irq_count;
	uint32_t                   irq_moved;
	uint32_t                   irq_skipped;
	uint32_t                   irq_ro;
	uint32_t                   irq_mismatch;
	uint32_t                   irq_restored;
	struct venice_amp_irq_save irqs[VENICE_AMP_IRQ_SLOTS];
	struct venice_amp_metrics  metrics;
};

/*
 * Pure helper: build a 2x2 SCHED_EDGE matrix for the given mode.
 * Returns false if mode is invalid or order != 2.
 */
/* All-cores sentinel matching XNU CLPC ALL_CORES_RECOMMENDED. */
#define VENICE_AMP_REC_ALL          UINT32_C(0xffffffff)

static inline bool __attribute__((unused))
venice_amp_edge_build_pair(uint32_t mode, uint32_t order, uint8_t pset_e, uint8_t pset_p,
    const uint64_t orig[4], uint64_t out_matrix[4], uint8_t out_changes[4])
{
	if (order != VENICE_EDGE_MAX_ORDER || pset_e >= 2u || pset_p >= 2u || pset_e == pset_p ||
	    out_matrix == 0 || out_changes == 0) {
		return false;
	}
	uint32_t idx_e2p = (uint32_t)pset_e * 2u + (uint32_t)pset_p;
	uint32_t idx_p2e = (uint32_t)pset_p * 2u + (uint32_t)pset_e;
	out_matrix[0] = 0u;
	out_matrix[3] = 0u;
	out_changes[0] = 0u;
	out_changes[3] = 0u;
	if (mode == VENICE_AMP_EDGE_RESTORE) {
		if (orig != 0) {
			out_matrix[idx_e2p] = orig[idx_e2p];
			out_matrix[idx_p2e] = orig[idx_p2e];
		} else {
			out_matrix[idx_e2p] = 0u;
			out_matrix[idx_p2e] = 0u;
		}
		out_changes[idx_e2p] = 1u;
		out_changes[idx_p2e] = 1u;
		return true;
	}
	if (mode == VENICE_AMP_EDGE_TURBO) {
		out_matrix[idx_e2p] = venice_edge_pack(true, true, 1u);
		out_matrix[idx_p2e] = venice_edge_pack(true, true, 10u);
		out_changes[idx_e2p] = 1u;
		out_changes[idx_p2e] = 1u;
		return true;
	}
	if (mode == VENICE_AMP_EDGE_THERMAL) {
		out_matrix[idx_e2p] = venice_edge_pack(true, true, 500u);
		out_matrix[idx_p2e] = venice_edge_pack(true, true, 0u);
		out_changes[idx_e2p] = 1u;
		out_changes[idx_p2e] = 1u;
		return true;
	}
	return false;
}

static inline bool __attribute__((unused))
venice_amp_edge_build(uint32_t mode, uint32_t order, const uint64_t orig[4],
    uint64_t out_matrix[4], uint8_t out_changes[4])
{
	return venice_amp_edge_build_pair(mode, order, 0u, 1u, orig, out_matrix, out_changes);
}

VENICE_AMP_API bool venice_amp_clpc_init(struct venice_amp_state *st,
    bool enable_edge, bool enable_irq_bal, uint64_t gicd_pa, uint32_t gicd_size);
VENICE_AMP_API void venice_amp_clpc_set_edge_mode(struct venice_amp_state *st, uint32_t mode);
VENICE_AMP_API void venice_amp_clpc_set_recommended(struct venice_amp_state *st, bool park_prime);
VENICE_AMP_API void venice_amp_clpc_rebalance_irqs(struct venice_amp_state *st);
VENICE_AMP_API void venice_amp_clpc_publish_metrics(struct venice_amp_state *st,
    const uint32_t domain_busy[3], const uint32_t domain_khz[3],
    uint32_t fc_sets, uint32_t fc_gets, uint32_t fc_fallbacks,
    uint32_t mbox_sets, uint32_t turbo_ms);
VENICE_AMP_API void venice_amp_clpc_quiesce(struct venice_amp_state *st);
#ifndef VENICE_AMP_EMBEDDED
void venice_amp_get_metrics(struct venice_amp_metrics *out);
#endif

#endif /* _VENICE_AMP_CLPC_H */
