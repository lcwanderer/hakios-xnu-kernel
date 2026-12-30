/* SPDX-License-Identifier: APSL-2.0 */
/*
 * A vibration motor: a linear resonant actuator driven by an
 * Awinic AW86927 (chip ID 0x9270), Android's "haptic_hv" (Xiaomi's driver aw8692x, version 1.7.0).
 * Which pins the chip is on and the motor's calibration are the board's (haptic { }, board/board.h);
 * the chip's registers and Android's values for them are this driver's. On the phone it was written
 * for, from Android's own device tree, its kernel's log and the chip's registers as Android leaves
 * them (read from sysfs, read-only):
 *
 *   I2C        the serial engine 9 (qupv3_se9_i2c at 0xa84000, function qup11 on GPIO 36 data and
 *              37 clock, internal pull-ups, 400 kHz under Android), address 0x5a; done by hand here
 *              (board/i2c_gpio.h), the two pins taken for each transaction and given back as they
 *              were found
 *   reset      GPIO 35, high = running (Android: low for 5 ms, then high, at its driver's start)
 *   interrupt  GPIO 18, pulled up, low when the chip has something to say (not used: polled)
 *   the motor  f0 175.5 Hz as Android calibrated it (f0_pre 170.0 Hz, calibration data 0x0d)
 *   effects    Android's RAM waveforms, /vendor/firmware/aw8697_haptic.bin of the phone (fw-haptic/
 *              here, not in the repository; userland/build.sh puts it into /fw of the system image):
 *              eleven of them, 1..10 short (Android's effects 0..9), 11 the one looped for a
 *              vibration of some length
 *
 * Nothing here is done unless a boot-arg asks for it:
 *
 *   haptic=1   a look, reading only: the pins, and whether the chip answers (its ID and registers,
 *              against what Android leaves in them). Out of Android's bootloader the reset pin is an
 *              input with a pull-down: the chip is held in reset and does not answer.
 *   haptic=2   ... and the reset released as Android's driver releases it (low 5 ms, then high; it
 *              stays released until the run ends), and the chip's registers read as they come out
 *              of reset, against Android's. Nothing is written to the chip.
 *   haptic=3   ... and Android's configuration written (every write read back), Android's
 *              waveforms loaded into its RAM and read back; then standby. Nothing moves.
 *   haptic=4   ... and one short effect played (haptic_effect=N, default 1: Android's effect 0)
 *   haptic=5   ... configured and loaded as for 3, and instead of the effect the motor for Darwin until
 *              the run ends: what Darwin plays on its "Actuator" device (the HAL plug-in's,
 *              components/audio/audio_plugin.c: the system's feedbacks and vibrations, CoreHaptics'
 *              patterns, UIKit's feedbacks) is written to /dev/hakios-haptic as samples of one
 *              channel, and the motor plays Android's waveforms by it: each waveform of Darwin's (a
 *              stretch of samples after a pause) a short tap (waveform 1), and one that goes on for
 *              longer than a tap the waveform Android loops for vibrations (11), until it ends -- or
 *              for HAPTIC_MAX_MS at most, after which the motor rests for as long before it plays
 *              again. The gain follows how loud Darwin's waveform is: Android's own (0x80) from a third
 *              of full scale up, five eighths of it for the softest, never above it (gain_for()).
 *              A tap starts as soon as that loudness is known -- a third of full scale reached, or 256
 *              frames of the waveform heard, or the waveform over (boot-arg haptic_settle) -- 0.4 to
 *              6 ms after Darwin's first write of it (it writes 5 ms ahead of when it means it played);
 *              the tap's registers are set while the chip waits, so the start is one write of the go bit.
 *
 *   haptic_tap_gain=N  with 5: every tap at this one gain (1..0x80, Android's; more is taken as 0x80), whatever
 *              Darwin's loudness, and as the shortest of Android's short waveforms (1..10, by their lengths
 *              in the file), started as soon as Darwin's waveform is heard. 0, the default: taps as above.
 *              Vibrations are played as above either way. A tap chosen by the first milliseconds of
 *              Darwin's waveform comes out strong or weak by chance, a tap of 23 to 35 ms is felt as a
 *              buzz rather than a click, and so is the short one played strong: one short tick at a low
 *              fixed gain is what felt like a click. After the OnePlus Nord 2 port of iOS
 *              (frxncyyy/ios-denniz, its haptic pieces 0611 to 0618, the finding only), whose user settled
 *              on an 11.8 ms tick at gain 0x57 for an AW8697.
 *
 *   4 and 5 play Android's waveforms only once they are loaded: without the file (or with one that does
 *   not add up) nothing is played, and that is said -- not whatever the chip's RAM holds after its reset.
 *
 * Limits, whatever asks: Android's own values only (its gain 0x80, its boost and drive levels, its
 * waveforms); no effect longer than HAPTIC_MAX_MS, and the chip is told to stop and put into
 * standby when that is over whether it has stopped or not; any fault the chip reports (under-
 * voltage, over-current, over-temperature, the boost's short circuit or over-voltage), a write that
 * does not read back or a byte nobody acknowledges, and the chip is put into reset and nothing more
 * is done for the rest of the run. At the run's end (and on a panic's way out) the chip goes back
 * into reset. Nothing is written anywhere but to the chip's registers and its RAM.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include "venice_desktop_defaults.h"
#include <miscfs/devfs/devfs.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/board/audio.h>
#include <sys/board/input.h>

#include "kernel.h"
#include "board.h"
#include "log.h"
#include "venice_haptic_abi.h"
#include "venice_flash_led.h"

extern void hakios_spmi_lock(void);
extern void hakios_spmi_unlock(void);
extern void HakiosHapticsReady(void);             /* iokit/Kernel/BoardHaptics.cpp */
extern void HakiosHapticsGone(void);

static vm_offset_t tlmm;
static uint32_t level;
static bool broken, released, leaving;
static uint32_t tap_gain;                       /* haptic_tap_gain=: every tap's gain, 0 for gain_for()'s */
static unsigned tap_waveform = 1;               /* the waveform a tap plays: 1, or with tap_gain the shortest */

/* every line to the loader's log as well (and to the console when that may be written) */
HAKIOS_DEFINE_SAY(!leaving && ml_get_interrupts_enabled())

#include "mmio.h"
#include "spmi.h"
#include "time.h"

#define wait_ms(ms)             hakios_wait_ms((ms), leaving)   /* (spun on the way out) */

/* ---- pins ------------------------------------------------------------------------------------------ */

#define TLMM_PHYS               (hakios_board()->pins.tlmm)     /* the SoC file's pins { } */
#define HAKIOS_TLMM             tlmm
#include "tlmm.h"                    /* a pin's two registers, and the four things done with them */

/* which pins: the board's haptic { } (on the phone this was written for: 36 data, 37 clock, 35 reset, 18 interrupt) */
#define PIN_SDA                 (hakios_board()->haptic.sda)
#define PIN_SCL                 (hakios_board()->haptic.scl)
#define PIN_RESET               (hakios_board()->haptic.reset)
#define PIN_INT                 (hakios_board()->haptic.interrupt)

static void
show_pins(void)
{
	const struct {
		unsigned pin;
		const char *what;
	} pins[] = { { PIN_SDA, "I2C data" }, { PIN_SCL, "I2C clock" }, { PIN_RESET, "reset" }, { PIN_INT, "interrupt" } };

	for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
		uint32_t cfg = rd(GPIO_CFG(pins[i].pin)), io = rd(GPIO_IO(pins[i].pin));

		say("haptic: gpio%u (%s): function %u, pull %u, %u mA, %s, reads %u\n", pins[i].pin, pins[i].what, (cfg >> 2) & 15,
		    cfg & 3, (((cfg >> 6) & 7) + 1) * 2, (cfg & CFG_OUTPUT) ? (io & 2 ? "drives high" : "drives low") : "input", io & 1);
	}
}

/* the reset pin as an output of the GPIO function, driving `high' (2 mA, no pull, as Android has it) */
static void
reset_pin(bool high)
{
	wr(GPIO_IO(PIN_RESET), high ? 2 : 0);
	wr(GPIO_CFG(PIN_RESET), CFG_OUTPUT);
	released = high;
}

/* ---- I2C by hand (as in board/speaker.c) ---------------------------------------------------------- */

#include "i2c_gpio.h"                /* the two lines, a bit, a byte, the bus taken and given back */

static struct i2c_gpio i2c_bus;          /* (its two pins: the board's, at the start) */

static bool
bus_take(void)
{
	if (i2c_gpio_take(&i2c_bus)) {
		return true;
	}
	say("haptic: the I2C bus is not at rest (gpio%u reads %u, gpio%u reads %u): not touched\n", PIN_SDA,
	    i2c_gpio_level(PIN_SDA), PIN_SCL, i2c_gpio_level(PIN_SCL));
	return false;
}

static void
bus_give_back(void)
{
	i2c_gpio_give_back(&i2c_bus);
}

#define AW_ADDRESS              0x5a

/* `count' 8-bit registers from `reg' on (the chip's address counts up, but for its RAM data port) */
static bool
regs_read(uint8_t reg, uint8_t *values, unsigned count)
{
	bool answered;

	if (!bus_take()) {
		return false;
	}
	i2c_gpio_start(&i2c_bus);
	answered = i2c_gpio_write(&i2c_bus, AW_ADDRESS << 1) && i2c_gpio_write(&i2c_bus, reg);
	if (answered) {
		i2c_gpio_start(&i2c_bus);
		answered = i2c_gpio_write(&i2c_bus, AW_ADDRESS << 1 | 1);
	}
	for (unsigned i = 0; answered && i < count; i++) {
		values[i] = i2c_gpio_read(&i2c_bus, i + 1 < count);
	}
	i2c_gpio_stop(&i2c_bus);
	bus_give_back();
	return answered;
}

static bool
regs_write(uint8_t reg, const uint8_t *values, unsigned count)
{
	bool answered;

	if (!bus_take()) {
		return false;
	}
	i2c_gpio_start(&i2c_bus);
	answered = i2c_gpio_write(&i2c_bus, AW_ADDRESS << 1) && i2c_gpio_write(&i2c_bus, reg);
	for (unsigned i = 0; answered && i < count; i++) {
		answered = i2c_gpio_write(&i2c_bus, values[i]);
	}
	i2c_gpio_stop(&i2c_bus);
	bus_give_back();
	return answered;
}

/* ---- the chip -------------------------------------------------------------------------------------- */

#define AW_RSTCFG               0x00            /* 0xaa: a soft reset */
#define AW_SYSST                0x01
#define AW_SYSINT               0x02            /* read: cleared */
#define AW_SYSINTM              0x03
#define AW_PLAYCFG1             0x06            /* [7] boost on, [6:0] its voltage */
#define AW_PLAYCFG2             0x07            /* the gain */
#define AW_PLAYCFG3             0x08            /* [1:0] the play mode: 0 RAM */
#define AW_PLAYCFG4             0x09            /* [1] stop, [0] go */
#define AW_WAVCFG1              0x0a            /* the first waveform to play, 1..127 (0: the end) */
#define AW_WAVCFG2              0x0b
#define AW_WAVCFG9              0x12            /* [7:4] how often the first is repeated, 15: until told to stop */
#define AW_BASEADDRH            0x2d
#define AW_BASEADDRL            0x2e
#define AW_GLBRD5               0x3f            /* [3:0] the state: 0 standby */
#define AW_RAMADDRH             0x40
#define AW_RAMADDRL             0x41
#define AW_RAMDATA              0x42
#define AW_SYSCTRL3             0x45            /* [5] standby, [2] the RAM open for loading */
#define AW_TMCFG                0x5b            /* 0x7d opens the analog registers 0x70.. for writing, 0 closes them */
#define AW_TRIM_LRA             0x79            /* the motor's f0 calibration */
#define AW_CHIPIDH              0x57
#define AW_CHIPIDL              0x58
#define AW_CHIPID               0x9270

#define SYSINT_FAULTS           0xe6            /* boost short circuit and over-voltage, under-voltage, over-current, over-temperature */
#define HAPTIC_MAX_MS           1000

static void
give_up(const char *why)
{
	broken = true;
	say("haptic: %s: THE CHIP IS PUT INTO RESET (gpio%u low) and nothing more is done\n", why, PIN_RESET);
	if (tlmm != 0) {
		reset_pin(false);
	}
}

static bool
get(uint8_t reg, uint8_t *value)
{
	if (!regs_read(reg, value, 1)) {
		say("haptic: 0x%02x NOT READ\n", reg);
		return false;
	}
	return true;
}

/* One register written and read back. */
static bool
put(uint8_t reg, uint8_t value)
{
	uint8_t after = 0;

	if (broken) {
		return false;
	}
	if (!regs_write(reg, &value, 1)) {
		say("haptic: 0x%02x <- 0x%02x NOT ACKNOWLEDGED\n", reg, value);
		give_up("a write was not acknowledged");
		return false;
	}
	if (!regs_read(reg, &after, 1)) {
		give_up("a register could not be read back");
		return false;
	}
	say("haptic: 0x%02x <- 0x%02x, reads 0x%02x%s\n", reg, value, after, after == value ? "" : ": NOT AS WRITTEN");
	if (after != value) {
		give_up("a register did not read back as written");
		return false;
	}
	return true;
}

/* The chip's interrupt flags (reading clears them): false, and the chip given up on, if one is a fault. */
static bool
healthy(const char *when)
{
	uint8_t flags = 0;

	if (!get(AW_SYSINT, &flags)) {
		give_up("the flags could not be read");
		return false;
	}
	if (flags & SYSINT_FAULTS) {
		say("haptic: %s: the chip reports 0x%02x:%s%s%s%s%s\n", when, flags, flags & 0x80 ? " BOOST SHORT CIRCUIT" : "",
		    flags & 0x40 ? " BOOST OVER-VOLTAGE" : "", flags & 0x20 ? " UNDER-VOLTAGE" : "", flags & 0x04 ? " OVER-CURRENT" : "",
		    flags & 0x02 ? " OVER-TEMPERATURE" : "");
		give_up("a fault");
		return false;
	}
	return true;
}

/* Android's registers as its driver leaves them, read from the phone's sysfs (fw-haptic/android/haptic-sysfs.txt) */
static const uint8_t android_regs[0x7d] = {
	[0x00] = 0x82, [0x01] = 0x10, [0x02] = 0x11, [0x03] = 0x59, [0x04] = 0x09, [0x05] = 0x00, [0x06] = 0x47, [0x07] = 0x80,
	[0x08] = 0x07, [0x09] = 0x00, [0x0a] = 0x0b, [0x12] = 0xf0, [0x18] = 0x1e, [0x19] = 0x8d, [0x1a] = 0x71, [0x1b] = 0x06,
	[0x1c] = 0x58, [0x1d] = 0xcf, [0x1e] = 0x28, [0x1f] = 0x04, [0x20] = 0x06, [0x21] = 0x08, [0x22] = 0x0c, [0x23] = 0x0c,
	[0x24] = 0x62, [0x25] = 0x08, [0x26] = 0xa0, [0x27] = 0x08, [0x28] = 0x8c, [0x2d] = 0x08, [0x2f] = 0x46, [0x33] = 0x01,
	[0x34] = 0x01, [0x35] = 0x01, [0x36] = 0x02, [0x37] = 0x02, [0x38] = 0x02, [0x3b] = 0x05, [0x3c] = 0x08, [0x3e] = 0x1b,
	[0x40] = 0x08, [0x41] = 0x03, [0x45] = 0x12, [0x46] = 0x09, [0x47] = 0x5a, [0x49] = 0x28, [0x4a] = 0xbf, [0x4b] = 0x32,
	[0x4d] = 0x24, [0x4e] = 0x04, [0x4f] = 0x0a, [0x51] = 0x07, [0x57] = 0x92, [0x58] = 0x70, [0x59] = 0x04, [0x5a] = 0x98,
	[0x5d] = 0xf5, [0x5e] = 0x0d, [0x5f] = 0xf5, [0x60] = 0x41, [0x61] = 0xf6, [0x62] = 0x5c, [0x63] = 0x0e, [0x64] = 0xf9,
	[0x68] = 0x05, [0x69] = 0x21, [0x6b] = 0x02, [0x6c] = 0x15, [0x6d] = 0x89, [0x6e] = 0xc2, [0x6f] = 0x48, [0x70] = 0x0f,
	[0x71] = 0x93, [0x72] = 0x69, [0x73] = 0xa4, [0x74] = 0x89, [0x75] = 0x88, [0x77] = 0x40, [0x79] = 0x0d,
};

/* What the chip holds now, against Android's (registers 0x00..0x7c; 0x32 and 0x42 are data ports, not read). */
static void
show_registers(void)
{
	unsigned differ = 0;

	for (unsigned reg = 0; reg <= 0x7c; reg++) {
		uint8_t value = 0;

		if (reg == 0x32 || reg == 0x42) {
			continue;
		}
		if (!regs_read((uint8_t)reg, &value, 1)) {
			say("haptic: 0x%02x NOT READ\n", reg);
			return;
		}
		if (value != android_regs[reg]) {
			differ++;
			say("haptic: 0x%02x = 0x%02x (Android leaves 0x%02x)\n", reg, value, android_regs[reg]);
		}
	}
	say("haptic: %u registers differ from what Android leaves in them\n", differ);
}

static bool
chip_answers(void)
{
	uint8_t id[2] = { 0, 0 };

	if (!regs_read(AW_CHIPIDH, id, 2)) {
		say("haptic: nobody answers at %#x on the bus of gpio%u/%u\n", AW_ADDRESS, PIN_SDA, PIN_SCL);
		return false;
	}
	say("haptic: the chip at %#x is 0x%04x%s\n", AW_ADDRESS, id[0] << 8 | id[1], (id[0] << 8 | id[1]) == AW_CHIPID ? ", an AW86927" :
	    ": NOT THE AW86927 EXPECTED");
	return (id[0] << 8 | id[1]) == AW_CHIPID;
}

/*
 * Android's configuration: the registers its driver sets (and the mainline Linux driver aw86927.c sets the
 * same way), with Android's values -- those that differ from the chip's own after a reset, as the phone
 * showed (haptic=2). Not written: the status and interrupt flags, the RAM's address and data ports, the
 * results of the chip's measurements (0x25..0x28: they do not take what is written, they are what its f0
 * tracking found under Android; 0x4f, 0x51, 0x59, 0x5a likewise), and what is set for each playing (0x08 the mode,
 * 0x0a/0x12 the waveform and its repeats). The values are all read from the chip as Android leaves it.
 */
static const uint8_t android_config[][2] = {
	{ 0x03, 0x59 },         /* the interrupt mask */
	{ 0x06, 0x47 },         /* PLAYCFG1: the boost in bypass, its voltage setting 0x47 (Android's vmax 7938 mV) */
	{ 0x1a, 0x71 },         /* CONTCFG3 */
	{ 0x1d, 0xcf },         /* CONTCFG6: f0 tracking on, the first drive level 0x4f */
	{ 0x1e, 0x28 },         /* CONTCFG7: the second drive level */
	{ 0x2f, 0x46 },         /* the FIFO's thresholds */
	{ 0x36, 0x02 }, { 0x37, 0x02 }, { 0x38, 0x02 },  /* the trigger pins' waveforms (the triggers stay off) */
	{ 0x39, 0x00 }, { 0x3a, 0x00 },  /* ... and off */
	{ 0x46, 0x09 },         /* SYSCTRL4: 24 kHz waveforms, the gain applied as it is */
	{ 0x47, 0x5a },
};
/*
 * ... and the analog ones, behind AW_TMCFG (the boost: skip mode, peak current 3.45 A, peak back, slew).
 * These too are Android's: what the phone's registers hold under Android (they differ from the chip's
 * own after a reset, so Android's driver set them); mainline Linux's aw86927.c sets the same values.
 */
static const uint8_t android_analog[][2] = {
	{ 0x70, 0x0f }, { 0x71, 0x93 }, { 0x72, 0x69 }, { 0x74, 0x89 }, { 0x75, 0x88 },
};
/* ... and Android's f0 calibration of the motor (its log: "f0_cali_data = 0x0D" on the first phone): the board's haptic { } */

/* The analog registers opened or closed for writing (AW_TMCFG reads back as 0 either way: what tells is that the writes stick). */
static bool
unlock(bool open)
{
	uint8_t value = open ? 0x7d : 0x00;

	if (broken || !regs_write(AW_TMCFG, &value, 1)) {
		give_up("the analog registers could not be opened");
		return false;
	}
	say("haptic: 0x%02x <- 0x%02x (the analog registers %s)\n", AW_TMCFG, value, open ? "opened" : "closed");
	return true;
}

static bool
configure(void)
{
	say("haptic: Android's configuration is written\n");
	for (unsigned i = 0; i < sizeof(android_config) / sizeof(android_config[0]); i++) {
		if (!put(android_config[i][0], android_config[i][1])) {
			return false;
		}
	}
	if (!unlock(true)) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(android_analog) / sizeof(android_analog[0]); i++) {
		if (!put(android_analog[i][0], android_analog[i][1])) {
			(void)unlock(false);
			return false;
		}
	}
	if (!put(AW_TRIM_LRA, hakios_board()->haptic.f0_calibration)) {
		(void)unlock(false);
		return false;
	}
	return unlock(false) && healthy("after the configuration");
}

static uint32_t states_seen;           /* the GLBRD5 states seen by the last wait, a bit each */

/*
 * Until the chip says it is in standby (GLBRD5 state 0), at the latest until the clock says `until' (now_us()).
 * By the clock, not by the waits counted: each look is a read on the bus by hand, which takes its own time
 * (more if the chip holds the clock), and counted waits would let the limit grow by all of them.
 */
static bool
wait_standby_until(uint64_t until)
{
	states_seen = 0;
	for (;;) {
		uint8_t state = 0xff;

		if (!get(AW_GLBRD5, &state)) {
			return false;
		}
		states_seen |= 1u << (state & 0x0f);
		if ((state & 0x0f) == 0) {
			return true;
		}
		if (now_us() >= until) {
			return false;
		}
		wait_ms(2);
	}
}

/* ... at most `ms' from now (0: one look) */
static bool
wait_standby(unsigned ms)
{
	return wait_standby_until(now_us() + ms * 1000ull);
}

/*
 * With haptic_tap_gain=: the shortest of Android's short waveforms (1..10; the first of them on a tie) for every
 * tap. The RAM's contents begin with a version byte, then each waveform's start and end address, two bytes each.
 */
static void
choose_tap(const uint8_t *file, uint64_t size, uint32_t base)
{
	uint32_t first = (uint32_t)(file[5] << 8 | file[6]), shortest = 0;
	unsigned count = first > base ? (first - base - 1) / 4 : 0;

	for (unsigned w = 1; w <= 10 && w <= count && 5 + 4ull * w <= size; w++) {
		const uint8_t *entry = file + 5 + 4 * (w - 1);
		uint32_t start = (uint32_t)(entry[0] << 8 | entry[1]), end = (uint32_t)(entry[2] << 8 | entry[3]);

		if (end >= start && (shortest == 0 || end - start + 1 < shortest)) {
			shortest = end - start + 1;
			tap_waveform = w;
		}
	}
	say("haptic: taps at the fixed gain 0x%02x (haptic_tap_gain), as waveform %u, the shortest (%u samples, about %u ms "
	    "at 24 kHz)\n", tap_gain, tap_waveform, shortest, (shortest + 12) / 24);
}

/*
 * Android's waveforms into the chip's RAM: the file is a checksum (16 bits, of all that follows), the
 * address the RAM's contents begin at (0x0800), and those contents -- a version byte, the start and end
 * address of each waveform, the waveforms. Written through the data port with the address counting up,
 * then read back the same way and compared.
 */
static bool
load_waveforms(void)
{
	uint64_t size = 0;
	const uint8_t *file = hakios_wifi_file("aw8697_haptic.bin", &size);
	uint32_t sum = 0, base, length;
	uint8_t address[2], back[64];

	if (file == NULL || size < 8) {
		say("haptic: no aw8697_haptic.bin in fw/ of the small image (fw-haptic/ when it is built)\n");
		return false;
	}
	for (uint64_t i = 2; i < size; i++) {
		sum += file[i];
	}
	if ((sum & 0xffff) != (uint32_t)(file[0] << 8 | file[1])) {
		say("haptic: aw8697_haptic.bin does not add up (%#x, it says %#x): not loaded\n", sum & 0xffff, file[0] << 8 | file[1]);
		return false;
	}
	base = (uint32_t)(file[2] << 8 | file[3]);
	length = (uint32_t)size - 4;
	say("haptic: Android's waveforms: %u bytes from %#x on, %u waveforms\n", length, base, (unsigned)(((file[5] << 8 | file[6]) -
	    base - 1) / 4));
	if (!wait_standby(250) || !put(AW_SYSCTRL3, (uint8_t)(android_regs[AW_SYSCTRL3] | 0x04))) {
		give_up("the RAM could not be opened");
		return false;
	}
	address[0] = (uint8_t)(base >> 8);
	address[1] = (uint8_t)base;
	if (!put(AW_BASEADDRH, address[0]) || !put(AW_BASEADDRL, address[1]) || !regs_write(AW_RAMADDRH, address, 2)) {
		give_up("the RAM's address could not be set");
		return false;
	}
	for (uint32_t at = 0; at < length; at += 32) {
		unsigned n = length - at < 32 ? length - at : 32;

		if (!regs_write(AW_RAMDATA, file + 4 + at, n)) {
			give_up("the RAM could not be written");
			return false;
		}
	}
	if (!regs_write(AW_RAMADDRH, address, 2)) {
		give_up("the RAM's address could not be set again");
		return false;
	}
	for (uint32_t at = 0; at < length; at += sizeof(back)) {
		unsigned n = length - at < sizeof(back) ? length - at : sizeof(back);

		if (!regs_read(AW_RAMDATA, back, n) || memcmp(back, file + 4 + at, n) != 0) {
			say("haptic: the RAM reads back differently at %#x\n", base + at);
			give_up("the waveforms did not load");
			return false;
		}
	}
	if (!put(AW_SYSCTRL3, android_regs[AW_SYSCTRL3])) {
		return false;
	}
	say("haptic: Android's waveforms are in the chip's RAM and read back as written\n");
	if (tap_gain != 0) {
		choose_tap(file, size, base);
	}
	return healthy("after the waveforms");
}

/* One waveform played once (Android's effect `effect' - 1), stopped at HAPTIC_MAX_MS at the latest. */
static bool
play_effect(unsigned effect)
{
	uint64_t began = mach_absolute_time(), ended, started;
	bool done;

	say("haptic: waveform %u is played once, at Android's gain %#x\n", effect, android_regs[AW_PLAYCFG2]);
	if (!wait_standby(250) || !put(AW_PLAYCFG3, 0x04) || !put(AW_WAVCFG1, (uint8_t)effect) || !put(AW_WAVCFG2, 0x00) ||
	    !put(AW_WAVCFG9, 0x00) || !put(AW_PLAYCFG2, android_regs[AW_PLAYCFG2]) || !healthy("before playing")) {
		return false;
	}
	{
		uint8_t go = 0x01;

		if (!regs_write(AW_PLAYCFG4, &go, 1)) {
			give_up("the start was not acknowledged");
			return false;
		}
		started = now_us();
	}
	wait_ms(2);
	done = wait_standby_until(started + HAPTIC_MAX_MS * 1000ull);     /* (HAPTIC_MAX_MS from the start, by the clock) */
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &ended);
	if (!done) {
		uint8_t stop = 0x02;

		say("haptic: STILL PLAYING after %u ms: stopped\n", HAPTIC_MAX_MS);
		(void)regs_write(AW_PLAYCFG4, &stop, 1);
		if (!wait_standby(50)) {
			give_up("it does not stop");
			return false;
		}
	}
	say("haptic: the waveform has played: back in standby after %llu ms (states seen meanwhile: %#x, a bit each; 0 is "
	    "standby)\n", ended / NSEC_PER_MSEC, states_seen);
	return healthy("after playing");
}

/* ---- haptic=5: the motor for Darwin ------------------------------------------------------------------- */

#define ACTIVE_US               30000           /* a write that was not silence counts for this long */
#define SILENT_BELOW            256             /* of 32768: samples no larger are silence */
#define TAP_US                  60000           /* longer than this, and it is a vibration, not a tap */
#define SETTLE_US               8000            /* how long Darwin's waveform is listened to before a tap at most: its loudness */
#define SETTLE_FRAMES           256             /* ... or until this much of it is heard (48 kHz: 5.3 ms), or it has ended, */
#define LOUD_ENOUGH             (32767 / 3)     /* ... or it is this loud already: Android's full gain, which more cannot raise */
#define FOLLOW_US               20000           /* how often a vibration's strength follows Darwin's */

#define TOLD_EVENTS             24              /* the first so many taps and vibrations are each said */

static volatile uint64_t heard_us;              /* when the last write that was not silence came */
static volatile uint64_t quiet_us;              /* when the last write that was silence came */
static volatile uint64_t onset_us;              /* when Darwin's last waveform began: the first write not silence after a pause */
static volatile uint32_t heard_peak;            /* the largest sample of that waveform, or since the service last looked */
static volatile uint32_t onset_frames;          /* how much of that waveform has been heard, in frames from its first loud one */
static uint32_t settle_frames = SETTLE_FRAMES;  /* boot-arg haptic_settle */
static bool staged;                             /* a tap's registers are set (stage_tap()) */
static uint8_t staged_gain;
static uint64_t written_frames;
static uint64_t nonzero_frames;
static uint32_t peak_max_seen;
static unsigned taps, loops, capped;            /* what has been played, for the run's end */

/*
 * Per-T_LRA (6.58 ms = 316 frames @ 48 kHz) continuous FIFO envelope streaming parameters.
 * FIFO bytes in qcom-hv-haptics.ko (fifo_s_dbgfs_read 0xc9b8: ldrsb) are signed 8-bit:
 *   0x00..0x7f = positive amplitude 0..+127 (all retail DTS period=0 waveforms use 0x00..0x7f);
 *   0x80..0xff = negative/inverted-phase -128..-1 (bit 7 is sign bit, NOT overdrive).
 */
#define VENICE_STREAM_WIN_FRAMES       316u  /* 48000 Hz * 0.00658 s = 315.84 frames */
#define VENICE_STREAM_RING_CAP         256u  /* power-of-2 ring (~1.68 s buffered without blocking RT thread) */
#define VENICE_STREAM_RING_MASK        (VENICE_STREAM_RING_CAP - 1u)
#define VENICE_STREAM_GATE             SILENT_BELOW /* 256 / 32767 noise floor gate -> 0x00 */
#define VENICE_STREAM_PARTIAL_FLUSH_US 8000u /* flush lone <316-frame UI click after 8 ms silence (>5.33 ms callback) */
#define VENICE_STREAM_TAIL_SILENT_US   20000u /* brake-stop if producer goes silent after draining FIFO */

struct venice_stream_item {
	uint16_t peak;
	uint8_t  amp;      /* 0x00 = silence (triggers brake stop), 0x01..0x7f = positive envelope */
	uint8_t  full_win; /* 1 = complete 316-frame window (or explicit silence), 0 = flushed partial UI click */
};

static bool venice_hap_is_active(void);
static void venice_stream_enqueue(uint32_t peak, uint8_t amp, uint8_t full_win);
static void venice_stream_note_acc_us(uint64_t now);
static uint32_t venice_stream_acc_frames_get(void);
static void venice_stream_acc_reset(void);
static uint32_t venice_stream_acc_peak_get(void);
static void venice_stream_acc_add_sample(uint32_t v, bool *wake_out);
static bool venice_stream_last_silent_get(void);
static void venice_stream_last_silent_set(bool v);
static void venice_stream_publish_partial(uint32_t peak, uint64_t now);
static void venice_pretend_post(uint32_t peak, bool active);

