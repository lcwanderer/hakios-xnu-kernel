/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Keeping the phone from getting hot, for any device of the Qualcomm kind: one driver; what differs
 * between devices is the board's data (board/board.h: thermal { } of arch/arm64/boot/dts/NAME/board.dts, thermal { } and
 * cpufreq { } of its SoC's file), and the arithmetic is board/thermal_core.h (tested on the host:
 * workbench/thermal_test.c, and the driver itself: workbench/thermal_driver_test.c).
 *
 * Every second the SoC's temperature sensors are read (every TSENS controller, every sensor that has a
 * reading: Linux's tsens-v2.c; read only, never written), and from the hottest of them:
 *
 *   - the processors: each group's (EPSS or OSM domain's: board/cpufreq_hw.h) frequency row is held back one row a second while the
 *     hottest is at or above th_trip, given back one row a second at or below th_clear, all the way down
 *     to the group's floor at once at th_critical. Never above the row the group was at when this started
 *     (cpufreq=1 raises them first; without it nothing is ever raised here), never below its floor (the
 *     first row at the profile's floor_mhz: the interface must stay usable);
 *   - the panel's light: hakios_backlight_set_cap(), from full when nothing is held back down to 60%
 *     when everything is (an AMOLED at full white is heat as well), as an iPhone dims when hot.
 *
 * At the run's end the rows are given back, so the loader is not left slow.
 *
 * And every look a line, "tl: h at US hottest TENTHS sensor N limit MHz,... asked MHz,... gpu MHz": the
 * hottest sensor; each group's frequency as the hardware allows it now (EPSS's DOMAIN_STATE, the OSM's current vote: the limit its
 * own LMh, the SoC's limits-management hardware, sets when hot -- below the row asked for when it throttles,
 * whatever this driver does) and as asked (PERF_STATE's row); and the GPU's core clock as the SoC's frequency
 * counter measures it (hakios_adreno_core_mhz(); 0 while the GPU is not up). A frame rate that drops as the
 * phone warms is then told apart from one that is slow by itself (darwin/tools/frames.py shows them per gesture).
 *
 * Boot-args:
 *   thermal=0          off: nothing read
 *   thermal=1          (the default) looking only: a "tl: h" line a look, the hottest reading logged every
 *                      ten seconds, nothing written
 *   thermal=2          held back as above
 *   th_trip=N th_clear=N th_critical=N   in tenths of a degree (default 700, 620, 950)
 *   th_period_ms=N     how often it looks (default 1000)
 *
 * sysctl hw.thermal: hottest (tenths of a degree), step and most (how far held back, of how far it can
 * be), trip, clear, critical (root may change them while it runs: tuning without a new kernel; each 0 to 125.0 C,
 * and while the three are out of order the last policy that was in order stays in force).
 *
 * A SoC without EPSS whose firmware has SCMI performance domains (SM8845: scmi_perf=2) is held back the
 * same way, a domain's levels standing for the rows, from the highest the firmware allows down to the
 * level the domain was found at.
 *
 * Adding a device: the TSENS controllers ("tsens_tm_physical") and the frequency block ("cpufreq-hw") in its
 * SoC's file, the floors in its board file. GPU frequency is not touched here: the GPU's speed belongs to
 * its GMU (bsd/dev/board/adreno.c, boot-arg adreno_speed); hakios_thermal_step() tells it how far to go.
 */
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include "venice_desktop_defaults.h"
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "cpufreq_hw.h"
#include "thermal_core.h"
#include "venice_thermal_core.h"
#include "venice_thermal_scmi.h"
#include "log.h"

extern void hakios_backlight_set_cap(uint32_t level);
extern void hakios_tl(const char *format, ...) __printflike(1, 2);
extern uint32_t hakios_adreno_core_mhz(void);
extern int hakios_scmi_perf_domain(unsigned domain, uint32_t *found, uint32_t *top);
extern int hakios_scmi_perf_set(unsigned domain, uint32_t level);
/* Nonblocking notification only. The CPU owner must latch !available && !trip_dc. */
extern void venice_dvfs_thermal(int t_dc, unsigned silent, int trip_dc, unsigned available);

#define say hakios_say

uint32_t hakios_thermal_step(uint32_t *of);
void hakios_thermal_init(void);
void hakios_thermal_quiesce(void);

/* ---- what differs between devices: the board's data (board/board.h) -------------------------------- */

#define TH_CONTROLLERS          HAKIOS_TSENS_MAX        /* a SoC has up to so many TSENS controllers ... */
#define TH_SENSORS              16              /* ... of up to 16 sensors each */
#define TH_DOMAINS              HAKIOS_CPU_GROUPS       /* the groups of cores, at most (the board says how many) */

#define TSENS_STATUS(sensor)    (0xa0 + 4 * (sensor))
static const struct cpufreq_hw_layout *layout = &cpufreq_hw_layouts[HAKIOS_CPUFREQ_EPSS];  /* (the board's, at the start) */

static const struct hakios_board *this_board;      /* (hakios_board(), looked up once) */
static uint32_t mode = 0;                       /* strict default 0 = complete no-op; thermal=1/2 required */
static struct th_policy policy = { 700, 620, 950 };
/*
 * The policy the thread holds to: the last one that was in order (clear < trip < critical). root may tune the three
 * in any order -- a trip lowered before its clear is, for a moment, under it -- and meanwhile the last good one
 * stays in force rather than a muddle of both.
 */
static struct th_policy in_force = { 700, 620, 950 };
/* No threshold above this, from a boot-arg or from root: the critical step is what keeps a phone that runs away
 * from cooking itself, and a critical of 150 C would be none (silicon's junction limit is about 125 C). */
#define TH_THRESHOLD_MOST       1250
static vm_offset_t tsens[TH_CONTROLLERS], epss[TH_DOMAINS];
static uint8_t tsens_sensors[TH_CONTROLLERS];   /* valid sensor count per TSENS controller (1..TH_SENSORS) */
static uint32_t top_row[TH_DOMAINS], floor_row[TH_DOMAINS], row_now[TH_DOMAINS];
static unsigned groups;                         /* how many groups of cores the board has */
static bool scmi;                               /* the groups are SCMI performance domains (no EPSS) */
static bool scmi_direct;                        /* direct SM8950 PDP SCMI fallback when scmi_perf.o handed 0 domains */
static vm_offset_t th_scmi_shmem, th_scmi_mailbox;
static uint32_t th_scmi_doorbell, th_scmi_token;
static uint32_t th_floor_pct = VENICE_TH_SCMI_DEFAULT_FLOOR_PCT;
static uint32_t throttle_opt_in;                /* boot-arg thermal_throttle=1 (default 0 = zero risk) */
static bool throttle_active;                    /* true only when thermal_throttle=1 and SCMI domains ready */
static struct venice_th_gov_policy gov_policy = {
	VENICE_TH_GOV_RECOVER_DC,
	VENICE_TH_GOV_SOFT_DC,
	VENICE_TH_GOV_HARD_DC,
	VENICE_TH_GOV_EMERG_DC,
	VENICE_TH_GOV_SOFT_FLOOR_PCT,
	VENICE_TH_GOV_HARD_FLOOR_PCT,
	VENICE_TH_GOV_EMERG_HOLD_TICKS,
};
static struct venice_th_gov_state gov_state;
static volatile uint32_t g_th_sysctl_throttle;
static volatile uint32_t g_th_sysctl_gov_state;
static volatile uint32_t g_th_sysctl_emerg_count;
static volatile uint32_t g_th_sysctl_throttle_ticks;
static volatile int32_t hottest = TH_NONE;
static volatile uint32_t step, most;
static volatile bool th_leaving;
static volatile bool th_thread_running;

/* SM8950 ("venice"): 7 TSENS-v2 TM blocks from venice_thermal_core.h (reg[0]=TM, reg[1]=SROT). */
static const uint32_t sm8950_tsens[TH_CONTROLLERS] = {
	0x0c22b000u, 0x0c22c000u, 0x0c22d000u, 0x0c22e000u,
	0x0c22f000u, 0x0c230000u, 0x0c231000u, 0u,
};
static const uint8_t sm8950_tsens_sensors[TH_CONTROLLERS] = {
	12u, 7u, 6u, 7u, 9u, 11u, 8u, 0u,
};
static bool sm8950_active;
static bool th_dvfs_layout; /* final before the thread starts, immutable until teardown */
_Static_assert(TH_SENSORS == VENICE_TSENS_MAX_SENSORS &&
    TH_CONTROLLERS >= VENICE_TSENS_CONTROLLERS &&
    VENICE_TSENS_TOTAL_SENSORS == 60 && VENICE_TSENS_CONTROLLERS == 7, "SM8950 layout");

static inline bool
th_is_sm8950(const struct hakios_board *board)
{
	return board != NULL && board->soc != NULL && strcmp(board->soc, "sm8950") == 0;
}

#define HAKIOS_MMIO_SYNC
#include "mmio.h"

static inline void
th_barrier(void)
{
#if defined(__arm64__) || defined(__aarch64__)
	__asm__ volatile ("dsb sy" ::: "memory");
#else
	__asm__ volatile ("" ::: "memory");
#endif
}

static int
th_scmi_xfer(uint32_t message, const uint32_t *in, unsigned nin, uint32_t *out, unsigned nout, unsigned *nanswer,
    bool irqs_off)
{
	uint32_t header, length;
	unsigned i, words;

	if (th_scmi_shmem == 0 || th_scmi_mailbox == 0 || nin > VENICE_TH_SCMI_WORDS) {
		return -100;
	}
	for (i = 0; i < 1000 && !(rd(th_scmi_shmem + 0x4) & 1u); i++) {
		if (irqs_off) {
			delay(10);
		} else {
			delay_for_interval(10, NSEC_PER_USEC);
		}
	}
	if (!(rd(th_scmi_shmem + 0x4) & 1u)) {
		return -100;
	}
	header = ((++th_scmi_token & 0x3ffu) << 18) | (VENICE_TH_SCMI_PERF << 10) | (message & 0xffu);
	wr(th_scmi_shmem + 0x10, 0u);
	wr(th_scmi_shmem + 0x14, 4u + 4u * nin);
	wr(th_scmi_shmem + 0x18, header);
	for (i = 0; i < nin; i++) {
		wr(th_scmi_shmem + 0x1c + 4u * i, in[i]);
	}
	th_barrier();
	wr(th_scmi_shmem + 0x4, 0u);
	th_barrier();
	wr(th_scmi_mailbox + th_scmi_doorbell, 1u);
	th_barrier();
	for (i = 0; i < 5000 && !(rd(th_scmi_shmem + 0x4) & 1u); i++) {
		if (irqs_off) {
			delay(10);
		} else {
			delay_for_interval(10, NSEC_PER_USEC);
		}
	}
	if (!(rd(th_scmi_shmem + 0x4) & 1u)) {
		return -101;
	}
	if (rd(th_scmi_shmem + 0x4) & 2u) {
		return -102;
	}
	if (rd(th_scmi_shmem + 0x18) != header) {
		return -103;
	}
	length = rd(th_scmi_shmem + 0x14);
	if (length < 8u || length > VENICE_TH_SCMI_SHMEM_SIZE - 0x18u || (length & 3u) != 0u) {
		return -104;
	}
	words = (length - 8u) / 4u;
	for (i = 0; i < nout && i < words; i++) {
		out[i] = rd(th_scmi_shmem + 0x20 + 4u * i);
	}
	if (nanswer != NULL) {
		*nanswer = words;
	}
	return (int)rd(th_scmi_shmem + 0x1c);
}

static bool
th_scmi_direct_init(const struct hakios_board *board)
{
	uint32_t reboost_ms = 0u, ver = 0u, attr = 0u, domains;
	unsigned words = 0u, ready = 0u;

	if (board == NULL || !venice_th_scmi_channel_valid(board->scmi_perf.shmem,
	    board->scmi_perf.mailbox, board->scmi_perf.doorbell, VENICE_TH_SCMI_MAILBOX_SIZE)) {
		return false;
	}
	/* Avoid racing cpufreq.c's scmi_reboost_thread on the shared mailbox. */
	if (PE_parse_boot_argn("cpufreq_reboost_ms", &reboost_ms, sizeof(reboost_ms)) && reboost_ms != 0u) {
		say("thermal: direct SCMI disabled while cpufreq_reboost_ms=%u is active (mailbox race guard)\n", reboost_ms);
		return false;
	}
	th_scmi_doorbell = board->scmi_perf.doorbell;
	th_scmi_shmem = ml_io_map(board->scmi_perf.shmem, VENICE_TH_SCMI_SHMEM_SIZE);
	th_scmi_mailbox = ml_io_map(board->scmi_perf.mailbox, VENICE_TH_SCMI_MAILBOX_SIZE);
	if (th_scmi_shmem == 0 || th_scmi_mailbox == 0) {
		return false;
	}
	if (th_scmi_xfer(VENICE_TH_SCMI_VERSION, NULL, 0, &ver, 1, &words, false) != 0 || words < 1 ||
	    th_scmi_xfer(VENICE_TH_SCMI_ATTRIBUTES, NULL, 0, &attr, 1, &words, false) != 0 || words < 1) {
		return false;
	}
	domains = MIN(attr & 0xffffu, (uint32_t)TH_DOMAINS);
	for (uint32_t d = 0; d < domains; d++) {
		uint32_t dattr[4] = { 0 }, lim[2] = { 0 }, level = 0u;
		uint32_t min_lvl = 0u, max_lvl = 0u;
		unsigned dw = 0u, lw = 0u, nw = 0u;
		bool can_set, indexed, has_lim, has_lvl;

		if (th_scmi_xfer(VENICE_TH_SCMI_DOMAIN_ATTR, &d, 1, dattr, 4, &dw, false) != 0 || dw < 1u) {
			break;
		}
		can_set = ((dattr[0] >> 30) & 1u) != 0u;
		indexed = ((dattr[0] >> 25) & 1u) != 0u;
		has_lim = th_scmi_xfer(VENICE_TH_SCMI_LIMITS_GET, &d, 1, lim, 2, &lw, false) == 0 && lw >= 2u;
		has_lvl = th_scmi_xfer(VENICE_TH_SCMI_LEVEL_GET, &d, 1, &level, 1, &nw, false) == 0 && nw >= 1u;
		if (!can_set || !indexed || !has_lim || !has_lvl || d != ready) {
			break;
		}
		venice_th_scmi_normalize_limits(lim[0], lim[1], &min_lvl, &max_lvl);
		if (max_lvl < min_lvl || level > max_lvl) {
			break;
		}
		top_row[d] = row_now[d] = level;
		floor_row[d] = venice_th_scmi_floor_level(min_lvl, max_lvl, level, th_floor_pct);
		ready++;
	}
	if (ready == 0u) {
		return false;
	}
	groups = ready;
	scmi = true;
	scmi_direct = true;
	say("thermal: direct SM8950 SCMI v%u.%u active (%u domains, floor_pct=%u%%)\n",
	    ver >> 16, ver & 0xffffu, ready, th_floor_pct);
	return true;
}

static int
th_scmi_set(unsigned d, uint32_t level, bool irqs_off)
{
	if (scmi_direct) {
		uint32_t in[2] = { d, level };
		unsigned words = 0u;

		return th_scmi_xfer(VENICE_TH_SCMI_LEVEL_SET, in, 2, NULL, 0, &words, irqs_off);
	}
	return hakios_scmi_perf_set(d, level);
}

/* the rows of the board's groups, as text: "8 8 8" */
static const char *
rows_text(const uint32_t *rows, char *text, size_t size)
{
	size_t at = 0;

	text[0] = 0;
	for (unsigned d = 0; d < groups && at < size; d++) {
		at += (size_t)snprintf(text + at, size - at, "%s%u", d ? " " : "", rows[d]);
	}
	return text;
}

/*
 * tenths of a degree as text, "72.0" or "-0.5": the sign said by itself, as the tenths alone would lose it between 0 and -1 C
 * (-5 tenths divided by ten is 0, and "0.5" is warm where -0.5 is a phone left out in the frost)
 */
static const char *
tenths_text(int32_t t, char *text, size_t size)
{
	snprintf(text, size, "%s%d.%d", t < 0 ? "-" : "", t / 10 < 0 ? -(t / 10) : t / 10, t % 10 < 0 ? -(t % 10) : t % 10);
	return text;
}

/*
 * The sensors that have had a reading at some look. One of them silent now (no reading in four tries) is not a sensor
 * that is not wired up: it is one whose temperature is not known this look -- and it may well be the hottest, the one
 * the phone was held back for. Its silence is no reason to give anything back (th_thread).
 */
static bool answered[TH_CONTROLLERS * TH_SENSORS];

/*
 * the hottest reading of every sensor of every controller, and which it is (controller * 16 + sensor); `*silent`: how many
 * of the sensors that answered at an earlier look have no reading now
 */
static int32_t
read_hottest_ex(unsigned *which, unsigned *silent, struct venice_thermal_snapshot *snap_out)
{
	int32_t readings[TH_CONTROLLERS * TH_SENSORS], hot;
	unsigned n = 0;

	*silent = 0;

	for (unsigned c = 0; c < TH_CONTROLLERS; c++) {
		unsigned count = tsens[c] != 0 && tsens_sensors[c] <= TH_SENSORS ? tsens_sensors[c] : 0;

		for (unsigned s = 0; s < TH_SENSORS; s++) {
			int32_t t = TH_NONE;

			/* a sensor caught between two readings has none for a moment: asked again */
			for (unsigned again = 0; s < count && again < 4 && t == TH_NONE; again++) {
				t = th_tsens_tenths(rd(tsens[c] + TSENS_STATUS(s)));
			}
			if (t != TH_NONE) {
				answered[n] = true;
			} else if (answered[n]) {
				(*silent)++;
			}
			readings[n++] = t;
		}
	}
	if (snap_out != NULL) {
		venice_thermal_analyze(readings, TH_CONTROLLERS, snap_out);
	}
	hot = th_hottest(readings, n);
	*which = 0;
	for (unsigned i = 0; i < n && hot != TH_NONE; i++) {
		if (readings[i] == hot) {
			*which = i;
			break;
		}
	}
	return hot;
}

/* Check both the ordinary boot argument and any explicit desktop suffix. The
 * frozen prefix can include an earlier scmi_perf=0. No SCMI request is sent. */
static bool
th_dvfs_conflict(const char *key)
{
	uint32_t raw = 0;
	return (PE_parse_boot_argn(key, &raw, sizeof(raw)) && raw != 0) ||
	    venice_desktop_u32(key, 0u) != 0u;
}

static bool
th_dvfs_layout_ok(const uint32_t *pa, unsigned mapped, unsigned sensors, bool requested_ro)
{
	uint32_t found, top;
	if (!requested_ro || mode != 1 || !sm8950_active || !this_board ||
	    this_board->cpufreq.epss != 0 || throttle_opt_in || throttle_active || scmi || scmi_direct ||
	    mapped != VENICE_TSENS_CONTROLLERS || sensors != VENICE_TSENS_TOTAL_SENSORS) {
		return false;
	}
	for (unsigned c = 0; c < VENICE_TSENS_CONTROLLERS; ++c) {
		if (pa[c] != venice_tsens_table[c].tm_phys || !tsens[c] ||
		    tsens_sensors[c] != venice_tsens_table[c].sensors) {
			return false;
		}
	}
	/* scmi_perf_domain reads the existing handoff table only. No LEVEL_GET. */
	return !th_dvfs_conflict("scmi_perf") && !th_dvfs_conflict("cpufreq_reboost_ms") &&
	    !th_dvfs_conflict("cpufreq_fc") && !th_dvfs_conflict("cpufreq_lim") &&
	    !th_dvfs_conflict("thermal_throttle") && !hakios_scmi_perf_domain(0, &found, &top);
}

static void
th_dvfs_publish(int32_t t, unsigned silent, const struct venice_thermal_snapshot *snap)
{
	int32_t trip = __atomic_load_n(&policy.trip, __ATOMIC_RELAXED);
	int32_t clear = __atomic_load_n(&policy.clear, __ATOMIC_RELAXED);
	int32_t critical = __atomic_load_n(&policy.critical, __ATOMIC_RELAXED);
	bool valid = clear >= 0 && clear < trip && trip < critical && critical <= TH_THRESHOLD_MOST;
	/* silent counts only *previously* responding sensors. A first-tick
	 * missing probe must also invalidate this sample. */
	bool usable = th_dvfs_layout && mode == 1 && sm8950_active && !throttle_active &&
	    !scmi && !scmi_direct && valid && t != TH_NONE && silent == 0u && snap != NULL &&
	    snap->valid_count == VENICE_TSENS_TOTAL_SENSORS && snap->hottest == t;
	if (__atomic_load_n(&th_leaving, __ATOMIC_ACQUIRE)) {
		return;
	}
	/* Zero trip is reserved for shutdown. Invalid policy is a missing
	 * sample, not a permanent stop. The controller validates its own bounds. */
	venice_dvfs_thermal(t, silent, valid ? trip : in_force.trip, usable ? 1u : 0u);
	if (__atomic_load_n(&th_leaving, __ATOMIC_ACQUIRE)) {
		venice_dvfs_thermal(TH_NONE, 0u, 0, 0u);
	}
}

/* a row's frequency in a group's table, in MHz */
static uint32_t
row_mhz(unsigned d, uint32_t row)
{
	return cpufreq_hw_khz(rd(epss[d] + cpufreq_hw_row(layout, row))) / 1000;
}

/* the line of this look: the hottest, each group's frequency allowed and asked, the GPU's */
static void
tell_look(int32_t t, unsigned which)
{
	char limits[48] = "", asked[48] = "";
	size_t al = 0, aa = 0;
	uint64_t now_ns;

	for (unsigned d = 0; d < groups && epss[d] != 0; d++) {
		al += (size_t)snprintf(limits + al, sizeof(limits) - al, "%s%u", d ? "," : "", CPUFREQ_HW_XO_KHZ * (rd(epss[d] + layout->limit) & layout->limit_mask) / 1000);
		aa += (size_t)snprintf(asked + aa, sizeof(asked) - aa, "%s%u", d ? "," : "", row_mhz(d, rd(epss[d] + layout->perf_state)));
	}
	if (scmi && al == 0 && aa == 0) {
		for (unsigned d = 0; d < groups; d++) {
			al += (size_t)snprintf(limits + al, sizeof(limits) - al, "%sL%u", d ? "," : "", top_row[d]);
			aa += (size_t)snprintf(asked + aa, sizeof(asked) - aa, "%sL%u", d ? "," : "", row_now[d]);
		}
	}
	absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
	hakios_tl("tl: h at %llu hottest %d sensor %u limit %s asked %s gpu %u\n", now_ns / 1000, t, which,
	    limits[0] ? limits : "-", asked[0] ? asked : "-", hakios_adreno_core_mhz());
}

/* a group's frequency table: its top row and the first row at or above its floor */
static void
read_table(unsigned d)
{
	uint32_t top_khz = 0, last = 0;

	floor_row[d] = UINT32_MAX;
	for (uint32_t row = 0; row < CPUFREQ_HW_ROWS; row++) {
		uint32_t khz = cpufreq_hw_khz(rd(epss[d] + cpufreq_hw_row(layout, row)));

		if (row > 0 && khz <= top_khz) {
			break;                  /* the table ends by repeating its last row */
		}
		top_khz = khz;
		last = row;
		if (floor_row[d] == UINT32_MAX && khz >= this_board->thermal.floor_mhz[d] * 1000) {
			floor_row[d] = row;
		}
	}
	/*
	 * never above where the group is now: this only holds back, it does not raise -- nor past the table's last row,
	 * whatever the register reads (Linux's qcom_cpufreq_get_freq() bounds it the same way); the rows written are between
	 * the floor and this one
	 */
	top_row[d] = row_now[d] = MIN(rd(epss[d] + layout->perf_state), last);
	if (floor_row[d] == UINT32_MAX || floor_row[d] > top_row[d]) {
		floor_row[d] = top_row[d];
	}
}

static void
apply(uint32_t s)
{
	for (unsigned d = 0; d < TH_DOMAINS; d++) {
		uint32_t row = th_row(top_row[d], floor_row[d], s);

		if (d < groups && scmi && row != row_now[d]) {
			if (th_scmi_set(d, row, false) == 0) {
				row_now[d] = row;
			}
		} else if (epss[d] != 0 && row != row_now[d]) {
			wr(epss[d] + layout->perf_state, row);
			row_now[d] = row;
		}
	}
	hakios_backlight_set_cap(th_backlight_cap(s, most, 600));
}

#define PERIOD_MS       1000
static uint32_t period_ms = PERIOD_MS;          /* boot-arg th_period_ms (100 to 10000) */

static int poke;

static void
th_gov_sync_sysctls(void)
{
	__atomic_store_n(&g_th_sysctl_throttle, throttle_active ? 1u : 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_th_sysctl_gov_state, (uint32_t)gov_state.mode, __ATOMIC_RELEASE);
	__atomic_store_n(&g_th_sysctl_emerg_count, gov_state.emerg_count, __ATOMIC_RELEASE);
	__atomic_store_n(&g_th_sysctl_throttle_ticks, gov_state.throttle_ticks, __ATOMIC_RELEASE);
}

static void
th_gov_apply(int32_t t, unsigned silent)
{
	enum venice_th_gov_mode prev = gov_state.mode;
	enum venice_th_gov_mode cur = venice_th_gov_eval_mode(&gov_state, t, silent, &gov_policy);
	uint32_t max_delta = 0u;

	for (unsigned d = 0; d < groups; d++) {
		uint32_t want = venice_th_gov_smooth_level(cur, t, silent, row_now[d],
		    floor_row[d], top_row[d], &gov_policy);

		if (want != row_now[d]) {
			if (__atomic_load_n(&th_leaving, __ATOMIC_ACQUIRE)) {
				break;
			}
			if (th_scmi_set(d, want, false) == 0) {
				row_now[d] = want;
			}
		}
		if (top_row[d] > row_now[d] && (top_row[d] - row_now[d]) > max_delta) {
			max_delta = top_row[d] - row_now[d];
		}
	}
	step = max_delta;
	if (cur == VENICE_TH_GOV_EMERGENCY) {
		hakios_backlight_set_cap(600u);
	} else {
		hakios_backlight_set_cap(th_backlight_cap(step, most, 600u));
	}
	th_gov_sync_sysctls();
	if (cur != prev) {
		char rows[48], degrees[16];

		say("VENICE-THERMAL-GOV: mode %u->%u temp=%sC silent=%u step=%u/%u rows=%s emerg=%u\n",
		    (unsigned)prev, (unsigned)cur, tenths_text(t, degrees, sizeof(degrees)),
		    silent, step, most, rows_text(row_now, rows, sizeof(rows)), gov_state.emerg_count);
	}
}

static void
th_thread(__unused void *argument, __unused wait_result_t result)
{
	uint32_t looks = 0, said_step = 0;
	bool held_for_silence = false;          /* (said once each time it begins) */

	__atomic_store_n(&th_thread_running, true, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&th_leaving, __ATOMIC_ACQUIRE)) {
		unsigned which = 0, silent = 0;
		struct venice_thermal_snapshot snap;
		struct venice_thermal_snapshot *view = th_dvfs_layout ? &snap : NULL;
		int32_t t = read_hottest_ex(&which, &silent, view);

		hottest = t;
		th_dvfs_publish(t, silent, view);
		tell_look(t, which);
		if (throttle_active) {
			th_gov_apply(t, silent);
		} else if (mode >= 2) {
			/*
			 * applied at every look, not only when the step changes: apply() writes only the groups that are not
			 * where the step puts them, so a level the firmware refused (an SCMI channel busy, a call that timed
			 * out) is asked for again at the next look -- a step held at the critical temperature is not lost to
			 * one failed call
			 */
			struct th_policy now = policy;
			uint32_t next;

			if (now.clear < now.trip && now.trip < now.critical) {
				in_force = now;
			}
			next = th_next_step(step, most, t, &in_force);
			/*
			 * nothing given back while a sensor that has answered before is silent: the hottest of the others may be
			 * cool, but the silent one may be the one that was hot -- the processors' own, under them -- and taking the
			 * others' word for it gave the rows back, a step a look, to a phone that was held back because that one was
			 * hot. Held more when another is hot, given back once every sensor that answers answers again.
			 */
			if (silent != 0 && next < step) {
				if (!held_for_silence) {
					say("thermal: %u sensor%s that answered before %s silent: held back %u of %u, nothing given back until "
					    "every one answers again\n", silent, silent == 1 ? "" : "s", silent == 1 ? "is" : "are", step, most);
				}
				held_for_silence = true;
				next = step;
			} else if (silent == 0) {
				held_for_silence = false;
			}
			step = next;
			apply(step);
			if (step != said_step) {
				char rows[48], degrees[16];

				say("thermal: %s C: held back %u of %u (rows %s)\n", tenths_text(t, degrees, sizeof(degrees)),
				    step, most, rows_text(row_now, rows, sizeof(rows)));
				said_step = step;
			}
		}
		if (looks++ % 10 == 0) {
			char degrees[16];

			say("thermal: hottest sensor %s C%s\n", tenths_text(t, degrees, sizeof(degrees)),
			    throttle_active ? " (thermal_throttle=1: closed-loop SCMI)" : (mode >= 2 ? "" : " (thermal=1: looking only)"));
		}
		if (__atomic_load_n(&th_leaving, __ATOMIC_ACQUIRE)) {
			break;
		}
		assert_wait_timeout(&poke, THREAD_UNINT, period_ms, NSEC_PER_MSEC);
		if (__atomic_load_n(&th_leaving, __ATOMIC_ACQUIRE)) {
			break;
		}
		thread_block(THREAD_CONTINUE_NULL);
	}
	__atomic_store_n(&th_thread_running, false, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

/* how far the processors are held back now, 0 to `*of` (for the GPU's driver, should it want to follow) */
uint32_t
hakios_thermal_step(uint32_t *of)
{
	if (of != NULL) {
		*of = most;
	}
	return step;
}

/* ---- sysctl hw.thermal ---------------------------------------------------------------------------- */

SYSCTL_NODE(_hw, OID_AUTO, thermal, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "keeping the phone from getting hot");
SYSCTL_INT(_hw_thermal, OID_AUTO, hottest, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &hottest), 0,
    "the hottest sensor, tenths of a degree");
SYSCTL_UINT(_hw_thermal, OID_AUTO, step, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &step), 0,
    "how far held back");
