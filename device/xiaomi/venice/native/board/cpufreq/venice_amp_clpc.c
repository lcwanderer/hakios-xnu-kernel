/* SPDX-License-Identifier: APSL-2.0 */
/*
 * venice_amp_clpc.c -- Symbol-verified XNU 24C69 SCHED_EDGE / CLPC policy &
 * GICv3.1 IROUTER IRQ-affinity balancer for SM8950 ("venice", Xiaomi 18 M261DB).
 *
 * Zero FP/SIMD, zero heap, zero startup initializers.
 */
#include "venice_amp_clpc.h"

#include <stddef.h>
#include <string.h>

#ifdef VENICE_AMP_HOST_TEST
#include "amp_host_shim.h"
#elif defined(HAKIOS_MMIO_TEST)
/* Host test inside cpufreq-v11: fake_host.h provides minimal ml_topology_cpu_t. */
#include "fake_host.h"
extern void sched_perfcontrol_edge_matrix_set(uint64_t *matrix, uint8_t *changes, uint64_t flags, uint64_t order);
extern void sched_perfcontrol_edge_matrix_get(uint64_t *matrix, uint8_t *changes, uint64_t flags, uint64_t order);
extern uint32_t amp_host_gic_rd32(uint64_t addr);
extern uint64_t amp_host_gic_rd64(uint64_t addr);
extern void amp_host_gic_wr64(uint64_t addr, uint64_t val);
#else
#include <mach/mach_types.h>
#include <mach/machine.h>
#include <machine/machine_routines.h>
#include <arm/cpu_topology.h>
#include <arm/machine_routines.h>
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores);
#endif

/* GICv3 / GICv3.1 distributor register offsets (ARM IHI 0069H). */
#define AMP_GICD_CTLR           0x0000u
#define AMP_GICD_CTLR_ARE_NS    (1u << 4)
#define AMP_GICD_CTLR_RWP       (1u << 31)
#define AMP_GICD_TYPER          0x0004u
#define AMP_GICD_TYPER_ESPI     (1u << 8)
#define AMP_GICD_TYPER_ESPI_SH  27u
#define AMP_GICD_TYPER_ESPI_MK  0x1fu
#define AMP_GICD_ISENABLER(n)   (0x0100u + 4u * (n))
#define AMP_GICD_ISENABLERE(n)  (0x1200u + 4u * (n))
#define AMP_GICD_IROUTER(id)    (0x6000u + 8u * (id))
#define AMP_GICD_IROUTERE(idx)  (0x8000u + 8u * (idx))
#define AMP_GIC_SPI_MIN         32u
#define AMP_GIC_SPI_SPURIOUS    1020u
#define AMP_GIC_ESPI_MIN        4096u
#define AMP_GIC_ESPI_MAX        5119u
#define AMP_GIC_RWP_LOOPS       100000u

static const uint32_t g_amp_target_intids[VENICE_AMP_IRQ_SLOTS] = {
	289u,   /* SPMI buttons (level SPI) */
	414u,   /* Touch GPIO158 PDC (SPI) */
	4464u,  /* Adreno GMU HFI (level ESPI) */
	4406u,  /* ADSP IPCC MPROC (level ESPI) */
	4368u,  /* Touch TLMM ESPI (optional) */
	4465u,  /* Adreno GMU IRQ (optional) */
};

#ifndef VENICE_AMP_EMBEDDED
static struct venice_amp_state *g_amp_published;
#endif

static inline uint32_t
amp_rd32(uint64_t addr)
{
#if defined(VENICE_AMP_HOST_TEST) || defined(HAKIOS_MMIO_TEST)
	return amp_host_gic_rd32(addr);
#else
	return *(volatile uint32_t *)(uintptr_t)addr;
#endif
}

static inline uint64_t
amp_rd64(uint64_t addr)
{
#if defined(VENICE_AMP_HOST_TEST) || defined(HAKIOS_MMIO_TEST)
	return amp_host_gic_rd64(addr);
#else
	return *(volatile uint64_t *)(uintptr_t)addr;
#endif
}