/*
 * Deadzone-compensated nonlinear (integer sqrt) FIFO amplitude curve (ZERO FP/SIMD):
 * Recalibrated for haptic_v24 (default 1650 mV, tunable 800..3600 mV matching stock wf-vmax-mv):
 *   - peak <= gate (256):        0x00 (silence)
 *   - gate < peak < 32767:       0x28..0x7f (40..127, 31.5..100% of VMAX)
 *                                rising smoothly via isqrt((peak - gate) * 128).
 *   - peak >= 32767:             0x7f (127, 100% of VMAX)
 * Strictly monotonic, bit 7 ALWAYS 0, max intermediate (32510 * 128 = 4,161,280 < 2^22).
 */
#define VENICE_FIFO_AMP_FLOOR          0x28u  /* 40/127 = 31.5% softened startup floor (above v22 0x1c, below v23 0x2c) */
#define VENICE_FIFO_AMP_ISQRT_MAX      2039u  /* floor(sqrt((32767 - 256) * 128)) */

static uint32_t
venice_isqrt_u32(uint32_t n)
{
	uint32_t bit = 1u << 22;
	uint32_t res = 0u;

	while (bit > n) {
		bit >>= 2;
	}
	while (bit != 0u) {
		if (n >= res + bit) {
			n -= res + bit;
			res = (res >> 1) + bit;
		} else {
			res >>= 1;
		}
		bit >>= 2;
	}
	return res;
}

static uint8_t
venice_fifo_amp_for_peak(uint32_t peak)
{
	uint32_t x, root, val;

	if (peak <= VENICE_STREAM_GATE) {
		return 0x00u;
	}
	if (peak >= 32767u) {
		return 0x7fu;
	}
	x = peak - VENICE_STREAM_GATE;
	root = venice_isqrt_u32(x * 128u);
	val = VENICE_FIFO_AMP_FLOOR + (root * (0x7fu - VENICE_FIFO_AMP_FLOOR)) / VENICE_FIFO_AMP_ISQRT_MAX;
	return (uint8_t)(val > 0x7fu ? 0x7fu : val);
}

/* From the audio server's I/O thread: never waits. */
static int
haptic_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t samples[256];
	int error = 0;
	bool wake = false;
	bool vhap = venice_hap_is_active();
	uint64_t now = now_us();

	if (vhap) {
		venice_stream_note_acc_us(now);
	}
	while (uio_resid(uio) >= 2) {
		user_ssize_t bytes = uio_resid(uio);
		uint32_t peak = 0;
		unsigned count;

		if (bytes > (user_ssize_t)sizeof(samples)) {
			bytes = sizeof(samples);
		}
		bytes &= ~(user_ssize_t)1;
		if ((error = uiomove((caddr_t)samples, (int)bytes, uio)) != 0) {
			break;
		}
		count = (unsigned)(bytes / 2);
		unsigned first = count;

		for (unsigned i = 0; i < count; i++) {
			int32_t s = samples[i];
			uint32_t v = s < 0 ? (uint32_t)(-s) : (uint32_t)s;

			if (v > 32767u) {
				v = 32767u;
			}
			peak = v > peak ? v : peak;
			if (v > SILENT_BELOW && first == count) {
				first = i;
			}
			if (vhap) {
				venice_stream_acc_add_sample(v, &wake);
			}
		}
		written_frames += (uint64_t)count;
		if (peak > peak_max_seen) {
			peak_max_seen = peak;
		}
		if (peak > SILENT_BELOW) {
			nonzero_frames += (uint64_t)count;
			uint32_t before = onset_frames;
			bool onset = heard_us == 0 || quiet_us > heard_us || now - heard_us >= ACTIVE_US;

			if (onset) {
				onset_us = now;
				heard_peak = 0;
				before = onset_frames = 0;
			}
			onset_frames = before + count - (onset ? first : 0);
			heard_us = now;
			if (peak > heard_peak) {
				heard_peak = peak;
			}
			if (vhap) {
				venice_stream_note_acc_us(now);
			} else if (onset || (before < settle_frames && onset_frames >= settle_frames) || heard_peak >= LOUD_ENOUGH) {
				/* the service at once, rather than at its next look, when there is something to decide (serve()) */
				thread_wakeup((event_t)(uintptr_t)&onset_frames);
			}
		} else {
			if (vhap) {
				uint32_t af = venice_stream_acc_frames_get();
				uint32_t ap = venice_stream_acc_peak_get();
				if (af > 0u && ap > VENICE_STREAM_GATE) {
					venice_stream_enqueue(ap, venice_fifo_amp_for_peak(ap), 0u);
					venice_stream_last_silent_set(false);
					venice_stream_acc_reset();
					wake = true;
				} else if (af > 0u) {
					venice_stream_acc_reset();
				}
				if (!venice_stream_last_silent_get()) {
					venice_stream_enqueue(0u, 0u, 1u);
					venice_stream_last_silent_set(true);
					wake = true;
				}
				venice_stream_note_acc_us(now);
			} else if (heard_us > quiet_us && onset_frames < settle_frames) {
				quiet_us = now;
				thread_wakeup((event_t)(uintptr_t)&onset_frames);  /* a waveform shorter than the settling: it has ended */
			}
			quiet_us = now;
		}
	}
	if (vhap) {
		uint32_t af = venice_stream_acc_frames_get();
		uint32_t ap = venice_stream_acc_peak_get();
		if (af > 0u && ap > VENICE_STREAM_GATE) {
			venice_stream_publish_partial(ap, now);
			venice_stream_last_silent_set(false);
		} else {
			venice_stream_publish_partial(0u, now);
		}
		if (wake) {
			thread_wakeup((event_t)(uintptr_t)&onset_frames);
		}
	}
	return error;
}

/*
 * A test's stand-in for Darwin's waveform (board/mic.c, mic_tap=1: the microphone hears the motor): as if
 * a write of this loudness (of 32767) had just come, or silence for 0. The service plays it with all its
 * own limits, as it plays Darwin's.
 */
void
hakios_haptic_pretend(uint32_t peak)
{
	uint64_t now;

	if (level == 0) {
		return;
	}
	now = now_us();
	if (venice_hap_is_active()) {
		if (peak <= SILENT_BELOW) {
			venice_pretend_post(0u, false);
			quiet_us = now;
			thread_wakeup((event_t)(uintptr_t)&onset_frames);
			return;
		}
		venice_pretend_post(peak > 32767u ? 32767u : peak, true);
		heard_us = now;
		if (peak > heard_peak) {
			heard_peak = peak;
		}
		thread_wakeup((event_t)(uintptr_t)&onset_frames);
		return;
	}
	if (peak <= SILENT_BELOW) {
		quiet_us = now;
		thread_wakeup((event_t)(uintptr_t)&onset_frames);
		return;
	}
	if (heard_us == 0 || quiet_us > heard_us || now - heard_us >= ACTIVE_US) {
		onset_us = now;
		heard_peak = 0;
		onset_frames = 0;                       /* (no samples: settled by the clock, SETTLE_US) */
	}
	heard_us = now;
	if (peak > heard_peak) {
		heard_peak = peak;
	}
	thread_wakeup((event_t)(uintptr_t)&onset_frames);
}

static int
haptic_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
haptic_ioctl(__unused dev_t dev, unsigned long cmd, caddr_t data, __unused int fflag, __unused struct proc *p);

static const struct cdevsw haptic_cdevsw = {
	.d_open = haptic_open, .d_close = haptic_open, .d_read = eno_rdwrt, .d_write = haptic_write,
	.d_ioctl = haptic_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

/* Start a waveform without waiting for it: once, or (`forever') until stopped. */
static bool
start_waveform(unsigned waveform, bool forever, uint8_t gain)
{
	uint8_t go = 0x01;

	staged = false;
	if (!put(AW_PLAYCFG3, 0x04) || !put(AW_WAVCFG1, (uint8_t)waveform) || !put(AW_WAVCFG2, 0x00) ||
	    !put(AW_WAVCFG9, forever ? 0xf0 : 0x00) || !put(AW_PLAYCFG2, gain)) {
		return false;
	}
	if (!regs_write(AW_PLAYCFG4, &go, 1)) {
		give_up("the start was not acknowledged");
		return false;
	}
	return true;
}

static bool
stop_waveform(void)
{
	uint8_t stop = 0x02;

	if (!regs_write(AW_PLAYCFG4, &stop, 1) || !wait_standby(50)) {
		give_up("it does not stop");
		return false;
	}
	return true;
}

/*
 * A tap's registers set beforehand, while the chip waits in standby: then the tap itself is one write
 * of the go bit (and of the gain, when it is not the last one), about 0.3 ms on this bus, where all of
 * start_waveform()'s writes, each read back, take some 4.5 ms. Nothing else writes them between taps;
 * a vibration (start_waveform(11, true, ...)) does, and they are set again once it is over.
 */
static void
stage_tap(void)
{
	uint8_t gain = tap_gain != 0 ? (uint8_t)tap_gain : android_regs[AW_PLAYCFG2];

	staged = put(AW_PLAYCFG3, 0x04) && put(AW_WAVCFG1, (uint8_t)tap_waveform) && put(AW_WAVCFG2, 0x00) &&
	    put(AW_WAVCFG9, 0x00) && put(AW_PLAYCFG2, gain);
	staged_gain = gain;
}

static bool
start_tap(uint8_t gain)
{
	uint8_t go = 0x01;

	if (!staged) {
		return start_waveform(tap_waveform, false, gain);
	}
	if (gain != staged_gain) {
		if (!put(AW_PLAYCFG2, gain)) {
			return false;
		}
		staged_gain = gain;
	}
	if (!regs_write(AW_PLAYCFG4, &go, 1)) {
		give_up("the start was not acknowledged");
		return false;
	}
	return true;
}

/* the chip's state (GLBRD5: 0 standby, 7 and 11 seen while a waveform plays), 0xff if it cannot be read */
static unsigned
chip_state(void)
{
	uint8_t state = 0xff;

	return get(AW_GLBRD5, &state) ? state & 0x0f : 0xff;
}

/*
 * How strong to play what Darwin plays. Darwin drives its Taptic Engine with waveforms far under full
 * scale for most feedbacks (a tap's peak anywhere from 1000 to 33000 of 32768, a vibration's
 * about 17000), and followed in proportion (gain = Android's * peak / full scale) most of them came
 * out at a tenth of Android's gain or less: not felt at all. Android plays its own clicks and
 * vibrations at its gain, 0x80. So: Android's gain from a third of full scale up, and below that
 * down to five eighths of it for the softest -- never above Android's.
 */
static uint8_t
gain_for(uint32_t peak)
{
	uint32_t top = android_regs[AW_PLAYCFG2], low = top * 5 / 8, third = LOUD_ENOUGH;

	return (uint8_t)(peak >= third ? top : low + (top - low) * peak / third);
}

static void
serve(void)
{
	enum { HAP_IDLE, HAP_TAP, HAP_LOOP, HAP_REST } state = HAP_IDLE;
	uint64_t since = 0, rest_until = 0, last_look = 0, tap_onset = 0, followed = 0;
	uint8_t playing_gain = 0;
	unsigned follows = 0;                   /* how often the vibration playing now has changed strength */
	int major = cdevsw_add(-1, &haptic_cdevsw);

	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-haptic") == NULL) {
		say("haptic: /dev/hakios-haptic cannot be made\n");
		return;
	}
	say("haptic: THE MOTOR PLAYS WHAT DARWIN PLAYS ON ITS ACTUATOR (/dev/hakios-haptic) from here on, until the run ends\n");
	HakiosHapticsReady();           /* the service Darwin's haptic server waits for (iokit/Kernel/BoardHaptics.cpp) */
	while (!broken) {
		uint64_t now = now_us();
		bool active = heard_us != 0 && now - heard_us < ACTIVE_US;
		uint32_t peak = heard_peak;
		uint8_t gain = gain_for(peak);
		uint8_t tap = tap_gain != 0 ? (uint8_t)tap_gain : gain ? gain : 1;
		uint64_t settle = tap_gain != 0 ? 0 : SETTLE_US;        /* (a fixed gain needs no loudness heard first) */

		switch (state) {
		case HAP_IDLE:
		case HAP_TAP:
			/*
			 * A waveform of Darwin's that has begun (after a pause: a tap of a series is a tap of its own) is
			 * a tap -- once its first milliseconds are heard: a waveform begins softly, and they say how
			 * loud it is; one that goes on without a pause, a vibration.
			 */
			if (active && onset_us != tap_onset && (onset_frames >= settle_frames || peak >= LOUD_ENOUGH ||
			    quiet_us > heard_us || now - onset_us >= settle)) {
				uint64_t began = onset_us;

				if (state == HAP_TAP && !wait_standby(0) && !stop_waveform()) {
					break;
				}
				/* (a fault the chip latched in the last tap, after the last look below, is found here, not once the next plays) */
				if (!healthy("before a tap") || !(state == HAP_IDLE ? start_tap(tap) : start_waveform(tap_waveform, false, tap))) {
					break;
				}
				state = HAP_TAP;
				since = now;
				tap_onset = began;
				taps++;
				if (taps + loops <= TOLD_EVENTS) {
					uint64_t started = now_us() - began;

					wait_ms(4);
					say("haptic: tap %u: Darwin's waveform peaks at %u of 32768: Android's waveform %u at gain 0x%02x; the "
					    "chip's state %u; started %llu us after the waveform's first write\n", taps, peak, tap_waveform, tap,
					    chip_state(), started);
				}
				break;
			}
			if (state == HAP_IDLE) {
				break;
			}
			if (active && quiet_us < tap_onset && now - since > TAP_US) {
				if (stop_waveform() && healthy("before a vibration") && start_waveform(11, true, gain ? gain : 1)) {
					state = HAP_LOOP;
					since = followed = now;
					playing_gain = gain ? gain : 1;
					follows = 0;
					loops++;
					heard_peak = 0;
					if (taps + loops <= TOLD_EVENTS) {
						wait_ms(4);
						say("haptic: vibration %u: Darwin goes on playing (peak %u): Android's waveform 11 over and over at "
						    "gain 0x%02x, %u ms at most; the chip's state %u\n", loops, peak, gain ? gain : 1,
						    HAPTIC_MAX_MS, chip_state());
					}
				}
			} else if (!active && now - since > TAP_US) {
				state = wait_standby(0) || stop_waveform() ? HAP_IDLE : state;
			}
			break;
		case HAP_LOOP:
			/* as strong as Darwin's waveform is now (Android's gain at full scale, never more) */
			if (active && now - followed >= FOLLOW_US) {
				followed = now;
				heard_peak = 0;
				if (peak != 0 && (gain > playing_gain + 8 || gain + 8 < playing_gain)) {
					if (!put(AW_PLAYCFG2, gain)) {
						break;
					}
					playing_gain = gain;
					follows++;
				}
			}
			if (!active || now - since > HAPTIC_MAX_MS * 1000ull) {
				bool cut = now - since > HAPTIC_MAX_MS * 1000ull;

				if (cut) {
					capped++;
					rest_until = now + HAPTIC_MAX_MS * 1000ull;
				}
				if (stop_waveform()) {
					state = rest_until > now ? HAP_REST : HAP_IDLE;
					if (taps + loops <= TOLD_EVENTS + 1) {
						say("haptic: vibration %u: %s after %llu ms (its strength changed %u times, last to gain 0x%02x); "
						    "the chip is in standby\n", loops, cut ? "CUT at the limit" : "Darwin stopped, and so does the motor",
						    (now - since) / 1000, follows, playing_gain);
					}
				}
			}
			break;
		case HAP_REST:
			if (now >= rest_until) {
				state = HAP_IDLE;
			}
			break;
		}
		if (!broken && state != HAP_IDLE && state != HAP_REST && now - last_look > 50000) {
			last_look = now;
			if (!healthy("while playing")) {
				break;
			}
		}
		if (state == HAP_IDLE && !staged && !active && !broken) {
			stage_tap();
		}
		/* a look every 4 ms, or at once when haptic_write() has something to decide */
		if (leaving) {
			wait_ms(4);
		} else {
			assert_wait_timeout((event_t)(uintptr_t)&onset_frames, THREAD_UNINT, 4000, NSEC_PER_USEC);
			thread_block(THREAD_CONTINUE_NULL);
		}
	}
	say("haptic: the motor is given up on (%u taps and %u vibrations played, %u cut at %u ms)\n", taps, loops, capped,
	    HAPTIC_MAX_MS);
	/* the service taken away: audiomxd is not to go on being told that the firmware is ready (not on the way out, where
	 * the chip was put into reset by the run's end, not by a fault, and IOKit is not to be asked to do anything) */
	if (!leaving) {
		HakiosHapticsGone();
	}
}

static void
haptic_thread(__unused void *parameter, __unused wait_result_t result)
{
	tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
	say("haptic: level %u: %s\n", level, level == 1 ? "a look, reading only" : level == 2 ? "the reset released, registers read" :
	    level == 3 ? "the chip configured and its waveforms loaded, nothing played" : level == 4 ? "one effect played" :
	    "the motor for Darwin");
	show_pins();
	if (level >= 2 && !((rd(GPIO_CFG(PIN_RESET)) & CFG_OUTPUT) && (rd(GPIO_IO(PIN_RESET)) & 2))) {
		/* (Android's driver: the pin low, 5 ms, high, and the chip ready for I2C 8 ms later) */
		say("haptic: the reset is released: gpio%u low for 5 ms, then high\n", PIN_RESET);
		reset_pin(false);
		wait_ms(5);
		reset_pin(true);
		wait_ms(8);
	} else if (level >= 2) {
		/*
		 * Found released (a run before this one that did not get to put it back, a panic on the way out): this run is
		 * the chip's all the same, and the run's end holds it in reset as if this run had let it out.
		 */
		say("haptic: the reset is found released already (gpio%u drives high)\n", PIN_RESET);
		released = true;
	}
	if (!chip_answers()) {
		say("haptic: (the reset pin %s)\n", (rd(GPIO_CFG(PIN_RESET)) & CFG_OUTPUT) && (rd(GPIO_IO(PIN_RESET)) & 2) ?
		    "drives high: the chip should answer" : "does not drive high: the chip is held in reset or not powered");
		if (released) {
			give_up("the chip does not answer");
		}
	} else {
		show_registers();
		if (level >= 3 && configure()) {
			if (!load_waveforms()) {
				if (level >= 4 && !broken) {
					say("haptic: Android's waveforms are not in the chip's RAM: nothing is played (not whatever the RAM "
					    "holds after the chip's reset)\n");
				}
			} else if (level == 4) {
				uint32_t effect = 1;

				PE_parse_boot_argn("haptic_effect", &effect, sizeof(effect));
				if (effect < 1 || effect > 10) {
					effect = 1;     /* (the short ones only) */
				}
				(void)play_effect(effect);
			} else if (level == 5) {
				serve();
			}
		}
	}
	say("haptic: done\n");
	thread_terminate(current_thread());
}

static bool
is_sm8950(const struct hakios_board *board)
{
	return board != NULL && board->soc != NULL && strcmp(board->soc, "sm8950") == 0;
}

/*
 * SM8950 ("venice", Xiaomi 18 M261DB) PMIH010X @ SPMI bus 1, SID 7 HV-Haptics probe:
 * qcom,canoe-spmi-pmic-arb (core=0x0c400000, chnl_map=0x0c403000, obsrvr=0x0c4c0000):
 *   spmi0_bus (N0 = core+0x04): cnfg=0x0c426000, chnl_owner=0x0c42a000, APIDs [0 .. N0-1]
 *   spmi1_bus (N1 = core+0x08): cnfg=0x0c437000, chnl_owner=0x0c43b000, APIDs [N0 .. N0+N1-1]
 * PMIH010X (sid=7) qcom,hv-haptics@f000 (reg=<0xf000 0xf100 0xf200>) lives on spmi1_bus.
 * Reads only REVID/TYPE/SUBTYPE/INT_RT_STS and status registers via SPMI v8.5 observer (zero writes).
 */
#define VENICE_HAP_SID          7u
#define VENICE_HAP_PPID_CFG     0x7f0u  /* PMIH010X 0xf000: HAP_CFG */
#define VENICE_HAP_PPID_PTN     0x7f1u  /* PMIH010X 0xf100: HAP_PTN */
#define VENICE_HAP_PPID_HBST    0x7f2u  /* PMIH010X 0xf200: HAP_HBOOST */
#define VENICE_SPMI1_CHNL_OWNER 0x0c43b000u
#define VENICE_SPMI_CHNLS_FALLBACK 0x0c900000u
#define ARB_V8_CHANNELS1        0x008u
#define ARB_V8_MAX_APIDS        (ARB_V8_TABLE_SIZE / 4u) /* 8192 global APIDs */

/* PMIH010X HAP525_HV registers verified against qcom-hv-haptics.ko & M261DB android.fdt */
#define PMIH_HAP_DRV_STS        0x0bu   /* [1:0] idle/ready == 0 or 3 */
#define PMIH_HAP_VMAX_CFG_INFO  0x0du   /* bit 1 (0x02): 50 mV/LSB (max 10V) vs 32 mV/LSB (max 6V) */
#define PMIH_HAP_EN_CTL         0x46u   /* 0x80 enable, 0x00 disable */
#define PMIH_HAP_VMAX_CFG       0x48u   /* vmax_mv / step_mv */
#define PMIH_HAP_DRV_SIG_CFG    0x49u   /* mask 0x13: qcom,drv-sig-shape (DTS=1) */
#define PMIH_HAP_FIFO_CFG       0x4au   /* bit 2 (0x04) cleared for hw_type >= 4 */
#define PMIH_HAP_TRIG_PRIORITY  0x4bu   /* PMIH010X haptics trigger arbitration only */
#define PMIH_HAP_SWR_IGNORE     0x10u   /* claim local SPMI playback while FIFO active */
#define PMIH_HAP_SWR_ACCESS     0x4eu   /* observe only, never alter SoundWire routing */
#define PMIH_HAP_PLAY           0x4cu   /* 0x88 = EN_PLAY (0x80) | BRAKE_EN (0x08) | SRC_FIFO (0x00) */
/* Xiaomi haptics_upload_effect 0x3fe0 and haptics_load_predefined_effect
 * 0x9e50 select FIFO with zero. 5 is preloaded pattern memory. */
#define PMIH_HAP_PLAY_SRC_FIFO  0x00u
#define PMIH_HAP_SEL_LO         0x70u
#define PMIH_HAP_SEL_HI         0x71u
#define PMIH_HAP_STATUS_MSB     0x09u
#define PMIH_HAP_IRQ_RT         0x10u   /* read only, bit 1 FIFO empty IRQ */
#define PMIH_PTN_FIFO_MAP       0xa0u
#define PMIH_PTN_FIFO_THR       0x2au
#define PMIH_HAP_PLAY_BRAKE_EN  0x08u   /* qcom-hv-haptics.ko haptics_enable_play (0x7c38): cleared iff wf-brake-disable */
#define PMIH_HAP_PLAY_EN        0x80u
#define PMIH_HAP_PLAY_START_BRK (PMIH_HAP_PLAY_EN | PMIH_HAP_PLAY_BRAKE_EN | PMIH_HAP_PLAY_SRC_FIFO) /* 0x88 */
#define PMIH_HAP_PLAY_STOP_BRK  (PMIH_HAP_PLAY_BRAKE_EN | PMIH_HAP_PLAY_SRC_FIFO)                    /* 0x08 */
#define PMIH_HAP_SIG_SHAPE_CFG  0x50u   /* mask 0xcf: [7:6]=brake_mode, [3:2]=brake_sine_gain, [1:0]=brake_sig_shape */
#define PMIH_HAP_TYPE5_55       0x55u   /* HAP525_HV analog/sine cfg: mask 0xd3, val 0x43 */
#define PMIH_HAP_TLRA_CFG_H     0x5cu   /* [3:0] high bits of period_us / 5 */
#define PMIH_HAP_TLRA_CFG_L     0x5du   /* [7:0] low bits of period_us / 5 */
#define PMIH_HAP_FIFO_DIV_H     0x5eu   /* [1:0] high bits of 10-bit custom FIFO divider (period >= 8) */
#define PMIH_HAP_FIFO_DIV_L     0x5fu   /* [7:0] low bits of 10-bit custom FIFO divider */
#define PMIH_HAP_TYPE5_60       0x60u   /* HAP525_HV cfg: hw_init 0xd5, autores_config 0x15 */
#define PMIH_HAP_TYPE5_62       0x62u   /* HAP525_HV analog/sine cfg: hw_init 0x71, autores_config 0x32 */
#define PMIH_HAP_AUTORES_CFG    0x63u   /* HAP525_HV auto-res (qcom-hv-haptics.ko 0x781c): bit7=en, low=0x51 */
#define PMIH_HAP_MOD_CTL        0x66u   /* 0x17 (hw_type > 4) or 0x07 (hw_type <= 4) */
#define PMIH_HAP_VMAX_HDRM      0x67u   /* HAP525_HV wa_flags & 0x0400 (qcom-hv-haptics.ko 0x28b4): 0x1e (1500 mV) */
#define PMIH_HAP_HBRIDGE_GATE   0x68u   /* [1:0] FORCE_VSET_ACK and FORCE_VREG_RDY, not motor enable */
#define PMIH_HAP_TYPE5_6B       0x6bu   /* HAP525_HV analog/sine cfg: mask 0xc7, val 0x86 */
#define PMIH_HAP_VMAX_CFG_LOCK  0x6fu   /* bit 2 (0x04) toggled during hw_type == 5 VMAX write */
#define PMIH_HAP_CLOCK_STS      0x72u   /* bits [3:2]: 0x04 resonant T_LRA (NO 1024/1000 scaling on HAP525_HV), 0x08 custom divider */
#define PMIH_HAP_TYPE5_76       0x76u   /* HAP525_HV analog/sine cfg: mask 0x03, val 0x02 */
#define PMIH_HAP_TYPE5_86       0x86u   /* HAP525_HV analog/sine cfg: mask 0x07, val 0x07 */
#define PMIH_HAP_RT_IMP_C7      0xc7u   /* qcom,rt-imp-detect & 0xf146[7] (0x5e78): mask 0xd0, val 0xc0 */

#define PMIH_PTN_FIFO_DIN_4B    0x20u   /* 4-byte FIFO data write port */
#define PMIH_PTN_FIFO_SYNC_MODE 0x24u   /* bits [3:0]: FIFO period (0 = T_LRA resonant rate) */
#define PMIH_PTN_FIFO_DIN_1B    0x2cu   /* 1-byte FIFO data write port (hw_type != 2, haptics_update_memory_data 0x8dcc) */
#define PMIH_PTN_FIFO_PTR_RST   0x2du   /* write 1 then 0 to reset FIFO pointer (hw_type >= 4) */
#define PMIH_PTN_VISENSE_46     0x46u   /* bit 7: VI-sense trim present (haptics_init_visense_config 0x5d34) */
#define PMIH_PTN_VMAX_LOCK_4A   0x4au   /* bit 7 cleared during hw_type == 5 VMAX write, then restored */
#define PMIH_PTN_RT_168         0x68u   /* HAP525_HV visense_init (0x5e24) & runtime_resume (0xedac): 0xff enable / 0x00 suspend */
#define PMIH_PTN_RT_169         0x69u   /* HAP525_HV visense_init (0x5e58) & runtime_resume (0xedd4): 0xff enable / 0x00 suspend */
#define PMIH_PTN_BRAKE_PAT      0x70u   /* 8-byte brake pattern (qcom-hv-haptics.ko 0x2b74; DTS [10 08 06]) */

#define PMIH_HBST_STATUS1       0x08u   /* read-only hboost status1 observed pre/post enable & quiesce */
#define PMIH_HAP_FAULT_STS      0x0cu   /* HAP_CFG FAULT_STATUS (0 == no fault) */
#define PMIH_HBST_INT_RT_STS    0x10u   /* read-only hboost INT_RT_STS observed pre/post enable */
#define PMIH_HBST_DUMP_BASE     0x40u   /* read-only snapshot 0xf240..0xf24f */
#define PMIH_HBST_DUMP_LEN      16u
#define PMIH_HBST_EN_STS        0x41u   /* bit 7 == 0 when open-loop boost status is valid */
#define PMIH_HBST_CTL_46        0x46u   /* bit 7 == HBOOST_EN */
#define PMIH_HBST_INIT_4F       0x4fu   /* written 0x13 in haptics_hw_init (0x270c) */
#define PMIH_HBST_POLL_STEP_US  250u
#define PMIH_HBST_POLL_MAX      20u     /* <= 5 ms bounded status poll after 0xf246 enable */

/*
 * Retail DTS (vendor_boot-0-merged.dts:19221, 19378-19555):
 *   pmih010x_haptics nvmem-names="hap_cfg_sdam" -> pmk8850_sdam_46: sdam@9d00 on spmi0_bus (SID 0).
 * Verified in qcom-hv-haptics.ko haptics_trigger_pbs (0x711c):
 *   sdam+0x42 = arg (1=boost ON, 2=boost OFF), sdam+0xe6 = 1 (clear PBS_TRIG), sdam+0xe5 = 1 (set PBS_TRIG).
 */
#define VENICE_HAP_SDAM46_PPID  0x09du
#define VENICE_SPMI0_CHNL_OWNER 0x0c42a000u
#define PMK_SDAM_HAP_CFG_ARG    0x42u
#define PMK_SDAM_PBS_TRIG_SET   0xe5u
#define PMK_SDAM_PBS_TRIG_CLR   0xe6u
#define VENICE_HAP_SDAM_DUMP_BASE 0x40u
#define VENICE_HAP_SDAM_DUMP_LEN  32u   /* read-only snapshot 0x40..0x5f for CL_TLRA audit */

