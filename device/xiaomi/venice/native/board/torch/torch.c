/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The flashlight: the flash LED module of a PM8350C / PMH0101 ("qcom,pm8350c-flash-led", four
 * channels), the rear flash LED on its channel 0. Where the module and the PMIC's temperature alarm
 * are on SPMI is the board's torch { }.
 *
 * v2 (platform/ios-24c69-torch-v2): adds strict default-disarmed dry-run mode (torch_arm=0):
 *
 *   torch=1    a look, reading only: the arbiter's channel for the module and who may write
 *              through it, the module's type, its registers, the PMIC's temperature alarm
 *   torch=2    single bounded pulse (<=500 mA / <=300 ms on SM8950 PMH0101).
 *              Requires explicit torch_arm=1 to map write channel and write PMH0101 hardware.
 *              With default torch_arm=0: zero SPMI writes, validates read-only flags, logs
 *              dry-run pulse parameters via hakios_tl().
 *   torch=3    /dev/hakios-torch (0666, 4-byte uint32_t 0..1000, ENXIO if broken, EINVAL if <4 B).
 *              DEFAULT torch_arm=0: strict dry-run mode -- exercises open/write/readback/timeout/
 *              thermal/close state machine using shadow registers in pmh0101_dry_state with ZERO
 *              PMH0101 SPMI writes (flash.write is never even mapped!) and logs
 *              "VENICE-TORCH-CDEV: armed=0 ... dry_wr=..." via hakios_tl().
 *              ONLY explicit torch_arm=1 maps flash.write and writes PMH0101 hardware.
 *
 * Every hardware write (only when torch_arm=1) goes through put() / put_off(), with whitelist
 * checks, readback checks, locking with hakios_spmi_lock(), hard current cap (<=500 mA),
 * mandatory HW safety timer (<=300 ms), and thermal/fault monitoring.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/board/audio.h>
#include <sys/board/input.h>
#include <sys/systm.h>
#include <sys/uio.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
#include "pmh0101_torch_core.h"

extern void hakios_tl(const char *format, ...) __printflike(1, 2);

static uint32_t level;
static bool torch_armed;                /* default false (torch_arm=0): ZERO SPMI writes */
static bool is_venice;                  /* SM8950 PMH0101 flash@ee00 (led-0, phandle 0x6de) */
static uint32_t torch_cap_ma = PMH0101_LED0_DEFAULT_MA;
static uint32_t pulse_ms = PMH0101_LED0_DEFAULT_MS;
static bool broken, leaving;
static bool writing;
static uint32_t hw_wr_count;            /* real hakios_spmi_write() calls (0 when !torch_armed) */
static uint32_t req_wr_count;           /* 4-byte writes received on /dev/hakios-torch */
static uint32_t rd_count;               /* reads served on /dev/hakios-torch */
static bool cdev_created;
static struct pmh0101_dry_state dry_state;

HAKIOS_DEFINE_SAY(!leaving && ml_get_interrupts_enabled())

#define NOTES                   24
static char notes[NOTES][200];
static unsigned noted;

static void note(const char *format, ...) __printflike(1, 2);

static void
note(const char *format, ...)
{
	char *slot = notes[__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) % NOTES];
	uint64_t ns;
	va_list list;
	int n;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	n = snprintf(slot, sizeof(notes[0]), "%llu.%03llu s: ", ns / NSEC_PER_SEC, ns / NSEC_PER_MSEC % 1000);
	va_start(list, format);
	vsnprintf(slot + n, sizeof(notes[0]) - (size_t)n, format, list);
	va_end(list);
	say("torch: %s\n", slot);
}

#include "mmio.h"
#include "time.h"

#define wait_ms(ms)             hakios_wait_ms((ms), leaving)

/* ---- the PMIC arbiter (versions 5 to 8: board/spmi.h) -------------------------------------------- */

#include "spmi.h"

struct peripheral {
	const char *    name;
	uint16_t        id;             /* slave << 8 | peripheral */
	uint16_t        channel;
	bool            found, writable;
	vm_offset_t     write;          /* its write channel, mapped ONLY when torch_armed == true */
};
static struct peripheral flash = { .name = "the PM8350C's flash LED module" };
static struct peripheral alarm = { .name = "the PM8350C's temperature alarm" };

static struct hakios_spmi arb;
static uint8_t alarm_subtype;

static void
lock(void)
{
	if (!leaving) {
		hakios_spmi_lock();
	}
}

static void
unlock(void)
{
	if (!leaving) {
		hakios_spmi_unlock();
	}
}

static const char *spmi_read_once(const struct peripheral *p, uint8_t reg, uint8_t *bytes, uint32_t count);

static const char *
spmi_read(const struct peripheral *p, uint8_t reg, uint8_t *bytes, uint32_t count)
{
	const char *problem = NULL;

	for (int tries = 0; tries < 3; tries++) {
		if ((problem = spmi_read_once(p, reg, bytes, count)) == NULL || strcmp(problem, SPMI_SAYS_DROPPED) != 0) {
			break;
		}
	}
	return problem;
}

