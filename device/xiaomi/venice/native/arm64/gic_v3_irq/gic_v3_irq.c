/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Minimal GICv3 / GICv3.1 support for generic (non-Apple) ARMv8 boards.
 *
 * xnu-venice-gic-espi-v2 (row 372, gic_v3_irq.o):
 *   Extends xnu-venice-gic-espi-v1 with ARM IHI 0069H GICv3.1 Extended SPI
 *   (ESPI, INTID 4096..5119) AND regular SPI (INTID 32..1019, e.g. SM8950
 *   PDC GPIO 158 INTID 414 and SPMI periph_irq INTID 289) hardening:
 *     - Full GICD readback diagnostics on attach (ctlr, typer, ds, cpu, cpu_up,
 *       mpidr, route_rb, ig_rb, gmod_rb, prio_rb, ic_rb, en_rb, pend_rb, act_rb)
 *     - First-fire telemetry per attached SPI/ESPI (count == 1)
 *     - Word-aligned 32-bit RMW GICD_IPRIORITYR_W for both SPI & ESPI (safe on
 *       byte- and word-only EL2 hypervisor MMIO traps)
 *     - Bounded GICD_CTLR.RWP wait, ISENABLER readback check, DS==0 RAZ/WI
 *       handling, and saved register restore on detach for BOTH SPI & ESPI
 *     - Shared-level storm guard (16 consecutive fires -> mask + EOI + break)
 *       for BOTH level ESPI and level regular SPI
 *     - Exact export ABI parity with baseline gic_v3_irq.o (14 exports)
 *
 * Registers come from the device tree node /arm-io/gic:
 *   reg = <distributor offset, size, redistributor offset, size>
 */
#ifdef GIC_V3_HOST_TEST
#include "gic_v3_host_shim.h"
#else
#include <mach/mach_types.h>
#include <kern/debug.h>
#include <kern/simple_lock.h>
#include <os/atomic_private.h>
#include <arm/cpu_data_internal.h>
#include <arm/cpu_internal.h>
#include <arm/machine_cpu.h>
#include <arm/machine_routines.h>
#include <arm/rtclock.h>
#include <arm64/psci_smp.h>
#include <arm64/proc_reg.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <pexpert/arm64/board_config.h>
#endif

#if defined(GENERIC_GIC_V3_IRQ)

#define GICD_CTLR               0x0000
#define GICD_CTLR_ENABLE_G1NS   (1u << 1)
#define GICD_CTLR_ARE_NS        (1u << 4)
#define GICD_CTLR_DS            (1u << 6)
#define GICD_CTLR_RWP           (1u << 31)
#define GICD_TYPER              0x0004  /* [4:0] ITLinesNumber: SPIs up to 32 * (N + 1) - 1 */
#define GICD_TYPER_ESPI         (1u << 8)   /* extended SPIs, up to 32 * (ESPI_range [31:27] + 1) + 4095 */
#define GICD_TYPER_ESPI_SHIFT   27
#define GICD_TYPER_ESPI_MASK    0x1fu

#define GICD_IGROUPR(n)         (0x0080 + 4 * (n))
#define GICD_ISENABLER(n)       (0x0100 + 4 * (n))
#define GICD_ICENABLER(n)       (0x0180 + 4 * (n))
#define GICD_ISPENDR(n)         (0x0200 + 4 * (n))
#define GICD_ICPENDR(n)         (0x0280 + 4 * (n))
#define GICD_ISACTIVER(n)       (0x0300 + 4 * (n))
#define GICD_ICACTIVER(n)       (0x0380 + 4 * (n))
#define GICD_IPRIORITYR(n)      (0x0400 + (n))
#define GICD_IPRIORITYR_W(n)    (0x0400 + 4 * (n))  /* 32-bit word view */
#define GICD_ICFGR(n)           (0x0c00 + 4 * (n))
#define GICD_IGRPMODR(n)        (0x0d00 + 4 * (n))
#define GICD_IROUTER(n)         (0x6000 + 8 * (n))

/* ARM IHI 0069H GICv3.1 Extended SPI registers (all within first 64 KB) */
#define GICD_IGROUPRE(n)        (0x1000 + 4 * (n))  /* 0x1000..0x107f */
#define GICD_ISENABLERE(n)      (0x1200 + 4 * (n))  /* 0x1200..0x127f */
#define GICD_ICENABLERE(n)      (0x1400 + 4 * (n))  /* 0x1400..0x147f */
#define GICD_ISPENDRE(n)        (0x1600 + 4 * (n))  /* 0x1600..0x167f */
#define GICD_ICPENDRE(n)        (0x1800 + 4 * (n))  /* 0x1800..0x187f */
#define GICD_ISACTIVERE(n)      (0x1a00 + 4 * (n))  /* 0x1a00..0x1a7f */
#define GICD_ICACTIVERE(n)      (0x1c00 + 4 * (n))  /* 0x1c00..0x1c7f */
#define GICD_IPRIORITYRE(idx)   (0x2000 + (idx))    /* 0x2000..0x23ff */
#define GICD_IPRIORITYRE_W(n)   (0x2000 + 4 * (n))  /* 32-bit word view */
#define GICD_ICFGRE(n)          (0x3000 + 4 * (n))  /* 0x3000..0x30ff */
#define GICD_IGRPMODRE(n)       (0x3400 + 4 * (n))  /* 0x3400..0x347f */
#define GICD_IROUTERE(idx)      (0x8000 + 8 * (idx))/* 0x8000..0x9fff */

#define GICD_SIZE_LEAST         0x10000     /* every register above lies in the first 64 KB */

#define GICR_FRAME_SIZE         0x20000     /* RD_base + SGI_base per CPU */
#define GICR_TYPER              0x0008
#define GICR_TYPER_LAST         (1u << 4)
#define GICR_TYPER_VLPIS        (1u << 1)   /* GICv4: two more 64 KB frames (VLPI_base, reserved) */
#define GICR_WAKER              0x0014
#define GICR_WAKER_PROCSLEEP    (1u << 1)
#define GICR_WAKER_CHILDASLEEP  (1u << 2)
#define GICR_SGI_BASE           0x10000
#define GICR_IGROUPR0           (GICR_SGI_BASE + 0x0080)
#define GICR_ISENABLER0         (GICR_SGI_BASE + 0x0100)
#define GICR_ICENABLER0         (GICR_SGI_BASE + 0x0180)
#define GICR_ICPENDR0           (GICR_SGI_BASE + 0x0280)
#define GICR_ICACTIVER0         (GICR_SGI_BASE + 0x0380)
#define GICR_IPRIORITYR(n)      (GICR_SGI_BASE + 0x0400 + (n))
#define GICR_IGRPMODR0          (GICR_SGI_BASE + 0x0d00)

