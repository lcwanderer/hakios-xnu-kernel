/* SPDX-License-Identifier: APSL-2.0 */
/*
 * A phone's buttons -- power, volume up, volume down -- as a source of button records for
 * /dev/hakios-touch (sys/board/input.h). Only with boot-arg buttons=1, on a board that lists
 * "buttons-pmic": where the arbiter is comes from the SoC file (spmi { }), which peripherals the keys
 * are on from the board file (buttons { }).
 *
 * None of the three is a pin of the SoC. They are inputs of two of the power management chips; on
 * the two phones this was written on:
 *   power        KPDPWR_N of the power-on block ("PON") of the PMK8350
 *   volume down  RESIN_N of the same block
 *   volume up    a PMIC GPIO (GPIO6 of a PM7325 or a PM8350 on the first phones), pulled up; the key pulls it low
 * Both chips sit on the SPMI bus (slaves 0 and 1), and the way to that bus is the SoC's "PMIC
 * arbiter": it owns the bus and gives each of the systems on the chip (this one, the modem, the
 * always-on processor, TrustZone...) a set of registers per PMIC peripheral -- a "channel" -- to
 * ask for a transfer with. Reads go through the "observer" channels, which every system has for
 * every peripheral, whoever owns it.
 *
 * THIS DRIVER ONLY READS. Nothing is written to either chip, neither a register of a PMIC nor
 * the configuration of the pin: the PMICs make the phone's supplies, and a wrong write there
 * can switch one off. The firmware reads the same keys itself (volume down and volume up choose
 * between fastboot and recovery) and has left both inputs as they are needed; the driver checks
 * that before it believes them, and where it finds something else it says so and leaves that
 * key alone. The only thing written is the command word that asks the arbiter for a read.
 *
 * What a press is: the PON's "real time status" has a bit per key, set while the key is held
 * (after the block's own debouncing); the GPIO's has the level of the pin. A thread reads the
 * two registers 60 times a second, and a key has changed when two looks in a row say so. A key
 * that reads as held before it has ever been seen released is not believed (a pin that is not
 * what it was taken for must not become a volume key held down for the whole session).
 * No interrupt is used; what one would take is said at the end of this file.
 *
 * The mapping: the phone has what the iPhone X has, whose user space runs here -- a side button
 * and two volume keys, no home button. Power is the side button (HAKIOS_BUTTON_LOCK).
 *
 * The bring-up is made in steps, each said in the log before it is made. Boot-arg
 * buttons_steps=N stops after the first N:
 *   1  map the arbiter and read its version             (the first access to that block)
 *   2  find the channels of the two peripherals         (reads of the arbiter's tables)
 *   3  ask each peripheral what it is                   (the first transfers on the bus)
 *   4  read how the keys' inputs are set up, and what they say now
 *   5  watch them                                       (the default)
 *
 * The power-on block is of either kind Linux's pm8941-pwrkey.c reads: the one split in two of the PMK8350 and
 * after ("generation 3": its half for the operating system, the keys in bits 7 and 6 of its status), or the one of
 * before (the PM8998's and the PM8150's, "generations" 1 and 2: the keys in bits 0 and 1). Which it is, its subtype
 * says at step 3.
 *
 * Register layouts: Linux drivers/spmi/spmi-pmic-arb.c (the arbiter, versions 5 to 8: through board/spmi.h),
 * drivers/input/misc/pm8941-pwrkey.c (every kind of it), drivers/pinctrl/qcom/pinctrl-spmi-gpio.c,
 * drivers/watchdog/pm8916_wdt.c (opt-in PMIC PON watchdog probe/pet via pmic_wdt_probe=1 / pmic_wdt_pet=1),
 * and the phone's own device tree (qcom,spmi@c440000, pon_hlos@1300, gpio_keys).
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include "venice_desktop_defaults.h"
#include <sys/board/input.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "log.h"

/*
 * Every line goes to the loader's log directly as well: without -v the kernel's own messages
 * reach that log only at the end of a run (with the kernel's message buffer), and "bench log"
 * during a run is to show a press when it happens.
 */

extern void hakios_audio_button_step(int step_delta, bool toggle_mute);
extern int venice_screen_sm_event(uint32_t evt);
extern int venice_screen_sm_get_state(uint32_t *state_out, uint32_t *saved_bl_out);

#include "buttons_power_policy.h"

static bool btn_screen_sm_enabled;
static struct btn_power_chord_sm btn_pwr_sm;
static bool buttons_vol_enabled = true;
static bool buttons_mute_chord_latched;
static int buttons_vol_pending_delta;
static unsigned buttons_vol_pending_ticks;
#define VOL_CHORD_GRACE_TICKS   3u      /* 48 ms @ 16 ms poll: catches VOL_UP+VOL_DOWN chord without stepping first */

HAKIOS_DEFINE_SAY(true)
#define printf say

#include "mmio.h"
#include "pdc_v32.h"

/* ---- the PMIC arbiter ---------------------------------------------------------------------------- */

/* Where its blocks are, its registers and one transfer: board/spmi.h, shared with the other drivers of PMICs. */
#include "spmi.h"

static struct hakios_spmi arb;

/*
 * One transfer at a time through the arbiter for this system, whoever asks (the flashlight's
 * driver, bsd/dev/board/torch.c, as well): with two at once the arbiter drops one ("the transfer
 * was dropped"), as Linux never lets happen (one lock for the bus).
 */
static LCK_GRP_DECLARE(spmi_lck_grp, "hakios-spmi");
static LCK_SPIN_DECLARE(spmi_lock, &spmi_lck_grp);

void
hakios_spmi_lock(void)
{
	lck_spin_lock(&spmi_lock);
}

void
hakios_spmi_unlock(void)
{
	lck_spin_unlock(&spmi_lock);
}

struct peripheral {
	const char *    name;
	uint16_t        id;             /* slave << 8 | peripheral: the high byte of its register addresses */
	uint16_t        channel;
	uint32_t        owner;
	bool            found;
	unsigned        unread;         /* the looks in a row whose read of it has failed (up to LET_GO_LOOKS) */
};
/* The board's buttons { }; on both phones so far 0x013 (registers 0x1300 of slave 0) and 0x18d (0x8d00 of slave 1). */
static struct peripheral pon = { .name = "the power-on block" };
static struct peripheral pin = { .name = "volume up's GPIO" };
#define REGISTERS(p)            (((p)->id & 0xffu) << 8)        /* where its registers begin, on its slave */

/* Opt-in PMIC PON watchdog diagnostic probe / fail-closed pet config */
#define PMIC_WDT_PID_PBS        0x008u  /* SID 0, PID 0x08 -> PON_PBS (0x0800) */
#define PMIC_WDT_PID_HLOS       0x013u  /* SID 0, PID 0x13 -> PON_HLOS (0x1300) */
#define PMIC_WDT_REG_PET_DEF    0x57u   /* Default RESET_PET register offset */
#define PMIC_WDT_S2_RESET_EN    0x80u   /* BIT(7) in PON_PMIC_WD_RESET_S2_CTL2 */
#define PMIC_WDT_PET_BIT        0x01u   /* BIT(0) in PON_PMIC_WD_RESET_PET */
#define PMIC_WDT_LO_BASE        0x04u
#define PMIC_WDT_LO_COUNT       22u     /* 0x04..0x19 */
#define PMIC_WDT_HI_BASE        0x40u
#define PMIC_WDT_HI_COUNT       32u     /* 0x40..0x5f */
#define PROBE_T5_TICKS          ((5u * 1000u + POLL_MS - 1u) / POLL_MS)
#define WDT_PET_TICKS           ((10u * 1000u) / POLL_MS)

struct wdt_snap {
	bool    valid;
	uint8_t lo[PMIC_WDT_LO_COUNT];
	uint8_t hi[PMIC_WDT_HI_COUNT];
};

static struct {
	bool              buttons_enabled;
	bool              probe_enabled;
	bool              pet_enabled;
	bool              probe_t5_done;
	bool              pet_armed;
	uint16_t          target_pid;
	uint8_t           pet_reg;
	uint8_t           ctl2_reg;
	vm_offset_t       wr_channel;
	uint32_t          pet_count;
	struct peripheral pbs;
	struct peripheral hlos;
	struct peripheral target;
	struct wdt_snap   snap_pbs;
	struct wdt_snap   snap_hlos;
	struct wdt_snap   snap_target;
} pmic_wdt = {
	.target_pid = PMIC_WDT_PID_PBS,
	.pet_reg    = PMIC_WDT_REG_PET_DEF,
	.ctl2_reg   = PMIC_WDT_REG_PET_DEF - 1u,
	.pbs        = { .name = "PMK8850 PON_PBS", .id = PMIC_WDT_PID_PBS },
	.hlos       = { .name = "PMK8850 PON_HLOS", .id = PMIC_WDT_PID_HLOS },
	.target     = { .name = "PMIC WDT target", .id = PMIC_WDT_PID_PBS },
};

/* How the reads have gone: said once a minute. */
static struct {
	uint64_t reads, failed, total_ns, longest_ns, last_ns;
} bus;

/*
 * Read `count` (1 to 8) registers of a peripheral, from register `reg` on. Returns NULL, or what
 * went wrong.
 */
static const char *
spmi_read(const struct peripheral *p, uint8_t reg, uint8_t *bytes, uint32_t count)
{
	uint64_t start = mach_absolute_time(), taken;
	const char *problem;

	hakios_spmi_lock();
	problem = hakios_spmi_read_arb(&arb, hakios_spmi_observer(&arb, p->channel), reg, bytes, count);
	hakios_spmi_unlock();
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &taken);
	bus.reads++;
	bus.total_ns += taken;
	bus.last_ns = taken;
	if (taken > bus.longest_ns) {
		bus.longest_ns = taken;
	}
	if (problem != NULL) {
		bus.failed++;
	}
	return problem;
}

/*
 * Which channel is that peripheral's. Several can be: one per system that may write to it. As
 * Linux chooses: the first, unless a later one is ours to write through.
 */
static void
find_channel(struct peripheral *p)
{
	p->found = false;
	p->channel = 0;
	p->owner = 0;
	for (uint32_t n = 0; n < arb.channels; n++) {
		uint32_t map = hakios_spmi_channel_map(&arb, n), owner;

		if (map == 0 || SPMI_ID_OF(map) != p->id) {
			continue;
		}
		owner = hakios_spmi_channel_owner(&arb, n);
		printf("buttons: channel %u is %s (%#x); written by system %u%s\n", n, p->name, map, owner,
		    (map & ARB_CHANNEL_INTERRUPTS) ? ", which also gets its interrupts" : "");
		if (!p->found || owner == arb.system) {
			p->found = true;
			p->channel = (uint16_t)n;
			p->owner = owner;
		}
	}
	if (!p->found) {
		printf("buttons: no channel of the arbiter is %s (slave %u, peripheral %#x)\n", p->name, p->id >> 8, p->id & 0xff);
	}
}

