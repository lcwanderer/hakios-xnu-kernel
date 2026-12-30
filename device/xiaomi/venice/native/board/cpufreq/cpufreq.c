/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The clock speed of the processor cores the kernel runs on: the feature "cpufreq-epss", on every Snapdragon since
 * the SDM845, and PDP SCMI performance ("cpufreq-scmi") on SM8950 ("venice", Xiaomi 18 M261DB).
 *
 *   cpufreq=0 & cpufreq_probe=0 (default): complete no-op (0 MMIO, 0 logs)
 *   cpufreq_probe=1: read-only SCMI / EPSS capability and frequency/level discovery
 *   venice v6 dv=1 selects the bounded worker after discovery. Otherwise keep initial levels.
 *   Legacy inactive path: save each initial level, raise each domain to its
 *              sustained level (or max limit if cpufreq_max=1), read back via LEVEL_GET, and
 *              restore saved initial levels in hakios_cpufreq_quiesce(). On EPSS SoCs, raise
 *              every group with a core of ours to its top row.
 *
 * Register layouts: board/cpufreq_hw.h (Linux drivers/cpufreq/qcom-cpufreq-hw.c, both of its variants). A group
 * whose hardware is not in charge of its clock (the block's enable bit clear) is left alone, as Linux leaves it.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#ifndef HAKIOS_MMIO_TEST
#include <kern/sched_prim.h>
#endif
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include "venice_desktop_defaults.h"
#include <sys/board/input.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>  /* xnu-12377: the KMA flags and kmem_alloc moved to the internal header */

#include "kernel.h"
#include "board.h"
#include "cache.h"
#include "cpufreq_hw.h"
#include "kconfig.h"
#include "log.h"
#include "mmio.h"
#include "time.h"
#include "venice_cpufreq_core.h"
#include "hakios_pm_ops.h"
int hakios_cpufreq_set_sleep_mode(uint32_t mode);
uint32_t hakios_cpufreq_get_sleep_mode(void);
static const struct hakios_pm_cpu_ops g_cpu_pm_ops;

extern void hakios_tl(const char *format, ...) __printflike(1, 2);   /* the kernel's log beside the console (input.c) */

/* (the loader's log as well: this runs early, and the kernel's own log of a run keeps only its end) */
#define tell hakios_say

/*
 * Where the block is, which layout it has and which cores each of its groups ("domains") has is the board's
 * data (board/board.h; soc.dtsi, cpufreq { }): on the two phones this was written for, three EPSS groups of
 * 0x1000 at 0x18591000 -- four small cores, three big, one biggest.
 */
#define CPUFREQ_GROUPS          HAKIOS_CPU_GROUPS
static unsigned dv_frame_count;

static const struct cpufreq_hw_layout *layout = &cpufreq_hw_layouts[HAKIOS_CPUFREQ_EPSS];  /* (the board's, at the start) */

/* a group's block mapped, or 0 when the hardware is not in charge of the group's clock (Linux refuses such a group too) */
static vm_offset_t
domain_map(uint32_t domain)
{
	const struct hakios_board *board = hakios_board();
	vm_offset_t base = ml_io_map(cpufreq_hw_domain(board, domain), cpufreq_hw_map_size(board));

	return (rd(base + layout->enable) & 1) ? base : 0;
}

/*
 * the top row of a group's table (it ends by repeating its last row), and its frequency; and, for the log, each row's core
 * count as one digit (CPUFREQ_HW_CORE_COUNT: rows of count 1 are the ones Linux keeps out as turbo), "4441" for four rows
 */
static uint32_t
table_top(vm_offset_t base, uint32_t *top_khz, char counts[CPUFREQ_HW_ROWS + 1])
{
	uint32_t top = 0;

	*top_khz = 0;
	counts[0] = 0;
	for (uint32_t row = 0; row < CPUFREQ_HW_ROWS; row++) {
		uint32_t entry = rd(base + cpufreq_hw_row(layout, row));
		uint32_t khz = cpufreq_hw_khz(entry);

		if (row > 0 && khz <= *top_khz) {
			break;
		}
		top = row;
		*top_khz = khz;
		counts[row] = (char)('0' + CPUFREQ_HW_CORE_COUNT(entry));
		counts[row + 1] = 0;
	}
	return top;
}

/* How fast a simple loop runs, in thousands of iterations per millisecond. */
static uint32_t
loop_speed(void)
{
	volatile uint64_t sink = 0;
	uint64_t start = mach_absolute_time(), nanos;

	for (uint32_t i = 0; i < 2000000; i++) {
		sink += i;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &nanos);
	return nanos ? (uint32_t)(2000000ULL * 1000 / nanos) : 0;
}

/*
 * The group of the core with that number in its MPIDR (the device tree's "reg": the number is the second
 * field), by the board's data; -1 for a core the board's groups do not reach.
 */
static int
domain_of(uint32_t phys_id)
{
	return hakios_board_cpu_group_of((phys_id >> 8) & 0xff);
}

static void
raise_domain(uint32_t domain, uint32_t cores)
{
	uint32_t top = 0, top_khz = 0, was;
	char counts[CPUFREQ_HW_ROWS + 1];
	bool turbo = false;
	vm_offset_t base;

	base = domain_map(domain);
	if (base == 0) {
		tell("cpufreq: group %u (%u of our cores): the hardware is not in charge of its clock: left alone\n", domain, cores);
		return;
	}
	top = table_top(base, &top_khz, counts);
	was = rd(base + layout->perf_state);
	wr(base + layout->perf_state, top);
	sleep_ms(20);
	tell("cpufreq: group %u (%u of our cores): row %u -> %u of the frequency table, %u MHz\n", domain, cores, was, top,
	    top_khz / 1000);
	/* (only looked at: whether the top rows are ones Linux would leave out, which a phone's log is to tell) */
	for (unsigned i = 0; counts[i] != 0; i++) {
		turbo |= counts[i] == '0' + CPUFREQ_HW_TURBO;
	}
	tell("cpufreq: group %u: the rows' core counts %s%s\n", domain, counts, turbo ? " (1: a row Linux leaves out as turbo)" : "");
}

/*
 * The L3 cache's clock, for a look (boot-arg l3=1: raised to its top row; l3_probe=1: its table, the block's words that
 * are not 0, and a load chasing through 2 MB -- past L2, inside L3 -- before and after). Its EPSS block, the device
 * tree's epss_l3_cpu ("qcom,lahaina-epss-l3-cpu", reg 0x18590000 0x4000), sits just before the cores' groups and has
 * their layout: the table at +0x100 (300-1516 MHz here), the row wanted at +0x320 (upstream Linux's sc7280/sm8250
 * epss-l3), which the boot loader leaves at row 0. Raising it changed nothing measured: the chase 7.28 ns against 7.21
 * after, SpringBoard's turn after a tap on an icon 188-193 ms against 190-230 (logs/182753-run.log in hakios-sm7325;
 * a first look, 8.11 against 6.83, did not come again). So it is left where the boot loader put it.
 */
#define L3_EPSS                 0x18590000
#define L3_CHASE_BYTES          (2u << 20)
#define L3_CHASE_STEPS          (1u << 20)

static uint64_t
l3_chase_ns(vm_offset_t buffer)
{
	uint64_t began, t = 0;
	volatile uint64_t *at = (volatile uint64_t *)buffer;

	for (uint32_t i = 0; i < L3_CHASE_STEPS / 8; i++) {
		at = (volatile uint64_t *)(uintptr_t)*at;       /* (warm) */
	}
	began = mach_absolute_time();
	for (uint32_t i = 0; i < L3_CHASE_STEPS; i++) {
		at = (volatile uint64_t *)(uintptr_t)*at;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &t);
	(void)at;
	return t * 100 / L3_CHASE_STEPS;        /* hundredths of a ns a load */
}

static void
l3_raise(void)
{
	const struct cpufreq_hw_layout *l3 = &cpufreq_hw_layouts[HAKIOS_CPUFREQ_EPSS];  /* (EPSS's, on either kind of chip) */
	uint32_t enabled = 0, probe = 0, top = 0, top_khz = 0, was, lines = L3_CHASE_BYTES / 64, seed = 12345;
	vm_offset_t base, buffer = 0;
	char line[600];
	int used = 0;

	PE_parse_boot_argn("l3", &enabled, sizeof(enabled));
	PE_parse_boot_argn("l3_probe", &probe, sizeof(probe));
	if (enabled == 0 && probe == 0) {
		return;
	}
	if (hakios_board()->cpufreq.epss != L3_EPSS + 0x1000) {
		tell("l3: not this SoC's layout (the cores' EPSS at %#x): left alone\n", hakios_board()->cpufreq.epss);
		return;
	}
	base = ml_io_map(L3_EPSS, 0x1000);
	for (uint32_t row = 0; row < CPUFREQ_HW_ROWS; row++) {
		uint32_t khz = cpufreq_hw_khz(*(volatile uint32_t *)(base + cpufreq_hw_row(l3, row)));

		if (row > 0 && khz <= top_khz) {
			break;
		}
		top = row;
		top_khz = khz;
		used += snprintf(line + used, sizeof(line) - (size_t)used, " %u:%u", row, khz / 1000);
	}
	if (probe) {
		tell("l3: frequency table (row:MHz)%s\n", line);
		used = 0;
		for (uint32_t off = 0; off < 0x400 && used < (int)sizeof(line) - 24; off += 4) {
			uint32_t w;

			if (off >= 0x100 && off < 0x300) {
				continue;
			}
			w = *(volatile uint32_t *)(base + off);
			if (w != 0) {
				used += snprintf(line + used, sizeof(line) - (size_t)used, " %x=%x", off, w);
			}
		}
		tell("l3: words not 0:%s\n", line);
		if (kmem_alloc(kernel_map, &buffer, L3_CHASE_BYTES, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_DIAG) == KERN_SUCCESS) {
			/* a random cycle through every 64-byte line: each load waits for the one before */
			static uint32_t perm[L3_CHASE_BYTES / 64];

			for (uint32_t i = 0; i < lines; i++) perm[i] = i;
			for (uint32_t i = lines - 1; i > 0; i--) {
				uint32_t j, t;

				seed = seed * 1103515245u + 12345u;
				j = (seed >> 8) % (i + 1);
				t = perm[i]; perm[i] = perm[j]; perm[j] = t;
			}
			for (uint32_t i = 0; i < lines; i++) {
				*(uint64_t *)(buffer + 64ull * perm[i]) = buffer + 64ull * perm[(i + 1) % lines];
			}
			tell("l3: a load through 2 MB: %llu/100 ns\n", l3_chase_ns(buffer));
		}
	}
	was = *(volatile uint32_t *)(base + l3->perf_state);
	if (enabled != 0) {
		*(volatile uint32_t *)(base + l3->perf_state) = top;
		delay_for_interval(20, NSEC_PER_MSEC);
		tell("l3: row %u -> %u of its frequency table, %u MHz\n", was, top, top_khz / 1000);
	}
	if (buffer != 0) {
		if (enabled != 0) {
			tell("l3: a load through 2 MB now: %llu/100 ns\n", l3_chase_ns(buffer));
		}
		kmem_free(kernel_map, buffer, L3_CHASE_BYTES);
	}
}

/*
 * The system cache (LLCC: between the cores' L3 and the memory, shared with the GPU and the rest; Linux
 * drivers/soc/qcom/llcc-qcom.c with sc7280's table, the device tree's "qcom,sc7280-llcc" at 0x9200000, 0x9280000
 * and the broadcast block at 0x9600000). Nothing here programmed it: whether the processors' slice is in use is
 * whatever the boot loader left. Boot-arg llcc=1: a look (the block's version, its banks, each slice's attributes
 * and state); llcc=2: the processors' slice (1) and the one of the SMMU's table walks (13) programmed as Linux does
 * and activated, the GPU's two (11, 12) programmed only (activating those is the GPU's own business), and a load
 * chasing through 1-6 MB before and after. The slices activated here are taken back on the way to the loader.
 * What it found here (logs/194716-run.log in hakios-sm7325): version 2.0, two banks, no slice programmed or active.
 * With the processors' slice on, the kernel's chase through 3 MB took 20.7 ns a load against 25.8 (1-2 MB and 4-6 MB
 * the same), but nothing else measured moved: SpringBoard's turn after a tap on an icon 180-190 ms against 196-197,
 * the gap before the opening animation 225-233 ms against 192-242. So it is left off, as the L3's clock is.
 */
#define LLCC_BANK0              0x09200000
#define LLCC_BCAST              0x09600000
#define LLCC_SIZE               0x58000
#define LLCC_HW_INFO            0x30000         /* (broadcast) the version: 0xMMmmpp00 */
#define LLCC_STATUS0            0x3000c         /* (a bank) [31:28] the number of banks */
#define LLCC_ACT_CTRL(n)        ((n) * 0x1000)  /* [0] trigger, [2:1] opcode: 1 activate, 2 deactivate */
#define LLCC_ACT_STATUS(n)      (4 + (n) * 0x1000)      /* [0] active, [1] inactive */
#define LLCC_ATTR0(n)           (0x21000 + 8 * (n))     /* [15:0] reserved ways, [31:16] bonus ways */
#define LLCC_ATTR1(n)           (0x21004 + 8 * (n))     /* [1:0] mode, [2] probe target, [3] fixed, [6:4] priority, [31:16] lines a bank */
#define LLCC_DIS_CAP_ALLOC      0x21f00
#define LLCC_PCB_ACT            0x21f04         /* a bit a slice: kept through a power collapse */
#define LLCC_WRSC_EN            0x21f20
#define LLCC_WRSC_CACHEABLE_EN  0x21f2c
#define LLCC_CHASE_MAX          (6u << 20)

static const struct llcc_slice {
	uint8_t id, priority, fixed, retain, activate;
	uint16_t kb;
} llcc_slices[] = {
	{ 1, 1, 0, 1, 1, 768 },         /* CPUSS: the processors */
	{ 11, 1, 1, 1, 0, 256 },        /* GPUHTW: the GPU's SMMU table walks */
	{ 12, 1, 0, 1, 0, 512 },        /* GPU */
	{ 13, 1, 1, 0, 1, 256 },        /* MMUHWT: the system SMMU's table walks */
};
static vm_offset_t llcc_bcast;
static bool llcc_activated;

static void
llcc_chain(vm_offset_t buffer, uint32_t *perm, uint32_t bytes)
{
	uint32_t lines = bytes / 64, seed = 12345;

	for (uint32_t i = 0; i < lines; i++) perm[i] = i;
	for (uint32_t i = lines - 1; i > 0; i--) {
		uint32_t j, t;

		seed = seed * 1103515245u + 12345u;
		j = (seed >> 8) % (i + 1);
		t = perm[i]; perm[i] = perm[j]; perm[j] = t;
	}
	for (uint32_t i = 0; i < lines; i++) {
		*(uint64_t *)(buffer + 64ull * perm[i]) = buffer + 64ull * perm[(i + 1) % lines];
	}
}

static void
llcc_chase_all(vm_offset_t buffer, uint32_t *perm, const char *when)
{
	static const uint32_t sizes[] = { 1u << 20, 2u << 20, 3u << 20, 4u << 20, 6u << 20 };
	char line[200];
	int used = 0;

	for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		llcc_chain(buffer, perm, sizes[i]);
		used += snprintf(line + used, sizeof(line) - (size_t)used, " %u KB %llu/100 ns,", sizes[i] >> 10,
		    l3_chase_ns(buffer));
	}
	tell("llcc: a load chasing through%s %s\n", line, when);
}

