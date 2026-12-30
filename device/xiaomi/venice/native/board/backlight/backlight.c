/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The panel's light, for any device: one driver; what differs between devices is the board's data
 * (board/board.h, from arch/arm64/boot/dts/NAME/board.dts), and the arithmetic is board/backlight_core.h
 * (tested on the host: workbench/backlight_test.c, and the driver itself: workbench/backlight_driver_test.c).
 *
 * What Darwin sees: the sysctls hw.backlight.* (any user may write the first four; the injected library
 * components/brightness/inject_brightness.c is who does, for the slider of Control Center and Settings and
 * for the switch of automatic brightness):
 *
 *   level      0 to 1000: the slider (Darwin's DisplayBrightness times 1000). Written while the brightness
 *              is automatic, it moves the automatic curve by the difference, as on an iPhone
 *   auto       0 or 1: automatic brightness (Darwin's DisplayBrightnessAuto)
 *   power      the display: 1 on, 0 off (the panel dark), 2 dimmed (at most level 150); written by
 *              components/brightness/inject_backlight.c from Darwin's display modes (the side button, the idle timer)
 *   lux        the ambient light in thousandths of a lux. Written: a reading of the "virtual" sensor
 *              (QEMU, tests, or user space with a sensor of its own); read: the light in use
 *   cap        the most it may show while the phone is hot (bsd/dev/board/thermal.c), 1000 otherwise
 *   shown      what is on the panel now, 0 to 1000 (it moves towards the level, see bl_step())
 *   raw        the last number the panel was given (backend dcs)
 *   offset     the user's move of the automatic curve
 *   backend    "dcs", "soft" or "none"; als: where the light readings come from
 *
 * A driver of a real light sensor reports with hakios_als_report(millilux, name).
 *
 * The backends:
 *
 *   dcs    MIPI DCS set_display_brightness (0x51) to a DSI panel, through a Qualcomm DSI controller
 *          (2.2 or later: SM7325, SM7350, SM8x50 ...) in its command FIFO -- the controller's "test
 *          pattern" store, which Linux's display driver uses where it may not use memory. The
 *          controller is the one the firmware set the panel going with; nothing of its setup is
 *          changed, only a command added. Every read and write is behind the same checks of clocks as
 *          the display scan (bsd/dev/board/adreno.c): the display block's power switch and the bus
 *          clock of its registers. A command that could not be sent is tried again a moment later;
 *          three in a row the controller does not report sent within 20 ms stop this backend for the
 *          run (but for one last try at the run's end, to leave the panel lit for the loader).
 *   soft   no panel to tell: the display driver (MiniIOMobileFramebuffer.cpp) darkens every pixel on
 *          its way to the panel, from a copy in memory, so a new level is shown at once even when no
 *          new frame comes. Works anywhere (QEMU); costs a copy of each frame.
 *   none   nothing (the default where nothing is known and backlight=0).
 *
 * Boot-args (each overrides the profile of the board, so another device can be tried without a new
 * kernel):
 *
 *   backlight=0        off (default): nothing touched, no sysctls answer anything but "none"
 *   backlight=1        the profile's backend, read only: the DSI controller's version and state logged
 *   backlight=2        the profile's backend in use
 *   bl_backend=dcs|soft|none
 *   bl_dsi=ADDRESS     the DSI controller's registers (physical)
 *   bl_min= bl_max=    the panel's numbers for the lowest and the highest brightness
 *   bl_bytes=1|2       how many bytes the panel's 0x51 takes; bl_le=1: least significant first
 *   bl_level=N         the level at boot (default 600)
 *   bl_auto=1          automatic brightness from the start
 *   bl_floor=N         backend soft: what is kept of a pixel at level 0, of 256 (default 24)
 *
 * Adding a device: backlight { } in its arch/arm64/boot/dts/NAME/board.dts -- the panel's
 * qcom,mdss-dsi-bl-min-level / -max-level, qcom,mdss-dsi-bl-inverted-dbv (MSB first), the panel's mode --
 * and in its SoC's file the DSI controller (mdss_dsi0 "dsi_ctrl") and the display clock controller's
 * offsets (Linux dispcc-*.c). `tools/boards.py new --dts` reads most of it from the device tree. Until
 * then the boot-args above do the same, and a board not described at all gets backend soft.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include "venice_desktop_defaults.h"
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "kernel.h"
#include "backlight_core.h"
#include "board.h"
#include "log.h"
#include "venice_hfi_disp.h"

#define say hakios_say
#define BL_HFI_MAX              4095u

extern void venice_screen_sm_notify_backlight(uint32_t raw_level);

/*
 * Decoupled display-power transition notification (backlight_v5 -> power_sleep_v6):
 *   - Strong definition lives in power_sleep_v6 (IOPMrootDomain.cpo).
 *   - Weak fallback keeps standalone builds (e.g. against power_sleep_v5) at
 *     unresolved=0 and returns -ENODEV safely.
 */
int hakios_pm_notify_display_power(uint32_t power_state, uint32_t raw_level);

__attribute__((weak, noinline))
int
hakios_pm_notify_display_power(uint32_t power_state __unused, uint32_t raw_level __unused)
{
	return -ENODEV;
}

bool hakios_backlight_soft(void);
uint32_t hakios_backlight_dim(void);
void hakios_backlight_set_redraw(void (*redraw)(void));
void hakios_backlight_set_cap(uint32_t level);
void hakios_als_report(uint32_t millilux, const char *source);
extern bool hakios_venice_als_read(uint32_t *mlux);
bool hakios_venice_als_receive(uint32_t millilux);
void hakios_backlight_init(void);
void hakios_backlight_quiesce(void);

/* ---- what differs between devices ----------------------------------------------------------------- */

enum bl_backend { BL_NONE, BL_DCS, BL_SOFT, BL_HFI };
static const char *const bl_backend_names[] = { "none", "dcs", "soft", "hfi" };

/*
 * What is used: the board's values (board/board.h: arch/arm64/boot/dts/NAME/board.dts backlight { }, and its SoC's
 * clocks { } and display { }) with the boot-args over them.
 */
struct bl_profile {
	const char *board;              /* /chosen darwin-board */
	enum bl_backend backend;
	bool venice_hfi;                /* production Venice HFI profile only */
	/* backend dcs */
	uint32_t dsi;                   /* the DSI controller's registers (dt: mdss_dsi0 "dsi_ctrl") */
	uint32_t raw_min, raw_max;      /* the panel's numbers: qcom,mdss-dsi-bl-min-level, -max-level (without HBM) */
	uint32_t raw_restore;           /* what the panel is left at for the loader (qcom,mdss-brightness-init-level) */
	uint8_t bytes;                  /* 0x51 takes 1 or 2 bytes */
	bool little_endian;             /* (2 bytes) least significant first: no qcom,mdss-dsi-bl-inverted-dbv */
	bool video_mode;                /* a video-mode panel: commands go between frames */
	/* the clocks the DSI controller's registers need (the same chain as the display scan) */
	uint32_t gcc, gcc_disp_ahb_cbcr;
	uint32_t dispcc, dispcc_core_gdscr, dispcc_ahb_cbcr;
};

/* the profile in use: the board's, with the boot-args over it */
static struct bl_profile profile;
static uint32_t mode;                   /* backlight=: 0 off, 1 look only, 2 in use */
static bool bl_screen_sm_enabled;       /* opt-in venice_screen_sm=1 */
static bool chosen;
static volatile bool bl_leaving;
static volatile bool bl_thread_running;
static volatile uint32_t bl_pm_last_power = 0xffu; /* 0xff = awaiting first acked state */
/* (the display driver asks, from its own thread, while the drivers are started: the second to ask waits for the first's answer) */
static LCK_GRP_DECLARE(bl_lock_group, "backlight");
static LCK_MTX_DECLARE(bl_choose_lock, &bl_lock_group);

static inline bool
bl_is_sm8950(const struct hakios_board *board)
{
	return board != NULL && board->soc != NULL && strcmp(board->soc, "sm8950") == 0;
}

static void
bl_choose(void)
{
	const struct hakios_board *board = hakios_board();
	char backend[8];
	uint32_t value;

	lck_mtx_lock(&bl_choose_lock);
	if (chosen) {
		lck_mtx_unlock(&bl_choose_lock);
		return;
	}
	bzero(&profile, sizeof(profile));
	if (board == NULL) {
		profile.backend = BL_SOFT;      /* a board the table has not got: only what is safe anywhere */
		profile.board = "unknown";
	} else {
		profile.board = board->name;
		profile.backend = board->backlight.type == HAKIOS_BACKLIGHT_DCS ? BL_DCS :
		    board->backlight.type == HAKIOS_BACKLIGHT_SOFT ? BL_SOFT : BL_NONE;
		profile.dsi = board->backlight.dsi;
		profile.raw_min = board->backlight.raw_min;
		profile.raw_max = board->backlight.raw_max;
		profile.raw_restore = board->backlight.raw_restore;
		profile.bytes = board->backlight.bytes;
		profile.little_endian = board->backlight.lsb_first != 0;
		profile.video_mode = board->backlight.video_mode != 0;
		profile.gcc = board->clocks.gcc;
		profile.gcc_disp_ahb_cbcr = board->clocks.gcc_disp_ahb_cbcr;
		profile.dispcc = board->clocks.dispcc;
		profile.dispcc_core_gdscr = board->clocks.dispcc_mdss_gdscr;
		profile.dispcc_ahb_cbcr = board->clocks.dispcc_mdss_ahb_cbcr;
		/*
		 * SM8950 ("venice"): display clocks and DSI transport live behind DCP HFI, which exposes
		 * VENICE_HFI_PROP_DISPLAY_BRIGHTNESS (0x00020034) via venice_hfi_disp_set_brightness().
		 * Force BL_HFI unconditionally on SM8950 (even when board->backlight.type == HAKIOS_BACKLIGHT_DCS),
		 * because 0x09ac0000 DSI MMIO is DCP/Hypervisor-protected on SM8950.
		 */
		if (bl_is_sm8950(board)) {
			profile.backend = BL_HFI;
			if (profile.dsi == 0) {
				profile.dsi = 0x09ac0000u;
			}
			if (profile.raw_min == 0 && profile.raw_max == 0) {
				profile.raw_min = VENICE_DISP_BL_MIN;
				profile.raw_max = BL_HFI_MAX;
				profile.raw_restore = 0x522u;
				profile.bytes = 2u;
				profile.little_endian = false;
				profile.video_mode = false;
			}
		}
	}
	mode = venice_desktop_u32("backlight", 1u);
	mode = mode > 2 ? 2 : mode;
	{
		uint32_t screen_sm = 0u;
		bl_screen_sm_enabled =
		    (PE_parse_boot_argn("venice_screen_sm", &screen_sm, sizeof(screen_sm)) && screen_sm != 0u);
	}
	if (PE_parse_boot_argn("bl_backend", backend, sizeof(backend))) {
		profile.backend = strcmp(backend, "hfi") == 0 ? BL_HFI :
		    strcmp(backend, "dcs") == 0 ? BL_DCS :
		    strcmp(backend, "soft") == 0 ? BL_SOFT : BL_NONE;
		if (profile.backend == BL_HFI && profile.raw_max == 0) {
			profile.raw_min = VENICE_DISP_BL_MIN;
			profile.raw_max = BL_HFI_MAX;
			profile.raw_restore = 0x522u;
		}
	}
	if (profile.backend == BL_HFI && profile.raw_max > BL_HFI_MAX) {
		profile.raw_max = BL_HFI_MAX;
	}
	if (PE_parse_boot_argn("bl_dsi", &value, sizeof(value))) {
		profile.dsi = value;
	}
	if (PE_parse_boot_argn("bl_min", &value, sizeof(value))) {
		profile.raw_min = value;
	}
	if (PE_parse_boot_argn("bl_max", &value, sizeof(value))) {
		profile.raw_max = value;
	}
	if (PE_parse_boot_argn("bl_bytes", &value, sizeof(value))) {
		profile.bytes = (uint8_t)value;
	}
	if (PE_parse_boot_argn("bl_le", &value, sizeof(value))) {
		profile.little_endian = value != 0;
	}
	if (mode == 0) {
		profile.backend = BL_NONE;
	}
	if (bl_is_sm8950(board) && profile.backend == BL_DCS) {
		uint32_t allow_dcs = 0;

		if (!PE_parse_boot_argn("bl_allow_dcs_mmio", &allow_dcs, sizeof(allow_dcs)) || allow_dcs == 0) {
			say("backlight: %s: DCS MMIO blocked on sm8950 without bl_allow_dcs_mmio=1; nothing done\n",
			    profile.board);
			profile.backend = BL_NONE;
		}
	}
	if (profile.backend == BL_HFI) {
		if (profile.raw_max > VENICE_DISP_BL_MAX) {
			profile.raw_max = VENICE_DISP_BL_MAX;
		}
		if (profile.raw_max < profile.raw_min) {
			profile.raw_max = profile.raw_min;
		}
	}
	/*
	 * A lowest number of 0 would make the slider's lowest a black panel (Darwin's lowest brightness is dim,
	 * not dark: dark is the display off); one byte holds no more than 255.
	 */
	if (profile.backend == BL_DCS && (profile.dsi == 0 || profile.dispcc == 0 || profile.gcc == 0 ||
	    profile.raw_min == 0 || profile.raw_max <= profile.raw_min || (profile.bytes != 1 && profile.bytes != 2) ||
	    (profile.bytes == 1 && profile.raw_max > 0xff))) {
		say("backlight: %s: no complete DCS profile (DSI %#x, %u to %u, %u bytes): nothing done\n", profile.board,
		    profile.dsi, profile.raw_min, profile.raw_max, profile.bytes);
		profile.backend = BL_NONE;
	}
	/* The driver exposes a 12-bit normal brightness path on this panel.
	 * A later boot profile override must not expand it to DCP's 14-bit range.
	 * A malformed lower limit fails closed instead of turning into full scale. */
	if (profile.backend == BL_HFI && bl_is_sm8950(board) && board->name != NULL &&
	    strcmp(board->name, "venice") == 0) {
		if (profile.raw_max > BL_HFI_MAX) {
			profile.raw_max = BL_HFI_MAX;
		}
		if (profile.raw_min < VENICE_DISP_BL_MIN || profile.raw_min >= profile.raw_max) {
			profile.backend = BL_NONE;
		} else {
			profile.venice_hfi = true;
		}
	}
	chosen = true;                  /* (last: whoever finds it set finds the profile filled) */
	lck_mtx_unlock(&bl_choose_lock);
}

/* ---- state ------------------------------------------------------------------------------------- */

static volatile uint32_t user_level = 600;      /* the slider */
static volatile uint32_t automatic;             /* automatic brightness */
static volatile uint32_t power = 1;             /* the display: 0 off, 1 on, 2 dimmed (hw.backlight.power) */
static volatile uint32_t thermal_cap = BL_LEVEL_MAX;    /* the most the panel may show while the phone is hot */
static volatile int32_t auto_offset;            /* the user's move of the curve */
static volatile uint32_t ambient_mlx = 300000;  /* the light around, thousandths of a lux (an office until told) */
static const char *ambient_source = "virtual";

/* Never infer a switch setting from the arrival of an ambient event.
 * For Venice, the sole live source is the validated existing SSC session.
 * No access to sensor data is needed by the manual worker path. */
static bool
bl_effective_auto(uint32_t *mlux)
{
	if (!__atomic_load_n(&automatic, __ATOMIC_ACQUIRE)) {
		return false;
	}
	if (profile.venice_hfi) {
		return !__atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE) && hakios_venice_als_read(mlux);
	}
	*mlux = __atomic_load_n(&ambient_mlx, __ATOMIC_ACQUIRE);
	return true;
}
static volatile uint32_t shown_level;           /* on the panel now, 0 to 1000 */
static volatile uint32_t shown_raw;
static volatile uint32_t soft_dim = 256;        /* backend soft: what the display driver keeps of a pixel */
static uint32_t soft_floor = 24;
static bool broken;                             /* backend dcs: something went wrong, nothing more is written */
static uint32_t unsent;                         /* backend dcs: commands not sent in time, one after another */
static bool error_said;                         /* backend dcs: the controller's error said, for the commands since */
static bool hfi_deferred;                       /* backend hfi: DCP not attached yet; cache until attached */
static bool hfi_deferred_logged;
static bool hfi_attached_seen;
static uint32_t hfi_cached_raw;
static uint32_t hfi_err_count;
static bool bl_trace;
static uint32_t sysctl_trace_count;
static uint32_t hfi_runtime_log_count;
static bool sysctl_write_seen;
static int poke;                                /* the thread's wait channel */
#define BL_TRACE_LOG_LIMIT 24u
static void (*soft_redraw)(void);

static volatile uint32_t pokes;                 /* how many times it was poked: what a turn of the thread read may be older */

static void
bl_poke(void)
{
	__atomic_add_fetch(&pokes, 1u, __ATOMIC_RELEASE);
	thread_wakeup(&poke);
}

/* ---- backend dcs: a Qualcomm DSI controller (dsi_ctrl_reg.h, dsi_ctrl_hw_cmn.c of Linux's SDE driver) --- */

#define DSI_HW_VERSION                  0x000
#define DSI_CTRL                        0x004
#define   DSI_CTRL_ENABLE               (1u << 0)
#define   DSI_CTRL_VIDEO_MODE           (1u << 1)
#define   DSI_CTRL_CMD_MODE             (1u << 2)
#define DSI_STATUS                      0x008
#define   DSI_STATUS_CMD_MDP_BUSY       (1u << 2)
#define DSI_COMMAND_MODE_DMA_CTRL       0x03c
#define   DMA_CTRL_EMBEDDED             (1u << 28)
#define   DMA_CTRL_LOW_POWER            (1u << 26)
#define   DMA_CTRL_BROADCAST            (3u << 30)
#define DSI_DMA_CMD_LENGTH              0x04c
#define DSI_CMD_MODE_DMA_SW_TRIGGER     0x090
#define DSI_INT_CTRL                    0x110
#define   INT_CMD_DMA_DONE              (1u << 0)
#define   INT_VIDEO_DONE                (1u << 16)
#define   INT_ERROR                     (1u << 24)
/* the status bits of INT_CTRL (written 1: cleared); the others enable interrupts and are kept as they are */
#define   INT_STATUS_BITS               (0x1u | 0x100u | 0x400u | 0x1000u | 0x4000u | 0x10000u | 0x100000u | \
	                                 0x1000000u | 0x10000000u | 0x40000000u)
#define DSI_TEST_PATTERN_GEN_CTRL       0x15c
#define   TPG_CMD_DMA_FIFO              ((1u << 1) | (1u << 2) | (3u << 16))   /* TPG on, its DMA FIFO, our pattern */
#define DSI_TEST_PATTERN_GEN_CMD_DMA_INIT_VAL 0x17c
#define DSI_TPG_DMA_FIFO_RESET          0x1ec
#define DSI_SIZE                        0x400

#define CBCR_ENABLE                     (1u << 0)
#define CBCR_OFF                        (1u << 31)
#define GDSC_POWER_ON                   (1u << 31)

static vm_offset_t dsi, gcc, dispcc;

/* (each write has reached the controller before the next line runs: a command follows its payload) */
#define HAKIOS_MMIO_SYNC
#include "mmio.h"
#include "time.h"

/*
 * May the DSI controller's registers be touched now? The display block powered, the bus clock of its
 * registers running. With MAY_ENABLE (level 2, and every command) a clock the firmware left off is
 * turned on, as the display scan does (the same two writes, and only those), and GCC's put back as it
 * was found when the display block turns out to be powered down after all. Without it (level 1, which
 * only looks) nothing is written: a clock that is off is an answer, and no register behind it is read.
 * Every command looks again: whoever else might take the clock away.
 */
static bool
dsi_reachable(bool may_enable)
{
	uint32_t clock, found;

	if (gcc == 0 || dispcc == 0 || dsi == 0) {
		return false;
	}
	found = rd(gcc + profile.gcc_disp_ahb_cbcr);
	if (!(found & CBCR_ENABLE)) {
		if (!may_enable) {
			return false;
		}
		wr(gcc + profile.gcc_disp_ahb_cbcr, found | CBCR_ENABLE);
		delay(10000);
		if (!(rd(gcc + profile.gcc_disp_ahb_cbcr) & CBCR_ENABLE)) {
			wr(gcc + profile.gcc_disp_ahb_cbcr, found);
			return false;
		}
	}
	/* (read through the clock just made sure of: the display clock controller's registers need it) */
	if (!(rd(dispcc + profile.dispcc_core_gdscr) & GDSC_POWER_ON)) {
		if (!(found & CBCR_ENABLE)) {
			wr(gcc + profile.gcc_disp_ahb_cbcr, found);
		}
		return false;
	}
	clock = rd(dispcc + profile.dispcc_ahb_cbcr);
	if (clock & CBCR_OFF) {
		if (!may_enable) {
			return false;
		}
		wr(dispcc + profile.dispcc_ahb_cbcr, clock | CBCR_ENABLE);
		delay(10000);
		if (rd(dispcc + profile.dispcc_ahb_cbcr) & CBCR_OFF) {
			/* (both back as found: this one while GCC's still lets its register be written) */
			wr(dispcc + profile.dispcc_ahb_cbcr, clock);
			if (!(found & CBCR_ENABLE)) {
				wr(gcc + profile.gcc_disp_ahb_cbcr, found);
			}
			return false;
		}
	}
	return true;
}

static bool
dcs_start(void)
{
	uint32_t hw_ver, control;

	gcc = ml_io_map(profile.gcc, 0x80000);
	dispcc = ml_io_map(profile.dispcc, 0x4000);
	dsi = ml_io_map(profile.dsi, DSI_SIZE);
	if (!dsi_reachable(mode >= 2)) {
		say("backlight: dcs: the display block is off or its registers have no clock%s: nothing done\n",
		    mode >= 2 ? "" : " (backlight=1 turns none on)");
		return false;
	}
	hw_ver = rd(dsi + DSI_HW_VERSION);
	control = rd(dsi + DSI_CTRL);
	say("backlight: dcs: DSI controller at %#x: version %u.%u (%#x), ctrl %#x (%s%s%s), status %#x, dma ctrl %#x, int %#x\n",
	    profile.dsi, hw_ver >> 28, hw_ver >> 16 & 0xfff, hw_ver, control, control & DSI_CTRL_ENABLE ? "on" : "OFF",
	    control & DSI_CTRL_VIDEO_MODE ? ", video" : "", control & DSI_CTRL_CMD_MODE ? ", command" : "", rd(dsi + DSI_STATUS),
	    rd(dsi + DSI_COMMAND_MODE_DMA_CTRL), rd(dsi + DSI_INT_CTRL));
	if (hw_ver >> 28 != 2 || (hw_ver >> 16 & 0xfff) < 2) {
		say("backlight: dcs: not a DSI controller of 2.2 or later (no command FIFO): nothing done\n");
		return false;
	}
	if (!(control & DSI_CTRL_ENABLE)) {
		say("backlight: dcs: the controller is off (the firmware did not leave the panel lit through it): nothing done\n");
		return false;
	}
	if (((control & DSI_CTRL_VIDEO_MODE) != 0) != profile.video_mode) {
		say("backlight: dcs: the controller runs a %s-mode panel, the profile says %s mode: going by the controller\n",
		    control & DSI_CTRL_VIDEO_MODE ? "video" : "command", profile.video_mode ? "video" : "command");
		profile.video_mode = (control & DSI_CTRL_VIDEO_MODE) != 0;
	}
	return true;
}

/* commands not sent in time, one after another, that stop the backend for the run */
#define DCS_UNSENT_MAX                  3

/* wait until `bit` of INT_CTRL is set, at most `us` microseconds */
static bool
int_wait(uint32_t bit, uint64_t us)
{
	uint64_t until = now_us() + us;

	while (!(rd(dsi + DSI_INT_CTRL) & bit)) {
		if (now_us() > until) {
			return false;
		}
		delay(20);
	}
	return true;
}

static void
int_clear(uint32_t bits)
{
	wr(dsi + DSI_INT_CTRL, (rd(dsi + DSI_INT_CTRL) & ~INT_STATUS_BITS) | bits);
}

/*
 * The DMA control and command mode as the firmware left them, taken once: a send cut off half way (the other cores stopped
 * at the run's end while this one was in dcs_send()) leaves them changed, and the next send -- the run's end's own -- is not
 * to take that for what was found and put it back so.
 */
static bool found_known, found_cmd_mode;
static uint32_t found_dma_control;

static bool
dcs_send(uint32_t raw)
{
	uint32_t words[4], length = 0, control, dma_control;
	unsigned n = bl_dcs_brightness_words(raw, profile.bytes, profile.little_endian, 0, words, &length);
	bool sent, error;
	uint64_t began = now_us();

	/* (`broken' is the caller's to look at: the run's end tries once more even so) */
	if (n == 0 || !dsi_reachable(true)) {
		return false;
	}
	control = rd(dsi + DSI_CTRL);
	if (!(control & DSI_CTRL_ENABLE)) {
		say("backlight: dcs: the controller has been switched off: no more commands this run\n");
		broken = true;
		return false;
	}
	if (profile.video_mode) {
		/* between two frames: the end of one, then the command in the blanking after it */
		int_clear(INT_VIDEO_DONE);
		(void)int_wait(INT_VIDEO_DONE, 40000);
	} else {
		/* not while a frame is on its way to a command-mode panel (about half of every frame) */
		uint64_t until = now_us() + 20000;

		while ((rd(dsi + DSI_STATUS) & DSI_STATUS_CMD_MDP_BUSY) && now_us() < until) {
			delay(50);
		}
	}
	if (!found_known) {
		found_dma_control = rd(dsi + DSI_COMMAND_MODE_DMA_CTRL);
		found_cmd_mode = (control & DSI_CTRL_CMD_MODE) != 0;
		found_known = true;
	}
	if (!found_cmd_mode) {
		wr(dsi + DSI_CTRL, control | DSI_CTRL_CMD_MODE);       /* (Linux's driver does the same for a video panel) */
	}
	/*
	 * The error bit too: it stays set until it is cleared, and one the firmware left (or a command of
	 * long ago) would otherwise be taken for this command's.
	 */
	int_clear(INT_CMD_DMA_DONE | INT_ERROR);
	/* (an empty FIFO to begin with: a send cut off half way may have left words of its own in it) */
	wr(dsi + DSI_TEST_PATTERN_GEN_CTRL, 0);
	wr(dsi + DSI_TPG_DMA_FIFO_RESET, 1);
	delay(1);
	wr(dsi + DSI_TPG_DMA_FIFO_RESET, 0);
	/* the command into the FIFO, then the length, embedded mode, high speed, this controller alone, and go */
	wr(dsi + DSI_TEST_PATTERN_GEN_CTRL, TPG_CMD_DMA_FIFO);
	for (unsigned i = 0; i < n; i++) {
		wr(dsi + DSI_TEST_PATTERN_GEN_CMD_DMA_INIT_VAL, words[i]);
	}
	dma_control = found_dma_control;
	wr(dsi + DSI_COMMAND_MODE_DMA_CTRL, (dma_control & ~(DMA_CTRL_BROADCAST | DMA_CTRL_LOW_POWER)) | DMA_CTRL_EMBEDDED);
	wr(dsi + DSI_DMA_CMD_LENGTH, length);
	wr(dsi + DSI_CMD_MODE_DMA_SW_TRIGGER, 1);
	sent = int_wait(INT_CMD_DMA_DONE, 20000);
	/* the FIFO emptied and the pattern generator off, as after every command of Linux's */
	wr(dsi + DSI_TEST_PATTERN_GEN_CTRL, 0);
	wr(dsi + DSI_TPG_DMA_FIFO_RESET, 1);
	delay(1);
	wr(dsi + DSI_TPG_DMA_FIFO_RESET, 0);
	wr(dsi + DSI_COMMAND_MODE_DMA_CTRL, dma_control);
	if (!found_cmd_mode) {
		wr(dsi + DSI_CTRL, rd(dsi + DSI_CTRL) & ~DSI_CTRL_CMD_MODE);
	}
	int_clear(INT_CMD_DMA_DONE);
	if (!sent) {
		/* (one may be lost to a moment's trouble; more in a row and the controller is not listening) */
		broken = broken || ++unsent >= DCS_UNSENT_MAX;
		say("backlight: dcs: brightness %u NOT SENT in 20 ms (int %#x, status %#x)%s\n", raw, rd(dsi + DSI_INT_CTRL),
		    rd(dsi + DSI_STATUS), broken ? ": no more commands this run" : "");
		return false;
	}
	unsent = 0;
	/* said once, not again for every command after it while the controller keeps saying it */
	error = (rd(dsi + DSI_INT_CTRL) & INT_ERROR) != 0;
	if (error && !error_said) {
		say("backlight: dcs: the controller reports an error after brightness %u (int %#x)\n", raw, rd(dsi + DSI_INT_CTRL));
	}
	error_said = error;
	(void)began;
	return true;
}

/* ---- backend hfi: SM8950 ("venice") OLED brightness via DCP HFI ----------------------------------- */

static bool
hfi_send(uint32_t raw)
{
	bool was_attached = hfi_attached_seen;
	int rc = venice_hfi_disp_set_brightness(raw);

	if ((was_attached || sysctl_write_seen) && rc != -ENODEV &&
	    (bl_trace || hfi_runtime_log_count < BL_TRACE_LOG_LIMIT)) {
		hfi_runtime_log_count++;
		say("backlight: hfi: raw %u -> rc=%d\n", raw, rc);
	}
	if (rc == 0) {
		bool was_deferred = hfi_deferred;
		hfi_deferred = false;
		hfi_cached_raw = raw;
		hfi_err_count = 0;
		if (!hfi_attached_seen || was_deferred) {
			hfi_attached_seen = true;
			say("backlight: hfi: brightness %u applied%s\n", raw, was_deferred ? " (deferred)" : "");
		}
		return true;
	}
	if (rc == -ENODEV) {
		hfi_cached_raw = raw;
		if (!hfi_deferred) {
			hfi_deferred = true;
			if (!hfi_deferred_logged) {
				hfi_deferred_logged = true;
				say("backlight: hfi: DCP not attached yet; caching brightness %u\n", raw);
			}
		}
		return false;
	}
	if (rc == -EBUSY) {
		hfi_cached_raw = raw;
		return false;
	}
	hfi_err_count++;
	if (hfi_err_count <= DCS_UNSENT_MAX) {
		say("backlight: hfi: brightness %u failed (rc=%d)%s\n", raw, rc,
		    hfi_err_count >= DCS_UNSENT_MAX ? ": no more commands this run" : "");
	}
	if (hfi_err_count >= DCS_UNSENT_MAX) {
		broken = true;
	}
	return false;
}

/* ---- the light, followed ------------------------------------------------------------------------- */

/* Only the existing, normal-brightness HFI path is affected. The loader
 * handoff, explicit off path, DCS and software backends stay independent. */
#define BL_DIMMED_MAX   150u

static inline uint32_t
bl_bounded_step(uint32_t q10, uint32_t on, uint32_t cap)
{
	uint32_t limit = cap > BL_LEVEL_MAX ? BL_LEVEL_MAX : cap;

	if (on == 2u && limit > BL_DIMMED_MAX) {
		limit = BL_DIMMED_MAX;
	}
	return q10 > (limit << 10) ? (limit << 10) : q10;
}

/* Apply the smoothed accumulator, including the first submission and retries.
 * Never replace the user's setting or the auto-curve offset with the cap.
 * Returning true while off avoids a positive retry. The worker owns apply_dark
 * and its ordinary wake path requests a new submission when power returns. */
static bool
apply_step(uint32_t *q10)
{
	uint32_t level;
	if (profile.venice_hfi) {
		uint32_t cap = __atomic_load_n(&thermal_cap, __ATOMIC_ACQUIRE);
		uint32_t on = __atomic_load_n(&power, __ATOMIC_ACQUIRE);

		if ((on != 1u && on != 2u) || __atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE)) {
			return true;
		}
		*q10 = bl_bounded_step(*q10, on, cap);
	}
	level = (*q10 + 512u) >> 10;
	shown_level = level;
	switch (profile.backend) {
	case BL_DCS: {
		uint32_t raw = bl_level_to_raw(level, profile.raw_min, profile.raw_max);

		if (raw == shown_raw) {
			break;
		}
		if (broken || !dcs_send(raw)) {
			return false;
		}
		shown_raw = raw;
		if (bl_screen_sm_enabled && raw > 0u && power == 1u) {
			venice_screen_sm_notify_backlight(raw);
		}
		break;
	}
	case BL_HFI: {
		uint32_t raw = bl_level_to_raw(level, profile.raw_min, profile.raw_max);

		if (raw == shown_raw && !hfi_deferred) {
			break;
		}
		if (broken || !hfi_send(raw)) {
			return false;
		}
		shown_raw = raw;
		if (bl_screen_sm_enabled && raw > 0u && power == 1u) {
			venice_screen_sm_notify_backlight(raw);
		}
		break;
	}
	case BL_SOFT: {
		uint32_t dim = bl_level_to_dim(level, soft_floor);

		if (dim != soft_dim) {
			soft_dim = dim;
			if (soft_redraw != NULL) {
				soft_redraw();
			}
		}
		break;
	}
	default:
		break;
	}
	return true;
}

