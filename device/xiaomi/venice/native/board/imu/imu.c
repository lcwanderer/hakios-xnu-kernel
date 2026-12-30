/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The motion sensor: an ST LSM6DSO (or LSM6DSOX) accelerometer and gyroscope on I2C, read here for the
 * phone's orientation -- which way up it is held, what Darwin's auto-rotate reads. Which pins the chip is
 * on, its address, the range it measures and how it is turned on the board are the board's (imu { },
 * board/board.h); the chip's registers are board/lsm6dso_core.h's, the turn onto Darwin's axes and the
 * units board/sensor_axes_core.h's, the orientation board/orientation_core.h's, and the three together
 * board/sensors_core.h's. This file is the bus, the levels and the thread.
 *
 * Or a Bosch BMI160, where the board lists "imu-bmi160" instead: the same pins, levels, boot-args, units, mounting
 * and hw.sensors.*, the chip's own registers and commands (board/bmi160_core.h; "A BMI160" below says what differs).
 * Which chip is the board's word (its feature), never a guess from what answers: the one's identity register is in
 * the middle of the other's output. What is said of the LSM6DSO from here on is said of the chip of the board, by
 * the names its row of chips[] has for them.
 *
 *   I2C        done by hand (board/i2c_gpio.h) on the board's two pins, taken for each transaction and given
 *              back as they were found
 *   interrupt  the chip's INT1, only looked at: the output is polled
 *
 * On most Snapdragon phones the chip is the sensor DSP's, on a bus the application processor does not
 * drive; a board lists "imu-lsm6dso" (or "imu-bmi160") only where it is on the SoC's own pins.
 *
 * Nothing here is done unless a boot-arg asks for it:
 *
 *   sensors=1  a look, reading only: the pins, and the chip's identity (WHO_AM_I, against the LSM6DSO's
 *              0x6c). Nothing is written to the chip.
 *   sensors=2  ... and, the identity being the LSM6DSO's, the chip reset (CTRL3_C), its output kept whole
 *              while it is read and the register address counting up across a read (BDU, IF_INC), and
 *              the accelerometer switched on at 104 Hz and the board's range (CTRL1_XL; the gyroscope
 *              too only for Darwin's motion stack, below), each write read back. Then its output read about
 *              every 100 ms, turned onto Darwin's axes and into milli-g, each change of orientation said, and the latest in
 *              hw.sensors.orientation (a UIDeviceOrientation: 1 portrait ... 6 face down, 0 not known yet, or
 *              not any more once the chip stops answering) and hw.sensors.accel (milli-g, "x y z" on Darwin's
 *              axes). While it is followed, hw.sensors.hid says 1: backboardd's library then gives the
 *              orientation to Darwin's HID event system, as an iPhone's always-on processor does
 *              (userland/userland/src/hid_orientation.h; after the idea of the OnePlus Nord 2 port's piece 0761).
 *
 *   orientation_hid=0  the orientation is followed and said all the same, but Darwin is not given it:
 *              hw.sensors.hid stays 0, backboardd's library makes no orientation service, and only the log
 *              hears of a turn, as before there was such a service. Nor its motion stack the samples (below).
 *
 *   motion_hid=0  the samples themselves are not given to Darwin's motion stack: hw.sensors.motion stays 0 and
 *              backboardd's library makes no accelerometer service; the orientation is given as ever. Nor the
 *              gyroscope's rates (below): it stays powered down.
 *
 *   gyro_hid=0  the accelerometer's samples are given as ever, but the gyroscope is not switched on: it stays powered
 *              down (CTRL2_G as the reset leaves it, 0), hw.sensors.gyro stays 0, no sample carries rates and
 *              backboardd's library makes no gyroscope service.
 *
 * The samples for Darwin's motion stack (CoreMotion, through locationd): while hw.sensors.hid says 1, and unless
 * the boot-arg above keeps them, hw.sensors.motion says 1 too, and backboardd's library gives each sample of
 * hw.sensors.sample (its number, the time it was read and the three milli-g, read together) to the HID event system
 * as an accelerometer event (userland/userland/src/hid_motion.h; after the idea of the OnePlus Nord 2 port's piece
 * 0760). As often as this file reads the chip and no more: about 10 times a second (POLL_MS), where an iPhone's
 * motion stack is used to fifty or a hundred. Each read is some 135 bits on a bus driven by hand at 100 kHz, about
 * 1.4 ms of a core spun (i2c_gpio.h): 1.4 % of a core at 10 a second, 7 % at 50, 14 % at 100, for as long as the
 * phone is up -- too dear while nothing on the phone has been seen to need more. A program that asks CoreMotion for
 * more gets those 10 a second, dated when they were read.
 *
 * The gyroscope's rates go with them (after the idea of the OnePlus Nord 2 port's piece 0760 too, which gave iOS its
 * hub's gyroscope as well): only while the samples are for the motion stack (hw.sensors.motion 1), and unless the
 * boot-arg gyro_hid above keeps it off, the gyroscope is switched on with the accelerometer (CTRL2_G: 104 Hz, the same
 * rate, at +-2000 dps, where the datasheet's sensitivity is 70 mdps a count: GYRO_FS), read in the same burst -- the
 * twelve output bytes from OUTX_L_G (0x22) to OUTZ_H_A (0x2d) follow each other and IF_INC counts the address up,
 * gyroscope first -- turned
 * onto Darwin's axes as the accelerometer is (the same chip axes; the board's accelerometer mounting with its signs
 * turned back, sensor_axes_core.h: sensor_gyro_mount()) and into milli-rad/s, and put out with the accelerometer's
 * sample under the same lock: hw.sensors.sample says "NUMBER TIME X Y Z GX GY GZ" for a read that has the
 * gyroscope's rates, "NUMBER TIME X Y Z" as before for one that has not (a reader of the five reads what it read).
 * backboardd's library sends them from a gyroscope service of their own (userland/userland/src/hid_gyro.h).
 *
 * What it costs: the bus time is no more than before -- this file has always read the twelve bytes in one go, the
 * gyroscope's six with the accelerometer's (a read of the accelerometer's six alone, from OUTX_L_A, would be some 81
 * bits, 0.8 ms, against the 135 bits, 1.4 ms, of the twelve: about 0.55 ms a read, 0.55 % of a core at 10 a second, is what
 * the gyroscope's half of the burst costs, and it was already being paid for six bytes of zeros) -- and one more
 * register written and read back at the start and at the run's end. What it does cost is current: the gyroscope is
 * the chip's dearer half to keep running (the datasheet puts the two together at about 0.55 mA at full performance),
 * hence powered down whenever nothing of Darwin's is to have its rates. And at 10 reads a second each rate is the
 * one the chip had at that moment, not an average over the tenth of a second: a rotation is caught as it is when
 * read, which is coarse for whatever integrates the rates into an attitude.
 *
 * Never a made-up rate: the gyroscope's output is not taken for its first GYRO_SETTLE reads after it is switched on,
 * then not until two of its reads have been seen to differ (a gyroscope at rest still wobbles by a count or so; one
 * that is powered down, or does not answer, reads the same zeros each time), and once it reads the very same rates on
 * all three axes for GYRO_STUCK reads in a row it is held stuck: hw.sensors.gyro goes back to 0, the samples carry no
 * rates any more, and the gyroscope is powered down for the rest of the run.
 *
 * Limits, whatever asks: another chip's identity, a byte nobody acknowledges, a write that does not read
 * back or a bus that is not at rest, and nothing more is done for the rest of the run, with a line that
 * says why. At the run's end (and on a panic's way out) the reading stops and the accelerometer is
 * powered down (CTRL1_XL 0), if it was switched on, a bus the chip holds down (cut off in a byte it was
 * sending) is clocked free, at a look too, and the pins are as they were found. The gyroscope, if it was switched
 * on, is powered down too (CTRL2_G 0), before the accelerometer. Nothing is written anywhere but to the chip's three
 * control registers and the bus's two pins.
 *
 * A BMI160 (board/bmi160_core.h; its numbers are its datasheet's as remembered, and none of this has met a chip):
 * its identity is CHIP_ID (0x00), 0xd1. At the second level it is reset by a command (CMD, 0x7e <- 0xb6) and waited for
 * until it answers its identity again with both halves suspended; the accelerometer is switched on by a command
 * (0x11), then given 100 Hz (ACC_CONF 0x28) and the board's range (ACC_RANGE), and the gyroscope, only when its
 * rates are for Darwin's motion stack exactly as above, by its command (0x15), then 100 Hz (GYR_CONF 0x28) and
 * +-2000 dps (GYR_RANGE 0, 16.4 counts a dps). A register written is read back as above; a command cannot be (CMD
 * does not keep it), so PMU_STATUS (0x03) is read until it says the half is in the mode asked for, which takes the
 * accelerometer a few milliseconds and the gyroscope some 55 to 80 -- and the next command waits for that, since
 * the chip drops one that comes while it carries out another. A millisecond is let pass after every write: the chip
 * wants 450 microseconds between writes while nothing in it measures. Its twelve output bytes are read in one go
 * from 0x0c, gyroscope first, as the LSM6DSO's are. It is powered down by the two suspend commands (0x14 the
 * gyroscope first, then 0x10), each held to PMU_STATUS and said again if the chip dropped it. Nothing is written
 * anywhere but to CMD and those four registers.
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
#include <sys/board/qrtr.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <vm/memory_types.h>

extern void hakios_imu_init(void);
extern void hakios_imu_quiesce(void);
extern const struct hakios_qrtr_ops *hakios_adsp_qrtr(void);

/* Native IOHIDDevice / IOHIDEventService producer API (MiniIOHIDResource.cpo, row 1167, iohid-v3).
 * Runtime-gated by native_iohid=1 inside MiniIOHIDResource.cpo and opt-out boot-arg iohid_push=0. */
extern int hakios_iohid_is_enabled(void);
extern int hakios_iohid_push_accel(int32_t mg_x, int32_t mg_y, int32_t mg_z, uint64_t time);
extern int hakios_iohid_push_gyro(int32_t mrad_x, int32_t mrad_y, int32_t mrad_z, uint64_t time);
extern int hakios_iohid_push_als(uint32_t lux, uint32_t cct_kelvin, uint64_t time);
extern int hakios_iohid_push_mag(int32_t nut_x, int32_t nut_y, int32_t nut_z, int32_t accuracy, uint64_t time);
extern int hakios_iohid_push_baro(int32_t mhpa, int32_t temp_mc, uint64_t time);
extern int hakios_iohid_push_orientation(uint32_t orientation, uint64_t time);
extern int hakios_iohid_push_proximity(uint32_t near, int32_t dist_mm, uint64_t time);

/* Screen-off / instant-wake FSM hook (power_sleep_v4/v5 IOPMrootDomain.cpo, row 1114).
 * Event 2 = VSM_EVT_RAISE_TO_WAKE (venice_screen_sm.h); gated on venice_screen_sm=1. */
extern int venice_screen_sm_event(uint32_t evt);
#define VENICE_IMU_VSM_EVT_RAISE_TO_WAKE 2u

#include "hakios_pm_ops.h"

/* Weak fallback so imu.o links standalone against baselines without power_sleep_v5. */
__attribute__((weak)) int
hakios_pm_register_imu_ops(const struct hakios_pm_imu_ops *ops __unused)
{
	return HAKIOS_PM_ERR_ENODEV;
}

int hakios_imu_set_screen_off(uint32_t screen_off, uint32_t keep_raise_to_wake);
void hakios_imu_get_pm_stats(uint32_t *screen_off_out, uint32_t *throttled_cnt_out,
    uint32_t *wake_cnt_out, uint32_t *pickup_kept_out);

#include "kernel.h"
#include "board.h"
#include "log.h"
#include "lsm6dso_core.h"
#include "bmi160_core.h"
#include "sensors_core.h"
#include "venice_imu_core.h"
#include "venice_imu_ssc_proto.h"
#include "venice_als_state.h"

extern bool hakios_venice_als_receive(uint32_t millilux);
extern bool hakios_venice_als_read(uint32_t *mlux);

static vm_offset_t tlmm;
static uint32_t level;
static bool switched_on;                /* the accelerometer was (or may have been) switched on: the run's end switches it off */
static bool gyro_switched_on;           /* ... and the gyroscope */
static bool leaving;                    /* the run's end has the chip (hakios_imu_quiesce()) */
static bool busy;                       /* the thread is using the bus: the run's end waits for it */
static bool on_bus;                     /* ... from just before it takes the pins until it gives them back */

/* every line to the loader's log as well (and to the console when that may be written) */
HAKIOS_DEFINE_SAY(!__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) && ml_get_interrupts_enabled())

#include "mmio.h"
#include "time.h"

#define wait_ms(ms)             hakios_wait_ms((ms), __atomic_load_n(&leaving, __ATOMIC_SEQ_CST))   /* (spun on the way out) */

#define POLL_MS                 100     /* how often the output is read: at most 10 samples a second (this file's head) */
#define ODR_104_HZ              4       /* CTRL1_XL's output data rate code for 104 Hz (lsm6dso_core.h: lsm6dso_ctrl1_xl()); CTRL2_G's too */
#define GYRO_FS                 LSM6DSO_FS_G_2000DPS    /* the gyroscope's range: +-2000 dps, 70 mdps a count (lsm6dso_core.h) */
#define BMI160_GYRO_RANGE       BMI160_GYR_RANGE_2000DPS        /* a BMI160's: the same +-2000 dps, 16.4 counts a dps (bmi160_core.h) */
#define OUTPUT_BYTES            12      /* a read of the output, either chip's: the gyroscope's six bytes, then the accelerometer's */
#define GYRO_SETTLE             3       /* reads after the gyroscope is switched on whose rates are not taken (this file's head) */
#define GYRO_STUCK              100     /* reads in a row (10 s) of the very same rates that say the gyroscope is stuck */

/* ---- pins ------------------------------------------------------------------------------------------ */

#define TLMM_PHYS               (hakios_board()->pins.tlmm)     /* the SoC file's pins { } */
#define HAKIOS_TLMM             tlmm
#include "tlmm.h"                    /* a pin's two registers */

/* which pins, and where on the bus: the board's imu { } */
#define PIN_SDA                 (hakios_board()->imu.sda)
#define PIN_SCL                 (hakios_board()->imu.scl)
#define PIN_INT                 (hakios_board()->imu.interrupt)
#define ADDRESS                 (hakios_board()->imu.address)

static void
show_pins(void)
{
	const struct {
		unsigned pin;
		const char *what;
	} pins[] = { { PIN_SDA, "I2C data" }, { PIN_SCL, "I2C clock" }, { PIN_INT, "interrupt" } };

	for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
		uint32_t cfg = rd(GPIO_CFG(pins[i].pin)), io = rd(GPIO_IO(pins[i].pin));

		say("imu: gpio%u (%s): function %u, pull %u, %u mA, %s, reads %u\n", pins[i].pin, pins[i].what, (cfg >> 2) & 15,
		    cfg & 3, (((cfg >> 6) & 7) + 1) * 2, (cfg & CFG_OUTPUT) ? (io & 2 ? "drives high" : "drives low") : "input", io & 1);
	}
}

/* ---- I2C by hand (as in board/haptic.c) ---------------------------------------------------------- */

#include "i2c_gpio.h"                /* the two lines, a bit, a byte, the bus taken and given back */

static struct i2c_gpio i2c_bus;          /* (its two pins: the board's, at the start) */
static const char not_at_rest[] = "the I2C bus is not at rest", not_acknowledged[] = "a byte was not acknowledged";
static const char *failed;              /* why the last transfer did not go through: one of the two */

/*
 * The two pins as the run's first transaction found them, which is what every transaction and the run's end give
 * back. Not what each take finds: a take after one that was cut off half way (its core stopped at the run's end)
 * would find the pins as plain GPIOs and hand them back so.
 */
static uint32_t pins_found_cfg[2], pins_found_io[2];
static bool pins_found;

static void
pins_record(void)
{
	if (__atomic_load_n(&pins_found, __ATOMIC_SEQ_CST)) {
		return;
	}
	pins_found_cfg[0] = rd(GPIO_CFG(i2c_bus.sda));
	pins_found_cfg[1] = rd(GPIO_CFG(i2c_bus.scl));
	pins_found_io[0] = rd(GPIO_IO(i2c_bus.sda));
	pins_found_io[1] = rd(GPIO_IO(i2c_bus.scl));
	__atomic_store_n(&pins_found, true, __ATOMIC_SEQ_CST);
}

static void
bus_give_back(void)
{
	for (unsigned i = 0; i < 2; i++) {
		i2c_bus.found_cfg[i] = pins_found_cfg[i];
		i2c_bus.found_io[i] = pins_found_io[i];
	}
	i2c_gpio_give_back(&i2c_bus);
	__atomic_store_n(&on_bus, false, __ATOMIC_SEQ_CST);
}

static bool
bus_take(void)
{
	pins_record();
	/* (on the bus before the pins are touched: a thread stopped inside the take leaves them to the run's end to give back) */
	__atomic_store_n(&on_bus, true, __ATOMIC_SEQ_CST);
	if (i2c_gpio_take(&i2c_bus)) {
		return true;
	}
	bus_give_back();
	say("imu: the I2C bus is not at rest (gpio%u reads %u, gpio%u reads %u): not touched\n", PIN_SDA,
	    i2c_gpio_level(PIN_SDA), PIN_SCL, i2c_gpio_level(PIN_SCL));
	failed = not_at_rest;
	return false;
}

/* `count' registers from `reg' on (the chip counts the address up: IF_INC, on from its reset) */
static bool
regs_read(uint8_t reg, uint8_t *values, unsigned count)
{
	bool answered;

	if (!bus_take()) {
		return false;
	}
	i2c_gpio_start(&i2c_bus);
	answered = i2c_gpio_write(&i2c_bus, (uint8_t)(ADDRESS << 1)) && i2c_gpio_write(&i2c_bus, reg);
	if (answered) {
		i2c_gpio_start(&i2c_bus);
		answered = i2c_gpio_write(&i2c_bus, (uint8_t)(ADDRESS << 1 | 1));
	}
	for (unsigned i = 0; answered && i < count; i++) {
		values[i] = i2c_gpio_read(&i2c_bus, i + 1 < count);
	}
	i2c_gpio_stop(&i2c_bus);
	bus_give_back();
	if (!answered) {
		failed = not_acknowledged;
	}
	return answered;
}

static bool
reg_write(uint8_t reg, uint8_t value)
{
	bool answered;

	if (!bus_take()) {
		return false;
	}
	i2c_gpio_start(&i2c_bus);
	answered = i2c_gpio_write(&i2c_bus, (uint8_t)(ADDRESS << 1)) && i2c_gpio_write(&i2c_bus, reg) &&
	    i2c_gpio_write(&i2c_bus, value);
	i2c_gpio_stop(&i2c_bus);
	bus_give_back();
	if (!answered) {
		failed = not_acknowledged;
	}
	return answered;
}