static bool
llcc_act(uint32_t id, bool activate)
{
	volatile uint32_t *ctrl = (volatile uint32_t *)(llcc_bcast + LLCC_ACT_CTRL(id));
	volatile uint32_t *status = (volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(id));
	uint32_t opcode = activate ? 1u << 1 : 2u << 1, waiting_for = activate ? 2u : 1u;

	*ctrl = opcode | 1;             /* the trigger up, then down (Linux: llcc_update_act_ctrl()) */
	*ctrl = opcode;
	for (int i = 0; i < 2000; i++) {        /* (reads only, no delay: this runs with interrupts off as well) */
		if ((*status & waiting_for) == 0) {
			return true;
		}
	}
	return false;
}

static void
llcc_setup(void)
{
	uint32_t mode = 0, llcc_ver, banks;
	vm_offset_t bank0, buffer = 0;
	uint32_t *perm = NULL;

	PE_parse_boot_argn("llcc", &mode, sizeof(mode));
	if (mode == 0) {
		return;
	}
	/* (an SM8250's OSM is where an SM7325's EPSS is, and its slices are not these) */
	if (hakios_board()->cpufreq.epss != L3_EPSS + 0x1000 || hakios_board()->cpufreq.block != HAKIOS_CPUFREQ_EPSS) {
		tell("llcc: not this SoC (the cores' %s at %#x): left alone\n", layout->name, hakios_board()->cpufreq.epss);
		return;
	}
	llcc_bcast = ml_io_map(LLCC_BCAST, LLCC_SIZE);
	bank0 = ml_io_map(LLCC_BANK0, LLCC_SIZE);
	llcc_ver = *(volatile uint32_t *)(llcc_bcast + LLCC_HW_INFO);
	banks = *(volatile uint32_t *)(bank0 + LLCC_STATUS0) >> 28;
	tell("llcc: version %#x, %u banks; kept through power collapse %#x, writes' slices %#x/%#x, no capacity %#x\n",
	    llcc_ver, banks, *(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT), *(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_EN),
	    *(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_CACHEABLE_EN), *(volatile uint32_t *)(llcc_bcast + LLCC_DIS_CAP_ALLOC));
	for (uint32_t id = 0; id < 32; id++) {
		uint32_t a0 = *(volatile uint32_t *)(llcc_bcast + LLCC_ATTR0(id)), a1 = *(volatile uint32_t *)(llcc_bcast + LLCC_ATTR1(id));
		uint32_t st = *(volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(id));

		if (a0 != 0 || a1 != 0 || (st & 1) != 0) {
			tell("llcc: slice %2u: %s, ways %#x+%#x, priority %u%s, %u KB\n", id, st & 1 ? "ACTIVE" : st & 2 ? "inactive" : "state 0",
			    a0 & 0xffff, a0 >> 16, (a1 >> 4) & 7, a1 & 8 ? " fixed" : "", (a1 >> 16) * 64 * (banks ? banks : 1) / 1024);
		}
	}
	if (mode != 2) {
		return;
	}
	if (llcc_ver >= 0x04010000 || banks == 0 || banks > 4) {
		tell("llcc: not the block this was written for: left alone\n");
		return;
	}
	if (kmem_alloc(kernel_map, &buffer, LLCC_CHASE_MAX, KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_DIAG) != KERN_SUCCESS ||
	    kmem_alloc(kernel_map, (vm_offset_t *)&perm, LLCC_CHASE_MAX / 64 * sizeof(uint32_t), KMA_KOBJECT | KMA_DATA,
	    VM_KERN_MEMORY_DIAG) != KERN_SUCCESS) {
		if (buffer != 0) {
			kmem_free(kernel_map, buffer, LLCC_CHASE_MAX);
		}
		buffer = 0;
	}
	if (buffer != 0) {
		llcc_chase_all(buffer, perm, "before");
	}
	for (unsigned i = 0; i < sizeof(llcc_slices) / sizeof(llcc_slices[0]); i++) {
		const struct llcc_slice *s = &llcc_slices[i];
		uint32_t lines = s->kb * 1024u / banks / 64, bit = 1u << s->id;

		*(volatile uint32_t *)(llcc_bcast + LLCC_ATTR1(s->id)) = (uint32_t)s->fixed << 3 | (uint32_t)s->priority << 4 | lines << 16;
		*(volatile uint32_t *)(llcc_bcast + LLCC_ATTR0(s->id)) = 0x3fu << 16;
		*(volatile uint32_t *)(llcc_bcast + LLCC_DIS_CAP_ALLOC) &= ~bit;
		*(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT) = (*(volatile uint32_t *)(llcc_bcast + LLCC_PCB_ACT) & ~bit) |
		    (s->retain ? bit : 0);
		if (llcc_ver >= 0x02000000) {
			*(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_EN) &= ~bit;
		}
		if (llcc_ver >= 0x02010000) {
			*(volatile uint32_t *)(llcc_bcast + LLCC_WRSC_CACHEABLE_EN) &= ~bit;
		}
		if (s->activate) {
			bool done = llcc_act(s->id, true);

			llcc_activated = llcc_activated || done;
			tell("llcc: slice %u (%u KB) activated: %s, state %#x\n", s->id, s->kb, done ? "yes" : "NO",
			    *(volatile uint32_t *)(llcc_bcast + LLCC_ACT_STATUS(s->id)));
		}
	}
	if (buffer != 0) {
		llcc_chase_all(buffer, perm, "after");
		kmem_free(kernel_map, buffer, LLCC_CHASE_MAX);
		kmem_free(kernel_map, (vm_offset_t)perm, LLCC_CHASE_MAX / 64 * sizeof(uint32_t));
	}
}