static const char *
spmi_read_once(const struct peripheral *p, uint8_t reg, uint8_t *bytes, uint32_t count)
{
	const char *problem;

	if (!p->found) {
		return "no channel";
	}
	lock();
	problem = hakios_spmi_read(hakios_spmi_observer(&arb, p->channel), reg, bytes, count);
	unlock();
	return problem;
}

/* ---- the flash LED module -------------------------------------------------------------------------- */

#define FLASH_REVISION1         0x00
#define FLASH_TYPE              0x04            /* 0x18: a flash LED module */
#define FLASH_SUBTYPE           0x05            /* 0x07: four channels */
#define FLASH_STATUS1           0x06            /* a channel open or shorted */
#define FLASH_STATUS2           0x07
#define  STATUS2_OTST1          0x20            /* over-temperature, the first and the second threshold */
#define  STATUS2_OTST2          0x10
#define  STATUS2_VPH_LOW        0x01            /* the supply drooped */
#define FLASH_INT_RT_STS        0x10
#define  RT_STS_FAULT           0x01            /* open, short, or its supply not ready */
#define FLASH_SAFETY_TIMER0     0x3e            /* [7] on */
#define FLASH_ITARGET0          0x42            /* [6:0]: (code + 1) x the resolution */
#define FLASH_MODULE_EN         0x46            /* [7] */
#define FLASH_IRESOLUTION       0x49            /* a bit per channel: 0 12.5 mA, 1 5 mA */
#define FLASH_STROBE_CTRL0      0x4a            /* [6:4] hardware strobe's kind, [2] hardware strobe */
#define FLASH_EN_LED_CTRL       0x4e            /* a bit per channel */

#define ALARM_SUBTYPE           0x05            /* 0x08: the first generation, 0x09 the second */
#define ALARM_STATUS            0x08            /* the over-temperature stage: [1:0] or [6:4] */

#define ANDROID_TORCH_MA        125
#define COOLED_BATTERY_C        46

static const uint8_t writable_regs[] = {
	FLASH_SAFETY_TIMER0, FLASH_ITARGET0, FLASH_MODULE_EN, FLASH_IRESOLUTION, FLASH_STROBE_CTRL0, FLASH_EN_LED_CTRL,
};

static inline uint32_t
active_cap_ma(void)
{
	return is_venice ? pmh0101_clamp_current_ma(torch_cap_ma, PMH0101_LED0_MAX_MA) : ANDROID_TORCH_MA;
}

static inline uint8_t
active_safety_timer_byte(void)
{
	return is_venice ? pmh0101_encode_safety_timer(pulse_ms, true) : 0x00u;
}

static void
give_up(const char *why)
{
	if (!broken) {
		broken = true;
		note("%s: no more writing to the flash module for the rest of the run", why);
	}
}

/* One byte to the module, made (a dropped write has not been: asked for again); strictly gated by torch_armed. */
static const char *
send(uint8_t reg, uint8_t value)
{
	const char *problem = NULL;

	if (!torch_armed) {
		return "disarmed (torch_arm=0)";
	}
	for (int tries = 0; tries < 3; tries++) {
		lock();
		problem = hakios_spmi_write(flash.write, reg, value);
		hw_wr_count++;
		unlock();
		if (problem == NULL || strcmp(problem, SPMI_SAYS_DROPPED) != 0) {
			break;
		}
	}
	return problem;
}

/*
 * One register of the flash module (and of the six above only) written and read back: false, and
 * no more writing, if disarmed, disallowed, or if it does not read back.
 */
static bool
put(uint8_t reg, uint8_t value)
{
	const char *problem;
	uint8_t back = 0xff;
	bool allowed = false;

	for (size_t i = 0; i < sizeof(writable_regs); i++) {
		allowed |= writable_regs[i] == reg;
	}
	if (!pmh0101_arm_allows_hw_write(torch_armed, reg) || broken || !allowed ||
	    !flash.writable || flash.write == 0 || flash.id == 0) {
		if (!torch_armed) {
			say("torch: blocked hardware write 0x%02x <- 0x%02x (torch_arm=0)\n", reg, value);
			return false;
		}
		give_up(allowed ? "a write that may not be made" : "a register that is not to be written");
		return false;
	}
	if (SPMI_ID_OF(hakios_spmi_channel_map(&arb, flash.channel)) != flash.id) {
		give_up("the arbiter's channel is no longer the flash module's");
		return false;
	}
	if ((problem = send(reg, value)) != NULL || (problem = spmi_read(&flash, reg, &back, 1)) != NULL) {
		say("torch: 0x%02x <- 0x%02x: %s\n", reg, value, problem);
		give_up("a write that failed");
		return false;
	}
	if (back != value) {
		say("torch: 0x%02x <- 0x%02x, but it reads 0x%02x\n", reg, value, back);
		give_up("a register that did not read back as written");
		return false;
	}
	return true;
}