static void
wdt_scan_peripheral(struct peripheral *p)
{
	p->found = false;
	p->channel = 0;
	p->owner = 0;
	for (uint32_t n = 0; n < arb.channels; n++) {
		uint32_t map = hakios_spmi_channel_map(&arb, n);
		uint32_t owner;

		if (map == 0 || SPMI_ID_OF(map) != p->id) {
			continue;
		}
		owner = hakios_spmi_channel_owner(&arb, n);
		printf("VENICE-PMIC-WDT: map pid=0x%03x (%s) ch=%u ee=%u our_ee=%u%s\n",
		    (unsigned)p->id, p->name, n, owner, arb.system,
		    (map & ARB_CHANNEL_INTERRUPTS) ? " irq" : "");
		if (!p->found || owner == arb.system) {
			p->found = true;
			p->channel = (uint16_t)n;
			p->owner = owner;
		}
	}
	if (!p->found) {
		printf("VENICE-PMIC-WDT: map pid=0x%03x (%s) none (channels=%u)\n",
		    (unsigned)p->id, p->name, arb.channels);
	}
}

static const char *
wdt_read_range(const struct peripheral *p, uint8_t start_reg, uint8_t *buf, uint32_t count)
{
	uint32_t off = 0;

	while (off < count) {
		uint32_t chunk = count - off;
		const char *problem;

		if (chunk > 8u) {
			chunk = 8u;
		}
		problem = spmi_read(p, (uint8_t)(start_reg + off), buf + off, chunk);
		if (problem != NULL) {
			return problem;
		}
		off += chunk;
	}
	return NULL;
}

static void
wdt_fmt_hex(const uint8_t *buf, uint32_t count, uint32_t group, char *out, size_t cap)
{
	static const char hex[] = "0123456789abcdef";
	size_t pos = 0;

	for (uint32_t i = 0; i < count && pos + 4 < cap; i++) {
		if (i > 0 && group != 0 && (i % group) == 0) {
			out[pos++] = ' ';
		}
		out[pos++] = hex[(buf[i] >> 4) & 0xfu];
		out[pos++] = hex[buf[i] & 0xfu];
	}
	out[pos] = '\0';
}

static void
wdt_log_diffs(uint16_t pid, uint8_t base, const uint8_t *prev, const uint8_t *cur, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++) {
		if (prev[i] != cur[i]) {
			printf("VENICE-PMIC-WDT: diff pid=0x%03x reg=0x%02x %02x->%02x\n",
			    (unsigned)pid, (unsigned)(base + i), (unsigned)prev[i], (unsigned)cur[i]);
		}
	}
}

static void
wdt_probe_one(const char *tag, const struct peripheral *p, struct wdt_snap *prev, bool save_prev)
{
	struct wdt_snap cur;
	const char *problem;
	char lo_hex[64];
	char hi_hex[80];

	if (!p->found) {
		printf("VENICE-PMIC-WDT: %s pid=0x%03x skipped (not mapped)\n", tag, (unsigned)p->id);
		return;
	}
	problem = wdt_read_range(p, PMIC_WDT_LO_BASE, cur.lo, PMIC_WDT_LO_COUNT);
	if (problem != NULL) {
		printf("VENICE-PMIC-WDT: %s pid=0x%03x ch=%u ee=%u err(04..19)=%s\n",
		    tag, (unsigned)p->id, (unsigned)p->channel, p->owner, problem);
		return;
	}
	problem = wdt_read_range(p, PMIC_WDT_HI_BASE, cur.hi, PMIC_WDT_HI_COUNT);
	if (problem != NULL) {
		printf("VENICE-PMIC-WDT: %s pid=0x%03x ch=%u ee=%u err(40..5f)=%s\n",
		    tag, (unsigned)p->id, (unsigned)p->channel, p->owner, problem);
		return;
	}
	wdt_fmt_hex(cur.lo, PMIC_WDT_LO_COUNT, 8u, lo_hex, sizeof(lo_hex));
	wdt_fmt_hex(cur.hi, PMIC_WDT_HI_COUNT, 8u, hi_hex, sizeof(hi_hex));
	printf("VENICE-PMIC-WDT: %s pid=0x%03x ch=%u ee=%u 04..19=[%s]\n",
	    tag, (unsigned)p->id, (unsigned)p->channel, p->owner, lo_hex);
	printf("VENICE-PMIC-WDT: %s pid=0x%03x 40..5f=[%s]\n",
	    tag, (unsigned)p->id, hi_hex);
	if (!save_prev && prev != NULL && prev->valid) {
		wdt_log_diffs(p->id, PMIC_WDT_LO_BASE, prev->lo, cur.lo, PMIC_WDT_LO_COUNT);
		wdt_log_diffs(p->id, PMIC_WDT_HI_BASE, prev->hi, cur.hi, PMIC_WDT_HI_COUNT);
	}
	if (save_prev && prev != NULL) {
		cur.valid = true;
		*prev = cur;
	}
}

static void
wdt_probe_snapshot(const char *tag, bool is_t0)
{
	wdt_probe_one(tag, &pmic_wdt.pbs, &pmic_wdt.snap_pbs, is_t0);
	wdt_probe_one(tag, &pmic_wdt.hlos, &pmic_wdt.snap_hlos, is_t0);
	if (pmic_wdt.target_pid != PMIC_WDT_PID_PBS && pmic_wdt.target_pid != PMIC_WDT_PID_HLOS) {
		wdt_probe_one(tag, &pmic_wdt.target, &pmic_wdt.snap_target, is_t0);
	}
}

static void
wdt_arm_pet(void)
{
	const struct hakios_board *board = hakios_board();
	const char *problem;
	uint8_t id[2] = { 0, 0 };
	uint8_t ctl2 = 0;

	if (!pmic_wdt.pet_enabled) {
		return;
	}
	if (!pmic_wdt.target.found) {
		printf("VENICE-PMIC-WDT: pet refused: pid=0x%03x not found\n", (unsigned)pmic_wdt.target_pid);
		return;
	}
	if (pmic_wdt.target.owner != arb.system) {
		printf("VENICE-PMIC-WDT: pet refused: pid=0x%03x ch=%u ee=%u != sys=%u (fail-closed)\n",
		    (unsigned)pmic_wdt.target_pid, (unsigned)pmic_wdt.target.channel,
		    pmic_wdt.target.owner, arb.system);
		return;
	}
	if (board == NULL || board->spmi.channels == 0) {
		printf("VENICE-PMIC-WDT: pet refused: spmi write channels unmapped\n");
		return;
	}
	problem = spmi_read(&pmic_wdt.target, 0x04, id, 2);
	if (problem != NULL) {
		printf("VENICE-PMIC-WDT: pet refused: pid=0x%03x read type failed: %s\n",
		    (unsigned)pmic_wdt.target_pid, problem);
		return;
	}
	if (id[0] != 0x01u) {
		printf("VENICE-PMIC-WDT: pet refused: pid=0x%03x type=0x%02x != 0x01 (fail-closed)\n",
		    (unsigned)pmic_wdt.target_pid, (unsigned)id[0]);
		return;
	}
	problem = spmi_read(&pmic_wdt.target, pmic_wdt.ctl2_reg, &ctl2, 1);
	if (problem != NULL) {
		printf("VENICE-PMIC-WDT: pet refused: pid=0x%03x read S2_CTL2(0x%02x) failed: %s\n",
		    (unsigned)pmic_wdt.target_pid, (unsigned)pmic_wdt.ctl2_reg, problem);
		return;
	}
	if ((ctl2 & PMIC_WDT_S2_RESET_EN) == 0u) {
		printf("VENICE-PMIC-WDT: pet refused: pid=0x%03x S2_CTL2(0x%02x)=0x%02x BIT(7)=0 (fail-closed)\n",
		    (unsigned)pmic_wdt.target_pid, (unsigned)pmic_wdt.ctl2_reg, (unsigned)ctl2);
		return;
	}
	pmic_wdt.wr_channel = hakios_spmi_map_write(&arb, pmic_wdt.target.channel);
	if (pmic_wdt.wr_channel == 0) {
		printf("VENICE-PMIC-WDT: pet refused: map_write failed for ch=%u\n",
		    (unsigned)pmic_wdt.target.channel);
		return;
	}
	pmic_wdt.pet_armed = true;
	printf("VENICE-PMIC-WDT: pet armed pid=0x%03x ch=%u ee=%u type=0x%02x sub=0x%02x "
	    "ctl2(0x%02x)=0x%02x pet_reg=0x%02x period=10s\n",
	    (unsigned)pmic_wdt.target_pid, (unsigned)pmic_wdt.target.channel, pmic_wdt.target.owner,
	    (unsigned)id[0], (unsigned)id[1], (unsigned)pmic_wdt.ctl2_reg, (unsigned)ctl2,
	    (unsigned)pmic_wdt.pet_reg);
}

static void
wdt_pet_once(void)
{
	const char *problem;

	if (!pmic_wdt.pet_armed || pmic_wdt.wr_channel == 0) {
		return;
	}
	hakios_spmi_lock();
	problem = hakios_spmi_write_arb(&arb, pmic_wdt.wr_channel, pmic_wdt.pet_reg, PMIC_WDT_PET_BIT);
	hakios_spmi_unlock();
	pmic_wdt.pet_count++;
	if (problem != NULL) {
		printf("VENICE-PMIC-WDT: pet #%u FAILED pid=0x%03x ch=%u reg=0x%02x err=%s (disarmed)\n",
		    pmic_wdt.pet_count, (unsigned)pmic_wdt.target_pid,
		    (unsigned)pmic_wdt.target.channel, (unsigned)pmic_wdt.pet_reg, problem);
		pmic_wdt.pet_armed = false;
		return;
	}
	printf("VENICE-PMIC-WDT: pet #%u ok pid=0x%03x ch=%u reg=0x%02x val=0x%02x\n",
	    pmic_wdt.pet_count, (unsigned)pmic_wdt.target_pid,
	    (unsigned)pmic_wdt.target.channel, (unsigned)pmic_wdt.pet_reg, (unsigned)PMIC_WDT_PET_BIT);
}