/*
 * The display off: the panel dark (a DSI panel at brightness 0: black, and back at once; the software light:
 * every pixel black). Not the panel's display-off command, which would need its power-on sequence again.
 * False, as apply_step()'s, when the panel could not be told.
 */
static bool
apply_dark(void)
{
	shown_level = 0;
	switch (profile.backend) {
	case BL_DCS:
		if (shown_raw == 0) {
			break;
		}
		if (broken || !dcs_send(0)) {
			return false;
		}
		shown_raw = 0;
		break;
	case BL_HFI:
		if (shown_raw == 0 && !hfi_deferred) {
			break;
		}
		if (broken || !hfi_send(0)) {
			return false;
		}
		shown_raw = 0;
		break;
	case BL_SOFT:
		if (soft_dim != 0) {
			soft_dim = 0;
			if (soft_redraw != NULL) {
				soft_redraw();
			}
		}
		break;
	default:
		break;
	}
	return true;
}

#ifdef HAKIOS_MMIO_TEST
/* Preserve the v2 host fixture API. The compiled driver uses Q10 directly. */
static bool
apply(uint32_t level)
{
	uint32_t q10 = (level > BL_LEVEL_MAX ? BL_LEVEL_MAX : level) << 10;
	return apply_step(&q10);
}
#endif

