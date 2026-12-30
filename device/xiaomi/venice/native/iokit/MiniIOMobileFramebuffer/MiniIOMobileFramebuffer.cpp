/* SPDX-License-Identifier: APSL-2.0 */
/*
 * MiniIOMobileFramebuffer: a stand-in for Apple's display driver family, as seen by
 * IOMobileFramebuffer.framework (and through it by CoreAnimation's window server).
 *
 * The display is the framebuffer the boot loader left us (the one the kernel's text console
 * draws on). There is no hardware behind it that we drive: a "swap" copies the pixels of the
 * surfaces of its layers into that memory, and "vsync" is a timer.
 *
 * The protocol (selectors and the layout of the swap request) was worked out from the
 * user-space side of Darwin 16.5. Everything not implemented is logged once.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <kern/thread_call.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/proc.h>

extern "C" {
#include <console/video_console.h>
#include "../../bsd/dev/board/board.h"   /* (the board's table: flipping's pipe, control path and reservation) */
extern struct vc_info vinfo;            /* the boot framebuffer, as the text console knows it */
}

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKernelReporters.h>

#include "MiniIOSurface.h"
#include "mfb_backlight_core.h"
#include "mfb_snap_core.h"
#include "mfb_join_core.h"
#include "mfb_frozen_core.h"
#include "mfb_vrr_core.h"
#include "mfb_pacing_core.h"
#include "mfb_vsync_observe.h"
#include "mfb_cost.h"
#include "depth.h"
#include "pressure.h"
#include "surface_guard.h"
#include <machine/cpu_number.h>
#include "hakios_mfb_capture.h"

extern "C" void hakios_tl(const char * format, ...) __printflike(1, 2);
extern "C" int kernel_sysctlbyname(const char * name, void * oldp, size_t * oldlenp, void * newp, size_t newlen);
extern "C" int venice_hfi_disp_set_brightness(uint32_t level);
extern "C" int venice_hfi_disp_set_power(uint32_t on);
/* hakios: once user space owns the console the kernel's IOLog reaches no log we can read: say it in the loader's */
#define IOLog(...) hakios_tl(__VA_ARGS__)


/* IOConnectCallMethod selectors of the framebuffer user client (Darwin 16.5) */
enum {
	kFBMethodGetLayerDefaultSurface = 3,
	kFBMethodSwapBegin              = 4,
	kFBMethodSwapEnd                = 5,
	kFBMethodSwapWait               = 6,
	kFBMethodGetID                  = 7,
	kFBMethodGetDisplaySize         = 8,
	kFBMethodRequestPowerChange     = 12,
	kFBMethodIsMainDisplay          = 18,
	kFBMethodSwapSignal             = 20,
	kFBMethodSetDisplayDevice       = 22,
	kFBMethodSetDigitalOutMode      = 23,
	kFBMethodGetDigitalOutState     = 25,
	kFBMethodGetDotPitch            = 28,
	kFBMethodGetDisplayArea         = 29,
	kFBMethodSwapCancel             = 52,
	kFBMethodGetColorRemapMode      = 57,
	kFBMethodNotifications          = 72,
	kFBMethodChangeFrameInfo        = 73,
	kFBMethodSupportedFrameInfo     = 74,
	kFBMethodGetCurrentAbsoluteTime = 77,
	kFBMethodGetBlock               = 79,
	kFBMethodSwapCancelAll          = 81,
	kFBMethodGetProtectionOptions   = 82,
};

/* The swap request (IOMobileFramebufferSwapEnd): 0x46c bytes, of which we read these. */
#define SWAP_SIZE               0x46c
#define SWAP_ID                 0x50
#define SWAP_SURFACE(layer)     (0x54 + 4 * (layer))    /* surface number, 0 = none */
#define SWAP_SOURCE(layer)      (0x64 + 16 * (layer))   /* x, y, width, height in the surface */
#define SWAP_ENABLED(layer)     (0xa4 + 4 * (layer))
#define SWAP_DEST(layer)        (0xc4 + 16 * (layer))   /* x, y, width, height on the display */
#define SWAP_LAYERS_SET         0x104                   /* bit per layer given in this swap */
#define SWAP_LAYERS_CLEARED     0x108
#define SWAP26_SIZE             0x588                   /* Darwin 26's request ... */
#define SWAP26_SHIFT            0x48                    /* ... with these fields that much further on */
#define SWAP27_3_SIZE           0x830                   /* iOS 27.3 (24C69) request ... */
#define SWAP27_3_SHIFT          0x88                    /* ... with these fields that much further on */
#define SWAP_LAYERS             4

#define kFBNotifyVSync          5
#define kFBNotifyTypes          MFB_24C69_NOTIFY_TYPES
#define kFBRefreshHz            60                      /* matches the 60 Hz hardware scanout left by DisplayDxe; overridable via fb_hz */

#define FRAME_TIMES             64                      /* milliseconds told apart between two frames */
#define FRAME_PAUSE             90                      /* from so many on, nothing was moving: not a slow frame */
#define SWAP_GPU_MS             500                     /* a frame the GPU has not drawn by then is shown as it is */
#define SWAP_NEW_MS             8                       /* default bounded wait cap for legacy 32-bit in-flight hints (boot-arg mfb_swap_wait_ms) */
#define SWAP_NEW64_MS           35                      /* authoritative 64-bit Metal commit wait cap (> GPU_SHOWN_WAIT_MS=30 so 1-2 VSync retire never triggers un-rendered flip loop; boot-arg mfb_swap_wait64_ms) */
#define SHOWN_SLOTS             8                       /* the surfaces whose last shown submission is kept (fShown) */
#define SWAP_HELD_MS            700                     /* a swap that cannot be taken by then is not shown at all */

/* Boot-args parsed via PE_parse_boot_argn in flipStart()/backlightInit() to keep startup initializer count unchanged vs v266. */
static uint32_t gSwapWaitMs = SWAP_NEW_MS;              /* mfb_swap_wait_ms: default 8 ms (legacy rollback: 33) */
static uint32_t gSwapWait64Ms = SWAP_NEW64_MS;          /* mfb_swap_wait64_ms: default 35 ms for authoritative pending64 > submitted64 */
static uint32_t gZeroStaleWait = 1;                     /* mfb_zero_stale_wait: default 1 (0 = legacy swap37 loop) */
static uint32_t gMfbNativeBacklight = 0;                /* mfb_native_bl: default 0 (safe compat with inject_backlight/brightness) */
static uint32_t gMfbBlDirectHfi = 0;                    /* mfb_bl_direct_hfi: default 0 (prefer hw.backlight.* sysctl when active) */
static uint32_t gMfbBlTrace = 0;                        /* mfb_bl_trace: default 0 (1 = log native brightness/power transitions) */
static uint32_t gMfbPwrNotifyType = 0;                  /* mfb_pwr_notify_type: notification channel for power completion (!= VSync) */
static uint32_t gMfbVsyncLogCount;
static uint32_t gMfbLegacyVsync = 0;                    /* mfb_legacy_vsync: default 0 (24C69 6-word seed/ts/period; 1 = Darwin 16.5) */
// Same singleton as presenter()'s static swap storage. No new startup entry.
static uint32_t gCostMode, gCostDone;
static uint32_t gMfbDepthMode;
static uint32_t gDepthHoldReason[5];
static uint32_t gMfbGuard;
static uint32_t gGuardMiss, gGuardSlots, gGuardChecks, gGuardEarly;
static uint8_t gMfbFenceCauses[MFB_COST_MAX];
static MfbCostSlot gCostSlots[MFB_ASYNC_SWAP_QUEUE_CAP], gCostCurrent;
static MfbCostRing gCostRing;
static inline bool mfbCostActive()
{
    return gCostMode && !__atomic_load_n(&gCostDone, __ATOMIC_RELAXED);
}
static uint32_t gMfbAsyncSwap = 1;                      /* mfb_async_swap: default 1 (pop ring slot before show() for 120Hz overlap) */
static uint32_t gMfbSnapInit = 0;                       /* 0 = uninit, 1 = initializing, 2 = ready */
static uint32_t gMfbSnap = 0;                           /* mfb_snap: default 0 (1=overview, 2=overview+128x128 crop) */
static uint32_t gMfbSnapMax = MFB_SNAP_DEF_MAX;         /* mfb_snap_max: default 3, clamped 1..6 */
static uint32_t gMfbSnapCrop = 0;                       /* mfb_snap_crop: default 0 (also enabled by mfb_snap=2) */
static uint32_t gMfbSnapCropX = MFB_SNAP_CROP_AUTO;     /* mfb_cx / mfb_snap_crop_x: default auto-center */
static uint32_t gMfbSnapCropY = MFB_SNAP_CROP_AUTO;     /* mfb_cy / mfb_snap_crop_y: default auto-center */
static uint32_t gMfbSnapBusy = 0;
static uint32_t gMfbSnapEmitted = 0;
static uint32_t gMfbSnapSeq = 0;
static uint64_t gMfbSnapLastNs = 0;
static uint8_t  gMfbSnapBuf[MFB_SNAP_RAW_BYTES];        /* static 17,664 B RGB565 buffer (.bss, zero heap alloc) */
static uint8_t  gMfbSnapCropBuf[MFB_SNAP_CROP_RAW_BYTES]; /* static 32,768 B 1:1 crop buffer (.bss, 0 payload bytes) */
static char     gMfbSnapLine[MFB_SNAP_HDR_LINE_CAP];    /* guarded by gMfbSnapBusy (saves stack & auto-init SIMD) */
static char     gMfbSnapB64[128];
static struct mfb_snap_frozen gMfbSnapFrozen; /* same reservation as both pixel buffers */

static inline uint32_t
mfbSnapEnabled(void)
{
	uint32_t st = __atomic_load_n(&gMfbSnapInit, __ATOMIC_ACQUIRE);
	if (st == 2u) {
		return gMfbSnap;
	}
	uint32_t expect = 0u;
	if (__atomic_compare_exchange_n(&gMfbSnapInit, &expect, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		uint32_t en = 0u, mx = MFB_SNAP_DEF_MAX, cropEn = 0u;
		uint32_t cx = MFB_SNAP_CROP_AUTO, cy = MFB_SNAP_CROP_AUTO;
		(void) PE_parse_boot_argn("mfb_snap", &en, sizeof(en));
		(void) PE_parse_boot_argn("mfb_snap_max", &mx, sizeof(mx));
		(void) PE_parse_boot_argn("mfb_snap_crop", &cropEn, sizeof(cropEn));
		if (!PE_parse_boot_argn("mfb_cx", &cx, sizeof(cx))) {
			(void) PE_parse_boot_argn("mfb_snap_crop_x", &cx, sizeof(cx));
		}
		if (!PE_parse_boot_argn("mfb_cy", &cy, sizeof(cy))) {
			(void) PE_parse_boot_argn("mfb_snap_crop_y", &cy, sizeof(cy));
		}
		gMfbSnap = en != 0u ? (en >= 2u ? 2u : 1u) : 0u;
		gMfbSnapMax = mfb_snap_clamp_max(mx);
		gMfbSnapCrop = (en >= 2u || cropEn != 0u) ? 1u : 0u;
		gMfbSnapCropX = cx;
		gMfbSnapCropY = cy;
		__atomic_store_n(&gMfbSnapInit, 2u, __ATOMIC_RELEASE);
		return gMfbSnap;
	}
	return 0u;
}

static void
mfbSnapEmitLine(const char * line, void * ctx)
{
	(void) ctx;
	IOLog("%s", line);
}

#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static uint64_t gFBLogged[2];           /* selectors already reported */
static uint8_t  gFBCalls[128];          /* how many calls of each selector were traced */

/*
 * The display user space is told about. The system carries the identity of an iPhone (the loader's
 * identity.h, from the IPSW's device tree), and Darwin knows what screen that phone has: with any other
 * size MobileGestalt reports an unknown screen class and the user interface has no layout for it.
 * So the display is always the iPhone's -- the loader puts its pixels in /chosen/display-size and its
 * scale in /chosen/display-scale -- and a swap scales the picture to the panel that is really there
 * (in QEMU the loader makes the panel exactly this size and nothing is scaled). Without the loader's
 * word it is the iPhone X's. Boot-args fbwidth= and fbheight= change the size reported (0: the panel's).
 */
#define kFBDefaultWidth         1125
#define kFBDefaultHeight        2436
#define kFBDotsPerInch          458             /* the iPhone X's: other widths are given in proportion */
#define kFBNotGiven             0xffffffffu

static TUNABLE(uint32_t, gFBWidth, "fbwidth", kFBNotGiven);
static TUNABLE(uint32_t, gFBHeight, "fbheight", kFBNotGiven);
/*
 * Boot-arg fbscale=N: the same points drawn at N pixels a point instead of the iPhone's own scale (fbscale=2 on
 * an iPhone X's 375 x 812 points). Everything that is drawn is drawn by the processor, and this is that many
 * fewer pixels to draw; the picture is then enlarged to the panel and is that much less sharp.
 */
#define kFBDefaultScale         3
static TUNABLE(uint32_t, gFBScale, "fbscale", 0);
/* Boot-arg fbtrace=N: log the first N calls of every selector (default 3). */
static TUNABLE(uint32_t, gFBTrace, "fbtrace", 3);

/*
 * A recording of the screen, for a machine one cannot look at while it runs (the phone is
 * reached only through the boot loader, before and after the kernel).
 * Boot-args rec_secs=N [rec_start=S] [rec_mb=M]: from S seconds after the first frame, for N
 * seconds, every frame that is shown is also kept -- one pixel of every REC_STEP in each
 * direction, three bytes a pixel -- in a piece of memory of M megabytes (default 480, which
 * is 520 frames) that is left in place when the kernel returns to the loader. The loader
 * hands it to the host ("bench recording"), where tools/recording.py makes a video of it.
 *
 *   struct rec_header, then per frame: struct rec_frame, width * height pixels (R, G, B)
 *
 * Boot-arg rec_ring=1: when the memory is full the recording does not stop but goes on over its
 * oldest frames, so that what it holds at the end is the last of the run: for something that
 * happens once in a long session, the run is ended right after it (five fingers) and the frames
 * before it are there. The header ("RWREC003") says where the oldest frame is (frames are all
 * the same size, one after the other) and when the recording began, in the kernel's time, for the
 * frames to be matched with what the window server's per-frame lines (glframes=1,
 * userland/src/eagl.c) say. rec_step=N (2 to 8, default 3) keeps one pixel of every N instead of 3:
 * N = 4 holds 1.8 times as many frames, 6 four times. The memory is taken from the system's for the
 * whole run: 640 MB of it under a long session of applications had Darwin killing processes for
 * memory, SpringBoard and the window server among them (two respring in one run); 256 did not.
 */
static TUNABLE(uint32_t, gRecSeconds, "rec_secs", 0);
static TUNABLE(uint32_t, gRecStart, "rec_start", 0);
static TUNABLE(uint32_t, gRecMegabytes, "rec_mb", 480);
static TUNABLE(uint32_t, gRecRing, "rec_ring", 0);
static TUNABLE(uint32_t, gRecStep, "rec_step", 3);
static TUNABLE(uint32_t, gDiff, "fb_diff", 0);
/*
 * Boot-arg fb_filter=0: the picture is scaled to the panel nearest neighbour, as it once was. The
 * iPhone's 1125 x 2436 on this panel's 1080 x 2400 is 45 columns and 36 rows fewer: nearest
 * neighbour leaves out every 25th column and every 67th row, and where one of them goes through a
 * letter or a slanting line, that is a step in it or a stroke a pixel thinner -- text and lines a
 * little crooked, here and there and never in the same places twice. By default every pixel of the
 * panel is worked out from the four of the picture around where it falls (bilinear).
 */
static TUNABLE(uint32_t, gFilter, "fb_filter", 1);
/* The direct GPU demo is another writer of the boot framebuffer. */
static bool gDirectPanelWriter;
/* Fixed output bands own the snapshots, regardless of which CPU takes each one. */
#define MFB_BAND_ROWS 48u
static TUNABLE(uint32_t, gRefreshHz, "fb_hz", kFBRefreshHz);
static TUNABLE(uint32_t, gOnTheBeat, "fb_beat", 0);
/*
 * Boot-arg fb_double=1: the frame is scaled into a copy in ordinary memory first and copied to the
 * panel's memory afterwards. Without a tearing-effect signal or a page flip that hides no tear, and on
 * the phone (30 October, rc.jobs.latency-bench, tools/smoothness.py) it cost the window server: the
 * presenter took 5.4 ms a frame instead of 3.1 (median) and twice as many of the window server's own
 * frames took over 16.7 ms, the copy's memory traffic beside the GPU's. Off by default.
 */
static TUNABLE(uint32_t, gDoubleBuffer, "fb_double", 0);
/*
 * Boot-arg fb_threads=N (1 to 8): so many processors scale a frame onto the panel together (see
 * drawRows()). Three by default: a frame is in the panel's memory 3 ms after its turn instead of 9
 * to 10 (the phone, 15 October; fb_threads=1 is how it was).
 */
static TUNABLE(uint32_t, gThreads, "fb_threads", 4);
/*
 * Boot-arg fb_yuv=1: a swap layer of two planes ('420f', '420v': a video's frames, the camera's preview) is drawn as
 * well, under the others, and the four-byte layers drawn after it in that swap are laid over it by their alpha
 * (premultiplied, as CoreAnimation renders them). iOS hands a video to the display as a layer of its own and leaves a
 * transparent hole for it in the layer of everything else; without, the hole is a black one (Camera.app's preview).
 * On by default (fb_yuv=0: such a layer is left out, as before); a swap without one is drawn as before either way.
 */
static TUNABLE(uint32_t, gYUV, "fb_yuv", 1);
/*
 * Boot-arg fb_small=0: the drawers anywhere, as before. By default, on a phone with slower cores
 * (three Cortex-A55 beside four A78 on a Snapdragon 780G), the presenter and its helpers are bound to those, one
 * each, and there are no more of them than there are such cores. Kernel threads run above every
 * thread of the user interface: drawing a frame on four of the fast cores at once took them from
 * SpringBoard, the window server and the application for 5 to 9 ms of every frame, and during a
 * launch interrupted by the home gesture all seven cores were busy (the phone, 30 October). The
 * scaling streams through memory and keeps up on the small cores.
 * That was with the frame written behind the panel's readout, band by band, which paced the copy whichever core
 * did it. Shown by address (flipping) the copy is as fast as its cores: 10-13 ms a frame on the A55s, 2-4 on the
 * A78s, and with the Edge scheduler keeping the interface on the A78s the frames came faster with the copy there --
 * the home screen's pages 63 a second against 55, Settings' list 89 against 73, Notification Center 83 against 62
 * (the display driver's fps lines, 25 November). So 0 by default now; fb_small=1 binds them to the A55s again.
 */
static TUNABLE(uint32_t, gSmallCores, "fb_small", 0);
extern "C" unsigned hakios_slow_cores(void);           /* osfmk/arm64/psci_smp.c */
extern "C" int hakios_bind_slow_core(unsigned n);

static void
bindDrawer(unsigned index, const char * who)
{
	int cpu;

	if (!gSmallCores || hakios_slow_cores() < 2) {
		return;
	}
	cpu = hakios_bind_slow_core(index);
	if (cpu >= 0) {
		IOLog("MiniIOMobileFramebuffer: %s on cpu %d, a slower core\n", who, cpu);
	} else {
		IOLog("MiniIOMobileFramebuffer: %s anywhere: no slower core up for it\n", who);
	}
}
#define SWAP_QUEUE              MFB_ASYNC_SWAP_QUEUE_CAP /* frames that may wait/overlap for the panel at most (fb_queue) */
static TUNABLE(uint32_t, gQueue, "fb_queue", MFB_DEFAULT_SWAP_QUEUE_DEPTH);
static inline unsigned
swapQueue(void)
{
	return gQueue >= 1 && gQueue <= SWAP_QUEUE ? gQueue : 1;
}
/*
 * Boot-arg touch_lat=1: a line for every swap handed over ("tl: s ID at US") and for every frame
 * put on the panel ("tl: v ID ready US shown US done US": the GPU done with it, its beat come, the
 * pixels in the panel's memory), in microseconds of mach_absolute_time, for measuring how long a
 * touch takes to show (tools/latency.py; the touch's own lines: bsd/dev/board/input.c).
 */
static TUNABLE(uint32_t, gTouchLat, "touch_lat", 0);
/* boot-arg fb_fps (1, the default): a line a second while something moves, the frames shown in it ("fps:") */
static TUNABLE(uint32_t, gFps, "fb_fps", 1);
/*
 * Flipping (boot-arg fb_flip, 1 by default where the board names the pipe the firmware scans its framebuffer out through,
 * soc: [display] scanout_pipe, ctl0; board: [screen] flip_region). Written into the one buffer the panel is read from,
 * each frame had to wait for the readout band by band -- some 9 ms of every frame's 16 in this driver, the window
 * server's frames held behind it (logs/195040-run.log: 15.8 ms a frame here, 4 of them waiting for the GPU). Instead
 * the frame is drawn into a buffer the panel is not reading, as fast as it can be written, and shown by its address:
 * the pipe's SRC0_ADDR, which takes at the next refresh once the control path's flush has the pipe's bit (Linux's
 * dpu_hw_sspp / dpu_hw_ctl). FLIP_BUFFERS of them in the firmware's reservation (Android's cont_splash_region,
 * outside the loader's window for this kernel): the one on the panel, the one flushed and not yet taken, and the one
 * drawn into.
 */
static TUNABLE(uint32_t, gFlip, "fb_flip", 1);
#define FLIP_BUFFERS            3
#define FLIP_NONE               (~0u)
#define SSPP_SRC0_ADDR          0x14
#define CTL_FLUSH               0x18
#define INTF_INTR_STATUS        0x1c4                   /* (DPU 7's interface interrupts, dpu_hw_interrupts.c: bit 0 an underrun) */
/* the pipe's fetch and its scaler (dpu_hw_sspp.c, dpu_hw_util.c: QSEED3, whose layout QSEED3LITE keeps; the device tree's
 * qcom,sde-sspp-qseed-off 0xa00, version 0x3000 as the pipe answers) */
#define SSPP_SRC_SIZE           0x00
#define SSPP_SRC_XY             0x08
#define SSPP_SRC_YSTRIDE0       0x24
#define SSPP_SW_PIX_EXT         0x100                   /* C0, C1C2, C3 at 0x10 apart: LR, TB, REQ_PIXELS */
#define QSEED                   0xa00
#define QSEED_OP_MODE           (QSEED + 0x04)
#define QSEED_PHASE_STEP_Y_H    (QSEED + 0x10)
#define QSEED_PHASE_STEP_Y_V    (QSEED + 0x14)
#define QSEED_PHASE_STEP_UV_H   (QSEED + 0x18)
#define QSEED_PHASE_STEP_UV_V   (QSEED + 0x1c)
#define QSEED_PRELOAD           (QSEED + 0x20)
#define QSEED_SRC_SIZE_Y_RGB_A  (QSEED + 0x40)
#define QSEED_SRC_SIZE_UV       (QSEED + 0x44)
#define QSEED_DST_SIZE          (QSEED + 0x48)
#define QSEED_PHASE_INIT_Y_H    (QSEED + 0x90)          /* ... Y_V, UV_H, UV_V after it */
/*
 * Boot-arg fb_scanout (1 by default, with flipping): a frame that is the window server's one surface over the whole
 * display, made in one piece for it (MiniIOSurfaceSetScanout), is not copied at all -- the pipe fetches the surface
 * itself and its scaler stretches it to the panel, as Android's display driver shows its frames. The copy took the
 * presenter 2-4 ms of a frame on the A78s (its helpers on several of them at once, above the interface's threads) and
 * kept the kernel at a second of processor time in two; the phone ran at 85 C, its cores held at 1.2-1.5 GHz.
 */
static TUNABLE(uint32_t, gScanout, "fb_scanout", 1);
static uint32_t gVeniceHfiFlip = 0;
static uint32_t gVeniceHfiScanout = 0;
/* BoardGPU v14, event-only hint. No frame pointers or new ownership. */
extern "C" void HakiosGPUScanoutEvent(unsigned event);
enum { SHOWN_STOP = 0, SHOWN_ONLINE = 1, SHOWN_RELEASE = 2 };
extern "C" int hakios_display_hfi_flip_ready(void);
extern "C" int hakios_display_hfi_scale_ready(void);
extern "C" void hakios_display_set_retire_cb(void (*cb)(uint64_t, uint64_t, int, void *), void *ctx);
extern "C" void hakios_display_present(uint64_t fb_phys, uint32_t width, uint32_t height, uint32_t row_bytes);
extern "C" void hakios_display_present_ex(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                                          uint32_t src_stride, uint32_t dst_w, uint32_t dst_h,
                                          uint64_t cookie);
unsigned MiniIOSurfaceSetScanout64(uint32_t width, uint32_t height);
void MiniIOSurfaceCleanForScanout(MiniIOSurface * surface);
extern "C" void MiniIOSurfaceInvalidateForCPU(MiniIOSurface * surface);
/* Exported C ABI from MiniIOSurface v5 (Row 1110) for lock-free in-flight write-seq sync */
extern "C" bool minisurf_get_write_seq(MiniIOSurface * surface, uint32_t * pendingOut, uint32_t * submittedOut);
extern "C" bool minisurf_get_write_seq64(MiniIOSurface * surface, uint64_t * pendingOut, uint64_t * submittedOut);
extern "C" bool minisurf_wait_write_seq(MiniIOSurface * surface, uint32_t targetSeq, uint32_t baselineDrawn, uint64_t timeoutMs);

static inline bool
mfbSeq32After(uint32_t a, uint32_t b)
{
	uint32_t diff = a - b;
	return diff != 0u && diff < 0x80000000u;
}

static inline bool
mfbSeq64After(uint64_t a, uint64_t b)
{
	uint64_t diff = a - b;
	return diff != 0ull && diff < 0x8000000000000000ull;
}
#define HFI_INFLIGHT_SLOTS      16
#define INTF_INTR_CLEAR         0x1c8
extern "C" void loader_screen_shown(uint64_t phys);
extern "C" void loader_screen_shown_frame(uint64_t phys, uint32_t width, uint32_t height, uint32_t stride);
extern "C" void hakios_mmio_watch(const char * name, uint32_t phys);
extern "C" void hakios_cpufreq_hint(void);   /* board/adreno.c: "THE BUS HUNG" */
#define CTL_INTF_FLUSH          0x110
#define CTL_FLUSH_INTF          (1u << 31)              /* (dpu_hw_ctl.c: INTF_IDX, with CTL_INTF_FLUSH's bit for the interface) */
class IOMobileFramebuffer;
static IOMobileFramebuffer * gFlipping;         /* the one that flips, for hakios_display_quiesce() */

static inline uint64_t
micros(uint64_t absolute)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(absolute, &ns);
	return ns / 1000;
}

static inline uint32_t
refreshHz(void)
{
	return gRefreshHz >= 1 && gRefreshHz <= 240 ? gRefreshHz : kFBRefreshHz;
}
static inline uint32_t
recStep(void)
{
	return gRecStep >= 2 && gRecStep <= 8 ? gRecStep : 3;
}
#define REC_STEP        recStep()

/*
 * The panel's own refresh (boot-arg fb_scan, on by default; bsd/dev/board/adreno.c says where it is
 * read from). A command-mode panel: at each of its refreshes the display controller
 * reads this framebuffer out to it, top to bottom, in about half a refresh, and leaves it alone the
 * rest. Redwood's is a video one, read out all the time but its blanking (8.23 of 8.34 ms): a band then
 * has a refresh's time between its two readouts, the next band a line later. Without this its frames
 * were written whenever they came, and with frames coming faster than 60 a second the panel showed
 * bands of the frame before. Two things follow from knowing when:
 *   - the refresh told to the window server (the "vsync" of the user client below) is the panel's,
 *     not a timer of ours that drifts against it: a frame now and then shown twice and the next not
 *     at all is what such a drift looks like;
 *   - every band of rows of a frame is written only between the readout of it before (already
 *     read, the band may change) and the next (it must be done by then), all bands for the same
 *     next readout, the frame's target: that readout shows all of the new frame, none of it torn.
 * The model: a readout began at `start` (the counter said `frame`), they come every `period`, and a
 * line takes `line_ticks` to read out. It is kept up to date from the counters (scanObserve()).
 */
extern "C" bool hakios_display_scan_start(void);
extern "C" bool hakios_display_scan(uint32_t * frame, uint32_t * line);
extern "C" bool hakios_display_scan_video(void);
static TUNABLE(uint32_t, gScan, "fb_scan", 1);
/* fb_scan_lead=US: the first lead from a frame's start to its target, 1000 to 8000 microseconds (default 2000) */
static TUNABLE(uint32_t, gScanLeadUs, "fb_scan_lead", 2000);

struct panel_scan {
	bool            ok;
	uint32_t        lines;          /* lines a readout */
	uint64_t        line_ticks;     /* absolute time a line */
	uint64_t        period;         /* absolute time from one readout to the next */
	uint64_t        start;          /* when the latest readout seen began */
	uint32_t        frame;          /* ... and the frame counter during it */
	uint64_t        ref_start;      /* the first readout seen, for the period */
	uint32_t        ref_frame;
};
static struct panel_scan gPanel;
#define SCAN_MARGIN_US  250             /* kept between a band's writing and the readout of it */

static inline uint64_t
usToAbs(uint64_t us)
{
	uint64_t t;

	nanoseconds_to_absolutetime(us * NSEC_PER_USEC, &t);
	return t;
}

/* Read the counters once; while a readout is going on, it says exactly when it began. */
static void
scanObserve(void)
{
	uint32_t frame, line;
	uint64_t now;

	if (!gPanel.ok || !hakios_display_scan(&frame, &line)) {
		gPanel.ok = false;
		return;
	}
	now = mach_absolute_time();
	if (line < 8 || line > gPanel.lines) {
		return;                         /* between two readouts (the counter stands at 1) */
	}
	gPanel.start = now - (uint64_t) line * gPanel.line_ticks;
	gPanel.frame = frame;
	if (frame - gPanel.ref_frame >= 240) {   /* four seconds and more: the period, to a part in 10^5 */
		gPanel.period = (gPanel.start - gPanel.ref_start) / (frame - gPanel.ref_frame);
	}
}

/* The first readout to begin at `after` or later. */
static uint64_t
scanNextStart(uint64_t after)
{
	uint64_t start = gPanel.start, period = gPanel.period;

	if (after <= start) {
		return start;
	}
	return start + (after - start + period - 1) / period * period;
}

/*
 * Before rows [y0, y1) are written for the readout that begins at `target`: wait until the readout
 * before it has read them. Says false if it is too late for them to be in time (the readout of
 * them in `target` begun or about to): written then, the frame is torn there.
 */
static uint64_t gStatScanWaitTicks;

static bool
scanWaitRows(int32_t y0, int32_t y1, uint64_t target)
{
	uint64_t open, now = mach_absolute_time(), margin = usToAbs(SCAN_MARGIN_US);

	if (target == 0 || y1 <= y0) {
		return true;
	}
	open = target - gPanel.period + (uint64_t) y1 * gPanel.line_ticks + margin;
	if (now < open && open - now < gPanel.period) {
		uint64_t waitStart = now;
		clock_delay_until(open);
		now = mach_absolute_time();
		__atomic_fetch_add(&gStatScanWaitTicks, now - waitStart, __ATOMIC_RELAXED);
	}
	return now + margin < target + (uint64_t) y0 * gPanel.line_ticks;
}

/* ... and after: were they written in time? */
static inline bool
scanInTime(int32_t y0, uint64_t target)
{
	return target == 0 || mach_absolute_time() <= target + (uint64_t) y0 * gPanel.line_ticks;
}

struct rec_header {
	char     magic[8];              /* "RWREC003" */
	uint32_t width, height;
	uint32_t frames;
	uint32_t oldest;                /* the place of the oldest frame (rec_ring; 0 until the memory has once been full) */
	uint64_t began;                 /* when the first frame was recorded, in nanoseconds of the kernel's time */
};
struct rec_frame {
	uint64_t nanoseconds;           /* since the first frame of the recording */
};

extern "C" uint64_t loader_recording[3];        /* { physical address, bytes, kernel address }: osfmk/arm64/loader_return.c */

/*
 * The panel's light made in software (bsd/dev/board/backlight.c, backend soft: a machine whose panel's
 * light cannot be set, QEMU among them): the frame is drawn into a copy in memory (as with fb_double)
 * and darkened on its way to the panel, so that a new level can be shown at once from that copy, also
 * when no new frame comes.
 */
extern "C" bool hakios_backlight_soft(void);
extern "C" uint32_t hakios_backlight_dim(void);
extern "C" void hakios_backlight_set_redraw(void (*redraw)(void));

static inline uint32_t
dimPixel(uint32_t pixel, uint32_t dim)
{
	uint32_t rb = ((pixel & 0x00ff00ffu) * dim >> 8) & 0x00ff00ffu;
	uint32_t ga = (((pixel >> 8) & 0x00ff00ffu) * dim) & 0xff00ff00u;

	return rb | ga;
}

/* Rows from the copy in memory to the panel: as they are, or darkened (aligned 32-bit stores only). */
static void
toPanel(uint8_t * to, const uint8_t * from, size_t bytes)
{
	uint32_t dim = hakios_backlight_dim();

	if (dim >= 256) {
		memcpy(to, from, bytes);
		return;
	}
	volatile uint32_t * out = (volatile uint32_t *) to;
	const uint32_t * in = (const uint32_t *) from;

	for (size_t i = 0, n = bytes / 4; i < n; i++) {
		out[i] = dimPixel(in[i], dim);
	}
}