#define VENICE_HAP_DEFAULT_VMAX_MV     1650u /* subtle -8.3% softening from v23 1800 mV (reg 0x21 @ 50 mV/LSB) */
#define VENICE_HAP_MIN_TUNABLE_VMAX_MV 800u  /* haptic_vmax_mv lower tunable limit */
#define VENICE_HAP_MAX_VMAX_MV         3600u /* hard cap matching stock DTS qcom,wf-vmax-mv = 0xe10 (never 8200 mV) */
#define VENICE_HAP_TLRA_US             6495u /* stock Android _b lra_frequency_hz=1540 (154.0 Hz): 1299 * 5 = 6495 us = 0x0513 */
#define VENICE_HAP_DTS_TLRA_REG        (VENICE_HAP_TLRA_US / 5u) /* 1299 = 0x0513 (~153.96 Hz), NO 1024/1000 scaling on HAP525_HV */
#define VENICE_HAP_DTS_F0_MIN_HZ       140u  /* vendor_boot-0-merged.dts:19397 qcom,lra-f0-min = <0x8c> */
#define VENICE_HAP_DTS_F0_MAX_HZ       165u  /* vendor_boot-0-merged.dts:19398 qcom,lra-f0-max = <0xa5> */
#define VENICE_HAP_DTS_F0_DEFAULT_HZ   154u  /* stock Android _b calibrated lra_frequency_hz = 1540 (DTS nominal 152 Hz) */
#define VENICE_HAP_DTS_F0_CAL_COUNT    570u  /* vendor_boot-0-merged.dts:19400 qcom,lra-f0-cal-count = <0x23a> */
#define VENICE_HAP_DTS_REV_TLRA_US     70u   /* vendor_boot-0-merged.dts:19396 qcom,rev-t-lra-us = <0x46> */
#define VENICE_HAP_DTS_TLRA_MIN_REG    (1000000u / (VENICE_HAP_DTS_F0_MAX_HZ * 5u)) /* 1212 = 0x4bc (6060 us) */
#define VENICE_HAP_DTS_TLRA_MAX_REG    (1000000u / (VENICE_HAP_DTS_F0_MIN_HZ * 5u)) /* 1428 = 0x594 (7140 us) */
#define VENICE_HAP_DTS_TLRA_MIN_US     (VENICE_HAP_DTS_TLRA_MIN_REG * 5u)           /* 6060 us */
#define VENICE_HAP_DTS_TLRA_MAX_US     (VENICE_HAP_DTS_TLRA_MAX_REG * 5u)           /* 7140 us */
#define VENICE_HAP_F0_MIN_HZ           120u  /* safe legacy LRA lower clamp (120 Hz => reg 1666 = 0x682, 8330 us) */
#define VENICE_HAP_F0_MAX_HZ           220u  /* safe legacy LRA upper clamp (220 Hz => reg 909  = 0x38d, 4545 us) */
#define VENICE_HAP_TLRA_MIN_REG        (1000000u / (VENICE_HAP_F0_MAX_HZ * 5u)) /* 909 => 4545 us (220.02 Hz) */
#define VENICE_HAP_TLRA_MAX_REG        (1000000u / (VENICE_HAP_F0_MIN_HZ * 5u)) /* 1666 => 8330 us (120.05 Hz) */
/* Compact single boot-arg bitmask `haptic_dts=` (default 0 preserves v16 baseline for A/B). */
#define VENICE_HAP_DTS_FLAG_TLRA        (1u << 0) /* 1: enforce DTS [140..165 Hz]; 0x602 -> 0x0524 (6580 us) */
#define VENICE_HAP_DTS_FLAG_OPEN_BRAKE  (1u << 1) /* 2: DTS qcom,brake-mode=0 (0xf050=0x01 open-loop sine) */
#define VENICE_HAP_DTS_FLAG_NO_BRAKE    (1u << 2) /* 4: DTS wf-brake-disable (PLAY=0x80->0x00 natural ring-down) */
#define VENICE_HAP_DTS_FLAG_AUTORES_OFF (1u << 3) /* 8: DTS wf-auto-res-disable (0xf063=0x51, type 5) */
#define VENICE_HAP_DTS_FLAG_AUTORES_ON  (1u << 4) /* 16: auto-res enable (0xf063=0xd1, type 5) */
#define VENICE_HAP_DTS_FLAG_WIN_SYNC    (1u << 5) /* 32: sync PCM window frames to cfg_tlra_us @ 48 kHz */
#define VENICE_HAP_DTS_FLAG_MASK        0x3fu
#define VENICE_HAP_WIN_MIN_FRAMES       290u
#define VENICE_HAP_WIN_MAX_FRAMES       400u
#define VENICE_HAP_TRANSIENT_MIN_MS    12u   /* crisp Taptic transient floor (2 LRA cycles @ ~165 Hz) */
#define VENICE_HAP_TRANSIENT_MAX_MS    18u   /* crisp Taptic transient cap (2-3 LRA cycles, avoids buzz) */
#define VENICE_HAP_CLICK_MS            16u   /* default transient click cap (12..18 ms) */
#define VENICE_HAP_TICK_MS             15u   /* default transient tick cap (12..18 ms) */
#define VENICE_HAP_BRAKE_WAIT_MS       20u   /* max wait for HPWR_DISABLED after active brake stop */
#define VENICE_HAP_DRV_SIG_SHAPE       1u    /* dtbo-0.dts:1526 qcom,drv-sig-shape = <0x01> (sine) */
/*
 * Exact 0xf050 bitfields verified against dtbo-0.dts and prior driver audits:
 *   [7:6] = qcom,brake-mode      (0 = open-loop, 1 = close-loop V/I-sense damping)
 *   [3:2] = qcom,brake-sine-gain (default 0)
 *   [1:0] = qcom,brake-sig-shape (1 = sine)
 * r1144 UEFI baseline left 0xf050 = 0x41 (closed-loop sine damping).
 * haptic_v9 restores closed-loop 0xf050 = 0x41 by default (haptic_cl=0/1, default 1)
 * with active tail braking brake_en=1 (0xf170..0xf177 = [10 08 06 00...], PLAY=0x88->0x08->0x00)
 * and smooth half-sine envelope capped to 12-18 ms for crisp Taptic clicks.
 */
#define VENICE_HAP_BRAKE_MODE_OPEN   0u
#define VENICE_HAP_BRAKE_MODE_CLOSED 1u
#define VENICE_HAP_BRAKE_SINE_GAIN   0u
#define VENICE_HAP_BRAKE_SIG_SHAPE   1u
#define VENICE_HAP_SIG_SHAPE_OPEN    ((VENICE_HAP_BRAKE_MODE_OPEN << 6) | (VENICE_HAP_BRAKE_SINE_GAIN << 2) | (VENICE_HAP_BRAKE_SIG_SHAPE & 3u))   /* 0x01 */
#define VENICE_HAP_SIG_SHAPE_CLOSED  ((VENICE_HAP_BRAKE_MODE_CLOSED << 6) | (VENICE_HAP_BRAKE_SINE_GAIN << 2) | (VENICE_HAP_BRAKE_SIG_SHAPE & 3u)) /* 0x41 */

/*
 * Smooth half-sine resonant envelopes (period=0, signed int8 0x00..0x7f, bit 7 strictly 0).
 * Active brake pattern from dtbo-0.dts:1525 qcom,brake-pattern = [10 08 06].
 */
static const uint8_t venice_brake_pat[8] = { 0x10, 0x08, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t venice_tick_wave[3] = { 0x40, 0x7f, 0x40 };                                 /* half-sine sin(30,90,150 deg) */
static const uint8_t venice_click_wave[3] = { 0x40, 0x7f, 0x40 };                                /* half-sine sin(30,90,150 deg) */
static const uint8_t venice_heavy_wave[4] = { 0x30, 0x6f, 0x7f, 0x38 };                          /* 4-cycle tapered half-sine */
static const uint8_t venice_buzz_wave[8] = { 0x40, 0x6c, 0x7f, 0x7f, 0x78, 0x62, 0x40, 0x20 };   /* 8-cycle tapered */

/* Pure-integer Q8 half-sine shaping (ZERO FP/SIMD): keeps output strictly in [0x01..0x7f]. */
static uint8_t
venice_half_sine_amp(uint8_t base_amp, uint32_t idx, uint32_t tot_cyc)
{
	uint32_t q;
	uint32_t out;

	if (base_amp == 0u) {
		return 0u;
	}
	if (tot_cyc <= 1u) {
		return (uint8_t)(base_amp & 0x7fu);
	}
	if (tot_cyc == 2u) {
		/* R1163: peak=354 yielded 0x33 (40% of FIFO scale) before brake.
		 * Reduce the two existing PCM cycles only. Keep period, limits,
		 * active brake, click duration and isolated UI ticks unchanged. */
		q = (idx == 0u) ? 160u : 112u;
	} else if (tot_cyc == 3u) {
		static const uint8_t q3[3] = { 128u, 255u, 128u }; /* exact sin(30, 90, 150 deg) */
		q = (idx < 3u) ? q3[idx] : 128u;
	} else {
		q = (idx == 0u) ? 128u : 255u; /* gentle attack on explicit sustained stream */
	}
	out = ((uint32_t)(base_amp & 0x7fu) * q + 127u) / 255u;
	if (out == 0u) {
		out = 1u;
	} else if (out > 0x7fu) {
		out = 0x7fu;
	}
	return (uint8_t)out;
}

/* v24. Slightly softened crisp two-cycle taper (212/148 = 0.831x / 0.580x,
 * down gently from v23's 224/160 = 0.878x / 0.627x) while keeping release
 * <= 3/4 * attack so UI clicks remain crisp and buzz-free. Never synthesize a
 * missing window or make a zero sample audible. */
static uint8_t
venice_soft_two_cycle(uint8_t base_amp, uint32_t idx, uint8_t attack)
{
	if (base_amp == 0u || idx > 1u) return 0u;
	uint32_t q = idx == 0u ? 212u : 148u;
	uint32_t value = ((uint32_t)(base_amp & 0x7fu) * q + 127u) / 255u;
	if (idx == 1u) {
		uint32_t tail_limit = (uint32_t)attack * 3u / 4u;
		if (value > tail_limit) value = tail_limit;
	}
	if (value > 0x7fu) value = 0x7fu;
	return (uint8_t)value;
}

struct venice_hap_state {
	bool active;
	bool configured;
	bool armed;
	bool ro_mode;
	bool boot_click;
	bool hw_written;
	bool brake_pat_written;
	bool tlra_kept_orig;
	bool ready_published;
	bool thread_running;
	volatile bool thread_exited;
	struct hakios_spmi arb;
	uint32_t bus0_n;
	uint32_t bus1_n;
	int cfg_apid;
	int ptn_apid;
	int hbst_apid;
	int sdam_apid;
	bool cfg_wr_ok;
	bool ptn_wr_ok;
	bool hbst_wr_ok;
	bool sdam_wr_ok;
	vm_offset_t cfg_obs;
	vm_offset_t ptn_obs;
	vm_offset_t hbst_obs;
	vm_offset_t sdam_obs;
	vm_offset_t cfg_wr;
	vm_offset_t ptn_wr;
	vm_offset_t hbst_wr;
	vm_offset_t sdam_wr;
	bool boost_enabled;
	bool boost_open_loop_skip;
	bool cl_mode;
	bool brake_en;
	uint32_t dts_flags;
	uint32_t tlra_override_us;
	uint32_t stream_win_frames;
	uint8_t auto_res_mode; /* 0=untouched, 1=off (0x51), 2=on (0xd1) */
	bool auto_res_written;
	bool cfg_c7_written;
	bool explicit_stream_max;
	uint32_t rt_resume_cnt;
	uint8_t sig_shape_val;
	uint8_t fifo_period;
	uint16_t fifo_div_reg;
	uint32_t orig_tlra_reg;
	uint32_t orig_tlra_hz;
	uint32_t cfg_tlra_reg;
	uint32_t cfg_tlra_hz;
	uint32_t tlra_us;
	uint32_t click_ms;
	uint32_t stream_max_ms;
	uint32_t click_cycles;
	uint32_t brake_wait_ms;
	bool sdam_read_ok;
	uint8_t sdam_buf[VENICE_HAP_SDAM_DUMP_LEN];
	uint32_t sdam_tlra_off;
	bool sdam_tlra_be;
	uint32_t sdam_tlra_raw;
	uint32_t sdam_tlra_hz;
	const char *sdam_tlra_src;
	uint32_t sdam_pbs_on_cnt;
	uint32_t sdam_pbs_off_cnt;
	uint32_t sdam_pbs_err_cnt;
	uint32_t brake_en_cnt;
	uint32_t brake_stop_cnt;
	uint32_t brake_done_cnt;
	uint32_t brake_timeout_cnt;
	uint32_t brake_read_err_cnt;
	uint32_t brake_wait_last_us;
	uint32_t brake_wait_max_us;
	uint32_t brake_last_sts;
	uint32_t brake_gate_pre;
	uint32_t brake_gate_err;
	uint32_t brake_poll_step_us;
	uint32_t brake_last_polls;
	uint32_t brake_aborted;
	uint8_t brake_post_sts;
	uint8_t brake_gate_rb;
	uint8_t fifo_map_rb, fifo_thr_rb, fifo_period_rb, fifo_len;
	uint16_t fifo_pre, fifo_load;
	uint32_t fifo_guard_errors;
	/* Passive observer for the first TOLD_EVENTS two-cycle streams.
	 * Reuse the existing fill selector transaction until drive is off. */
	struct venice_fifo_watch {
		bool held;
		uint8_t saved[2], sent, stages, seen;
		uint64_t started_us;
		uint32_t streams, reads, errors, restore_errors;
		uint32_t ready, moved, empty, bad_count, fault_mask;
		uint32_t first_raw[4], first_age[4], first_mask;
		uint32_t post_attempts, post_errors, post_zero, post_irq_empty;
		uint32_t post_last_age;
		uint32_t relatches;
		uint16_t post_last_raw;
		uint8_t post_last_irq;
	} watch;
	uint32_t stream_start_cnt;
	uint32_t stream_push_cnt;
	uint32_t stream_win_cnt;
	uint32_t stream_drop_cnt;
	/* Lock-free SPSC per-T_LRA stream ring (haptic_write -> venice_haptic_thread) */
	struct venice_stream_item stream_ring[VENICE_STREAM_RING_CAP];
	uint32_t stream_head; /* consumer-owned */
	uint32_t stream_tail; /* producer-owned */
	uint32_t stream_acc_frames; /* producer-owned */
	uint32_t stream_acc_peak;   /* producer-owned */
	uint64_t stream_acc_us;     /* producer-owned */
	bool stream_last_silent;    /* producer-owned */
	uint32_t partial_peak;      /* published by producer */
	uint64_t partial_us;        /* published by producer */
	uint32_t partial_seq;       /* bumped by producer */
	uint32_t partial_flushed;   /* consumer-owned */
	/* Separate hook state for hakios_haptic_pretend() so stream_ring stays strictly single-producer */
	uint32_t pretend_peak;
	uint32_t pretend_seq;
	uint32_t pretend_consumed;
	uint8_t pretend_active;
	uint8_t hw_type;
	uint32_t step_mv;
	uint32_t base_vmax_mv;
	uint32_t max_effect_ms;
	uint32_t budget_mvs_sec;
	uint8_t cur_vmax_reg;
	/* Trigger API / ioctl / sysctl state */
	uint32_t pending_seq;
	uint32_t consumed_seq;
	uint32_t pending_effect_id;
	uint32_t pending_strength_pm;
	uint32_t pending_dur_ms;
	uint32_t pending_flags;
	volatile uint32_t stop_req;
	uint64_t last_pulse_us;
	uint64_t budget_win_start_us;
	uint32_t budget_used_mvs;
	uint32_t trig_ok;
	uint32_t trig_dry;
	uint32_t trig_throttled;
	uint32_t trig_err;
	/* Saved baseline register values restored on quiesce */
	uint8_t orig_en_ctl;
	uint8_t orig_vmax;
	uint8_t orig_drv_sig;
	uint8_t orig_fifo_cfg;
	uint8_t orig_play;
	struct venice_type5_priority {
		uint8_t orig, saved, active_rb, after_rb, swr_access, boost46, boost41;
		bool held;
		uint32_t acquired, released, errors;
		uint32_t auto_gate, boosted_gate, gate_errors;
		uint8_t gate_before, gate_for_play;
	} priority;
	uint8_t orig_sig_shape;
	uint8_t orig_type5_55;
	uint8_t orig_tlra_h;
	uint8_t orig_tlra_l;
	uint8_t orig_fifo_div_h;
	uint8_t orig_fifo_div_l;
	uint8_t orig_type5_60;
	uint8_t orig_type5_62;
	uint8_t orig_autores_63;
	uint8_t orig_mod_ctl;
	uint8_t orig_vmax_hdrm;
	uint8_t orig_hbridge_gate;
	uint8_t orig_type5_6b;
	uint8_t orig_vmax_lock;
	uint8_t orig_clock_sts;
	uint8_t orig_type5_76;
	uint8_t orig_type5_86;
	uint8_t orig_cfg_c7;
	uint8_t orig_ptn_sync;
	uint8_t orig_ptn_46;
	uint8_t orig_ptn_4a;
	uint8_t orig_ptn_rt[2];
	uint8_t orig_brake_pat[8];
	uint8_t orig_hbst_4f;
	uint8_t orig_hbst_46;
	uint8_t orig_hbst_41;
	uint8_t orig_hbst_08;
	uint8_t orig_hbst_10;
	uint8_t hbst_dump[PMIH_HBST_DUMP_LEN];
	bool hbst_dump_ok;
	bool hbst_46_saved;
	bool hbst_46_dirty;
	uint32_t hbst_en_cnt;
	uint32_t hbst_dis_cnt;
	uint32_t hbst_err_cnt;
	uint32_t hbst_rdy_cnt;
	uint32_t hbst_not_rdy_cnt;
};

static struct venice_hap_state venice_hap;
static volatile int32_t g_hap_sysctl_ready;

static bool
venice_hap_is_active(void)
{
	return venice_hap.active;
}

static void
venice_stream_enqueue(uint32_t peak, uint8_t amp, uint8_t full_win)
{
	uint32_t tail = __atomic_load_n(&venice_hap.stream_tail, __ATOMIC_RELAXED);
	uint32_t head = __atomic_load_n(&venice_hap.stream_head, __ATOMIC_ACQUIRE);

	if ((uint32_t)(tail - head) >= VENICE_STREAM_RING_CAP) {
		__atomic_fetch_add(&venice_hap.stream_drop_cnt, 1u, __ATOMIC_RELAXED);
		return;
	}
	venice_hap.stream_ring[tail & VENICE_STREAM_RING_MASK].peak = (uint16_t)(peak > 32767u ? 32767u : peak);
	venice_hap.stream_ring[tail & VENICE_STREAM_RING_MASK].amp = amp & 0x7fu;
	venice_hap.stream_ring[tail & VENICE_STREAM_RING_MASK].full_win = full_win;
	__atomic_store_n(&venice_hap.stream_tail, tail + 1u, __ATOMIC_RELEASE);
}

static bool
venice_stream_peek(uint32_t offset, struct venice_stream_item *out)
{
	uint32_t head = __atomic_load_n(&venice_hap.stream_head, __ATOMIC_RELAXED);
	uint32_t tail = __atomic_load_n(&venice_hap.stream_tail, __ATOMIC_ACQUIRE);

	if ((uint32_t)(tail - head) <= offset) {
		return false;
	}
	*out = venice_hap.stream_ring[(head + offset) & VENICE_STREAM_RING_MASK];
	return true;
}

static bool
venice_stream_pop(struct venice_stream_item *out)
{
	uint32_t head = __atomic_load_n(&venice_hap.stream_head, __ATOMIC_RELAXED);
	uint32_t tail = __atomic_load_n(&venice_hap.stream_tail, __ATOMIC_ACQUIRE);

	if (head == tail) {
		return false;
	}
	*out = venice_hap.stream_ring[head & VENICE_STREAM_RING_MASK];
	__atomic_store_n(&venice_hap.stream_head, head + 1u, __ATOMIC_RELEASE);
	return true;
}

static void
venice_stream_drop_all(void)
{
	uint32_t tail = __atomic_load_n(&venice_hap.stream_tail, __ATOMIC_ACQUIRE);

	__atomic_store_n(&venice_hap.stream_head, tail, __ATOMIC_RELEASE);
}

static void
venice_stream_note_acc_us(uint64_t now)
{
	if (venice_hap.stream_acc_frames > 0u && venice_hap.stream_acc_us != 0u &&
	    now >= venice_hap.stream_acc_us &&
	    (now - venice_hap.stream_acc_us) >= VENICE_STREAM_PARTIAL_FLUSH_US) {
		venice_hap.stream_acc_frames = 0u;
		venice_hap.stream_acc_peak = 0u;
	}
	venice_hap.stream_acc_us = now;
}

static uint32_t
venice_stream_acc_frames_get(void)
{
	return venice_hap.stream_acc_frames;
}

static uint32_t
venice_stream_acc_peak_get(void)
{
	return venice_hap.stream_acc_peak;
}

static void
venice_stream_acc_reset(void)
{
	venice_hap.stream_acc_frames = 0u;
	venice_hap.stream_acc_peak = 0u;
}

static uint32_t
venice_stream_win_frames_get(void)
{
	return venice_hap.stream_win_frames != 0u ? venice_hap.stream_win_frames : VENICE_STREAM_WIN_FRAMES;
}

static void
venice_stream_acc_add_sample(uint32_t v, bool *wake_out)
{
	if (v > venice_hap.stream_acc_peak) {
		venice_hap.stream_acc_peak = v;
	}
	venice_hap.stream_acc_frames++;
	if (venice_hap.stream_acc_frames >= venice_stream_win_frames_get()) {
		uint8_t amp = venice_fifo_amp_for_peak(venice_hap.stream_acc_peak);
		if (amp != 0u || !venice_hap.stream_last_silent) {
			venice_stream_enqueue(venice_hap.stream_acc_peak, amp, 1u);
			venice_hap.stream_last_silent = (amp == 0u);
			*wake_out = true;
		}
		venice_hap.stream_acc_frames = 0u;
		venice_hap.stream_acc_peak = 0u;
	}
}

static bool
venice_stream_last_silent_get(void)
{
	return venice_hap.stream_last_silent;
}

static void
venice_stream_last_silent_set(bool v)
{
	venice_hap.stream_last_silent = v;
}

static void
venice_stream_publish_partial(uint32_t peak, uint64_t now)
{
	__atomic_store_n(&venice_hap.partial_peak, peak, __ATOMIC_RELAXED);
	__atomic_store_n(&venice_hap.partial_us, now, __ATOMIC_RELAXED);
	__atomic_fetch_add(&venice_hap.partial_seq, 1u, __ATOMIC_RELEASE);
}

static void
venice_pretend_post(uint32_t peak, bool active)
{
	if (!active) {
		__atomic_store_n(&venice_hap.pretend_active, 0u, __ATOMIC_RELEASE);
		return;
	}
	__atomic_store_n(&venice_hap.pretend_peak, peak, __ATOMIC_RELAXED);
	__atomic_store_n(&venice_hap.pretend_active, 1u, __ATOMIC_RELAXED);
	__atomic_fetch_add(&venice_hap.pretend_seq, 1u, __ATOMIC_RELEASE);
}
static volatile int32_t g_hap_sysctl_armed;
static volatile uint32_t g_hap_sysctl_mode;
static volatile uint32_t g_hap_sysctl_vmax_mv;
static volatile uint32_t g_hap_sysctl_trig_ok;
static volatile uint32_t g_hap_sysctl_trig_dry;
static volatile uint32_t g_hap_sysctl_trig_thr;

static int
sysctl_haptic_trigger SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val = 0;
	int err = sysctl_handle_int(oidp, &val, 0, req);

	if (err != 0 || req->newptr == USER_ADDR_NULL) {
		return err;
	}
	if (val == 0) {
		return hakios_haptic_stop();
	}
	if (val < 1 || val > (int)HAKIOS_HAPTIC_EFF_MAX) {
		return EINVAL;
	}
	return hakios_haptic_trigger((uint32_t)val, 1000u, 0u);
}

SYSCTL_NODE(_hw, OID_AUTO, haptic, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "SM8950 PMIH010X HV-Haptics");
SYSCTL_INT(_hw_haptic, OID_AUTO, ready, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(int32_t *, &g_hap_sysctl_ready), 0, "1 when PMIH010X haptic driver is ready");
SYSCTL_INT(_hw_haptic, OID_AUTO, armed, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(int32_t *, &g_hap_sysctl_armed), 0, "1 when actuation is armed (venice_desktop=1 default, haptic>=2, or haptic_arm=1)");
SYSCTL_UINT(_hw_haptic, OID_AUTO, mode, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_hap_sysctl_mode), 0, "active haptic mode (0..3)");
SYSCTL_UINT(_hw_haptic, OID_AUTO, vmax_mv, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_hap_sysctl_vmax_mv), 0, "configured base VMAX in mV (800..3600, default 1650)");
SYSCTL_UINT(_hw_haptic, OID_AUTO, taps, CTLFLAG_RD | CTLFLAG_LOCKED, &taps, 0, "taps played");
SYSCTL_UINT(_hw_haptic, OID_AUTO, loops, CTLFLAG_RD | CTLFLAG_LOCKED, &loops, 0, "loops played");
SYSCTL_UINT(_hw_haptic, OID_AUTO, capped, CTLFLAG_RD | CTLFLAG_LOCKED, &capped, 0, "loops capped at max_ms");
SYSCTL_UINT(_hw_haptic, OID_AUTO, trig_ok, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_hap_sysctl_trig_ok), 0, "triggered effects played");
SYSCTL_UINT(_hw_haptic, OID_AUTO, trig_dry, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_hap_sysctl_trig_dry), 0, "dry-run effects accepted while disarmed");
SYSCTL_UINT(_hw_haptic, OID_AUTO, trig_throttled, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_hap_sysctl_trig_thr), 0, "effects throttled by cooldown/energy budget");
SYSCTL_PROC(_hw_haptic, OID_AUTO, trigger, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_haptic_trigger, "I", "write 1..5 to trigger effect (0 stops)");

static void
venice_spmi_lock(void)
{
	if (!leaving && ml_get_interrupts_enabled()) {
		hakios_spmi_lock();
	}
}

static void
venice_spmi_unlock(void)
{
	if (!leaving && ml_get_interrupts_enabled()) {
		hakios_spmi_unlock();
	}
}

static const char *
venice_spmi_rd(vm_offset_t obs, uint8_t reg, uint8_t *buf, uint32_t count)
{
	const char *err;

	venice_spmi_lock();
	err = hakios_spmi_read_arb(&venice_hap.arb, obs, reg, buf, count);
	venice_spmi_unlock();
	return err;
}

static const char *
venice_spmi_wr1(vm_offset_t wr_ch, uint8_t reg, uint8_t val)
{
	const char *err;

	venice_spmi_lock();
	err = hakios_spmi_write_arb(&venice_hap.arb, wr_ch, reg, val);
	venice_spmi_unlock();
	return err;
}

static const char *
venice_spmi_wr_bytes(vm_offset_t wr_ch, uint8_t reg, const uint8_t *bytes, uint32_t count)
{
	const char *err;

	venice_spmi_lock();
	err = hakios_spmi_write_bytes_arb(&venice_hap.arb, wr_ch, reg, bytes, count);
	venice_spmi_unlock();
	return err;
}

static const char *
venice_spmi_rmw(vm_offset_t obs, vm_offset_t wr_ch, uint8_t reg, uint8_t mask, uint8_t val)
{
	uint8_t cur = 0;
	const char *err = venice_spmi_rd(obs, reg, &cur, 1);

	if (err != NULL) {
		return err;
	}
	cur = (uint8_t)((cur & ~mask) | (val & mask));
	return venice_spmi_wr1(wr_ch, reg, cur);
}

static int
venice_spmi_find_bus1(const struct hakios_spmi *arb, uint32_t bus0_n, uint32_t bus1_n,
    uint16_t ppid, bool *ours, uint32_t *found_bus)
{
	int found = -1;
	bool writable = false;
	uint32_t bus = 1;

	/* Primary: scan spmi1_bus APIDs [bus0_n .. bus0_n + bus1_n - 1] with bus1 chnl_owner. */
	for (uint32_t i = 0; i < bus1_n; i++) {
		uint32_t apid = bus0_n + i;
		uint32_t entry = rd(arb->map + 4u * apid);
		bool mine;

		if (entry == 0 || (entry & 0x1fffu) != ppid) {
			continue;
		}
		mine = (rd(arb->cnfg + 4u * i) & 7u) == arb->system;
		if (found < 0 || mine) {
			found = (int)apid;
			writable = mine;
			bus = 1;
		}
	}
	if (found < 0) {
		/* Fallback: check spmi0_bus APIDs [0 .. bus0_n - 1] if moved on another board revision. */
		const struct hakios_board *board = hakios_board();
		vm_offset_t cnfg0 = (board != NULL && board->spmi.cnfg != 0) ?
		    ml_io_map(board->spmi.cnfg, ARB_V8_TABLE_SIZE) : 0;

		for (uint32_t apid = 0; apid < bus0_n; apid++) {
			uint32_t entry = rd(arb->map + 4u * apid);
			bool mine;

			if (entry == 0 || (entry & 0x1fffu) != ppid) {
				continue;
			}
			mine = cnfg0 != 0 && (rd(cnfg0 + 4u * apid) & 7u) == arb->system;
			if (found < 0 || mine) {
				found = (int)apid;
				writable = mine;
				bus = 0;
			}
		}
	}
	if (ours != NULL) {
		*ours = writable;
	}
	if (found_bus != NULL) {
		*found_bus = bus;
	}
	return found;
}

static bool
venice_spmi_probe_periph(const struct hakios_spmi *arb, uint32_t bus0_n, uint32_t bus1_n,
    uint16_t ppid, const char *label, uint8_t rev[6], uint8_t *int_sts, uint8_t *drv_sts,
    bool read_drv_sts, int *apid_out, bool *writable_out, vm_offset_t *obs_out, unsigned *errs)
{
	bool writable = false;
	uint32_t bus = 1;
	int apid = venice_spmi_find_bus1(arb, bus0_n, bus1_n, ppid, &writable, &bus);
	vm_offset_t obs;
	const char *err;

	bzero(rev, 6);
	*int_sts = 0;
	*drv_sts = 0;
	*apid_out = apid;
	if (writable_out != NULL) {
		*writable_out = writable;
	}
	if (obs_out != NULL) {
		*obs_out = 0;
	}
	if (apid < 0) {
		say("haptic: sm8950: %s (ppid 0x%03x): no SPMI channel in bus0(%u)/bus1(%u) arbiter map\n",
		    label, ppid, bus0_n, bus1_n);
		(*errs)++;
		return false;
	}
	obs = arb->observer + ((vm_offset_t)arb->system << 18) + ARB_V8_OBSERVER_CHANNEL * (uint32_t)apid;
	if (obs_out != NULL) {
		*obs_out = obs;
	}
	hakios_spmi_lock();
	err = hakios_spmi_read_arb(arb, obs, 0x00, rev, 6);
	if (err == NULL) {
		err = hakios_spmi_read_arb(arb, obs, 0x10, int_sts, 1);
	}
	if (err == NULL && read_drv_sts) {
		err = hakios_spmi_read_arb(arb, obs, 0x4e, drv_sts, 1);
	}
	hakios_spmi_unlock();
	if (err != NULL) {
		say("haptic: sm8950: %s (ppid 0x%03x bus=%u apid=%d wr=%u): SPMI read failed (%s)\n",
		    label, ppid, bus, apid, writable ? 1u : 0u, err);
		(*errs)++;
		return false;
	}
	return true;
}

static bool
venice_wait_drv_idle(uint8_t *sts_out)
{
	uint8_t sts = 0xffu;
	const char *err = NULL;

	for (unsigned i = 0; i < 10u; i++) {
		err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_DRV_STS, &sts, 1);
		if (err != NULL) {
			if (sts_out != NULL) {
				*sts_out = 0xffu;
			}
			return false;
		}
		if ((sts & 0x03u) == 0u || (sts & 0x03u) == 0x03u) {
			if (sts_out != NULL) {
				*sts_out = sts;
			}
			return true;
		}
		wait_ms(1);
	}
	if (sts_out != NULL) {
		*sts_out = sts;
	}
	return false;
}

static bool
venice_is_hboost_open_loop(uint8_t *r46_out, uint8_t *r41_out)
{
	uint8_t r46 = 0u, r41 = 0xffu;
	bool en, ok_ol;

	if (venice_hap.hbst_obs == 0) {
		if (r46_out != NULL) *r46_out = 0xffu;
		if (r41_out != NULL) *r41_out = 0xffu;
		return false;
	}
	/* Verified against qcom-hv-haptics.ko is_boost_vreg_enabled_in_open_loop (0x888c):
	 *   0xf246 bit 7 (HBOOST_EN) == 1 && (int8_t)0xf241 >= 0 (bit 7 == 0). */
	if (venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &r46, 1) != NULL ||
	    venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_EN_STS, &r41, 1) != NULL) {
		if (r46_out != NULL) *r46_out = 0xffu;
		if (r41_out != NULL) *r41_out = 0xffu;
		return false;
	}
	if (r46_out != NULL) *r46_out = r46;
	if (r41_out != NULL) *r41_out = r41;
	en = ((r46 & 0x80u) != 0u);
	ok_ol = ((int8_t)r41 >= 0);
	return en && ok_ol;
}