/* ---- the two peripherals ------------------------------------------------------------------------- */

/* every peripheral of these PMICs */
#define REG_TYPE                0x04
#define REG_SUBTYPE             0x05
#define REG_RT_STATUS           0x10            /* the inputs as they are now */
#define REG_INT_SET_TYPE        0x11            /* interrupts: a bit per input in each of these */
#define REG_INT_POLARITY_HIGH   0x12
#define REG_INT_POLARITY_LOW    0x13
#define REG_INT_ENABLED         0x15
#define REG_INT_LATCHED         0x18
#define REG_INT_PENDING         0x19

/*
 * the power-on block: of the kind that is split in two ("generation 3"), its half for the operating system; or the
 * primary one of before (generations 1 and 2). Its subtype says which, and where the keys are in its status.
 */
#define PON_TYPE                0x01
#define PON_SUBTYPE_PRIMARY     0x01
#define PON_SUBTYPE_GEN2_PRIMARY 0x04
#define PON_SUBTYPE_GEN3_HLOS   0x09
#define PON_GEN3_KPDPWR         0x80            /* in the status and in the interrupt registers */
#define PON_GEN3_RESIN          0x40
#define PON_KPDPWR_BEFORE       0x01            /* generations 1 and 2 */
#define PON_RESIN_BEFORE        0x02
static uint8_t pon_kpdpwr = PON_GEN3_KPDPWR, pon_resin = PON_GEN3_RESIN;   /* (the block's, from step 3) */

/* a GPIO of the low or medium voltage kind */
#define GPIO_TYPE               0x10
#define GPIO_SUBTYPE_LV         0x10
#define GPIO_SUBTYPE_MV_VIN3    0x13            /* 0x10 to 0x15: one layout (pinctrl-spmi-gpio.ko) */
#define GPIO_SUBTYPE_MAX        0x15
#define GPIO_LEVEL              0x01            /* in the status */
#define GPIO_REG_MODE           0x40            /* [1:0]: 0 input, 1 output, 2 both, 3 analog */
#define GPIO_REG_SUPPLY         0x41
#define GPIO_REG_PULL           0x42            /* [2:0]: 0 to 3 up (30, 1.5, 31.5 uA, 1.5 with a boost), 4 down, 5 none */
#define GPIO_REG_ENABLE         0x46            /* [7] */

#define POLL_MS                 16
#define MINUTE_TICKS            (60 * 1000 / POLL_MS)
#define LET_GO_LOOKS            (1000 / POLL_MS)        /* a second of looks without a read: its held keys let go */

static struct button {
	const char *    name;
	uint32_t        record;         /* HAKIOS_BUTTON_* */
	bool            usable;         /* its input is what it was taken for */
	bool            live;           /* it has been seen released */
	bool            last;           /* the look before this one */
	bool            down;           /* as reported */
	uint64_t        since;          /* when it went down */
	uint32_t        presses;
} power = { .name = "power", .record = HAKIOS_BUTTON_LOCK },
    volume_up = { .name = "volume up", .record = HAKIOS_BUTTON_VOLUME_UP },
    volume_down = { .name = "volume down", .record = HAKIOS_BUTTON_VOLUME_DOWN };

/* "12.345 s (08:13:05.918 UTC)": since boot as in the log's own stamps, and as the daemons' lines have it */
static void
now_text(char *text, size_t size, uint64_t now)
{
	clock_sec_t seconds;
	clock_usec_t micro;
	uint64_t up;

	absolutetime_to_nanoseconds(now, &up);
	clock_get_calendar_microtime(&seconds, &micro);
	snprintf(text, size, "%llu.%03llu s (%02u:%02u:%02u.%03u UTC)", up / NSEC_PER_SEC, up / NSEC_PER_MSEC % 1000,
	    (unsigned)(seconds / 3600 % 24), (unsigned)(seconds / 60 % 60), (unsigned)(seconds % 60), (unsigned)(micro / 1000));
}

static void
button_look(struct button *b, bool pressed)
{
	uint64_t now = mach_absolute_time(), held;
	bool steady = pressed == b->last;
	char when[64];

	b->last = pressed;
	if (!b->usable || !steady) {
		return;
	}
	if (!b->live) {
		if (!pressed) {
			b->live = true;
			printf("buttons: %s is released now: believed from here on\n", b->name);
		}
		return;
	}
	if (pressed == b->down) {
		return;
	}
	b->down = pressed;
	now_text(when, sizeof(when), now);
	if (pressed) {
		b->since = now;
		b->presses++;
		printf("buttons: %s PRESSED at %s\n", b->name, when);
	} else {
		held = 0;
		if (now >= b->since) {
			absolutetime_to_nanoseconds(now - b->since, &held);
		}
		printf("buttons: %s released at %s, after %llu ms\n", b->name, when, held / NSEC_PER_MSEC);
	}
	hakios_touch_post(pressed ? HAKIOS_BUTTON_DOWN : HAKIOS_BUTTON_UP, b->record, 0, 0);
	if (b->record == HAKIOS_BUTTON_LOCK) {
		uint32_t vsm_state = BTN_VSM_STATE_ACTIVE;
		bool screen_is_off = false;
		if (btn_screen_sm_enabled && pressed) {
			if (venice_screen_sm_get_state(&vsm_state, NULL) != 0 &&
			    vsm_state != BTN_VSM_STATE_ACTIVE) {
				screen_is_off = true;
			}
		}
		bool vol_active = volume_up.down || volume_down.down ||
		    (pressed && (volume_up.last || volume_down.last));
		enum btn_power_sm_action pwr_act = btn_power_on_power_edge(
		    &btn_pwr_sm, pressed, btn_screen_sm_enabled, screen_is_off,
		    vol_active, !pressed && now >= b->since,
		    !pressed ? (held / NSEC_PER_MSEC) : 0ULL);
		if (btn_pwr_sm.power_chord_latched) {
			buttons_vol_pending_delta = 0;
			buttons_vol_pending_ticks = 0u;
		}
		if (pwr_act == BTN_PWR_ACT_WAKE_ON_DOWN ||
		    pwr_act == BTN_PWR_ACT_SLEEP_ON_TAP) {
			(void)venice_screen_sm_event(BTN_VSM_EVT_POWER_BTN_PRESS);
		} else if (pwr_act == BTN_PWR_ACT_CHORD_CANCEL) {
			(void)venice_screen_sm_event(BTN_VSM_EVT_POWER_CHORD_CANCEL);
		}
	}
	if (b->record == HAKIOS_BUTTON_VOLUME_UP || b->record == HAKIOS_BUTTON_VOLUME_DOWN) {
		bool newly_latched = false;
		bool power_active = power.down || (pressed && power.last);
		bool pwr_chord = btn_power_on_volume_edge(&btn_pwr_sm, pressed,
		    power_active, volume_up.down, volume_down.down, &newly_latched);
		if (newly_latched && btn_screen_sm_enabled) {
			(void)venice_screen_sm_event(BTN_VSM_EVT_POWER_CHORD_CANCEL);
		}
		if (pwr_chord) {
			buttons_vol_pending_delta = 0;
			buttons_vol_pending_ticks = 0u;
			buttons_mute_chord_latched = false;
		} else if (buttons_vol_enabled) {
			if (!volume_up.down && !volume_down.down) {
				/* Quick single tap released before grace expired: flush its step now. */
				if (buttons_vol_pending_delta != 0 && !buttons_mute_chord_latched) {
					int delta = buttons_vol_pending_delta;
					buttons_vol_pending_delta = 0;
					buttons_vol_pending_ticks = 0u;
					hakios_audio_button_step(delta, false);
				}
				buttons_mute_chord_latched = false;
			} else if (pressed) {
				if (volume_up.down && volume_down.down) {
					buttons_vol_pending_delta = 0;
					buttons_vol_pending_ticks = 0u;
					if (!buttons_mute_chord_latched) {
						buttons_mute_chord_latched = true;
						hakios_audio_button_step(0, true);
					}
				} else if (!buttons_mute_chord_latched) {
					buttons_vol_pending_delta = (b->record == HAKIOS_BUTTON_VOLUME_UP) ? +1 : -1;
					buttons_vol_pending_ticks = VOL_CHORD_GRACE_TICKS;
				}
			}
		}
	}
}

static void
buttons_vol_tick(void)
{
	if (!buttons_vol_enabled || buttons_vol_pending_delta == 0) {
		return;
	}
	if (btn_pwr_sm.power_chord_latched || power.down ||
	    buttons_mute_chord_latched || (volume_up.down && volume_down.down)) {
		buttons_vol_pending_delta = 0;
		buttons_vol_pending_ticks = 0u;
		return;
	}
	/* If power or second volume key is physically seen down (debouncing), hold. */
	if (power.last || (volume_up.last && volume_down.last)) {
		return;
	}
	if (buttons_vol_pending_ticks > 0u) {
		buttons_vol_pending_ticks--;
	}
	if (buttons_vol_pending_ticks == 0u) {
		int delta = buttons_vol_pending_delta;
		buttons_vol_pending_delta = 0;
		hakios_audio_button_step(delta, false);
	}
}

/*
 * A look at a peripheral whose read has failed: once its reads have failed for a second in a row, a key of it that
 * was reported held is let go. Nobody can see that key released while its peripheral does not answer, and the
 * driver gives up on the bus only when more than half of all its reads have failed: never while the other
 * peripheral still answers (volume up's GPIO silent, the power-on block read well), and after an hour of good
 * reads only after another hour of failed ones. Darwin kept the side or a volume button held all that time -- a
 * volume run to its end, a side button held into Siri. A key still held when the reads come back is pressed anew
 * (two looks in a row that say so, as any press: what it was is forgotten here).
 */
static void
button_unread(const struct peripheral *p, struct button *b)
{
	if (p->unread < LET_GO_LOOKS || !b->down) {
		return;
	}
	b->down = false;
	b->last = false;
	if (b->record == HAKIOS_BUTTON_VOLUME_UP || b->record == HAKIOS_BUTTON_VOLUME_DOWN) {
		buttons_vol_pending_delta = 0;
		buttons_vol_pending_ticks = 0u;
		if (!volume_up.down && !volume_down.down) {
			buttons_mute_chord_latched = false;
		}
	}
	if (!power.down && !volume_up.down && !volume_down.down) {
		btn_power_chord_sm_reset(&btn_pwr_sm);
	}
	printf("buttons: %s let go: %s has not been read for %u looks in a row\n", b->name, p->name, p->unread);
	hakios_touch_post(HAKIOS_BUTTON_UP, b->record, 0, 0);
}

