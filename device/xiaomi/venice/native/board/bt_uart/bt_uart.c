/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Qualcomm Bluetooth on a QUP GENI UART: power, the UART, H4 identification and, a level further, the controller
 * handed to Darwin (board/bt_host.c: bluetoothd's service, nodes, Skywalk channel and kernel control), H4
 * packets either way through the UART. Before it is handed over it is given the firmware bluetooth { } names, the
 * phone's own patch and configuration (board/bt_qca.h); without them it runs what its ROM has.
 * Wiring and resource names come from bluetooth { } and the SoC file. Register layouts and HCI
 * framing: Linux drivers/tty/serial/qcom_geni_serial.c, drivers/soc/qcom/qcom-geni-se.c,
 * drivers/pinctrl/qcom/pinctrl-spmi-gpio.c and drivers/bluetooth/btqca.{c,h}.
 * Inspect before powering; refuse a non-UART SE, a busy engine, or an unsupported PMIC arbiter.
 */
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include "venice_desktop_defaults.h"
#include <sys/board/bt.h>
#include <sys/board/input.h>
#include <sys/errno.h>

#include "kernel.h"
#include "board.h"
#include "mmio.h"
#include "time.h"
#include "log.h"
#include "cmd_db.h"
#include "spmi.h"
#include "bt_hci.h"
#include "bt_qca.h"
#include "qcom_cc.h"
#include "smmu.h"

void hakios_bt_uart_quiesce(void);
void hakios_bt_uart_init(void);

static vm_offset_t se, gcc, tlmm, wrapper, db, rsc_base, enable_read, enable_write;
static bool returning, enable_changed, uart_changed, pins_changed, rcg_changed;
static uint32_t rail[8], rf_clock, saved_rcg[5], saved_pins[5];
static struct hakios_cc gcc_cc = { .name = "gcc" };
static struct hakios_cc_journal gcc_votes;      /* the votes clocks_on() added: dropped at cleanup */
static unsigned rails_added;
static bool rf_added;
#define W (&hakios_board()->bluetooth)
#define HAKIOS_TLMM tlmm
#include "tlmm.h"

static volatile bool vbt_rpmh_leaving;

/* RPMh's shared polling helper must spin, never sleep, when the other cores have been stopped. */
static void
bt_wait_us(uint32_t us)
{
	if (returning || vbt_rpmh_leaving) {
		spin_us(us);
	} else {
		sleep_us(us);
	}
}
#define sleep_us bt_wait_us
#include "rpmh.h"
#undef sleep_us

#define SE(r) (se + (r))
#define RCG(r) (gcc + W->clock_source + (r))
#define VOTE (gcc + W->vote_register)
#define START (1u << 27)
#define M_DONE 1u
#define M_ERRORS 0x3300002eu  /* command failure, overrun, illegal command, command abort */
#define M_CANCELLED (1u << 4)
#define M_ABORTED (1u << 5)
#define S_ERRORS 0x3300002eu

static bool
rpmh_write(const uint32_t *address, const uint32_t *data, unsigned count)
{
	const char *problem;

	if (!returning) {
		hakios_rpmh_lock();
	}
	problem = hakios_rpmh_send_rsc(rsc_base, hakios_board()->rpmh.tcs_offset, address, data, count);
	if (!returning) {
		hakios_rpmh_unlock();
	}
	if (problem) {
		hakios_say("bt-uart: RPMh: %s\n", problem);
	}
	return problem == NULL;
}

static bool
pmic_write(uint8_t reg, uint8_t value)
{
	const char *problem;

	if (!returning) {
		hakios_spmi_lock();
	}
	problem = hakios_spmi_write(enable_write, reg, value);
	if (!returning) {
		hakios_spmi_unlock();
	}
	if (problem) {
		hakios_say("bt-uart: enable GPIO write %#x: %s\n", reg, problem);
	}
	return problem == NULL;
}

/* Every resource is resolved and type-checked before the first regulator vote. */
static bool
resources(void)
{
	const struct cmd_db_header *header = (const struct cmd_db_header *)db;

	if (!hakios_cmd_db_valid(header)) {
		hakios_say("bt-uart: invalid command database\n");
		return false;
	}
	for (unsigned i = 0; i <= W->supply_count; i++) {
		const char *name = i == W->supply_count ? W->rf_clock : W->supplies[i];
		uint32_t address = hakios_cmd_db_address(header, hakios_board()->rpmh.cmd_db_size, name);

		hakios_say("bt-uart: resource %s at %#x\n", name, address);
		if (!address || ((address >> 16) & 15) != 4) {
			hakios_say("bt-uart: resource is not VRM; stopping\n");
			return false;
		}
		if (i == W->supply_count) {
			rf_clock = address;
		} else {
			rail[i] = address;
		}
	}
	return true;
}

/* The engine's three clocks running (the halt registers bluetooth { } names: bit 31 is set while a clock is off) */
static bool
engine_clocked(void)
{
	for (unsigned i = 0; i < 3; i++) {
		if (rd(gcc + W->clocks[i]) & (1u << 31)) {
			return false;
		}
	}
	return true;
}

static bool engine_looked_at;

/* The engine's own registers, read only while it is clocked (a read of a block whose clock is off can hang the bus):
 * a UART's, at rest */
static bool
engine_ready(void)
{
	uint32_t revision = rd(SE(0x68));

	engine_looked_at = true;
	hakios_say("bt-uart: GENI_FW_REVISION_RO %#x (protocol %u), QUP HW version %#x\n",
	    revision, (revision >> 8) & 0xff, rd(wrapper + 4));
	if (((revision >> 8) & 0xff) != 2) {
		hakios_say("bt-uart: SE protocol is not UART (2); stopping\n");
		return false;
	}
	if ((rd(SE(0x40)) & 0x1001) || (rd(SE(0x64)) & 1) || (rd(SE(0x800)) & 0xfffffff)) {
		hakios_say("bt-uart: SE busy, TX FIFO not empty or FIFO interface disabled; stopping\n");
		return false;
	}
	return true;
}

static bool
inspect(void)
{
	struct hakios_spmi arb = { 0 };         /* (all of it set by hakios_spmi_map; a compiler that cannot see so is told) */
	bool mapped = hakios_spmi_map(&arb);
	static const uint8_t regs[] = { 0x05, 0x40, 0x41, 0x42, 0x44, 0x45, 0x46 };

	hakios_say("bt-uart: GCC votes %#x, halt %#x %#x %#x; RCG cmd %#x cfg %#x\n", rd(VOTE),
	    rd(gcc + W->clocks[0]), rd(gcc + W->clocks[1]), rd(gcc + W->clocks[2]), rd(RCG(0)), rd(RCG(4)));
	for (unsigned i = 0; i < 5; i++) {
		unsigned pin = i == 4 ? W->sw_ctrl : W->uart_pins[i];

		saved_pins[i] = rd(GPIO_CFG(pin));
		hakios_say("bt-uart: gpio%u cfg %#x level %u\n", pin, saved_pins[i], gpio_get(pin));
	}
	if (!engine_clocked()) {
		hakios_say("bt-uart: the serial engine's clocks are off: its registers are read once they are on, not before\n");
	} else if (!engine_ready()) {
		return false;
	}
	if (!mapped) {
		hakios_say("bt-uart: unsupported SPMI arbiter version %#x; stopping\n", arb.version);
		return false;
	}
	for (unsigned n = 0; n < arb.channels; n++) {
		if (SPMI_ID_OF(hakios_spmi_channel_map(&arb, n)) == W->enable_ppid &&
		    hakios_spmi_channel_owner(&arb, n) == arb.system) {
			enable_read = hakios_spmi_observer(&arb, n);
			enable_write = hakios_spmi_map_write(&arb, n);
			break;
		}
	}
	if (!enable_read || !enable_write) {
		hakios_say("bt-uart: no owned enable GPIO channel for PPID %#x\n", W->enable_ppid);
		return false;
	}
	for (unsigned i = 0; i < sizeof(regs); i++) {
		uint8_t value = 0;
		const char *problem;

		hakios_spmi_lock();
		problem = hakios_spmi_read(enable_read, regs[i], &value, 1);
		hakios_spmi_unlock();
		if (problem) {
			hakios_say("bt-uart: enable GPIO read: %s\n", problem);
			return false;
		}
		hakios_say("bt-uart: enable GPIO reg %#x = %#x\n", regs[i], value);
		/* Linux pinctrl-spmi-gpio: LV/MV GPIO subtypes 0x10..0x13. */
		if (i == 0 && (value < 0x10 || value > 0x13)) {
			hakios_say("bt-uart: enable GPIO is not LV/MV; stopping\n");
			return false;
		}
	}
	return resources();
}

static bool
power_on(void)
{
	for (unsigned i = 0; i < W->supply_count; i++) {
		uint32_t address[] = { rail[i], rail[i] + 4, rail[i] + 8 };
		uint32_t value[] = { W->supply_mv[i], 1, 7 };

		hakios_say("bt-uart: supply %s %u mV on\n", W->supplies[i], W->supply_mv[i]);
		/* Remember even an unacknowledged request: it may have reached the resource. */
		rails_added = i + 1;
		if (!rpmh_write(address, value, W->supplies[i][0] == 'L' ? 3 : 2)) {
			return false;
		}
	}
	uint32_t address = rf_clock + 4, value = 1;

	rf_added = true;
	hakios_say("bt-uart: RF clock %s on\n", W->rf_clock);
	if (!rpmh_write(&address, &value, 1)) {
		return false;
	}
	/* Controller power/reset timing from the vendor Bluetooth power sequence. */
	sleep_ms(5);
	enable_changed = true;
	hakios_say("bt-uart: BT_EN low for 10 ms\n");
	if (!pmic_write(0x44, 0) || !pmic_write(0x40, 1) || !pmic_write(0x46, 0x80)) {
		return false;
	}
	sleep_ms(10);
	if (!pmic_write(0x44, 0x80)) {
		return false;
	}
	hakios_say("bt-uart: BT_EN high\n");
	pins_changed = true;
	gpio_configure(W->sw_ctrl, 0, PULL_NONE, 2, false);
	for (unsigned i = 0; i < 200 && !gpio_get(W->sw_ctrl); i++) {
		sleep_ms(1);
	}
	hakios_say("bt-uart: sw-ctrl %s after wait (200 ms maximum)\n", gpio_get(W->sw_ctrl) ? "high" : "low");
	sleep_ms(100);
	return true;
}

static bool
wait_clear(vm_offset_t address, uint32_t mask, unsigned tries)
{
	for (unsigned i = 0; i < tries; i++) {
		if (!(rd(address) & mask)) {
			return true;
		}
		bt_wait_us(10);
	}
	return false;
}

static bool
clocks_on(void)
{
	uint32_t mask = 0;

	for (unsigned i = 0; i < 5; i++) {
		mask |= 1u << W->votes[i];
	}
	gcc_cc.base = gcc;
	(void)hakios_cc_votes_on(&gcc_votes, &gcc_cc, W->vote_register, mask, "qup");
	for (unsigned i = 0; i < 3; i++) {
		if (!wait_clear(gcc + W->clocks[i], 1u << 31, 1000)) {
			hakios_say("bt-uart: GCC clock %u stays off\n", i);
			return false;
		}
	}
	if (!wait_clear(RCG(0), 1, 500)) {
		hakios_say("bt-uart: RCG already busy\n");
		return false;
	}
	for (unsigned i = 0; i < 5; i++) {
		saved_rcg[i] = rd(RCG(4 * i));
	}
	rcg_changed = true;
	/* 300 MHz * 384/15625 = 7,372,800 Hz, HID=1 (undivided), dual-edge MND. */
	wr(RCG(8), 384);
	wr(RCG(12), (~(15625u - 384)) & 0xffff);
	wr(RCG(16), (~15625u) & 0xffff);
	wr(RCG(4), 1 | (6 << 8) | (2 << 12));
	wr(RCG(0), rd(RCG(0)) | 1);
	if (!wait_clear(RCG(0), 1, 500)) {
		hakios_say("bt-uart: RCG update timed out\n");
		return false;
	}
	hakios_say("bt-uart: GCC clocks on, SE source 7372800 Hz\n");
	return true;
}

static bool
uart_init(unsigned sampling, bool flow)
{
	uint32_t depth = (rd(SE(0xe24)) >> 16) & 0x3f;
	unsigned div = 7372800 / (115200 * sampling);

	if (depth < 4 || ((rd(SE(0xe24)) >> 24) & 0x3f) != 32) {
		hakios_say("bt-uart: unsupported TX FIFO geometry %#x\n", rd(SE(0xe24)));
		return false;
	}
	uint32_t rx_depth = (rd(SE(0xe28)) >> 16) & 0x3f;

	if (rx_depth < 4) {
		hakios_say("bt-uart: unsupported RX FIFO geometry\n");
		return false;
	}
	for (unsigned i = 0; i < 4; i++) {
		gpio_configure(W->uart_pins[i], W->uart_function, PULL_NONE, 2, false);
	}
	uart_changed = true;
	wr(SE(0xe18), 0);                 /* GSI events off, FIFO mode */
	wr(SE(0x618), 0xffffffff);
	wr(SE(0x648), 0xffffffff);
	wr(SE(0xc44), 0xffffffff);
	wr(SE(0xd44), 0xffffffff);
	wr(SE(0x28), rd(SE(0x28)) | 0x7f);
	wr(SE(0xe30), rd(SE(0xe30)) | 0xf);
	wr(SE(0x24), 0x7f);
	wr(SE(0x20), 1);
	wr(SE(0x258), rd(SE(0x258)) & ~1u);
	wr(SE(0x810), rx_depth - 3);
	wr(SE(0x814), rx_depth - 2);
	wr(SE(0x80c), 0);                 /* TX watermark */
	wr(SE(0xe1c), 0xf);
	wr(SE(0x614), 0x7fc0007f);
	wr(SE(0x644), 0x7fc0007f);
	wr(SE(0x22c), 0);
	wr(SE(0x25c), flow ? 0 : 2);      /* UART_CTS_MASK clear: hardware flow control; set: CTS ignored */
	wr(SE(0x268), 8);
	wr(SE(0x26c), 0);
	wr(SE(0x280), 0);
	wr(SE(0x28c), 8);
	wr(SE(0x294), 160);
	wr(SE(0x2a4), 0);
	wr(SE(0x2a8), 0);
	wr(SE(0x2ac), 0);
	/* Linux packing: start bits 7,15,23,31; direction=0, length=7, stop on entry 3. */
	wr(SE(0x260), 0x0007b8ee);
	wr(SE(0x264), 0x000fbeee);
	wr(SE(0x284), 0x0007b8ee);
	wr(SE(0x288), 0x000fbeee);
	wr(SE(0x254), 0);
	wr(SE(0x7c), 0);
	wr(SE(0x48), (div << 4) | 1);
	wr(SE(0x4c), (div << 4) | 1);
	wr(SE(0x630), START);             /* UART_START_READ, once for both commands */
	hakios_say("bt-uart: UART 115200 8N1, %s, sampling %u divider %u, RX started\n", flow ? "CTS/RTS" : "no flow control",
	    sampling, div);
	return true;
}

/*
 * A transmit that went wrong part way (the FIFO stayed full, an error, no done): the engine's command cancelled, or
 * aborted when it will not cancel, and its interrupts taken, so that the next command starts on an engine at rest --
 * not on one still busy with this one, whose words would go out as the rest of it. false.
 */
static bool
transmit_failed(void)
{
	wr(SE(0x604), 1u << 2);                 /* M_GENI_CMD_CTRL: cancel */
	for (unsigned i = 0; i < 100 && !(rd(SE(0x610)) & M_CANCELLED); i++) {
		sleep_us(10);
	}
	if (!(rd(SE(0x610)) & M_CANCELLED)) {
		wr(SE(0x604), 1u << 1);         /* abort */
		for (unsigned i = 0; i < 100 && !(rd(SE(0x610)) & M_ABORTED); i++) {
			sleep_us(10);
		}
	}
	wr(SE(0x618), 0xffffffff);
	return false;
}

static bool
transmit(const uint8_t *bytes, unsigned length)
{
	uint32_t depth = (rd(SE(0xe24)) >> 16) & 0x3f;  /* (at least four words: uart_init() refused fewer) */

	wr(SE(0x618), 0xffffffff);
	wr(SE(0x270), length);
	wr(SE(0x600), START);
	/* A word at a time, each once the FIFO has room for it: a packet of Darwin's is longer than the FIFO. */
	for (unsigned i = 0; i < length; i += 4) {
		uint32_t word = 0;

		for (unsigned j = 0; j < 4 && i + j < length; j++) {
			word |= (uint32_t)bytes[i + j] << (8 * j);
		}
		for (unsigned tries = 0; (rd(SE(0x800)) & 0xfffffff) >= depth; tries++) {
			if (tries >= 1000) {
				hakios_say("bt-uart: TX FIFO stays full\n");
				return transmit_failed();
			}
			sleep_us(100);
		}
		wr(SE(0x700), word);
	}
	/* (at 115200 baud a byte takes 87 us: the longest packet's last word leaves in about 90 ms) */
	for (unsigned i = 0; i < 1000 + length; i++) {
		uint32_t status = rd(SE(0x610));

		if (status & M_ERRORS) {
			hakios_say("bt-uart: TX error %#x\n", status);
			return transmit_failed();
		}
		if (status & M_DONE) {
			wr(SE(0x618), status);
			return true;
		}
		sleep_us(100);
	}
	hakios_say("bt-uart: TX timed out\n");
	return transmit_failed();
}

/* Keep unused bytes of a FIFO word, including when two H4 events share that word. */
static uint32_t rx_word;
static unsigned rx_left;

/*
 * A byte from the controller: one the FIFO's last word still holds whatever the time, else one that comes before
 * DEADLINE. (The deadline is the wait's measure: a count of tries was, and gave up after half a second whatever the
 * deadline said. The tries left are a backstop for a clock that does not move.)
 */
static bool
receive_byte(uint8_t *byte, uint64_t deadline)
{
	static unsigned said;

	for (unsigned tries = 0; tries < 1000000; tries++) {
		uint32_t irq;

		if (rx_left) {
			*byte = (uint8_t)rx_word;
			rx_word >>= 8;
			rx_left--;
			return true;
		}
		irq = rd(SE(0x640));

		if (irq) {
			wr(SE(0x648), irq);
			if (irq & S_ERRORS) {
				hakios_say("bt-uart: RX error %#x\n", irq);
				return false;
			}
		}
		if (!rx_left) {
			uint32_t status = rd(SE(0x804)), words = status & 0x1ffffff;

			if (words) {
				rx_left = 4;
				if (words == 1 && (status & (1u << 31))) {
					unsigned valid = (status >> 28) & 7;

					if (valid > 4) {
						/* (taken out all the same: left in the FIFO, it would stop every read after it) */
						(void)rd(SE(0x780));
						rx_left = 0;
						if (said++ < 4) {
							hakios_say("bt-uart: the RX FIFO's last word said to hold %u bytes of 4: thrown away\n",
							    valid);
						}
						continue;
					}
					rx_left = valid ? valid : 4;
				}
				rx_word = rd(SE(0x780));
				continue;
			}
		}
		if (now_us() >= deadline) {
			return false;
		}
		sleep_us(100);
	}
	return false;
}

/* What the engine and its lines say, for a log read afterwards. */
static void
uart_state(const char *when)
{
	hakios_say("bt-uart: %s: M_IRQ %#x S_IRQ %#x TX FIFO %#x RX FIFO %#x status %#x; RCG cfg %#x m %#x n %#x d %#x; "
	    "lines CTS %u RFR %u TX %u RX %u\n", when, rd(SE(0x610)), rd(SE(0x640)), rd(SE(0x800)), rd(SE(0x804)),
	    rd(SE(0x40)), rd(RCG(4)), rd(RCG(8)), rd(RCG(12)), rd(RCG(16)), gpio_get(W->uart_pins[0]),
	    gpio_get(W->uart_pins[1]), gpio_get(W->uart_pins[2]), gpio_get(W->uart_pins[3]));
}

/* Stop the read command and empty the receive FIFO, so the next configuration starts clean. */
static void
uart_stop_rx(void)
{
	wr(SE(0x634), 1u << 2);         /* S_CMD_CTRL: cancel */
	bt_wait_us(2000);
	for (unsigned i = 0; i < 64 && (rd(SE(0x804)) & 0x1ffffff); i++) {
		(void)rd(SE(0x780));
	}
	wr(SE(0x648), 0xffffffff);
	rx_word = 0;
	rx_left = 0;
}

static bool receive_byte(uint8_t *byte, uint64_t deadline);

/* The engine's own loopback (TX to RX, RFR to CTS): whether sending and receiving work at all. */
static void
uart_loopback(void)
{
	static const uint8_t probe[] = { 0x55, 0xa5, 0x0f, 0xf0, 0x3c };
	uint8_t back[sizeof(probe)];
	uint64_t deadline;
	unsigned got = 0;

	wr(SE(0x22c), 3);
	bt_wait_us(1000);
	if (transmit(probe, sizeof(probe))) {
		deadline = now_us() + 100000;
		while (got < sizeof(probe) && receive_byte(&back[got], deadline)) {
			got++;
		}
	}
	wr(SE(0x22c), 0);
	/* (said, and nothing more: the controller may answer whatever the engine's own loop gave back) */
	hakios_say("bt-uart: loopback: %u of %u bytes back%s\n", got, (unsigned)sizeof(probe),
	    got == sizeof(probe) && !memcmp(back, probe, sizeof(probe)) ? ", the same" : "");
	uart_stop_rx();
	wr(SE(0x630), START);
}

static uint32_t
little32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool
version_event(const uint8_t *event, unsigned length)
{
	unsigned offset;

	/* btqca EDL response: command response 0, patch/app version response 0x19/2. */
	if (length >= 5 && event[1] == 0xff && event[3] == 0 && (event[4] == 2 || event[4] == 0x19)) {
		offset = 5;
	} else if (length >= 7 && event[1] == 0x0e && event[4] == 0 && event[5] == 0xfc && event[6] == 0) {
		/* Modern command-complete response: status followed by qca_btsoc_version. */
		offset = 7;
	} else {
		return false;
	}
	if (length < offset + 12) {
		hakios_say("bt-uart: version response too short (%u bytes)\n", length);
		return false;
	}
	const uint8_t *p = event + offset;

	hakios_say("bt-uart: product id %#x, patch version %#x, ROM version %#x, SoC id %#x\n",
	    little32(p), p[4] | p[5] << 8, p[6] | p[7] << 8, little32(p + 8));
	return true;
}

/* One H4 event from the controller by DEADLINE, into EVENT (258 bytes), logged when SAID: its length; 0 when none
 * came in time; -1 when what came is not an event. */
static int
receive_event(uint8_t *event, uint64_t deadline, bool said)
{
	unsigned length = 3;

	for (unsigned i = 0; i < length; i++) {
		if (!receive_byte(&event[i], deadline)) {
			return 0;
		}
		if (i == 0 && event[0] != 4) {
			hakios_say("bt-uart: unexpected H4 packet type %#x\n", event[0]);
			return -1;
		}
		if (i == 2) {
			length += event[2];
		}
	}
	/* Log bounded chunks so neither log's line buffer can truncate an event. */
	for (unsigned i = 0; said && i < length; i += 16) {
		char line[16 * 3 + 1];
		unsigned at = 0;

		for (unsigned j = i; j < length && j < i + 16; j++) {
			at += (unsigned)snprintf(line + at, sizeof(line) - at, "%02x ", event[j]);
		}
		hakios_say("bt-uart: H4 event +%u: %s\n", i, line);
	}
	return (int)length;
}

static bool
wait_event(bool version)
{
	uint8_t event[258];
	uint64_t deadline = now_us() + 500000;
	static const uint8_t reset[] = { 4, 0x0e, 4, 1, 3, 0x0c, 0 };

	/* A peer flooding unrelated events cannot extend the deadline or the event budget. */
	for (unsigned n = 0; n < 32; n++) {
		int length = receive_event(event, deadline, true);

		if (length < 0) {
			return false;
		}
		if (length == 0) {
			break;
		}
		if (version ? version_event(event, (unsigned)length) : ((unsigned)length == sizeof(reset) && !memcmp(event, reset, sizeof(reset)))) {
			return true;
		}
	}
	hakios_say("bt-uart: %s response timed out (500 ms/event budget)\n", version ? "getver" : "reset");
	return false;
}

/* ---- the firmware: the patch to the controller's ROM and its configuration (board/bt_qca.h) ------------------- */

extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);     /* board/image.c */
extern uint32_t hakios_usb_console_poll(void); /* drivers/xnu-venice-p3-usb */

/* The controller's answer to segment NUMBER: true when it took it. Other events before it are passed over (at most
 * 16, within 2 s: a segment of the patch is written into the controller's RAM before it answers). */
static bool
wait_segment(uint32_t number)
{
	uint8_t event[258];
	uint64_t deadline = now_us() + 2000000;

	for (unsigned n = 0; n < 16; n++) {
		int length = receive_event(event, deadline, false), answer;

		if (length <= 0) {
			break;
		}
		if ((answer = bt_qca_segment_answer(event, (unsigned)length)) != 0) {
			if (answer < 0) {
				hakios_say("bt-uart: segment %u refused (status %#x)\n", number, event[1] == 0xff ? event[5] : event[6]);
			}
			return answer > 0;
		}
	}
	hakios_say("bt-uart: segment %u: no answer within 2 s\n", number);
	return false;
}

/* The file NAME of the board's firmware directory sent to the controller, in segments: true when all were taken */
static bool
download(const char *name)
{
	const char *directory = W->firmware != NULL ? W->firmware : "fw";
	uint64_t size = 0;
	const uint8_t *data = hakios_image_file(directory, name, &size, NULL);
	static uint8_t command[BT_QCA_COMMAND_MOST];
	struct bt_qca_file f;
	uint32_t count;

	if (data == NULL) {
		hakios_say("bt-uart: no /%s/%s in the RAM disks: the controller's firmware is taken from the phone's own "
		    "vendor/firmware (bluetooth { } names it)\n", directory, name);
		return false;
	}
	f = bt_qca_identify(data, size > 0xffffffffu ? 0 : (uint32_t)size);
	if (f.kind == BT_QCA_NOT_ONE) {
		hakios_say("bt-uart: /%s/%s (%llu bytes) is neither a TLV file nor an ELF one\n", directory, name, (unsigned long long)size);
		return false;
	}
	count = bt_qca_segments((uint32_t)size);
	hakios_say("bt-uart: sending /%s/%s: %s, %llu bytes in %u segments (download mode %u, product %#x, ROM build %#x, "
	    "patch %#x)\n", directory, name, f.kind == BT_QCA_PATCH ? "a TLV patch" : f.kind == BT_QCA_NVM ? "a TLV configuration" :
	    "an ELF patch", (unsigned long long)size, count, f.mode, f.product, f.rom_build, f.patch_version);
	for (uint32_t i = 0; i < count; i++) {
		unsigned n = bt_qca_segment(command, sizeof(command), data, (uint32_t)size, i);

		if (n == 0 || !transmit(command, n)) {
			hakios_say("bt-uart: segment %u of /%s/%s not sent\n", i, directory, name);
			return false;
		}
		if (bt_qca_answered(f.mode, (uint32_t)size, i) && !wait_segment(i)) {
			return false;
		}
	}
	hakios_say("bt-uart: /%s/%s taken\n", directory, name);
	return true;
}

/* The patch, then the configuration, then HCI_Reset, after which the controller runs what it was given */
static bool
firmware(void)
{
	static const uint8_t reset[] = { 1, 3, 0x0c, 0 };

	if (!download(W->rampatch) || (W->nvm != NULL && !download(W->nvm))) {
		return false;
	}
	hakios_say("bt-uart: sending HCI_Reset after the firmware\n");
	return transmit(reset, sizeof(reset)) && wait_event(false);
}

/* Shared rollback: locks and sleeping are bypassed only at loader return. */
static void
bt_cleanup(void)
{
	if (enable_changed) {
		(void)pmic_write(0x44, 0);
		enable_changed = false;
		hakios_say("bt-uart: BT_EN low at quiesce\n");
	}
	if (uart_changed) {
		wr(SE(0x604), 2);            /* abort M and S commands; bounded acknowledgement wait */
		wr(SE(0x634), 2);
		if (!wait_clear(SE(0x40), 0x1001, 1000)) {
			hakios_say("bt-uart: UART abort timed out at cleanup\n");
		}
		wr(SE(0x614), 0);
		wr(SE(0x644), 0);
		wr(SE(0xe1c), 0);
		wr(SE(0x48), 0);
		wr(SE(0x4c), 0);
		uart_changed = false;
	}
	if (rcg_changed) {
		for (unsigned i = 1; i < 5; i++) {
			wr(RCG(4 * i), saved_rcg[i]);
		}
		wr(RCG(0), saved_rcg[0] | 1);
		if (!wait_clear(RCG(0), 1, 500)) {
			hakios_say("bt-uart: RCG restore timed out at cleanup\n");
		}
		rcg_changed = false;
	}
	if (pins_changed) {
		for (unsigned i = 0; i < 5; i++) {
			wr(GPIO_CFG(i == 4 ? W->sw_ctrl : W->uart_pins[i]), saved_pins[i]);
		}
		pins_changed = false;
	}
	if (gcc_votes.count != 0) {
		hakios_say("bt-uart: dropping GCC votes %#x\n", gcc_votes.entry[0].bit);
		(void)hakios_cc_undo(&gcc_votes);
	}
	if (rf_added) {
		uint32_t address = rf_clock + 4, zero = 0;

		hakios_say("bt-uart: RF clock vote off\n");
		(void)rpmh_write(&address, &zero, 1);
		rf_added = false;
	}
	while (rails_added) {
		uint32_t address = rail[--rails_added] + 4, zero = 0;

		hakios_say("bt-uart: supply %s enable vote off\n", W->supplies[rails_added]);
		(void)rpmh_write(&address, &zero, 1);
	}
}

/* ---- bt=2: the controller, once it has answered, Darwin's (board/bt_host.c carries the packets) ------------- */

/*
 * Once a packet has gone out in part, the controller takes what comes next for the rest of it: its framing is lost, and
 * nothing more is sent to it (Bluetooth stops until a restart) rather than commands it would read wrong.
 */
static bool tx_lost;

static int
controller_send(const uint8_t *h4, unsigned length)
{
	if (tx_lost) {
		return EIO;
	}
	if (!transmit(h4, length)) {
		tx_lost = true;
		hakios_say("bt-uart: a packet of %u bytes went out in part, or not at all: the controller is out of step with "
		    "what would follow, and is sent nothing more\n", length);
		return EIO;
	}
	return 0;
}

/*
 * Out of step with the controller: what is left of the FIFO's word and what comes until the line has been quiet for
 * 5 ms is thrown away, so that the next byte read is, as like as not, the start of a packet -- for 50 ms at most: a
 * controller that does not pause (a scan's reports back to back) would otherwise keep bluetoothd's packets waiting for
 * seconds, and the next look tries again. -1.
 */
static int
out_of_step(void)
{
	unsigned dropped = rx_left;
	uint64_t until = now_us() + 50000;
	uint8_t byte;

	rx_left = 0;
	while (dropped < 65536 && now_us() < until && receive_byte(&byte, now_us() + 5000 < until ? now_us() + 5000 : until)) {
		dropped++;
	}
	hakios_say("bt-uart: %u more bytes thrown away to be in step again\n", dropped);
	return -1;
}

/* A whole H4 packet from the controller: its type within WAIT_MS, the rest within 200 ms of it; -1: out of step */
static int
controller_receive(uint8_t *h4, unsigned room, unsigned wait_ms)
{
	uint64_t deadline = now_us() + wait_ms * 1000ull;
	unsigned have = 0, length = 0, header;

	if (room < 5 || !receive_byte(&h4[0], deadline)) {
		return 0;
	}
	have = 1;
	/* (what a controller sends: ACL 2, SCO 3, an event 4, ISO 5; its header has the length) */
	header = h4[0] == BT_H4_EVENT ? 3 : h4[0] == BT_H4_SCO ? 4 : h4[0] == BT_H4_ACL || h4[0] == BT_H4_ISO ? 5 : 0;
	if (header == 0) {
		hakios_say("bt-uart: a byte %#x from the controller where a packet was to begin: out of step\n", h4[0]);
		return out_of_step();
	}
	deadline = now_us() + 200000;
	while (have < header || have < (length = bt_h4_length(h4, have))) {
		if (length > room) {
			hakios_say("bt-uart: a packet of %u bytes from the controller, room for %u: out of step\n", length, room);
			return out_of_step();
		}
		if (!receive_byte(&h4[have], deadline)) {
			hakios_say("bt-uart: a packet from the controller cut short after %u bytes\n", have);
			return out_of_step();
		}
		have++;
	}
	return (int)have;
}

static const struct board_bt_controller qualcomm_uart = {
	.name = "the Qualcomm controller on the UART", .send = controller_send, .receive = controller_receive,
};

static void
bt_thread(__unused void *arg, __unused wait_result_t result)
{
	const struct hakios_board *b = hakios_board();
	int mode = 0, fw = 1;
	static const uint8_t reset[] = { 1, 3, 0x0c, 0 };
	static const uint8_t getver[] = { 1, 0, 0xfc, 1, 0x19 };

	mode = venice_desktop_i32("bt", 3);
	/* bt_fw=0: at bt=2, the controller handed over as its ROM runs, without the firmware bluetooth { } names */
	fw = venice_desktop_i32("bt_fw", 1);
	se = ml_io_map(W->serial_engine, 0x4000);
	wrapper = ml_io_map(W->wrapper, 0x1000);
	gcc = ml_io_map(b->clocks.gcc, 0x60000);
	tlmm = ml_io_map(b->pins.tlmm, TLMM_SIZE);
	db = ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
	rsc_base = ml_io_map(b->rpmh.rsc, 0x10000);
	if (!se || !wrapper || !gcc || !tlmm || !db || !rsc_base) {
		hakios_say("bt-uart: mapping failed\n");
		goto done;
	}
	if (!inspect() || mode == -1) {
		goto done;
	}
	if (!power_on() || !clocks_on() || (!engine_looked_at && !engine_ready())) {
		goto failed;
	}
	/* The engine's oversampling (16 from QUP 2.5, 32 before) and the controller's CTS are what the first
	 * answer depends on; each way is tried in turn, the engine's own loopback first. */
	{
		static const struct { unsigned sampling; bool flow; } ways[] = { { 16, true }, { 16, false }, { 32, true }, { 32, false } };
		bool answered = false;

		hakios_say("bt-uart: QUP HW version %#x\n", rd(wrapper + 4));
		for (unsigned w = 0; w < sizeof(ways) / sizeof(ways[0]) && !answered; w++) {
			if (w > 0) {
				uart_stop_rx();
			}
			if (!uart_init(ways[w].sampling, ways[w].flow)) {
				goto failed;
			}
			uart_state("after setup");
			uart_loopback();
			hakios_say("bt-uart: sending HCI_Reset\n");
			answered = transmit(reset, sizeof(reset)) && wait_event(false);
			uart_state(answered ? "answered" : "no answer");
		}
		if (!answered) {
			goto failed;
		}
	}
	hakios_say("bt-uart: sending Qualcomm EDL_PATCH_GETVER\n");
	if (!transmit(getver, sizeof(getver)) || !wait_event(true)) {
		goto failed;
	}
	if (mode == 2 && W->rampatch != NULL && fw) {
		if (!firmware()) {
			hakios_say("bt-uart: the firmware was not taken\n");
			goto failed;
		}
		hakios_say("bt-uart: identification complete; the firmware taken\n");
	} else {
		hakios_say("bt-uart: identification complete; no firmware downloaded%s\n", mode != 2 ? "" : W->rampatch == NULL ?
		    " (bluetooth { } names none: the controller runs its ROM)" : " (bt_fw=0)");
	}
	if (mode == 2) {
		int error = board_bt_start(&qualcomm_uart);

		if (error != 0) {
			hakios_say("bt-uart: not handed to Darwin (%d)\n", error);
			goto failed;
		}
		hakios_say("bt-uart: the controller is Darwin's from here on\n");
	}
	goto done;
 failed:
	hakios_say("bt-uart: bring-up stopped; powering down\n");
	bt_cleanup();
 done:
	hakios_say("bt-uart: done\n");
	thread_terminate(current_thread());
}

#define VENICE_BT_GCC_BASE              0x00100000u
#define VENICE_BT_GCC_MAP_SIZE          0x000b0000u
#define VENICE_BT_GCC_QUP3_VOTE         0x00052018u
#define VENICE_BT_GCC_QUP3_MAHB_CBCR    0x000233f0u
#define VENICE_BT_GCC_QUP3_SAHB_CBCR    0x000233f4u
#define VENICE_BT_GCC_QUP3_SE5_CBCR     0x000a850cu
#define VENICE_BT_GCC_QUP1_SAHB_CBCR    0x00023144u
#define VENICE_BT_GCC_QUP1_SE7_CBCR     0x00018780u
#define VENICE_BT_GCC_CLK_OFF           (1u << 31)

#define VENICE_BT_SPI18_BASE            0x01994000u
#define VENICE_BT_SPI18_SIZE            0x00004000u
#define VENICE_BT_QUP3_WRAP_BASE        0x019c0000u
#define VENICE_BT_QUP3_WRAP_SIZE        0x00002000u

#define VENICE_BT_TLMM_BASE             0x0f100000u
#define VENICE_BT_PIN_IRQ               16u
#define VENICE_BT_PIN_SW_CTRL           18u
#define VENICE_BT_PIN_SPI_MISO          24u
#define VENICE_BT_PIN_SPI_MOSI          25u
#define VENICE_BT_PIN_SPI_CLK           26u
#define VENICE_BT_PIN_SPI_CS            27u

#define VBT_TLMM_PULL_NONE              0u
#define VBT_TLMM_PULL_DOWN              1u
#define VBT_TLMM_PULL_UP                3u
#define VBT_TLMM_CFG_FUNC(f)            (((uint32_t)(f) & 0xfu) << 2)
#define VBT_TLMM_CFG_DRIVE_MA(ma)       (((((uint32_t)(ma) / 2u) - 1u) & 0x7u) << 6)
#define VBT_TLMM_CFG_OE                 (1u << 9)
#define VBT_TLMM_CFG_EGPIO_PRESENT      (1u << 11)
#define VBT_TLMM_CFG_EGPIO_ENABLE       (1u << 12)

#define VENICE_BT_PPID_EN               0x28du /* PMH0104 SID 2 GPIO 6 */
#define VENICE_BT_PPID_WL_EN            0x28eu /* PMH0104 SID 2 GPIO 7 (wl-reset-gpio) */
#define VENICE_BT_PPID_FMD              0x28fu /* PMH0104 SID 2 GPIO 8 */

/* GCC QUP3 vote bits (from gcc-pebble.ko / p3-wireless-v1) */
#define VENICE_BT_GCC_VOTE_MAHB         (1u << 8)  /* 0x100 */
#define VENICE_BT_GCC_VOTE_SAHB         (1u << 9)  /* 0x200 */
#define VENICE_BT_GCC_VOTE_SE5          (1u << 17) /* 0x20000 */
#define VENICE_BT_GCC_VOTE_MASK         (VENICE_BT_GCC_VOTE_MAHB | VENICE_BT_GCC_VOTE_SAHB | VENICE_BT_GCC_VOTE_SE5)

/* GENI SE SPI18 registers (verified in venice_touch.h / spi-geni-qcom.ko) */
#define VBT_GENI_FORCE_DEFAULT          0x0020u
#define VBT_GENI_OUTPUT_CTRL            0x0024u
#define VBT_GENI_CGC_CTRL               0x0028u
#define VBT_GENI_STATUS                 0x0040u
#define VBT_GENI_SER_M_CLK_CFG          0x0048u
#define VBT_GENI_S_FW_REVISION_RO       0x006cu
#define VBT_GENI_IF_DISABLE_RO          0x0064u
#define VBT_GENI_FW_REVISION_RO         0x0068u
#define VENICE_BT_APPS_SMMU_BASE        0x02e00000u
#define VENICE_BT_APPS_SMMU_SIZE        0x00100000u
#define VENICE_BT_SMMU_SID_GPI_DMA3     0x00d6u
#define VENICE_BT_SMMU_SID_QUP3_WRAP    0x00c3u
#define VENICE_BT_SMMU_CB_ACTLR         0x0004u

/* SM8950 gpi_dma3 @ 0x01900000 (qcom,sm6350-gpi-dma, ee_offset=0x10000 subtracted) */
#define VENICE_BT_GPI_DMA3_BASE         0x01900000u
#define VENICE_BT_GPI_DMA3_SIZE         0x00060000u
#define VENICE_BT_GPI_MAX_GPII          5u
#define VENICE_BT_GPI_SEID              5u
#define VENICE_BT_GPI_PROTO_SPI         1u
#define VENICE_BT_GPI_SCRATCH0_TX       ((1u << 16) | (VENICE_BT_GPI_PROTO_SPI << 4) | VENICE_BT_GPI_SEID) /* 0x00010015 */
#define VENICE_BT_GPI_SCRATCH0_RX       ((0u << 16) | (VENICE_BT_GPI_PROTO_SPI << 4) | VENICE_BT_GPI_SEID) /* 0x00000015 */

#define VBT_GPI_GPII_BASE(n)            (0x10000u + 0x4000u * (n))
#define VBT_GPI_CH_CNTXT_REG(n, k, r)   (VBT_GPI_GPII_BASE(n) + 0x0000u + 0x80u * (k) + 4u * (r))
#define VBT_GPI_CH_CNTXT_0(n, k)        VBT_GPI_CH_CNTXT_REG(n, k, 0u)
#define VBT_GPI_CH_QOS(n, k)            (VBT_GPI_GPII_BASE(n) + 0x005cu + 0x80u * (k))
#define VBT_GPI_CH_SCRATCH(n, k, s)     (VBT_GPI_GPII_BASE(n) + 0x0060u + 0x80u * (k) + 4u * (s))
#define VBT_GPI_CH_SCRATCH_0(n, k)      VBT_GPI_CH_SCRATCH(n, k, 0u)
#define VBT_GPI_EV_CNTXT_REG(n, e, r)   (VBT_GPI_GPII_BASE(n) + 0x1000u + 0x80u * (e) + 4u * (r))
#define VBT_GPI_EV_CNTXT_0(n, e)        VBT_GPI_EV_CNTXT_REG(n, e, 0u)
#define VBT_GPI_CNTXT_RING_RP_LSB       4u
#define VBT_GPI_CH_DOORBELL(n, k)       (VBT_GPI_GPII_BASE(n) + 0x2000u + 0x08u * (k))
#define VBT_GPI_CH_DOORBELL_HI(n, k)    (VBT_GPI_CH_DOORBELL(n, k) + 4u)
#define VBT_GPI_EV_DOORBELL(n, e)       (VBT_GPI_GPII_BASE(n) + 0x2100u + 0x08u * (e))
#define VBT_GPI_EV_DOORBELL_HI(n, e)    (VBT_GPI_EV_DOORBELL(n, e) + 4u)
#define VBT_GPI_CH_CMD(n)               (VBT_GPI_GPII_BASE(n) + 0x3008u)
#define VBT_GPI_EV_CH_CMD(n)            (VBT_GPI_GPII_BASE(n) + 0x3010u)
#define VBT_GPI_TYPE_IRQ(n)             (VBT_GPI_GPII_BASE(n) + 0x3080u)
#define VBT_GPI_TYPE_IRQ_MSK(n)         (VBT_GPI_GPII_BASE(n) + 0x3088u)
#define VBT_GPI_SRC_GPII_CH_IRQ(n)      (VBT_GPI_GPII_BASE(n) + 0x3090u)
#define VBT_GPI_SRC_EV_CH_IRQ(n)        (VBT_GPI_GPII_BASE(n) + 0x3094u)
#define VBT_GPI_SRC_CH_IRQ_MSK(n)       (VBT_GPI_GPII_BASE(n) + 0x3098u)
#define VBT_GPI_SRC_EV_IRQ_MSK(n)       (VBT_GPI_GPII_BASE(n) + 0x309cu)
#define VBT_GPI_SRC_CH_IRQ_CLR(n)       (VBT_GPI_GPII_BASE(n) + 0x30a0u)
#define VBT_GPI_SRC_EV_IRQ_CLR(n)       (VBT_GPI_GPII_BASE(n) + 0x30a4u)
#define VBT_GPI_SRC_IEOB_MSK(n)         (VBT_GPI_GPII_BASE(n) + 0x30b8u)
#define VBT_GPI_SRC_IEOB_CLR(n)         (VBT_GPI_GPII_BASE(n) + 0x30c0u)
#define VBT_GPI_SRC_IEOB_CLR_BIT        (1u << 0)
#define VBT_GPI_GLOB_IRQ_STTS(n)        (VBT_GPI_GPII_BASE(n) + 0x3100u)
#define VBT_GPI_GLOB_IRQ_EN(n)          (VBT_GPI_GPII_BASE(n) + 0x3108u)
#define VBT_GPI_GLOB_IRQ_CLR(n)         (VBT_GPI_GPII_BASE(n) + 0x3110u)
#define VBT_GPI_GPII_IRQ_STTS(n)        (VBT_GPI_GPII_BASE(n) + 0x3118u)
#define VBT_GPI_GPII_IRQ_EN(n)          (VBT_GPI_GPII_BASE(n) + 0x3120u)
#define VBT_GPI_GPII_IRQ_CLR(n)         (VBT_GPI_GPII_BASE(n) + 0x3128u)
#define VBT_GPI_CNTXT_INTSET(n)         (VBT_GPI_GPII_BASE(n) + 0x3180u)
#define VBT_GPI_MSI_BASE_LSB(n)         (VBT_GPI_GPII_BASE(n) + 0x3188u)
#define VBT_GPI_MSI_BASE_MSB(n)         (VBT_GPI_GPII_BASE(n) + 0x318cu)
#define VBT_GPI_ERROR_LOG(n)            (VBT_GPI_GPII_BASE(n) + 0x3200u)
#define VBT_GPI_CNTXT_SCRATCH_0(n)      (VBT_GPI_GPII_BASE(n) + 0x3400u)
#define VBT_GPI_CNTXT_SCRATCH_1(n)      (VBT_GPI_GPII_BASE(n) + 0x3404u)

#define VBT_GSI_CH_CMD_ALLOC            0x00u
#define VBT_GSI_CH_CMD_START            0x01u
#define VBT_GSI_CH_CMD_STOP             0x02u
#define VBT_GSI_CH_CMD_RESET            0x09u
#define VBT_GSI_CH_CMD_DEALLOC          0x0au
#define VBT_GSI_STATE_NOT_ALLOC         0u
#define VBT_GSI_STATE_ALLOCATED         1u
#define VBT_GSI_STATE_STARTED           2u
#define VBT_GSI_STATE_STOPPED           3u

#define VBT_GPI_TRE_CHAIN               (1u << 0)
#define VBT_GPI_TRE_IEOB                (1u << 8)
#define VBT_GPI_TRE_IEOT                (1u << 9)
#define VBT_GPI_TRE_BEI                 (1u << 10)
#define VBT_GPI_TRE_LINK                (1u << 11)
#define VBT_GPI_TRE_TYPE_DMA            (0x10u << 16)
#define VBT_GPI_TRE_TYPE_DMA_IMM        (0x11u << 16)
#define VBT_GPI_TRE_TYPE_GO             (0x20u << 16)
#define VBT_GPI_TRE_TYPE_CONFIG0        (0x22u << 16)
#define VBT_GPI_SPI_GO_CMD_DUPLEX       3u
#define VBT_GPI_CONFIG0_PACK_EN         ((1u << 24) | (1u << 25))

#define VBT_GPI_EV_TYPE_XFER_COMPL      0x22u
#define VBT_GPI_EV_CODE_SUCCESS         1u
#define VBT_GPI_EV_CODE_EOT             2u
#define VBT_GPI_EV_CODE_UNEXP_ERR       16u
#define VBT_GPI_EV_DW2_CODE(d)          (((d) >> 24) & 0xffu)
#define VBT_GPI_EV_DW3_TYPE(d)          (((d) >> 16) & 0xffu)
#define VBT_GPI_EV_DW3_CHID(d)          (((d) >> 24) & 0xffu)
#define VBT_GPI_TX_CHID                 0u
#define VBT_GPI_RX_CHID                 1u

#define VBT_GPI_EV_SLOTS                256u
#define VBT_GPI_EV_MASK                 (VBT_GPI_EV_SLOTS - 1u)
#define VBT_GPI_CH_SLOTS                64u
#define VBT_GPI_CH_MASK                 (VBT_GPI_CH_SLOTS - 1u)
#define VBT_GPI_DMA_BUF_LEN             2048u
#define VBT_GPI_CONSEC_ERR_MAX          3u
#define VBT_GPI_DEFAULT_DIV             2u /* 19.2 MHz / 2 = 9.6 MHz (<= 32 MHz WCN8841 max) */

/* Disjoint from venice_touch_v46 (0x96000000, SMR/CB 16): L1=2, L2=176, L3=256..259 */
#define VENICE_BT_GPI_IOVA_BASE         UINT64_C(0x96100000)
#define VBT_SMMU_SMR_VALID              (1u << 31)
#define VBT_SMMU_SCR0_CLIENTPD          (1u << 0)
#define VBT_SMMU_SCR0_USFCFG            (1u << 10)
#define VBT_SMMU_S2CR_TYPE_SHIFT        16u
#define VBT_SMMU_S2CR_TYPE_MASK         (3u << 16)
#define VBT_SMMU_S2CR_TYPE_TRANS        0u
#define VBT_SMMU_S2CR_TYPE_BYPASS       1u
#define VBT_SMMU_S2CR_CBNDX_MASK        0xffu
#define VBT_SMMU_GR1_CBAR(cb)           (0x1000u + 4u * (cb))
#define VBT_SMMU_GR1_CBA2R(cb)          (0x1800u + 4u * (cb))
#define VBT_SMMU_CBAR_STAGE_1           0x0001f300u
#define VBT_SMMU_CBA2R_VA64             0x00000001u
#define VBT_SMMU_CB_SCTLR_M             (1u << 0)
#define VBT_SMMU_CB_SCTLR_EN_VAL        0x00001127u
#define VBT_SMMU_CB_TTBR1_LO            0x0028u
#define VBT_SMMU_CB_TTBR1_HI            0x002cu
#define VBT_SMMU_CB_MAIR1               0x003cu
#define VBT_SMMU_TCR_T0SZ_36            28u
#define VBT_SMMU_TCR_36_BITS            0x0080351cu
#define VBT_SMMU_TCR2_VAL               0x00038011u
#define VBT_SMMU_MAIR0_VAL              0xf404ff44u
#define VBT_SMMU_CB_FSR_ALL             0xc00001feu
#define VBT_PTE_TABLE                   UINT64_C(0x3)
#define VBT_PTE_L3_NC_FLAGS             UINT64_C(0xe43)
#define VBT_SMMU_SCAN_START             24u

#define VBT_GENI_M_IRQ_GPI_MASK         ((1u << 0) | (1u << 26) | (1u << 27) | (1u << 30))
#define VBT_GENI_CLK_SEL                0x007cu
#define VBT_SPI_CPHA                    0x0224u
#define VBT_SPI_LOOPBACK                0x022cu
#define VBT_SPI_CPOL                    0x0230u
#define VBT_SPI_DEMUX_OUTPUT_INV        0x024cu
#define VBT_SPI_DEMUX_SEL               0x0250u
#define VBT_GENI_BYTE_GRAN              0x0254u
#define VBT_GENI_DMA_MODE_EN            0x0258u
#define VBT_SPI_TRANS_CFG               0x025cu
#define VBT_GENI_TX_PACKING_CFG0        0x0260u
#define VBT_GENI_TX_PACKING_CFG1        0x0264u
#define VBT_SPI_WORD_LEN                0x0268u
#define VBT_SPI_TX_TRANS_LEN            0x026cu
#define VBT_SPI_RX_TRANS_LEN            0x0270u
#define VBT_SPI_DELAY_COUNTERS          0x0278u
#define VBT_GENI_RX_PACKING_CFG0        0x0284u
#define VBT_GENI_RX_PACKING_CFG1        0x0288u
#define VBT_GENI_M_CMD0                 0x0600u
#define VBT_GENI_M_CMD_CTRL             0x0604u
#define VBT_GENI_M_IRQ_STATUS           0x0610u
#define VBT_GENI_M_IRQ_EN               0x0614u
#define VBT_GENI_M_IRQ_CLEAR            0x0618u
#define VBT_GENI_S_IRQ_CLEAR            0x0648u
#define VBT_GENI_TX_FIFO                0x0700u
#define VBT_GENI_RX_FIFO                0x0780u
#define VBT_GENI_TX_FIFO_STATUS         0x0800u
#define VBT_GENI_RX_FIFO_STATUS         0x0804u
#define VBT_GENI_TX_WATERMARK           0x080cu
#define VBT_GENI_RX_WATERMARK           0x0810u
#define VBT_GENI_RX_RFR_WATERMARK       0x0814u
#define VBT_GENI_IOS                    0x0908u
#define VBT_SE_DMA_TX_IRQ_CLR           0x0c44u
#define VBT_SE_DMA_RX_IRQ_CLR           0x0d44u
#define VBT_SE_GSI_EVENT_EN             0x0e18u
#define VBT_SE_IRQ_EN                   0x0e1cu
#define VBT_SE_HW_PARAM_0               0x0e24u
#define VBT_SE_HW_PARAM_1               0x0e28u
#define VBT_SE_DMA_GENERAL_CFG          0x0e30u

#define VBT_GENI_PROTO_SPI              1u
#define VBT_GENI_STATUS_M_ACTIVE        (1u << 0)
#define VBT_GENI_IF_DISABLE_FIFO        (1u << 0)
#define VBT_GENI_SER_CLK_EN             (1u << 0)
#define VBT_GENI_M_CMD_DONE             (1u << 0)
#define VBT_GENI_M_CMD_CANCEL           (1u << 4)
#define VBT_GENI_M_CMD_ABORT            (1u << 5)
#define VBT_GENI_M_ERRORS               ((1u << 1) | (1u << 2) | (1u << 3) | (1u << 6) | (1u << 7) | (1u << 20))
#define VBT_GENI_SPI_FULL_DUPLEX        (3u << 27)
#define VBT_GENI_POLL_LIMIT             2000u

/* WCN8841 btspiproto.ko wire protocol opcodes & sizes */
#define BTSPI_OP_WRITE                  0x02u
#define BTSPI_OP_READ                   0x0bu
#define BTSPI_OP_REG_READ               0x81u
#define BTSPI_OP_REG_WRITE              0x82u
#define BTSPI_READ_HDR_LEN              10u /* 1B opcode + 4B BE addr + 5 dummy bytes */
#define BTSPI_MAX_XFER                  1056u
#define BTSPI_NOP_CMD_LEN               100u
#define BTSPI_SANITY_VAL                0xdeadbeefu
#define BTSPI_CMD_SLEEP                 0xfeu

static const uint32_t vbt_se_save_offs[] = {
	VBT_GENI_CGC_CTRL,
	VBT_GENI_OUTPUT_CTRL,
	VBT_GENI_FORCE_DEFAULT,
	VBT_GENI_DMA_MODE_EN,
	VBT_GENI_RX_WATERMARK,
	VBT_GENI_RX_RFR_WATERMARK,
	VBT_GENI_TX_WATERMARK,
	VBT_SE_IRQ_EN,
	VBT_GENI_M_IRQ_EN,
	VBT_SPI_LOOPBACK,
	VBT_SPI_DEMUX_SEL,
	VBT_SPI_CPHA,
	VBT_SPI_CPOL,
	VBT_SPI_DEMUX_OUTPUT_INV,
	VBT_SPI_TRANS_CFG,
	VBT_SPI_DELAY_COUNTERS,
	VBT_GENI_TX_PACKING_CFG0,
	VBT_GENI_TX_PACKING_CFG1,
	VBT_GENI_RX_PACKING_CFG0,
	VBT_GENI_RX_PACKING_CFG1,
	VBT_GENI_BYTE_GRAN,
	VBT_SPI_WORD_LEN,
	VBT_GENI_CLK_SEL,
	VBT_GENI_SER_M_CLK_CFG,
};
#define VBT_SE_SAVE_COUNT (sizeof(vbt_se_save_offs) / sizeof(vbt_se_save_offs[0]))

/* Stock Android _b discovery T1 RF antenna switch state: 000011 (GPIO 118=1, GPIO 143=1).
 * Verified pinctrl (vendor_boot-0-merged.dts:9102-9116, dtbo-0.dts:6026-6040): func=gpio, pull=none, 2 mA, OE=1. */
#define VENICE_BT_T1_PIN_COUNT          6u
static const uint32_t vbt_t1_pins[VENICE_BT_T1_PIN_COUNT] = { 68u, 83u, 94u, 110u, 118u, 143u };
static const uint8_t  vbt_t1_bt_levels[VENICE_BT_T1_PIN_COUNT] = { 0u, 0u, 0u, 0u, 1u, 1u };

struct venice_btspi_state {
	bool active;
	bool se_saved;
	bool pins_saved;
	bool sw_pin_saved;
	bool t1_ant_req;
	bool t1_saved;
	bool gcc_voted;
	bool spmi_en_saved;
	bool spmi_en_full;
	bool spmi_en_wr_ok;
	bool spmi_wl_saved;
	bool spmi_wl_full;
	bool use_bitbang;
	bool bb_cs_loopback;
	bool ctx_valid;
	bool started_host;
	bool pwr_rf_added;
	volatile int spi_busy;
	volatile bool quiescing;
	volatile bool kicked;
	uint32_t wait_event;

	vm_offset_t gcc_va;
	vm_offset_t se_va;
	vm_offset_t wrap_va;
	vm_offset_t irq_pin_va;
	vm_offset_t sw_pin_va;
	vm_offset_t spi_pin_va[4];
	vm_offset_t t1_pin_va[VENICE_BT_T1_PIN_COUNT];
	vm_offset_t spmi_en_obs;
	vm_offset_t spmi_en_wr;
	vm_offset_t spmi_wl_wr;
	vm_offset_t rsc_va;
	uint32_t tcs_offset;
	struct hakios_spmi arb;

	uint32_t orig_gcc_vote;
	uint32_t orig_spi_cfg[4];
	uint32_t orig_spi_io[4];
	uint32_t orig_sw_cfg;
	uint32_t orig_sw_io;
	uint32_t orig_t1_cfg[VENICE_BT_T1_PIN_COUNT];
	uint32_t orig_t1_io[VENICE_BT_T1_PIN_COUNT];
	uint8_t orig_spmi_en_mode;
	uint8_t orig_spmi_en_out;
	uint8_t orig_spmi_en_ctl;
	uint8_t orig_spmi_wl_mode;
	uint8_t orig_spmi_wl_out;
	uint8_t orig_spmi_wl_ctl;
	uint32_t orig_se_regs[VBT_SE_SAVE_COUNT];

	uint32_t pwr_rails[8];
	unsigned pwr_rails_added;
	uint32_t pwr_rf_addr;
	uint32_t cfg0c_after;
	uint32_t reg00_after;
	uint32_t nop_tries;
	bool dummy15_ctx;

	uint32_t tx_depth;
	uint32_t rx_depth;
	uint32_t bb_delay_us;
	bool bb_tx_fast;
	bool smmu_cb3_audit;

	/* Native QUPv3 GPI DMA (gpi_dma3@0x1900000 + apps_smmu dual-SID 0x00d6/0x00c3) */
	vm_offset_t gpi_va;
	vm_offset_t smmu_va;
	bool gpi_dma_req;
	bool gpi_ro_req;
	bool gpi_dma_active;
	bool gpi_dma_fallback;
	bool gpi_dma_smmu_mod;
	bool gpi_dma_smmu_restored;
	bool gpi_dma_smr2_mod;
	bool gpi_dma_se_saved;
	int32_t gpi_gpii;
	int32_t gpi_smr_idx;
	int32_t gpi_smr2_idx;
	int32_t gpi_cb_idx;
	uint32_t gpi_cb_off;
	uint32_t gpi_saved_smr;
	uint32_t gpi_saved_s2cr;
	uint32_t gpi_saved_smr2;
	uint32_t gpi_saved_s2cr2;
	uint32_t gpi_saved_sctlr;
	uint32_t gpi_active_s2cr;
	uint64_t gpi_iova_base;
	uint32_t gpi_div;
	uint32_t gpi_tx_wp;
	uint32_t gpi_rx_wp;
	uint32_t gpi_ev_idx;
	uint32_t gpi_xfers;
	uint32_t gpi_errs;
	uint32_t gpi_consec_err;
	uint32_t gpi_rp_only;
	uint32_t gpi_sgfsr;
	uint32_t gpi_cbfsr;
	uint32_t gpi_errlog_last;
	uint32_t gpi_ev_code_last;
	uint32_t gpi_last_xfer_us;
	int gpi_init_rc;
	char gpi_log_line[300];

	/* BTSPI protocol context parsed from base context read (0x0b @ 0x00000000) */
	uint8_t proto_ver;
	uint32_t ctx_base;
	uint32_t cbuf_size;
	uint32_t hbuf_size;
	uint32_t clen_addr;
	uint32_t hlen_addr;
	uint32_t hbuf_addr;
	uint32_t cbuf_addr;
	uint32_t cbuf_ack_addr;
	uint32_t irq_clr_addr;
	uint32_t reg_probe[4];
	uint32_t init_clen;
	uint32_t last_clen;
	uint32_t last_cstat;
	uint32_t bad_clen_cnt;
	uint32_t bad_h4_cnt;
	uint32_t rd_err_cnt;
	uint32_t last_bad_h4;
	uint32_t irq_seen_cnt;
	uint32_t non_bt_cnt;
	uint32_t non_bt_first_len;
	uint32_t non_bt_len2;
	uint32_t non_bt_post_clen;
	uint8_t non_bt_hdr[16];
	uint8_t non_bt_hdr2[16];
	uint32_t peri_dumps_seen;

	uint32_t tx_packets;
	uint32_t rx_packets;
	uint32_t host_hbuf_stalls;
	const struct hakios_board *async_board;
	int async_mode;
	volatile bool async_running;
	volatile bool async_done;
	uint8_t tx_buf[BTSPI_MAX_XFER];
	uint8_t rx_buf[BTSPI_MAX_XFER];
	uint8_t pkt_buf[BTSPI_MAX_XFER];
};

static struct venice_btspi_state venice_bt;

/* Only a dedicated Fig radio diagnostic can own the SPI mailbox here.
 * OFF also covers the normal bt_host path. Never expose two consumers. */
enum { VBT_CHECK_OFF, VBT_BEFORE_OFF, VBT_AFTER_INIT, VBT_AFTER_SCAN,
       VBT_CHECK_DONE, VBT_CHECK_BUSY };
static uint32_t vbt_check_stage;
enum { VBT_VOTES_OFF, VBT_VOTES_ELIGIBLE, VBT_VOTES_HELD, VBT_VOTES_RETURNED, VBT_VOTES_CLOSED };
static uint32_t vbt_vote_state;
static bool vbt_power_receipt;
static uint32_t vbt_wifi_cbc_p1_done;
static uint32_t vbt_wifi_bt_ready;
bool venice_bt_cbc_ready(uint32_t tcs, uint32_t rf, uint32_t ant, const uint32_t *vrm);
bool venice_bt_cbc_votes(unsigned pass, uint32_t tcs, uint32_t rf, uint32_t ant, const uint32_t *vrm);
void venice_bt_cbc_read_version(unsigned phase);
void venice_bt_wifi_cbc_handoff(uint32_t stage);

#define VBT_WIFI_WAIT_MAX_MS     18000u
#define VBT_WIFI_WAIT_STEP_MS    50u
#define VBT_WIFI_HANDOFF_MAX_MS  3000u
#define VBT_WIFI_HANDOFF_STEP_MS 20u

static inline bool
vbt_wifi_should_wait_p1(int wifi_val, bool is_bt_chk, bool quiescing)
{
	return wifi_val == 6 && !is_bt_chk && !quiescing;
}

static inline bool
vbt_wifi_handoff_should_wait(uint32_t stage, int mode, bool is_bt_chk,
    bool quiescing, bool bt_ready)
{
	return stage == 1u && mode == 3 && !is_bt_chk && !quiescing && !bt_ready;
}

struct vbt_gpi_tre {
	uint32_t dw[4];
};

struct vbt_gpi_dma_area {
	struct vbt_gpi_tre ev_ring[VBT_GPI_EV_SLOTS];
	struct vbt_gpi_tre tx_ring[VBT_GPI_CH_SLOTS];
	struct vbt_gpi_tre rx_ring[VBT_GPI_CH_SLOTS];
	uint8_t tx_buf[VBT_GPI_DMA_BUF_LEN];
	uint8_t rx_buf[VBT_GPI_DMA_BUF_LEN];
};
_Static_assert(sizeof(struct vbt_gpi_dma_area) <= 16384u,
    "vbt_gpi_dma_area must fit in a single 16 KiB physical page");
_Static_assert((BTSPI_MAX_XFER % 4u) == 0u,
    "BTSPI_MAX_XFER must stay 4-byte aligned");
_Static_assert(BTSPI_MAX_XFER <= VBT_GPI_DMA_BUF_LEN,
    "BTSPI_MAX_XFER must fit in GPI DMA bounce buffers");
_Static_assert(1032u + BTSPI_READ_HDR_LEN <= BTSPI_MAX_XFER,
    "V1 BTSPI 1032 B aligned RX must fit without clamping");

struct vbt_gpi_pt_area {
	uint64_t l1[512];
	uint64_t l2[512];
	uint64_t l3[512];
};
_Static_assert(sizeof(struct vbt_gpi_pt_area) == 12288u,
    "vbt_gpi_pt_area must be exactly three 4 KiB pages");

static struct vbt_gpi_dma_area g_vbt_dma __attribute__((aligned(16384)));
static struct vbt_gpi_pt_area g_vbt_pt __attribute__((aligned(16384)));

static uint32_t vbt_smmu_rd32(vm_offset_t base, uint32_t off);
static void vbt_smmu_wr32(vm_offset_t base, uint32_t off, uint32_t value);

static inline uint64_t
vbt_kvtophys(const void *ptr)
{
	return kvtophys((vm_offset_t)ptr);
}

static inline void
vbt_dcache_flush(const void *ptr, size_t len)
{
#if defined(HAKIOS_MMIO_TEST)
	(void)ptr;
	(void)len;
#else
	FlushPoC_DcacheRegion((vm_offset_t)ptr, len);
#endif
}

static inline void
vbt_dsb_sy(void)
{
#if !defined(HAKIOS_MMIO_TEST)
	__asm__ volatile ("dsb sy" ::: "memory");
#endif
}

static inline void
vbt_dsb_st(void)
{
#if !defined(HAKIOS_MMIO_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#endif
}

static inline void
vbt_dmb_sy(void)
{
#if !defined(HAKIOS_MMIO_TEST)
	__asm__ volatile ("dmb sy" ::: "memory");
#endif
}

static inline uint32_t
vbt_gpi_rd32(uint32_t off)
{
	return vbt_smmu_rd32(venice_bt.gpi_va, off);
}

static inline void
vbt_gpi_wr32(uint32_t off, uint32_t value)
{
	vbt_smmu_wr32(venice_bt.gpi_va, off, value);
}

static inline uint32_t
vbt_se_rd32(uint32_t off)
{
	return rd(venice_bt.se_va + off);
}

static inline void
vbt_se_wr32(uint32_t off, uint32_t value)
{
	wr(venice_bt.se_va + off, value);
}

/* A cancelled caller never owns spi_busy and must not clear another CPU's lock. */
static bool
vbt_lock(void)
{
	while (!__atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE)) {
		if (__atomic_exchange_n(&venice_bt.spi_busy, 1, __ATOMIC_ACQUIRE) == 0) {
			if (!__atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE)) {
				return true;
			}
			__atomic_store_n(&venice_bt.spi_busy, 0, __ATOMIC_RELEASE);
			break;
		}
		spin_us(1);
	}
	return false;
}

static void
vbt_unlock(void)
{
	__atomic_store_n(&venice_bt.spi_busy, 0, __ATOMIC_RELEASE);
}

static void
vbt_delay_us(uint32_t us)
{
	if (venice_bt.quiescing || !ml_get_interrupts_enabled()) {
		spin_us(us);
	} else {
		sleep_us(us);
	}
}

static inline uint32_t
vbt_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t
vbt_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void
vbt_put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static inline void
vbt_put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t
vbt_fifo_depth(uint32_t hw_param, uint32_t qup_hw_ver)
{
	uint32_t maj = qup_hw_ver >> 28;
	uint32_t min = (qup_hw_ver >> 16) & 0xfffu;
	uint32_t mask = (maj > 3u || (maj == 3u && min >= 10u)) ? 0xffu : 0x3fu;
	uint32_t depth = (hw_param >> 16) & mask;

	return depth != 0u ? depth : 16u;
}

static void
vbt_geni_drain(vm_offset_t se_va, uint8_t *rx, uint32_t length, uint32_t *received)
{
	uint32_t status = rd(se_va + VBT_GENI_RX_FIFO_STATUS);
	uint32_t words, max_words, bytes;

	if (status == 0xffffffffu) {
		return;
	}
	words = status & 0x01ffffffu;
	max_words = (length + 3u) / 4u;
	if (words > max_words) {
		words = max_words;
	}
	bytes = words * 4u;
	if ((status & 0x80000000u) != 0u) {
		uint32_t valid = (status >> 28) & 7u;

		if (valid != 0u && valid < 4u && bytes >= (4u - valid)) {
			bytes -= (4u - valid);
		}
	}
	for (uint32_t i = 0u; i < words; i++) {
		uint32_t word = rd(se_va + VBT_GENI_RX_FIFO);

		for (uint32_t j = 0u; j < 4u && bytes > 0u; j++, bytes--) {
			if (*received < length) {
				if (rx != NULL) {
					rx[*received] = (uint8_t)(word >> (8u * j));
				}
				(*received)++;
			}
		}
	}
}

static void
vbt_geni_recover(vm_offset_t se_va, uint32_t rx_depth)
{
	uint32_t cap = rx_depth != 0u ? rx_depth : 64u;

	wr(se_va + VBT_GENI_M_CMD_CTRL, 1u << 2);
	for (uint32_t i = 0u; i < VBT_GENI_POLL_LIMIT; i++) {
		if ((rd(se_va + VBT_GENI_M_IRQ_STATUS) & VBT_GENI_M_CMD_CANCEL) != 0u) {
			break;
		}
		spin_us(10);
	}
	if ((rd(se_va + VBT_GENI_M_IRQ_STATUS) & VBT_GENI_M_CMD_CANCEL) == 0u) {
		wr(se_va + VBT_GENI_M_CMD_CTRL, 1u << 1);
		for (uint32_t i = 0u; i < VBT_GENI_POLL_LIMIT; i++) {
			if ((rd(se_va + VBT_GENI_M_IRQ_STATUS) & VBT_GENI_M_CMD_ABORT) != 0u) {
				break;
			}
			spin_us(10);
		}
	}
	for (uint32_t i = 0u; i < cap; i++) {
		if ((rd(se_va + VBT_GENI_RX_FIFO_STATUS) & 0x01ffffffu) == 0u) {
			break;
		}
		(void)rd(se_va + VBT_GENI_RX_FIFO);
	}
	wr(se_va + VBT_GENI_M_IRQ_CLEAR, 0xffffffffu);
}

static int
vbt_geni_spi_xfer(const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	vm_offset_t se_va = venice_bt.se_va;
	uint32_t depth = venice_bt.tx_depth;
	uint32_t sent = 0u, received = 0u;
	bool idle = false;

	if (se_va == 0 || depth < 4u || length == 0u || length > BTSPI_MAX_XFER) {
		return EINVAL;
	}
	for (uint32_t i = 0u; i < VBT_GENI_POLL_LIMIT; i++) {
		if ((rd(se_va + VBT_GENI_STATUS) & VBT_GENI_STATUS_M_ACTIVE) == 0u) {
			idle = true;
			break;
		}
		spin_us(10);
	}
	if (!idle) {
		vbt_geni_recover(se_va, venice_bt.rx_depth);
		if ((rd(se_va + VBT_GENI_STATUS) & VBT_GENI_STATUS_M_ACTIVE) != 0u) {
			return EBUSY;
		}
	}

	wr(se_va + VBT_GENI_M_IRQ_CLEAR, 0xffffffffu);
	wr(se_va + VBT_SPI_TX_TRANS_LEN, length);
	wr(se_va + VBT_SPI_RX_TRANS_LEN, length);
	wr(se_va + VBT_GENI_M_CMD0, VBT_GENI_SPI_FULL_DUPLEX);

	for (uint32_t iter = 0u; iter < VBT_GENI_POLL_LIMIT; iter++) {
		uint32_t tx_used = rd(se_va + VBT_GENI_TX_FIFO_STATUS) & 0x0fffffffu;
		uint32_t irq;

		while (sent < length && (tx_used + 1u) < depth) {
			uint32_t word = 0u;

			for (uint32_t j = 0u; j < 4u && sent < length; j++, sent++) {
				word |= (uint32_t)(tx != NULL ? tx[sent] : 0u) << (8u * j);
			}
			wr(se_va + VBT_GENI_TX_FIFO, word);
			tx_used++;
		}
		irq = rd(se_va + VBT_GENI_M_IRQ_STATUS);
		vbt_geni_drain(se_va, rx, length, &received);

		if ((irq & VBT_GENI_M_ERRORS) != 0u) {
			vbt_geni_recover(se_va, venice_bt.rx_depth);
			return EIO;
		}
		if ((irq & VBT_GENI_M_CMD_DONE) != 0u) {
			vbt_geni_drain(se_va, rx, length, &received);
			wr(se_va + VBT_GENI_M_IRQ_CLEAR, irq);
			if (received == length) {
				return 0;
			}
			vbt_geni_recover(se_va, venice_bt.rx_depth);
			return EIO;
		}
		spin_us(10);
	}
	vbt_geni_recover(se_va, venice_bt.rx_depth);
	return ETIMEDOUT;
}

static void
vbt_tlmm_set_apps_pin(vm_offset_t pin_va, uint32_t cfg_val, uint32_t io_val)
{
	uint32_t cur_cfg;
	uint32_t egpio;

	if (pin_va == 0) {
		return;
	}
	cur_cfg = rd(pin_va);
	egpio = (cur_cfg & VBT_TLMM_CFG_EGPIO_PRESENT) != 0u ? VBT_TLMM_CFG_EGPIO_ENABLE : 0u;
	if (egpio != 0u && (cur_cfg & VBT_TLMM_CFG_EGPIO_ENABLE) == 0u) {
		wr(pin_va, (cur_cfg & ~VBT_TLMM_CFG_OE) | VBT_TLMM_CFG_EGPIO_ENABLE);
	}
	wr(pin_va + 4u, io_val);
	wr(pin_va, cfg_val | egpio);
}

static bool
vbt_bb_prepare_pins(const char *reason)
{
	uint32_t cfg_snap[4], io_snap[4];
	uint32_t cs_hi, cs_lo;
	vm_offset_t cs_va = venice_bt.spi_pin_va[3];

	for (unsigned i = 0u; i < 4u; i++) {
		if (venice_bt.spi_pin_va[i] == 0) {
			return false;
		}
	}

	/* Mode 0 idle: CS=HIGH(2), CLK=LOW(0), MOSI=LOW(0), MISO=IN(NO_PULL) with APPS EGPIO ownership if present */
	vbt_tlmm_set_apps_pin(cs_va,
	    VBT_TLMM_PULL_UP | VBT_TLMM_CFG_DRIVE_MA(6u) | VBT_TLMM_CFG_OE, 2u);
	vbt_tlmm_set_apps_pin(venice_bt.spi_pin_va[2],
	    VBT_TLMM_PULL_DOWN | VBT_TLMM_CFG_DRIVE_MA(6u) | VBT_TLMM_CFG_OE, 0u);
	vbt_tlmm_set_apps_pin(venice_bt.spi_pin_va[1],
	    VBT_TLMM_PULL_DOWN | VBT_TLMM_CFG_DRIVE_MA(6u) | VBT_TLMM_CFG_OE, 0u);
	vbt_tlmm_set_apps_pin(venice_bt.spi_pin_va[0],
	    VBT_TLMM_PULL_NONE | VBT_TLMM_CFG_DRIVE_MA(6u), 0u);
	venice_bt.pins_saved = true;
	spin_us(50u);

	/* CS output/input loopback verification (CS_OUT=1->IN, CS_OUT=0->IN) */
	cs_hi = rd(cs_va + 4u);
	wr(cs_va + 4u, 0u);
	spin_us(10u);
	cs_lo = rd(cs_va + 4u);
	wr(cs_va + 4u, 2u);
	spin_us(50u);
	venice_bt.bb_cs_loopback = ((cs_hi & 1u) == 1u) && ((cs_lo & 1u) == 0u);

	for (unsigned i = 0u; i < 4u; i++) {
		cfg_snap[i] = rd(venice_bt.spi_pin_va[i]);
		io_snap[i] = rd(venice_bt.spi_pin_va[i] + 4u);
	}
	hakios_say("VENICE-BTSPI-BB: fallback=1 reason=%s bb_dly=%u tx_fast=%u cs_lb=%u(0x%x->0x%x) "
	    "cfg=(0x%x,0x%x,0x%x,0x%x) io=(0x%x,0x%x,0x%x,0x%x)\n",
	    reason ? reason : "?", venice_bt.bb_delay_us,
	    venice_bt.bb_tx_fast ? 1u : 0u,
	    venice_bt.bb_cs_loopback ? 1u : 0u, cs_hi, cs_lo,
	    cfg_snap[0], cfg_snap[1], cfg_snap[2], cfg_snap[3],
	    io_snap[0], io_snap[1], io_snap[2], io_snap[3]);
	return true;
}

static int
vbt_bb_spi_xfer(const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	vm_offset_t miso_io = venice_bt.spi_pin_va[0] + 4u;
	vm_offset_t mosi_io = venice_bt.spi_pin_va[1] + 4u;
	vm_offset_t clk_io = venice_bt.spi_pin_va[2] + 4u;
	vm_offset_t cs_io = venice_bt.spi_pin_va[3] + 4u;
	uint32_t dly = venice_bt.bb_delay_us;
	uint32_t cs_dly = dly > 0u ? 10u : 1u;
	uint32_t end_dly = dly > 0u ? 15u : 1u;

	if (length == 0u || length > BTSPI_MAX_XFER ||
	    venice_bt.spi_pin_va[0] == 0 || venice_bt.spi_pin_va[1] == 0 ||
	    venice_bt.spi_pin_va[2] == 0 || venice_bt.spi_pin_va[3] == 0) {
		return EINVAL;
	}

	wr(cs_io, 2u);
	wr(clk_io, 0u);
	wr(mosi_io, 0u);
	spin_us(cs_dly);

	wr(cs_io, 0u);
	spin_us(cs_dly);
	if (dly == 0u) {
		uint32_t last_mosi = 0u;
		bool skip_miso = (rx == NULL && venice_bt.bb_tx_fast);

		for (uint32_t i = 0u; i < length; i++) {
			uint8_t ob = tx != NULL ? tx[i] : 0u;
			uint8_t ib = 0u;

			for (int b = 7; b >= 0; b--) {
				uint32_t mosi_val = ((ob >> b) & 1u) != 0u ? 2u : 0u;

				if (mosi_val != last_mosi) {
					wr(mosi_io, mosi_val);
					last_mosi = mosi_val;
				}
				wr(clk_io, 2u);
				if (!skip_miso) {
					ib = (uint8_t)((ib << 1) | (rd(miso_io) & 1u));
				}
				wr(clk_io, 0u);
			}
			if (rx != NULL) {
				rx[i] = ib;
			}
		}
		if (last_mosi != 0u) {
			wr(mosi_io, 0u);
		}
	} else {
		for (uint32_t i = 0u; i < length; i++) {
			uint8_t ob = tx != NULL ? tx[i] : 0u;
			uint8_t ib = 0u;

			for (int b = 7; b >= 0; b--) {
				wr(mosi_io, ((ob >> b) & 1u) != 0u ? 2u : 0u);
				spin_us(dly);
				wr(clk_io, 2u);
				spin_us(dly);
				ib = (uint8_t)((ib << 1) | (rd(miso_io) & 1u));
				wr(clk_io, 0u);
				spin_us(dly);
			}
			if (rx != NULL) {
				rx[i] = ib;
			}
		}
		wr(mosi_io, 0u);
	}
	spin_us(cs_dly);
	wr(cs_io, 2u);
	spin_us(end_dly);
	return 0;
}

static int
vbt_gpi_scan_idle_gpii(void)
{
	int picked_clean = -1;
	int picked_any = -1;
	uint32_t st0[VENICE_BT_GPI_MAX_GPII], st1[VENICE_BT_GPI_MAX_GPII], ste[VENICE_BT_GPI_MAX_GPII];
	uint32_t sc0[VENICE_BT_GPI_MAX_GPII], el[VENICE_BT_GPI_MAX_GPII];

	if (venice_bt.gpi_va == 0) {
		venice_bt.gpi_va = ml_io_map(VENICE_BT_GPI_DMA3_BASE, VENICE_BT_GPI_DMA3_SIZE);
	}
	if (venice_bt.gpi_va == 0) {
		hakios_say("VENICE-BTSPI-GPI-SCAN: mask=0x1f picked=-1 err=map_failed\n");
		return -ENODEV;
	}
	for (uint32_t n = 0u; n < VENICE_BT_GPI_MAX_GPII; n++) {
		uint32_t c0 = vbt_gpi_rd32(VBT_GPI_CH_CNTXT_0(n, 0u));
		if (n == 0u && c0 == 0xffffffffu) {
			hakios_say("VENICE-BTSPI-GPI-SCAN: mask=0x1f picked=-1 err=dead_read\n");
			return -ENODEV;
		}
		uint32_t c1 = vbt_gpi_rd32(VBT_GPI_CH_CNTXT_0(n, 1u));
		uint32_t e0 = vbt_gpi_rd32(VBT_GPI_EV_CNTXT_0(n, 0u));
		st0[n] = (c0 >> 20) & 0xfu;
		st1[n] = (c1 >> 20) & 0xfu;
		ste[n] = (e0 >> 20) & 0xfu;
		sc0[n] = vbt_gpi_rd32(VBT_GPI_CH_SCRATCH_0(n, 0u));
		el[n] = vbt_gpi_rd32(VBT_GPI_ERROR_LOG(n));
		if (st0[n] == 0u && st1[n] == 0u && ste[n] == 0u) {
			if (picked_any < 0) {
				picked_any = (int)n;
			}
			if (picked_clean < 0 && el[n] == 0u) {
				picked_clean = (int)n;
			}
		}
	}
	int picked = (picked_clean >= 0) ? picked_clean : picked_any;
	hakios_say("VENICE-BTSPI-GPI-SCAN: mask=0x1f picked=%d "
	    "g0=(%u/%u/%u sc=0x%x el=0x%x) g1=(%u/%u/%u sc=0x%x el=0x%x) "
	    "g2=(%u/%u/%u sc=0x%x el=0x%x) g3=(%u/%u/%u sc=0x%x el=0x%x) "
	    "g4=(%u/%u/%u sc=0x%x el=0x%x)\n",
	    picked,
	    st0[0], st1[0], ste[0], sc0[0], el[0],
	    st0[1], st1[1], ste[1], sc0[1], el[1],
	    st0[2], st1[2], ste[2], sc0[2], el[2],
	    st0[3], st1[3], ste[3], sc0[3], el[3],
	    st0[4], st1[4], ste[4], sc0[4], el[4]);
	return picked >= 0 ? picked : -EBUSY;
}

static void
vbt_gpi_log_summary(void)
{
	if (!venice_bt.gpi_dma_req) {
		return;
	}
	snprintf(venice_bt.gpi_log_line, sizeof(venice_bt.gpi_log_line),
	    "VENICE-BTSPI-GPI: en=1 active=%u gpii=%d smr=%d/%d cb=%d s2cr=0x%x iova=0x%llx "
	    "init_rc=%d div=%u xfers=%u us=%u err=%u rp_only=%u code=%u "
	    "sgfsr=0x%x cbfsr=0x%x errlog=0x%x fallback=%u restored=%u\n",
	    venice_bt.gpi_dma_active ? 1u : 0u,
	    venice_bt.gpi_gpii,
	    venice_bt.gpi_smr_idx,
	    venice_bt.gpi_smr2_idx,
	    venice_bt.gpi_cb_idx,
	    venice_bt.gpi_active_s2cr,
	    (unsigned long long)venice_bt.gpi_iova_base,
	    venice_bt.gpi_init_rc,
	    venice_bt.gpi_div,
	    venice_bt.gpi_xfers,
	    venice_bt.gpi_last_xfer_us,
	    venice_bt.gpi_errs,
	    venice_bt.gpi_rp_only,
	    venice_bt.gpi_ev_code_last,
	    venice_bt.gpi_sgfsr,
	    venice_bt.gpi_cbfsr,
	    venice_bt.gpi_errlog_last,
	    venice_bt.gpi_dma_fallback ? 1u : 0u,
	    venice_bt.gpi_dma_smmu_restored ? 1u : 0u);
	hakios_say("%s", venice_bt.gpi_log_line);
}

static int
vbt_gpi_cb_tlb_sync(uint32_t cb_off, uint32_t asid)
{
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_TLBIASID, asid);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_TLBSYNC, 1u);
	for (uint32_t i = 0u; i < 1000u; i++) {
		if ((vbt_smmu_rd32(venice_bt.smmu_va, cb_off + SMMU_CB_TLBSTATUS) & 1u) == 0u) {
			return 0;
		}
		spin_us(10u);
	}
	return ETIMEDOUT;
}

static int
vbt_gpi_smmu_build_pt(uint64_t *out_l1_pa)
{
	bzero(&g_vbt_pt, sizeof(g_vbt_pt));
	uint64_t l1_pa = vbt_kvtophys(&g_vbt_pt.l1[0]);
	uint64_t l2_pa = vbt_kvtophys(&g_vbt_pt.l2[0]);
	uint64_t l3_pa = vbt_kvtophys(&g_vbt_pt.l3[0]);
	if (l1_pa == 0u || l2_pa == 0u || l3_pa == 0u ||
	    l1_pa > UINT64_C(0xfffffffff) || l2_pa > UINT64_C(0xfffffffff) ||
	    l3_pa > UINT64_C(0xfffffffff) ||
	    ((l1_pa | l2_pa | l3_pa) & UINT64_C(0xfff)) != 0u) {
		return EACCES;
	}
	const uint32_t l1_idx = (uint32_t)((VENICE_BT_GPI_IOVA_BASE >> 30) & 0x1ffu);
	const uint32_t l2_idx = (uint32_t)((VENICE_BT_GPI_IOVA_BASE >> 21) & 0x1ffu);
	const uint32_t l3_base = (uint32_t)((VENICE_BT_GPI_IOVA_BASE >> 12) & 0x1ffu);
	if (l3_base + 4u > 512u) {
		return EINVAL;
	}
	g_vbt_pt.l1[l1_idx] = (l2_pa & UINT64_C(0x0000fffffffff000)) | VBT_PTE_TABLE;
	g_vbt_pt.l2[l2_idx] = (l3_pa & UINT64_C(0x0000fffffffff000)) | VBT_PTE_TABLE;
	const uint8_t *dma_base = (const uint8_t *)&g_vbt_dma;
	for (uint32_t p = 0u; p < 4u; p++) {
		uint64_t pg_pa = vbt_kvtophys(dma_base + (size_t)p * 4096u);
		if (pg_pa == 0u || pg_pa > UINT64_C(0xfffffffff) || (pg_pa & UINT64_C(0xfff)) != 0u) {
			return EACCES;
		}
		g_vbt_pt.l3[l3_base + p] = (pg_pa & UINT64_C(0x0000fffffffff000)) | VBT_PTE_L3_NC_FLAGS;
	}
	vbt_dcache_flush(&g_vbt_pt, sizeof(g_vbt_pt));
	vbt_dsb_sy();
	*out_l1_pa = l1_pa;
	return 0;
}

static bool
vbt_gpi_dma_phys_valid(uint64_t *out_pa)
{
	uint64_t dma_pa = vbt_kvtophys(&g_vbt_dma);
	if (dma_pa == 0u || dma_pa > UINT64_C(0xfffffffff) ||
	    (dma_pa & UINT64_C(0xfff)) != 0u ||
	    ((dma_pa + (uint64_t)sizeof(g_vbt_dma) - 1u) >> 32) != (dma_pa >> 32)) {
		return false;
	}
	const uint8_t *base = (const uint8_t *)&g_vbt_dma;
	for (uint32_t p = 1u; p < 4u; p++) {
		if (vbt_kvtophys(base + (size_t)p * 4096u) != dma_pa + (uint64_t)p * 4096u) {
			return false;
		}
	}
	*out_pa = dma_pa;
	return true;
}

static bool
vbt_gpi_smmu_s2cr_is_bypass(uint32_t s2cr, uint32_t num_cbs, uint32_t num_pages,
    uint32_t pagesize, int32_t *out_cb, uint32_t *out_cb_off)
{
	uint32_t stype = (s2cr & VBT_SMMU_S2CR_TYPE_MASK) >> VBT_SMMU_S2CR_TYPE_SHIFT;
	uint32_t cb = s2cr & VBT_SMMU_S2CR_CBNDX_MASK;

	if (stype == VBT_SMMU_S2CR_TYPE_BYPASS) {
		*out_cb = -1;
		*out_cb_off = 0u;
		return true;
	}
	if (stype == VBT_SMMU_S2CR_TYPE_TRANS && cb < num_cbs) {
		uint32_t cb_off = (num_pages + cb) * pagesize;
		uint32_t cb_sctlr = vbt_smmu_rd32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR);
		uint32_t cb_cbar = vbt_smmu_rd32(venice_bt.smmu_va, VBT_SMMU_GR1_CBAR(cb));
		*out_cb = (int32_t)cb;
		if ((cb_sctlr & VBT_SMMU_CB_SCTLR_M) == 0u &&
		    (cb_cbar & 0x30000u) == 0x10000u) {
			*out_cb_off = cb_off;
			return true;
		}
		*out_cb_off = 0u;
		return false;
	}
	*out_cb = -1;
	*out_cb_off = 0u;
	return false;
}

static int
vbt_gpi_smmu_arm(void)
{
	venice_bt.gpi_smr_idx = -1;
	venice_bt.gpi_smr2_idx = -1;
	venice_bt.gpi_dma_smr2_mod = false;
	venice_bt.gpi_saved_smr2 = 0u;
	venice_bt.gpi_saved_s2cr2 = 0u;
	venice_bt.gpi_cb_idx = -1;
	venice_bt.gpi_cb_off = 0u;
	venice_bt.gpi_saved_sctlr = 0u;
	venice_bt.gpi_dma_smmu_mod = false;
	venice_bt.gpi_dma_smmu_restored = false;
	venice_bt.gpi_active_s2cr = 0u;
	venice_bt.gpi_iova_base = 0u;
	venice_bt.gpi_sgfsr = 0u;
	venice_bt.gpi_cbfsr = 0u;

	if (venice_bt.smmu_va == 0) {
		return ENODEV;
	}
	uint32_t scr0 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SCR0);
	uint32_t idr0 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_IDR0);
	uint32_t idr1 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_IDR1);
	uint32_t num_smrs = idr0 & 0xffu;
	uint32_t num_cbs = idr1 & 0xffu;
	uint32_t pagesize = (idr1 & (1u << 31)) != 0u ? 65536u : 4096u;
	uint32_t num_pages = 1u << (((idr1 >> 28) & 7u) + 1u);

	if ((scr0 & VBT_SMMU_SCR0_CLIENTPD) != 0u ||
	    (scr0 & VBT_SMMU_SCR0_USFCFG) == 0u) {
		uint64_t dma_pa = 0u;
		if (!vbt_gpi_dma_phys_valid(&dma_pa)) {
			venice_bt.gpi_dma_smmu_restored = true;
			return EACCES;
		}
		venice_bt.gpi_iova_base = dma_pa;
		venice_bt.gpi_dma_smmu_restored = true;
		return 0;
	}
	if (pagesize != 4096u || num_smrs < 8u || num_smrs > 160u ||
	    num_cbs < 8u || num_cbs > 128u ||
	    ((uint64_t)(num_pages + num_cbs) * (uint64_t)pagesize) > VENICE_BT_APPS_SMMU_SIZE) {
		return ENODEV;
	}

	uint8_t cb_used[128];
	bzero(cb_used, sizeof(cb_used));
	int32_t free_24[2] = { -1, -1 };
	int32_t free_16[2] = { -1, -1 };
	int32_t free_lo[2] = { -1, -1 };
	int32_t sid_d6_smr = -1;
	int32_t sid_c3_smr = -1;
	uint32_t sid_d6_s2cr = 0u;
	uint32_t sid_c3_s2cr = 0u;

	for (uint32_t n = 0u; n < num_smrs && SMMU_SMR(n) < 0xc00u; n++) {
		uint32_t smr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SMR(n));
		if ((smr & VBT_SMMU_SMR_VALID) == 0u) {
			int32_t *bucket = (n >= VBT_SMMU_SCAN_START) ? free_24 :
			    ((n >= 16u) ? free_16 : free_lo);
			if (bucket[0] < 0) {
				bucket[0] = (int32_t)n;
			} else if (bucket[1] < 0) {
				bucket[1] = (int32_t)n;
			}
			continue;
		}
		uint32_t s2cr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_S2CR(n));
		uint32_t cb = s2cr & VBT_SMMU_S2CR_CBNDX_MASK;
		if (cb < num_cbs) {
			cb_used[cb] = 1u;
		}
		uint32_t stream = smr & 0x7fffu;
		uint32_t mask = (smr >> 16) & 0x7fffu;
		if (sid_c3_smr < 0 &&
		    ((stream ^ VENICE_BT_SMMU_SID_QUP3_WRAP) & ~mask) == 0u) {
			sid_c3_smr = (int32_t)n;
			sid_c3_s2cr = s2cr;
		}
		if (sid_d6_smr < 0 &&
		    ((stream ^ VENICE_BT_SMMU_SID_GPI_DMA3) & ~mask) == 0u) {
			sid_d6_smr = (int32_t)n;
			sid_d6_s2cr = s2cr;
		}
	}

	if (sid_d6_smr >= 0) {
		venice_bt.gpi_smr_idx = sid_d6_smr;
		venice_bt.gpi_smr2_idx = sid_c3_smr;
		venice_bt.gpi_active_s2cr = sid_d6_s2cr;
		int32_t d6_cb = -1;
		int32_t c3_cb = -1;
		uint32_t d6_cb_off = 0u;
		uint32_t c3_cb_off = 0u;
		bool d6_bypass = vbt_gpi_smmu_s2cr_is_bypass(sid_d6_s2cr, num_cbs,
		    num_pages, pagesize, &d6_cb, &d6_cb_off);
		uint32_t d6_stype = (sid_d6_s2cr & VBT_SMMU_S2CR_TYPE_MASK) >> VBT_SMMU_S2CR_TYPE_SHIFT;
		bool c3_ok = (sid_c3_smr >= 0) ?
		    vbt_gpi_smmu_s2cr_is_bypass(sid_c3_s2cr, num_cbs, num_pages, pagesize, &c3_cb, &c3_cb_off) :
		    (d6_stype == VBT_SMMU_S2CR_TYPE_BYPASS);
		venice_bt.gpi_cb_idx = d6_cb;
		if (d6_bypass && c3_ok) {
			uint64_t dma_pa = 0u;
			if (!vbt_gpi_dma_phys_valid(&dma_pa)) {
				hakios_say("VENICE-BTSPI-GPI-SMMU: reject d6=(%d,0x%x,cb=%d,byp=%u) c3=(%d,0x%x,ok=%u) pa=0x%llx\n",
				    sid_d6_smr, sid_d6_s2cr, d6_cb, d6_bypass ? 1u : 0u,
				    sid_c3_smr, sid_c3_s2cr, c3_ok ? 1u : 0u,
				    (unsigned long long)vbt_kvtophys(&g_vbt_dma));
				venice_bt.gpi_dma_smmu_restored = true;
				return EACCES;
			}
			venice_bt.gpi_cb_off = d6_cb_off;
			venice_bt.gpi_iova_base = dma_pa;
			venice_bt.gpi_dma_smmu_mod = false;
			venice_bt.gpi_dma_smmu_restored = true;
			return 0;
		}
		hakios_say("VENICE-BTSPI-GPI-SMMU: reject d6=(%d,0x%x,cb=%d,byp=%u) c3=(%d,0x%x,ok=%u) pa=0x%llx\n",
		    sid_d6_smr, sid_d6_s2cr, d6_cb, d6_bypass ? 1u : 0u,
		    sid_c3_smr, sid_c3_s2cr, c3_ok ? 1u : 0u,
		    (unsigned long long)vbt_kvtophys(&g_vbt_dma));
		venice_bt.gpi_dma_smmu_restored = true;
		return EACCES;
	}

	bool sidc3_matched = (sid_c3_smr >= 0);

	int32_t picks[2] = { -1, -1 };
	unsigned npicks = 0u;
	int32_t *buckets[3] = { free_24, free_16, free_lo };
	for (unsigned b = 0u; b < 3u && npicks < 2u; b++) {
		for (unsigned k = 0u; k < 2u && npicks < 2u; k++) {
			if (buckets[b][k] >= 0) {
				picks[npicks++] = buckets[b][k];
			}
		}
	}
	int32_t free_idx = picks[0];
	int32_t free_idx2 = sidc3_matched ? -1 : picks[1];
	if (free_idx < 0 || (!sidc3_matched && free_idx2 < 0)) {
		venice_bt.gpi_dma_smmu_restored = true;
		return ENODEV;
	}

	uint32_t idx = (uint32_t)free_idx;
	uint32_t saved_smr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SMR(idx));
	uint32_t saved_s2cr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_S2CR(idx));
	if ((saved_smr & VBT_SMMU_SMR_VALID) != 0u) {
		venice_bt.gpi_dma_smmu_restored = true;
		return EACCES;
	}

	uint64_t l1_pa = 0u;
	int pt_rc = vbt_gpi_smmu_build_pt(&l1_pa);
	if (pt_rc != 0) {
		venice_bt.gpi_dma_smmu_restored = true;
		return pt_rc;
	}

	/* Scan CBs in order 24..num_cbs-1, then 16..23, then 0..15 to avoid touch CB 16. */
	int32_t cb_sel = -1;
	uint32_t cb_off = 0u;
	uint32_t saved_sctlr = 0u;
	const uint32_t ranges[3][2] = {
		{ VBT_SMMU_SCAN_START, num_cbs },
		{ 16u, num_cbs < VBT_SMMU_SCAN_START ? num_cbs : VBT_SMMU_SCAN_START },
		{ 0u, num_cbs < 16u ? num_cbs : 16u },
	};
	for (unsigned r = 0u; r < 3u && cb_sel < 0; r++) {
		for (uint32_t cb = ranges[r][0]; cb < ranges[r][1]; cb++) {
			if (cb_used[cb] != 0u) {
				continue;
			}
			uint32_t cand_off = (num_pages + cb) * pagesize;
			uint32_t cand_sctlr = vbt_smmu_rd32(venice_bt.smmu_va, cand_off + SMMU_CB_SCTLR);
			if ((cand_sctlr & VBT_SMMU_CB_SCTLR_M) != 0u) {
				continue;
			}
			vbt_smmu_wr32(venice_bt.smmu_va, cand_off + SMMU_CB_SCTLR, 0u);
			vbt_smmu_wr32(venice_bt.smmu_va, VBT_SMMU_GR1_CBA2R(cb), VBT_SMMU_CBA2R_VA64);
			vbt_smmu_wr32(venice_bt.smmu_va, VBT_SMMU_GR1_CBAR(cb), VBT_SMMU_CBAR_STAGE_1);
			uint32_t rb_cba2r = vbt_smmu_rd32(venice_bt.smmu_va, VBT_SMMU_GR1_CBA2R(cb));
			uint32_t rb_cbar = vbt_smmu_rd32(venice_bt.smmu_va, VBT_SMMU_GR1_CBAR(cb));
			if ((rb_cba2r & 1u) == 0u || (rb_cbar & 0x30000u) != 0x10000u) {
				vbt_smmu_wr32(venice_bt.smmu_va, cand_off + SMMU_CB_SCTLR, cand_sctlr);
				continue;
			}
			cb_sel = (int32_t)cb;
			cb_off = cand_off;
			saved_sctlr = cand_sctlr;
			break;
		}
	}
	if (cb_sel < 0) {
		venice_bt.gpi_dma_smmu_restored = true;
		return ENODEV;
	}

	uint32_t cb_idx = (uint32_t)cb_sel;
	uint64_t ttbr0 = l1_pa | ((uint64_t)cb_idx << 48);
	uint32_t ttbr0_lo = (uint32_t)(ttbr0 & 0xffffffffu);
	uint32_t ttbr0_hi = (uint32_t)(ttbr0 >> 32);
	uint32_t want_s2cr = (VBT_SMMU_S2CR_TYPE_TRANS << VBT_SMMU_S2CR_TYPE_SHIFT) | cb_idx;
	uint32_t want_smr = VBT_SMMU_SMR_VALID | VENICE_BT_SMMU_SID_GPI_DMA3;

	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_TCR2, VBT_SMMU_TCR2_VAL);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_TCR, VBT_SMMU_TCR_36_BITS);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_TTBR0, ttbr0_lo);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_TTBR0 + 4u, ttbr0_hi);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + VBT_SMMU_CB_TTBR1_LO, 0u);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + VBT_SMMU_CB_TTBR1_HI, 0u);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_MAIR0, VBT_SMMU_MAIR0_VAL);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + VBT_SMMU_CB_MAIR1, 0u);
	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_FSR, VBT_SMMU_CB_FSR_ALL);

	if (vbt_gpi_cb_tlb_sync(cb_off, cb_idx) != 0) {
		vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR, saved_sctlr);
		venice_bt.gpi_dma_smmu_restored = true;
		return ETIMEDOUT;
	}

	vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR, VBT_SMMU_CB_SCTLR_EN_VAL);
	vbt_smmu_wr32(venice_bt.smmu_va, SMMU_S2CR(idx), want_s2cr);
	vbt_smmu_wr32(venice_bt.smmu_va, SMMU_SMR(idx), want_smr);
	vbt_dmb_sy();

	uint32_t got_smr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SMR(idx));
	uint32_t got_s2cr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_S2CR(idx));
	uint32_t got_sctlr = vbt_smmu_rd32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR);
	uint32_t got_ttbr0_lo = vbt_smmu_rd32(venice_bt.smmu_va, cb_off + SMMU_CB_TTBR0);
	uint32_t got_ttbr0_hi = vbt_smmu_rd32(venice_bt.smmu_va, cb_off + SMMU_CB_TTBR0 + 4u);
	uint32_t got_tcr = vbt_smmu_rd32(venice_bt.smmu_va, cb_off + SMMU_CB_TCR);

	bool ok = (got_smr == want_smr) &&
	    ((got_s2cr & 0x300ffu) == cb_idx) &&
	    ((got_sctlr & VBT_SMMU_CB_SCTLR_M) != 0u) &&
	    (got_ttbr0_lo == ttbr0_lo) &&
	    (got_ttbr0_hi == ttbr0_hi) &&
	    ((got_tcr & 0x3fu) == VBT_SMMU_TCR_T0SZ_36);
	if (!ok) {
		vbt_smmu_wr32(venice_bt.smmu_va, SMMU_SMR(idx), saved_smr);
		vbt_smmu_wr32(venice_bt.smmu_va, SMMU_S2CR(idx), saved_s2cr);
		vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR, saved_sctlr);
		(void)vbt_gpi_cb_tlb_sync(cb_off, cb_idx);
		vbt_dmb_sy();
		venice_bt.gpi_dma_smmu_restored = true;
		return EACCES;
	}

	venice_bt.gpi_smr_idx = (int32_t)idx;
	venice_bt.gpi_cb_idx = (int32_t)cb_idx;
	venice_bt.gpi_cb_off = cb_off;
	venice_bt.gpi_saved_smr = saved_smr;
	venice_bt.gpi_saved_s2cr = saved_s2cr;
	venice_bt.gpi_saved_sctlr = saved_sctlr;
	venice_bt.gpi_active_s2cr = got_s2cr;
	venice_bt.gpi_iova_base = VENICE_BT_GPI_IOVA_BASE;
	venice_bt.gpi_dma_smmu_mod = true;
	venice_bt.gpi_dma_smmu_restored = false;

	if (free_idx2 >= 0) {
		uint32_t idx2 = (uint32_t)free_idx2;
		uint32_t saved_smr2 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SMR(idx2));
		uint32_t saved_s2cr2 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_S2CR(idx2));
		if ((saved_smr2 & VBT_SMMU_SMR_VALID) != 0u) {
			vbt_smmu_wr32(venice_bt.smmu_va, SMMU_SMR(idx), saved_smr);
			vbt_smmu_wr32(venice_bt.smmu_va, SMMU_S2CR(idx), saved_s2cr);
			vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR, saved_sctlr);
			(void)vbt_gpi_cb_tlb_sync(cb_off, cb_idx);
			vbt_dmb_sy();
			venice_bt.gpi_dma_smmu_mod = false;
			venice_bt.gpi_dma_smmu_restored = true;
			return EACCES;
		}
		uint32_t want_smr2 = VBT_SMMU_SMR_VALID | VENICE_BT_SMMU_SID_QUP3_WRAP;
		vbt_smmu_wr32(venice_bt.smmu_va, SMMU_S2CR(idx2), want_s2cr);
		vbt_smmu_wr32(venice_bt.smmu_va, SMMU_SMR(idx2), want_smr2);
		vbt_dmb_sy();
		uint32_t got_smr2 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SMR(idx2));
		uint32_t got_s2cr2 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_S2CR(idx2));
		if (got_smr2 != want_smr2 || (got_s2cr2 & 0x300ffu) != cb_idx) {
			vbt_smmu_wr32(venice_bt.smmu_va, SMMU_SMR(idx2), saved_smr2);
			vbt_smmu_wr32(venice_bt.smmu_va, SMMU_S2CR(idx2), saved_s2cr2);
			vbt_smmu_wr32(venice_bt.smmu_va, SMMU_SMR(idx), saved_smr);
			vbt_smmu_wr32(venice_bt.smmu_va, SMMU_S2CR(idx), saved_s2cr);
			vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR, saved_sctlr);
			(void)vbt_gpi_cb_tlb_sync(cb_off, cb_idx);
			vbt_dmb_sy();
			venice_bt.gpi_dma_smmu_mod = false;
			venice_bt.gpi_dma_smmu_restored = true;
			return EACCES;
		}
		venice_bt.gpi_smr2_idx = (int32_t)idx2;
		venice_bt.gpi_saved_smr2 = saved_smr2;
		venice_bt.gpi_saved_s2cr2 = saved_s2cr2;
		venice_bt.gpi_dma_smr2_mod = true;
	}
	return 0;
}

static void
vbt_gpi_smmu_restore(void)
{
	if (!venice_bt.gpi_dma_smmu_mod || venice_bt.gpi_smr_idx < 0 || venice_bt.smmu_va == 0) {
		if (!venice_bt.gpi_dma_smmu_mod) {
			if (venice_bt.smmu_va != 0) {
				venice_bt.gpi_sgfsr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SGFSR);
				if (venice_bt.gpi_cb_idx >= 0 && venice_bt.gpi_cb_off != 0u) {
					venice_bt.gpi_cbfsr = vbt_smmu_rd32(venice_bt.smmu_va,
					    venice_bt.gpi_cb_off + SMMU_CB_FSR);
				}
			}
			venice_bt.gpi_dma_smmu_restored = true;
		}
		return;
	}
	uint32_t idx = (uint32_t)venice_bt.gpi_smr_idx;
	uint32_t cb_off = venice_bt.gpi_cb_off;
	venice_bt.gpi_sgfsr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SGFSR);
	if (venice_bt.gpi_cb_idx >= 0) {
		venice_bt.gpi_cbfsr = vbt_smmu_rd32(venice_bt.smmu_va, cb_off + SMMU_CB_FSR);
	}
	bool smr2_ok = true;
	int32_t restored_idx2 = -1;
	if (venice_bt.gpi_dma_smr2_mod && venice_bt.gpi_smr2_idx >= 0) {
		restored_idx2 = venice_bt.gpi_smr2_idx;
		uint32_t idx2 = (uint32_t)restored_idx2;
		vbt_smmu_wr32(venice_bt.smmu_va, SMMU_SMR(idx2), venice_bt.gpi_saved_smr2);
		vbt_smmu_wr32(venice_bt.smmu_va, SMMU_S2CR(idx2), venice_bt.gpi_saved_s2cr2);
		venice_bt.gpi_dma_smr2_mod = false;
	}
	vbt_smmu_wr32(venice_bt.smmu_va, SMMU_SMR(idx), venice_bt.gpi_saved_smr);
	vbt_smmu_wr32(venice_bt.smmu_va, SMMU_S2CR(idx), venice_bt.gpi_saved_s2cr);
	bool sctlr_ok = true;
	if (venice_bt.gpi_cb_idx >= 0) {
		vbt_smmu_wr32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR, venice_bt.gpi_saved_sctlr);
		(void)vbt_gpi_cb_tlb_sync(cb_off, (uint32_t)venice_bt.gpi_cb_idx);
		sctlr_ok = (vbt_smmu_rd32(venice_bt.smmu_va, cb_off + SMMU_CB_SCTLR) ==
		    venice_bt.gpi_saved_sctlr);
	}
	vbt_dmb_sy();
	if (restored_idx2 >= 0) {
		uint32_t idx2 = (uint32_t)restored_idx2;
		uint32_t got_smr2 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SMR(idx2));
		uint32_t got_s2cr2 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_S2CR(idx2));
		smr2_ok = (got_smr2 == venice_bt.gpi_saved_smr2 &&
		    got_s2cr2 == venice_bt.gpi_saved_s2cr2);
	}
	uint32_t got_smr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SMR(idx));
	uint32_t got_s2cr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_S2CR(idx));
	venice_bt.gpi_dma_smmu_mod = false;
	venice_bt.gpi_dma_smmu_restored = (got_smr == venice_bt.gpi_saved_smr &&
	    got_s2cr == venice_bt.gpi_saved_s2cr && sctlr_ok && smr2_ok);
}

static bool
vbt_gpi_tlmm_apply_func1(void)
{
	/* vendor_boot-0-merged.dts:10751..10781 & uefi_dtb-9.dts:613..628 (gpio24..27 func=1, 6 mA) */
	static const uint32_t pulls[4] = {
		VBT_TLMM_PULL_NONE,
		VBT_TLMM_PULL_DOWN,
		VBT_TLMM_PULL_DOWN,
		VBT_TLMM_PULL_UP,
	};
	for (unsigned i = 0u; i < 4u; i++) {
		if (venice_bt.spi_pin_va[i] == 0) {
			return false;
		}
	}
	for (unsigned i = 0u; i < 4u; i++) {
		vbt_tlmm_set_apps_pin(venice_bt.spi_pin_va[i],
		    pulls[i] | VBT_TLMM_CFG_FUNC(1u) | VBT_TLMM_CFG_DRIVE_MA(6u), 0u);
	}
	venice_bt.pins_saved = true;
	spin_us(50u);
	return true;
}

static void
vbt_gpi_se_select_gpi_mode(void)
{
	vbt_se_wr32(VBT_SE_GSI_EVENT_EN, 0u);
	vbt_se_wr32(VBT_GENI_M_IRQ_CLEAR, 0xffffffffu);
	vbt_se_wr32(VBT_GENI_S_IRQ_CLEAR, 0xffffffffu);
	vbt_se_wr32(VBT_SE_DMA_TX_IRQ_CLR, 0xffffffffu);
	vbt_se_wr32(VBT_SE_DMA_RX_IRQ_CLR, 0xffffffffu);
	vbt_se_wr32(VBT_SE_IRQ_EN, 0xffffffffu);
	vbt_se_wr32(VBT_SE_IRQ_EN, 0u);
	uint32_t m_en = vbt_se_rd32(VBT_GENI_M_IRQ_EN);
	vbt_se_wr32(VBT_GENI_M_IRQ_EN, m_en & ~VBT_GENI_M_IRQ_GPI_MASK);
	vbt_se_wr32(VBT_GENI_DMA_MODE_EN, 1u);
	uint32_t ev_en = vbt_se_rd32(VBT_SE_GSI_EVENT_EN);
	vbt_se_wr32(VBT_SE_GSI_EVENT_EN, ev_en | 0xfu);
	vbt_se_wr32(VBT_GENI_CGC_CTRL, 0x7fu);
	vbt_se_wr32(VBT_GENI_OUTPUT_CTRL, 0x7fu);
	venice_bt.gpi_dma_se_saved = true;
}

static void
vbt_gpi_config_polled_irqs(uint32_t g)
{
	vbt_gpi_wr32(VBT_GPI_TYPE_IRQ_MSK(g), 0u);
	vbt_gpi_wr32(VBT_GPI_SRC_CH_IRQ_MSK(g), 0u);
	vbt_gpi_wr32(VBT_GPI_SRC_EV_IRQ_MSK(g), 0u);
	vbt_gpi_wr32(VBT_GPI_SRC_IEOB_MSK(g), 0u);
	vbt_gpi_wr32(VBT_GPI_GLOB_IRQ_EN(g), 0u);
	vbt_gpi_wr32(VBT_GPI_GPII_IRQ_EN(g), 0u);
	uint32_t glob = vbt_gpi_rd32(VBT_GPI_GLOB_IRQ_STTS(g));
	vbt_gpi_wr32(VBT_GPI_GLOB_IRQ_CLR(g), glob);
	uint32_t gen = vbt_gpi_rd32(VBT_GPI_GPII_IRQ_STTS(g));
	vbt_gpi_wr32(VBT_GPI_GPII_IRQ_CLR(g), gen);
	vbt_gpi_wr32(VBT_GPI_MSI_BASE_LSB(g), 0u);
	vbt_gpi_wr32(VBT_GPI_MSI_BASE_MSB(g), 0u);
	vbt_gpi_wr32(VBT_GPI_CNTXT_SCRATCH_0(g), 0u);
	vbt_gpi_wr32(VBT_GPI_CNTXT_SCRATCH_1(g), 0u);
	vbt_gpi_wr32(VBT_GPI_ERROR_LOG(g), 0u);
	vbt_gpi_wr32(VBT_GPI_CNTXT_INTSET(g), 1u);
}

static int
vbt_gsi_cmd_wait(uint32_t g, bool is_ev, uint32_t id, uint32_t opcode, uint32_t wanted_state)
{
	uint32_t cmd_off = is_ev ? VBT_GPI_EV_CH_CMD(g) : VBT_GPI_CH_CMD(g);
	uint32_t cnt_off = is_ev ? VBT_GPI_EV_CNTXT_0(g, id) : VBT_GPI_CH_CNTXT_0(g, id);
	uint32_t clr_off = is_ev ? VBT_GPI_SRC_EV_IRQ_CLR(g) : VBT_GPI_SRC_CH_IRQ_CLR(g);
	uint32_t state = 0xffu;

	vbt_gpi_wr32(cmd_off, (opcode << 24) | (id & 0xffu));
	for (uint32_t i = 0u; i < 200u; i++) {
		state = (vbt_gpi_rd32(cnt_off) >> 20) & 0xfu;
		if (state == wanted_state) {
			break;
		}
		spin_us(50u);
	}
	vbt_gpi_wr32(clr_off, 1u << id);
	return (state == wanted_state) ? 0 : ETIMEDOUT;
}

static void
vbt_gpi_teardown_gpii(uint32_t g)
{
	(void)vbt_gsi_cmd_wait(g, false, 0u, VBT_GSI_CH_CMD_STOP, VBT_GSI_STATE_STOPPED);
	(void)vbt_gsi_cmd_wait(g, false, 1u, VBT_GSI_CH_CMD_STOP, VBT_GSI_STATE_STOPPED);
	(void)vbt_gsi_cmd_wait(g, false, 0u, VBT_GSI_CH_CMD_RESET, VBT_GSI_STATE_ALLOCATED);
	(void)vbt_gsi_cmd_wait(g, false, 1u, VBT_GSI_CH_CMD_RESET, VBT_GSI_STATE_ALLOCATED);
	(void)vbt_gsi_cmd_wait(g, false, 0u, VBT_GSI_CH_CMD_DEALLOC, VBT_GSI_STATE_NOT_ALLOC);
	(void)vbt_gsi_cmd_wait(g, false, 1u, VBT_GSI_CH_CMD_DEALLOC, VBT_GSI_STATE_NOT_ALLOC);
	(void)vbt_gsi_cmd_wait(g, true, 0u, VBT_GSI_CH_CMD_RESET, VBT_GSI_STATE_ALLOCATED);
	(void)vbt_gsi_cmd_wait(g, true, 0u, VBT_GSI_CH_CMD_DEALLOC, VBT_GSI_STATE_NOT_ALLOC);
}

static void
vbt_gpi_stream_teardown(bool for_fallback)
{
	if (venice_bt.gpi_va != 0 && venice_bt.gpi_gpii >= 0 &&
	    (venice_bt.gpi_dma_active || venice_bt.gpi_dma_se_saved)) {
		uint32_t g = (uint32_t)venice_bt.gpi_gpii;
		venice_bt.gpi_errlog_last = vbt_gpi_rd32(VBT_GPI_ERROR_LOG(g));
		vbt_gpi_teardown_gpii(g);
	}
	venice_bt.gpi_dma_active = false;
	if (venice_bt.gpi_dma_se_saved && venice_bt.se_va != 0 && venice_bt.se_saved) {
		for (size_t i = VBT_SE_SAVE_COUNT; i > 0u; i--) {
			vbt_se_wr32(vbt_se_save_offs[i - 1u], venice_bt.orig_se_regs[i - 1u]);
		}
		venice_bt.gpi_dma_se_saved = false;
	}
	vbt_gpi_smmu_restore();
	if (for_fallback) {
		venice_bt.gpi_dma_fallback = true;
	}
	if (venice_bt.gpi_dma_req) {
		vbt_gpi_log_summary();
	}
}

struct vbt_gpi_poll {
	uint32_t ev_rp0;
	uint32_t want_tx_rp;
	uint32_t want_rx_rp;
	uint32_t ch0_rp, ch1_rp, ev_rp;
	uint32_t sw_idx0;
	uint32_t n_ev;
	uint32_t first_ev[4];
	uint32_t code;
	bool ok;
	bool err;
	bool rp_only;
};

static uint32_t
vbt_gpi_ev_scan(uint32_t *sw_idx, struct vbt_gpi_poll *p)
{
	uint32_t found = 0u;
	vbt_dcache_flush(&g_vbt_dma.ev_ring[0], sizeof(g_vbt_dma.ev_ring));
	for (uint32_t n = 0u; n < VBT_GPI_EV_SLOTS; n++) {
		const volatile uint32_t *ev = (const volatile uint32_t *)&g_vbt_dma.ev_ring[*sw_idx & VBT_GPI_EV_MASK].dw[0];
		uint32_t d0 = ev[0], d1 = ev[1], d2 = ev[2], d3 = ev[3];
		uint32_t type = VBT_GPI_EV_DW3_TYPE(d3);
		if (type == 0u) {
			break;
		}
		if (p->n_ev == 0u) {
			p->first_ev[0] = d0;
			p->first_ev[1] = d1;
			p->first_ev[2] = d2;
			p->first_ev[3] = d3;
		}
		p->n_ev++;
		found++;
		*sw_idx = (*sw_idx + 1u) & VBT_GPI_EV_MASK;
		if (type == VBT_GPI_EV_TYPE_XFER_COMPL &&
		    VBT_GPI_EV_DW3_CHID(d3) == VBT_GPI_TX_CHID) {
			uint32_t code = VBT_GPI_EV_DW2_CODE(d2);
			if (code == VBT_GPI_EV_CODE_SUCCESS || code == VBT_GPI_EV_CODE_EOT) {
				p->code = code;
				p->ok = true;
			} else if (code == VBT_GPI_EV_CODE_UNEXP_ERR) {
				p->code = code;
				p->err = true;
			}
		}
	}
	return found;
}

static void
vbt_gpi_poll_completion(uint32_t g, uint32_t *sw_idx, uint32_t iters, uint32_t step_us,
    struct vbt_gpi_poll *p)
{
	uint32_t rp_settle = 0u;

	p->sw_idx0 = *sw_idx;
	p->ch0_rp = p->ch1_rp = 0u;
	p->ev_rp = p->ev_rp0;
	for (uint32_t i = 0u; i < iters; i++) {
		(void)vbt_gpi_ev_scan(sw_idx, p);
		if (p->ok || p->err) {
			break;
		}
		p->ch0_rp = vbt_gpi_rd32(VBT_GPI_CH_CNTXT_REG(g, 0u, VBT_GPI_CNTXT_RING_RP_LSB));
		p->ch1_rp = vbt_gpi_rd32(VBT_GPI_CH_CNTXT_REG(g, 1u, VBT_GPI_CNTXT_RING_RP_LSB));
		p->ev_rp = vbt_gpi_rd32(VBT_GPI_EV_CNTXT_REG(g, 0u, VBT_GPI_CNTXT_RING_RP_LSB));
		if (p->ch0_rp == p->want_tx_rp && p->ch1_rp == p->want_rx_rp && p->ev_rp != p->ev_rp0) {
			(void)vbt_gpi_ev_scan(sw_idx, p);
			if (p->ok || p->err) {
				break;
			}
			if (++rp_settle >= 5u) {
				p->ok = true;
				p->rp_only = true;
				break;
			}
		}
		spin_us(step_us);
	}
}

static void
vbt_gpi_ev_recycle(uint32_t g, uint64_t ev_pa, uint32_t from_idx, uint32_t to_idx)
{
	uint32_t idx = from_idx & VBT_GPI_EV_MASK;

	for (uint32_t n = 0u; n < VBT_GPI_EV_SLOTS && idx != (to_idx & VBT_GPI_EV_MASK); n++) {
		bzero(&g_vbt_dma.ev_ring[idx], sizeof(g_vbt_dma.ev_ring[idx]));
		idx = (idx + 1u) & VBT_GPI_EV_MASK;
	}
	vbt_dcache_flush(&g_vbt_dma.ev_ring[0], sizeof(g_vbt_dma.ev_ring));
	vbt_dsb_st();
	vbt_gpi_wr32(VBT_GPI_EV_DOORBELL_HI(g, 0u), (uint32_t)(ev_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_EV_DOORBELL(g, 0u),
	    (uint32_t)(ev_pa + (uint64_t)((to_idx + VBT_GPI_EV_SLOTS - 1u) & VBT_GPI_EV_MASK) * 16u));
	vbt_gpi_wr32(VBT_GPI_SRC_IEOB_CLR(g), VBT_GPI_SRC_IEOB_CLR_BIT);
}

static void
vbt_gpi_log_xfer_diag(uint32_t g, const char *tag, const struct vbt_gpi_poll *p)
{
	uint32_t errlog = vbt_gpi_rd32(VBT_GPI_ERROR_LOG(g));
	uint32_t glob = vbt_gpi_rd32(VBT_GPI_GLOB_IRQ_STTS(g));
	uint32_t gen = vbt_gpi_rd32(VBT_GPI_GPII_IRQ_STTS(g));
	uint32_t sgfsr = 0u, gs1 = 0u, cbfsr = 0u, far_lo = 0u, far_hi = 0u, fsynr0 = 0u;

	venice_bt.gpi_errlog_last = errlog;
	if (venice_bt.smmu_va != 0) {
		sgfsr = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SGFSR);
		gs1 = vbt_smmu_rd32(venice_bt.smmu_va, SMMU_SGFSYNR1);
		if (venice_bt.gpi_cb_idx >= 0 && venice_bt.gpi_cb_off != 0u) {
			uint32_t cb = venice_bt.gpi_cb_off;
			cbfsr = vbt_smmu_rd32(venice_bt.smmu_va, cb + SMMU_CB_FSR);
			far_lo = vbt_smmu_rd32(venice_bt.smmu_va, cb + SMMU_CB_FAR);
			far_hi = vbt_smmu_rd32(venice_bt.smmu_va, cb + SMMU_CB_FAR + 4u);
			fsynr0 = vbt_smmu_rd32(venice_bt.smmu_va, cb + SMMU_CB_FSYNR0);
		}
		venice_bt.gpi_sgfsr = sgfsr;
		venice_bt.gpi_cbfsr = cbfsr;
	}
	snprintf(venice_bt.gpi_log_line, sizeof(venice_bt.gpi_log_line),
	    "VENICE-BTSPI-GPI-DIAG: %s g=%u ch0rp=0x%x/0x%x ch1rp=0x%x/0x%x evrp=0x%x/0x%x "
	    "n_ev=%u errlog=0x%x glob=0x%x gen=0x%x sgfsr=0x%x gs1=0x%x cb=%d cbfsr=0x%x far=0x%08x%08x fsynr0=0x%x\n",
	    tag, g, p->ch0_rp, p->want_tx_rp, p->ch1_rp, p->want_rx_rp, p->ev_rp, p->ev_rp0,
	    p->n_ev, errlog, glob, gen, sgfsr, gs1, venice_bt.gpi_cb_idx, cbfsr, far_hi, far_lo, fsynr0);
	hakios_say("%s", venice_bt.gpi_log_line);
}

static void
vbt_gpi_build_duplex_tres(struct vbt_gpi_tre *t0, struct vbt_gpi_tre *t1, struct vbt_gpi_tre *t2,
    struct vbt_gpi_tre *r0, uint32_t div, uint32_t xfer_len,
    const uint8_t *txbuf, uint64_t txb_pa, uint64_t rxb_pa)
{
	t0->dw[0] = ((8u - 4u) & 0x1fu) | VBT_GPI_CONFIG0_PACK_EN;
	t0->dw[1] = 0u;
	t0->dw[2] = div & 0xfffu;
	t0->dw[3] = VBT_GPI_TRE_TYPE_CONFIG0 | VBT_GPI_TRE_CHAIN;

	t1->dw[0] = VBT_GPI_SPI_GO_CMD_DUPLEX;
	t1->dw[1] = 0u;
	t1->dw[2] = 0u;
	t1->dw[3] = VBT_GPI_TRE_TYPE_GO | VBT_GPI_TRE_LINK | VBT_GPI_TRE_CHAIN;

	if (xfer_len <= 8u) {
		t2->dw[0] = 0u;
		t2->dw[1] = 0u;
		memcpy(&t2->dw[0], txbuf, xfer_len);
		t2->dw[2] = xfer_len & 0xffffffu;
		t2->dw[3] = VBT_GPI_TRE_TYPE_DMA_IMM | VBT_GPI_TRE_IEOT;
	} else {
		t2->dw[0] = (uint32_t)txb_pa;
		t2->dw[1] = (uint32_t)(txb_pa >> 32);
		t2->dw[2] = xfer_len & 0xffffffu;
		t2->dw[3] = VBT_GPI_TRE_TYPE_DMA | VBT_GPI_TRE_IEOT;
	}

	r0->dw[0] = (uint32_t)rxb_pa;
	r0->dw[1] = (uint32_t)(rxb_pa >> 32);
	r0->dw[2] = xfer_len & 0xffffffu;
	r0->dw[3] = VBT_GPI_TRE_TYPE_DMA;
}

static int
vbt_gpi_stream_xfer(const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	if (!venice_bt.gpi_dma_active || venice_bt.gpi_gpii < 0 ||
	    length == 0u || length > VBT_GPI_DMA_BUF_LEN) {
		return EINVAL;
	}
	uint32_t g = (uint32_t)venice_bt.gpi_gpii;
	uint64_t dma_pa = venice_bt.gpi_iova_base != 0u ? venice_bt.gpi_iova_base : vbt_kvtophys(&g_vbt_dma);
	if (dma_pa == 0u) {
		return ENODEV;
	}
	uint64_t t0 = now_us();
	uint64_t ev_pa = dma_pa + (uint64_t)offsetof(struct vbt_gpi_dma_area, ev_ring);
	uint64_t tx_pa = dma_pa + (uint64_t)offsetof(struct vbt_gpi_dma_area, tx_ring);
	uint64_t rx_pa = dma_pa + (uint64_t)offsetof(struct vbt_gpi_dma_area, rx_ring);
	uint64_t txb_pa = dma_pa + (uint64_t)offsetof(struct vbt_gpi_dma_area, tx_buf);
	uint64_t rxb_pa = dma_pa + (uint64_t)offsetof(struct vbt_gpi_dma_area, rx_buf);

	if (tx != NULL) {
		memcpy(g_vbt_dma.tx_buf, tx, length);
	} else {
		bzero(g_vbt_dma.tx_buf, length);
	}
	bzero(g_vbt_dma.rx_buf, length);

	uint32_t t0_idx = venice_bt.gpi_tx_wp & VBT_GPI_CH_MASK;
	uint32_t t1_idx = (venice_bt.gpi_tx_wp + 1u) & VBT_GPI_CH_MASK;
	uint32_t t2_idx = (venice_bt.gpi_tx_wp + 2u) & VBT_GPI_CH_MASK;
	uint32_t r0_idx = venice_bt.gpi_rx_wp & VBT_GPI_CH_MASK;

	vbt_gpi_build_duplex_tres(&g_vbt_dma.tx_ring[t0_idx], &g_vbt_dma.tx_ring[t1_idx],
	    &g_vbt_dma.tx_ring[t2_idx], &g_vbt_dma.rx_ring[r0_idx],
	    venice_bt.gpi_div, length, g_vbt_dma.tx_buf, txb_pa, rxb_pa);

	vbt_dcache_flush(&g_vbt_dma.tx_ring[0], sizeof(g_vbt_dma.tx_ring));
	vbt_dcache_flush(&g_vbt_dma.rx_ring[0], sizeof(g_vbt_dma.rx_ring));
	vbt_dcache_flush(g_vbt_dma.tx_buf, length);
	vbt_dcache_flush(g_vbt_dma.rx_buf, length);
	vbt_dsb_st();

	uint32_t next_tx = (venice_bt.gpi_tx_wp + 3u) & VBT_GPI_CH_MASK;
	uint32_t next_rx = (venice_bt.gpi_rx_wp + 1u) & VBT_GPI_CH_MASK;
	struct vbt_gpi_poll p;
	bzero(&p, sizeof(p));
	p.want_tx_rp = (uint32_t)(tx_pa + (uint64_t)next_tx * 16u);
	p.want_rx_rp = (uint32_t)(rx_pa + (uint64_t)next_rx * 16u);
	p.ev_rp0 = vbt_gpi_rd32(VBT_GPI_EV_CNTXT_REG(g, 0u, VBT_GPI_CNTXT_RING_RP_LSB));
	uint32_t sw_idx = venice_bt.gpi_ev_idx & VBT_GPI_EV_MASK;
	uint32_t sw_idx0 = sw_idx;

	vbt_gpi_wr32(VBT_GPI_CH_DOORBELL_HI(g, 1u), (uint32_t)(rx_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_CH_DOORBELL(g, 1u), p.want_rx_rp);
	vbt_gpi_wr32(VBT_GPI_CH_DOORBELL_HI(g, 0u), (uint32_t)(tx_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_CH_DOORBELL(g, 0u), p.want_tx_rp);

	vbt_gpi_poll_completion(g, &sw_idx, 1000u, 20u, &p);
	uint64_t t1 = now_us();
	venice_bt.gpi_last_xfer_us = t1 >= t0 ? (uint32_t)(t1 - t0) : 0u;
	venice_bt.gpi_ev_code_last = p.code;

	if (!p.ok || p.err) {
		venice_bt.gpi_ev_idx = sw_idx;
		if (venice_bt.gpi_errs == 0u) {
			vbt_gpi_log_xfer_diag(g, p.err ? "xfer_err" : "xfer_timeout", &p);
		}
		if (sw_idx != sw_idx0) {
			vbt_gpi_ev_recycle(g, ev_pa, sw_idx0, sw_idx);
		}
		venice_bt.gpi_errs++;
		venice_bt.gpi_consec_err++;
		if (venice_bt.gpi_consec_err >= VBT_GPI_CONSEC_ERR_MAX) {
			vbt_gpi_stream_teardown(true);
			if (vbt_bb_prepare_pins("gpi_err_fallback")) {
				venice_bt.use_bitbang = true;
			}
		}
		return p.err ? EIO : ETIMEDOUT;
	}
	if (p.rp_only) {
		venice_bt.gpi_rp_only++;
		sw_idx = ((p.ev_rp - (uint32_t)ev_pa) / 16u) & VBT_GPI_EV_MASK;
	}
	vbt_dcache_flush(g_vbt_dma.rx_buf, length);
	vbt_gpi_ev_recycle(g, ev_pa, sw_idx0, sw_idx);
	venice_bt.gpi_ev_idx = sw_idx;
	venice_bt.gpi_tx_wp = next_tx;
	venice_bt.gpi_rx_wp = next_rx;
	venice_bt.gpi_xfers++;
	venice_bt.gpi_consec_err = 0u;
	if (rx != NULL) {
		memcpy(rx, g_vbt_dma.rx_buf, length);
	}
	return 0;
}

static int
vbt_gpi_stream_init(void)
{
	const uint32_t ev_ring_bytes = VBT_GPI_EV_SLOTS * 16u;
	const uint32_t ch_ring_bytes = VBT_GPI_CH_SLOTS * 16u;
	uint32_t div = VBT_GPI_DEFAULT_DIV;

	venice_bt.gpi_dma_req = true;
	venice_bt.gpi_dma_active = false;
	venice_bt.gpi_dma_fallback = false;
	venice_bt.gpi_dma_se_saved = false;
	venice_bt.gpi_gpii = -1;
	venice_bt.gpi_init_rc = 0;

	(void)PE_parse_boot_argn("bt_gpi_div", &div, sizeof(div));
	if (div == 0u) {
		div = 1u;
	} else if (div > 0xfffu) {
		div = 0xfffu;
	}
	venice_bt.gpi_div = div;

	int picked = vbt_gpi_scan_idle_gpii();
	if (picked < 0) {
		venice_bt.gpi_init_rc = (picked == -ENODEV) ? ENODEV : EBUSY;
		venice_bt.gpi_dma_fallback = true;
		vbt_gpi_log_summary();
		return venice_bt.gpi_init_rc;
	}
	venice_bt.gpi_gpii = (int32_t)picked;
	uint32_t g = (uint32_t)picked;

	if (venice_bt.smmu_va == 0) {
		venice_bt.smmu_va = ml_io_map(VENICE_BT_APPS_SMMU_BASE, VENICE_BT_APPS_SMMU_SIZE);
	}
	if (venice_bt.smmu_va == 0 || venice_bt.se_va == 0) {
		venice_bt.gpi_init_rc = ENODEV;
		venice_bt.gpi_dma_fallback = true;
		vbt_gpi_log_summary();
		return ENODEV;
	}

	int err = vbt_gpi_smmu_arm();
	if (err != 0) {
		venice_bt.gpi_init_rc = err;
		venice_bt.gpi_dma_fallback = true;
		vbt_gpi_log_summary();
		return err;
	}
	if (!vbt_gpi_tlmm_apply_func1()) {
		venice_bt.gpi_init_rc = ENODEV;
		vbt_gpi_stream_teardown(true);
		return ENODEV;
	}
	vbt_gpi_se_select_gpi_mode();

	bzero(&g_vbt_dma, sizeof(g_vbt_dma));
	vbt_dcache_flush(&g_vbt_dma, sizeof(g_vbt_dma));
	vbt_dsb_sy();
	uint64_t dma_pa = venice_bt.gpi_iova_base != 0u ? venice_bt.gpi_iova_base : vbt_kvtophys(&g_vbt_dma);
	if (dma_pa == 0u) {
		venice_bt.gpi_init_rc = ENODEV;
		vbt_gpi_stream_teardown(true);
		return ENODEV;
	}
	uint64_t ev_pa = dma_pa + (uint64_t)offsetof(struct vbt_gpi_dma_area, ev_ring);
	uint64_t tx_pa = dma_pa + (uint64_t)offsetof(struct vbt_gpi_dma_area, tx_ring);
	uint64_t rx_pa = dma_pa + (uint64_t)offsetof(struct vbt_gpi_dma_area, rx_ring);

	vbt_gpi_config_polled_irqs(g);

	err = vbt_gsi_cmd_wait(g, true, 0u, VBT_GSI_CH_CMD_ALLOC, VBT_GSI_STATE_ALLOCATED);
	if (err != 0) {
		venice_bt.gpi_init_rc = err;
		vbt_gpi_stream_teardown(true);
		return err;
	}
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 0u), 2u | (1u << 16) | (16u << 24));
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 1u), ev_ring_bytes);
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 2u), (uint32_t)ev_pa);
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 3u), (uint32_t)(ev_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_EV_DOORBELL_HI(g, 0u), (uint32_t)(ev_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 8u), 0u);
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 10u), 0u);
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 11u), 0u);
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 12u), 0u);
	vbt_gpi_wr32(VBT_GPI_EV_CNTXT_REG(g, 0u, 13u), 0u);
	vbt_dsb_st();
	vbt_gpi_wr32(VBT_GPI_EV_DOORBELL(g, 0u), (uint32_t)(ev_pa + (uint64_t)(VBT_GPI_EV_SLOTS - 1u) * 16u));

	err = vbt_gsi_cmd_wait(g, false, 0u, VBT_GSI_CH_CMD_ALLOC, VBT_GSI_STATE_ALLOCATED);
	if (err != 0) {
		venice_bt.gpi_init_rc = err;
		vbt_gpi_stream_teardown(true);
		return err;
	}
	vbt_gpi_wr32(VBT_GPI_CH_CNTXT_REG(g, 0u, 0u), 2u | (1u << 3) | (16u << 24));
	vbt_gpi_wr32(VBT_GPI_CH_CNTXT_REG(g, 0u, 1u), ch_ring_bytes);
	vbt_gpi_wr32(VBT_GPI_CH_CNTXT_REG(g, 0u, 2u), (uint32_t)tx_pa);
	vbt_gpi_wr32(VBT_GPI_CH_CNTXT_REG(g, 0u, 3u), (uint32_t)(tx_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_CH_DOORBELL_HI(g, 0u), (uint32_t)(tx_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_CH_SCRATCH(g, 0u, 0u), VENICE_BT_GPI_SCRATCH0_TX);
	vbt_gpi_wr32(VBT_GPI_CH_SCRATCH(g, 0u, 1u), 0u);
	vbt_gpi_wr32(VBT_GPI_CH_SCRATCH(g, 0u, 2u), 0u);
	vbt_gpi_wr32(VBT_GPI_CH_SCRATCH(g, 0u, 3u), 0u);
	vbt_gpi_wr32(VBT_GPI_CH_QOS(g, 0u), 1u);
	vbt_dsb_st();

	err = vbt_gsi_cmd_wait(g, false, 1u, VBT_GSI_CH_CMD_ALLOC, VBT_GSI_STATE_ALLOCATED);
	if (err != 0) {
		venice_bt.gpi_init_rc = err;
		vbt_gpi_stream_teardown(true);
		return err;
	}
	vbt_gpi_wr32(VBT_GPI_CH_CNTXT_REG(g, 1u, 0u), 2u | (16u << 24));
	vbt_gpi_wr32(VBT_GPI_CH_CNTXT_REG(g, 1u, 1u), ch_ring_bytes);
	vbt_gpi_wr32(VBT_GPI_CH_CNTXT_REG(g, 1u, 2u), (uint32_t)rx_pa);
	vbt_gpi_wr32(VBT_GPI_CH_CNTXT_REG(g, 1u, 3u), (uint32_t)(rx_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_CH_DOORBELL_HI(g, 1u), (uint32_t)(rx_pa >> 32));
	vbt_gpi_wr32(VBT_GPI_CH_SCRATCH(g, 1u, 0u), VENICE_BT_GPI_SCRATCH0_RX);
	vbt_gpi_wr32(VBT_GPI_CH_SCRATCH(g, 1u, 1u), 0u);
	vbt_gpi_wr32(VBT_GPI_CH_SCRATCH(g, 1u, 2u), 0u);
	vbt_gpi_wr32(VBT_GPI_CH_SCRATCH(g, 1u, 3u), 0u);
	vbt_gpi_wr32(VBT_GPI_CH_QOS(g, 1u), 1u);
	vbt_dsb_st();

	err = vbt_gsi_cmd_wait(g, false, 0u, VBT_GSI_CH_CMD_START, VBT_GSI_STATE_STARTED);
	if (err == 0) {
		err = vbt_gsi_cmd_wait(g, false, 1u, VBT_GSI_CH_CMD_START, VBT_GSI_STATE_STARTED);
	}
	if (err != 0) {
		venice_bt.gpi_init_rc = err;
		vbt_gpi_stream_teardown(true);
		return err;
	}

	venice_bt.gpi_tx_wp = 0u;
	venice_bt.gpi_rx_wp = 0u;
	venice_bt.gpi_ev_idx = 0u;
	venice_bt.gpi_xfers = 0u;
	venice_bt.gpi_errs = 0u;
	venice_bt.gpi_consec_err = 0u;
	venice_bt.gpi_rp_only = 0u;
	venice_bt.gpi_errlog_last = 0u;
	venice_bt.gpi_ev_code_last = 0u;
	venice_bt.gpi_last_xfer_us = 0u;
	venice_bt.gpi_dma_active = true;
	vbt_gpi_log_summary();
	return 0;
}

static bool
vbt_geni_spi_configure(uint32_t spi_hz)
{
	vm_offset_t se_va = venice_bt.se_va;
	uint32_t src_hz = 19200000u;
	uint32_t divider;
	uint32_t if_dis, dma_en, fw_rev;
	uint32_t depth;
	uint32_t force_bb = 0u;
	uint32_t gpi_dma = 1u;
	uint32_t gpi_ro = 0u;

	if (se_va == 0) {
		return false;
	}
	fw_rev = rd(se_va + VBT_GENI_FW_REVISION_RO);
	if (fw_rev == 0xffffffffu || ((fw_rev >> 8) & 0xffu) != VBT_GENI_PROTO_SPI) {
		hakios_say("bt-uart: sm8950: spi18 fw=0x%x is not GENI SPI (expected proto 1)\n", fw_rev);
		return false;
	}

	for (size_t i = 0; i < VBT_SE_SAVE_COUNT; i++) {
		venice_bt.orig_se_regs[i] = rd(se_va + vbt_se_save_offs[i]);
	}
	venice_bt.se_saved = true;

	(void)PE_parse_boot_argn("bt_spi_bb", &force_bb, sizeof(force_bb));
	(void)PE_parse_boot_argn("bt_spi_gpi_dma", &gpi_dma, sizeof(gpi_dma));
	(void)PE_parse_boot_argn("bt_spi_gpi_ro", &gpi_ro, sizeof(gpi_ro));
	venice_bt.gpi_ro_req = (gpi_ro != 0u);
	if_dis = rd(se_va + VBT_GENI_IF_DISABLE_RO);
	dma_en = rd(se_va + VBT_GENI_DMA_MODE_EN);
	if (force_bb == 0u && gpi_dma == 0u &&
	    (if_dis & VBT_GENI_IF_DISABLE_FIFO) != 0u && (dma_en & 1u) != 0u) {
		wr(se_va + VBT_GENI_DMA_MODE_EN, dma_en & ~1u);
		if_dis = rd(se_va + VBT_GENI_IF_DISABLE_RO);
	}
	if (force_bb != 0u || (if_dis & VBT_GENI_IF_DISABLE_FIFO) != 0u) {
		const char *bb_reason = force_bb != 0u ? "bootarg" : "if_dis_0x1";
		if (force_bb == 0u && gpi_ro != 0u) {
			(void)vbt_gpi_scan_idle_gpii();
			bb_reason = "gpi_ro";
		} else if (force_bb == 0u && gpi_dma != 0u) {
			if (vbt_gpi_stream_init() == 0) {
				venice_bt.use_bitbang = false;
				return true;
			}
			bb_reason = "gpi_init_fail";
		}
		if (!vbt_bb_prepare_pins(bb_reason)) {
			hakios_say("bt-uart: sm8950: spi18 FIFO disabled (if_dis=0x%x dma_en=0x%x) and bit-bang pins unavailable\n",
			    if_dis, dma_en);
			return false;
		}
		venice_bt.use_bitbang = true;
		return true;
	}

	/* Ensure TLMM SPI18 pins (gpio24..27) select QUP3_SE5 if unmuxed; preserve originals for quiesce. */
	for (unsigned i = 0u; i < 4u; i++) {
		vm_offset_t pva = venice_bt.spi_pin_va[i];

		if (pva != 0 && ((venice_bt.orig_spi_cfg[i] >> 2) & 0xfu) == 0u) {
			vbt_tlmm_set_apps_pin(pva,
			    (venice_bt.orig_spi_cfg[i] & ~(0xfu << 2)) | VBT_TLMM_CFG_FUNC(1u),
			    venice_bt.orig_spi_io[i]);
			venice_bt.pins_saved = true;
		}
	}

	depth = venice_bt.tx_depth >= 4u ? venice_bt.tx_depth : 16u;
	wr(se_va + VBT_SE_GSI_EVENT_EN, 0u);
	wr(se_va + VBT_GENI_M_IRQ_CLEAR, 0xffffffffu);
	wr(se_va + VBT_GENI_S_IRQ_CLEAR, 0xffffffffu);
	wr(se_va + VBT_SE_DMA_TX_IRQ_CLR, 0xffffffffu);
	wr(se_va + VBT_SE_DMA_RX_IRQ_CLR, 0xffffffffu);

	wr(se_va + VBT_GENI_CGC_CTRL, rd(se_va + VBT_GENI_CGC_CTRL) | 0x7fu);
	wr(se_va + VBT_SE_DMA_GENERAL_CFG, rd(se_va + VBT_SE_DMA_GENERAL_CFG) | 0xfu);
	wr(se_va + VBT_GENI_OUTPUT_CTRL, 0x7fu);
	wr(se_va + VBT_GENI_FORCE_DEFAULT, 1u);
	wr(se_va + VBT_GENI_DMA_MODE_EN, rd(se_va + VBT_GENI_DMA_MODE_EN) & ~1u);
	wr(se_va + VBT_GENI_RX_WATERMARK, depth - 3u);
	wr(se_va + VBT_GENI_RX_RFR_WATERMARK, depth - 2u);
	wr(se_va + VBT_GENI_TX_WATERMARK, 0u);
	wr(se_va + VBT_SE_IRQ_EN, rd(se_va + VBT_SE_IRQ_EN) | 0xfu);
	wr(se_va + VBT_GENI_M_IRQ_EN, rd(se_va + VBT_GENI_M_IRQ_EN) | 0x7fc0007fu);

	wr(se_va + VBT_SPI_LOOPBACK, 0u);
	wr(se_va + VBT_SPI_DEMUX_SEL, 0u);
	wr(se_va + VBT_SPI_CPHA, 0u);
	wr(se_va + VBT_SPI_CPOL, 0u);
	wr(se_va + VBT_SPI_DEMUX_OUTPUT_INV, 0u);
	wr(se_va + VBT_SPI_TRANS_CFG, rd(se_va + VBT_SPI_TRANS_CFG) & ~2u);
	wr(se_va + VBT_SPI_DELAY_COUNTERS, 0u);
	wr(se_va + VBT_GENI_TX_PACKING_CFG0, 0x0007f8feu);
	wr(se_va + VBT_GENI_TX_PACKING_CFG1, 0x000ffefeu);
	wr(se_va + VBT_GENI_RX_PACKING_CFG0, 0x0007f8feu);
	wr(se_va + VBT_GENI_RX_PACKING_CFG1, 0x000ffefeu);
	wr(se_va + VBT_GENI_BYTE_GRAN, 0u);
	wr(se_va + VBT_SPI_WORD_LEN, 8u - 4u);

	divider = (src_hz + spi_hz - 1u) / spi_hz;
	if (divider == 0u) {
		divider = 1u;
	} else if (divider > 0xfffu) {
		divider = 0xfffu;
	}
	wr(se_va + VBT_GENI_CLK_SEL, 0u);
	wr(se_va + VBT_GENI_SER_M_CLK_CFG, (divider << 4) | VBT_GENI_SER_CLK_EN);
	return true;
}

static int
vbt_spi_xfer(const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	if (venice_bt.gpi_dma_active) {
		int rc = vbt_gpi_stream_xfer(tx, rx, length);
		if (rc == 0) {
			return 0;
		}
		if (venice_bt.use_bitbang) {
			return vbt_bb_spi_xfer(tx, rx, length);
		}
		return rc;
	}
	if (venice_bt.use_bitbang) {
		return vbt_bb_spi_xfer(tx, rx, length);
	}
	return vbt_geni_spi_xfer(tx, rx, length);
}

/* WCN8841 btspiproto.ko: 0x81 register read / 0x82 register write (16-byte SPI frame) */
static int
vbt_btspi_reg_xfer(uint8_t cmd, uint8_t reg, uint32_t write_val, uint32_t *out_val)
{
	int err;

	bzero(venice_bt.tx_buf, 16u);
	bzero(venice_bt.rx_buf, 16u);
	venice_bt.tx_buf[0] = cmd;
	venice_bt.tx_buf[1] = reg;
	if (reg == 0x0cu && cmd == BTSPI_OP_REG_WRITE) {
		vbt_put_be32(&venice_bt.tx_buf[2], write_val);
	}
	err = vbt_spi_xfer(venice_bt.tx_buf, venice_bt.rx_buf, 16u);
	if (err == 0 && out_val != NULL) {
		*out_val = vbt_be32(&venice_bt.rx_buf[4]);
	}
	return err;
}

static int
vbt_btspi_read_mem_dummy(uint32_t addr, uint32_t dummy_bytes, uint8_t *dst, uint32_t data_len)
{
	uint32_t hdr_len = 5u + dummy_bytes;
	uint32_t total = hdr_len + data_len;
	int err;

	if (dummy_bytes > 20u || dst == NULL || data_len == 0u ||
	    data_len > BTSPI_MAX_XFER || hdr_len > BTSPI_MAX_XFER - data_len) {
		return EINVAL;
	}
	bzero(venice_bt.tx_buf, total);
	bzero(venice_bt.rx_buf, total);
	venice_bt.tx_buf[0] = BTSPI_OP_READ;
	vbt_put_be32(&venice_bt.tx_buf[1], addr);
	err = vbt_spi_xfer(venice_bt.tx_buf, venice_bt.rx_buf, total);
	if (err == 0) {
		memcpy(dst, venice_bt.rx_buf + hdr_len, data_len);
	}
	return err;
}

static int
vbt_btspi_read_mem(uint32_t addr, uint8_t *dst, uint32_t data_len)
{
	return vbt_btspi_read_mem_dummy(addr, 5u, dst, data_len);
}

static int
vbt_btspi_write_cmd9(uint32_t addr, uint32_t le_arg)
{
	bzero(venice_bt.tx_buf, 9u);
	venice_bt.tx_buf[0] = BTSPI_OP_WRITE;
	vbt_put_be32(&venice_bt.tx_buf[1], addr);
	vbt_put_le32(&venice_bt.tx_buf[5], le_arg);
	return vbt_spi_xfer(venice_bt.tx_buf, NULL, 9u);
}

/* btspiproto.ko btspi_wakeup_client: 100 zero-byte nop_cmd wakes WCN8841 SPI */
static int
vbt_btspi_nop_cmd_locked(void)
{
	bzero(venice_bt.tx_buf, BTSPI_NOP_CMD_LEN);
	bzero(venice_bt.rx_buf, BTSPI_NOP_CMD_LEN);
	return vbt_spi_xfer(venice_bt.tx_buf, venice_bt.rx_buf, BTSPI_NOP_CMD_LEN);
}

static bool
vbt_btspi_init_context(void)
{
	uint8_t base_ctx[30];
	int err;
	uint32_t base, cbuf_sz, hbuf_sz, field16, field1a;
	uint32_t reg0c_cfg, reg00_after = 0u;
	uint8_t ver;

	if (!vbt_lock()) {
		return false;
	}
	for (uint8_t i = 0u; i < 4u; i++) {
		(void)vbt_btspi_reg_xfer(BTSPI_OP_REG_READ, (uint8_t)(i * 4u), 0u, &venice_bt.reg_probe[i]);
	}
	reg00_after = venice_bt.reg_probe[0];
	venice_bt.nop_tries = 0u;
	if (reg00_after != BTSPI_SANITY_VAL) {
		for (unsigned attempt = 0u; attempt < 4u; attempt++) {
			venice_bt.nop_tries++;
			(void)vbt_btspi_nop_cmd_locked();
			(void)vbt_btspi_reg_xfer(BTSPI_OP_REG_READ, 0x00u, 0u, &reg00_after);
			if (reg00_after == BTSPI_SANITY_VAL || reg00_after != 0u) {
				break;
			}
			vbt_delay_us(2000u);
		}
	}
	/* btspiproto.ko btspi_controller_init: write 0x82 reg 0x0c to switch dummy_cycle to 5 */
	reg0c_cfg = (venice_bt.reg_probe[3] & 0xf0ffffffu) | 0x05000000u;
	(void)vbt_btspi_reg_xfer(BTSPI_OP_REG_WRITE, 0x0cu, reg0c_cfg, NULL);
	(void)vbt_btspi_reg_xfer(BTSPI_OP_REG_READ, 0x0cu, 0u, &venice_bt.cfg0c_after);
	(void)vbt_btspi_reg_xfer(BTSPI_OP_REG_READ, 0x00u, 0u, &reg00_after);
	venice_bt.reg00_after = reg00_after;

	bzero(base_ctx, sizeof(base_ctx));
	/* btspiproto.ko btspi_read_base_context_info: 0x0b @ 0x00000000, 40-byte frame (30B after 10B hdr) */
	err = vbt_btspi_read_mem(0x00000000u, base_ctx, sizeof(base_ctx));
	if (err == 0 && base_ctx[0] != 1u && base_ctx[0] != 2u) {
		uint8_t d15_ctx[30];

		bzero(d15_ctx, sizeof(d15_ctx));
		if (vbt_btspi_read_mem_dummy(0x00000000u, 15u, d15_ctx, sizeof(d15_ctx)) == 0 &&
		    (d15_ctx[0] == 1u || d15_ctx[0] == 2u)) {
			memcpy(base_ctx, d15_ctx, sizeof(base_ctx));
			venice_bt.dummy15_ctx = true;
		}
	}
	vbt_unlock();

	if (err != 0) {
		hakios_say("VENICE-BTSPI-CTX: ok=0 err=%d regs=(0x%08x,0x%08x,0x%08x,0x%08x) cfg0c=0x%08x->0x%08x r0=0x%08x\n",
		    err, venice_bt.reg_probe[0], venice_bt.reg_probe[1],
		    venice_bt.reg_probe[2], venice_bt.reg_probe[3],
		    venice_bt.reg_probe[3], venice_bt.cfg0c_after, reg00_after);
		return false;
	}
	ver = base_ctx[0];
	base = (uint32_t)base_ctx[1] | ((uint32_t)base_ctx[2] << 8) | ((uint32_t)base_ctx[3] << 16);
	cbuf_sz = vbt_le32(&base_ctx[4]);
	hbuf_sz = vbt_le32(&base_ctx[8]);
	field16 = vbt_le32(&base_ctx[12]);
	field1a = vbt_le32(&base_ctx[16]);

	venice_bt.proto_ver = ver;
	venice_bt.ctx_base = base;
	venice_bt.cbuf_size = cbuf_sz;
	venice_bt.hbuf_size = hbuf_sz;

	if ((ver != 1u && ver != 2u) || base == 0u || cbuf_sz == 0u || hbuf_sz == 0u ||
	    cbuf_sz > 65536u || hbuf_sz > 65536u) {
		hakios_say("VENICE-BTSPI-CTX: ok=0 invalid(ver=%u,base=0x%x,cbuf=%u,hbuf=%u) "
		    "regs=(0x%08x,0x%08x,0x%08x,0x%08x) cfg0c=0x%08x->0x%08x b0=%02x%02x%02x%02x%02x%02x%02x%02x\n",
		    ver, base, cbuf_sz, hbuf_sz,
		    venice_bt.reg_probe[0], venice_bt.reg_probe[1],
		    venice_bt.reg_probe[2], venice_bt.reg_probe[3],
		    venice_bt.reg_probe[3], venice_bt.cfg0c_after,
		    base_ctx[0], base_ctx[1], base_ctx[2], base_ctx[3],
		    base_ctx[4], base_ctx[5], base_ctx[6], base_ctx[7]);
		return false;
	}

	if (ver == 2u) {
		venice_bt.hlen_addr = 0u;
		venice_bt.irq_clr_addr = base + 0x04u;
		venice_bt.clen_addr = base + 0x08u;
		venice_bt.hbuf_addr = base + 0x0cu;
		venice_bt.cbuf_addr = base + 0x80u;
		venice_bt.cbuf_ack_addr = field16;
	} else {
		uint8_t iclen_bytes[8];

		venice_bt.hlen_addr = base + 0x04u;
		venice_bt.clen_addr = base;
		venice_bt.hbuf_addr = base + 0x08u;
		venice_bt.cbuf_addr = base + 0x08u + cbuf_sz;
		venice_bt.cbuf_ack_addr = field16;
		venice_bt.irq_clr_addr = field1a;

		/* btspiproto.ko btspi_read_context_info (ver == 1): clear_irq + initial read_len */
		if (!vbt_lock()) {
			return false;
		}
		if (venice_bt.irq_clr_addr != 0u) {
			(void)vbt_btspi_write_cmd9(venice_bt.irq_clr_addr, 0u);
		}
		bzero(iclen_bytes, sizeof(iclen_bytes));
		if (vbt_btspi_read_mem(venice_bt.clen_addr, iclen_bytes, sizeof(iclen_bytes)) == 0) {
			venice_bt.init_clen = vbt_le32(iclen_bytes);
		}
		vbt_unlock();
	}
	venice_bt.ctx_valid = true;
	hakios_say("VENICE-BTSPI-CTX: ok=1 ver=%u base=0x%x clen=0x%x irq=0x%x hbuf=0x%x(sz=%u) cbuf=0x%x(sz=%u) "
	    "regs=(0x%08x,0x%08x,0x%08x,0x%08x) cfg0c=0x%08x->0x%08x d15=%u ack=0x%x hlen=0x%x iclen=0x%x r0=0x%08x nop=%u\n",
	    ver, base, venice_bt.clen_addr, venice_bt.irq_clr_addr,
	    venice_bt.hbuf_addr, hbuf_sz, venice_bt.cbuf_addr, cbuf_sz,
	    venice_bt.reg_probe[0], venice_bt.reg_probe[1],
	    venice_bt.reg_probe[2], venice_bt.reg_probe[3],
	    venice_bt.reg_probe[3], venice_bt.cfg0c_after,
	    venice_bt.dummy15_ctx ? 1u : 0u,
	    venice_bt.cbuf_ack_addr, venice_bt.hlen_addr, venice_bt.init_clen,
	    venice_bt.reg00_after, venice_bt.nop_tries);
	return true;
}

static int
venice_btspi_send_common_vfy(const uint8_t *h4, unsigned length, bool count_tx,
    bool verify_hbuf, uint32_t seg_idx, bool *vfy_ok_out)
{
	uint32_t hdr_len, pay_len, total;
	int err;

	if (vfy_ok_out != NULL) {
		*vfy_ok_out = true;
	}
	if (!venice_bt.ctx_valid || venice_bt.quiescing) {
		return ENODEV;
	}
	if (h4 == NULL || length == 0u || length > venice_bt.hbuf_size) {
		return EINVAL;
	}
	hdr_len = venice_bt.proto_ver == 2u ? 9u : 5u;
	pay_len = venice_bt.proto_ver == 1u ? ((length + 3u) & ~3u) : length;
	total = hdr_len + pay_len;
	if (total > BTSPI_MAX_XFER || pay_len > venice_bt.hbuf_size) {
		return EINVAL;
	}

	if (!vbt_lock()) {
		return ENODEV;
	}
	if (!venice_bt.ctx_valid || venice_bt.quiescing) {
		vbt_unlock();
		return ENODEV;
	}
	bzero(venice_bt.tx_buf, total);
	bzero(venice_bt.rx_buf, total);
	venice_bt.tx_buf[0] = BTSPI_OP_WRITE;
	vbt_put_be32(&venice_bt.tx_buf[1], venice_bt.hbuf_addr);
	if (venice_bt.proto_ver == 2u) {
		vbt_put_le32(&venice_bt.tx_buf[5], length);
	}
	memcpy(venice_bt.tx_buf + hdr_len, h4, length);
	err = vbt_spi_xfer(venice_bt.tx_buf, NULL, total);
	if (err == 0 && verify_hbuf && venice_bt.proto_ver == 1u &&
	    pay_len + BTSPI_READ_HDR_LEN <= BTSPI_MAX_XFER && pay_len <= sizeof(venice_bt.pkt_buf)) {
		int rerr = vbt_btspi_read_mem(venice_bt.hbuf_addr, venice_bt.pkt_buf, pay_len);
		bool match = (rerr == 0) && (memcmp(venice_bt.pkt_buf, h4, length) == 0);
		if (vfy_ok_out != NULL) {
			*vfy_ok_out = match;
		}
		vbt_unlock();
		hakios_say("VENICE-BTSPI-FW-VFY: idx=%u len=%u rerr=%d match=%u rb=%02x%02x%02x%02x\n",
		    seg_idx, length, rerr, match ? 1u : 0u,
		    venice_bt.pkt_buf[0], venice_bt.pkt_buf[1], venice_bt.pkt_buf[2], venice_bt.pkt_buf[3]);
		if (!vbt_lock()) {
			return ENODEV;
		}
		if (!venice_bt.ctx_valid || venice_bt.quiescing) {
			vbt_unlock();
			return ENODEV;
		}
	}
	if (err == 0 && venice_bt.proto_ver == 1u) {
		/* btspiproto.ko V1 btspi_build_transfer: write hbuf -> write hlen (base+4) -> ring HCINT (field16 = 1) */
		if (venice_bt.hlen_addr != 0u) {
			err = vbt_btspi_write_cmd9(venice_bt.hlen_addr, length);
		}
		if (err == 0 && venice_bt.cbuf_ack_addr != 0u) {
			err = vbt_btspi_write_cmd9(venice_bt.cbuf_ack_addr, 1u);
		}
	}
	if (err == 0 && count_tx) {
		venice_bt.tx_packets++;
	}
	vbt_unlock();
	return err;
}

static int
venice_btspi_send_common(const uint8_t *h4, unsigned length, bool count_tx)
{
	return venice_btspi_send_common_vfy(h4, length, count_tx, false, 0u, NULL);
}

static bool vbt_btspi_wait_hbuf_ready(unsigned wait_ms);

static int
venice_btspi_send(const uint8_t *h4, unsigned length)
{
	/* bt_host has a single sender. Its thread can start inside board_bt_start,
	 * before started_host has been set. Never overwrite a pending V1 packet. */
	if (!venice_bt.ctx_valid || venice_bt.quiescing) {
		return ENODEV;
	}
	if (!vbt_btspi_wait_hbuf_ready(50u)) {
		if (!venice_bt.ctx_valid || venice_bt.quiescing) {
			return ENODEV;
		}
		if (++venice_bt.host_hbuf_stalls == 1u) {
			hakios_say("VENICE-BTSPI-TX: hbuf unavailable, packet withheld\n");
		}
		return EBUSY;
	}
	return venice_btspi_send_common(h4, length, true);
}

static void
vbt_btspi_clear_clen_locked(void)
{
	/* btspiproto.ko btspi_clear_clen: zero clen_addr then ring HCINT (cbuf_ack_addr=1). */
	(void)vbt_btspi_write_cmd9(venice_bt.clen_addr, 0u);
	if (venice_bt.cbuf_ack_addr != 0u) {
		(void)vbt_btspi_write_cmd9(venice_bt.cbuf_ack_addr, 1u);
	}
	if (venice_bt.proto_ver == 2u && venice_bt.irq_clr_addr != 0u) {
		(void)vbt_btspi_write_cmd9(venice_bt.irq_clr_addr, 0u);
	}
}

static uint32_t
vbt_btspi_pkt_len(const uint8_t *buf, uint32_t avail, bool *is_bt_h4)
{
	uint8_t type;

	if (is_bt_h4 != NULL) {
		*is_bt_h4 = false;
	}
	if (buf == NULL || avail == 0u) {
		return 0u;
	}
	type = buf[0];
	if (type == 0xfcu || type == 0xfdu || type == 0xfeu) {
		/* Single-byte IBS / Peri WAKE_ACK (0xfc) or SLEEP / WAKE */
		return 1u;
	}
	if (avail < 3u) {
		return 0u;
	}
	if (type >= BT_H4_ACL && type <= BT_H4_ISO) {
		if (is_bt_h4 != NULL) {
			*is_bt_h4 = true;
		}
		return bt_h4_length(buf, avail);
	}
	/* btspiproto.ko __btspi_read_msg non-BT / coex / vendor packet types */
	switch (type) {
	case 0x21u:
	case 0x31u:
	case 0x34u:
		return avail >= 4u ? (4u + (uint32_t)buf[3]) : 0u;
	case 0x22u:
	case 0x32u:
	case 0x41u:
		return avail >= 5u ? (5u + ((uint32_t)buf[3] | ((uint32_t)buf[4] << 8))) : 0u;
	default:
		return 0u;
	}
}

static int
vbt_btspi_try_read_packet_opt(uint8_t *h4, unsigned room, bool accept_non_bt)
{
	uint8_t len_bytes[8];
	uint32_t cbuf_len, xfer_len, pkt_len;
	bool is_bt_h4 = false;
	int err;

	if (!vbt_lock()) {
		return 0;
	}
	if (!venice_bt.ctx_valid || venice_bt.quiescing) {
		vbt_unlock();
		return 0;
	}
	/* Read clen BEFORE clearing CHINT so a rising IRQ concurrent with firmware updating
	 * clen never races; if clen==0 while IRQ is high, clear CHINT and re-read clen once. */
	bool irq_high = (venice_bt.irq_pin_va != 0 && (rd(venice_bt.irq_pin_va + 4u) & 1u) != 0u);
	if (irq_high) {
		venice_bt.irq_seen_cnt++;
	}
	bzero(len_bytes, sizeof(len_bytes));
	err = vbt_btspi_read_mem(venice_bt.clen_addr, len_bytes, sizeof(len_bytes));
	if (err != 0) {
		venice_bt.rd_err_cnt++;
		vbt_unlock();
		return -1;
	}
	cbuf_len = vbt_le32(len_bytes);
	venice_bt.last_clen = cbuf_len;
	venice_bt.last_cstat = vbt_le32(&len_bytes[4]);
	if (cbuf_len == 0u) {
		if (irq_high && venice_bt.irq_clr_addr != 0u) {
			(void)vbt_btspi_write_cmd9(venice_bt.irq_clr_addr, 0u);
			bzero(len_bytes, sizeof(len_bytes));
			err = vbt_btspi_read_mem(venice_bt.clen_addr, len_bytes, sizeof(len_bytes));
			if (err != 0) {
				venice_bt.rd_err_cnt++;
				vbt_unlock();
				return -1;
			}
			cbuf_len = vbt_le32(len_bytes);
			venice_bt.last_clen = cbuf_len;
			venice_bt.last_cstat = vbt_le32(&len_bytes[4]);
			irq_high = false; /* CHINT already cleared on this cycle */
		}
		if (cbuf_len == 0u) {
			vbt_unlock();
			return 0;
		}
	}
	if (cbuf_len > venice_bt.cbuf_size || cbuf_len + BTSPI_READ_HDR_LEN > BTSPI_MAX_XFER) {
		venice_bt.bad_clen_cnt++;
		if (irq_high && venice_bt.proto_ver != 2u && venice_bt.irq_clr_addr != 0u) {
			(void)vbt_btspi_write_cmd9(venice_bt.irq_clr_addr, 0u);
		}
		vbt_btspi_clear_clen_locked();
		vbt_unlock();
		return -1;
	}
	xfer_len = (cbuf_len + 3u) & ~3u;
	if (xfer_len + BTSPI_READ_HDR_LEN > BTSPI_MAX_XFER) {
		xfer_len = BTSPI_MAX_XFER - BTSPI_READ_HDR_LEN;
	}
	err = vbt_btspi_read_mem(venice_bt.cbuf_addr, venice_bt.pkt_buf, xfer_len);
	if (err != 0) {
		venice_bt.rd_err_cnt++;
		vbt_unlock();
		return -1;
	}
	if (irq_high && venice_bt.proto_ver != 2u && venice_bt.irq_clr_addr != 0u) {
		(void)vbt_btspi_write_cmd9(venice_bt.irq_clr_addr, 0u);
	}
	vbt_btspi_clear_clen_locked();
	pkt_len = vbt_btspi_pkt_len(venice_bt.pkt_buf, cbuf_len, &is_bt_h4);
	if (pkt_len == 0u || pkt_len > cbuf_len) {
		venice_bt.bad_h4_cnt++;
		venice_bt.last_bad_h4 = vbt_le32(venice_bt.pkt_buf);
		vbt_unlock();
		return -1;
	}
	if (!is_bt_h4) {
		if (!accept_non_bt) {
			uint32_t copy_n = cbuf_len < sizeof(venice_bt.non_bt_hdr) ?
			    cbuf_len : (uint32_t)sizeof(venice_bt.non_bt_hdr);

			if (venice_bt.non_bt_cnt == 0u) {
				memcpy(venice_bt.non_bt_hdr, venice_bt.pkt_buf, copy_n);
				venice_bt.non_bt_first_len = cbuf_len;
			} else if (venice_bt.non_bt_cnt == 1u) {
				memcpy(venice_bt.non_bt_hdr2, venice_bt.pkt_buf, copy_n);
				venice_bt.non_bt_len2 = cbuf_len;
			}
			venice_bt.non_bt_cnt++;
			vbt_unlock();
			return -2;
		}
		if (pkt_len > room) {
			venice_bt.bad_h4_cnt++;
			venice_bt.last_bad_h4 = vbt_le32(venice_bt.pkt_buf);
			vbt_unlock();
			return -1;
		}
		memcpy(h4, venice_bt.pkt_buf, pkt_len);
		vbt_unlock();
		return (int)pkt_len;
	}
	if (pkt_len > room) {
		venice_bt.bad_h4_cnt++;
		venice_bt.last_bad_h4 = vbt_le32(venice_bt.pkt_buf);
		vbt_unlock();
		return -1;
	}
	memcpy(h4, venice_bt.pkt_buf, pkt_len);
	if (!accept_non_bt) {
		venice_bt.rx_packets++;
	}
	vbt_unlock();
	return (int)pkt_len;
}

static int
vbt_btspi_try_read_packet(uint8_t *h4, unsigned room)
{
	return vbt_btspi_try_read_packet_opt(h4, room, false);
}

static int
venice_btspi_receive(uint8_t *h4, unsigned room, unsigned wait_ms)
{
	uint64_t start = now_us(), deadline = start + (uint64_t)wait_ms * 1000ull;
	unsigned non_bt_drained = 0u;

	if (!venice_bt.ctx_valid || h4 == NULL || room < 5u) {
		return 0;
	}
	for (;;) {
		int got;

		if (venice_bt.quiescing) {
			return 0;
		}
		if (__atomic_exchange_n(&venice_bt.kicked, false, __ATOMIC_ACQ_REL)) {
			return 0;
		}
		got = vbt_btspi_try_read_packet(h4, room);
		if (got == -2) {
			bool first_drain = (venice_bt.non_bt_cnt == 1u && non_bt_drained == 0u);

			vbt_delay_us(1000u);
			if (first_drain) {
				uint8_t post_len[4];

				bzero(post_len, sizeof(post_len));
				if (!vbt_lock()) {
					return 0;
				}
				if (venice_bt.ctx_valid && !venice_bt.quiescing &&
				    vbt_btspi_read_mem(venice_bt.clen_addr, post_len, sizeof(post_len)) == 0) {
					venice_bt.non_bt_post_clen = vbt_le32(post_len);
				}
				vbt_unlock();
			}
			if (++non_bt_drained >= 32u) {
				return -1;
			}
			if (now_us() >= deadline) {
				return 0;
			}
			continue;
		}
		if (got != 0) {
			return got;
		}
		uint64_t now = now_us();
		if (now >= deadline) {
			return 0;
		}
		if (ml_get_interrupts_enabled() && !venice_bt.quiescing) {
			/* The GPIO is polled. Back off only on a sustained idle receive.
			 * A host write still kicks this wait immediately. */
			uint32_t pause_us = now - start < 100000ull ? 2000u : 8000u;
			if (deadline - now < pause_us) {
				pause_us = (uint32_t)(deadline - now);
			}
			assert_wait_timeout((event_t)(uintptr_t)&venice_bt.wait_event, THREAD_UNINT, pause_us, NSEC_PER_USEC);
			if (!__atomic_load_n(&venice_bt.kicked, __ATOMIC_ACQUIRE) && !venice_bt.quiescing) {
				thread_block(THREAD_CONTINUE_NULL);
			} else {
				clear_wait(current_thread(), THREAD_AWAKENED);
			}
		} else {
			vbt_delay_us(500u);
		}
	}
}

static void
venice_btspi_kick(void)
{
	__atomic_store_n(&venice_bt.kicked, true, __ATOMIC_RELEASE);
	thread_wakeup((event_t)(uintptr_t)&venice_bt.wait_event);
}

static const struct board_bt_controller venice_btspi_controller = {
	.name = "WCN8841 BTSPI (spi18@0x1994000)",
	.send = venice_btspi_send,
	.receive = venice_btspi_receive,
	.kick = venice_btspi_kick,
};

static bool
vbt_hci_cmd_and_wait(const uint8_t *cmd, unsigned cmd_len, uint16_t opcode,
    uint8_t *evt_out, unsigned evt_room, unsigned *evt_len_out, uint8_t *status_out)
{
	uint8_t buf[260];
	uint64_t deadline = now_us() + 500000ull;
	unsigned err_streak = 0u;

	*status_out = 0xffu;
	if (evt_len_out != NULL) {
		*evt_len_out = 0u;
	}
	if (venice_btspi_send_common(cmd, cmd_len, true) != 0) {
		return false;
	}
	while (now_us() < deadline && !venice_bt.quiescing) {
		int n = venice_btspi_receive(buf, sizeof(buf), 20u);

		if (n < 0) {
			if (++err_streak >= 3u) {
				return false;
			}
			continue;
		}
		err_streak = 0u;
		if (n == 0) {
			continue;
		}
		if (n >= 7 && buf[0] == BT_H4_EVENT && buf[1] == 0x0eu &&
		    (uint16_t)(buf[4] | ((uint16_t)buf[5] << 8)) == opcode) {
			*status_out = buf[6];
			if (evt_out != NULL && (unsigned)n <= evt_room) {
				memcpy(evt_out, buf, (unsigned)n);
				if (evt_len_out != NULL) {
					*evt_len_out = (unsigned)n;
				}
			}
			return buf[6] == 0u;
		}
	}
	return false;
}

static bool
vbt_check_arg(const char *name, uint32_t expected)
{
	uint32_t v = 0;
	return PE_parse_boot_argn(name, &v, sizeof(v)) && v == expected;
}

static bool
vbt_check_arg_mask(const char *name, uint32_t mask)
{
	uint32_t v = 0;
	return PE_parse_boot_argn(name, &v, sizeof(v)) && (v & mask) == mask;
}

static bool
vbt_check_requested(int mode)
{
	return mode == 3 && (vbt_check_arg("bt_chk", 1u) || vbt_check_arg("bt_chk", 2u)) && !venice_desktop_enabled() &&
	    vbt_check_arg("bt_fw", 1u) && vbt_check_arg("bt_peri_fw", 1u) &&
	    vbt_check_arg("wifi", 6u) && vbt_check_arg("wifi_cbc", 1u) &&
	    vbt_check_arg("wifi_keep_wlen", 1u) && vbt_check_arg("fig_session", 1u) &&
	    vbt_check_arg("wifi_wlfw_stop", 9u) && vbt_check_arg("wifi_cx_service", 1u) &&
	    vbt_check_arg("var_apfs", 0u) && vbt_check_arg("metal_ui", 0u) &&
	    vbt_check_arg("loader_return_after", 40u);
}

/* Called from the sole, sleepable Fig worker with all QMI locks dropped.
 * Never access SPI between power votes. On timeout no subsequent request
 * may consume a late completion for the same opcode. */
void
venice_bt_cbc_read_version(unsigned phase)
{
	static const uint8_t read_version[] = { 0x01, 0x01, 0x10, 0x00 };
	uint32_t expected = phase;
	if (phase < VBT_BEFORE_OFF || phase > VBT_AFTER_SCAN ||
	    !__atomic_compare_exchange_n(&vbt_check_stage, &expected, VBT_CHECK_BUSY,
	        false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;

	uint8_t evt[16], st = 0xffu;
	unsigned len = 0u;
	bool owned = !__atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_bt.async_running, __ATOMIC_ACQUIRE) &&
	    !venice_bt.started_host && venice_bt.active && venice_bt.ctx_valid &&
	    ml_get_interrupts_enabled();
	bool idle = owned && vbt_btspi_wait_hbuf_ready(20u);
	bool ok = idle && vbt_hci_cmd_and_wait(read_version, sizeof(read_version),
	    0x1001u, evt, sizeof(evt), &len, &st) && len == 15u && evt[2] == 12u;
	unsigned lmp = ok ? (unsigned)evt[13] | ((unsigned)evt[14] << 8) : 0u;
	unsigned mfr = ok ? (unsigned)evt[11] | ((unsigned)evt[12] << 8) : 0u;
	hakios_say("VENICE-BTSPI-CBC: phase=%u owned=%u idle=%u ok=%u st=0x%x len=%u mfr=0x%x lmp=0x%x\n",
	    phase, owned, idle, ok, st, len, mfr, lmp);
	if (phase == VBT_BEFORE_OFF && ok && lmp == 0x9d18u && mfr == 0x1du &&
	    vbt_power_receipt && vbt_check_arg("bt_chk", 2u)) {
		uint32_t off = VBT_VOTES_OFF;
		(void)__atomic_compare_exchange_n(&vbt_vote_state, &off, VBT_VOTES_ELIGIBLE,
		    false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
	}
	__atomic_store_n(&vbt_check_stage, ok ? phase + 1u : VBT_CHECK_DONE, __ATOMIC_RELEASE);
}

/* A read-only fact check before WLAN cleanup, never a reservation or
 * transfer. The v10 phase-1 completion publishes ELIGIBLE only after a
 * successful seven-rail setup, RF clock ACK and a real 0x9d18 HCI reply.
 * The address array is immutable after publication. Check closure twice
 * so a concurrent stop cannot turn into a stale positive result. */
bool
venice_bt_cbc_ready(uint32_t tcs, uint32_t rf, uint32_t ant, const uint32_t *vrm)
{
	if (!vrm || __atomic_load_n(&vbt_vote_state, __ATOMIC_ACQUIRE) != VBT_VOTES_ELIGIBLE ||
	    __atomic_load_n(&vbt_check_stage, __ATOMIC_ACQUIRE) != VBT_AFTER_INIT ||
	    __atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&venice_bt.async_running, __ATOMIC_ACQUIRE) || !vbt_power_receipt)
		return false;
	const uint32_t *bt = venice_bt.pwr_rails;
	if (tcs != venice_bt.tcs_offset || !rf || rf != venice_bt.pwr_rf_addr || ant != bt[3] ||
	    vrm[1] != bt[5] || vrm[2] != bt[6] || vrm[3] != bt[4] ||
	    vrm[4] != bt[1] || vrm[5] != bt[2] || !vrm[6] || rf == vrm[6]) return false;
	for (unsigned i = 0; i < 7u; ++i) {
		if (!bt[i] || bt[i] == rf || bt[i] == vrm[6]) return false;
		for (unsigned j = 0; j < i; ++j) if (bt[i] == bt[j]) return false;
	}
	return __atomic_load_n(&vbt_vote_state, __ATOMIC_ACQUIRE) == VBT_VOTES_ELIGIBLE &&
	    __atomic_load_n(&vbt_check_stage, __ATOMIC_ACQUIRE) == VBT_AFTER_INIT &&
	    !__atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE);
}

/* No MMIO or new votes. Match the exact addresses of BT's successfully
 * enabled resources. The array is immutable after startup, including in
 * quiesce. The count alone would be insufficient for partial power-up. */
bool
venice_bt_cbc_votes(unsigned pass, uint32_t tcs, uint32_t rf, uint32_t ant, const uint32_t *vrm)
{
	uint32_t state = __atomic_load_n(&vbt_vote_state, __ATOMIC_ACQUIRE);
	if (!vrm || !((pass == 1u && state == VBT_VOTES_ELIGIBLE) ||
	    (pass == 2u && state == VBT_VOTES_HELD))) return false;
	const uint32_t *bt = venice_bt.pwr_rails;
	if (tcs != venice_bt.tcs_offset || rf != venice_bt.pwr_rf_addr || ant != bt[3] ||
	    vrm[1] != bt[5] || vrm[2] != bt[6] || vrm[3] != bt[4] ||
	    vrm[4] != bt[1] || vrm[5] != bt[2] || !vrm[6]) return false;
	for (unsigned i = 0; i < 7u; i++) {
		if (!bt[i] || bt[i] == rf || bt[i] == vrm[6]) return false;
		for (unsigned j = 0; j < i; j++) if (bt[i] == bt[j]) return false;
	}
	if (!rf || rf == vrm[6] || __atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE))
		return false;
	if (pass == 1u && __atomic_load_n(&vbt_check_stage, __ATOMIC_ACQUIRE) != VBT_AFTER_INIT)
		return false;
	bool ok = __atomic_compare_exchange_n(&vbt_vote_state, &state,
	    pass == 1u ? VBT_VOTES_HELD : VBT_VOTES_RETURNED, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
	if (ok) hakios_say("VENICE-BTSPI-SHARED: pass=%u held=%u returned=%u\n",
	    pass, pass == 1u ? 7u : 0u, pass == 2u ? 7u : 0u);
	return ok;
}

static uint32_t
vbt_be32_pad(const uint8_t *buf, unsigned len)
{
	uint8_t tmp[4] = { 0u, 0u, 0u, 0u };
	unsigned copy = len < 4u ? len : 4u;

	for (unsigned i = 0u; i < copy; i++) {
		tmp[i] = buf[i];
	}
	return vbt_be32(tmp);
}

static bool
vbt_btspi_is_peri_crashdump(const uint8_t *buf, unsigned n)
{
	/* Logger::HandlePeriEvent: 254B/256B 34 00 ff <fa|fc> f0 <04|05|06> ... = Peri MEMDUMP / SSR */
	return n >= 64u && buf[0] == 0x34u && buf[2] == 0xffu && buf[3] >= 0x80u &&
	    buf[4] == 0xf0u && (buf[5] == 0x04u || buf[5] == 0x05u || buf[5] == 0x06u);
}

static void
vbt_log_pkt_hex(const char *tag, const uint8_t *buf, unsigned len, unsigned step_dumps)
{
	static const char hex_digits[] = "0123456789abcdef";
	char hex[65];
	unsigned n = (len > 32u) ? 32u : len;

	if (n == 0u || buf == NULL) {
		hex[0] = 'n';
		hex[1] = 'o';
		hex[2] = 'n';
		hex[3] = 'e';
		hex[4] = '\0';
	} else {
		for (unsigned i = 0u; i < n; i++) {
			hex[i * 2u] = hex_digits[(buf[i] >> 4) & 0xfu];
			hex[i * 2u + 1u] = hex_digits[buf[i] & 0xfu];
		}
		hex[n * 2u] = '\0';
	}
	hakios_say("VENICE-BTSPI-PKT: tag=%s len=%u dumps=%u hex=%s\n",
	    tag, len, step_dumps, hex);
}

static bool
vbt_btspi_send_and_wait_raw(const uint8_t *tx, unsigned tx_len,
    uint8_t *rx_out, unsigned rx_room, unsigned *rx_len_out, unsigned *dumps_seen,
    unsigned wait_ms, unsigned max_dumps)
{
	uint64_t deadline = now_us() + (uint64_t)wait_ms * 1000ull;
	unsigned step_dumps = 0u;

	if (rx_len_out != NULL) {
		*rx_len_out = 0u;
	}
	if (tx != NULL && tx_len > 0u && venice_btspi_send_common(tx, tx_len, false) != 0) {
		return false;
	}
	for (unsigned poll = 0u; poll < 160u; poll++) {
		int n = vbt_btspi_try_read_packet_opt(rx_out, rx_room, true);

		if (n > 0) {
			if (vbt_btspi_is_peri_crashdump(rx_out, (unsigned)n)) {
				step_dumps++;
				if (dumps_seen != NULL) {
					(*dumps_seen)++;
				}
				if (max_dumps > 0u && step_dumps >= max_dumps) {
					return false;
				}
				continue;
			}
			if (rx_len_out != NULL) {
				*rx_len_out = (unsigned)n;
			}
			return true;
		}
		if (now_us() >= deadline) {
			break;
		}
		vbt_delay_us(1000u);
	}
	return false;
}

static bool vbt_btspi_peri_download_fw(void);

static void
vbt_btspi_peri_preinit(void)
{
	/* Android PeriPatchDLManager::PeriSocInit + TmelSocInit + ActivateSS BEFORE HCI_Reset */
	static const uint8_t peri_wake_1b[]    = { 0xfdu };
	static const uint8_t peri_wake_2b[]    = { 0x15u, 0xfdu };
	static const uint8_t peri_arb[]        = { 0x31u, 0x00u, 0xf0u, 0xffu, 0x03u, 0x08u, 0x00u, 0x00u };
	static const uint8_t peri_patch_ver[]  = { 0x31u, 0x00u, 0xf0u, 0xffu, 0x02u, 0x05u, 0x03u };
	static const uint8_t peri_reset[]      = { 0x31u, 0x00u, 0xf1u, 0xffu, 0x01u, 0x03u };
	static const uint8_t tme_arb[]         = { 0x31u, 0x00u, 0xf0u, 0xffu, 0x03u, 0x08u, 0x03u, 0x00u };
	static const uint8_t peri_act_ss[]     = { 0x31u, 0x00u, 0xf1u, 0xffu, 0x03u, 0x00u, 0x01u, 0x01u };
	static const uint8_t edl_patch_ver[]   = { 0x01u, 0x00u, 0xfcu, 0x01u, 0x19u };
	uint8_t buf[260];
	uint8_t pre_bytes[4] = { 0u, 0u, 0u, 0u };
	uint32_t pre_clen = 0u;
	unsigned pre_len = 0u, wake_len = 0u, arb_len = 0u, pver_len = 0u;
	unsigned pn_len = 0u, prst_len = 0u, tme_len = 0u, tver_len = 0u;
	unsigned act_len = 0u, ntf_len = 0u, edl_len = 0u;
	unsigned pre_d = 0u, wake_d = 0u, arb_d = 0u, pver_d = 0u, pn_d = 0u;
	unsigned prst_d = 0u, tme_d = 0u, tver_d = 0u, act_d = 0u, ntf_d = 0u, edl_d = 0u;
	unsigned dumps = 0u;
	uint32_t pre_h = 0u, wake_h = 0u, arb_h = 0u, pver_h = 0u;
	uint32_t prst_h = 0u, tme_h = 0u, tver_h = 0u, act_h = 0u, edl_h = 0u;
	uint8_t pver_notif = 0u, act_notif = 0u;
	bool pre_ok = false, wake_ok, arb_ok, pver_ok, pn_ok = false;
	bool prst_ok = false, tme_ok = false, tver_ok = false;
	bool act_ok = false, ntf_ok = false, edl_ok = false;

	vbt_delay_us(2000u);
	if (!vbt_lock()) {
		return;
	}
	if (venice_bt.ctx_valid && !venice_bt.quiescing &&
	    vbt_btspi_read_mem(venice_bt.clen_addr, pre_bytes, sizeof(pre_bytes)) == 0) {
		pre_clen = vbt_le32(pre_bytes);
	}
	vbt_unlock();
	if (pre_clen != 0u) {
		pre_ok = vbt_btspi_send_and_wait_raw(NULL, 0u, buf, sizeof(buf), &pre_len,
		    &pre_d, 20u, 16u);
		dumps += pre_d;
		if (pre_ok && pre_len > 0u) {
			pre_h = vbt_be32_pad(buf, pre_len);
			vbt_log_pkt_hex("pre", buf, pre_len, pre_d);
		}
	}

	wake_ok = vbt_btspi_send_and_wait_raw(peri_wake_1b, sizeof(peri_wake_1b),
	    buf, sizeof(buf), &wake_len, &wake_d, 20u, 16u);
	if (!wake_ok && wake_d == 0u) {
		wake_ok = vbt_btspi_send_and_wait_raw(peri_wake_2b, sizeof(peri_wake_2b),
		    buf, sizeof(buf), &wake_len, &wake_d, 20u, 16u);
	}
	dumps += wake_d;
	if (wake_ok && wake_len > 0u) {
		wake_h = vbt_be32_pad(buf, wake_len);
	}

	arb_ok = vbt_btspi_send_and_wait_raw(peri_arb, sizeof(peri_arb),
	    buf, sizeof(buf), &arb_len, &arb_d, 20u, 16u);
	dumps += arb_d;
	if (arb_ok && arb_len > 0u) {
		arb_h = vbt_be32_pad(buf, arb_len);
	}
	if (arb_ok || arb_d > 0u) {
		vbt_log_pkt_hex("arb", buf, arb_len, arb_d);
	}

	pver_ok = vbt_btspi_send_and_wait_raw(peri_patch_ver, sizeof(peri_patch_ver),
	    buf, sizeof(buf), &pver_len, &pver_d, 20u, 16u);
	dumps += pver_d;
	if (pver_ok && pver_len > 0u) {
		pver_h = vbt_be32_pad(buf, pver_len);
		if (pver_len >= 7u) {
			pver_notif = buf[6];
		}
	}
	if (pver_ok || pver_d > 0u) {
		vbt_log_pkt_hex("pver", buf, pver_len, pver_d);
	}

	if (arb_ok || pver_ok) {
		if (pver_ok && pver_notif != 0x17u) {
			pn_ok = vbt_btspi_send_and_wait_raw(NULL, 0u, buf, sizeof(buf),
			    &pn_len, &pn_d, 5u, 8u);
			dumps += pn_d;
			if (pn_ok || pn_d > 0u) {
				vbt_log_pkt_hex("pn", buf, pn_len, pn_d);
			}
		}

		uint32_t skip_prst = 0u;
		uint32_t peri_fw = 0u;
		(void)PE_parse_boot_argn("bt_fw_skip_prst", &skip_prst, sizeof(skip_prst));
		peri_fw = venice_desktop_u32("bt_peri_fw", 1u);

		if (peri_fw != 0u && dumps <= 8u) {
			(void)vbt_btspi_peri_download_fw();
		}

		if (skip_prst == 0u && dumps <= 8u) {
			prst_ok = vbt_btspi_send_and_wait_raw(peri_reset, sizeof(peri_reset),
			    buf, sizeof(buf), &prst_len, &prst_d, 20u, 16u);
			dumps += prst_d;
			if (prst_ok && prst_len > 0u) {
				prst_h = vbt_be32_pad(buf, prst_len);
			}
			if (prst_ok || prst_d > 0u) {
				vbt_log_pkt_hex("prst", buf, prst_len, prst_d);
			}
			if (peri_fw != 0u && prst_ok && dumps <= 8u) {
				unsigned prn_len = 0u, prn_d = 0u;
				bool prn_ok = vbt_btspi_send_and_wait_raw(NULL, 0u, buf, sizeof(buf),
				    &prn_len, &prn_d, 30u, 8u);
				dumps += prn_d;
				if (prn_ok || prn_d > 0u) {
					vbt_log_pkt_hex("prst_ntf", buf, prn_len, prn_d);
				}
			}
		}

		if (skip_prst == 0u && dumps <= 8u) {
			tme_ok = vbt_btspi_send_and_wait_raw(tme_arb, sizeof(tme_arb),
			    buf, sizeof(buf), &tme_len, &tme_d, 20u, 16u);
			dumps += tme_d;
			if (tme_ok && tme_len > 0u) {
				tme_h = vbt_be32_pad(buf, tme_len);
			}
			if (tme_ok || tme_d > 0u) {
				vbt_log_pkt_hex("tme", buf, tme_len, tme_d);
			}
		}

		if (skip_prst == 0u && dumps <= 8u) {
			tver_ok = vbt_btspi_send_and_wait_raw(peri_patch_ver, sizeof(peri_patch_ver),
			    buf, sizeof(buf), &tver_len, &tver_d, 20u, 16u);
			dumps += tver_d;
			if (tver_ok && tver_len > 0u) {
				tver_h = vbt_be32_pad(buf, tver_len);
			}
			if (tver_ok || tver_d > 0u) {
				vbt_log_pkt_hex("tver", buf, tver_len, tver_d);
			}
		}

		if (dumps <= 8u) {
			act_ok = vbt_btspi_send_and_wait_raw(peri_act_ss, sizeof(peri_act_ss),
			    buf, sizeof(buf), &act_len, &act_d, 20u, 16u);
			dumps += act_d;
			if (act_ok && act_len > 0u) {
				act_h = vbt_be32_pad(buf, act_len);
				if (act_len >= 7u) {
					act_notif = buf[6];
				}
			}
			if (act_ok || act_d > 0u) {
				vbt_log_pkt_hex("act", buf, act_len, act_d);
			}
			if (act_ok && act_notif != 0x17u && dumps <= 8u) {
				ntf_ok = vbt_btspi_send_and_wait_raw(NULL, 0u, buf, sizeof(buf),
				    &ntf_len, &ntf_d, 15u, 8u);
				dumps += ntf_d;
				if (ntf_ok || ntf_d > 0u) {
					vbt_log_pkt_hex("ntf", buf, ntf_len, ntf_d);
				}
			}
		}
	}

	if (dumps <= 8u) {
		edl_ok = vbt_btspi_send_and_wait_raw(edl_patch_ver, sizeof(edl_patch_ver),
		    buf, sizeof(buf), &edl_len, &edl_d, 20u, 16u);
		dumps += edl_d;
		if (edl_ok && edl_len > 0u) {
			edl_h = vbt_be32_pad(buf, edl_len);
		}
		if (edl_ok || edl_d > 0u) {
			vbt_log_pkt_hex("edl", buf, edl_len, edl_d);
		}
	}
	venice_bt.peri_dumps_seen = dumps;

	hakios_say("VENICE-BTSPI-PERI: pre=(0x%x,%u,%08x) wake=(%u,%u,%08x) arb=(%u,%u,%08x) "
	    "pver=(%u,%u,%08x) act=(%u,%u,%08x) edl=(%u,%u,%08x) dumps=%u\n",
	    pre_clen, pre_len, pre_h,
	    wake_ok ? 1u : 0u, wake_len, wake_h,
	    arb_ok ? 1u : 0u, arb_len, arb_h,
	    pver_ok ? 1u : 0u, pver_len, pver_h,
	    act_ok ? 1u : 0u, act_len, act_h,
	    edl_ok ? 1u : 0u, edl_len, edl_h, dumps);
	hakios_say("VENICE-BTSPI-PERI2: prst=(%u,%u,%08x) tme=(%u,%u,%08x) tver=(%u,%u,%08x) "
	    "ntf=(%u,%u) d=(%u,%u,%u,%u,%u,%u,%u,%u,%u)\n",
	    prst_ok ? 1u : 0u, prst_len, prst_h,
	    tme_ok ? 1u : 0u, tme_len, tme_h,
	    tver_ok ? 1u : 0u, tver_len, tver_h,
	    ntf_ok ? 1u : 0u, ntf_len,
	    pre_d + wake_d, arb_d, pver_d + pn_d, prst_d, tme_d, tver_d, act_d, ntf_d, edl_d);
}

/*
 * Opt-in bt_fw=1: QTI WCN8841 (CONGO 2.0) EDL/TLV rampatch + NVM download over BTSPI.
 *
 * Firmware blobs live in the stock Xiaomi `bluetooth` FAT12 partition (/image/):
 *   - cgobtfw20.tlv (364,802 B, type=1, dl_mode=3, prod=0x24, rom=0x200, patch=0x9d18)
 *   - cgobtnv20.bin (18,442 B, type=2, 87 NVM tags)
 * Staged into the HakiOS ramdisk under /fw/ (or /image/) and located via hakios_image_file().
 */
static bool
vbt_btspi_wait_hbuf_ready(unsigned wait_ms)
{
	if (venice_bt.proto_ver != 1u || venice_bt.hlen_addr == 0u) {
		return true;
	}
	uint64_t deadline = now_us() + (uint64_t)wait_ms * 1000ull;

	for (unsigned poll = 0u; poll < 200u && !venice_bt.quiescing; poll++) {
		uint8_t hlen_bytes[4] = { 0u, 0u, 0u, 0u };
		int err;

		if (!vbt_lock()) {
			return false;
		}
		err = (venice_bt.ctx_valid && !venice_bt.quiescing) ?
		    vbt_btspi_read_mem(venice_bt.hlen_addr, hlen_bytes, sizeof(hlen_bytes)) : ENODEV;
		vbt_unlock();
		if (err != 0) {
			return false;
		}
		if (vbt_le32(hlen_bytes) == 0u) {
			return true;
		}
		if (now_us() >= deadline) {
			break;
		}
		vbt_delay_us(100u);
	}
	return false;
}

static void
vbt_fw_format_hex_n(const uint8_t *buf, unsigned len, unsigned max_bytes, char *out)
{
	static const char hex_digits[] = "0123456789abcdef";
	unsigned n = (len > max_bytes) ? max_bytes : len;

	if (n == 0u || buf == NULL) {
		out[0] = 'n'; out[1] = 'o'; out[2] = 'n'; out[3] = 'e'; out[4] = '\0';
		return;
	}
	for (unsigned i = 0u; i < n; i++) {
		out[i * 2u] = hex_digits[(buf[i] >> 4) & 0xfu];
		out[i * 2u + 1u] = hex_digits[buf[i] & 0xfu];
	}
	out[n * 2u] = '\0';
}

static void
vbt_fw_format_hex(const uint8_t *buf, unsigned len, char out[33])
{
	vbt_fw_format_hex_n(buf, len, 16u, out);
}

static bool
vbt_btspi_wait_segment_ack(uint32_t seg_num, unsigned *dumps_seen, uint8_t *refuse_status_out,
    uint8_t *rx_copy_out, unsigned rx_copy_room, unsigned *rx_copy_len_out)
{
	uint8_t buf[260];
	uint64_t deadline = now_us() + 2000000ull;
	unsigned step_dumps = 0u;
	unsigned unrelated = 0u;

	if (refuse_status_out != NULL) {
		*refuse_status_out = 0u;
	}
	if (rx_copy_len_out != NULL) {
		*rx_copy_len_out = 0u;
	}
	while (now_us() < deadline && !venice_bt.quiescing) {
		int n = vbt_btspi_try_read_packet_opt(buf, sizeof(buf), true);

		if (n > 0) {
			int ans;

			if (vbt_btspi_is_peri_crashdump(buf, (unsigned)n)) {
				step_dumps++;
				if (dumps_seen != NULL) {
					(*dumps_seen)++;
				}
				if (step_dumps >= 8u) {
					return false;
				}
				continue;
			}
			if (rx_copy_out != NULL && rx_copy_room > 0u) {
				unsigned c = ((unsigned)n < rx_copy_room) ? (unsigned)n : rx_copy_room;
				memcpy(rx_copy_out, buf, c);
				if (rx_copy_len_out != NULL) {
					*rx_copy_len_out = c;
				}
			}
			ans = bt_qca_segment_answer(buf, (unsigned)n);
			if (ans > 0) {
				return true;
			}
			if (ans < 0) {
				if (refuse_status_out != NULL) {
					*refuse_status_out = (buf[1] == 0xffu && n >= 6) ? buf[5] :
					    (n >= 7 ? buf[6] : 0xffu);
				}
				return false;
			}
			if (++unrelated >= 16u) {
				return false;
			}
			continue;
		}
		vbt_delay_us(200u);
	}
	(void)seg_num;
	return false;
}

static void
vbt_btspi_log_fw_stall(const char *label, uint32_t idx, uint32_t segs,
    const char *reason, uint32_t elapsed_ms)
{
	uint8_t hlen_b[4] = { 0u, 0u, 0u, 0u };
	uint8_t clen_b[4] = { 0u, 0u, 0u, 0u };
	uint32_t hlen = 0xffffffffu, clen = 0xffffffffu;
	uint32_t regs[4] = { 0u, 0u, 0u, 0u };
	uint32_t irq_now = venice_bt.irq_pin_va != 0 ? (rd(venice_bt.irq_pin_va + 4u) & 1u) : 0u;

	if (!vbt_lock()) {
		return;
	}
	if (venice_bt.ctx_valid && !venice_bt.quiescing) {
		if (venice_bt.hlen_addr != 0u &&
		    vbt_btspi_read_mem(venice_bt.hlen_addr, hlen_b, sizeof(hlen_b)) == 0) {
			hlen = vbt_le32(hlen_b);
		}
		if (venice_bt.clen_addr != 0u &&
		    vbt_btspi_read_mem(venice_bt.clen_addr, clen_b, sizeof(clen_b)) == 0) {
			clen = vbt_le32(clen_b);
		}
		for (uint8_t r = 0u; r < 4u; r++) {
			(void)vbt_btspi_reg_xfer(BTSPI_OP_REG_READ, (uint8_t)(r * 4u), 0u, &regs[r]);
		}
	}
	vbt_unlock();
	hakios_say("VENICE-BTSPI-FW-STALL: blob=%s idx=%u/%u reason=%s t=%ums "
	    "hlen=0x%x clen=0x%x irq=%u regs=(0x%08x,0x%08x,0x%08x,0x%08x)\n",
	    label, idx, segs, reason ? reason : "?", elapsed_ms,
	    hlen, clen, irq_now, regs[0], regs[1], regs[2], regs[3]);
	(void)hakios_usb_console_poll();
}

#include "vbt_board_id.h"
#include "vbt_board_id.inc"

static bool
vbt_btspi_log_edl_version(const char *phase)
{
	static const uint8_t edl_ver_req[] = { 0x01u, 0x00u, 0xfcu, 0x01u, 0x19u };
	uint8_t rx[64];
	unsigned rx_len = 0u, dumps = 0u;
	bool ok = vbt_btspi_send_and_wait_raw(edl_ver_req, sizeof(edl_ver_req),
	    rx, sizeof(rx), &rx_len, &dumps, 100u, 8u);
	uint32_t prod = 0u, soc = 0u;
	uint16_t patch = 0u, rom = 0u;
	bool parsed = false;
	char tag[24];

	snprintf(tag, sizeof(tag), "edl_%s", phase ? phase : "?");
	vbt_log_pkt_hex(tag, rx, rx_len, dumps);
	if (ok && rx_len >= 21u && rx[0] == 0x04u && rx[1] == 0x0eu &&
	    rx[4] == 0x00u && rx[5] == 0xfcu && rx[6] == 0x00u && rx[7] == 0x19u) {
		/* CC format (WCN3991+/WCN8841): bytes 9..20 = prod(4), patch(2), rom(2), soc(4) */
		prod = vbt_le32(&rx[9]);
		patch = (uint16_t)(rx[13] | ((uint16_t)rx[14] << 8));
		rom = (uint16_t)(rx[15] | ((uint16_t)rx[16] << 8));
		soc = vbt_le32(&rx[17]);
		parsed = true;
	}
	hakios_say("VENICE-BTSPI-VER: phase=%s ok=%u parsed=%u prod=0x%x patch=0x%04x rom=0x%04x soc=0x%08x dumps=%u\n",
	    phase ? phase : "?", ok ? 1u : 0u, parsed ? 1u : 0u,
	    prod, (unsigned)patch, (unsigned)rom, soc, dumps);
	(void)hakios_usb_console_poll();
	return ok && !dumps && parsed && vbt_board_mid(rx, rx_len, venice_bt.last_clen);
}

static bool
vbt_btspi_download_blob(const char *label, const uint8_t *data, uint32_t size,
    bool force_ack_all, bool strip4, bool verify_hbuf, bool ignore_final_st, uint64_t fw_deadline, bool *signed_patch_ok)
{
	struct bt_qca_file f = bt_qca_identify(data, size);
	static uint8_t cmd[BT_QCA_COMMAND_MOST];
	const uint8_t *stream = data;
	uint32_t stream_sz = size;
	uint8_t eff_mode;
	uint32_t segs, sent_segs = 0u, acks = 0u;
	unsigned dumps = 0u;
	uint8_t refuse_st = 0u;
	bool ok = true;
	bool timed_out = false;
	bool final_st_ignored = false;
	uint64_t blob_start = now_us();

	if (f.kind == BT_QCA_NOT_ONE) {
		hakios_say("VENICE-BTSPI-FW: blob=%s invalid(bytes=%u)\n", label, size);
		return false;
	}
	if (strip4 && (f.kind == BT_QCA_PATCH || f.kind == BT_QCA_NVM) && size > 4u) {
		stream = data + 4u;
		stream_sz = size - 4u;
	}
	eff_mode = force_ack_all ? BT_QCA_ANSWERS_ALL : f.mode;
	segs = bt_qca_segments(stream_sz);

	for (uint32_t i = 0u; i < segs; i++) {
		unsigned n = bt_qca_segment(cmd, sizeof(cmd), stream, stream_sz, i);
		uint8_t rx_snap[32];
		unsigned rx_snap_len = 0u;
		bool want_ack = bt_qca_answered(eff_mode, stream_sz, i);
		bool trace_seg = (i < 8u || (i > 0u && (i % 100u) == 0u) ||
		    (segs >= 2u && i + 2u == segs) || (i + 1u == segs));
		bool trace_tx_hex = (i < 2u || (segs >= 2u && i + 2u == segs) || (i + 1u == segs));
		bool seg_ok = true;
		uint8_t seg_st = 0u;
		uint32_t elapsed_ms = (uint32_t)((now_us() - blob_start) / 1000ull);

		if (now_us() >= fw_deadline) {
			timed_out = true;
			ok = false;
			seg_ok = false;
			seg_st = 0xfeu;
			hakios_say("VENICE-BTSPI-FW-SEG: blob=%s idx=%u/%u pay=%u t=%ums timeout\n",
			    label, i, segs, n >= 6u ? (unsigned)cmd[5] : 0u, elapsed_ms);
			vbt_btspi_log_fw_stall(label, i, segs, "timeout", elapsed_ms);
			break;
		}
		if (n == 0u || venice_bt.quiescing) {
			ok = false;
			break;
		}
		if (!vbt_btspi_wait_hbuf_ready(20u)) {
			ok = false;
			seg_ok = false;
			seg_st = 0xfdu;
			elapsed_ms = (uint32_t)((now_us() - blob_start) / 1000ull);
			hakios_say("VENICE-BTSPI-FW-SEG: blob=%s idx=%u/%u pay=%u t=%ums hbuf_timeout\n",
			    label, i, segs, (unsigned)cmd[5], elapsed_ms);
			vbt_btspi_log_fw_stall(label, i, segs, "hbuf_timeout", elapsed_ms);
			break;
		}
		if (trace_tx_hex) {
			char txh[65];
			vbt_fw_format_hex_n(cmd, n, 32u, txh);
			hakios_say("VENICE-BTSPI-FW-TX: blob=%s idx=%u/%u len=%u hex=%s\n",
			    label, i, segs, n, txh);
			if (i + 1u == segs && n >= 32u) {
				char tailh[65];
				vbt_fw_format_hex_n(cmd + (n - 32u), 32u, 32u, tailh);
				hakios_say("VENICE-BTSPI-FW-TAIL: blob=%s idx=%u/%u tail32=%s\n",
				    label, i, segs, tailh);
			}
			(void)hakios_usb_console_poll();
		}
		bool do_vfy = verify_hbuf && (i < 2u || (i % 500u) == 0u || i + 1u == segs);
		if (venice_btspi_send_common_vfy(cmd, n, false, do_vfy, i, NULL) != 0) {
			ok = false;
			seg_ok = false;
			seg_st = 0xfcu;
			elapsed_ms = (uint32_t)((now_us() - blob_start) / 1000ull);
			hakios_say("VENICE-BTSPI-FW-SEG: blob=%s idx=%u/%u pay=%u t=%ums tx_err\n",
			    label, i, segs, (unsigned)cmd[5], elapsed_ms);
			vbt_btspi_log_fw_stall(label, i, segs, "tx_err", elapsed_ms);
			break;
		}
		sent_segs++;
		if (want_ack) {
			if (!vbt_btspi_wait_segment_ack(i, &dumps, &seg_st,
			    rx_snap, sizeof(rx_snap), &rx_snap_len)) {
				ok = false;
				seg_ok = false;
				refuse_st = seg_st;
			} else {
				acks++;
				if (signed_patch_ok && i + 1u == segs) {
					static const uint8_t cc[] = { 4,14,5,1,0,252,0,0x1e };
					*signed_patch_ok = f.kind == BT_QCA_ELF && eff_mode == 3u &&
					    !dumps && acks == 1u && sent_segs == segs && rx_snap_len == sizeof(cc) &&
					    venice_bt.last_clen == sizeof(cc) && !memcmp(rx_snap, cc, sizeof(cc));
				}
			}
		} else {
			/*
			 * In dl_mode=3 (no ack expected on 0..segs-2), check for an
			 * unsolicited error/event on segments 0..7, every 16th segment,
			 * or immediately whenever the controller asserts the IRQ GPIO.
			 */
			bool irq_high = (venice_bt.irq_pin_va != 0 &&
			    (rd(venice_bt.irq_pin_va + 4u) & 1u) != 0u);
			if (i < 8u || (i & 15u) == 15u || irq_high) {
				uint8_t early_buf[260];
				int en = vbt_btspi_try_read_packet_opt(early_buf, sizeof(early_buf), true);
				if (en > 0) {
					if (vbt_btspi_is_peri_crashdump(early_buf, (unsigned)en)) {
						dumps++;
					} else {
						rx_snap_len = ((unsigned)en < sizeof(rx_snap)) ?
						    (unsigned)en : (unsigned)sizeof(rx_snap);
						memcpy(rx_snap, early_buf, rx_snap_len);
						int ans = bt_qca_segment_answer(early_buf, (unsigned)en);
						if (ans > 0) {
							acks++;
						} else if (ans < 0) {
							seg_st = (early_buf[1] == 0xffu && en >= 6) ? early_buf[5] :
							    (en >= 7 ? early_buf[6] : 0xffu);
							refuse_st = seg_st;
							ok = false;
							seg_ok = false;
						}
					}
				}
			}
		}
		if (trace_seg || !seg_ok) {
			char hbuf[33];
			elapsed_ms = (uint32_t)((now_us() - blob_start) / 1000ull);
			vbt_fw_format_hex(rx_snap, rx_snap_len, hbuf);
			hakios_say("VENICE-BTSPI-FW-SEG: blob=%s idx=%u/%u pay=%u t=%ums ack=%u ok=%u rx=%u st=0x%02x hex=%s\n",
			    label, i, segs, (unsigned)cmd[5], elapsed_ms, want_ack ? 1u : 0u,
			    seg_ok ? 1u : 0u, rx_snap_len, seg_st, hbuf);
			(void)hakios_usb_console_poll();
			if (!seg_ok) {
				vbt_btspi_log_fw_stall(label, i, segs, want_ack ? "ack_err" : "early_err", elapsed_ms);
			}
		}
		if (!seg_ok) {
			if (ignore_final_st && (i + 1u == segs) &&
			    (seg_st == 0x06u || seg_st == 0x21u)) {
				final_st_ignored = true;
				ok = true;
			}
			break;
		}
	}
	uint32_t total_ms = (uint32_t)((now_us() - blob_start) / 1000ull);
	hakios_say("VENICE-BTSPI-FW: blob=%s kind=%u bytes=%u segs=%u/%u mode=%u(eff=%u,s4=%u) prod=0x%x rom=0x%x patch=0x%x "
	    "ok=%u acks=%u st=0x%02x ign=%u to=%u dumps=%u t=%ums\n",
	    label, (unsigned)f.kind, stream_sz, sent_segs, segs, (unsigned)f.mode, (unsigned)eff_mode,
	    strip4 ? 1u : 0u, (unsigned)f.product, (unsigned)f.rom_build, (unsigned)f.patch_version,
	    ok ? 1u : 0u, acks, refuse_st, final_st_ignored ? 1u : 0u, timed_out ? 1u : 0u, dumps, total_ms);
	(void)hakios_usb_console_poll();
	return ok;
}

static const uint8_t *
vbt_btspi_find_fw_blob(const char *const *names, unsigned count, const char **found_name, uint64_t *size_out)
{
	static const char *const dirs[] = { "fw", "image" };

	*found_name = NULL;
	*size_out = 0ull;
	for (unsigned i = 0u; i < count; i++) {
		for (unsigned d = 0u; d < 2u; d++) {
			uint64_t sz = 0ull;
			const uint8_t *p = hakios_image_file(dirs[d], names[i], &sz, NULL);

			if (p != NULL && sz > 0ull && sz <= 0xffffffffull) {
				*found_name = names[i];
				*size_out = sz;
				return p;
			}
		}
	}
	return NULL;
}

static int
vbt_btspi_peri_segment_answer(const uint8_t *buf, unsigned n, uint8_t *st_out)
{
	/*
	 * PeriPatchDLManager wire response for 0xfff0 sub 0x06 (PatchDownload):
	 *   [0x34, 0x00, 0xff, plen, 0xf0, 0x01, 0x01, 0xf0, 0xff, status, 0x06, ss_id]
	 */
	if (n >= 11u && buf[0] == 0x34u && buf[2] == 0xffu && buf[4] == 0xf0u &&
	    buf[7] == 0xf0u && buf[8] == 0xffu && buf[10] == 0x06u) {
		if (st_out != NULL) {
			*st_out = buf[9];
		}
		return buf[9] == 0u ? 1 : -1;
	}
	return 0;
}

struct vbt_peri_wait_diag {
	uint32_t rd_err;
	uint32_t bad_clen;
	uint32_t bad_h4;
	uint32_t non_bt;
	uint32_t unrelated;
	uint32_t dumps;
	uint32_t polls;
};

static void
vbt_btspi_log_peri_diag(const char *label, uint32_t idx, uint32_t segs,
    const struct vbt_peri_wait_diag *diag)
{
	uint8_t hlen_b[4] = { 0u, 0u, 0u, 0u };
	uint32_t hlen = 0xffffffffu;
	uint32_t irq_now = venice_bt.irq_pin_va != 0 ? (rd(venice_bt.irq_pin_va + 4u) & 1u) : 0u;

	if (vbt_lock()) {
		if (venice_bt.ctx_valid && !venice_bt.quiescing && venice_bt.hlen_addr != 0u &&
		    vbt_btspi_read_mem(venice_bt.hlen_addr, hlen_b, sizeof(hlen_b)) == 0) {
			hlen = vbt_le32(hlen_b);
		}
		vbt_unlock();
	}
	hakios_say("VENICE-BTSPI-PERI-DIAG: blob=%s idx=%u/%u clen=0x%x cstat=0x%x hlen=0x%x "
	    "irq=%u rd_err=%u bad_clen=%u bad_h4=%u non_bt=%u unrel=%u dumps=%u polls=%u\n",
	    label ? label : "?", idx, segs, venice_bt.last_clen, venice_bt.last_cstat, hlen,
	    irq_now, diag ? diag->rd_err : 0u, diag ? diag->bad_clen : 0u,
	    diag ? diag->bad_h4 : 0u, diag ? diag->non_bt : 0u, diag ? diag->unrelated : 0u,
	    diag ? diag->dumps : 0u, diag ? diag->polls : 0u);
	(void)hakios_usb_console_poll();
}

static bool
vbt_btspi_wait_peri_segment_ack(unsigned *dumps_seen, uint8_t *st_out,
    uint8_t *rx_copy_out, unsigned rx_copy_room, unsigned *rx_copy_len_out,
    struct vbt_peri_wait_diag *diag_out)
{
	uint8_t buf[260];
	uint64_t deadline = now_us() + 2000000ull;
	unsigned step_dumps = 0u, unrelated = 0u, polls = 0u;
	uint32_t rd_err0 = venice_bt.rd_err_cnt;
	uint32_t bad_clen0 = venice_bt.bad_clen_cnt;
	uint32_t bad_h40 = venice_bt.bad_h4_cnt;
	uint32_t non_bt0 = venice_bt.non_bt_cnt;
	bool ok = false;

	if (st_out != NULL) {
		*st_out = 0u;
	}
	if (rx_copy_len_out != NULL) {
		*rx_copy_len_out = 0u;
	}
	while (now_us() < deadline && !venice_bt.quiescing) {
		int n = vbt_btspi_try_read_packet_opt(buf, sizeof(buf), true);
		polls++;
		if (n > 0) {
			if (vbt_btspi_is_peri_crashdump(buf, (unsigned)n)) {
				step_dumps++;
				if (dumps_seen != NULL) {
					(*dumps_seen)++;
				}
				if (step_dumps >= 8u) {
					break;
				}
				continue;
			}
			if (rx_copy_out != NULL && rx_copy_room > 0u) {
				unsigned c = ((unsigned)n < rx_copy_room) ? (unsigned)n : rx_copy_room;
				memcpy(rx_copy_out, buf, c);
				if (rx_copy_len_out != NULL) {
					*rx_copy_len_out = c;
				}
			}
			int ans = vbt_btspi_peri_segment_answer(buf, (unsigned)n, st_out);
			if (ans > 0) {
				ok = true;
				break;
			}
			if (ans < 0) {
				break;
			}
			if (++unrelated >= 16u) {
				break;
			}
			continue;
		}
		vbt_delay_us(200u);
	}
	if (diag_out != NULL) {
		diag_out->rd_err = venice_bt.rd_err_cnt - rd_err0;
		diag_out->bad_clen = venice_bt.bad_clen_cnt - bad_clen0;
		diag_out->bad_h4 = venice_bt.bad_h4_cnt - bad_h40;
		diag_out->non_bt = venice_bt.non_bt_cnt - non_bt0;
		diag_out->unrelated = unrelated;
		diag_out->dumps = step_dumps;
		diag_out->polls = polls;
	}
	return ok;
}

static bool
vbt_btspi_download_peri_blob(const char *label, const uint8_t *data, uint32_t size,
    uint8_t ss_id, bool ignore_final_st, uint64_t deadline)
{
	struct bt_qca_file f = bt_qca_identify(data, size);
	static uint8_t pkt[8u + BT_QCA_SEGMENT];
	uint32_t segs, sent_segs = 0u, acks = 0u, seg_us = 150u;
	uint32_t blob_rd_err0 = venice_bt.rd_err_cnt;
	uint32_t blob_bad_clen0 = venice_bt.bad_clen_cnt;
	uint32_t blob_bad_h40 = venice_bt.bad_h4_cnt;
	uint32_t blob_non_bt0 = venice_bt.non_bt_cnt;
	unsigned dumps = 0u;
	uint8_t refuse_st = 0u;
	bool ok = true, timed_out = false, final_st_ignored = false;
	uint64_t blob_start = now_us();

	/* Across 115 boots, cgoperifw20.mbn idx=116/117 failed 17/22 (77%) at t115=122..123ms
	 * vs 2/93 (2%) at t115=128..130ms. Pace non-final segments by 150us (opt-out via
	 * bt_peri_seg_us=0) and add a 1ms settle before the final commit segment. */
	(void)PE_parse_boot_argn("bt_peri_seg_us", &seg_us, sizeof(seg_us));
	if (seg_us > 5000u) {
		seg_us = 5000u;
	}

	if (f.kind == BT_QCA_NOT_ONE) {
		hakios_say("VENICE-BTSPI-PERI-FW: blob=%s invalid(bytes=%u)\n", label, size);
		return false;
	}
	segs = bt_qca_segments(size);
	for (uint32_t i = 0u; i < segs; i++) {
		uint32_t at = i * BT_QCA_SEGMENT;
		uint32_t seg_len = (size - at < BT_QCA_SEGMENT) ? (size - at) : BT_QCA_SEGMENT;
		uint32_t wire_len = 8u + seg_len;
		uint8_t rx_snap[32];
		unsigned rx_snap_len = 0u;
		bool want_ack = bt_qca_answered(f.mode, size, i);
		bool trace_seg = (i < 4u || (i > 0u && (i % 30u) == 0u) ||
		    (segs >= 2u && i + 2u == segs) || (i + 1u == segs));
		bool trace_tx = (i < 2u || (segs >= 2u && i + 2u == segs) || (i + 1u == segs));
		bool seg_ok = true;
		uint8_t seg_st = 0u;
		struct vbt_peri_wait_diag wdiag;
		bzero(&wdiag, sizeof(wdiag));

		if (now_us() >= deadline || venice_bt.quiescing) {
			timed_out = (now_us() >= deadline);
			ok = false;
			if (timed_out) {
				uint32_t ems = (uint32_t)((now_us() - blob_start) / 1000ull);
				wdiag.rd_err = venice_bt.rd_err_cnt - blob_rd_err0;
				wdiag.bad_clen = venice_bt.bad_clen_cnt - blob_bad_clen0;
				wdiag.bad_h4 = venice_bt.bad_h4_cnt - blob_bad_h40;
				wdiag.non_bt = venice_bt.non_bt_cnt - blob_non_bt0;
				hakios_say("VENICE-BTSPI-PERI-SEG: blob=%s idx=%u/%u pay=%u t=%ums timeout\n",
				    label, i, segs, seg_len, ems);
				vbt_btspi_log_peri_diag(label, i, segs, &wdiag);
			}
			break;
		}
		if (seg_us > 0u && segs > 1u && i + 1u == segs) {
			vbt_delay_us(1000u);
		}
		if (!vbt_btspi_wait_hbuf_ready(20u)) {
			uint32_t ems = (uint32_t)((now_us() - blob_start) / 1000ull);
			ok = false;
			wdiag.rd_err = venice_bt.rd_err_cnt - blob_rd_err0;
			wdiag.bad_clen = venice_bt.bad_clen_cnt - blob_bad_clen0;
			wdiag.bad_h4 = venice_bt.bad_h4_cnt - blob_bad_h40;
			wdiag.non_bt = venice_bt.non_bt_cnt - blob_non_bt0;
			hakios_say("VENICE-BTSPI-PERI-SEG: blob=%s idx=%u/%u pay=%u t=%ums hbuf_timeout\n",
			    label, i, segs, seg_len, ems);
			vbt_btspi_log_peri_diag(label, i, segs, &wdiag);
			break;
		}
		/* PeriPatchDLManager::TlvDnldSegment (0x137fdc): 31 00 f0 ff <len+3> 06 <ss_id> <len> <payload> */
		pkt[0] = 0x31u;
		pkt[1] = 0x00u;
		pkt[2] = 0xf0u;
		pkt[3] = 0xffu;
		pkt[4] = (uint8_t)(seg_len + 3u);
		pkt[5] = 0x06u;
		pkt[6] = ss_id;
		pkt[7] = (uint8_t)seg_len;
		memcpy(&pkt[8], data + at, seg_len);
		if (trace_tx) {
			char txh[65];
			vbt_fw_format_hex_n(pkt, wire_len, 32u, txh);
			hakios_say("VENICE-BTSPI-PERI-TX: blob=%s idx=%u/%u len=%u hex=%s\n",
			    label, i, segs, wire_len, txh);
			(void)hakios_usb_console_poll();
		}
		if (venice_btspi_send_common(pkt, wire_len, false) != 0) {
			uint32_t ems = (uint32_t)((now_us() - blob_start) / 1000ull);
			ok = false;
			wdiag.rd_err = venice_bt.rd_err_cnt - blob_rd_err0;
			wdiag.bad_clen = venice_bt.bad_clen_cnt - blob_bad_clen0;
			wdiag.bad_h4 = venice_bt.bad_h4_cnt - blob_bad_h40;
			wdiag.non_bt = venice_bt.non_bt_cnt - blob_non_bt0;
			hakios_say("VENICE-BTSPI-PERI-SEG: blob=%s idx=%u/%u pay=%u t=%ums tx_err\n",
			    label, i, segs, seg_len, ems);
			vbt_btspi_log_peri_diag(label, i, segs, &wdiag);
			break;
		}
		sent_segs++;
		if (want_ack) {
			if (!vbt_btspi_wait_peri_segment_ack(&dumps, &seg_st,
			    rx_snap, sizeof(rx_snap), &rx_snap_len, &wdiag)) {
				ok = false;
				seg_ok = false;
				refuse_st = seg_st;
			} else {
				acks++;
			}
		} else {
			bool irq_high = (venice_bt.irq_pin_va != 0 &&
			    (rd(venice_bt.irq_pin_va + 4u) & 1u) != 0u);
			if (i < 4u || (i & 15u) == 15u || irq_high) {
				uint8_t early_buf[260];
				int en = vbt_btspi_try_read_packet_opt(early_buf, sizeof(early_buf), true);
				if (en > 0) {
					if (vbt_btspi_is_peri_crashdump(early_buf, (unsigned)en)) {
						dumps++;
					} else {
						rx_snap_len = ((unsigned)en < sizeof(rx_snap)) ?
						    (unsigned)en : (unsigned)sizeof(rx_snap);
						memcpy(rx_snap, early_buf, rx_snap_len);
						int ans = vbt_btspi_peri_segment_answer(early_buf, (unsigned)en, &seg_st);
						if (ans > 0) {
							acks++;
						} else if (ans < 0) {
							refuse_st = seg_st;
							ok = false;
							seg_ok = false;
						}
					}
				}
			}
			if (seg_ok && seg_us > 0u && i + 1u < segs) {
				vbt_delay_us(seg_us);
			}
		}
		if (trace_seg || !seg_ok) {
			char hbuf[33];
			uint32_t ems = (uint32_t)((now_us() - blob_start) / 1000ull);
			vbt_fw_format_hex(rx_snap, rx_snap_len, hbuf);
			hakios_say("VENICE-BTSPI-PERI-SEG: blob=%s idx=%u/%u pay=%u t=%ums ack=%u ok=%u rx=%u st=0x%02x hex=%s\n",
			    label, i, segs, seg_len, ems, want_ack ? 1u : 0u,
			    seg_ok ? 1u : 0u, rx_snap_len, seg_st, hbuf);
			(void)hakios_usb_console_poll();
			if (!seg_ok) {
				wdiag.rd_err = venice_bt.rd_err_cnt - blob_rd_err0;
				wdiag.bad_clen = venice_bt.bad_clen_cnt - blob_bad_clen0;
				wdiag.bad_h4 = venice_bt.bad_h4_cnt - blob_bad_h40;
				wdiag.non_bt = venice_bt.non_bt_cnt - blob_non_bt0;
				vbt_btspi_log_peri_diag(label, i, segs, &wdiag);
			}
		}
		if (!seg_ok) {
			if (ignore_final_st && (i + 1u == segs) &&
			    (seg_st == 0x06u || seg_st == 0x21u)) {
				final_st_ignored = true;
				ok = true;
			}
			break;
		}
	}
	uint32_t total_ms = (uint32_t)((now_us() - blob_start) / 1000ull);
	hakios_say("VENICE-BTSPI-PERI-FW: blob=%s ss=%u kind=%u bytes=%u segs=%u/%u mode=%u ok=%u acks=%u st=0x%02x ign=%u to=%u dumps=%u t=%ums\n",
	    label, (unsigned)ss_id, (unsigned)f.kind, size, sent_segs, segs, (unsigned)f.mode,
	    ok ? 1u : 0u, acks, refuse_st, final_st_ignored ? 1u : 0u, timed_out ? 1u : 0u, dumps, total_ms);
	(void)hakios_usb_console_poll();
	return ok;
}

static bool
vbt_btspi_peri_download_fw(void)
{
	static const char *const peri_fw_names[] = { "cgoperifw20.mbn", "cgoperifw20.tlv" };
	static const char *const peri_nv_names[] = { "cgoperinv20.bin" };
	uint8_t peri_pcfg[] = { 0x31u, 0x00u, 0xf0u, 0xffu, 0x06u, 0x07u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u };
	const char *pfw_name = NULL, *pnv_name = NULL;
	uint64_t pfw_sz = 0ull, pnv_sz = 0ull;
	const uint8_t *pfw_data = vbt_btspi_find_fw_blob(peri_fw_names, 2u, &pfw_name, &pfw_sz);
	const uint8_t *pnv_data = vbt_btspi_find_fw_blob(peri_nv_names, 1u, &pnv_name, &pnv_sz);
	uint32_t peri_cfg = 1u, peri_cfg_val = 1u, ignore_final_st = 1u;
	uint64_t deadline = now_us() + 15000000ull;

	(void)PE_parse_boot_argn("bt_peri_cfg", &peri_cfg, sizeof(peri_cfg));
	(void)PE_parse_boot_argn("bt_peri_cfg_val", &peri_cfg_val, sizeof(peri_cfg_val));
	(void)PE_parse_boot_argn("bt_fw_ignore_final_st", &ignore_final_st, sizeof(ignore_final_st));
	peri_pcfg[7] = (uint8_t)(peri_cfg_val & 0xffu);

	if (pfw_data == NULL) {
		hakios_say("VENICE-BTSPI-PERI-FW: missing cgoperifw20.tlv (stage into ramdisk /fw/)\n");
		return false;
	}
	if (peri_cfg != 0u) {
		uint8_t rx[64];
		unsigned rx_len = 0u, d = 0u;
		(void)vbt_btspi_send_and_wait_raw(peri_pcfg, sizeof(peri_pcfg),
		    rx, sizeof(rx), &rx_len, &d, 100u, 8u);
		vbt_log_pkt_hex("peri_pcfg", rx, rx_len, d);
		(void)hakios_usb_console_poll();
	}
	bool saved_tx_fast = venice_bt.bb_tx_fast;
	venice_bt.bb_tx_fast = false;
	if (!vbt_btspi_download_peri_blob(pfw_name, pfw_data, (uint32_t)pfw_sz, 0x00u,
	    ignore_final_st != 0u, deadline)) {
		venice_bt.bb_tx_fast = saved_tx_fast;
		return false;
	}
	venice_bt.bb_tx_fast = saved_tx_fast;
	vbt_delay_us(10000u);
	if (pnv_data != NULL) {
		if (!vbt_btspi_download_peri_blob(pnv_name, pnv_data, (uint32_t)pnv_sz, 0x00u,
		    ignore_final_st != 0u, deadline)) {
			return false;
		}
		vbt_delay_us(10000u);
	} else {
		hakios_say("VENICE-BTSPI-PERI-FW: nvm=skipped(missing cgoperinv20.bin)\n");
	}
	return true;
}

static void
vbt_btspi_drain_nonbt(const char *phase, unsigned max_pkts, unsigned wait_ms)
{
	uint8_t buf[260];
	unsigned cnt = 0u, dumps = 0u;
	uint32_t first_h = 0u, last_h = 0u;
	uint64_t deadline = now_us() + (uint64_t)wait_ms * 1000ull;

	while (cnt < max_pkts && !venice_bt.quiescing) {
		int n = vbt_btspi_try_read_packet_opt(buf, sizeof(buf), true);
		if (n > 0) {
			uint32_t h = vbt_be32_pad(buf, (unsigned)n);
			if (cnt == 0u) {
				first_h = h;
			}
			last_h = h;
			cnt++;
			if (vbt_btspi_is_peri_crashdump(buf, (unsigned)n)) {
				dumps++;
			}
			continue;
		}
		if (now_us() >= deadline) {
			break;
		}
		vbt_delay_us(1000u);
	}
	hakios_say("VENICE-BTSPI-DRAIN: phase=%s cnt=%u dumps=%u first=0x%08x last=0x%08x clen=0x%x\n",
	    phase ? phase : "?", cnt, dumps, first_h, last_h, venice_bt.last_clen);
	(void)hakios_usb_console_poll();
}

static void
vbt_btspi_log_build_info(void)
{
	static const uint8_t binfo_req[] = { 0x01u, 0x00u, 0xfcu, 0x01u, 0x20u };
	uint8_t rx[128];
	unsigned rx_len = 0u, dumps = 0u;

	(void)vbt_btspi_send_and_wait_raw(binfo_req, sizeof(binfo_req),
	    rx, sizeof(rx), &rx_len, &dumps, 100u, 8u);
	vbt_log_pkt_hex("binfo", rx, rx_len, dumps);
	(void)hakios_usb_console_poll();
}

static const uint8_t *
vbt_btspi_nvm_fit_copy(const uint8_t *src, uint32_t sz, uint8_t *dst, uint32_t dst_cap)
{
	uint32_t off = 4u, changed = 0u;

	if (src == NULL || dst == NULL || sz < 4u || sz > dst_cap || (src[0] & 0xffu) != 2u) {
		return src;
	}
	memcpy(dst, src, sz);
	while (off + 12u <= sz) {
		uint16_t tid = (uint16_t)(dst[off] | ((uint16_t)dst[off + 1u] << 8));
		uint16_t tlen = (uint16_t)(dst[off + 2u] | ((uint16_t)dst[off + 3u] << 8));
		if (off + 12u + tlen > sz) {
			break;
		}
		if (tid == 17u && tlen >= 1u) {
			/* Disable IBS (bit 7 of byte 0) */
			dst[off + 12u] &= (uint8_t)~0x80u;
			changed++;
		} else if (tid == 27u && tlen >= 1u) {
			/* Disable deep sleep */
			dst[off + 12u] = 0u;
			changed++;
		}
		off += 12u + tlen;
	}
	hakios_say("VENICE-BTSPI-NVMFIT: bytes=%u changed=%u\n", sz, changed);
	return dst;
}

static bool
vbt_btspi_nvm_tag_in_subset(uint16_t tid)
{
	/* Safe essential NVM tags (no IBS tag 17, no deep-sleep tag 27, no >1KB RF cal tags 1176..1184) */
	return tid == 1u || tid == 2u || tid == 8u || tid == 10u ||
	    tid == 21u || tid == 31u || tid == 32u;
}

static const uint8_t *
vbt_btspi_nvm_repack(const uint8_t *src, uint32_t src_sz, uint32_t mode,
    uint8_t *dst, uint32_t dst_cap, uint32_t *out_sz)
{
	/* Default Xiaomi 18 WCN8841 BD_ADDR from cgobtnv20.bin tag 2 (LE wire order) */
	static const uint8_t default_bd[6] = { 0xadu, 0x5au, 0x01u, 0x00u, 0x50u, 0x88u };
	uint8_t bd[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
	uint32_t off = 4u, w = 4u, tags = 0u;
	bool found_bd = false;

	if (dst == NULL || dst_cap < 32u || out_sz == NULL) {
		return NULL;
	}
	if (src != NULL && src_sz >= 4u && (src[0] & 0xffu) == 2u) {
		while (off + 12u <= src_sz) {
			uint16_t tid = (uint16_t)(src[off] | ((uint16_t)src[off + 1u] << 8));
			uint16_t tlen = (uint16_t)(src[off + 2u] | ((uint16_t)src[off + 3u] << 8));
			uint32_t rec_sz = 12u + (uint32_t)tlen;
			if (off + rec_sz > src_sz) {
				break;
			}
			bool take = (mode == 3u) ? (tid == 2u) :
			    (mode == 4u || mode == 7u) ? (tid != 17u && tid != 27u && tid < 1000u) :
			    (mode == 5u || mode == 8u) ? (tid != 17u && tid != 27u && tlen <= 243u) :
			    vbt_btspi_nvm_tag_in_subset(tid);
			if (take && w + rec_sz <= dst_cap) {
				memcpy(&dst[w], &src[off], rec_sz);
				w += rec_sz;
				tags++;
				if (tid == 2u && tlen == 6u) {
					memcpy(bd, &src[off + 12u], 6u);
					found_bd = true;
				}
			}
			off += rec_sz;
		}
	}
	if (!found_bd && w + 18u <= dst_cap) {
		memset(&dst[w], 0u, 12u);
		dst[w] = 2u;     /* tag_id = 2 (BD_ADDR) */
		dst[w + 2u] = 6u; /* tag_len = 6 */
		memcpy(&dst[w + 12u], default_bd, 6u);
		memcpy(bd, default_bd, 6u);
		w += 18u;
		tags++;
	}
	uint32_t tlv_len = w - 4u;
	dst[0] = 2u; /* TLV_TYPE_NVM */
	dst[1] = (uint8_t)(tlv_len & 0xffu);
	dst[2] = (uint8_t)((tlv_len >> 8) & 0xffu);
	dst[3] = (uint8_t)((tlv_len >> 16) & 0xffu);
	*out_sz = w;
	hakios_say("VENICE-BTSPI-NVMPACK: mode=%s tags=%u bytes=%u tlv_len=%u bd=%02x:%02x:%02x:%02x:%02x:%02x\n",
	    mode == 3u ? "bdonly" : mode == 4u ? "no1k" : mode == 5u ? "le243" : mode == 7u ? "b27_no1k" : mode == 8u ? "b27_le243" : "subset",
	    tags, w, tlv_len,
	    bd[5], bd[4], bd[3], bd[2], bd[1], bd[0]);
	(void)hakios_usb_console_poll();
	return dst;
}

static bool
vbt_btspi_set_bdaddr_vendor(uint8_t bd_out[6], bool *bd_ok_out)
{
	/*
	 * QCA vendor EDL_NVM_ACCESS_OPCODE (0xFC0B):
	 *   H4=0x01, op=0x0b 0xfc, plen=9, cmd=0x01(SET), tag=0x02(BD_ADDR), len=6, bd(LE)
	 */
	static const uint8_t cmd_set_bd[] = {
		0x01u, 0x0bu, 0xfcu, 0x09u, 0x01u, 0x02u, 0x06u,
		0xadu, 0x5au, 0x01u, 0x00u, 0x50u, 0x88u
	};
	static const uint8_t hci_read_bd[] = { 0x01u, 0x09u, 0x10u, 0x00u };
	uint8_t evt[32];
	unsigned evt_len = 0u;
	uint8_t set_st = 0xffu, rd_st = 0xffu;
	bool set_ok = vbt_hci_cmd_and_wait(cmd_set_bd, sizeof(cmd_set_bd), 0xfc0bu,
	    evt, sizeof(evt), &evt_len, &set_st);
	bool rd_ok = false;

	if (set_ok) {
		rd_ok = vbt_hci_cmd_and_wait(hci_read_bd, sizeof(hci_read_bd), 0x1009u,
		    evt, sizeof(evt), &evt_len, &rd_st);
		if (rd_ok && evt_len >= 13u) {
			memcpy(bd_out, &evt[7], 6u);
			if (bd_ok_out != NULL) {
				*bd_ok_out = true;
			}
		}
	}
	hakios_say("VENICE-BTSPI-BDSET: ok=%u st=0x%02x rd=%u bd=%02x:%02x:%02x:%02x:%02x:%02x\n",
	    set_ok ? 1u : 0u, set_st, rd_ok ? 1u : 0u,
	    bd_out[5], bd_out[4], bd_out[3], bd_out[2], bd_out[1], bd_out[0]);
	(void)hakios_usb_console_poll();
	return set_ok && rd_ok;
}

static void
vbt_btspi_le_scan(uint32_t scan_ms)
{
	/* Standard HCI LE passive scan sequence: Set_Event_Mask -> LE_Set_Event_Mask ->
	 * LE_Set_Scan_Parameters -> LE_Set_Scan_Enable(1) -> collect reports -> LE_Set_Scan_Enable(0). */
	static const uint8_t cmd_ev_mask[] = {
		0x01u, 0x01u, 0x0cu, 0x08u,
		0xffu, 0xffu, 0xfbu, 0xffu, 0x07u, 0xf8u, 0xbfu, 0x3du
	};
	static const uint8_t cmd_le_mask[] = {
		0x01u, 0x01u, 0x20u, 0x08u,
		0xffu, 0xffu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
	};
	static const uint8_t cmd_scan_param[] = {
		0x01u, 0x0bu, 0x20u, 0x07u,
		0x00u,             /* passive scan */
		0x60u, 0x00u,      /* interval 60ms (0x60 * 0.625ms) */
		0x30u, 0x00u,      /* window 30ms */
		0x00u,             /* public own address */
		0x00u              /* accept all advertising packets */
	};
	static const uint8_t cmd_scan_on[]  = { 0x01u, 0x0cu, 0x20u, 0x02u, 0x01u, 0x00u };
	static const uint8_t cmd_scan_off[] = { 0x01u, 0x0cu, 0x20u, 0x02u, 0x00u, 0x00u };
	uint8_t st[5] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
	bool ok[5] = { false, false, false, false, false };
	unsigned reports = 0u, pkts = 0u, sub02 = 0u, sub0d = 0u, other = 0u, dumps = 0u;
	uint8_t first_addr[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
	int first_rssi = 0;
	bool have_first = false;

	if (scan_ms == 1u) {
		scan_ms = 1500u;
	} else if (scan_ms > 5000u) {
		scan_ms = 5000u;
	}

	ok[0] = vbt_hci_cmd_and_wait(cmd_ev_mask, sizeof(cmd_ev_mask), 0x0c01u, NULL, 0u, NULL, &st[0]);
	ok[1] = vbt_hci_cmd_and_wait(cmd_le_mask, sizeof(cmd_le_mask), 0x2001u, NULL, 0u, NULL, &st[1]);
	ok[2] = vbt_hci_cmd_and_wait(cmd_scan_param, sizeof(cmd_scan_param), 0x200bu, NULL, 0u, NULL, &st[2]);
	if (ok[2]) {
		ok[3] = vbt_hci_cmd_and_wait(cmd_scan_on, sizeof(cmd_scan_on), 0x200cu, NULL, 0u, NULL, &st[3]);
	}
	if (ok[3]) {
		uint8_t buf[260];
		uint64_t start = now_us();
		uint64_t deadline = start + (uint64_t)scan_ms * 1000ull;
		uint64_t next_cdc = start + 50000ull;

		while (now_us() < deadline && pkts < 256u && !venice_bt.quiescing) {
			int n = vbt_btspi_try_read_packet_opt(buf, sizeof(buf), true);
			if (n > 0) {
				pkts++;
				if (vbt_btspi_is_peri_crashdump(buf, (unsigned)n)) {
					dumps++;
				} else if (n >= 5 && buf[0] == 0x04u && buf[1] == 0x3eu) {
					uint8_t sub = buf[3];
					uint8_t num = buf[4];
					if (sub == 0x02u) {
						sub02 += num;
						reports += num;
						if (!have_first && n >= 14) {
							memcpy(first_addr, &buf[7], 6u);
							first_rssi = (int)(int8_t)buf[n - 1];
							have_first = true;
						}
					} else if (sub == 0x0du) {
						sub0d += num;
						reports += num;
						if (!have_first && n >= 18) {
							memcpy(first_addr, &buf[8], 6u);
							first_rssi = (int)(int8_t)buf[17];
							have_first = true;
						}
					} else {
						other++;
					}
				} else {
					other++;
				}
				continue;
			}
			uint64_t t = now_us();
			if (t >= next_cdc) {
				(void)hakios_usb_console_poll();
				next_cdc = t + 50000ull;
			}
			vbt_delay_us(500u);
		}
		ok[4] = vbt_hci_cmd_and_wait(cmd_scan_off, sizeof(cmd_scan_off), 0x200cu, NULL, 0u, NULL, &st[4]);
	}
	hakios_say("VENICE-BTSPI-SCAN: reports=%u pkts=%u sub02=%u sub0d=%u other=%u dumps=%u ms=%u "
	    "rc=(%u,%u,%u,%u,%u) first=%02x:%02x:%02x:%02x:%02x:%02x rssi=%d\n",
	    reports, pkts, sub02, sub0d, other, dumps, scan_ms,
	    ok[0] ? 1u : 0u, ok[1] ? 1u : 0u, ok[2] ? 1u : 0u, ok[3] ? 1u : 0u, ok[4] ? 1u : 0u,
	    first_addr[5], first_addr[4], first_addr[3], first_addr[2], first_addr[1], first_addr[0],
	    first_rssi);
	(void)hakios_usb_console_poll();
}

#include "cgobtnv20_b27_data.inc"

static bool
vbt_btspi_download_firmware_and_verify(uint8_t bd_out[6], bool *bd_ok_out, bool *board_abort)
{
	static const char *const patch_names[] = { "cgobtfw20.mbn", "cgobtfw20.tlv" };
	static const char *const nvm_names[] = { "cgobtnv20.bin" };
	static const char *const nvm_b27_names[] = { "cgobtnv20.b27" };
	static const uint8_t hci_reset[] = { 0x01u, 0x03u, 0x0cu, 0x00u };
	static const uint8_t hci_read_ver[] = { 0x01u, 0x01u, 0x10u, 0x00u };
	static const uint8_t hci_read_bd[] = { 0x01u, 0x09u, 0x10u, 0x00u };
	static const uint8_t hci_le_feat[] = { 0x01u, 0x03u, 0x20u, 0x00u };
	static uint8_t nvm_fit_buf[20480];
	uint8_t edl_patch_cfg[] = { 0x01u, 0x00u, 0xfcu, 0x05u, 0x28u, 0x01u, 0x00u, 0x00u, 0x00u };
	const char *patch_name = NULL, *nvm_name = NULL;
	uint64_t patch_sz = 0ull, nvm_sz = 0ull;
	const uint8_t *patch_data = vbt_btspi_find_fw_blob(patch_names, 2u, &patch_name, &patch_sz);
	const uint8_t *nvm_data = vbt_btspi_find_fw_blob(nvm_names, 1u, &nvm_name, &nvm_sz);
	uint8_t evt[32];
	unsigned evt_len = 0u;
	uint8_t rst_st = 0xffu, ver_st = 0xffu, bd_st = 0xffu, le_st = 0xffu;
	uint8_t hci_ver = 0u, lmp_ver = 0u;
	uint16_t hci_rev = 0u, mfr = 0u, lmp_subver = 0u;
	uint64_t le_feat = 0ull;
	bool rst_ok = false, ver_ok = false, bd_ok = false, le_ok = false;
	uint32_t fw_cfg = 1u, fw_cfg_val = 1u, fw_ack_all = 0u, fw_strip4 = 0u;
	uint32_t fw_nvm_only = 0u, fw_nvm_first = 0u, fw_no_nvm = 0u, fw_nvm_fit = 0u;
	uint32_t fw_nvm_mode = 6u, fw_set_bdaddr = 0u, le_scan_ms = 0u;
	bool fw_nvm_mode_set = false, fw_ign_set = false;
	uint32_t fw_verify_hbuf = 0u, fw_ignore_final_st = 1u, fw_post_ms = 50u, fw_max_ms = 25000u;

	(void)PE_parse_boot_argn("bt_fw_cfg", &fw_cfg, sizeof(fw_cfg));
	(void)PE_parse_boot_argn("bt_fw_cfg_val", &fw_cfg_val, sizeof(fw_cfg_val));
	(void)PE_parse_boot_argn("bt_fw_ack_all", &fw_ack_all, sizeof(fw_ack_all));
	(void)PE_parse_boot_argn("bt_fw_strip4", &fw_strip4, sizeof(fw_strip4));
	(void)PE_parse_boot_argn("bt_fw_nvm_only", &fw_nvm_only, sizeof(fw_nvm_only));
	(void)PE_parse_boot_argn("bt_fw_nvm_first", &fw_nvm_first, sizeof(fw_nvm_first));
	(void)PE_parse_boot_argn("bt_fw_no_nvm", &fw_no_nvm, sizeof(fw_no_nvm));
	(void)PE_parse_boot_argn("bt_fw_nvm_fit", &fw_nvm_fit, sizeof(fw_nvm_fit));
	fw_nvm_mode_set = PE_parse_boot_argn("bt_fw_nvm_mode", &fw_nvm_mode, sizeof(fw_nvm_mode));
	(void)PE_parse_boot_argn("bt_fw_set_bdaddr", &fw_set_bdaddr, sizeof(fw_set_bdaddr));
	(void)PE_parse_boot_argn("bt_le_scan", &le_scan_ms, sizeof(le_scan_ms));
	(void)PE_parse_boot_argn("bt_fw_verify_hbuf", &fw_verify_hbuf, sizeof(fw_verify_hbuf));
	fw_ign_set = PE_parse_boot_argn("bt_fw_ignore_final_st", &fw_ignore_final_st, sizeof(fw_ignore_final_st));
	(void)PE_parse_boot_argn("bt_fw_post_ms", &fw_post_ms, sizeof(fw_post_ms));
	(void)PE_parse_boot_argn("bt_fw_max_ms", &fw_max_ms, sizeof(fw_max_ms));
	if (!fw_nvm_mode_set && (fw_nvm_fit != 0u || fw_nvm_only != 0u || fw_nvm_first != 0u)) {
		fw_nvm_mode = 1u;
	}
	if (fw_no_nvm != 0u) {
		fw_nvm_mode = 0u;
	}
	if (fw_nvm_mode >= 6u && fw_nvm_mode <= 8u && !fw_ign_set) {
		fw_ignore_final_st = 0u; /* Fail-closed on NVM_LENGTH_ERROR (0x06) for b27 modes */
	}
	if (fw_max_ms < 500u) {
		fw_max_ms = 500u;
	}
	if (fw_post_ms > 2000u) {
		fw_post_ms = 2000u;
	}
	edl_patch_cfg[5] = (uint8_t)(fw_cfg_val & 0xffu);
	uint64_t fw_deadline = now_us() + (uint64_t)fw_max_ms * 1000ull;

	if (fw_nvm_only == 0u && patch_data == NULL) {
		hakios_say("VENICE-BTSPI-FW: missing cgobtfw20.mbn/.tlv (stage into ramdisk /fw/)\n");
		return false;
	}
	const char *b27_src = NULL;
	if (fw_nvm_mode >= 6u && fw_nvm_mode <= 8u) {
		const char *ram_b27_name = NULL;
		uint64_t ram_b27_sz = 0ull;
		const uint8_t *ram_b27 = vbt_btspi_find_fw_blob(nvm_b27_names, 1u, &ram_b27_name, &ram_b27_sz);
		if (ram_b27 != NULL && ram_b27_sz == VBT_CGOBTNV20_B27_BYTES && ram_b27[0] == 2u) {
			nvm_data = ram_b27;
			nvm_sz = ram_b27_sz;
			nvm_name = ram_b27_name;
			b27_src = "ramdisk";
		} else {
			nvm_data = vbt_cgobtnv20_b27_stock;
			nvm_sz = VBT_CGOBTNV20_B27_BYTES;
			nvm_name = "cgobtnv20.b27";
			b27_src = "embedded";
		}
		if (fw_nvm_mode == 7u || fw_nvm_mode == 8u) {
			uint32_t packed_sz = 0u;
			nvm_data = vbt_btspi_nvm_repack(nvm_data, (uint32_t)nvm_sz, fw_nvm_mode,
			    nvm_fit_buf, sizeof(nvm_fit_buf), &packed_sz);
			nvm_sz = packed_sz;
			nvm_name = (fw_nvm_mode == 7u) ? "b27_no1k.bin" : "b27_le243.bin";
		}
		hakios_say("VENICE-BTSPI-NVM-B27: src=%s mode=%u bytes=%u tags=%u ver=00341.1 ign=%u\n",
		    b27_src, fw_nvm_mode, (unsigned)nvm_sz,
		    fw_nvm_mode == 6u ? VBT_CGOBTNV20_B27_TAGS : 0u, fw_ignore_final_st ? 1u : 0u);
		(void)hakios_usb_console_poll();
	} else if (fw_nvm_mode >= 2u && fw_nvm_mode <= 5u) {
		uint32_t packed_sz = 0u;
		nvm_data = vbt_btspi_nvm_repack(nvm_data, (uint32_t)nvm_sz, fw_nvm_mode,
		    nvm_fit_buf, sizeof(nvm_fit_buf), &packed_sz);
		nvm_sz = packed_sz;
		if (nvm_name == NULL) {
			nvm_name = (fw_nvm_mode == 3u) ? "nvm_bdonly.bin" :
			    (fw_nvm_mode == 4u) ? "nvm_no1k.bin" :
			    (fw_nvm_mode == 5u) ? "nvm_le243.bin" : "nvm_subset.bin";
		}
	} else if (fw_nvm_fit != 0u && nvm_data != NULL) {
		nvm_data = vbt_btspi_nvm_fit_copy(nvm_data, (uint32_t)nvm_sz, nvm_fit_buf, sizeof(nvm_fit_buf));
	}
	vbt_btspi_log_edl_version("pre");
	if (fw_cfg != 0u) {
		uint8_t pcfg_rx[64];
		unsigned pcfg_len = 0u, pcfg_d = 0u;
		bool pcfg_ok = vbt_btspi_send_and_wait_raw(edl_patch_cfg, sizeof(edl_patch_cfg),
		    pcfg_rx, sizeof(pcfg_rx), &pcfg_len, &pcfg_d, 100u, 8u);
		vbt_log_pkt_hex("pcfg", pcfg_rx, pcfg_len, pcfg_d);
		(void)pcfg_ok;
		(void)hakios_usb_console_poll();
	}
	if (fw_nvm_only != 0u) {
		if (nvm_data == NULL) {
			hakios_say("VENICE-BTSPI-FW: missing cgobtnv20.bin (nvm_only=1)\n");
			return false;
		}
		if (!vbt_btspi_download_blob(nvm_name, nvm_data, (uint32_t)nvm_sz,
		    fw_ack_all != 0u, fw_strip4 != 0u, fw_verify_hbuf != 0u,
		    fw_ignore_final_st != 0u, fw_deadline, NULL)) {
			return false;
		}
	} else if (fw_nvm_first != 0u) {
		if (fw_nvm_mode != 0u && nvm_data != NULL) {
			if (!vbt_btspi_download_blob(nvm_name, nvm_data, (uint32_t)nvm_sz,
			    fw_ack_all != 0u, fw_strip4 != 0u, fw_verify_hbuf != 0u,
			    fw_ignore_final_st != 0u, fw_deadline, NULL)) {
				return false;
			}
			vbt_delay_us(10000u);
		}
		if (!vbt_btspi_download_blob(patch_name, patch_data, (uint32_t)patch_sz,
		    fw_ack_all != 0u, fw_strip4 != 0u, fw_verify_hbuf != 0u,
		    fw_ignore_final_st != 0u, fw_deadline, NULL)) {
			return false;
		}
		vbt_btspi_drain_nonbt("postpatch", 32u, fw_post_ms);
		vbt_btspi_log_edl_version("mid");
		vbt_btspi_log_build_info();
	} else {
		bool clean_patch = false;
		bool bid_profile = fw_nvm_mode == 2u && nvm_data && nvm_sz == 201u &&
		    fw_cfg == 1u && fw_cfg_val == 1u && !fw_strip4 && !fw_ack_all && !fw_nvm_fit &&
		    !fw_set_bdaddr && !le_scan_ms && venice_bt.async_mode == 3 &&
		    vbt_check_requested(venice_bt.async_mode) && vbt_check_arg("bt_chk", 1u) &&
		    (vbt_check_arg("wifi_p180", 2u) || vbt_check_arg_mask("wifi_p186", 1u)) &&
		    vbt_check_arg("wifi_vrm_cfg", 25u) &&
		    vbt_check_arg("wifi_p146", 8336627u);
		if (!vbt_btspi_download_blob(patch_name, patch_data, (uint32_t)patch_sz,
		    fw_ack_all != 0u, fw_strip4 != 0u, fw_verify_hbuf != 0u,
		    fw_ignore_final_st != 0u, fw_deadline, bid_profile ? &clean_patch : NULL)) {
			return false;
		}
		vbt_btspi_drain_nonbt("postpatch", 32u, fw_post_ms);
		bool valid_mid = vbt_btspi_log_edl_version("mid");
		if (bid_profile) {
			if (!vbt_read_board_once(fw_deadline, clean_patch && valid_mid)) {
				*board_abort = true;
				return false;
			}
		} else {
			vbt_btspi_log_build_info();
		}
		if (fw_nvm_mode == 0u) {
			hakios_say("VENICE-BTSPI-FW: nvm=skipped(bt_fw_no_nvm=1)\n");
		} else if (nvm_data != NULL) {
			if (!vbt_btspi_download_blob(nvm_name, nvm_data, (uint32_t)nvm_sz,
			    fw_ack_all != 0u, fw_strip4 != 0u, fw_verify_hbuf != 0u,
			    fw_ignore_final_st != 0u, fw_deadline, NULL)) {
				return false;
			}
		} else {
			hakios_say("VENICE-BTSPI-FW: nvm=skipped(missing cgobtnv20.bin)\n");
		}
	}
	vbt_btspi_drain_nonbt("prerst", 32u, 20u);

	rst_ok = vbt_hci_cmd_and_wait(hci_reset, sizeof(hci_reset), 0x0c03u, NULL, 0u, NULL, &rst_st);
	if (rst_ok) {
		if (fw_set_bdaddr != 0u) {
			(void)vbt_btspi_set_bdaddr_vendor(bd_out, &bd_ok);
		}
		ver_ok = vbt_hci_cmd_and_wait(hci_read_ver, sizeof(hci_read_ver), 0x1001u,
		    evt, sizeof(evt), &evt_len, &ver_st);
		if (ver_ok && evt_len >= 15u) {
			hci_ver = evt[7];
			hci_rev = (uint16_t)(evt[8] | ((uint16_t)evt[9] << 8));
			lmp_ver = evt[10];
			mfr = (uint16_t)(evt[11] | ((uint16_t)evt[12] << 8));
			lmp_subver = (uint16_t)(evt[13] | ((uint16_t)evt[14] << 8));
		}

		bd_ok = vbt_hci_cmd_and_wait(hci_read_bd, sizeof(hci_read_bd), 0x1009u,
		    evt, sizeof(evt), &evt_len, &bd_st);
		if (bd_ok && evt_len >= 13u) {
			memcpy(bd_out, &evt[7], 6u);
			if (bd_ok_out != NULL) {
				*bd_ok_out = true;
			}
		}

		le_ok = vbt_hci_cmd_and_wait(hci_le_feat, sizeof(hci_le_feat), 0x2003u,
		    evt, sizeof(evt), &evt_len, &le_st);
		if (le_ok && evt_len >= 15u) {
			for (unsigned i = 0u; i < 8u; i++) {
				le_feat |= ((uint64_t)evt[7u + i] << (i * 8u));
			}
		}
		vbt_btspi_log_edl_version("post");
		if (le_scan_ms != 0u) {
			vbt_btspi_le_scan(le_scan_ms);
		}
	}
	hakios_say("VENICE-BTSPI-POSTFW: rst=(%u,0x%02x) ver=(%u,hci=%u/0x%04x,lmp=%u/0x%04x,mfr=0x%04x) "
	    "bd=(%u,%02x:%02x:%02x:%02x:%02x:%02x) le_feat=(%u,0x%016llx)\n",
	    rst_ok ? 1u : 0u, rst_st,
	    ver_ok ? 1u : 0u, (unsigned)hci_ver, (unsigned)hci_rev,
	    (unsigned)lmp_ver, (unsigned)lmp_subver, (unsigned)mfr,
	    bd_ok ? 1u : 0u, bd_out[5], bd_out[4], bd_out[3], bd_out[2], bd_out[1], bd_out[0],
	    le_ok ? 1u : 0u, (unsigned long long)le_feat);
	return rst_ok;
}

static void
vbt_btspi_probe_edl_and_peri(void)
{
	static const uint8_t edl_patch_ver_req[] = { 0x01u, 0x00u, 0xfcu, 0x01u, 0x19u };
	static const uint8_t peri_wake_soc[]     = { 0x15u, 0xfdu };
	static const uint8_t peri_patch_ver[]    = { 0x31u, 0x00u, 0xf0u, 0xffu, 0x02u, 0x05u, 0x03u };
	uint8_t buf[260];
	unsigned edl_len = 0u, wake_len = 0u, peri_len = 0u, dumps = 0u;
	uint32_t edl_hdr = 0u, wake_hdr = 0u, peri_hdr = 0u;
	bool edl_ok, wake_ok, peri_ok;

	edl_ok = vbt_btspi_send_and_wait_raw(edl_patch_ver_req, sizeof(edl_patch_ver_req),
	    buf, sizeof(buf), &edl_len, &dumps, 40u, 16u);
	if (edl_ok && edl_len > 0u) {
		edl_hdr = vbt_be32_pad(buf, edl_len);
	}

	wake_ok = vbt_btspi_send_and_wait_raw(peri_wake_soc, sizeof(peri_wake_soc),
	    buf, sizeof(buf), &wake_len, &dumps, 40u, 16u);
	if (wake_ok && wake_len > 0u) {
		wake_hdr = vbt_be32_pad(buf, wake_len);
	}

	peri_ok = vbt_btspi_send_and_wait_raw(peri_patch_ver, sizeof(peri_patch_ver),
	    buf, sizeof(buf), &peri_len, &dumps, 40u, 16u);
	if (peri_ok && peri_len > 0u) {
		peri_hdr = vbt_be32_pad(buf, peri_len);
	}

	hakios_say("VENICE-BTSPI-EDL: edl=(ok=%u,len=%u,h=%08x) wake=(ok=%u,len=%u,h=%08x) "
	    "peri=(ok=%u,len=%u,h=%08x) dumps=%u\n",
	    edl_ok ? 1u : 0u, edl_len, edl_hdr,
	    wake_ok ? 1u : 0u, wake_len, wake_hdr,
	    peri_ok ? 1u : 0u, peri_len, peri_hdr, dumps);
}

static bool
vbt_rpmh_write(const uint32_t *address, const uint32_t *data, unsigned count)
{
	const char *err;

	if (venice_bt.rsc_va == 0) {
		return false;
	}
	err = hakios_rpmh_send_shared(venice_bt.rsc_va, venice_bt.tcs_offset, address, data, count,
	    venice_bt.quiescing);
	if (err != NULL) {
		hakios_say("bt-uart: sm8950: RPMh write failed (%s)\n", err);
		return false;
	}
	return true;
}

/* Diagnostic clock only, same now_us() as Wi-Fi. Order bits are
 * C1A, L6K, S7G, S4C, S1J, L4G, L2D, S3C. Ownership is unchanged. */
struct vbt_release_clock {
	uint64_t begin[8], end[8];
	uint32_t observed, ok, full_ok;
};
static struct vbt_release_clock vbt_release_times;

static inline bool
vbt_timed_release(struct vbt_release_clock *clock, unsigned key,
    const uint32_t *addr, const uint32_t *data, unsigned count)
{
	if (!clock || key >= 8u) return vbt_rpmh_write(addr, data, count);
	clock->begin[key] = now_us();
	bool ok = vbt_rpmh_write(addr, data, count);
	clock->end[key] = now_us();
	clock->observed |= 1u << key;
	if (ok) {
		clock->ok |= 1u << key;
		if (count > 1u) clock->full_ok |= 1u << key;
	}
	return ok;
}

static void __attribute__((noinline, minsize))
vbt_log_release_times(const struct vbt_release_clock *c)
{
	hakios_say("VENICE-BTSPI-CBCR: ok=0x%x full=0x%x\n", c->ok, c->full_ok);
	for (unsigned i=0u; i<8u; ++i) {
		if ((c->observed & (1u << i)) == 0u) continue;
		hakios_say("VENICE-BTSPI-CBCT: id=%u begin=%llu end=%llu\n", i,
		    (unsigned long long)c->begin[i], (unsigned long long)c->end[i]);
	}
}

static void
venice_bt_quiesce(void)
{
	bool had_pwr;

	if (!venice_bt.active) {
		return;
	}
	__atomic_store_n(&venice_bt.quiescing, true, __ATOMIC_RELEASE);
	vbt_rpmh_leaving = true;
	/* Close admission before checking for an in-flight owner. */
	uint32_t stage = __atomic_load_n(&vbt_check_stage, __ATOMIC_ACQUIRE);
	while (stage != VBT_CHECK_BUSY && !__atomic_compare_exchange_n(&vbt_check_stage,
	    &stage, VBT_CHECK_OFF, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
	venice_btspi_kick();
	/* On a live kernel let the worker and any outstanding host transfer
	 * finish before restoring the pins. The panic path has stopped the CPUs. */
	if (ml_get_interrupts_enabled()) {
		for (unsigned w = 0u; __atomic_load_n(&venice_bt.async_running, __ATOMIC_ACQUIRE) ||
		    __atomic_load_n(&vbt_check_stage, __ATOMIC_ACQUIRE) == VBT_CHECK_BUSY ||
		    __atomic_load_n(&venice_bt.spi_busy, __ATOMIC_ACQUIRE) != 0; w++) {
			if (w == 500u) {
				hakios_say("VENICE-BTSPI-QUIESCE: busy restored=0\n");
				return;
			}
			sleep_us(1000u);
		}
	}
	__atomic_store_n(&vbt_check_stage, VBT_CHECK_OFF, __ATOMIC_RELEASE);
	/* A claimed handoff must have a final owner even if pass 2 is
	 * cancelled or fails before issuing all of its normal releases. */
	uint32_t votes = __atomic_exchange_n(&vbt_vote_state, VBT_VOTES_CLOSED, __ATOMIC_ACQ_REL);
	had_pwr = venice_bt.pwr_rails_added != 0u || venice_bt.pwr_rf_added;

	if (venice_bt.gpi_dma_active || venice_bt.gpi_dma_smmu_mod) {
		vbt_gpi_stream_teardown(false);
	}
	if (venice_bt.se_va != 0 && venice_bt.se_saved) {
		if ((rd(venice_bt.se_va + VBT_GENI_STATUS) & VBT_GENI_STATUS_M_ACTIVE) != 0u) {
			vbt_geni_recover(venice_bt.se_va, venice_bt.rx_depth);
		}
		for (size_t i = VBT_SE_SAVE_COUNT; i > 0u; i--) {
			wr(venice_bt.se_va + vbt_se_save_offs[i - 1u], venice_bt.orig_se_regs[i - 1u]);
		}
		venice_bt.se_saved = false;
	}
	if (venice_bt.spmi_en_saved && venice_bt.spmi_en_wr != 0) {
		if (ml_get_interrupts_enabled()) {
			hakios_spmi_lock();
		}
		if (venice_bt.spmi_en_full) {
			(void)hakios_spmi_write_arb(&venice_bt.arb, venice_bt.spmi_en_wr, 0x44u, venice_bt.orig_spmi_en_out);
			(void)hakios_spmi_write_arb(&venice_bt.arb, venice_bt.spmi_en_wr, 0x40u, venice_bt.orig_spmi_en_mode);
		}
		(void)hakios_spmi_write_arb(&venice_bt.arb, venice_bt.spmi_en_wr, 0x46u, venice_bt.orig_spmi_en_ctl);
		if (ml_get_interrupts_enabled()) {
			hakios_spmi_unlock();
		}
		venice_bt.spmi_en_full = false;
		venice_bt.spmi_en_saved = false;
	}
	if (venice_bt.spmi_wl_saved && venice_bt.spmi_wl_wr != 0) {
		if (ml_get_interrupts_enabled()) {
			hakios_spmi_lock();
		}
		if (venice_bt.spmi_wl_full) {
			(void)hakios_spmi_write_arb(&venice_bt.arb, venice_bt.spmi_wl_wr, 0x44u, venice_bt.orig_spmi_wl_out);
			(void)hakios_spmi_write_arb(&venice_bt.arb, venice_bt.spmi_wl_wr, 0x40u, venice_bt.orig_spmi_wl_mode);
		}
		(void)hakios_spmi_write_arb(&venice_bt.arb, venice_bt.spmi_wl_wr, 0x46u, venice_bt.orig_spmi_wl_ctl);
		if (ml_get_interrupts_enabled()) {
			hakios_spmi_unlock();
		}
		venice_bt.spmi_wl_full = false;
		venice_bt.spmi_wl_saved = false;
	}
	if (venice_bt.pins_saved) {
		for (unsigned i = 0u; i < 4u; i++) {
			if (venice_bt.spi_pin_va[i] != 0) {
				wr(venice_bt.spi_pin_va[i] + 4u, venice_bt.orig_spi_io[i]);
				wr(venice_bt.spi_pin_va[i], venice_bt.orig_spi_cfg[i]);
			}
		}
		venice_bt.pins_saved = false;
	}
	if (venice_bt.sw_pin_saved && venice_bt.sw_pin_va != 0) {
		wr(venice_bt.sw_pin_va + 4u, venice_bt.orig_sw_io);
		wr(venice_bt.sw_pin_va, venice_bt.orig_sw_cfg);
		venice_bt.sw_pin_saved = false;
	}
	if (venice_bt.t1_saved) {
		for (unsigned i = 0u; i < VENICE_BT_T1_PIN_COUNT; i++) {
			if (venice_bt.t1_pin_va[i] != 0) {
				/* Restore exact original CFG then IN_OUT on quiesce. */
				wr(venice_bt.t1_pin_va[i], venice_bt.orig_t1_cfg[i]);
				wr(venice_bt.t1_pin_va[i] + 4u, venice_bt.orig_t1_io[i]);
			}
		}
		venice_bt.t1_saved = false;
		hakios_say("VENICE-BT-T1-QUIESCE: restored=1 pins=%u\n", VENICE_BT_T1_PIN_COUNT);
	}
	struct vbt_release_clock *clock =
	    (votes == VBT_VOTES_HELD || votes == VBT_VOTES_RETURNED) ? &vbt_release_times : NULL;
	if (clock) bzero(clock, sizeof(*clock));
	bool release_ok = true;
	if (venice_bt.pwr_rf_added) {
		uint32_t addr = venice_bt.pwr_rf_addr + 4u, zero = 0u;
		if (!vbt_timed_release(clock, 0u, &addr, &zero, 1u)) release_ok = false;
		venice_bt.pwr_rf_added = false;
	}
	while (venice_bt.pwr_rails_added > 0u) {
		unsigned i = --venice_bt.pwr_rails_added;
		uint32_t base = venice_bt.pwr_rails[i];
		uint32_t addr[] = { base + 4u, base, base + 8u }, zero[] = { 0, 0, 0 };
		/* S3C always remains the existing BT-only enable release.
		 * On aborted handoff restore exactly the voltage/mode zeros WLAN
		 * deferred for its three LDOs (1..3) and three SMPS (4..6). */
		unsigned n = (votes == VBT_VOTES_HELD && i > 0u) ? (i <= 3u ? 3u : 2u) : 1u;
		static const uint8_t slots[] = { 7u, 6u, 5u, 1u, 4u, 3u, 2u };
		if (!vbt_timed_release(clock, i < sizeof(slots) ? slots[i] : 8u, addr, zero, n)) release_ok = false;
	}
	if (votes == VBT_VOTES_HELD || votes == VBT_VOTES_RETURNED)
		hakios_say("VENICE-BTSPI-SHARED: close=1 fallback=%u ok=%u\n",
		    votes == VBT_VOTES_HELD, release_ok);
	if (venice_bt.gcc_voted && venice_bt.gcc_va != 0) {
		wr(venice_bt.gcc_va + VENICE_BT_GCC_QUP3_VOTE, venice_bt.orig_gcc_vote);
		venice_bt.gcc_voted = false;
	}
	hakios_say("VENICE-BTSPI-QUIESCE: bb=%u ctx=%u host=%u tx=%u rx=%u restored=%u pwr=%u stalls=%u\n",
	    venice_bt.use_bitbang ? 1u : 0u,
	    venice_bt.ctx_valid ? 1u : 0u, venice_bt.started_host ? 1u : 0u,
	    venice_bt.tx_packets, venice_bt.rx_packets, release_ok ? 1u : 0u, had_pwr ? 1u : 0u, venice_bt.host_hbuf_stalls);
	venice_bt.ctx_valid = false;
	venice_bt.active = false;
	vbt_rpmh_leaving = false;
	if (clock) vbt_log_release_times(clock);
}

static bool
vbt_wifi_requested(uint32_t *wifi_out, uint32_t *step_out)
{
	uint32_t wifi_arg = 0u, wifi_step = 0u;

	(void)PE_parse_boot_argn("wifi", &wifi_arg, sizeof(wifi_arg));
	(void)PE_parse_boot_argn("wifi_step", &wifi_step, sizeof(wifi_step));
	if (wifi_out != NULL) {
		*wifi_out = wifi_arg;
	}
	if (step_out != NULL) {
		*step_out = wifi_step;
	}
	return wifi_arg != 0u || wifi_step != 0u;
}

static void
vbt_t1_ant_apply(uint32_t tlmm_pa)
{
	uint32_t t1_arg = 0u, wifi_arg = 0u, wifi_step = 0u;
	uint32_t rb_io[VENICE_BT_T1_PIN_COUNT];
	char bits[VENICE_BT_T1_PIN_COUNT + 1u];

	(void)PE_parse_boot_argn("bt_t1_ant", &t1_arg, sizeof(t1_arg));
	if (t1_arg == 0u) {
		return;
	}
	venice_bt.t1_ant_req = true;
	if (vbt_wifi_requested(&wifi_arg, &wifi_step)) {
		hakios_say("VENICE-BT-T1: en=0 skip=wifi_active wifi=%u wifi_step=%u\n", wifi_arg, wifi_step);
		return;
	}
	/* Map all 6 pins first so a partial mapping failure never writes any pin. */
	for (unsigned i = 0u; i < VENICE_BT_T1_PIN_COUNT; i++) {
		venice_bt.t1_pin_va[i] = ml_io_map(tlmm_pa + vbt_t1_pins[i] * 0x1000u, 0x1000u);
		if (venice_bt.t1_pin_va[i] == 0) {
			hakios_say("VENICE-BT-T1: en=0 skip=map_fail pin=%u\n", vbt_t1_pins[i]);
			return;
		}
	}
	for (unsigned i = 0u; i < VENICE_BT_T1_PIN_COUNT; i++) {
		vm_offset_t pva = venice_bt.t1_pin_va[i];
		venice_bt.orig_t1_cfg[i] = rd(pva);
		venice_bt.orig_t1_io[i] = rd(pva + 4u);
	}
	venice_bt.t1_saved = true;
	for (unsigned i = 0u; i < VENICE_BT_T1_PIN_COUNT; i++) {
		uint32_t cfg = VBT_TLMM_PULL_NONE | VBT_TLMM_CFG_FUNC(0u) | VBT_TLMM_CFG_DRIVE_MA(2u) | VBT_TLMM_CFG_OE;
		uint32_t io = vbt_t1_bt_levels[i] ? 2u : 0u;
		vbt_tlmm_set_apps_pin(venice_bt.t1_pin_va[i], cfg, io);
	}
	for (unsigned i = 0u; i < VENICE_BT_T1_PIN_COUNT; i++) {
		rb_io[i] = rd(venice_bt.t1_pin_va[i] + 4u);
		bits[i] = (rb_io[i] & 2u) ? '1' : '0';
	}
	bits[VENICE_BT_T1_PIN_COUNT] = '\0';
	hakios_say("VENICE-BT-T1: en=1 bits=%s orig=%03x,%03x,%03x,%03x,%03x,%03x io=%u,%u,%u,%u,%u,%u\n",
	    bits,
	    venice_bt.orig_t1_cfg[0], venice_bt.orig_t1_cfg[1], venice_bt.orig_t1_cfg[2],
	    venice_bt.orig_t1_cfg[3], venice_bt.orig_t1_cfg[4], venice_bt.orig_t1_cfg[5],
	    rb_io[0], rb_io[1], rb_io[2], rb_io[3], rb_io[4], rb_io[5]);
}

static bool
bt_is_sm8950(const struct hakios_board *b)
{
	return b != NULL && b->soc != NULL && strcmp(b->soc, "sm8950") == 0;
}

static bool
bt_cbcr_on(uint32_t v)
{
	return v != 0xffffffffu && (v & VENICE_BT_GCC_CLK_OFF) == 0u;
}

static void
venice_bt_read_pin(uint32_t tlmm_pa, uint32_t pin, uint32_t *cfg_out, uint32_t *in_out)
{
	vm_offset_t va = ml_io_map(tlmm_pa + pin * 0x1000u, 0x1000u);

	*cfg_out = va != 0 ? rd(va) : 0u;
	*in_out = va != 0 ? (rd(va + 4u) & 1u) : 0u;
}

static bool
venice_bt_spmi_read_gpio(const struct hakios_spmi *arb, bool mapped, uint16_t ppid, uint8_t *st_out, uint8_t *en_out)
{
	int ch;
	vm_offset_t obs;
	const char *err;
	uint8_t st = 0, en = 0;

	*st_out = 0;
	*en_out = 0;
	if (!mapped) {
		return false;
	}
	ch = hakios_spmi_find(arb, ppid, NULL);
	if (ch < 0) {
		return false;
	}
	obs = hakios_spmi_observer(arb, (uint32_t)ch);
	hakios_spmi_lock();
	err = hakios_spmi_read_arb(arb, obs, 0x08u, &st, 1u);
	if (err == NULL) {
		err = hakios_spmi_read_arb(arb, obs, 0x46u, &en, 1u);
	}
	hakios_spmi_unlock();
	if (err != NULL) {
		return false;
	}
	*st_out = st;
	*en_out = en;
	return true;
}

static const char *
vbt_spmi_read_bten_regs(const struct hakios_spmi *arb, vm_offset_t obs_va,
    uint8_t *st, uint8_t *mode, uint8_t *out, uint8_t *ctl)
{
	uint8_t v_st = 0u, v_mode = 0u, v_out = 0u, v_ctl = 0u;
	const char *err;

	if (arb == NULL || obs_va == 0) {
		if (st != NULL) {
			*st = 0u;
		}
		if (mode != NULL) {
			*mode = 0u;
		}
		if (out != NULL) {
			*out = 0u;
		}
		if (ctl != NULL) {
			*ctl = 0u;
		}
		return "no_arb";
	}
	err = hakios_spmi_read_arb(arb, obs_va, 0x08u, &v_st, 1u);
	if (err == NULL) {
		err = hakios_spmi_read_arb(arb, obs_va, 0x40u, &v_mode, 1u);
	}
	if (err == NULL) {
		err = hakios_spmi_read_arb(arb, obs_va, 0x44u, &v_out, 1u);
	}
	if (err == NULL) {
		err = hakios_spmi_read_arb(arb, obs_va, 0x46u, &v_ctl, 1u);
	}
	if (st != NULL) {
		*st = v_st;
	}
	if (mode != NULL) {
		*mode = v_mode;
	}
	if (out != NULL) {
		*out = v_out;
	}
	if (ctl != NULL) {
		*ctl = v_ctl;
	}
	return err;
}

static bool
vbt_bt3_power_on(const struct hakios_board *b, const struct cmd_db_header *cdb, uint32_t cdb_sz, bool cdb_ok,
    uint32_t tlmm_pa, const struct hakios_spmi *arb, bool arb_ok, bool en_ok, bool en_wr_ok)
{
	/* SM8950 bt_fig supplies (android.fdt) in btpower power-up order + C1A_E0 (bt_rf_clk1) */
	static const struct {
		const char *name;
		uint16_t mv;
		bool is_ldo;
	} bt_rails[7] = {
		{ "S3C_E0",  865u, false },
		{ "L2D_E0", 1800u, true  },
		{ "L4G_E0", 1200u, true  },
		{ "L6K_E1", 1800u, true  },
		{ "S1J_E1",  892u, false },
		{ "S4C_E0", 1876u, false },
		{ "S7G_E0", 1328u, false },
	};
	uint32_t rsc_pa = b->rpmh.rsc != 0 ? b->rpmh.rsc : 0x18920000u;
	uint32_t tcs_off = b->rpmh.tcs_offset != 0 ? b->rpmh.tcs_offset : 0x0d00u;
	unsigned voted = 0u, found = 0u;
	bool rpmh_err = false;
	uint32_t rf_addr = 0u;
	bool rf_on = false;
	bool rst_done = false;
	uint32_t sw_before = 0u, sw_after = 0u, irq_after = 0u, sw_cfg_now = 0u;
	uint8_t bten_st = 0u, bten_mode = 0u, bten_out = 0u, bten_ctl = 0u;
	vm_offset_t sw_va, irq_va;
	int err = 0;

	venice_bt.tcs_offset = tcs_off;
	venice_bt.rsc_va = ml_io_map(rsc_pa, 0x10000u);
	if (!cdb_ok || venice_bt.rsc_va == 0) {
		err = -ENODEV;
		hakios_say("VENICE-BT-PWR: rsc=0x%x(tcs=0x%x) voted=0/7 rf=0(0x0) rst=0 sw=(0->0) irq=0 err=%d(no_rsc_cdb)\n",
		    rsc_pa, tcs_off, err);
		return false;
	}

	for (unsigned i = 0u; i < 7u; i++) {
		uint32_t addr = hakios_cmd_db_address(cdb, cdb_sz, bt_rails[i].name);

		if (addr == 0u || ((addr >> 16) & 0xfu) != 4u) {
			continue;
		}
		found++;
		uint32_t addrs[3] = { addr, addr + 4u, addr + 8u };
		uint32_t vals[3] = { bt_rails[i].mv, 1u, 7u };

		venice_bt.pwr_rails[venice_bt.pwr_rails_added++] = addr;
		if (!vbt_rpmh_write(addrs, vals, bt_rails[i].is_ldo ? 3u : 2u)) {
			rpmh_err = true;
			err = -EIO;
			break;
		}
		voted++;
	}

	if (!rpmh_err) {
		rf_addr = hakios_cmd_db_address(cdb, cdb_sz, "C1A_E0");
		if (rf_addr != 0u && ((rf_addr >> 16) & 0xfu) == 4u) {
			uint32_t a = rf_addr + 4u, v = 1u;
			venice_bt.pwr_rf_addr = rf_addr;
			venice_bt.pwr_rf_added = true;
			if (!vbt_rpmh_write(&a, &v, 1u)) {
				rpmh_err = true;
				err = -EIO;
			} else {
				rf_on = true;
			}
		}
	}
	if (rpmh_err) {
		hakios_say("VENICE-BT-PWR: rsc=0x%x(tcs=0x%x) voted=%u/%u rf=%u(0x%x) rst=0 sw=(0->0) irq=0 err=%d\n",
		    rsc_pa, tcs_off, voted, found, rf_on ? 1u : 0u, rf_addr, err);
		return false;
	}
	vbt_delay_us(5000u);

	sw_va = ml_io_map(tlmm_pa + VENICE_BT_PIN_SW_CTRL * 0x1000u, 0x1000u);
	irq_va = ml_io_map(tlmm_pa + VENICE_BT_PIN_IRQ * 0x1000u, 0x1000u);
	venice_bt.sw_pin_va = sw_va;
	venice_bt.irq_pin_va = irq_va;
	if (sw_va != 0) {
		venice_bt.orig_sw_cfg = rd(sw_va);
		venice_bt.orig_sw_io = rd(sw_va + 4u);
		sw_before = venice_bt.orig_sw_io & 1u;
		vbt_tlmm_set_apps_pin(sw_va, VBT_TLMM_PULL_NONE | VBT_TLMM_CFG_DRIVE_MA(2u), 0u);
		venice_bt.sw_pin_saved = true;
	}

	bool wl_found = false, wl_on = false;

	if (arb_ok && en_ok && en_wr_ok && b->spmi.channels != 0) {
		int ch = hakios_spmi_find(arb, VENICE_BT_PPID_EN, NULL);
		int wl_ch = hakios_spmi_find(arb, VENICE_BT_PPID_WL_EN, NULL);

		if (ch >= 0) {
			vm_offset_t obs_va = hakios_spmi_observer(arb, (uint32_t)ch);
			vm_offset_t wr_va = hakios_spmi_map_write(arb, (uint32_t)ch);
			uint8_t orig_mode = 0u, orig_out = 0u, orig_en = 0u;
			const char *serr = NULL;

			if (wr_va != 0) {
				hakios_spmi_lock();
				serr = hakios_spmi_read_arb(arb, obs_va, 0x40u, &orig_mode, 1u);
				if (serr == NULL) {
					serr = hakios_spmi_read_arb(arb, obs_va, 0x44u, &orig_out, 1u);
				}
				if (serr == NULL) {
					serr = hakios_spmi_read_arb(arb, obs_va, 0x46u, &orig_en, 1u);
				}
				if (serr == NULL) {
					venice_bt.spmi_en_wr = wr_va;
					venice_bt.orig_spmi_en_mode = orig_mode;
					venice_bt.orig_spmi_en_out = orig_out;
					venice_bt.orig_spmi_en_ctl = orig_en;
					/* M261DB btpower sequence: bt-reset-gpio LOW first */
					serr = hakios_spmi_write_arb(arb, wr_va, 0x44u, 0x00u);
					if (serr == NULL) {
						serr = hakios_spmi_write_arb(arb, wr_va, 0x40u, 0x01u);
					}
					if (serr == NULL) {
						serr = hakios_spmi_write_arb(arb, wr_va, 0x46u, 0x80u);
					}
				}
				hakios_spmi_unlock();

				/* M261DB dmesg: drive wl-reset-gpio (0x28e) HIGH 56 ms before bt-reset-gpio (0x28d) HIGH */
				if (serr == NULL && wl_ch >= 0) {
					vm_offset_t wl_obs = hakios_spmi_observer(arb, (uint32_t)wl_ch);
					vm_offset_t wl_wr = hakios_spmi_map_write(arb, (uint32_t)wl_ch);
					uint8_t wl_mode = 0u, wl_out = 0u, wl_en = 0u;
					const char *werr = NULL;

					wl_found = true;
					if (wl_wr != 0) {
						hakios_spmi_lock();
						werr = hakios_spmi_read_arb(arb, wl_obs, 0x40u, &wl_mode, 1u);
						if (werr == NULL) {
							werr = hakios_spmi_read_arb(arb, wl_obs, 0x44u, &wl_out, 1u);
						}
						if (werr == NULL) {
							werr = hakios_spmi_read_arb(arb, wl_obs, 0x46u, &wl_en, 1u);
						}
						if (werr == NULL) {
							venice_bt.spmi_wl_wr = wl_wr;
							venice_bt.orig_spmi_wl_mode = wl_mode;
							venice_bt.orig_spmi_wl_out = wl_out;
							venice_bt.orig_spmi_wl_ctl = wl_en;
							werr = hakios_spmi_write_arb(arb, wl_wr, 0x44u, 0x80u);
							if (werr == NULL) {
								werr = hakios_spmi_write_arb(arb, wl_wr, 0x40u, 0x01u);
							}
							if (werr == NULL) {
								werr = hakios_spmi_write_arb(arb, wl_wr, 0x46u, 0x80u);
							}
						}
						hakios_spmi_unlock();
						if (werr == NULL) {
							venice_bt.spmi_wl_saved = true;
							venice_bt.spmi_wl_full = true;
							wl_on = true;
						}
					}
				}

				if (serr == NULL) {
					venice_bt.spmi_en_saved = true;
					venice_bt.spmi_en_full = true;
					vbt_delay_us(100000u); /* btpower.ko bt_configure_gpios: 100 ms */
					hakios_spmi_lock();
					serr = hakios_spmi_write_arb(arb, wr_va, 0x44u, 0x80u);
					if (serr == NULL) {
						(void)vbt_spmi_read_bten_regs(arb, obs_va,
						    &bten_st, &bten_mode, &bten_out, &bten_ctl);
					}
					hakios_spmi_unlock();
					if (serr == NULL) {
						rst_done = true;
					} else {
						err = -EIO;
					}
				} else {
					err = -EIO;
				}
			}
		}
	} else {
		err = -EACCES;
	}

	/* Bounded wait up to 100 ms for sw-ctrl / WCN8841 boot */
	for (unsigned i = 0u; i < 20u; i++) {
		sw_after = sw_va != 0 ? (rd(sw_va + 4u) & 1u) : 0u;
		irq_after = irq_va != 0 ? (rd(irq_va + 4u) & 1u) : 0u;
		if (sw_after != 0u || irq_after != 0u) {
			break;
		}
		vbt_delay_us(5000u);
	}
	vbt_delay_us(50000u);
	sw_after = sw_va != 0 ? (rd(sw_va + 4u) & 1u) : 0u;
	irq_after = irq_va != 0 ? (rd(irq_va + 4u) & 1u) : 0u;
	if (venice_bt.sw_pin_saved && sw_va != 0 && (venice_bt.orig_sw_cfg & 0x3cu) != 0u) {
		wr(sw_va, venice_bt.orig_sw_cfg);
		(void)rd(sw_va);
	}
	sw_cfg_now = sw_va != 0 ? rd(sw_va) : 0u;

	vbt_power_receipt = voted == 7u && found == 7u && rf_on && err == 0 &&
	    rst_done && wl_on && rsc_pa == 0x18920000u && tcs_off == 0xd00u;
	hakios_say("VENICE-BT-PWR: rsc=0x%x(tcs=0x%x) voted=%u/%u rf=%u(0x%x) rst=%u sw=(%u->%u) irq=%u err=%d "
	    "wl=(%u:%u) wlo=(0x%02x,0x%02x) sw_cfg=0x%x bten=(0x%02x,0x%02x,0x%02x,0x%02x)\n",
	    rsc_pa, tcs_off, voted, found, rf_on ? 1u : 0u, rf_addr,
	    rst_done ? 1u : 0u, sw_before, sw_after, irq_after, err,
	    wl_found ? 1u : 0u, wl_on ? 1u : 0u,
	    venice_bt.orig_spmi_wl_out, venice_bt.orig_spmi_wl_ctl,
	    sw_cfg_now, bten_st, bten_mode, bten_out, bten_ctl);
	return true;
}

static uint32_t __attribute__((noinline))
vbt_smmu_rd32(vm_offset_t base, uint32_t off)
{
#if defined(HAKIOS_MMIO_TEST)
	return rd(base + off);
#else
	uint32_t value;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (base + (vm_offset_t)off) : "memory");
	return value;
#endif
}

static void __attribute__((noinline))
vbt_smmu_wr32(vm_offset_t base, uint32_t off, uint32_t value)
{
#if defined(HAKIOS_MMIO_TEST)
	wr(base + off, value);
#else
	__asm__ volatile ("dsb sy" ::: "memory");
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (base + (vm_offset_t)off) : "memory");
	__asm__ volatile ("dsb sy" ::: "memory");
#endif
}

/* Strictly read-only audit of apps_smmu GR0 (d6/c3 match), GR1(cb3), and CB3 ONLY.
 * Never writes any SMMU register and never touches any other context bank. */
static void
vbt_smmu_audit_cb3_ro(void)
{
	vm_offset_t smmu_va = ml_io_map(VENICE_BT_APPS_SMMU_BASE, VENICE_BT_APPS_SMMU_SIZE);
	uint32_t scr0, idr0, idr1, nsmr, ncbs, psz, npgs;
	int idx_d6 = -1, idx_c3 = -1;
	uint32_t s2cr_d6 = 0u, s2cr_c3 = 0u;
	uint32_t gr1_off, cb_off;

	if (smmu_va == 0) {
		hakios_say("VENICE-BTSPI-SMMU-CB3: map_failed\n");
		return;
	}
	scr0 = vbt_smmu_rd32(smmu_va, SMMU_SCR0);
	idr0 = vbt_smmu_rd32(smmu_va, SMMU_IDR0);
	idr1 = vbt_smmu_rd32(smmu_va, SMMU_IDR1);
	nsmr = idr0 & 0xffu;
	ncbs = idr1 & 0xffu;
	psz = (idr1 & (1u << 31)) != 0u ? 65536u : 4096u;
	npgs = 1u << (((idr1 >> 28) & 7u) + 1u);
	if (psz != 4096u || nsmr > 160u || ncbs <= 3u || ncbs > 128u ||
	    ((uint64_t)(npgs + ncbs) * (uint64_t)psz) > VENICE_BT_APPS_SMMU_SIZE) {
		hakios_say("VENICE-BTSPI-SMMU-CB3: bad_geom scr0=0x%x idr0=0x%x idr1=0x%x\n",
		    scr0, idr0, idr1);
		return;
	}
	for (uint32_t i = 0u; i < nsmr && SMMU_SMR(i) < 0xc00u; i++) {
		uint32_t smr = vbt_smmu_rd32(smmu_va, SMMU_SMR(i));
		uint32_t mask, id, s2cr;

		if ((smr & (1u << 31)) == 0u) {
			continue;
		}
		mask = (smr >> 16) & 0x7fffu;
		id = smr & 0x7fffu;
		s2cr = vbt_smmu_rd32(smmu_va, SMMU_S2CR(i));
		if ((VENICE_BT_SMMU_SID_GPI_DMA3 & ~mask) == (id & ~mask) && idx_d6 < 0) {
			idx_d6 = (int)i;
			s2cr_d6 = s2cr;
		}
		if ((VENICE_BT_SMMU_SID_QUP3_WRAP & ~mask) == (id & ~mask) && idx_c3 < 0) {
			idx_c3 = (int)i;
			s2cr_c3 = s2cr;
		}
	}
	gr1_off = psz;
	cb_off = (npgs + 3u) * psz;
	hakios_say("VENICE-BTSPI-SMMU-CB3: scr0=0x%x idr1=0x%x npgs=%u ncbs=%u d6=(%d,0x%x) c3=(%d,0x%x) "
	    "cbar3=0x%x cba2r3=0x%x sctlr=0x%x actlr=0x%x tcr2=0x%x tcr=0x%x mair0=0x%x "
	    "ttbr0=0x%08x%08x fsr=0x%x far=0x%08x%08x fsynr0=0x%x\n",
	    scr0, idr1, npgs, ncbs, idx_d6, s2cr_d6, idx_c3, s2cr_c3,
	    vbt_smmu_rd32(smmu_va, gr1_off + SMMU_CBAR(3u)),
	    vbt_smmu_rd32(smmu_va, gr1_off + SMMU_CBA2R(3u)),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_SCTLR),
	    vbt_smmu_rd32(smmu_va, cb_off + VENICE_BT_SMMU_CB_ACTLR),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_TCR2),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_TCR),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_MAIR0),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_TTBR0 + 4u),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_TTBR0),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_FSR),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_FAR + 4u),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_FAR),
	    vbt_smmu_rd32(smmu_va, cb_off + SMMU_CB_FSYNR0));
}

static void
venice_bt_probe(const struct hakios_board *b, int mode)
{
	uint32_t gcc_pa = b->clocks.gcc != 0 ? b->clocks.gcc : VENICE_BT_GCC_BASE;
	uint32_t tlmm_pa = b->pins.tlmm != 0 ? b->pins.tlmm : VENICE_BT_TLMM_BASE;
	uint32_t cdb_pa = b->rpmh.cmd_db != 0 ? b->rpmh.cmd_db : 0x81c60000u;
	uint32_t cdb_sz = b->rpmh.cmd_db_size != 0 ? b->rpmh.cmd_db_size : 0x00020000u;
	vm_offset_t gcc_va = ml_io_map(gcc_pa, VENICE_BT_GCC_MAP_SIZE);
	uint32_t vote = 0, m_ahb = 0xffffffffu, s_ahb = 0xffffffffu, se5 = 0xffffffffu;
	uint32_t w1_s_ahb = 0xffffffffu, w1_s7 = 0xffffffffu;
	bool m_on, s_on, se5_on, dbg_u7_on, se_clocked;
	uint32_t qup_ver = 0, fw_rev = 0, geni_st = 0, geni_ios = 0, hp0 = 0, hp1 = 0;
	vm_offset_t wrap_va = 0, se_va = 0;
	uint32_t c_irq = 0, i_irq = 0, c_sw = 0, i_sw = 0;
	uint32_t c_spi[4] = { 0 }, i_spi[4] = { 0 };
	struct hakios_spmi arb = { 0 };
	bool arb_ok, en_ok, fmd_ok, en_wr_ok = false;
	uint8_t en_st = 0, en_ctl = 0, fmd_st = 0, fmd_ctl = 0;
	const struct cmd_db_header *cdb;
	bool cdb_ok;
	unsigned cdb_hits = 0;
	static const char *const reg_names[7] = {
		"S3C_E0", "S4C_E0", "S7G_E0", "S1J_E1", "L2D_E0", "L4G_E0", "L6K_E1"
	};

	venice_bt.gcc_va = gcc_va;
	{
		uint32_t bb_dly = 0u, tx_fast = 0u, cb3_audit = 0u;
		if (PE_parse_boot_argn("bt_bb_delay_us", &bb_dly, sizeof(bb_dly))) {
			venice_bt.bb_delay_us = bb_dly > 50u ? 50u : bb_dly;
		}
		if (PE_parse_boot_argn("bt_spi_tx_fast", &tx_fast, sizeof(tx_fast))) {
			venice_bt.bb_tx_fast = (tx_fast != 0u);
		}
		if (PE_parse_boot_argn("bt_smmu_cb3_audit", &cb3_audit, sizeof(cb3_audit))) {
			venice_bt.smmu_cb3_audit = (cb3_audit != 0u);
		}
	}

	if (gcc_va != 0) {
		vote = rd(gcc_va + VENICE_BT_GCC_QUP3_VOTE);
		m_ahb = rd(gcc_va + VENICE_BT_GCC_QUP3_MAHB_CBCR);
		s_ahb = rd(gcc_va + VENICE_BT_GCC_QUP3_SAHB_CBCR);
		se5 = rd(gcc_va + VENICE_BT_GCC_QUP3_SE5_CBCR);
		w1_s_ahb = rd(gcc_va + VENICE_BT_GCC_QUP1_SAHB_CBCR);
		w1_s7 = rd(gcc_va + VENICE_BT_GCC_QUP1_SE7_CBCR);
	}
	m_on = bt_cbcr_on(m_ahb);
	s_on = bt_cbcr_on(s_ahb);
	se5_on = bt_cbcr_on(se5);
	if ((mode == 2 || mode == 3) && gcc_va != 0 && (!m_on || !s_on || !se5_on)) {
		venice_bt.orig_gcc_vote = vote;
		venice_bt.active = true;
		wr(gcc_va + VENICE_BT_GCC_QUP3_VOTE, vote | VENICE_BT_GCC_VOTE_MASK);
		venice_bt.gcc_voted = true;
		for (unsigned i = 0u; i < 50u; i++) {
			m_ahb = rd(gcc_va + VENICE_BT_GCC_QUP3_MAHB_CBCR);
			s_ahb = rd(gcc_va + VENICE_BT_GCC_QUP3_SAHB_CBCR);
			se5 = rd(gcc_va + VENICE_BT_GCC_QUP3_SE5_CBCR);
			m_on = bt_cbcr_on(m_ahb);
			s_on = bt_cbcr_on(s_ahb);
			se5_on = bt_cbcr_on(se5);
			if (m_on && s_on && se5_on) {
				break;
			}
			spin_us(100u);
		}
		vote = rd(gcc_va + VENICE_BT_GCC_QUP3_VOTE);
	}
	dbg_u7_on = bt_cbcr_on(w1_s_ahb) && bt_cbcr_on(w1_s7);
	se_clocked = m_on && s_on && se5_on;

	/* Hypervisor safety: ONLY map/read HLOS-owned spi18 (status="ok") if QUP3 m_ahb, s_ahb & se5 clocks are all ON. */
	if (se_clocked) {
		wrap_va = ml_io_map(VENICE_BT_QUP3_WRAP_BASE, VENICE_BT_QUP3_WRAP_SIZE);
		se_va = ml_io_map(VENICE_BT_SPI18_BASE, VENICE_BT_SPI18_SIZE);
		venice_bt.wrap_va = wrap_va;
		venice_bt.se_va = se_va;

		if (wrap_va != 0) {
			qup_ver = rd(wrap_va + 0x04u);
		}
		if (se_va != 0) {
			geni_st = rd(se_va + 0x40u);
			fw_rev = rd(se_va + 0x68u);
			geni_ios = rd(se_va + 0x908u);
			hp0 = rd(se_va + VBT_SE_HW_PARAM_0);
			hp1 = rd(se_va + VBT_SE_HW_PARAM_1);
			venice_bt.tx_depth = vbt_fifo_depth(hp0, qup_ver);
			venice_bt.rx_depth = vbt_fifo_depth(hp1, qup_ver);
			hakios_say("VENICE-BTSPI-SE-AUDIT: if_dis=0x%x s_fw=0x%x m_clk=0x%x dma_en=0x%x "
			    "gsi_ev=0x%x se_irq=0x%x dma_cfg=0x%x hp0=0x%x hp1=0x%x\n",
			    rd(se_va + VBT_GENI_IF_DISABLE_RO),
			    rd(se_va + VBT_GENI_S_FW_REVISION_RO),
			    rd(se_va + VBT_GENI_SER_M_CLK_CFG),
			    rd(se_va + VBT_GENI_DMA_MODE_EN),
			    rd(se_va + VBT_SE_GSI_EVENT_EN),
			    rd(se_va + VBT_SE_IRQ_EN),
			    rd(se_va + VBT_SE_DMA_GENERAL_CFG),
			    hp0, hp1);
		}
	}
	if (venice_bt.smmu_cb3_audit) {
		vbt_smmu_audit_cb3_ro();
	}

	venice_bt_read_pin(tlmm_pa, VENICE_BT_PIN_IRQ, &c_irq, &i_irq);
	venice_bt_read_pin(tlmm_pa, VENICE_BT_PIN_SW_CTRL, &c_sw, &i_sw);
	venice_bt_read_pin(tlmm_pa, VENICE_BT_PIN_SPI_MISO, &c_spi[0], &i_spi[0]);
	venice_bt_read_pin(tlmm_pa, VENICE_BT_PIN_SPI_MOSI, &c_spi[1], &i_spi[1]);
	venice_bt_read_pin(tlmm_pa, VENICE_BT_PIN_SPI_CLK, &c_spi[2], &i_spi[2]);
	venice_bt_read_pin(tlmm_pa, VENICE_BT_PIN_SPI_CS, &c_spi[3], &i_spi[3]);

	arb_ok = hakios_spmi_map(&arb);
	en_ok = venice_bt_spmi_read_gpio(&arb, arb_ok, VENICE_BT_PPID_EN, &en_st, &en_ctl);
	fmd_ok = venice_bt_spmi_read_gpio(&arb, arb_ok, VENICE_BT_PPID_FMD, &fmd_st, &fmd_ctl);
	if (arb_ok) {
		venice_bt.arb = arb;
		(void)hakios_spmi_find(&arb, VENICE_BT_PPID_EN, &en_wr_ok);
		venice_bt.spmi_en_wr_ok = en_wr_ok;
	}

	cdb = (const struct cmd_db_header *)ml_io_map_wcomb(cdb_pa, cdb_sz);
	cdb_ok = hakios_cmd_db_valid(cdb);
	if (cdb_ok) {
		for (unsigned i = 0; i < 7; i++) {
			if (hakios_cmd_db_address(cdb, cdb_sz, reg_names[i]) != 0) {
				cdb_hits++;
			}
		}
	}

	hakios_say("VENICE-BT: mode=%d topo=wcn8841-btspi(spi18@0x1994000,uart18=disabled) gcc=(v=0x%x,m=%u,s=%u,se5=%u,u7=%u) "
	    "se=(clk=%u,ver=0x%x,fw=0x%x,st=0x%x,ios=0x%x) pins=(irq=%u/0x%x,sw=%u/0x%x,spi=%u,%u,%u,%u) "
	    "spmi=(en=%u:0x%x/0x%x,fmd=%u:0x%x/0x%x) cdb=(%u,%u/7)\n",
	    mode, vote, m_on ? 1u : 0u, s_on ? 1u : 0u, se5_on ? 1u : 0u, dbg_u7_on ? 1u : 0u,
	    se_clocked ? 1u : 0u, qup_ver, fw_rev, geni_st, geni_ios,
	    i_irq, c_irq, i_sw, c_sw, i_spi[0], i_spi[1], i_spi[2], i_spi[3],
	    en_ok ? 1u : 0u, en_st, en_ctl, fmd_ok ? 1u : 0u, fmd_st, fmd_ctl,
	    cdb_ok ? 1u : 0u, cdb_hits);

	if ((mode != 2 && mode != 3) || venice_bt.quiescing) {
		return;
	}
	venice_bt.active = true;
	if (mode == 3) {
		if (!vbt_bt3_power_on(b, cdb, cdb_sz, cdb_ok, tlmm_pa, &arb, arb_ok, en_ok, en_wr_ok)) {
			return;
		}
	}
	if (venice_bt.quiescing) {
		return;
	}
	vbt_t1_ant_apply(tlmm_pa);
	if (venice_bt.quiescing) {
		return;
	}
	if (venice_bt.irq_pin_va == 0) {
		venice_bt.irq_pin_va = ml_io_map(tlmm_pa + VENICE_BT_PIN_IRQ * 0x1000u, 0x1000u);
	}
	if (!se_clocked || se_va == 0) {
		hakios_say("VENICE-BTSPI-CTX: ok=0 err=clocks_off m=%u s=%u se5=%u\n",
		    m_on ? 1u : 0u, s_on ? 1u : 0u, se5_on ? 1u : 0u);
		return;
	}

	/* Snapshot TLMM SPI18 pins (gpio24..27) BEFORE configure/bit-bang; restore exact originals on quiesce. */
	for (unsigned i = 0u; i < 4u; i++) {
		uint32_t pin = VENICE_BT_PIN_SPI_MISO + i;
		vm_offset_t pva = ml_io_map(tlmm_pa + pin * 0x1000u, 0x1000u);

		venice_bt.spi_pin_va[i] = pva;
		venice_bt.orig_spi_cfg[i] = pva != 0 ? rd(pva) : 0u;
		venice_bt.orig_spi_io[i] = pva != 0 ? rd(pva + 4u) : 0u;
	}

	/* On bt=2, only enable PMH0104 bt-reset-gpio (0x28d) if APPS (ee=0) owns write permission. */
	if (mode == 2 && en_ok && en_wr_ok && b->spmi.channels != 0 && (en_ctl & 0x80u) == 0u) {
		int ch = hakios_spmi_find(&arb, VENICE_BT_PPID_EN, NULL);

		if (ch >= 0) {
			vm_offset_t wr_va = hakios_spmi_map_write(&arb, (uint32_t)ch);

			if (wr_va != 0) {
				const char *serr;

				venice_bt.spmi_en_wr = wr_va;
				venice_bt.orig_spmi_en_ctl = en_ctl;
				hakios_spmi_lock();
				serr = hakios_spmi_write_arb(&arb, wr_va, 0x46u, 0x80u);
				hakios_spmi_unlock();
				if (serr == NULL) {
					venice_bt.spmi_en_saved = true;
					vbt_delay_us(10000u);
				} else {
					hakios_say("bt-uart: sm8950: PMH0104 bt-reset write failed (%s)\n", serr);
				}
			}
		}
	}

	if (!vbt_geni_spi_configure(2000000u)) {
		return;
	}
	if (!vbt_btspi_init_context()) {
		if (venice_bt.gpi_dma_active && !venice_bt.quiescing) {
			hakios_say("VENICE-BTSPI-GPI: ctx_fail fallback_to_bb\n");
			vbt_gpi_stream_teardown(true);
			if (!vbt_bb_prepare_pins("gpi_ctx_fail")) {
				return;
			}
			venice_bt.use_bitbang = true;
			if (!vbt_btspi_init_context()) {
				return;
			}
		} else {
			return;
		}
	}

	{
		static const uint8_t hci_reset[] = { 0x01, 0x03, 0x0c, 0x00 };
		static const uint8_t hci_read_bdaddr[] = { 0x01, 0x09, 0x10, 0x00 };
		uint8_t bd_evt[32];
		unsigned bd_len = 0;
		uint8_t rst_st = 0xffu, bd_st = 0xffu;
		uint8_t bd[6] = { 0 };
		bool rst_ok = false, bd_ok = false, downloaded = false;
		uint32_t r8_after = 0u, irq_now;
		uint32_t force_host = 0u;
		uint32_t bt_fw = 0u;

		bt_fw = venice_desktop_u32("bt_fw", 1u);
		if (mode >= 3) {
			vbt_btspi_peri_preinit();
		}
		if (bt_fw != 0u && venice_bt.peri_dumps_seen <= 8u) {
			bool board_abort = false;
			rst_ok = vbt_btspi_download_firmware_and_verify(bd, &bd_ok, &board_abort);
			if (board_abort) {
				hakios_say("VENICE-BTSPI-CBC: armed=0 host=0\n");
				return;
			}
			downloaded = rst_ok;
			if (rst_ok) {
				rst_st = 0u;
				if (bd_ok) {
					bd_st = 0u;
				}
			}
		}
		if (!rst_ok) {
			rst_ok = vbt_hci_cmd_and_wait(hci_reset, sizeof(hci_reset), 0x0c03u, NULL, 0u, NULL, &rst_st);
			if (!rst_ok && venice_bt.non_bt_cnt > 0u) {
				rst_ok = vbt_hci_cmd_and_wait(hci_reset, sizeof(hci_reset), 0x0c03u, NULL, 0u, NULL, &rst_st);
			}
			if (rst_ok) {
				bd_ok = vbt_hci_cmd_and_wait(hci_read_bdaddr, sizeof(hci_read_bdaddr), 0x1009u,
				    bd_evt, sizeof(bd_evt), &bd_len, &bd_st);
				if (bd_ok && bd_len >= 13u) {
					memcpy(bd, &bd_evt[7], 6u);
				}
			}
		}
		if (!vbt_lock()) {
			return;
		}
		(void)vbt_btspi_reg_xfer(BTSPI_OP_REG_READ, 0x08u, 0u, &r8_after);
		vbt_unlock();
		irq_now = venice_bt.irq_pin_va != 0 ? (rd(venice_bt.irq_pin_va + 4u) & 1u) : 0u;
		hakios_say("VENICE-BTSPI-HCI: reset=(ok=%u,st=0x%02x) bdaddr=(ok=%u,st=0x%02x,%02x:%02x:%02x:%02x:%02x:%02x) "
		    "tx=%u rx=%u clen=0x%x/0x%x irq=%u r8=0x%08x bad=(%u,%u,0x%x)\n",
		    rst_ok ? 1u : 0u, rst_st, bd_ok ? 1u : 0u, bd_st,
		    bd[5], bd[4], bd[3], bd[2], bd[1], bd[0],
		    venice_bt.tx_packets, venice_bt.rx_packets,
		    venice_bt.last_clen, venice_bt.last_cstat, irq_now, r8_after,
		    venice_bt.bad_clen_cnt, venice_bt.bad_h4_cnt, venice_bt.last_bad_h4);
		if (venice_bt.non_bt_cnt > 0u) {
			hakios_say("VENICE-BTSPI-NONBT: cnt=%u first_len=%u post_clen=0x%x irq_seen=%u "
			    "hdr=%02x%02x%02x%02x%02x%02x%02x%02x len2=%u hdr2=%02x%02x%02x%02x%02x%02x%02x%02x\n",
			    venice_bt.non_bt_cnt, venice_bt.non_bt_first_len,
			    venice_bt.non_bt_post_clen, venice_bt.irq_seen_cnt,
			    venice_bt.non_bt_hdr[0], venice_bt.non_bt_hdr[1],
			    venice_bt.non_bt_hdr[2], venice_bt.non_bt_hdr[3],
			    venice_bt.non_bt_hdr[4], venice_bt.non_bt_hdr[5],
			    venice_bt.non_bt_hdr[6], venice_bt.non_bt_hdr[7],
			    venice_bt.non_bt_len2,
			    venice_bt.non_bt_hdr2[0], venice_bt.non_bt_hdr2[1],
			    venice_bt.non_bt_hdr2[2], venice_bt.non_bt_hdr2[3],
			    venice_bt.non_bt_hdr2[4], venice_bt.non_bt_hdr2[5],
			    venice_bt.non_bt_hdr2[6], venice_bt.non_bt_hdr2[7]);
		}
		if (mode >= 3 && !rst_ok) {
			if (venice_bt.peri_dumps_seen > 8u) {
				hakios_say("VENICE-BTSPI-EDL: skipped_dumps=%u\n",
				    venice_bt.peri_dumps_seen);
			} else {
				vbt_btspi_probe_edl_and_peri();
			}
		}

		if (vbt_check_requested(mode)) {
			/* Do not start carry(), even on firmware failure. Publish last,
			 * once this worker will do no more mailbox I/O. */
			bool ready = downloaded && bd_ok && venice_bt.ctx_valid &&
			    !__atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE);
			hakios_say("VENICE-BTSPI-CBC: armed=%u host=0\n", ready);
			if (ready) __atomic_store_n(&vbt_check_stage, VBT_BEFORE_OFF, __ATOMIC_RELEASE);
			return;
		}
		(void)PE_parse_boot_argn("bt_spi_force", &force_host, sizeof(force_host));
		if (!venice_bt.quiescing && (rst_ok || force_host != 0u)) {
			int herr = board_bt_start(&venice_btspi_controller);

			if (herr == 0) {
				venice_bt.started_host = true;
				hakios_say("bt-uart: sm8950: WCN8841 BTSPI handed to bt_host (row 847)\n");
			} else {
				hakios_say("bt-uart: sm8950: board_bt_start failed (%d)\n", herr);
			}
		}
	}
}

void
hakios_bt_uart_quiesce(void)
{
	if (venice_bt.active) {
		venice_bt_quiesce();
		return;
	}
	returning = true;
	bt_cleanup();
	returning = false;
}

static bool
vbt_is_bt_chk_diag(void)
{
	return vbt_check_arg("bt_chk", 1u) || vbt_check_arg("bt_chk", 2u);
}

/* Wi-Fi Pass-1 -> Pass-2 handoff for desktop wifi=6 + bt=3:
 *   stage == 1: Pass-1 full rail collapse complete; wake BT async worker and
 *               wait up to 3000 ms for BT probe to finish before Pass-2.
 *   stage != 1: Wi-Fi aborted/skipped/quiesced; wake BT immediately. */
void
venice_bt_wifi_cbc_handoff(uint32_t stage)
{
	__atomic_store_n(&vbt_wifi_cbc_p1_done, 1u, __ATOMIC_RELEASE);
	if (stage != 1u) {
		return;
	}
	bool is_chk = vbt_is_bt_chk_diag();
	int mode = __atomic_load_n(&venice_bt.async_mode, __ATOMIC_ACQUIRE);
	uint32_t waited = 0u;
	while (waited < VBT_WIFI_HANDOFF_MAX_MS &&
	    vbt_wifi_handoff_should_wait(stage, mode, is_chk,
	        __atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE),
	        __atomic_load_n(&vbt_wifi_bt_ready, __ATOMIC_ACQUIRE) != 0u)) {
		vbt_delay_us(VBT_WIFI_HANDOFF_STEP_MS * 1000u);
		waited += VBT_WIFI_HANDOFF_STEP_MS;
	}
	if (mode == 3 && !is_chk) {
		hakios_say("VENICE-BT-WIFI-HANDOFF: stage=1 waited_ms=%u ready=%u\n",
		    waited, __atomic_load_n(&vbt_wifi_bt_ready, __ATOMIC_ACQUIRE));
	}
}

static void
venice_bt_async_thread(void *arg __unused, wait_result_t wr __unused)
{
	const struct hakios_board *b = venice_bt.async_board;
	int mode = venice_bt.async_mode;
	int wifi_val = venice_desktop_i32("wifi", 0);
	bool is_chk = vbt_is_bt_chk_diag();

	if (vbt_wifi_should_wait_p1(wifi_val, is_chk,
	    __atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE))) {
		uint32_t waited = 0u;
		hakios_say("VENICE-BT-WIFI-WAIT: start max_ms=%u\n", VBT_WIFI_WAIT_MAX_MS);
		while (waited < VBT_WIFI_WAIT_MAX_MS &&
		    __atomic_load_n(&vbt_wifi_cbc_p1_done, __ATOMIC_ACQUIRE) == 0u &&
		    !__atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE)) {
			vbt_delay_us(VBT_WIFI_WAIT_STEP_MS * 1000u);
			waited += VBT_WIFI_WAIT_STEP_MS;
		}
		hakios_say("VENICE-BT-WIFI-WAIT: done waited_ms=%u p1_done=%u q=%u\n",
		    waited,
		    __atomic_load_n(&vbt_wifi_cbc_p1_done, __ATOMIC_ACQUIRE),
		    __atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE) ? 1u : 0u);
	}
	if (b != NULL && !__atomic_load_n(&venice_bt.quiescing, __ATOMIC_ACQUIRE)) {
		venice_bt_probe(b, mode);
	}
	__atomic_store_n(&vbt_wifi_bt_ready, 1u, __ATOMIC_RELEASE);
	hakios_say("VENICE-BT-WIFI-HANDOFF: bt_ready=1 active=%u\n",
	    venice_bt.started_host ? 1u : 0u);
	__atomic_store_n(&venice_bt.async_done, true, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_bt.async_running, false, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

void
hakios_bt_uart_init(void)
{
	int mode = 0;
	thread_t thread;

	/* boot-arg bt=-1: read and log only; bt=1: power, UART and HCI identification; bt=2: then the controller
	 * Darwin's (bluetoothd's); bt=0/absent: off. */
	mode = venice_desktop_i32("bt", 3);
	if (mode != -1 && mode != 1 && mode != 2 && mode != 3) {
		return;
	}
	if (!hakios_board_has(HAKIOS_HAS_BLUETOOTH_WCN_UART)) {
		const struct hakios_board *b = hakios_board();

		if (bt_is_sm8950(b)) {
			uint32_t bt_fw = 0u, bt_fw_async = 1u;
			/* Reset before publishing the worker. Doing this in probe cleared
			 * async_running and could lose a concurrent request to quiesce. */
			if (venice_bt.active || venice_bt.started_host) {
				return;
			}
			bzero(&venice_bt, sizeof(venice_bt));
			bt_fw = venice_desktop_u32("bt_fw", 1u);
			(void)PE_parse_boot_argn("bt_fw_async", &bt_fw_async, sizeof(bt_fw_async));
			if (mode >= 2 && bt_fw != 0u && bt_fw_async != 0u) {
				venice_bt.async_board = b;
				venice_bt.async_mode = mode;
				venice_bt.active = true;
				__atomic_store_n(&venice_bt.async_done, false, __ATOMIC_RELEASE);
				__atomic_store_n(&venice_bt.async_running, true, __ATOMIC_RELEASE);
				if (kernel_thread_start(venice_bt_async_thread, NULL, &thread) == KERN_SUCCESS) {
					thread_deallocate(thread);
					hakios_say("VENICE-BTSPI-ASYNC: started(mode=%d)\n", mode);
					return;
				}
				__atomic_store_n(&venice_bt.async_running, false, __ATOMIC_RELEASE);
			}
			__atomic_store_n(&venice_bt.async_mode, mode, __ATOMIC_RELEASE);
			venice_bt_probe(b, mode);
			__atomic_store_n(&vbt_wifi_bt_ready, 1u, __ATOMIC_RELEASE);
			return;
		}
		hakios_say("bt-uart: board.dts lists no \"bluetooth-wcn-uart\" feature\n");
		return;
	}
	const struct hakios_board *b = hakios_board();

	if (!W->serial_engine || !W->wrapper || !W->supply_count || W->supply_count > 8 || !W->rf_clock ||
	    !b->clocks.gcc || !b->pins.tlmm || !b->rpmh.rsc || !b->rpmh.cmd_db || !b->spmi.channels) {
		hakios_say("bt-uart: incomplete bluetooth { }, clocks { }, pins { }, rpmh { } or spmi { }\n");
		return;
	}
	if (kernel_thread_start(bt_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

#ifdef HAKIOS_MMIO_TEST
void
hakios_bt_uart_test_reset(void)
{
	se = 0;
	gcc = 0;
	tlmm = 0;
	wrapper = 0;
	db = 0;
	rsc_base = 0;
	enable_read = 0;
	enable_write = 0;
	returning = false;
	vbt_check_stage = VBT_CHECK_OFF;
	vbt_vote_state = VBT_VOTES_OFF;
	vbt_power_receipt = false;
	__atomic_store_n(&vbt_wifi_cbc_p1_done, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vbt_wifi_bt_ready, 0u, __ATOMIC_RELEASE);
	enable_changed = false;
	uart_changed = false;
	pins_changed = false;
	rcg_changed = false;
	rails_added = 0;
	rf_added = false;
	engine_looked_at = false;
	gcc_votes.count = 0;
	bzero(&venice_bt, sizeof(venice_bt));
	vbt_rpmh_leaving = false;
}

const char *
hakios_bt_uart_test_read_bten(const struct hakios_spmi *arb, vm_offset_t obs_va,
    uint8_t *st, uint8_t *mode, uint8_t *out, uint8_t *ctl)
{
	return vbt_spmi_read_bten_regs(arb, obs_va, st, mode, out, ctl);
}

bool
hakios_bt_uart_test_power_on(const struct hakios_board *b, const struct cmd_db_header *cdb, uint32_t cdb_sz, bool cdb_ok,
    uint32_t tlmm_pa, const struct hakios_spmi *arb, bool arb_ok, bool en_ok, bool en_wr_ok)
{
	venice_bt.active = true;
	if (arb != NULL) {
		venice_bt.arb = *arb;
	}
	return vbt_bt3_power_on(b, cdb, cdb_sz, cdb_ok, tlmm_pa, arb, arb_ok, en_ok, en_wr_ok);
}

bool
hakios_bt_uart_test_sw_pin_saved(void)
{
	return venice_bt.sw_pin_saved;
}

bool
hakios_bt_uart_test_t1_saved(void)
{
	return venice_bt.t1_saved;
}

uint32_t
hakios_bt_uart_test_b27_stock(const uint8_t **out_ptr, uint32_t *out_sz)
{
	if (out_ptr != NULL) *out_ptr = vbt_cgobtnv20_b27_stock;
	if (out_sz != NULL) *out_sz = VBT_CGOBTNV20_B27_BYTES;
	return VBT_CGOBTNV20_B27_TAGS;
}

const uint8_t *
hakios_bt_uart_test_nvm_repack(const uint8_t *src, uint32_t src_sz, uint32_t mode,
    uint8_t *dst, uint32_t dst_cap, uint32_t *out_sz)
{
	return vbt_btspi_nvm_repack(src, src_sz, mode, dst, dst_cap, out_sz);
}

bool
hakios_bt_uart_test_download_peri_blob(const char *label, const uint8_t *data, uint32_t size,
    uint8_t ss_id, bool ignore_final_st, uint64_t deadline)
{
	return vbt_btspi_download_peri_blob(label, data, size, ss_id, ignore_final_st,
	    deadline != 0ull ? deadline : now_us() + 5000000ull);
}

bool
hakios_bt_uart_test_wifi_should_wait(int wifi_val, bool is_bt_chk, bool quiescing)
{
	return vbt_wifi_should_wait_p1(wifi_val, is_bt_chk, quiescing);
}

bool
hakios_bt_uart_test_wifi_handoff_should_wait(uint32_t stage, int mode, bool is_bt_chk,
    bool quiescing, bool bt_ready)
{
	return vbt_wifi_handoff_should_wait(stage, mode, is_bt_chk, quiescing, bt_ready);
}

void
hakios_bt_uart_test_set_wifi_state(int mode, uint32_t p1_done, uint32_t bt_ready, bool quiescing)
{
	__atomic_store_n(&venice_bt.async_mode, mode, __ATOMIC_RELEASE);
	__atomic_store_n(&vbt_wifi_cbc_p1_done, p1_done, __ATOMIC_RELEASE);
	__atomic_store_n(&vbt_wifi_bt_ready, bt_ready, __ATOMIC_RELEASE);
	__atomic_store_n(&venice_bt.quiescing, quiescing, __ATOMIC_RELEASE);
}

uint32_t
hakios_bt_uart_test_get_p1_done(void)
{
	return __atomic_load_n(&vbt_wifi_cbc_p1_done, __ATOMIC_ACQUIRE);
}

uint32_t
hakios_bt_uart_test_get_bt_ready(void)
{
	return __atomic_load_n(&vbt_wifi_bt_ready, __ATOMIC_ACQUIRE);
}
#endif