static uint32_t
swapWord(const uint8_t * swap, unsigned offset)
{
	uint32_t value;

	memcpy(&value, swap + offset, sizeof(value));
	return value;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct RowJob;

class IOMobileFramebuffer : public IOService
{
	OSDeclareDefaultStructors(IOMobileFramebuffer);

public:
	IOLock *        fLock;
	IOLock *        fFlipLock;
	IOLock *        fBacklightLock;
	bool            fFlipQuiescing;
	bool            fNativeBacklight;
	bool            fBlSysctlActive;
	struct mfb_bl_state fBacklight;
	struct mfb_digital_out_state fDigitalOut;
	bool fObserveNativeVSync;
	uint8_t *       fBase;                  /* the boot framebuffer: the panel */
	uint8_t *       fBackBuffer;            /* RAM backbuffer for tear-free double buffering */
	IOBufferMemoryDescriptor * fBackBufferDescriptor;
	/*
	 * A frame of more than one layer is put together here, in RAM, and copied to the panel once (copyBackBuffer()):
	 * a layer over another reads what is under it, and read from the panel's memory -- device memory -- the frame of
	 * Maps' map under the window server's took 100-115 ms. Made the first time such a frame comes; fBackBuffer is this
	 * for that frame alone (fComposing), unless there is a back buffer anyway (fb_double, the soft backlight).
	 */
	uint8_t *       fComposeBuffer;
	IOBufferMemoryDescriptor * fComposeDescriptor;
	bool            fComposing;
	uint32_t        fPanelWidth, fPanelHeight, fRowBytes;
	uint32_t        fWidth, fHeight;        /* the display as user space sees it */
	MiniIOSurface * fDefaultSurface;
	uint32_t        fSwapID;
	uint32_t        fSwapsShown;
	uint32_t        fLayersShown;           /* which layers the last swap had a surface in */
	bool            fGraphics;              /* the text console has been told to stop */
	/*
	 * A frame goes to the panel when the GPU is done with it: a thread of ours waits for that
	 * and copies it there, and whoever made the frame is back at the next one meanwhile. One
	 * frame waits at a time: the swap after it is held, in SwapEnd, until this one is being
	 * copied to the panel. Whoever draws is so at most two frames ahead of the panel, and
	 * needs a third surface to be that: CoreAnimation makes itself a new one for every frame.
	 * By default two frames may wait (boot-arg fb_queue=1: one, as before): CoreAnimation draws on a
	 * clock of its own, and a SwapEnd held past its next tick makes that tick late, the clock going
	 * on from there (rc.jobs.fps: 28% of the frames over 16.7 ms with two, 33% with one).
	 */
	IOLock *        fSwapLock;              /* around the next five */
	uint8_t         fSwap[SWAP_QUEUE][SWAP_SIZE];   /* the swaps on their way to the panel (fb_queue), from fSwapFirst on */
	MiniIOSurface * fSwapSurfaces[SWAP_QUEUE][SWAP_LAYERS]; /* ... their surfaces, held from SwapEnd on: their maker may let go of them */
	uint32_t        fSwapFresh[SWAP_QUEUE];         /* ... and the layers each one gave anew (its own SWAP_LAYERS_SET) */
	/*
	 * The layers as they stand. A swap gives the layers it sets and takes away those it clears; the others stay as the
	 * swap before left them -- the window server hands an app's Metal layer (Maps: VectorKit's drawable) to the display
	 * as layer 0 under its own frame, layer 1, then swaps layer 1 alone while the app's picture stands still. Each swap
	 * queued here is made whole from this: every layer's surface and rectangles, SWAP_LAYERS_SET all of them.
	 */
	uint8_t         fLayers[SWAP_SIZE];
	uint32_t        fShowFresh;                     /* show(): the layers the swap being shown gave anew */
	unsigned        fSwapFirst, fSwapsWaiting, fSwapsInShow;
    MfbDepth fDepth;
    unsigned fBlockedProducers;
	/*
	 * ... and not whenever the GPU happens to be done, but on a beat of the refresh rate
	 * (boot-arg fb_beat=0: at once): frames then follow each other at an even pace whatever
	 * each took to draw, as long as there is one for every beat. The beat is this driver's own.
	 * (CoreAnimation does not go by the refresh notifications of this driver -- it never asks
	 * for them -- but by a clock of its own at the rate it reads here; and where the panel's
	 * scan is nobody can read: the display block's register clock is off.) It starts with a
	 * frame that comes later than a beat and a half after the one before -- the first after a
	 * pause, or every one of a renderer that does not keep up, the software one: such a frame
	 * is shown at once, a beat would only make it later still -- and gives way by an eighth of
	 * what a frame is early or late, so that frames are ready some six milliseconds before
	 * their beat: neither a slow one nor a quick one then lands on the wrong side of it.
	 */
	uint64_t        fBeat;                  /* the beat the last frame was shown on */
	uint64_t        fReady;                 /* when the last frame was ready to be shown */
	uint32_t        fStatOnBeat;            /* frames that waited for a refresh, and for how long together */
	uint64_t        fStatBeatWait;
	uint32_t        fStatSurfaces[8];       /* the first different surfaces the bottom layer was given */
	uint32_t        fStatHeld, fStatLost;   /* swaps that waited for the one before; that gave up waiting */
	uint64_t        fSwapTime;              /* when the last swap was handed over */
	uint32_t        fStatSwapsLate;         /* swaps that came more than a refresh and a quarter after the one before (and no pause) */
	uint64_t        fStatCbGapTicks;        /* sum of intervals between consecutive present() calls */
	uint32_t        fStatCbGapCount;        /* number of intervals in fStatCbGapTicks */
	uint64_t        fStatSwapWaitTicks;     /* sum of time present() waited for a free swap queue slot */
	uint32_t        fStatSwapWaitFrames;    /* number of present() calls accounted in fStatSwapWaitTicks */
	/*
	 * The same three for IOReport (MiniIOReport.cpp), as a phone's display driver has them: a channel group
	 * "Display", subgroup "Swaps", in the Field category (counts worth keeping in the device's analytics). These are
	 * never set back to zero; the ones above are, at every line of statistics.
	 */
	IOSimpleReporter * fReporter;
	uint64_t        fReportLate, fReportLost;
	uint64_t        fStatWaiting;           /* how long frames waited for the GPU here */
	struct {
		uint32_t sid, drawn;
	}               fShown[SHOWN_SLOTS];    /* show(): the GPU submission each surface was last shown after */
	unsigned        fShownNext;
	uint32_t        fStatStale, fStatStaleShown, fStatStaleDropped; /* swaps of a surface not drawn again since shown; still not after cap; dropped when GPU down */
	uint32_t        fStatReusedZeroWait;    /* swaps where drawn matched AND pendingWriteSeq == submittedWriteSeq -> 0 us fast path */
	uint32_t        fStatInflightWaited;    /* swaps where pendingWriteSeq > submittedWriteSeq and wait satisfied before cap */
	uint32_t        fStatInflightTimeout;   /* swaps where pendingWriteSeq > submittedWriteSeq and wait hit mfb_swap_wait_ms cap */
	uint64_t        fStatInflightWaitTicks; /* total mach_absolute_time ticks spent waiting on in-flight commits */
	bool            fSawGpuFrame;
	/* how the display is doing: frames and time spent drawing them here since fStatSince */
	uint32_t        fStatFrames;
	uint64_t        fStatSince, fStatDrawing;
	/* ... and how evenly: the time from each frame to the next, counted by the millisecond (the last count: longer) */
	uint64_t        fLastFrame;
	uint32_t        fFrameTimes[FRAME_TIMES + 1], fFramePauses, fFrameLongest;
	/* ... and second by second ("fps:" lines, fb_fps=1, the default): the frames shown in it, the time they moved
	 * (the frame-to-frame times under FRAME_PAUSE), the longest of those, how many were over 20 ms (a refresh
	 * missed at 60 a second) and over 34 (two missed) */
	uint64_t        fSecStart, fSecMoving;
	uint32_t        fSecFrames, fSecMovingFrames, fSecLongest, fSecLate, fSecLate2;
	/* flipping (gFlip): the buffers, the pipe's and the control path's registers, which buffer is on the panel and which
	 * is flushed and not yet taken; how many flips, how many of them flushed over one not yet taken */
	uint8_t *       fFlipVirt[FLIP_BUFFERS];
	uint64_t        fFlipPhys[FLIP_BUFFERS];
	size_t          fFlipBytes;
	unsigned        fFlipCount, fFront, fPending;
	volatile uint32_t * fPipeRegs;
	volatile uint32_t * fCtlRegs;
	volatile uint32_t * fIntfRegs;
	uint32_t        fPipePhys, fCtlPhys, fIntfPhys, fIntfIndex;
	IOBufferMemoryDescriptor * fFlipMemory[FLIP_BUFFERS];
	uint32_t        fFlipBit;
	uint32_t        fStatFlips, fStatFlipsOver, fStatUnderruns, fFlipChecks, fStatFlushPending;
	/* scanout (gScanout): the window server's surface on the panel, or flushed and not yet taken (each held, and its
	 * shownReading up, so that no GPU work draws into it while the controller may fetch it); the pipe as the firmware left it,
	 * and whether it is set for a scaled surface now (of what size and stride) */
	MiniIOSurface * fFrontSurface;
	MiniIOSurface * fPendingSurface;
	uint32_t        fPipeSaved[13];
	bool            fPipeScaled, fScanoutOK;
	bool            fHfiFlip;
	bool            fHfiFlipInitTried;
	uint64_t        fHfiCookieGen;
	uint64_t        fHfiRetiredCount;
	uint64_t        fStatPixSince;
	void sampleScanoutPixels(const uint8_t * pixels, uint32_t w, uint32_t h, uint32_t rowBytes, uint64_t addr, const char * kind, bool invalidate);
	void maybeSnapScanoutSurface(const uint8_t * pixels, uint32_t w, uint32_t h, uint32_t rowBytes, uint64_t addr, const char * kind, bool invalidate);
	struct {
		uint64_t        cookie;
		int             buf;
		MiniIOSurface * surface;
	}               fHfiInflight[HFI_INFLIGHT_SLOTS];
	uint32_t        fScaledW, fScaledH, fScaledStride;
	uint32_t        fStatScanned, fStatFlushLate;
	uint32_t        fLastShownSid;
	uint64_t        fLastShownPhys;
	/* boot-arg fb_diff=1: which pixels of the panel each frame changed (it costs: the panel's memory is slow to read) */
	bool            fDiff;
	uint64_t        fDiffPixels;
	uint32_t        fDiffLeft, fDiffTop, fDiffRight, fDiffBottom;
	/* the screen recording, if one was asked for */
	bool            fOver;                  /* fb_yuv: the layer drawn now goes over what is there, by its alpha */
	uint32_t *      fColumn;                /* drawLayer(): source column for every panel column */
	uint16_t *      fColumnWeight;          /* ... with fb_filter: how much of the column after it, of 256 */
	uint32_t *      fBlendRow;              /* ... and a row of the picture blended from two (fBlendRowSize pixels) */
	uint32_t        fBlendRowSize;
	IOBufferMemoryDescriptor * fRowMemory;
	uint32_t *      fPreviousRows;          /* previous source pixels, never read back from panel memory */
	unsigned        fCachedShares;          /* zero if the previous swap did not populate this cache */
	uint32_t        fStatCached, fStatReused;
	uint64_t        fStatComposeTime, fStatPresentTime;
	uint64_t        fStatLockTime, fStatDrawTime, fStatStartTime, fStatMainTime, fStatJoinTime;
	uint64_t        fStatWakeTime, fStatWorkerTime;
	uint32_t        fStatDraws, fStatParallel;
	/* One slot per helper. The presenter reads these only after joining all workers. */
	uint64_t        fWorkerStart[8], fWorkerEnd[8];
	uint32_t        fNextBand;
	uint64_t        fStatPartialPixels;
	uint32_t        fStatGpuNamed, fStatGpuChanged, fStatGpuFailed;
	uint8_t *       fRecBase;
	IOBufferMemoryDescriptor * fRecMemory;  /* (whose bytes those are: kept for as long as the kernel runs, the loader reads them after) */
	uint64_t        fRecSize, fRecUsed;
	uint64_t        fFirstFrame, fRecFirst; /* when the first frame was shown, and the first recorded */
	bool            fRecDone;
	bool            fRecWrapped;            /* (rec_ring) the memory has been full once: frames go over the oldest */

	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	void publishModes(void);
	MiniIOSurface * defaultSurface(void);
	void present(const uint8_t * swap);
	void show(const uint8_t * swap, MiniIOSurface ** surfaces);
	void presenter(void);
	static void presenterMain(void * self, wait_result_t result);
	void reportFrameTimes(void);
	void drawLayer(MiniIOSurface * s, const int32_t * src, const int32_t * dst, bool single, unsigned previousShares);
	bool drawYUV(MiniIOSurface * s, const int32_t * src, const int32_t * dst);
	void drawRows(const struct RowJob * job, int32_t y0, int32_t y1, uint32_t * blendRow, unsigned share = 0);
	void drawShare(const struct RowJob * job, unsigned share, uint32_t * blendRow);
	static void helperMain(void * self, wait_result_t result);
	void copyBackBuffer(void);
	void redrawForLight(void);
	static void lightChanged(void);
	static void lightCall(thread_call_param_t self, thread_call_param_t unused);
	thread_call_t   fLightCall;             /* (backend soft) the copy shown again at a new light */
	/* the scaling shared out (fb_threads): fThreads drawers, the presenter and fThreads - 1 helpers */
	unsigned        fThreads;
	IOLock *        fHelperLock;
	const struct RowJob * fHelperJob;
	uint64_t        fHelperGeneration;
	unsigned        fHelpersBusy, fHelpersStarted;
	uint32_t *      fHelperBlend[7];
	/* the panel's readout this frame is written for (0: no model, write at once), and how far ahead */
	uint64_t        fScanTarget, fScanLastTarget;
	uint64_t        fScanLead;
	volatile uint32_t fScanLate;            /* bands of the frame written too late for their readout */
	uint32_t        fScanCleanFrames, fStatScanLate, fStatScanFrames;
	void scanCalibrate(void);
	void record(MiniIOSurface * s);
	void flipStart(void);
	unsigned flipBack(void);
	bool pollFlipSettle(void);
	void flipSettle(void);
	void flipShow(unsigned buffer);
	void flipShowSurface(MiniIOSurface * s, uint64_t address);
	bool flipShowAndCapture(MiniIOSurface * s, uint64_t address);
	void hfiRetire(uint64_t retired_cookie, uint64_t active_cookie, int rc);
	static void hfiRetireThunk(uint64_t retired_cookie, uint64_t active_cookie, int rc, void * ctx);
	void pipeWrite(uint32_t offset, uint32_t value, const char * name);
	void pipeScaled(MiniIOSurface * s);
	void pipeUnscaled(void);
	MiniIOSurface * scanoutOf(const uint8_t * swap, MiniIOSurface ** surfaces, uint64_t * address);
public:
	void hfiFlipLazyStart(void);
	int copyScreenBand(struct hakios_fb_band_req * req);
	void flipQuiesce(void);
	void backlightInit(void);
	void publishBacklightProperties(void);
	bool readBacklightSysctl(const char * name, uint32_t * outValue);
	bool writeBacklightSysctl(const char * name, uint32_t value);
	bool backlightSysctlBackendActive(void);
	IOReturn applyBrightnessLevel(uint32_t level, bool fromRaw, uint32_t rawValue);
	IOReturn applyBrightnessCompensation(uint32_t compQ16);
	IOReturn requestPowerChange(uint64_t req, uint32_t * outState, uint64_t * outSeq);
	virtual IOReturn setProperties(OSObject * properties) APPLE_KEXT_OVERRIDE;
	virtual IOReturn configureReport(IOReportChannelList * channels, IOReportConfigureAction action, void * result,
	    void * destination) APPLE_KEXT_OVERRIDE;
	virtual IOReturn updateReport(IOReportChannelList * channels, IOReportUpdateAction action, void * result,
	    void * destination) APPLE_KEXT_OVERRIDE;
private:
	void startReporting(void);
};

OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService);

#define kReportSwapsShown       IOREPORT_MAKEID('S', 'w', 'a', 'p', 's', ' ', ' ', ' ')
#define kReportSwapsLate        IOREPORT_MAKEID('S', 'w', 'a', 'p', 'L', 'a', 't', 'e')
#define kReportSwapsLost        IOREPORT_MAKEID('S', 'w', 'a', 'p', 'L', 'o', 's', 't')

void
IOMobileFramebuffer::startReporting(void)
{
	fReporter = IOSimpleReporter::with(this, kIOReportCategoryField, kIOReportUnitEvents);
	if (fReporter == NULL) {
		return;
	}
	fReporter->addChannel(kReportSwapsShown, "Swaps shown");
	fReporter->addChannel(kReportSwapsLate, "Swaps late");
	fReporter->addChannel(kReportSwapsLost, "Swaps given up");
	if (IOReportLegend::addReporterLegend(this, fReporter, "Display", "Swaps") != kIOReturnSuccess) {
		OSSafeReleaseNULL(fReporter);
	}
}

IOReturn
IOMobileFramebuffer::configureReport(IOReportChannelList * channels, IOReportConfigureAction action, void * result,
    void * destination)
{
	IOReturn ret = IOService::configureReport(channels, action, result, destination);

	if (fReporter != NULL) {
		(void) fReporter->configureReport(channels, action, result, destination);
	}
	return ret;
}

IOReturn
IOMobileFramebuffer::updateReport(IOReportChannelList * channels, IOReportUpdateAction action, void * result,
    void * destination)
{
	IOReturn ret = IOService::updateReport(channels, action, result, destination);

	if (fReporter != NULL) {
		fReporter->setValue(kReportSwapsShown, (int64_t) fSwapsShown);
		fReporter->setValue(kReportSwapsLate, (int64_t) fReportLate);
		fReporter->setValue(kReportSwapsLost, (int64_t) fReportLost);
		(void) fReporter->updateReport(channels, action, result, destination);
	}
	return ret;
}

static IOMobileFramebuffer * gLightFramebuffer;      /* (backend soft) whom a new light is shown by */

static void
setNumber(OSDictionary * dict, const char * key, uint64_t value)
{
	OSNumber * n = OSNumber::withNumber(value, 32);

	if (n != NULL) {
		dict->setObject(key, n);
		n->release();
	}
}

/*
 * The modes of the display, the way CoreAnimation reads them (the properties TimingElements
 * and ColorElements; without a mode it draws nothing). One timing, the panel's size at
 * 60 Hz (boot-arg fb_hz=N: at N), with one colour mode, 8-bit RGB. The identifiers are what "the current mode"
 * (block 0x40) answers with.
 */
#define kFBTimingID     1
#define kFBColorID      1

void
IOMobileFramebuffer::publishModes(void)
{
	/*
	 * Darwin 26 / iOS 27.3 (24C69) mode & ProMotion VRR publication:
	 *   - 2 ColorElements (8-bit sRGB + 10-bit DisplayP3) and a single panel timing
	 *     so IOMobileFramebufferGetSupportedDigitalOutModes
	 *     (0x22fee97d8) succeeds and QuartzCore (0x1846e8e48) enters VRR parsing.
	 *   - DisplayAttributes carries SupportsVariableRefreshRate,
	 *     MinimumVariableRefreshRate (16.16 Hz), and MaximumVariableRefreshRate
	 *     (16.16 Hz) per QuartzCore 0x1846ed538..0x1846edb38.
	 *   - IOMFBDisplayRefresh carries the 240 Hz (1 / (2 * max_hz)) ProMotion
	 *     virtual refresh step per QuartzCore 0x184319adc..0x184319b14.
	 */
	const uint32_t hz = refreshHz();
	uint32_t rawVrr = 0u;
	struct mfb_pacing_24c69 pacing;
	(void) PE_parse_boot_argn("fb_vrr", &rawVrr, sizeof(rawVrr));
	(void) PE_parse_boot_argn("mfb_legacy_vsync", &gMfbLegacyVsync, sizeof(gMfbLegacyVsync));
	(void) PE_parse_boot_argn("mfb_async_swap", &gMfbAsyncSwap, sizeof(gMfbAsyncSwap));
	(void) PE_parse_boot_argn("mfb_swap_wait64_ms", &gSwapWait64Ms, sizeof(gSwapWait64Ms));
	(void) PE_parse_boot_argn("mfb_cost", &gCostMode, sizeof(gCostMode));
    (void) PE_parse_boot_argn("mfb_depth", &gMfbDepthMode, sizeof(gMfbDepthMode));
    (void) PE_parse_boot_argn("mfb_guard", &gMfbGuard, sizeof(gMfbGuard));
    if (gMfbDepthMode!=2u || gMfbGuard>3u) gMfbGuard=0u;
    fDepth = MfbDepth{};
    fBlockedProducers = 0;
	mfb_pacing_compute_24c69(hz, rawVrr, &pacing);
	uint32_t desktop = 0u;
	(void) PE_parse_boot_argn("venice_desktop", &desktop, sizeof(desktop));
	const bool normalized = mfb_pacing_native_mode(&pacing, desktop, rawVrr,
	    fPanelWidth, fPanelHeight, fWidth, fHeight);
	fObserveNativeVSync = gMfbLegacyVsync == 0u && mfb_native_120_target(&pacing, desktop,
	    fPanelWidth, fPanelHeight, fWidth, fHeight);
	if (normalized) {
		IOLog("VENICE-MFB-NATIVE: requested=1 published=2 hz=120 timings=1\n");
	}
	IOLockLock(fLock);
	mfb_digital_out_init(&fDigitalOut, &pacing);
	IOLockUnlock(fLock);
	const struct mfb_vrr_params & vrr = pacing.vrr;
	const uint32_t hSync = 32, hBack = 42, hFront = 8, vSync = 8, vBack = 42, vFront = 32;
	const uint32_t hTotal = fWidth + hSync + hBack + hFront, vTotal = fHeight + vSync + vBack + vFront;
	const uint64_t primaryPixelClock = (uint64_t) hTotal * vTotal * hz;
	OSDictionary * refresh = OSDictionary::withCapacity(6);
	OSDictionary * attributes = OSDictionary::withCapacity(8);
	OSDictionary * product = OSDictionary::withCapacity(4);
	OSArray * timings = OSArray::withCapacity(pacing.timing_count);
	OSArray * prefTimings = OSArray::withCapacity(1);
	OSArray * colors = OSArray::withCapacity(pacing.color_count);
	OSArray * none = OSArray::withCapacity(1);
	OSArray * mediaRates = vrr.media_count ? OSArray::withCapacity(vrr.media_count) : NULL;
	OSData * data;
	uint64_t minFrameTicks, maxFrameTicks, stepFrameTicks;

	if (refresh == NULL || attributes == NULL || product == NULL ||
	    timings == NULL || prefTimings == NULL || colors == NULL || none == NULL) {
		goto out;                       /* (what was made is let go again) */
	}

	for (uint32_t ci = 0; ci < pacing.color_count; ci++) {
		const struct mfb_color_desc_24c69 & cd = pacing.colors[ci];
		OSDictionary * color = OSDictionary::withCapacity(12);
		uint8_t colorData[32];

		if (color == NULL) {
			goto out;
		}
		bzero(colorData, sizeof(colorData));
		colorData[0] = (uint8_t) cd.depth;
		colorData[12] = (uint8_t) cd.colorimetry;
		setNumber(color, "ID", cd.id);
		setNumber(color, "ElementType", 1);
		setNumber(color, "StandardType", 0);
		setNumber(color, "PixelEncoding", cd.pixel_encoding);
		setNumber(color, "Depth", cd.depth);
		setNumber(color, "Colorimetry", cd.colorimetry);
		setNumber(color, "EOTF", cd.eotf);
		setNumber(color, "DynamicRange", cd.dynamic_range);
		setNumber(color, "SupportsDSC", 0);
		setNumber(color, "Score", cd.score);
		color->setObject("IsVirtual", kOSBooleanFalse);
		if ((data = OSData::withBytes(colorData, sizeof(colorData))) != NULL) {
			color->setObject("ElementData", data);
			data->release();
		}
		colors->setObject(color);
		color->release();
	}

	if (mediaRates != NULL) {
		for (uint32_t i = 0; i < vrr.media_count; i++) {
			OSNumber * rn = OSNumber::withNumber(vrr.media_q16[i], 32);
			if (rn != NULL) {
				mediaRates->setObject(rn);
				rn->release();
			}
		}
	}

	for (uint32_t ti = 0; ti < pacing.timing_count; ti++) {
		const struct mfb_timing_desc_24c69 & td = pacing.timings[ti];
		const uint64_t modePixelClock = (uint64_t) hTotal * vTotal * td.hz;
		const uint32_t modeLineRate = (uint32_t) (((modePixelClock << 16) / hTotal) / 1000);
		const uint32_t modeFrameRate = td.rate_q16;
		uint32_t timingData[20] = {
			0, hTotal, fWidth, hSync, hBack, hFront, modeLineRate, 1, 0,
			vTotal, fHeight, vSync, vBack, vFront, modeFrameRate, 1, 0,
			(uint32_t) modePixelClock, 13, 0,
		};
		OSDictionary * timing = OSDictionary::withCapacity(26);
		OSDictionary * horizontal = OSDictionary::withCapacity(9);
		OSDictionary * vertical = OSDictionary::withCapacity(9);

		if (timing == NULL || horizontal == NULL || vertical == NULL) {
			OSSafeReleaseNULL(timing);
			OSSafeReleaseNULL(horizontal);
			OSSafeReleaseNULL(vertical);
			goto out;
		}
		setNumber(horizontal, "Active", fWidth);
		setNumber(horizontal, "Total", hTotal);
		setNumber(horizontal, "SyncWidth", hSync);
		setNumber(horizontal, "BackPorch", hBack);
		setNumber(horizontal, "FrontPorch", hFront);
		setNumber(horizontal, "SyncPolarity", 1);
		setNumber(horizontal, "PixelRepetition", 0);
		setNumber(horizontal, "SyncRate", modeLineRate);
		setNumber(horizontal, "PreciseSyncRate", modeLineRate);
		setNumber(vertical, "Active", fHeight);
		setNumber(vertical, "Total", vTotal);
		setNumber(vertical, "SyncWidth", vSync);
		setNumber(vertical, "BackPorch", vBack);
		setNumber(vertical, "FrontPorch", vFront);
		setNumber(vertical, "SyncPolarity", 1);
		setNumber(vertical, "PixelRepetition", 0);
		setNumber(vertical, "SyncRate", modeFrameRate);
		setNumber(vertical, "PreciseSyncRate", modeFrameRate);
		setNumber(timing, "ID", td.id);
		setNumber(timing, "ElementType", 0);
		setNumber(timing, "StandardType", 0);
		setNumber(timing, "TimingType", 3);
		setNumber(timing, "ScanInformation", 0);
		setNumber(timing, "Score", td.score);
		setNumber(timing, "AspectRatio", 13);
		setNumber(timing, "PreciseAspectRatio", (uint64_t) fWidth * 65536 / fHeight);
		setNumber(timing, "ValidPixelEncodings", 1);
		setNumber(timing, "HorizontalPipeCount", 1);
		setNumber(timing, "VerticalPipeCount", 1);
		setNumber(timing, "MinimumVariableRefreshRate", td.is_preferred ? vrr.min_rate_q16 : modeFrameRate);
		setNumber(timing, "MaximumVariableRefreshRate", td.is_preferred ? vrr.max_rate_q16 : modeFrameRate);
		timing->setObject("IsPreferred", td.is_preferred ? kOSBooleanTrue : kOSBooleanFalse);
		timing->setObject("IsVirtual", kOSBooleanFalse);
		timing->setObject("IsOverscanned", kOSBooleanFalse);
		timing->setObject("IsInterlaced", kOSBooleanFalse);
		timing->setObject("IsSplit", kOSBooleanFalse);
		timing->setObject("IsPromoted", kOSBooleanFalse);
		timing->setObject("HorizontalAttributes", horizontal);
		timing->setObject("VerticalAttributes", vertical);
		timing->setObject("ColorModes", colors);
		if (td.is_preferred && mediaRates != NULL) {
			timing->setObject("DiscreteMediaRefreshRates", mediaRates);
		} else {
			timing->setObject("DiscreteMediaRefreshRates", none);
		}
		timing->setObject("UnsafeColorElementIDs", none);
		timing->setObject("DSCRequiredColorElementIDs", none);
		if ((data = OSData::withBytes(timingData, sizeof(timingData))) != NULL) {
			timing->setObject("ElementData", data);
			data->release();
		}
		timings->setObject(timing);
		if (td.is_preferred) {
			prefTimings->setObject(timing);
		}
		timing->release();
		horizontal->release();
		vertical->release();
	}

	setProperty("TimingElements", timings);
	setProperty("PreferredTimingElements", prefTimings);
	setProperty("ColorElements", colors);
	setProperty("DPTimingModeId", kFBTimingID, 32);
	setProperty("DisplayWidth", fWidth, 32);
	setProperty("DisplayHeight", fHeight, 32);
	setProperty("PixelClock", primaryPixelClock, 64);

	setNumber(product, "ProductID", 0xae21);
	setNumber(product, "LegacyManufacturerID", 0x0610);
	attributes->setObject("ProductAttributes", product);
	attributes->setObject("SupportsVariableRefreshRate", pacing.supports_vrr ? kOSBooleanTrue : kOSBooleanFalse);
	if (pacing.supports_vrr) {
		setNumber(attributes, "MinimumVariableRefreshRate", vrr.min_rate_q16);
		setNumber(attributes, "MaximumVariableRefreshRate", vrr.max_rate_q16);
	}
	setNumber(attributes, "NativeFormatHorizontalPixels", fWidth);
	setNumber(attributes, "NativeFormatVerticalPixels", fHeight);
	setProperty("DisplayAttributes", attributes);

	nanoseconds_to_absolutetime(vrr.min_ns, &minFrameTicks);
	nanoseconds_to_absolutetime(vrr.max_ns, &maxFrameTicks);
	if (pacing.refresh_step_ns != 0ULL) {
		nanoseconds_to_absolutetime(pacing.refresh_step_ns, &stepFrameTicks);
	} else {
		stepFrameTicks = 0ULL;
	}
	setNumber(refresh, "displayMinRefreshInterval", vrr.min_interval);
	setNumber(refresh, "displayMaxRefreshInterval", vrr.max_interval);
	setNumber(refresh, "displayMinRefreshIntervalMachTime", minFrameTicks);
	setNumber(refresh, "displayMaxRefreshIntervalMachTime", maxFrameTicks);
	setNumber(refresh, "displayRefreshStep", pacing.refresh_step_interval);
	setNumber(refresh, "displayRefreshStepMachTime", stepFrameTicks);
	setProperty("IOMFBDisplayRefresh", refresh);
	if (vrr.mode != MFB_VRR_OFF) {
		IOLog("MiniIOMobileFramebuffer: modes hz=%u vrr=%u min_hz=%u max_hz=%u step_ns=%llu queue=%u async=%u timings=%u colors=%u\n",
		    hz, vrr.mode, vrr.min_hz, vrr.max_hz, (unsigned long long) pacing.refresh_step_ns,
		    swapQueue(), gMfbAsyncSwap, pacing.timing_count, pacing.color_count);
	}
out:
	OSSafeReleaseNULL(timings);
	OSSafeReleaseNULL(prefTimings);
	OSSafeReleaseNULL(colors);
	OSSafeReleaseNULL(none);
	OSSafeReleaseNULL(mediaRates);
	OSSafeReleaseNULL(refresh);
	OSSafeReleaseNULL(attributes);
	OSSafeReleaseNULL(product);
}