static bool
venice_trigger_pbs(uint8_t arg)
{
	const char *err;

	if (!venice_hap.hw_written || !venice_hap.sdam_wr_ok || venice_hap.sdam_wr == 0) {
		return false;
	}
	if (!venice_hap.armed && arg != 2u) {
		return false;
	}
	/* Verified against qcom-hv-haptics.ko haptics_trigger_pbs (0x711c) on pmk8850_sdam_46 (spmi0_bus @ 0x9d00) */
	if ((err = venice_spmi_wr1(venice_hap.sdam_wr, PMK_SDAM_HAP_CFG_ARG, arg)) != NULL ||
	    (err = venice_spmi_wr1(venice_hap.sdam_wr, PMK_SDAM_PBS_TRIG_CLR, 0x01u)) != NULL ||
	    (err = venice_spmi_wr1(venice_hap.sdam_wr, PMK_SDAM_PBS_TRIG_SET, 0x01u)) != NULL) {
		venice_hap.sdam_pbs_err_cnt++;
		say("haptic: sm8950: sdam46 PBS trigger (arg=%u) failed (%s)\n", arg, err);
		return false;
	}
	return true;
}

static bool
venice_type5_hboost_restore(void)
{
	uint8_t rb46 = 0xffu;
	const char *err;

	if (!venice_hap.hbst_46_dirty) {
		venice_hap.boost_enabled = false;
		return true;
	}
	if (!venice_hap.hbst_wr_ok || venice_hap.hbst_wr == 0 || venice_hap.hbst_obs == 0 ||
	    !venice_hap.hbst_46_saved) {
		venice_hap.hbst_err_cnt++;
		broken = true;
		return false;
	}
	if ((err = venice_spmi_wr1(venice_hap.hbst_wr, PMIH_HBST_CTL_46, venice_hap.orig_hbst_46)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &rb46, 1)) != NULL ||
	    rb46 != venice_hap.orig_hbst_46) {
		say("VENICE-HAPTIC-HBST-ERR: why=restore f246=%02x/%02x err=%s\n",
		    venice_hap.orig_hbst_46, rb46, err != NULL ? err : "mismatch");
		venice_hap.hbst_err_cnt++;
		broken = true;
		return false;
	}
	venice_hap.hbst_46_dirty = false;
	venice_hap.boost_enabled = false;
	venice_hap.hbst_dis_cnt++;
	return true;
}

static bool
venice_type5_hboost_set(bool en)
{
	uint8_t pre46 = 0xffu, pre41 = 0xffu, pre4f = 0xffu, pre08 = 0xffu, pre10 = 0xffu;
	uint8_t post46 = 0xffu, post41 = 0xffu, post08 = 0xffu, post10 = 0xffu, flt = 0xffu;
	uint8_t want46;
	bool rdy = false;
	uint32_t polls = 0u;
	int p08 = -1; /* first 0-based poll index (0..19) where (post08 & 0x04) != 0, else -1 */
	const char *err = NULL;

	if (!en) {
		return venice_type5_hboost_restore();
	}
	if (!venice_hap.armed || !venice_hap.hw_written || leaving) {
		return false;
	}
	if (venice_hap.boost_enabled) {
		return true;
	}
	if (!venice_hap.hbst_wr_ok || venice_hap.hbst_wr == 0 || venice_hap.hbst_obs == 0 ||
	    !venice_hap.hbst_46_saved) {
		/* Graceful degrade when hboost (0xf200) is absent or not owned by EE=0. */
		return true;
	}
	if ((err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &pre46, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_EN_STS, &pre41, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_INIT_4F, &pre4f, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_STATUS1, &pre08, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_INT_RT_STS, &pre10, 1)) != NULL) {
		say("VENICE-HAPTIC-HBST-ERR: why=pre_rd f246=%02x/%02x f241=%02x f24f=%02x f208=%02x f210=%02x\n",
		    venice_hap.orig_hbst_46, pre46, pre41, pre4f, pre08, pre10);
		venice_hap.hbst_err_cnt++;
		broken = true;
		return false;
	}
	if ((pre46 & 0x80u) != 0u) {
		if ((err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_FAULT_STS, &flt, 1)) != NULL || flt != 0u) {
			say("VENICE-HAPTIC-HBST-ERR: why=ext_flt f246=%02x/%02x f241=%02x f24f=%02x f208=%02x flt=%02x\n",
			    venice_hap.orig_hbst_46, pre46, pre41, pre4f, pre08, flt);
			venice_hap.hbst_err_cnt++;
			broken = true;
			return false;
		}
		venice_hap.boost_enabled = true;
		return true;
	}
	want46 = (uint8_t)(pre46 | 0x80u);
	venice_hap.hbst_46_dirty = true;
	if ((err = venice_spmi_wr1(venice_hap.hbst_wr, PMIH_HBST_CTL_46, want46)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &post46, 1)) != NULL ||
	    (post46 & 0x80u) == 0u) {
		say("VENICE-HAPTIC-HBST-ERR: why=%s f246=%02x/%02x f241=%02x f24f=%02x f208=%02x f210=%02x\n",
		    err != NULL ? "en_wr" : "en_rb", pre46, post46, pre41, pre4f, pre08, pre10);
		(void)venice_type5_hboost_restore();
		venice_hap.hbst_err_cnt++;
		broken = true;
		return false;
	}
	for (polls = 0u; polls < PMIH_HBST_POLL_MAX; polls++) {
		if ((err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &post46, 1)) != NULL ||
		    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_EN_STS, &post41, 1)) != NULL ||
		    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_STATUS1, &post08, 1)) != NULL ||
		    (err = venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_INT_RT_STS, &post10, 1)) != NULL ||
		    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_FAULT_STS, &flt, 1)) != NULL ||
		    (post46 & 0x80u) == 0u || flt != 0u) {
			const char *why = (err != NULL) ? "poll_rd" : (flt != 0u ? "fault" : "en_drop");
			say("VENICE-HAPTIC-HBST-ERR: why=%s f246=%02x/%02x f241=%02x f24f=%02x f208=%02x f210=%02x flt=%02x\n",
			    why, pre46, post46, post41, pre4f, post08, post10, flt);
			(void)venice_type5_hboost_restore();
			venice_hap.hbst_err_cnt++;
			broken = true;
			return false;
		}
		if (p08 < 0 && (post08 & 0x04u) != 0u) {
			p08 = (int)polls;
		}
		if ((post41 & 0x80u) == 0u) {
			rdy = true;
			polls++;
			break;
		}
		if (leaving) {
			(void)venice_type5_hboost_restore();
			return false;
		}
		if (polls + 1u < PMIH_HBST_POLL_MAX) {
			sleep_us(PMIH_HBST_POLL_STEP_US);
		}
	}
	venice_hap.boost_enabled = true;
	venice_hap.hbst_en_cnt++;
	if (rdy) {
		venice_hap.hbst_rdy_cnt++;
	} else {
		venice_hap.hbst_not_rdy_cnt++;
	}
	if (venice_hap.hbst_en_cnt <= 4u) {
		say("VENICE-HAPTIC-HBST-EN: n=%u pre=%02x/%02x/%02x/%02x/%02x post=%02x/%02x/%02x/%02x/%02x rdy=%u p=%u p08=%d flt=%02x\n",
		    venice_hap.hbst_en_cnt, pre46, pre41, pre4f, pre08, pre10,
		    post46, post41, pre4f, post08, post10, rdy ? 1u : 0u, polls, p08, flt);
	}
	return true;
}

static bool
venice_boost_vreg_enable(bool en)
{
	uint8_t r46 = 0u, r41 = 0u;

	if (!venice_hap.hw_written || (!venice_hap.armed && en)) {
		return !en;
	}
	/* HAP525_HV (hw_type == 5) has wa_flags=0x7c0 (bit 1 clear): NEVER trigger SDAM PBS.
	 * Enable pmih010x_hboost @ 0xf200 directly via EN_CTL (0xf246 bit 7) with readback,
	 * bounded poll, fault abort, and restore on stop/quiesce. */
	if (venice_hap.hw_type == 5u) {
		return venice_type5_hboost_set(en);
	}
	if (venice_hap.boost_enabled == en) {
		return true;
	}
	if (venice_is_hboost_open_loop(&r46, &r41)) {
		venice_hap.boost_open_loop_skip = true;
		return true;
	}
	if (!venice_hap.sdam_wr_ok || venice_hap.sdam_wr == 0) {
		/* Degrade gracefully when pmk8850_sdam_46 is absent or owned by another EE. */
		return true;
	}
	if (!venice_trigger_pbs(en ? 1u : 2u)) {
		return false;
	}
	venice_hap.boost_enabled = en;
	if (en) {
		venice_hap.sdam_pbs_on_cnt++;
	} else {
		venice_hap.sdam_pbs_off_cnt++;
	}
	return true;
}

static bool
venice_set_vmax_mv(uint32_t vmax_mv, uint8_t *reg_out)
{
	uint32_t clamped = vmax_mv;
	uint32_t raw_reg;
	uint8_t reg_val;
	uint8_t ptn_4a = 0u;
	uint8_t mod_val = venice_hap.hw_type > 4u ? 0x17u : 0x07u;
	bool did_lock = false;
	const char *err;

	if (!venice_hap.armed || !venice_hap.hw_written || venice_hap.step_mv == 0u) {
		return false;
	}
	if (clamped < 500u) {
		clamped = 500u;
	}
	if (clamped > VENICE_HAP_MAX_VMAX_MV) {
		clamped = VENICE_HAP_MAX_VMAX_MV;
	}
	raw_reg = clamped / venice_hap.step_mv;
	if (raw_reg == 0u) {
		raw_reg = 1u;
	} else if (raw_reg > 0x7fu) {
		raw_reg = 0x7fu;
	}
	reg_val = (uint8_t)raw_reg;
	if (reg_out != NULL) {
		*reg_out = reg_val;
	}
	if (venice_hap.cur_vmax_reg == reg_val) {
		return true;
	}
	/* HAP525_HV (hw_type == 5) sequence verified in qcom-hv-haptics.ko haptics_set_vmax_mv (0x6f4c..0x70a8) */
	if (venice_hap.hw_type == 5u && venice_hap.ptn_obs != 0 && venice_hap.ptn_wr != 0) {
		if ((err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_VMAX_CFG_LOCK, 0x04u, 0x04u)) != NULL ||
		    (err = venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_VMAX_LOCK_4A, &ptn_4a, 1)) != NULL ||
		    (err = venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_VMAX_LOCK_4A, (uint8_t)(ptn_4a & ~0x80u))) != NULL ||
		    (err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_MOD_CTL, mod_val)) != NULL) {
			say("haptic: sm8950: VMAX_CFG type5 unlock failed (%s)\n", err);
			broken = true;
			return false;
		}
		did_lock = true;
	}
	err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_VMAX_CFG, reg_val);
	if (err != NULL) {
		say("haptic: sm8950: VMAX_CFG write failed (%s)\n", err);
		broken = true;
		return false;
	}
	if (did_lock) {
		if ((err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_VMAX_CFG_LOCK, 0x04u, 0x00u)) != NULL ||
		    (err = venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_VMAX_LOCK_4A, ptn_4a)) != NULL) {
			say("haptic: sm8950: VMAX_CFG type5 relock failed (%s)\n", err);
			broken = true;
			return false;
		}
	}
	venice_hap.cur_vmax_reg = reg_val;
	(void)venice_wait_drv_idle(NULL);
	return true;
}

static bool
venice_wait_brake_done(uint32_t max_ms, uint64_t before_us)
{
	uint8_t sts = 0xffu;
	uint32_t period = venice_hap.tlra_us ? venice_hap.tlra_us : VENICE_HAP_TLRA_US;
	uint32_t half = period / 2u;
	uint32_t budget = max_ms * 1000u;
	if (half == 0u) half = VENICE_HAP_TLRA_US / 2u;
	venice_hap.brake_poll_step_us = half;
	venice_hap.brake_last_polls = 0u;
	venice_hap.brake_last_sts = 0xffu;
	/* Retail haptics_enable_play (0x7f3c..0x7fc8) sleeps half T_LRA
	 * before each HPWR_INTF read. Keep the existing wall-clock budget
	 * even if the XNU scheduler oversleeps, and bound count independently.
	 * HPWR==3 is NOT successful stop (it is accepted only for VMAX). */
	for (uint32_t n = 0; n < (budget + half - 1u) / half; n++) {
		uint64_t elapsed = now_us() - before_us;
		if (elapsed >= budget) break;
		if (leaving) {
			venice_hap.brake_aborted++;
			return false;
		}
		uint32_t remaining = budget - (uint32_t)elapsed;
		sleep_us(half < remaining ? half : remaining);
		venice_hap.brake_last_polls++;
		if (venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_DRV_STS, &sts, 1) != NULL) {
			venice_hap.brake_read_err_cnt++;
			venice_hap.brake_last_sts = 0xffu;
			return false;
		}
		venice_hap.brake_last_sts = sts;
		if ((sts & 0x03u) == 0u) {
			venice_hap.brake_done_cnt++;
			return true;
		}
	}
	venice_hap.brake_timeout_cnt++;
	return false;
}

/* F009..F00C: FIFO occupancy (big-endian), HPWR_INTF and FAULT_STATUS.
 * Sampling never queues data, retries, waits or extends the drive deadline.
 * A lower occupancy only attests consumption into the PMIC, not motion. */
static uint8_t
venice_fifo_snapshot(uint32_t stage)
{
	struct venice_fifo_watch *w = &venice_hap.watch;
	uint8_t data[4];
	if (!w->held || stage >= 4u || w->started_us == 0u || leaving) return 0xffu;
	w->stages |= (uint8_t)(1u << stage);
	/* Match stock qcom-hv-haptics.ko haptics_get_status_data (0x6ba8..0x6c60):
	 * rewrite 0xf071=0x80, 0xf070=0x05 before every 0xf009..0xf00a read so
	 * the PMIC refreshes the status latch rather than returning a stale fill. */
	if (venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_SEL_HI, 0x80u) != NULL ||
	    venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_SEL_LO, 0x05u) != NULL) {
		w->errors++;
		return 0xffu;
	}
	w->relatches++;
	if (venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_STATUS_MSB, data, 4u) != NULL) {
		w->errors++;
		return 0xffu;
	}
	uint32_t raw = ((uint32_t)data[0] << 8) | data[1];
	uint32_t fill = raw & 0x1fffu;
	w->reads++;
	w->fault_mask |= data[3];
	if ((data[2] & 3u) == 3u && !(w->seen & 1u)) { w->seen |= 1u; w->ready++; }
	if ((raw & 0x2000u) || fill > w->sent) {
		w->bad_count++;
	} else {
		if (fill < w->sent && !(w->seen & 2u)) { w->seen |= 2u; w->moved++; }
		if (fill == 0 && w->sent == 2u && !(w->seen & 4u)) { w->seen |= 4u; w->empty++; }
	}
	if (w->streams == 1u) {
		w->first_mask |= 1u << stage;
		w->first_raw[stage] = (raw << 16) | ((uint32_t)data[2] << 8) | data[3];
		w->first_age[stage] = (uint32_t)(now_us() - w->started_us);
	}
	return data[2];
}

/* First four real two-byte streams only. Both reads are after brake,
 * PLAY=0 and boost release. Use the already selected 0x8005 window.
 * A clear FIFO here could reflect the stop itself. Never treat this
 * observation as proof of mechanical motion or use it to retrigger. */
static void
venice_fifo_post_stop(void)
{
	struct venice_fifo_watch *w = &venice_hap.watch;
	if (leaving || broken || !w->held || !w->started_us || w->sent != 2u ||
	    w->post_attempts >= 4u) return;
	uint8_t data[2], irq;
	w->post_attempts++;
	w->post_last_raw = 0xffffu;
	w->post_last_irq = 0xffu;
	w->post_last_age = (uint32_t)(now_us() - w->started_us);
	if (venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_SEL_HI, 0x80u) != NULL ||
	    venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_SEL_LO, 0x05u) != NULL) {
		w->post_errors++;
		return;
	}
	w->relatches++;
	if (venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_STATUS_MSB, data, 2u) != NULL ||
	    venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_IRQ_RT, &irq, 1u) != NULL) {
		w->post_errors++;
		return;
	}
	w->post_last_raw = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
	w->post_last_irq = irq;
	if ((w->post_last_raw & 0x3fffu) == 0) w->post_zero++;
	if (irq & 0x02u) w->post_irq_empty++;
}

static bool
venice_fifo_restore_sel(void)
{
	struct venice_fifo_watch *w = &venice_hap.watch;
	if (!w->held) return true;
	bool ok = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_SEL_HI, w->saved[1]) == NULL;
	if (venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_SEL_LO, w->saved[0]) != NULL) ok = false;
	if (ok) w->held = false;
	else { w->restore_errors++; broken = true; }
	return ok;
}

static void
venice_read_act_rb(uint8_t *sts_out, uint8_t *vmax_out, uint8_t *r50_out, uint8_t *r4c_out)
{
	*sts_out = 0xffu;
	*vmax_out = 0xffu;
	*r50_out = 0xffu;
	*r4c_out = 0xffu;
	if (venice_hap.watch.held) {
		*sts_out = venice_fifo_snapshot(venice_hap.watch.sent == 1u ? 0u : 1u);
	} else {
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_DRV_STS, sts_out, 1);
	}
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_VMAX_CFG, vmax_out, 1);
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_SIG_SHAPE_CFG, r50_out, 1);
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_PLAY, r4c_out, 1);
}

static void
venice_read_sdam46_cal(void)
{
	const char *err = NULL;

	venice_hap.sdam_read_ok = false;
	bzero(venice_hap.sdam_buf, sizeof(venice_hap.sdam_buf));
	if (venice_hap.sdam_obs == 0) {
		say("VENICE-HAPTIC-SDAM46: apid=%d ok=0 reason=absent\n", venice_hap.sdam_apid);
		return;
	}
	/* Strictly read-only 32-byte snapshot of pmk8850_sdam_46 [0x40..0x5f] (4 x 8 B SPMI observer reads). */
	for (uint32_t off = 0u; off < VENICE_HAP_SDAM_DUMP_LEN; off += 8u) {
		err = venice_spmi_rd(venice_hap.sdam_obs, (uint8_t)(VENICE_HAP_SDAM_DUMP_BASE + off),
		    &venice_hap.sdam_buf[off], 8u);
		if (err != NULL) {
			say("VENICE-HAPTIC-SDAM46: apid=%d ok=0 off=0x%02x err=%s\n",
			    venice_hap.sdam_apid, VENICE_HAP_SDAM_DUMP_BASE + off, err);
			return;
		}
	}
	venice_hap.sdam_read_ok = true;
	const uint8_t *b = venice_hap.sdam_buf;
	say("VENICE-HAPTIC-SDAM46: apid=%d ok=1 b40=%02x%02x.%02x%02x.%02x%02x.%02x%02x.%02x%02x.%02x%02x.%02x%02x.%02x%02x\n",
	    venice_hap.sdam_apid, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
	    b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
	say("VENICE-HAPTIC-SDAM46-B: b50=%02x%02x.%02x%02x.%02x%02x.%02x%02x.%02x%02x.%02x%02x.%02x%02x.%02x%02x\n",
	    b[16], b[17], b[18], b[19], b[20], b[21], b[22], b[23],
	    b[24], b[25], b[26], b[27], b[28], b[29], b[30], b[31]);
}

static uint32_t
venice_tlra_hz(uint32_t tlra_reg)
{
	uint32_t period_us = tlra_reg * 5u;

	return (period_us != 0u) ? ((1000000u + period_us / 2u) / period_us) : 0u;
}

static void
venice_log_hw_regs(const char *tag)
{
	uint8_t r68 = 0xffu, r46_h = 0xffu, r41_h = 0xffu, r4f_h = 0xffu;
	uint8_t r50 = 0xffu, r72 = 0xffu, r5e = 0xffu, r5f = 0xffu, r4c = 0xffu;
	uint8_t bpat[8] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
	uint8_t ptn_rt[2] = { 0xffu, 0xffu };

	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_HBRIDGE_GATE, &r68, 1);
	if (venice_hap.hbst_obs != 0) {
		(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &r46_h, 1);
		(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_EN_STS, &r41_h, 1);
		(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_INIT_4F, &r4f_h, 1);
	}
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_SIG_SHAPE_CFG, &r50, 1);
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_CLOCK_STS, &r72, 1);
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_FIFO_DIV_H, &r5e, 1);
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_FIFO_DIV_L, &r5f, 1);
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_PLAY, &r4c, 1);
	if (venice_hap.ptn_obs != 0) {
		(void)venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_BRAKE_PAT, bpat, 8u);
		(void)venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_RT_168, ptn_rt, 2u);
	}
	say("VENICE-HAPTIC-REGS: tag=%s armed=%u boot_click=%u hw_wr=%u "
	    "orig_tlra=0x%03x(%uHz) cfg_tlra=0x%03x(%uHz) tlra_keep=%u vmax=%u\n",
	    tag, venice_hap.armed ? 1u : 0u, venice_hap.boot_click ? 1u : 0u, venice_hap.hw_written ? 1u : 0u,
	    venice_hap.orig_tlra_reg, venice_hap.orig_tlra_hz,
	    venice_hap.cfg_tlra_reg, venice_hap.cfg_tlra_hz, venice_hap.tlra_kept_orig ? 1u : 0u,
	    venice_hap.base_vmax_mv);
	say("VENICE-HAPTIC-REGS2: f068=0x%02x f246=0x%02x f241=0x%02x f24f=0x%02x "
	    "f050=0x%02x f072=0x%02x f05e=0x%02x f05f=0x%02x f04c=0x%02x cl=%u brk=%u\n",
	    r68, r46_h, r41_h, r4f_h, r50, r72, r5e, r5f, r4c,
	    venice_hap.cl_mode ? 1u : 0u, venice_hap.brake_en ? 1u : 0u);
	say("VENICE-HAPTIC-REGS3: f170=%02x.%02x.%02x.%02x.%02x.%02x.%02x.%02x f168=%02x.%02x "
	    "period=%u div=%u sdam=(%d,%u,%u,%u,%u,%u)\n",
	    bpat[0], bpat[1], bpat[2], bpat[3], bpat[4], bpat[5], bpat[6], bpat[7],
	    ptn_rt[0], ptn_rt[1],
	    venice_hap.fifo_period, venice_hap.fifo_div_reg,
	    venice_hap.sdam_apid, venice_hap.sdam_wr_ok ? 1u : 0u,
	    venice_hap.sdam_pbs_on_cnt, venice_hap.sdam_pbs_off_cnt,
	    venice_hap.sdam_pbs_err_cnt, venice_hap.boost_open_loop_skip ? 1u : 0u);
	if (venice_hap.hbst_obs != 0) {
		const uint8_t *h = venice_hap.hbst_dump;
		say("VENICE-HAPTIC-HBST: f208=0x%02x f210=0x%02x f240=%02x%02x%02x%02x.%02x%02x%02x%02x.%02x%02x%02x%02x.%02x%02x%02x%02x\n",
		    venice_hap.orig_hbst_08, venice_hap.orig_hbst_10,
		    h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7],
		    h[8], h[9], h[10], h[11], h[12], h[13], h[14], h[15]);
	}
}