#define TICK_MS         50
#define HFI_DEFER_MS    200

static void
bl_thread(__unused void *argument, __unused wait_result_t result)
{
	uint32_t now = user_level << 10;        /* in 1024ths of a level */
	uint32_t reference_mlx = 0u;
	bool automatic_live = bl_effective_auto(&reference_mlx);
	uint32_t target = automatic_live ? bl_auto_target(reference_mlx, auto_offset) : user_level;
	bool dark = false;
	bool behind = !apply_step(&now);       /* the panel not told what `now' is: to be tried again */
	if (!behind && (power == 1u || power == 2u) && !broken &&
	    (profile.backend != BL_HFI || !hfi_deferred)) {
		__atomic_store_n(&bl_pm_last_power, power, __ATOMIC_RELEASE);
	}

	__atomic_store_n(&bl_thread_running, true, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE)) {
		/*
		 * Calculate the target from this turn's snapshot. On Venice, apply_step
		 * rechecks the current limits after smoothing, before conversion to DBV.
		 * Changes after submission still wake the next turn.
		 */
		uint32_t seen = __atomic_load_n(&pokes, __ATOMIC_ACQUIRE);
		uint32_t on = __atomic_load_n(&power, __ATOMIC_ACQUIRE);
		uint32_t cap = __atomic_load_n(&thermal_cap, __ATOMIC_ACQUIRE);
		uint32_t lux = 0u, goal, want;
		bool by_hand = !bl_effective_auto(&lux);

		want = by_hand ? user_level : bl_auto_target(lux, auto_offset);
		if (on == 0) {
			/* dark once the panel was told; until then tried again every tick (no use once broken) */
			if (!dark) {
				dark = apply_dark();
				if (dark && !broken && !__atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE) &&
				    (profile.backend != BL_HFI || !hfi_deferred)) {
					uint32_t prev = __atomic_load_n(&bl_pm_last_power, __ATOMIC_ACQUIRE);
					if (prev == 1u || prev == 2u) {
						__atomic_store_n(&bl_pm_last_power, 0u, __ATOMIC_RELEASE);
						(void)hakios_pm_notify_display_power(0u, 0u);
					} else if (prev == 0xffu) {
						__atomic_store_n(&bl_pm_last_power, 0u, __ATOMIC_RELEASE);
					}
				}
			}
			behind = true;                  /* lit again at once, where it was, when it is switched on */
			if (dark || broken) {
				assert_wait(&poke, THREAD_UNINT);
			} else {
				uint32_t wait_ms = (profile.backend == BL_HFI && hfi_deferred) ? HFI_DEFER_MS : TICK_MS;
				assert_wait_timeout(&poke, THREAD_UNINT, wait_ms, NSEC_PER_MSEC);
			}
			if (__atomic_load_n(&pokes, __ATOMIC_ACQUIRE) != seen ||
			    __atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE)) {
				clear_wait(current_thread(), THREAD_AWAKENED);  /* (as at the loop's end: poked since `power' was read) */
				continue;
			}
			thread_block(THREAD_CONTINUE_NULL);
			continue;
		}
		dark = false;

		if (by_hand) {
			target = want;
		} else if ((profile.venice_hfi && !automatic_live) || bl_lux_moved(lux, reference_mlx) || (want > target ? want - target : target - want) > 20) {
			/* a real change of the light (not a flicker), or the user's own move of the curve */
			reference_mlx = lux;
			target = want;
		}
		automatic_live = !by_hand;
		goal = on == 2 && target > BL_DIMMED_MAX ? BL_DIMMED_MAX : target;
		goal = goal > cap ? cap : goal;
		if (now != goal << 10) {
			/* by hand: there in a fifth of a second; automatic: bl_step()'s pace */
			now = by_hand ? (now < goal << 10 ? now + ((goal << 10) - now + 3) / 4 :
			    now - (now - (goal << 10) + 3) / 4) : bl_step(now, goal << 10);
			behind = true;
		}
		if (behind) {
			behind = !apply_step(&now);
			if (!behind && !broken && !__atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE) &&
			    (profile.backend != BL_HFI || !hfi_deferred)) {
				uint32_t prev = __atomic_load_n(&bl_pm_last_power, __ATOMIC_ACQUIRE);
				if (prev == 0u) {
					__atomic_store_n(&bl_pm_last_power, on, __ATOMIC_RELEASE);
					(void)hakios_pm_notify_display_power(on, shown_raw);
				} else if (prev == 0xffu) {
					__atomic_store_n(&bl_pm_last_power, on, __ATOMIC_RELEASE);
				} else if (prev != on) {
					__atomic_store_n(&bl_pm_last_power, on, __ATOMIC_RELEASE);
				}
			}
		}
		/* asleep until poked only with nothing more to do: a send that failed is tried again at the next tick */
		if (now == goal << 10 && by_hand && (!behind || broken)) {
			assert_wait(&poke, THREAD_UNINT);
		} else {
			uint32_t wait_ms = (profile.backend == BL_HFI && hfi_deferred && now == goal << 10 && by_hand) ?
			    HFI_DEFER_MS : TICK_MS;
			assert_wait_timeout(&poke, THREAD_UNINT, wait_ms, NSEC_PER_MSEC);
		}
		/*
		 * A poke that came after this turn read what it acted on and before the wait above was
		 * declared has woken nobody: without this look the thread would sleep on what it no longer
		 * knows to be true -- for good, where it waits without a time.
		 */
		if (__atomic_load_n(&pokes, __ATOMIC_ACQUIRE) != seen ||
		    __atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE)) {
			clear_wait(current_thread(), THREAD_AWAKENED);
			continue;
		}
		thread_block(THREAD_CONTINUE_NULL);
	}
	__atomic_store_n(&bl_thread_running, false, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

/* ---- for other parts of the kernel -------------------------------------------------------------- */

/* the display driver: is the light made in software (then it keeps a copy of the frame to darken) */
bool
hakios_backlight_soft(void)
{
	bl_choose();
	return profile.backend == BL_SOFT;
}

/* ... how much of a pixel to keep (256: all), and whom to tell when that changes */
uint32_t
hakios_backlight_dim(void)
{
	return soft_dim;
}

void
hakios_backlight_set_redraw(void (*redraw)(void))
{
	soft_redraw = redraw;
}

/* the thermal limiter (bsd/dev/board/thermal.c): the most the panel may show, 0 to 1000 */
void
hakios_backlight_set_cap(uint32_t level)
{
	level = level > BL_LEVEL_MAX ? BL_LEVEL_MAX : level;
	if (level != __atomic_load_n(&thermal_cap, __ATOMIC_ACQUIRE)) {
		__atomic_store_n(&thermal_cap, level, __ATOMIC_RELEASE);
		bl_poke();
	}
}

/* a light sensor's reading */
void
hakios_als_report(uint32_t millilux, const char *source)
{
	__atomic_store_n(&ambient_mlx, millilux, __ATOMIC_RELEASE);
	__atomic_store_n(&ambient_source, source, __ATOMIC_RELEASE);
	if (__atomic_load_n(&automatic, __ATOMIC_ACQUIRE) && !__atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE)) {
		bl_poke();
	}
}