SYSCTL_UINT(_hw_thermal, OID_AUTO, most, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &most), 0,
    "how far it can be held back");
/* a threshold root sets: 0 to TH_THRESHOLD_MOST, or refused (EINVAL) and left as it was */
static int
sysctl_threshold SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg2)
	int32_t value = *(volatile int32_t *)arg1;
	int changed = 0;
	int error = sysctl_io_number(req, value, sizeof(value), &value, &changed);

	if (error != 0 || !changed) {
		return error;
	}
	if (value < 0 || value > TH_THRESHOLD_MOST) {
		return EINVAL;
	}
	*(volatile int32_t *)arg1 = value;
	return 0;
}

SYSCTL_PROC(_hw_thermal, OID_AUTO, trip, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, &policy.trip, 0, sysctl_threshold, "I",
    "held back from, tenths of a degree");
SYSCTL_PROC(_hw_thermal, OID_AUTO, clear, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, &policy.clear, 0, sysctl_threshold, "I",
    "given back at, tenths of a degree");
SYSCTL_PROC(_hw_thermal, OID_AUTO, critical, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, &policy.critical, 0,
    sysctl_threshold, "I", "all the way at once, tenths of a degree");
SYSCTL_UINT(_hw_thermal, OID_AUTO, throttle, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_th_sysctl_throttle), 0, "1 when opt-in thermal_throttle=1 SCMI governor is active");
SYSCTL_UINT(_hw_thermal, OID_AUTO, gov_state, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_th_sysctl_gov_state), 0, "closed-loop governor state: 0=normal 1=soft 2=hard 3=emergency");
SYSCTL_INT(_hw_thermal, OID_AUTO, soft_dc, CTLFLAG_RD | CTLFLAG_LOCKED, &gov_policy.soft_dc, 0,
    "soft step-down threshold, tenths of a degree C");