/*
 * The system's sleep (osfmk/arm64/psci_smp.c psci_smp_sleep_boot_cpu()): the boot processor, the only one left, looks at
 * the power button ten times a second, with no thread and its interrupts off -- a read of the bus, under the bus's spin
 * lock, which no processor that has gone can be holding. A press wakes the system; the poll thread then says it, so that
 * the screen comes on (the press may be over by the time the thread runs again).
 */
bool hakios_buttons_power_down(void);
volatile bool hakios_buttons_woke;

bool
hakios_buttons_power_down(void)
{
	uint8_t status;

	return power.usable && spmi_read(&pon, REG_RT_STATUS, &status, 1) == NULL && (status & pon_kpdpwr) != 0;
}

/*
 * After a wake by the power button: its press reported if it is over already. One that is still held is left to the
 * looks that follow, which report it as any other (reporting it here as well would be a second press: the screen
 * would come on and go off again).
 */
static void
buttons_woken(bool held)
{
	if (!hakios_buttons_woke) {
		return;
	}
	hakios_buttons_woke = false;
	if (held || power.down || !power.live) {
		return;
	}
	printf("buttons: power PRESSED to wake the system (released before it was awake)\n");
	power.presses++;
	hakios_touch_post(HAKIOS_BUTTON_DOWN, power.record, 0, 0);
	hakios_touch_post(HAKIOS_BUTTON_UP, power.record, 0, 0);
	if (btn_screen_sm_enabled) {
		(void)venice_screen_sm_event(BTN_VSM_EVT_POWER_BTN_PRESS);
	}
}

/* One look at both peripherals. */
static void
buttons_poll(void)
{
	static unsigned said;
	const char *problem;
	uint8_t status;

	if (power.usable || volume_down.usable) {
		problem = spmi_read(&pon, REG_RT_STATUS, &status, 1);
		if (problem == NULL) {
			pon.unread = 0;
			buttons_woken((status & pon_kpdpwr) != 0);
			button_look(&power, status & pon_kpdpwr);
			button_look(&volume_down, status & pon_resin);
		} else {
			pon.unread += pon.unread < LET_GO_LOOKS;
			button_unread(&pon, &power);
			button_unread(&pon, &volume_down);
			if (said < 8) {
				said++;
				printf("buttons: reading %s: %s\n", pon.name, problem);
			}
		}
	}
	if (volume_up.usable) {
		problem = spmi_read(&pin, REG_RT_STATUS, &status, 1);
		if (problem == NULL) {
			pin.unread = 0;
			button_look(&volume_up, !(status & GPIO_LEVEL));
		} else {
			pin.unread += pin.unread < LET_GO_LOOKS;
			button_unread(&pin, &volume_up);
			if (said < 8) {
				said++;
				printf("buttons: reading %s: %s\n", pin.name, problem);
			}
		}
	}
	buttons_vol_tick();
}

/* Step 3: is each peripheral what the registers above are those of? */
static bool
identify(const struct peripheral *p, uint8_t type, uint8_t subtype_from, uint8_t subtype_to, uint8_t *subtype)
{
	const char *problem;
	uint8_t is[2];

	if (!p->found) {
		return false;
	}
	printf("buttons: next: read the type of %s through channel %u (2 registers, 0x%02x04)\n", p->name, p->channel, p->id & 0xff);
	problem = spmi_read(p, REG_TYPE, is, 2);
	if (problem != NULL) {
		printf("buttons: %s: %s\n", p->name, problem);
		return false;
	}
	printf("buttons: %s says type %#x, subtype %#x (the read took %llu us)\n", p->name, is[0], is[1], bus.last_ns / 1000);
	if (is[0] != type || is[1] < subtype_from || is[1] > subtype_to) {
		printf("buttons: ... which is not what this driver knows (type %#x, subtype %#x to %#x): left alone\n", type,
		    subtype_from, subtype_to);
		return false;
	}
	if (subtype != NULL) {
		*subtype = is[1];
	}
	return true;
}

/* Step 3 for the power-on block: one of the kinds above, and where its keys are, by its subtype */
static bool
pon_identify(void)
{
	uint8_t subtype;

	if (!identify(&pon, PON_TYPE, PON_SUBTYPE_PRIMARY, PON_SUBTYPE_GEN3_HLOS, &subtype)) {
		return false;
	}
	if (subtype == PON_SUBTYPE_GEN3_HLOS) {
		pon_kpdpwr = PON_GEN3_KPDPWR;
		pon_resin = PON_GEN3_RESIN;
	} else if (subtype == PON_SUBTYPE_PRIMARY || subtype == PON_SUBTYPE_GEN2_PRIMARY) {
		pon_kpdpwr = PON_KPDPWR_BEFORE;
		pon_resin = PON_RESIN_BEFORE;
	} else {
		/*
		 * (a secondary block, or the half that is not the operating system's: no keys there. Subtype 3, a block of
		 * one register Linux's driver also reads, has not been seen on a phone with these PMICs: left alone too.)
		 */
		printf("buttons: ... a power-on block of subtype %#x, which has no keys this driver reads: left alone\n", subtype);
		return false;
	}
	printf("buttons: ... a power-on block of %s: power in bit %u of its status, volume down in bit %u\n",
	    subtype == PON_SUBTYPE_GEN3_HLOS ? "generation 3" : "before generation 3", (unsigned)__builtin_ctz(pon_kpdpwr),
	    (unsigned)__builtin_ctz(pon_resin));
	return true;
}

/* Step 4 for the power-on block: nothing to check but what it says now; its interrupt setup goes to the log. */
static void
pon_inputs(void)
{
	const char *problem;
	uint8_t r[8], more[2];

	printf("buttons: next: read the status and the interrupt setup of %s (registers %#x to %#x)\n", pon.name,
	    REGISTERS(&pon) + 0x10, REGISTERS(&pon) + 0x19);
	problem = spmi_read(&pon, REG_RT_STATUS, r, 8);
	if (problem == NULL) {
		problem = spmi_read(&pon, REG_INT_LATCHED, more, 2);
	}
	if (problem != NULL) {
		printf("buttons: %s: %s\n", pon.name, problem);
		return;
	}
	printf("buttons: power-on block: status %#x (power %s, volume down %s); interrupts: edge %#x, high %#x, low %#x, "
	    "enabled %#x, latched %#x, pending %#x\n", r[0], (r[0] & pon_kpdpwr) ? "HELD" : "released",
	    (r[0] & pon_resin) ? "HELD" : "released", r[REG_INT_SET_TYPE - REG_RT_STATUS], r[REG_INT_POLARITY_HIGH - REG_RT_STATUS],
	    r[REG_INT_POLARITY_LOW - REG_RT_STATUS], r[REG_INT_ENABLED - REG_RT_STATUS], more[0], more[1]);
	power.usable = volume_down.usable = true;
	power.last = r[0] & pon_kpdpwr;
	volume_down.last = r[0] & pon_resin;
}

/* Step 4 for the pin: it is volume up only if it is an input with a pull-up, and switched on. */
static void
pin_input(void)
{
	const char *problem;
	uint8_t c[8], status = 0;
	unsigned mode, pull;

	printf("buttons: next: read the setup and the level of %s (registers %#x to %#x, %#x)\n", pin.name,
	    REGISTERS(&pin) + 0x40, REGISTERS(&pin) + 0x47, REGISTERS(&pin) + 0x10);
	problem = spmi_read(&pin, GPIO_REG_MODE, c, 8);
	if (problem == NULL) {
		problem = spmi_read(&pin, REG_RT_STATUS, &status, 1);
	}
	if (problem != NULL) {
		printf("buttons: %s: %s\n", pin.name, problem);
		return;
	}
	mode = c[0] & 3;
	pull = c[GPIO_REG_PULL - GPIO_REG_MODE] & 7;
	printf("buttons: volume up's pin: mode %u (%s), supply %u, pull %u (%s), %s; registers 0x40.. = %02x %02x %02x %02x %02x %02x "
	    "%02x %02x; level %s\n", mode, mode == 0 ? "input" : mode == 1 ? "output" : mode == 2 ? "input and output" : "analog",
	    c[GPIO_REG_SUPPLY - GPIO_REG_MODE] & 7, pull, pull < 4 ? "up" : pull == 4 ? "down" : "none",
	    (c[GPIO_REG_ENABLE - GPIO_REG_MODE] & 0x80) ? "enabled" : "DISABLED", c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7],
	    (status & GPIO_LEVEL) ? "high (released)" : "LOW (held)");
	if (mode != 0 || pull >= 4 || !(c[GPIO_REG_ENABLE - GPIO_REG_MODE] & 0x80)) {
		printf("buttons: volume up's pin is not an enabled input with a pull-up. Making it one is a write to the PMIC, "
		    "which this driver does not do: volume up is left alone\n");
		return;
	}
	volume_up.usable = true;
	volume_up.last = !(status & GPIO_LEVEL);
}

/* ---- SPMI PMIC Arbiter v8 ee=0 hardware IRQ (opt-in buttons_irq=1, RO audit buttons_irq=2) ----- */
/*
 * Verified from Xiaomi 18 SM8950 vendor_boot-0-merged.dts, spmi-pmic-arb.ko, and qcom-pdc.ko:
 *   - pmic_arbiter @ 0x0c400000 (v8.5, ee=0):
 *       chnls @ 0x0c900000 (stride 0x200):
 *         SPMI_PIC_ACC_ENABLE(apid) = chnls + 0x200 * apid + 0x100  (BIT(0) = enable)
 *         SPMI_PIC_IRQ_STATUS(apid) = chnls + 0x200 * apid + 0x104  (bits [7:0])
 *         SPMI_PIC_IRQ_CLEAR(apid)  = chnls + 0x200 * apid + 0x108  (W1C bits [7:0])
 *   - spmi0_bus @ 0x0c426000:
 *       intr  @ 0x0c8c0000 (size 0x10000):
 *         PMIC_ARB_OWNER_ACC_STATUS(ee, w) = intr + 0x1000 * ee + 4 * w
 *       periph_irq = PDC pin 1 (LEVEL_HIGH) -> GIC SPI 256+1 = 257 -> INTID 289 (edge=false)
 *   - PMK8850 PON Gen3 (0x013, ch=497, ee=0): KPDPWR_N bit 7 (0x80), RESIN_N bit 6 (0x40), both edges
 *   - PMH0110 GPIO13  (0x894, ch=601, ee=0): VOL_UP bit 0 (0x01), both edges
 */