#define GIC_SGI_SIGNAL          0           /* cpu_signal(): another processor wants this one's attention */
#define GIC_SGI_STOP            1           /* psci_smp_stop_here(): the system is going back to the boot loader */
#define GIC_INTID_VTIMER        27          /* EL1 virtual timer PPI */
#define GIC_INTID_SPI_MIN       32
#define GIC_INTID_SPURIOUS_MIN  1020
#define GIC_INTID_SPURIOUS_MOST 1023        /* 1020 to 1023 are no interrupt; above them there are others */
#define GIC_INTID_ESPI_MIN      4096        /* extended SPIs (GICv3.1): 4096 to 5119 */
#define GIC_INTID_ESPI_MAX      5119
#define GIC_SPI_MOST            48          /* attached at a time */
#define GIC_PRIORITY_DEFAULT    0xa0
#define GIC_ESPI_RWP_LOOPS      1000000u    /* bounded RWP settle spin for ESPI operations */
#define GIC_ESPI_STORM_LIMIT    16u         /* consecutive level ESPI fires in one IRQ loop -> mask */

#define GIC_ESPI_MODE_OFF       0u          /* reject ESPI attach (exact legacy behavior) */
#define GIC_ESPI_MODE_ON        1u          /* allow ESPI attach if GICD_TYPER.ESPI==1 & ARE_NS==1 */
#define GIC_ESPI_MODE_AUDIT     2u          /* read-only ESPI register dump, return KERN_NOT_SUPPORTED */

static vm_offset_t gicd_base, gicr_base;
static uint32_t gic_intid_most = 1019;  /* the last INTID the distributor has, from GICD_TYPER */
static uint32_t gic_espi_most;          /* ... and the last extended SPI; 0: it has none */
static uint32_t gic_espi_mode = GIC_ESPI_MODE_ON;
static uint32_t gic_espi_typer;
static uint32_t gic_espi_range;
static uint64_t gic_espi_irq_count;
static uint64_t gic_espi_storm_count;
static uint32_t gic_espi_last_storm;
static uint32_t gic_espi_last_storm_logged;
static uint32_t gic_espi_reject_logged;
static uint32_t gic_espi_route_mismatch_count;
static uint32_t gic_spi_route_mismatch_count;
static vm_size_t   gicr_size;
static vm_offset_t gicr_cpu_base[MAX_CPUS]; /* each processor's redistributor frame */
/*
 * Its CPU interface and its redistributor's part set up (gic_v3_irq_cpu_init()), and not shut down since.
 */
static bool gic_cpu_up[MAX_CPUS];

#define GIC_IAR_TAKEN           (1ULL << 63)
static uint64_t gic_active_iar[MAX_CPUS];
uint64_t        gic_unhandled_count;
uint32_t        gic_last_unhandled;

/*
 * The attached SPIs and ESPIs. A slot is filled before its interrupt is enabled and emptied after it has
 * been disabled and no handler of it runs any more (busy), so the handler path reads the table
 * without a lock.
 */
struct gic_spi {
	uint32_t intid;                     /* 0: a free slot */
	void   (*handler)(void *context, uint32_t intid);
	void    *context;
	uint32_t busy;                      /* handlers of it running now */
	uint64_t count;
	bool     is_espi;
	bool     edge;
	bool     saved_valid;
	bool     saved_igroupr;
	bool     saved_igrpmodr;
	uint8_t  saved_prio;
	uint8_t  saved_icfgr;
	uint64_t saved_irouter;
};
static struct gic_spi gic_spi[GIC_SPI_MOST];
static decl_simple_lock_data(, gic_spi_lock);

void gic_v3_irq_cpu_init(void);
void gic_v3_irq_quiesce(void);
kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context);
void gic_v3_spi_mask(uint32_t intid);
void gic_v3_spi_unmask(uint32_t intid);
void gic_v3_spi_detach(uint32_t intid);
uint64_t gic_v3_spi_count(uint32_t intid);
void gic_v3_irq_cpu_shutdown(void);
void gic_v3_irq_sleep_enter(void);
void gic_v3_irq_sleep_exit(void);
void gic_v3_irq_signal(uint32_t phys_id);
void gic_v3_irq_signal_stop(uint32_t phys_id);

static inline uint32_t
gic_read32(vm_offset_t addr)
{
#ifdef GIC_V3_HOST_TEST
	return gic_host_mmio_rd32(addr);
#else
	return *(volatile uint32_t *)addr;
#endif
}

static inline void
gic_write32(vm_offset_t addr, uint32_t value)
{
#ifdef GIC_V3_HOST_TEST
	gic_host_mmio_wr32(addr, value);
#else
	*(volatile uint32_t *)addr = value;
#endif
}

static inline uint64_t
gic_read64(vm_offset_t addr)
{
#ifdef GIC_V3_HOST_TEST
	return gic_host_mmio_rd64(addr);
#else
	return *(volatile uint64_t *)addr;
#endif
}

static inline void
gic_write64(vm_offset_t addr, uint64_t value)
{
#ifdef GIC_V3_HOST_TEST
	gic_host_mmio_wr64(addr, value);
#else
	*(volatile uint64_t *)addr = value;
#endif
}

static inline bool
gic_is_regular_spi(uint32_t intid)
{
	return intid >= GIC_INTID_SPI_MIN && intid < GIC_INTID_SPURIOUS_MIN;
}

static inline bool
gic_is_espi(uint32_t intid)
{
	return intid >= GIC_INTID_ESPI_MIN && intid <= GIC_INTID_ESPI_MAX;
}

static inline bool
gic_espi_in_range(uint32_t intid)
{
	return gic_espi_most >= GIC_INTID_ESPI_MIN &&
	       intid >= GIC_INTID_ESPI_MIN && intid <= gic_espi_most;
}

static void
gic_mask(uint32_t intid)
{
	if (intid < 32) {
		gic_write32(gicr_cpu_base[cpu_number()] + GICR_ICENABLER0, 1u << intid);
	} else if (gic_is_regular_spi(intid)) {
		gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
	} else if (gic_espi_in_range(intid)) {
		uint32_t idx = intid - GIC_INTID_ESPI_MIN;
		gic_write32(gicd_base + GICD_ICENABLERE(idx / 32), 1u << (idx % 32));
	}
}

static bool
gic_distributor_settle_bounded(uint32_t max_loops)
{
	for (uint32_t i = 0; i < max_loops; i++) {
		if ((gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) == 0u) {
			return true;
		}
	}
	return (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) == 0u;
}

static void __attribute__((unused))
gic_distributor_settle(void)
{
	while (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) {
		/* wait for the change to take effect */
	}
}

static bool __attribute__((unused))
gic_espi_is_pending(uint32_t intid)
{
	if (gicd_base == 0 || !gic_espi_in_range(intid)) {
		return false;
	}
	uint32_t idx = intid - GIC_INTID_ESPI_MIN;
	return (gic_read32(gicd_base + GICD_ISPENDRE(idx / 32)) & (1u << (idx % 32))) != 0u;
}

static void __attribute__((unused))
gic_espi_set_pending(uint32_t intid)
{
	if (gicd_base != 0 && gic_espi_in_range(intid)) {
		uint32_t idx = intid - GIC_INTID_ESPI_MIN;
		gic_write32(gicd_base + GICD_ISPENDRE(idx / 32), 1u << (idx % 32));
	}
}