/* ---- the chip -------------------------------------------------------------------------------------- */

static void
give_up(const char *why)
{
	say("imu: %s: NOTHING MORE IS DONE with the chip in this run\n", why);
}

/* One register written and, GAP_MS after (a chip that wants time after a write: 0 for one that does not), read back. */
static bool
put_after(uint8_t reg, uint8_t value, unsigned gap_ms)
{
	uint8_t after = 0;

	if (!reg_write(reg, value)) {
		say("imu: 0x%02x <- 0x%02x NOT WRITTEN\n", reg, value);
		give_up(failed);
		return false;
	}
	if (gap_ms != 0) {
		wait_ms(gap_ms);
	}
	if (!regs_read(reg, &after, 1)) {
		give_up(failed);
		return false;
	}
	say("imu: 0x%02x <- 0x%02x, reads 0x%02x%s\n", reg, value, after, after == value ? "" : ": NOT AS WRITTEN");
	if (after != value) {
		give_up("a register did not read back as written");
		return false;
	}
	return true;
}

/* One register written and read back. */
static bool
put(uint8_t reg, uint8_t value)
{
	return put_after(reg, value, 0);
}

/*
 * What this file knows of a chip: one row each of chips[], below the two chips' own parts. The board's feature says
 * which row (hakios_imu_init()); everything after that is the row's.
 */
struct imu_counts {
	int16_t gyro[3], accel[3];      /* one read of the output: x, y, z of each half, in the chip's axes and counts */
};

struct imu_chip {
	const char *feature;            /* what a board lists for it */
	uint32_t has;                   /* ... as board.h has it (HAKIOS_HAS_*) */
	const char *a, *of;             /* "an LSM6DSO", "THE LSM6DSO'S": as the identity's line says them */
	const char *identity;           /* its identity register's name ... */
	uint8_t identity_reg, identity_is;      /* ... its number, and what the chip answers there */
	uint8_t output_reg;             /* the first of its OUTPUT_BYTES output bytes: gyroscope x, y, z then accelerometer x, y, z, low byte first */
	void (*decode)(const uint8_t out[], struct imu_counts *counts);        /* ... into counts */
	unsigned rate_hz;               /* the rate its halves are switched on at, as it is said */
	const char *gyro_too;           /* ... and how the gyroscope's switching on is said after the accelerometer's */
	int (*range)(unsigned g);       /* the board's range (g) as the chip's register has it; -1: not one of its ranges */
	int32_t (*counts_per_g)(int range);     /* ... and the counts it gives per g at it */
	int gyro_range;                 /* the range configure() gives the gyroscope, as the chip's register has it ... */
	int32_t (*gyro_udps_per_count)(int range);      /* ... and its sensitivity at it, micro-dps a count */
	bool (*configure)(void);        /* reset, the accelerometer on at the board's range, the gyroscope too if gyro_wanted */
	bool (*gyro_off)(void);         /* the gyroscope powered down: also at the run's end, the other cores stopped */
	bool (*accel_off)(void);        /* ... and the accelerometer */
	const char *gyro_off_is, *accel_off_is; /* what was written for that, as it is said: "CTRL2_G 0" */
	const char *off_failed;         /* ... and when it could not be, in the line of a gyroscope held stuck */
};

static const struct imu_chip *chip;     /* the board's (hakios_imu_init()) */

/* Is the chip there, and is it the board's? */
static bool
identified(void)
{
	uint8_t id = 0;

	if (!regs_read(chip->identity_reg, &id, 1)) {
		if (failed == not_acknowledged) {
			say("imu: nobody answers at %#x on the bus of gpio%u/%u\n", ADDRESS, PIN_SDA, PIN_SCL);
		}
		give_up(failed);
		return false;
	}
	if (id == chip->identity_is) {
		say("imu: the chip at %#x answers %s 0x%02x, %s (0x%02x)\n", ADDRESS, chip->identity, id, chip->a, chip->identity_is);
	} else {
		say("imu: the chip at %#x answers %s 0x%02x: NOT %s 0x%02x\n", ADDRESS, chip->identity, id, chip->of, chip->identity_is);
		give_up("another chip");
		return false;
	}
	return true;
}

static uint8_t full_scale;              /* the board's range as the chip's register has it (LSM6DSO_FS_*, BMI160_ACC_RANGE_*) */
static bool gyro_wanted;                /* the gyroscope to be switched on: its rates for Darwin's motion stack (this file's head) */

/* ---- an LSM6DSO (lsm6dso_core.h) ------------------------------------------------------------------- */

/* reset, whole samples read in one go, then the accelerometer on at 104 Hz and the board's range */
static bool
lsm6dso_configure(void)
{
	uint8_t control = LSM6DSO_CTRL3_SW_RESET;

	if (!reg_write(LSM6DSO_REG_CTRL3_C, LSM6DSO_CTRL3_SW_RESET)) {
		say("imu: 0x%02x <- 0x%02x NOT WRITTEN\n", LSM6DSO_REG_CTRL3_C, LSM6DSO_CTRL3_SW_RESET);
		give_up(failed);
		return false;
	}
	/* (the chip clears the bit when its reset is done: read until then, 10 ms at most) */
	for (unsigned waited = 0; control & LSM6DSO_CTRL3_SW_RESET; waited++) {
		wait_ms(1);
		if (!regs_read(LSM6DSO_REG_CTRL3_C, &control, 1)) {
			give_up(failed);
			return false;
		}
		if (waited == 10 && (control & LSM6DSO_CTRL3_SW_RESET)) {
			give_up("the chip's reset does not end");
			return false;
		}
	}
	if (!put(LSM6DSO_REG_CTRL3_C, LSM6DSO_CTRL3_BDU | LSM6DSO_CTRL3_IF_INC)) {
		return false;
	}
	switched_on = true;             /* (from the write on, whether it went through or not: the run's end switches it off) */
	if (!put(LSM6DSO_REG_CTRL1_XL, lsm6dso_ctrl1_xl(ODR_104_HZ, full_scale))) {
		return false;
	}
	if (!gyro_wanted) {
		return true;            /* (the gyroscope stays as the reset left it: powered down) */
	}
	gyro_switched_on = true;
	return put(LSM6DSO_REG_CTRL2_G, lsm6dso_ctrl2_g(ODR_104_HZ, GYRO_FS));
}

static bool
lsm6dso_gyro_off(void)
{
	return reg_write(LSM6DSO_REG_CTRL2_G, 0);
}

static bool
lsm6dso_accel_off(void)
{
	return reg_write(LSM6DSO_REG_CTRL1_XL, 0);
}

static void
lsm6dso_counts(const uint8_t out[], struct imu_counts *counts)
{
	struct lsm6dso_sample its = lsm6dso_decode(out);

	for (unsigned i = 0; i < 3; i++) {
		counts->gyro[i] = its.gyro[i];
		counts->accel[i] = its.accel[i];
	}
}

static int
lsm6dso_range(unsigned g)
{
	return g == 2 ? LSM6DSO_FS_2G : g == 4 ? LSM6DSO_FS_4G : g == 8 ? LSM6DSO_FS_8G : g == 16 ? LSM6DSO_FS_16G : -1;
}

/* ---- a BMI160 (bmi160_core.h; this file's head: "A BMI160") --------------------------------------- */

/* the mode PMU_STATUS says a half is in */
static unsigned
bmi160_pmu(uint8_t status, bool gyroscope)
{
	return gyroscope ? bmi160_gyr_pmu(status) : bmi160_acc_pmu(status);
}

/*
 * A command that puts a half (the gyroscope, or the accelerometer) into a mode, and PMU_STATUS read every
 * millisecond until it says the half is there, WITHIN_MS at most; what it read last in STATUS. False when the chip
 * did not take the command or did not carry it out in that time -- `failed' says which, for the caller to say --
 * and at once, not at the run's end (AT_END), when the run's end wants the bus: that has the chip powered down.
 */
static const char not_carried_out[] = "a command was not carried out", run_ends[] = "the run ends";
/*
 * The command that switches a half on, from before it is written until PMU_STATUS has said it carried out (or its
 * time is up); 0 otherwise. What the run's end finds here was cut off -- the thread let go of the bus for it, or
 * its core was stopped -- and may still be being carried out: bmi160_off() lets it finish before it says its own.
 */
static uint8_t bmi160_in_hand;

static bool
bmi160_mode(uint8_t command, bool gyroscope, unsigned mode, unsigned within_ms, bool at_end, uint8_t *status)
{
	*status = 0;
	if (!reg_write(BMI160_REG_CMD, command)) {
		return false;
	}
	for (unsigned waited = 0; waited < within_ms; waited++) {
		if (!at_end && __atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
			failed = run_ends;
			return false;
		}
		wait_ms(BMI160_WRITE_GAP_MS);   /* (also the gap the chip wants after a write: bmi160_core.h) */
		if (!regs_read(BMI160_REG_PMU_STATUS, status, 1)) {
			return false;
		}
		if (bmi160_pmu(*status, gyroscope) == mode) {
			return true;
		}
	}
	failed = not_carried_out;
	return false;
}

/* A half switched on: its command, said with what PMU_STATUS says of it; nothing more with the chip if it is not carried out. */
static bool
bmi160_on(uint8_t command, bool gyroscope, unsigned within_ms)
{
	uint8_t status;

	__atomic_store_n(&bmi160_in_hand, command, __ATOMIC_SEQ_CST);
	if (!bmi160_mode(command, gyroscope, BMI160_PMU_NORMAL, within_ms, false, &status)) {
		if (failed == not_carried_out) {
			__atomic_store_n(&bmi160_in_hand, 0, __ATOMIC_SEQ_CST);        /* (its time is up) */
			say("imu: 0x%02x <- 0x%02x, PMU_STATUS reads 0x%02x: NOT CARRIED OUT in %u ms\n", BMI160_REG_CMD, command, status,
			    within_ms);
		} else if (failed == not_acknowledged) {
			say("imu: 0x%02x <- 0x%02x: a byte was not acknowledged\n", BMI160_REG_CMD, command);
		}
		give_up(failed);
		return false;
	}
	__atomic_store_n(&bmi160_in_hand, 0, __ATOMIC_SEQ_CST);
	say("imu: 0x%02x <- 0x%02x, PMU_STATUS reads 0x%02x: the %s measures\n", BMI160_REG_CMD, command, status,
	    gyroscope ? "gyroscope" : "accelerometer");
	return true;
}

/*
 * A half powered down: its suspend command, held to PMU_STATUS. A command that comes while the chip carries out
 * another is dropped, and PMU_STATUS may say the old mode -- suspended -- of a half that is still starting: so a
 * start that was cut off (bmi160_in_hand: the run ended while the gyroscope was starting) is first let finish,
 * for as long as it can take, and the suspend command is said again when the chip took it and the half is not
 * suspended in BMI160_SUSPEND_MS. Always said once, whatever PMU_STATUS says before. In the thread (a gyroscope
 * held stuck) and at the run's end.
 */
static bool
bmi160_off(uint8_t command, bool gyroscope)
{
	bool at_end = __atomic_load_n(&leaving, __ATOMIC_SEQ_CST);
	uint8_t status, in_hand = __atomic_load_n(&bmi160_in_hand, __ATOMIC_SEQ_CST);

	if (in_hand != 0) {
		bool its = in_hand == BMI160_CMD_GYR_NORMAL;

		for (unsigned waited = 0; waited < (its ? BMI160_GYR_START_MS : BMI160_ACC_START_MS); waited++) {
			wait_ms(1);
			if (!regs_read(BMI160_REG_PMU_STATUS, &status, 1)) {
				return false;
			}
			if (bmi160_pmu(status, its) == BMI160_PMU_NORMAL) {
				break;
			}
		}
		__atomic_store_n(&bmi160_in_hand, 0, __ATOMIC_SEQ_CST);
	}
	/* (the longest another command of that half's can take: its start) */
	for (unsigned said = 0; said * BMI160_SUSPEND_MS < (gyroscope ? BMI160_GYR_START_MS : BMI160_ACC_START_MS) + BMI160_SUSPEND_MS; said++) {
		if (bmi160_mode(command, gyroscope, BMI160_PMU_SUSPEND, BMI160_SUSPEND_MS, at_end, &status)) {
			return true;
		}
		if (failed != not_carried_out) {
			break;          /* (nobody answers, the bus is not at rest: saying it again changes nothing) */
		}
	}
	return false;
}

static bool
bmi160_gyro_off(void)
{
	return bmi160_off(BMI160_CMD_GYR_SUSPEND, true);
}

static bool
bmi160_accel_off(void)
{
	return bmi160_off(BMI160_CMD_ACC_SUSPEND, false);
}

/*
 * The reset: its command, then the chip looked at every millisecond until it answers its identity again with both
 * halves suspended, as a reset leaves them (it has no bit that says the reset is done, and may not acknowledge
 * its address while it is at it), BMI160_RESET_MS at most.
 */
static bool
bmi160_reset(void)
{
	uint8_t id, status;

	if (!reg_write(BMI160_REG_CMD, BMI160_CMD_SOFTRESET)) {
		say("imu: 0x%02x <- 0x%02x NOT WRITTEN\n", BMI160_REG_CMD, BMI160_CMD_SOFTRESET);
		give_up(failed);
		return false;
	}
	for (unsigned waited = 0; waited < BMI160_RESET_MS && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST); waited++) {
		wait_ms(1);
		id = 0;
		status = 0xff;
		failed = NULL;
		if (regs_read(BMI160_REG_CHIP_ID, &id, 1) && id == BMI160_CHIP_ID && regs_read(BMI160_REG_PMU_STATUS, &status, 1) &&
		    bmi160_acc_pmu(status) == BMI160_PMU_SUSPEND && bmi160_gyr_pmu(status) == BMI160_PMU_SUSPEND) {
			say("imu: 0x%02x <- 0x%02x, the chip is back after %u ms: CHIP_ID 0x%02x, PMU_STATUS 0x%02x\n", BMI160_REG_CMD,
			    BMI160_CMD_SOFTRESET, waited + 1, id, status);
			return true;
		}
		if (failed == not_at_rest) {
			give_up(failed);        /* (a byte not acknowledged is the chip still at its reset; this is not) */
			return false;
		}
	}
	give_up("the chip's reset does not end");
	return false;
}

/*
 * reset, then the accelerometer on (its command; once it measures, 100 Hz and the board's range), then the gyroscope
 * if it is wanted (its command; once it measures, 100 Hz and +-2000 dps) -- each half's registers after its command,
 * when the chip is known to take a write
 */
static bool
bmi160_configure(void)
{
	if (!bmi160_reset()) {
		return false;
	}
	switched_on = true;             /* (from the command on, whether it went through or not: the run's end switches it off) */
	if (!bmi160_on(BMI160_CMD_ACC_NORMAL, false, BMI160_ACC_START_MS) ||
	    !put_after(BMI160_REG_ACC_CONF, bmi160_acc_conf(BMI160_ODR_100_HZ), BMI160_WRITE_GAP_MS) ||
	    !put_after(BMI160_REG_ACC_RANGE, full_scale, BMI160_WRITE_GAP_MS)) {
		return false;
	}
	if (!gyro_wanted) {
		return true;            /* (the gyroscope stays as the reset left it: suspended) */
	}
	gyro_switched_on = true;
	return bmi160_on(BMI160_CMD_GYR_NORMAL, true, BMI160_GYR_START_MS) &&
	       put_after(BMI160_REG_GYR_CONF, bmi160_gyr_conf(BMI160_ODR_100_HZ), BMI160_WRITE_GAP_MS) &&
	       put_after(BMI160_REG_GYR_RANGE, BMI160_GYRO_RANGE, BMI160_WRITE_GAP_MS);
}

static void
bmi160_counts(const uint8_t out[], struct imu_counts *counts)
{
	struct bmi160_sample its = bmi160_decode(out);

	for (unsigned i = 0; i < 3; i++) {
		counts->gyro[i] = its.gyro[i];
		counts->accel[i] = its.accel[i];
	}
}

static int
bmi160_range(unsigned g)
{
	return bmi160_acc_range(g) != 0 ? bmi160_acc_range(g) : -1;
}

/* ---- the chips ------------------------------------------------------------------------------------ */

_Static_assert(LSM6DSO_OUTPUT_BYTES == OUTPUT_BYTES && BMI160_OUTPUT_BYTES == OUTPUT_BYTES, "the output read is twelve bytes");

static const struct imu_chip chips[] = {
	{
		.feature = "imu-lsm6dso", .has = HAKIOS_HAS_IMU_LSM6DSO, .a = "an LSM6DSO", .of = "THE LSM6DSO'S",
		.identity = "WHO_AM_I", .identity_reg = LSM6DSO_REG_WHO_AM_I, .identity_is = LSM6DSO_WHO_AM_I,
		.output_reg = LSM6DSO_REG_OUTX_L_G, .decode = lsm6dso_counts, .rate_hz = 104,
		.gyro_too = "; its gyroscope too, for Darwin's motion stack: 104 Hz, +-2000 dps",
		.range = lsm6dso_range, .counts_per_g = lsm6dso_counts_per_g, .gyro_range = GYRO_FS,
		.gyro_udps_per_count = lsm6dso_gyro_udps_per_count,
		.configure = lsm6dso_configure, .gyro_off = lsm6dso_gyro_off, .accel_off = lsm6dso_accel_off,
		.gyro_off_is = "CTRL2_G 0", .accel_off_is = "CTRL1_XL 0", .off_failed = ": NOT WRITTEN",
	},
	{
		.feature = "imu-bmi160", .has = HAKIOS_HAS_IMU_BMI160, .a = "a BMI160", .of = "THE BMI160'S",
		.identity = "CHIP_ID", .identity_reg = BMI160_REG_CHIP_ID, .identity_is = BMI160_CHIP_ID,
		.output_reg = BMI160_REG_DATA_GYR, .decode = bmi160_counts, .rate_hz = 100,
		.gyro_too = "; its gyroscope too, for Darwin's motion stack: 100 Hz, +-2000 dps",
		.range = bmi160_range, .counts_per_g = bmi160_counts_per_g, .gyro_range = BMI160_GYRO_RANGE,
		.gyro_udps_per_count = bmi160_gyro_udps_per_count,
		.configure = bmi160_configure, .gyro_off = bmi160_gyro_off, .accel_off = bmi160_accel_off,
		.gyro_off_is = "CMD 0x14, PMU_STATUS: suspended", .accel_off_is = "CMD 0x10, PMU_STATUS: suspended",
		.off_failed = ": NOT CARRIED OUT",
	},
};

/* the chip reset and its accelerometer switched on at the board's range, its gyroscope too if its rates are wanted */
static bool
configure(void)
{
	say("imu: the chip is reset and its accelerometer switched on: %u Hz, +-%u g%s\n", chip->rate_hz, hakios_board()->imu.full_scale,
	    gyro_wanted ? chip->gyro_too : "");
	return chip->configure();
}