static bool
put_off(uint8_t reg)
{
	const char *problem;

	if (!pmh0101_arm_allows_hw_off(torch_armed, reg) || !flash.writable || flash.write == 0 || flash.id == 0) {
		if (!torch_armed) {
			return false;
		}
		give_up("a write that may not be made");
		return false;
	}
	if (SPMI_ID_OF(hakios_spmi_channel_map(&arb, flash.channel)) != flash.id) {
		give_up("the arbiter's channel is no longer the flash module's");
		return false;
	}
	if ((problem = send(reg, 0x00)) != NULL) {
		say("torch: 0x%02x <- 0x00, to put the light out: %s\n", reg, problem);
		give_up("a write that failed");
		return false;
	}
	return true;
}

static bool
get(const struct peripheral *p, uint8_t reg, uint8_t *value)
{
	const char *problem = spmi_read(p, reg, value, 1);

	if (problem != NULL) {
		say("torch: reading 0x%02x of %s: %s\n", reg, p->name, problem);
		return false;
	}
	return true;
}

static bool
put_bits(uint8_t reg, uint8_t mask, uint8_t value)
{
	uint8_t now;

	if (!torch_armed) {
		say("torch: blocked hardware put_bits 0x%02x (torch_arm=0)\n", reg);
		return false;
	}
	if (!get(&flash, reg, &now)) {
		give_up("a read that failed");
		return false;
	}
	return (now & mask) == (value & mask) || put(reg, (uint8_t)((now & ~mask) | (value & mask)));
}

static void
find_channel(struct peripheral *p)
{
	for (uint32_t n = 0; n < arb.channels; n++) {
		uint32_t map = hakios_spmi_channel_map(&arb, n), owner;

		if (map == 0 || SPMI_ID_OF(map) != p->id) {
			continue;
		}
		owner = hakios_spmi_channel_owner(&arb, n);
		say("torch: channel %u is %s (%#x); written by system %u%s\n", n, p->name, map, owner,
		    owner == arb.system ? ", which is us" : "");
		if (!p->found || owner == arb.system) {
			p->found = true;
			p->channel = (uint16_t)n;
			p->writable = owner == arb.system;
		}
	}
	if (!p->found) {
		say("torch: no channel of the arbiter is %s\n", p->name);
	}
}

static void
show_registers(void)
{
	uint8_t r[8];
	char line[200];

	for (unsigned base = 0; base < 0x100; base += 0x20) {
		int n = snprintf(line, sizeof(line), "torch: 0x%02x:", base);

		for (unsigned i = 0; i < 0x20; i += 8) {
			if (spmi_read(&flash, (uint8_t)(base + i), r, 8) != NULL) {
				n += snprintf(line + n, sizeof(line) - (size_t)n, " (unreadable)");
				continue;
			}
			for (unsigned j = 0; j < 8; j++) {
				n += snprintf(line + n, sizeof(line) - (size_t)n, " %02x", r[j]);
			}
		}
		say("%s\n", line);
	}
}

static const char *
trouble(void)
{
	static char why[180];
	uint8_t rt = 0, status1 = 0, status2 = 0, alarm_status = 0, stage;

	if (!get(&flash, FLASH_INT_RT_STS, &rt) || !get(&flash, FLASH_STATUS1, &status1) ||
	    !get(&flash, FLASH_STATUS2, &status2) || (alarm.found && !get(&alarm, ALARM_STATUS, &alarm_status))) {
		return "a read of the flags that failed";
	}
	stage = pmh0101_alarm_stage(alarm_subtype, alarm_status);
	if ((rt & RT_STS_FAULT) || status1 != 0 || (status2 & (STATUS2_OTST1 | STATUS2_OTST2 | STATUS2_VPH_LOW)) || stage != 0) {
		uint8_t more[8] = { 0 }, latched[2] = { 0 };

		(void)spmi_read(&flash, 0x06, more, 8);
		(void)spmi_read(&flash, 0x18, latched, 2);
		snprintf(why, sizeof(why), "the module says fault %#x, channels %#x, temperature and supply %#x (0x06-0x0d: %02x %02x %02x "
		    "%02x %02x %02x %02x %02x, latched %#x); the PMIC's temperature stage %u", rt, status1, status2, more[0], more[1],
		    more[2], more[3], more[4], more[5], more[6], more[7], latched[0], stage);
		return why;
	}
	if (hakios_battery_went_quiet()) {
		return "the battery's temperature, known earlier, is no longer reported (its source went quiet)";
	}
	return NULL;
}