static void
gic_espi_clear_pending(uint32_t intid)
{
	if (gicd_base != 0 && gic_espi_in_range(intid)) {
		uint32_t idx = intid - GIC_INTID_ESPI_MIN;
		gic_write32(gicd_base + GICD_ICPENDRE(idx / 32), 1u << (idx % 32));
	}
}

static void
gic_espi_audit_ro(uint32_t intid)
{
	uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
	uint32_t typer = gic_read32(gicd_base + GICD_TYPER);
	if (!gic_espi_in_range(intid)) {
		kprintf("gic: espi audit intid=%u unsupported ctlr=0x%x typer=0x%x espi=%u range=%u most=%u\n",
		    intid, ctlr, typer, (typer & GICD_TYPER_ESPI) ? 1u : 0u,
		    (typer >> GICD_TYPER_ESPI_SHIFT) & GICD_TYPER_ESPI_MASK, gic_espi_most);
		return;
	}
	uint32_t idx = intid - GIC_INTID_ESPI_MIN;
	uint32_t word = idx / 32;
	uint32_t bit = 1u << (idx % 32);
	uint32_t pword = gic_read32(gicd_base + GICD_IPRIORITYRE_W(idx / 4));
	uint32_t prio = (pword >> ((idx % 4) * 8)) & 0xffu;
	uint32_t icfg = (gic_read32(gicd_base + GICD_ICFGRE(idx / 16)) >> ((idx % 16) * 2)) & 0x3u;
	uint64_t iroute = gic_read64(gicd_base + GICD_IROUTERE(idx));
	kprintf("gic: espi audit intid=%u idx=%u ctlr=0x%x typer=0x%x en=%u pend=%u act=%u grp=%u gmod=%u prio=0x%x cfg=%u route=0x%llx\n",
	    intid, idx, ctlr, typer,
	    (gic_read32(gicd_base + GICD_ISENABLERE(word)) & bit) ? 1u : 0u,
	    (gic_read32(gicd_base + GICD_ISPENDRE(word)) & bit) ? 1u : 0u,
	    (gic_read32(gicd_base + GICD_ISACTIVERE(word)) & bit) ? 1u : 0u,
	    (gic_read32(gicd_base + GICD_IGROUPRE(word)) & bit) ? 1u : 0u,
	    (gic_read32(gicd_base + GICD_IGRPMODRE(word)) & bit) ? 1u : 0u,
	    prio, icfg, iroute);
}

static void
gic_espi_restore_slot_locked(const struct gic_spi *slot)
{
	if (!slot->is_espi || !slot->saved_valid || !gic_espi_in_range(slot->intid)) {
		return;
	}
	uint32_t idx = slot->intid - GIC_INTID_ESPI_MIN;
	uint32_t word = idx / 32;
	uint32_t bit = 1u << (idx % 32);
	uint32_t ig = gic_read32(gicd_base + GICD_IGROUPRE(word));
	gic_write32(gicd_base + GICD_IGROUPRE(word), slot->saved_igroupr ? (ig | bit) : (ig & ~bit));
	uint32_t gm = gic_read32(gicd_base + GICD_IGRPMODRE(word));
	gic_write32(gicd_base + GICD_IGRPMODRE(word), slot->saved_igrpmodr ? (gm | bit) : (gm & ~bit));
	vm_offset_t paddr = gicd_base + GICD_IPRIORITYRE_W(idx / 4);
	uint32_t pshift = (idx % 4) * 8u;
	uint32_t pval = gic_read32(paddr) & ~(0xffu << pshift);
	gic_write32(paddr, pval | ((uint32_t)slot->saved_prio << pshift));
	vm_offset_t caddr = gicd_base + GICD_ICFGRE(idx / 16);
	uint32_t cshift = (idx % 16) * 2u;
	uint32_t cval = gic_read32(caddr) & ~(3u << cshift);
	gic_write32(caddr, cval | ((uint32_t)(slot->saved_icfgr & 3u) << cshift));
	gic_write64(gicd_base + GICD_IROUTERE(idx), slot->saved_irouter);
}

static void
gic_spi_restore_slot_locked(const struct gic_spi *slot)
{
	if (slot->is_espi || !slot->saved_valid || !gic_is_regular_spi(slot->intid)) {
		return;
	}
	uint32_t word = slot->intid / 32u;
	uint32_t bit = 1u << (slot->intid % 32u);
	uint32_t ig = gic_read32(gicd_base + GICD_IGROUPR(word));
	gic_write32(gicd_base + GICD_IGROUPR(word), slot->saved_igroupr ? (ig | bit) : (ig & ~bit));
	uint32_t gm = gic_read32(gicd_base + GICD_IGRPMODR(word));
	gic_write32(gicd_base + GICD_IGRPMODR(word), slot->saved_igrpmodr ? (gm | bit) : (gm & ~bit));
	vm_offset_t paddr = gicd_base + GICD_IPRIORITYR_W(slot->intid / 4u);
	uint32_t pshift = (slot->intid % 4u) * 8u;
	uint32_t pval = gic_read32(paddr) & ~(0xffu << pshift);
	gic_write32(paddr, pval | ((uint32_t)slot->saved_prio << pshift));
	vm_offset_t caddr = gicd_base + GICD_ICFGR(slot->intid / 16u);
	uint32_t cshift = (slot->intid % 16u) * 2u;
	uint32_t cval = gic_read32(caddr) & ~(3u << cshift);
	gic_write32(caddr, cval | ((uint32_t)(slot->saved_icfgr & 3u) << cshift));
	gic_write64(gicd_base + GICD_IROUTER(slot->intid), slot->saved_irouter);
}

static void
gic_send_sgi(uint32_t phys_id, uint32_t sgi)
{
	uint64_t aff0 = phys_id & 0xff, aff1 = (phys_id >> 8) & 0xff, aff2 = (phys_id >> 16) & 0xff;

	__builtin_arm_wsr64("ICC_SGI1R_EL1", ((aff0 >> 4) << 44) | ((uint64_t)sgi << 24) | (aff2 << 32) | (aff1 << 16) |
	    (1ULL << (aff0 & 15)));
	__builtin_arm_isb(ISB_SY);
}

void
gic_v3_irq_signal(uint32_t phys_id)
{
	gic_send_sgi(phys_id, GIC_SGI_SIGNAL);
}

void
gic_v3_irq_signal_stop(uint32_t phys_id)
{
	gic_send_sgi(phys_id, GIC_SGI_STOP);
}