static bool
venice_configure_hw(void)
{
	uint8_t vmax_info = 0, clk_sts = 0;
	uint32_t orig_tlra_reg, orig_hz;
	uint32_t cfg_tlra_reg, cfg_period_us, cfg_hz;
	uint32_t min_tlra_reg, max_tlra_reg;
	uint8_t tlra_bytes[2];
	const char *err;

	if ((err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_VMAX_CFG_INFO, &vmax_info, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_CLOCK_STS, &clk_sts, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_EN_CTL, &venice_hap.orig_en_ctl, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_VMAX_CFG, &venice_hap.orig_vmax, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_DRV_SIG_CFG, &venice_hap.orig_drv_sig, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_FIFO_CFG, &venice_hap.orig_fifo_cfg, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_PLAY, &venice_hap.orig_play, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_SIG_SHAPE_CFG, &venice_hap.orig_sig_shape, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TYPE5_55, &venice_hap.orig_type5_55, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TLRA_CFG_H, &venice_hap.orig_tlra_h, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TLRA_CFG_L, &venice_hap.orig_tlra_l, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_FIFO_DIV_H, &venice_hap.orig_fifo_div_h, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_FIFO_DIV_L, &venice_hap.orig_fifo_div_l, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TYPE5_60, &venice_hap.orig_type5_60, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TYPE5_62, &venice_hap.orig_type5_62, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_AUTORES_CFG, &venice_hap.orig_autores_63, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_MOD_CTL, &venice_hap.orig_mod_ctl, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_VMAX_HDRM, &venice_hap.orig_vmax_hdrm, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_HBRIDGE_GATE, &venice_hap.orig_hbridge_gate, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TYPE5_6B, &venice_hap.orig_type5_6b, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_VMAX_CFG_LOCK, &venice_hap.orig_vmax_lock, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TYPE5_76, &venice_hap.orig_type5_76, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TYPE5_86, &venice_hap.orig_type5_86, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_RT_IMP_C7, &venice_hap.orig_cfg_c7, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_FIFO_SYNC_MODE, &venice_hap.orig_ptn_sync, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_VISENSE_46, &venice_hap.orig_ptn_46, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_VMAX_LOCK_4A, &venice_hap.orig_ptn_4a, 1)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_RT_168, venice_hap.orig_ptn_rt, 2u)) != NULL ||
	    (err = venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_BRAKE_PAT, venice_hap.orig_brake_pat, 8u)) != NULL) {
		say("haptic: sm8950: failed to snapshot baseline registers (%s)\n", err);
		return false;
	}
	if (venice_hap.hw_type == 5u &&
	    (venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TRIG_PRIORITY,
	        &venice_hap.priority.orig, 1) != NULL || (venice_hap.orig_play & PMIH_HAP_PLAY_EN))) {
		say("haptic: type5 baseline priority unavailable or PLAY busy; leaving untouched\n");
		return false;
	}
	venice_hap.orig_clock_sts = clk_sts;
	if (venice_hap.hbst_obs != 0) {
		(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_INIT_4F, &venice_hap.orig_hbst_4f, 1);
		venice_hap.hbst_46_saved =
		    (venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &venice_hap.orig_hbst_46, 1) == NULL);
		(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_EN_STS, &venice_hap.orig_hbst_41, 1);
		(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_STATUS1, &venice_hap.orig_hbst_08, 1);
		(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_INT_RT_STS, &venice_hap.orig_hbst_10, 1);
		venice_hap.hbst_dump_ok =
		    (venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_DUMP_BASE, &venice_hap.hbst_dump[0], 8u) == NULL &&
		     venice_spmi_rd(venice_hap.hbst_obs, (uint8_t)(PMIH_HBST_DUMP_BASE + 8u),
		         &venice_hap.hbst_dump[8], 8u) == NULL);
	}

	venice_hap.step_mv = (vmax_info & 0x02u) ? 50u : 32u;
	/*
	 * TLRA_CFG encoding (0xf05c[3:0]:0xf05d[7:0]): 12-bit unsigned value at 5 us/LSB.
	 * HAP525_HV (hw_type == 5) must NOT multiply period_us by 1024/1000.
	 * 1. Read pmk8850_sdam_46 [0x40..0x5f] read-only and log raw bytes for hardware verification.
	 * 2. When explicit haptic_sdam_tlra_off=0x40..0x5e is set, decode 16-bit CL_TLRA (LE default,
	 *    or BE with haptic_sdam_tlra_be=1) and accept strictly if unmasked 12-bit value lies in
	 *    [120..220 Hz] (reg 909..1666). Uncalibrated/0/out-of-range SDAM never overrides orig_tlra.
	 * 3. Otherwise keep orig_tlra (e.g. r1144 0x602 = 130 Hz) whenever it lies in [120..220 Hz],
	 *    falling back to dtbo-0.dts 6580 us (0x524 = 152 Hz) only if orig_tlra itself is invalid.
	 */
	min_tlra_reg = ((venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_TLRA) != 0u || venice_hap.tlra_override_us != 0u) ?
	    VENICE_HAP_DTS_TLRA_MIN_REG : VENICE_HAP_TLRA_MIN_REG;
	max_tlra_reg = ((venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_TLRA) != 0u || venice_hap.tlra_override_us != 0u) ?
	    VENICE_HAP_DTS_TLRA_MAX_REG : VENICE_HAP_TLRA_MAX_REG;
	venice_read_sdam46_cal();
	orig_tlra_reg = (((uint32_t)venice_hap.orig_tlra_h & 0x0fu) << 8) | (uint32_t)venice_hap.orig_tlra_l;
	orig_hz = venice_tlra_hz(orig_tlra_reg);
	bool used_sdam = false;
	bool used_ovr = false;
	venice_hap.sdam_tlra_raw = 0u;
	venice_hap.sdam_tlra_hz = 0u;
	venice_hap.sdam_tlra_src = "unverified";
	if (venice_hap.tlra_override_us != 0u) {
		cfg_tlra_reg = venice_hap.tlra_override_us / 5u;
		if (cfg_tlra_reg < VENICE_HAP_DTS_TLRA_MIN_REG) cfg_tlra_reg = VENICE_HAP_DTS_TLRA_MIN_REG;
		if (cfg_tlra_reg > VENICE_HAP_DTS_TLRA_MAX_REG) cfg_tlra_reg = VENICE_HAP_DTS_TLRA_MAX_REG;
		venice_hap.tlra_kept_orig = (cfg_tlra_reg == orig_tlra_reg);
		venice_hap.sdam_tlra_src = "dts_ovr";
		used_ovr = true;
	} else if (venice_hap.sdam_read_ok &&
	    venice_hap.sdam_tlra_off >= VENICE_HAP_SDAM_DUMP_BASE &&
	    venice_hap.sdam_tlra_off <= VENICE_HAP_SDAM_DUMP_BASE + VENICE_HAP_SDAM_DUMP_LEN - 2u) {
		uint32_t idx = venice_hap.sdam_tlra_off - VENICE_HAP_SDAM_DUMP_BASE;
		uint32_t lo = venice_hap.sdam_buf[idx];
		uint32_t hi = venice_hap.sdam_buf[idx + 1u];
		uint32_t raw = venice_hap.sdam_tlra_be ? ((lo << 8) | hi) : ((hi << 8) | lo);
		venice_hap.sdam_tlra_raw = raw;
		if (raw != 0u && raw != 0xffffu && (raw & 0xf000u) == 0u &&
		    raw >= min_tlra_reg && raw <= max_tlra_reg) {
			cfg_tlra_reg = raw;
			venice_hap.sdam_tlra_hz = venice_tlra_hz(raw);
			venice_hap.sdam_tlra_src = "sdam46";
			venice_hap.tlra_kept_orig = (raw == orig_tlra_reg);
			used_sdam = true;
		} else {
			venice_hap.sdam_tlra_hz = (raw != 0u && (raw & 0xf000u) == 0u) ? venice_tlra_hz(raw) : 0u;
			venice_hap.sdam_tlra_src = "sdam_invalid";
		}
	}
	if (!used_ovr && !used_sdam) {
		if (orig_tlra_reg >= min_tlra_reg && orig_tlra_reg <= max_tlra_reg) {
			cfg_tlra_reg = orig_tlra_reg;
			venice_hap.tlra_kept_orig = true;
			if (venice_hap.sdam_tlra_off == 0u) {
				venice_hap.sdam_tlra_src = "orig_tlra";
			}
		} else {
			cfg_tlra_reg = VENICE_HAP_DTS_TLRA_REG; /* 6580 / 5 = 1316 = 0x0524 (~152 Hz), NO 1024/1000 */
			venice_hap.tlra_kept_orig = false;
			venice_hap.sdam_tlra_src = "dts_nom";
		}
	}
	cfg_period_us = cfg_tlra_reg * 5u;
	cfg_hz = venice_tlra_hz(cfg_tlra_reg);
	if ((venice_hap.dts_flags & (VENICE_HAP_DTS_FLAG_WIN_SYNC | VENICE_HAP_DTS_FLAG_TLRA)) != 0u ||
	    venice_hap.tlra_override_us != 0u) {
		uint32_t wf = (cfg_period_us * 48u + 500u) / 1000u;
		if (wf < VENICE_HAP_WIN_MIN_FRAMES) wf = VENICE_HAP_WIN_MIN_FRAMES;
		if (wf > VENICE_HAP_WIN_MAX_FRAMES) wf = VENICE_HAP_WIN_MAX_FRAMES;
		venice_hap.stream_win_frames = wf;
	} else {
		venice_hap.stream_win_frames = VENICE_STREAM_WIN_FRAMES;
	}
	venice_hap.orig_tlra_reg = orig_tlra_reg;
	venice_hap.orig_tlra_hz = orig_hz;
	venice_hap.cfg_tlra_reg = cfg_tlra_reg;
	venice_hap.cfg_tlra_hz = cfg_hz;
	venice_hap.tlra_us = cfg_period_us;
	venice_hap.click_cycles = (venice_hap.click_ms * 1000u >= cfg_period_us * 5u / 2u) ? 3u : 2u;
	venice_hap.brake_wait_ms = (cfg_period_us * 5u / 2u + 999u) / 1000u;
	if (venice_hap.brake_wait_ms < 15u) {
		venice_hap.brake_wait_ms = 15u;
	} else if (venice_hap.brake_wait_ms > 24u) {
		venice_hap.brake_wait_ms = 24u;
	}
	say("VENICE-HAPTIC-SDAM46-T: off=0x%02x raw=0x%04x hz=%u src=%s use=0x%03x(%uHz) cyc=%u\n",
	    venice_hap.sdam_tlra_off, venice_hap.sdam_tlra_raw, venice_hap.sdam_tlra_hz,
	    venice_hap.sdam_tlra_src, cfg_tlra_reg, cfg_hz, venice_hap.click_cycles);
	say("VENICE-HAPTIC-DTS: flags=0x%x tlra=%uus win=%u ar=%u cl=%u brk=%u vmax=%u\n",
	    venice_hap.dts_flags, cfg_period_us, venice_hap.stream_win_frames,
	    venice_hap.auto_res_mode, venice_hap.cl_mode ? 1u : 0u,
	    venice_hap.brake_en ? 1u : 0u, venice_hap.base_vmax_mv);
	tlra_bytes[0] = (uint8_t)((cfg_tlra_reg >> 8) & 0x0fu);
	tlra_bytes[1] = (uint8_t)(cfg_tlra_reg & 0xffu);

	/*
	 * Strict dry-run (haptic_arm=0 / disarmed): zero SPMI writes anywhere so the actuator
	 * cannot click, tick, or twitch even once, while state machine, envelope math, TLRA
	 * calculation, and trig_dry telemetry remain fully active.
	 */
	if (!venice_hap.armed) {
		venice_hap.hw_written = false;
		venice_hap.brake_pat_written = false;
		venice_hap.configured = true;
		venice_log_hw_regs("init");
		return true;
	}

	venice_hap.hw_written = true;
	/* Ensure playback is stopped before configuring VMAX / T_LRA / H-bridge / analog / FIFO. */
	if ((err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_PLAY, 0x00u)) != NULL) {
		say("haptic: sm8950: initial PLAY stop failed (%s)\n", err);
		return false;
	}
	(void)venice_wait_drv_idle(NULL);

	/* 1. HBOOST init (qcom-hv-haptics.ko haptics_hw_init 0x270c: 0xf24f = 0x13) */
	if (venice_hap.hbst_wr_ok && venice_hap.hbst_wr != 0) {
		if ((err = venice_spmi_wr1(venice_hap.hbst_wr, PMIH_HBST_INIT_4F, 0x13u)) != NULL) {
			say("haptic: sm8950: hbst 0xf24f init failed (%s)\n", err);
			broken = true;
			return false;
		}
	}

	venice_hap.cur_vmax_reg = 0xffu;
	if (!venice_set_vmax_mv(venice_hap.base_vmax_mv, NULL)) {
		return false;
	}

	/* 2. Signal shaping & damping:
	 *    0xf049 mask 0x13 = 0x01 (drv_sig_shape=1 sine);
	 *    0xf050 mask 0xcf = 0x41 default (haptic_cl=1 closed-loop V/I-sense damping) or 0x01 (haptic_cl=0).
	 *    With brake_en=1 (default): PLAY=0x88->0x08->0x00 + 0xf170..0xf177=[10 08 06 00...];
	 *    with haptic_brake=0: PLAY=0x80->0x00 (wf-brake-disable natural ring-down, 0xf170 untouched). */
	if ((err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_DRV_SIG_CFG, 0x13u, VENICE_HAP_DRV_SIG_SHAPE)) != NULL ||
	    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_SIG_SHAPE_CFG, 0xcfu, venice_hap.sig_shape_val)) != NULL) {
		say("haptic: sm8950: signal shape configure failed (%s)\n", err);
		broken = true;
		return false;
	}
	if (venice_hap.brake_en) {
		if ((err = venice_spmi_wr_bytes(venice_hap.ptn_wr, PMIH_PTN_BRAKE_PAT, venice_brake_pat, 8u)) != NULL) {
			say("haptic: sm8950: brake pattern configure failed (%s)\n", err);
			broken = true;
			return false;
		}
		venice_hap.brake_pat_written = true;
	}

	/* 3. HAP525_HV (hw_type >= 5) VMAX_HDRM (0xf067=0x1e, qcom-hv-haptics.ko 0x28b4..0x28dc),
	 *    analog/sine registers (0x2948..0x2b20), qcom,rt-imp-detect (0xf0c7, 0x5e78..0x5eb0),
	 *    and optional auto-res config (haptics_autores_config 0x781c..0x7928). */
	if (venice_hap.hw_type >= 5u) {
		uint8_t rb_hdrm = 0xffu;
		if ((err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_VMAX_HDRM, 0x1eu)) != NULL ||
		    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_VMAX_HDRM, &rb_hdrm, 1)) != NULL ||
		    rb_hdrm != 0x1eu) {
			say("haptic: sm8950: HAP525_HV VMAX_HDRM 0xf067 configure failed (%s rb=0x%02x)\n",
			    err != NULL ? err : "mismatch", rb_hdrm);
			broken = true;
			return false;
		}
		if ((err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_60, 0xffu, 0xd5u)) != NULL ||
		    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_62, 0x7fu, 0x71u)) != NULL ||
		    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_86, 0x07u, 0x07u)) != NULL ||
		    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_6B, 0xc7u, 0x86u)) != NULL ||
		    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_55, 0xd3u, 0x43u)) != NULL ||
		    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_76, 0x03u, 0x02u)) != NULL) {
			say("haptic: sm8950: HAP525_HV analog/sine configure failed (%s)\n", err);
			broken = true;
			return false;
		}
		if ((venice_hap.orig_ptn_46 & 0x80u) != 0u) {
			uint8_t rb_c7 = 0xffu;
			if ((err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_RT_IMP_C7, 0xd0u, 0xc0u)) != NULL ||
			    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_RT_IMP_C7, &rb_c7, 1)) != NULL ||
			    (rb_c7 & 0xd0u) != 0xc0u) {
				say("haptic: sm8950: HAP525_HV rt-imp 0xf0c7 configure failed (%s rb=0x%02x)\n",
				    err != NULL ? err : "mismatch", rb_c7);
				broken = true;
				return false;
			}
			venice_hap.cfg_c7_written = true;
		}
		if (venice_hap.auto_res_mode != 0u) {
			uint8_t r63 = venice_hap.auto_res_mode == 2u ? 0xd1u : 0x51u;
			if ((err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_AUTORES_CFG, 0xffu, r63)) != NULL ||
			    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_60, 0xffu, 0x15u)) != NULL ||
			    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_86, 0x07u, 0x01u)) != NULL ||
			    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TYPE5_62, 0x7fu, 0x32u)) != NULL) {
				say("haptic: sm8950: HAP525_HV auto-res configure failed (%s)\n", err);
				broken = true;
				return false;
			}
			venice_hap.auto_res_written = true;
		}
	}

	/* Internal type 5 has no external HPWR regulator. Retail hw_init
	 * 0x29fc..0x2a0c skips FORCE_VREG_RDY here. Preserve the boot value
	 * until a real request, and never add an artificial ready bit. */
	if ((venice_hap.hw_type != 5u &&
	     (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_HBRIDGE_GATE, 0x01u, 0x01u)) != NULL) ||
	    (!venice_hap.tlra_kept_orig &&
	     (err = venice_spmi_wr_bytes(venice_hap.cfg_wr, PMIH_HAP_TLRA_CFG_H, tlra_bytes, 2)) != NULL) ||
	    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_FIFO_CFG, 0x04u, 0x00u)) != NULL) {
		say("haptic: sm8950: hardware configure failed (%s)\n", err);
		broken = true;
		return false;
	}
	/* HAP525_HV (hw_type >= 5) module-enable toggle + runtime_resume gate release:
	 *   qcom-hv-haptics.ko haptics_toggle_module_enable (0xe958..0xeaa8) toggles 0xf046 0x00 -> 500 us -> 0x80,
	 *   and haptics_init_visense_config (0x5e24..0x5e74) / haptics_runtime_resume (0xedac..0xedec, wa_flags & 0x40)
	 *   writes 0xf168 = 0xff, 0xf169 = 0xff AFTER 0xf046 = 0x80 (cold fastboot leaves 0xf168..0xf169 = 00.00). */
	if (venice_hap.hw_type >= 5u) {
		uint8_t rb_en = 0u;
		uint8_t rb_rt[2] = { 0u, 0u };
		if ((err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_EN_CTL, 0x00u)) != NULL) {
			say("haptic: sm8950: EN_CTL clear failed (%s)\n", err);
			broken = true;
			return false;
		}
		sleep_us(500u);
		if ((err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_EN_CTL, 0x80u)) != NULL ||
		    (err = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_EN_CTL, &rb_en, 1)) != NULL ||
		    (rb_en & 0x80u) == 0u ||
		    (err = venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_RT_168, 0xffu)) != NULL ||
		    (err = venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_RT_169, 0xffu)) != NULL ||
		    (err = venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_RT_168, rb_rt, 2u)) != NULL ||
		    rb_rt[0] != 0xffu || rb_rt[1] != 0xffu) {
			say("haptic: sm8950: HAP525_HV runtime resume 0xf046/0xf168 failed (%s en=0x%02x rt=%02x.%02x)\n",
			    err != NULL ? err : "mismatch", rb_en, rb_rt[0], rb_rt[1]);
			broken = true;
			return false;
		}
		venice_hap.rt_resume_cnt++;
	} else if ((err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_EN_CTL, 0x80u)) != NULL) {
		say("haptic: sm8950: hardware enable failed (%s)\n", err);
		broken = true;
		return false;
	}
	venice_hap.configured = true;
	venice_log_hw_regs("init");
	return true;
}

static bool
venice_write_fifo_samples(const uint8_t *wave, uint32_t wave_len)
{
	const char *err;
	uint32_t off = 0u;

	if (!venice_hap.armed || !venice_hap.hw_written) {
		return false;
	}

	/* Verified in qcom-hv-haptics.ko haptics_update_memory_data (0x8ce4..0x8e44):
	 *   4-byte chunks -> ptn+0x20 (FIFO_DIN_4B);
	 *   1..3-byte tail -> ptn+0x2c (FIFO_DIN_1B) for hw_type != 2 (or 4B padded to ptn+0x20 for hw_type == 2). */
	while (wave_len - off >= 4u) {
		err = venice_spmi_wr_bytes(venice_hap.ptn_wr, PMIH_PTN_FIFO_DIN_4B, &wave[off], 4u);
		if (err != NULL) {
			say("haptic: sm8950: FIFO data write failed at +%u (%s)\n", off, err);
			broken = true;
			return false;
		}
		off += 4u;
	}
	if (off < wave_len) {
		uint32_t rem = wave_len - off;
		if (venice_hap.hw_type == 2u) {
			uint8_t pad[4] = { 0u, 0u, 0u, 0u };
			for (uint32_t i = 0u; i < rem; i++) {
				pad[i] = wave[off + i];
			}
			err = venice_spmi_wr_bytes(venice_hap.ptn_wr, PMIH_PTN_FIFO_DIN_4B, pad, 4u);
			if (err != NULL) {
				say("haptic: sm8950: FIFO tail write failed at +%u (%s)\n", off, err);
				broken = true;
				return false;
			}
		} else {
			for (uint32_t i = 0u; i < rem; i++) {
				err = venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_FIFO_DIN_1B, wave[off + i]);
				if (err != NULL) {
					say("haptic: sm8950: FIFO_1B write failed at +%u (%s)\n", off + i, err);
					broken = true;
					return false;
				}
			}
		}
	}
	return true;
}

/* PMIH010X type 5. Read the same 0x8005 selector as retail
 * haptics_get_available_fifo_memory. Save and restore BOTH selector bytes
 * on every path, even on a partial bus failure. No FIFO map writes. */
static bool
venice_fifo_check_fill(uint16_t *raw, uint32_t expected)
{
	uint8_t saved[2], bytes[2];
	vm_offset_t obs = venice_hap.cfg_obs, wr = venice_hap.cfg_wr;
	*raw = 0xffffu;
	if (venice_spmi_rd(obs, PMIH_HAP_SEL_LO, saved, 2u) != NULL) return false;
	bool ok = venice_spmi_wr1(wr, PMIH_HAP_SEL_HI, 0x80u) == NULL &&
	    venice_spmi_wr1(wr, PMIH_HAP_SEL_LO, 0x05u) == NULL &&
	    venice_spmi_rd(obs, PMIH_HAP_STATUS_MSB, bytes, 2u) == NULL;
	/* Defer only the existing final restore for the bounded 2-cycle
	 * stream case. No new selector writes during playback. */
	struct venice_fifo_watch *w = &venice_hap.watch;
	if (ok && expected == 1u && !w->held && w->streams < TOLD_EVENTS &&
	    venice_hap.fifo_period == 0u &&
	    (venice_hap.stream_max_ms == 16u ||
	     (!venice_hap.explicit_stream_max &&
	      (venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_TLRA) != 0u &&
	      venice_hap.click_ms == 16u)) &&
	    venice_hap.click_cycles == 2u && (bytes[0] & 0x3fu) == 0u && bytes[1] == 1u) {
		w->saved[0] = saved[0];
		w->saved[1] = saved[1];
		w->held = true;
		w->sent = 1u;
		w->started_us = 0u;
		w->stages = w->seen = 0u;
		*raw = (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
		return true;
	}
	if (venice_spmi_wr1(wr, PMIH_HAP_SEL_HI, saved[1]) != NULL) ok = false;
	if (venice_spmi_wr1(wr, PMIH_HAP_SEL_LO, saved[0]) != NULL) ok = false;
	if (!ok) return false;
	*raw = (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
	/* Type 5 count spans 13 bits; bit 5 of MSB is FULL, bit 6 EMPTY.
	 * The stock driver uses count, not EMPTY, for its occupancy test. */
	return !(*raw & 0x2000u) && (*raw & 0x1fffu) == expected;
}

static bool
venice_fifo_reject(void)
{
	venice_hap.fifo_guard_errors++;
	broken = true;
	return false; /* no PLAY, no boost, no retries */
}

static bool
venice_write_fifo_buf(const uint8_t *wave, uint32_t wave_len)
{
	const char *err;
	uint8_t period = venice_hap.fifo_period & 0x0fu;

	if (!venice_hap.armed || !venice_hap.hw_written || wave == NULL || wave_len == 0u) {
		return false;
	}
	if (venice_hap.hw_type == 5u) {
		uint8_t play = 0xffu;
		venice_hap.fifo_pre = venice_hap.fifo_load = 0xffffu;
		venice_hap.fifo_len = (uint8_t)wave_len;
		if (wave_len > sizeof(venice_buzz_wave) ||
		    venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_PLAY, &play, 1) != NULL ||
		    (play & PMIH_HAP_PLAY_EN) ||
		    venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_FIFO_MAP, &venice_hap.fifo_map_rb, 1) != NULL ||
		    venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_FIFO_THR, &venice_hap.fifo_thr_rb, 1) != NULL) {
			return venice_fifo_reject();
		}
		/* On an explicit map, allocation is 64*(N+1). Without an override
		 * do not assume a capacity. Verify the exact count before PLAY. */
		uint8_t map = venice_hap.fifo_map_rb;
		if ((map & 0x80u) && wave_len > 64u * ((map & 0x7fu) + 1u)) return venice_fifo_reject();
	}
	/* FIFO period (0 = T_LRA resonant rate matching DTS) and pointer reset (ptn+0x2d: 1 -> 0) for hw_type >= 4. */
	if ((err = venice_spmi_rmw(venice_hap.ptn_obs, venice_hap.ptn_wr, PMIH_PTN_FIFO_SYNC_MODE, 0x0fu, period)) != NULL) {
		say("haptic: sm8950: FIFO period write failed (%s)\n", err);
		broken = true;
		return false;
	}
	if (period >= 8u && venice_hap.fifo_div_reg != 0u) {
		uint8_t div_bytes[2] = {
			(uint8_t)((venice_hap.fifo_div_reg >> 8) & 0x03u),
			(uint8_t)(venice_hap.fifo_div_reg & 0xffu),
		};
		if ((err = venice_spmi_wr_bytes(venice_hap.cfg_wr, PMIH_HAP_FIFO_DIV_H, div_bytes, 2u)) != NULL ||
		    (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_CLOCK_STS, 0x0cu, 0x08u)) != NULL) {
			say("haptic: sm8950: FIFO custom divider write failed (%s)\n", err);
			broken = true;
			return false;
		}
	}
	if ((err = venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_FIFO_PTR_RST, 0x01u)) != NULL ||
	    (err = venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_FIFO_PTR_RST, 0x00u)) != NULL) {
		say("haptic: sm8950: FIFO reset failed (%s)\n", err);
		broken = true;
		return false;
	}
	if (venice_hap.hw_type == 5u &&
	    (venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_FIFO_SYNC_MODE, &venice_hap.fifo_period_rb, 1) != NULL ||
	    (venice_hap.fifo_period_rb & 0x0fu) != period ||
	    !venice_fifo_check_fill(&venice_hap.fifo_pre, 0u))) return venice_fifo_reject();
	if (!venice_write_fifo_samples(wave, wave_len)) return false;
	if (venice_hap.hw_type == 5u && !venice_fifo_check_fill(&venice_hap.fifo_load, wave_len))
		return venice_fifo_reject();
	return true;
}

/* VENICE: only PMIH010X SID 7, peripheral 0xf0. No changes to the
 * SoundWire slave, audio routes, shared clocks or speaker amplifiers.
 * Hold only bit 4. Preserve all unrelated bits and pre-existing claims. */
static bool
venice_priority_release(void)
{
	struct venice_type5_priority *p = &venice_hap.priority;
	if (!p->held) return true;
	if (venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TRIG_PRIORITY,
	    PMIH_HAP_SWR_IGNORE, p->saved) != NULL ||
	    venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TRIG_PRIORITY, &p->after_rb, 1) != NULL ||
	    ((p->after_rb ^ p->saved) & PMIH_HAP_SWR_IGNORE)) {
		p->errors++;
		broken = true;
		return false;
	}
	p->held = false;
	p->released++;
	return true;
}

static bool
venice_priority_acquire(void)
{
	struct venice_type5_priority *p = &venice_hap.priority;
	uint8_t play;
	if (venice_hap.hw_type != 5u) return true;
	if (leaving || p->held ||
	    venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_PLAY, &play, 1) != NULL ||
	    (play & PMIH_HAP_PLAY_EN) ||
	    venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_SWR_ACCESS, &p->swr_access, 1) != NULL ||
	    venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TRIG_PRIORITY, &p->saved, 1) != NULL) {
		p->errors++;
		broken = true;
		return false;
	}
	p->held = true; /* an error can be reported even if the bus write took effect */
	if (venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_TRIG_PRIORITY,
	    PMIH_HAP_SWR_IGNORE, PMIH_HAP_SWR_IGNORE) != NULL ||
	    venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TRIG_PRIORITY, &p->active_rb, 1) != NULL ||
	    p->active_rb != (uint8_t)(p->saved | PMIH_HAP_SWR_IGNORE)) {
		p->errors++;
		(void)venice_priority_release();
		broken = true;
		return false;
	}
	p->acquired++;
	return true;
}

/* PMIH010X type 5 on Venice. The driver reads HBST_EN after MOD_CTL.
 * 0x88fc caches HBST+0x46 bit 7 independently of the +0x41 open-loop
 * classification. On this internal-supply board the 0x7af4 / 0x7b78
 * path selects mask=3,value=0 at 0x7b4c when hBoost is off. The other
 * path (hBoost already on, 0x7bbc) retains the prior value=3 behavior.
 * No boost commands, no extra waits, and no PLAY on uncertain readback. */
static const char *
venice_prepare_play_gate(void)
{
	struct venice_type5_priority *p = &venice_hap.priority;
	vm_offset_t obs = venice_hap.cfg_obs, wr = venice_hap.cfg_wr;
	if (venice_hap.hw_type != 5u)
		return venice_spmi_rmw(obs, wr, PMIH_HAP_HBRIDGE_GATE, 0x03u, 0x03u);

	p->boost46 = p->boost41 = p->gate_before = p->gate_for_play = 0xffu;
	if (!venice_hap.hbst_obs ||
	    venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &p->boost46, 1) != NULL ||
	    venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_EN_STS, &p->boost41, 1) != NULL ||
	    venice_spmi_rd(obs, PMIH_HAP_HBRIDGE_GATE, &p->gate_before, 1) != NULL) {
		p->gate_errors++;
		return "type5 gate input unavailable";
	}
	bool boosted = (p->boost46 & 0x80u) != 0u;
	venice_hap.boost_open_loop_skip = boosted && !(p->boost41 & 0x80u);
	uint8_t gate = (uint8_t)((p->gate_before & ~0x03u) | (boosted ? 0x03u : 0u));
	if (venice_spmi_wr1(wr, PMIH_HAP_HBRIDGE_GATE, gate) != NULL ||
	    venice_spmi_rd(obs, PMIH_HAP_HBRIDGE_GATE, &p->gate_for_play, 1) != NULL ||
	    p->gate_for_play != gate || leaving) {
		p->gate_errors++;
		return "type5 gate write/readback failed";
	}
	if (boosted) p->boosted_gate++;
	else p->auto_gate++;
	return NULL;
}

static bool
venice_type5_ensure_resumed(void)
{
	uint8_t en = 0u;
	uint8_t rt[2] = { 0u, 0u };

	if (venice_hap.hw_type < 5u) {
		return true;
	}
	if (venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_EN_CTL, &en, 1) != NULL ||
	    venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_RT_168, rt, 2u) != NULL) {
		broken = true;
		return false;
	}
	if ((en & 0x80u) != 0u && rt[0] == 0xffu && rt[1] == 0xffu) {
		return true;
	}
	if (((en & 0x80u) == 0u && venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_EN_CTL, 0x80u) != NULL) ||
	    venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_RT_168, 0xffu) != NULL ||
	    venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_RT_169, 0xffu) != NULL ||
	    venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_EN_CTL, &en, 1) != NULL ||
	    venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_RT_168, rt, 2u) != NULL ||
	    (en & 0x80u) == 0u || rt[0] != 0xffu || rt[1] != 0xffu) {
		say("haptic: sm8950: type5 pre-play runtime resume failed (en=0x%02x rt=%02x.%02x)\n",
		    en, rt[0], rt[1]);
		broken = true;
		return false;
	}
	venice_hap.rt_resume_cnt++;
	return true;
}

static bool
venice_start_fifo_buf(uint32_t vmax_mv, const uint8_t *wave, uint32_t wave_len)
{
	uint8_t mod_val = venice_hap.hw_type > 4u ? 0x17u : 0x07u;
	uint8_t play_val = venice_hap.brake_en ? PMIH_HAP_PLAY_START_BRK : (PMIH_HAP_PLAY_EN | PMIH_HAP_PLAY_SRC_FIFO);
	const char *err;

	if (!venice_hap.configured || !venice_hap.armed || !venice_hap.hw_written || broken) {
		return false;
	}
	/* Retail upload_effect 0x331c..0x3360: runtime_resume (0xf046=0x80, 0xf168..69=0xff) + SWR_IGNORE before FIFO. */
	if (leaving || !venice_type5_ensure_resumed() || !venice_priority_acquire()) return false;
	if (!venice_set_vmax_mv(vmax_mv, NULL) || !venice_write_fifo_buf(wave, wave_len) || leaving) {
		(void)venice_fifo_restore_sel();
		(void)venice_priority_release();
		return false;
	}
	if (venice_hap.hw_type == 5u && !venice_boost_vreg_enable(true)) {
		(void)venice_fifo_restore_sel();
		(void)venice_priority_release();
		return false;
	}
	/* qcom-hv-haptics.ko haptics_enable_play (0x7aa8..0x7c80):
	 *   0xf066 = 0x17 (hw_type > 4), type5 reads enabled hBoost (0xf246[7]) before 0xf068 gate,
	 *   retain type5 SWR_IGNORE through PLAY (0x80/0x88), legacy parts use post-PLAY PBS. */
	if ((err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_MOD_CTL, mod_val)) != NULL ||
	    (venice_hap.hw_type > 3u && (err = venice_prepare_play_gate()) != NULL) ||
	    (venice_hap.hw_type != 5u && (err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr,
	        PMIH_HAP_TRIG_PRIORITY, PMIH_HAP_SWR_IGNORE, 0x00u)) != NULL) ||
	    (err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_PLAY, play_val)) != NULL) {
		(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_PLAY, 0u);
		if (venice_hap.hw_type == 5u) {
			(void)venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_HBRIDGE_GATE, 0x03u, 0u);
			(void)venice_boost_vreg_enable(false);
		}
		(void)venice_fifo_restore_sel();
		(void)venice_priority_release();
		say("haptic: sm8950: start FIFO PLAY failed (%s)\n", err);
		broken = true;
		return false;
	}
	if (venice_hap.watch.held) {
		venice_hap.watch.started_us = now_us();
		venice_hap.watch.streams++;
	}
	if (venice_hap.brake_en) {
		venice_hap.brake_en_cnt++;
	}
	if (venice_hap.hw_type != 5u) {
		(void)venice_boost_vreg_enable(true);
	}
	return true;
}

/* Stream one envelope byte (0x01..0x7f) into an active FIFO play without stopping or resetting LRA phase. */
static bool
venice_stream_push_byte(uint8_t amp)
{
	uint8_t sample = (uint8_t)(amp & 0x7fu);

	if (!venice_hap.configured || !venice_hap.armed || !venice_hap.hw_written || broken || sample == 0u) {
		return false;
	}
	bool sent = venice_write_fifo_samples(&sample, 1u);
	if (sent && venice_hap.watch.held) venice_hap.watch.sent++;
	return sent;
}

static bool
venice_stop_play(void)
{
	const char *err;
	bool gate_err = false, brake_err = false;

	if (!venice_hap.configured || venice_hap.cfg_wr == 0) {
		return false;
	}
	if (!venice_hap.armed || !venice_hap.hw_written) {
		return true;
	}
	/* Xiaomi SM8950, PMIH010X type 5, internal boost (no hpwr-supply).
	 * Retail qcom-hv-haptics.ko 0x7afc..0x7b50 clears 0xf068[1:0]
	 * BEFORE disabling PLAY at 0x7c64. v10 left the request asserted
	 * throughout the wait and R1166 observed HPWR=3 until timeout.
	 * Move the existing masked clear, do not add a new drive phase. */
	/* Fault cleanup may re-enter after a failed stop. In that case
	 * only force PLAY off, never issue or wait on a second brake. */
	bool pre = venice_hap.hw_type == 5u && venice_hap.step_mv == 50u &&
	    venice_hap.brake_en && !leaving && !broken;
	if (pre) {
		gate_err = venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr,
		    PMIH_HAP_HBRIDGE_GATE, 0x03u, 0x00u) != NULL;
		if (gate_err) venice_hap.brake_gate_err++;
		else venice_hap.brake_gate_pre++;
	}
	if (venice_hap.brake_en && !leaving && !broken && !gate_err) {
		/* Do not return on a bus error before best-effort PLAY=0 and boost off. */
		err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_PLAY, PMIH_HAP_PLAY_STOP_BRK);
		brake_err = err != NULL;
		if (!brake_err) {
			venice_hap.brake_stop_cnt++;
			uint64_t before_us = now_us();
			(void)venice_wait_brake_done(venice_hap.brake_wait_ms != 0u ?
			    venice_hap.brake_wait_ms : VENICE_HAP_BRAKE_WAIT_MS, before_us);
			uint64_t elapsed_us = now_us() - before_us;
			venice_hap.brake_wait_last_us = elapsed_us > 0xffffffffull ? 0xffffffffu : (uint32_t)elapsed_us;
			if (venice_hap.brake_wait_last_us > venice_hap.brake_wait_max_us) {
				venice_hap.brake_wait_max_us = venice_hap.brake_wait_last_us;
			}
		}
	}
	err = venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_PLAY, 0x00u);
	bool boost_off = venice_boost_vreg_enable(false);
	if (venice_hap.hw_type > 3u && (!pre || gate_err)) {
		/* Preserve legacy non-target paths. Retry a failed clear after disabling PLAY. */
		if (venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr,
		    PMIH_HAP_HBRIDGE_GATE, 0x03u, 0x00u) != NULL) gate_err = true;
	}
	if (pre) {
		/* Capture only after drive and boost have been shut down. Keep the
		 * timeout result separate even if the second sample now reads idle. */
		venice_hap.brake_post_sts = 0xffu;
		venice_hap.brake_gate_rb = 0xffu;
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_DRV_STS, &venice_hap.brake_post_sts, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_HBRIDGE_GATE, &venice_hap.brake_gate_rb, 1);
	}
	bool post_obs = venice_hap.hw_type == 5u && venice_hap.step_mv == 50u && !leaving && !broken;
	if (post_obs && err == NULL && !gate_err && !brake_err && boost_off) venice_fifo_post_stop();
	bool selector_ok = venice_fifo_restore_sel();
	bool priority_ok = venice_priority_release();
	if (err != NULL || gate_err || brake_err || !boost_off || !selector_ok || !priority_ok) {
		say("haptic: stop errors gate=%u brake=%u play=%u boost=%u\n",
		    gate_err ? 1u : 0u, brake_err ? 1u : 0u, err ? 1u : 0u, boost_off ? 0u : 1u);
		broken = true;
		return false;
	}
	if (venice_hap.ptn_wr != 0 && venice_hap.ptn_obs != 0) {
		(void)venice_spmi_rmw(venice_hap.ptn_obs, venice_hap.ptn_wr, PMIH_PTN_FIFO_SYNC_MODE, 0x0fu, 0x00u);
	}
	if (venice_hap.fifo_period >= 8u && venice_hap.fifo_div_reg != 0u) {
		(void)venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_CLOCK_STS, 0x0cu, 0x04u);
	}
	return true;
}

static bool
venice_start_fifo_play(uint32_t vmax_mv, uint32_t samples)
{
	uint32_t n = samples;

	if (n == 0u || n > sizeof(venice_click_wave)) {
		n = (uint32_t)sizeof(venice_click_wave);
	}
	return venice_start_fifo_buf(vmax_mv, venice_click_wave, n);
}