/* On the way back to the loader (interrupts off): the slices activated above, deactivated. */
static void
llcc_quiesce(void)
{
	if (!llcc_activated) {
		return;
	}
	llcc_activated = false;
	for (unsigned i = 0; i < sizeof(llcc_slices) / sizeof(llcc_slices[0]); i++) {
		if (llcc_slices[i].activate) {
			(void)llcc_act(llcc_slices[i].id, false);
		}
	}
	tell("llcc: the slices activated at boot deactivated for the loader\n");
}

/*
 * The small cores parked while the big ones have room (boot-arg park_small=0: not). The scheduler of this kernel
 * (Clutch, on a configuration without SMT) treats every core alike, so the window server's and SpringBoard's threads
 * landed on the Cortex-A55s as often as anywhere, some two and a half times slower than on a Cortex-A78 -- the 16.5
 * kernel made each small core the SMT sibling of a big one, which Clutch refuses ("The clutch scheduler does not
 * support CONFIG_SCHED_SMT"). Measured on the phone (rc.jobs.fps, the 0.7 s after each gesture): with the three small
 * cores, 47.8 frames a second on the home screen's pages and 19 gaps of 50 ms or more; with cpus=4, the big ones alone,
 * 51.5 and 6 (logs/110921-run.log, logs/112454-run.log). The small cores are not taken away, though: they are left out
 * of the scheduler's recommended cores (as Apple's performance controller does with cores it wants idle) while the big
 * ones have time to spare, and recommended again as soon as every big core was busy for most of PARK_MS -- a build or
 * a burst of compiles gets all seven, a gesture the four. The scheduler's own failsafe gives every core back to a
 * real-time thread that would otherwise wait.
 */
#define PARK_MS                 8               /* how often the big cores' load is looked at */
#define PARK_BUSY               85              /* % busy of the least busy big core: every big core is taken */
#define PARK_CALM               60              /* % busy of the least busy big core under which the small ones go again */
#define PARK_CALM_TIMES         8               /* ... that many looks in a row (64 ms) */
extern void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores);
extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);    /* osfmk/arm64/machine_routines.c (patches/0002) */

static struct {
	uint32_t looks, unparked, parks;        /* since the last line in the log */
} park_stat;
static bool park_wanted;

/*
 * The speed of each group of cores by its load (boot-arg cpu_gov=0: every group at its top row all along, as
 * before). With cpufreq=1 every group was raised to its top row and kept there: idle cores too stood at the top
 * row's voltage, and the SoC ran at 81-86 C on rc.jobs.fps (its thermal lines, logs/140658-run.log), where its
 * own limits hardware held the big cores to 2131 of 2400 MHz and the prime to 2208. Now, at every look (PARK_MS),
 * each group the kernel has all of is set to the lowest row of its table that covers what its busiest core did
 * at the speed it had, with GOV_HEADROOM_PCT to spare: up at once, to the top at once from GOV_UP_BUSY, and down
 * only after GOV_DOWN_LOOKS looks wanted it, to the most any of them wanted. A group with a core the kernel has
 * not got -- the small one, whose core 0 is the loader's, serving the flash while the kernel runs -- stays at
 * its top row. Not with thermal=2, which holds the rows back itself. At the run's end every group is put back
 * at its top row (hakios_ddr_quiesce, on every way back).
 */
#define GOV_HEADROOM_PCT        125
#define GOV_UP_BUSY             90
#define GOV_DOWN_LOOKS          4
#define GOV_ROWS                40
/*
 * And while the interface moves -- a finger on the screen, or a frame shown (hakios_cpufreq_hint(): the touch driver's
 * samples, the display's swaps) in the last GOV_HINT_MS -- no governed group below GOV_HINT_PCT of its top speed. By
 * load alone a frame's work came in bursts of a few milliseconds every 8.3, half the look busy or less, and the governor
 * held the big cores at 691-806 MHz between gestures and well into each: on the home screen's pages a frame in six
 * came 26 ms or more after the one before, the cores' rows at the bottom in the thermal lines of those seconds
 * (tour warm2, 25.11). Up at the next look (PARK_MS) after the hint, down as before once the hints stop.
 */
#define GOV_HINT_MS             200
/*
 * The top speed itself: the Control Center opened and closed for 120 s, the floor changed every 10 s in the same boot
 * (sysctl, tour govab, 27.11): at 100 % 62.1 frames a second and 11 seconds of 41 under 55; at 80 % 59.9 and 19 of 52 --
 * SpringBoard's main thread works the whole of each frame of the opening (19-20 ms of every 20) and goes as fast as its
 * core. The panel's thermal limits (LMh) still have the last word on a hot phone.
 */
#define GOV_HINT_PCT            100
/* (boot-arg gov_hint_pct=N and sysctl kern.hakios.gov_hint_pct: another floor while the interface moves, 0 to 100 -- for
 * an A/B in one boot, the governor taking a change at its next look) */
static uint32_t gov_hint_pct = GOV_HINT_PCT;
SYSCTL_DECL(_kern_hakios);
SYSCTL_UINT(_kern_hakios, OID_AUTO, gov_hint_pct, CTLFLAG_RW | CTLFLAG_LOCKED, &gov_hint_pct, 0,
    "the governed groups' floor while the interface moves, in % of their top speed");
static uint64_t gov_hint_at;            /* mach_absolute_time() of the last hint */
static uint64_t gov_hint_span;          /* GOV_HINT_MS in absolute time */
static uint32_t gov_hinted;             /* looks under a hint since the last line in the log */
static struct gov_group {
	vm_offset_t base;               /* 0: not governed */
	uint32_t rows, khz[GOV_ROWS], top, row, down_looks, down_most;
	uint32_t cores;                 /* the kernel's cores in it, by cpu number */
	uint32_t hint_row;              /* the lowest row while the interface moves (gov_hint_pct) */
	uint32_t hint_pct;              /* ...for that floor */
	uint64_t looks_at[GOV_ROWS];    /* (for the log: how many looks at each row) */
} gov[CPUFREQ_GROUPS];
static bool gov_on;

/* the lowest row of G at gov_hint_pct of its top speed or more */
static void
gov_hint_row(struct gov_group *g)
{
	const uint32_t pct = MIN(gov_hint_pct, 100u);

	for (g->hint_row = 0; g->hint_row < g->top && g->khz[g->hint_row] < g->khz[g->top] / 100 * pct; g->hint_row++) {
	}
	g->hint_pct = pct;
}

static void
gov_set(struct gov_group *g, uint32_t row)
{
	if (row != g->row) {
		wr(g->base + layout->perf_state, row);
		g->row = row;
	}
}

/* the groups the kernel has every core of: their tables, and the governor on (cpufreq=1 has raised them) */
static void
gov_start(void)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	const struct hakios_board *board = hakios_board();
	uint32_t on = 1, thermal = 1, had[CPUFREQ_GROUPS] = { 0 };

	PE_parse_boot_argn("cpu_gov", &on, sizeof(on));
	if (venice_desktop_enabled()) {
		thermal = venice_desktop_u32("thermal", 1u);
	} else {
		PE_parse_boot_argn("thermal", &thermal, sizeof(thermal));
	}
	if (!on || thermal >= 2) {
		printf("cpufreq: every group at its top row (%s)\n", !on ? "cpu_gov=0" : "thermal=2 holds them back itself");
		return;
	}
	for (unsigned int i = 0; i < topology->num_cpus && i < 32; i++) {
		int d = domain_of(topology->cpus[i].phys_id);

		if (d >= 0) {
			gov[d].cores |= 1u << i;
			had[d]++;
		}
	}
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		struct gov_group *g = &gov[d];
		uint32_t top_khz = 0;

		if (had[d] == 0 || had[d] != board->cpufreq.domain_cores[d]) {
			continue;               /* (none of ours, or a core of the loader's in it) */
		}
		g->base = domain_map(d);
		if (g->base == 0) {
			continue;               /* (not the hardware's: raise_domain() has said so) */
		}
		for (uint32_t row = 0; row < GOV_ROWS && row < CPUFREQ_HW_ROWS; row++) {
			uint32_t khz = cpufreq_hw_khz(rd(g->base + cpufreq_hw_row(layout, row)));

			if (row > 0 && khz <= top_khz) {
				break;
			}
			g->khz[row] = top_khz = khz;
			g->rows = row + 1;
		}
		g->top = g->rows - 1;
		PE_parse_boot_argn("gov_hint_pct", &gov_hint_pct, sizeof(gov_hint_pct));
		gov_hint_row(g);
		/* (an index into khz[] and looks_at[]: never past the table, whatever the register reads; Linux bounds it too) */
		g->row = MIN(rd(g->base + layout->perf_state), g->top);
		gov_on = true;
		(void)hakios_pm_register_cpu_ops(&g_cpu_pm_ops);
		printf("cpufreq: group %u (cores %#x) by its load: %u rows, %u to %u MHz; %u MHz at least while the interface moves\n", d,
		    g->cores, g->rows, g->khz[0] / 1000, g->khz[g->top] / 1000, g->khz[g->hint_row] / 1000);
	}
}