static inline void
amp_wr64(uint64_t addr, uint64_t val)
{
#if defined(VENICE_AMP_HOST_TEST) || defined(HAKIOS_MMIO_TEST)
	amp_host_gic_wr64(addr, val);
#else
	*(volatile uint64_t *)(uintptr_t)addr = val;
#endif
}

static inline void
amp_barrier(void)
{
#if defined(VENICE_AMP_HOST_TEST) || defined(HAKIOS_MMIO_TEST)
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
#else
	__asm__ volatile("dsb sy" ::: "memory");
#endif
}

static bool
amp_gic_rwp_wait(uint64_t gicd_va)
{
	for (uint32_t i = 0; i < AMP_GIC_RWP_LOOPS; i++) {
		if ((amp_rd32(gicd_va + AMP_GICD_CTLR) & AMP_GICD_CTLR_RWP) == 0u) {
			return true;
		}
	}
	return (amp_rd32(gicd_va + AMP_GICD_CTLR) & AMP_GICD_CTLR_RWP) == 0u;
}

static bool
amp_read_topology(struct venice_amp_topo *out)
{
	const ml_topology_info_t *top = ml_get_topology_info();
	uint32_t aff_seen = 0u, pset_seen = 0u;
	uint8_t d1_cpus[VENICE_AMP_MAX_CPUS], d2_cpus[VENICE_AMP_MAX_CPUS];
	uint32_t d1_n = 0u, d2_n = 0u;
	uint32_t pset_e = 0xffu, pset_p = 0xffu;

	memset(out, 0, sizeof(*out));
	out->pset_e = 0xffu;
	out->pset_p = 0xffu;
	if (top == NULL || top->num_cpus != VENICE_AMP_MAX_CPUS) {
		return false;
	}
#if !defined(HAKIOS_MMIO_TEST)
	if (top->cpus == NULL || top->max_cpu_id != 7u) {
		return false;
	}
#endif
	for (unsigned i = 0; i < VENICE_AMP_MAX_CPUS; i++) {
		const ml_topology_cpu_t *c = &top->cpus[i];
		uint32_t mp = (uint32_t)(c->phys_id & 0xffffffu);
		uint32_t aff = (mp >> 8) & 0xffu;
		uint32_t cpu_id, cl_id, cl_type, pset_id;

		if ((mp & 0x00ff00ffu) != 0u || aff >= VENICE_AMP_MAX_CPUS || (aff_seen & (1u << aff)) != 0u) {
			return false;
		}
#if defined(HAKIOS_MMIO_TEST)
		cpu_id = i;
		cl_id = (aff < 2u) ? 1u : 0u;
		cl_type = (aff < 2u) ? 2u : 1u;
		pset_id = (aff < 2u) ? 1u : 0u;
#else
		if (c->cpu_id >= VENICE_AMP_MAX_CPUS || c->cpu_pset_id >= 32u || c->cluster_id >= 8u) {
			return false;
		}
		cpu_id = c->cpu_id;
		cl_id = c->cluster_id;
		cl_type = (uint32_t)c->cluster_type;
		pset_id = (uint32_t)c->cpu_pset_id;
#endif
		if (cpu_id != i || pset_id > 1u) {
			return false;
		}
		aff_seen |= 1u << aff;
		pset_seen |= 1u << pset_id;
		out->all_mask |= 1u << cpu_id;
		out->cpus[i].cpu_id = (uint8_t)cpu_id;
		out->cpus[i].aff_id = (uint8_t)aff;
		out->cpus[i].cluster_id = (uint8_t)cl_id;
		out->cpus[i].cluster_type = (uint8_t)cl_type;
		out->cpus[i].pset_id = (uint8_t)pset_id;
		out->cpus[i].mpidr_route = (uint64_t)mp;
		if (pset_id == 0u) {
			out->pset0_mask |= 1u << cpu_id;
			out->pset0_count++;
		} else {
			out->pset1_mask |= 1u << cpu_id;
			out->pset1_count++;
		}
		if (aff >= 2u) {
			if (pset_e == 0xffu) {
				pset_e = pset_id;
			} else if (pset_e != pset_id) {
				return false;
			}
			out->ecore_mask |= 1u << cpu_id;
			if ((aff & 1u) != 0u) {
				d1_cpus[d1_n++] = (uint8_t)cpu_id;
			} else {
				d2_cpus[d2_n++] = (uint8_t)cpu_id;
			}
		} else {
			if (pset_p == 0xffu) {
				pset_p = pset_id;
			} else if (pset_p != pset_id) {
				return false;
			}
			out->pcore_mask |= 1u << cpu_id;
		}
	}
	if (aff_seen != 0xffu || pset_seen != 0x3u || out->pset0_count == 0u || out->pset1_count == 0u ||
	    pset_e > 1u || pset_p > 1u || pset_e == pset_p || out->ecore_mask == 0u || out->pcore_mask == 0u) {
		return false;
	}
	out->pset_e = (uint8_t)pset_e;
	out->pset_p = (uint8_t)pset_p;
	/* Order Perf/E cores alternating d1/d2 so IRQs balance across both Perf clusters. */
	uint32_t pos = 0u, max_n = d1_n > d2_n ? d1_n : d2_n;
	for (uint32_t k = 0; k < max_n; k++) {
		if (k < d1_n) {
			out->pset0_order[pos++] = d1_cpus[k];
		}
		if (k < d2_n) {
			out->pset0_order[pos++] = d2_cpus[k];
		}
	}
	out->order = 2u;
	out->valid = true;
	return true;
}