static void
venice_play_boot_click(void)
{
	uint8_t sts_before = 0xffu, sts_after = 0xffu, vmax_reg = 0u;
	uint8_t r68 = 0xffu, r46_h = 0xffu, r41_h = 0xffu, r50 = 0xffu, r72 = 0xffu, r4c = 0xffu;
	uint8_t bpat[8] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
	int err = 0;

	if (!venice_hap.armed || !venice_hap.boot_click || !venice_hap.hw_written) {
		return;
	}
	(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_DRV_STS, &sts_before, 1);
	if (!venice_start_fifo_play(venice_hap.base_vmax_mv, (uint32_t)sizeof(venice_click_wave))) {
		err = -5;
	} else {
		vmax_reg = venice_hap.cur_vmax_reg;
		wait_ms(venice_hap.click_ms != 0u ? venice_hap.click_ms : VENICE_HAP_CLICK_MS);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_DRV_STS, &sts_after, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_HBRIDGE_GATE, &r68, 1);
		if (venice_hap.hbst_obs != 0) {
			(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &r46_h, 1);
			(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_EN_STS, &r41_h, 1);
		}
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_SIG_SHAPE_CFG, &r50, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_CLOCK_STS, &r72, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_PLAY, &r4c, 1);
		if (venice_hap.ptn_obs != 0) {
			(void)venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_BRAKE_PAT, bpat, 8u);
		}
		if (!venice_stop_play()) {
			err = -5;
		}
	}
	say("VENICE-HAPTIC-PLAY: click_ms=%u samples=%u period=%u vmax_mv=%u reg=0x%02x step=%u hw_type=%u "
	    "drv_sts=(0x%02x->0x%02x) f068=0x%02x f246=0x%02x f241=0x%02x f050=0x%02x f072=0x%02x f04c=0x%02x "
	    "f170=%02x.%02x.%02x brake_en=%u brake_stops=%u "
	    "sdam=(on=%u,off=%u,err=%u,ol_skip=%u) ptn_ok=%u err=%d\n",
	    venice_hap.click_ms != 0u ? venice_hap.click_ms : VENICE_HAP_CLICK_MS,
	    (unsigned)sizeof(venice_click_wave), venice_hap.fifo_period,
	    venice_hap.base_vmax_mv, vmax_reg, venice_hap.step_mv, venice_hap.hw_type,
	    sts_before, sts_after, r68, r46_h, r41_h, r50, r72, r4c,
	    bpat[0], bpat[1], bpat[2], venice_hap.brake_en ? 1u : 0u, venice_hap.brake_stop_cnt,
	    venice_hap.sdam_pbs_on_cnt, venice_hap.sdam_pbs_off_cnt,
	    venice_hap.sdam_pbs_err_cnt, venice_hap.boost_open_loop_skip ? 1u : 0u,
	    venice_hap.ptn_wr_ok ? 1u : 0u, err);
}

/*
 * Closed-loop Taptic VMAX curve scaled cleanly to base_vmax_mv (default 1650 mV,
 * tunable haptic_vmax_mv=800..3600 mV, hard-clamped <= stock wf-vmax-mv = 3600 mV):
 *   light  (0..4096)      -> 50%..65% of top
 *   medium (4096..16384)  -> 65%..85% of top
 *   heavy  (16384..32767) -> 85%..100% of top
 */
static uint32_t
venice_vmax_for_peak(uint32_t peak)
{
	uint32_t top = venice_hap.base_vmax_mv;
	uint32_t vmax;

	if (top > VENICE_HAP_MAX_VMAX_MV) {
		top = VENICE_HAP_MAX_VMAX_MV;
	}
	if (peak <= 4096u) {
		vmax = (top * 50u) / 100u + (top * 15u * peak) / (100u * 4096u);
	} else if (peak <= 16384u) {
		vmax = (top * 65u) / 100u + (top * 20u * (peak - 4096u)) / (100u * 12288u);
	} else if (peak < 32767u) {
		vmax = (top * 85u) / 100u + (top * 15u * (peak - 16384u)) / (100u * 16383u);
	} else {
		vmax = top;
	}
	if (vmax > top) {
		vmax = top;
	}
	if (vmax < HAKIOS_HAPTIC_MIN_VMAX_MV) {
		vmax = HAKIOS_HAPTIC_MIN_VMAX_MV;
	}
	return vmax;
}

static uint32_t
venice_effect_vmax(uint32_t base_mv, uint32_t scale_pct, uint32_t strength_pm)
{
	uint32_t pm = (strength_pm == 0u) ? 1000u : (strength_pm > 1000u ? 1000u : strength_pm);
	uint32_t mv = (base_mv * scale_pct * pm) / 100000u;

	if (mv < HAKIOS_HAPTIC_MIN_VMAX_MV) {
		mv = HAKIOS_HAPTIC_MIN_VMAX_MV;
	}
	if (mv > HAKIOS_HAPTIC_MAX_VMAX_MV) {
		mv = HAKIOS_HAPTIC_MAX_VMAX_MV;
	}
	return mv;
}

static uint32_t
venice_effect_default_ms(uint32_t effect_id)
{
	uint32_t cms = venice_hap.click_ms != 0u ? venice_hap.click_ms : VENICE_HAP_CLICK_MS;

	switch (effect_id) {
	case HAKIOS_HAPTIC_EFF_TICK:   return cms < VENICE_HAP_TICK_MS ? cms : VENICE_HAP_TICK_MS;
	case HAKIOS_HAPTIC_EFF_CLICK:  return cms;
	case HAKIOS_HAPTIC_EFF_DOUBLE: return 50u;
	case HAKIOS_HAPTIC_EFF_HEAVY:  return 24u;
	case HAKIOS_HAPTIC_EFF_BUZZ:   return 53u;
	default:                       return cms;
	}
}

static bool
venice_budget_admit(uint64_t now, uint32_t vmax_mv, uint32_t dur_ms)
{
	uint32_t cost;

	if (venice_hap.last_pulse_us != 0u && now >= venice_hap.last_pulse_us &&
	    (now - venice_hap.last_pulse_us) < (uint64_t)HAKIOS_HAPTIC_COOLDOWN_MS * 1000ull) {
		return false;
	}
	if (venice_hap.budget_win_start_us == 0u || now < venice_hap.budget_win_start_us ||
	    (now - venice_hap.budget_win_start_us) >= 1000000ull) {
		venice_hap.budget_win_start_us = now;
		venice_hap.budget_used_mvs = 0u;
	}
	cost = vmax_mv * dur_ms;
	if (venice_hap.budget_used_mvs > venice_hap.budget_mvs_sec ||
	    cost > venice_hap.budget_mvs_sec - venice_hap.budget_used_mvs) {
		return false;
	}
	venice_hap.budget_used_mvs += cost;
	venice_hap.last_pulse_us = now;
	return true;
}

static void
venice_sync_sysctls(void)
{
	__atomic_store_n(&g_hap_sysctl_ready,
	    (venice_hap.active && venice_hap.configured && !broken) ? 1 : 0, __ATOMIC_RELEASE);
	__atomic_store_n(&g_hap_sysctl_armed,
	    (venice_hap.active && venice_hap.armed && !broken) ? 1 : 0, __ATOMIC_RELEASE);
	__atomic_store_n(&g_hap_sysctl_mode, level, __ATOMIC_RELEASE);
	__atomic_store_n(&g_hap_sysctl_vmax_mv, venice_hap.base_vmax_mv, __ATOMIC_RELEASE);
	__atomic_store_n(&g_hap_sysctl_trig_ok, venice_hap.trig_ok, __ATOMIC_RELEASE);
	__atomic_store_n(&g_hap_sysctl_trig_dry, venice_hap.trig_dry, __ATOMIC_RELEASE);
	__atomic_store_n(&g_hap_sysctl_trig_thr, venice_hap.trig_throttled, __ATOMIC_RELEASE);
}

static void
venice_exec_effect(uint32_t eff_id, uint32_t strength_pm, uint32_t req_dur_ms, uint32_t flags)
{
	uint64_t now = now_us();
	uint32_t dur_ms = req_dur_ms != 0u ? req_dur_ms : venice_effect_default_ms(eff_id);
	uint32_t scale_pct = (eff_id == HAKIOS_HAPTIC_EFF_TICK) ? 70u :
	                     (eff_id == HAKIOS_HAPTIC_EFF_DOUBLE) ? 85u : 100u;
	uint32_t vmax_mv;
	bool dry;

	if (dur_ms > venice_hap.max_effect_ms) {
		dur_ms = venice_hap.max_effect_ms;
	}
	if (dur_ms == 0u) {
		dur_ms = 10u;
	}
	vmax_mv = venice_effect_vmax(venice_hap.base_vmax_mv, scale_pct, strength_pm);
	dry = (!venice_hap.armed || (flags & HAKIOS_HAPTIC_FLAG_DRY_RUN) != 0u);
	if (!venice_budget_admit(now, vmax_mv, dur_ms)) {
		venice_hap.trig_throttled++;
		venice_sync_sysctls();
		return;
	}
	if (dry) {
		venice_hap.trig_dry++;
		venice_sync_sysctls();
		if (venice_hap.trig_dry <= TOLD_EVENTS) {
			say("VENICE-HAPTIC-TRIG: dry=1 eff=%u vmax_mv=%u dur_ms=%u armed=%u\n",
			    eff_id, vmax_mv, dur_ms, venice_hap.armed ? 1u : 0u);
		}
		return;
	}
	bool ok = false;
	uint32_t cms = venice_hap.click_ms != 0u ? venice_hap.click_ms : VENICE_HAP_CLICK_MS;
	if (eff_id == HAKIOS_HAPTIC_EFF_TICK) {
		ok = venice_start_fifo_buf(vmax_mv, venice_tick_wave, (uint32_t)sizeof(venice_tick_wave));
		if (ok) {
			wait_ms(dur_ms < cms ? dur_ms : cms);
			ok = venice_stop_play();
		}
	} else if (eff_id == HAKIOS_HAPTIC_EFF_DOUBLE) {
		ok = venice_start_fifo_buf(vmax_mv, venice_tick_wave, (uint32_t)sizeof(venice_tick_wave));
		if (ok) {
			wait_ms(cms);
			ok = venice_stop_play();
		}
		if (ok && !leaving && __atomic_load_n(&venice_hap.stop_req, __ATOMIC_ACQUIRE) == 0u) {
			wait_ms(dur_ms > cms ? (dur_ms - cms > 30u ? 30u : dur_ms - cms) : 16u);
			ok = venice_start_fifo_buf(vmax_mv, venice_tick_wave, (uint32_t)sizeof(venice_tick_wave));
			if (ok) {
				wait_ms(cms);
				ok = venice_stop_play();
			}
		}
	} else if (eff_id == HAKIOS_HAPTIC_EFF_HEAVY) {
		ok = venice_start_fifo_buf(vmax_mv, venice_heavy_wave, (uint32_t)sizeof(venice_heavy_wave));
		if (ok) {
			wait_ms(dur_ms < 24u ? dur_ms : 24u);
			ok = venice_stop_play();
		}
	} else if (eff_id == HAKIOS_HAPTIC_EFF_BUZZ) {
		ok = venice_start_fifo_buf(vmax_mv, venice_buzz_wave, (uint32_t)sizeof(venice_buzz_wave));
		if (ok) {
			wait_ms(dur_ms < 53u ? dur_ms : 53u);
			ok = venice_stop_play();
		}
	} else {
		ok = venice_start_fifo_buf(vmax_mv, venice_click_wave, (uint32_t)sizeof(venice_click_wave));
		if (ok) {
			wait_ms(dur_ms < cms ? dur_ms : cms);
			ok = venice_stop_play();
		}
	}
	if (ok) {
		venice_hap.last_pulse_us = now_us();
		venice_hap.trig_ok++;
		taps++;
		if (venice_hap.trig_ok <= TOLD_EVENTS) {
			say("VENICE-HAPTIC-TRIG: dry=0 eff=%u vmax_mv=%u dur_ms=%u reg=0x%02x ok=1\n",
			    eff_id, vmax_mv, dur_ms, venice_hap.cur_vmax_reg);
		}
	} else {
		venice_hap.trig_err++;
		say("VENICE-HAPTIC-TRIG: dry=0 eff=%u vmax_mv=%u dur_ms=%u ok=0\n",
		    eff_id, vmax_mv, dur_ms);
	}
	venice_sync_sysctls();
}

int
hakios_haptic_get_caps(struct hakios_haptic_caps *out)
{
	if (out == NULL) {
		return EINVAL;
	}
	bzero(out, sizeof(*out));
	out->abi_version = HAKIOS_HAPTIC_ABI_VERSION;
	out->hw_type = venice_hap.hw_type;
	out->armed = venice_hap.armed ? 1u : 0u;
	out->ro_mode = venice_hap.ro_mode ? 1u : 0u;
	out->step_mv = venice_hap.step_mv;
	out->base_vmax_mv = venice_hap.base_vmax_mv;
	out->max_vmax_mv = HAKIOS_HAPTIC_MAX_VMAX_MV;
	out->max_effect_ms = venice_hap.max_effect_ms;
	out->max_stream_ms = HAKIOS_HAPTIC_MAX_STREAM_MS;
	out->effect_mask = HAKIOS_HAPTIC_EFF_MASK;
	out->budget_mvs_sec = venice_hap.budget_mvs_sec;
	out->lra_period_us = venice_hap.tlra_us != 0u ? venice_hap.tlra_us : VENICE_HAP_TLRA_US;
	return 0;
}

int
hakios_haptic_get_status(struct hakios_haptic_status *out)
{
	if (out == NULL) {
		return EINVAL;
	}
	bzero(out, sizeof(*out));
	out->ready = (venice_hap.active && venice_hap.configured && !broken) ? 1u : 0u;
	out->armed = (venice_hap.active && venice_hap.armed && !broken) ? 1u : 0u;
	out->broken = broken ? 1u : 0u;
	out->mode = (uint8_t)level;
	out->taps = taps;
	out->loops = loops;
	out->capped = capped;
	out->trig_ok = venice_hap.trig_ok;
	out->trig_dry = venice_hap.trig_dry;
	out->trig_throttled = venice_hap.trig_throttled;
	out->trig_err = venice_hap.trig_err;
	out->energy_mvs_window = venice_hap.budget_used_mvs;
	out->peak_max = peak_max_seen;
	out->written_frames = written_frames;
	out->nonzero_frames = nonzero_frames;
	return 0;
}

int
hakios_haptic_trigger(uint32_t effect_id, uint32_t strength_permille, uint32_t duration_ms)
{
	if (!venice_hap.active || !venice_hap.configured || broken || leaving) {
		return ENODEV;
	}
	if (effect_id < 1u || effect_id > HAKIOS_HAPTIC_EFF_MAX || strength_permille > 1000u) {
		return EINVAL;
	}
	uint32_t flags = venice_hap.armed ? 0u : HAKIOS_HAPTIC_FLAG_DRY_RUN;
	__atomic_store_n(&venice_hap.stop_req, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_hap.pending_effect_id, effect_id, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_hap.pending_strength_pm, strength_permille, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_hap.pending_dur_ms, duration_ms, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_hap.pending_flags, flags, __ATOMIC_RELEASE);
	__atomic_fetch_add(&venice_hap.pending_seq, 1u, __ATOMIC_RELEASE);
	thread_wakeup((event_t)(uintptr_t)&onset_frames);
	return 0;
}

int
hakios_haptic_stop(void)
{
	if (!venice_hap.active || !venice_hap.configured) {
		return ENODEV;
	}
	__atomic_store_n(&venice_hap.stop_req, 1u, __ATOMIC_RELEASE);
	quiet_us = now_us();
	thread_wakeup((event_t)(uintptr_t)&onset_frames);
	return 0;
}

static int
haptic_ioctl(__unused dev_t dev, unsigned long cmd, caddr_t data, __unused int fflag, __unused struct proc *p)
{
	if (data == NULL) {
		return EINVAL;
	}
	switch (cmd) {
	case HAKIOS_HAPTIC_IOC_GET_CAPS:
		return hakios_haptic_get_caps((struct hakios_haptic_caps *)(void *)data);
	case HAKIOS_HAPTIC_IOC_GET_STATUS:
		return hakios_haptic_get_status((struct hakios_haptic_status *)(void *)data);
	case HAKIOS_HAPTIC_IOC_PLAY_EFFECT: {
		const struct hakios_haptic_effect *req = (const struct hakios_haptic_effect *)(const void *)data;
		if (!venice_hap.active || !venice_hap.configured || broken || leaving) {
			return ENODEV;
		}
		if (req->effect_id < 1u || req->effect_id > HAKIOS_HAPTIC_EFF_MAX ||
		    req->strength_permille > 1000u) {
			return EINVAL;
		}
		uint32_t flags = req->flags | (venice_hap.armed ? 0u : HAKIOS_HAPTIC_FLAG_DRY_RUN);
		__atomic_store_n(&venice_hap.stop_req, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&venice_hap.pending_effect_id, req->effect_id, __ATOMIC_RELEASE);
		__atomic_store_n(&venice_hap.pending_strength_pm, req->strength_permille, __ATOMIC_RELEASE);
		__atomic_store_n(&venice_hap.pending_dur_ms, req->duration_ms, __ATOMIC_RELEASE);
		__atomic_store_n(&venice_hap.pending_flags, flags, __ATOMIC_RELEASE);
		__atomic_fetch_add(&venice_hap.pending_seq, 1u, __ATOMIC_RELEASE);
		thread_wakeup((event_t)(uintptr_t)&onset_frames);
		return 0;
	}
	case HAKIOS_HAPTIC_IOC_STOP:
		return hakios_haptic_stop();
	default:
		return ENOTTY;
	}
}

static void
venice_haptic_thread(__unused void *parameter, __unused wait_result_t result)
{
	enum { VHAP_IDLE, VHAP_STREAM, VHAP_REST } state = VHAP_IDLE;
	uint64_t stream_start_us = 0, stream_end_us = 0, rest_until = 0, drain_last_us = 0;
	bool drain_until_silence = false;
	uint32_t burst_idx = 0u;
	uint32_t tlra_us = venice_hap.tlra_us != 0u ? venice_hap.tlra_us : VENICE_HAP_TLRA_US;
	uint32_t click_ms = venice_hap.click_ms != 0u ? venice_hap.click_ms : VENICE_HAP_CLICK_MS;
	bool can_promote_dts = !venice_hap.explicit_stream_max &&
	    (venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_TLRA) != 0u &&
	    venice_hap.max_effect_ms > VENICE_HAP_TRANSIENT_MAX_MS;
	uint32_t stream_max_ms = can_promote_dts ? click_ms :
	    (venice_hap.stream_max_ms != 0u ? venice_hap.stream_max_ms : click_ms);
	uint32_t click_cycles = venice_hap.click_cycles != 0u ? venice_hap.click_cycles : 2u;
	bool transient_cap = (stream_max_ms <= VENICE_HAP_TRANSIENT_MAX_MS);
	bool burst_promoted = false;
	bool promoted_from_soft = false;
	bool soften_pcm = venice_hap.hw_type == 5u && venice_hap.fifo_period == 0u &&
	    stream_max_ms == 16u && click_cycles == 2u;
	uint8_t stream_attack = 0u;

	while (!broken && !leaving) {
		if (__atomic_load_n(&venice_hap.stop_req, __ATOMIC_ACQUIRE) != 0u) {
			__atomic_store_n(&venice_hap.stop_req, 0u, __ATOMIC_RELEASE);
			venice_stream_drop_all();
			drain_until_silence = false;
			if (state == VHAP_STREAM && venice_hap.armed) {
				(void)venice_stop_play();
			}
			state = VHAP_IDLE;
		}
		uint32_t pseq = __atomic_load_n(&venice_hap.pending_seq, __ATOMIC_ACQUIRE);
		if (pseq != venice_hap.consumed_seq) {
			uint32_t eid = __atomic_load_n(&venice_hap.pending_effect_id, __ATOMIC_ACQUIRE);
			uint32_t spm = __atomic_load_n(&venice_hap.pending_strength_pm, __ATOMIC_ACQUIRE);
			uint32_t dms = __atomic_load_n(&venice_hap.pending_dur_ms, __ATOMIC_ACQUIRE);
			uint32_t flg = __atomic_load_n(&venice_hap.pending_flags, __ATOMIC_ACQUIRE);
			venice_hap.consumed_seq = pseq;
			venice_stream_drop_all();
			drain_until_silence = false;
			if (state == VHAP_STREAM && venice_hap.armed) {
				(void)venice_stop_play();
				state = VHAP_IDLE;
			}
			venice_exec_effect(eid, spm, dms, flg);
			continue;
		}
		uint64_t now = now_us();

		/* Test hook: hakios_haptic_pretend() stays separate from SPSC stream_ring. */
		uint32_t hseq = __atomic_load_n(&venice_hap.pretend_seq, __ATOMIC_ACQUIRE);
		if (hseq != venice_hap.pretend_consumed) {
			uint8_t hact = __atomic_load_n(&venice_hap.pretend_active, __ATOMIC_ACQUIRE);
			uint32_t hpeak = __atomic_load_n(&venice_hap.pretend_peak, __ATOMIC_RELAXED);
			venice_hap.pretend_consumed = hseq;
			if (hact != 0u && state != VHAP_REST) {
				uint32_t vmax = venice_vmax_for_peak(hpeak);
				if (state == VHAP_STREAM && venice_hap.armed) {
					(void)venice_stop_play();
					state = VHAP_IDLE;
				}
				if (!venice_hap.armed) {
					venice_hap.trig_dry++;
					venice_sync_sysctls();
				} else if (venice_start_fifo_buf(vmax, venice_tick_wave, (uint32_t)sizeof(venice_tick_wave))) {
					uint8_t rb_sts, rb_vr, rb_50, rb_4c;
					venice_read_act_rb(&rb_sts, &rb_vr, &rb_50, &rb_4c);
					wait_ms(click_ms);
					(void)venice_stop_play();
					taps++;
					venice_hap.trig_ok++;
					venice_sync_sysctls();
					if (taps + loops <= TOLD_EVENTS) {
						say("haptic: sm8950 tap %u (pretend): peak=%u vmax=%u mV sts=0x%02x vr=0x%02x f050=0x%02x\n",
						    taps, hpeak, vmax, rb_sts, rb_vr, rb_50);
					}
				}
			}
			continue;
		}

		switch (state) {
		case VHAP_REST: {
			struct venice_stream_item d;
			while (drain_until_silence && venice_stream_pop(&d)) {
				drain_last_us = now;
				if (d.amp == 0u) {
					drain_until_silence = false;
				}
			}
			if (drain_until_silence && now >= drain_last_us + VENICE_STREAM_TAIL_SILENT_US) {
				drain_until_silence = false;
			}
			if (!drain_until_silence && now >= rest_until) {
				state = VHAP_IDLE;
			}
			break;
		}
		case VHAP_IDLE: {
			struct venice_stream_item e0, e1;
			if (venice_stream_pop(&e0)) {
				if (e0.amp == 0u) {
					break;
				}
				bool has_e1 = venice_stream_peek(0u, &e1);
				if (!e0.full_win || (has_e1 && e1.amp == 0u)) {
					/* Isolated single click: crisp 12-18 ms half-sine envelope + active tail brake. */
					uint32_t vmax = venice_vmax_for_peak(e0.peak);
					if (has_e1 && e1.amp == 0u) {
						(void)venice_stream_pop(&e1);
					}
					venice_hap.stream_win_cnt++;
					if (!venice_hap.armed) {
						venice_hap.trig_dry++;
						venice_sync_sysctls();
					} else if (venice_start_fifo_buf(vmax, venice_tick_wave, (uint32_t)sizeof(venice_tick_wave))) {
						uint8_t rb_sts, rb_vr, rb_50, rb_4c;
						venice_read_act_rb(&rb_sts, &rb_vr, &rb_50, &rb_4c);
						wait_ms(click_ms);
						(void)venice_stop_play();
						taps++;
						venice_hap.trig_ok++;
						venice_sync_sysctls();
						if (taps + loops <= TOLD_EVENTS) {
							say("haptic: sm8950 tap %u: peak=%u vmax=%u mV sts=0x%02x vr=0x%02x f050=0x%02x\n",
							    taps, e0.peak, vmax, rb_sts, rb_vr, rb_50);
						}
					}
					continue;
				}
				/* Per-T_LRA FIFO envelope stream with smooth half-sine shaping & 12-18 ms transient cap
				 * (promotes seamlessly to max_effect_ms under VENICE_HAP_DTS_FLAG_TLRA when >=4 non-zero cycles queue). */
				burst_promoted = false;
				promoted_from_soft = false;
				uint32_t stream_vmax = venice_hap.base_vmax_mv;
				uint32_t shape_tot = transient_cap ? click_cycles : 4u;
				uint8_t shaped0 = soften_pcm ? venice_soft_two_cycle(e0.amp, 0u, 0u) :
				    venice_half_sine_amp(e0.amp, 0u, shape_tot);
				stream_attack = shaped0;
				if (!venice_hap.armed) {
					venice_hap.stream_win_cnt++;
					venice_hap.trig_dry++;
					venice_sync_sysctls();
					state = VHAP_STREAM;
					stream_start_us = now;
					stream_end_us = now + tlra_us;
					burst_idx = 1u;
					break;
				}
				if (venice_start_fifo_buf(stream_vmax, &shaped0, 1u)) {
					uint8_t rb_sts, rb_vr, rb_50, rb_4c;
					now = now_us();
					state = VHAP_STREAM;
					stream_start_us = now;
					stream_end_us = now + tlra_us;
					burst_idx = 1u;
					venice_hap.stream_start_cnt++;
					venice_hap.stream_win_cnt++;
					if (transient_cap) {
						taps++;
					} else {
						loops++;
					}
					venice_hap.trig_ok++;
					venice_sync_sysctls();
					if (taps + loops <= TOLD_EVENTS) {
						venice_read_act_rb(&rb_sts, &rb_vr, &rb_50, &rb_4c);
						say("VENICE-HAPTIC-STREAM: n=%u first_peak=%u amp=0x%02x vmax=%u mV sts=0x%02x vr=0x%02x f050=0x%02x f04c=0x%02x\n",
						    venice_hap.stream_start_cnt, e0.peak, shaped0, stream_vmax, rb_sts, rb_vr, rb_50, rb_4c);
					}
					continue;
				}
				break;
			}
			/* Check if a lone <316-frame UI click sat idle for VENICE_STREAM_PARTIAL_FLUSH_US. */
			uint32_t ppart = __atomic_load_n(&venice_hap.partial_seq, __ATOMIC_ACQUIRE);
			if (ppart != venice_hap.partial_flushed) {
				uint32_t ppeak = __atomic_load_n(&venice_hap.partial_peak, __ATOMIC_RELAXED);
				uint64_t pus = __atomic_load_n(&venice_hap.partial_us, __ATOMIC_RELAXED);
				if (ppeak == 0u) {
					venice_hap.partial_flushed = ppart;
				} else if (now >= pus && (now - pus) >= VENICE_STREAM_PARTIAL_FLUSH_US) {
					uint32_t vmax = venice_vmax_for_peak(ppeak);
					venice_hap.partial_flushed = ppart;
					venice_hap.stream_win_cnt++;
					if (!venice_hap.armed) {
						venice_hap.trig_dry++;
						venice_sync_sysctls();
					} else if (venice_start_fifo_buf(vmax, venice_tick_wave, (uint32_t)sizeof(venice_tick_wave))) {
						uint8_t rb_sts, rb_vr, rb_50, rb_4c;
						venice_read_act_rb(&rb_sts, &rb_vr, &rb_50, &rb_4c);
						wait_ms(click_ms);
						(void)venice_stop_play();
						taps++;
						venice_hap.trig_ok++;
						venice_sync_sysctls();
						if (taps + loops <= TOLD_EVENTS) {
							say("haptic: sm8950 tap %u (partial): peak=%u vmax=%u mV sts=0x%02x vr=0x%02x f050=0x%02x\n",
							    taps, ppeak, vmax, rb_sts, rb_vr, rb_50);
						}
					}
				}
			}
			break;
		}
		case VHAP_STREAM: {
			struct venice_stream_item e;
			if (!burst_promoted && can_promote_dts && burst_idx >= click_cycles) {
				struct venice_stream_item n0;
				if (venice_stream_peek(0u, &n0) && n0.full_win != 0u && n0.amp != 0u) {
					if (venice_hap.armed && venice_hap.watch.held && !venice_fifo_restore_sel()) {
						break;
					}
					burst_promoted = true;
					promoted_from_soft = soften_pcm;
					if (venice_hap.armed) {
						if (taps > 0u) {
							taps--;
						}
						loops++;
						venice_sync_sysctls();
					}
				}
			}
			uint32_t cur_max_ms = burst_promoted ? venice_hap.max_effect_ms : stream_max_ms;
			bool cur_transient = !burst_promoted && transient_cap;
			uint64_t max_us = (uint64_t)cur_max_ms * 1000ull;
			if ((now >= stream_start_us && (now - stream_start_us) >= max_us) ||
			    (cur_transient && burst_idx >= click_cycles && now >= stream_end_us)) {
				capped++;
				rest_until = now + (uint64_t)(cur_transient ? HAKIOS_HAPTIC_COOLDOWN_MS :
				    HAKIOS_HAPTIC_COOLDOWN_MS * 2u) * 1000ull;
				drain_until_silence = cur_transient;
				drain_last_us = now;
				while (venice_stream_pop(&e)) {
					if (e.amp == 0u) {
						drain_until_silence = false;
						break;
					}
				}
				if (!venice_hap.armed || venice_stop_play()) {
					state = VHAP_REST;
				}
				break;
			}
			/* Pace at most ~2 T_LRA cycles ahead in HW FIFO so brake-stop stays crisp. */
			if (stream_end_us <= now + tlra_us && (!cur_transient || burst_idx < click_cycles) &&
			    venice_stream_pop(&e)) {
				uint32_t shape_tot = cur_transient ? click_cycles : 4u;
				uint8_t shaped;
				if (e.amp == 0u) {
					if (!venice_hap.armed || venice_stop_play()) {
						state = VHAP_IDLE;
					}
					break;
				}
				if (soften_pcm && !burst_promoted) {
					struct venice_stream_item n_peek;
					if (burst_idx == 1u && can_promote_dts &&
					    venice_stream_peek(0u, &n_peek) &&
					    n_peek.full_win != 0u && n_peek.amp != 0u) {
						/* v24: Sustained burst already queued behind cycle 1 — ramp monotonically
						 * (212 -> 224 -> 240 -> 255) instead of dipping to 148/255 click release. */
						uint32_t v = ((uint32_t)(e.amp & 0x7fu) * 224u + 127u) / 255u;
						shaped = (uint8_t)(v == 0u ? 1u : (v > 0x7fu ? 0x7fu : v));
					} else {
						shaped = venice_soft_two_cycle(e.amp, burst_idx, stream_attack);
					}
				} else if (promoted_from_soft && burst_idx == 2u) {
					uint32_t v = ((uint32_t)(e.amp & 0x7fu) * 240u + 127u) / 255u;
					shaped = (uint8_t)(v == 0u ? 1u : (v > 0x7fu ? 0x7fu : v));
				} else {
					shaped = venice_half_sine_amp(e.amp, burst_idx, shape_tot);
				}
				if (venice_hap.armed && !venice_stream_push_byte(shaped)) {
					break;
				}
				burst_idx++;
				stream_end_us = (stream_end_us > now ? stream_end_us : now) + tlra_us;
				if (venice_hap.armed) {
					venice_hap.stream_push_cnt++;
					if (venice_hap.stream_push_cnt <= TOLD_EVENTS) {
						uint8_t rb_sts, rb_vr, rb_50, rb_4c;
						venice_read_act_rb(&rb_sts, &rb_vr, &rb_50, &rb_4c);
						say("VENICE-HAPTIC-PUSH: n=%u amp=0x%02x sts=0x%02x vr=0x%02x f050=0x%02x f04c=0x%02x\n",
						    venice_hap.stream_push_cnt, shaped, rb_sts, rb_vr, rb_50, rb_4c);
					}
				}
				venice_hap.stream_win_cnt++;
				continue;
			}
			/* Two passive reads only after the last allowed sample was sent.
			 * At least 4.5 ms remain on BOTH stop bounds (arbiter timeout
			 * 2 ms). Re-evaluate time immediately after each, never sleep
			 * because of an observation. No added wait or retry. */
			struct venice_fifo_watch *w = &venice_hap.watch;
			if (w->held && !leaving && !broken && burst_idx == 2u &&
			    now + 4500u < stream_start_us + max_us && now + 4500u < stream_end_us &&
			    now >= w->started_us) {
				uint64_t age = now - w->started_us;
				uint32_t stage = age >= tlra_us ? 3u : 2u;
				if (age >= tlra_us / 2u && !(w->stages & (1u << stage))) {
					(void)venice_fifo_snapshot(stage);
					continue;
				}
			}
			/* Safety tail stop if no new samples arrive after draining the FIFO. */
			if (!venice_stream_peek(0u, &e) &&
			    now >= stream_end_us + VENICE_STREAM_TAIL_SILENT_US) {
				if (!venice_hap.armed || venice_stop_play()) {
					state = VHAP_IDLE;
				}
			}
			break;
		}
		}
		if (leaving) {
			break;
		}
		assert_wait_timeout((event_t)(uintptr_t)&onset_frames, THREAD_UNINT,
		    state == VHAP_STREAM ? 2000u : 4000u, NSEC_PER_USEC);
		if (!leaving) {
			thread_block(THREAD_CONTINUE_NULL);
		} else {
			clear_wait(current_thread(), THREAD_AWAKENED);
		}
	}
	if (!leaving && state == VHAP_STREAM && venice_hap.armed) {
		(void)venice_stop_play();
	}
	if (!leaving && venice_hap.ready_published) {
		venice_hap.ready_published = false;
		HakiosHapticsGone();
	}
	venice_hap.thread_exited = true;
	venice_sync_sysctls();
	thread_terminate(current_thread());
}