SYSCTL_INT(_hw_thermal, OID_AUTO, hard_dc, CTLFLAG_RD | CTLFLAG_LOCKED, &gov_policy.hard_dc, 0,
    "hard clamp threshold, tenths of a degree C");
SYSCTL_INT(_hw_thermal, OID_AUTO, recover_dc, CTLFLAG_RD | CTLFLAG_LOCKED, &gov_policy.recover_dc, 0,
    "hysteresis recovery threshold, tenths of a degree C");
SYSCTL_UINT(_hw_thermal, OID_AUTO, emerg_count, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_th_sysctl_emerg_count), 0, "emergency quiesce guard activation count");
SYSCTL_UINT(_hw_thermal, OID_AUTO, throttle_ticks, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_th_sysctl_throttle_ticks), 0, "ticks spent throttled by closed-loop governor");

/* ---- start and end ------------------------------------------------------------------------------- */

void
hakios_thermal_init(void)
{
	thread_t thread;
	int32_t value;
	const uint32_t *tsens_pa = NULL;
	bool sm8950_fallback = false;
	unsigned mapped_tsens = 0, total_sensors = 0;

	mode = venice_desktop_u32("thermal", 1u);
	bool requested_ro = mode == 1;
	if (mode == 0) {
		return;
	}
	mode = mode > 2 ? 2 : mode;
	this_board = hakios_board();
	sm8950_active = th_is_sm8950(this_board);
	if (this_board != NULL && this_board->thermal.tsens[0] != 0) {
		tsens_pa = this_board->thermal.tsens;
	} else if (sm8950_active) {
		tsens_pa = sm8950_tsens;
		sm8950_fallback = true;
	} else {
		say("thermal: this board's file has no thermal { } (arch/arm64/boot/dts/NAME/board.dts): nothing read\n");
		mode = 0;
		return;
	}
	if (PE_parse_boot_argn("th_floor_pct", &value, sizeof(value)) && value >= 10 && value <= 100) {
		th_floor_pct = (uint32_t)value;
	}
	/* Opt-in closed-loop SCMI governor (strictly default 0; never enabled implicitly). */
	throttle_opt_in = 0u;
	throttle_active = false;
	venice_th_gov_reset(&gov_state);
	gov_policy = (struct venice_th_gov_policy){
		VENICE_TH_GOV_RECOVER_DC,
		VENICE_TH_GOV_SOFT_DC,
		VENICE_TH_GOV_HARD_DC,
		VENICE_TH_GOV_EMERG_DC,
		VENICE_TH_GOV_SOFT_FLOOR_PCT,
		th_floor_pct > VENICE_TH_GOV_SOFT_FLOOR_PCT ? VENICE_TH_GOV_SOFT_FLOOR_PCT : th_floor_pct,
		VENICE_TH_GOV_EMERG_HOLD_TICKS,
	};
	if (PE_parse_boot_argn("thermal_throttle", &value, sizeof(value)) && value != 0) {
		throttle_opt_in = 1u;
		if (PE_parse_boot_argn("th_recover_dc", &value, sizeof(value))) {
			gov_policy.recover_dc = value;
		}
		if (PE_parse_boot_argn("th_soft_dc", &value, sizeof(value))) {
			gov_policy.soft_dc = value;
		}
		if (PE_parse_boot_argn("th_hard_dc", &value, sizeof(value))) {
			gov_policy.hard_dc = value;
		}
		if (!venice_th_gov_policy_valid(&gov_policy)) {
			say("thermal: invalid governor thresholds (%d,%d,%d,%d): using defaults\n",
			    gov_policy.recover_dc, gov_policy.soft_dc, gov_policy.hard_dc, gov_policy.emerg_dc);
			gov_policy = (struct venice_th_gov_policy){
				VENICE_TH_GOV_RECOVER_DC,
				VENICE_TH_GOV_SOFT_DC,
				VENICE_TH_GOV_HARD_DC,
				VENICE_TH_GOV_EMERG_DC,
				VENICE_TH_GOV_SOFT_FLOOR_PCT,
				VENICE_TH_GOV_HARD_FLOOR_PCT,
				VENICE_TH_GOV_EMERG_HOLD_TICKS,
			};
		}
	}
	if ((mode >= 2 || throttle_opt_in != 0u) && this_board->cpufreq.epss == 0) {
		uint32_t found, top;

		/* SCMI: prefer upstream scmi_perf.o; fall back safely on SM8950 when scmi_perf=0 or reversed limits left 0 domains. */
		for (groups = 0; groups < TH_DOMAINS && hakios_scmi_perf_domain(groups, &found, &top); groups++) {
			top_row[groups] = row_now[groups] = top;
			floor_row[groups] = found;
		}
		scmi = groups > 0;
		if (!scmi && sm8950_active) {
			(void)th_scmi_direct_init(this_board);
		}
		if (scmi && throttle_opt_in != 0u) {
			throttle_active = true;
			say("VENICE-THERMAL-GOV: enabled (soft=%d.%dC hard=%d.%dC recover=%d.%dC emerg=%d.%dC domains=%u)\n",
			    gov_policy.soft_dc / 10, gov_policy.soft_dc % 10,
			    gov_policy.hard_dc / 10, gov_policy.hard_dc % 10,
			    gov_policy.recover_dc / 10, gov_policy.recover_dc % 10,
			    gov_policy.emerg_dc / 10, gov_policy.emerg_dc % 10, groups);
		} else if (!scmi) {
			say("thermal: this board's SoC file has no cpufreq { } and SCMI gave no levels (scmi_perf=2): looking only\n");
			mode = 1;
			throttle_active = false;
		}
	}
	th_gov_sync_sysctls();
	if (PE_parse_boot_argn("th_trip", &value, sizeof(value))) {
		policy.trip = value;
	}
	if (PE_parse_boot_argn("th_clear", &value, sizeof(value))) {
		policy.clear = value;
	}
	if (PE_parse_boot_argn("th_critical", &value, sizeof(value))) {
		policy.critical = value;
	}
	if (PE_parse_boot_argn("th_period_ms", &value, sizeof(value)) && value >= 100 && value <= 10000) {
		period_ms = (uint32_t)value;
	}
	if (policy.clear < 0 || policy.clear >= policy.trip || policy.trip >= policy.critical || policy.critical > TH_THRESHOLD_MOST) {
		say("thermal: 0 <= th_clear < th_trip < th_critical <= %d does not hold (%d, %d, %d): the defaults\n",
		    TH_THRESHOLD_MOST, policy.clear, policy.trip, policy.critical);
		policy = (struct th_policy){ 700, 620, 950 };
	}
	in_force = policy;
	for (unsigned c = 0; c < TH_CONTROLLERS; c++) {
		tsens[c] = tsens_pa[c] ? ml_io_map(tsens_pa[c], 0x200) : 0;
		tsens_sensors[c] = tsens[c] != 0 ? (sm8950_fallback || sm8950_active ? sm8950_tsens_sensors[c] : TH_SENSORS) : 0;
		if (tsens[c] != 0) {
			mapped_tsens++;
			total_sensors += tsens_sensors[c];
		}
	}
	most = 0;
	if (scmi) {
		for (unsigned d = 0; d < groups; d++) {
			most = top_row[d] - floor_row[d] > most ? top_row[d] - floor_row[d] : most;
		}
	} else {
		groups = hakios_board_cpu_groups();
	}
	/* (looking only, the groups' registers are read and never written: what the hardware allows, in tell_look) */
	layout = cpufreq_hw_layout(this_board);
	for (unsigned d = 0; d < groups && !scmi && this_board->cpufreq.epss != 0; d++) {
		epss[d] = ml_io_map(cpufreq_hw_domain(this_board, d), cpufreq_hw_map_size(this_board));
		read_table(d);
		if ((rd(epss[d] + layout->enable) & 1) == 0) {
			/* (as board/cpufreq.c leaves it, and Linux: looked at; its floor its row, so that row is never written) */
			say("thermal: group %u: the hardware is not in charge of its clock: looked at, never held back\n", d);
			floor_row[d] = top_row[d];
		}
		if (mode >= 2) {
			most = top_row[d] - floor_row[d] > most ? top_row[d] - floor_row[d] : most;
		}
	}
	{
		char tops[48], floors[48];

		say("thermal: %s (%u TSENS, %u sensors): trip %d.%d C, clear %d.%d C, critical %d.%d C; the groups at rows %s, floors %s%s\n",
		    this_board->name, mapped_tsens, total_sensors, policy.trip / 10, policy.trip % 10, policy.clear / 10,
		    policy.clear % 10, policy.critical / 10, policy.critical % 10, rows_text(top_row, tops, sizeof(tops)),
		    rows_text(floor_row, floors, sizeof(floors)),
		    throttle_active ? " (thermal_throttle=1: closed-loop SCMI)" : (mode >= 2 ? "" : " (thermal=1: looking only)"));
	}
	if (sm8950_active) {
		unsigned which0 = 0, silent0 = 0;
		struct venice_thermal_snapshot snap;
		int32_t t0 = read_hottest_ex(&which0, &silent0, &snap);
		(void)which0;
		(void)silent0;
		hottest = t0;
		say("VENICE-THERMAL: ctrl=%u/7 valid=%u/%u hot=%d(%s@t%u:%u) cpu=%d gpu=%d nsp=%d soc=%d mode=%u\n",
		    mapped_tsens, snap.valid_count, total_sensors, snap.hottest,
		    snap.hottest_name, snap.hottest_ctrl, snap.hottest_sensor,
		    snap.cpu_max, snap.gpu_max, snap.nsp_max, snap.soc_max, mode);
	}
	th_dvfs_layout = th_dvfs_layout_ok(tsens_pa, mapped_tsens, total_sensors, requested_ro);
	__atomic_store_n(&th_leaving, false, __ATOMIC_RELEASE);
	if (kernel_thread_start(th_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "thermal");
		thread_deallocate(thread);
	}
}