static bool
amp_gic_init(struct venice_amp_state *st, uint64_t gicd_pa, uint32_t gicd_size)
{
	if (gicd_pa == 0u || gicd_size < AMP_GICD_IROUTERE(0) || gicd_size < 0x10000u) {
		return false;
	}
	vm_offset_t va = ml_io_map((vm_offset_t)gicd_pa, (vm_size_t)gicd_size);
	if (va == 0u) {
		return false;
	}
	uint32_t ctlr = amp_rd32((uint64_t)va + AMP_GICD_CTLR);
	uint32_t typer = amp_rd32((uint64_t)va + AMP_GICD_TYPER);
	uint32_t it_lines = typer & 0x1fu;
	if ((ctlr & AMP_GICD_CTLR_ARE_NS) == 0u || it_lines == 0u) {
		return false;
	}
	st->gicd_va = (uint64_t)va;
	st->gic_ready = true;
	return true;
}

VENICE_AMP_API void
venice_amp_clpc_set_edge_mode(struct venice_amp_state *st, uint32_t mode)
{
	uint64_t matrix[4];
	uint8_t changes[4];

	if (st == NULL || !st->edge_active || !st->topo.valid) {
		return;
	}
	if (!venice_amp_edge_build_pair(mode, st->topo.order, st->topo.pset_e, st->topo.pset_p,
	    st->edge_orig_valid ? st->edge_orig : NULL, matrix, changes)) {
		return;
	}
	if (mode != VENICE_AMP_EDGE_RESTORE && st->edge_updates > 0u && st->edge_mode == mode) {
		return;
	}
#if defined(VENICE_AMP_HOST_TEST) || defined(HAKIOS_MMIO_TEST)
	sched_perfcontrol_edge_matrix_set(matrix, changes, 0u, (uint64_t)st->topo.order);
#else
	sched_clutch_edge edge_mat[4];
	bool edge_chg[4];
	for (unsigned i = 0; i < 4u; i++) {
		edge_mat[i].sce_edge_packed = matrix[i];
		edge_chg[i] = changes[i] != 0u;
	}
	sched_perfcontrol_edge_matrix_set(edge_mat, edge_chg, 0u, (uint64_t)st->topo.order);
#endif
	st->edge_cur[1] = matrix[1];
	st->edge_cur[2] = matrix[2];
	st->edge_mode = mode;
	st->edge_updates++;
	st->metrics.edge_mode = mode;
	st->metrics.edge_updates = st->edge_updates;
}