void hakios_cpufreq_hint(void);
void hakios_cpufreq_quiesce(void);

/* The interface moves: a touch sample, a frame shown (see GOV_HINT_MS). Any context but an interrupt's; cheap. */
void
hakios_cpufreq_hint(void)
{
	os_atomic_store(&gov_hint_at, mach_absolute_time(), relaxed);
	__atomic_fetch_add(&dv_frame_count,1u,__ATOMIC_RELAXED);
}

/* a look: BUSY the share of the last look each core was busy, in percent */
static void
gov_look(const uint32_t *busy)
{
	const uint64_t hint = os_atomic_load(&gov_hint_at, relaxed);
	const uint32_t smode = hakios_cpufreq_get_sleep_mode();
	const bool moving = (smode == (uint32_t)HAKIOS_PM_CPU_ACTIVE) &&
	    hint != 0 && mach_absolute_time() - hint < gov_hint_span;

	gov_hinted += moving;
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		struct gov_group *g = &gov[d];
		uint32_t most = 0, want, need;

		if (g->base == 0) {
			continue;
		}
		if (smode == (uint32_t)HAKIOS_PM_CPU_DEEP_IDLE) {
			gov_set(g, 0u);
			g->down_looks = 0;
			g->down_most = 0;
			g->looks_at[g->row]++;
			continue;
		}
		if (smode == (uint32_t)HAKIOS_PM_CPU_AUDIO_SAFE) {
			uint32_t safe_row = MIN(g->top, g->rows / 4u);
			gov_set(g, safe_row);
			g->down_looks = 0;
			g->down_most = 0;
			g->looks_at[g->row]++;
			continue;
		}
		for (unsigned int i = 0; i < 32; i++) {
			if ((g->cores >> i) & 1) {
				most = MAX(most, busy[i]);
			}
		}
		/* what the busiest core did, at the speed it had, with room to spare */
		need = (uint32_t)((uint64_t)g->khz[g->row] * most * GOV_HEADROOM_PCT / 10000);
		for (want = 0; want < g->top && g->khz[want] < need; want++) {
		}
		if (most >= GOV_UP_BUSY) {
			want = g->top;
		}
		if (g->hint_pct != MIN(gov_hint_pct, 100u)) {
			gov_hint_row(g);
		}
		if (moving && want < g->hint_row) {
			want = g->hint_row;
		}
		if (want >= g->row) {
			gov_set(g, want);
			g->down_looks = 0;
			g->down_most = 0;
		} else {
			g->down_most = MAX(g->down_most, want);
			if (++g->down_looks >= GOV_DOWN_LOOKS) {
				gov_set(g, g->down_most);
				g->down_looks = 0;
				g->down_most = 0;
			}
		}
		g->looks_at[g->row]++;
	}
}

/* (every way back to the loader, interrupts off: each governed group at its top row again) */
static void
gov_quiesce(void)
{
	for (uint32_t d = 0; d < CPUFREQ_GROUPS; d++) {
		if (gov[d].base != 0) {
			wr(gov[d].base + layout->perf_state, gov[d].top);
		}
	}
	gov_on = false;
	(void)hakios_pm_register_cpu_ops(NULL);
}

static void
park_thread(void *arg __unused, wait_result_t wr __unused)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint64_t idle_before[MAX_CPUS] = { 0 }, then = mach_absolute_time(), said = then, ten;
	uint32_t big = 0, all = 0, calm = 0;
	bool parked;

	for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS && i < 32; i++) {
		all |= 1u << i;
		if (topology->cpus[i].l2_access_penalty == 0) {
			big |= 1u << i;
		}
	}
	const bool parking = park_wanted && big != all && big != 0;

	if (!parking && !gov_on) {
		return;
	}
	nanoseconds_to_absolutetime(10 * NSEC_PER_SEC, &ten);
	nanoseconds_to_absolutetime(GOV_HINT_MS * NSEC_PER_MSEC, &gov_hint_span);
	parked = parking;
	if (parking) {
		sched_perfcontrol_update_recommended_cores(big);
		park_stat.parks++;
		printf("cpufreq: small cores %#x parked while the big ones (%#x) have room (park_small=0: not)\n", all & ~big, big);
	}
	for (;;) {
		uint64_t now, least = 100;
		uint32_t busy_of[32] = { 0 };

		delay_for_interval(PARK_MS, NSEC_PER_MSEC);
		now = mach_absolute_time();
		for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS && i < 32; i++) {
			uint64_t idle = 0, busy;

			if (!ml_cpu_idle_time((int)i, &idle)) {
				continue;
			}
			busy = (now - then) > (idle - idle_before[i]) ? (now - then) - (idle - idle_before[i]) : 0;
			idle_before[i] = idle;
			busy_of[i] = (uint32_t)MIN(100, 100 * busy / (now - then));
			if ((big >> i) & 1) {
				least = MIN(least, 100 * busy / (now - then));
			}
		}
		then = now;
		park_stat.looks++;
		if (gov_on) {
			gov_look(busy_of);
		}
		if (!parking) {
			/* (no parking: the governor alone) */
		} else if (parked && least >= PARK_BUSY) {
			sched_perfcontrol_update_recommended_cores(all);
			parked = false;
			calm = 0;
			park_stat.unparked++;
		} else if (!parked) {
			calm = least < PARK_CALM ? calm + 1 : 0;
			if (calm >= PARK_CALM_TIMES) {
				sched_perfcontrol_update_recommended_cores(big);
				parked = true;
				park_stat.parks++;
			}
		}
		if (now - said >= ten) {
			char rows[96] = "";
			size_t at = 0;

			/* (and how many looks each governed group spent at each row, its top last: "g1 0:12 7:30 ...") */
			for (uint32_t d = 0; gov_on && d < CPUFREQ_GROUPS && at < sizeof(rows) - 16; d++) {
				if (gov[d].base == 0) {
					continue;
				}
				at += (size_t)snprintf(rows + at, sizeof(rows) - at, " g%u", d);
				for (uint32_t r = 0; r < gov[d].rows && at < sizeof(rows) - 12; r++) {
					if (gov[d].looks_at[r] != 0) {
						at += (size_t)snprintf(rows + at, sizeof(rows) - at, " %u:%llu", r, gov[d].looks_at[r]);
					}
				}
				memset(gov[d].looks_at, 0, sizeof(gov[d].looks_at));
			}
			/* (and how often programs read the timer themselves: each one a trap to the EL0 vector's 24 MHz answer, locore.s) */
			extern uint64_t hakios_tb_emulated;
			static uint64_t tb_said;
			uint64_t tb_now = hakios_tb_emulated, tb_ns;

			absolutetime_to_nanoseconds(now - said, &tb_ns);
			hakios_tl("tl: k %u looks (%u while the interface moved), %u times the small cores taken, %u times parked again, %s now;%s; "
			    "timer reads trapped: %llu/s\n",
			    park_stat.looks, gov_hinted, park_stat.unparked, park_stat.parks, !parking ? "never parked" : parked ? "parked" : "taken",
			    rows, tb_ns >= 1000000 ? (tb_now - tb_said) * 1000ull / (tb_ns / 1000000ull) : 0ull);
			tb_said = tb_now;
			gov_hinted = 0;
			memset(&park_stat, 0, sizeof(park_stat));
			said = now;
		}
	}
}