/* ---- the orientation, for Darwin: hw.sensors ----------------------------------------------------- */

static struct sensors_accel accel;      /* the board's mounting and scale, and the orientation detector */
static volatile int32_t shown_orientation;      /* hw.sensors.orientation: ORIENT_* */
static int32_t shown_mg[3];                     /* hw.sensors.accel: the latest sample, milli-g on Darwin's axes */
static uint32_t shown_number;                   /* hw.sensors.sample: its number (the first is 1; 0: none read yet) ... */
static uint64_t shown_time;                     /* ... and when it was read (mach_absolute_time) */
static LCK_GRP_DECLARE(imu_lock_group, "imu");
/* the three of a sample and its orientation, put out together: a reader never sees x of one sample and y of the next */
static LCK_SPIN_DECLARE(shown_lock, &imu_lock_group);
static volatile uint32_t samples;               /* hw.sensors.samples: how many were read */
static unsigned changes;
static uint32_t give_darwin = 1;                /* boot-arg orientation_hid (this file's head): 0 keeps the orientation to the log */
static volatile int32_t followed_for_darwin;    /* hw.sensors.hid: 1 while the orientation is followed and Darwin is to have it */
static uint32_t give_motion = 1;                /* boot-arg motion_hid (this file's head): 0 keeps the samples from Darwin's motion stack */
static volatile int32_t motion_for_darwin;      /* hw.sensors.motion: 1 while hw.sensors.hid is and the samples are for the motion stack */
static uint32_t give_gyro = 1;                  /* boot-arg gyro_hid (this file's head): 0 keeps the gyroscope powered down */
static volatile int32_t gyro_for_darwin;        /* hw.sensors.gyro: 1 while hw.sensors.motion is and the samples carry the gyroscope's rates */
static struct sensor_mount gyro_mount;          /* the gyroscope's turn onto Darwin's axes: the accelerometer's, signs back (sensor_gyro_mount()) */
static struct sensor_scale gyro_scale;          /* its counts -> milli-rad/s */
static int32_t shown_rate[3];                   /* the latest sample's rates, milli-rad/s on Darwin's axes ... */
static bool shown_rate_ok;                      /* ... if it has them */
static unsigned gyro_reads, gyro_same;          /* the gyroscope's reads since it was switched on, and how many in a row said the same */
static int16_t gyro_last[3];                    /* what the last one said, in counts */
static bool gyro_live, gyro_stuck;              /* seen to answer; held stuck (this file's head) */

static const char *const orientation_names[] = {
	[ORIENT_UNKNOWN] = "not known", [ORIENT_PORTRAIT] = "portrait", [ORIENT_PORTRAIT_UPSIDE_DOWN] = "portrait upside down",
	[ORIENT_LANDSCAPE_LEFT] = "landscape left", [ORIENT_LANDSCAPE_RIGHT] = "landscape right",
	[ORIENT_FACE_UP] = "face up", [ORIENT_FACE_DOWN] = "face down",
};

SYSCTL_NODE(_hw, OID_AUTO, sensors, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "the motion sensor");

static int
sysctl_accel SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char text[48];
	int32_t mg[3];

	lck_spin_lock(&shown_lock);
	for (unsigned i = 0; i < 3; i++) {
		mg[i] = shown_mg[i];
	}
	lck_spin_unlock(&shown_lock);
	snprintf(text, sizeof(text), "%d %d %d", mg[0], mg[1], mg[2]);
	return SYSCTL_OUT(req, text, strlen(text) + 1);
}

/*
 * hw.sensors.sample: "NUMBER TIME X Y Z", one sample's, read together under the lock (TIME in mach_absolute_time), and
 * " GX GY GZ" after them when that sample has the gyroscope's rates (milli-rad/s on Darwin's axes)
 */
static int
sysctl_sample SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char text[128];
	int32_t mg[3], rate[3];
	uint32_t number;
	uint64_t time;
	bool rated;
	int length;

	lck_spin_lock(&shown_lock);
	number = shown_number;
	time = shown_time;
	rated = shown_rate_ok;
	for (unsigned i = 0; i < 3; i++) {
		mg[i] = shown_mg[i];
		rate[i] = shown_rate[i];
	}
	lck_spin_unlock(&shown_lock);
	length = snprintf(text, sizeof(text), "%u %llu %d %d %d", number, (unsigned long long)time, mg[0], mg[1], mg[2]);
	if (rated && length > 0 && (size_t)length < sizeof(text)) {
		snprintf(text + length, sizeof(text) - (size_t)length, " %d %d %d", rate[0], rate[1], rate[2]);
	}
	return SYSCTL_OUT(req, text, strlen(text) + 1);
}

SYSCTL_INT(_hw_sensors, OID_AUTO, orientation, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &shown_orientation), 0,
    "the phone's orientation (UIDeviceOrientation): 0 not known, 1 portrait, 2 upside down, 3 landscape left, 4 right, 5 face up, 6 down");
SYSCTL_PROC(_hw_sensors, OID_AUTO, accel, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_accel, "A",
    "the latest accelerometer sample: x y z in milli-g, on Darwin's axes");
SYSCTL_UINT(_hw_sensors, OID_AUTO, samples, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &samples), 0,
    "accelerometer samples read");
/*
 * The latest sample with its number and the time it was read, the five together: what backboardd's library gives
 * Darwin's motion stack (userland/userland/src/hid_motion.h), which must not take one sample twice nor date it by
 * when it happened to look. "0 0 0 0 0" until the first is read.
 */
SYSCTL_PROC(_hw_sensors, OID_AUTO, sample, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_sample, "A",
    "the latest sample: its number, the time it was read (mach_absolute_time), x y z in milli-g on Darwin's axes, "
    "and the gyroscope's x y z in milli-rad/s when it has them");
/*
 * Whether backboardd's library is to give the orientation to Darwin (userland/userland/src/hid_orientation.h): 1 from
 * the moment the orientation is followed until the reading stops -- the chip lost, the run's end -- and never with
 * orientation_hid=0. The library looks at it before it makes its service and at every look after, and lets the service
 * fall silent when it goes back to 0: what it said last stands, as on a phone whose sensor has gone quiet.
 */
SYSCTL_INT(_hw_sensors, OID_AUTO, hid, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &followed_for_darwin), 0,
    "1 while the orientation is followed and Darwin's HID event system is to be given it (boot-arg orientation_hid=0: never)");
/*
 * Whether backboardd's library is to give the samples themselves to Darwin's motion stack (hid_motion.h): 1 only
 * while hw.sensors.hid is 1, and never with motion_hid=0. Set before hw.sensors.hid and let go of after it.
 */
SYSCTL_INT(_hw_sensors, OID_AUTO, motion, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &motion_for_darwin), 0,
    "1 while hw.sensors.hid is 1 and Darwin's motion stack is to be given the samples (boot-arg motion_hid=0: never)");
/*
 * Whether backboardd's library is to give the gyroscope's rates to Darwin's motion stack (hid_gyro.h): 1 only while
 * hw.sensors.motion is 1, from the read that shows the gyroscope answers, until it is held stuck or the reading stops,
 * and never with gyro_hid=0. While it says 1 the samples of hw.sensors.sample carry rates; set after hw.sensors.motion
 * and let go of before it.
 */
SYSCTL_INT(_hw_sensors, OID_AUTO, gyro, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &gyro_for_darwin), 0,
    "1 while hw.sensors.motion is 1 and the samples carry the gyroscope's rates (boot-arg gyro_hid=0: never)");

/* Secondary SSC sensors (SM8950 TCS3760/TCS3425 ALS, oem_proximity, AK0991x mag, BMP5 baro, pickup, step_counter) */
static uint32_t give_als = 1;                   /* boot-arg als_hid=0 disables ALS lookup/streaming */
static uint32_t give_prox = 1;                  /* boot-arg prox_hid=0 disables proximity lookup/streaming */
static uint32_t give_mag = 1;                   /* boot-arg mag_hid=0 disables magnetometer lookup/streaming */
static uint32_t give_baro = 1;                  /* boot-arg baro_hid=0 disables BMP5 barometer lookup/streaming */
static uint32_t give_pickup = 1;                /* boot-arg pickup_hid=0 disables raise-to-wake pickup lookup/on-change */
static uint32_t give_step = 1;                  /* boot-arg step_hid=0 disables step_counter pedometer lookup/on-change */
static uint32_t give_iohid = 1;                 /* boot-arg iohid_push=0 disables direct hakios_iohid_push_* calls */
static uint32_t give_als_stream_hz = 0;         /* opt-in als_stream_hz=1..10 (default 0: ON_CHANGE per TCS3760 ev=768 f8=1) */
static uint32_t screen_sm_en = 0;               /* boot-arg venice_screen_sm=1 gates pickup -> venice_screen_sm_event(2) */
static volatile int32_t als_stream_type = -1;   /* -1 unknown, 0 streaming, 1 on_change (from ev=768 f8) */
static volatile uint32_t pickup_wake_sent;
static volatile uint32_t iohid_push_ok;
static volatile uint32_t iohid_push_err;

static inline bool
venice_iohid_active(void)
{
	return __atomic_load_n(&give_iohid, __ATOMIC_ACQUIRE) != 0u &&
	    !__atomic_load_n(&leaving, __ATOMIC_ACQUIRE) &&
	    hakios_iohid_is_enabled() != 0;
}

static inline void
venice_iohid_record(int rc)
{
	if (rc == 0) {
		__atomic_fetch_add(&iohid_push_ok, 1u, __ATOMIC_RELAXED);
	} else if (rc != -1) {
		__atomic_fetch_add(&iohid_push_err, 1u, __ATOMIC_RELAXED);
	}
}
static volatile int32_t active_imu_hz = 10;     /* hw.sensors.imu_hz (10 safe default; opt-in imu_hz=50|60) */
static volatile int32_t als_ready;              /* hw.sensors.als_ready */
static volatile int32_t als_lux;                /* hw.sensors.als_lux (integer lux) */
static volatile int32_t als_mlux;               /* hw.sensors.als_mlux (milli-lux) */
static volatile int32_t als_cct;                /* hw.sensors.als_cct (Kelvin, 0 if sensor omits CCT) */
static volatile uint32_t als_samples_sc;        /* hw.sensors.als_samples */
static volatile int32_t prox_ready;             /* hw.sensors.prox_ready */
static volatile int32_t prox_near = -1;         /* hw.sensors.prox_near (-1 unknown, 0 far, 1 near) */
static volatile uint32_t prox_samples_sc;       /* hw.sensors.prox_samples */
static volatile int32_t mag_ready;              /* hw.sensors.mag_ready */
static int32_t shown_mag_mut[3];                /* hw.sensors.mag (milli-uT) */
static volatile uint32_t mag_samples_sc;        /* hw.sensors.mag_samples */
static volatile int32_t baro_ready;             /* hw.sensors.baro_ready */
static volatile int32_t baro_mhpa;              /* hw.sensors.baro_mhpa (milli-hPa = 0.1 Pa) */
static volatile int32_t baro_temp_mc;           /* hw.sensors.baro_temp_mc (milli-degC, 0 if absent) */
static volatile uint32_t baro_samples_sc;       /* hw.sensors.baro_samples */
static volatile int32_t pickup_ready;           /* hw.sensors.pickup_ready */
static volatile uint32_t pickup_count_sc;       /* hw.sensors.pickup_count */
static volatile int32_t step_ready;             /* hw.sensors.step_ready */
static volatile uint32_t step_count_sc;         /* hw.sensors.step_count */
static volatile uint32_t step_samples_sc;       /* hw.sensors.step_samples */

static int
sysctl_mag SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char text[48];
	int32_t m[3];

	lck_spin_lock(&shown_lock);
	for (unsigned i = 0; i < 3; i++) {
		m[i] = shown_mag_mut[i];
	}
	lck_spin_unlock(&shown_lock);
	snprintf(text, sizeof(text), "%d %d %d", m[0], m[1], m[2]);
	return SYSCTL_OUT(req, text, strlen(text) + 1);
}

SYSCTL_INT(_hw_sensors, OID_AUTO, imu_hz, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &active_imu_hz), 0,
    "active SSC accel/gyro sample rate in Hz (default 10; opt-in imu_hz=50|60)");
SYSCTL_INT(_hw_sensors, OID_AUTO, als_ready, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &als_ready), 0,
    "1 when SSC ambient_light (TCS3760/TCS3425) has emitted a valid lux sample");
SYSCTL_INT(_hw_sensors, OID_AUTO, als_lux, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &als_lux), 0,
    "latest ambient light illuminance in lux");
SYSCTL_INT(_hw_sensors, OID_AUTO, als_mlux, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &als_mlux), 0,
    "latest ambient light illuminance in milli-lux");
SYSCTL_INT(_hw_sensors, OID_AUTO, als_cct, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &als_cct), 0,
    "latest ambient light correlated color temperature in Kelvin (0 if unavailable)");
SYSCTL_UINT(_hw_sensors, OID_AUTO, als_samples, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &als_samples_sc), 0,
    "ambient light samples received");
SYSCTL_INT(_hw_sensors, OID_AUTO, prox_ready, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &prox_ready), 0,
    "1 when SSC proximity has emitted a valid event");
SYSCTL_INT(_hw_sensors, OID_AUTO, prox_near, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &prox_near), 0,
    "proximity state: -1 unknown, 0 far, 1 near");
SYSCTL_UINT(_hw_sensors, OID_AUTO, prox_samples, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &prox_samples_sc), 0,
    "proximity events received");
SYSCTL_INT(_hw_sensors, OID_AUTO, mag_ready, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &mag_ready), 0,
    "1 when SSC mag (AK0991x) has emitted a valid sample");
SYSCTL_PROC(_hw_sensors, OID_AUTO, mag, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_mag, "A",
    "latest magnetometer sample: mx my mz in milli-uT");
SYSCTL_UINT(_hw_sensors, OID_AUTO, mag_samples, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &mag_samples_sc), 0,
    "magnetometer samples received");
SYSCTL_INT(_hw_sensors, OID_AUTO, baro_ready, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &baro_ready), 0,
    "1 when SSC pressure (Bosch BMP5) has emitted a valid barometric sample");
SYSCTL_INT(_hw_sensors, OID_AUTO, baro_mhpa, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &baro_mhpa), 0,
    "latest barometric pressure in milli-hPa (0.1 Pa)");
SYSCTL_INT(_hw_sensors, OID_AUTO, baro_temp_mc, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &baro_temp_mc), 0,
    "latest barometer die temperature in milli-degC (0 if absent)");
SYSCTL_UINT(_hw_sensors, OID_AUTO, baro_samples, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &baro_samples_sc), 0,
    "barometer samples received");
SYSCTL_INT(_hw_sensors, OID_AUTO, pickup_ready, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &pickup_ready), 0,
    "1 when SSC pickup (raise-to-wake) has emitted at least one event");
SYSCTL_UINT(_hw_sensors, OID_AUTO, pickup_count, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &pickup_count_sc), 0,
    "total raise-to-wake pickup gesture events received");
SYSCTL_INT(_hw_sensors, OID_AUTO, step_ready, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &step_ready), 0,
    "1 when SSC step_counter has emitted a valid pedometer reading");
SYSCTL_UINT(_hw_sensors, OID_AUTO, step_count, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &step_count_sc), 0,
    "latest cumulative step count from ADSP pedometer");
SYSCTL_UINT(_hw_sensors, OID_AUTO, step_samples, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &step_samples_sc), 0,
    "step_counter events received");

/* The bus is the thread's from here until it calls done(); false when the run's end has it already. */
static bool
begin(void)
{
	__atomic_store_n(&busy, true, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
		return false;
	}
	return true;
}

static void
done(void)
{
	__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
}

/*
 * Whether the gyroscope's rates of this read (counts) are its own, to be given (this file's head): not in its first
 * GYRO_SETTLE reads, nor before two reads after those have been seen to differ, nor once GYRO_STUCK in a row have said
 * the very same -- when it is held stuck, said, and powered down for the rest of the run.
 */
static bool
gyro_taken(const int16_t raw[3])
{
	bool same = raw[0] == gyro_last[0] && raw[1] == gyro_last[1] && raw[2] == gyro_last[2];

	for (unsigned i = 0; i < 3; i++) {
		gyro_last[i] = raw[i];
	}
	if (gyro_stuck || ++gyro_reads <= GYRO_SETTLE + 1) {
		return false;           /* (the first after the settling ones is only what the next is held against) */
	}
	gyro_same = same ? gyro_same + 1 : 0;
	if (gyro_same + 1 >= GYRO_STUCK) {     /* (the first of them and the GYRO_STUCK - 1 after it that said the same) */
		gyro_stuck = true;
		__atomic_store_n(&gyro_for_darwin, 0, __ATOMIC_SEQ_CST);
		say("imu: the gyroscope has read %d %d %d (counts) %u times in a row: %s; it is powered down (%s%s)\n", raw[0],
		    raw[1], raw[2], gyro_same + 1, gyro_live ? "stuck, its rates NOT GIVEN ANY MORE" :
		    "it does not answer, its rates NOT GIVEN", chip->gyro_off_is, chip->gyro_off() ? "" : chip->off_failed);
		return false;
	}
	if (!gyro_live && !same) {
		gyro_live = true;       /* (said by the caller, which has the rates on Darwin's axes) */
	}
	return gyro_live;
}

/* One sample: read, turned onto Darwin's axes, into the orientation; a change of it said. */
static bool
sample(void)
{
	uint8_t out[OUTPUT_BYTES];
	struct imu_counts raw;
	struct sensor_sample mg, rate = { { 0, 0, 0 } };
	bool rated;
	int now;

	if (!regs_read(chip->output_reg, out, sizeof(out))) {
		give_up(failed);
		/* nothing is read from here on: the orientation is not known any more, not the last one kept as if it were */
		lck_spin_lock(&shown_lock);
		shown_orientation = ORIENT_UNKNOWN;
		lck_spin_unlock(&shown_lock);
		return false;
	}
	chip->decode(out, &raw);
	mg = sensor_to_darwin(&accel.mount, &accel.scale, (struct sensor_sample){ { raw.accel[0], raw.accel[1], raw.accel[2] } });
	rated = gyro_switched_on && gyro_taken(raw.gyro);
	if (rated) {
		rate = sensor_to_darwin(&gyro_mount, &gyro_scale, (struct sensor_sample){ { raw.gyro[0], raw.gyro[1], raw.gyro[2] } });
	}
	now = sensors_accel_raw(&accel, raw.accel[0], raw.accel[1], raw.accel[2]);
	if (now != shown_orientation) {
		changes++;
		say("imu: %s (%d %d %d milli-g; the chip's %d %d %d)\n", orientation_names[now], mg.v[0], mg.v[1], mg.v[2],
		    raw.accel[0], raw.accel[1], raw.accel[2]);
	}
	lck_spin_lock(&shown_lock);
	for (unsigned i = 0; i < 3; i++) {
		shown_mg[i] = mg.v[i];
		shown_rate[i] = rate.v[i];
	}
	shown_rate_ok = rated;
	shown_orientation = now;
	shown_time = mach_absolute_time();
	shown_number = ++samples;
	lck_spin_unlock(&shown_lock);
	if (rated && !__atomic_load_n(&gyro_for_darwin, __ATOMIC_SEQ_CST) && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		/* (once: only stuck takes it back, for good) */
		say("imu: the gyroscope answers at its read %u (%d %d %d milli-rad/s; the chip's %d %d %d): its rates are given to Darwin's "
		    "motion stack (hw.sensors.gyro 1)\n", gyro_reads, rate.v[0], rate.v[1], rate.v[2], raw.gyro[0], raw.gyro[1], raw.gyro[2]);
		__atomic_store_n(&gyro_for_darwin, 1, __ATOMIC_SEQ_CST);
	}
	return true;
}