/* Paired entry. A legacy backlight has no consumer-side expiry checks.
 * The signed application bridge already knows hw.backlight.als and the
 * original report ABI. No new user-visible write interface is introduced. */
bool
hakios_venice_als_receive(uint32_t millilux)
{
	if (!profile.venice_hfi || __atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE)) {
		return false;
	}
	hakios_als_report(millilux, "ssc-ambient");
	return true;
}

/* ---- sysctl hw.backlight ------------------------------------------------------------------------ */

SYSCTL_NODE(_hw, OID_AUTO, backlight, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "the panel's light");

static uint32_t
bl_effective_raw_for_log(void)
{
	uint32_t on = power;
	uint32_t measured = 0u;
	uint32_t target = bl_effective_auto(&measured) ? bl_auto_target(measured, auto_offset) : user_level;
	uint32_t goal;

	if (on == 0 || profile.backend == BL_NONE) {
		return 0;
	}
	goal = on == 2 && target > BL_DIMMED_MAX ? BL_DIMMED_MAX : target;
	goal = goal > thermal_cap ? thermal_cap : goal;
	if (profile.backend == BL_SOFT) {
		return bl_level_to_dim(goal, soft_floor);
	}
	return bl_level_to_raw(goal, profile.raw_min, profile.raw_max);
}