bool
IOMobileFramebuffer::start(IOService * provider)
{
	thread_t thread;

	if (!IOService::start(provider)) {
		return false;
	}
	if (vinfo.v_baseaddr == 0 || vinfo.v_width == 0 || vinfo.v_height == 0 || vinfo.v_depth != 32) {
		IOLog("MiniIOMobileFramebuffer: no usable boot framebuffer (%ux%u, depth %u)\n", vinfo.v_width, vinfo.v_height,
		    vinfo.v_depth);
		return false;
	}
	/* Allocate before starting permanent worker threads, so a failed start can unwind. */
	fLock = IOLockAlloc();
	fFlipLock = IOLockAlloc();
	fBacklightLock = IOLockAlloc();
	fSwapLock = IOLockAlloc();
	fHelperLock = IOLockAlloc();
	fDigitalOut.display_device = 0u;
	fDigitalOut.color_id = kFBColorID;
	fDigitalOut.timing_id = kFBTimingID;
	fDigitalOut.max_color_id = 1u;
	fDigitalOut.max_timing_id = 1u;
	fDigitalOut.set_dev_count = 0u;
	fDigitalOut.set_mode_count = 0u;
	fColumn = IONewZero(uint32_t, vinfo.v_width);
	fColumnWeight = IONewZero(uint16_t, vinfo.v_width);
	bzero(fLayers, sizeof(fLayers));        /* no layer yet */
	if (!fLock || !fFlipLock || !fBacklightLock || !fSwapLock || !fHelperLock || !fColumn || !fColumnWeight ||
	    kernel_thread_start(&IOMobileFramebuffer::presenterMain, this, &thread) != KERN_SUCCESS) {
		if (fLock) { IOLockFree(fLock); }
		if (fFlipLock) { IOLockFree(fFlipLock); }
		if (fBacklightLock) { IOLockFree(fBacklightLock); }
		if (fSwapLock) { IOLockFree(fSwapLock); }
		if (fHelperLock) { IOLockFree(fHelperLock); }
		if (fColumn) { IODelete(fColumn, uint32_t, vinfo.v_width); }
		if (fColumnWeight) { IODelete(fColumnWeight, uint16_t, vinfo.v_width); }
		IOLog("MiniIOMobileFramebuffer: cannot allocate presenter resources\n");
		return false;
	}
	thread_set_thread_name(thread, "frames to the panel");
	thread_deallocate(thread);
	fThreads = gThreads >= 1 && gThreads <= 8 ? gThreads : 1;
	if (gSmallCores && hakios_slow_cores() >= 2 && fThreads > hakios_slow_cores()) {
		fThreads = hakios_slow_cores();
	}
	for (unsigned i = 0; i + 1 < fThreads; i++) {
		if (kernel_thread_start(&IOMobileFramebuffer::helperMain, this, &thread) != KERN_SUCCESS) {
			fThreads = i + 1;
			break;
		}
		thread_set_thread_name(thread, "frames to the panel: a helper");
		thread_deallocate(thread);
	}
	fBase = (uint8_t *) vinfo.v_baseaddr;
	fPanelWidth = vinfo.v_width;
	fPanelHeight = vinfo.v_height;
	fRowBytes = vinfo.v_rowbytes;
	uint32_t width = kFBDefaultWidth, height = kFBDefaultHeight, ownScale = kFBDefaultScale;
	{
		IORegistryEntry * chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
		OSData * size = chosen ? OSDynamicCast(OSData, chosen->getProperty("display-size")) : NULL;
		OSData * scale = chosen ? OSDynamicCast(OSData, chosen->getProperty("display-scale")) : NULL;

		if (size != NULL && size->getLength() == 2 * sizeof(uint32_t)) {
			const uint32_t * pixels = (const uint32_t *) size->getBytesNoCopy();
			width = pixels[0];
			height = pixels[1];
		}
		if (scale != NULL && scale->getLength() == sizeof(uint32_t) && *(const uint32_t *) scale->getBytesNoCopy() != 0) {
			ownScale = *(const uint32_t *) scale->getBytesNoCopy();
		}
		OSSafeReleaseNULL(chosen);
	}
	if (gFBWidth != kFBNotGiven) {
		width = gFBWidth;
	}
	if (gFBHeight != kFBNotGiven) {
		height = gFBHeight;
	}
	fWidth = width ? width : fPanelWidth;
	fHeight = height ? height : fPanelHeight;
	if (gFBScale != 0 && gFBScale != ownScale) {
		static const char * const places[][2] = { { "/chosen", "display-scale" }, { "/product", "artwork-scale-factor" } };
		uint32_t scale = gFBScale;

		fWidth = fWidth / ownScale * scale;
		fHeight = fHeight / ownScale * scale;
		/* what the loader's device tree says about the scale is where MobileGestalt has it from */
		for (unsigned i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
			IORegistryEntry * node = IORegistryEntry::fromPath(places[i][0], gIODTPlane);

			if (node != NULL) {
				node->setProperty(places[i][1], &scale, sizeof(scale));
				node->release();
			}
		}
	}
	fDiff = gDiff != 0;
	fDiffLeft = fDiffTop = ~0u;
	printf("MiniIOMobileFramebuffer: display %ux%u on a panel of %ux%u (%u bytes per row)\n", fWidth, fHeight,
	    fPanelWidth, fPanelHeight, fRowBytes);
	flipStart();
	if (fFlipCount != 0) {
		gFlipping = this;
	}
	/* (the frame: rows of 4 bytes a pixel, padded to 64 bytes as IOSurface pads them, and a little to spare) */
	fScanLead = usToAbs(gScanLeadUs >= 1000 && gScanLeadUs <= 8000 ? gScanLeadUs : 2000);
	if (gScan) {
		scanCalibrate();
	}
	if (gDoubleBuffer || hakios_backlight_soft()) {
		vm_size_t backBufferSize = (vm_size_t) fPanelHeight * fRowBytes;
		IOBufferMemoryDescriptor * memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
		    kIODirectionInOut, backBufferSize, 64);
		if (memory != NULL) {
			fBackBufferDescriptor = memory;
			fBackBuffer = (uint8_t *) memory->getBytesNoCopy();
			bzero(fBackBuffer, backBufferSize);
			IOLog("MiniIOMobileFramebuffer: backbuffer allocated (%u KB) for double buffering\n",
			    (unsigned) (backBufferSize >> 10));
		} else {
			IOLog("MiniIOMobileFramebuffer: backbuffer allocation failed, using direct framebuffer\n");
			fBackBuffer = NULL;
			fBackBufferDescriptor = NULL;
		}
	} else {
		fBackBuffer = NULL;
		fBackBufferDescriptor = NULL;
	}
	if (fBackBuffer != NULL && hakios_backlight_soft()) {
		fLightCall = thread_call_allocate(&IOMobileFramebuffer::lightCall, this);
		gLightFramebuffer = this;
		hakios_backlight_set_redraw(&IOMobileFramebuffer::lightChanged);
		IOLog("MiniIOMobileFramebuffer: the panel's light is made here (hw.backlight, backend soft)\n");
	}

	/* One extra input row per band isolates bilinear reads at band boundaries.
	 * Limit the allocation to the measured D93AP / venice downscale. fb_rows=0
	 * or allocation failure keeps the original full redraw on every swap. */
	uint32_t rows = 1;
	(void) PE_parse_boot_argn("fb_rows", &rows, sizeof(rows));
	if (rows && gFilter && !fDiff && !fBackBuffer && !fFlipCount && !gVeniceHfiFlip &&
	    fWidth == 1206 && fHeight == 2622 && fPanelWidth == 1120 && fPanelHeight == 2436) {
		unsigned bands = (fPanelHeight + MFB_BAND_ROWS - 1) / MFB_BAND_ROWS;
		vm_size_t bytes = (vm_size_t) (fHeight + bands) * fWidth * sizeof(uint32_t);
		fRowMemory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, bytes, 64);
		if (fRowMemory) {
			fPreviousRows = (uint32_t *) fRowMemory->getBytesNoCopy();
			if (fPreviousRows == NULL) {
				OSSafeReleaseNULL(fRowMemory);
			}
		}
	}

	if (gRecSeconds != 0) {
		/* one piece of physical memory: the loader will send it over USB as it lies */
		IOBufferMemoryDescriptor * memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous, (mach_vm_size_t) gRecMegabytes << 20, ~0ULL);

		if (memory != NULL) {
			struct rec_header * header = (struct rec_header *) memory->getBytesNoCopy();

			fRecMemory = memory;
			fRecBase = (uint8_t *) header;
			fRecSize = (uint64_t) gRecMegabytes << 20;
			fRecUsed = sizeof(*header);
			bzero(header, sizeof(*header));
			memcpy(header->magic, "RWREC003", 8);
			header->width = fWidth / REC_STEP;
			header->height = fHeight / REC_STEP;
			loader_recording[0] = memory->getPhysicalSegment(0, NULL);
			loader_recording[1] = fRecUsed;
			loader_recording[2] = (uint64_t) (uintptr_t) fRecBase;
			IOLog("MiniIOMobileFramebuffer: recording %u s of the screen at %ux%u from second %u, into %u MB at %#llx%s\n",
			    gRecSeconds, header->width, header->height, gRecStart, gRecMegabytes, loader_recording[0],
			    gRecRing ? ", the last of it kept (rec_ring)" : "");
		} else {
			IOLog("MiniIOMobileFramebuffer: no memory for a recording of %u MB\n", gRecMegabytes);
		}
	}

	setProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");
	/* for who draws with the GPU (userland/src/eagl.c): a frame need not be waited for before it is handed over */
	setProperty("HakiosWaitsForGPU", kOSBooleanTrue);
	publishModes();
	backlightInit();
	setName("disp0");
	startReporting();
	registerService();
	return true;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */
/* Native IOMobileFramebuffer backlight & display power state (mfb-swap39) */

static void
setParamDict(OSDictionary * params, const char * key, uint32_t minVal, uint32_t maxVal, uint32_t curVal)
{
	OSDictionary * entry = OSDictionary::withCapacity(3);

	if (entry == NULL) {
		return;
	}
	setNumber(entry, "min", minVal);
	setNumber(entry, "max", maxVal);
	setNumber(entry, "value", curVal);
	params->setObject(key, entry);
	entry->release();
}

bool
IOMobileFramebuffer::readBacklightSysctl(const char * name, uint32_t * outValue)
{
	size_t sz = sizeof(uint32_t);
	uint32_t val = 0;

	if (name == NULL || outValue == NULL) {
		return false;
	}
	if (kernel_sysctlbyname(name, &val, &sz, NULL, 0) != 0 || sz != sizeof(uint32_t)) {
		return false;
	}
	*outValue = val;
	return true;
}

bool
IOMobileFramebuffer::writeBacklightSysctl(const char * name, uint32_t value)
{
	if (name == NULL) {
		return false;
	}
	return kernel_sysctlbyname(name, NULL, NULL, &value, sizeof(value)) == 0;
}

bool
IOMobileFramebuffer::backlightSysctlBackendActive(void)
{
	char backend[16];
	size_t sz = sizeof(backend);

	bzero(backend, sizeof(backend));
	if (kernel_sysctlbyname("hw.backlight.backend", backend, &sz, NULL, 0) != 0) {
		return false;
	}
	backend[sizeof(backend) - 1] = '\0';
	return backend[0] != '\0' && strcmp(backend, "none") != 0;
}

void
IOMobileFramebuffer::publishBacklightProperties(void)
{
	struct mfb_bl_state snap;
	OSDictionary * params;
	OSDictionary * range;

	IOLockLock(fBacklightLock);
	snap = fBacklight;
	IOLockUnlock(fBacklightLock);

	setProperty("brightness", snap.effective_level, 32);
	setProperty("bklt", snap.raw, 32);
	setProperty("backlight-level", snap.effective_level, 32);
	setProperty("IOMFBBrightnessCompensation", snap.comp_q16, 32);
	setProperty("IOMFBDisplayPowerState", snap.power_state, 32);
	setProperty("HakiosNativeBacklight", kOSBooleanTrue);

	params = OSDictionary::withCapacity(4);
	if (params != NULL) {
		setParamDict(params, "brightness", 0u, MFB_BL_LEVEL_MAX, snap.effective_level);
		setParamDict(params, "bklt", 0u, snap.raw_max, snap.raw);
		setParamDict(params, "backlight-level", 0u, MFB_BL_LEVEL_MAX, snap.effective_level);
		setParamDict(params, "linear-brightness", 0u, MFB_BL_Q16_ONE, mfb_bl_light_q16(snap.effective_level));
		setProperty("IODisplayParameters", params);
		params->release();
	}

	range = OSDictionary::withCapacity(3);
	if (range != NULL) {
		setNumber(range, "min", snap.raw_min);
		setNumber(range, "max", snap.raw_max);
		setNumber(range, "dcs", MFB_DCS_SET_BRIGHTNESS);
		setProperty("IOMFBBacklightRange", range);
		range->release();
	}
}

void
IOMobileFramebuffer::backlightInit(void)
{
	uint32_t rawMin = MFB_BL_DEFAULT_RAW_MIN;
	uint32_t rawMax = MFB_BL_DEFAULT_RAW_MAX;
	uint32_t initLevel = 600u;
	uint32_t val = 0;

	gMfbNativeBacklight = 0u;
	gMfbBlDirectHfi = 0u;
	gMfbBlTrace = 0u;
	gMfbPwrNotifyType = 0u;

	(void) PE_parse_boot_argn("mfb_native_bl", &gMfbNativeBacklight, sizeof(gMfbNativeBacklight));
	(void) PE_parse_boot_argn("mfb_bl_direct_hfi", &gMfbBlDirectHfi, sizeof(gMfbBlDirectHfi));
	(void) PE_parse_boot_argn("mfb_bl_trace", &gMfbBlTrace, sizeof(gMfbBlTrace));
	(void) PE_parse_boot_argn("mfb_pwr_notify_type", &val, sizeof(val));
	if (val < kFBNotifyTypes && val != kFBNotifyVSync) {
		gMfbPwrNotifyType = val;
	}
	if (PE_parse_boot_argn("mfb_bl_raw_min", &val, sizeof(val))) {
		rawMin = val;
	}
	if (PE_parse_boot_argn("mfb_bl_raw_max", &val, sizeof(val))) {
		rawMax = val;
	}
	if (PE_parse_boot_argn("mfb_bl_level", &val, sizeof(val))) {
		initLevel = mfb_bl_clamp_level(val);
	}

	fNativeBacklight = (gMfbNativeBacklight != 0u);
	if (!fNativeBacklight) {
		fBlSysctlActive = false;
		IOLockLock(fBacklightLock);
		mfb_bl_init(&fBacklight, rawMin, rawMax, initLevel);
		IOLockUnlock(fBacklightLock);
		return;
	}

	fBlSysctlActive = backlightSysctlBackendActive();
	if (fBlSysctlActive) {
		if (readBacklightSysctl("hw.backlight.level", &val)) {
			initLevel = mfb_bl_clamp_level(val);
		}
	}

	IOLockLock(fBacklightLock);
	mfb_bl_init(&fBacklight, rawMin, rawMax, initLevel);
	if (fBlSysctlActive) {
		if (readBacklightSysctl("hw.backlight.cap", &val)) {
			mfb_bl_set_thermal_cap(&fBacklight, val, NULL, NULL);
		}
		if (readBacklightSysctl("hw.backlight.power", &val)) {
			uint32_t norm = mfb_bl_normalize_power(val);
			fBacklight.power_state = norm;
			fBacklight.target_power_state = norm;
			mfb_bl_recompute(&fBacklight);
		}
	}
	IOLockUnlock(fBacklightLock);

	publishBacklightProperties();
	IOLog("MiniIOMobileFramebuffer: mfb-swap39 native backlight enabled "
	    "(sysctl=%u direct_hfi=%u range=%u..%u level=%u pwr_notify=%u)\n",
	    (unsigned) fBlSysctlActive, gMfbBlDirectHfi, rawMin, rawMax, initLevel, gMfbPwrNotifyType);
}

IOReturn
IOMobileFramebuffer::applyBrightnessLevel(uint32_t level, bool fromRaw, uint32_t rawValue)
{
	uint32_t effLevel = 0;
	uint32_t targetRaw = 0;
	bool changed = false;
	bool sysctlOk = false;

	IOLockLock(fBacklightLock);
	if (fromRaw) {
		mfb_bl_set_raw(&fBacklight, rawValue, &effLevel, &changed);
		targetRaw = fBacklight.raw;
		effLevel = fBacklight.effective_level;
	} else {
		mfb_bl_set_level(&fBacklight, level, &targetRaw, &changed);
		effLevel = fBacklight.effective_level;
	}
	IOLockUnlock(fBacklightLock);

	if (gMfbBlDirectHfi == 0u && backlightSysctlBackendActive()) {
		sysctlOk = writeBacklightSysctl("hw.backlight.level", effLevel);
		fBlSysctlActive = sysctlOk;
	}
	if (!sysctlOk) {
		int rc = venice_hfi_disp_set_brightness(targetRaw);
		if (gMfbBlTrace != 0u) {
			IOLog("MiniIOMobileFramebuffer: bl hfi fallback level=%u raw=%u rc=%d\n", effLevel, targetRaw, rc);
		}
	} else if (gMfbBlTrace != 0u) {
		IOLog("MiniIOMobileFramebuffer: bl sysctl level=%u raw=%u changed=%u\n", effLevel, targetRaw, (unsigned) changed);
	}

	publishBacklightProperties();
	return kIOReturnSuccess;
}

IOReturn
IOMobileFramebuffer::applyBrightnessCompensation(uint32_t compQ16)
{
	uint32_t effLevel = 0;
	uint32_t targetRaw = 0;
	bool changed = false;
	bool sysctlOk = false;

	IOLockLock(fBacklightLock);
	mfb_bl_set_compensation(&fBacklight, compQ16, &targetRaw, &changed);
	effLevel = fBacklight.effective_level;
	IOLockUnlock(fBacklightLock);

	if (changed) {
		if (gMfbBlDirectHfi == 0u && backlightSysctlBackendActive()) {
			sysctlOk = writeBacklightSysctl("hw.backlight.level", effLevel);
			fBlSysctlActive = sysctlOk;
		}
		if (!sysctlOk) {
			(void) venice_hfi_disp_set_brightness(targetRaw);
		}
	}
	if (gMfbBlTrace != 0u) {
		IOLog("MiniIOMobileFramebuffer: bl comp_q16=%u -> level=%u raw=%u changed=%u\n",
		    mfb_bl_clamp_comp_q16(compQ16), effLevel, targetRaw, (unsigned) changed);
	}
	publishBacklightProperties();
	return kIOReturnSuccess;
}

IOReturn
IOMobileFramebuffer::requestPowerChange(uint64_t req, uint32_t * outState, uint64_t * outSeq)
{
	uint32_t targetRaw = 0;
	uint32_t targetState = MFB_PWR_ON;
	uint32_t doneState = MFB_PWR_ON;
	uint64_t seq = 0;
	bool changed = false;
	bool sysctlOk = false;

	IOLockLock(fBacklightLock);
	mfb_bl_request_power(&fBacklight, req, &changed, &seq, &targetRaw);
	targetState = fBacklight.target_power_state;
	IOLockUnlock(fBacklightLock);

	if (gMfbBlDirectHfi == 0u && backlightSysctlBackendActive()) {
		sysctlOk = writeBacklightSysctl("hw.backlight.power", targetState);
		fBlSysctlActive = sysctlOk;
	}
	int hfiRc = venice_hfi_disp_set_power(targetState == MFB_PWR_OFF ? 0u : 1u);
	if (!sysctlOk && hfiRc != 0 && targetState == MFB_PWR_OFF) {
		(void) venice_hfi_disp_set_brightness(0u);
	} else if (!sysctlOk && hfiRc != 0 && targetState != MFB_PWR_OFF) {
		(void) venice_hfi_disp_set_brightness(targetRaw);
	}

	IOLockLock(fBacklightLock);
	(void) mfb_bl_complete_power(&fBacklight, seq, &doneState);
	IOLockUnlock(fBacklightLock);

	if (gMfbBlTrace != 0u) {
		IOLog("MiniIOMobileFramebuffer: power req=%llu -> state=%u seq=%llu changed=%u sysctl=%u hfi_rc=%d\n",
		    (unsigned long long) req, doneState, (unsigned long long) seq,
		    (unsigned) changed, (unsigned) sysctlOk, hfiRc);
	}
	publishBacklightProperties();
	if (outState != NULL) {
		*outState = doneState;
	}
	if (outSeq != NULL) {
		*outSeq = seq;
	}
	return kIOReturnSuccess;
}

static bool
extractOSNumberU32(OSObject * obj, uint32_t * outValue)
{
	OSNumber * num = OSDynamicCast(OSNumber, obj);

	if (num != NULL) {
		*outValue = num->unsigned32BitValue();
		return true;
	}
	OSDictionary * dict = OSDynamicCast(OSDictionary, obj);
	if (dict != NULL) {
		num = OSDynamicCast(OSNumber, dict->getObject("value"));
		if (num != NULL) {
			*outValue = num->unsigned32BitValue();
			return true;
		}
	}
	return false;
}

IOReturn
IOMobileFramebuffer::setProperties(OSObject * properties)
{
	OSDictionary * dict;
	OSCollectionIterator * keys;
	OSObject * next;
	IOReturn result = kIOReturnSuccess;
	bool handledAny = false;

	if (!fNativeBacklight) {
		return kIOReturnUnsupported;
	}
	dict = OSDynamicCast(OSDictionary, properties);
	if (dict == NULL || dict->getCount() == 0) {
		return kIOReturnBadArgument;
	}
	/* Flatten nested IODisplayParameters dictionary if provided. */
	OSDictionary * nested = OSDynamicCast(OSDictionary, dict->getObject("IODisplayParameters"));
	OSDictionary * active = (nested != NULL && dict->getCount() == 1) ? nested : dict;

	keys = OSCollectionIterator::withCollection(active);
	if (keys == NULL) {
		return kIOReturnNoMemory;
	}
	/* Validate all keys and types first so partial writes never occur. */
	while ((next = keys->getNextObject()) != NULL) {
		const OSSymbol * key = OSDynamicCast(OSSymbol, next);
		uint32_t val = 0;

		if (key == NULL) {
			keys->release();
			return kIOReturnBadArgument;
		}
		if (!key->isEqualTo("brightness") && !key->isEqualTo("backlight-level") &&
		    !key->isEqualTo("bklt") && !key->isEqualTo("IOMFBBrightnessCompensation") &&
		    !key->isEqualTo("IOMFBDisplayPowerState")) {
			keys->release();
			return kIOReturnUnsupported;
		}
		if (!extractOSNumberU32(active->getObject(key), &val)) {
			keys->release();
			return kIOReturnBadArgument;
		}
	}
	keys->reset();
	while ((next = keys->getNextObject()) != NULL) {
		const OSSymbol * key = OSDynamicCast(OSSymbol, next);
		uint32_t val = 0;

		(void) extractOSNumberU32(active->getObject(key), &val);
		if (key->isEqualTo("brightness") || key->isEqualTo("backlight-level")) {
			result = applyBrightnessLevel(val, false, 0u);
			handledAny = true;
		} else if (key->isEqualTo("bklt")) {
			result = applyBrightnessLevel(0u, true, val);
			handledAny = true;
		} else if (key->isEqualTo("IOMFBBrightnessCompensation")) {
			result = applyBrightnessCompensation(val);
			handledAny = true;
		} else if (key->isEqualTo("IOMFBDisplayPowerState")) {
			result = requestPowerChange(val, NULL, NULL);
			handledAny = true;
		}
		if (result != kIOReturnSuccess) {
			break;
		}
	}
	keys->release();
	return handledAny ? result : (result == kIOReturnSuccess ? kIOReturnUnsupported : result);
}

/* Keep a small copy of the frame that is about to be shown (the surface is the whole screen). */

/* physical memory outside the kernel's (registers, the firmware's reservation) mapped for good, its address or NULL */
static void *
mapPhysical(uint64_t phys, uint64_t length, IOOptionBits cache)
{
	IOMemoryDescriptor * md = IOMemoryDescriptor::withAddressRange(phys, length, kIODirectionInOut | kIOMemoryMapperNone, NULL);
	IOMemoryMap * map = md != NULL ? md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | cache) : NULL;

	OSSafeReleaseNULL(md);
	return map != NULL ? (void *) map->getVirtualAddress() : NULL;     /* (the map is kept: never released) */
}

/*
 * Flipping's buffers and registers (gFlip), once the panel's geometry is known. Off -- frames written into the one buffer
 * as before -- unless the board names the pipe, the control path and the reservation, and the pipe is seen fetching the
 * firmware's framebuffer (so that what is written there is what this driver takes it for).
 */
void
IOMobileFramebuffer::flipStart(void)
{
	const struct hakios_board * board = hakios_board();
	size_t frame;
	unsigned count;

	fFront = 0;
	fPending = FLIP_NONE;
	fHfiFlip = false;
	fHfiFlipInitTried = false;
	fHfiCookieGen = 0;
	fHfiRetiredCount = 0;
	fStatPixSince = 0;
	bzero(fHfiInflight, sizeof(fHfiInflight));
	uint32_t desktop = 0;
	(void) PE_parse_boot_argn("venice_desktop", &desktop, sizeof(desktop));
	gVeniceHfiFlip = desktop != 0 ? 1u : 0u;
	gVeniceHfiScanout = desktop != 0 ? 1u : 0u;
	(void) PE_parse_boot_argn("venice_hfi_flip", &gVeniceHfiFlip, sizeof(gVeniceHfiFlip));
	(void) PE_parse_boot_argn("venice_hfi_scanout", &gVeniceHfiScanout, sizeof(gVeniceHfiScanout));
	(void) PE_parse_boot_argn("mfb_swap_wait_ms", &gSwapWaitMs, sizeof(gSwapWaitMs));
	if (gSwapWaitMs > SWAP_GPU_MS) {
		gSwapWaitMs = SWAP_GPU_MS;
	}
	(void) PE_parse_boot_argn("mfb_zero_stale_wait", &gZeroStaleWait, sizeof(gZeroStaleWait));
	IOLog("MiniIOMobileFramebuffer: mfb-swap39 sync (zero_stale_wait=%u swap_wait_ms=%u native_bl=%u)\n",
	    gZeroStaleWait, gSwapWaitMs, gMfbNativeBacklight);
	if (gVeniceHfiFlip != 0) {
		return;
	}
	if (!gFlip || board == NULL || board->display.scanout_pipe == 0 || board->display.ctl0 == 0 || board->display.flip_region == 0 ||
	    vinfo.v_physaddr == 0) {
		return;
	}
	/* the display block's registers have a clock only once it is turned on (the firmware takes it away: a read of the
	 * pipe without it was an SError, 205615-run.log): the panel scan's own start turns it on, as display_probe does */
	if (!hakios_display_scan_start()) {
		IOLog("MiniIOMobileFramebuffer: flipping: the display block's registers have no clock: off\n");
		return;
	}
	frame = ((size_t) fPanelHeight * fRowBytes + 0xfffff) & ~(size_t) 0xfffff;
	count = (unsigned) (board->display.flip_region / frame);
	count = count > FLIP_BUFFERS ? FLIP_BUFFERS : count;
	if (count < 2) {
		IOLog("MiniIOMobileFramebuffer: flipping: the reservation of %#x bytes holds %u frames of %zu: off\n", board->display.flip_region,
		    count, frame);
		return;
	}
	fPipeRegs = (volatile uint32_t *) mapPhysical(board->display.scanout_pipe, 0x1000, kIOMapInhibitCache);
	fCtlRegs = (volatile uint32_t *) mapPhysical(board->display.ctl0, 0x1000, kIOMapInhibitCache);
	fPipePhys = board->display.scanout_pipe;
	fCtlPhys = board->display.ctl0;
	fIntfPhys = board->display.intf;
	/* (the interface's number in CTL_INTF_FLUSH: DPU 7's interfaces 0x1000 apart from 0x34000 in the display block) */
	fIntfIndex = (board->display.intf & 0xfffff) >= 0x34000 ? ((board->display.intf & 0xfffff) - 0x34000) >> 12 : 1;
	if (fPipeRegs == NULL || fCtlRegs == NULL) {
		IOLog("MiniIOMobileFramebuffer: flipping: the pipe's or the control path's registers not mapped: off\n");
		return;
	}
	{
		hakios_mmio_watch("the scanout pipe's SRC0_ADDR", fPipePhys + SSPP_SRC0_ADDR);
		const uint32_t fetched = fPipeRegs[SSPP_SRC0_ADDR / 4];
		hakios_mmio_watch(NULL, 0);

		if (fetched != (uint32_t) vinfo.v_physaddr) {
			IOLog("MiniIOMobileFramebuffer: flipping: the pipe at %#x fetches %#x, not the framebuffer at %#llx: off\n",
			    board->display.scanout_pipe, fetched, (unsigned long long) vinfo.v_physaddr);
			return;
		}
	}
	fIntfRegs = board->display.intf != 0 ? (volatile uint32_t *) mapPhysical(board->display.intf, 0x1000, kIOMapInhibitCache) : NULL;
	fFlipPhys[0] = vinfo.v_physaddr;
	fFlipVirt[0] = fBase;
	/*
	 * The window server's frames first (scanout): the kernel's memory below 4 GB in one piece is some 25 MB by now, at the top
	 * of it -- the two buffers below took 21 MB of it, and then no piece of 5.8 MB was left for a frame of the window server's
	 * (scan3's run). Those frames are shown as they are; the buffers are for the frames drawn here, and with none of them a
	 * frame drawn here goes into the firmware's buffer: while one of the window server's is on the panel, at once, or else
	 * behind the panel's readout, as before flipping.
	 */
	unsigned scanSlots = gScanout ? MiniIOSurfaceSetScanout(fWidth, fHeight) : 0;
	/*
	 * (The rest of the firmware's reservation is not this kernel's: the first write into its second frame was an SError,
	 * 205354-run.log -- the hypervisor maps the framebuffer alone. The other buffers are this kernel's memory, in one piece
	 * each and below 4 GB, for the pipe's 32-bit address; whether the display controller may fetch from it is seen at the
	 * first flips: an underrun at the interface, and flipping is undone, the firmware's buffer shown again.)
	 */
	for (unsigned i = 1; i < count; i++) {
		fFlipMemory[i] = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache, frame, 0x00000000fffff000ULL);
		fFlipPhys[i] = fFlipMemory[i] != NULL ? fFlipMemory[i]->getPhysicalSegment(0, NULL, kIOMemoryMapperNone) : 0;
		fFlipVirt[i] = fFlipMemory[i] != NULL ? (uint8_t *) fFlipMemory[i]->getBytesNoCopy() : NULL;
		if (fFlipVirt[i] == NULL || fFlipPhys[i] == 0 || fFlipPhys[i] + frame > 0x100000000ULL) {
			IOLog("MiniIOMobileFramebuffer: flipping: no %zu KB in one piece below 4 GB for buffer %u (%#llx)%s\n", frame >> 10, i,
			    (unsigned long long) fFlipPhys[i], scanSlots != 0 ? ": the window server's frames shown as they are, and the firmware's "
			    "buffer" : ": off");
			OSSafeReleaseNULL(fFlipMemory[i]);
			fFlipVirt[i] = NULL;
			fFlipPhys[i] = 0;
			if (scanSlots == 0) {
				return;
			}
			count = i;
			break;
		}
		/* (what the panel shows now, in every buffer: what a frame does not cover stays the same whichever is shown;
		 * aligned 8-byte loads and stores alone, as the panel's memory under the hypervisor wants them) */
		for (uint32_t y = 0; y < fPanelHeight; y++) {
			const volatile uint64_t * from = (const volatile uint64_t *) (fBase + (size_t) y * fRowBytes);
			volatile uint64_t * to = (volatile uint64_t *) (fFlipVirt[i] + (size_t) y * fRowBytes);

			for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
				to[x] = from[x];
			}
		}
	}
	fFlipBytes = frame;
	fFlipBit = board->display.scanout_flush_bit;
	fFlipCount = count;
	fFront = 0;
	fPending = FLIP_NONE;
	/* the pipe's registers scanout changes, as the firmware left them (the pipe's own, which answer while it fetches; of
	 * its scaler only the switch, the one register of it that answers while it is off) */
	{
		static const uint32_t at[13] = { SSPP_SRC_SIZE, SSPP_SRC_XY, SSPP_SRC_YSTRIDE0, 0x100, 0x104, 0x108, 0x110, 0x114, 0x118,
						 0x120, 0x124, 0x128, QSEED_OP_MODE };

		for (unsigned i = 0; i < 13; i++) {
			hakios_mmio_watch("the scanout pipe (saved)", fPipePhys + at[i]);
			fPipeSaved[i] = fPipeRegs[at[i] / 4];
			hakios_mmio_watch(NULL, 0);
		}
		IOLog("MiniIOMobileFramebuffer: flipping: the pipe as the firmware left it: size %#x xy %#x stride %u, pixel extension %#x %#x "
		    "%#x, scaler %#x\n", fPipeSaved[0], fPipeSaved[1], fPipeSaved[2], fPipeSaved[3], fPipeSaved[4], fPipeSaved[5], fPipeSaved[12]);
	}
	fScanoutOK = scanSlots != 0;
	IOLog("MiniIOMobileFramebuffer: flipping: %u frames of %zu KB at %#llx %#llx %#llx, shown through the pipe at %#x (its flush bit "
	    "%u in the control path at %#x)\n", count, frame >> 10, (unsigned long long) fFlipPhys[0], (unsigned long long) fFlipPhys[1],
	    (unsigned long long) (count > 2 ? fFlipPhys[2] : 0), board->display.scanout_pipe, fFlipBit, board->display.ctl0);
	if (fIntfRegs != NULL) {
		IOLog("MiniIOMobileFramebuffer: flipping: the interface's interrupt status %#x before the first flip\n", fIntfRegs[INTF_INTR_STATUS / 4]);
		fIntfRegs[INTF_INTR_CLEAR / 4] = 1;
	}
}

/* a register of the scanout pipe written, watched for a bus that does not answer (board/adreno.c) */
void
IOMobileFramebuffer::pipeWrite(uint32_t offset, uint32_t value, const char * name)
{
	hakios_mmio_watch(name, fPipePhys + offset);
	fPipeRegs[offset / 4] = value;
	hakios_mmio_watch(NULL, 0);
}

/*
 * The pipe set to fetch S, the window server's surface (its own size and stride), and to stretch it to the panel with its
 * scaler: what Linux's dpu_plane writes for an RGB plane scaled up (_dpu_plane_setup_scaler3, dpu_hw_setup_scaler3) --
 * bilinear, the phase steps the source's size over the panel's in 21 fractional bits, the default preload, the pixel
 * extension asking for the whole source -- the scaler's switch last, as there. The registers are double-buffered: they
 * take with the address at the flush's refresh.
 */
void
IOMobileFramebuffer::pipeScaled(MiniIOSurface * s)
{
	const uint32_t w = s->info.width, h = s->info.height, stride = s->info.bytesPerRow;
	const uint32_t stepX = (uint32_t) (((uint64_t) 1 << 21) * w / fPanelWidth), stepY = (uint32_t) (((uint64_t) 1 << 21) * h / fPanelHeight);
	/* enable, Y/RGB filter bilinear (3 << 16), blend (bit 31), not a DX format (bit 14), alpha on (bit 10) filtered bilinear (1 << 29) */
	const uint32_t op = 1u | 3u << 16 | 1u << 31 | 1u << 14 | 1u << 10 | 1u << 29;

	if (fPipeScaled && w == fScaledW && h == fScaledH && stride == fScaledStride) {
		return;
	}
	for (uint32_t i = 0; i < 4; i++) {
		pipeWrite(QSEED_PHASE_INIT_Y_H + 4 * i, 0, "qseed phase init");
	}
	pipeWrite(QSEED_PHASE_STEP_Y_H, stepX, "qseed phase step y h");
	pipeWrite(QSEED_PHASE_STEP_Y_V, stepY, "qseed phase step y v");
	pipeWrite(QSEED_PHASE_STEP_UV_H, stepX, "qseed phase step uv h");
	pipeWrite(QSEED_PHASE_STEP_UV_V, stepY, "qseed phase step uv v");
	pipeWrite(QSEED_PRELOAD, 4u | 3u << 8 | 4u << 16 | 3u << 24, "qseed preload");
	pipeWrite(QSEED_SRC_SIZE_Y_RGB_A, w | h << 16, "qseed source size");
	pipeWrite(QSEED_SRC_SIZE_UV, w | h << 16, "qseed source size uv");
	pipeWrite(QSEED_DST_SIZE, fPanelWidth | fPanelHeight << 16, "qseed destination size");
	for (uint32_t c = 0; c < 3; c++) {
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c, 0, "pixel extension lr");
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c + 4, 0, "pixel extension tb");
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c + 8, h << 16 | w, "pixel extension request");
	}
	pipeWrite(SSPP_SRC_SIZE, h << 16 | w, "source size");
	pipeWrite(SSPP_SRC_XY, 0, "source xy");
	pipeWrite(SSPP_SRC_YSTRIDE0, stride, "source stride");
	pipeWrite(QSEED_OP_MODE, op, "qseed op mode");
	fPipeScaled = true;
	fScaledW = w;
	fScaledH = h;
	fScaledStride = stride;
	if (fStatScanned == 0) {
		IOLog("MiniIOMobileFramebuffer: scanout: the window server's %ux%u surfaces (stride %u) stretched to the panel by the pipe's "
		    "scaler, phase steps %#x %#x\n", w, h, stride, stepX, stepY);
	}
}

/* ...and back as the firmware left it, for a frame of this driver's own buffers: the panel's size, unscaled */
void
IOMobileFramebuffer::pipeUnscaled(void)
{
	if (!fPipeScaled) {
		return;
	}
	pipeWrite(SSPP_SRC_SIZE, fPipeSaved[0], "source size");
	pipeWrite(SSPP_SRC_XY, fPipeSaved[1], "source xy");
	pipeWrite(SSPP_SRC_YSTRIDE0, fPipeSaved[2], "source stride");
	for (uint32_t i = 0; i < 9; i++) {
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * (i / 3) + 4 * (i % 3), fPipeSaved[3 + i], "pixel extension");
	}
	pipeWrite(QSEED_OP_MODE, fPipeSaved[12], "qseed op mode");
	fPipeScaled = false;
}