/* An SPI or ESPI that a driver has attached: its handler called. false: nobody has it. */
static bool
gic_spi_handle(uint32_t intid, bool *out_is_level_guarded)
{
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		struct gic_spi *spi = &gic_spi[i];

		if (os_atomic_load(&spi->intid, acquire) == intid) {
			os_atomic_inc(&spi->busy, seq_cst);
			if (os_atomic_load(&spi->intid, seq_cst) == intid) {
				if (out_is_level_guarded != NULL) {
					*out_is_level_guarded = !spi->edge;
				}
				spi->count++;
				if (spi->is_espi) {
					gic_espi_irq_count++;
				}
				if (spi->count == 1u) {
					kprintf("gic: first irq intid=%u cpu=%d espi=%u edge=%u\n",
					    intid, cpu_number(), spi->is_espi ? 1u : 0u, spi->edge ? 1u : 0u);
				}
				spi->handler(spi->context, intid);
			}
			os_atomic_dec(&spi->busy, release);
			return true;
		}
	}
	return false;
}

void
gic_v3_spi_mask(uint32_t intid)
{
	if (gicd_base == 0) {
		return;
	}
	if (gic_is_regular_spi(intid)) {
		gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
	} else if (gic_espi_in_range(intid)) {
		uint32_t idx = intid - GIC_INTID_ESPI_MIN;
		gic_write32(gicd_base + GICD_ICENABLERE(idx / 32), 1u << (idx % 32));
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
	}
}

void
gic_v3_spi_unmask(uint32_t intid)
{
	if (gicd_base == 0) {
		return;
	}
	if (gic_is_regular_spi(intid)) {
		gic_write32(gicd_base + GICD_ISENABLER(intid / 32), 1u << (intid % 32));
	} else if (gic_espi_in_range(intid)) {
		uint32_t idx = intid - GIC_INTID_ESPI_MIN;
		gic_write32(gicd_base + GICD_ISENABLERE(idx / 32), 1u << (idx % 32));
	}
}

static kern_return_t
gic_v3_espi_attach_locked(struct gic_spi *slot, uint32_t intid, bool edge,
                          void (*handler)(void *context, uint32_t intid), void *context,
                          uint64_t mpidr, uint32_t *out_en_rb, uint32_t *out_ds)
{
	uint32_t idx = intid - GIC_INTID_ESPI_MIN;
	uint32_t word = idx / 32;
	uint32_t bit = 1u << (idx % 32);
	uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
	uint32_t ds = (ctlr & GICD_CTLR_DS) ? 1u : 0u;
	uint64_t target = (mpidr & 0xff00000000ull) | (mpidr & 0xffffffull);

	*out_en_rb = 0u;
	*out_ds = ds;

	/* Mask first and ensure distributor settles before mutating shared config words. */
	gic_write32(gicd_base + GICD_ICENABLERE(word), bit);
	if (!gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS)) {
		return KERN_FAILURE;
	}

	/* Snapshot original state for clean restore in gic_v3_spi_detach(). */
	uint32_t orig_ig = gic_read32(gicd_base + GICD_IGROUPRE(word));
	uint32_t orig_gm = gic_read32(gicd_base + GICD_IGRPMODRE(word));
	vm_offset_t paddr = gicd_base + GICD_IPRIORITYRE_W(idx / 4);
	uint32_t pshift = (idx % 4) * 8u;
	uint32_t orig_pword = gic_read32(paddr);
	vm_offset_t caddr = gicd_base + GICD_ICFGRE(idx / 16);
	uint32_t cshift = (idx % 16) * 2u;
	uint32_t orig_cword = gic_read32(caddr);
	uint64_t orig_route = gic_read64(gicd_base + GICD_IROUTERE(idx));

	/* Keep slot->intid == 0 until handler & context are initialized and
	 * published with release ordering so lockless gic_spi_handle() can never
	 * observe a half-initialized slot with a NULL/stale handler! */
	slot->is_espi = true;
	slot->edge = edge;
	slot->saved_valid = true;
	slot->saved_igroupr = (orig_ig & bit) != 0u;
	slot->saved_igrpmodr = (orig_gm & bit) != 0u;
	slot->saved_prio = (uint8_t)((orig_pword >> pshift) & 0xffu);
	slot->saved_icfgr = (uint8_t)((orig_cword >> cshift) & 3u);
	slot->saved_irouter = orig_route;

	/* Clear any stale pending/active state. */
	gic_write32(gicd_base + GICD_ICPENDRE(word), bit);
	gic_write32(gicd_base + GICD_ICACTIVERE(word), bit);

	/*
	 * Group 1 Non-secure. Note: per ARM IHI 0069H, when GICD_CTLR.DS==0
	 * (common under TrustZone / EL2 hypervisors), IGROUPRnE and IGRPMODRnE
	 * are RAZ/WI for Non-secure accesses; we still attempt the write and
	 * only enforce readback when DS==1.
	 */
	gic_write32(gicd_base + GICD_IGROUPRE(word), orig_ig | bit);
	gic_write32(gicd_base + GICD_IGRPMODRE(word), orig_gm & ~bit);

	/* Priority via 32-bit RMW (compatible with byte- and word-only distributors). */
	gic_write32(paddr, (orig_pword & ~(0xffu << pshift)) | ((uint32_t)GIC_PRIORITY_DEFAULT << pshift));

	/* Trigger mode: bit 1 = edge (2u) or level (0u). */
	gic_write32(caddr, (orig_cword & ~(3u << cshift)) | ((edge ? 2u : 0u) << cshift));

	/* Affinity routing: Aff3[39:32], Aff2.Aff1.Aff0[23:0], IRM[31]=0 (specific PE). */
	gic_write64(gicd_base + GICD_IROUTERE(idx), target);

	if (!gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS)) {
		struct gic_spi snap = *slot;
		snap.intid = intid;
		gic_espi_restore_slot_locked(&snap);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
		slot->saved_valid = false;
		slot->is_espi = false;
		return KERN_FAILURE;
	}

	/* Verify Group 1 NS only when DS==1 (when DS==0 NS writes are RAZ/WI). */
	if (ds != 0u && (gic_read32(gicd_base + GICD_IGROUPRE(word)) & bit) == 0u) {
		struct gic_spi snap = *slot;
		snap.intid = intid;
		gic_espi_restore_slot_locked(&snap);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
		slot->saved_valid = false;
		slot->is_espi = false;
		return KERN_FAILURE;
	}

	slot->handler = handler;
	slot->context = context;
	slot->count = 0;
	os_atomic_store(&slot->intid, intid, release);

	/* Enable and verify ISENABLERnE latched to 1. */
	gic_write32(gicd_base + GICD_ISENABLERE(word), bit);
	if (!gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS)) {
		os_atomic_store(&slot->intid, 0u, seq_cst);
		while (os_atomic_load(&slot->busy, seq_cst) != 0u) {
		}
		gic_write32(gicd_base + GICD_ICENABLERE(word), bit);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
		struct gic_spi snap = *slot;
		snap.intid = intid;
		gic_espi_restore_slot_locked(&snap);
		slot->handler = NULL;
		slot->context = NULL;
		slot->saved_valid = false;
		slot->is_espi = false;
		return KERN_FAILURE;
	}
	uint32_t en_rb = (gic_read32(gicd_base + GICD_ISENABLERE(word)) & bit) ? 1u : 0u;
	*out_en_rb = en_rb;
	if (en_rb == 0u) {
		os_atomic_store(&slot->intid, 0u, seq_cst);
		while (os_atomic_load(&slot->busy, seq_cst) != 0u) {
		}
		struct gic_spi snap = *slot;
		snap.intid = intid;
		gic_espi_restore_slot_locked(&snap);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
		slot->handler = NULL;
		slot->context = NULL;
		slot->saved_valid = false;
		slot->is_espi = false;
		return KERN_FAILURE;
	}
	return KERN_SUCCESS;
}