/* At the run's end: the groups back where they were found. */
void
hakios_thermal_quiesce(void)
{
	__atomic_store_n(&th_leaving, true, __ATOMIC_RELEASE);
	venice_dvfs_thermal(TH_NONE, 0u, 0, 0u);
	if (mode == 0) {
		return;
	}
	thread_wakeup(&poke);
	/* When quiescing in normal context, wait briefly for th_thread to leave th_scmi_xfer(). */
	if (ml_get_interrupts_enabled()) {
		for (unsigned wait = 0; wait < 200u && __atomic_load_n(&th_thread_running, __ATOMIC_ACQUIRE); wait++) {
			delay_for_interval(1, NSEC_PER_MSEC);
		}
	}
	/* Upstream SCMI: hakios_scmi_perf_quiesce(), called after this, restores found levels.
	 * Direct SM8950 SCMI: restore back to top_row[d] first so cpufreq_quiesce() sees a clean state. */
	if ((!throttle_active && mode < 2) || step == 0) {
		return;
	}
	if (scmi && !scmi_direct) {
		return;
	}
	if (scmi_direct) {
		for (unsigned d = 0; d < groups; d++) {
			if (row_now[d] != top_row[d]) {
				if (th_scmi_set(d, top_row[d], true) == 0) {
					row_now[d] = top_row[d];
				}
			}
		}
		{
			char rows[48];

			say("thermal: at the run's end: direct SCMI domains back at rows %s\n", rows_text(row_now, rows, sizeof(rows)));
		}
		return;
	}
	for (unsigned d = 0; d < TH_DOMAINS; d++) {
		if (epss[d] != 0 && row_now[d] != top_row[d]) {
			wr(epss[d] + layout->perf_state, top_row[d]);
			row_now[d] = top_row[d];
		}
	}
	{
		char rows[48];

		say("thermal: at the run's end: the groups back at rows %s\n", rows_text(top_row, rows, sizeof(rows)));
	}
}