VENICE_AMP_API void
venice_amp_clpc_set_recommended(struct venice_amp_state *st, bool park_prime)
{
	if (st == NULL || !st->topo.valid) {
		return;
	}
	uint32_t want = park_prime ? st->topo.ecore_mask : VENICE_AMP_REC_ALL;
	if (want == 0u || want == st->rec_mask) {
		return;
	}
	sched_perfcontrol_update_recommended_cores(want);
	st->rec_mask = want;
	st->rec_updates++;
	st->metrics.rec_mask = want;
	st->metrics.rec_updates = st->rec_updates;
}

static bool
amp_irq_already_saved(const struct venice_amp_state *st, uint32_t intid)
{
	for (uint32_t i = 0; i < st->irq_count; i++) {
		if (st->irqs[i].intid == intid) {
			return true;
		}
	}
	return false;
}

VENICE_AMP_API void
venice_amp_clpc_rebalance_irqs(struct venice_amp_state *st)
{
	if (st == NULL || !st->irq_active || !st->gic_ready || !st->topo.valid || st->topo.pset0_count == 0u) {
		return;
	}
	uint32_t typer = amp_rd32(st->gicd_va + AMP_GICD_TYPER);
	uint32_t spi_most = 32u * ((typer & 0x1fu) + 1u) - 1u;
	if (spi_most >= AMP_GIC_SPI_SPURIOUS) {
		spi_most = AMP_GIC_SPI_SPURIOUS - 1u;
	}
	uint32_t espi_most = 0u;
	if ((typer & AMP_GICD_TYPER_ESPI) != 0u) {
		uint32_t range = (typer >> AMP_GICD_TYPER_ESPI_SH) & AMP_GICD_TYPER_ESPI_MK;
		espi_most = 32u * (range + 1u) + 4095u;
		if (espi_most > AMP_GIC_ESPI_MAX) {
			espi_most = AMP_GIC_ESPI_MAX;
		}
	}
	uint32_t skipped = 0u;
	for (uint32_t k = 0; k < VENICE_AMP_IRQ_SLOTS; k++) {
		uint32_t intid = g_amp_target_intids[k];
		if (amp_irq_already_saved(st, intid)) {
			continue;
		}
		bool is_espi = (intid >= AMP_GIC_ESPI_MIN && intid <= AMP_GIC_ESPI_MAX);
		uint32_t en_off, rt_off, bit;
		if (is_espi) {
			if (espi_most < AMP_GIC_ESPI_MIN || intid > espi_most) {
				skipped++;
				continue;
			}
			uint32_t idx = intid - AMP_GIC_ESPI_MIN;
			en_off = AMP_GICD_ISENABLERE(idx / 32u);
			rt_off = AMP_GICD_IROUTERE(idx);
			bit = 1u << (idx % 32u);
		} else {
			if (intid < AMP_GIC_SPI_MIN || intid > spi_most) {
				skipped++;
				continue;
			}
			en_off = AMP_GICD_ISENABLER(intid / 32u);
			rt_off = AMP_GICD_IROUTER(intid);
			bit = 1u << (intid % 32u);
		}
		/* Only rebalance IRQs that are currently enabled/attached. */
		if ((amp_rd32(st->gicd_va + en_off) & bit) == 0u) {
			skipped++;
			continue;
		}
		if (st->irq_count >= VENICE_AMP_IRQ_SLOTS) {
			break;
		}
		uint64_t orig = amp_rd64(st->gicd_va + rt_off);
		uint32_t target_cpu = st->topo.pset0_order[st->irq_count % st->topo.pset0_count];
		uint64_t target_rt = st->topo.cpus[target_cpu].mpidr_route;
		struct venice_amp_irq_save *slot = &st->irqs[st->irq_count++];
		slot->intid = intid;
		slot->orig_route = orig;
		slot->new_route = target_rt;
		slot->target_cpu = (uint8_t)target_cpu;
		slot->is_espi = is_espi ? 1u : 0u;
		slot->active = 1u;
		slot->mismatch = 0u;
		if (orig != target_rt) {
			amp_wr64(st->gicd_va + rt_off, target_rt);
			amp_barrier();
			(void)amp_gic_rwp_wait(st->gicd_va);
			uint64_t rb = amp_rd64(st->gicd_va + rt_off);
			const char *stat = "moved";
			if (rb == target_rt) {
				st->irq_moved++;
			} else if (rb == orig) {
				/* Gunyah EL2 / enabled-state RO or WI: do not classify as corrupt mismatch. */
				slot->active = 0u;
				st->irq_ro++;
				stat = "ro";
			} else {
				slot->mismatch = 1u;
				slot->active = 0u;
				st->irq_mismatch++;
				stat = "mismatch";
			}
#ifdef VENICE_AMP_EMBEDDED
			tell("VENICE-AMP-IRQ: intid=%u espi=%u orig=0x%llx want=0x%llx got=0x%llx st=%s\n",
			    intid, is_espi ? 1u : 0u, (unsigned long long)orig,
			    (unsigned long long)target_rt, (unsigned long long)rb, stat);
#else
			(void)stat;
#endif
		} else {
			/* Already on the desired pset 0 core; leave untouched on restore. */
			slot->active = 0u;
		}
	}
	st->irq_skipped = skipped;
	st->metrics.irq_moved = st->irq_moved;
	st->metrics.irq_skipped = st->irq_skipped;
	st->metrics.irq_ro = st->irq_ro;
	st->metrics.irq_mismatch = st->irq_mismatch;
}