static int
sysctl_level SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg2)
	uint32_t value = *(volatile uint32_t *)arg1;
	int changed = 0;
	int error = sysctl_io_number(req, value, sizeof(value), &value, &changed);
	const char *key_name = "?";
	uint32_t stored = value;

	if (error != 0 || !changed) {
		return error;
	}
	if (arg1 == &user_level) {
		value = value > BL_LEVEL_MAX ? BL_LEVEL_MAX : value;
		user_level = value;
		stored = value;
		key_name = "level";
		uint32_t measured = 0u;
		if (bl_effective_auto(&measured)) {
			/* Only offset a curve that has a current real measurement. */
			auto_offset = (int32_t)value - (int32_t)bl_auto_level(measured);
		}
	} else if (arg1 == &automatic) {
		value = value != 0;
		if (value != automatic) {
			auto_offset = 0;
		}
		__atomic_store_n(&automatic, value, __ATOMIC_RELEASE);
		stored = value;
		key_name = "auto";
	} else if (arg1 == &power) {
		__atomic_store_n(&power, value > 2 ? 1u : value, __ATOMIC_RELEASE);
		stored = power;
		key_name = "power";
	} else if (arg1 == &ambient_mlx) {
		__atomic_store_n(&ambient_mlx, value, __ATOMIC_RELEASE);
		__atomic_store_n(&ambient_source, "virtual", __ATOMIC_RELEASE);
		stored = value;
		key_name = "lux";
	}
	if (!sysctl_write_seen) {
		sysctl_write_seen = true;
		hfi_runtime_log_count = 0;
	}
	if (bl_trace || sysctl_trace_count < BL_TRACE_LOG_LIMIT) {
		char comm[32];

		sysctl_trace_count++;
		comm[0] = '\0';
		proc_selfname(comm, (int)sizeof(comm));
		say("backlight: sysctl %s=%u raw=%u pid=%d comm=%s\n", key_name, stored,
		    bl_effective_raw_for_log(), proc_selfpid(), comm[0] != '\0' ? comm : "?");
	}
	bl_poke();
	return 0;
}