static const char *
too_warm(void)
{
	static char why[60];
	static bool warm;
	int c = hakios_battery_temperature();

	if (pmh0101_warm_hysteresis(c, &warm)) {
		snprintf(why, sizeof(why), "the battery is at %d C (light again at %d C)", c, COOLED_BATTERY_C);
		return why;
	}
	return NULL;
}

static bool configured, lit;

static bool
configure(void)
{
	uint8_t timer_val = active_safety_timer_byte();

	if (!configured && put_bits(FLASH_STROBE_CTRL0, 0x74, 0x00) && put_bits(FLASH_SAFETY_TIMER0, 0xff, timer_val)) {
		configured = true;
	}
	return configured;
}

static bool
light(uint32_t permille)
{
	uint32_t cap_ma = active_cap_ma();
	uint32_t ua = cap_ma * 1000u * (permille > 1000u ? 1000u : permille) / 1000u;
	uint8_t code = pmh0101_encode_itarget(ua, false, cap_ma);
	const char *why;

	if (!torch_armed) {
		return false;
	}
	if (!lit && (why = trouble()) != NULL) {
		note("not lit: %s", why);
		give_up("trouble before the light");
		return false;
	}
	if (!configure() || !put_bits(FLASH_IRESOLUTION, 0x01, 0x00) ||
	    (is_venice && !put_bits(FLASH_SAFETY_TIMER0, 0xff, active_safety_timer_byte())) ||
	    !put_bits(FLASH_ITARGET0, 0x7f, code)) {
		return false;
	}
	if (!lit) {
		lit = true;
		if (!put(FLASH_MODULE_EN, 0x80) || !put_bits(FLASH_EN_LED_CTRL, 0x01, 0x01)) {
			return false;
		}
	}
	return true;
}

#define DARK_TRIES              5

static bool
dark(void)
{
	bool was_broken = broken, written = true, off = false, ok;
	uint8_t module = 0xff, channels = 0xff;

	if (!torch_armed) {
		return true;
	}
	for (int tries = 0; tries < DARK_TRIES && !off; tries++) {
		if (tries > 0) {
			wait_ms(5);
		}
		written = put_off(FLASH_MODULE_EN) & written;
		written = put_off(FLASH_EN_LED_CTRL) & written;
		module = channels = 0xff;
		off = get(&flash, FLASH_MODULE_EN, &module) && get(&flash, FLASH_EN_LED_CTRL, &channels) && (module & 0x80) == 0 &&
		    (channels & 0x01) == 0;
	}
	if (!off) {
		note("THE LIGHT IS NOT SEEN TO GO OUT after %d tries: enable 0x%02x, channels 0x%02x", DARK_TRIES, module, channels);
	} else if (module != 0 || channels != 0) {
		say("torch: put out, but the module reads: enable 0x%02x, channels 0x%02x\n", module, channels);
		give_up("a register that did not read back as written");
		written = false;
	}
	broken = false;
	ok = put_bits(FLASH_ITARGET0, 0x7f, 0x00) && put_bits(FLASH_SAFETY_TIMER0, 0x80, 0x00) && off && written;
	broken = was_broken || !ok;
	lit = lit && !off;
	return ok;
}

/* ---- torch=3: /dev/hakios-torch (strict dry-run when torch_arm=0) ---------------------------------- */

static volatile uint32_t wanted;
static volatile uint32_t asked;
static uint32_t max_secs;
static uint32_t shown;

static int
torch_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	uint32_t value = 0;
	int error;

	if (broken) {
		return ENXIO;
	}
	if (uio_resid(uio) < (user_ssize_t)sizeof(value)) {
		return EINVAL;
	}
	while (uio_resid(uio) >= (user_ssize_t)sizeof(value)) {
		if ((error = uiomove((caddr_t)&value, sizeof(value), uio)) != 0) {
			return error;
		}
		wanted = pmh0101_clamp_permille(value);
		__atomic_fetch_add(&asked, 1u, __ATOMIC_RELAXED);
		__atomic_fetch_add(&req_wr_count, 1u, __ATOMIC_RELAXED);
	}
	return 0;
}

static int
torch_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	uint32_t value = __atomic_load_n(&shown, __ATOMIC_RELAXED);

	if (uio_offset(uio) != 0) {
		return 0;
	}
	__atomic_fetch_add(&rd_count, 1u, __ATOMIC_RELAXED);
	return uiomove((caddr_t)&value, (int)MIN(sizeof(value), (size_t)uio_resid(uio)), uio);
}

static int
torch_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static const struct cdevsw torch_cdevsw = {
	.d_open = torch_open, .d_close = torch_open, .d_read = torch_read, .d_write = torch_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static uint64_t
now_ms(void)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_MSEC;
}