#ifndef BUTTONS_HOST_TEST
#include <kern/sched_prim.h>
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge,
                                       void (*handler)(void *context, uint32_t intid), void *context);
extern void gic_v3_spi_detach(uint32_t intid);
#endif

#define BTN_IRQ_MODE_OFF        0u
#define BTN_IRQ_MODE_ACTIVE     1u
#define BTN_IRQ_MODE_RO         2u

#define BTN_SPMI_PHYS_INTR      0x0c8c0000UL
#define BTN_SPMI_INTR_SIZE      0x00010000UL
#define BTN_SPMI_OWNER_ACC(ee, w) (0x1000UL * (ee) + 4UL * (w))
#define BTN_SPMI_PIC_ENABLE     0x100UL
#define BTN_SPMI_PIC_STATUS     0x104UL
#define BTN_SPMI_PIC_CLEAR      0x108UL
#define BTN_SPMI_PHYS_CHNLS     0x0c900000UL

#define BTN_PDC_PHYS_BASE       PDC_V32_PHYS_BASE
#define BTN_PDC_SIZE            PDC_V32_MMIO_SIZE
#define BTN_SPMI_PDC_PIN        PDC_V32_PIN_BUTTONS
#define BTN_SPMI_GIC_INTID      (32u + 0x100u + BTN_SPMI_PDC_PIN) /* 289 */
#define BTN_PDC_TYPE_LEVEL_HIGH PDC_V32_TYPE_LEVEL_HIGH

#define REG_INT_LATCHED_CLR     0x14u
#define REG_INT_EN_SET          0x15u
#define REG_INT_EN_CLR          0x16u

#define VOL_CHORD_GRACE_MS      (VOL_CHORD_GRACE_TICKS * POLL_MS)

struct btn_irq_periph {
	const struct peripheral *p;
	vm_offset_t wr_ch;
	vm_offset_t pic_ch;
	uint8_t     mask;
	bool        saved;
	bool        armed;
	uint8_t     orig_type;
	uint8_t     orig_pol_hi;
	uint8_t     orig_pol_lo;
	uint8_t     orig_en;
	uint32_t    orig_pic_en;
};

static struct {
	uint32_t mode;
	uint32_t pdc_v32_optin;
	bool     active;
	bool     gic_attached;
	bool     pdc_active;
	bool     quiesce_verified;
	uint32_t pdc_version;
	struct pdc_v32_pin_state pdc_st;
	vm_offset_t intr_va;
	vm_offset_t pdc_va;
	struct btn_irq_periph pon;
	struct btn_irq_periph pin;
	volatile uint32_t pending_bits; /* bit 0 = pon, bit 1 = pin */
	volatile uint32_t hw_cnt;
	volatile uint32_t spur_cnt;
	uint32_t wake_cnt;
	uint32_t wait_event;
	volatile bool leaving;
} btn_irq;

static void
btn_irq_wake(void)
{
#ifndef BUTTONS_HOST_TEST
	thread_wakeup_prim((event_t)&btn_irq.wait_event, FALSE, THREAD_AWAKENED);
#else
	btn_host_irq_wake();
#endif
}

static void
btn_irq_wait_ms(uint32_t timeout_ms)
{
#ifndef BUTTONS_HOST_TEST
	if (timeout_ms == 0u) {
		assert_wait((event_t)&btn_irq.wait_event, THREAD_UNINT);
	} else {
		uint64_t deadline = 0;
		clock_interval_to_deadline(timeout_ms, NSEC_PER_MSEC, &deadline);
		assert_wait_deadline((event_t)&btn_irq.wait_event, THREAD_UNINT, deadline);
	}
	if (__atomic_load_n(&btn_irq.pending_bits, __ATOMIC_ACQUIRE) != 0u ||
	    __atomic_load_n(&btn_irq.leaving, __ATOMIC_ACQUIRE)) {
		clear_wait(current_thread(), THREAD_AWAKENED);
		return;
	}
	thread_block(THREAD_CONTINUE_NULL);
#else
	(void)timeout_ms;
#endif
}

static bool
btn_irq_map_pic(struct btn_irq_periph *bp)
{
	const struct hakios_board *board = hakios_board();
	uint32_t chnls_pa = (board != NULL && board->spmi.channels != 0)
	                    ? board->spmi.channels
	                    : (uint32_t)BTN_SPMI_PHYS_CHNLS;
	if (bp->p == NULL || !bp->p->found) {
		return false;
	}
	if (bp->wr_ch == 0) {
		bp->wr_ch = hakios_spmi_map_write(&arb, bp->p->channel);
	}
	if (bp->pic_ch == 0) {
		bp->pic_ch = ml_io_map((vm_offset_t)chnls_pa + ARB_V8_WRITE_CHANNEL * bp->p->channel,
		                       ARB_V8_WRITE_CHANNEL);
	}
	return bp->wr_ch != 0 && bp->pic_ch != 0;
}

static const char *
btn_spmi_write_byte(const struct btn_irq_periph *bp, uint8_t reg, uint8_t val)
{
	const char *problem;
	hakios_spmi_lock();
	problem = hakios_spmi_write_arb(&arb, bp->wr_ch, reg, val);
	hakios_spmi_unlock();
	return problem;
}

static void
btn_irq_audit_periph(const char *label, const struct peripheral *p, vm_offset_t pic_ch)
{
	uint8_t regs[10] = { 0 };
	uint32_t acc_en = 0, pic_st = 0, owner_acc = 0;
	const char *err = NULL;

	if (p == NULL || !p->found) {
		printf("VENICE-BTN-IRQ-RO: %s missing\n", label);
		return;
	}
	err = spmi_read(p, REG_RT_STATUS, regs, 8);
	if (err == NULL) {
		err = spmi_read(p, REG_INT_LATCHED, &regs[8], 2);
	}
	if (btn_irq.intr_va != 0) {
		owner_acc = rd(btn_irq.intr_va + BTN_SPMI_OWNER_ACC(arb.system, p->channel / 32u));
	}
	if (pic_ch != 0) {
		acc_en = rd(pic_ch + BTN_SPMI_PIC_ENABLE);
		pic_st = rd(pic_ch + BTN_SPMI_PIC_STATUS);
	}
	printf("VENICE-BTN-IRQ-RO: %s ch=%u ee=%u acc_w=0x%x(bit=%u) pic_en=0x%x pic_st=0x%x "
	    "rt=0x%02x type=0x%02x hi=0x%02x lo=0x%02x en=0x%02x lat=0x%02x pend=0x%02x err=%s\n",
	    label, (unsigned)p->channel, p->owner,
	    owner_acc, (owner_acc >> (p->channel % 32u)) & 1u,
	    acc_en, pic_st,
	    regs[0], regs[1], regs[2], regs[3], regs[5], regs[8], regs[9],
	    err != NULL ? err : "ok");
}

static void
btn_irq_audit_ro(void)
{
	uint32_t pdc_ver = 0u, pdc_cfg = 0u;
	bool pdc_ok = false;

	if (btn_irq.intr_va == 0) {
		btn_irq.intr_va = ml_io_map(BTN_SPMI_PHYS_INTR, BTN_SPMI_INTR_SIZE);
	}
	if (btn_irq.pdc_v32_optin != 0u && btn_irq.pdc_va == 0) {
		btn_irq.pdc_va = ml_io_map(BTN_PDC_PHYS_BASE, BTN_PDC_SIZE);
	}
	if (btn_irq.pdc_va != 0) {
		pdc_ok = pdc_v32_is_supported(btn_irq.pdc_va, &pdc_ver);
		if (pdc_ok) {
			(void)pdc_v32_read_pin_cfg(btn_irq.pdc_va, BTN_SPMI_PDC_PIN, &pdc_cfg);
		}
	}
	printf("VENICE-BTN-IRQ-RO: intid=%u pdc_pin=%u pdc_v32=%u pdc_ok=%u pdc_ver=0x%x pdc_cfg=0x%x(en=%u) ver=0x%x ee=%u\n",
	    BTN_SPMI_GIC_INTID, BTN_SPMI_PDC_PIN,
	    btn_irq.pdc_v32_optin, pdc_ok ? 1u : 0u, pdc_ver,
	    pdc_cfg, (pdc_cfg & PDC_V32_IRQ_ENABLE_BIT) ? 1u : 0u,
	    arb.version, arb.system);
	if (pon.found) {
		btn_irq.pon.p = &pon;
		(void)btn_irq_map_pic(&btn_irq.pon);
		btn_irq_audit_periph("pon", &pon, btn_irq.pon.pic_ch);
	}
	if (pin.found) {
		btn_irq.pin.p = &pin;
		(void)btn_irq_map_pic(&btn_irq.pin);
		btn_irq_audit_periph("vol_up", &pin, btn_irq.pin.pic_ch);
	}
}

static bool
btn_irq_arm_periph(struct btn_irq_periph *bp, const struct peripheral *p, uint8_t mask)
{
	uint8_t r[6] = { 0 };
	const char *err;

	bp->p = p;
	bp->mask = mask;
	bp->armed = false;
	if (p == NULL || !p->found || p->owner != arb.system || mask == 0u) {
		return false;
	}
	if (!btn_irq_map_pic(bp)) {
		return false;
	}
	err = spmi_read(p, REG_INT_SET_TYPE, r, 6);
	if (err != NULL) {
		return false;
	}
	bp->orig_type   = r[0];
	bp->orig_pol_hi = r[1];
	bp->orig_pol_lo = r[2];
	bp->orig_en     = r[4];
	bp->orig_pic_en = rd(bp->pic_ch + BTN_SPMI_PIC_ENABLE);
	bp->saved = true;

	/* Mask in arbiter first, clear stale status, then configure both-edges on our bits only. */
	wr(bp->pic_ch + BTN_SPMI_PIC_ENABLE, bp->orig_pic_en & ~1u);
	wr(bp->pic_ch + BTN_SPMI_PIC_CLEAR, (uint32_t)mask);

	if (btn_spmi_write_byte(bp, REG_INT_EN_CLR, mask) != NULL ||
	    btn_spmi_write_byte(bp, REG_INT_LATCHED_CLR, mask) != NULL ||
	    btn_spmi_write_byte(bp, REG_INT_SET_TYPE, (uint8_t)(bp->orig_type | mask)) != NULL ||
	    btn_spmi_write_byte(bp, REG_INT_POLARITY_HIGH, (uint8_t)(bp->orig_pol_hi | mask)) != NULL ||
	    btn_spmi_write_byte(bp, REG_INT_POLARITY_LOW, (uint8_t)(bp->orig_pol_lo | mask)) != NULL ||
	    btn_spmi_write_byte(bp, REG_INT_EN_SET, mask) != NULL) {
		/* Best-effort immediate rollback on write failure */
		(void)btn_spmi_write_byte(bp, REG_INT_EN_CLR, mask);
		(void)btn_spmi_write_byte(bp, REG_INT_SET_TYPE, bp->orig_type);
		(void)btn_spmi_write_byte(bp, REG_INT_POLARITY_HIGH, bp->orig_pol_hi);
		(void)btn_spmi_write_byte(bp, REG_INT_POLARITY_LOW, bp->orig_pol_lo);
		if ((bp->orig_en & mask) != 0u) {
			(void)btn_spmi_write_byte(bp, REG_INT_EN_SET, (uint8_t)(bp->orig_en & mask));
		}
		wr(bp->pic_ch + BTN_SPMI_PIC_ENABLE, bp->orig_pic_en);
		bp->saved = false;
		return false;
	}
	bp->armed = true;
	return true;
}