/*
 * The frame flushed last taken by the panel: waited for until the flush's bit clears (the hardware clears it as the new
 * address takes, at a refresh), then what was on the panel before it leaves it -- a surface of the window server's let
 * go (its shownReading down: the GPU may draw into it again). One flip is outstanding at most, so the next frame can go
 * into any buffer but the one on the panel. With the lock held.
 */
bool
IOMobileFramebuffer::pollFlipSettle(void)
{
	MiniIOSurface * drop = NULL;

	if (fHfiFlip) {
		return false;
	}
	if (fFlipQuiescing || fFlipLock == NULL || !fGraphics || fFlipCount == 0 || fCtlRegs == NULL) {
		return false;
	}
	IOLockLock(fFlipLock);
	if (fPending != FLIP_NONE || fPendingSurface != NULL) {
		hakios_mmio_watch("ctl0 CTL_FLUSH (pollFlipSettle)", fCtlPhys + CTL_FLUSH);
		const bool taken = (fCtlRegs[CTL_FLUSH / 4] & (1u << fFlipBit)) == 0;
		hakios_mmio_watch(NULL, 0);
		if (taken) {
			if (fFrontSurface != NULL) {
				OSDecrementAtomic((volatile SInt32 *) &fFrontSurface->shownReading);
				drop = fFrontSurface;
			}
			fFront = fPending;
			fFrontSurface = fPendingSurface;
			fPending = FLIP_NONE;
			fPendingSurface = NULL;
		}
	}
	IOLockUnlock(fFlipLock);
	if (drop != NULL) {
		MiniIOSurfaceDrop(drop);
		return true;
	}
	return false;
}

void
IOMobileFramebuffer::flipSettle(void)
{
	bool pending = false;

	if (fHfiFlip) {
		return;
	}

	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockLock(fFlipLock);
		pending = fPending != FLIP_NONE || fPendingSurface != NULL;
		IOLockUnlock(fFlipLock);
	} else {
		pending = fPending != FLIP_NONE || fPendingSurface != NULL;
	}
	if (pending) {
		bool taken = false;

		for (uint32_t waited = 0; waited < 250 && !taken; waited++) {          /* (25 ms: three refreshes) */
			hakios_mmio_watch("ctl0 CTL_FLUSH (flipSettle)", fCtlPhys + CTL_FLUSH);
			taken = (fCtlRegs[CTL_FLUSH / 4] & (1u << fFlipBit)) == 0;
			hakios_mmio_watch(NULL, 0);
			if (!taken) {
				delay_for_interval(100, NSEC_PER_USEC);
			}
		}
		fStatFlushLate += !taken;
		MiniIOSurface * drop = NULL;
		if (!fFlipQuiescing && fFlipLock != NULL) {
			IOLockLock(fFlipLock);
		}
		if (fPending != FLIP_NONE || fPendingSurface != NULL) {
			if (fFrontSurface != NULL) {
				OSDecrementAtomic((volatile SInt32 *) &fFrontSurface->shownReading);
				drop = fFrontSurface;
			}
			fFront = fPending;
			fFrontSurface = fPendingSurface;
			fPending = FLIP_NONE;
			fPendingSurface = NULL;
		}
		if (!fFlipQuiescing && fFlipLock != NULL) {
			IOLockUnlock(fFlipLock);
		}
		if (drop != NULL) {
			MiniIOSurfaceDrop(drop);
		}
	}
	/* the interface starved since the last look (its underrun): counted, and in the first frames after the first flips the
	 * sign that the controller cannot fetch this kernel's memory -- flipping undone */
	hakios_mmio_watch("intf INTR_STATUS (flipSettle)", fIntfPhys + INTF_INTR_STATUS);
	const uint32_t intr = fIntfRegs != NULL ? fIntfRegs[INTF_INTR_STATUS / 4] : 0;
	hakios_mmio_watch(NULL, 0);
	if (fIntfRegs != NULL && (intr & 1) != 0) {
		fIntfRegs[INTF_INTR_CLEAR / 4] = 1;
		fStatUnderruns++;
		if (fFlipChecks < 30) {
			IOLog("MiniIOMobileFramebuffer: flipping: AN UNDERRUN after %u flips (%s on the panel): undone, the firmware's buffer shown "
			    "again\n", fFlipChecks, fFrontSurface != NULL ? "the window server's surface" : "a buffer of this driver's");
			pipeUnscaled();
			fPipeRegs[SSPP_SRC0_ADDR / 4] = (uint32_t) fFlipPhys[0];
			fCtlRegs[CTL_INTF_FLUSH / 4] = 1u << fIntfIndex;
			fCtlRegs[CTL_FLUSH / 4] = (1u << fFlipBit) | CTL_FLUSH_INTF;
			fBase = fFlipVirt[0];
			fFlipCount = 0;
			loader_screen_shown(0);
			return;
		}
	}
	fFlipChecks++;
}

/* The buffer the next frame is drawn into: not the one on the panel (flipSettle first). With the lock held. */
unsigned
IOMobileFramebuffer::flipBack(void)
{
	if (fHfiFlip) {
		if (!fFlipQuiescing && fFlipLock != NULL) {
			IOLockLock(fFlipLock);
		}
		unsigned pick = 0;
		bool found = false;
		for (unsigned i = 1; i <= fFlipCount && !found; i++) {
			const unsigned b = (fFront == FLIP_NONE ? 0 : fFront + i) % fFlipCount;
			if (b == fFront) {
				continue;
			}
			bool busy = false;
			for (unsigned s = 0; s < HFI_INFLIGHT_SLOTS; s++) {
				if (fHfiInflight[s].cookie != 0 && fHfiInflight[s].buf == (int) b) {
					busy = true;
					break;
				}
			}
			if (!busy) {
				pick = b;
				found = true;
			}
		}
		if (!found) {
			pick = (fFront == FLIP_NONE ? 0 : (fFront + 1) % fFlipCount);
		}
		if (!fFlipQuiescing && fFlipLock != NULL) {
			IOLockUnlock(fFlipLock);
		}
		return pick;
	}
	for (unsigned i = 1; i <= fFlipCount; i++) {
		const unsigned b = (fFront == FLIP_NONE ? 0 : fFront + i) % fFlipCount;

		if (b != fFront) {
			return b;
		}
	}
	return 0;
}

/* the new address into the pipe and its flush: the pipe's bit and the interface's (a video interface takes the flush at
 * its frame start: dpu_encoder_phys_vid flushes its interface with every frame, CTL_INTF_FLUSH first, then CTL_FLUSH) */
static inline void
flushAddress(volatile uint32_t * pipe, volatile uint32_t * ctl, uint32_t pipePhys, uint32_t ctlPhys, uint64_t address, uint32_t bit,
    uint32_t intf)
{
	__builtin_arm_dsb(0xf); /* (the frame in memory before the pipe is told to fetch it) */
	hakios_mmio_watch("the scanout pipe's SRC0_ADDR", pipePhys + SSPP_SRC0_ADDR);
	pipe[SSPP_SRC0_ADDR / 4] = (uint32_t) address;
	hakios_mmio_watch("ctl0 CTL_INTF_FLUSH", ctlPhys + CTL_INTF_FLUSH);
	ctl[CTL_INTF_FLUSH / 4] = 1u << intf;
	hakios_mmio_watch("ctl0 CTL_FLUSH", ctlPhys + CTL_FLUSH);
	ctl[CTL_FLUSH / 4] = (1u << bit) | CTL_FLUSH_INTF;
	__builtin_arm_dsb(0xf);
	hakios_mmio_watch(NULL, 0);
}

/*
 * Private, full-resolution, physically contiguous hold backing for non-blocking
 * 2-surface ping-pong shownReading retirement (Mode 3, default under venice_desktop=1).
 * v6b: Protected by its own leaf/hold mutex gHoldLock -> fFlipLock (decoupled from
 * presenter's fLock so 12.75 MiB holdCopy never contends with show() / getBlock()).
 */
enum { HOLD_PRIVATE = -2, HOLD_CAPACITY = 16 * 1024 * 1024 };
struct HoldBacking {
	IOBufferMemoryDescriptor * memory;
	IOLock * lock;
	uint8_t * pixels;
	uint64_t phys;
	uint32_t width, height, stride, readers;
};
static HoldBacking gHold;
struct HoldBandRead {
	bool active;
	~HoldBandRead()
	{
		if (active) {
			(void) __atomic_sub_fetch(&gHold.readers, 1u, __ATOMIC_RELEASE);
		}
	}
};
static inline bool
holdShape(uint32_t w, uint32_t h, uint32_t stride, uint64_t off, uint64_t bytes)
{
	return w != 0 && h != 0 && (uint64_t) w * 4u <= stride && (stride & 63u) == 0u &&
	    off <= bytes && (uint64_t) stride * h <= bytes - off &&
	    (uint64_t) stride * h <= HOLD_CAPACITY;
}
static void
holdAllocate(void)
{
	if (gHold.memory != NULL) {
		return;
	}
	uint32_t desktop = 0u, holdOff = 0u, mode = 3u;
	(void) PE_parse_boot_argn("venice_desktop", &desktop, sizeof(desktop));
	(void) PE_parse_boot_argn("gpu_hold_off", &holdOff, sizeof(holdOff));
	if (desktop != 1u || holdOff != 0u) {
		return;
	}
	if (PE_parse_boot_argn("gpu_retire_wait", &mode, sizeof(mode)) && mode != 0u && mode != 3u) {
		return;
	}
	IOLock * lk = IOLockAlloc();
	if (lk == NULL) {
		return;
	}
	/*
	 * Constrain gHold.phys within 36-bit physical space (< 64 GiB) and 16 KiB page alignment
	 * so venice_hfi_disp sde_s1 (CB=4, 36-bit PA limit, VENICE_SDE_SLOT_MAX_PAGES = 4096 x 4 KiB
	 * = 16 MiB with page_off == 0) always maps HOLD_PRIVATE cleanly with zero page overflow.
	 */
	IOBufferMemoryDescriptor * m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous, HOLD_CAPACITY, 0x0000000fffffc000ull);
	if (m == NULL) {
		IOLockFree(lk);
		return;
	}
	IOByteCount n = 0;
	const uint64_t pa = m->getPhysicalSegment(0, &n, kIOMemoryMapperNone);
	uint8_t * bytes = (uint8_t *) m->getBytesNoCopy();
	if (bytes == NULL || n < HOLD_CAPACITY || pa == 0 || (pa & 0xfffull) != 0 ||
	    pa > (1ull << 36) - HOLD_CAPACITY) {
		m->release();
		IOLockFree(lk);
		return;
	}
	gHold.lock = lk;
	gHold.memory = m;
	gHold.phys = pa;
	__atomic_store_n(&gHold.pixels, bytes, __ATOMIC_RELEASE);
	IOLog("VENICE-MFB-HOLD: allocated %u KiB phys=%#llx\n",
	    (unsigned) (HOLD_CAPACITY >> 10), (unsigned long long) pa);
}
static void
holdCopy(MiniIOSurface * s)
{
	MiniIOSurfaceInvalidateForCPU(s);
	const uint64_t bytes = (uint64_t) s->info.bytesPerRow * s->info.height;
	memcpy(gHold.pixels, s->kpixels + s->info.offset, (size_t) bytes);
	const uintptr_t start = (uintptr_t) gHold.pixels;
	for (uintptr_t p = start & ~(uintptr_t) 63; p < start + bytes; p += 64) {
		__asm__ volatile ("dc cvac, %0" : : "r" (p) : "memory");
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}
static inline uint64_t
holdOwner(IOMobileFramebuffer * f, MiniIOSurface * s, uint32_t mark, uint32_t expectedReads, unsigned * freeSlot)
{
	if (!f->fGraphics || !f->fHfiFlip || f->fFlipQuiescing ||
	    (f->fFrontSurface != s && f->fFrontSurface != NULL) ||
	    f->fLastShownSid != s->sid || s->client != NULL || s->clientReadOnly || s->info.planeCount != 0 ||
	    s->info.bytesPerElement != 4 || s->kpixels == NULL || s->scanoutPhys == 0 ||
	    s->info.width != f->fWidth || s->info.height != f->fHeight ||
	    !holdShape(s->info.width, s->info.height, s->info.bytesPerRow, s->info.offset, s->info.allocSize) ||
	    mark == 0 || __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) != mark ||
	    __atomic_load_n(&s->shownReading, __ATOMIC_ACQUIRE) != expectedReads ||
	    __atomic_load_n(&gHold.readers, __ATOMIC_ACQUIRE) != 0u) {
		return 0;
	}
	uint64_t seen = 0;
	*freeSlot = HFI_INFLIGHT_SLOTS;
	for (unsigned i = 0; i < HFI_INFLIGHT_SLOTS; ++i) {
		const auto & slot = f->fHfiInflight[i];
		if (slot.cookie == 0) {
			*freeSlot = i;
			continue;
		}
		if (seen != 0 || slot.surface != s || slot.buf != -1) {
			return 0;
		}
		seen = slot.cookie;
	}
	return *freeSlot == HFI_INFLIGHT_SLOTS ? 0 : seen;
}
/*
 * No GPU lock, raw client pointer or handle is passed across driver boundaries.
 * Result: 0 contention, 1 not sole front, 2 owner changed, 3 submitted, 4 unavailable.
 */
extern "C" unsigned hakios_mfb_preserve_active(uint32_t sid, uint32_t mark);
extern "C" unsigned
hakios_mfb_preserve_active(uint32_t sid, uint32_t mark)
{
	IOMobileFramebuffer * f = gFlipping;
	if (sid == 0 || mark == 0 || f == NULL || __atomic_load_n(&gHold.pixels, __ATOMIC_ACQUIRE) == NULL ||
	    gHold.lock == NULL || f->fFlipQuiescing || f->fFlipLock == NULL) {
		return 4u;
	}
	if (!IOLockTryLock(gHold.lock)) {
		return 0u;
	}
    // Negative fast path. Retain the same gHold.lock -> fFlipLock order.
    // No surface lookup or dereference under fFlipLock. The full checks after
    // the reference is acquired still handle a change between the snapshots.
    if ((gMfbGuard & 1u)!=0u) {
        IOLockLock(f->fFlipLock);
        const unsigned reject=holdPreflight(sid,f->fLastShownSid,f->fFrontSurface,f->fHfiInflight);
        IOLockUnlock(f->fFlipLock);
        (void)__atomic_add_fetch(&gGuardChecks,1u,__ATOMIC_RELAXED);
        if (reject) {
            (void)__atomic_add_fetch(reject==1u?&gGuardMiss:&gGuardSlots,1u,__ATOMIC_RELAXED);
            (void)__atomic_add_fetch(&gDepthHoldReason[reject==1u?0u:4u],1u,__ATOMIC_RELAXED);
            IOLockUnlock(gHold.lock);
            return 1u;
        }
    }
	MiniIOSurface * s = MiniIOSurfaceCopy(sid);
	if (s == NULL) {
		IOLockUnlock(gHold.lock);
		return 1u;
	}
	unsigned slot = HFI_INFLIGHT_SLOTS, status = 1u;
	IOLockLock(f->fFlipLock);
	const uint64_t owner = holdOwner(f, s, mark, 1u, &slot);
    if (!owner && gMfbDepthMode==2u) {
        const unsigned reason = pressureReason((f->fFrontSurface && f->fFrontSurface!=s) || f->fLastShownSid!=s->sid,
            __atomic_load_n(&s->shownReading,__ATOMIC_ACQUIRE)!=1u,
            __atomic_load_n(&s->drawn,__ATOMIC_ACQUIRE)!=mark,
            __atomic_load_n(&gHold.readers,__ATOMIC_ACQUIRE)!=0u);
        (void)__atomic_add_fetch(&gDepthHoldReason[reason],1u,__ATOMIC_RELAXED);
    }
	if (owner != 0) {
		OSIncrementAtomic((volatile SInt32 *) &s->shownReading);
	}
	IOLockUnlock(f->fFlipLock);
	if (owner != 0) {
		/* Temporary read lease protects the CPU copy only; scanout's own lease retires via hfiRetire. */
		holdCopy(s);
		uint64_t cookie = 0;
		IOLockLock(f->fFlipLock);
		if (holdOwner(f, s, mark, 2u, &slot) == owner) {
			cookie = ++f->fHfiCookieGen;
			while (cookie == 0 || cookie == owner) {
				cookie = ++f->fHfiCookieGen;
			}
			gHold.width = s->info.width;
			gHold.height = s->info.height;
			gHold.stride = s->info.bytesPerRow;
			f->fHfiInflight[slot].cookie = cookie;
			f->fHfiInflight[slot].buf = HOLD_PRIVATE;
			f->fHfiInflight[slot].surface = NULL;
		}
		OSDecrementAtomic((volatile SInt32 *) &s->shownReading);
		IOLockUnlock(f->fFlipLock);
		status = 2u;
		if (cookie != 0) {
			hakios_display_present_ex(gHold.phys, gHold.width, gHold.height, gHold.stride,
			    f->fPanelWidth, f->fPanelHeight, cookie);
			status = 3u;
		}
	}
	MiniIOSurfaceDrop(s);
	IOLockUnlock(gHold.lock);
	return status;
}

void
IOMobileFramebuffer::hfiRetireThunk(uint64_t retired_cookie, uint64_t active_cookie, int rc, void * ctx)
{
	IOMobileFramebuffer * self = (IOMobileFramebuffer *) ctx;
	if (self != NULL) {
		self->hfiRetire(retired_cookie, active_cookie, rc);
	}
}

void
IOMobileFramebuffer::hfiRetire(uint64_t retired_cookie, uint64_t active_cookie, int rc)
{
	(void) rc;
	MiniIOSurface * drop = NULL;

	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockLock(fFlipLock);
	}
	if (retired_cookie != 0) {
		for (unsigned s = 0; s < HFI_INFLIGHT_SLOTS; s++) {
			if (fHfiInflight[s].cookie == retired_cookie) {
				drop = fHfiInflight[s].surface;
				if (drop != NULL && fFrontSurface == drop) {
					fFrontSurface = NULL;
				}
				fHfiInflight[s].cookie = 0;
				fHfiInflight[s].buf = -1;
				fHfiInflight[s].surface = NULL;
				fHfiRetiredCount++;
				break;
			}
		}
	}
	if (active_cookie != 0) {
		for (unsigned s = 0; s < HFI_INFLIGHT_SLOTS; s++) {
			if (fHfiInflight[s].cookie == active_cookie) {
				fFront = fHfiInflight[s].buf >= 0 ? (unsigned) fHfiInflight[s].buf : FLIP_NONE;
				fFrontSurface = fHfiInflight[s].surface;
				if (fHfiInflight[s].buf == HOLD_PRIVATE && drop != NULL && fLastShownSid == drop->sid) {
					fLastShownSid = 0;
					fLastShownPhys = gHold.phys;
				}
				break;
			}
		}
	}
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockUnlock(fFlipLock);
	}
	if (drop != NULL) {
		OSDecrementAtomic((volatile SInt32 *) &drop->shownReading);
		if (!fFlipQuiescing) {
			HakiosGPUScanoutEvent(SHOWN_RELEASE);
		}
		MiniIOSurfaceDrop(drop);
	}
}

/* BUFFER, drawn, to the panel at the next refresh */
void
IOMobileFramebuffer::hfiFlipLazyStart(void)
{
	if (fFlipLock == NULL) {
		return;
	}
	IOLockLock(fFlipLock);
	if (fHfiFlipInitTried) {
		IOLockUnlock(fFlipLock);
		return;
	}
	fHfiFlipInitTried = true;
	IOLockUnlock(fFlipLock);

	if (gVeniceHfiFlip == 0 || vinfo.v_physaddr == 0 || hakios_display_hfi_flip_ready() == 0) {
		return;
	}
	size_t frame = ((size_t) fPanelHeight * fRowBytes + 0xfffff) & ~(size_t) 0xfffff;
	fFlipPhys[0] = vinfo.v_physaddr;
	fFlipVirt[0] = fBase;
	unsigned count = 1;
	for (unsigned i = 1; i < FLIP_BUFFERS; i++) {
		IOBufferMemoryDescriptor * mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous, frame, 0);
		uint64_t phys = mem != NULL ? mem->getPhysicalSegment(0, NULL, kIOMemoryMapperNone) : 0;
		uint8_t * virt = mem != NULL ? (uint8_t *) mem->getBytesNoCopy() : NULL;
		if (virt == NULL || phys == 0 || phys + frame > 0x0001000000000000ULL) {
			OSSafeReleaseNULL(mem);
			break;
		}
		const uintptr_t start = (uintptr_t) virt;
		const uintptr_t end = start + frame;
		for (uintptr_t line = start & ~(uintptr_t) 63; line < end; line += 64) {
			__asm__ volatile ("dc cvac, %0" : : "r" (line) : "memory");
		}
		__asm__ volatile ("dsb sy" ::: "memory");
		fFlipMemory[i] = mem;
		fFlipPhys[i] = phys;
		fFlipVirt[i] = virt;
		count++;
	}
	if (count >= 2) {
		unsigned scanSlots = gVeniceHfiScanout != 0 ? MiniIOSurfaceSetScanout64(fWidth, fHeight) : 0;
		if (scanSlots != 0) {
			holdAllocate();
		}
		IOLockLock(fFlipLock);
		fHfiFlip = true;
		fFlipBytes = frame;
		fFlipCount = count;
		fFront = 0;
		fPending = FLIP_NONE;
		fScanoutOK = (scanSlots != 0);
		gFlipping = this;
		IOLockUnlock(fFlipLock);
		hakios_display_set_retire_cb(hfiRetireThunk, this);
		if (scanSlots != 0) {
			HakiosGPUScanoutEvent(SHOWN_ONLINE);
		}
		IOLog("VENICE-MFB-HFIFLIP: frames=%u scan_slots=%u phys=(%#llx,%#llx,%#llx)\n",
		    count, scanSlots, (unsigned long long) fFlipPhys[0],
		    (unsigned long long) fFlipPhys[1],
		    (unsigned long long) (count > 2 ? fFlipPhys[2] : 0));
		return;
	}
	for (unsigned i = 1; i < FLIP_BUFFERS; i++) {
		OSSafeReleaseNULL(fFlipMemory[i]);
		fFlipVirt[i] = NULL;
		fFlipPhys[i] = 0;
	}
	IOLog("VENICE-MFB-HFIFLIP: failed to allocate >=2 buffers, falling back to single FB\n");
}

void
IOMobileFramebuffer::sampleScanoutPixels(const uint8_t * pixels, uint32_t w, uint32_t h, uint32_t rowBytes, uint64_t addr, const char * kind, bool invalidate)
{
	if (pixels == NULL || w == 0 || h == 0 || rowBytes < w * 4u) {
		return;
	}
	uint64_t now = mach_absolute_time();
	uint64_t nanos = 0;
	if (fStatPixSince != 0) {
		absolutetime_to_nanoseconds(now - fStatPixSince, &nanos);
		if (nanos < 5 * NSEC_PER_SEC) {
			return;
		}
	}
	fStatPixSince = now;
	/* Sample a 16x32 grid (512 points) inside active scanout DRAM to verify non-black, full-color output. */
	const uint32_t cols = 16u;
	const uint32_t rows = 32u;
	uint32_t total = 0, rgb_nz = 0, color_nz = 0, bright_nz = 0;
	uint32_t first_nz = 0, center_px = 0;
	uint32_t hash = 2166136261u;
	for (uint32_t gy = 0; gy < rows; gy++) {
		uint32_t y = (uint32_t) (((uint64_t) (gy * 2u + 1u) * h) / (rows * 2u));
		const uint8_t * row = pixels + (size_t) y * rowBytes;
		for (uint32_t gx = 0; gx < cols; gx++) {
			uint32_t x = (uint32_t) (((uint64_t) (gx * 2u + 1u) * w) / (cols * 2u));
			const uint8_t * pxp = row + (size_t) x * 4u;
			if (invalidate) {
				__asm__ volatile ("dc civac, %0\n\tdsb sy" : : "r" ((uintptr_t) pxp & ~(uintptr_t) 63) : "memory");
			}
			uint32_t px = 0;
			memcpy(&px, pxp, 4);
			uint32_t b = px & 0xffu;
			uint32_t g = (px >> 8) & 0xffu;
			uint32_t r = (px >> 16) & 0xffu;
			uint32_t rgb = px & 0x00ffffffu;
			if (rgb != 0) {
				rgb_nz++;
				if (first_nz == 0) {
					first_nz = px;
				}
			}
			if (r != g || g != b) {
				color_nz++;
			}
			if (r > 16u || g > 16u || b > 16u) {
				bright_nz++;
			}
			if (gy == rows / 2u && gx == cols / 2u) {
				center_px = px;
			}
			hash = (hash ^ px) * 16777619u;
			total++;
		}
	}
	IOLog("VENICE-MFB-PIX: src=%s pa=%#llx sz=%ux%u(r=%u) n=%u rgb_nz=%u color_nz=%u bright_nz=%u center=0x%08x first=0x%08x h=0x%08x\n",
	    kind, (unsigned long long) addr, w, h, rowBytes, total, rgb_nz, color_nz, bright_nz, center_px, first_nz, hash);
}

/* True transfers the sole snapshot reservation to the caller. It must
 * synchronously drain that reservation on this same presenter invocation. */
static bool
mfbSnapHeldSurface(const uint8_t * pixels, uint32_t w, uint32_t h, uint32_t rowBytes, uint64_t addr, const char * kind, bool invalidate,
    uint32_t flips, MiniIOSurface * held)
{
	if (mfbSnapEnabled() == 0u || kind == NULL || strcmp(kind, "surf") != 0) {
		return false;
	}
	if (pixels == NULL || w == 0u || h == 0u || rowBytes < w * 4u) {
		return false;
	}
	uint32_t expect = 0u;
	if (!__atomic_compare_exchange_n(&gMfbSnapBusy, &expect, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return false;
	}
	struct mfb_snap_frozen * const s = &gMfbSnapFrozen;
	uint64_t nowNs = 0ULL;
	absolutetime_to_nanoseconds(mach_absolute_time(), &nowNs);
	const uint32_t emitted = __atomic_load_n(&gMfbSnapEmitted, __ATOMIC_ACQUIRE);
	if (!mfb_snap_time_ready(emitted, gMfbSnapMax, gMfbSnapLastNs, nowNs)) {
		__atomic_store_n(&gMfbSnapBusy, 0u, __ATOMIC_RELEASE);
		return false;
	}
	mfb_snap_capture_bgra(pixels, w, h, rowBytes, invalidate, gMfbSnapBuf, &s->overview);
	if (emitted == 0u && s->overview.color_nz < MFB_SNAP_MIN_COLOR_NZ) {
		__atomic_store_n(&gMfbSnapBusy, 0u, __ATOMIC_RELEASE);
		return false;
	}
	s->seq = __atomic_fetch_add(&gMfbSnapSeq, 1u, __ATOMIC_ACQ_REL) + 1u;
	s->beat = (uint32_t)(nowNs / MFB_SNAP_SEC_NS);
	s->flips = flips;
	s->address = addr;
	s->width = w;
	s->height = h;
	s->submitted = false;
	s->has_join = false;
	s->has_crop = gMfbSnapCrop != 0u &&
	    mfb_snap_resolve_crop(w, h, gMfbSnapCropX, gMfbSnapCropY, &s->cx, &s->cy);
	if (s->has_crop) {
		const uint32_t cseq = MFB_SNAP_CROP_SEQ_BASE + s->seq;
		s->has_join = held != NULL && mfb_join_eligible(cseq, w, h, s->cx, s->cy);
		if (s->has_join) {
			absolutetime_to_nanoseconds(mach_absolute_time(), &s->crop_ns);
			mfb_join_read(held->kbase, held->sid, &held->drawn, &s->before);
		}
		mfb_snap_capture_crop_bgra(pixels, w, h, rowBytes, s->cx, s->cy, invalidate,
		    gMfbSnapCropBuf, &s->crop);
		if (s->has_join) {
			__atomic_thread_fence(__ATOMIC_ACQ_REL);
			static struct mfb_join_token after;
			mfb_join_read(held->kbase, held->sid, &held->drawn, &after);
			s->stable = mfb_join_stable(&s->before, &after) && MiniIOSurfaceScanoutAddress(held) == addr;
		}
	}
	uint64_t endNs = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &endNs);
	s->capture_us = (endNs - nowNs) / NSEC_PER_USEC;
	gMfbSnapLastNs = nowNs;
	__atomic_store_n(&gMfbSnapEmitted, emitted + 1u, __ATOMIC_RELEASE);
	return true;
}

static void
mfbSnapDrain(void)
{
	const uint64_t begin = mach_absolute_time();
	mfb_snap_emit_frozen(&gMfbSnapFrozen, gMfbSnapBuf, gMfbSnapCropBuf,
	    gMfbSnapLine, sizeof(gMfbSnapLine), gMfbSnapB64, sizeof(gMfbSnapB64), mfbSnapEmitLine, NULL);
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - begin, &ns);
	(void)snprintf(gMfbSnapLine, sizeof(gMfbSnapLine),
	    "VENICE-FBSNAP-COST: seq=%u capture_us=%llu emit_us=%llu submitted=%u\n",
	    gMfbSnapFrozen.seq, (unsigned long long)gMfbSnapFrozen.capture_us,
	    (unsigned long long)(ns / NSEC_PER_USEC), gMfbSnapFrozen.submitted ? 1u : 0u);
	mfbSnapEmitLine(gMfbSnapLine, NULL);
	__atomic_store_n(&gMfbSnapBusy, 0u, __ATOMIC_RELEASE);
}

void
IOMobileFramebuffer::maybeSnapScanoutSurface(const uint8_t * pixels, uint32_t w, uint32_t h, uint32_t rowBytes, uint64_t addr, const char * kind, bool invalidate)
{
	if (mfbSnapHeldSurface(pixels, w, h, rowBytes, addr, kind, invalidate, fStatFlips, NULL)) {
		mfbSnapDrain();
	}
}

void
IOMobileFramebuffer::flipShow(unsigned buffer)
{
	if (fHfiFlip) {
		if (buffer != 0 && buffer < fFlipCount && fFlipVirt[buffer] != NULL) {
			const uintptr_t start = (uintptr_t) fFlipVirt[buffer];
			const uintptr_t end = start + (size_t) fPanelHeight * fRowBytes;
			for (uintptr_t line = start & ~(uintptr_t) 63; line < end; line += 64) {
				__asm__ volatile ("dc cvac, %0" : : "r" (line) : "memory");
			}
			__asm__ volatile ("dsb sy" ::: "memory");
			sampleScanoutPixels(fFlipVirt[buffer], fPanelWidth, fPanelHeight, fRowBytes, fFlipPhys[buffer], "buf", false);
		}
		if (!fFlipQuiescing && fFlipLock != NULL) {
			IOLockLock(fFlipLock);
		}
		fLastShownSid = 0;
		fLastShownPhys = fFlipPhys[buffer];
		uint64_t cookie = ++fHfiCookieGen;
		if (cookie == 0) {
			cookie = ++fHfiCookieGen;
		}
		unsigned slot = HFI_INFLIGHT_SLOTS;
		for (unsigned s = 0; s < HFI_INFLIGHT_SLOTS; s++) {
			if (fHfiInflight[s].cookie == 0) {
				slot = s;
				break;
			}
		}
		if (slot < HFI_INFLIGHT_SLOTS) {
			fHfiInflight[slot].cookie = cookie;
			fHfiInflight[slot].buf = (int) buffer;
			fHfiInflight[slot].surface = NULL;
		} else {
			cookie = 0;
		}
		if (!fFlipQuiescing && fFlipLock != NULL) {
			IOLockUnlock(fFlipLock);
		}
		hakios_display_present_ex(fFlipPhys[buffer], fPanelWidth, fPanelHeight, fRowBytes,
		    fPanelWidth, fPanelHeight, cookie);
		fStatFlips++;
		loader_screen_shown(fFlipPhys[buffer]);
		return;
	}
	pipeUnscaled();
	flushAddress(fPipeRegs, fCtlRegs, fPipePhys, fCtlPhys, fFlipPhys[buffer], fFlipBit, fIntfIndex);
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockLock(fFlipLock);
	}
	fPending = buffer;
	fPendingSurface = NULL;
	fLastShownSid = 0;
	fLastShownPhys = fFlipPhys[buffer];
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockUnlock(fFlipLock);
	}
	fStatFlips++;
	loader_screen_shown(fFlipPhys[buffer]);
}

/* the window server's surface S itself (at ADDRESS) to the panel at the next refresh, stretched by the pipe: held, and its
 * shownReading up, until another frame has taken its place on the panel (flipSettle) */