SYSCTL_PROC(_hw_backlight, OID_AUTO, level, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    __DEVOLATILE(void *, &user_level), 0, sysctl_level, "IU", "the slider, 0 to 1000");
SYSCTL_PROC(_hw_backlight, OID_AUTO, auto, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    __DEVOLATILE(void *, &automatic), 0, sysctl_level, "IU", "automatic brightness");
SYSCTL_PROC(_hw_backlight, OID_AUTO, power, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    __DEVOLATILE(void *, &power), 0, sysctl_level, "IU", "the display: 0 off, 1 on, 2 dimmed");
SYSCTL_PROC(_hw_backlight, OID_AUTO, lux, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    __DEVOLATILE(void *, &ambient_mlx), 0, sysctl_level, "IU", "ambient light, thousandths of a lux");
SYSCTL_UINT(_hw_backlight, OID_AUTO, shown, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &shown_level), 0,
    "on the panel now, 0 to 1000");
SYSCTL_UINT(_hw_backlight, OID_AUTO, raw, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &shown_raw), 0,
    "the panel's number");
SYSCTL_UINT(_hw_backlight, OID_AUTO, cap, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(uint32_t *, &thermal_cap), 0,
    "the most the panel may show while the phone is hot");
SYSCTL_INT(_hw_backlight, OID_AUTO, offset, CTLFLAG_RD | CTLFLAG_LOCKED, __DEVOLATILE(int32_t *, &auto_offset), 0,
    "the user's move of the automatic curve");