static void
emit_cdev_tl(const char *tag, uint32_t want, uint32_t cur_shown, uint32_t itarget, uint32_t timer,
    uint32_t dry_wr, uint32_t times, uint32_t cut, uint32_t warm)
{
	hakios_tl("VENICE-TORCH-CDEV: armed=%u event=%s want=%u shown=%u ma=%u itarget=%u timer=0x%02x "
	    "req_wr=%u rd=%u hw_wr=%u dry_wr=%u times=%u cut=%u warm=%u\n",
	    torch_armed ? 1u : 0u, tag, want, cur_shown, active_cap_ma(), itarget, timer,
	    __atomic_load_n(&req_wr_count, __ATOMIC_RELAXED),
	    __atomic_load_n(&rd_count, __ATOMIC_RELAXED),
	    hw_wr_count, dry_wr, times, cut, warm);
}

static void
serve(void)
{
	uint32_t applied = 0, times = 0, cut = 0, warm = 0;
	uint64_t since = 0, last_look = 0;
	bool waiting_for_off = false;
	int major = cdevsw_add(-1, &torch_cdevsw);

	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-torch") == NULL) {
		say("torch: /dev/hakios-torch cannot be made\n");
		return;
	}
	cdev_created = true;
	if (!torch_armed) {
		pmh0101_dry_init(&dry_state);
		say("torch: /dev/hakios-torch ready in STRICT DRY-RUN mode (torch_arm=0, ZERO PMH0101 SPMI writes, cap=%u mA, pulse=%u ms)\n",
		    active_cap_ma(), pulse_ms);
	} else {
		say("torch: THE LIGHT IS DARWIN'S (/dev/hakios-torch) from here on, until the run ends: at most %u mA, %u s at a "
		    "time (0: no limit)%s\n", active_cap_ma(), max_secs,
		    is_venice ? ", pmh0101 hw_timer<=300ms mandatory" : "");
	}
	emit_cdev_tl("ready", 0u, 0u, 0u, active_safety_timer_byte(), 0u, 0u, 0u, 0u);

	while (!broken) {
		uint32_t want = wanted;
		uint64_t now = now_ms();

		__atomic_store_n(&writing, true, __ATOMIC_SEQ_CST);
		if (__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
			break;
		}

		if (!torch_armed) {
			uint32_t prev_applied = dry_state.applied;
			int ev;

			/* Check read-only fault status when transitioning from 0 -> nonzero (zero SPMI writes). */
			if (want != 0u && dry_state.applied == 0u && !dry_state.waiting_for_off) {
				const char *why = trouble();

				if (why != NULL) {
					note("dry-run not lit: %s", why);
					give_up("trouble before dry-run light");
					break;
				}
			}
			ev = pmh0101_dry_step(&dry_state, want, now, is_venice, active_cap_ma(),
			    pulse_ms, max_secs, hakios_battery_temperature());
			if (ev < 0) {
				give_up("dry-run state error");
				break;
			}
			__atomic_store_n(&shown, dry_state.shown, __ATOMIC_RELAXED);
			if (ev == 1) {
				if (dry_state.applied == 0u) {
					note("dry-run off (asked for 0; dry_wr=%u hw_wr=0)", dry_state.dry_wr);
					emit_cdev_tl("dry_off", want, dry_state.shown, dry_state.last_itarget,
					    dry_state.last_timer, dry_state.dry_wr, dry_state.times, dry_state.cut, dry_state.warm_hits);
				} else {
					note("dry-run ON %u/1000 (prev=%u, itarget=%u, timer=0x%02x, dry_wr=%u, hw_wr=0)",
					    want, prev_applied, dry_state.last_itarget, dry_state.last_timer, dry_state.dry_wr);
					emit_cdev_tl("dry_on", want, dry_state.shown, dry_state.last_itarget,
					    dry_state.last_timer, dry_state.dry_wr, dry_state.times, dry_state.cut, dry_state.warm_hits);
				}
			} else if (ev == 2) {
				note("dry-run safety timeout reached: off until 0 (dry_wr=%u hw_wr=0)", dry_state.dry_wr);
				emit_cdev_tl("dry_cut", want, dry_state.shown, dry_state.last_itarget,
				    dry_state.last_timer, dry_state.dry_wr, dry_state.times, dry_state.cut, dry_state.warm_hits);
			} else if (ev == 3) {
				note("dry-run thermal hysteresis block (batt=%d C, dry_wr=%u hw_wr=0)",
				    hakios_battery_temperature(), dry_state.dry_wr);
				emit_cdev_tl("dry_warm", want, dry_state.shown, dry_state.last_itarget,
				    dry_state.last_timer, dry_state.dry_wr, dry_state.times, dry_state.cut, dry_state.warm_hits);
			}
			__atomic_store_n(&writing, false, __ATOMIC_SEQ_CST);
			wait_ms(20);
			continue;
		}

		/* Armed hardware path (ONLY when explicit torch_arm=1). */
		if (want == 0) {
			waiting_for_off = false;
		}
		if (waiting_for_off) {
			want = 0;
		}
		if (want != applied && want != 0 && applied == 0) {
			const char *why = too_warm();

			if (why != NULL) {
				warm++;
				note("not lit: %s; off until Darwin asks again", why);
				waiting_for_off = true;
				wait_ms(20);
				continue;
			}
		}
		if (want != applied) {
			if (want == 0 ? dark() : light(want)) {
				uint32_t cap_ma = active_cap_ma();
				uint32_t ua = cap_ma * 1000u * pmh0101_clamp_permille(want) / 1000u;
				uint8_t code = want == 0 ? 0u : pmh0101_encode_itarget(ua, false, cap_ma);

				if (applied == 0) {
					since = now;
					times++;
				}
				if (want == 0) {
					note("off (Darwin asked for 0)");
				} else {
					note("ON (Darwin asked for %u of 1000; the battery %d C)", wanted, hakios_battery_temperature());
				}
				applied = want;
				__atomic_store_n(&shown, want, __ATOMIC_RELAXED);
				emit_cdev_tl(want == 0 ? "hw_off" : "hw_on", want, want, code,
				    active_safety_timer_byte(), 0u, times, cut, warm);
			} else {
				break;
			}
		}
		if (applied != 0 && is_venice && now - since >= pulse_ms) {
			cut++;
			note("pmh0101 safety timeout (%u ms) reached: off until Darwin asks for 0", pulse_ms);
			waiting_for_off = true;
			if (!dark()) {
				break;
			}
			applied = 0;
			__atomic_store_n(&shown, 0u, __ATOMIC_RELAXED);
			emit_cdev_tl("hw_cut", 0u, 0u, 0u, active_safety_timer_byte(), 0u, times, cut, warm);
			__atomic_store_n(&writing, false, __ATOMIC_SEQ_CST);
			continue;
		}
		if (applied != 0 && max_secs != 0 && now - since >= max_secs * 1000ull) {
			cut++;
			note("on for %u s, the limit: off until Darwin asks again", max_secs);
			waiting_for_off = true;
			if (!dark()) {
				break;
			}
			applied = 0;
			__atomic_store_n(&shown, 0u, __ATOMIC_RELAXED);
			emit_cdev_tl("hw_cut", 0u, 0u, 0u, active_safety_timer_byte(), 0u, times, cut, warm);
			__atomic_store_n(&writing, false, __ATOMIC_SEQ_CST);
			continue;
		}
		if (applied != 0 && now - last_look >= 100) {
			const char *why;

			last_look = now;
			if ((why = trouble()) != NULL) {
				note("OFF: %s", why);
				(void)dark();
				give_up("trouble while lit");
				break;
			}
			if ((why = too_warm()) != NULL) {
				warm++;
				note("OFF: %s; off until Darwin asks again", why);
				waiting_for_off = true;
				if (!dark()) {
					break;
				}
				applied = 0;
				__atomic_store_n(&shown, 0u, __ATOMIC_RELAXED);
				continue;
			}
		}
		__atomic_store_n(&writing, false, __ATOMIC_SEQ_CST);
		wait_ms(20);
	}
	if (torch_armed && lit && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		(void)dark();
	}
	__atomic_store_n(&writing, false, __ATOMIC_SEQ_CST);
	__atomic_store_n(&shown, 0u, __ATOMIC_RELAXED);
	emit_cdev_tl("stop", 0u, 0u, 0u, active_safety_timer_byte(),
	    torch_armed ? 0u : dry_state.dry_wr,
	    torch_armed ? times : dry_state.times,
	    torch_armed ? cut : dry_state.cut,
	    torch_armed ? warm : dry_state.warm_hits);
	say("torch: the light is stopped (armed=%u, %u times lit, %u cut, %u warm, hw_wr=%u, dry_wr=%u)\n",
	    torch_armed ? 1u : 0u,
	    torch_armed ? times : dry_state.times,
	    torch_armed ? cut : dry_state.cut,
	    torch_armed ? warm : dry_state.warm_hits,
	    hw_wr_count,
	    torch_armed ? 0u : dry_state.dry_wr);
}