static kern_return_t
gic_v3_regular_spi_attach_locked(struct gic_spi *slot, uint32_t intid, bool edge,
                                 void (*handler)(void *context, uint32_t intid), void *context,
                                 uint64_t mpidr, uint32_t *out_en_rb, uint32_t *out_ds)
{
	uint32_t word = intid / 32u;
	uint32_t bit = 1u << (intid % 32u);
	uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
	uint32_t ds = (ctlr & GICD_CTLR_DS) ? 1u : 0u;
	uint64_t target = (mpidr & 0xff00000000ull) | (mpidr & 0xffffffull);

	*out_en_rb = 0u;
	*out_ds = ds;

	gic_write32(gicd_base + GICD_ICENABLER(word), bit);
	if (!gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS)) {
		return KERN_FAILURE;
	}

	uint32_t orig_ig = gic_read32(gicd_base + GICD_IGROUPR(word));
	uint32_t orig_gm = gic_read32(gicd_base + GICD_IGRPMODR(word));
	vm_offset_t paddr = gicd_base + GICD_IPRIORITYR_W(intid / 4u);
	uint32_t pshift = (intid % 4u) * 8u;
	uint32_t orig_pword = gic_read32(paddr);
	vm_offset_t caddr = gicd_base + GICD_ICFGR(intid / 16u);
	uint32_t cshift = (intid % 16u) * 2u;
	uint32_t orig_cword = gic_read32(caddr);
	uint64_t orig_route = gic_read64(gicd_base + GICD_IROUTER(intid));

	/* Keep slot->intid == 0 until handler & context are ready! */
	slot->is_espi = false;
	slot->edge = edge;
	slot->saved_valid = true;
	slot->saved_igroupr = (orig_ig & bit) != 0u;
	slot->saved_igrpmodr = (orig_gm & bit) != 0u;
	slot->saved_prio = (uint8_t)((orig_pword >> pshift) & 0xffu);
	slot->saved_icfgr = (uint8_t)((orig_cword >> cshift) & 3u);
	slot->saved_irouter = orig_route;

	gic_write32(gicd_base + GICD_ICPENDR(word), bit);
	gic_write32(gicd_base + GICD_ICACTIVER(word), bit);
	gic_write32(gicd_base + GICD_IGROUPR(word), orig_ig | bit);
	gic_write32(gicd_base + GICD_IGRPMODR(word), orig_gm & ~bit);
	gic_write32(paddr, (orig_pword & ~(0xffu << pshift)) | ((uint32_t)GIC_PRIORITY_DEFAULT << pshift));
	gic_write32(caddr, (orig_cword & ~(3u << cshift)) | ((edge ? 2u : 0u) << cshift));
	gic_write64(gicd_base + GICD_IROUTER(intid), target);

	if (!gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS)) {
		struct gic_spi snap = *slot;
		snap.intid = intid;
		gic_spi_restore_slot_locked(&snap);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
		slot->saved_valid = false;
		return KERN_FAILURE;
	}
	if (ds != 0u && (gic_read32(gicd_base + GICD_IGROUPR(word)) & bit) == 0u) {
		struct gic_spi snap = *slot;
		snap.intid = intid;
		gic_spi_restore_slot_locked(&snap);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
		slot->saved_valid = false;
		return KERN_FAILURE;
	}

	slot->handler = handler;
	slot->context = context;
	slot->count = 0;
	os_atomic_store(&slot->intid, intid, release);

	gic_write32(gicd_base + GICD_ISENABLER(word), bit);
	if (!gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS)) {
		os_atomic_store(&slot->intid, 0u, seq_cst);
		while (os_atomic_load(&slot->busy, seq_cst) != 0u) {
		}
		gic_write32(gicd_base + GICD_ICENABLER(word), bit);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
		struct gic_spi snap = *slot;
		snap.intid = intid;
		gic_spi_restore_slot_locked(&snap);
		slot->handler = NULL;
		slot->context = NULL;
		slot->saved_valid = false;
		return KERN_FAILURE;
	}
	uint32_t en_rb = (gic_read32(gicd_base + GICD_ISENABLER(word)) & bit) ? 1u : 0u;
	*out_en_rb = en_rb;
	if (en_rb == 0u) {
		os_atomic_store(&slot->intid, 0u, seq_cst);
		while (os_atomic_load(&slot->busy, seq_cst) != 0u) {
		}
		struct gic_spi snap = *slot;
		snap.intid = intid;
		gic_spi_restore_slot_locked(&snap);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
		slot->handler = NULL;
		slot->context = NULL;
		slot->saved_valid = false;
		return KERN_FAILURE;
	}
	return KERN_SUCCESS;
}

/*
 * A driver takes an SPI (32..1019) or GICv3.1 ESPI (4096..5119): edge- or level-triggered,
 * Group 1, the default priority, routed to the processor this runs on, and enabled.
 */