static int
sysctl_names SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	const char *name = arg2 == 0 ? bl_backend_names[profile.backend] :
	    __atomic_load_n(&ambient_source, __ATOMIC_ACQUIRE);
	if (arg2 != 0 && profile.venice_hfi) {
		uint32_t measured;
		if (!__atomic_load_n(&bl_leaving, __ATOMIC_ACQUIRE) && hakios_venice_als_read(&measured)) {
			name = "ssc-ambient";
		} else if (strcmp(name, "virtual") != 0) {
			name = "none";
		}
	}
	return SYSCTL_OUT(req, name, strlen(name) + 1);
}

SYSCTL_PROC(_hw_backlight, OID_AUTO, backend, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_names, "A",
    "dcs, soft or none");
SYSCTL_PROC(_hw_backlight, OID_AUTO, als, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 1, sysctl_names, "A",
    "where the light readings come from");

/* ---- start and end ------------------------------------------------------------------------------- */

void
hakios_backlight_init(void)
{
	thread_t thread;
	uint32_t value;

	bl_choose();
	if (mode == 0) {
		return;
	}
	if (PE_parse_boot_argn("bl_level", &value, sizeof(value))) {
		user_level = value > BL_LEVEL_MAX ? BL_LEVEL_MAX : value;
	}
	if (PE_parse_boot_argn("bl_auto", &value, sizeof(value))) {
		automatic = value != 0;
	}
	if (PE_parse_boot_argn("bl_floor", &value, sizeof(value))) {
		soft_floor = value > 256 ? 256 : value;
	}
	if (PE_parse_boot_argn("bl_trace", &value, sizeof(value))) {
		bl_trace = value != 0;
	}
	say("backlight: board %s, backend %s%s, level %u%s\n", profile.board, bl_backend_names[profile.backend],
	    mode == 1 && profile.backend == BL_DCS ? " (backlight=1: looking only)" : "", user_level,
	    automatic ? ", automatic" : "");
	if (profile.backend == BL_DCS) {
		if (!dcs_start() || mode < 2) {
			profile.backend = BL_NONE;
			return;
		}
		say("backlight: dcs: the panel's brightness is ours: %u to %u, %u byte%s%s, %s mode\n", profile.raw_min,
		    profile.raw_max, profile.bytes, profile.bytes == 1 ? "" : "s", profile.bytes == 2 ?
		    (profile.little_endian ? " LSB first" : " MSB first") : "", profile.video_mode ? "video" : "command");
	} else if (profile.backend == BL_HFI) {
		say("backlight: hfi: OLED range %u..%u (restore %u)\n", profile.raw_min, profile.raw_max,
		    profile.raw_restore);
	}
	if (profile.backend == BL_NONE) {
		return;
	}
	__atomic_store_n(&bl_leaving, false, __ATOMIC_RELEASE);
	if (kernel_thread_start(bl_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "backlight");
		thread_deallocate(thread);
	}
}