static volatile uint32_t g_imu_screen_off;
static volatile uint32_t g_imu_keep_rtw = 1u;
static volatile uint32_t g_imu_pm_seq;
static volatile uint32_t g_imu_pm_off_cnt;
static volatile uint32_t g_imu_pm_wake_cnt;
static volatile uint32_t g_imu_pm_pickup_kept;
static uint32_t g_imu_wait_evt;

static int
venice_imu_pm_cb(void *ctx __unused, uint32_t screen_off, uint32_t keep_raise_to_wake)
{
	return hakios_imu_set_screen_off(screen_off, keep_raise_to_wake);
}

static const struct hakios_pm_imu_ops g_imu_pm_ops = {
	.version = HAKIOS_PM_OPS_VERSION,
	.ctx = NULL,
	.set_screen_off = venice_imu_pm_cb,
};

int
hakios_imu_set_screen_off(uint32_t screen_off, uint32_t keep_raise_to_wake)
{
	__atomic_store_n(&g_imu_keep_rtw, keep_raise_to_wake ? 1u : 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_imu_screen_off, screen_off ? 1u : 0u, __ATOMIC_RELEASE);
	__atomic_fetch_add(&g_imu_pm_seq, 1u, __ATOMIC_RELEASE);
	thread_wakeup(&g_imu_wait_evt);
	return HAKIOS_PM_ERR_OK;
}

void
hakios_imu_get_pm_stats(uint32_t *screen_off_out, uint32_t *throttled_cnt_out,
    uint32_t *wake_cnt_out, uint32_t *pickup_kept_out)
{
	if (screen_off_out != NULL) {
		*screen_off_out = __atomic_load_n(&g_imu_screen_off, __ATOMIC_ACQUIRE);
	}
	if (throttled_cnt_out != NULL) {
		*throttled_cnt_out = __atomic_load_n(&g_imu_pm_off_cnt, __ATOMIC_ACQUIRE);
	}
	if (wake_cnt_out != NULL) {
		*wake_cnt_out = __atomic_load_n(&g_imu_pm_wake_cnt, __ATOMIC_ACQUIRE);
	}
	if (pickup_kept_out != NULL) {
		*pickup_kept_out = __atomic_load_n(&g_imu_pm_pickup_kept, __ATOMIC_ACQUIRE);
	}
}

static void
imu_thread(__unused void *parameter, __unused wait_result_t result)
{
	tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
	say("imu: level %u: %s\n", level, level == 1 ? "a look, reading only" : "the accelerometer switched on, the orientation followed");
	if (begin()) {
		bool followed;

		show_pins();
		followed = identified() && level >= 2 && configure();
		done();
		if (followed) {
			say("imu: the orientation is followed from here on (hw.sensors.orientation, hw.sensors.accel), until the run ends; "
			    "%s%s%s\n", give_darwin ? "Darwin is given it (hw.sensors.hid 1)" : "Darwin is not given it (orientation_hid=0)",
			    !give_darwin ? "" : give_motion ? ", and its motion stack the samples (hw.sensors.motion 1)" :
			    ", not its motion stack the samples (motion_hid=0)", !give_darwin || !give_motion ? "" :
			    gyro_wanted ? ", with the gyroscope's rates once it is seen to answer (hw.sensors.gyro)" :
			    !give_gyro ? ", without the gyroscope's rates (gyro_hid=0)" : ", without the gyroscope's rates (the board's mount)");
			/* (the motion first: the library looks at it once hw.sensors.hid says 1) */
			__atomic_store_n(&motion_for_darwin, give_darwin && give_motion ? 1 : 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&followed_for_darwin, give_darwin ? 1 : 0, __ATOMIC_SEQ_CST);
			while (begin()) {
				bool read = sample();

				done();
				if (!read) {
					break;
				}
				wait_ms(__atomic_load_n(&g_imu_screen_off, __ATOMIC_ACQUIRE) ? 1000u : POLL_MS);
			}
			/* (nothing more is read: the library's services fall silent, and keep what they said last) */
			__atomic_store_n(&gyro_for_darwin, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&followed_for_darwin, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&motion_for_darwin, 0, __ATOMIC_SEQ_CST);
		}
	}
	say("imu: done\n");
	thread_terminate(current_thread());
}

#define VENICE_IMU_PKT_LOG_MAX 6u
#define VENICE_IMU_PKT_SNAP_SZ 128u
#define VENICE_IMU_EXT_SLOTS   6u

struct venice_ssc_qmi_ctx {
	bool withdrawn;
	bool found;
	uint32_t node;
	uint32_t port;
	bool rsp_ok;
	uint32_t rsp_len;
	uint32_t rsp_cnt;
	uint32_t ind_cnt;
	bool accel_found;
	uint64_t accel_low;
	uint64_t accel_high;
	bool gyro_found;
	uint64_t gyro_low;
	uint64_t gyro_high;
	bool resamp_found;
	uint64_t resamp_low;
	uint64_t resamp_high;
	bool als_found;
	uint64_t als_low;
	uint64_t als_high;
	bool als_rear_found;
	uint64_t als_rear_low;
	uint64_t als_rear_high;
	bool prox_found;
	uint64_t prox_low;
	uint64_t prox_high;
	bool mag_found;
	uint64_t mag_low;
	uint64_t mag_high;
	bool baro_found;
	uint64_t baro_low;
	uint64_t baro_high;
	bool pickup_found;
	uint64_t pickup_low;
	uint64_t pickup_high;
	bool step_found;
	uint64_t step_low;
	uint64_t step_high;
	uint32_t accel_samples;
	uint32_t gyro_samples;
	uint32_t als_samples;
	uint32_t prox_samples;
	uint32_t mag_samples;
	uint32_t baro_samples;
	uint32_t pickup_samples;
	uint32_t step_samples;
	int32_t last_accel_mg[3];
	int32_t last_gyro_mrads[3];
	int32_t last_als_mlux;
	int32_t last_als_cct;
	int32_t last_prox_near;
	int32_t last_mag_mut[3];
	int32_t last_baro_mhpa;
	int32_t last_baro_temp_mc;
	uint32_t last_step_count;
	uint32_t ext_pkt_seen; /* bit0=als,1=prox,2=mag,3=baro,4=pickup,5=step first ind snapped */
	uint8_t ext_pkt_fl[VENICE_IMU_EXT_SLOTS];
	uint16_t ext_pkt_qmi[VENICE_IMU_EXT_SLOTS];
	uint32_t ext_pkt_ev[VENICE_IMU_EXT_SLOTS];
	uint32_t ext_pkt_len[VENICE_IMU_EXT_SLOTS];
	uint8_t ext_pkt_hex[VENICE_IMU_EXT_SLOTS][VENICE_IMU_PKT_SNAP_SZ];
	uint32_t pkt_cnt;
	uint8_t pkt_fl[VENICE_IMU_PKT_LOG_MAX];
	uint16_t pkt_qmi[VENICE_IMU_PKT_LOG_MAX];
	uint32_t pkt_ev[VENICE_IMU_PKT_LOG_MAX];
	uint32_t pkt_len[VENICE_IMU_PKT_LOG_MAX];
	uint8_t pkt_hex[VENICE_IMU_PKT_LOG_MAX][VENICE_IMU_PKT_SNAP_SZ];
	bool stream_en;
	uint32_t odr_hz;
	uint32_t mode;
	uint32_t wait_qrtr_ms;
	volatile bool active;
	volatile bool running;
};

static struct venice_ssc_qmi_ctx g_venice_ssc;

/* State is per sensor session. The existing shown_lock already protects
 * shown_time, the AP receive time of the last accelerometer event. */
static struct venice_als_state v_als;
static bool v_als_enabled;
static uint32_t v_als_hz;

static bool
venice_als_session_live(void)
{
	return __atomic_load_n(&v_als_enabled, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) &&
	    __atomic_load_n(&g_venice_ssc.running, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&g_venice_ssc.withdrawn, __ATOMIC_ACQUIRE) &&
	    hakios_adsp_qrtr() != NULL;
}

bool
hakios_venice_als_read(uint32_t *mlux)
{
	if (mlux == NULL || !venice_als_session_live() ||
	    __atomic_load_n(&g_venice_ssc.als_rear_found, __ATOMIC_ACQUIRE)) {
		return false;
	}
	uint32_t hz = __atomic_load_n(&v_als_hz, __ATOMIC_ACQUIRE);
	int32_t kind = __atomic_load_n(&als_stream_type, __ATOMIC_ACQUIRE);
	lck_spin_lock(&shown_lock);
	uint64_t hub = v_als.hub_tick;
	uint64_t last = v_als.received;
	if (hz == 0u && shown_time > last) {
		last = shown_time;
	}
	bool valid = v_als.usable;
	uint32_t value = v_als.mlux;
	lck_spin_unlock(&shown_lock);
	uint64_t now = mach_absolute_time(), age_ns;
	if (!valid || now < last) {
		return false;
	}
	absolutetime_to_nanoseconds(now - last, &age_ns);
	if (!venice_als_fresh(age_ns, hz, kind)) {
		/* A resumed motion heartbeat must not revive an expired light
		 * measurement. An arrival racing this check has a different tick. */
		lck_spin_lock(&shown_lock);
		if (v_als.hub_tick == hub && v_als.usable) {
			v_als.usable = false;
			v_als.expired++;
		}
		lck_spin_unlock(&shown_lock);
		return false;
	}
	if (!venice_als_session_live()) {
		return false;
	}
	*mlux = value;
	return true;
}

static void
venice_als_forward(struct venice_ssc_qmi_ctx *ctx, uint32_t node, uint32_t port,
    const struct vissc_parsed_ind *sample)
{
	if (ctx != &g_venice_ssc || !venice_als_session_live() ||
	    node != ctx->node || port != ctx->port || !ctx->stream_en ||
	    !__atomic_load_n(&ctx->found, __ATOMIC_ACQUIRE)) {
		return;
	}
	uint64_t received = mach_absolute_time();
	bool multiple = __atomic_load_n(&ctx->als_rear_found, __ATOMIC_ACQUIRE);
	lck_spin_lock(&shown_lock);
	int rc = venice_als_event(&v_als, sample, received, multiple);
	lck_spin_unlock(&shown_lock);
	uint32_t value;
	if (rc == VALS_ACCEPTED && hakios_venice_als_read(&value)) {
		/* The existing observer expects millilux and a static source name.
		 * Never publish through the virtual hw.backlight.lux control. */
		if (hakios_venice_als_receive(value)) {
			v_als.delivered++;
		}
	}
}

static void
venice_imu_fmt_hex(const uint8_t *buf, uint32_t len, char *out, size_t out_sz)
{
	static const char hx[] = "0123456789abcdef";
	uint32_t n = len;

	if (n > VENICE_IMU_PKT_SNAP_SZ) {
		n = VENICE_IMU_PKT_SNAP_SZ;
	}
	if ((size_t)(n * 2u + 1u) > out_sz) {
		n = (uint32_t)((out_sz - 1u) / 2u);
	}
	for (uint32_t i = 0u; i < n; i++) {
		out[i * 2u] = hx[(buf[i] >> 4) & 0xfu];
		out[i * 2u + 1u] = hx[buf[i] & 0xfu];
	}
	out[n * 2u] = '\0';
}