bool
IOMobileFramebuffer::flipShowAndCapture(MiniIOSurface * s, uint64_t address)
{
	MiniIOSurface * held = MiniIOSurfaceCopy(s->sid);

	if (held == NULL) {
		return false;
	}
	OSIncrementAtomic((volatile SInt32 *) &held->shownReading);
	if (fHfiFlip) {
		bool captured = false;
		MiniIOSurfaceCleanForScanout(held);
		if (held->kpixels != NULL && held->info.offset < held->info.allocSize &&
		    (uint64_t) held->info.bytesPerRow * (uint64_t) held->info.height <=
		    (uint64_t) held->info.allocSize - (uint64_t) held->info.offset) {
			const uint8_t * pixels = (const uint8_t *) held->kpixels + held->info.offset;
			sampleScanoutPixels(pixels,
			    held->info.width, held->info.height, held->info.bytesPerRow, address, "surf", true);
			captured = mfbSnapHeldSurface(pixels,
			    held->info.width, held->info.height, held->info.bytesPerRow, address, "surf", true, fStatFlips, held);
		}
		if (!fFlipQuiescing && fFlipLock != NULL) {
			IOLockLock(fFlipLock);
		}
		fLastShownSid = held->sid;
		fLastShownPhys = address;
		uint64_t cookie = ++fHfiCookieGen;
		if (cookie == 0) {
			cookie = ++fHfiCookieGen;
		}
		unsigned slot = HFI_INFLIGHT_SLOTS;
		for (unsigned i = 0; i < HFI_INFLIGHT_SLOTS; i++) {
			if (fHfiInflight[i].cookie == 0) {
				slot = i;
				break;
			}
		}
		if (slot < HFI_INFLIGHT_SLOTS) {
			fHfiInflight[slot].cookie = cookie;
			fHfiInflight[slot].buf = -1;
			fHfiInflight[slot].surface = held;
			if (!fFlipQuiescing && fFlipLock != NULL) {
				IOLockUnlock(fFlipLock);
			}
			hakios_display_present_ex(address, held->info.width, held->info.height,
			    held->info.bytesPerRow, fPanelWidth, fPanelHeight, cookie);
			fStatFlips++;
			fStatScanned++;
			loader_screen_shown_frame(address, held->info.width, held->info.height, held->info.bytesPerRow);
			if (captured) {
				gMfbSnapFrozen.submitted = true;
			}
			return captured;
		}
		if (!fFlipQuiescing && fFlipLock != NULL) {
			IOLockUnlock(fFlipLock);
		}
		OSDecrementAtomic((volatile SInt32 *) &held->shownReading);
		if (fHfiFlip && !fFlipQuiescing) {
			HakiosGPUScanoutEvent(SHOWN_RELEASE);
		}
		MiniIOSurfaceDrop(held);
		return captured;
	}
	pipeScaled(held);
	flushAddress(fPipeRegs, fCtlRegs, fPipePhys, fCtlPhys, address, fFlipBit, fIntfIndex);
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockLock(fFlipLock);
	}
	fPending = FLIP_NONE;
	fPendingSurface = held;
	fLastShownSid = held->sid;
	fLastShownPhys = address;
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockUnlock(fFlipLock);
	}
	fStatFlips++;
	fStatScanned++;
	/* (the loader's screenshot is of this surface then, at its own size: "oem screenshot") */
	loader_screen_shown_frame(address, s->info.width, s->info.height, s->info.bytesPerRow);
	return false;
}

void
IOMobileFramebuffer::flipShowSurface(MiniIOSurface * s, uint64_t address)
{
	if (flipShowAndCapture(s, address)) {
		mfbSnapDrain();
	}
}

/*
 * Whether this swap's frame can be shown as it is: the one layer, at the bottom, a surface of the window server's made in
 * one piece for the controller (BGRA, its whole picture over the whole display), and nothing that reads the frame as
 * drawn here (a recording, fb_diff; a video's layer of two planes is one more layer). Its address, or NULL.
 */
MiniIOSurface *
IOMobileFramebuffer::scanoutOf(const uint8_t * swap, MiniIOSurface ** surfaces, uint64_t * address)
{
	MiniIOSurface * s = surfaces[0];
	int32_t src[4], dst[4];

	if (!fScanoutOK || fRecBase != NULL || fDiff || s == NULL || swapWord(swap, SWAP_SURFACE(0)) == 0) {
		return NULL;
	}
	if (fHfiFlip && hakios_display_hfi_scale_ready() == 0) {
		return NULL;
	}
	for (unsigned layer = 1; layer < SWAP_LAYERS; layer++) {
		if (swapWord(swap, SWAP_SURFACE(layer)) != 0) {
			return NULL;
		}
	}
	if (s->info.bytesPerElement != 4 || s->info.planeCount != 0) {
		return NULL;
	}
	memcpy(src, swap + SWAP_SOURCE(0), sizeof(src));
	memcpy(dst, swap + SWAP_DEST(0), sizeof(dst));
	if (!((src[2] <= 0 || src[3] <= 0) || (src[0] == 0 && src[1] == 0 && src[2] == (int32_t) s->info.width && src[3] == (int32_t) s->info.height)) ||
	    !((dst[2] <= 0 || dst[3] <= 0) || (dst[0] == 0 && dst[1] == 0 && dst[2] == (int32_t) fWidth && dst[3] == (int32_t) fHeight))) {
		return NULL;
	}
	*address = MiniIOSurfaceScanoutAddress(s);
	return *address != 0 && (*address & 63) == 0 ? s : NULL;
}

/* Before the kernel gives the phone back to the loader: the frame on the panel put into the firmware's buffer, which is
 * shown again -- the loader and the UEFI draw into that one (loader_return.c) */
void
IOMobileFramebuffer::flipQuiesce(void)
{
	MiniIOSurface * surface;
	unsigned shown;

	if (fFlipCount == 0) {
		return;
	}
	fFlipQuiescing = true;
	if (fHfiFlip) {
		HakiosGPUScanoutEvent(SHOWN_STOP); /* atomic only, never a wake or lock */
		hakios_display_set_retire_cb(NULL, NULL);
		surface = fFrontSurface;
		shown = fFront;
		if (surface != NULL) {
			int32_t whole[4] = { 0, 0, 0, 0 };
			fBase = fFlipVirt[0];
			fThreads = 1;
			drawLayer(surface, whole, whole, false, 0);
		} else if (shown != 0 && shown != FLIP_NONE && shown < fFlipCount && fFlipVirt[shown] != NULL) {
			for (uint32_t y = 0; y < fPanelHeight; y++) {
				const volatile uint64_t * from = (const volatile uint64_t *) (fFlipVirt[shown] + (size_t) y * fRowBytes);
				volatile uint64_t * to = (volatile uint64_t *) (fFlipVirt[0] + (size_t) y * fRowBytes);
				for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
					to[x] = from[x];
				}
			}
		} else if (fLastShownPhys != 0 && fLastShownPhys == gHold.phys && gHold.pixels != NULL &&
		    gHold.width != 0 && gHold.height != 0 && gHold.stride >= gHold.width * 4u) {
			for (uint32_t y = 0; y < fPanelHeight; y++) {
				const uint32_t sy = (uint32_t) (((uint64_t) y * gHold.height) / fPanelHeight);
				const uint32_t * from = (const uint32_t *) (gHold.pixels + (size_t) sy * gHold.stride);
				volatile uint32_t * to = (volatile uint32_t *) (fFlipVirt[0] + (size_t) y * fRowBytes);
				for (uint32_t x = 0; x < fPanelWidth; x++) {
					const uint32_t sx = (uint32_t) (((uint64_t) x * gHold.width) / fPanelWidth);
					to[x] = from[sx];
				}
			}
		}
		hakios_display_present(vinfo.v_physaddr, fPanelWidth, fPanelHeight, fRowBytes);
		for (unsigned s = 0; s < HFI_INFLIGHT_SLOTS; s++) {
			MiniIOSurface * drop = fHfiInflight[s].surface;
			fHfiInflight[s].cookie = 0;
			fHfiInflight[s].buf = -1;
			fHfiInflight[s].surface = NULL;
			if (drop != NULL) {
				OSDecrementAtomic((volatile SInt32 *) &drop->shownReading);
				MiniIOSurfaceDrop(drop);
			}
		}
		fFront = 0;
		fFrontSurface = NULL;
		fBase = fFlipVirt[0];
		fFlipCount = 0;
		fHfiFlip = false;
		loader_screen_shown(0);
		return;
	}
	surface = fPendingSurface != NULL ? fPendingSurface : fPending == FLIP_NONE ? fFrontSurface : NULL;
	shown = fPending != FLIP_NONE ? fPending : fFront;
	if (surface != NULL) {
		/* (the window server's surface on the panel: drawn into the firmware's buffer, scaled, as a frame was before) */
		int32_t whole[4] = { 0, 0, 0, 0 };

		fBase = fFlipVirt[0];
		/*
		 * by this thread alone: the other processors are stopped by now and nothing may wait here (preemption is off) --
		 * handed out to the helpers, the rows waited on a lock, and the end of every run that the clock ended
		 * (loader_return_after, two hours) was a panic, "Attempt to take mutex with preemption disabled", and a hung phone
		 */
		fThreads = 1;
		drawLayer(surface, whole, whole, false, 0);
	} else if (shown != 0 && shown != FLIP_NONE) {
		for (uint32_t y = 0; y < fPanelHeight; y++) {
			const volatile uint64_t * from = (const volatile uint64_t *) (fFlipVirt[shown] + (size_t) y * fRowBytes);
			volatile uint64_t * to = (volatile uint64_t *) (fFlipVirt[0] + (size_t) y * fRowBytes);

			for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
				to[x] = from[x];
			}
		}
	}
	flipShow(0);
	fBase = fFlipVirt[0];
	fFlipCount = 0;
	loader_screen_shown(0);
}

extern "C" void
hakios_display_poll_settle(void)
{
	if (gFlipping != NULL) {
		gFlipping->pollFlipSettle();
	}
}

extern "C" void
hakios_display_quiesce(void)
{
	if (gFlipping != NULL) {
		gFlipping->flipQuiesce();
	}
}

extern "C" int
hakios_mfb_copy_screen_band(struct hakios_fb_band_req * req)
{
	if (!hakios_fb_band_validate_req(req)) {
		return EINVAL;
	}
	IOMobileFramebuffer * fb = gFlipping;
	if (fb == NULL) {
		return ENODEV;
	}
	return fb->copyScreenBand(req);
}

int
IOMobileFramebuffer::copyScreenBand(struct hakios_fb_band_req * req)
{
	uint32_t sid = 0;
	uint64_t phys = 0;
	uint32_t swaps = 0;
	unsigned frontBuf = 0;
	uint32_t fbW = 0;
	uint32_t fbH = 0;
	uint32_t fbStride = 0;
	const uint8_t * fbVirt = NULL;
	uint64_t fbPhys = 0;
	size_t fbBytes = 0;

	if (fFlipQuiescing) {
		return EBUSY;
	}
	if (fFlipLock != NULL) {
		IOLockLock(fFlipLock);
	}
	if (fFlipQuiescing) {
		if (fFlipLock != NULL) {
			IOLockUnlock(fFlipLock);
		}
		return EBUSY;
	}
	sid = fLastShownSid;
	phys = fLastShownPhys;
	swaps = fStatFlips;
	frontBuf = (fFront != FLIP_NONE && fFront < FLIP_BUFFERS) ? fFront : 0;
	fbW = fPanelWidth;
	fbH = fPanelHeight;
	fbStride = fRowBytes;
	fbVirt = fFlipVirt[frontBuf];
	fbPhys = fFlipPhys[frontBuf];
	fbBytes = fFlipBytes;
	HoldBandRead pinned{false};
	if (sid == 0 && phys != 0 && phys == gHold.phys && gHold.pixels != NULL) {
		(void) __atomic_add_fetch(&gHold.readers, 1u, __ATOMIC_ACQUIRE);
		pinned.active = true;
		fbW = gHold.width;
		fbH = gHold.height;
		fbStride = gHold.stride;
		fbVirt = gHold.pixels;
		fbPhys = 0; /* keep private hold physical address unexposed */
		fbBytes = HOLD_CAPACITY;
	}
	if (fFlipLock != NULL) {
		IOLockUnlock(fFlipLock);
	}

	const uint8_t * srcBase = NULL;
	uint32_t w = 0;
	uint32_t h = 0;
	uint32_t srcStride = 0;
	bool needInval = false;
	MiniIOSurface * surf = NULL;

	if (sid != 0) {
		surf = MiniIOSurfaceCopy(sid);
		if (surf != NULL && surf->kpixels != NULL &&
		    hakios_fb_band_validate_src(surf->info.width, surf->info.height,
		        surf->info.bytesPerRow, surf->info.offset, surf->info.allocSize)) {
			srcBase = (const uint8_t *) surf->kpixels + surf->info.offset;
			w = surf->info.width;
			h = surf->info.height;
			srcStride = surf->info.bytesPerRow;
			needInval = true;
		} else {
			if (surf != NULL) {
				MiniIOSurfaceDrop(surf);
				surf = NULL;
			}
			sid = 0;
			phys = fbPhys;
		}
	}
	if (srcBase == NULL) {
		if (fbVirt == NULL || !hakios_fb_band_validate_src(fbW, fbH, fbStride, 0, fbBytes)) {
			return ENODEV;
		}
		srcBase = fbVirt;
		w = fbW;
		h = fbH;
		srcStride = fbStride;
		sid = 0;
		phys = fbPhys;
		needInval = false;
	}

	uint32_t cols = 0;
	uint32_t nRows = 0;
	if (!hakios_fb_band_resolve_roi(req, w, h, &cols, &nRows)) {
		if (surf != NULL) {
			MiniIOSurfaceDrop(surf);
		}
		return EINVAL;
	}

	const size_t rowBytes = (size_t) cols * 4u;
	for (uint32_t r = 0; r < nRows; r++) {
		const uint8_t * rowPtr = srcBase + (size_t) (req->y_start + r) * srcStride +
		    (size_t) req->x_start * 4u;
		if (needInval) {
			hakios_fb_inval_poc_range(rowPtr, rowBytes);
		}
		int err = copyout(rowPtr, (user_addr_t) (req->dst_uaddr + (uint64_t) r * rowBytes), rowBytes);
		if (err != 0) {
			if (surf != NULL) {
				MiniIOSurfaceDrop(surf);
			}
			return err;
		}
	}
	req->out_w = w;
	req->out_h = h;
	req->out_stride = (uint32_t) rowBytes;
	req->out_rows = nRows;
	req->out_sid = sid;
	req->out_swaps = swaps;
	req->out_phys = phys;
	if (surf != NULL) {
		MiniIOSurfaceDrop(surf);
	}
	return 0;
}

void
IOMobileFramebuffer::record(MiniIOSurface * s)
{
	struct rec_header * header = (struct rec_header *) fRecBase;
	uint64_t now = mach_absolute_time(), since_first, since_start = 0, frame_size;
	struct rec_frame * frame;
	uint8_t * to;

	if (fFirstFrame == 0) {
		fFirstFrame = now;
	}
	if (fRecBase == NULL || fRecDone || s->info.width < fWidth || s->info.height < fHeight) {
		return;
	}
	absolutetime_to_nanoseconds(now - fFirstFrame, &since_first);
	if (since_first < (uint64_t) gRecStart * NSEC_PER_SEC) {
		return;
	}
	if (fRecFirst == 0) {
		uint64_t began;

		fRecFirst = now;
		absolutetime_to_nanoseconds(now, &began);
		header->began = began;
		IOLog("MiniIOMobileFramebuffer: the recording begins at %llu.%03llu s of the kernel's time (mach_absolute_time)\n",
		    began / NSEC_PER_SEC, began / NSEC_PER_MSEC % 1000);
	}
	absolutetime_to_nanoseconds(now - fRecFirst, &since_start);
	frame_size = sizeof(*frame) + (uint64_t) header->width * header->height * 3;
	if (since_start > (uint64_t) gRecSeconds * NSEC_PER_SEC || (fRecUsed + frame_size > fRecSize && !gRecRing)) {
		fRecDone = true;
		IOLog("MiniIOMobileFramebuffer: recording finished: %u frames, %llu MB\n", header->frames, fRecUsed >> 20);
		return;
	}
	if (fRecUsed + frame_size > fRecSize) {
		/* (rec_ring) round again: over the oldest, which is the next one */
		fRecUsed = sizeof(*header);
		fRecWrapped = true;
	}
	frame = (struct rec_frame *) (fRecBase + fRecUsed);
	/*
	 * The surface it came from and the low bits of its last GPU submission ride in the time's top bits -- a run is far
	 * shorter than 2^40 ns -- for telling which buffer a frame that flickers was: tools/recording.py writes them to tags.txt
	 */
	frame->nanoseconds = (since_start & ((1ull << 40) - 1)) | (uint64_t) (s->sid & 0xffff) << 40 | (uint64_t) (s->drawn & 0xff) << 56;
	to = (uint8_t *) (frame + 1);
	/* (a frame of another surface than the first, smaller, or one whose rows are not in its memory: not recorded) */
	if (header->width == 0 || header->height == 0 ||
	    !s->holds((uint64_t) ((header->height - 1) * REC_STEP + 1) * s->info.bytesPerRow,
	    (uint64_t) ((header->width - 1) * REC_STEP + 2) * 4)) {
		return;
	}
	for (uint32_t y = 0; y < header->height; y++) {
		const uint32_t * from = (const uint32_t *) (s->pixels() + (size_t) (y * REC_STEP + 1) * s->info.bytesPerRow);

		for (uint32_t x = 0; x < header->width; x++) {
			uint32_t pixel = from[x * REC_STEP + 1];        /* B G R A in memory */

			*to++ = (uint8_t) (pixel >> 16);
			*to++ = (uint8_t) (pixel >> 8);
			*to++ = (uint8_t) pixel;
		}
	}
	fRecUsed += frame_size;
	if (!fRecWrapped) {
		header->frames++;
		loader_recording[1] = fRecUsed;
	} else {
		/* the memory full of frames: all of them are handed over, from the one after this */
		header->oldest = (uint32_t) ((fRecUsed - sizeof(*header)) / frame_size);
		if (header->oldest >= header->frames) {
			header->oldest = 0;
		}
		loader_recording[1] = sizeof(*header) + (uint64_t) header->frames * frame_size;
	}
}

MiniIOSurface *
IOMobileFramebuffer::defaultSurface(void)
{
	IOLockLock(fLock);
	if (fDefaultSurface == NULL) {
		fDefaultSurface = MiniIOSurfaceCreateSimple(fWidth, fHeight, FOURCC('B', 'G', 'R', 'A'));
	}
	IOLockUnlock(fLock);
	return fDefaultSurface;
}

/*
 * Two pixels mixed: `w` of 256 of the second. Two of the four channels at a time, in one word.
 */
static inline uint32_t
blend(uint32_t a, uint32_t b, uint32_t w)
{
	uint32_t rb = ((a & 0xff00ff) * (256 - w) + (b & 0xff00ff) * w) >> 8 & 0xff00ff;
	uint32_t ga = ((a >> 8 & 0xff00ff) * (256 - w) + (b >> 8 & 0xff00ff) * w) & 0xff00ff00;

	return rb | ga;
}

/* A premultiplied pixel `s` over `d` (fb_yuv). */
static inline uint32_t
over(uint32_t s, uint32_t d)
{
	uint32_t a = s >> 24, k = 255 - a;

	if (a == 255) {
		return s;
	}
	if (a == 0 && (s & 0xffffff) == 0) {
		return d;
	}
	uint32_t rb = (s & 0xff00ff) + (((d & 0xff00ff) * k + 0x800080) >> 8 & 0xff00ff);
	uint32_t ga = (s >> 8 & 0xff00ff) + (((d >> 8 & 0xff00ff) * k + 0x800080) >> 8 & 0xff00ff);

	/* (premultiplied: a channel is at most the alpha, so each sum stays within its byte) */
	return (rb & 0xff00ff) | (ga & 0xff00ff) << 8;
}

/*
 * Where the middle of the `i`th of `out` pixels falls among `in` of them, in 256ths of a pixel,
 * kept within the first and the last.
 */
static inline int64_t
sample_at(int64_t i, int64_t in, int64_t out)
{
	int64_t at = ((2 * i + 1) * in - out) * 128 / out;

	return at < 0 ? 0 : at > (in - 1) * 256 ? (in - 1) * 256 : at;
}

/*
 * The rows of one layer, from `y0` to `y1` (panel rows), as drawLayer() has worked them out:
 * scaling a whole frame takes one processor some 9 ms, so with boot-arg fb_threads=N it is shared
 * out between N of them, each with rows of its own and a row of blending of its own.
 */
struct RowJob {
	const uint8_t * pixels;
	uint32_t        stride;
	int32_t         sx, sy, sw, sh, px0, py0, px1, py1, cx0, cx1;
	int32_t         cy0, cy1;               /* the rows of [py0, py1) that are on the panel (as cx0, cx1 its columns) */
	bool            filter, unscaled, over;
	uint32_t *      shadow;
	bool            reuse;
	uint64_t        target;                 /* the panel's readout it is for (scanWaitRows()) */
};

/* In the v21 arm64e kernel both memcmp and bcmp compare one byte per loop.
 * These are CPU snapshots and IOSurface rows, never panel or MMIO pointers.
 * Use integer loads only, natural alignment and a bounded tail. All bits count,
 * including alpha. OR differences so changes in different lanes cannot cancel. */
static inline bool
sameRow(const void * left, const void * right, size_t bytes)
{
	const uint8_t * a = (const uint8_t *) left;
	const uint8_t * b = (const uint8_t *) right;
	if ((((uintptr_t) a | (uintptr_t) b) & 7u) == 0) {
		typedef uint64_t RowWord __attribute__((__may_alias__));
		/* Force scalar accesses with the same width on every XNU toolchain. */
		const volatile RowWord * x = (const volatile RowWord *) left;
		const volatile RowWord * y = (const volatile RowWord *) right;
		size_t original = bytes;
		while (bytes >= 64) {
			uint64_t d0 = (x[0] ^ y[0]) | (x[1] ^ y[1]);
			uint64_t d1 = (x[2] ^ y[2]) | (x[3] ^ y[3]);
			uint64_t d2 = (x[4] ^ y[4]) | (x[5] ^ y[5]);
			uint64_t d3 = (x[6] ^ y[6]) | (x[7] ^ y[7]);
			if ((d0 | d1 | d2 | d3) != 0) {
				return false;
			}
			x += 8;
			y += 8;
			bytes -= 64;
		}
		while (bytes >= 8) {
			if (*x++ != *y++) {
				return false;
			}
			bytes -= 8;
		}
		a += original - bytes;
		b += original - bytes;
	}
	for (size_t i = 0; i < bytes; i++) {
		if (a[i] != b[i]) {
			return false;
		}
	}
	return true;
}

/* Render from the same snapshot we compared. A surface ID/seed or a sampled hash
 * is not a proof of equality. Padding bytes are neither read nor compared. */
struct DirtySpan {
	uint32_t first, end; /* half-open source pixel range, [width, 0) if clean */
};

static inline DirtySpan
captureRow(uint32_t * snapshot, const uint32_t * pixels, uint32_t width, bool reuse)
{
	uint32_t first = 0, end = width;
	/* A change at both ends requires a full row. Edge checks can only
	 * select more work. Reuse still requires comparing every skipped byte. */
	if (reuse && width >= 2 && (sameRow(snapshot, pixels, 8) ||
	    sameRow(snapshot + width - 2, pixels + width - 2, 8))) {
		/* Stop at outer changed blocks. A narrow glyph or scroll indicator
		 * must not force a complete row of panel stores. */
		const uint32_t block = 64;
		while (end - first >= block &&
		    sameRow(snapshot + first, pixels + first, block * sizeof(uint32_t))) {
			first += block;
		}
		if (end - first < block &&
		    sameRow(snapshot + first, pixels + first, (end - first) * sizeof(uint32_t))) {
			return { width, 0 };
		}
		while (end - first > block &&
		    sameRow(snapshot + end - block, pixels + end - block, block * sizeof(uint32_t))) {
			end -= block;
		}
	}
	memcpy(snapshot + first, pixels + first, (end - first) * sizeof(uint32_t));
	return { first, end };
}