kern_return_t
gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context)
{
	uint64_t mpidr = __builtin_arm_rsr64("MPIDR_EL1");
	uint64_t target = (mpidr & 0xff00000000ull) | (mpidr & 0xffffffull);
	int cpu = cpu_number();
	struct gic_spi *slot = NULL;
	bool is_espi = gic_is_espi(intid);

	if (gicd_base == 0 || handler == NULL) {
		return KERN_INVALID_ARGUMENT;
	}
	if (is_espi) {
		if (gic_espi_mode == GIC_ESPI_MODE_AUDIT) {
			gic_espi_audit_ro(intid);
			return KERN_NOT_SUPPORTED;
		}
		if (gic_espi_mode != GIC_ESPI_MODE_ON || !gic_espi_in_range(intid) ||
		    (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_ARE_NS) == 0u) {
			if (gic_espi_reject_logged != intid) {
				gic_espi_reject_logged = intid;
				kprintf("gic: espi attach rejected intid=%u mode=%u espi_most=%u typer=0x%x ctlr=0x%x\n",
				    intid, gic_espi_mode, gic_espi_most,
				    gic_espi_typer, gic_read32(gicd_base + GICD_CTLR));
			}
			return KERN_INVALID_ARGUMENT;
		}
	} else if (!gic_is_regular_spi(intid) || intid > gic_intid_most) {
		return KERN_INVALID_ARGUMENT;
	}

	simple_lock(&gic_spi_lock, LCK_GRP_NULL);
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (gic_spi[i].intid == intid) {
			simple_unlock(&gic_spi_lock);
			return KERN_NAME_EXISTS;
		}
		if (slot == NULL && gic_spi[i].intid == 0 && gic_spi[i].busy == 0) {
			slot = &gic_spi[i];
		}
	}
	if (slot == NULL) {
		simple_unlock(&gic_spi_lock);
		return KERN_RESOURCE_SHORTAGE;
	}

	if (is_espi) {
		uint32_t en_rb = 0u, ds = 0u;
		kern_return_t rc = gic_v3_espi_attach_locked(slot, intid, edge, handler, context, mpidr, &en_rb, &ds);
		simple_unlock(&gic_spi_lock);
		uint32_t idx = intid - GIC_INTID_ESPI_MIN;
		uint32_t word = idx / 32u;
		uint32_t bit = 1u << (idx % 32u);
		uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
		uint32_t ic_rb = (gic_read32(gicd_base + GICD_ICFGRE(idx / 16u)) >> ((idx % 16u) * 2u)) & 3u;
		uint32_t ig_rb = (gic_read32(gicd_base + GICD_IGROUPRE(word)) & bit) ? 1u : 0u;
		uint32_t gm_rb = (gic_read32(gicd_base + GICD_IGRPMODRE(word)) & bit) ? 1u : 0u;
		uint32_t pr_rb = (gic_read32(gicd_base + GICD_IPRIORITYRE_W(idx / 4u)) >> ((idx % 4u) * 8u)) & 0xffu;
		uint32_t pe_rb = (gic_read32(gicd_base + GICD_ISPENDRE(word)) & bit) ? 1u : 0u;
		uint32_t ac_rb = (gic_read32(gicd_base + GICD_ISACTIVERE(word)) & bit) ? 1u : 0u;
		uint64_t rt_rb = gic_read64(gicd_base + GICD_IROUTERE(idx));
		if (rc == KERN_SUCCESS && rt_rb != target) {
			gic_espi_route_mismatch_count++;
		}
		kprintf("gic: espi attach intid=%u idx=%u edge=%u rc=%d cpu=%d up=%u ctlr=0x%x ds=%u "
		    "mpidr=0x%llx route=0x%llx ig=%u gmod=%u prio=0x%x ic=%u en=%u pend=%u act=%u\n",
		    intid, idx, edge ? 1u : 0u, (int)rc, cpu, gic_cpu_up[cpu] ? 1u : 0u, ctlr, ds,
		    mpidr, rt_rb, ig_rb, gm_rb, pr_rb, ic_rb, en_rb, pe_rb, ac_rb);
		return rc;
	}

	uint32_t en_rb = 0u, ds = 0u;
	kern_return_t rc = gic_v3_regular_spi_attach_locked(slot, intid, edge, handler, context, mpidr, &en_rb, &ds);
	simple_unlock(&gic_spi_lock);
	uint32_t word = intid / 32u;
	uint32_t bit = 1u << (intid % 32u);
	uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
	uint32_t ic_rb = (gic_read32(gicd_base + GICD_ICFGR(intid / 16u)) >> ((intid % 16u) * 2u)) & 3u;
	uint32_t ig_rb = (gic_read32(gicd_base + GICD_IGROUPR(word)) & bit) ? 1u : 0u;
	uint32_t gm_rb = (gic_read32(gicd_base + GICD_IGRPMODR(word)) & bit) ? 1u : 0u;
	uint32_t pr_rb = (gic_read32(gicd_base + GICD_IPRIORITYR_W(intid / 4u)) >> ((intid % 4u) * 8u)) & 0xffu;
	uint32_t pe_rb = (gic_read32(gicd_base + GICD_ISPENDR(word)) & bit) ? 1u : 0u;
	uint32_t ac_rb = (gic_read32(gicd_base + GICD_ISACTIVER(word)) & bit) ? 1u : 0u;
	uint64_t rt_rb = gic_read64(gicd_base + GICD_IROUTER(intid));
	if (rc == KERN_SUCCESS && rt_rb != target) {
		gic_spi_route_mismatch_count++;
	}
	kprintf("gic: spi attach intid=%u edge=%u rc=%d cpu=%d up=%u ctlr=0x%x ds=%u "
	    "mpidr=0x%llx route=0x%llx ig=%u gmod=%u prio=0x%x ic=%u en=%u pend=%u act=%u\n",
	    intid, edge ? 1u : 0u, (int)rc, cpu, gic_cpu_up[cpu] ? 1u : 0u, ctlr, ds,
	    mpidr, rt_rb, ig_rb, gm_rb, pr_rb, ic_rb, en_rb, pe_rb, ac_rb);
	return rc;
}

/* ... and gives it back: disabled, nothing pending, and no handler of it running when this returns. */
void
gic_v3_spi_detach(uint32_t intid)
{
	bool is_espi = gic_is_espi(intid);

	/* 1. Mask new deliveries first, then unpublish slot and drain any active handler
	 *    BEFORE clearing GICD_ICACTIVER(E) (ARM IHI 0069H §12.9.2). */
	gic_v3_spi_mask(intid);
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (os_atomic_load(&gic_spi[i].intid, acquire) == intid) {
			os_atomic_store(&gic_spi[i].intid, 0, seq_cst);
			while (os_atomic_load(&gic_spi[i].busy, seq_cst) != 0) {
				/* a handler of it on another processor is finishing */
			}
			simple_lock(&gic_spi_lock, LCK_GRP_NULL);
			if (gicd_base != 0) {
				if (gic_is_regular_spi(intid)) {
					gic_write32(gicd_base + GICD_ICPENDR(intid / 32), 1u << (intid % 32));
					gic_write32(gicd_base + GICD_ICACTIVER(intid / 32), 1u << (intid % 32));
				} else if (gic_espi_in_range(intid)) {
					uint32_t idx = intid - GIC_INTID_ESPI_MIN;
					gic_espi_clear_pending(intid);
					gic_write32(gicd_base + GICD_ICACTIVERE(idx / 32), 1u << (idx % 32));
				}
				if (gic_spi[i].saved_valid) {
					struct gic_spi snap = gic_spi[i];
					snap.intid = intid;
					if (is_espi) {
						gic_espi_restore_slot_locked(&snap);
					} else {
						gic_spi_restore_slot_locked(&snap);
					}
					(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
				}
			}
			gic_spi[i].handler = NULL;
			gic_spi[i].context = NULL;
			gic_spi[i].saved_valid = false;
			gic_spi[i].is_espi = false;
			simple_unlock(&gic_spi_lock);
			return;
		}
	}
	if (gicd_base != 0) {
		if (gic_is_regular_spi(intid)) {
			gic_write32(gicd_base + GICD_ICPENDR(intid / 32), 1u << (intid % 32));
			gic_write32(gicd_base + GICD_ICACTIVER(intid / 32), 1u << (intid % 32));
		} else if (gic_espi_in_range(intid)) {
			uint32_t idx = intid - GIC_INTID_ESPI_MIN;
			gic_espi_clear_pending(intid);
			gic_write32(gicd_base + GICD_ICACTIVERE(idx / 32), 1u << (idx % 32));
		}
	}
}

/* How many have arrived since it was attached. */
uint64_t
gic_v3_spi_count(uint32_t intid)
{
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (os_atomic_load(&gic_spi[i].intid, acquire) == intid) {
			return gic_spi[i].count;
		}
	}
	return 0;
}