static void
park_start(void)
{
	uint32_t on = 1;
	thread_t thread;

	PE_parse_boot_argn("park_small", &on, sizeof(on));
	park_wanted = on != 0;
	if ((park_wanted || gov_on) && kernel_thread_start(park_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/* ---- SM8950 / PDP SCMI performance path (board->scmi_perf) -------------------------------------- */

#define SCMI_SHMEM_SIZE         0x80UL
#define SCMI_MAILBOX_SIZE       0x1000UL
#define SCMI_WORDS              ((SCMI_SHMEM_SIZE - 0x1c) / 4)
#define SCMI_PERF               0x13u
#define SCMI_VERSION            0x0u
#define SCMI_ATTRIBUTES         0x1u
#define SCMI_PERF_DOMAIN_ATTR   0x3u
#define SCMI_PERF_DESCRIBE_LVLS 0x4u
#define SCMI_PERF_LIMITS_SET    0x5u
#define SCMI_PERF_LIMITS_GET    0x6u
#define SCMI_PERF_LEVEL_SET     0x7u
#define SCMI_PERF_LEVEL_GET     0x8u
#define SCMI_PERF_DESCRIBE_FC   0xbu
#define SCMI_DESC_MAX_OPPS      64u
#define SCMI_DESC_MAX_CHUNKS    64u
#define SCMI_SETTLE_TRIES       5u
#define SCMI_SETTLE_MS          1u

static vm_offset_t scmi_shmem, scmi_mailbox;
static uint32_t scmi_token, scmi_doorbell;
static unsigned scmi_domains;
static bool scmi_active;
static bool scmi_can_set[CPUFREQ_GROUPS];
static bool scmi_can_set_lim[CPUFREQ_GROUPS];
static bool scmi_has_sust[CPUFREQ_GROUPS];
static bool scmi_lim_changed[CPUFREQ_GROUPS];
static bool scmi_fc_used[CPUFREQ_GROUPS];
static uint32_t scmi_found[CPUFREQ_GROUPS], scmi_now[CPUFREQ_GROUPS], scmi_target[CPUFREQ_GROUPS];
static uint32_t scmi_min[CPUFREQ_GROUPS], scmi_max[CPUFREQ_GROUPS];
static uint32_t scmi_lim_orig0[CPUFREQ_GROUPS], scmi_lim_orig1[CPUFREQ_GROUPS];
static uint32_t scmi_sust[CPUFREQ_GROUPS], scmi_sust_khz[CPUFREQ_GROUPS];
static vm_offset_t scmi_fc_set_va[CPUFREQ_GROUPS], scmi_fc_get_va[CPUFREQ_GROUPS], scmi_fc_db_va[CPUFREQ_GROUPS];
static uint32_t scmi_fc_db_set[CPUFREQ_GROUPS], scmi_fc_db_pres[CPUFREQ_GROUPS];
static uint32_t scmi_fc_mode, scmi_lim_mode, scmi_reboost_ms;
static uint32_t scmi_in_flight, scmi_stopping;
#include "dvfs.h"

static void
scmi_lock_take(void)
{
	while (__atomic_exchange_n(&scmi_in_flight, 1u, __ATOMIC_ACQUIRE) != 0u) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
}

static void
scmi_lock_give(void)
{
	__atomic_store_n(&scmi_in_flight, 0u, __ATOMIC_RELEASE);
}

static void
scmi_ring_doorbell(void)
{
	hakios_barrier();
	wr(scmi_mailbox + scmi_doorbell, 1u);
	hakios_barrier();
}

static int
scmi_xfer(uint32_t message, const uint32_t *in, unsigned nin, uint32_t *out, unsigned nout, unsigned *nanswer)
{
	uint32_t header, length;
	unsigned i, words;

	for (i = 0; i < 1000 && !(rd(scmi_shmem + 0x4) & 1u); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	if (nin > SCMI_WORDS || !(rd(scmi_shmem + 0x4) & 1u)) {
		return -100;
	}
	header = ((++scmi_token & 0x3ffu) << 18) | (SCMI_PERF << 10) | (message & 0xffu);
	wr(scmi_shmem + 0x10, 0u);
	wr(scmi_shmem + 0x14, 4u + 4u * nin);
	wr(scmi_shmem + 0x18, header);
	for (i = 0; i < nin; i++) {
		wr(scmi_shmem + 0x1c + 4u * i, in[i]);
	}
	hakios_barrier();
	wr(scmi_shmem + 0x4, 0u);
	scmi_ring_doorbell();
	for (i = 0; i < 5000 && !(rd(scmi_shmem + 0x4) & 1u); i++) {
		delay_for_interval(10, NSEC_PER_USEC);
	}
	if (!(rd(scmi_shmem + 0x4) & 1u)) {
		return -101;
	}
	if (rd(scmi_shmem + 0x4) & 2u) {
		return -102;
	}
	if (rd(scmi_shmem + 0x18) != header) {
		return -103;
	}
	length = rd(scmi_shmem + 0x14);
	if (length < 8 || length > SCMI_SHMEM_SIZE - 0x18 || (length & 3u)) {
		return -104;
	}
	words = (length - 8) / 4;
	for (i = 0; i < nout && i < words; i++) {
		out[i] = rd(scmi_shmem + 0x20 + 4u * i);
	}
	if (nanswer != NULL) {
		*nanswer = words;
	}
	return (int)rd(scmi_shmem + 0x1c);
}

static vm_offset_t
scmi_map_pa(uint64_t addr, uint32_t size)
{
	uint64_t page, off;
	vm_size_t map_sz;
	vm_offset_t va;

	if (!venice_scmi_fc_valid(addr, size)) {
		return 0;
	}
	const struct hakios_board *board = hakios_board();
	if (scmi_mailbox != 0 && board != NULL &&
	    addr >= (uint64_t)board->scmi_perf.mailbox &&
	    (uint64_t)size <= SCMI_MAILBOX_SIZE &&
	    addr - (uint64_t)board->scmi_perf.mailbox <= SCMI_MAILBOX_SIZE - (uint64_t)size) {
		return scmi_mailbox + (vm_offset_t)(addr - (uint64_t)board->scmi_perf.mailbox);
	}
	page = addr & ~UINT64_C(0xfff);
	off = addr & UINT64_C(0xfff);
	map_sz = (off + size > 0x1000ULL) ? 0x2000UL : 0x1000UL;
	va = ml_io_map((vm_offset_t)page, map_sz);
	return va != 0 ? va + (vm_offset_t)off : 0;
}

static void
scmi_describe_domain(uint32_t domain, bool indexed, bool dump, uint32_t *opps_out, uint32_t *min_lvl_out,
    uint32_t *max_lvl_out, uint32_t *min_khz_out, uint32_t *max_khz_out)
{
	uint32_t buf[SCMI_WORDS], idx = 0, opps = 0;
	uint32_t min_lvl = 0, max_lvl = 0, min_khz = 0, max_khz = 0;
	uint32_t last_words = 0, last_stride = 0, last_rem = 0, line_cnt = 0, line_start = 0;
	int last_rc = 0;
	char line[320];
	size_t used = 0;

	line[0] = '\0';
	for (unsigned chunk = 0; chunk < SCMI_DESC_MAX_CHUNKS && opps < SCMI_DESC_MAX_OPPS; chunk++) {
		uint32_t in[2] = { domain, idx };
		unsigned words = 0;
		int rc;

		rc = scmi_xfer(SCMI_PERF_DESCRIBE_LVLS, in, 2, buf, SCMI_WORDS, &words);
		last_rc = rc;
		last_words = words;
		if (rc != 0 || words < 1) {
			break;
		}
		uint32_t num_ret = buf[0] & 0xfffu;
		uint32_t num_rem = (buf[0] >> 16) & 0xffffu;
		uint32_t stride = num_ret ? (words - 1u) / num_ret : 0u;

		last_stride = stride;
		last_rem = num_rem;
		if (num_ret == 0 || stride < 3u || num_ret > (words - 1u) / stride) {
			break;
		}
		for (uint32_t k = 0; k < num_ret && opps < SCMI_DESC_MAX_OPPS; k++) {
			uint32_t base = 1u + k * stride;
			uint32_t lvl = buf[base];
			uint32_t khz = stride >= 4u ? buf[base + 3] : (indexed ? 0u : lvl);
			dv_opp(domain,opps,lvl,stride==5u ? buf[base+4] : UINT32_MAX,khz,indexed && stride==5u && words==1u+5u*num_ret);

			if (opps == 0) {
				min_lvl = max_lvl = lvl;
				min_khz = max_khz = khz;
			} else {
				if (lvl < min_lvl) min_lvl = lvl;
				if (lvl > max_lvl) max_lvl = lvl;
				if (khz != 0 && (min_khz == 0 || khz < min_khz)) min_khz = khz;
				if (khz > max_khz) max_khz = khz;
			}
			if (dump) {
				if (line_cnt == 0) {
					line_start = opps;
					used = 0;
				}
				if (stride >= 5u && used < sizeof(line) - 40) {
					used += (size_t)snprintf(line + used, sizeof(line) - used, " %u@%u:%u",
					    lvl, buf[base + 4], khz);
				} else if (used < sizeof(line) - 32) {
					used += (size_t)snprintf(line + used, sizeof(line) - used, " %u:%u", lvl, khz);
				}
				line_cnt++;
				if (line_cnt >= 6u) {
					tell("cpufreq-scmi: d%u opps[%u..%u]:%s\n", domain, line_start, opps, line);
					line_cnt = 0;
				}
			}
			opps++;
		}
		idx += num_ret;
		if (num_rem == 0) {
			break;
		}
	}
	if (dump && line_cnt > 0) {
		tell("cpufreq-scmi: d%u opps[%u..%u]:%s\n", domain, line_start, opps - 1u, line);
	}
	if (dump || last_rc != 0 || last_rem != 0) {
		tell("cpufreq-scmi: d%u desc rc=%d words=%u stride=%u opps=%u rem=%u\n",
		    domain, last_rc, last_words, last_stride, opps, last_rem);
	}
	*opps_out = opps;
	*min_lvl_out = min_lvl;
	*max_lvl_out = max_lvl;
	*min_khz_out = min_khz;
	*max_khz_out = max_khz;
	if(domain<3 && opps==dv_size[domain] && last_rc==0 && last_rem==0)dv.seen|=1u<<domain;
}

static void
scmi_probe_fastchannel(uint32_t d, bool map_fc)
{
	static const uint32_t msgs[2] = { SCMI_PERF_LEVEL_SET, SCMI_PERF_LEVEL_GET };

	for (unsigned m = 0; m < 2; m++) {
		uint32_t in[2] = { d, msgs[m] }, out[11] = { 0 };
		unsigned words = 0;
		uint64_t addr, db_addr = 0;
		uint32_t sz = 0, fc_attr = 0, rate = 0;
		int rc;

		rc = scmi_xfer(SCMI_PERF_DESCRIBE_FC, in, 2, out, 11, &words);
		if (rc == 0 && words >= 5) {
			fc_attr = out[0];
			rate = out[1];
			addr = ((uint64_t)out[3] << 32) | out[2];
			sz = out[4];
			if (words >= 11) {
				db_addr = ((uint64_t)out[6] << 32) | out[5];
			}
		} else {
			addr = 0;
		}
		tell("cpufreq-scmi: d%u fc msg=%#x rc=%d words=%u attr=%#x rate=%u addr=%#llx sz=%u db=%#llx set=%#x pres=%#x\n",
		    d, msgs[m], rc, words, fc_attr, rate,
		    (unsigned long long)addr, sz, (unsigned long long)db_addr,
		    words >= 8 ? out[7] : 0u, words >= 10 ? out[9] : 0u);
		if (!map_fc || rc != 0 || words < 5 || sz != 4u || !venice_scmi_fc_valid(addr, sz)) {
			continue;
		}
		if (msgs[m] == SCMI_PERF_LEVEL_SET) {
			if ((fc_attr & 1u) != 0u) {
				uint32_t db_width = (fc_attr >> 1) & 3u;
				if (words < 11u || db_width != 2u || !venice_scmi_fc_valid(db_addr, 4u) ||
				    out[8] != 0u || out[10] != 0u || out[7] == 0u) {
					tell("cpufreq-scmi: d%u fc db unsupported (attr=%#x words=%u db=%#llx set=%#x/%#x pres=%#x/%#x)\n",
					    d, fc_attr, words, (unsigned long long)db_addr,
					    words >= 8 ? out[7] : 0u, words >= 9 ? out[8] : 0u,
					    words >= 10 ? out[9] : 0u, words >= 11 ? out[10] : 0u);
					continue;
				}
				scmi_fc_db_va[d] = scmi_map_pa(db_addr, 4u);
				if (scmi_fc_db_va[d] == 0) {
					continue;
				}
				scmi_fc_db_set[d] = out[7];
				scmi_fc_db_pres[d] = out[9];
			}
			scmi_fc_set_va[d] = scmi_map_pa(addr, sz);
			if (scmi_fc_set_va[d] == 0) {
				scmi_fc_db_va[d] = 0;
				scmi_fc_db_set[d] = 0;
				scmi_fc_db_pres[d] = 0;
			}
		} else {
			scmi_fc_get_va[d] = scmi_map_pa(addr, sz);
		}
	}
}

static bool
scmi_fc_write_level(uint32_t d, uint32_t level)
{
	if (scmi_fc_set_va[d] == 0) {
		return false;
	}
	wr(scmi_fc_set_va[d], level);
	hakios_barrier();
	if (scmi_fc_db_va[d] != 0) {
		/* DEN0056 & Linux scmi_common_fastchannel_db_ring: skip MMIO read when preserve mask is 0. */
		uint32_t val = scmi_fc_db_pres[d] ? (rd(scmi_fc_db_va[d]) & scmi_fc_db_pres[d]) : 0u;
		wr(scmi_fc_db_va[d], val | scmi_fc_db_set[d]);
		hakios_barrier();
	}
	return true;
}

static int
scmi_set_limits(uint32_t domain, uint32_t word0, uint32_t word1)
{
	uint32_t in[3] = { domain, word0, word1 };
	unsigned words = 0;
	int status;

	scmi_lock_take();
	status = scmi_xfer(SCMI_PERF_LIMITS_SET, in, 3, NULL, 0, &words);
	scmi_lock_give();
	return status;
}

static bool
scmi_get_limits(uint32_t domain, uint32_t *word0_out, uint32_t *word1_out)
{
	uint32_t lim[2] = { 0, 0 };
	unsigned words = 0;
	int rc;

	scmi_lock_take();
	rc = scmi_xfer(SCMI_PERF_LIMITS_GET, &domain, 1, lim, 2, &words);
	scmi_lock_give();
	if (rc == 0 && words >= 2) {
		*word0_out = lim[0];
		*word1_out = lim[1];
		return true;
	}
	*word0_out = 0;
	*word1_out = 0;
	return false;
}

static int
scmi_set_level(uint32_t domain, uint32_t level)
{
	uint32_t in[2] = { domain, level }, was;
	unsigned words = 0;
	int status;

	scmi_lock_take();
	was = scmi_now[domain];
	scmi_now[domain] = UINT32_MAX;
	status = scmi_xfer(SCMI_PERF_LEVEL_SET, in, 2, NULL, 0, &words);
	if (status == 0) {
		scmi_now[domain] = level;
	} else if (status >= -100) {
		scmi_now[domain] = was;
	}
	scmi_lock_give();
	return status;
}

static bool
scmi_get_level(uint32_t domain, uint32_t *level_out)
{
	uint32_t readback = 0;
	unsigned words = 0;
	int rc;

	scmi_lock_take();
	rc = scmi_xfer(SCMI_PERF_LEVEL_GET, &domain, 1, &readback, 1, &words);
	scmi_lock_give();
	if (rc == 0 && words >= 1) {
		*level_out = readback;
		return true;
	}
	*level_out = UINT32_MAX;
	return false;
}

#include "control.h"
static void
scmi_apply_domain(uint32_t d, uint32_t target, bool is_reboost)
{
	uint32_t readback = 0, tries = 0;
	bool got_ok = false, used_fc = false;
	int st = 0, st2 = 0;

	if (!is_reboost && scmi_lim_mode != 0 && scmi_can_set_lim[d]) {
		uint32_t w0 = scmi_lim_mode == 2 ? scmi_min[d] : scmi_max[d];
		uint32_t w1 = scmi_lim_mode == 2 ? scmi_max[d] : scmi_min[d];
		uint32_t r0 = 0, r1 = 0, rmin = 0, rmax = 0;
		int lst = scmi_set_limits(d, w0, w1);

		if (lst == 0) {
			scmi_lim_changed[d] = true;
			scmi_active = true;
		}
		if (scmi_get_limits(d, &r0, &r1)) {
			venice_scmi_normalize_limits(r0, r1, &rmin, &rmax);
		}
		tell("cpufreq-scmi: d%u limits_set(%u) (%u,%u) st=%d lim=%u..%u(raw=%u,%u)\n",
		    d, scmi_lim_mode, w0, w1, lst, rmin, rmax, r0, r1);
	}
	if (scmi_fc_mode == 2 && scmi_fc_set_va[d] != 0) {
		scmi_lock_take();
		scmi_now[d] = UINT32_MAX;
		used_fc = scmi_fc_write_level(d, target);
		scmi_lock_give();
		if (used_fc) {
			scmi_fc_used[d] = true;
			scmi_active = true;
			st = 0;
		} else {
			st = -100;
		}
	} else {
		st = scmi_set_level(d, target);
	}
	got_ok = scmi_get_level(d, &readback);
	if (st == 0 && got_ok && readback != target) {
		for (unsigned r = 0; r < SCMI_SETTLE_TRIES && readback != target; r++) {
			if (__atomic_load_n(&scmi_stopping, __ATOMIC_ACQUIRE) != 0u) {
				break;
			}
			delay_for_interval(SCMI_SETTLE_MS, NSEC_PER_MSEC);
			tries++;
			got_ok = scmi_get_level(d, &readback);
			if (!got_ok) {
				break;
			}
		}
		if (got_ok && readback != target && scmi_fc_mode != 2 &&
		    __atomic_load_n(&scmi_stopping, __ATOMIC_ACQUIRE) == 0u) {
			st2 = scmi_set_level(d, target);
			if (st2 == 0) {
				got_ok = scmi_get_level(d, &readback);
				for (unsigned r = 0; r < SCMI_SETTLE_TRIES && got_ok && readback != target; r++) {
					if (__atomic_load_n(&scmi_stopping, __ATOMIC_ACQUIRE) != 0u) {
						break;
					}
					delay_for_interval(SCMI_SETTLE_MS, NSEC_PER_MSEC);
					tries++;
					got_ok = scmi_get_level(d, &readback);
				}
			}
		}
		if (got_ok && readback != target && scmi_fc_mode == 1 && scmi_fc_set_va[d] != 0 &&
		    __atomic_load_n(&scmi_stopping, __ATOMIC_ACQUIRE) == 0u) {
			tell("cpufreq-scmi: d%u mailbox stuck at %u (st=%d st2=%d), trying fastchannel\n",
			    d, readback, st, st2);
			scmi_lock_take();
			used_fc = scmi_fc_write_level(d, target);
			scmi_lock_give();
			if (used_fc) {
				scmi_fc_used[d] = true;
				scmi_active = true;
				got_ok = scmi_get_level(d, &readback);
				for (unsigned r = 0; r < SCMI_SETTLE_TRIES && got_ok && readback != target; r++) {
					if (__atomic_load_n(&scmi_stopping, __ATOMIC_ACQUIRE) != 0u) {
						break;
					}
					delay_for_interval(SCMI_SETTLE_MS, NSEC_PER_MSEC);
					tries++;
					got_ok = scmi_get_level(d, &readback);
				}
			}
		}
	}
	if (st == 0 && got_ok && readback == target) {
		scmi_now[d] = readback;
		if (readback != scmi_found[d]) {
			scmi_active = true;
		}
	} else if (st == 0) {
		/* Firmware accepted LEVEL_SET (0) but did not read back target yet: keep unknown so quiesce restores. */
		scmi_now[d] = UINT32_MAX;
		scmi_active = true;
	} else if (st < -100) {
		scmi_active = true;
	} else if (got_ok && readback != scmi_found[d]) {
		scmi_now[d] = readback;
		scmi_active = true;
	}
	if (st == 0 && got_ok && readback == target) {
		if (tries == 0 && !used_fc && !is_reboost) {
			tell("cpufreq-scmi: d%u boosted %u->%u (got %u)\n", d, scmi_found[d], target, readback);
		} else {
			tell("cpufreq-scmi: d%u %s %u->%u (got %u, st=%d tries=%u%s)\n",
			    d, is_reboost ? "reboosted" : "boosted", scmi_found[d], target, readback,
			    st, tries, used_fc ? " fc" : "");
		}
	} else {
		uint32_t r0 = 0, r1 = 0, rmin = 0, rmax = 0, fc_get = UINT32_MAX;

		tell("cpufreq-scmi: d%u %s %u->%u (got %u, status=%d)\n",
		    d, is_reboost ? "reboosted" : "boosted", scmi_found[d], target, readback, st);
		if (st == 0 && got_ok && readback != target) {
			if (scmi_get_limits(d, &r0, &r1)) {
				venice_scmi_normalize_limits(r0, r1, &rmin, &rmax);
			}
			if (scmi_fc_get_va[d] != 0) {
				fc_get = rd(scmi_fc_get_va[d]);
			}
			tell("cpufreq-scmi: d%u mismatch st=%d st2=%d tries=%u lim=%u..%u(raw=%u,%u) fc_get=%u\n",
			    d, st, st2, tries, rmin, rmax, r0, r1, fc_get);
		}
	}
}

static void
scmi_reboost_thread(void *arg __unused, wait_result_t wr_arg __unused)
{
	uint32_t left = scmi_reboost_ms;

	while (left > 0) {
		uint32_t step = left > 10u ? 10u : left;

		if (__atomic_load_n(&scmi_stopping, __ATOMIC_ACQUIRE) != 0u) {
			return;
		}
		delay_for_interval(step, NSEC_PER_MSEC);
		left -= step;
	}
	for (uint32_t d = 0; d < scmi_domains; d++) {
		uint32_t cur = 0;
		bool got;

		if (__atomic_load_n(&scmi_stopping, __ATOMIC_ACQUIRE) != 0u) {
			return;
		}
		if (!scmi_can_set[d]) {
			continue;
		}
		got = scmi_get_level(d, &cur);
		if (!got || cur != scmi_target[d]) {
			if (__atomic_load_n(&scmi_stopping, __ATOMIC_ACQUIRE) != 0u) {
				return;
			}
			scmi_apply_domain(d, scmi_target[d], true);
		}
	}
}

static void
scmi_cpufreq_run(bool probe_only, bool want_max)
{
	const struct hakios_board *board = hakios_board();
	uint32_t scmi_ver = 0, attributes = 0, before = 0, dump_arg = 0;
	unsigned words = 0;
	int ver_rc, attr_rc = -1;
	bool dump = false;

	__atomic_store_n(&scmi_stopping, 0u, __ATOMIC_RELEASE);
	scmi_active = false;
	scmi_domains = 0;
	scmi_fc_mode = 0;
	scmi_lim_mode = 0;
	scmi_reboost_ms = 0;
	memset(scmi_can_set, 0, sizeof(scmi_can_set));
	memset(scmi_can_set_lim, 0, sizeof(scmi_can_set_lim));
	memset(scmi_lim_changed, 0, sizeof(scmi_lim_changed));
	memset(scmi_fc_used, 0, sizeof(scmi_fc_used));
	memset(scmi_fc_set_va, 0, sizeof(scmi_fc_set_va));
	memset(scmi_fc_get_va, 0, sizeof(scmi_fc_get_va));
	memset(scmi_fc_db_va, 0, sizeof(scmi_fc_db_va));
	memset(scmi_fc_db_set, 0, sizeof(scmi_fc_db_set));
	memset(scmi_fc_db_pres, 0, sizeof(scmi_fc_db_pres));

	PE_parse_boot_argn("cpufreq_dump", &dump_arg, sizeof(dump_arg));
	dump = dump_arg != 0;
	PE_parse_boot_argn("cpufreq_fc", &scmi_fc_mode, sizeof(scmi_fc_mode));
	if (scmi_fc_mode > 2u) {
		scmi_fc_mode = 0;
	}
	PE_parse_boot_argn("cpufreq_lim", &scmi_lim_mode, sizeof(scmi_lim_mode));
	if (scmi_lim_mode > 2u) {
		scmi_lim_mode = 0;
	}
	if (!probe_only) {
		uint32_t rb = 0;

		PE_parse_boot_argn("cpufreq_reboost_ms", &rb, sizeof(rb));
		scmi_reboost_ms = venice_scmi_clamp_reboost_ms(rb);
	}

	scmi_doorbell = board->scmi_perf.doorbell;
	if (!venice_scmi_channel_valid(board->scmi_perf.shmem, board->scmi_perf.mailbox, scmi_doorbell, SCMI_MAILBOX_SIZE)) {
		tell("cpufreq-scmi: invalid channel description (shmem=%#x mailbox=%#x db=%#x)\n",
		    board->scmi_perf.shmem, board->scmi_perf.mailbox, scmi_doorbell);
		return;
	}
	scmi_shmem = ml_io_map(board->scmi_perf.shmem, SCMI_SHMEM_SIZE);
	scmi_mailbox = ml_io_map(board->scmi_perf.mailbox, SCMI_MAILBOX_SIZE);
	if (scmi_shmem == 0 || scmi_mailbox == 0) {
		tell("cpufreq-scmi: cannot map shmem (%#x) or mailbox (%#x)\n",
		    board->scmi_perf.shmem, board->scmi_perf.mailbox);
		return;
	}
	tell("cpufreq-scmi: shmem=%#x mailbox=%#x db=%#x init st=%#x flags=%#x len=%#x hdr=%#x db_val=%#x\n",
	    board->scmi_perf.shmem, board->scmi_perf.mailbox, scmi_doorbell,
	    rd(scmi_shmem + 0x4), rd(scmi_shmem + 0x10), rd(scmi_shmem + 0x14),
	    rd(scmi_shmem + 0x18), rd(scmi_mailbox + scmi_doorbell));
	ver_rc = scmi_xfer(SCMI_VERSION, NULL, 0, &scmi_ver, 1, &words);
	if (ver_rc == 0 && words >= 1) {
		attr_rc = scmi_xfer(SCMI_ATTRIBUTES, NULL, 0, &attributes, 1, &words);
	}
	if (ver_rc != 0 || attr_rc != 0 || words < 1) {
		tell("cpufreq-scmi: protocol unavailable (ver_rc=%d attr_rc=%d)\n", ver_rc, attr_rc);
		return;
	}
	uint32_t domains = MIN(attributes & 0xffffu, (uint32_t)CPUFREQ_GROUPS);
	tell("cpufreq-scmi: protocol %u.%u, %u domains%s\n", scmi_ver >> 16, scmi_ver & 0xffffu,
	    domains, probe_only ? " (cpufreq_probe=1: read-only)" : want_max ? " (cpufreq=1 cpufreq_max=1)" : " (cpufreq=1 sustained)");
	scmi_domains = domains;
	dv.match=dv_start_match(board,scmi_ver,attributes & 0xffffu);
	for (uint32_t d = 0; d < domains; d++) {
		uint32_t attr[4] = { 0 }, limits[2] = { 0 }, level = 0;
		uint32_t opps = 0, opp_min = 0, opp_max = 0, min_khz = 0, max_khz = 0;
		unsigned attr_words = 0, lvl_words = 0, lim_words = 0;
		bool indexed = false, can_set = false, can_set_lim = false, has_fc = false, has_lvl, has_lim, has_sust;

		if (scmi_xfer(SCMI_PERF_DOMAIN_ATTR, &d, 1, attr, 4, &attr_words) == 0 && attr_words >= 1) {
			can_set_lim = (attr[0] >> 31) != 0;
			can_set = ((attr[0] >> 30) & 1u) != 0;
			has_fc = ((attr[0] >> 27) & 1u) != 0;
			indexed = ((attr[0] >> 25) & 1u) != 0;
		}
		scmi_describe_domain(d, indexed, dump, &opps, &opp_min, &opp_max, &min_khz, &max_khz);
		has_lim = scmi_xfer(SCMI_PERF_LIMITS_GET, &d, 1, limits, 2, &lim_words) == 0 && lim_words >= 2;
		has_lvl = scmi_xfer(SCMI_PERF_LEVEL_GET, &d, 1, &level, 1, &lvl_words) == 0 && lvl_words >= 1;
		has_sust = attr_words >= 4;
		scmi_found[d] = scmi_now[d] = level;
		scmi_lim_orig0[d] = limits[0];
		scmi_lim_orig1[d] = limits[1];
		if (has_lim) {
			venice_scmi_normalize_limits(limits[0], limits[1], &scmi_min[d], &scmi_max[d]);
		} else {
			scmi_min[d] = 0u;
			scmi_max[d] = 0u;
		}
		scmi_has_sust[d] = has_sust;
		scmi_sust_khz[d] = attr_words >= 3 ? attr[2] : 0u;
		scmi_sust[d] = has_sust ? attr[3] : scmi_max[d];
		scmi_can_set_lim[d] = has_lim && can_set_lim;
		scmi_can_set[d] = has_lvl && has_lim && can_set && scmi_max[d] >= scmi_min[d];
		if(d<3 && attr_words>=4u && attr[0]==0xea000000u && lvl_words==1 && level==dv_entry[d] && scmi_can_set[d] && limits[0]==0 && limits[1]==dv_size[d]-1u && lim_words==2)dv.attrs|=1u<<d;
		tell("cpufreq-scmi: d%u attr=%#x set=%u idx=%u fc=%u sust=%ukHz@%u opps=%u(%u..%u,%u..%uMHz) lim=%u..%u(raw=%u,%u) now=%u\n",
		    d, attr[0], can_set, indexed, has_fc,
		    scmi_sust_khz[d], has_sust ? scmi_sust[d] : 0u,
		    opps, opp_min, opp_max, min_khz / 1000, max_khz / 1000,
		    scmi_min[d], scmi_max[d], limits[0], limits[1], level);
		if (has_fc) {
			scmi_probe_fastchannel(d, dv.match && dv.mode == 2u);
		}
	}
	if (probe_only) {
		return;
	}
	before = loop_speed();
	/* V4 | SM8950 SCMI control case. No level request, limit change or
	 * reboost. Preserve all domain discovery and one independent GET per
	 * writable domain, the original clocked loop, and the caller's DDR,
	 * load accounting, memory bench and quiesce contract. Requests and
	 * observed levels are indices. No physical clock is inferred here.
	 * scmi_active remains false because there is nothing to undo. */
	static const bool keep_entry_levels = true;
	if (keep_entry_levels) {
		for (uint32_t d = 0; d < scmi_domains; d++) {
			uint32_t observed = UINT32_MAX;
			if (!scmi_can_set[d]) {
				tell("cpufreq-scmi: d%u skipped (read-only or unavailable limits/level)\n", d);
				continue;
			}
			bool ok = scmi_get_level(d, &observed);
			if(ok && observed==scmi_found[d])dv.again|=1u<<d;
			tell("cpufreq-scmi: d%u keep-v4 initial=%u get=%u ok=%u set=0\n",
			    d, scmi_found[d], observed, (unsigned)ok);
		}
		tell("cpufreq-scmi: loop %u -> %u\n", before, loop_speed());
		dv_enable();
		return;
	}
	for (uint32_t d = 0; d < scmi_domains; d++) {
		if (!scmi_can_set[d]) {
			tell("cpufreq-scmi: d%u skipped (read-only or unavailable limits/level)\n", d);
			continue;
		}
		scmi_target[d] = venice_scmi_select_target(want_max, scmi_has_sust[d], scmi_sust_khz[d], scmi_sust[d],
		    scmi_min[d], scmi_max[d], true, scmi_found[d]);
		scmi_apply_domain(d, scmi_target[d], false);
	}
	tell("cpufreq-scmi: loop %u -> %u\n", before, loop_speed());
	if (scmi_reboost_ms > 0 && scmi_domains > 0) {
		thread_t thread;

		if (kernel_thread_start(scmi_reboost_thread, NULL, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
}

static void
scmi_cpufreq_quiesce(void)
{
	unsigned d, i;

	__atomic_store_n(&scmi_stopping, 1u, __ATOMIC_RELEASE);
	if (!scmi_active || scmi_shmem == 0 || scmi_mailbox == 0) {
		return;
	}
	for (d = 0; d < scmi_domains &&
	    (!scmi_can_set[d] || scmi_now[d] == scmi_found[d]) &&
	    !scmi_fc_used[d] && !scmi_lim_changed[d]; d++) {
	}
	if (d == scmi_domains) {
		scmi_active = false;
		return;
	}
	if (!(rd(scmi_shmem + 0x4) & 1u)) {
		bool held = __atomic_load_n(&scmi_in_flight, __ATOMIC_ACQUIRE) != 0u;

		for (i = 0; held && i < 5000 && !(rd(scmi_shmem + 0x4) & 1u); i++) {
			delay_for_interval(10, NSEC_PER_USEC);
		}
		if (held && !(rd(scmi_shmem + 0x4) & 1u)) {
			tell("cpufreq-scmi: quiesce channel busy with unrung message: ringing\n");
			scmi_ring_doorbell();
			for (i = 0; i < 5000 && !(rd(scmi_shmem + 0x4) & 1u); i++) {
				delay_for_interval(10, NSEC_PER_USEC);
			}
		}
	}
	for (d = 0; d < scmi_domains; d++) {
		uint32_t in[2] = { d, scmi_found[d] };
		unsigned words = 0;
		int st;

		if (scmi_fc_used[d]) {
			(void)scmi_fc_write_level(d, scmi_found[d]);
			scmi_fc_used[d] = false;
		}
		if (scmi_can_set[d] && scmi_now[d] != scmi_found[d]) {
			st = scmi_xfer(SCMI_PERF_LEVEL_SET, in, 2, NULL, 0, &words);
			if (st == 0) {
				scmi_now[d] = scmi_found[d];
			}
			tell("cpufreq-scmi: quiesce d%u -> %u: status=%d\n", d, scmi_found[d], st);
		}
		if (scmi_lim_changed[d]) {
			uint32_t lin[3] = { d, scmi_lim_orig0[d], scmi_lim_orig1[d] };

			st = scmi_xfer(SCMI_PERF_LIMITS_SET, lin, 3, NULL, 0, &words);
			scmi_lim_changed[d] = false;
			tell("cpufreq-scmi: quiesce d%u limits -> (%u,%u): status=%d\n",
			    d, scmi_lim_orig0[d], scmi_lim_orig1[d], st);
		}
	}
	scmi_active = false;
}

static void
epss_probe_domains(const uint32_t cores[CPUFREQ_GROUPS])
{
	for (uint32_t domain = 0; domain < CPUFREQ_GROUPS; domain++) {
		uint32_t top = 0, top_khz = 0;
		char counts[CPUFREQ_HW_ROWS + 1];
		vm_offset_t base;

		if (cores[domain] == 0) {
			continue;
		}
		base = domain_map(domain);
		if (base == 0) {
			tell("cpufreq: probe group %u (%u of our cores): hardware not enabled\n", domain, cores[domain]);
			continue;
		}
		top = table_top(base, &top_khz, counts);
		tell("cpufreq: probe group %u (%u cores): state=%u top=%u (%u MHz) limit=%#x counts=%s\n",
		    domain, cores[domain], rd(base + layout->perf_state), top, top_khz / 1000,
		    rd(base + layout->limit), counts);
	}
}

/* every group back at its top row and the cache slices as the boot loader left them, for the loader (hakios_ddr_quiesce) */
void
hakios_cpufreq_quiesce(void)
{
	dv_finish();
	scmi_cpufreq_quiesce();
	if (gov_on) {
		gov_quiesce();
	}
	llcc_quiesce();
}

void
hakios_cpufreq_init(void)
{
	const ml_topology_info_t *topology;
	struct venice_cpufreq_policy policy;
	uint32_t enabled = 0, probe = 0, want_max = 0, cores[CPUFREQ_GROUPS] = { 0 }, before, here;
	bool has_cf, has_probe, has_max;

	/* Phase 1b/v2 defaults: cpufreq=1, and under venice_desktop=1 also cpufreq_max=1 (ignoring EFI prefix =0). */
	if (venice_desktop_enabled()) {
		has_cf = true;
		enabled = venice_desktop_u32("cpufreq", 1u);
		has_max = true;
		want_max = venice_desktop_u32("cpufreq_max", 1u);
	} else {
		has_cf = PE_parse_boot_argn("cpufreq", &enabled, sizeof(enabled));
		has_max = PE_parse_boot_argn("cpufreq_max", &want_max, sizeof(want_max));
	}
	has_probe = PE_parse_boot_argn("cpufreq_probe", &probe, sizeof(probe));
	venice_cpufreq_mode_select(has_cf, enabled, has_probe, probe, has_max, want_max, &policy);
	if (!policy.active) {
		return;
	}
	if (!hakios_board_has(HAKIOS_HAS_CPUFREQ_EPSS)) {
		if (hakios_board_has(HAKIOS_HAS_CPUFREQ_SCMI)) {
			if (policy.enable) {
				hakios_cpuload_start();
				if (CONFIG_QCOM_DDR_VOTE) {
					hakios_ddr_init(1);
				}
			} else if (CONFIG_QCOM_DDR_VOTE) {
				uint32_t ddr_arg = 0;

				if (venice_desktop_enabled()) {
					ddr_arg = venice_desktop_u32("ddr", 2u);
					if (ddr_arg != 0u) {
						hakios_ddr_init(0);
					}
				} else if (PE_parse_boot_argn("ddr", &ddr_arg, sizeof(ddr_arg)) && ddr_arg != 0u) {
					hakios_ddr_init(0);
				}
			}
			scmi_cpufreq_run(!policy.enable, policy.boost_max);
			if (policy.enable) {
				hakios_membench();
			}
			return;
		}
		tell("cpufreq: disabled: this board lists neither \"cpufreq-epss\" nor \"cpufreq-scmi\"\n");
		return;
	}
	topology = ml_get_topology_info();
	hakios_cpuload_start();
	if (CONFIG_QCOM_DDR_VOTE) {
		hakios_ddr_init(policy.enable);  /* (the memory first, as before: bsd/dev/board/ddr.c) */
	}
	layout = cpufreq_hw_layout(hakios_board());
	for (unsigned int i = 0; i < topology->num_cpus; i++) {
		int domain = domain_of(topology->cpus[i].phys_id);

		if (domain >= 0) {
			cores[domain]++;
		}
	}
	if (!policy.enable) {
		epss_probe_domains(cores);
		return;
	}
	/* (whichever core this thread happens to be on, and stays on or not: it only goes to the log) */
	here = (uint32_t)(__builtin_arm_rsr64("MPIDR_EL1") >> 8) & 0xff;
	before = loop_speed();
	for (uint32_t domain = 0; domain < CPUFREQ_GROUPS; domain++) {
		if (cores[domain] != 0) {
			raise_domain(domain, cores[domain]);
		}
	}
	tell("cpufreq: on core %u a loop ran at %u, now at %u\n", here, before, loop_speed());
	hakios_membench();                      /* (after the cores' clocks: bsd/dev/board/bench.c) */
	l3_raise();
	llcc_setup();
	/* the groups by their load from here on (cpu_gov), and the small cores parked (park_small): one thread looks */
	gov_start();
	park_start();
}