static void
btn_irq_restore_periph(struct btn_irq_periph *bp)
{
	if (!bp->saved) {
		return;
	}
	if (bp->pic_ch != 0) {
		wr(bp->pic_ch + BTN_SPMI_PIC_ENABLE, 0u);
		wr(bp->pic_ch + BTN_SPMI_PIC_CLEAR, (uint32_t)bp->mask);
	}
	if (bp->wr_ch != 0) {
		(void)btn_spmi_write_byte(bp, REG_INT_EN_CLR, bp->mask);
		(void)btn_spmi_write_byte(bp, REG_INT_LATCHED_CLR, bp->mask);
		(void)btn_spmi_write_byte(bp, REG_INT_SET_TYPE, bp->orig_type);
		(void)btn_spmi_write_byte(bp, REG_INT_POLARITY_HIGH, bp->orig_pol_hi);
		(void)btn_spmi_write_byte(bp, REG_INT_POLARITY_LOW, bp->orig_pol_lo);
		if ((bp->orig_en & bp->mask) != 0u) {
			(void)btn_spmi_write_byte(bp, REG_INT_EN_SET, (uint8_t)(bp->orig_en & bp->mask));
		}
	}
	if (bp->pic_ch != 0) {
		wr(bp->pic_ch + BTN_SPMI_PIC_ENABLE, bp->orig_pic_en);
	}
	bp->armed = false;
	bp->saved = false;
}

/*
 * Fast hard-IRQ handler: NO SPMI bus transactions here!
 * Checks OWNER_ACC_STATUS(ee=0) and SPMI_PIC_IRQ_STATUS for our two button channels,
 * masks only our asserted channel in SPMI_PIC_ACC_ENABLE to prevent level storms,
 * and wakes buttons_thread to read RT_STATUS and re-arm.
 */
static void
buttons_spmi_isr(void *ctx, uint32_t intid)
{
	uint32_t hit = 0u;
	(void)ctx;
	(void)intid;

	if (__atomic_load_n(&btn_irq.leaving, __ATOMIC_ACQUIRE) || btn_irq.intr_va == 0) {
		return;
	}
	if (btn_irq.pon.armed && btn_irq.pon.p != NULL) {
		uint32_t ch = btn_irq.pon.p->channel;
		uint32_t acc = rd(btn_irq.intr_va + BTN_SPMI_OWNER_ACC(arb.system, ch / 32u));
		if ((acc & (1u << (ch % 32u))) != 0u) {
			uint32_t pst = rd(btn_irq.pon.pic_ch + BTN_SPMI_PIC_STATUS);
			if ((pst & (uint32_t)btn_irq.pon.mask) != 0u) {
				wr(btn_irq.pon.pic_ch + BTN_SPMI_PIC_ENABLE, 0u);
				hit |= 1u;
			}
		}
	}
	if (btn_irq.pin.armed && btn_irq.pin.p != NULL) {
		uint32_t ch = btn_irq.pin.p->channel;
		uint32_t acc = rd(btn_irq.intr_va + BTN_SPMI_OWNER_ACC(arb.system, ch / 32u));
		if ((acc & (1u << (ch % 32u))) != 0u) {
			uint32_t pst = rd(btn_irq.pin.pic_ch + BTN_SPMI_PIC_STATUS);
			if ((pst & (uint32_t)btn_irq.pin.mask) != 0u) {
				wr(btn_irq.pin.pic_ch + BTN_SPMI_PIC_ENABLE, 0u);
				hit |= 2u;
			}
		}
	}
	if (hit == 0u) {
		__atomic_fetch_add(&btn_irq.spur_cnt, 1u, __ATOMIC_RELAXED);
		return;
	}
	__atomic_fetch_add(&btn_irq.hw_cnt, 1u, __ATOMIC_RELAXED);
	__atomic_fetch_or(&btn_irq.pending_bits, hit, __ATOMIC_RELEASE);
	btn_irq_wake();
}

/* Single-edge commit helper for IRQ mode (hardware already debounced press/release). */
static void
button_irq_edge(struct button *b, bool pressed)
{
	b->last = pressed;
	button_look(b, pressed);
}

static void
btn_irq_service_pending(void)
{
	uint32_t bits = __atomic_exchange_n(&btn_irq.pending_bits, 0u, __ATOMIC_ACQ_REL);
	uint8_t status = 0;

	if ((bits & 1u) != 0u && btn_irq.pon.armed) {
		wr(btn_irq.pon.pic_ch + BTN_SPMI_PIC_CLEAR, (uint32_t)btn_irq.pon.mask);
		(void)btn_spmi_write_byte(&btn_irq.pon, REG_INT_LATCHED_CLR, btn_irq.pon.mask);
		if (spmi_read(&pon, REG_RT_STATUS, &status, 1) == NULL) {
			pon.unread = 0;
			buttons_woken((status & pon_kpdpwr) != 0);
			button_irq_edge(&power, (status & pon_kpdpwr) != 0);
			button_irq_edge(&volume_down, (status & pon_resin) != 0);
		}
		if (!__atomic_load_n(&btn_irq.leaving, __ATOMIC_ACQUIRE)) {
			wr(btn_irq.pon.pic_ch + BTN_SPMI_PIC_ENABLE, 1u);
		}
	}
	if ((bits & 2u) != 0u && btn_irq.pin.armed) {
		wr(btn_irq.pin.pic_ch + BTN_SPMI_PIC_CLEAR, (uint32_t)btn_irq.pin.mask);
		(void)btn_spmi_write_byte(&btn_irq.pin, REG_INT_LATCHED_CLR, btn_irq.pin.mask);
		if (spmi_read(&pin, REG_RT_STATUS, &status, 1) == NULL) {
			pin.unread = 0;
			button_irq_edge(&volume_up, !(status & GPIO_LEVEL));
		}
		if (!__atomic_load_n(&btn_irq.leaving, __ATOMIC_ACQUIRE)) {
			wr(btn_irq.pin.pic_ch + BTN_SPMI_PIC_ENABLE, 1u);
		}
	}
	if (bits != 0u) {
		btn_irq.wake_cnt++;
	}
}

static bool
btn_irq_setup(void)
{
	uint8_t pon_mask = 0u;
	bool pon_ok = false, pin_ok = false;

	btn_irq.active = false;
	if (btn_irq.mode == BTN_IRQ_MODE_OFF) {
		return false;
	}
	if (arb.version < ARB_VERSION_8 || arb.system != 0u) {
		printf("VENICE-BTN-IRQ: skipped (ver=0x%x ee=%u requires v8 ee=0)\n", arb.version, arb.system);
		return false;
	}
	btn_irq.intr_va = ml_io_map(BTN_SPMI_PHYS_INTR, BTN_SPMI_INTR_SIZE);
	btn_irq.pdc_va  = (btn_irq.pdc_v32_optin != 0u) ? ml_io_map(BTN_PDC_PHYS_BASE, BTN_PDC_SIZE) : 0;
	btn_irq.pdc_active = false;
	btn_irq.pdc_version = 0u;
	btn_irq.pdc_st = (struct pdc_v32_pin_state){ 0 };
	if (btn_irq.intr_va == 0) {
		printf("VENICE-BTN-IRQ: skipped (intr map failed)\n");
		return false;
	}
	if (btn_irq.mode == BTN_IRQ_MODE_RO) {
		btn_irq_audit_ro();
		return false;
	}
	if (power.usable || volume_down.usable) {
		if (power.usable) {
			pon_mask |= pon_kpdpwr;
		}
		if (volume_down.usable) {
			pon_mask |= pon_resin;
		}
		pon_ok = btn_irq_arm_periph(&btn_irq.pon, &pon, pon_mask);
	}
	if (!pon_ok) {
		printf("VENICE-BTN-IRQ: PON arm failed -> polling fallback\n");
		return false;
	}
	if (volume_up.usable) {
		pin_ok = btn_irq_arm_periph(&btn_irq.pin, &pin, GPIO_LEVEL);
		if (!pin_ok) {
			/* Fail-closed: if GPIO13 isn't owned/writable, roll back PON and poll cleanly. */
			btn_irq_restore_periph(&btn_irq.pon);
			printf("VENICE-BTN-IRQ: GPIO13 arm failed -> polling fallback\n");
			return false;
		}
	}

	/*
	 * Opt-in PDC v3.2+ configuration (pdc_v32=1 only):
	 * Checks readl(base + 0x1000) >= 0x30200 and programs ONLY 0x110 + pin*4 (BIT(3) enable).
	 * NEVER touches legacy bank offsets < 0x110 (XPU-protected on SM8950, caused r1029 reset).
	 */
	if (btn_irq.pdc_v32_optin != 0u && btn_irq.pdc_va != 0) {
		if (!pdc_v32_is_supported(btn_irq.pdc_va, &btn_irq.pdc_version)) {
			printf("VENICE-BTN-PDC: skipped (ver=0x%x requires >= 0x%x)\n",
			    btn_irq.pdc_version, PDC_V32_MIN_VERSION);
		} else if (!pdc_v32_prepare_pin(btn_irq.pdc_va, BTN_SPMI_PDC_PIN,
		                                BTN_PDC_TYPE_LEVEL_HIGH, &btn_irq.pdc_st)) {
			printf("VENICE-BTN-PDC: prepare failed for pin=%u\n", BTN_SPMI_PDC_PIN);
		} else {
			btn_irq.pdc_active = true;
		}
	}

	if (gic_v3_spi_attach(BTN_SPMI_GIC_INTID, false, buttons_spmi_isr, NULL) != KERN_SUCCESS) {
		if (btn_irq.pdc_active && btn_irq.pdc_va != 0) {
			uint32_t rb = 0u;
			(void)pdc_v32_restore_pin(btn_irq.pdc_va, &btn_irq.pdc_st, &rb);
			btn_irq.pdc_active = false;
		}
		btn_irq_restore_periph(&btn_irq.pin);
		btn_irq_restore_periph(&btn_irq.pon);
		printf("VENICE-BTN-IRQ: GIC SPI %u attach failed -> polling fallback\n", BTN_SPMI_GIC_INTID);
		return false;
	}
	btn_irq.gic_attached = true;
	if (btn_irq.pdc_active && btn_irq.pdc_va != 0) {
		(void)pdc_v32_enable_pin(btn_irq.pdc_va, &btn_irq.pdc_st);
	}
	wr(btn_irq.pon.pic_ch + BTN_SPMI_PIC_ENABLE, 1u);
	if (pin_ok) {
		wr(btn_irq.pin.pic_ch + BTN_SPMI_PIC_ENABLE, 1u);
	}
	btn_irq.active = true;
	printf("VENICE-BTN-IRQ: armed intid=%u pdc_pin=%u pon=(ch=%u,mask=0x%02x) vol_up=(%s,ch=%u) idle_poll=0\n",
	    BTN_SPMI_GIC_INTID, BTN_SPMI_PDC_PIN,
	    (unsigned)pon.channel, (unsigned)pon_mask,
	    pin_ok ? "irq" : "none", (unsigned)pin.channel);
	return true;
}