static void
gic_irq_handler(__unused void *target, __unused void *refCon, __unused void *nub, __unused int source)
{
	int cpu = cpu_number();
	uint32_t last_espi = 0u;
	uint32_t consec_espi = 0u;

	for (;;) {
		uint64_t iar = __builtin_arm_rsr64("ICC_IAR1_EL1");
		uint32_t intid = (uint32_t)(iar & 0xffffff);
		bool is_level_espi = false;

		if (intid >= GIC_INTID_SPURIOUS_MIN && intid <= GIC_INTID_SPURIOUS_MOST) {
			break;
		}
		gic_active_iar[cpu] = iar | GIC_IAR_TAKEN;

		if (intid == GIC_INTID_VTIMER) {
			getCpuDatap()->cpu_decrementer = -1; /* Large */
			rtclock_intr(TRUE);
			consec_espi = 0u;
		} else if (intid == GIC_SGI_SIGNAL) {
			cpu_signal_handler();
			consec_espi = 0u;
		} else if (intid == GIC_SGI_STOP) {
			psci_smp_stop_here();
			consec_espi = 0u;
		} else if (intid >= GIC_INTID_SPI_MIN && gic_spi_handle(intid, &is_level_espi)) {
			/* Shared-level ESPI storm guard (e.g. unowned TLMM GPIO holding summary line high). */
			if (is_level_espi) {
				if (intid == last_espi) {
					consec_espi++;
				} else {
					last_espi = intid;
					consec_espi = 1u;
				}
				if (consec_espi >= GIC_ESPI_STORM_LIMIT) {
					gic_mask(intid);
					gic_espi_storm_count++;
					gic_espi_last_storm = intid;
					if (gic_espi_last_storm_logged != intid) {
						gic_espi_last_storm_logged = intid;
						kprintf("gic: level storm masked intid=%u cpu=%d storms=%llu\n",
						    intid, cpu, (unsigned long long)gic_espi_storm_count);
					}
					__builtin_arm_wsr64("ICC_EOIR1_EL1", iar);
					__builtin_arm_isb(ISB_SY);
					gic_active_iar[cpu] = 0;
					break;
				}
			} else {
				consec_espi = 0u;
			}
		} else {
			/* nobody owns this interrupt yet: keep it from storming */
			gic_mask(intid);
			gic_unhandled_count++;
			gic_last_unhandled = intid;
			consec_espi = 0u;
		}

		__builtin_arm_wsr64("ICC_EOIR1_EL1", iar);
		__builtin_arm_isb(ISB_SY);
		gic_active_iar[cpu] = 0;
	}
}

void
gic_v3_irq_quiesce(void)
{
	int cpu;

	if (gicd_base == 0) {
		return;
	}
	cpu = cpu_number();
	/*
	 * Disable every attached SPI and ESPI using the proper register bank
	 * (GICD_ICENABLER for SPI, GICD_ICENABLERE for ESPI) so none may fire
	 * under the boot loader and ESPI indices never corrupt GICD_ICACTIVER.
	 */
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		uint32_t intid = os_atomic_load(&gic_spi[i].intid, acquire);

		if (intid != 0) {
			if (gic_is_regular_spi(intid)) {
				gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
				gic_write32(gicd_base + GICD_ICPENDR(intid / 32), 1u << (intid % 32));
				gic_write32(gicd_base + GICD_ICACTIVER(intid / 32), 1u << (intid % 32));
			} else if (gic_espi_in_range(intid)) {
				uint32_t idx = intid - GIC_INTID_ESPI_MIN;
				gic_write32(gicd_base + GICD_ICENABLERE(idx / 32), 1u << (idx % 32));
				gic_write32(gicd_base + GICD_ICPENDRE(idx / 32), 1u << (idx % 32));
				gic_write32(gicd_base + GICD_ICACTIVERE(idx / 32), 1u << (idx % 32));
			}
		}
	}
	(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
	if (gic_active_iar[cpu] != 0) {
		__builtin_arm_wsr64("ICC_EOIR1_EL1", gic_active_iar[cpu] & ~GIC_IAR_TAKEN);
		__builtin_arm_isb(ISB_SY);
		gic_active_iar[cpu] = 0;
	}
}

void
gic_v3_irq_cpu_shutdown(void)
{
	vm_offset_t gicr;
	int cpu;

	if (gicd_base == 0) {
		return;
	}
	cpu = cpu_number();
	if (gic_active_iar[cpu] != 0) {
		__builtin_arm_wsr64("ICC_EOIR1_EL1", gic_active_iar[cpu] & ~GIC_IAR_TAKEN);
		__builtin_arm_isb(ISB_SY);
		gic_active_iar[cpu] = 0;
	}
	gicr = gicr_cpu_base[cpu];
	if (gicr != 0) {
		gic_write32(gicr + GICR_ICENABLER0, 0xffffffffu);
		gic_write32(gicr + GICR_ICPENDR0, 0xffffffffu);
		gic_write32(gicr + GICR_ICACTIVER0, 0xffffffffu);
	}
	__builtin_arm_wsr64("ICC_IGRPEN1_EL1", 0);
	__builtin_arm_isb(ISB_SY);
	gic_cpu_up[cpu_number()] = false;
}

static uint64_t gicr_stride;

#define GIC_PRIORITY_SLEEP_TIMER        0x00
#define GIC_PRIORITY_SLEEP_MASK         0x40

void
gic_v3_irq_sleep_enter(void)
{
	vm_offset_t gicr = gicr_cpu_base[cpu_number()];

	if (gicr != 0) {
		*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_SLEEP_TIMER;
	}
	__builtin_arm_dsb(DSB_SY);
	__builtin_arm_wsr64("ICC_PMR_EL1", GIC_PRIORITY_SLEEP_MASK);
	__builtin_arm_isb(ISB_SY);
}

void
gic_v3_irq_sleep_exit(void)
{
	vm_offset_t gicr = gicr_cpu_base[cpu_number()];

	if (gicr != 0) {
		*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	}
	__builtin_arm_dsb(DSB_SY);
	__builtin_arm_wsr64("ICC_PMR_EL1", 0xff);
	__builtin_arm_isb(ISB_SY);
}

static vm_offset_t
gic_find_redistributor(void)
{
	uint64_t mpidr = __builtin_arm_rsr64("MPIDR_EL1");
	uint32_t affinity = (uint32_t)(((mpidr >> 32) & 0xff) << 24 | (mpidr & 0xffffff));

	for (vm_size_t at = 0; gicr_size >= GICR_FRAME_SIZE && at <= gicr_size - GICR_FRAME_SIZE;) {
		uint64_t typer = gic_read64(gicr_base + at + GICR_TYPER);
		vm_size_t step;

		if ((uint32_t)(typer >> 32) == affinity) {
			return gicr_base + at;
		}
		if (typer & GICR_TYPER_LAST) {
			break;
		}
		step = gicr_stride ? gicr_stride : (typer & GICR_TYPER_VLPIS) ? 2 * GICR_FRAME_SIZE : GICR_FRAME_SIZE;
		if (step > gicr_size - at) {
			break;
		}
		at += step;
	}
	panic("gic: no redistributor for MPIDR 0x%llx", mpidr);
}