/* ---- the start ------------------------------------------------------------------------------------- */

static void
torch_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint8_t id[2] = { 0, 0 }, revision = 0, alarm_status = 0;

	say("torch: level %u armed=%u: %s\n", level, torch_armed ? 1u : 0u,
	    level == 1 ? "a look, reading only" :
	    level == 2 ? (torch_armed ? "the light on once (armed)" : "pulse dry-run (disarmed, 0 hw writes)") :
	    (torch_armed ? "the light for Darwin (armed)" : "/dev/hakios-torch strict dry-run (disarmed, 0 hw writes)"));
	if (!hakios_spmi_map(&arb)) {
		say("torch: PMIC arbiter version %#x, not 5, 7 or 8: nothing done\n", arb.version);
		goto out;
	}
	find_channel(&flash);
	find_channel(&alarm);
	if (!flash.found || spmi_read(&flash, FLASH_TYPE, id, 2) != NULL || spmi_read(&flash, FLASH_REVISION1, &revision, 1) != NULL) {
		say("torch: the flash module cannot be read\n");
		goto out;
	}
	say("torch: the module says type %#x, subtype %#x, revision %#x%s\n", id[0], id[1], revision,
	    id[0] == 0x18 && id[1] == 0x07 ? ": a flash LED module of four channels, as Android's driver expects" : ": NOT WHAT WAS EXPECTED");
	show_registers();
	if (alarm.found && get(&alarm, ALARM_SUBTYPE, &alarm_subtype) && get(&alarm, ALARM_STATUS, &alarm_status)) {
		uint8_t stage = pmh0101_alarm_stage(alarm_subtype, alarm_status);

		say("torch: the PMIC's temperature alarm (subtype %#x) says %#x: stage %u%s\n", alarm_subtype, alarm_status, stage,
		    stage == 0 ? " (all is well)" : "");
	} else {
		alarm.found = false;
	}
	if (id[0] != 0x18 || id[1] != 0x07 || level < 2) {
		goto out;
	}
	PE_parse_boot_argn("torch_max_s", &max_secs, sizeof(max_secs));
	max_secs = max_secs > 3600 ? 3600 : max_secs;

	if (torch_armed) {
		if (!flash.writable) {
			say("torch: the channel is not ours to write through: nothing written\n");
			goto out;
		}
		flash.write = hakios_spmi_map_write(&arb, flash.channel);
	} else {
		/* Disarmed default: flash.write intentionally left 0 so HW writes are impossible. */
		flash.write = 0;
	}

	if (level == 2) {
		uint32_t secs = 2;
		uint64_t until;
		uint32_t cap_ma = active_cap_ma();
		uint64_t dur_ms;
		const char *why = NULL;

		PE_parse_boot_argn("torch_secs", &secs, sizeof(secs));
		secs = secs < 1 ? 1 : max_secs != 0 && secs > max_secs ? max_secs : secs > 120 ? 120 : secs;
		dur_ms = is_venice ? (uint64_t)pulse_ms : (uint64_t)secs * 1000ull;

		if (!torch_armed) {
			pmh0101_dry_init(&dry_state);
			why = trouble();
			if (why == NULL) {
				why = too_warm();
			}
			if (why != NULL) {
				note("torch=2 dry-run skipped: %s (hw_wr=0)", why);
			} else {
				(void)pmh0101_dry_light(&dry_state, 1000u, is_venice, cap_ma, (uint32_t)dur_ms);
				(void)pmh0101_dry_dark(&dry_state);
				note("torch=2 dry-run complete: would pulse %u mA (ITARGET=%u, hw_timer=0x%02x) for %llu ms (hw_wr=0, dry_wr=%u; pass torch_arm=1 to pulse hardware)",
				    cap_ma, (unsigned)pmh0101_encode_itarget(cap_ma * 1000u, false, cap_ma),
				    (unsigned)active_safety_timer_byte(), (unsigned long long)dur_ms, dry_state.dry_wr);
			}
			hakios_tl("VENICE-TORCH-CDEV: armed=0 event=pulse_dry want=0 shown=0 ma=%u itarget=%u timer=0x%02x "
			    "req_wr=0 rd=0 hw_wr=0 dry_wr=%u times=%u cut=0 warm=0\n",
			    cap_ma, (unsigned)pmh0101_encode_itarget(cap_ma * 1000u, false, cap_ma),
			    (unsigned)active_safety_timer_byte(), dry_state.dry_wr, why == NULL ? 1u : 0u);
			goto out;
		}

		say("torch: the light ON at %u mA (ITARGET %u, 12.5 mA steps, hw_timer=0x%02x) for %llu ms\n",
		    cap_ma, (unsigned)pmh0101_encode_itarget(cap_ma * 1000u, false, cap_ma),
		    (unsigned)active_safety_timer_byte(), (unsigned long long)dur_ms);
		if ((why = too_warm()) != NULL) {
			note("not lit: %s", why);
		} else if (light(1000)) {
			uint8_t rt = 0, s1 = 0, s2 = 0;

			wait_ms(dur_ms < 50ull ? (unsigned)dur_ms : 50u);
			(void)get(&flash, FLASH_INT_RT_STS, &rt);
			(void)get(&flash, FLASH_STATUS1, &s1);
			(void)get(&flash, FLASH_STATUS2, &s2);
			note("lit at %u mA; 50 ms on: interrupt status %#x (%s), channels %#x, temperature and supply %#x",
			    cap_ma, rt, (rt & 0x10) ? "ramped up" : "NOT ramped up", s1, s2);
			show_registers();
			for (until = now_ms() + dur_ms; now_ms() < until && (why = trouble()) == NULL && (why = too_warm()) == NULL;) {
				wait_ms(20);
			}
			if (why != NULL) {
				note("OFF early: %s", why);
			}
			if (dark()) {
				note("off again after %llu ms", (unsigned long long)dur_ms);
			}
			show_registers();
		} else if (lit) {
			(void)dark();
		}
	} else {
		serve();
	}