static void
venice_ssc_qrtr_rx(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	struct venice_ssc_qmi_ctx *ctx = (struct venice_ssc_qmi_ctx *)context;
	struct vissc_parsed_ind ind;
	(void)node;
	(void)port;

	if (ctx == NULL || data == NULL || length < 7u) {
		return;
	}
	__atomic_store_n(&ctx->rsp_len, (uint32_t)length, __ATOMIC_RELEASE);
	__atomic_store_n(&ctx->rsp_ok, true, __ATOMIC_RELEASE);
	vissc_parse_qmi_packet((const uint8_t *)data, length, &ind);
	{
		uint32_t slot = __atomic_fetch_add(&ctx->pkt_cnt, 1u, __ATOMIC_RELAXED);
		if (slot < VENICE_IMU_PKT_LOG_MAX) {
			uint32_t c = (length < VENICE_IMU_PKT_SNAP_SZ) ? (uint32_t)length : VENICE_IMU_PKT_SNAP_SZ;
			ctx->pkt_fl[slot] = ((const uint8_t *)data)[0];
			ctx->pkt_qmi[slot] = ind.qmi_msg_id;
			ctx->pkt_ev[slot] = ind.evt_msg_id;
			ctx->pkt_len[slot] = (uint32_t)length;
			memcpy(ctx->pkt_hex[slot], data, c);
		}
	}
	if (ind.is_response) {
		__atomic_fetch_add(&ctx->rsp_cnt, 1u, __ATOMIC_RELAXED);
		return;
	}
	if (!ind.is_indication) {
		return;
	}
	__atomic_fetch_add(&ctx->ind_cnt, 1u, __ATOMIC_RELAXED);
	if (ind.got_accel_suid && !__atomic_load_n(&ctx->accel_found, __ATOMIC_ACQUIRE)) {
		ctx->accel_low = ind.accel_low;
		ctx->accel_high = ind.accel_high;
		__atomic_store_n(&ctx->accel_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_gyro_suid && !__atomic_load_n(&ctx->gyro_found, __ATOMIC_ACQUIRE)) {
		ctx->gyro_low = ind.gyro_low;
		ctx->gyro_high = ind.gyro_high;
		__atomic_store_n(&ctx->gyro_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_resamp_suid && !__atomic_load_n(&ctx->resamp_found, __ATOMIC_ACQUIRE)) {
		ctx->resamp_low = ind.resamp_low;
		ctx->resamp_high = ind.resamp_high;
		__atomic_store_n(&ctx->resamp_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_als_suid && !__atomic_load_n(&ctx->als_found, __ATOMIC_ACQUIRE)) {
		ctx->als_low = ind.als_low;
		ctx->als_high = ind.als_high;
		__atomic_store_n(&ctx->als_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_als_rear_suid && !__atomic_load_n(&ctx->als_rear_found, __ATOMIC_ACQUIRE)) {
		ctx->als_rear_low = ind.als_rear_low;
		ctx->als_rear_high = ind.als_rear_high;
		__atomic_store_n(&ctx->als_rear_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_prox_suid && !__atomic_load_n(&ctx->prox_found, __ATOMIC_ACQUIRE)) {
		ctx->prox_low = ind.prox_low;
		ctx->prox_high = ind.prox_high;
		__atomic_store_n(&ctx->prox_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_mag_suid && !__atomic_load_n(&ctx->mag_found, __ATOMIC_ACQUIRE)) {
		ctx->mag_low = ind.mag_low;
		ctx->mag_high = ind.mag_high;
		__atomic_store_n(&ctx->mag_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_baro_suid && !__atomic_load_n(&ctx->baro_found, __ATOMIC_ACQUIRE)) {
		ctx->baro_low = ind.baro_low;
		ctx->baro_high = ind.baro_high;
		__atomic_store_n(&ctx->baro_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_pickup_suid && !__atomic_load_n(&ctx->pickup_found, __ATOMIC_ACQUIRE)) {
		ctx->pickup_low = ind.pickup_low;
		ctx->pickup_high = ind.pickup_high;
		__atomic_store_n(&ctx->pickup_found, true, __ATOMIC_RELEASE);
	}
	if (ind.got_step_suid && !__atomic_load_n(&ctx->step_found, __ATOMIC_ACQUIRE)) {
		ctx->step_low = ind.step_low;
		ctx->step_high = ind.step_high;
		__atomic_store_n(&ctx->step_found, true, __ATOMIC_RELEASE);
	}
	/* Capture first indication packet per secondary sensor (als/prox/mag/baro/pickup/step) for wire audit */
	{
		int eslot = -1;
		if (__atomic_load_n(&ctx->als_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->als_low && ind.suid_high == ctx->als_high) {
			eslot = 0;
		} else if (__atomic_load_n(&ctx->prox_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->prox_low && ind.suid_high == ctx->prox_high) {
			eslot = 1;
		} else if (__atomic_load_n(&ctx->mag_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->mag_low && ind.suid_high == ctx->mag_high) {
			eslot = 2;
		} else if (__atomic_load_n(&ctx->baro_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->baro_low && ind.suid_high == ctx->baro_high) {
			eslot = 3;
		} else if (__atomic_load_n(&ctx->pickup_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->pickup_low && ind.suid_high == ctx->pickup_high) {
			eslot = 4;
		} else if (__atomic_load_n(&ctx->step_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->step_low && ind.suid_high == ctx->step_high) {
			eslot = 5;
		}
		if (eslot >= 0) {
			uint32_t bit = 1u << (unsigned)eslot;
			if ((__atomic_fetch_or(&ctx->ext_pkt_seen, bit, __ATOMIC_ACQ_REL) & bit) == 0u) {
				uint32_t c = (length < VENICE_IMU_PKT_SNAP_SZ) ? (uint32_t)length : VENICE_IMU_PKT_SNAP_SZ;
				ctx->ext_pkt_fl[eslot] = ((const uint8_t *)data)[0];
				ctx->ext_pkt_qmi[eslot] = ind.qmi_msg_id;
				ctx->ext_pkt_ev[eslot] = ind.evt_msg_id;
				ctx->ext_pkt_len[eslot] = (uint32_t)length;
				memcpy(ctx->ext_pkt_hex[eslot], data, c);
			}
		}
	}
	if (__atomic_load_n(&ctx->als_found, __ATOMIC_ACQUIRE) &&
	    ind.suid_low == ctx->als_low && ind.suid_high == ctx->als_high &&
	    ind.evt_msg_id == VISSC_EVT_LOOKUP && ind.got_phys_cfg) {
		__atomic_store_n(&als_stream_type, (int32_t)ind.phys_stream_type, __ATOMIC_RELEASE);
	}
	if (__atomic_load_n(&ctx->als_found, __ATOMIC_ACQUIRE) &&
	    ind.suid_low == ctx->als_low && ind.suid_high == ctx->als_high &&
	    ind.evt_msg_id == VISSC_EVT_SAMPLE && ind.sample_float_cnt >= 1u) {
		int32_t mlux = vissc_float_bits_to_milli(ind.sample_bits[0]);
		if (mlux < 0) {
			mlux = 0;
		}
		if (ind.sample_float_cnt >= 2u) {
			int32_t ch1_k = vissc_float_bits_to_milli(ind.sample_bits[1]) / 1000;
			if (ch1_k >= 1500 && ch1_k <= 15000) {
				__atomic_store_n(&ctx->last_als_cct, ch1_k, __ATOMIC_RELEASE);
				__atomic_store_n(&als_cct, ch1_k, __ATOMIC_RELEASE);
			}
		}
		__atomic_store_n(&ctx->last_als_mlux, mlux, __ATOMIC_RELEASE);
		__atomic_store_n(&als_mlux, mlux, __ATOMIC_RELEASE);
		__atomic_store_n(&als_lux, mlux / 1000, __ATOMIC_RELEASE);
		__atomic_fetch_add(&ctx->als_samples, 1u, __ATOMIC_RELAXED);
		__atomic_fetch_add(&als_samples_sc, 1u, __ATOMIC_RELAXED);
		if (give_als) {
			venice_als_forward(ctx, node, port, &ind);
			__atomic_store_n(&als_ready, 1, __ATOMIC_RELEASE);
			if (venice_iohid_active()) {
				uint32_t cct_v = (uint32_t)__atomic_load_n(&ctx->last_als_cct, __ATOMIC_ACQUIRE);
				venice_iohid_record(hakios_iohid_push_als((uint32_t)(mlux / 1000), cct_v, mach_absolute_time()));
			}
		}
	} else if (__atomic_load_n(&ctx->prox_found, __ATOMIC_ACQUIRE) &&
	    ind.suid_low == ctx->prox_low && ind.suid_high == ctx->prox_high) {
		bool got_p = false;
		bool near = false;
		int32_t dist_mm = -1;
		if (ind.got_prox_event) {
			got_p = true;
			near = ind.prox_near;
			dist_mm = (ind.prox_raw_m > 0) ? ind.prox_raw_m : -1;
		} else if (ind.evt_msg_id == VISSC_EVT_SAMPLE && ind.sample_float_cnt >= 1u) {
			/* Alternate QSH distance-cm stream: < 5.0 cm (5000 milli-cm) => NEAR */
			int32_t dist_mcm = vissc_float_bits_to_milli(ind.sample_bits[0]);
			got_p = true;
			near = (dist_mcm < 5000);
			dist_mm = (dist_mcm >= 0) ? (dist_mcm / 100) : -1;
		}
		if (got_p) {
			int32_t nv = near ? 1 : 0;
			__atomic_store_n(&ctx->last_prox_near, nv, __ATOMIC_RELEASE);
			__atomic_store_n(&prox_near, nv, __ATOMIC_RELEASE);
			__atomic_fetch_add(&ctx->prox_samples, 1u, __ATOMIC_RELAXED);
			__atomic_fetch_add(&prox_samples_sc, 1u, __ATOMIC_RELAXED);
			if (give_prox) {
				__atomic_store_n(&prox_ready, 1, __ATOMIC_RELEASE);
				if (venice_iohid_active()) {
					venice_iohid_record(hakios_iohid_push_proximity((uint32_t)nv, dist_mm, mach_absolute_time()));
				}
			}
		}
	} else if (__atomic_load_n(&ctx->baro_found, __ATOMIC_ACQUIRE) &&
	    ind.suid_low == ctx->baro_low && ind.suid_high == ctx->baro_high &&
	    ind.evt_msg_id == VISSC_EVT_SAMPLE && ind.sample_float_cnt >= 1u) {
		int32_t mhpa = vissc_float_bits_to_milli(ind.sample_bits[0]);
		if (mhpa >= VENICE_BARO_MIN_MHPA && mhpa <= VENICE_BARO_MAX_MHPA) {
			__atomic_store_n(&ctx->last_baro_mhpa, mhpa, __ATOMIC_RELEASE);
			__atomic_store_n(&baro_mhpa, mhpa, __ATOMIC_RELEASE);
			if (ind.sample_float_cnt >= 2u) {
				int32_t temp_mc = vissc_float_bits_to_milli(ind.sample_bits[1]);
				__atomic_store_n(&ctx->last_baro_temp_mc, temp_mc, __ATOMIC_RELEASE);
				__atomic_store_n(&baro_temp_mc, temp_mc, __ATOMIC_RELEASE);
			}
			__atomic_fetch_add(&ctx->baro_samples, 1u, __ATOMIC_RELAXED);
			__atomic_fetch_add(&baro_samples_sc, 1u, __ATOMIC_RELAXED);
			if (give_baro) {
				__atomic_store_n(&baro_ready, 1, __ATOMIC_RELEASE);
				if (venice_iohid_active()) {
					int32_t tmc = __atomic_load_n(&ctx->last_baro_temp_mc, __ATOMIC_ACQUIRE);
					venice_iohid_record(hakios_iohid_push_baro(mhpa, tmc, mach_absolute_time()));
				}
			}
		}
	} else if (__atomic_load_n(&ctx->pickup_found, __ATOMIC_ACQUIRE) &&
	    ind.suid_low == ctx->pickup_low && ind.suid_high == ctx->pickup_high &&
	    ind.evt_msg_id != 0u && ind.evt_msg_id != VISSC_EVT_LOOKUP) {
		__atomic_fetch_add(&ctx->pickup_samples, 1u, __ATOMIC_RELAXED);
		__atomic_fetch_add(&pickup_count_sc, 1u, __ATOMIC_RELAXED);
		if (give_pickup) {
			__atomic_store_n(&pickup_ready, 1, __ATOMIC_RELEASE);
			if (__atomic_load_n(&screen_sm_en, __ATOMIC_ACQUIRE) != 0u &&
			    !__atomic_load_n(&leaving, __ATOMIC_ACQUIRE)) {
				if (venice_screen_sm_event(VENICE_IMU_VSM_EVT_RAISE_TO_WAKE) == 0) {
					__atomic_fetch_add(&pickup_wake_sent, 1u, __ATOMIC_RELAXED);
				}
			}
		}
	} else if (__atomic_load_n(&ctx->step_found, __ATOMIC_ACQUIRE) &&
	    ind.suid_low == ctx->step_low && ind.suid_high == ctx->step_high &&
	    ind.evt_msg_id != 0u && ind.evt_msg_id != VISSC_EVT_LOOKUP) {
		bool got_s = false;
		uint32_t scount = 0u;
		if (ind.got_step_varint) {
			got_s = true;
			scount = (uint32_t)(ind.step_varint > UINT32_MAX ? UINT32_MAX : ind.step_varint);
		} else if (ind.sample_float_cnt >= 1u) {
			int32_t msteps = vissc_float_bits_to_milli(ind.sample_bits[0]);
			if (msteps >= 0) {
				got_s = true;
				scount = (uint32_t)(msteps / 1000);
			}
		}
		if (got_s) {
			__atomic_store_n(&ctx->last_step_count, scount, __ATOMIC_RELEASE);
			__atomic_store_n(&step_count_sc, scount, __ATOMIC_RELEASE);
			__atomic_fetch_add(&ctx->step_samples, 1u, __ATOMIC_RELAXED);
			__atomic_fetch_add(&step_samples_sc, 1u, __ATOMIC_RELAXED);
			if (give_step) {
				__atomic_store_n(&step_ready, 1, __ATOMIC_RELEASE);
			}
		}
	} else if (ind.got_sample) {
		if (__atomic_load_n(&ctx->accel_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->accel_low && ind.suid_high == ctx->accel_high) {
			/*
			 * SSC outputs Android proper acceleration (+1g up, +x right, +y up, +z out of screen).
			 * Darwin CoreMotion & orientation_core.h expect gravity vector (-1g up on the same axes),
			 * so negate all three accelerometer axes; gyro keeps right-hand rule around (+x,+y,+z).
			 */
			int32_t mg[3];
			mg[0] = -vissc_mmps2_to_mg(vissc_float_bits_to_milli(ind.sample_bits[0]));
			mg[1] = -vissc_mmps2_to_mg(vissc_float_bits_to_milli(ind.sample_bits[1]));
			mg[2] = -vissc_mmps2_to_mg(vissc_float_bits_to_milli(ind.sample_bits[2]));
			uint64_t now = mach_absolute_time();
			int orient = orient_update(&accel.orient, mg[0], mg[1], mg[2]);

			lck_spin_lock(&shown_lock);
			shown_mg[0] = ctx->last_accel_mg[0] = mg[0];
			shown_mg[1] = ctx->last_accel_mg[1] = mg[1];
			shown_mg[2] = ctx->last_accel_mg[2] = mg[2];
			shown_number = ++samples;
			shown_time = now;
			lck_spin_unlock(&shown_lock);
			bool orient_changed = (orient != shown_orientation);
			if (orient_changed) {
				shown_orientation = orient;
				changes++;
			}
			__atomic_fetch_add(&ctx->accel_samples, 1u, __ATOMIC_RELAXED);
			if (give_darwin) {
				/* Set motion_for_darwin BEFORE followed_for_darwin (hid_motion.h checks motion right after hid==1) */
				if (give_motion) {
					__atomic_store_n(&motion_for_darwin, 1, __ATOMIC_RELEASE);
				}
				__atomic_store_n(&followed_for_darwin, 1, __ATOMIC_RELEASE);
				if (venice_iohid_active()) {
					if (give_motion) {
						venice_iohid_record(hakios_iohid_push_accel(mg[0], mg[1], mg[2], now));
					}
					if (orient_changed && orient >= 1 && orient <= 6) {
						venice_iohid_record(hakios_iohid_push_orientation((uint32_t)orient, now));
					}
				}
			}
		} else if (__atomic_load_n(&ctx->gyro_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->gyro_low && ind.suid_high == ctx->gyro_high) {
			int32_t mrads[3];
			mrads[0] = vissc_float_bits_to_milli(ind.sample_bits[0]);
			mrads[1] = vissc_float_bits_to_milli(ind.sample_bits[1]);
			mrads[2] = vissc_float_bits_to_milli(ind.sample_bits[2]);

			lck_spin_lock(&shown_lock);
			shown_rate[0] = ctx->last_gyro_mrads[0] = mrads[0];
			shown_rate[1] = ctx->last_gyro_mrads[1] = mrads[1];
			shown_rate[2] = ctx->last_gyro_mrads[2] = mrads[2];
			shown_rate_ok = true;
			lck_spin_unlock(&shown_lock);
			__atomic_fetch_add(&ctx->gyro_samples, 1u, __ATOMIC_RELAXED);
			if (give_darwin && give_motion && give_gyro) {
				__atomic_store_n(&gyro_for_darwin, 1, __ATOMIC_RELEASE);
				if (venice_iohid_active()) {
					venice_iohid_record(hakios_iohid_push_gyro(mrads[0], mrads[1], mrads[2], mach_absolute_time()));
				}
			}
		} else if (__atomic_load_n(&ctx->mag_found, __ATOMIC_ACQUIRE) &&
		    ind.suid_low == ctx->mag_low && ind.suid_high == ctx->mag_high) {
			int32_t mut[3];
			/* AK0991x orient in sm8950_ak991x_0.json is (+x, +y, +z) in microtesla. */
			mut[0] = vissc_float_bits_to_milli(ind.sample_bits[0]);
			mut[1] = vissc_float_bits_to_milli(ind.sample_bits[1]);
			mut[2] = vissc_float_bits_to_milli(ind.sample_bits[2]);

			lck_spin_lock(&shown_lock);
			shown_mag_mut[0] = ctx->last_mag_mut[0] = mut[0];
			shown_mag_mut[1] = ctx->last_mag_mut[1] = mut[1];
			shown_mag_mut[2] = ctx->last_mag_mut[2] = mut[2];
			lck_spin_unlock(&shown_lock);
			__atomic_fetch_add(&ctx->mag_samples, 1u, __ATOMIC_RELAXED);
			__atomic_fetch_add(&mag_samples_sc, 1u, __ATOMIC_RELAXED);
			if (give_mag) {
				__atomic_store_n(&mag_ready, 1, __ATOMIC_RELEASE);
				if (venice_iohid_active()) {
					/* 1 milli-uT == 1 nT (exact unit match with hakios_desc_mag); accuracy=0 (uncalibrated). */
					venice_iohid_record(hakios_iohid_push_mag(mut[0], mut[1], mut[2], 0, mach_absolute_time()));
				}
			}
		}
	}
}

static void
venice_ssc_qrtr_srv(void *context, bool arrived, uint32_t service, uint32_t ver, uint32_t instance,
    uint32_t node, uint32_t port)
{
	struct venice_ssc_qmi_ctx *ctx = (struct venice_ssc_qmi_ctx *)context;
	(void)ver;
	(void)instance;
	if (ctx != NULL && !arrived && service == VISSC_QMI_SERVICE &&
	    __atomic_load_n(&ctx->found, __ATOMIC_ACQUIRE) && node==ctx->node && port==ctx->port) {
		__atomic_store_n(&ctx->withdrawn, true, __ATOMIC_RELEASE);
		return;
	}
	if (ctx != NULL && arrived && service == VISSC_QMI_SERVICE && !__atomic_load_n(&ctx->found, __ATOMIC_ACQUIRE)) {
		ctx->node = node;
		ctx->port = port;
		__atomic_store_n(&ctx->found, true, __ATOMIC_RELEASE);
	}
}

/*
 * Bounded synchronous QMI SSC (service 400) lookup probe (imu_async=0, sensors>=2).
 */
static void
venice_imu_ssc_qmi_probe(const struct hakios_qrtr_ops *qrtr, bool adsp_live)
{
	struct venice_ssc_qmi_ctx ctx;
	struct hakios_qrtr_port *port;
	uint8_t frame[224];
	size_t flen;

	if (qrtr == NULL || qrtr->open == NULL || qrtr->lookup == NULL || qrtr->close == NULL) {
		say("VENICE-IMU: ssc_qmi=skipped(qrtr_down adsp_live=%u)\n", adsp_live ? 1u : 0u);
		return;
	}
	memset(&ctx, 0, sizeof(ctx));
	port = qrtr->open(venice_ssc_qrtr_rx, venice_ssc_qrtr_srv, &ctx);
	if (port == NULL) {
		say("VENICE-IMU: ssc_qmi=skipped(qrtr_no_port adsp_live=%u)\n", adsp_live ? 1u : 0u);
		return;
	}
	(void)qrtr->lookup(port, VISSC_QMI_SERVICE, 1u, 0u);
	for (unsigned ms = 0u; ms < 150u && !__atomic_load_n(&ctx.found, __ATOMIC_ACQUIRE); ms++) {
		wait_ms(1);
	}
	if (__atomic_load_n(&ctx.found, __ATOMIC_ACQUIRE) && qrtr->send != NULL) {
		flen = vissc_build_lookup(frame, sizeof(frame), 1u, "accel");
		if (flen > 0u && qrtr->send(port, ctx.node, ctx.port, frame, flen) == 0) {
			for (unsigned ms = 0u; ms < 150u && !__atomic_load_n(&ctx.rsp_ok, __ATOMIC_ACQUIRE); ms++) {
				wait_ms(1);
			}
		}
		flen = vissc_build_lookup(frame, sizeof(frame), 2u, "gyro");
		if (flen > 0u) {
			(void)qrtr->send(port, ctx.node, ctx.port, frame, flen);
			for (unsigned ms = 0u; ms < 50u && !__atomic_load_n(&ctx.gyro_found, __ATOMIC_ACQUIRE); ms++) {
				wait_ms(1);
			}
		}
	}
	qrtr->close(port);
	say("VENICE-IMU: ssc_qmi=(found=%u,node=%u,port=%u,rsp=%u,len=%u)\n",
	    ctx.found ? 1u : 0u, ctx.node, ctx.port, ctx.rsp_ok ? 1u : 0u, ctx.rsp_len);
}

/* The v64 ADSP supplies a static ops table. Once server 400 withdraws, keep
 * the old route closed even if the DSP publishes a new server on that port. */
static inline bool
ssc_route_live(const struct hakios_qrtr_ops *qrtr)
{
	return !__atomic_load_n(&g_venice_ssc.withdrawn, __ATOMIC_ACQUIRE) &&
	    hakios_adsp_qrtr() == qrtr;
}

static inline bool
ssc_request_allowed(const struct hakios_qrtr_ops *qrtr)
{
	return !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) && ssc_route_live(qrtr);
}

static void
venice_imu_ssc_thread(void *arg __unused, wait_result_t wr __unused)
{
	const struct hakios_qrtr_ops *qrtr = NULL;
	struct hakios_qrtr_port *port = NULL;
	uint8_t frame[224];
	size_t flen;
	uint16_t txn = 1u;
	bool accel_sub = false, gyro_sub = false, als_sub = false, prox_sub = false, mag_sub = false;
	bool baro_sub = false, pickup_sub = false, step_sub = false;
	bool als_stream_fallback_tried = false;
	uint32_t imu_rate_bits = venice_imu_odr_rate_bits(g_venice_ssc.odr_hz);
	uint32_t wait_limit = g_venice_ssc.wait_qrtr_ms;

	if (wait_limit == 0u) {
		wait_limit = 30000u;
	}
	for (uint32_t waited = 0u; waited < wait_limit && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST); waited += 100u) {
		qrtr = hakios_adsp_qrtr();
		if (qrtr != NULL && qrtr->open != NULL && qrtr->lookup != NULL &&
		    qrtr->send != NULL && qrtr->close != NULL) {
			break;
		}
		wait_ms(100);
	}
	if (__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) || qrtr == NULL || qrtr->open == NULL) {
		say("VENICE-IMU-SSC: qrtr=timeout(leaving=%u)\n", __atomic_load_n(&leaving, __ATOMIC_SEQ_CST) ? 1u : 0u);
		goto out;
	}
	port = qrtr->open(venice_ssc_qrtr_rx, venice_ssc_qrtr_srv, &g_venice_ssc);
	if (port == NULL) {
		say("VENICE-IMU-SSC: qrtr=no_port\n");
		goto out;
	}
	(void)qrtr->lookup(port, VISSC_QMI_SERVICE, 1u, 0u);
	for (unsigned ms = 0u; ms < 10000u && !__atomic_load_n(&g_venice_ssc.found, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST); ms += 20u) {
		wait_ms(20);
	}
	if (!__atomic_load_n(&g_venice_ssc.found, __ATOMIC_ACQUIRE) || __atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		say("VENICE-IMU-SSC: qrtr=up svc400=not_found\n");
		goto close_out;
	}
	flen = vissc_build_lookup(frame, sizeof(frame), txn++, "accel");
	if (flen > 0u && ssc_request_allowed(qrtr)) {
		(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
	}
	flen = vissc_build_lookup(frame, sizeof(frame), txn++, "gyro");
	if (flen > 0u && ssc_request_allowed(qrtr)) {
		(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
	}
	flen = vissc_build_lookup(frame, sizeof(frame), txn++, "resampler");
	if (flen > 0u && ssc_request_allowed(qrtr)) {
		(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
	}
	if (give_als) {
		flen = vissc_build_lookup(frame, sizeof(frame), txn++, "ambient_light");
		if (flen > 0u && ssc_request_allowed(qrtr)) {
			(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
		}
	}
	if (give_prox) {
		flen = vissc_build_lookup(frame, sizeof(frame), txn++, "proximity");
		if (flen > 0u && ssc_request_allowed(qrtr)) {
			(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
		}
	}
	if (give_mag) {
		flen = vissc_build_lookup(frame, sizeof(frame), txn++, "mag");
		if (flen > 0u && ssc_request_allowed(qrtr)) {
			(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
		}
	}
	if (give_baro) {
		flen = vissc_build_lookup(frame, sizeof(frame), txn++, "pressure");
		if (flen > 0u && ssc_request_allowed(qrtr)) {
			(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
		}
	}
	if (give_pickup) {
		flen = vissc_build_lookup(frame, sizeof(frame), txn++, VENICE_PICKUP_TYPE);
		if (flen > 0u && ssc_request_allowed(qrtr)) {
			(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
		}
	}
	if (give_step) {
		flen = vissc_build_lookup(frame, sizeof(frame), txn++, VENICE_STEP_COUNTER_TYPE);
		if (flen > 0u && ssc_request_allowed(qrtr)) {
			(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
		}
	}
	for (unsigned ms = 0u; ms < 2000u && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST); ms += 20u) {
		if (!ssc_request_allowed(qrtr)) goto close_out;
		bool core_done = __atomic_load_n(&g_venice_ssc.accel_found, __ATOMIC_ACQUIRE) &&
		    __atomic_load_n(&g_venice_ssc.gyro_found, __ATOMIC_ACQUIRE) &&
		    __atomic_load_n(&g_venice_ssc.resamp_found, __ATOMIC_ACQUIRE);
		bool ext_done = (!give_als || __atomic_load_n(&g_venice_ssc.als_found, __ATOMIC_ACQUIRE)) &&
		    (!give_prox || __atomic_load_n(&g_venice_ssc.prox_found, __ATOMIC_ACQUIRE)) &&
		    (!give_mag || __atomic_load_n(&g_venice_ssc.mag_found, __ATOMIC_ACQUIRE)) &&
		    (!give_baro || __atomic_load_n(&g_venice_ssc.baro_found, __ATOMIC_ACQUIRE)) &&
		    (!give_pickup || __atomic_load_n(&g_venice_ssc.pickup_found, __ATOMIC_ACQUIRE)) &&
		    (!give_step || __atomic_load_n(&g_venice_ssc.step_found, __ATOMIC_ACQUIRE));
		if (core_done && ext_done) {
			break;
		}
		wait_ms(20);
	}
	/* The one-shot SUID request does not subscribe to registry updates.
	 * Retain v5's initial 2 s window. Retry only when software resampling
	 * answered but both motion devices were absent. No new stream type. */
	if (g_venice_ssc.stream_en && g_venice_ssc.mode >= 2u &&
	    !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) &&
	    __atomic_load_n(&g_venice_ssc.resamp_found, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&g_venice_ssc.accel_found, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&g_venice_ssc.gyro_found, __ATOMIC_ACQUIRE)) {
		static const unsigned windows_ms[] = {1000u, 2000u, 3000u, 2000u};
		const struct { const char *name; bool *found; bool enabled; } wanted[] = {
			{"accel", &g_venice_ssc.accel_found, true},
			{"gyro", &g_venice_ssc.gyro_found, true},
			{"ambient_light", &g_venice_ssc.als_found, give_als != 0},
			{"proximity", &g_venice_ssc.prox_found, give_prox != 0},
			{"mag", &g_venice_ssc.mag_found, give_mag != 0},
			{"pressure", &g_venice_ssc.baro_found, give_baro != 0},
			{VENICE_PICKUP_TYPE, &g_venice_ssc.pickup_found, give_pickup != 0},
			{VENICE_STEP_COUNTER_TYPE, &g_venice_ssc.step_found, give_step != 0}
		};
		for (unsigned round=0; round<sizeof(windows_ms)/sizeof(windows_ms[0]); round++) {
			unsigned issued = 0, lookup_errors = 0, settled = 0;
			for (unsigned i=0; i<sizeof(wanted)/sizeof(wanted[0]); i++) {
				if (!wanted[i].enabled || __atomic_load_n(wanted[i].found, __ATOMIC_ACQUIRE))
					continue;
				if (!ssc_request_allowed(qrtr))
					goto close_out;
				flen=vissc_build_lookup(frame,sizeof(frame),txn++,wanted[i].name);
				if (flen==0 || qrtr->send(port,g_venice_ssc.node,g_venice_ssc.port,frame,flen)!=0)
					lookup_errors++;
				else issued++;
			}
			say("VENICE-IMU-DISCOVERY: round=%u sent=%u failed=%u\n",round + 1, issued, lookup_errors);
			for (unsigned elapsed=0; elapsed<windows_ms[round]; elapsed+=20u) {
				if (!ssc_request_allowed(qrtr))
					goto close_out;
				if (__atomic_load_n(&g_venice_ssc.accel_found, __ATOMIC_ACQUIRE) &&
				    __atomic_load_n(&g_venice_ssc.gyro_found, __ATOMIC_ACQUIRE)) {
					if (settled>=240u) break;
					settled+=20u;
				}
				wait_ms(20);
			}
			if (__atomic_load_n(&g_venice_ssc.accel_found, __ATOMIC_ACQUIRE) &&
			    __atomic_load_n(&g_venice_ssc.gyro_found, __ATOMIC_ACQUIRE))
				break;
		}
	}
	if (!ssc_request_allowed(qrtr))
		goto close_out;
	say("VENICE-IMU-SSC: qrtr=up node=%u port=%u hz=%u rsp=%u ind=%u accel=(%u,0x%016llx,0x%016llx) gyro=(%u,0x%016llx,0x%016llx) resamp=(%u,0x%016llx,0x%016llx)\n",
	    g_venice_ssc.node, g_venice_ssc.port, g_venice_ssc.odr_hz,
	    __atomic_load_n(&g_venice_ssc.rsp_cnt, __ATOMIC_RELAXED),
	    __atomic_load_n(&g_venice_ssc.ind_cnt, __ATOMIC_RELAXED),
	    __atomic_load_n(&g_venice_ssc.accel_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.accel_low, (unsigned long long)g_venice_ssc.accel_high,
	    __atomic_load_n(&g_venice_ssc.gyro_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.gyro_low, (unsigned long long)g_venice_ssc.gyro_high,
	    __atomic_load_n(&g_venice_ssc.resamp_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.resamp_low, (unsigned long long)g_venice_ssc.resamp_high);
	say("VENICE-IMU-SSC-EXT: als=(en=%u,found=%u,rear=%u,0x%016llx,0x%016llx) prox=(en=%u,found=%u,0x%016llx,0x%016llx) mag=(en=%u,found=%u,0x%016llx,0x%016llx)\n",
	    give_als ? 1u : 0u, __atomic_load_n(&g_venice_ssc.als_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    __atomic_load_n(&g_venice_ssc.als_rear_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.als_low, (unsigned long long)g_venice_ssc.als_high,
	    give_prox ? 1u : 0u, __atomic_load_n(&g_venice_ssc.prox_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.prox_low, (unsigned long long)g_venice_ssc.prox_high,
	    give_mag ? 1u : 0u, __atomic_load_n(&g_venice_ssc.mag_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.mag_low, (unsigned long long)g_venice_ssc.mag_high);
	say("VENICE-IMU-SSC-ECO: baro=(en=%u,found=%u,0x%016llx,0x%016llx) pickup=(en=%u,found=%u,0x%016llx,0x%016llx) step=(en=%u,found=%u,0x%016llx,0x%016llx)\n",
	    give_baro ? 1u : 0u, __atomic_load_n(&g_venice_ssc.baro_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.baro_low, (unsigned long long)g_venice_ssc.baro_high,
	    give_pickup ? 1u : 0u, __atomic_load_n(&g_venice_ssc.pickup_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.pickup_low, (unsigned long long)g_venice_ssc.pickup_high,
	    give_step ? 1u : 0u, __atomic_load_n(&g_venice_ssc.step_found, __ATOMIC_ACQUIRE) ? 1u : 0u,
	    (unsigned long long)g_venice_ssc.step_low, (unsigned long long)g_venice_ssc.step_high);
	{
		uint32_t nlog = __atomic_load_n(&g_venice_ssc.pkt_cnt, __ATOMIC_ACQUIRE);
		if (nlog > VENICE_IMU_PKT_LOG_MAX) {
			nlog = VENICE_IMU_PKT_LOG_MAX;
		}
		for (uint32_t i = 0u; i < nlog; i++) {
			char hbuf[VENICE_IMU_PKT_SNAP_SZ * 2u + 1u];
			venice_imu_fmt_hex(g_venice_ssc.pkt_hex[i], g_venice_ssc.pkt_len[i], hbuf, sizeof(hbuf));
			say("VENICE-IMU-PKT: idx=%u fl=0x%02x msg=0x%04x ev=%u len=%u hex=%s\n",
			    i, (unsigned)g_venice_ssc.pkt_fl[i], (unsigned)g_venice_ssc.pkt_qmi[i],
			    g_venice_ssc.pkt_ev[i], g_venice_ssc.pkt_len[i], hbuf);
		}
	}

	if (g_venice_ssc.stream_en && !__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
		if (__atomic_load_n(&g_venice_ssc.accel_found, __ATOMIC_ACQUIRE)) {
			flen = vissc_build_stream(frame, sizeof(frame), txn++,
			    g_venice_ssc.accel_low, g_venice_ssc.accel_high, imu_rate_bits);
			if (flen > 0u && ssc_request_allowed(qrtr) && qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
				accel_sub = true;
			}
		}
		if (__atomic_load_n(&g_venice_ssc.gyro_found, __ATOMIC_ACQUIRE)) {
			flen = vissc_build_stream(frame, sizeof(frame), txn++,
			    g_venice_ssc.gyro_low, g_venice_ssc.gyro_high, imu_rate_bits);
			if (flen > 0u && ssc_request_allowed(qrtr) && qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
				gyro_sub = true;
			}
		}
		if (give_als && __atomic_load_n(&g_venice_ssc.als_found, __ATOMIC_ACQUIRE)) {
			/* TCS3760/TCS3425 advertises stream_type=1 (ON_CHANGE) in ev=768 f8 (confirmed in
			 * r1001..r1068). Default uses on-change (514) with 2 s silent fallback to 2 Hz (513);
			 * opt-in als_stream_hz=1..10 requests periodic stream (513) directly. */
			if (give_als_stream_hz > 0u) {
				flen = vissc_build_stream(frame, sizeof(frame), txn++,
				    g_venice_ssc.als_low, g_venice_ssc.als_high, vissc_als_rate_bits(give_als_stream_hz));
			} else {
				flen = vissc_build_on_change(frame, sizeof(frame), txn++,
				    g_venice_ssc.als_low, g_venice_ssc.als_high);
			}
			if (flen > 0u && ssc_request_allowed(qrtr) && qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
				als_sub = true;
			}
		}
		if (give_prox && __atomic_load_n(&g_venice_ssc.prox_found, __ATOMIC_ACQUIRE)) {
			flen = vissc_build_on_change(frame, sizeof(frame), txn++,
			    g_venice_ssc.prox_low, g_venice_ssc.prox_high);
			if (flen > 0u && ssc_request_allowed(qrtr) && qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
				prox_sub = true;
			}
		}
		if (give_mag && __atomic_load_n(&g_venice_ssc.mag_found, __ATOMIC_ACQUIRE)) {
			flen = vissc_build_stream(frame, sizeof(frame), txn++,
			    g_venice_ssc.mag_low, g_venice_ssc.mag_high, VISSC_RATE_10_HZ_BITS);
			if (flen > 0u && ssc_request_allowed(qrtr) && qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
				mag_sub = true;
			}
		}
		if (give_baro && __atomic_load_n(&g_venice_ssc.baro_found, __ATOMIC_ACQUIRE)) {
			/* Bosch BMP5 barometer at low-power 1 Hz stream; skipped gracefully if send fails. */
			flen = vissc_build_stream(frame, sizeof(frame), txn++,
			    g_venice_ssc.baro_low, g_venice_ssc.baro_high, VISSC_RATE_1_HZ_BITS);
			if (flen > 0u && ssc_request_allowed(qrtr) && qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
				baro_sub = true;
			}
		}
		if (give_pickup && __atomic_load_n(&g_venice_ssc.pickup_found, __ATOMIC_ACQUIRE)) {
			flen = vissc_build_on_change(frame, sizeof(frame), txn++,
			    g_venice_ssc.pickup_low, g_venice_ssc.pickup_high);
			if (flen > 0u && ssc_request_allowed(qrtr) && qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
				pickup_sub = true;
			}
		}
		if (give_step && __atomic_load_n(&g_venice_ssc.step_found, __ATOMIC_ACQUIRE)) {
			flen = vissc_build_on_change(frame, sizeof(frame), txn++,
			    g_venice_ssc.step_low, g_venice_ssc.step_high);
			if (flen > 0u && ssc_request_allowed(qrtr) && qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
				step_sub = true;
			}
		}
		uint32_t logged_once = 0u, ext_logged_mask = 0u, ticks = 0u;
		bool pm_is_off = false, pickup_was_suppressed = false;
		uint32_t pm_seen_seq = __atomic_load_n(&g_imu_pm_seq, __ATOMIC_ACQUIRE);
		while (ssc_request_allowed(qrtr) &&
		    (accel_sub || gyro_sub || als_sub || prox_sub || mag_sub || baro_sub || pickup_sub || step_sub)) {
			uint32_t sleep_ms_cur = pm_is_off ? 200u : 20u;
			if (!__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
				assert_wait_timeout(&g_imu_wait_evt, THREAD_UNINT, sleep_ms_cur, NSEC_PER_MSEC);
				if (__atomic_load_n(&leaving, __ATOMIC_SEQ_CST) ||
				    __atomic_load_n(&g_imu_pm_seq, __ATOMIC_ACQUIRE) != pm_seen_seq) {
					clear_wait(current_thread(), THREAD_AWAKENED);
				} else {
					(void)thread_block(THREAD_CONTINUE_NULL);
				}
			}
			if (!ssc_request_allowed(qrtr)) break;
			uint32_t cur_seq = __atomic_load_n(&g_imu_pm_seq, __ATOMIC_ACQUIRE);
			if (cur_seq != pm_seen_seq) {
				pm_seen_seq = cur_seq;
				bool want_off = (__atomic_load_n(&g_imu_screen_off, __ATOMIC_ACQUIRE) != 0u);
				bool keep_rtw = (__atomic_load_n(&g_imu_keep_rtw, __ATOMIC_ACQUIRE) != 0u);
				if (want_off && !pm_is_off) {
					pm_is_off = true;
					/* Throttle accel to 1 Hz; disable power-hungry gyro/mag/baro while screen is off. */
					if (accel_sub && ssc_request_allowed(qrtr)) {
						flen = vissc_build_stream(frame, sizeof(frame), txn++,
						    g_venice_ssc.accel_low, g_venice_ssc.accel_high, VISSC_RATE_1_HZ_BITS);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
					}
					if (gyro_sub && ssc_request_allowed(qrtr)) {
						flen = vissc_build_disable(frame, sizeof(frame), txn++,
						    g_venice_ssc.gyro_low, g_venice_ssc.gyro_high);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
					}
					if (mag_sub && ssc_request_allowed(qrtr)) {
						flen = vissc_build_disable(frame, sizeof(frame), txn++,
						    g_venice_ssc.mag_low, g_venice_ssc.mag_high);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
					}
					if (baro_sub && ssc_request_allowed(qrtr)) {
						flen = vissc_build_disable(frame, sizeof(frame), txn++,
						    g_venice_ssc.baro_low, g_venice_ssc.baro_high);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
					}
					if (pickup_sub) {
						if (keep_rtw) {
							__atomic_fetch_add(&g_imu_pm_pickup_kept, 1u, __ATOMIC_RELAXED);
							pickup_was_suppressed = false;
						} else if (ssc_request_allowed(qrtr)) {
							flen = vissc_build_disable(frame, sizeof(frame), txn++,
							    g_venice_ssc.pickup_low, g_venice_ssc.pickup_high);
							if (flen > 0u) {
								(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
								pickup_was_suppressed = true;
							}
						}
					}
					__atomic_fetch_add(&g_imu_pm_off_cnt, 1u, __ATOMIC_RELAXED);
					say("VENICE-IMU-PM: screen_off=1 accel=1hz gyro=off mag=off baro=off pickup_kept=%u\n",
					    (pickup_sub && keep_rtw) ? 1u : 0u);
				} else if (!want_off && pm_is_off) {
					pm_is_off = false;
					if (accel_sub && ssc_request_allowed(qrtr)) {
						flen = vissc_build_stream(frame, sizeof(frame), txn++,
						    g_venice_ssc.accel_low, g_venice_ssc.accel_high, imu_rate_bits);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
					}
					if (gyro_sub && ssc_request_allowed(qrtr)) {
						flen = vissc_build_stream(frame, sizeof(frame), txn++,
						    g_venice_ssc.gyro_low, g_venice_ssc.gyro_high, imu_rate_bits);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
					}
					if (mag_sub && ssc_request_allowed(qrtr)) {
						flen = vissc_build_stream(frame, sizeof(frame), txn++,
						    g_venice_ssc.mag_low, g_venice_ssc.mag_high, VISSC_RATE_10_HZ_BITS);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
					}
					if (baro_sub && ssc_request_allowed(qrtr)) {
						flen = vissc_build_stream(frame, sizeof(frame), txn++,
						    g_venice_ssc.baro_low, g_venice_ssc.baro_high, VISSC_RATE_1_HZ_BITS);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
					}
					if (pickup_was_suppressed && give_pickup && ssc_request_allowed(qrtr)) {
						flen = vissc_build_on_change(frame, sizeof(frame), txn++,
						    g_venice_ssc.pickup_low, g_venice_ssc.pickup_high);
						if (flen > 0u) {
							(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
						}
						pickup_was_suppressed = false;
					}
					__atomic_fetch_add(&g_imu_pm_wake_cnt, 1u, __ATOMIC_RELAXED);
					say("VENICE-IMU-PM: screen_off=0 restored_hz=%u\n", g_venice_ssc.odr_hz);
				}
			}
			ticks++;
			if (als_sub && give_als_stream_hz == 0u && !als_stream_fallback_tried && ticks >= 100u &&
			    __atomic_load_n(&g_venice_ssc.als_samples, __ATOMIC_RELAXED) == 0u &&
			    ssc_request_allowed(qrtr)) {
				als_stream_fallback_tried = true;
				flen = vissc_build_stream(frame, sizeof(frame), txn++,
				    g_venice_ssc.als_low, g_venice_ssc.als_high, VISSC_RATE_2_HZ_BITS);
				if (flen > 0u && ssc_request_allowed(qrtr)) {
					if (qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen) == 0) {
						__atomic_store_n(&v_als_hz, 2u, __ATOMIC_RELEASE);
					}
					say("VENICE-IMU-SSC-EXT: als=on_change_silent fallback=stream_2hz\n");
				}
			}
			uint32_t seen_mask = __atomic_load_n(&g_venice_ssc.ext_pkt_seen, __ATOMIC_ACQUIRE);
			for (int s = 0; s < (int)VENICE_IMU_EXT_SLOTS; s++) {
				uint32_t bit = 1u << (unsigned)s;
				if ((seen_mask & bit) != 0u && (ext_logged_mask & bit) == 0u) {
					char hbuf[VENICE_IMU_PKT_SNAP_SZ * 2u + 1u];
					static const char *const snames[VENICE_IMU_EXT_SLOTS] = { "als", "prox", "mag", "baro", "pickup", "step" };
					venice_imu_fmt_hex(g_venice_ssc.ext_pkt_hex[s], g_venice_ssc.ext_pkt_len[s],
					    hbuf, sizeof(hbuf));
					say("VENICE-IMU-EXT-PKT: sensor=%s fl=0x%02x msg=0x%04x ev=%u len=%u hex=%s\n",
					    snames[s], (unsigned)g_venice_ssc.ext_pkt_fl[s],
					    (unsigned)g_venice_ssc.ext_pkt_qmi[s], g_venice_ssc.ext_pkt_ev[s],
					    g_venice_ssc.ext_pkt_len[s], hbuf);
					ext_logged_mask |= bit;
				}
			}
			uint32_t na = __atomic_load_n(&g_venice_ssc.accel_samples, __ATOMIC_RELAXED);
			uint32_t ng = __atomic_load_n(&g_venice_ssc.gyro_samples, __ATOMIC_RELAXED);
			uint32_t nl = __atomic_load_n(&g_venice_ssc.als_samples, __ATOMIC_RELAXED);
			uint32_t np = __atomic_load_n(&g_venice_ssc.prox_samples, __ATOMIC_RELAXED);
			uint32_t nm = __atomic_load_n(&g_venice_ssc.mag_samples, __ATOMIC_RELAXED);
			uint32_t nb = __atomic_load_n(&g_venice_ssc.baro_samples, __ATOMIC_RELAXED);
			uint32_t nk = __atomic_load_n(&g_venice_ssc.pickup_samples, __ATOMIC_RELAXED);
			uint32_t ns = __atomic_load_n(&g_venice_ssc.step_samples, __ATOMIC_RELAXED);
			if ((logged_once == 0u && (na > 0u || ng > 0u)) || (ticks % 500u == 0u)) {
				int32_t amg[3], gmr[3], mut[3];
				lck_spin_lock(&shown_lock);
				amg[0] = g_venice_ssc.last_accel_mg[0];
				amg[1] = g_venice_ssc.last_accel_mg[1];
				amg[2] = g_venice_ssc.last_accel_mg[2];
				gmr[0] = g_venice_ssc.last_gyro_mrads[0];
				gmr[1] = g_venice_ssc.last_gyro_mrads[1];
				gmr[2] = g_venice_ssc.last_gyro_mrads[2];
				mut[0] = g_venice_ssc.last_mag_mut[0];
				mut[1] = g_venice_ssc.last_mag_mut[1];
				mut[2] = g_venice_ssc.last_mag_mut[2];
				lck_spin_unlock(&shown_lock);
				say("VENICE-IMU: accel=(%d,%d,%d)mg gyro=(%d,%d,%d)mrads orient=%d samples=(a=%u,g=%u) ind=%u\n",
				    amg[0], amg[1], amg[2], gmr[0], gmr[1], gmr[2],
				    (int)shown_orientation, na, ng,
				    __atomic_load_n(&g_venice_ssc.ind_cnt, __ATOMIC_RELAXED));
				if (nl > 0u || np > 0u || nm > 0u) {
					say("VENICE-SENSORS-EXT: als=(r=%d,mlux=%d,n=%u,st=%d) prox=(r=%d,near=%d,n=%u) mag=(r=%d,%d,%d,%d,n=%u)\n",
					    __atomic_load_n(&als_ready, __ATOMIC_ACQUIRE),
					    __atomic_load_n(&g_venice_ssc.last_als_mlux, __ATOMIC_ACQUIRE), nl,
					    __atomic_load_n(&als_stream_type, __ATOMIC_ACQUIRE),
					    __atomic_load_n(&prox_ready, __ATOMIC_ACQUIRE),
					    __atomic_load_n(&g_venice_ssc.last_prox_near, __ATOMIC_ACQUIRE), np,
					    __atomic_load_n(&mag_ready, __ATOMIC_ACQUIRE), mut[0], mut[1], mut[2], nm);
				}
				if (nb > 0u || nk > 0u || ns > 0u) {
					say("VENICE-SENSORS-ECO: baro=(r=%d,mhpa=%d,t=%d,n=%u) pickup=(r=%d,n=%u) step=(r=%d,steps=%u,n=%u)\n",
					    __atomic_load_n(&baro_ready, __ATOMIC_ACQUIRE),
					    __atomic_load_n(&g_venice_ssc.last_baro_mhpa, __ATOMIC_ACQUIRE),
					    __atomic_load_n(&g_venice_ssc.last_baro_temp_mc, __ATOMIC_ACQUIRE), nb,
					    __atomic_load_n(&pickup_ready, __ATOMIC_ACQUIRE), nk,
					    __atomic_load_n(&step_ready, __ATOMIC_ACQUIRE),
					    __atomic_load_n(&g_venice_ssc.last_step_count, __ATOMIC_ACQUIRE), ns);
				}
				if (logged_once == 0u) {
					say("VENICE-IMU-HID: ready hid=%d motion=%d gyro=%d orient=%d accel=(%d,%d,%d)mg gyro=(%d,%d,%d)mrads iohid=%d\n",
					    __atomic_load_n(&followed_for_darwin, __ATOMIC_ACQUIRE),
					    __atomic_load_n(&motion_for_darwin, __ATOMIC_ACQUIRE),
					    __atomic_load_n(&gyro_for_darwin, __ATOMIC_ACQUIRE),
					    (int)shown_orientation,
					    amg[0], amg[1], amg[2], gmr[0], gmr[1], gmr[2],
					    venice_iohid_active() ? 1 : 0);
				}
				logged_once = 1u;
			}
		}
		/* Cancellation is not a new request. Even on local quiesce, release each
		 * successful subscription once, while the original peer still exists. */
		if (ssc_route_live(qrtr)) {
			if (accel_sub) {
				flen = vissc_build_disable(frame, sizeof(frame), txn++, g_venice_ssc.accel_low, g_venice_ssc.accel_high);
				if (flen > 0u && ssc_route_live(qrtr)) {
					(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
				}
			}
			if (gyro_sub) {
				flen = vissc_build_disable(frame, sizeof(frame), txn++, g_venice_ssc.gyro_low, g_venice_ssc.gyro_high);
				if (flen > 0u && ssc_route_live(qrtr)) {
					(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
				}
			}
			if (als_sub) {
				flen = vissc_build_disable(frame, sizeof(frame), txn++, g_venice_ssc.als_low, g_venice_ssc.als_high);
				if (flen > 0u && ssc_route_live(qrtr)) {
					(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
				}
			}
			if (prox_sub) {
				flen = vissc_build_disable(frame, sizeof(frame), txn++, g_venice_ssc.prox_low, g_venice_ssc.prox_high);
				if (flen > 0u && ssc_route_live(qrtr)) {
					(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
				}
			}
			if (mag_sub) {
				flen = vissc_build_disable(frame, sizeof(frame), txn++, g_venice_ssc.mag_low, g_venice_ssc.mag_high);
				if (flen > 0u && ssc_route_live(qrtr)) {
					(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
				}
			}
			if (baro_sub) {
				flen = vissc_build_disable(frame, sizeof(frame), txn++, g_venice_ssc.baro_low, g_venice_ssc.baro_high);
				if (flen > 0u && ssc_route_live(qrtr)) {
					(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
				}
			}
			if (pickup_sub) {
				flen = vissc_build_disable(frame, sizeof(frame), txn++, g_venice_ssc.pickup_low, g_venice_ssc.pickup_high);
				if (flen > 0u && ssc_route_live(qrtr)) {
					(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
				}
			}
			if (step_sub) {
				flen = vissc_build_disable(frame, sizeof(frame), txn++, g_venice_ssc.step_low, g_venice_ssc.step_high);
				if (flen > 0u && ssc_route_live(qrtr)) {
					(void)qrtr->send(port, g_venice_ssc.node, g_venice_ssc.port, frame, flen);
				}
			}
		}
	}

close_out:
	__atomic_store_n(&v_als_enabled, false, __ATOMIC_RELEASE);
	/* The opened ops remain valid even after the channel closes. v64
	 * qrtr_close releases the local port and checks link state before sending. */
	qrtr->close(port);
	/* The port has no remaining callbacks. Only counters are logged. */
	if (give_als && g_venice_ssc.stream_en) {
		say("VENICE-ALS-BRIDGE: accepted=%u delivered=%u expired=%u order=%u no_ts=%u bad=%u quality0=%u quality_other=%u multiple=%u hz=%u\n",
		    v_als.accepted, v_als.delivered, v_als.expired, v_als.stale_order,
		    v_als.no_timestamp, v_als.bad_value,
		    v_als.no_quality, v_als.quality_other, v_als.multiple,
		    __atomic_load_n(&v_als_hz, __ATOMIC_ACQUIRE));
	}
out:
	__atomic_store_n(&v_als_enabled, false, __ATOMIC_RELEASE);
	__atomic_store_n(&g_venice_ssc.running, false, __ATOMIC_RELEASE);
	__atomic_store_n(&g_venice_ssc.active, false, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

#ifndef VM_WIMG_IO
#define VM_WIMG_IO 7
#endif

static vm_offset_t
venice_imu_map_unmappable(uint64_t phys, uint32_t size, unsigned int wimg,
    vm_offset_t *map_base_out, uint32_t *map_sz_out)
{
	uint64_t page_off = phys & (uint64_t)VENICE_IMU_XNU_PAGE_MASK;
	uint64_t aligned_pa = phys & ~(uint64_t)VENICE_IMU_XNU_PAGE_MASK;
	uint32_t aligned_sz = (uint32_t)((size + (uint32_t)page_off + VENICE_IMU_XNU_PAGE_MASK) & ~VENICE_IMU_XNU_PAGE_MASK);
	vm_offset_t base = ml_io_map_unmappable((vm_offset_t)aligned_pa, aligned_sz, wimg);

	if (base == 0u) {
		*map_base_out = 0u;
		*map_sz_out = 0u;
		return 0u;
	}
	*map_base_out = base;
	*map_sz_out = aligned_sz;
	return base + (vm_offset_t)page_off;
}

static void
venice_imu_unmap(vm_offset_t map_base, uint32_t map_sz)
{
	if (map_base != 0u && map_sz != 0u) {
		ml_io_unmap(map_base, map_sz);
	}
}

/*
 * SM8950 ("venice", Xiaomi 18 M261DB) strictly safe SSC/ADSP SensorHub
 * topology, HLOS-visible IPC probe, and optional QRTR/SSC lookup (sensors=2):
 *   - Stock ODM profile (sm8950_lsm6dsv_0.json): ST LSM6DSV (WHO_AM_I 0x70) on
 *     SSC QUP SE1 I3C (0x0a, I2C fallback 0x6a, DRI IRQ 184, 400..12500 kHz,
 *     20..500 Hz, orient -x,-y,+z), owned by adsp_pas@07000000 (gpi_sscqup@08104000).
 *   - Zero HLOS QUPv3 GENI IMU nodes exist on qupv3_id_1..4 or disabled hub.
 *   - Never maps TZ/clock-gated QDSP6SS (0x07000000), SSC QUP GSI (0x08104000),
 *     XPU/Hyp-locked ADSP PAS DRAM (0xa1380000..0xa7000000), unowned/disabled QUP SE MMIO,
 *     or IPCC_RECEIVED (+0x10).
 */
static void
venice_imu_probe(const struct hakios_board *b, uint32_t requested)
{
	struct venice_imu_topology topo = venice_imu_venice_topology();
	struct venice_imu_probe_status st;
	uint32_t smem_pa = b != NULL && b->ipc.smem != 0 ? b->ipc.smem : VENICE_IMU_SMEM_PHYS;
	uint32_t smem_sz = b != NULL && b->ipc.smem_size != 0 ? b->ipc.smem_size : VENICE_IMU_SMEM_SIZE;
	uint32_t cdb_pa = b != NULL && b->rpmh.cmd_db != 0 ? b->rpmh.cmd_db : VENICE_IMU_CMD_DB_PHYS;
	uint32_t cdb_sz = b != NULL && b->rpmh.cmd_db_size != 0 ? b->rpmh.cmd_db_size : VENICE_IMU_CMD_DB_SIZE;
	uint32_t qmp_pa = b != NULL && b->ipc.aoss != 0 ? b->ipc.aoss : VENICE_IMU_AOSS_QMP_PHYS;
	uint32_t ipcc_pa = b != NULL && b->ipc.ipcc != 0 ? b->ipc.ipcc : VENICE_IMU_IPCC_PHYS;
	const volatile uint8_t *cdb, *smem_va;
	vm_offset_t cdb_map_va = 0u, qmp_map_va = 0u, ipcc_map_va = 0u, smem_map_va = 0u;
	uint32_t cdb_map_sz = 0u, qmp_map_sz = 0u, ipcc_map_sz = 0u, smem_map_sz = 0u;
	vm_offset_t qmp_va = 0u, ipcc_va = 0u;
	uint32_t imu_qmp = 0u, sensors_qmp = 0u;
	const struct hakios_qrtr_ops *qrtr_ops;
	const char *bname = b != NULL && b->name != NULL ? b->name : topo.board;
	char qmp_str[64];

	memset(&st, 0, sizeof(st));
	st.mode = venice_imu_clamp_level(requested, true, &st.clamped);
	level = st.mode;
	(void)PE_parse_boot_argn("orientation_hid", &give_darwin, sizeof(give_darwin));
	(void)PE_parse_boot_argn("motion_hid", &give_motion, sizeof(give_motion));
	(void)PE_parse_boot_argn("gyro_hid", &give_gyro, sizeof(give_gyro));
	(void)PE_parse_boot_argn("als_hid", &give_als, sizeof(give_als));
	(void)PE_parse_boot_argn("prox_hid", &give_prox, sizeof(give_prox));
	(void)PE_parse_boot_argn("mag_hid", &give_mag, sizeof(give_mag));
	(void)PE_parse_boot_argn("baro_hid", &give_baro, sizeof(give_baro));
	(void)PE_parse_boot_argn("pickup_hid", &give_pickup, sizeof(give_pickup));
	(void)PE_parse_boot_argn("step_hid", &give_step, sizeof(give_step));
	(void)PE_parse_boot_argn("iohid_push", &give_iohid, sizeof(give_iohid));
	(void)PE_parse_boot_argn("als_stream_hz", &give_als_stream_hz, sizeof(give_als_stream_hz));
	if (give_als_stream_hz > 10u) {
		give_als_stream_hz = 10u;
	}
	(void)PE_parse_boot_argn("venice_screen_sm", &screen_sm_en, sizeof(screen_sm_en));
	__atomic_store_n(&als_stream_type, -1, __ATOMIC_RELEASE);
	__atomic_store_n(&pickup_wake_sent, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&iohid_push_ok, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&iohid_push_err, 0u, __ATOMIC_RELEASE);
	{
		uint32_t imu_hz_req = 0u;
		bool has_hz = PE_parse_boot_argn("imu_hz", &imu_hz_req, sizeof(imu_hz_req));
		bool hz_fallback = false;
		uint32_t chosen_hz = venice_imu_select_odr_hz(has_hz, imu_hz_req, &hz_fallback);
		__atomic_store_n(&active_imu_hz, (int32_t)chosen_hz, __ATOMIC_RELEASE);
		if (hz_fallback) {
			say("imu: sm8950 (%s): unsupported imu_hz=%u ignored, using safe default %u Hz (allowed: 10, 50, 60)\n",
			    bname, imu_hz_req, chosen_hz);
		}
	}

	if (st.clamped) {
		say("imu: sm8950 (%s): imu=%u clamped to safe SSC probe mode=%u (no QUP MMIO or chip writes)\n",
		    bname, requested, st.mode);
	}

	cdb = (const volatile uint8_t *)venice_imu_map_unmappable(
	    cdb_pa, cdb_sz, VM_WIMG_WCOMB, &cdb_map_va, &cdb_map_sz);
	st.cmd_db_ok = venice_imu_eval_cmd_db(cdb, cdb_sz);
	venice_imu_unmap(cdb_map_va, cdb_map_sz);

	if ((PE_parse_boot_argn("imu_qmp", &imu_qmp, sizeof(imu_qmp)) && imu_qmp != 0u) ||
	    (PE_parse_boot_argn("sensors_qmp", &sensors_qmp, sizeof(sensors_qmp)) && sensors_qmp != 0u)) {
		st.qmp_queried = true;
		qmp_va = venice_imu_map_unmappable(
		    qmp_pa, VENICE_IMU_AOSS_QMP_SIZE, VM_WIMG_IO, &qmp_map_va, &qmp_map_sz);
		if (qmp_va != 0u) {
			st.qmp_magic = rd(qmp_va + VENICE_IMU_QMP_MAGIC_REG);
			st.qmp_ver = rd(qmp_va + VENICE_IMU_QMP_VERSION_REG);
			st.qmp_their_link = rd(qmp_va + VENICE_IMU_QMP_THEIR_LINK_REG);
			st.qmp_our_link = rd(qmp_va + VENICE_IMU_QMP_OUR_LINK_REG);
		}
		venice_imu_unmap(qmp_map_va, qmp_map_sz);
		snprintf(qmp_str, sizeof(qmp_str), "(magic=0x%08x,ver=%u,t=0x%x,o=0x%x)",
		    st.qmp_magic, st.qmp_ver, st.qmp_their_link, st.qmp_our_link);
	} else {
		snprintf(qmp_str, sizeof(qmp_str), "skip");
	}

	ipcc_va = venice_imu_map_unmappable(
	    ipcc_pa, VENICE_IMU_IPCC_SIZE, VM_WIMG_IO, &ipcc_map_va, &ipcc_map_sz);
	if (ipcc_va != 0u) {
		st.ipcc_ver = rd(ipcc_va + VENICE_IMU_IPCC_REG_VER);
	}
	venice_imu_unmap(ipcc_map_va, ipcc_map_sz);

	smem_va = (const volatile uint8_t *)venice_imu_map_unmappable(
	    smem_pa, smem_sz, VM_WIMG_WCOMB, &smem_map_va, &smem_map_sz);
	venice_imu_eval_smem(smem_va, smem_sz, &st.smem);
	venice_imu_unmap(smem_map_va, smem_map_sz);

	qrtr_ops = hakios_adsp_qrtr();

	say("VENICE-IMU: mode=%u board=%s chip=%s(wai=0x%02x) owner=%s hlos_qup_imu=%u(wraps=%u,hub_dis=%u) "
	    "ssc_se=%u(type=i3c,i3c=0x%02x,i2c=0x%02x,dri=%u,khz=%u..%u,odr=%u..%u,orient=%d,%d,%d)\n",
	    st.mode, bname, topo.chip_name, topo.who_am_i, topo.owner,
	    topo.hlos_imu_nodes, topo.hlos_qup_wrappers, topo.hlos_i2c_hub_disabled,
	    topo.ssc_bus_instance, topo.i3c_addr, topo.i2c_fallback_addr, topo.dri_irq,
	    topo.min_bus_khz, topo.max_bus_khz, topo.min_odr_hz, topo.max_odr_hz,
	    topo.orient_sign[0], topo.orient_sign[1], topo.orient_sign[2]);

	say("VENICE-IMU: pas=skip(xpu) cmd_db=%u qmp=%s ipcc_ver=0x%x "
	    "smem=(toc=%u,v=%u,n=%u,prt=%u,items=%u) smp2p=(in=%u,valid=%u,flags=0x%x,st=0x%x,out=%u,crash=%u%s%s) "
	    "glink=(ok=%u,desc=0x%x,tx=%u/%u@%u,rx=%u/%u@%u,unread=%u,peek=%s) qrtr=%u qup_mmio=skipped\n",
	    st.cmd_db_ok ? 1u : 0u,
	    qmp_str, st.ipcc_ver,
	    st.smem.toc_ok ? 1u : 0u, st.smem.toc_version, st.smem.toc_count,
	    st.smem.prt_ok ? 1u : 0u, st.smem.items_cnt,
	    st.smem.smp_in_ok ? 1u : 0u, st.smem.smp_in_valid, st.smem.smp_in_flags, st.smem.smp_in_state,
	    st.smem.smp_out_ok ? 1u : 0u, st.smem.crash_sz,
	    st.smem.crash_excerpt[0] != '\0' ? ":" : "", st.smem.crash_excerpt,
	    st.smem.glink_ok ? 1u : 0u, st.smem.glink_desc_at,
	    st.smem.glink_marks[0], st.smem.glink_marks[1], st.smem.glink_tx_sz,
	    st.smem.glink_marks[2], st.smem.glink_marks[3], st.smem.glink_rx_sz,
	    st.smem.glink_rx_unread, st.smem.glink_rx_peek, qrtr_ops != NULL ? 1u : 0u);

	{
		uint32_t imu_async = 1u, imu_stream = (st.mode >= 2u) ? 1u : 0u, wait_ms_arg = 30000u;
		thread_t ssc_thr;

		(void)PE_parse_boot_argn("imu_async", &imu_async, sizeof(imu_async));
		(void)PE_parse_boot_argn("imu_stream", &imu_stream, sizeof(imu_stream));
		(void)PE_parse_boot_argn("imu_wait_ms", &wait_ms_arg, sizeof(wait_ms_arg));
		if (imu_async == 0u) {
			if (st.mode >= 2u) {
				venice_imu_ssc_qmi_probe(qrtr_ops, st.smem.adsp_live);
			}
		} else {
			memset(&g_venice_ssc, 0, sizeof(g_venice_ssc));
	g_imu_screen_off = 0u;
	g_imu_keep_rtw = 1u;
	g_imu_pm_seq = 0u;
	g_imu_pm_off_cnt = 0u;
	g_imu_pm_wake_cnt = 0u;
	g_imu_pm_pickup_kept = 0u;
			g_venice_ssc.last_prox_near = -1;
			__atomic_store_n(&als_ready, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&als_lux, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&als_mlux, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&als_cct, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&als_samples_sc, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&prox_ready, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&prox_near, -1, __ATOMIC_RELEASE);
			__atomic_store_n(&prox_samples_sc, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&mag_ready, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&mag_samples_sc, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&baro_ready, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&baro_mhpa, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&baro_temp_mc, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&baro_samples_sc, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&pickup_ready, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&pickup_count_sc, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&step_ready, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&step_count_sc, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&step_samples_sc, 0u, __ATOMIC_RELEASE);
			sensors_accel_reset(&accel);
			g_venice_ssc.mode = st.mode;
			g_venice_ssc.odr_hz = (uint32_t)__atomic_load_n(&active_imu_hz, __ATOMIC_ACQUIRE);
			g_venice_ssc.stream_en = (imu_stream != 0u);
			g_venice_ssc.wait_qrtr_ms = wait_ms_arg;
			lck_spin_lock(&shown_lock);
			memset(&v_als, 0, sizeof(v_als));
			lck_spin_unlock(&shown_lock);
			__atomic_store_n(&v_als_hz, give_als_stream_hz, __ATOMIC_RELEASE);
			__atomic_store_n(&v_als_enabled, give_als && g_venice_ssc.stream_en &&
			    st.mode >= 2u && b != NULL && b->soc != NULL && b->name != NULL &&
			    strcmp(b->soc, "sm8950") == 0 && strcmp(b->name, "venice") == 0, __ATOMIC_RELEASE);
			__atomic_store_n(&g_venice_ssc.active, true, __ATOMIC_RELEASE);
			__atomic_store_n(&g_venice_ssc.running, true, __ATOMIC_RELEASE);
			if (kernel_thread_start(venice_imu_ssc_thread, NULL, &ssc_thr) == KERN_SUCCESS) {
				thread_deallocate(ssc_thr);
				(void)hakios_pm_register_imu_ops(&g_imu_pm_ops);
				say("VENICE-IMU-SSC: async=started mode=%u stream=%u hz=%u\n",
				    st.mode, g_venice_ssc.stream_en ? 1u : 0u, g_venice_ssc.odr_hz);
			} else {
				__atomic_store_n(&g_venice_ssc.running, false, __ATOMIC_RELEASE);
				__atomic_store_n(&g_venice_ssc.active, false, __ATOMIC_RELEASE);
			}
		}
	}
}

void
hakios_imu_init(void)
{
	const struct hakios_board *b;
	thread_t thread;
	int range;
	uint32_t sensors_arg = 0, imu_arg = 0;
	bool has_sensors, has_imu;
	uint32_t requested;

	/* boot-args sensors=N / imu=N: default 0 is a strict 100% no-op */
	has_sensors = PE_parse_boot_argn("sensors", &sensors_arg, sizeof(sensors_arg));
	has_imu = PE_parse_boot_argn("imu", &imu_arg, sizeof(imu_arg));
	if (!has_imu && venice_desktop_enabled()) {
		has_imu = true;
		imu_arg = 2u;
	}
	requested = venice_imu_select_mode(has_sensors, sensors_arg, has_imu, imu_arg);
	if (requested == 0) {
		level = 0;
		return;
	}
	b = hakios_board();
	for (unsigned i = 0; i < sizeof(chips) / sizeof(chips[0]); i++) {
		if (!hakios_board_has(chips[i].has)) {
			continue;
		}
		if (chip != NULL) {
			/* (tools/boards.py check refuses such a board: imu { } is one chip's) */
			say("imu: disabled: this board's board.dts lists both \"%s\" and \"%s\": a board has one motion sensor\n",
			    chip->feature, chips[i].feature);
			chip = NULL;
			level = 0;
			return;
		}
		chip = &chips[i];
	}
	if (chip == NULL) {
		if (venice_imu_is_sm8950(b != NULL ? b->soc : NULL)) {
			venice_imu_probe(b, requested);
			return;
		}
		/* the pins and the address are the board's: not on a board that does not say it has the chip on its own pins */
		say("imu: disabled: this board's board.dts lists no \"imu-lsm6dso\" nor \"imu-bmi160\"\n");
		level = 0;
		return;
	}
	level = requested;
	if (b->pins.tlmm == 0) {
		say("imu: disabled: the SoC file does not say where the pins are (pins { })\n");
		level = 0;
		return;
	}
	for (unsigned i = 0; i < 3; i++) {
		accel.mount.axis[i] = b->imu.axis[i];
		accel.mount.sign[i] = b->imu.sign[i];
	}
	range = chip->range(b->imu.full_scale);
	if (b->imu.sda == b->imu.scl || b->imu.address == 0 || range < 0 || !sensor_mount_ok(&accel.mount)) {
		say("imu: disabled: the board file does not say which pins the chip is on, its address, its range and how it is "
		    "turned (imu { })\n");
		level = 0;
		return;
	}
	full_scale = (uint8_t)range;
	accel.scale = (struct sensor_scale){ 1000, chip->counts_per_g(range) };
	sensors_accel_reset(&accel);
	i2c_bus.sda = PIN_SDA;
	i2c_bus.scl = PIN_SCL;
	if (level > 2) {
		level = 2;
	}
	/* boot-arg orientation_hid=0: followed and said, not given to Darwin (this file's head) */
	PE_parse_boot_argn("orientation_hid", &give_darwin, sizeof(give_darwin));
	/* boot-arg motion_hid=0: the samples not given to Darwin's motion stack (this file's head) */
	PE_parse_boot_argn("motion_hid", &give_motion, sizeof(give_motion));
	/* boot-arg gyro_hid=0: the gyroscope not switched on, its rates not given (this file's head) */
	PE_parse_boot_argn("gyro_hid", &give_gyro, sizeof(give_gyro));
	gyro_wanted = level >= 2 && give_darwin && give_motion && give_gyro;
	if (gyro_wanted && !sensor_gyro_mount(&accel.mount, &gyro_mount)) {
		say("imu: the gyroscope is not switched on: the board's mount (imu { }) is not a turn a chip's axes can have "
		    "(the accelerometer's, which turns its +1 g up into Darwin's -1 g, must be a mirror), so its rates could not be "
		    "put the right way round on Darwin's axes\n");
		gyro_wanted = false;
	}
	gyro_scale = sensor_gyro_scale(chip->gyro_udps_per_count(chip->gyro_range));
	if (kernel_thread_start(imu_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/*
 * At the run's end and on a panic's way out: the reading stopped, the bus at rest, the gyroscope and the accelerometer
 * powered down if they were switched on, the pins as they were found.
 */
void
hakios_imu_quiesce(void)
{
	unsigned clocks = 0;
	bool off, came_back;

	if (level == 0) {
		return;
	}
	if (chip == NULL) {
		if (__atomic_load_n(&g_venice_ssc.active, __ATOMIC_ACQUIRE)) {
			(void)hakios_pm_register_imu_ops(NULL);
			__atomic_store_n(&g_imu_screen_off, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
			thread_wakeup(&g_imu_wait_evt);
			__atomic_store_n(&gyro_for_darwin, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&followed_for_darwin, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&motion_for_darwin, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&als_ready, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&prox_ready, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&mag_ready, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&baro_ready, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&pickup_ready, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&step_ready, 0, __ATOMIC_SEQ_CST);
			for (unsigned i = 0u; i < 150u && __atomic_load_n(&g_venice_ssc.running, __ATOMIC_ACQUIRE); i++) {
				spin_us(1000);
			}
			bool stopped = !__atomic_load_n(&g_venice_ssc.running, __ATOMIC_ACQUIRE);
			say("VENICE-IMU-QUIESCE: ssc_active=1 stopped=%u accel_n=%u gyro_n=%u als_n=%u prox_n=%u mag_n=%u baro_n=%u pickup_n=%u step_n=%u ind=%u iohid_ok=%u iohid_err=%u wake=%u als_st=%d\n",
			    stopped ? 1u : 0u,
			    __atomic_load_n(&g_venice_ssc.accel_samples, __ATOMIC_RELAXED),
			    __atomic_load_n(&g_venice_ssc.gyro_samples, __ATOMIC_RELAXED),
			    __atomic_load_n(&g_venice_ssc.als_samples, __ATOMIC_RELAXED),
			    __atomic_load_n(&g_venice_ssc.prox_samples, __ATOMIC_RELAXED),
			    __atomic_load_n(&g_venice_ssc.mag_samples, __ATOMIC_RELAXED),
			    __atomic_load_n(&g_venice_ssc.baro_samples, __ATOMIC_RELAXED),
			    __atomic_load_n(&g_venice_ssc.pickup_samples, __ATOMIC_RELAXED),
			    __atomic_load_n(&g_venice_ssc.step_samples, __ATOMIC_RELAXED),
			    __atomic_load_n(&g_venice_ssc.ind_cnt, __ATOMIC_RELAXED),
			    __atomic_load_n(&iohid_push_ok, __ATOMIC_RELAXED),
			    __atomic_load_n(&iohid_push_err, __ATOMIC_RELAXED),
			    __atomic_load_n(&pickup_wake_sent, __ATOMIC_RELAXED),
			    __atomic_load_n(&als_stream_type, __ATOMIC_ACQUIRE));
			__atomic_store_n(&g_venice_ssc.active, false, __ATOMIC_RELEASE);
		}
		return;
	}
	if (tlmm == 0) {
		return;
	}
	__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
	__atomic_store_n(&gyro_for_darwin, 0, __ATOMIC_SEQ_CST);      /* (whether its thread gets that far or not) */
	__atomic_store_n(&followed_for_darwin, 0, __ATOMIC_SEQ_CST);
	__atomic_store_n(&motion_for_darwin, 0, __ATOMIC_SEQ_CST);
	for (unsigned i = 0; i < 100 && __atomic_load_n(&busy, __ATOMIC_SEQ_CST); i++) {
		wait_ms(1);             /* (the thread finishing what it reads: 100 ms at most, a stopped core's never ends) */
	}
	__atomic_store_n(&gyro_for_darwin, 0, __ATOMIC_SEQ_CST);      /* (again: a read that ended after the first might have said 1) */
	if (__atomic_load_n(&on_bus, __ATOMIC_SEQ_CST)) {
		/*
		 * the thread stopped in the middle of a transfer, or of taking the pins (a panic, its core stopped): ended, the
		 * pins as the run found them
		 */
		i2c_gpio_stop(&i2c_bus);
		bus_give_back();
	}
	if (!i2c_gpio_level(PIN_SDA) || !i2c_gpio_level(PIN_SCL)) {
		/*
		 * A chip cut off in the middle of a byte it was sending holds the data line down until it has sent it. Clocked
		 * free whether or not there is anything to power down: a look leaves the bus as it found it too, and whoever
		 * has the pins next finds it at rest.
		 */
		pins_record();
		came_back = i2c_gpio_unwedge(&i2c_bus, &clocks);
		bus_give_back();
		if (came_back) {
			say("imu: at the run's end: the bus came back after %u clocks\n", clocks);
		} else {
			say("imu: at the run's end: THE I2C BUS IS NOT AT REST (gpio%u reads %u, gpio%u reads %u)\n", PIN_SDA,
			    i2c_gpio_level(PIN_SDA), PIN_SCL, i2c_gpio_level(PIN_SCL));
		}
	}
	if (!switched_on) {
		return;
	}
	if (gyro_switched_on) {
		off = chip->gyro_off();
		say("imu: at the run's end: the gyroscope %s%s%s\n", off ? "is powered down (" : "COULD NOT BE POWERED DOWN",
		    off ? chip->gyro_off_is : "", off ? ")" : "");
	}
	off = chip->accel_off();
	say("imu: at the run's end: %u samples read, the orientation changed %u times; the accelerometer %s%s%s\n", samples, changes,
	    off ? "is powered down (" : "COULD NOT BE POWERED DOWN", off ? chip->accel_off_is : "", off ? ")" : "");
}

#ifdef HAKIOS_MMIO_TEST
void
hakios_imu_test_reset(void)
{
	tlmm = 0;
	level = 0;
	switched_on = false;
	gyro_switched_on = false;
	leaving = false;
	busy = false;
	on_bus = false;
	pins_found = false;
	memset(pins_found_cfg, 0, sizeof(pins_found_cfg));
	memset(pins_found_io, 0, sizeof(pins_found_io));
	failed = NULL;
	chip = NULL;
	full_scale = 0;
	gyro_wanted = false;
	bmi160_in_hand = 0;
	accel.mount = (struct sensor_mount){ { 0, 0, 0 }, { 0, 0, 0 } };
	accel.scale = (struct sensor_scale){ 0, 0 };
	sensors_accel_reset(&accel);
	shown_orientation = ORIENT_UNKNOWN;
	memset(shown_mg, 0, sizeof(shown_mg));
	shown_number = 0;
	shown_time = 0;
	samples = 0;
	changes = 0;
	give_darwin = 1;
	followed_for_darwin = 0;
	give_motion = 1;
	motion_for_darwin = 0;
	give_gyro = 1;
	gyro_for_darwin = 0;
	give_als = 1;
	give_prox = 1;
	give_mag = 1;
	give_baro = 1;
	give_pickup = 1;
	give_step = 1;
	give_iohid = 1;
	give_als_stream_hz = 0;
	screen_sm_en = 0;
	als_stream_type = -1;
	pickup_wake_sent = 0u;
	iohid_push_ok = 0u;
	iohid_push_err = 0u;
	active_imu_hz = 10;
	als_ready = 0;
	als_lux = 0;
	als_mlux = 0;
	als_cct = 0;
	als_samples_sc = 0;
	prox_ready = 0;
	prox_near = -1;
	prox_samples_sc = 0;
	mag_ready = 0;
	memset(shown_mag_mut, 0, sizeof(shown_mag_mut));
	mag_samples_sc = 0;
	baro_ready = 0;
	baro_mhpa = 0;
	baro_temp_mc = 0;
	baro_samples_sc = 0;
	pickup_ready = 0;
	pickup_count_sc = 0;
	step_ready = 0;
	step_count_sc = 0;
	step_samples_sc = 0;
	gyro_mount = (struct sensor_mount){ { 0, 0, 0 }, { 0, 0, 0 } };
	gyro_scale = (struct sensor_scale){ 0, 0 };
	memset(shown_rate, 0, sizeof(shown_rate));
	shown_rate_ok = false;
	gyro_reads = 0;
	gyro_same = 0;
	memset(gyro_last, 0, sizeof(gyro_last));
	gyro_live = false;
	gyro_stuck = false;
	memset(&g_venice_ssc, 0, sizeof(g_venice_ssc));
	g_imu_screen_off = 0u;
	g_imu_keep_rtw = 1u;
	g_imu_pm_seq = 0u;
	g_imu_pm_off_cnt = 0u;
	g_imu_pm_wake_cnt = 0u;
	g_imu_pm_pickup_kept = 0u;
}
#endif