void
gic_v3_irq_cpu_init(void)
{
	int cpu = cpu_number();
	vm_offset_t gicr;
	uint32_t mine = 1u << GIC_INTID_VTIMER;

	if (gicd_base == 0) {
		DTEntry entry;
		void const *prop;
		unsigned int prop_size;
		uint32_t espi_arg = GIC_ESPI_MODE_ON;

		if (SecureDTLookupEntry(NULL, "/arm-io/gic", &entry) != kSuccess ||
		    SecureDTGetProperty(entry, "reg", &prop, &prop_size) != kSuccess ||
		    prop_size < 4 * sizeof(uint64_t)) {
			panic("gic: no usable /arm-io/gic node in the device tree");
		}
		uint64_t const *reg = prop;
		uint64_t soc_base = pe_arm_get_soc_base_phys(), gicd_phys, gicr_phys, end;

		if (reg[1] < GICD_SIZE_LEAST || __builtin_add_overflow(soc_base, reg[0], &gicd_phys) ||
		    __builtin_add_overflow(gicd_phys, reg[1], &end) || __builtin_add_overflow(soc_base, reg[2], &gicr_phys) ||
		    __builtin_add_overflow(gicr_phys, reg[3], &end)) {
			panic("gic: the device tree's /arm-io/gic reg is unusable: distributor 0x%llx size 0x%llx, "
			    "redistributors 0x%llx size 0x%llx", reg[0], reg[1], reg[2], reg[3]);
		}
		simple_lock_init(&gic_spi_lock, 0);
		gicd_base = ml_io_map(gicd_phys, reg[1]);
		gicr_base = ml_io_map(gicr_phys, reg[3]);
		gicr_size = reg[3];
		if (SecureDTGetProperty(entry, "redistributor-stride", &prop, &prop_size) == kSuccess &&
		    prop_size >= sizeof(uint64_t)) {
			uint64_t stride = *(uint64_t const *)prop;

			if (stride == 0 || (stride % 0x10000 == 0 && stride >= GICR_FRAME_SIZE)) {
				gicr_stride = stride;
			} else {
				kprintf("gic: redistributor-stride 0x%llx is not a multiple of 64 KB of at least 128 KB: not used\n",
				    stride);
			}
		}
		if (gicd_base == 0 || gicr_base == 0) {
			panic("gic: cannot map the distributor/redistributor");
		}
		if (PE_parse_boot_argn("gic_espi", &espi_arg, (int)sizeof(espi_arg))) {
			gic_espi_mode = (espi_arg <= GIC_ESPI_MODE_AUDIT) ? espi_arg : GIC_ESPI_MODE_ON;
		} else {
			gic_espi_mode = GIC_ESPI_MODE_ON;
		}
		{
			uint32_t typer = gic_read32(gicd_base + GICD_TYPER);
			uint32_t lines = typer & 0x1fu;
			uint32_t most = 32u * (lines + 1u) - 1u;

			gic_espi_typer = typer;
			gic_intid_most = most < GIC_INTID_SPURIOUS_MIN - 1u ? most : GIC_INTID_SPURIOUS_MIN - 1u;
			if (typer & GICD_TYPER_ESPI) {
				uint32_t erange = (typer >> GICD_TYPER_ESPI_SHIFT) & GICD_TYPER_ESPI_MASK;
				uint32_t emost = (GIC_INTID_ESPI_MIN - 1u) + 32u * (erange + 1u);
				gic_espi_range = erange;
				gic_espi_most = (emost <= GIC_INTID_ESPI_MAX) ? emost : GIC_INTID_ESPI_MAX;
			} else {
				gic_espi_range = 0u;
				gic_espi_most = 0u;
			}
		}
	} else if (gic_cpu_up[cpu]) {
		return;
	}

	__builtin_arm_wsr64("ICC_SRE_EL1", __builtin_arm_rsr64("ICC_SRE_EL1") | 1);
	__builtin_arm_isb(ISB_SY);

	if (gicr_cpu_base[cpu] == 0) {
		gicr_cpu_base[cpu] = gic_find_redistributor();
	}
	gicr = gicr_cpu_base[cpu];

	uint32_t waker = gic_read32(gicr + GICR_WAKER);
	if (waker & (GICR_WAKER_PROCSLEEP | GICR_WAKER_CHILDASLEEP)) {
		gic_write32(gicr + GICR_WAKER, waker & ~GICR_WAKER_PROCSLEEP);
		for (uint32_t spin = 0; spin < GIC_ESPI_RWP_LOOPS; spin++) {
			if ((gic_read32(gicr + GICR_WAKER) & GICR_WAKER_CHILDASLEEP) == 0u) {
				break;
			}
		}
	}

	if (ml_get_cpu_count() > 1) {
		uint32_t sgis = (1u << GIC_SGI_SIGNAL) | (1u << GIC_SGI_STOP);

		gic_write32(gicr + GICR_ICACTIVER0, sgis);
		gic_write32(gicr + GICR_ICPENDR0, sgis);
		*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_SGI_SIGNAL)) = GIC_PRIORITY_DEFAULT;
		*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_SGI_STOP)) = GIC_PRIORITY_DEFAULT;
		mine |= sgis;
	}

	gic_write32(gicr + GICR_IGROUPR0, gic_read32(gicr + GICR_IGROUPR0) | mine);
	gic_write32(gicr + GICR_IGRPMODR0, gic_read32(gicr + GICR_IGRPMODR0) & ~mine);
	*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	gic_write32(gicr + GICR_ISENABLER0, mine);

	uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
	if ((ctlr & (GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS)) != (GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS)) {
		gic_write32(gicd_base + GICD_CTLR, ctlr | GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS);
		(void)gic_distributor_settle_bounded(GIC_ESPI_RWP_LOOPS);
	}

	__builtin_arm_wsr64("ICC_AP1R0_EL1", 0);
	__builtin_arm_wsr64("ICC_PMR_EL1", 0xff);
	__builtin_arm_wsr64("ICC_BPR1_EL1", 0);
	__builtin_arm_wsr64("ICC_IGRPEN1_EL1", 1);
	__builtin_arm_isb(ISB_SY);
	gic_cpu_up[cpu] = true;

	ml_install_interrupt_handler(NULL, 0, NULL, gic_irq_handler, NULL);
	kprintf("gic: v3, distributor %p, cpu %d's redistributor %p, virtual timer on PPI %d (typer=0x%x espi_mode=%u espi_range=%u espi_most=%u)\n",
	    (void *)gicd_base, cpu, (void *)gicr, GIC_INTID_VTIMER,
	    gic_espi_typer, gic_espi_mode, gic_espi_range, gic_espi_most);
}

#endif /* GENERIC_GIC_V3_IRQ */