static void
btn_irq_teardown(void)
{
	uint8_t rb_pon_en = 0;
	uint32_t rb_pic_en = 0;
	uint32_t rb_pdc_cfg = 0, exp_pdc_cfg = 0;
	bool pdc_ok = true;
	bool verified = false;

	if (!btn_irq.gic_attached && !btn_irq.pon.saved && !btn_irq.pin.saved && !btn_irq.pdc_active) {
		return;
	}
	if (btn_irq.pon.pic_ch != 0) {
		wr(btn_irq.pon.pic_ch + BTN_SPMI_PIC_ENABLE, 0u);
	}
	if (btn_irq.pin.pic_ch != 0) {
		wr(btn_irq.pin.pic_ch + BTN_SPMI_PIC_ENABLE, 0u);
	}
	if (btn_irq.pdc_active && btn_irq.pdc_va != 0) {
		(void)pdc_v32_disable_pin(btn_irq.pdc_va, &btn_irq.pdc_st);
	}
	if (btn_irq.gic_attached) {
		gic_v3_spi_detach(BTN_SPMI_GIC_INTID);
		btn_irq.gic_attached = false;
	}
	if (btn_irq.pdc_active && btn_irq.pdc_va != 0) {
		exp_pdc_cfg = btn_irq.pdc_st.orig_cfg;
		pdc_ok = pdc_v32_restore_pin(btn_irq.pdc_va, &btn_irq.pdc_st, &rb_pdc_cfg);
		btn_irq.pdc_active = false;
	}
	uint8_t expected_pon_en = btn_irq.pon.orig_en;
	uint32_t expected_pic_en = btn_irq.pon.orig_pic_en;
	bool had_pon = btn_irq.pon.saved;
	btn_irq_restore_periph(&btn_irq.pin);
	btn_irq_restore_periph(&btn_irq.pon);
	btn_irq.active = false;

	if (had_pon && btn_irq.pon.p != NULL && btn_irq.pon.pic_ch != 0) {
		rb_pic_en = rd(btn_irq.pon.pic_ch + BTN_SPMI_PIC_ENABLE);
		if (spmi_read(btn_irq.pon.p, REG_INT_EN_SET, &rb_pon_en, 1) == NULL) {
			verified = (rb_pon_en == expected_pon_en) && (rb_pic_en == expected_pic_en) && pdc_ok;
		}
	} else {
		verified = pdc_ok;
	}
	btn_irq.quiesce_verified = verified;
	printf("VENICE-BTN-IRQ-QUIESCE: verified=%u pon_en=0x%02x(exp=0x%02x) pic_en=0x%x(exp=0x%x) pdc_ok=%u pdc_cfg=0x%x(exp=0x%x) hw=%u spur=%u wake=%u\n",
	    verified ? 1u : 0u, rb_pon_en, expected_pon_en, rb_pic_en, expected_pic_en,
	    pdc_ok ? 1u : 0u, rb_pdc_cfg, exp_pdc_cfg,
	    __atomic_load_n(&btn_irq.hw_cnt, __ATOMIC_RELAXED),
	    __atomic_load_n(&btn_irq.spur_cnt, __ATOMIC_RELAXED),
	    btn_irq.wake_cnt);
}

static void
say_summary(void)
{
	printf("buttons: so far %u presses of power, %u of volume up, %u of volume down; now%s%s%s%s; %llu reads of the bus, "
	    "%llu us each (the longest %llu), %llu failed\n", power.presses, volume_up.presses, volume_down.presses,
	    power.down ? " power" : "", volume_up.down ? " volume-up" : "", volume_down.down ? " volume-down" : "",
	    (power.down || volume_up.down || volume_down.down) ? " held" : " none held", bus.reads,
	    bus.reads ? bus.total_ns / bus.reads / 1000 : 0, bus.longest_ns / 1000, bus.failed);
}

static void
buttons_thread(void *parameter, __unused wait_result_t result)
{
	const struct hakios_board *board = hakios_board();
	uint32_t steps = (uint32_t)(uintptr_t)parameter;
	bool known, pon_known = false, pin_known = false;
	bool need_wdt = pmic_wdt.probe_enabled || pmic_wdt.pet_enabled;
	uint64_t t0_abs = mach_absolute_time();

	printf("buttons: step 1: map the PMIC arbiter (%#x, %#x, %#x) and read its version\n", board->spmi.core, board->spmi.cnfg,
	    board->spmi.observer);
	known = hakios_spmi_map(&arb);
	printf("buttons: PMIC arbiter version %#x, %u channels\n", arb.version, arb.channels);
	if (!known) {
		printf("buttons: this driver knows versions 5, 7 and 8 of the arbiter only: no buttons\n");
		goto out;
	}
	if (steps < 2) {
		goto out;
	}

	if (pmic_wdt.buttons_enabled) {
		printf("buttons: step 2: look through the arbiter's table for the channels of the two peripherals\n");
		find_channel(&pon);
		find_channel(&pin);
	}
	if (need_wdt) {
		wdt_scan_peripheral(&pmic_wdt.pbs);
		wdt_scan_peripheral(&pmic_wdt.hlos);
		if (pmic_wdt.target_pid != PMIC_WDT_PID_PBS && pmic_wdt.target_pid != PMIC_WDT_PID_HLOS) {
			wdt_scan_peripheral(&pmic_wdt.target);
		} else {
			pmic_wdt.target = (pmic_wdt.target_pid == PMIC_WDT_PID_HLOS) ? pmic_wdt.hlos : pmic_wdt.pbs;
			pmic_wdt.target.id = pmic_wdt.target_pid;
		}
	}
	if (steps < 3) {
		goto out;
	}

	if (pmic_wdt.probe_enabled) {
		wdt_probe_snapshot("t0", true);
	}

	if (pmic_wdt.buttons_enabled) {
		printf("buttons: step 3: the first transfers on the SPMI bus\n");
		pon_known = pon_identify();
		pin_known = identify(&pin, GPIO_TYPE, GPIO_SUBTYPE_LV, GPIO_SUBTYPE_MAX, NULL);
	}
	if (steps < 4) {
		goto out;
	}

	if (pmic_wdt.buttons_enabled) {
		printf("buttons: step 4: how the keys' inputs are set up\n");
		if (pon_known) {
			pon_inputs();
		}
		if (pin_known) {
			pin_input();
		}
		if (!power.usable && !volume_up.usable && !need_wdt) {
			printf("buttons: nothing that can be read: no buttons\n");
			goto out;
		}
		if (power.last || volume_down.last || volume_up.last) {
			printf("buttons: a key reads as held before anything was watched:%s%s%s. It is not reported until it has been "
			    "seen released\n", power.last ? " power" : "", volume_up.last ? " volume-up" : "",
			    volume_down.last ? " volume-down" : "");
		}
		/* (a key that is released now is believed at once) */
		power.live = power.usable && !power.last;
		volume_down.live = volume_down.usable && !volume_down.last;
		volume_up.live = volume_up.usable && !volume_up.last;
	}
	if (steps < 5) {
		goto out;
	}

	if (pmic_wdt.pet_enabled) {
		wdt_arm_pet();
	}
	if (!power.usable && !volume_up.usable && !pmic_wdt.pet_armed && !pmic_wdt.probe_enabled) {
		goto out;
	}

	if (pmic_wdt.buttons_enabled && btn_irq.mode != BTN_IRQ_MODE_OFF) {
		(void)btn_irq_setup();
	}
	if (pmic_wdt.buttons_enabled) {
		if (btn_irq.active) {
			printf("buttons: step 5: watching%s%s%s via SPMI ee=0 IRQ (intid=%u, 0 idle polls): power is the side button\n",
			    power.usable ? " power" : "", volume_up.usable ? " volume-up" : "",
			    volume_down.usable ? " volume-down" : "", BTN_SPMI_GIC_INTID);
		} else {
			printf("buttons: step 5: watching%s%s%s, every %u ms: power is the side button\n",
			    power.usable ? " power" : "", volume_up.usable ? " volume-up" : "",
			    volume_down.usable ? " volume-down" : "", POLL_MS);
		}
	}
	for (unsigned tick = 1; !__atomic_load_n(&btn_irq.leaving, __ATOMIC_ACQUIRE); tick++) {
		if (pmic_wdt.buttons_enabled && btn_irq.active) {
			static uint64_t vol_pending_since_ns;
			int prev_delta = buttons_vol_pending_delta;
			btn_irq_service_pending();
			uint64_t now_ns = 0;
			absolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
			if (buttons_vol_pending_delta != 0) {
				if (prev_delta == 0) {
					vol_pending_since_ns = now_ns;
				} else if (now_ns >= vol_pending_since_ns &&
				           (now_ns - vol_pending_since_ns) >= (uint64_t)VOL_CHORD_GRACE_MS * NSEC_PER_MSEC) {
					int delta = buttons_vol_pending_delta;
					buttons_vol_pending_delta = 0;
					buttons_vol_pending_ticks = 0u;
					hakios_audio_button_step(delta, false);
				}
			} else {
				vol_pending_since_ns = 0;
			}
			if (pmic_wdt.probe_enabled && !pmic_wdt.probe_t5_done) {
				uint64_t elapsed_ns = 0;
				absolutetime_to_nanoseconds(mach_absolute_time() - t0_abs, &elapsed_ns);
				if (elapsed_ns >= 5000000000ULL) {
					pmic_wdt.probe_t5_done = true;
					wdt_probe_snapshot("t5", false);
				}
			}
			if (pmic_wdt.pet_armed) {
				wdt_pet_once();
			}
			uint32_t wait_ms = 0u;
			if (buttons_vol_pending_delta != 0) {
				uint64_t spent_ms = (now_ns >= vol_pending_since_ns)
				                    ? (now_ns - vol_pending_since_ns) / NSEC_PER_MSEC : 0u;
				wait_ms = (spent_ms < VOL_CHORD_GRACE_MS)
				          ? (uint32_t)(VOL_CHORD_GRACE_MS - spent_ms) : 1u;
			} else if (pmic_wdt.pet_armed) {
				wait_ms = 10000u;
			} else if (pmic_wdt.probe_enabled && !pmic_wdt.probe_t5_done) {
				wait_ms = 5000u;
			}
			btn_irq_wait_ms(wait_ms);
			continue;
		}
		if (pmic_wdt.buttons_enabled) {
			buttons_poll();
			/* once early on as well: a short run is to say what the reads cost too */
			if (tick % MINUTE_TICKS == 0 || tick == 10 * 1000 / POLL_MS) {
				say_summary();
			}
			if (bus.failed >= 1000 && bus.failed * 2 > bus.reads) {
				printf("buttons: more than half of %llu reads have failed: giving up\n", bus.reads);
				/* a key that was held when the reads stopped is let go: nobody will see it released any more, and Darwin
				 * would keep the side or volume button held for the rest of the run */
				struct button *keys[] = { &power, &volume_down, &volume_up };
				for (unsigned k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
					if (keys[k]->down) {
						keys[k]->down = false;
						printf("buttons: %s let go: it was held when the reads stopped\n", keys[k]->name);
						hakios_touch_post(HAKIOS_BUTTON_UP, keys[k]->record, 0, 0);
					}
				}
				if (!pmic_wdt.pet_armed && (!pmic_wdt.probe_enabled || pmic_wdt.probe_t5_done)) {
					break;
				}
			}
		}
		if (pmic_wdt.probe_enabled && !pmic_wdt.probe_t5_done) {
			uint64_t elapsed_ns = 0;
			absolutetime_to_nanoseconds(mach_absolute_time() - t0_abs, &elapsed_ns);
			if (tick >= PROBE_T5_TICKS || elapsed_ns >= 5000000000ULL) {
				pmic_wdt.probe_t5_done = true;
				wdt_probe_snapshot("t5", false);
				if (!pmic_wdt.buttons_enabled && !pmic_wdt.pet_armed) {
					break;
				}
			}
		}
		if (pmic_wdt.pet_armed && (tick == 1 || (tick % WDT_PET_TICKS) == 0)) {
			wdt_pet_once();
		}
		delay_for_interval(POLL_MS, NSEC_PER_MSEC);
	}
out:
	btn_irq_teardown();
	if (steps < 5) {
		printf("buttons: stopping here (buttons_steps=%u)\n", steps);
	}
	thread_terminate(current_thread());
}