/*
 * At the run's end (and on a panic's way out): the panel left lit for the loader and whatever comes next (also when it was dark).
 * Tried also when the backend stopped for the run: a dark panel is worse than one more command the controller may not
 * send, and a send has its own limits of time.
 */
void
hakios_backlight_quiesce(void)
{
	if (mode == 0) {
		return;
	}
	__atomic_store_n(&bl_leaving, true, __ATOMIC_RELEASE);
	bl_poke();
	if (ml_get_interrupts_enabled()) {
		for (unsigned wait = 0; wait < 200 && __atomic_load_n(&bl_thread_running, __ATOMIC_ACQUIRE); wait++) {
			delay(1000);
		}
	}
	if (profile.backend == BL_HFI) {
		if (profile.raw_restore != 0 && ml_get_interrupts_enabled()) {
			if (venice_hfi_disp_set_brightness(profile.raw_restore) == 0) {
				say("backlight: at the run's end: the panel back at %u\n", profile.raw_restore);
			}
		}
		return;
	}
	if (profile.backend != BL_DCS || profile.raw_restore == 0) {
		return;
	}
	if (dcs_send(profile.raw_restore)) {
		say("backlight: at the run's end: the panel back at %u\n", profile.raw_restore);
	}
}

#ifdef HAKIOS_MMIO_TEST
void
hakios_backlight_test_reset(void)
{
	__atomic_store_n(&bl_leaving, true, __ATOMIC_RELEASE);
	bl_poke();
	for (unsigned wait = 0; wait < 500 && __atomic_load_n(&bl_thread_running, __ATOMIC_ACQUIRE); wait++) {
		delay(1000);
	}
	bzero(&profile, sizeof(profile));
	mode = 0;
	bl_screen_sm_enabled = false;
	chosen = false;
	bl_leaving = false;
	bl_thread_running = false;
	bl_pm_last_power = 0xffu;
	user_level = 600;
	automatic = 0;
	power = 1;
	thermal_cap = BL_LEVEL_MAX;
	auto_offset = 0;
	ambient_mlx = 300000;
	ambient_source = "virtual";
	shown_level = 0;
	shown_raw = 0;
	soft_dim = 256;
	soft_floor = 24;
	broken = false;
	unsent = 0;
	error_said = false;
	hfi_deferred = false;
	hfi_deferred_logged = false;
	hfi_attached_seen = false;
	hfi_cached_raw = 0;
	hfi_err_count = 0;
	bl_trace = false;
	sysctl_trace_count = 0;
	hfi_runtime_log_count = 0;
	sysctl_write_seen = false;
	pokes = 0;
	soft_redraw = NULL;
	dsi = gcc = dispcc = 0;
}
#endif