VENICE_AMP_API bool
venice_amp_clpc_init(struct venice_amp_state *st,
    bool enable_edge, bool enable_irq_bal, uint64_t gicd_pa, uint32_t gicd_size)
{
	if (st == NULL) {
		return false;
	}
	memset(st, 0, sizeof(*st));
	if (!amp_read_topology(&st->topo)) {
		return false;
	}
	st->initialized = true;
	st->rec_mask = VENICE_AMP_REC_ALL;
	st->metrics.pset0_mask = st->topo.pset0_mask;
	st->metrics.pset1_mask = st->topo.pset1_mask;
	st->metrics.rec_mask = st->rec_mask;

	if (enable_edge && st->topo.order == VENICE_EDGE_MAX_ORDER) {
		memset(st->edge_orig, 0, sizeof(st->edge_orig));
#if defined(VENICE_AMP_HOST_TEST) || defined(HAKIOS_MMIO_TEST)
		uint8_t get_mask[4] = { 1u, 1u, 1u, 1u };
		sched_perfcontrol_edge_matrix_get(st->edge_orig, get_mask, 0u, (uint64_t)st->topo.order);
#else
		sched_clutch_edge edge_get[4];
		bool get_mask[4] = { true, true, true, true };
		memset(edge_get, 0, sizeof(edge_get));
		sched_perfcontrol_edge_matrix_get(edge_get, get_mask, 0u, (uint64_t)st->topo.order);
		for (unsigned i = 0; i < 4u; i++) {
			st->edge_orig[i] = edge_get[i].sce_edge_packed;
		}
#endif
		st->edge_orig_valid = true;
		st->edge_active = true;
		st->metrics.edge_enabled = 1u;
		st->metrics.edge_orig_saved = 1u;
		venice_amp_clpc_set_edge_mode(st, VENICE_AMP_EDGE_TURBO);
	}
	if (enable_irq_bal && amp_gic_init(st, gicd_pa, gicd_size)) {
		st->irq_active = true;
		st->metrics.irq_bal_enabled = 1u;
		venice_amp_clpc_rebalance_irqs(st);
	}
#ifndef VENICE_AMP_EMBEDDED
	__atomic_store_n(&g_amp_published, st, __ATOMIC_RELEASE);
#endif
	return st->edge_active || st->irq_active;
}