out:
	say("torch: done\n");
	thread_terminate(current_thread());
}

void
hakios_torch_init(void)
{
	const struct hakios_board *b;
	thread_t thread;
	uint32_t req_ma = PMH0101_LED0_DEFAULT_MA;
	uint32_t req_ms = PMH0101_LED0_DEFAULT_MS;
	uint32_t raw_arm = 0u;
	bool arm_present;

	if (!PE_parse_boot_argn("torch", &level, sizeof(level)) || level == 0) {
		return;
	}
	arm_present = PE_parse_boot_argn("torch_arm", &raw_arm, sizeof(raw_arm));
	torch_armed = pmh0101_arm_parse(arm_present, raw_arm);
	b = hakios_board();
	is_venice = (b != NULL && b->soc != NULL && strcmp(b->soc, "sm8950") == 0);
	if (!hakios_board_has(HAKIOS_HAS_TORCH_PM8350C) && !is_venice) {
		say("torch: disabled: this board's board.dts lists no \"torch-pm8350c\"\n");
		level = 0;
		return;
	}
	if (b->spmi.core == 0 || b->spmi.channels == 0) {
		say("torch: disabled: the SoC file's spmi { } does not say where the arbiter and its channels are\n");
		level = 0;
		return;
	}
	if (is_venice) {
		flash.name = "the PMH0101's flash LED module (led-0)";
		alarm.name = "the PMH0101's temperature alarm";
		flash.id = b->torch.flash != 0 ? b->torch.flash : PMH0101_FLASH_ID;
		alarm.id = b->torch.temp_alarm != 0 ? b->torch.temp_alarm : PMH0101_TEMP_ALARM_ID;
		(void)PE_parse_boot_argn("torch_ma", &req_ma, sizeof(req_ma));
		(void)PE_parse_boot_argn("torch_ms", &req_ms, sizeof(req_ms));
		torch_cap_ma = pmh0101_clamp_current_ma(req_ma, PMH0101_LED0_MAX_MA);
		if (torch_cap_ma == 0u) {
			torch_cap_ma = PMH0101_LED0_DEFAULT_MA;
		}
		pulse_ms = pmh0101_clamp_timeout_ms(req_ms, PMH0101_LED0_MAX_MS);
		say("torch: venice pmh0101 flash=0x%03x alarm=0x%03x cap_ma=%u(max=500) pulse_ms=%u(max=300) torch_arm=%u\n",
		    flash.id, alarm.id, torch_cap_ma, pulse_ms, torch_armed ? 1u : 0u);
	} else {
		if (b->torch.flash == 0 || b->torch.temp_alarm == 0) {
			say("torch: disabled: the board file does not say which peripherals of the PMIC the light is (torch { })\n");
			level = 0;
			return;
		}
		flash.id = b->torch.flash;
		alarm.id = b->torch.temp_alarm;
	}
	level = level > 3 ? 3 : level;
	if (kernel_thread_start(torch_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

void
hakios_torch_quiesce(void)
{
	uint8_t module = 0xff, channels = 0xff, target = 0xff;

	if (level < 2) {
		return;
	}
	if (!torch_armed) {
		if (cdev_created) {
			__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
			for (unsigned i = 0; i < 100 && __atomic_load_n(&writing, __ATOMIC_SEQ_CST); i++) {
				wait_ms(1);
			}
			emit_cdev_tl("quiesce", 0u, dry_state.shown, dry_state.last_itarget,
			    dry_state.last_timer, dry_state.dry_wr, dry_state.times, dry_state.cut, dry_state.warm_hits);
		}
		return;
	}
	if (flash.write == 0) {
		return;
	}
	__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
	for (unsigned i = 0; i < 100 && __atomic_load_n(&writing, __ATOMIC_SEQ_CST); i++) {
		wait_ms(1);
	}
	if (lit) {
		broken = false;
		say("torch: at the run's end: the light %s\n", dark() ? "switched off" : "COULD NOT BE SWITCHED OFF");
	}
	say("torch: what happened in this run (%u events):\n", noted);
	for (unsigned i = noted > NOTES ? noted - NOTES : 0; i < noted; i++) {
		say("torch:   %s\n", notes[i % NOTES]);
	}
	(void)spmi_read(&flash, FLASH_MODULE_EN, &module, 1);
	(void)spmi_read(&flash, FLASH_EN_LED_CTRL, &channels, 1);
	(void)spmi_read(&flash, FLASH_ITARGET0, &target, 1);
	say("torch: at the run's end the module reads: enable 0x%02x, channels 0x%02x, target 0x%02x%s\n", module, channels, target,
	    module == 0 && (channels & 0x01) == 0 && target == 0 ? " (dark)" : " (NOT DARK)");
}