void
hakios_buttons_init(void)
{
	const struct hakios_board *board = hakios_board();
	uint32_t enabled = 0, wdt_probe = 0, wdt_pet = 0, arg = 0, steps = 5, vol_arg = 1, screen_sm_arg = 0;
	thread_t thread;

	/* Strictly gated by boot-arg buttons=1 or opt-in pmic_wdt_probe=1 / pmic_wdt_pet=1 (default 0). */
	enabled = venice_desktop_u32("buttons", 1u);
	(void)PE_parse_boot_argn("venice_screen_sm", &screen_sm_arg, sizeof(screen_sm_arg));
	btn_screen_sm_enabled = (screen_sm_arg != 0u);
	(void)PE_parse_boot_argn("buttons_irq", &btn_irq.mode, sizeof(btn_irq.mode));
	if (btn_irq.mode > BTN_IRQ_MODE_RO) {
		btn_irq.mode = BTN_IRQ_MODE_ACTIVE;
	}
	btn_irq.pdc_v32_optin = 0u;
	(void)PE_parse_boot_argn("pdc_v32", &btn_irq.pdc_v32_optin, sizeof(btn_irq.pdc_v32_optin));
	if (btn_irq.pdc_v32_optin != 0u) {
		btn_irq.pdc_v32_optin = 1u;
	}
	btn_irq.active = false;
	btn_irq.gic_attached = false;
	btn_irq.pdc_active = false;
	btn_irq.pdc_version = 0u;
	btn_irq.pdc_st = (struct pdc_v32_pin_state){ 0 };
	btn_irq.quiesce_verified = false;
	btn_irq.pending_bits = 0u;
	btn_irq.hw_cnt = 0u;
	btn_irq.spur_cnt = 0u;
	btn_irq.wake_cnt = 0u;
	btn_irq.leaving = false;
	(void)PE_parse_boot_argn("pmic_wdt_probe", &wdt_probe, sizeof(wdt_probe));
	(void)PE_parse_boot_argn("pmic_wdt_pet", &wdt_pet, sizeof(wdt_pet));
	(void)PE_parse_boot_argn("buttons_vol", &vol_arg, sizeof(vol_arg));
	buttons_vol_enabled = (vol_arg != 0);
	buttons_mute_chord_latched = false;
	buttons_vol_pending_delta = 0;
	buttons_vol_pending_ticks = 0u;

	pmic_wdt.buttons_enabled = (enabled != 0);
	pmic_wdt.probe_enabled   = (wdt_probe == 1);
	pmic_wdt.pet_enabled     = (wdt_pet == 1);
	pmic_wdt.probe_t5_done   = false;
	pmic_wdt.pet_armed       = false;
	pmic_wdt.wr_channel      = 0;
	pmic_wdt.pet_count       = 0;
	pmic_wdt.snap_pbs.valid  = false;
	pmic_wdt.snap_hlos.valid = false;
	pmic_wdt.snap_target.valid = false;

	if (!pmic_wdt.buttons_enabled && !pmic_wdt.probe_enabled && !pmic_wdt.pet_enabled) {
		return;
	}
	if (board == NULL || board->spmi.core == 0 || board->spmi.cnfg == 0 || board->spmi.observer == 0) {
		printf("buttons: disabled: no spmi { } in the SoC file\n");
		return;
	}
	if (pmic_wdt.buttons_enabled) {
		if (!hakios_board_has(HAKIOS_HAS_BUTTONS_PMIC)) {
			printf("buttons: disabled: this board's board.dts lists no \"buttons-pmic\"\n");
			return;
		}
		if (board->buttons.pon == 0 || board->buttons.volume_up == 0) {
			printf("buttons: disabled: no buttons { } in the board file\n");
			return;
		}
		/* buttons_thread still checks the arbiter's version and that each peripheral is of the kind taken for. */
		pon.id = board->buttons.pon;
		pin.id = board->buttons.volume_up;
		if (board->buttons.pon_name != NULL) {
			pon.name = board->buttons.pon_name;
		}
		if (board->buttons.volume_up_name != NULL) {
			pin.name = board->buttons.volume_up_name;
		}
	}

	pmic_wdt.target_pid = PMIC_WDT_PID_PBS;
	if (PE_parse_boot_argn("pmic_wdt_pid", &arg, sizeof(arg)) && arg <= 0xfffu) {
		pmic_wdt.target_pid = (uint16_t)arg;
	}
	pmic_wdt.target.id = pmic_wdt.target_pid;

	pmic_wdt.pet_reg = PMIC_WDT_REG_PET_DEF;
	if (PE_parse_boot_argn("pmic_wdt_reg", &arg, sizeof(arg)) && arg <= 0xffu) {
		pmic_wdt.pet_reg = (uint8_t)arg;
	}
	pmic_wdt.ctl2_reg = (pmic_wdt.pet_reg > 0u) ? (uint8_t)(pmic_wdt.pet_reg - 1u) : 0x56u;
	if (PE_parse_boot_argn("pmic_wdt_ctl2", &arg, sizeof(arg)) && arg <= 0xffu) {
		pmic_wdt.ctl2_reg = (uint8_t)arg;
	}

	PE_parse_boot_argn("buttons_steps", &steps, sizeof(steps));
	if (steps == 0) {
		return;
	}
	if (kernel_thread_start(buttons_thread, (void *)(uintptr_t)steps, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/*
 * What interrupts would take, instead of looking 60 times a second:
 *
 *   - The arbiter has one interrupt line for all the PMICs' peripherals ("periph_irq": through the
 *     power domain controller's pin 1 to the interrupt controller's SPI 481). This kernel has no
 *     driver that takes a hardware interrupt other than the timer's so far; that is the first
 *     thing to add (a handler registered for one more interrupt of the GICv3 the kernel already
 *     drives, and that line unmasked and set to level, high).
 *   - Per channel, the arbiter has an enable bit ("ACC_ENABLE"), a status and a clear register
 *     (in the "chnls" region: 0x100, 0x104, 0x108 of 0x10000 per channel), and per system a
 *     summary of which channels have something. Those are writes to the arbiter, not to a PMIC.
 *   - But the peripheral must be told to raise them as well: for each key a bit in "interrupt
 *     type" (edge), "polarity high" and "polarity low" (both edges), and "enable set". Those are
 *     WRITES TO THE PMIC -- to the power-on block for power and volume down, to the GPIO for
 *     volume up -- unless the firmware has left them set; step 4 prints what it finds there.
 *     After an interrupt the peripheral's latched status is cleared by another write to it.
 *   - Only the system that owns a peripheral's channel gets its interrupts (step 2 prints the
 *     owners).
 * Looking costs two reads of some tens of microseconds each, 60 times a second (the minute's
 * summary line says what they really take), so the reason to want interrupts would not be
 * processor time; it would be a system that sleeps and is to be woken by a key, and this one
 * does not sleep.
 */