/* First output column whose left sample is at least sourceX. */
static inline int32_t
columnAt(const uint32_t * columns, int32_t count, uint32_t sourceX)
{
	int32_t lo = 0, hi = count;
	while (lo < hi) {
		int32_t mid = lo + (hi - lo) / 2;
		if (columns[mid] < sourceX) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	return lo;
}

void
IOMobileFramebuffer::drawRows(const RowJob * job, int32_t y0, int32_t y1, uint32_t * blendRow, unsigned share)
{
	const uint8_t * pixels = job->pixels;
	uint32_t stride = job->stride;
	int32_t sx = job->sx, sy = job->sy, sw = job->sw, sh = job->sh;
	int32_t px0 = job->px0, py0 = job->py0, py1 = job->py1;
	bool filter = job->filter;
	bool timely = scanWaitRows(y0 > 0 ? y0 : 0, y1, job->target);
	uint32_t lastLower = ~0u, reused = 0;
	uint32_t partialPixels = 0;
	DirtySpan clean = { (uint32_t) sw, 0 }, lowerDirty = clean;

	for (int32_t y = y0; y < y1; y++) {
		int32_t cx0 = job->cx0, cx1 = job->cx1;
		const uint32_t * from;
		uint32_t * to;

		if (y < 0 || (uint32_t) y >= fPanelHeight) {
			continue;
		}
		to = (uint32_t *) ((fBackBuffer ? fBackBuffer : fBase) + (size_t) y * fRowBytes);
		if (job->unscaled) {
			/* not scaled at all */
			if (job->over) {
				const uint32_t * row = (const uint32_t *) (pixels + (size_t) (sy + y - py0) * stride) + sx;

				for (int32_t x = 0; x < sw; x++) {
					to[px0 + x] = over(row[x], to[px0 + x]);
				}
				continue;
			}
			memcpy(to + px0, pixels + (size_t) (sy + y - py0) * stride + (size_t) sx * 4, (size_t) sw * 4);
			continue;
		}
		if (filter) {
			int64_t at = sample_at(y - py0, sh, py1 - py0);
			uint32_t row = (uint32_t) (at >> 8), weight = (uint32_t) (at & 255);
			const uint32_t * upper = (const uint32_t *) (pixels + (size_t) (sy + row) * stride) + sx;

			const bool two = weight != 0 && row + 1 < (uint32_t) sh;
			const uint32_t * lower = two ? (const uint32_t *) (pixels + (size_t) (sy + row + 1) * stride) + sx : NULL;
			if (job->shadow) {
				/* Only downscaling with contiguous shares. Each next top row advances
				 * at least one input row. Two shares can touch the same boundary
				 * row, so each share starts one row later in the snapshot. */
				uint32_t * saved = job->shadow + (size_t) (row + share) * sw;
				DirtySpan top = row == lastLower ? lowerDirty : captureRow(saved, upper, (uint32_t) sw, job->reuse);
				lowerDirty = two ? captureRow(saved + sw, lower, (uint32_t) sw, job->reuse) : clean;
				lastLower = two ? row + 1 : ~0u;
				uint32_t first = top.first < lowerDirty.first ? top.first : lowerDirty.first;
				uint32_t end = top.end > lowerDirty.end ? top.end : lowerDirty.end;
				if (!end) {
					reused++;
					continue;
				}
				/* Bilinear filtering can sample one pixel to the right. Include
				 * its left neighbour even when the horizontal weight is zero. */
				if (first || end < (uint32_t) sw) {
					if (first) { cx0 = columnAt(fColumn, job->cx1, first - 1); }
					if (end < (uint32_t) sw) { cx1 = columnAt(fColumn, job->cx1, end); }
					partialPixels += (uint32_t) (job->cx1 - (cx1 - cx0));
					if (cx0 == cx1) { continue; }
				}
				upper = saved;
				lower = saved + sw;
			}
			if (!two) {
				from = upper;
			} else {
				uint32_t first = fColumn[cx0], last = fColumn[cx1 - 1] + 1 < (uint32_t) sw ? fColumn[cx1 - 1] + 1 : fColumn[cx1 - 1];

				uint32_t * __restrict mixed = blendRow;

				for (uint32_t c = first; c <= last; c++) {
					uint32_t a = upper[c], b = lower[c];

					mixed[c] = blend(a, b, weight);
				}
				from = blendRow;
			}
		} else {
			from = (const uint32_t *) (pixels + (size_t) (sy + (int64_t) (y - py0) * sh / (py1 - py0)) * stride);
		}
		if (fDiff) {
			for (int32_t x = cx0; x < cx1; x++) {
				uint32_t value = filter ? blend(from[fColumn[x]], from[fColumn[x] + (fColumnWeight[x] != 0)], fColumnWeight[x]) :
				    from[fColumn[x]];

				if (to[x] != value) {
					fDiffPixels++;
					fDiffLeft = (uint32_t) x < fDiffLeft ? (uint32_t) x : fDiffLeft;
					fDiffRight = (uint32_t) x > fDiffRight ? (uint32_t) x : fDiffRight;
					fDiffTop = (uint32_t) y < fDiffTop ? (uint32_t) y : fDiffTop;
					fDiffBottom = (uint32_t) y > fDiffBottom ? (uint32_t) y : fDiffBottom;
				}
			}
		}
		if (filter) {
			const uint32_t * __restrict column = fColumn + cx0;
			const uint16_t * __restrict weights = fColumnWeight + cx0;
			uint32_t * __restrict out = to + cx0;

			for (uint32_t i = 0, n = (uint32_t) (cx1 - cx0); i < n; i++) {
				uint32_t c = column[i], w = weights[i], a = from[c];
				uint32_t value = w == 0 ? a : blend(a, from[c + 1], w);

				out[i] = job->over ? over(value, out[i]) : value;
			}
		} else if (job->over) {
			for (int32_t x = cx0; x < cx1; x++) {
				to[x] = over(from[fColumn[x]], to[x]);
			}
		} else {
			for (int32_t x = cx0; x < cx1; x++) {
				to[x] = from[fColumn[x]];
			}
		}
	}
	if (reused) {
		__atomic_fetch_add(&fStatReused, reused, __ATOMIC_RELAXED);
	}
	if (partialPixels) {
		__atomic_fetch_add(&fStatPartialPixels, partialPixels, __ATOMIC_RELAXED);
	}
	if (!timely || !scanInTime(y0 > 0 ? y0 : 0, job->target)) {
		__atomic_fetch_add(&fScanLate, 1, __ATOMIC_RELAXED);
	}
}

/*
 * Share `share` of fThreads of a layer's rows. Written for a readout of the panel (job->target), the
 * shares are stripes taken in turn, so that all the drawers go down the frame together, top first,
 * ahead of the readout that comes down after them: the top of the frame is done almost at once and
 * the frame needs to be begun only a little before its readout. Without, each share is one block.
 */
#define SCAN_STRIPE     16

void
IOMobileFramebuffer::drawShare(const RowJob * job, unsigned share, uint32_t * blendRow)
{
	int32_t rows = job->cy1 - job->cy0;

	fWorkerStart[share] = mach_absolute_time();
	if (job->shadow) {
		/* The R642 presenter waited up to 12 ms for a fixed share. Fast
		 * workers now take more bands; each band is still rendered once.
		 * fHelperLock publishes the job and joins all writers as before. */
		for (;;) {
			unsigned band = __atomic_fetch_add(&fNextBand, 1u, __ATOMIC_RELAXED);
			uint32_t y0 = band * MFB_BAND_ROWS;
			if (y0 >= (uint32_t) rows) { break; }
			uint32_t y1 = y0 + MFB_BAND_ROWS;
			drawRows(job, (int32_t) y0, y1 < (uint32_t) rows ? (int32_t) y1 : rows, blendRow, band);
		}
	} else if (job->target == 0) {
		drawRows(job, job->cy0 + (int32_t) ((int64_t) rows * share / fThreads),
		    job->cy0 + (int32_t) ((int64_t) rows * (share + 1) / fThreads), blendRow, share);
	} else {
		for (int32_t y = job->cy0 + (int32_t) share * SCAN_STRIPE; y < job->cy1; y += (int32_t) fThreads * SCAN_STRIPE) {
			drawRows(job, y, y + SCAN_STRIPE < job->cy1 ? y + SCAN_STRIPE : job->cy1, blendRow);
		}
	}
	fWorkerEnd[share] = mach_absolute_time();
}

/* A helper of the scaling (fb_threads): waits for rows to do, does them, says so. */
void
IOMobileFramebuffer::helperMain(void * self, wait_result_t result __unused)
{
	IOMobileFramebuffer * fb = (IOMobileFramebuffer *) self;
	unsigned index;
	uint64_t done = 0;
	bool bound = false;

	IOLockLock(fb->fHelperLock);
	index = __atomic_fetch_add(&fb->fHelpersStarted, 1u, __ATOMIC_RELEASE);
	IOLockUnlock(fb->fHelperLock);
	for (;;) {
		const RowJob * job;
		uint32_t * blend;

		IOLockLock(fb->fHelperLock);
		while (fb->fHelperGeneration == done) {
			IOLockSleep(fb->fHelperLock, &fb->fHelperGeneration, THREAD_UNINT);
		}
		done = fb->fHelperGeneration;
		job = fb->fHelperJob;
		IOLockUnlock(fb->fHelperLock);
		if (!bound) {
			bound = true;           /* (at the first frame: every core is up by then) */
			bindDrawer(index + 1, "a helper");
		}
		if (job->pixels == NULL) {
			int32_t y0 = (int32_t) ((int64_t) fb->fPanelHeight * (index + 1) / fb->fThreads);
			int32_t y1 = (int32_t) ((int64_t) fb->fPanelHeight * (index + 2) / fb->fThreads);
			if (y1 > y0 && fb->fBackBuffer != NULL && fb->fBase != NULL) {
				bool timely = scanWaitRows(y0, y1, job->target);

				toPanel(fb->fBase + (size_t) y0 * fb->fRowBytes, fb->fBackBuffer + (size_t) y0 * fb->fRowBytes, (size_t) (y1 - y0) * fb->fRowBytes);
				if (!timely || !scanInTime(y0, job->target)) {
					__atomic_fetch_add(&fb->fScanLate, 1, __ATOMIC_RELAXED);
				}
			}
		} else {
			blend = fb->fHelperBlend[index];
			fb->drawShare(job, index + 1, blend);
		}
		IOLockLock(fb->fHelperLock);
		fb->fHelpersBusy--;
		if (fb->fHelpersBusy == 0) {
			IOLockWakeup(fb->fHelperLock, &fb->fHelpersBusy, true);
		}
		IOLockUnlock(fb->fHelperLock);
	}
}

/*
 * The model of the panel's readouts (gPanel), from its counters, watched for up to a tenth of a second:
 * two lines of one readout give the time a line takes, the beginnings of two readouts the period.
 * Anything that does not look like a command-mode panel's readout leaves the model off, and this
 * driver as it was without one.
 */
void
IOMobileFramebuffer::scanCalibrate(void)
{
	uint64_t deadline = mach_absolute_time() + usToAbs(100000), at[2] = { 0, 0 }, start = 0, now;
	uint32_t frame, line, frames[2] = { 0, 0 }, lines[2] = { 0, 0 }, firstFrame = 0;
	bool counting = false;

	if (!hakios_display_scan_start()) {
		printf("MiniIOMobileFramebuffer: panel scan: no readout counters on this board: frames written at once\n");
		return;
	}
	gPanel.lines = fPanelHeight;
	while ((now = mach_absolute_time()) < deadline) {
		if (!hakios_display_scan(&frame, &line)) {
			return;
		}
		now = mach_absolute_time();
		if (line >= 100 && line + 100 < fPanelHeight) {
			if (!counting || frame != frames[0] || line < lines[0]) {
				at[0] = now, lines[0] = line, frames[0] = frame, counting = true;    /* (a readout of its own) */
			} else if (line >= lines[0] + 400) {
				at[1] = now, lines[1] = line, frames[1] = frame;
				gPanel.line_ticks = (at[1] - at[0]) / (lines[1] - lines[0]);
				start = at[1] - (uint64_t) lines[1] * gPanel.line_ticks;
				firstFrame = frame;
				break;
			}
		}
		IODelay(40);
	}
	if (start == 0) {
		printf("MiniIOMobileFramebuffer: panel scan: no readout seen in 100 ms: frames written at once\n");
		return;
	}
	/* the beginning of a later readout, for the period */
	while ((now = mach_absolute_time()) < deadline) {
		if (!hakios_display_scan(&frame, &line)) {
			return;
		}
		now = mach_absolute_time();
		if (frame != firstFrame && line >= 100 && line + 100 < fPanelHeight) {
			uint64_t later = now - (uint64_t) line * gPanel.line_ticks, period = (later - start) / (frame - firstFrame);
			uint64_t ns;

			absolutetime_to_nanoseconds(period, &ns);
			/* (a command-mode panel's readout takes half a refresh or so; a video panel's is the refresh but its blanking) */
			if (ns < NSEC_PER_SEC / 130 || ns > NSEC_PER_SEC / 45 ||
			    gPanel.line_ticks * fPanelHeight >= (hakios_display_scan_video() ? period : period * 9 / 10)) {
				printf("MiniIOMobileFramebuffer: panel scan: implausible (%llu us a refresh, %llu us a readout): "
				    "frames written at once\n", ns / 1000, micros(gPanel.line_ticks * fPanelHeight));
				return;
			}
			gPanel.period = period;
			gPanel.start = gPanel.ref_start = later;
			gPanel.frame = gPanel.ref_frame = frame;
			gPanel.ok = true;
			printf("MiniIOMobileFramebuffer: panel scan: a refresh every %llu us, read out in %llu us (%llu ns a line): "
			    "frames go to the panel between its readouts, the window server's refresh is the panel's\n", ns / 1000,
			    micros(gPanel.line_ticks * fPanelHeight), micros(gPanel.line_ticks * 1000));
			return;
		}
		IODelay(40);
	}
	printf("MiniIOMobileFramebuffer: panel scan: no second readout in 100 ms: frames written at once\n");
}
/*
 * (backend soft) The light has changed: the frame in memory shown again, darkened as it now is, at
 * once and not only with the next frame (a still screen may not get one for minutes). Under the lock
 * show() draws under, one processor: the helpers belong to show().
 */
void
IOMobileFramebuffer::lightChanged(void)
{
	if (gLightFramebuffer != NULL && gLightFramebuffer->fLightCall != NULL) {
		thread_call_enter(gLightFramebuffer->fLightCall);
	}
}

void
IOMobileFramebuffer::lightCall(thread_call_param_t self, thread_call_param_t unused __unused)
{
	((IOMobileFramebuffer *) self)->redrawForLight();
}

void
IOMobileFramebuffer::redrawForLight(void)
{
	IOLockLock(fLock);
	if (fBackBuffer != NULL && fGraphics) {
		toPanel(fBase, fBackBuffer, (size_t) fPanelHeight * fRowBytes);
	}
	IOLockUnlock(fLock);
}

void
IOMobileFramebuffer::copyBackBuffer(void)
{
	if (fBackBuffer == NULL || !fGraphics) {
		return;
	}
	if (fThreads <= 1 || __atomic_load_n(&fHelpersStarted, __ATOMIC_ACQUIRE) + 1 < fThreads) {
		bool timely = scanWaitRows(0, (int32_t) fPanelHeight, fScanTarget);

		toPanel(fBase, fBackBuffer, (size_t) fPanelHeight * fRowBytes);
		if (!timely || !scanInTime(0, fScanTarget)) {
			__atomic_fetch_add(&fScanLate, 1, __ATOMIC_RELAXED);
		}
		return;
	}
	RowJob copyJob;
	bzero(&copyJob, sizeof(copyJob));
	copyJob.pixels = NULL;
	copyJob.target = fScanTarget;

	IOLockLock(fHelperLock);
	fHelperJob = &copyJob;
	fHelpersBusy = fThreads - 1;
	fHelperGeneration++;
	IOLockWakeup(fHelperLock, &fHelperGeneration, false);
	IOLockUnlock(fHelperLock);

	/* Thread 0 takes partition 0 */
	int32_t y0 = 0;
	int32_t y1 = (int32_t) ((int64_t) fPanelHeight / fThreads);
	bool timely = scanWaitRows(y0, y1, fScanTarget);

	toPanel(fBase, fBackBuffer, (size_t) (y1 - y0) * fRowBytes);
	if (!timely || !scanInTime(y0, fScanTarget)) {
		__atomic_fetch_add(&fScanLate, 1, __ATOMIC_RELAXED);
	}

	IOLockLock(fHelperLock);
	while (fHelpersBusy != 0) {
		IOLockSleep(fHelperLock, &fHelpersBusy, THREAD_UNINT);
	}
	IOLockUnlock(fHelperLock);
}


/* A layer whose rows would be read past its surface's memory (MiniIOSurface::holds()): said, a few times, and not drawn. */
static void
outside(MiniIOSurface * s, const char * what)
{
	static unsigned told;

	if (told++ < 8) {
		IOLog("MiniIOMobileFramebuffer: %s of surface %u (%ux%u, %u bytes a row, at %u of %u bytes) would be read past its "
		    "memory: not drawn\n", what, s->sid, s->info.width, s->info.height, s->info.bytesPerRow, s->info.offset,
		    s->info.allocSize);
	}
}

/*
 * A span of a layer's destination on the display, `at` and `length` long, as a span of the panel, [*p0, *p1). Worked out in
 * 64 bits, and a span more than 2^30 pixels off is not drawn: what is worked out from it (x - px0, px1 - px0) stays within
 * 32 bits, where a span of the client's numbers wrapped round onto the panel in 32 bits would read past the layer's rows
 * (fb_filter=0) when the panel is larger than the display (fbscale=). Whether there is a span at all.
 */
static bool
panelSpan(int32_t at, int32_t length, uint32_t display, uint32_t panel, int32_t * p0, int32_t * p1)
{
	int64_t from = (int64_t) at * panel / display, to = ((int64_t) at + length) * panel / display;

	if (to <= from || from < -(1LL << 30) || to > (1LL << 30)) {
		return false;
	}
	*p0 = (int32_t) from;
	*p1 = (int32_t) to;
	return true;
}

/*
 * fb_yuv: a rectangle of a two-plane YCbCr surface ('420f' full range, '420v' video range: luma, then interleaved
 * Cb Cr at half size each way) on the screen, by nearest neighbour, on this thread, BT.601 as CoreVideo's camera
 * buffers say. Where the layer's numbers do not make sense nothing is drawn. Whether it drew anything.
 */
bool
IOMobileFramebuffer::drawYUV(MiniIOSurface * s, const int32_t * src, const int32_t * dst)
{
	const struct minisurf_plane * luma = &s->planes[0], * chroma = &s->planes[1];
	const uint8_t * base = s->pixels();
	const bool video = s->info.pixelFormat == FOURCC('4', '2', '0', 'v');
	int32_t sx = src[0], sy = src[1], sw = src[2], sh = src[3];
	int32_t dx = dst[0], dy = dst[1], dw = dst[2], dh = dst[3];
	int32_t px0, py0, px1, py1;

	if (base == NULL || s->info.planeCount != 2 || luma->width == 0 || luma->height == 0 || chroma->width == 0 ||
	    chroma->height == 0) {
		return false;
	}
	if (sw <= 0 || sh <= 0) {
		sx = sy = 0;
		sw = (int32_t) luma->width;
		sh = (int32_t) luma->height;
	}
	if (dw <= 0 || dh <= 0) {
		dx = dy = 0;
		dw = (int32_t) fWidth;
		dh = (int32_t) fHeight;
	}
	{
		static unsigned told;

		if (told < 3) {
			told++;
			IOLog("MiniIOMobileFramebuffer: fb_yuv: surface %u '%c%c%c%c' %ux%u row %u, planes: %ux%u row %u at %u, %ux%u row %u at "
			    "%u (%u bytes an element); from %d,%d %dx%d to %d,%d %dx%d\n", s->sid, (int) (s->info.pixelFormat >> 24 & 0xff),
			    (int) (s->info.pixelFormat >> 16 & 0xff), (int) (s->info.pixelFormat >> 8 & 0xff), (int) (s->info.pixelFormat & 0xff),
			    s->info.width, s->info.height, s->info.bytesPerRow, luma->width, luma->height, luma->bytesPerRow, luma->offset,
			    chroma->width, chroma->height, chroma->bytesPerRow, chroma->offset, chroma->bytesPerElement, sx, sy, sw, sh, dx, dy,
			    dw, dh);
		}
	}
	if (sx < 0 || sy < 0 || (uint32_t) (sx + sw) > luma->width || (uint32_t) (sy + sh) > luma->height) {
		return false;
	}
	/* (the luma rows read, and the chroma rows -- half as many, the last one again past its height -- in the surface's memory) */
	{
		uint64_t chroma_row = MIN((uint32_t) (sy + sh - 1) / 2, chroma->height - 1);
		uint64_t chroma_bytes = (uint64_t) MIN((uint32_t) (sx + sw - 1) / 2, chroma->width - 1) * 2 + 2;

		if (!s->holds(luma->offset + (uint64_t) (sy + sh - 1) * luma->bytesPerRow, (uint64_t) (sx + sw)) ||
		    !s->holds(chroma->offset + chroma_row * chroma->bytesPerRow, chroma_bytes)) {
			outside(s, "a YCbCr layer");
			return false;
		}
	}
	if (!panelSpan(dx, dw, fWidth, fPanelWidth, &px0, &px1) || !panelSpan(dy, dh, fHeight, fPanelHeight, &py0, &py1)) {
		return false;
	}
	for (int32_t y = py0 > 0 ? py0 : 0; y < py1 && (uint32_t) y < fPanelHeight; y++) {
		const int32_t row = sy + (int32_t) ((int64_t) (y - py0) * sh / (py1 - py0));
		const uint8_t * yl = base + luma->offset + (size_t) row * luma->bytesPerRow;
		const uint8_t * cl = base + chroma->offset + (size_t) (row / 2 < (int32_t) chroma->height ? row / 2 :
		    (int32_t) chroma->height - 1) * chroma->bytesPerRow;
		uint32_t * to = (uint32_t *) ((fBackBuffer ? fBackBuffer : fBase) + (size_t) y * fRowBytes);

		for (int32_t x = px0 > 0 ? px0 : 0; x < px1 && (uint32_t) x < fPanelWidth; x++) {
			const int32_t column = sx + (int32_t) ((int64_t) (x - px0) * sw / (px1 - px0));
			const int32_t c2 = (column / 2 < (int32_t) chroma->width ? column / 2 : (int32_t) chroma->width - 1) * 2;
			int32_t yv = yl[column], cb = cl[c2] - 128, cr = cl[c2 + 1] - 128;
			int32_t r, g, b;

			if (video) {
				yv = (yv - 16) * 298 >> 8;
				cb = cb * 255 / 224;
				cr = cr * 255 / 224;
			}
			r = yv + (359 * cr >> 8);
			g = yv - ((88 * cb + 183 * cr) >> 8);
			b = yv + (454 * cb >> 8);
			r = r < 0 ? 0 : r > 255 ? 255 : r;
			g = g < 0 ? 0 : g > 255 ? 255 : g;
			b = b < 0 ? 0 : b > 255 ? 255 : b;
			to[x] = 0xff000000u | (uint32_t) r << 16 | (uint32_t) g << 8 | (uint32_t) b;
		}
	}
	return true;
}

/*
 * Put a rectangle of a 32-bit surface on the screen. `dst` is in display coordinates; the
 * panel may be of another size, and the layer itself may be scaled: both are done in one
 * step, bilinear (or nearest neighbour: fb_filter=0).
 */
void
IOMobileFramebuffer::drawLayer(MiniIOSurface * s, const int32_t * src, const int32_t * dst, bool single, unsigned previousShares)
{
	int32_t sx = src[0], sy = src[1], sw = src[2], sh = src[3];
	int32_t dx = dst[0], dy = dst[1], dw = dst[2], dh = dst[3];
	int32_t px0, py0, px1, py1, cx0, cx1, cy0, cy1;
	bool filter = gFilter != 0;
	RowJob job;

	if (sw <= 0 || sh <= 0) {
		sx = sy = 0;
		sw = (int32_t) s->info.width;
		sh = (int32_t) s->info.height;
	}
	if (dw <= 0 || dh <= 0) {
		dx = dy = 0;
		dw = (int32_t) fWidth;
		dh = (int32_t) fHeight;
	}
	if (sx < 0 || sy < 0 || sw <= 0 || sh <= 0 || (int64_t) sx + sw > INT32_MAX || (int64_t) sy + sh > INT32_MAX ||
	    (uint32_t) (sx + sw) > s->info.width || (uint32_t) (sy + sh) > s->info.height || !s->kpixels) {
		return;
	}
	/* (the rows read are in the surface's memory: its last row's last pixel, four bytes a pixel, is) */
	if (!s->holds((uint64_t) (sy + sh - 1) * s->info.bytesPerRow, (uint64_t) (sx + sw) * 4)) {
		outside(s, "a layer");
		return;
	}
	/* the rectangle on the panel, and the part of it that is on the panel: none, nothing is drawn */
	if (!panelSpan(dx, dw, fWidth, fPanelWidth, &px0, &px1) || !panelSpan(dy, dh, fHeight, fPanelHeight, &py0, &py1)) {
		return;
	}
	/*
	 * (a layer wholly left or right of the panel has no columns, cx1 <= cx0: drawRows() would blend its rows from
	 * fColumn[cx0] to fColumn[cx1 - 1], read outside fColumn or left there by another layer -- past the surface's rows
	 * and blendRow both. One above or below the panel has no rows; of a tall one only those on the panel are gone through.)
	 */
	cx0 = px0 < 0 ? 0 : px0;
	cx1 = px1 > (int32_t) fPanelWidth ? (int32_t) fPanelWidth : px1;
	cy0 = py0 < 0 ? 0 : py0;
	cy1 = py1 > (int32_t) fPanelHeight ? (int32_t) fPanelHeight : py1;
	if (cx1 <= cx0 || cy1 <= cy0) {
		return;
	}
	/* (blending, a row of the picture mixed from two: room for it, for every one who draws rows) */
	if (filter && fBlendRowSize < (uint32_t) sw) {
		if (fBlendRow != NULL) {
			IODelete(fBlendRow, uint32_t, fBlendRowSize);
		}
		for (unsigned i = 0; i + 1 < fThreads; i++) {
			if (fHelperBlend[i] != NULL) {
				IODelete(fHelperBlend[i], uint32_t, fBlendRowSize);
			}
		}
		fBlendRowSize = (uint32_t) sw;
		fBlendRow = IONew(uint32_t, fBlendRowSize);
		for (unsigned i = 0; i + 1 < fThreads; i++) {
			fHelperBlend[i] = IONew(uint32_t, fBlendRowSize);
			if (fHelperBlend[i] == NULL && fBlendRow != NULL) {
				IODelete(fBlendRow, uint32_t, fBlendRowSize);
				fBlendRow = NULL;
			}
		}
		if (fBlendRow == NULL) {
			/* Every successful allocation must be freed with its original size.
			 * Restoring size zero with live helpers breaks the next resize. */
			for (unsigned i = 0; i + 1 < fThreads; i++) {
				if (fHelperBlend[i] != NULL) {
					IODelete(fHelperBlend[i], uint32_t, fBlendRowSize);
					fHelperBlend[i] = NULL;
				}
			}
			fBlendRowSize = 0;
		}
	}
	filter = filter && fBlendRow != NULL;
	/* which pixel of a source row each pixel of a panel row takes: worked out once, not 2.6 million times */
	for (int32_t x = cx0; x < cx1; x++) {
		if (filter) {
			int64_t at = sample_at(x - px0, sw, px1 - px0);

			fColumn[x] = (uint32_t) (at >> 8);              /* (in the blended row: from sx on) */
			fColumnWeight[x] = (uint16_t) (fColumn[x] + 1 < (uint32_t) sw ? at & 255 : 0);
		} else {
			fColumn[x] = (uint32_t) (sx + (int64_t) (x - px0) * sw / (px1 - px0));
		}
	}
	job.pixels = s->pixels();
	job.stride = s->info.bytesPerRow;
	job.sx = sx;
	job.sy = sy;
	job.sw = sw;
	job.sh = sh;
	job.px0 = px0;
	job.py0 = py0;
	job.px1 = px1;
	job.py1 = py1;
	job.cx0 = cx0;
	job.cx1 = cx1;
	job.cy0 = cy0;
	job.cy1 = cy1;
	job.filter = filter;
	job.unscaled = px1 - px0 == sw && py1 - py0 == sh && px0 >= 0 && (uint32_t) px1 <= fPanelWidth;
	job.target = fComposing ? 0 : fScanTarget;      /* (into RAM: no readout to keep pace with until the copy) */
	job.over = fOver;
	unsigned parts = (fThreads <= 1 || fDiff || __atomic_load_n(&fHelpersStarted, __ATOMIC_ACQUIRE) + 1 < fThreads)
	    ? 1u : fThreads;
	job.shadow = NULL;
	job.reuse = false;
	if (single && fPreviousRows && filter && !fOver && !fBackBuffer && !fFlipCount &&
	    job.target == 0 && sx == 0 && sy == 0 && sw == (int32_t) fWidth && sh == (int32_t) fHeight &&
	    px0 == 0 && py0 == 0 && px1 == (int32_t) fPanelWidth && py1 == (int32_t) fPanelHeight &&
	    !__atomic_load_n(&gDirectPanelWriter, __ATOMIC_ACQUIRE)) {
		job.shadow = fPreviousRows;
		job.reuse = previousShares == parts;
		fCachedShares = parts;
		fStatCached += fPanelHeight;
	}
	uint64_t start = mach_absolute_time();
	fStatDraws++;
	if (parts == 1) {
		drawRows(&job, cy0, cy1, fBlendRow);
		fStatDrawTime += mach_absolute_time() - start;
		return;
	}
	/* shared out: the helpers take their rows, this thread the first share, then waits for them */
	IOLockLock(fHelperLock);
	fHelperJob = &job;
	__atomic_store_n(&fNextBand, 0u, __ATOMIC_RELAXED);
	fHelpersBusy = fThreads - 1;
	fHelperGeneration++;
	uint64_t launch = mach_absolute_time();
	IOLockWakeup(fHelperLock, &fHelperGeneration, false);
	IOLockUnlock(fHelperLock);
	drawShare(&job, 0, fBlendRow);
	IOLockLock(fHelperLock);
	while (fHelpersBusy != 0) {
		IOLockSleep(fHelperLock, &fHelpersBusy, THREAD_UNINT);
	}
	IOLockUnlock(fHelperLock);
	uint64_t end = mach_absolute_time(), latest = launch, longest = 0;
	for (unsigned i = 1; i < parts; i++) {
		uint64_t elapsed = fWorkerEnd[i] - fWorkerStart[i];
		if (fWorkerStart[i] > latest) {
			latest = fWorkerStart[i];
		}
		if (elapsed > longest) {
			longest = elapsed;
		}
	}
	/* start + main + join = draw (per parallel layer). Wake latency and
	 * longest helper duration overlap these phases and each other. */
	fStatParallel++;
	fStatDrawTime += end - start;
	fStatStartTime += fWorkerStart[0] - start;
	fStatMainTime += fWorkerEnd[0] - fWorkerStart[0];
	fStatJoinTime += end - fWorkerEnd[0];
	fStatWakeTime += latest - launch;
	fStatWorkerTime += longest;
}

/*
 * How evenly the frames of the last seconds came: how many followed the one before within the
 * time of one refresh at 120, 60, 40 and 30 a second, and the times half and 95 in 100 of them
 * stayed under. With the lock held.
 */
void
IOMobileFramebuffer::reportFrameTimes(void)
{
	static const uint32_t limits[] = { 10, 18, 26, 35, FRAME_TIMES + 1 };
	uint32_t within[sizeof(limits) / sizeof(limits[0])] = { 0 }, total = 0, sum = 0, half = 0, most = 0;

	for (uint32_t ms = 0; ms <= FRAME_TIMES; ms++) {
		for (uint32_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
			if (ms < limits[i]) {
				within[i] += fFrameTimes[ms];
				break;
			}
		}
		total += fFrameTimes[ms];
	}
	for (uint32_t ms = 0; ms <= FRAME_TIMES && total != 0; ms++) {
		sum += fFrameTimes[ms];
		if (half == 0 && 2 * sum >= total) {
			half = ms + 1;
		}
		if (most == 0 && 100 * sum >= 95 * total) {
			most = ms + 1;
		}
	}
	if (total != 0) {
		IOLog("MiniIOMobileFramebuffer: from one frame to the next: %u times under 10 ms, %u under 18, %u under 26, %u under 35, "
		    "%u longer (the longest %u ms); half under %u ms, 95 in 100 under %u ms; %u pauses\n", within[0], within[1],
		    within[2], within[3], within[4], fFrameLongest, half, most, fFramePauses);
	}
	bzero(fFrameTimes, sizeof(fFrameTimes));
	fFramePauses = fFrameLongest = 0;
}

/* SwapEnd: the swap is handed to the thread that puts frames on the panel, as soon as that has no other waiting. */
void
IOMobileFramebuffer::present(const uint8_t * swap)
{
	AbsoluteTime deadline;

	uint64_t now = mach_absolute_time(), period, pause;

	/* (a frame that is late on the panel was late here already, or it was not: for telling whose it is) */
	nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz() * 5 / 4, &period);
	nanoseconds_to_absolutetime(FRAME_PAUSE * NSEC_PER_MSEC, &pause);
	clock_interval_to_deadline(SWAP_HELD_MS, kMillisecondScale, &deadline);
	if (gTouchLat) {
		hakios_tl("tl: s %u at %llu\n", swapWord(swap, SWAP_ID), micros(now));
	}
	IOLockLock(fSwapLock);
	if (fSwapTime != 0 && now >= fSwapTime) {
		fStatCbGapTicks += now - fSwapTime;
		fStatCbGapCount++;
	}
	fStatSwapsLate += fSwapTime != 0 && now - fSwapTime > period && now - fSwapTime < pause;
	fReportLate += fSwapTime != 0 && now - fSwapTime > period && now - fSwapTime < pause;
    const uint64_t costGap = mfbCostActive() && fSwapTime && now >= fSwapTime ? now - fSwapTime : 0;
    const bool costIdle = (gMfbDepthMode == 1u || gMfbDepthMode == 2u) && fSwapTime && now >= fSwapTime && now-fSwapTime >= pause;
    fSwapTime = now;
    const unsigned configured = swapQueue();
    const bool adaptive = pressureEligible(gMfbDepthMode, gMfbAsyncSwap, configured, refreshHz());
    if (adaptive && costIdle) mfb_depth_clear(&fDepth);
    const auto cap = [&] { return adaptive ? pressureLimit(&fDepth,gMfbDepthMode,configured) : configured; };
	const bool queueFull = (fSwapsWaiting >= SWAP_QUEUE) || ((fSwapsWaiting + fSwapsInShow) >= cap());
	fStatHeld += queueFull;
	if (queueFull) {
		uint64_t swapWaitStart = mach_absolute_time();
		if (adaptive && gMfbDepthMode==2u) ++fBlockedProducers;
		while ((fSwapsWaiting >= SWAP_QUEUE) || ((fSwapsWaiting + fSwapsInShow) >= cap())) {
			if (IOLockSleepDeadline(fSwapLock, &fSwapsWaiting, deadline, THREAD_UNINT) == THREAD_TIMED_OUT &&
			    ((fSwapsWaiting >= SWAP_QUEUE) || ((fSwapsWaiting + fSwapsInShow) >= cap()))) {
				if (adaptive && gMfbDepthMode==2u) --fBlockedProducers;
				fStatSwapWaitTicks += mach_absolute_time() - swapWaitStart;
				fStatSwapWaitFrames++;
				fStatLost++;                    /* (the GPU has stopped answering: the frame before is waiting for it) */
				fReportLost++;
				IOLockUnlock(fSwapLock);
				return;
			}
		}
		if (adaptive && gMfbDepthMode==2u) --fBlockedProducers;
		fStatSwapWaitTicks += mach_absolute_time() - swapWaitStart;
	}
	fStatSwapWaitFrames++;
    if (adaptive && fDepth.active) fDepth.shallow++;
	unsigned slot = (fSwapFirst + fSwapsWaiting) % SWAP_QUEUE;
	uint32_t set = swapWord(swap, SWAP_LAYERS_SET), cleared = swapWord(swap, SWAP_LAYERS_CLEARED);

	/* the layers as this swap leaves them (fLayers), and the swap queued as all of them */
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		static const struct { uint32_t at, size; } words[] = {
			{ SWAP_SURFACE(0), 4 }, { SWAP_SOURCE(0), 16 }, { SWAP_ENABLED(0), 4 }, { SWAP_DEST(0), 16 },
		};
		static const uint32_t stride[] = { 4, 16, 4, 16 };

		for (unsigned w = 0; w < sizeof(words) / sizeof(words[0]); w++) {
			uint32_t at = words[w].at + stride[w] * layer;

			if (cleared & (1u << layer)) {
				bzero(fLayers + at, words[w].size);
			} else if (set & (1u << layer)) {
				memcpy(fLayers + at, swap + at, words[w].size);
			}
		}
	}
	memcpy(fSwap[slot], swap, SWAP_SIZE);
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		memcpy(fSwap[slot] + SWAP_SURFACE(layer), fLayers + SWAP_SURFACE(layer), 4);
		memcpy(fSwap[slot] + SWAP_SOURCE(layer), fLayers + SWAP_SOURCE(layer), 16);
		memcpy(fSwap[slot] + SWAP_ENABLED(layer), fLayers + SWAP_ENABLED(layer), 4);
		memcpy(fSwap[slot] + SWAP_DEST(layer), fLayers + SWAP_DEST(layer), 16);
	}
	{
		uint32_t all = (1u << SWAP_LAYERS) - 1;

		memcpy(fSwap[slot] + SWAP_LAYERS_SET, &all, 4);
	}
	fSwapFresh[slot] = set & ~cleared;
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		uint32_t sid = swapWord(fSwap[slot], SWAP_SURFACE(layer));

		fSwapSurfaces[slot][layer] = sid != 0 ? MiniIOSurfaceCopy(sid) : NULL;
	}
    if (mfbCostActive()) {
        gCostSlots[slot].arrival = now;
        gCostSlots[slot].gap = costGap;
        gCostSlots[slot].queued = mach_absolute_time();
    }
    fSwapsWaiting++;
    IOLockWakeup(fSwapLock, fSwap, true);
	IOLockUnlock(fSwapLock);
}

void
IOMobileFramebuffer::presenterMain(void * self, wait_result_t result __unused)
{
	((IOMobileFramebuffer *) self)->presenter();
}

void
IOMobileFramebuffer::presenter(void)
{
	static uint8_t swap[SWAP_SIZE];         /* (one thread) */
	MiniIOSurface * surfaces[SWAP_LAYERS];
	bool bound = false;

	for (;;) {
		IOLockLock(fSwapLock);
		while (fSwapsWaiting == 0) {
			IOLockSleep(fSwapLock, fSwap, THREAD_UNINT);
		}
		memcpy(swap, fSwap[fSwapFirst], SWAP_SIZE);
		memcpy(surfaces, fSwapSurfaces[fSwapFirst], sizeof(surfaces));
		fShowFresh = fSwapFresh[fSwapFirst];
        if (mfbCostActive()) gCostCurrent = gCostSlots[fSwapFirst];
		if (gMfbAsyncSwap != 0u) {
			for (unsigned l = 0; l < SWAP_LAYERS; l++) {
				fSwapSurfaces[fSwapFirst][l] = NULL;
			}
			fSwapFirst = (fSwapFirst + 1) % SWAP_QUEUE;
			fSwapsWaiting--;
			fSwapsInShow++;
			IOLockWakeup(fSwapLock, &fSwapsWaiting, true);
		}
		IOLockUnlock(fSwapLock);
		if (!bound) {
			bound = true;           /* (at the first frame: every core is up by then) */
			bindDrawer(0, "the presenter");
		}
		show(swap, surfaces);
		for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
			if (surfaces[layer] != NULL) {
				MiniIOSurfaceDrop(surfaces[layer]);
			}
		}
		MiniIOSurfaceClearKept();               /* (the next frame is some milliseconds away) */
	}
}

/* A swap's surfaces onto the panel, once the GPU is done with them. */
extern "C" void hakios_display_present(uint64_t fb_phys, uint32_t width, uint32_t height, uint32_t row_bytes);
extern "C" void venice_mfb_record_swap(uint64_t fb_phys);
extern "C" bool hakios_gpu_ready(void);