#ifdef HAKIOS_MMIO_TEST
void
hakios_thermal_test_reset(void)
{
	__atomic_store_n(&th_leaving, true, __ATOMIC_RELEASE);
	thread_wakeup(&poke);
	for (unsigned wait = 0; wait < 500 && __atomic_load_n(&th_thread_running, __ATOMIC_ACQUIRE); wait++) {
		assert_wait_timeout(&poke, THREAD_UNINT, 1, NSEC_PER_MSEC);
		thread_block(THREAD_CONTINUE_NULL);
	}
	this_board = NULL;
	mode = 0;
	policy = (struct th_policy){ 700, 620, 950 };
	in_force = policy;
	bzero(tsens, sizeof(tsens));
	bzero(epss, sizeof(epss));
	bzero(tsens_sensors, sizeof(tsens_sensors));
	bzero(top_row, sizeof(top_row));
	bzero(floor_row, sizeof(floor_row));
	bzero(row_now, sizeof(row_now));
	bzero(answered, sizeof(answered));
	groups = 0;
	scmi = false;
	scmi_direct = false;
	th_scmi_shmem = 0;
	th_scmi_mailbox = 0;
	th_scmi_doorbell = 0;
	th_scmi_token = 0;
	th_floor_pct = VENICE_TH_SCMI_DEFAULT_FLOOR_PCT;
	hottest = TH_NONE;
	step = 0;
	most = 0;
	period_ms = PERIOD_MS;
	sm8950_active = false;
	th_dvfs_layout = false;
	th_leaving = false;
	th_thread_running = false;
	throttle_opt_in = 0u;
	throttle_active = false;
	venice_th_gov_reset(&gov_state);
	gov_policy = (struct venice_th_gov_policy){
		VENICE_TH_GOV_RECOVER_DC,
		VENICE_TH_GOV_SOFT_DC,
		VENICE_TH_GOV_HARD_DC,
		VENICE_TH_GOV_EMERG_DC,
		VENICE_TH_GOV_SOFT_FLOOR_PCT,
		VENICE_TH_GOV_HARD_FLOOR_PCT,
		VENICE_TH_GOV_EMERG_HOLD_TICKS,
	};
	g_th_sysctl_throttle = 0u;
	g_th_sysctl_gov_state = 0u;
	g_th_sysctl_emerg_count = 0u;
	g_th_sysctl_throttle_ticks = 0u;
}
#endif