VENICE_AMP_API void
venice_amp_clpc_publish_metrics(struct venice_amp_state *st,
    const uint32_t domain_busy[3], const uint32_t domain_khz[3],
    uint32_t fc_sets, uint32_t fc_gets, uint32_t fc_fallbacks,
    uint32_t mbox_sets, uint32_t turbo_ms)
{
	if (st == NULL) {
		return;
	}
	uint32_t p0 = 0u, p1 = 0u;
	if (domain_busy != NULL) {
		p1 = domain_busy[0];
		p0 = domain_busy[1] > domain_busy[2] ? domain_busy[1] : domain_busy[2];
		st->metrics.d_busy_pct[0] = domain_busy[0];
		st->metrics.d_busy_pct[1] = domain_busy[1];
		st->metrics.d_busy_pct[2] = domain_busy[2];
	}
	if (domain_khz != NULL) {
		st->metrics.d_khz[0] = domain_khz[0];
		st->metrics.d_khz[1] = domain_khz[1];
		st->metrics.d_khz[2] = domain_khz[2];
	}
	st->metrics.pset0_busy_pct = p0;
	st->metrics.pset1_busy_pct = p1;
	st->metrics.fc_sets = fc_sets;
	st->metrics.fc_gets = fc_gets;
	st->metrics.fc_fallbacks = fc_fallbacks;
	st->metrics.mbox_sets = mbox_sets;
	st->metrics.turbo_ms = turbo_ms;
}

VENICE_AMP_API void
venice_amp_clpc_quiesce(struct venice_amp_state *st)
{
	if (st == NULL || !st->initialized) {
		return;
	}
	if (st->irq_active && st->gic_ready) {
		for (uint32_t i = 0; i < st->irq_count; i++) {
			struct venice_amp_irq_save *slot = &st->irqs[i];
			if (!slot->active) {
				continue;
			}
			uint32_t rt_off = slot->is_espi
			    ? AMP_GICD_IROUTERE(slot->intid - AMP_GIC_ESPI_MIN)
			    : AMP_GICD_IROUTER(slot->intid);
			/* Only restore if our programmed affinity is still in force. */
			if (amp_rd64(st->gicd_va + rt_off) == slot->new_route) {
				amp_wr64(st->gicd_va + rt_off, slot->orig_route);
				amp_barrier();
				(void)amp_gic_rwp_wait(st->gicd_va);
				st->irq_restored++;
			}
			slot->active = 0u;
		}
		st->irq_active = false;
		st->metrics.irq_restored = st->irq_restored;
	}
	if (st->topo.valid && st->rec_mask != VENICE_AMP_REC_ALL) {
		sched_perfcontrol_update_recommended_cores(VENICE_AMP_REC_ALL);
		st->rec_mask = VENICE_AMP_REC_ALL;
		st->rec_updates++;
		st->metrics.rec_mask = st->rec_mask;
		st->metrics.rec_updates = st->rec_updates;
	}
	if (st->edge_active) {
		venice_amp_clpc_set_edge_mode(st, VENICE_AMP_EDGE_RESTORE);
		st->edge_active = false;
	}
#ifndef VENICE_AMP_EMBEDDED
	__atomic_store_n(&g_amp_published, NULL, __ATOMIC_RELEASE);
#endif
	st->initialized = false;
}

#ifndef VENICE_AMP_EMBEDDED
void
venice_amp_get_metrics(struct venice_amp_metrics *out)
{
	struct venice_amp_state *st = __atomic_load_n(&g_amp_published, __ATOMIC_ACQUIRE);
	if (out == NULL) {
		return;
	}
	if (st == NULL) {
		memset(out, 0, sizeof(*out));
		return;
	}
	*out = st->metrics;
}
#endif