static void
venice_haptic_quiesce(void)
{
	if (!venice_hap.active) {
		return;
	}
	leaving = true;
	if (venice_hap.thread_running) {
		thread_wakeup((event_t)(uintptr_t)&onset_frames);
		if (ml_get_interrupts_enabled()) {
			for (unsigned i = 0; i < 100u && !venice_hap.thread_exited; i++) {
				wait_ms(1);
			}
		}
	}
	if (venice_hap.configured && venice_hap.cfg_obs != 0 && venice_hap.ptn_obs != 0) {
		uint8_t tlra_orig[2] = { venice_hap.orig_tlra_h, venice_hap.orig_tlra_l };
		uint8_t div_orig[2] = { venice_hap.orig_fifo_div_h, venice_hap.orig_fifo_div_l };
		uint8_t rb_en = 0xffu, rb_vmax = 0xffu, rb_play = 0xffu, rb_sts = 0xffu;
		uint8_t rb_68 = 0xffu, rb_50 = 0xffu, rb_72 = 0xffu, rb_4f = 0xffu;
		uint8_t rb_tlra_h = 0xffu, rb_tlra_l = 0xffu;
		uint8_t rb_246 = 0xffu, rb_241 = 0xffu, rb_208 = 0xffu, rb_priority = 0xffu, rb_63 = 0xffu;
		uint8_t rb_67 = 0xffu, rb_c7 = 0xffu;
		uint8_t rb_168[2] = { 0xffu, 0xffu };
		bool priority_read = false;
		uint8_t rb_bpat[8] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
		uint32_t rb_tlra_reg;
		bool verified;

		if (venice_hap.hw_written && venice_hap.cfg_wr != 0 && venice_hap.ptn_wr != 0) {
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_PLAY, 0x00u);
			(void)venice_boost_vreg_enable(false);
			if (venice_hap.hw_type > 3u) {
				(void)venice_spmi_rmw(venice_hap.cfg_obs, venice_hap.cfg_wr, PMIH_HAP_HBRIDGE_GATE, 0x03u, 0x00u);
			}
			(void)venice_fifo_restore_sel();
			(void)venice_priority_release();
			if (venice_hap.brake_pat_written) {
				(void)venice_spmi_wr_bytes(venice_hap.ptn_wr, PMIH_PTN_BRAKE_PAT, venice_hap.orig_brake_pat, 8u);
			}
			(void)venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_FIFO_SYNC_MODE, venice_hap.orig_ptn_sync);
			(void)venice_spmi_wr1(venice_hap.ptn_wr, PMIH_PTN_VMAX_LOCK_4A, venice_hap.orig_ptn_4a);
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_MOD_CTL, venice_hap.orig_mod_ctl);
			if (!venice_hap.tlra_kept_orig) {
				(void)venice_spmi_wr_bytes(venice_hap.cfg_wr, PMIH_HAP_TLRA_CFG_H, tlra_orig, 2u);
			}
			(void)venice_spmi_wr_bytes(venice_hap.cfg_wr, PMIH_HAP_FIFO_DIV_H, div_orig, 2u);
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_CLOCK_STS, venice_hap.orig_clock_sts);
			if (venice_hap.hw_type >= 5u) {
				(void)venice_spmi_wr_bytes(venice_hap.ptn_wr, PMIH_PTN_RT_168, venice_hap.orig_ptn_rt, 2u);
				if (venice_hap.cfg_c7_written) {
					(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_RT_IMP_C7, venice_hap.orig_cfg_c7);
				}
				(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_VMAX_HDRM, venice_hap.orig_vmax_hdrm);
				(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_TYPE5_76, venice_hap.orig_type5_76);
				(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_TYPE5_55, venice_hap.orig_type5_55);
				(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_TYPE5_6B, venice_hap.orig_type5_6b);
				(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_TYPE5_86, venice_hap.orig_type5_86);
				(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_TYPE5_62, venice_hap.orig_type5_62);
				(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_TYPE5_60, venice_hap.orig_type5_60);
				if (venice_hap.auto_res_written) {
					(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_AUTORES_CFG, venice_hap.orig_autores_63);
				}
			}
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_SIG_SHAPE_CFG, venice_hap.orig_sig_shape);
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_DRV_SIG_CFG, venice_hap.orig_drv_sig);
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_HBRIDGE_GATE, venice_hap.orig_hbridge_gate);
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_VMAX_CFG_LOCK, venice_hap.orig_vmax_lock);
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_FIFO_CFG, venice_hap.orig_fifo_cfg);
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_VMAX_CFG, venice_hap.orig_vmax);
			/* Restore the exact inactive source, never an active PLAY value. */
			if (venice_hap.hw_type == 5u && !(venice_hap.orig_play & PMIH_HAP_PLAY_EN))
				(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_PLAY, venice_hap.orig_play);
			(void)venice_spmi_wr1(venice_hap.cfg_wr, PMIH_HAP_EN_CTL, venice_hap.orig_en_ctl);
			if (venice_hap.hbst_wr_ok && venice_hap.hbst_wr != 0) {
				if (venice_hap.hbst_46_saved) {
					(void)venice_spmi_wr1(venice_hap.hbst_wr, PMIH_HBST_CTL_46, venice_hap.orig_hbst_46);
				}
				(void)venice_spmi_wr1(venice_hap.hbst_wr, PMIH_HBST_INIT_4F, venice_hap.orig_hbst_4f);
			}
		}
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_DRV_STS, &rb_sts, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_EN_CTL, &rb_en, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_VMAX_CFG, &rb_vmax, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_PLAY, &rb_play, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TLRA_CFG_H, &rb_tlra_h, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TLRA_CFG_L, &rb_tlra_l, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_HBRIDGE_GATE, &rb_68, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_SIG_SHAPE_CFG, &rb_50, 1);
		(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_CLOCK_STS, &rb_72, 1);
		(void)venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_BRAKE_PAT, rb_bpat, 8u);
		if (venice_hap.hbst_obs != 0) {
			(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_INIT_4F, &rb_4f, 1);
			(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_CTL_46, &rb_246, 1);
			(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_EN_STS, &rb_241, 1);
			(void)venice_spmi_rd(venice_hap.hbst_obs, PMIH_HBST_STATUS1, &rb_208, 1);
		}
		if (venice_hap.auto_res_written) {
			(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_AUTORES_CFG, &rb_63, 1);
		}
		if (venice_hap.hw_type >= 5u) {
			(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_VMAX_HDRM, &rb_67, 1);
			if (venice_hap.cfg_c7_written) {
				(void)venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_RT_IMP_C7, &rb_c7, 1);
			}
			(void)venice_spmi_rd(venice_hap.ptn_obs, PMIH_PTN_RT_168, rb_168, 2u);
		}
		rb_tlra_reg = (((uint32_t)rb_tlra_h & 0x0fu) << 8) | (uint32_t)rb_tlra_l;
		if (venice_hap.hw_type == 5u)
			priority_read = venice_spmi_rd(venice_hap.cfg_obs, PMIH_HAP_TRIG_PRIORITY, &rb_priority, 1) == NULL;
		verified = (venice_hap.hw_type != 5u || (priority_read && !venice_hap.priority.held &&
		           rb_priority == venice_hap.priority.orig && rb_play == venice_hap.orig_play)) &&
		           (venice_hap.hw_type < 5u || (rb_67 == venice_hap.orig_vmax_hdrm &&
		           (!venice_hap.cfg_c7_written || rb_c7 == venice_hap.orig_cfg_c7) &&
		           rb_168[0] == venice_hap.orig_ptn_rt[0] && rb_168[1] == venice_hap.orig_ptn_rt[1])) &&
		           (!venice_hap.auto_res_written || rb_63 == venice_hap.orig_autores_63) &&
		           !venice_hap.watch.held && ((rb_play & 0x80u) == 0u) && (rb_vmax == venice_hap.orig_vmax) &&
		           (rb_en == venice_hap.orig_en_ctl) && (rb_68 == venice_hap.orig_hbridge_gate) &&
		           (rb_50 == venice_hap.orig_sig_shape) &&
		           (rb_tlra_h == venice_hap.orig_tlra_h && rb_tlra_l == venice_hap.orig_tlra_l) &&
		           (memcmp(rb_bpat, venice_hap.orig_brake_pat, 8u) == 0) &&
		           (!venice_hap.hw_written || !venice_hap.hbst_wr_ok ||
		            (rb_4f == venice_hap.orig_hbst_4f &&
		             (!venice_hap.hbst_46_saved || rb_246 == venice_hap.orig_hbst_46)));
		say("VENICE-HAPTIC-QUIESCE: verified=%u hw_wr=%u en=0x%02x(0x%02x) vmax=0x%02x(0x%02x) "
		    "tlra=0x%03x(0x%03x) f050=0x%02x(0x%02x) sts=0x%02x\n",
		    verified ? 1u : 0u, venice_hap.hw_written ? 1u : 0u,
		    venice_hap.orig_en_ctl, rb_en, venice_hap.orig_vmax, rb_vmax,
		    venice_hap.orig_tlra_reg, rb_tlra_reg, venice_hap.orig_sig_shape, rb_50, rb_sts);
		say("VENICE-HAPTIC-Q2: play=0x%02x(0x%02x) f068=0x%02x(0x%02x) f072=0x%02x(0x%02x) "
		    "f24f=0x%02x(0x%02x) f246=0x%02x(0x%02x) f241=0x%02x f208=0x%02x\n",
		    venice_hap.orig_play, rb_play, venice_hap.orig_hbridge_gate, rb_68,
		    venice_hap.orig_clock_sts, rb_72, venice_hap.orig_hbst_4f, rb_4f,
		    venice_hap.orig_hbst_46, rb_246, rb_241, rb_208);
		say("VENICE-HAPTIC-Q3: f170_rb=%02x.%02x.%02x.%02x.%02x.%02x.%02x.%02x "
		    "brake=(en=%u,en_cnt=%u,stops=%u) sdam=(%u,%u,%u)\n",
		    rb_bpat[0], rb_bpat[1], rb_bpat[2], rb_bpat[3],
		    rb_bpat[4], rb_bpat[5], rb_bpat[6], rb_bpat[7],
		    venice_hap.brake_en ? 1u : 0u, venice_hap.brake_en_cnt, venice_hap.brake_stop_cnt,
		    venice_hap.sdam_pbs_on_cnt, venice_hap.sdam_pbs_off_cnt, venice_hap.sdam_pbs_err_cnt);
		say("VENICE-HAPTIC-Q4: stream=(starts=%u,pushes=%u,wins=%u,drops=%u) "
		    "taps=%u loops=%u cap=%u trig=(%u,%u,%u,%u) pk=%u\n",
		    venice_hap.stream_start_cnt, venice_hap.stream_push_cnt,
		    venice_hap.stream_win_cnt, venice_hap.stream_drop_cnt,
		    taps, loops, capped,
		    venice_hap.trig_ok, venice_hap.trig_dry, venice_hap.trig_throttled, venice_hap.trig_err,
		    peak_max_seen);
		say("VENICE-HAPTIC-Q5: v=24 brk_ok=%u timeout=%u rd_err=%u sts=0x%02x wait_us=%u max_us=%u limit_ms=%u\n",
		    venice_hap.brake_done_cnt, venice_hap.brake_timeout_cnt, venice_hap.brake_read_err_cnt,
		    venice_hap.brake_last_sts, venice_hap.brake_wait_last_us, venice_hap.brake_wait_max_us,
		    venice_hap.brake_wait_ms);
		say("VENICE-HAPTIC-Q6: gate_pre=%u err=%u step_us=%u polls=%u aborted=%u post=0x%02x gate=0x%02x\n",
		    venice_hap.brake_gate_pre, venice_hap.brake_gate_err, venice_hap.brake_poll_step_us,
		    venice_hap.brake_last_polls, venice_hap.brake_aborted,
		    venice_hap.brake_post_sts, venice_hap.brake_gate_rb);
		say("VENICE-HAPTIC-Q7: fifo src=%u map=0x%02x thr=0x%02x period=%u len=%u pre=0x%04x load=0x%04x err=%u\n",
		    PMIH_HAP_PLAY_SRC_FIFO, venice_hap.fifo_map_rb, venice_hap.fifo_thr_rb,
		    venice_hap.fifo_period_rb & 0x0fu, venice_hap.fifo_len,
		    venice_hap.fifo_pre, venice_hap.fifo_load, venice_hap.fifo_guard_errors);
		struct venice_type5_priority *p = &venice_hap.priority;
		say("VENICE-HAPTIC-Q10: hw=%u acq=%u rel=%u err=%u f04b=%02x/%02x/%02x/%02x f04e=%02x boost=%02x/%02x\n",
		    venice_hap.hw_type, p->acquired, p->released, p->errors, p->orig,
		    p->active_rb, p->after_rb, rb_priority, p->swr_access, p->boost46, p->boost41);
		say("VENICE-HAPTIC-Q11: auto=%u boosted=%u err=%u f068=0x%02x/0x%02x\n",
		    p->auto_gate, p->boosted_gate, p->gate_errors, p->gate_before, p->gate_for_play);
		struct venice_fifo_watch *w = &venice_hap.watch;
		say("VENICE-HAPTIC-Q8: streams=%u reads=%u ready=%u moved=%u empty2=%u err=%u bad=%u restore=%u fault=0x%02x\n",
		    w->streams, w->reads, w->ready, w->moved, w->empty, w->errors, w->bad_count,
		    w->restore_errors, w->fault_mask);
		say("VENICE-HAPTIC-Q9: mask=0x%x us=%u,%u,%u,%u raw=%08x,%08x,%08x,%08x\n",
		    w->first_mask, w->first_age[0], w->first_age[1], w->first_age[2], w->first_age[3],
		    w->first_raw[0], w->first_raw[1], w->first_raw[2], w->first_raw[3]);
		say("VENICE-HAPTIC-Q12: post_n=%u err=%u zero=%u irq_empty=%u raw=0x%04x irq=0x%02x age_us=%u rel=%u\n",
		    w->post_attempts, w->post_errors, w->post_zero, w->post_irq_empty,
		    w->post_last_raw, w->post_last_irq, w->post_last_age, w->relatches);
		say("VENICE-HAPTIC-Q13: hbst=(en=%u,dis=%u,rdy=%u,nrdy=%u,err=%u) smax=%u\n",
		    venice_hap.hbst_en_cnt, venice_hap.hbst_dis_cnt, venice_hap.hbst_rdy_cnt,
		    venice_hap.hbst_not_rdy_cnt, venice_hap.hbst_err_cnt, venice_hap.stream_max_ms);
	}
	venice_hap.hw_written = false;
	venice_hap.brake_pat_written = false;
	venice_hap.configured = false;
	venice_hap.armed = false;
	venice_hap.active = false;
	venice_sync_sysctls();
}

static void
venice_haptic_init(const struct hakios_board *board)
{
	struct hakios_spmi *arb = &venice_hap.arb;
	uint8_t cfg_rev[6], ptn_rev[6], hbst_rev[6];
	uint8_t cfg_irq = 0, cfg_sts = 0, ptn_irq = 0, ptn_sts = 0, hbst_irq = 0, hbst_sts = 0;
	bool cfg_ok, ptn_ok, hbst_ok;
	unsigned errs = 0;
	uint32_t bus0_n = 0, bus1_n = 0;
	uint32_t spmi_chnls;
	uint32_t vmax_arg = VENICE_HAP_DEFAULT_VMAX_MV;
	uint32_t ro_arg = 0u, arm_arg = 0u, boot_click = 0u, cl_arg = 1u, brake_arg = 1u;
	uint32_t click_ms_arg = VENICE_HAP_CLICK_MS, stream_max_arg = 0u;
	uint32_t sdam_off_arg = 0u, sdam_be_arg = 0u;
	uint32_t dts_arg = 0u, tlra_us_arg = 0u;
	uint32_t max_ms_arg = HAKIOS_HAPTIC_MAX_EFFECT_MS;
	uint32_t budget_arg = HAKIOS_HAPTIC_BUDGET_MVS_SEC;
	uint32_t fifo_period_arg = 0u, fifo_div_arg = 0u;
	bool has_arm, has_cl, has_brake;
	thread_t thread;
	int major;

	bzero(&venice_hap, sizeof(venice_hap));
	venice_hap.cfg_apid = -1;
	venice_hap.ptn_apid = -1;
	venice_hap.hbst_apid = -1;
	venice_hap.sdam_apid = -1;
	venice_hap.sdam_tlra_src = "unverified";
	if (level > 3u) {
		say("haptic: sm8950 (%s): haptic=%u clamped to level=3\n",
		    board->name != NULL ? board->name : "venice", level);
		level = 3u;
	}
	if (PE_parse_boot_argn("haptic_ro", &ro_arg, sizeof(ro_arg)) && ro_arg != 0u) {
		venice_hap.ro_mode = true;
	}
	has_arm = PE_parse_boot_argn("haptic_arm", &arm_arg, sizeof(arm_arg));
	/* Permanently disable boot self-test click unless explicitly requested via haptic_boot_click=1. */
	(void)PE_parse_boot_argn("haptic_boot_click", &boot_click, sizeof(boot_click));
	venice_hap.boot_click = (boot_click != 0u);
	/* Compact opt-in DTS tuning bitmask (`haptic_dts=0..63`, default 0 keeps v16 baseline). */
	if (PE_parse_boot_argn("haptic_dts", &dts_arg, sizeof(dts_arg))) {
		venice_hap.dts_flags = dts_arg & VENICE_HAP_DTS_FLAG_MASK;
	}
	if (PE_parse_boot_argn("haptic_tlra_us", &tlra_us_arg, sizeof(tlra_us_arg)) && tlra_us_arg != 0u) {
		if (tlra_us_arg < VENICE_HAP_DTS_TLRA_MIN_US) tlra_us_arg = VENICE_HAP_DTS_TLRA_MIN_US;
		if (tlra_us_arg > VENICE_HAP_DTS_TLRA_MAX_US) tlra_us_arg = VENICE_HAP_DTS_TLRA_MAX_US;
		venice_hap.tlra_override_us = tlra_us_arg;
	}
	if ((venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_AUTORES_OFF) != 0u) {
		venice_hap.auto_res_mode = 1u;
	} else if ((venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_AUTORES_ON) != 0u) {
		venice_hap.auto_res_mode = 2u;
	}
	/* Restore closed-loop mode 0xf050=0x41 (haptic_cl=0/1, default 1 unless haptic_dts bit 1 selects DTS brake-mode=0)
	 * and active tail braking (haptic_brake=0/1, default 1 unless haptic_dts bit 2 selects wf-brake-disable). */
	has_cl = PE_parse_boot_argn("haptic_cl", &cl_arg, sizeof(cl_arg));
	if (!has_cl && (venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_OPEN_BRAKE) != 0u) {
		cl_arg = 0u;
	}
	venice_hap.cl_mode = (cl_arg != 0u);
	venice_hap.sig_shape_val = venice_hap.cl_mode ? VENICE_HAP_SIG_SHAPE_CLOSED : VENICE_HAP_SIG_SHAPE_OPEN;
	has_brake = PE_parse_boot_argn("haptic_brake", &brake_arg, sizeof(brake_arg));
	if (!has_brake && (venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_NO_BRAKE) != 0u) {
		brake_arg = 0u;
	}
	venice_hap.brake_en = (brake_arg != 0u);
	/* Transient click cap 12..18 ms (default 16 ms = 2-3 LRA cycles); sustained stream opt-in via haptic_stream_max_ms=. */
	if (PE_parse_boot_argn("haptic_click_ms", &click_ms_arg, sizeof(click_ms_arg))) {
		if (click_ms_arg < VENICE_HAP_TRANSIENT_MIN_MS) click_ms_arg = VENICE_HAP_TRANSIENT_MIN_MS;
		if (click_ms_arg > VENICE_HAP_TRANSIENT_MAX_MS) click_ms_arg = VENICE_HAP_TRANSIENT_MAX_MS;
	}
	venice_hap.click_ms = click_ms_arg;
	if (PE_parse_boot_argn("haptic_stream_max_ms", &stream_max_arg, sizeof(stream_max_arg))) {
		if (stream_max_arg < VENICE_HAP_TRANSIENT_MIN_MS) stream_max_arg = VENICE_HAP_TRANSIENT_MIN_MS;
		if (stream_max_arg > HAKIOS_HAPTIC_MAX_EFFECT_MS) stream_max_arg = HAKIOS_HAPTIC_MAX_EFFECT_MS;
		venice_hap.stream_max_ms = stream_max_arg;
		venice_hap.explicit_stream_max = true;
	} else if ((venice_hap.dts_flags & VENICE_HAP_DTS_FLAG_TLRA) != 0u &&
	    max_ms_arg > VENICE_HAP_TRANSIENT_MAX_MS) {
		venice_hap.stream_max_ms = max_ms_arg;
	} else {
		venice_hap.stream_max_ms = click_ms_arg;
	}
	if (PE_parse_boot_argn("haptic_sdam_tlra_off", &sdam_off_arg, sizeof(sdam_off_arg)) &&
	    sdam_off_arg >= VENICE_HAP_SDAM_DUMP_BASE &&
	    sdam_off_arg <= VENICE_HAP_SDAM_DUMP_BASE + VENICE_HAP_SDAM_DUMP_LEN - 2u) {
		venice_hap.sdam_tlra_off = sdam_off_arg;
	}
	if (PE_parse_boot_argn("haptic_sdam_tlra_be", &sdam_be_arg, sizeof(sdam_be_arg))) {
		venice_hap.sdam_tlra_be = (sdam_be_arg != 0u);
	}
	if (PE_parse_boot_argn("haptic_max_ms", &max_ms_arg, sizeof(max_ms_arg))) {
		if (max_ms_arg < 10u) max_ms_arg = 10u;
		if (max_ms_arg > HAKIOS_HAPTIC_MAX_EFFECT_MS) max_ms_arg = HAKIOS_HAPTIC_MAX_EFFECT_MS;
	}
	if (PE_parse_boot_argn("haptic_budget_mvs", &budget_arg, sizeof(budget_arg))) {
		if (budget_arg < 10000u) budget_arg = 10000u;
		if (budget_arg > 960000u) budget_arg = 960000u;
	}
	if (PE_parse_boot_argn("haptic_fifo_period", &fifo_period_arg, sizeof(fifo_period_arg)) &&
	    PE_parse_boot_argn("haptic_fifo_div", &fifo_div_arg, sizeof(fifo_div_arg)) &&
	    fifo_period_arg >= 8u && fifo_period_arg <= 13u && fifo_div_arg > 0u && fifo_div_arg <= 0x3ffu) {
		venice_hap.fifo_period = (uint8_t)fifo_period_arg;
		venice_hap.fifo_div_reg = (uint16_t)fifo_div_arg;
	}
	venice_hap.max_effect_ms = max_ms_arg;
	venice_hap.budget_mvs_sec = budget_arg;
	/* Opt-in safety: haptic=1 is probe/config/dry-run unless haptic_arm=1; haptic>=2 arms by default. */
	venice_hap.armed = !venice_hap.ro_mode && (has_arm ? (arm_arg != 0u) : (level >= 2u));
	if (PE_parse_boot_argn("haptic_vmax_mv", &vmax_arg, sizeof(vmax_arg))) {
		if (vmax_arg < VENICE_HAP_MIN_TUNABLE_VMAX_MV) {
			vmax_arg = VENICE_HAP_MIN_TUNABLE_VMAX_MV;
		} else if (vmax_arg > VENICE_HAP_MAX_VMAX_MV) {
			vmax_arg = VENICE_HAP_MAX_VMAX_MV;
		}
	}
	venice_hap.base_vmax_mv = vmax_arg;

	if (board->spmi.core == 0 || board->spmi.channel_map == 0 || board->spmi.observer == 0) {
		say("haptic: sm8950: incomplete SPMI arbiter addresses (core=0x%x map=0x%x obs=0x%x)\n",
		    board->spmi.core, board->spmi.channel_map, board->spmi.observer);
		level = 0;
		return;
	}
	arb->system = board->spmi.ee;
	arb->core = ml_io_map(board->spmi.core, ARB_CORE_SIZE);
	if (arb->core == 0) {
		say("haptic: sm8950: failed to map SPMI arbiter core (0x%x)\n", board->spmi.core);
		level = 0;
		return;
	}
	arb->version = rd(arb->core + ARB_VERSION);
	bus0_n = rd(arb->core + ARB_FEATURES) & 0x1fffu;
	bus1_n = rd(arb->core + ARB_V8_CHANNELS1) & 0x1fffu;
	if (arb->version < ARB_VERSION_8 || arb->system >= 16u || bus1_n == 0 || bus0_n + bus1_n > ARB_V8_MAX_APIDS) {
		say("haptic: sm8950: invalid SPMI v8 dual-bus geometry (ver=0x%08x ee=%u n0=%u n1=%u)\n",
		    arb->version, arb->system, bus0_n, bus1_n);
		level = 0;
		return;
	}
	venice_hap.bus0_n = bus0_n;
	venice_hap.bus1_n = bus1_n;
	arb->channels = bus1_n;
	arb->first = bus0_n;
	arb->map = ml_io_map(board->spmi.channel_map, ARB_V8_TABLE_SIZE);
	arb->cnfg = ml_io_map(VENICE_SPMI1_CHNL_OWNER, ARB_V8_TABLE_SIZE);
	arb->observer = ml_io_map(board->spmi.observer, (vm_size_t)(bus0_n + bus1_n) * ARB_V8_OBSERVER_CHANNEL);
	if (arb->map == 0 || arb->cnfg == 0 || arb->observer == 0) {
		say("haptic: sm8950: failed to map SPMI bus1 tables (map=0x%x cnfg1=0x%x obs=0x%x)\n",
		    board->spmi.channel_map, VENICE_SPMI1_CHNL_OWNER, board->spmi.observer);
		level = 0;
		return;
	}

	cfg_ok = venice_spmi_probe_periph(arb, bus0_n, bus1_n, VENICE_HAP_PPID_CFG, "cfg", cfg_rev,
	    &cfg_irq, &cfg_sts, true, &venice_hap.cfg_apid, &venice_hap.cfg_wr_ok, &venice_hap.cfg_obs, &errs);
	ptn_ok = venice_spmi_probe_periph(arb, bus0_n, bus1_n, VENICE_HAP_PPID_PTN, "ptn", ptn_rev,
	    &ptn_irq, &ptn_sts, false, &venice_hap.ptn_apid, &venice_hap.ptn_wr_ok, &venice_hap.ptn_obs, &errs);
	hbst_ok = venice_spmi_probe_periph(arb, bus0_n, bus1_n, VENICE_HAP_PPID_HBST, "hbst", hbst_rev,
	    &hbst_irq, &hbst_sts, true, &venice_hap.hbst_apid, &venice_hap.hbst_wr_ok, &venice_hap.hbst_obs, &errs);

	/* Probe pmk8850_sdam_46 (PPID 0x09d) on spmi0_bus [0 .. bus0_n - 1] per retail DTS hap_cfg_sdam.
	 * Degrade gracefully if absent or not owned by EE=0. */
	{
		uint32_t cnfg0_pa = board->spmi.cnfg != 0u ? board->spmi.cnfg : VENICE_SPMI0_CHNL_OWNER;
		vm_offset_t cnfg0 = ml_io_map(cnfg0_pa, ARB_V8_TABLE_SIZE);
		if (cnfg0 != 0) {
			int found_sdam = -1;
			bool own_sdam = false;
			for (uint32_t apid = 0u; apid < bus0_n; apid++) {
				uint32_t entry = rd(arb->map + 4u * apid);
				bool mine;
				if (entry == 0u || (entry & 0x1fffu) != VENICE_HAP_SDAM46_PPID) {
					continue;
				}
				mine = (rd(cnfg0 + 4u * apid) & 7u) == arb->system;
				if (found_sdam < 0 || mine) {
					found_sdam = (int)apid;
					own_sdam = mine;
				}
			}
			venice_hap.sdam_apid = found_sdam;
			venice_hap.sdam_wr_ok = own_sdam;
			if (found_sdam >= 0) {
				venice_hap.sdam_obs = arb->observer + ((vm_offset_t)arb->system << 18) +
				    ARB_V8_OBSERVER_CHANNEL * (uint32_t)found_sdam;
			}
		}
	}

	venice_hap.hw_type = (cfg_rev[1] == 4u || ptn_rev[1] == 4u) ? 4u : 5u;

	say("VENICE-HAPTIC: mode=%u arb_ver=0x%08x n0=%u n1=%u pmic=pmih010x(bus=1,sid=%u) "
	    "apid=(%d,%d,%d) wr=(%u,%u,%u) sdam46=(bus=0,apid=%d,wr=%u) "
	    "cfg=(ok=%u,type=0x%02x,sub=0x%02x,rev=%u.%u,irq=0x%02x,sts=0x%02x) "
	    "ptn=(ok=%u,type=0x%02x,sub=0x%02x,rev=%u.%u,irq=0x%02x) "
	    "hbst=(ok=%u,type=0x%02x,sub=0x%02x,rev=%u.%u,irq=0x%02x,sts=0x%02x) errs=%u\n",
	    level, arb->version, bus0_n, bus1_n, VENICE_HAP_SID,
	    venice_hap.cfg_apid, venice_hap.ptn_apid, venice_hap.hbst_apid,
	    venice_hap.cfg_wr_ok ? 1u : 0u, venice_hap.ptn_wr_ok ? 1u : 0u, venice_hap.hbst_wr_ok ? 1u : 0u,
	    venice_hap.sdam_apid, venice_hap.sdam_wr_ok ? 1u : 0u,
	    cfg_ok ? 1u : 0u, cfg_rev[4], cfg_rev[5], cfg_rev[3], cfg_rev[2], cfg_irq, cfg_sts,
	    ptn_ok ? 1u : 0u, ptn_rev[4], ptn_rev[5], ptn_rev[3], ptn_rev[2], ptn_irq,
	    hbst_ok ? 1u : 0u, hbst_rev[4], hbst_rev[5], hbst_rev[3], hbst_rev[2], hbst_irq, hbst_sts, errs);

	if (venice_hap.ro_mode) {
		say("haptic: sm8950: haptic_ro=1 read-only probe complete (zero SPMI writes)\n");
		venice_sync_sysctls();
		return;
	}
	if (!cfg_ok || !ptn_ok || !venice_hap.cfg_wr_ok || !venice_hap.ptn_wr_ok) {
		venice_hap.armed = false;
		say("haptic: sm8950: write channels unavailable or not owned by ee=%u (cfg_wr=%u ptn_wr=%u); runtime disabled\n",
		    arb->system, venice_hap.cfg_wr_ok ? 1u : 0u, venice_hap.ptn_wr_ok ? 1u : 0u);
		venice_sync_sysctls();
		return;
	}
	spmi_chnls = board->spmi.channels != 0 ? board->spmi.channels : VENICE_SPMI_CHNLS_FALLBACK;
	venice_hap.cfg_wr = ml_io_map(spmi_chnls + ARB_V8_WRITE_CHANNEL * (uint32_t)venice_hap.cfg_apid,
	    ARB_V8_WRITE_CHANNEL);
	venice_hap.ptn_wr = ml_io_map(spmi_chnls + ARB_V8_WRITE_CHANNEL * (uint32_t)venice_hap.ptn_apid,
	    ARB_V8_WRITE_CHANNEL);
	if (hbst_ok && venice_hap.hbst_wr_ok && venice_hap.hbst_apid >= 0) {
		venice_hap.hbst_wr = ml_io_map(spmi_chnls + ARB_V8_WRITE_CHANNEL * (uint32_t)venice_hap.hbst_apid,
		    ARB_V8_WRITE_CHANNEL);
		if (venice_hap.hbst_wr == 0) {
			venice_hap.hbst_wr_ok = false;
		}
	}
	if (venice_hap.sdam_wr_ok && venice_hap.sdam_apid >= 0) {
		venice_hap.sdam_wr = ml_io_map(spmi_chnls + ARB_V8_WRITE_CHANNEL * (uint32_t)venice_hap.sdam_apid,
		    ARB_V8_WRITE_CHANNEL);
		if (venice_hap.sdam_wr == 0) {
			venice_hap.sdam_wr_ok = false;
		}
	}
	if (venice_hap.cfg_wr == 0 || venice_hap.ptn_wr == 0) {
		say("haptic: sm8950: failed to map SPMI write channels (chnls=0x%x)\n", spmi_chnls);
		return;
	}

	venice_hap.active = true;
	if (!venice_configure_hw()) {
		venice_hap.active = false;
		return;
	}

	if (venice_hap.boot_click && venice_hap.armed) {
		venice_play_boot_click();
	}

	venice_sync_sysctls();
	major = cdevsw_add(-1, &haptic_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-haptic") == NULL) {
		say("haptic: sm8950: /dev/hakios-haptic cannot be made\n");
	} else {
		HakiosHapticsReady();
		venice_hap.ready_published = true;
		if (kernel_thread_start(venice_haptic_thread, NULL, &thread) == KERN_SUCCESS) {
			venice_hap.thread_running = true;
			thread_deallocate(thread);
		}
		say("haptic: sm8950: /dev/hakios-haptic ready (vmax=%u mV step=%u hw=%u m=%u arm=%u "
		    "bc=%u cl=%u brk=%u ms=%u smax=%u tlra=0x%03x/%uHz keep=%u)\n",
		    venice_hap.base_vmax_mv, venice_hap.step_mv, venice_hap.hw_type, level,
		    venice_hap.armed ? 1u : 0u, venice_hap.boot_click ? 1u : 0u,
		    venice_hap.cl_mode ? 1u : 0u, venice_hap.brake_en ? 1u : 0u,
		    venice_hap.click_ms, venice_hap.stream_max_ms,
		    venice_hap.cfg_tlra_reg, venice_hap.cfg_tlra_hz, venice_hap.tlra_kept_orig ? 1u : 0u);
	}
}