void
IOMobileFramebuffer::show(const uint8_t * swap, MiniIOSurface ** surfaces)
{
	hakios_cpufreq_hint();                  /* (a frame: the interface moves -- board/cpufreq.c GOV_HINT_MS) */
	uint32_t set = swapWord(swap, SWAP_LAYERS_SET);
	uint64_t began = mach_absolute_time(), nanos, ready, shown, composed, drawn;
    const bool measure = mfbCostActive();
    const uint64_t costStart = began;
    uint64_t fenceBegan = 0, runtimeStart = 0, runtimeEnd = 0;
    const uint64_t prevShown = measure ? fLastFrame : 0;
    uint32_t cpuStart = 0, cpuEnd = 0, markStart = 0, markEnd = 0;
    MiniIOSurface *costSurface = nullptr;
	uint32_t layers = 0;
	MiniIOSurface * recorded = NULL;
	bool report;

	/*
	 * A swap can come before the GPU work that draws its surface has reached the kernel (the render server swaps once its
	 * command buffer is scheduled, and the runtime or Turnip may hand it over later): the surface's last submission is then the one
	 * of its frame two or three swaps ago, long done, and that old picture went on the panel -- the flicker of everything that moves
	 * (still frames are the same picture). A surface whose last submission has not changed since it was last shown is waited for, up
	 * to SWAP_NEW_MS, to be named by a newer one; then for the GPU, as before.
	 */
	bool gpuReady = hakios_gpu_ready();
	bool dropSwap = false;
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		MiniIOSurface * s = surfaces[layer];
		unsigned slot;

		/* (a layer this swap did not give anew is the picture that stands: nothing newer is coming for it) */
		if (s == NULL || !(fShowFresh & (1u << layer))) {
			continue;
		}
		for (slot = 0; slot < SHOWN_SLOTS && fShown[slot].sid != s->sid; slot++) {
		}
		bool waited64 = false;
		if (gpuReady && gZeroStaleWait != 0) {
			uint64_t pending64 = 0, submitted64 = 0;
			(void) minisurf_get_write_seq64(s, &pending64, &submitted64);
			if ((pending64 != 0ull || submitted64 != 0ull) && mfbSeq64After(pending64, submitted64)) {
				uint64_t waitBegan = mach_absolute_time();
				bool woke = minisurf_wait_write_seq(s, 0u, 0u, gSwapWait64Ms);
				fStatInflightWaitTicks += mach_absolute_time() - waitBegan;
				waited64 = true;
				if (woke) {
					fStatInflightWaited++;
				} else {
					fStatStale++;
					fStatStaleShown++;
					fStatInflightTimeout++;
				}
			}
		}
		if (!waited64 && slot < SHOWN_SLOTS && fShown[slot].drawn == s->drawn && s->drawn != 0) {
			if (!gpuReady && fSawGpuFrame) {
				fStatStale++;
				dropSwap = true;
			} else if (gZeroStaleWait != 0) {
				uint32_t pending = 0, submitted = 0;
				uint64_t pending64 = 0, submitted64 = 0;
				(void) minisurf_get_write_seq(s, &pending, &submitted);
				(void) minisurf_get_write_seq64(s, &pending64, &submitted64);
				bool hasPending = mfbSeq32After(pending, submitted) ||
				    ((pending64 != 0ull || submitted64 != 0ull) && mfbSeq64After(pending64, submitted64));
				if (!hasPending) {
					/* Reused layer with NO in-flight Metal commit: 0 us immediate pass-through! */
					fStatReusedZeroWait++;
				} else {
					uint64_t waitBegan = mach_absolute_time();
					bool woke = minisurf_wait_write_seq(s, pending, fShown[slot].drawn, gSwapWaitMs);
					fStatInflightWaitTicks += mach_absolute_time() - waitBegan;
					if (woke) {
						fStatInflightWaited++;
					} else {
						fStatStale++;
						fStatStaleShown++;
						fStatInflightTimeout++;
					}
				}
			} else {
				/* Legacy mfb-swap37 rollback path (mfb_zero_stale_wait=0 mfb_swap_wait_ms=33). */
				uint64_t waitedUs = 0;
				const uint64_t capUs = (uint64_t) gSwapWaitMs * 1000ull;

				while (s->drawn == fShown[slot].drawn && waitedUs < capUs) {
					delay_for_interval(200, NSEC_PER_USEC);
					waitedUs += 200;
				}
				fStatStale++;
				if (s->drawn == fShown[slot].drawn) {
					fStatStaleShown++;
				}
			}
		}
		if (!gpuReady && fSawGpuFrame && s->drawn == 0) {
			dropSwap = true;
		}
		/* BoardGPU::submit marks a named IOSurface with its write fence.
		 * Count observations only. A nonzero mark is not proof of completion,
		 * and MiniIOSurfaceDrawn also returns true for CPU-only surfaces. */
		uint32_t mark = s->drawn;
		if (mark != 0) {
			fSawGpuFrame = true;
			fStatGpuNamed++;
			if (slot == SHOWN_SLOTS || fShown[slot].drawn != mark) {
				fStatGpuChanged++;
			}
		}
		if (!dropSwap) {
			if (slot == SHOWN_SLOTS) {
				slot = fShownNext++ % SHOWN_SLOTS;
				fShown[slot].sid = s->sid;
			}
			fShown[slot].drawn = mark;
		}
	}
	if (dropSwap) {
		fStatStaleDropped++;
		fStatWaiting += mach_absolute_time() - began;
		IOLockLock(fSwapLock);
		if (fSwapsInShow > 0u) {
			fSwapsInShow--;
		} else {
			fSwapFirst = (fSwapFirst + 1) % SWAP_QUEUE;
			fSwapsWaiting--;
		}
		IOLockWakeup(fSwapLock, &fSwapsWaiting, true);
		IOLockUnlock(fSwapLock);
		return;
	}
	if (fFlipCount != 0 && fGraphics) {
		pollFlipSettle();
	}
    const bool guardMarks=(gMfbGuard & 2u)!=0u;
    if (measure || guardMarks) {
        unsigned live = 0;
        for (unsigned i=0; i<SWAP_LAYERS; ++i) {
            if (!surfaces[i]) continue;
            ++live;
            if (fShowFresh & (1u << i)) costSurface = surfaces[i];
        }
        if (live != 1 || !gpuReady) costSurface = nullptr;
        if (costSurface) markStart = __atomic_load_n(&costSurface->drawn, __ATOMIC_ACQUIRE);
    }
    if (measure) {
        fenceBegan = mach_absolute_time();
        cpuStart = (uint32_t)cpu_number();
        runtimeStart = thread_get_runtime_self();
    }
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		if (surfaces[layer] != NULL && !MiniIOSurfaceDrawn(surfaces[layer], gpuReady ? SWAP_GPU_MS : 0)) {
			static unsigned unfinishedReports;
			fStatGpuFailed++;

			if (unfinishedReports < 4) {
				unfinishedReports++;
				/* (printf, as the swap lines below: a serial console shows them) */
				printf("MiniIOMobileFramebuffer: swap %u: the GPU is not done with surface %u after %u ms; dropped, the "
				    "frame on the panel stays\n", swapWord(swap, SWAP_ID), swapWord(swap, SWAP_SURFACE(layer)), SWAP_GPU_MS);
			}
			fStatWaiting += mach_absolute_time() - began;
			/* nothing of it is read: only its queue slot is given back (the presenter drops its surfaces) */
			IOLockLock(fSwapLock);
			if (fSwapsInShow > 0u) {
				fSwapsInShow--;
			} else {
				fSwapFirst = (fSwapFirst + 1) % SWAP_QUEUE;
				fSwapsWaiting--;
			}
			fStatLost++;
			fReportLost++;
			IOLockWakeup(fSwapLock, &fSwapsWaiting, true);
			IOLockUnlock(fSwapLock);
			return;
		}
	}
    if (measure) {
        runtimeEnd = thread_get_runtime_self();
        cpuEnd = (uint32_t)cpu_number();
    }
    if (measure || guardMarks) {
        if (costSurface) markEnd = __atomic_load_n(&costSurface->drawn, __ATOMIC_ACQUIRE);
    }
	fStatWaiting += mach_absolute_time() - began;
	began = ready = mach_absolute_time();
	if (gOnTheBeat) {
		uint64_t period, aim, next;

		nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz(), &period);
		aim = period * 3 / 8;
		next = fReady;
		fReady = began;
		if (fBeat == 0 || began - next > period * 3 / 2) {
			fBeat = began;
		} else {
			for (next = fBeat + period; next < began; next += period) {
			}
			if (next - began > aim) {
				next -= (next - began - aim) / 8;
			} else {
				next += (aim - (next - began)) / 8;
			}
			clock_delay_until(next);
			fBeat = next;
			fStatOnBeat++;
			fStatBeatWait += mach_absolute_time() - began;
			began = mach_absolute_time();
		}
	}
	shown = began;
	/*
	 * The panel's readout this frame is for: the first that begins a lead after now. The lead grows
	 * by half a millisecond after a frame with a stripe written too late for it, and shrinks by a
	 * tenth of one after 60 frames in a row in time (a video panel: after 10): as little delay as
	 * there is room for. (A video panel's next readout begins as this one ends; a lead grown to 4.9 ms
	 * by 4 late frames in 1591 had every other frame miss the readout after it: the home screen's pages
	 * at 56 frames a second, logs/103400-run.log.)
	 */
	fScanTarget = 0;
	fScanLate = 0;
	/* (with flipping, a frame drawn here goes into a buffer the panel is not reading -- but for the firmware's buffer alone,
	 * no other made, and that one on the panel: then, as without flipping, behind the readout) */
	uint64_t unusedAddress;
	const bool intoShown = fFlipCount == 1 && fFrontSurface == NULL && fPendingSurface == NULL &&
	    (fPending == FLIP_NONE || fPending == 0) && scanoutOf(swap, surfaces, &unusedAddress) == NULL;
	if (gPanel.ok && fGraphics && (fFlipCount == 0 || intoShown)) {
		scanObserve();
		if (gPanel.ok) {
			uint64_t target = scanNextStart(began + fScanLead);

			/*
			 * Never the readout the frame before is for: that one would never be seen, written over
			 * before its readout. The one after it, then -- its stripes wait for that readout to
			 * pass, and the window server, its swap held meanwhile, keeps to the panel's pace.
			 */
			if (fScanLastTarget != 0 && target < fScanLastTarget + gPanel.period / 2) {
				target = fScanLastTarget + gPanel.period;
			}
			fScanTarget = fScanLastTarget = target;
		}
	}
	uint64_t lockStart = mach_absolute_time();
	IOLockLock(fLock);
	fStatLockTime += mach_absolute_time() - lockStart;
	if (gFps && (fSecStart == 0 || began - fSecStart >= usToAbs(1000000))) {
		/* a second over: said when anything moved in it (a still screen draws nothing, which is no frame rate) */
		if (fSecMovingFrames >= 2) {
			uint64_t moving_us = micros(fSecMoving), start_ms;

			absolutetime_to_nanoseconds(fSecStart, &start_ms);
			start_ms /= NSEC_PER_MSEC;
			IOLog("fps: %llu.%03llu: %u frames, %u.%u a second while moving (%u in %llu ms), longest %u ms, %u over 20 ms, %u over 34\n",
			    start_ms / 1000, start_ms % 1000, fSecFrames, moving_us ? (uint32_t) (fSecMovingFrames * 1000000ull / moving_us) : 0,
			    moving_us ? (uint32_t) (fSecMovingFrames * 10000000ull / moving_us % 10) : 0, fSecMovingFrames, moving_us / 1000,
			    fSecLongest, fSecLate, fSecLate2);
		}
		fSecStart = began;
		fSecMoving = 0;
		fSecFrames = fSecMovingFrames = fSecLongest = fSecLate = fSecLate2 = 0;
	}
	fSecFrames++;
	if (fLastFrame != 0) {
		absolutetime_to_nanoseconds(began - fLastFrame, &nanos);
		nanos /= NSEC_PER_MSEC;
		if (nanos >= FRAME_PAUSE) {
			fFramePauses++;
		} else {
			fFrameTimes[nanos < FRAME_TIMES ? nanos : FRAME_TIMES]++;
			fFrameLongest = nanos > fFrameLongest ? (uint32_t) nanos : fFrameLongest;
			fSecMoving += began - fLastFrame;
			fSecMovingFrames++;
			fSecLongest = nanos > fSecLongest ? (uint32_t) nanos : fSecLongest;
			fSecLate += nanos > 20;
			fSecLate2 += nanos > 34;
		}
	}
	fLastFrame = began;
	report = fSwapsShown < 8;
	if (report) {
		printf("MiniIOMobileFramebuffer: swap %u (#%u): surfaces %u %u %u %u, layers set 0x%x cleared 0x%x\n",
		    swapWord(swap, SWAP_ID), fSwapsShown, swapWord(swap, SWAP_SURFACE(0)), swapWord(swap, SWAP_SURFACE(1)),
		    swapWord(swap, SWAP_SURFACE(2)), swapWord(swap, SWAP_SURFACE(3)), set, swapWord(swap, SWAP_LAYERS_CLEARED));
	}
	fOver = false;
	/* A blank, partial, flipped, YUV or composited frame invalidates all rows.
	 * Only a successful full single-layer draw below re-arms the cache. */
	unsigned previousShares = fCachedShares;
	fCachedShares = 0;
	/* flipping: the frame goes into a buffer the panel is not reading (flipBack), whole and at once -- or, the window server's
	 * one surface over the display, is not drawn here at all: the pipe shows the surface itself (scanoutOf) */
	unsigned flipTo = FLIP_NONE;
	MiniIOSurface * scanned = NULL;
	uint64_t scannedAt = 0;
	if (fFlipCount != 0 && fGraphics) {
		flipSettle();
		if (fFlipCount != 0) {
			scanned = scanoutOf(swap, surfaces, &scannedAt);
			if (scanned == NULL) {
				flipTo = flipBack();
				fBase = fFlipVirt[flipTo];
			}
		}
	}
	/* more than one layer of pixels: the frame is put together in RAM first (fComposeBuffer) */
	fComposing = false;
	if (scanned != NULL) {
		layers = 1;
	} else {
	if (fBackBuffer == NULL) {
		unsigned drawn = 0;
		bool whole = false;

		for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
			MiniIOSurface * s = surfaces[layer];
			int32_t dst[4];

			if (s == NULL || swapWord(swap, SWAP_SURFACE(layer)) == 0) {
				continue;
			}
			drawn++;
			memcpy(dst, swap + SWAP_DEST(layer), sizeof(dst));
			whole = whole || (dst[0] <= 0 && dst[1] <= 0 && dst[2] >= (int32_t) fWidth && dst[3] >= (int32_t) fHeight) ||
			    (dst[2] <= 0 || dst[3] <= 0);
		}
		if (drawn > 1 && fComposeBuffer == NULL) {
			IOBufferMemoryDescriptor * memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut,
			    (vm_size_t) fPanelHeight * fRowBytes, 64);

			if (memory != NULL) {
				fComposeDescriptor = memory;
				fComposeBuffer = (uint8_t *) memory->getBytesNoCopy();
				bzero(fComposeBuffer, (size_t) fPanelHeight * fRowBytes);
				IOLog("MiniIOMobileFramebuffer: frames of more than one layer are put together in RAM (%u KB)\n",
				    (unsigned) (((size_t) fPanelHeight * fRowBytes) >> 10));
			}
		}
		if (drawn > 1 && fComposeBuffer != NULL) {
			fComposing = true;
			fBackBuffer = fComposeBuffer;
			if (!whole) {
				/* (no layer covers the screen: what none covers is black, not the frame before) */
				bzero(fComposeBuffer, (size_t) fPanelHeight * fRowBytes);
			}
		}
	}
	/* fb_yuv: the video layers first, under the rest (see gYUV) */
	for (unsigned layer = 0; gYUV != 0 && layer < SWAP_LAYERS; layer++) {
		MiniIOSurface * s = surfaces[layer];
		int32_t src[4], dst[4];

		if (s == NULL || s->info.planeCount != 2) {
			continue;
		}
		memcpy(src, swap + SWAP_SOURCE(layer), sizeof(src));
		memcpy(dst, swap + SWAP_DEST(layer), sizeof(dst));
		OSIncrementAtomic((volatile SInt32 *) &s->shownReading);
		MiniIOSurfaceInvalidateForCPU(s);
		if (drawYUV(s, src, dst)) {
			fOver = true;
		}
		OSDecrementAtomic((volatile SInt32 *) &s->shownReading);
		if (fHfiFlip && !fFlipQuiescing) {
			HakiosGPUScanoutEvent(SHOWN_RELEASE);
		}
	}
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		uint32_t sid = swapWord(swap, SWAP_SURFACE(layer));
		int32_t src[4], dst[4];
		MiniIOSurface * s;

		layers |= sid != 0 ? 1u << layer : 0;
		/* the frames' surfaces: is it a few, in turn? */
		for (unsigned i = 0; layer == 0 && sid != 0 && i < 8; i++) {
			if (fStatSurfaces[i] == 0 || fStatSurfaces[i] == sid) {
				fStatSurfaces[i] = sid;
				break;
			}
		}
		if (sid == 0) {
			/* the bottom layer taken away: nothing is shown, the screen is black */
			if (layer == 0 && (set & 1) && fGraphics && !fOver) {        /* (fb_yuv: not over the video drawn) */
				/*
				 * Plain aligned stores, not bzero: the panel's memory is device memory under the phone's
				 * hypervisor, and bzero's DC ZVA and unaligned stores fault there ("Unaligned kernel data
				 * abort" in IOMobileFramebuffer::show, the first time SpringBoard dropped the bottom layer).
				 */
				for (uint32_t y = 0; y < fPanelHeight; y++) {
					if (fBackBuffer != NULL) {
						bzero(fBackBuffer + (size_t) y * fRowBytes, (size_t) fPanelWidth * 4);
					} else {
						volatile uint64_t *row = (volatile uint64_t *) (fBase + (size_t) y * fRowBytes);
						for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
							row[x] = 0;
						}
					}
				}
			}
			continue;
		}
		memcpy(src, swap + SWAP_SOURCE(layer), sizeof(src));
		memcpy(dst, swap + SWAP_DEST(layer), sizeof(dst));
		s = surfaces[layer];
		if (report) {
			printf("MiniIOMobileFramebuffer: swap %u layer %u: surface %u%s (%ux%u '%c%c%c%c') "
			    "from %d,%d %dx%d to %d,%d %dx%d, layers set 0x%x\n", swapWord(swap, SWAP_ID), layer, sid,
			    s ? "" : " MISSING", s ? s->info.width : 0, s ? s->info.height : 0,
			    s ? (int) (s->info.pixelFormat >> 24 & 0xff) : '?', s ? (int) (s->info.pixelFormat >> 16 & 0xff) : '?',
			    s ? (int) (s->info.pixelFormat >> 8 & 0xff) : '?', s ? (int) (s->info.pixelFormat & 0xff) : '?',
			    src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3], set);
		}
		if (s == NULL) {
			continue;
		}
		if (s->info.bytesPerElement == 4 && s->info.planeCount == 0 && fOver) {
			/* fb_yuv: how much of this layer lets the video through, row by row, for the first swaps with one */
			static unsigned profiled;

			if (profiled < 3 && s->info.height != 0 &&
			    s->holds((uint64_t) (s->info.height - 1) * s->info.bytesPerRow, (uint64_t) s->info.width * 4)) {
				char line[512];
				size_t n = 0;
				const uint8_t * px = s->pixels();

				profiled++;
				for (uint32_t y = 0; px != NULL && y < s->info.height && n + 16 < sizeof(line); y += s->info.height >= 24 ? s->info.height / 24 : 1) {
					const uint32_t * row = (const uint32_t *) (px + (size_t) y * s->info.bytesPerRow);
					uint32_t clear = 0, solid = 0;

					for (uint32_t x = 0; x < s->info.width; x += 8) {
						uint32_t a = row[x] >> 24;
						clear += a == 0;
						solid += a == 255;
					}
					n += (size_t) snprintf(line + n, sizeof(line) - n, " %u:%u/%u", y, clear, solid);
				}
				IOLog("MiniIOMobileFramebuffer: fb_yuv: layer %u over the video (%ux%u), row: clear/opaque of every 8th pixel:%s\n",
				    layer, s->info.width, s->info.height, line);
			}
		}
		if (s->info.bytesPerElement == 4 && s->info.planeCount == 0) {
			if (!fGraphics) {
				/* the first picture: the kernel's text console must stop drawing over it */
				fGraphics = true;
				PE_initialize_console(NULL, kPEGraphicsMode);
				PE_initialize_console(NULL, kPEReleaseScreen);
			}
			OSIncrementAtomic((volatile SInt32 *) &s->shownReading);
			MiniIOSurfaceInvalidateForCPU(s);
			bool single = layer == 0 && !surfaces[1] && !surfaces[2] && !surfaces[3];
			drawLayer(s, src, dst, single, previousShares);
			OSDecrementAtomic((volatile SInt32 *) &s->shownReading);
			if (fHfiFlip && !fFlipQuiescing) {
				HakiosGPUScanoutEvent(SHOWN_RELEASE);
			}
			/*
			 * Every layer above goes over this one by its alpha (premultiplied), as the display's planes do: the window
			 * server leaves a hole in its frame where the layer below shows through. Copied as it was, the frame put
			 * black where Maps' map was.
			 */
			fOver = true;
			if (layer == 0) {
				recorded = s;   /* (recorded once the frame is in the panel's memory: see below) */
			}
		}
	}
	}       /* (scanned == NULL) */
	composed = mach_absolute_time();
	if (scanned == NULL) {
		copyBackBuffer();
	}
	if (fComposing) {
		fBackBuffer = NULL;
		fComposing = false;
	}
	bool captured = false;
	if (scanned != NULL) {
		captured = flipShowAndCapture(scanned, scannedAt);
	} else if (flipTo != FLIP_NONE) {
		flipShow(flipTo);
	}
	if (fHfiFlip && (scanned != NULL || flipTo != FLIP_NONE)) {
		uint64_t presentPhys = (scanned != NULL) ? scannedAt : fFlipPhys[flipTo];
		venice_mfb_record_swap(presentPhys);
	} else if (scanned != NULL) {
		hakios_display_present(scannedAt, scanned->info.width, scanned->info.height, scanned->info.bytesPerRow);
		venice_mfb_record_swap(scannedAt);
	} else {
		uint64_t presentPhys = (flipTo != FLIP_NONE) ? fFlipPhys[flipTo] : vinfo.v_physaddr;
		hakios_display_present(presentPhys, fPanelWidth, fPanelHeight, fRowBytes);
		venice_mfb_record_swap(presentPhys);
	}
	if (fScanTarget != 0) {
		uint64_t up = usToAbs(500), down = usToAbs(100), floor = usToAbs(1000), ceiling = usToAbs(8000);

		fStatScanFrames++;
		if (fScanLate != 0) {
			fStatScanLate++;
			fScanCleanFrames = 0;
			fScanLead = fScanLead + up < ceiling ? fScanLead + up : ceiling;
		} else if (++fScanCleanFrames >= (hakios_display_scan_video() ? 10u : 60u)) {
			fScanCleanFrames = 0;
			fScanLead = fScanLead > floor + down ? fScanLead - down : floor;
		}
		scanObserve();
	}
	/*
	 * Only now is the frame in the panel's memory: the swap after it may be handed over. Given back any
	 * earlier, the window server would draw a frame more ahead of the panel than fb_queue says.
	 */
    const bool sampleDepth = pressureEligible(gMfbDepthMode, gMfbAsyncSwap, swapQueue(), refreshHz());
    const uint64_t depthWaitUs = sampleDepth ? micros(ready - costStart) : 0;
    MfbDepth depthReport{};
    bool depthDue = false;
    IOLockLock(fSwapLock);
    if (sampleDepth) {
        if (fHfiFlip && !fFlipQuiescing && scanned && gpuReady && fSwapsInShow==1u) {
            if (guardPressure(&fDepth,guardMarks,costSurface && costSurface==scanned,
                    markStart,markEnd,fSwapsWaiting,depthWaitUs)) {
                ++gGuardEarly;
            } else {
                pressureStep(&fDepth,gMfbDepthMode,fSwapsWaiting+fSwapsInShow,fBlockedProducers,depthWaitUs);
            }
        } else {
            mfb_depth_clear(&fDepth);
        }
    }
    if (fSwapsInShow > 0u) {
		fSwapsInShow--;
	} else {
		fSwapFirst = (fSwapFirst + 1) % SWAP_QUEUE;
		fSwapsWaiting--;
	}
	IOLockWakeup(fSwapLock, &fSwapsWaiting, true);
	IOLockUnlock(fSwapLock);
	drawn = mach_absolute_time();
	fStatComposeTime += composed - shown;
	fStatPresentTime += drawn - composed;
    if (measure) {
        const MfbCostSlot &slot = gCostCurrent;
        MfbCostSample c;
        c.seq = fSwapsShown + 1u;
        c.shown = micros(shown);
        const uint32_t published = costSurface ? __atomic_load_n(&costSurface->drawn, __ATOMIC_ACQUIRE) : 0;
        const bool stillReady=hakios_gpu_ready();
        c.fence = mfb_cost_fence(costSurface != nullptr, costSurface == scanned, stillReady, markStart, markEnd, published);
        const unsigned reason=mfb_depth_reason(costSurface!=nullptr,costSurface==scanned,stillReady,markStart,markEnd,published);

        c.interval = prevShown ? mfb_cost_delta(micros(shown-prevShown)) : 0;
        c.callback = mfb_cost_delta(micros(slot.gap));
        c.enqueue = mfb_cost_delta(micros(slot.queued-slot.arrival));
        c.dispatch = mfb_cost_delta(micros(costStart-slot.queued));
        c.prep = mfb_cost_delta(micros(fenceBegan-costStart));
        c.wait = mfb_cost_delta(micros(ready-fenceBegan));
        c.runtime = runtimeEnd >= runtimeStart ? mfb_cost_delta(micros(runtimeEnd-runtimeStart)) : UINT32_MAX;
        c.pace = mfb_cost_delta(micros(shown-ready));
        c.compose = mfb_cost_delta(micros(composed-shown));
        c.publish = mfb_cost_delta(micros(drawn-composed));
        c.first_cpu = cpuStart;
        c.last_cpu = cpuEnd;
        if (mfb_cost_push(&gCostRing, gCostMode, &c)) __atomic_store_n(&gCostDone, 1u, __ATOMIC_RELAXED);
        if (gCostRing.count) {
            gMfbFenceCauses[(gCostRing.base+gCostRing.count-1u)%MFB_COST_MAX]=(uint8_t)reason;
        }
    }
	/* The panel submission and swap-slot wakeup have both occurred. Drain
	 * only frozen bytes, synchronously, before returning to the next swap. */
	if (captured) {
		mfbSnapDrain();
	}
	if (recorded != NULL) {
		record(recorded);
	}
	fSwapsShown++;
	if (gTouchLat) {
		hakios_tl("tl: v %u ready %llu shown %llu done %llu composed %llu target %llu late %u lead %llu\n",
		    swapWord(swap, SWAP_ID), micros(ready), micros(shown), micros(drawn), micros(composed),
		    fScanTarget != 0 ? micros(fScanTarget) : 0, fScanLate, micros(fScanLead));
	}
	if (layers != fLayersShown) {
		printf("MiniIOMobileFramebuffer: swap #%u: surfaces in layers 0x%x now (0x%x before): %u %u %u %u\n", fSwapsShown, layers,
		    fLayersShown, swapWord(swap, SWAP_SURFACE(0)), swapWord(swap, SWAP_SURFACE(1)), swapWord(swap, SWAP_SURFACE(2)),
		    swapWord(swap, SWAP_SURFACE(3)));
		fLayersShown = layers;
	}

	/* every five seconds in which something was drawn: how many frames, and what each cost here */
	fStatFrames++;
	fStatDrawing += mach_absolute_time() - began;
	if (fStatSince == 0) {
		fStatSince = began;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - fStatSince, &nanos);
	if (nanos >= 5 * NSEC_PER_SEC) {
		uint64_t drawing, waiting, beat;
		unsigned different;

		absolutetime_to_nanoseconds(fStatDrawing, &drawing);
		absolutetime_to_nanoseconds(fStatWaiting, &waiting);
		absolutetime_to_nanoseconds(fStatBeatWait, &beat);
		IOLog("MiniIOMobileFramebuffer: %u frames in %llu ms (%llu a second), %llu us each in the driver, after %llu us "
		    "waiting for the GPU and, %u of them, %llu us for the next refresh\n", fStatFrames, nanos / NSEC_PER_MSEC,
		    fStatFrames * NSEC_PER_SEC / nanos, drawing / fStatFrames / NSEC_PER_USEC,
		    waiting / fStatFrames / NSEC_PER_USEC, fStatOnBeat, fStatOnBeat ? beat / fStatOnBeat / NSEC_PER_USEC : 0);
		uint64_t cbGapTicks = 0, swapWaitTicks = 0;
		uint32_t cbGapCount = 0, swapWaitFrames = 0;
		IOLockLock(fSwapLock);
		cbGapTicks = fStatCbGapTicks;
		cbGapCount = fStatCbGapCount;
		swapWaitTicks = fStatSwapWaitTicks;
		swapWaitFrames = fStatSwapWaitFrames;
		fStatCbGapTicks = 0;
		fStatCbGapCount = 0;
		fStatSwapWaitTicks = 0;
		fStatSwapWaitFrames = 0;
        if (sampleDepth) { depthReport=fDepth; depthDue=true; }
		IOLockUnlock(fSwapLock);
		uint64_t scanWaitTicks = __atomic_exchange_n(&gStatScanWaitTicks, 0, __ATOMIC_RELAXED);
		uint64_t cbGapUs = cbGapCount ? (micros(cbGapTicks) / cbGapCount) : 0;
		uint64_t gpuWaitUs = micros(fStatWaiting) / fStatFrames;
		uint64_t swapWaitUs = swapWaitFrames ? (micros(swapWaitTicks) / swapWaitFrames) : 0;
		uint64_t teWaitUs = (micros(fStatBeatWait) + micros(scanWaitTicks)) / fStatFrames;
		if (fHfiFlip) {
			IOLog("VENICE-MFB-TIME: frames=%u compose_us=%llu submit_us=%llu rows_reused=%u/%u held=%u lost=%u late=%u hfiflip=1 retired=%llu scanned=%u cb_gap_us=%llu gpu_wait_us=%llu swap_wait_us=%llu te_wait_us=%llu\n",
			    fStatFrames, micros(fStatComposeTime) / fStatFrames, micros(fStatPresentTime) / fStatFrames,
			    fStatReused, fStatCached, fStatHeld, fStatLost, fStatSwapsLate,
			    fHfiRetiredCount, fStatScanned, cbGapUs, gpuWaitUs, swapWaitUs, teWaitUs);
		} else {
			IOLog("VENICE-MFB-TIME: frames=%u compose_us=%llu submit_us=%llu rows_reused=%u/%u held=%u lost=%u late=%u cb_gap_us=%llu gpu_wait_us=%llu swap_wait_us=%llu te_wait_us=%llu\n",
			    fStatFrames, micros(fStatComposeTime) / fStatFrames, micros(fStatPresentTime) / fStatFrames,
			    fStatReused, fStatCached, fStatHeld, fStatLost, fStatSwapsLate,
			    cbGapUs, gpuWaitUs, swapWaitUs, teWaitUs);
		}
		IOLog("VENICE-MFB-DRAW: partial_saved_px=%llu changed_row_px=%llu gpu_ready=%u named=%u new_mark=%u wait_failed=%u stale_drop=%u\n",
		    fStatPartialPixels, (uint64_t) (fStatCached - fStatReused) * fPanelWidth,
		    (unsigned) hakios_gpu_ready(), fStatGpuNamed, fStatGpuChanged, fStatGpuFailed, fStatStaleDropped);
		fStatPartialPixels = 0;
		fStatGpuNamed = fStatGpuChanged = fStatGpuFailed = fStatStaleDropped = 0;
		fStatReused = fStatCached = 0;
		fStatComposeTime = fStatPresentTime = 0;
		unsigned parallel = fStatParallel ? fStatParallel : 1;
		IOLog("VENICE-MFB-WORK: helpers=%u/%u parallel=%u/%u lock_us=%llu draw_us=%llu start_us=%llu main_us=%llu "
		    "join_us=%llu wake_us=%llu worker_us=%llu\n",
		    __atomic_load_n(&fHelpersStarted, __ATOMIC_ACQUIRE), fThreads - 1, fStatParallel, fStatDraws,
		    micros(fStatLockTime) / fStatFrames, micros(fStatDrawTime) / fStatFrames,
		    micros(fStatStartTime) / parallel, micros(fStatMainTime) / parallel, micros(fStatJoinTime) / parallel,
		    micros(fStatWakeTime) / parallel, micros(fStatWorkerTime) / parallel);
		fStatDraws = fStatParallel = 0;
		fStatLockTime = fStatDrawTime = fStatStartTime = fStatMainTime = fStatJoinTime = 0;
		fStatWakeTime = fStatWorkerTime = 0;
		IOLog("MiniIOMobileFramebuffer: %u swaps came before the GPU work of their surface, %u of them shown without it "
		    "(reused_0us=%u inflight_waited=%u inflight_timeout=%u inflight_wait_us=%llu)\n",
		    fStatStale, fStatStaleShown, fStatReusedZeroWait, fStatInflightWaited, fStatInflightTimeout,
		    micros(fStatInflightWaitTicks));
		if (fFlipCount != 0) {
			IOLog("MiniIOMobileFramebuffer: flipping: %u frames shown by address, %u of them the window server's surfaces as they are "
			    "(scanout); %u flushes not taken in 25 ms; %u underruns\n", fStatFlips, fStatScanned, fStatFlushLate, fStatUnderruns);
			fStatFlips = fStatFlipsOver = fStatUnderruns = fStatScanned = fStatFlushLate = 0;
		}
		if (surfaces[0] != NULL) {
			IOLog("MiniIOMobileFramebuffer: the last swap's surface %u: its last GPU submission %u (0: none ever named it)\n",
			    surfaces[0]->sid, surfaces[0]->drawn);
		}
		fStatSwapsLate = fStatStale = fStatStaleShown = 0;
		fStatReusedZeroWait = fStatInflightWaited = fStatInflightTimeout = 0;
		fStatInflightWaitTicks = 0;
		/*
		 * The last swap as it came, every five seconds rather than for the first eight: the
		 * first ones are lost from a long run's log, and with CoreAnimation's GPU renderer the
		 * panel stayed on the loader's picture through hundreds of swaps that each cost 0 us
		 * here -- swaps with no surface in them, or with one not found. The words of the header
		 * that are not zero, offset:value, for what the window server put where.
		 */
		{
			char words[400];
			unsigned at = 0;

			for (unsigned off = 0; off < 0x110 && at < sizeof(words) - 24; off += 4) {
				uint32_t w = swapWord(swap, off);

				if (w != 0) {
					at += (unsigned) snprintf(words + at, sizeof(words) - at, " %x:%x", off, w);
				}
			}
			words[at] = '\0';
			IOLog("MiniIOMobileFramebuffer: the last swap: surfaces %u %u %u %u (found %d %d %d %d); words%s\n",
			    swapWord(swap, SWAP_SURFACE(0)), swapWord(swap, SWAP_SURFACE(1)), swapWord(swap, SWAP_SURFACE(2)),
			    swapWord(swap, SWAP_SURFACE(3)), surfaces[0] != NULL, surfaces[1] != NULL, surfaces[2] != NULL,
			    surfaces[3] != NULL, words);
		}
		for (different = 0; different < 8 && fStatSurfaces[different] != 0; different++) {
		}
		if (different == 8 && fStatFrames > 8) {
			uint32_t made, freed, again;
			uint64_t making, freeing;

			/* (CoreAnimation has made itself a new surface for every frame: see "the frames' surfaces" above) */
			MiniIOSurfaceCost(&made, &making, &freed, &freeing, &again);
			IOLog("MiniIOMobileFramebuffer: the frames came in surfaces %u, %u, %u, %u, %u and on, none twice; in that time "
			    "%u surfaces of all kinds were made, in %llu us each (%u of them of memory kept from one before), and %u "
			    "freed, in %llu us each\n", fStatSurfaces[0], fStatSurfaces[1], fStatSurfaces[2], fStatSurfaces[3],
			    fStatSurfaces[4], made, making, again, freed, freeing);
		}
		bzero(fStatSurfaces, sizeof(fStatSurfaces));
		fStatHeld = fStatLost = fStatOnBeat = 0;
		fStatWaiting = fStatBeatWait = 0;
		reportFrameTimes();
		if (fDiff) {
			IOLog("MiniIOMobileFramebuffer: %llu pixels of the panel changed a frame, all within %u,%u to %u,%u\n",
			    fDiffPixels / fStatFrames, fDiffLeft, fDiffTop, fDiffRight, fDiffBottom);
			fDiffPixels = 0;
			fDiffLeft = fDiffTop = ~0u;
			fDiffRight = fDiffBottom = 0;
		}
		fStatFrames = 0;
		fStatDrawing = 0;
		fStatSince = 0;
	}
	IOLockUnlock(fLock);
    if (depthDue && gMfbGuard) {
        IOLog("MFB-Q3: mode=%u checks=%u miss=%u slots=%u early=%u\n",gMfbGuard,
            __atomic_load_n(&gGuardChecks,__ATOMIC_RELAXED),__atomic_load_n(&gGuardMiss,__ATOMIC_RELAXED),
            __atomic_load_n(&gGuardSlots,__ATOMIC_RELAXED),gGuardEarly);
    }
    if (depthDue && gMfbDepthMode==2u) {
        IOLog("MFB-Q2: depth=%u accepted1=%u enter=%u exit=%u front=%u reads=%u mark=%u reader=%u other=%u\n",
            pressureLimit(&depthReport,2u,3u),depthReport.shallow,depthReport.entered,depthReport.exited,
            __atomic_load_n(&gDepthHoldReason[0],__ATOMIC_RELAXED),__atomic_load_n(&gDepthHoldReason[1],__ATOMIC_RELAXED),
            __atomic_load_n(&gDepthHoldReason[2],__ATOMIC_RELAXED),__atomic_load_n(&gDepthHoldReason[3],__ATOMIC_RELAXED),
            __atomic_load_n(&gDepthHoldReason[4],__ATOMIC_RELAXED));
    } else if (depthDue) {
        IOLog("MFB-Q1: depth=%u accepted2=%u enter=%u exit=%u\n",
            mfb_depth_target(&depthReport,3u),depthReport.shallow,depthReport.entered,depthReport.exited);
    }
    // Only after the capture closes. Never print under fLock/fSwapLock.
    if (gCostMode && gCostRing.count == MFB_COST_MAX && gCostRing.sent < MFB_COST_MAX) {
        if (!gCostRing.sent) {
            unsigned counts[4]={};
            for (unsigned i=0;i<MFB_COST_MAX;++i) counts[gMfbFenceCauses[i]]++;
            IOLog("MFB-QC: stable=%u other=%u wait_change=%u post_change=%u\n",
                counts[0],counts[1],counts[2],counts[3]);
        }
        const MfbCostSample *c = mfb_cost_next(&gCostRing);
        if (c) IOLog("MFB-C1: %u %llu %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
            c->seq,c->shown,c->fence,c->interval,c->callback,c->enqueue,c->dispatch,c->prep,c->wait,
            c->runtime,c->pace,c->compose,c->publish,c->first_cpu,c->last_cpu);
    }
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

class IOMobileFramebufferUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IOMobileFramebufferUserClient);

	task_t                  fTask;
	IOMobileFramebuffer *   fOwner;
	IOLock *                fLock;
	mach_port_t             fPorts[kFBNotifyTypes];
	mach_vm_address_t       fCallbacks[kFBNotifyTypes];
	io_user_reference_t     fRefcons[kFBNotifyTypes];
	thread_call_t           fVSyncCall;
	uint64_t                fVSyncCount;
	uint64_t                fVSyncTime;             /* when the refresh being waited for is due */
	uint64_t                fVSyncPeriod;           /* refresh period in mach_absolute_time ticks */
	struct mfb_vsync_observation fVSyncObservation;
	uint64_t                fVSyncTenMs, fVSyncWindow;
	uint32_t                fVSyncClient;
	bool                    fVSyncRunning;
	bool                    fClosed;

	static void vsyncFired(thread_call_param_t self, thread_call_param_t unused);
	void vsync(void);
	void armVSync(void);
	void notifyPowerComplete(uint32_t state, uint64_t seq, IOReturn status);

public:
	virtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
private:
	IOReturn method(uint32_t selector, IOExternalMethodArguments * args);
};

OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient, IOUserClient);

bool
IOMobileFramebufferUserClient::initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
		return false;
	}
	/*
	 * (held, not only named: the send rights it makes go into this task's space. A program that hands its connection to
	 * another and exits is gone before the connection is, and the other's calls must not find a task that has been freed)
	 */
	fVSyncClient = (uint32_t)proc_selfpid();
	fTask = owningTask;
	task_reference(fTask);
	{
		char procname[32] = "?";
		proc_selfname(procname, sizeof(procname));
		IOLog("MiniIOMobileFramebuffer: opened by %s[%d], type %u\n", procname, proc_selfpid(), (unsigned) type);
	}
	return true;
}

bool
IOMobileFramebufferUserClient::start(IOService * provider)
{
	fOwner = OSDynamicCast(IOMobileFramebuffer, provider);
	if (fOwner == NULL || !IOUserClient::start(provider)) {
		return false;
	}
	fOwner->hfiFlipLazyStart();
	mfb_vsync_clear(&fVSyncObservation);
	fVSyncTenMs = usToAbs(10000u);
	fVSyncWindow = usToAbs(5000000u);
	fLock = IOLockAlloc();
	fVSyncCall = thread_call_allocate(&IOMobileFramebufferUserClient::vsyncFired, this);
	return fLock != NULL && fVSyncCall != NULL;
}

IOReturn
IOMobileFramebufferUserClient::clientClose(void)
{
	if (fLock != NULL) {
		IOLockLock(fLock);
		fClosed = true;
		IOLockUnlock(fLock);
	}
	if (fVSyncCall != NULL) {
		thread_call_cancel_wait(fVSyncCall);
	}
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
IOMobileFramebufferUserClient::free(void)
{
	if (fVSyncCall != NULL) {
		thread_call_cancel_wait(fVSyncCall);
		thread_call_free(fVSyncCall);
		fVSyncCall = NULL;
	}
	for (unsigned i = 0; i < kFBNotifyTypes; i++) {
		if (fPorts[i] != NULL) {
			releaseNotificationPort(fPorts[i]);
			fPorts[i] = NULL;
		}
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	if (fTask != NULL) {
		task_deallocate(fTask);
		fTask = NULL;
	}
	IOUserClient::free();
}

IOReturn
IOMobileFramebufferUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon)
{
	mach_port_t old;

	IOLog("MiniIOMobileFramebuffer: notification port for type %u\n", (unsigned) type);
	if (type >= kFBNotifyTypes) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fLock);
	old = fPorts[type];
	fPorts[type] = port;
	if (type == kFBNotifyVSync && old != port) {
		mfb_vsync_pause(&fVSyncObservation);
	}
	if (type == kFBNotifyVSync && port != NULL && fCallbacks[type] != 0 && !fVSyncRunning && !fClosed) {
		/* (the refreshes asked for before there was a port to send them to stopped at the first: started again) */
		fVSyncRunning = true;
		armVSync();
	}
	IOLockUnlock(fLock);
	if (old != NULL) {
		releaseNotificationPort(old);
	}
	return kIOReturnSuccess;
}

void
IOMobileFramebufferUserClient::vsyncFired(thread_call_param_t self, thread_call_param_t unused)
{
	((IOMobileFramebufferUserClient *) self)->vsync();
}

/* With the lock held. */
void
IOMobileFramebufferUserClient::armVSync(void)
{
	uint64_t period, now = mach_absolute_time();

	/* one refresh after the last, not after whenever we got round to this: the rate does not drift */
	if (gPanel.ok) {
		/*
		 * The panel's own refresh: the next of its readouts to begin, at least half a refresh after
		 * the one told last (none twice, and none left out for a timer that ran late)
		 */
		scanObserve();
		period = gPanel.period;
		if (gPanel.ok && period != 0) {
			uint64_t next = scanNextStart(now + usToAbs(500));

			if (fVSyncTime != 0 && next < fVSyncTime + period / 2) {
				next += period;
			}
			fVSyncPeriod = period;
			fVSyncTime = next;
			thread_call_enter_delayed(fVSyncCall, fVSyncTime);
			return;
		}
	}
	nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz(), &period);
	fVSyncPeriod = period;
	fVSyncTime += period;
	if (fVSyncTime <= now || fVSyncTime > now + 2 * period) {
		fVSyncTime = now + period;
	}
	thread_call_enter_delayed(fVSyncCall, fVSyncTime);
}

/*
 * One refresh: tell the client via OSAsyncReference64 (6 words).
 * 24C69 IOMobileFramebuffer (0x22feed1e0..0x22feed234) & QuartzCore (0x1843190d4)
 * unpack args[0..1] = VSync seed, args[2..3] = VSync timestamp, and
 * args[4..5] = refresh period in mach_absolute_time ticks (target = ts + period).
 */
void
IOMobileFramebufferUserClient::vsync(void)
{
	OSAsyncReference64 ref;
	io_user_reference_t args[6];
	uint64_t packed[6];
	uint64_t now;
	uint64_t period;
	bool send = false;

	const uint64_t entry = mach_absolute_time(); /* timer callback, before taking the per-client lock */
	bool report = false;
	struct mfb_vsync_observation sample;
	IOLockLock(fLock);
	now = fVSyncTime;
	period = fVSyncPeriod;
	if (period == 0) {
		nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz(), &period);
	}
	if (fClosed || fCallbacks[kFBNotifyVSync] == 0 || fPorts[kFBNotifyVSync] == NULL) {
		fVSyncRunning = false;
		mfb_vsync_pause(&fVSyncObservation);
	} else {
		fVSyncCount++;
		setAsyncReference64(ref, fPorts[kFBNotifyVSync], fCallbacks[kFBNotifyVSync], fRefcons[kFBNotifyVSync], fTask);
		mfb_vsync_pack_24c69(fVSyncCount, now, period, gMfbLegacyVsync != 0u, packed);
		for (unsigned i = 0; i < 6u; i++) {
			args[i] = (io_user_reference_t) packed[i];
		}
		send = true;
		armVSync();
		/*
		 * sent with the lock held: registerNotificationPort() swaps the port under it and lets the old one go after, and
		 * a send after the lock was let go could be to a port freed meanwhile. (The send drops rather than waits: it does
		 * not hold the lock for long.)
		 */
		const IOReturn kr = sendAsyncResult64WithOptions(ref, kIOReturnSuccess, args, 6, kIOUserNotifyOptionCanDrop);
		if (fOwner->fObserveNativeVSync && mfb_vsync_record(&fVSyncObservation, entry, now,
		    fVSyncTime, period, fVSyncTenMs, fVSyncWindow, (uint32_t)kr)) {
			if (__atomic_load_n(&gMfbVsyncLogCount, __ATOMIC_RELAXED) < MFB_VSYNC_LOG_LIMIT &&
			    __atomic_fetch_add(&gMfbVsyncLogCount, 1u, __ATOMIC_RELAXED) < MFB_VSYNC_LOG_LIMIT) {
				sample = fVSyncObservation;
				report = true;
			}
			mfb_vsync_roll(&fVSyncObservation, entry);
		}
	}
	IOLockUnlock(fLock);
	if (report) {
		/* The timer has already been rearmed and the original result sent. */
		IOLog(MFB_VSYNC_LOG_FMT, mfb_vsync_limit(fVSyncClient), mfb_vsync_limit(micros(entry) / 1000000u),
		    mfb_vsync_limit(sample.calls), mfb_vsync_limit(sample.gaps), mfb_vsync_limit(sample.lt10),
		    mfb_vsync_limit(sample.missed), mfb_vsync_limit(sample.gaps ? micros(sample.sum_gap) / sample.gaps : 0),
		    mfb_vsync_limit(micros(sample.sum_late) / sample.calls), mfb_vsync_limit(micros(sample.worst_late)),
		    mfb_vsync_limit(sample.early), mfb_vsync_limit(period), mfb_vsync_limit(sample.errors), sample.last_error);
	}
	if (send) {
		uint64_t late;

		absolutetime_to_nanoseconds(mach_absolute_time() - now, &late);
		if (gTouchLat && late > NSEC_PER_MSEC) {
			/* tl: y COUNT due DUE late US: a refresh told to the window server over a millisecond late */
			hakios_tl("tl: y %llu due %llu late %llu\n", fVSyncCount, micros(now), late / NSEC_PER_USEC);
		}
	} else if (gTouchLat) {
		hakios_tl("tl: Y off at %llu\n", micros(mach_absolute_time()));
	}
}

void
IOMobileFramebufferUserClient::notifyPowerComplete(uint32_t state, uint64_t seq, IOReturn status)
{
	uint32_t type = gMfbPwrNotifyType;
	OSAsyncReference64 ref;
	io_user_reference_t args[4];

	if (type >= kFBNotifyTypes || type == kFBNotifyVSync) {
		return;
	}
	IOLockLock(fLock);
	if (!fClosed && fPorts[type] != NULL && fCallbacks[type] != 0) {
		setAsyncReference64(ref, fPorts[type], fCallbacks[type], fRefcons[type], fTask);
		args[0] = state;
		args[1] = (uint32_t) seq;
		args[2] = (uint32_t) (seq >> 32);
		args[3] = (uint32_t) status;
		sendAsyncResult64WithOptions(ref, status, args, 4, kIOUserNotifyOptionCanDrop);
	}
	IOLockUnlock(fLock);
}

/*
 * A call made asynchronously hands over a send right to its wake port, which is the driver's once the call succeeds
 * (MIG takes it back only on an error). None of these calls keeps it -- the answers go to the notification ports -- so it
 * is given back here, or every such call would leave a port behind for good.
 */
IOReturn
IOMobileFramebufferUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	IOReturn result;

	/*
	 * (closed: its program is gone, or let go of it. Whoever else has the connection still -- it was handed on -- is not
	 * served in its place: the answers would be made in the space of the task that opened it)
	 */
	IOLockLock(fLock);
	result = fClosed ? kIOReturnNotOpen : kIOReturnSuccess;
	IOLockUnlock(fLock);
	if (result == kIOReturnSuccess) {
		result = method(selector, args);
	}

	(void) dispatch;
	(void) target;
	(void) reference;
	if (result == kIOReturnSuccess && args->asyncWakePort != MACH_PORT_NULL) {
		releaseAsyncReference64(args->asyncReference);
	}
	return result;
}

IOReturn
IOMobileFramebufferUserClient::method(uint32_t selector, IOExternalMethodArguments * args)
{
	const uint64_t * in = args->scalarInput;
	uint64_t * out = args->scalarOutput;
	MiniIOSurface * s;

	if (selector < 128 && gFBCalls[selector] < gFBTrace) {
		char procname[32] = "?";

		gFBCalls[selector]++;
		proc_selfname(procname, sizeof(procname));
		/* printf and not IOLog: both reach the kernel's log, which the loader brings back from the
		 * phone, and only printf reaches a serial console -- QEMU's, where these lines are how one
		 * sees whether the window server swaps at all */
		printf("MiniIOMobileFramebuffer: %s[%d] selector %u (scalars %u in [0x%llx 0x%llx 0x%llx 0x%llx], %u out; "
		    "structure %u in, %u out)\n", procname, proc_selfpid(), selector, args->scalarInputCount,
		    args->scalarInputCount > 0 ? in[0] : 0, args->scalarInputCount > 1 ? in[1] : 0,
		    args->scalarInputCount > 2 ? in[2] : 0, args->scalarInputCount > 3 ? in[3] : 0, args->scalarOutputCount,
		    args->structureInputSize, args->structureOutputSize);
	}

	switch (selector) {
	case kFBMethodGetDisplaySize:                   /* out: width, height */
		if (args->scalarOutputCount < 2) {
			return kIOReturnBadArgument;
		}
		out[0] = fOwner->fWidth;
		out[1] = fOwner->fHeight;
		args->scalarOutputCount = 2;
		return kIOReturnSuccess;

	case kFBMethodGetID:
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = 1;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodIsMainDisplay:                    /* 24C69 0x22febd1bc: out[0] == 1 for primary display */
	case kFBMethodGetDigitalOutState:               /* 24C69 0x22febc73c: out[0] == 1 active/connected */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = 1;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodSetDisplayDevice:                 /* 24C69 0x22fee5bc4: persist active display device */
		{
			uint32_t dev = args->scalarInputCount >= 1 ? (uint32_t) in[0] : 0u;
			IOLockLock(fOwner->fLock);
			mfb_digital_out_set_device(&fOwner->fDigitalOut, dev);
			IOLockUnlock(fOwner->fLock);
		}
		return kIOReturnSuccess;

	case kFBMethodSetDigitalOutMode:                /* 24C69 0x22fee5be0: validate & persist (color_id, timing_id) */
		if (args->scalarInputCount < 2) {
			return kIOReturnBadArgument;
		}
		{
			uint32_t colorId = (uint32_t) in[0];
			uint32_t timingId = (uint32_t) in[1];
			bool ok;
			uint32_t dev, cnt;
			IOLockLock(fOwner->fLock);
			ok = mfb_digital_out_set_mode(&fOwner->fDigitalOut, colorId, timingId);
			dev = fOwner->fDigitalOut.display_device;
			cnt = fOwner->fDigitalOut.set_mode_count;
			IOLockUnlock(fOwner->fLock);
			if (!ok) {
				return kIOReturnBadArgument;
			}
			if (cnt <= 4u) {
				IOLog("MiniIOMobileFramebuffer: digital_out set_mode color=%u timing=%u dev=%u (#%u)\n",
				    colorId, timingId, dev, cnt);
			}
			fOwner->setProperty("DPTimingModeId", timingId, 32);
		}
		return kIOReturnSuccess;

	case kFBMethodGetColorRemapMode:                /* 24C69 0x22fee931c: 0 = default SDR/sRGB remap */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = 0;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodGetDisplayArea:                   /* 24C69 0x22fee9cd0: struct { float width_mm; float height_mm; } */
		if (args->structureOutput == NULL || args->structureOutputSize < 8) {
			return kIOReturnBadArgument;
		}
		{
			uint32_t areaBits[2] = { 0u, 0u };
			uint32_t dpi = kFBDotsPerInch * fOwner->fWidth / kFBDefaultWidth;
			mfb_display_area_mm_f32_bits(fOwner->fWidth, fOwner->fHeight, dpi, &areaBits[0], &areaBits[1]);
			bzero(args->structureOutput, args->structureOutputSize);
			memcpy(args->structureOutput, areaBits, sizeof(areaBits));
		}
		return kIOReturnSuccess;

	case kFBMethodGetDotPitch:                      /* out: pixels per inch */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = kFBDotsPerInch * fOwner->fWidth / kFBDefaultWidth;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodGetLayerDefaultSurface:           /* in: size wanted (or 0, 0); out: a send right for the surface */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		s = fOwner->defaultSurface();
		if (s == NULL) {
			return kIOReturnNoMemory;
		}
		out[0] = MiniIOSurfaceMakeSendRight(fTask, s);
		args->scalarOutputCount = 1;
		return out[0] != 0 ? kIOReturnSuccess : kIOReturnNoMemory;

	case kFBMethodSwapBegin:                        /* out: the number of the new swap */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = OSIncrementAtomic(&fOwner->fSwapID) + 1;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodSwapEnd:
		if (args->structureInput == NULL || args->structureInputSize < SWAP_SIZE) {
			IOLog("MiniIOMobileFramebuffer: swap request of %u bytes, expected %u\n", args->structureInputSize, SWAP_SIZE);
			return kIOReturnBadArgument;
		}
		if (args->structureInputSize >= SWAP27_3_SIZE) {
			/*
			 * iOS 27.3 (24C69) request (0x830 bytes) places these fields 0x88 bytes further on than
			 * Darwin 16.5 (kern_SwapBegin/SwapEnd/SwapSetLayer in 24C69 IOMobileFramebuffer.framework).
			 */
			uint8_t old[SWAP_SIZE];

			memcpy(old, (const uint8_t *) args->structureInput + SWAP27_3_SHIFT, SWAP_SIZE);
			fOwner->present(old);
			return kIOReturnSuccess;
		}
		if (args->structureInputSize >= SWAP26_SIZE) {
			/*
			 * Darwin 26's request (0x588 bytes) is Darwin 16.5's with 0x48 bytes more ahead of the swap's own
			 * fields: the ID, the layers' surfaces, source rectangles, flags, destination rectangles and the
			 * masks of the layers set and cleared all sit 0x48 further on (kern_SwapBegin/SwapSetLayer in
			 * IOMobileFramebuffer.framework). Seen from there it is the old one.
			 */
			uint8_t old[SWAP_SIZE];

			memcpy(old, (const uint8_t *) args->structureInput + SWAP26_SHIFT, SWAP_SIZE);
			fOwner->present(old);
			return kIOReturnSuccess;
		}
		fOwner->present((const uint8_t *) args->structureInput);
		return kIOReturnSuccess;

	case kFBMethodSwapWait:                         /* a swap is on the screen as soon as it is made */
		if (gTouchLat) {
			hakios_tl("tl: w %llu %#llx %#llx at %llu\n", args->scalarInputCount > 0 ? in[0] : 0,
			    args->scalarInputCount > 1 ? in[1] : 0, args->scalarInputCount > 2 ? in[2] : 0, micros(mach_absolute_time()));
		}
		return kIOReturnSuccess;
	case kFBMethodSwapSignal:
	case kFBMethodSwapCancel:
	case kFBMethodSwapCancelAll:
	case kFBMethodRequestPowerChange:
		if (!fOwner->fNativeBacklight) {
			return kIOReturnSuccess;
		}
		{
			uint64_t req = args->scalarInputCount > 0 ? in[0] : MFB_PWR_ON;
			uint32_t state = MFB_PWR_ON;
			uint64_t seq = 0;
			IOReturn ret = fOwner->requestPowerChange(req, &state, &seq);

			if (args->asyncWakePort != MACH_PORT_NULL) {
				io_user_reference_t asyncArgs[3] = { state, (io_user_reference_t) seq, (io_user_reference_t) ret };
				sendAsyncResult64WithOptions(args->asyncReference, ret, asyncArgs, 3, kIOUserNotifyOptionCanDrop);
			}
			notifyPowerComplete(state, seq, ret);
			if (args->scalarOutputCount >= 1) {
				out[0] = state;
				args->scalarOutputCount = 1;
			}
			return ret;
		}
	case kFBMethodChangeFrameInfo:
		return kIOReturnSuccess;

	case kFBMethodNotifications:                    /* in: callback (0 = off), its argument, type, 0 */
		if (args->scalarInputCount < 3 || in[2] >= kFBNotifyTypes) {
			return kIOReturnBadArgument;
		}
		IOLockLock(fLock);
		if (in[2] == kFBNotifyVSync && fCallbacks[in[2]] != in[0]) {
			mfb_vsync_pause(&fVSyncObservation);
		}
		fCallbacks[in[2]] = in[0];
		fRefcons[in[2]] = in[1];
		if (in[2] == kFBNotifyVSync && gTouchLat) {
			hakios_tl("tl: Y %s at %llu\n", in[0] != 0 ? (fVSyncRunning ? "on-running" : "on") : "asked-off",
			    micros(mach_absolute_time()));
		}
		if (in[2] == kFBNotifyVSync && in[0] != 0 && !fVSyncRunning && !fClosed) {
			fVSyncRunning = true;
			armVSync();
		}
		IOLockUnlock(fLock);
		return kIOReturnSuccess;

	case kFBMethodSupportedFrameInfo:               /* in: type; out: how many, and their tags: none */
		if (args->scalarOutputCount >= 1) {
			out[0] = 0;
			args->scalarOutputCount = 1;
		}
		if (args->structureOutput != NULL) {
			bzero(args->structureOutput, args->structureOutputSize);
		}
		return kIOReturnSuccess;

	case kFBMethodGetBlock:                         /* in: which block; out: its bytes */
		if (args->structureOutput == NULL) {
			return kIOReturnBadArgument;
		}
		bzero(args->structureOutput, args->structureOutputSize);
		if (args->scalarInputCount >= 1) {
			struct mfb_digital_out_state snap;
			IOLockLock(fOwner->fLock);
			snap = fOwner->fDigitalOut;
			IOLockUnlock(fOwner->fLock);
			(void) mfb_digital_out_pack_block(&snap, in[0], (uint8_t *) args->structureOutput,
			    args->structureOutputSize);
		}
		return kIOReturnSuccess;

	case kFBMethodGetCurrentAbsoluteTime:
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = mach_absolute_time();
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	default:
		break;
	}

	if (selector < 128 && !(gFBLogged[selector / 64] & (1ULL << (selector % 64)))) {
		gFBLogged[selector / 64] |= 1ULL << (selector % 64);
		IOLog("MiniIOMobileFramebuffer: selector %u not implemented (scalars %u in [0x%llx 0x%llx 0x%llx], %u out; "
		    "structure %u in, %u out)\n", selector, args->scalarInputCount, args->scalarInputCount > 0 ? in[0] : 0,
		    args->scalarInputCount > 1 ? in[1] : 0, args->scalarInputCount > 2 ? in[2] : 0, args->scalarOutputCount,
		    args->structureInputSize, args->structureOutputSize);
	}
	/* a request that only sets something is accepted; one that wants an answer gets zeros */
	if (args->scalarOutputCount != 0) {
		bzero(out, args->scalarOutputCount * sizeof(out[0]));
	}
	if (args->structureOutput != NULL && args->structureOutputSize != 0) {
		bzero(args->structureOutput, args->structureOutputSize);
	}
	return kIOReturnSuccess;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * IOMobileFramebuffer.framework counts the displays it should wait for by looking for
 * children of /arm-io in the device tree whose device_type is "display-subsystem".
 */
static void
publishDisplayNode(void)
{
	IORegistryEntry * armio = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
	IORegistryEntry * node;
	OSDictionary * props;
	OSData * data;

	if (armio == NULL) {
		IOLog("MiniIOMobileFramebuffer: no /arm-io in the device tree\n");
		return;
	}
	node = OSTypeAlloc(IORegistryEntry);
	props = OSDictionary::withCapacity(4);
	if (node != NULL && props != NULL) {
		data = OSData::withBytes("display-subsystem", sizeof("display-subsystem"));
		props->setObject("device_type", data);
		OSSafeReleaseNULL(data);
		data = OSData::withBytes("hakios,framebuffer", sizeof("hakios,framebuffer"));
		props->setObject("compatible", data);
		OSSafeReleaseNULL(data);
		data = OSData::withBytes("disp0", sizeof("disp0"));
		props->setObject("name", data);
		OSSafeReleaseNULL(data);
		if (node->init(props)) {
			node->setName("disp0");
			node->attachToParent(armio, gIODTPlane);
		}
	}
	OSSafeReleaseNULL(props);
	OSSafeReleaseNULL(node);
	armio->release();
}

/*
 * The graphics accelerator. There is none, but CoreAnimation waits half a minute for a
 * service of this class to appear before it looks for a GPU at all (once per process). An
 * accelerator without the properties that name its Metal and OpenGL ES drivers is passed
 * over by both, which leaves CoreAnimation with its software renderer, as before.
 *
 * With boot-arg metal=1 the service names our Metal plug-in from the start: MetalPluginName
 * "HakiosMetal", MetalPluginClassName "HakiosMetalDevice" (components/metal/plugin/plugin/HakiosMetalCA.m, installed as
 * /System/Library/Extensions/HakiosMetal.bundle), and a program that asks Metal for a device gets
 * ours -- CoreAnimation in backboardd among them, which then draws the screen with the GPU. A user
 * process may also remove the two, or put them back as they were (setProperties below): removing
 * them is the way back to the software renderer without a reboot. Without metal=1 (the default)
 * nothing changes: CoreAnimation keeps its software renderer, as in the RAM-only release. See
 * Documentation/metal-glass.md.
 */

/* Metal's step 2 reads exactly these two, in this order, off this service (docs/metal.md 1). */
#define kAcceleratorPluginNameKey      "MetalPluginName"
#define kAcceleratorPluginClassNameKey "MetalPluginClassName"
/* ... and the only values they take here: Arcturus Engine's plug-in (components/metal/plugin).
 * Keep kAcceleratorPluginName as "HakiosMetal" so existing flashed system volumes (/System/Library/Extensions/HakiosMetal.bundle)
 * resolve via /hakios/lib/HakiosMetal.bundle -> ArcturusEngine.bundle and instantiate ArcturusDevice. */
#define kAcceleratorPluginName         "HakiosMetal"
#define kAcceleratorPluginClassName    "ArcturusDevice"

static bool gAcceleratorTakesProperties;        /* boot-arg metal=1 */

class IOAcceleratorES : public IOService
{
	OSDeclareDefaultStructors(IOAcceleratorES);

public:
	virtual IOReturn setProperties(OSObject * properties) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOAcceleratorES, IOService);

/*
 * Switch Metal's own device discovery on, from user space: IORegistryEntrySetCFProperties() with
 * MetalPluginName and MetalPluginClassName. Metal reads the first (getMetalPluginClassForService,
 * 0x181a39ba4), builds "/System/Library/Extensions/" + it + ".bundle", opens that with NSBundle
 * and takes the class the second names; with the first missing it returns nil before it even
 * reads the second, and that single `cbz` is where the chain breaks on this port today.
 *
 * This method is the only thing that was in the way. IORegistryEntry::setProperties is
 * "return kIOReturnUnsupported" (IORegistryEntry.cpp) and IOService does not override it; the
 * MAC check in front of the call has no policy to ask, because this kernel registers no iokit
 * hook (bsd/kern/kern_minimac.c); and this service carries no property whitelist.
 *
 * Why it is gated on a boot-arg, which is a measured risk and not caution in general
 * (docs/metal.md 10.14): the conditions Metal puts on a device object are asserts, not soft
 * refusals (10.2-10.3). A process that asks Metal and is handed a half-made device does not
 * degrade to another renderer -- it aborts ("Assertion failed: ([self
 * conformsToProtocol:@protocol(MTLDeviceSPI)])", "failed assertion _limits.maxColorAttachments
 * > 0"), and an aborting daemon is restarted by launchd, which is a loop. Published instead at
 * registerService() time, the properties would exist before launchd, backboardd and SpringBoard
 * are born, so each of the three would take the Metal road on its first call, with nobody left
 * to read the log. Behind a boot-arg, a machine that has them is a machine booted on purpose to
 * have them, and the first such boot is meant to be RC=rc.darwin, where launchd is never born.
 *
 * An empty string removes a property rather than setting it. That is the way out of the loop
 * above without a reboot: the properties live only in the registry, so processes started after
 * they are gone go back to the software road.
 *
 * Everything else is refused, and refused whole, before anything is set: every process on the
 * machine can reach this method and the only thing it exists for is this one switch. That goes for
 * the values too: each property is either our plug-in's own name (kAcceleratorPluginName,
 * kAcceleratorPluginClassName) or empty. Metal makes a path of the first, so any other string
 * -- "../../../tmp/x", say -- would have every process that asks Metal for a device afterwards
 * load a bundle of the sender's choosing; compared whole with our name, no "/" or ".." gets by.
 */
IOReturn
IOAcceleratorES::setProperties(OSObject * properties)
{
	OSDictionary * dict = OSDynamicCast(OSDictionary, properties);
	OSCollectionIterator * keys;
	OSObject * next;
	char who[32] = "?";

	if (!gAcceleratorTakesProperties) {
		static unsigned said;

		if (said++ < 4) {
			proc_selfname(who, sizeof(who));
			IOLog("IOAcceleratorES: %s asks to set properties on it; boot-arg arcturus=1 was not given\n", who);
		}
		return kIOReturnUnsupported;
	}
	if (dict == NULL || dict->getCount() == 0) {
		return kIOReturnBadArgument;
	}
	keys = OSCollectionIterator::withCollection(dict);
	if (keys == NULL) {
		return kIOReturnNoMemory;
	}
	proc_selfname(who, sizeof(who));
	while ((next = keys->getNextObject()) != NULL) {
		const OSSymbol * key = OSDynamicCast(OSSymbol, next);

		if (key == NULL || (!key->isEqualTo(kAcceleratorPluginNameKey) &&
		    !key->isEqualTo(kAcceleratorPluginClassNameKey))) {
			IOLog("IOAcceleratorES: refusing what %s sent: only " kAcceleratorPluginNameKey " and "
			    kAcceleratorPluginClassNameKey " are taken here\n", who);
			keys->release();
			return kIOReturnUnsupported;
		}
		OSString * value = OSDynamicCast(OSString, dict->getObject(key));

		if (value == NULL) {
			IOLog("IOAcceleratorES: refusing \"%s\" from %s: ArcturusEngine reads it as a CFString\n",
			    key->getCStringNoCopy(), who);
			keys->release();
			return kIOReturnBadArgument;
		}
		if (value->getLength() != 0 && !value->isEqualTo(key->isEqualTo(kAcceleratorPluginNameKey) ?
		    kAcceleratorPluginName : kAcceleratorPluginClassName)) {
			IOLog("IOAcceleratorES: refusing %s from %s: it is \"%s\" or nothing\n", key->getCStringNoCopy(), who,
			    key->isEqualTo(kAcceleratorPluginNameKey) ? kAcceleratorPluginName : kAcceleratorPluginClassName);
			keys->release();
			return kIOReturnBadArgument;
		}
	}
	keys->reset();
	while ((next = keys->getNextObject()) != NULL) {
		const OSSymbol * key = OSDynamicCast(OSSymbol, next);
		OSString * value = OSDynamicCast(OSString, dict->getObject(key));

		if (value->getLength() == 0) {
			removeProperty(key);
			IOLog("IOAcceleratorES: %s removed by %s\n", key->getCStringNoCopy(), who);
		} else if (setProperty(key, value)) {
			IOLog("IOAcceleratorES: %s = %s, set by %s\n", key->getCStringNoCopy(),
			    value->getCStringNoCopy(), who);
		} else {
			IOLog("IOAcceleratorES: %s could not be set\n", key->getCStringNoCopy());
			keys->release();
			return kIOReturnNoMemory;
		}
	}
	keys->release();
	return kIOReturnSuccess;
}

static void
publishAccelerator(IOService * provider)
{
	IOAcceleratorES * accelerator = OSTypeAlloc(IOAcceleratorES);
	uint32_t metal = 0;
	bool hasMetal = PE_parse_boot_argn("metal", &metal, sizeof(metal)) && metal != 0;
	bool hasArcturus = !hasMetal && PE_parse_boot_argn("arcturus", &metal, sizeof(metal)) && metal != 0;

	gAcceleratorTakesProperties = hasMetal || hasArcturus;
	if (accelerator != NULL && accelerator->init() && accelerator->attach(provider)) {
		accelerator->setName("sgx");
		accelerator->setProperty("ArcturusEngineVersion", "2.0-arcturus");
		accelerator->setProperty("ArcturusRenderer", "Adreno 642L Tile-First");
		/* (before registerService: whoever finds the service finds it with them) */
		if (gAcceleratorTakesProperties) {
			accelerator->setProperty(kAcceleratorPluginNameKey, kAcceleratorPluginName);
			accelerator->setProperty(kAcceleratorPluginClassNameKey, kAcceleratorPluginClassName);
			/* the first line to look for in the log of such a boot */
			IOLog("ArcturusEngine: %s=%u: bound ArcturusDevice via ArcturusEngine.bundle (SM7325 Adreno 642L); "
			    "user space may remove or restore " kAcceleratorPluginNameKey " and " kAcceleratorPluginClassNameKey "\n",
			    hasArcturus ? "arcturus" : "metal", metal);
		}
		accelerator->registerService();
	}
	OSSafeReleaseNULL(accelerator);
}

/*
 * A picture from inside the kernel (the GPU driver's first ones): rows of 32-bit pixels, put at
 * the top left corner of the panel as they are and cut to its size.
 */
extern "C" void
MiniIOMobileFramebufferShow(const uint8_t * pixels, uint32_t width, uint32_t height, uint32_t rowBytes)
{
	static bool graphics = false;
	uint32_t columns = width < vinfo.v_width ? width : (uint32_t) vinfo.v_width;
	uint32_t rows = height < vinfo.v_height ? height : (uint32_t) vinfo.v_height;

	if (vinfo.v_baseaddr == 0 || vinfo.v_depth != 32) {
		return;
	}
	__atomic_store_n(&gDirectPanelWriter, true, __ATOMIC_RELEASE);
	if (!graphics) {
		/* Direct GPU presentation bypasses drawLayer's console handover. */
		graphics = true;
		PE_initialize_console(NULL, kPEGraphicsMode);
		PE_initialize_console(NULL, kPEReleaseScreen);
	}
	for (uint32_t y = 0; y < rows; y++) {
		memcpy((void *) (vinfo.v_baseaddr + (size_t) y * vinfo.v_rowbytes), pixels + (size_t) y * rowBytes,
		    (size_t) columns * 4);
	}
	hakios_display_present(vinfo.v_physaddr, (uint32_t) vinfo.v_width, (uint32_t) vinfo.v_height,
	    (uint32_t) vinfo.v_rowbytes);
	venice_mfb_record_swap(vinfo.v_physaddr);
}

/* The panel's size in pixels, as MiniIOMobileFramebufferShow() cuts to it (0 x 0: there is no framebuffer to show on). */
extern "C" void
MiniIOMobileFramebufferPanel(uint32_t * width, uint32_t * height)
{
	bool usable = vinfo.v_baseaddr != 0 && vinfo.v_depth == 32;

	*width = usable ? (uint32_t) vinfo.v_width : 0;
	*height = usable ? (uint32_t) vinfo.v_height : 0;
}

void
MiniIOMobileFramebufferStart(IOService * provider)
{
	IOMobileFramebuffer * fb = OSTypeAlloc(IOMobileFramebuffer);

	if (fb == NULL || !fb->init() || !fb->attach(provider)) {
		OSSafeReleaseNULL(fb);
		return;
	}
	if (fb->start(provider)) {
		publishDisplayNode();
		publishAccelerator(provider);
	} else {
		fb->detach(provider);
	}
	fb->release();
}