/* ---- SM8950 ("venice") PMH0101 SPMI Flash LED (opt-in, default OFF) ------------------------------- */

struct venice_flash_state {
	bool active;
	bool ready;
	bool armed;
	bool lit;
	bool broken;
	bool fine_res;
	bool wr_ok;
	bool thread_running;
	volatile bool thread_exited;
	uint32_t mode;
	uint32_t max_ma;
	uint32_t cur_ma;
	uint32_t timeout_ms;
	uint32_t faults;
	uint32_t auto_offs;
	uint32_t on_count;
	uint64_t on_deadline_us;
	uint8_t rev[6];
	uint8_t orig_en_led;
	uint8_t orig_mod_en;
	int apid;
	struct hakios_spmi arb;
	vm_offset_t obs;
	vm_offset_t wr_ch;
};

static struct venice_flash_state venice_flash;
static volatile int32_t g_flash_sysctl_ready;
static volatile int32_t g_flash_sysctl_armed;
static volatile int32_t g_flash_sysctl_active;
static volatile uint32_t g_flash_sysctl_mode;
static volatile uint32_t g_flash_sysctl_max_ma;
static volatile uint32_t g_flash_sysctl_timeout_ms;
static volatile uint32_t g_flash_sysctl_faults;
static volatile uint32_t g_flash_sysctl_auto_offs;

static void
venice_flash_sync_sysctls(void)
{
	__atomic_store_n(&g_flash_sysctl_ready, venice_flash.ready ? 1 : 0, __ATOMIC_RELEASE);
	__atomic_store_n(&g_flash_sysctl_armed, (venice_flash.armed && !venice_flash.broken) ? 1 : 0, __ATOMIC_RELEASE);
	__atomic_store_n(&g_flash_sysctl_active, venice_flash.lit ? 1 : 0, __ATOMIC_RELEASE);
	__atomic_store_n(&g_flash_sysctl_mode, venice_flash.mode, __ATOMIC_RELEASE);
	__atomic_store_n(&g_flash_sysctl_max_ma, venice_flash.max_ma, __ATOMIC_RELEASE);
	__atomic_store_n(&g_flash_sysctl_timeout_ms, venice_flash.timeout_ms, __ATOMIC_RELEASE);
	__atomic_store_n(&g_flash_sysctl_faults, venice_flash.faults, __ATOMIC_RELEASE);
	__atomic_store_n(&g_flash_sysctl_auto_offs, venice_flash.auto_offs, __ATOMIC_RELEASE);
}

static bool
venice_flash_ppid_valid(void)
{
	if (venice_flash.arb.map == 0 || venice_flash.apid < 0) {
		return false;
	}
	return (rd(venice_flash.arb.map + 4u * (uint32_t)venice_flash.apid) & 0x1fffu) == VENICE_FLASH_PPID;
}

static const char *
venice_flash_rd(uint8_t reg, uint8_t *buf, uint32_t count)
{
	const char *err;

	venice_spmi_lock();
	err = hakios_spmi_read_arb(&venice_flash.arb, venice_flash.obs, reg, buf, count);
	venice_spmi_unlock();
	return err;
}

static const char *
venice_flash_wr_checked(uint8_t reg, uint8_t val)
{
	const char *err;
	uint8_t rb = 0xffu;

	if (!venice_flash_reg_writable(reg) || venice_flash.wr_ch == 0 || !venice_flash.wr_ok) {
		return "write_disallowed";
	}
	if (!venice_flash_ppid_valid()) {
		return "ppid_changed";
	}
	venice_spmi_lock();
	err = hakios_spmi_write_arb(&venice_flash.arb, venice_flash.wr_ch, reg, val);
	venice_spmi_unlock();
	if (err != NULL) {
		return err;
	}
	err = venice_flash_rd(reg, &rb, 1);
	if (err != NULL) {
		return err;
	}
	if (rb != val) {
		return "readback_mismatch";
	}
	return NULL;
}

static int
venice_flash_safe_off(void)
{
	const char *e1 = NULL, *e2 = NULL;
	uint8_t rb_mod = 0xffu, rb_en = 0xffu;

	if (!venice_flash.wr_ok || venice_flash.wr_ch == 0) {
		venice_flash.lit = false;
		venice_flash.cur_ma = 0u;
		venice_flash.on_deadline_us = 0u;
		venice_flash_sync_sysctls();
		return ENODEV;
	}
	if (!venice_flash_ppid_valid()) {
		venice_flash.broken = true;
		venice_flash.faults++;
		venice_flash.lit = false;
		venice_flash.cur_ma = 0u;
		venice_flash.on_deadline_us = 0u;
		venice_flash_sync_sysctls();
		return EIO;
	}
	/* Emergency off: write 0 to MODULE_EN then EN_LED_CTRL without waiting on pre-reads. */
	venice_spmi_lock();
	e1 = hakios_spmi_write_arb(&venice_flash.arb, venice_flash.wr_ch, VENICE_FLASH_REG_MODULE_EN, 0x00u);
	e2 = hakios_spmi_write_arb(&venice_flash.arb, venice_flash.wr_ch, VENICE_FLASH_REG_EN_LED_CTRL, 0x00u);
	venice_spmi_unlock();
	(void)venice_flash_rd(VENICE_FLASH_REG_MODULE_EN, &rb_mod, 1);
	(void)venice_flash_rd(VENICE_FLASH_REG_EN_LED_CTRL, &rb_en, 1);
	venice_flash.lit = false;
	venice_flash.cur_ma = 0u;
	venice_flash.on_deadline_us = 0u;
	if (e1 != NULL || e2 != NULL || (rb_mod & 0x80u) != 0u || (rb_en & 0x01u) != 0u) {
		venice_flash.broken = true;
		venice_flash.faults++;
		venice_flash_sync_sysctls();
		return EIO;
	}
	venice_flash_sync_sysctls();
	return 0;
}

static bool
venice_flash_check_faults_and_timeout(void)
{
	uint64_t now;
	uint8_t st2 = 0u, irq = 0u;

	if (!venice_flash.lit) {
		return false;
	}
	now = now_us();
	if (venice_flash.on_deadline_us != 0u && now >= venice_flash.on_deadline_us) {
		venice_flash.auto_offs++;
		say("VENICE-FLASH: auto-off safety timeout (%u ms) reached\n", venice_flash.timeout_ms);
		(void)venice_flash_safe_off();
		return true;
	}
	if (venice_flash_rd(VENICE_FLASH_REG_STATUS2, &st2, 1) != NULL ||
	    venice_flash_rd(VENICE_FLASH_REG_INT_RT_STS, &irq, 1) != NULL ||
	    venice_flash_status_faulted(st2, irq)) {
		venice_flash.faults++;
		venice_flash.broken = true;
		say("VENICE-FLASH: fault detected (st2=0x%02x irq=0x%02x): shutting off\n", st2, irq);
		(void)venice_flash_safe_off();
		return true;
	}
	return false;
}

int
hakios_flash_off(void)
{
	if (!venice_flash.active) {
		return ENODEV;
	}
	return venice_flash_safe_off();
}

int
hakios_flash_set(bool on, uint32_t current_ma)
{
	uint8_t st2 = 0u, irq = 0u, strobe = 0u, timer = 0u, code = 0u;
	uint32_t req_ma, actual_ma = 0u;
	const char *err;

	if (!venice_flash.active || !venice_flash.ready) {
		return ENODEV;
	}
	if (!on) {
		return venice_flash_safe_off();
	}
	if (!venice_flash.armed || venice_flash.broken || leaving) {
		return EPERM;
	}
	req_ma = current_ma != 0u ? current_ma : venice_flash.max_ma;
	if (!venice_flash_encode_itarget(req_ma, venice_flash.max_ma, venice_flash.fine_res, &code, &actual_ma)) {
		return EINVAL;
	}
	if (venice_flash_rd(VENICE_FLASH_REG_STATUS2, &st2, 1) != NULL ||
	    venice_flash_rd(VENICE_FLASH_REG_INT_RT_STS, &irq, 1) != NULL ||
	    venice_flash_status_faulted(st2, irq)) {
		venice_flash.faults++;
		venice_flash.broken = true;
		(void)venice_flash_safe_off();
		return EIO;
	}
	if (venice_flash_rd(VENICE_FLASH_REG_STROBE_CTRL0, &strobe, 1) != NULL ||
	    venice_flash_rd(VENICE_FLASH_REG_SAFETY_TIMER0, &timer, 1) != NULL) {
		venice_flash.faults++;
		venice_flash.broken = true;
		(void)venice_flash_safe_off();
		return EIO;
	}
	err = venice_flash_wr_checked(VENICE_FLASH_REG_STROBE_CTRL0, (uint8_t)(strobe & ~0x74u));
	if (err == NULL) {
		err = venice_flash_wr_checked(VENICE_FLASH_REG_SAFETY_TIMER0, (uint8_t)(timer & ~0x80u));
	}
	if (err == NULL) {
		err = venice_flash_wr_checked(VENICE_FLASH_REG_ITARGET0, code);
	}
	if (err == NULL) {
		err = venice_flash_wr_checked(VENICE_FLASH_REG_MODULE_EN, 0x80u);
	}
	if (err == NULL) {
		err = venice_flash_wr_checked(VENICE_FLASH_REG_EN_LED_CTRL, 0x01u);
	}
	if (err != NULL) {
		venice_flash.faults++;
		venice_flash.broken = true;
		say("VENICE-FLASH: enable failed (%s): shutting off\n", err);
		(void)venice_flash_safe_off();
		return EIO;
	}
	venice_flash.lit = true;
	venice_flash.cur_ma = actual_ma;
	venice_flash.on_count++;
	venice_flash.on_deadline_us = now_us() + (uint64_t)venice_flash.timeout_ms * 1000ull;
	venice_flash_sync_sysctls();
	say("VENICE-FLASH: ON actual=%u mA (req=%u cap=%u code=0x%02x timeout=%u ms)\n",
	    actual_ma, req_ma, venice_flash.max_ma, code, venice_flash.timeout_ms);
	return 0;
}

int
hakios_flash_get_status(struct venice_flash_status *out)
{
	if (out == NULL) {
		return EINVAL;
	}
	(void)venice_flash_check_faults_and_timeout();
	bzero(out, sizeof(*out));
	out->ready = venice_flash.ready ? 1u : 0u;
	out->armed = (venice_flash.armed && !venice_flash.broken) ? 1u : 0u;
	out->active = venice_flash.lit ? 1u : 0u;
	out->broken = venice_flash.broken ? 1u : 0u;
	out->mode = (uint8_t)venice_flash.mode;
	out->periph_type = venice_flash.rev[4];
	out->periph_subtype = venice_flash.rev[5];
	out->current_ma = venice_flash.cur_ma;
	out->max_ma = venice_flash.max_ma;
	out->timeout_ms = venice_flash.timeout_ms;
	out->faults = venice_flash.faults;
	out->auto_offs = venice_flash.auto_offs;
	out->on_count = venice_flash.on_count;
	return 0;
}

static int
sysctl_flash_on SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val;
	int err;

	(void)venice_flash_check_faults_and_timeout();
	val = venice_flash.lit ? 1 : 0;
	err = sysctl_handle_int(oidp, &val, 0, req);
	if (err != 0 || req->newptr == USER_ADDR_NULL) {
		return err;
	}
	if (val == 0) {
		return hakios_flash_off();
	}
	return hakios_flash_set(true, venice_flash.cur_ma != 0u ? venice_flash.cur_ma : venice_flash.max_ma);
}

static int
sysctl_flash_current_ma SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val;
	int err;

	(void)venice_flash_check_faults_and_timeout();
	val = (int)venice_flash.cur_ma;
	err = sysctl_handle_int(oidp, &val, 0, req);
	if (err != 0 || req->newptr == USER_ADDR_NULL) {
		return err;
	}
	if (val < 0) {
		return EINVAL;
	}
	if (val == 0) {
		return hakios_flash_off();
	}
	if (!venice_flash.armed || venice_flash.broken) {
		return EPERM;
	}
	return hakios_flash_set(true, (uint32_t)val);
}

static int
sysctl_flash_timeout_ms SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val = (int)venice_flash.timeout_ms;
	int err = sysctl_handle_int(oidp, &val, 0, req);

	if (err != 0 || req->newptr == USER_ADDR_NULL) {
		return err;
	}
	if (val < (int)VENICE_FLASH_MIN_TIMEOUT_MS || val > (int)VENICE_FLASH_MAX_TIMEOUT_MS) {
		return EINVAL;
	}
	venice_flash.timeout_ms = (uint32_t)val;
	if (venice_flash.lit) {
		venice_flash.on_deadline_us = now_us() + (uint64_t)venice_flash.timeout_ms * 1000ull;
	}
	venice_flash_sync_sysctls();
	return 0;
}

SYSCTL_NODE(_hw, OID_AUTO, flash, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "SM8950 PMH0101 Control Center flashlight");
SYSCTL_INT(_hw_flash, OID_AUTO, ready, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(int32_t *, &g_flash_sysctl_ready), 0, "1 when pmh0101-flash-led is probed and ready");
SYSCTL_INT(_hw_flash, OID_AUTO, armed, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(int32_t *, &g_flash_sysctl_armed), 0, "1 when flashlight writes are armed (flash=2 or flash_arm=1)");
SYSCTL_INT(_hw_flash, OID_AUTO, active, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(int32_t *, &g_flash_sysctl_active), 0, "1 while flashlight LED is lit");
SYSCTL_UINT(_hw_flash, OID_AUTO, mode, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_flash_sysctl_mode), 0, "flash mode (0=off, 1=ro, 2=armed)");
SYSCTL_UINT(_hw_flash, OID_AUTO, max_ma, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_flash_sysctl_max_ma), 0, "hard current cap in mA (<=250)");
SYSCTL_UINT(_hw_flash, OID_AUTO, faults, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_flash_sysctl_faults), 0, "flashlight fault/mismatch count");
SYSCTL_UINT(_hw_flash, OID_AUTO, auto_offs, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DEVOLATILE(uint32_t *, &g_flash_sysctl_auto_offs), 0, "auto-off safety timeout count");
SYSCTL_PROC(_hw_flash, OID_AUTO, on, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_flash_on, "I", "write 1 to enable flashlight (armed only), 0 to turn off");
SYSCTL_PROC(_hw_flash, OID_AUTO, current_ma, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_flash_current_ma, "I", "target torch current in mA (0=off, clamped to max_ma)");
SYSCTL_PROC(_hw_flash, OID_AUTO, timeout_ms, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_flash_timeout_ms, "I", "auto-off safety timeout in ms (1000..120000)");

static void
venice_flash_thread(__unused void *parameter, __unused wait_result_t result)
{
	while (!leaving && venice_flash.active && !venice_flash.broken) {
		(void)venice_flash_check_faults_and_timeout();
		assert_wait_timeout((event_t)(uintptr_t)&venice_flash.lit, THREAD_UNINT, 50, NSEC_PER_MSEC);
		if (!leaving) {
			thread_block(THREAD_CONTINUE_NULL);
		} else {
			clear_wait(current_thread(), THREAD_AWAKENED);
		}
	}
	venice_flash.thread_exited = true;
	thread_terminate(current_thread());
}

static void
venice_flash_init(const struct hakios_board *board)
{
	uint32_t fmode = 0u, farm = 0u, fmax = VENICE_FLASH_DEFAULT_MAX_MA, ftout = VENICE_FLASH_DEFAULT_TIMEOUT_MS;
	uint32_t bus0_n = 0u, bus1_n = 0u, spmi_chnls;
	int found = -1;
	bool mine = false;
	uint8_t st1 = 0u, st2 = 0u, irq = 0u, ires = 0u;
	struct hakios_spmi *arb;
	const char *err;
	thread_t thread;

	bzero(&venice_flash, sizeof(venice_flash));
	venice_flash.apid = -1;
	/* Strictly default OFF (must pass flash=1 or flash=2 explicitly). */
	if (!PE_parse_boot_argn("flash", &fmode, sizeof(fmode)) || fmode == 0u) {
		venice_flash_sync_sysctls();
		return;
	}
	if (!is_sm8950(board)) {
		venice_flash_sync_sysctls();
		return;
	}
	if (fmode > 2u) {
		fmode = 2u;
	}
	(void)PE_parse_boot_argn("flash_arm", &farm, sizeof(farm));
	(void)PE_parse_boot_argn("flash_max_ma", &fmax, sizeof(fmax));
	(void)PE_parse_boot_argn("flash_timeout_ms", &ftout, sizeof(ftout));
	venice_flash.mode = fmode;
	venice_flash.max_ma = venice_flash_clamp_max_ma(fmax);
	venice_flash.timeout_ms = venice_flash_clamp_timeout_ms(ftout);

	if (board->spmi.core == 0 || board->spmi.channel_map == 0 || board->spmi.observer == 0) {
		say("VENICE-FLASH: incomplete SPMI arbiter addresses\n");
		venice_flash_sync_sysctls();
		return;
	}
	arb = &venice_flash.arb;
	arb->system = board->spmi.ee;
	arb->core = ml_io_map(board->spmi.core, ARB_CORE_SIZE);
	if (arb->core == 0) {
		venice_flash_sync_sysctls();
		return;
	}
	arb->version = rd(arb->core + ARB_VERSION);
	bus0_n = rd(arb->core + ARB_FEATURES) & 0x1fffu;
	bus1_n = rd(arb->core + ARB_V8_CHANNELS1) & 0x1fffu;
	if (arb->version < ARB_VERSION_8 || arb->system >= 16u || bus0_n == 0u || bus0_n + bus1_n > ARB_V8_MAX_APIDS) {
		say("VENICE-FLASH: invalid SPMI v8 geometry (ver=0x%08x ee=%u n0=%u n1=%u)\n",
		    arb->version, arb->system, bus0_n, bus1_n);
		venice_flash_sync_sysctls();
		return;
	}
	arb->channels = bus0_n;
	arb->first = 0u;
	arb->map = ml_io_map(board->spmi.channel_map, ARB_V8_TABLE_SIZE);
	arb->cnfg = ml_io_map(VENICE_FLASH_SPMI0_CHNL_OWNER, ARB_V8_TABLE_SIZE);
	arb->observer = ml_io_map(board->spmi.observer, (vm_size_t)(bus0_n + bus1_n) * ARB_V8_OBSERVER_CHANNEL);
	if (arb->map == 0 || arb->cnfg == 0 || arb->observer == 0) {
		venice_flash_sync_sysctls();
		return;
	}
	/* Scan spmi0_bus APIDs [0 .. bus0_n - 1] for pmh0101@1 led-controller@ee00 (PPID 0x1ee). */
	for (uint32_t apid = 0u; apid < bus0_n; apid++) {
		uint32_t entry = rd(arb->map + 4u * apid);
		bool own;

		if (entry == 0u || (entry & 0x1fffu) != VENICE_FLASH_PPID) {
			continue;
		}
		own = (rd(arb->cnfg + 4u * apid) & 7u) == arb->system;
		if (found < 0 || own) {
			found = (int)apid;
			mine = own;
		}
	}
	venice_flash.apid = found;
	venice_flash.wr_ok = mine;
	if (found < 0) {
		say("VENICE-FLASH: pmh0101-flash-led (ppid=0x%03x) not found on spmi0_bus (n0=%u)\n",
		    VENICE_FLASH_PPID, bus0_n);
		venice_flash_sync_sysctls();
		return;
	}
	venice_flash.obs = arb->observer + ((vm_offset_t)arb->system << 18) + ARB_V8_OBSERVER_CHANNEL * (uint32_t)found;
	err = venice_flash_rd(VENICE_FLASH_REG_REV1, venice_flash.rev, 6);
	if (err == NULL) {
		err = venice_flash_rd(VENICE_FLASH_REG_STATUS1, &st1, 1);
	}
	if (err == NULL) {
		err = venice_flash_rd(VENICE_FLASH_REG_STATUS2, &st2, 1);
	}
	if (err == NULL) {
		err = venice_flash_rd(VENICE_FLASH_REG_INT_RT_STS, &irq, 1);
	}
	if (err == NULL) {
		err = venice_flash_rd(VENICE_FLASH_REG_MODULE_EN, &venice_flash.orig_mod_en, 1);
	}
	if (err == NULL) {
		err = venice_flash_rd(VENICE_FLASH_REG_IRESOLUTION, &ires, 1);
	}
	if (err == NULL) {
		err = venice_flash_rd(VENICE_FLASH_REG_EN_LED_CTRL, &venice_flash.orig_en_led, 1);
	}
	if (err != NULL || venice_flash.rev[4] != VENICE_FLASH_TYPE_FLASH_LED) {
		say("VENICE-FLASH: probe invalid (apid=%d err=%s type=0x%02x sub=0x%02x)\n",
		    found, err != NULL ? err : "none", venice_flash.rev[4], venice_flash.rev[5]);
		venice_flash_sync_sysctls();
		return;
	}
	venice_flash.fine_res = (ires & 0x01u) != 0u;
	venice_flash.active = true;
	venice_flash.ready = true;
	venice_flash.armed = (fmode >= 2u || farm != 0u) && mine;
	if (venice_flash.armed) {
		spmi_chnls = board->spmi.channels != 0u ? board->spmi.channels : VENICE_SPMI_CHNLS_FALLBACK;
		venice_flash.wr_ch = ml_io_map(spmi_chnls + ARB_V8_WRITE_CHANNEL * (uint32_t)found, ARB_V8_WRITE_CHANNEL);
		if (venice_flash.wr_ch == 0) {
			venice_flash.armed = false;
			venice_flash.wr_ok = false;
		}
	}
	say("VENICE-FLASH: mode=%u armed=%u ppid=0x%03x bus=0 apid=%d wr=%u type=0x%02x sub=0x%02x "
	    "st1=0x%02x st2=0x%02x irq=0x%02x ires=%s max_ma=%u timeout_ms=%u\n",
	    venice_flash.mode, venice_flash.armed ? 1u : 0u, VENICE_FLASH_PPID, found,
	    mine ? 1u : 0u, venice_flash.rev[4], venice_flash.rev[5], st1, st2, irq,
	    venice_flash.fine_res ? "5mA" : "12.5mA", venice_flash.max_ma, venice_flash.timeout_ms);
	venice_flash_sync_sysctls();
	if (venice_flash.armed) {
		if (kernel_thread_start(venice_flash_thread, NULL, &thread) == KERN_SUCCESS) {
			venice_flash.thread_running = true;
			thread_deallocate(thread);
		}
	}
}

static void
venice_flash_quiesce(void)
{
	if (!venice_flash.active) {
		return;
	}
	leaving = true;
	if (venice_flash.thread_running) {
		thread_wakeup((event_t)(uintptr_t)&venice_flash.lit);
		if (ml_get_interrupts_enabled()) {
			for (unsigned i = 0; i < 100u && !venice_flash.thread_exited; i++) {
				wait_ms(1);
			}
		}
	}
	if (venice_flash.armed && venice_flash.wr_ok && venice_flash.wr_ch != 0) {
		(void)venice_flash_safe_off();
	}
	venice_flash.active = false;
	venice_flash.ready = false;
	venice_flash.armed = false;
	venice_flash_sync_sysctls();
}

void
hakios_haptic_init(void)
{
	const struct hakios_board *board;
	thread_t thread;

	board = hakios_board();
	/* Opt-in PMH0101 flashlight (default OFF; independent of haptic=0). */
	venice_flash_init(board);

	level = venice_desktop_u32("haptic", 2u);
	if (level == 0) {
		return;
	}
	if (PE_parse_boot_argn("haptic_settle", &settle_frames, sizeof(settle_frames)) && settle_frames == 0) {
		settle_frames = UINT32_MAX;
	}
	if (!hakios_board_has(HAKIOS_HAS_HAPTIC_AW86927)) {
		if (is_sm8950(board)) {
			venice_haptic_init(board);
			return;
		}
		/* every address below is one phone's: not on a board that does not say it is wired the same */
		say("haptic: disabled: this board's board.dts lists no \"haptic-aw86927\"\n");
		level = 0;
		return;
	}
	if (hakios_board()->pins.tlmm == 0) {
		say("haptic: disabled: the SoC file does not say where the pins are (pins { })\n");
		level = 0;
		return;
	}
	if (hakios_board()->haptic.sda == hakios_board()->haptic.scl) {
		say("haptic: disabled: the board file does not say which pins the chip is on (haptic { })\n");
		level = 0;
		return;
	}
	i2c_bus.sda = PIN_SDA;
	i2c_bus.scl = PIN_SCL;
	if (level > 5) {
		level = 5;
	}
	if (PE_parse_boot_argn("haptic_tap_gain", &tap_gain, sizeof(tap_gain)) && tap_gain > android_regs[AW_PLAYCFG2]) {
		say("haptic: haptic_tap_gain=%#x is above Android's gain: 0x%02x\n", tap_gain, android_regs[AW_PLAYCFG2]);
		tap_gain = android_regs[AW_PLAYCFG2];
	}
	if (kernel_thread_start(haptic_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/* At the run's end and on a panic's way out: the chip back into reset or disabled, if started. */
void
hakios_haptic_quiesce(void)
{
	venice_flash_quiesce();
	if (level == 0) {
		return;
	}
	if (venice_hap.active) {
		venice_haptic_quiesce();
		return;
	}
	if (released && tlmm != 0) {
		leaving = true;
		reset_pin(false);
		if (level == 5) {
			say("haptic: at the run's end: %u taps and %u vibrations played (%u cut at %u ms), from %llu frames Darwin "
			    "wrote; the chip is held in reset\n", taps, loops, capped, HAPTIC_MAX_MS, written_frames);
		}
	}
}

#ifdef HAKIOS_MMIO_TEST
void
hakios_haptic_test_reset(void)
{
	tlmm = 0;
	level = 0;
	broken = false;
	released = false;
	leaving = false;
	tap_gain = 0;
	tap_waveform = 1;
	heard_us = 0;
	quiet_us = 0;
	onset_us = 0;
	heard_peak = 0;
	onset_frames = 0;
	settle_frames = SETTLE_FRAMES;
	staged = false;
	staged_gain = 0;
	written_frames = 0;
	nonzero_frames = 0;
	peak_max_seen = 0;
	taps = 0;
	loops = 0;
	capped = 0;
	bzero(&venice_hap, sizeof(venice_hap));
	g_hap_sysctl_ready = 0;
	g_hap_sysctl_armed = 0;
	g_hap_sysctl_mode = 0;
	g_hap_sysctl_vmax_mv = 0;
	g_hap_sysctl_trig_ok = 0;
	g_hap_sysctl_trig_dry = 0;
	g_hap_sysctl_trig_thr = 0;
	if (venice_flash.thread_running) {
		leaving = true;
		thread_wakeup((event_t)(uintptr_t)&venice_flash.lit);
		for (unsigned i = 0; i < 200u && !venice_flash.thread_exited; i++) {
			wait_ms(1);
		}
		leaving = false;
	}
	bzero(&venice_flash, sizeof(venice_flash));
	venice_flash.apid = -1;
	g_flash_sysctl_ready = 0;
	g_flash_sysctl_armed = 0;
	g_flash_sysctl_active = 0;
	g_flash_sysctl_mode = 0;
	g_flash_sysctl_max_ma = 0;
	g_flash_sysctl_timeout_ms = 0;
	g_flash_sysctl_faults = 0;
	g_flash_sysctl_auto_offs = 0;
}

uint32_t
hakios_haptic_test_vmax_for_peak(uint32_t peak)
{
	return venice_vmax_for_peak(peak);
}

uint8_t
hakios_haptic_test_soft_two(uint8_t raw, uint32_t index, uint8_t attack)
{
	return venice_soft_two_cycle(raw, index, attack);
}

uint8_t
hakios_haptic_test_two_cycle(uint32_t peak, uint32_t index)
{
	return venice_half_sine_amp(venice_fifo_amp_for_peak(peak), index, 2u);
}

uint8_t
hakios_haptic_test_fifo_amp_for_peak(uint32_t peak)
{
	return venice_fifo_amp_for_peak(peak);
}

uint32_t
hakios_haptic_test_stream_win_frames(void)
{
	return venice_stream_win_frames_get();
}

uint32_t
hakios_haptic_test_tlra_us(void)
{
	return venice_hap.tlra_us;
}
#endif
