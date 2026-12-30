/* SPDX-License-Identifier: APSL-2.0 */
/*
 * HakiosGPU: the phone's Adreno for programs to draw with.
 *
 * bsd/dev/board/adreno.c wakes the GPU and, with boot-arg adreno_keep=1, keeps it on and
 * starts this service. A program that opens it speaks the interface of Linux's msm DRM driver,
 * the one Mesa's freedreno knows: every request of that interface is a call of the user client
 * with the request's number as the selector and the request's structure passed in and back
 * (userland: components/metal/tools/mesa/darwin-drm, which stands in for libdrm inside Mesa). What Linux does
 * with mmap() on the device is the client memory of the type that is the buffer's handle.
 *
 * What there is of the interface is what freedreno uses to draw: parameters, buffers (made,
 * told their address in the GPU's address space, mapped, given back), submission of command
 * buffers, and waiting for one to be done. A buffer is wired kernel memory entered into the 3D
 * core's SMMU context; it is zero when made, and write-combined: what the program writes goes to
 * memory, where the GPU reads it, and not into this processor's cache (as Linux maps them for
 * freedreno; boot-arg gpu_cached=1 makes them ordinary memory, pushed out of the cache whenever
 * the GPU is given something to do: see submit()).
 *
 * One request is not Linux's: a buffer that is the memory of an IOSurface (surfaceBuffer()), for
 * drawing into what the display shows and for reading pictures where other programs have drawn
 * them. Linux hands such memory around as file descriptors; here it has a name already. That
 * memory is ordinary, cached memory, which everybody else reads and writes as such.
 *
 * Not here yet: interrupts (waiting is asking again five times a millisecond), more than one
 * program's worth of care (every client's buffers are in the one address space; a client that
 * goes takes its own away), fences and buffers as file descriptors. A GPU that has stopped
 * answering is reported (hakios_gpu_report()) and, with boot-arg gpu_recover=1, reset and
 * started again, so that the submission that hung is all that is lost: what that does and
 * which source says so is at hakios_gpu_recover() in bsd/dev/board/adreno.c. Without the
 * boot-arg it stays stopped and nothing is waited for again.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/signal.h>

#include "MiniIOSurface.h"
#include "boardgpu_policy.h"
#include "boardgpu_cost.h"
#include "boardgpu_retire.h"
#include "boardgpu_wait.h"
#include "boardgpu_syncobj.h"
#include <vm/vm_kern_xnu.h>             /* kmem_alloc for the allocation diagnostic (gemNew) */
extern "C" unsigned int vm_page_free_count, vm_page_wire_count;

extern "C" void hakios_tl(const char * format, ...) __printflike(1, 2);

extern "C" {
/* bsd/dev/board/adreno.c ("the GPU kept on"; declared in bsd/sys/board/input.h, which is not seen from here) */
bool hakios_gpu_ready(void);
bool hakios_gpu_sleeping(void);
bool hakios_gpu_waking(void);
uint32_t hakios_gpu_sleep_epoch(void);
bool hakios_gpu_parameter(uint32_t which, uint64_t * value);
uint64_t hakios_gpu_address(uint64_t size);
void hakios_gpu_address_free(uint64_t address, uint64_t size);
void hakios_gpu_space(uint64_t * used, uint32_t * live, uint64_t * largest, unsigned * holes, unsigned * most,
    uint64_t * lost, uint32_t * refused);
extern uint32_t gpu_va;                 /* boot-arg gpu_va: 0 as before, 1 describe the addresses, 2 also guard them */
bool hakios_gpu_map(uint64_t address, uint64_t phys, bool read_only);
bool hakios_gpu_map_ex(uint64_t address, uint64_t phys, bool read_only, uint32_t map_flags);
uint32_t hakios_gpu_smmu_wb_mode(void);
void hakios_gpu_set_fence_wake_cb(void (*cb)(void * ctx), void * ctx);
uint64_t hakios_gpu_fence_irq_count(void);
bool hakios_gpu_fence_irq_active(void);
void hakios_gpu_mapped(void);
bool hakios_gpu_unmap(uint64_t address, uint64_t size);
void hakios_gpu_to_memory(void * start, uint64_t size);
uint32_t hakios_gpu_submit(const uint64_t * addresses, const uint32_t * words, uint32_t count);
extern uint32_t gpu_log;
bool hakios_gpu_done(uint32_t fence);
uint32_t hakios_gpu_last(void);
void hakios_gpu_worked(uint64_t * microseconds, uint32_t * submissions, uint32_t by[7]);
void hakios_gpu_report(const char * why);
void hakios_gpu_ib(uint64_t ib[2]);
static void gpuSayWhose(void);
bool hakios_gpu_recover(void);
void hakios_gpu_stop(void);

void HakiosGPUStart(void);
void HakiosGPUStop(void);
/*
 * SA17 integration contract: optional callback invoked when a GPU submission
 * writes to a MiniIOSurface (after surface->drawn is updated). Must be fast
 * and non-blocking (never acquire a lock that nests outside gGPULock).
 */
typedef void (*hakios_gpu_surface_write_hook_t)(MiniIOSurface * surface, uint32_t fence);
void HakiosGPUSetSurfaceWriteHook(hakios_gpu_surface_write_hook_t fn);
void HakiosGPUNotifySurfaceWriteSubmitted(MiniIOSurface * surface, uint32_t fence);
/* SA17 minisurf-v5 strong definition overrides this weak fallback automatically when linked. */
__attribute__((weak)) void minisurf_note_submitted(MiniIOSurface * surface, uint32_t seq);
void minisurf_note_submitted64(MiniIOSurface * surface, uint64_t seq);
void hakios_cpufreq_hint(void);
uint32_t hakios_adreno_core_mhz(void);
unsigned hakios_mfb_preserve_active(uint32_t sid, uint32_t mark);
void MiniIOMobileFramebufferShow(const uint8_t * pixels, uint32_t width, uint32_t height, uint32_t rowBytes);
void MiniIOMobileFramebufferPanel(uint32_t * width, uint32_t * height);
}

/* Linux's include/uapi/drm/msm_drm.h and drm.h: the requests' numbers and structures. */
enum {
	kDrmGemClose            = 0x09,
	kMsmGetParam            = 0x40,
	kMsmSetParam            = 0x41,
	kMsmGemNew              = 0x42,
	kMsmGemInfo             = 0x43,
	kMsmGemCpuPrep          = 0x44,
	kMsmGemCpuFini          = 0x45,
	kMsmGemSubmit           = 0x46,
	kMsmWaitFence           = 0x47,
	kMsmGemMadvise          = 0x48,
	kMsmSubmitQueueNew      = 0x4a,
	kMsmSubmitQueueClose    = 0x4b,
	kMsmSubmitQueueQuery    = 0x4c,
	kHakiosBootProgress    = 0x7a,         /* ours: how far the window server's shaders are, for the boot screen's bar */
	kHakiosUserMemory      = 0x7b,         /* ours: pages of the caller's own as a buffer (Linux's userptr: hakios-metal, Turnip) */
	kHakiosHost            = 0x7c,         /* ours: pages of the caller's own memory as a buffer (Metal's no-copy buffers) */
	kHakiosGPUWorked       = 0x7d,         /* ours: how long the 3D core itself has worked, and on how many */
	kHakiosSurface         = 0x7e,         /* ours: an IOSurface's memory as a buffer */
	kHakiosShow            = 0x7f,         /* ours: pixels of the caller's onto the panel, to see a test's result */
};

struct msm_timespec {
	int64_t seconds, nanoseconds;           /* of the clock that goes on while the machine sleeps */
};
struct msm_param {
	uint32_t pipe, param;
	uint64_t value;
	uint32_t len, pad;
};
struct msm_gem_new {
	uint64_t size;
	uint32_t flags, handle;
};
struct msm_gem_info {
	uint32_t handle, info;
	uint64_t value;
	uint32_t len, pad;
};
struct msm_gem_cpu_prep {
	uint32_t handle, op;
	struct msm_timespec timeout;
};
struct msm_gem_submit_cmd {
	uint32_t type, submit_idx, submit_offset, size, pad, nr_relocs;
	uint64_t relocs;
};
struct msm_gem_submit_bo {
	uint32_t flags, handle;
	uint64_t presumed;
};
struct msm_gem_submit {
	uint32_t flags, fence, nr_bos, nr_cmds;
	uint64_t bos, cmds;
	int32_t fence_fd;
	uint32_t queueid;
	uint64_t in_syncobjs, out_syncobjs;
	uint32_t nr_in_syncobjs, nr_out_syncobjs, syncobj_stride, pad;
};
struct msm_wait_fence {
	uint32_t fence, flags;
	struct msm_timespec timeout;
	uint32_t queueid;
};
struct msm_gem_madvise {
	uint32_t handle, madv, retained;
};
struct msm_submitqueue {
	uint32_t flags, prio, id;
};
struct msm_submitqueue_query {
	uint64_t data;
	uint32_t id, param, len, pad;
};
struct drm_gem_close {
	uint32_t handle, pad;
};
struct hakios_user_memory {
	uint64_t address, size;                 /* in the caller, in whole pages */
	uint32_t handle;                        /* back: the buffer */
	uint32_t flags;
};
/*
 * kHakiosHost: `bytes` of the caller's memory from `address` (both 4 KB aligned) as a buffer: the pages are wired and entered
 * into the GPU's address space for as long as the buffer is there, and pushed out of the cache before every submission that
 * names the buffer (the memory is the program's ordinary, cached memory). Back: the buffer.
 */
struct hakios_host {
	uint64_t address;
	uint64_t bytes;
	uint32_t handle;
	uint32_t flags;                         /* MSM_BO_GPU_READONLY, or 0 */
};
#define GPU_BUFFER_HOST         0x40000000u     /* in gpu_buffer.flags: a kHakiosHost buffer (never kept for another) */
#define GPU_BO_GPU_ONLY         BOARDGPU_BO_GPU_ONLY /* 0x20000000u: GPU-only BO (refuse CPU mmap, skip CPU->GPU flush) */

struct hakios_surface {
	uint32_t surface;                       /* the IOSurface's ID */
	uint32_t handle;                        /* kHakiosDescribe: no buffer is wanted; else, back: the buffer, */
	uint64_t size;                          /* how big it is, */
	uint32_t offset, rowBytes;              /* where the pixels start in it and how long a row of them is, */
	uint32_t width, height, pixelFormat, planes;    /* and what they are */
};
struct hakios_show {
	uint64_t pixels;
	uint32_t width, height, rowBytes, pad;
};
/* kHakiosBootProgress: DONE of EXPECTED of the window server's shaders, looked up or compiled before its first frame:
 * the bar under the boot logo (osfmk/console/video_console.c, hakios_boot_progress; nothing where there is none) */
struct hakios_boot_progress {
	uint32_t done, expected;
};
extern "C" void hakios_boot_progress(uint32_t done, uint32_t expected);
/*
 * kHakiosGPUWorked: the GPU's own side of a measurement a program makes with its own clock.
 *
 * A program timing this driver (components/metal/src/metal_drv_test.m --time) can measure only wall
 * time: the whole of a draw, which is its own work, this ioctl, the submission, the core's
 * execution and the wait. Nothing it can reach says how much of that was the core -- and the
 * kernel has known all along, because bsd/dev/board/adreno.c times every submission off
 * CP_ALWAYS_ON_COUNTER (19.2 ticks a microsecond) and until now only ever printed it. This
 * request hands the same three numbers to the program, so the subtraction happens where the
 * two halves are both in hand instead of in whoever reads the log afterwards.
 *
 * It RESETS what it reports, which is hakios_gpu_worked()'s own contract ("since this was
 * last asked") and is what makes it useful: a caller reads once to zero the counters, does the
 * work it wants to price, and reads again. Two consequences, and they are the whole of the
 * sharp edge: two programs asking at once each get a part of the truth, and the kernel's own
 * five-second report in submit() below shares the same counters -- so a boot that reads this
 * will see gaps in those lines, and that is expected rather than a fault.
 */
struct hakios_worked {
	uint64_t microseconds;                  /* the core's own time on the submissions counted here */
	uint32_t submissions;                   /* how many of them it timed; 0 means nothing finished since */
	uint32_t by[7];                         /* ... of which under 0.1, 0.25, 0.5, 1, 2, 4 ms, and longer */
};

#define kHakiosDescribe        0xffffffffu

#define MSM_INFO_GET_OFFSET     0
#define MSM_INFO_GET_IOVA       1
#define MSM_INFO_SET_NAME       2
#define MSM_INFO_SET_IOVA       4
#define MSM_INFO_GET_FLAGS      5
#define MSM_BO_GPU_READONLY     0x00000002
#define MSM_PREP_NOSYNC         0x04
#define MSM_SUBMIT_CMD_BUF      1
#define MSM_SUBMIT_FENCE_FD_OUT 0x20000000

#define MSM_SUBMIT_BO_READ      0x0001          /* a submission's buffer flags: read by it ... */
#define MSM_SUBMIT_BO_WRITE     0x0002          /* ... written by it */
#define GPU_BUFFERS             8192            /* a client's, at most */
#define GPU_BUFFER_MAX          (4ull << 30)    /* allow large game heaps (was 256 MiB) */
#define GPU_SUBMIT_CMDS         128
#define GPU_IB_WORDS_MOST       0xfffffu        /* CP_INDIRECT_BUFFER's size field: 20 bits */

/*
 * Whether a refusal of a client's request is still said in the log: the first 64 of a boot. Any program may open the GPU
 * and ask what it likes as often as it likes, and every refusal was a line -- the kernel's log filled by one loop.
 */
static bool
gpuRefusalSaid(void)
{
	static volatile uint32_t said;

	return OSIncrementAtomic((volatile SInt32 *) &said) < 64;
}

extern "C" void loader_log_line(const char *line);

/*
 * v6: emit refusal/recovery breadcrumbs via hakios_tl() (which reaches disk_klog.txt even
 * when IOLog lines are suppressed or filtered in desktop runs), rate-limited to 32/boot.
 */
static void __printflike(1, 2)
gpuRefusalTl(const char * format, ...)
{
	static volatile uint32_t tlSaid;
	if (!boardgpu_refusal_tl_allowed(&tlSaid)) {
		return;
	}
	char line[256];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	hakios_tl("%s", line);
	loader_log_line(line);
}
#define GPU_SUBMIT_BOS          8192
#define GPU_SHOWN_WAIT_MS       30              /* a submission waits for the display's copy of its surface this long at most */
#define GPU_SUBMIT_BO_TRACK     0x8000u         /* a submission's buffer flag (Turnip's darwin transport): named for the surface's
                                                 * "drawn" mark only, not to be pushed out of the cache here (the plugin does) */
#define GPU_PATIENCE_MS         5000            /* for a buffer or a submission that somebody waits for without a limit */
#define GPU_ASK_AGAIN_US        200             /* while waiting for the core: how long between two looks at how far it is */
#define GPU_PUSH_AGAIN_MS       16              /* a surface is pushed out of the cache again for a submission this long after the last (4 ms was 8 MB a submission, 2.4 GB/s on the home screen; 100 ms left a writer that does not say so stale for a tenth of a second, black or old blocks that flicker: one frame) */

static IOLock * gGPULock;                       /* around everything that is the GPU's (hakios_gpu_...) */
static IOLock * gGPUWaitLock;                   /* leaf lock for fence waits (never nests with gGPULock) */
static uint8_t  gGPUWaitWake;                   /* wait-channel token on gGPUWaitLock woken by GMU2HOST IRQ (INTID 4464) */
static IOLock * gCompWaitLock;                  /* leaf lock for compositor-priority handoff wakeup */
static uint8_t  gCompWaitChan;                  /* wait-channel token woken when gGPUCompositorWaiting reaches 0 */
static BoardShownEvent gShownEvent;
static uint32_t gShownWaitEnabled;
#include "writer_plan.h"
static uint32_t gWriterIndex;
static WriterStats gWriterStats; // under gGPULock, diagnostic counters only
static uint32_t gHoldDelayUs = 250u;
static uint64_t gCpuBoostMinTicks;
static volatile uint64_t gLastCpuBoostTicks;

/* Called only by the framebuffer. The display keeps sole ownership of
 * shownReading. No access to a surface or GPU submission from this hook. */
extern "C" void HakiosGPUScanoutEvent(unsigned event);
extern "C" void
HakiosGPUScanoutEvent(unsigned event)
{
	shownEvent(&gShownEvent, __atomic_load_n(&gCompWaitLock, __ATOMIC_ACQUIRE), event);
}

static volatile uint32_t gGPUCompositorWaiting; /* atomic count of compositor submits waiting or in-flight */
static volatile uint64_t gGPUCompDoneSeq;       /* monotonic seq bumped when a compositor submit exits */
static volatile uint64_t gGPUFenceIrqSeq;       /* monotonic IRQ counter to avoid lost wakeups */
static volatile uint32_t gGPUFenceWaiters;      /* v15: Dekker SC waiter count for gGPUWaitLock */
static volatile uint32_t gSyncobjWaiters;       /* v15: Dekker SC waiter count for gSyncobjLock */
static volatile uint32_t gCompWaiters;          /* v15: Dekker SC waiter count for gCompWaitLock */
static uint32_t gGPUFastWait = 1u;              /* v15: boot-arg gpu_fast_wait=0 restores v14 wait path */
static hakios_gpu_surface_write_hook_t gSurfaceWriteHook;
static uint64_t gGPUCompositorLastNs;           /* last submit timestamp from backboardd / SpringBoard */
static uint32_t gGPUCompositorLastFence;        /* last fence submitted by compositor priority lane */
/* Disabled off desktop. Convert the threshold once at boot, not on the hot path. */
static GPUQueueCost gQueueCost;
static uint64_t gQueueCostThreshold;

static uint32_t
gpuQueueMeanUs(uint64_t ticks, uint32_t n)
{
	uint64_t ns = 0;
	if (!n) {
		return 0;
	}
	absolutetime_to_nanoseconds(ticks, &ns);
	return (uint32_t)(ns / (1000ull * n));
}
static uint32_t gGPUCompositorSubmits;          /* compositor submissions in current 5s window */
static uint64_t gGPUCompWaits;                  /* background submits that yielded to compositor */
static uint64_t gGPUWbSkippedBytes;             /* bytes skipped from flush_dcache64 via smmu_wb=2 */
static uint64_t gGpuMapBoWbPages;               /* v7: 4K pages mapped WB (strictly GPU_BO_GPU_ONLY) */
static uint64_t gGpuMapBoNcPages;               /* v9: 4K pages mapped NC for client CPU-mappable BOs */
static uint64_t gGpuMapSpareNcPages;            /* v9: 4K pages mapped NC by spareThread */
static uint64_t gGpuMapIosurfNcPages;           /* v7: 4K pages mapped NC for all IOSurfaces */
static bool gGPUReported;
static bool gGPUCached;                         /* boot-arg gpu_cached=1 */
/*
 * boot-arg gpu_fair_ms=N: the GPU has one ring and no preemption, so a program that hands it frame after frame (the wallpaper's
 * 40-55 ms ones, widgets) has the window server's frames wait behind all of them. Every program but the window server
 * (backboardd) then submits only once its last submission is done, or N milliseconds have gone by: at most one of its
 * submissions is ahead of the window server's next. (0: off; 30 by default -- board/adreno.c has the numbers.)
 */
extern "C" uint32_t hakios_gpu_fair_ms;       /* (board/adreno.c, where sysctl kern.hakios.gpu_fair_ms changes it) */
#define gGPUFairMs hakios_gpu_fair_ms
extern "C" void hakios_cputop_start(void);
extern "C" void hakios_display_poll_settle(void);
static uint64_t gGPUFairWaits, gGPUFairWaited;  /* submissions that waited so, and for how long together (absolute time) */
static TUNABLE(uint32_t, gGPUClientSnapshot, "gpu_client_snapshot", 1);
static bool gGPUSaidSetIova;                    /* MSM_INFO_SET_IOVA has been refused out loud once */

/* What the last seconds' submissions were and cost here, for the log. */
static struct {
	uint64_t since, flushing, waiting, taking;      /* times of the processor's clock */
	uint64_t flushed;                       /* bytes sent out of the cache */
	uint32_t submissions, commands, buffers, surfaces, waits, over;
	uint32_t made, given_again;             /* buffers of their own made for programs, and of those kept ones given again */
	uint64_t making;                        /* ... and the time it took to make the others */
	uint32_t shownWaits;                    /* submissions that waited for the display's copy of a surface they draw into */
} gGPUStat;

/*
 * Track which pid submitted each recent fence so repeated GPU hangs from an app/daemon can terminate the
 * offending process instead of leaving the GPU wedged for WindowServer. Protected by gGPULock.
 */
#define GPU_OWNERS              512
#define GPU_BLAME_S             60
static struct {
	uint32_t fence;
	int32_t pid;
} gGPUOwners[GPU_OWNERS];
static int32_t gGPUGuiltyPid = -1;
static uint64_t gGPUGuiltyAt;

static void
gpuOwnerNote(uint32_t fence, int pid)
{
	if (fence != 0) {
		gGPUOwners[fence % GPU_OWNERS].fence = fence;
		gGPUOwners[fence % GPU_OWNERS].pid = pid;
	}
}

static int
gpuStuckOwner(uint32_t * stuck)
{
	uint32_t best = 0;
	int pid = -1;

	for (unsigned i = 0; i < GPU_OWNERS; i++) {
		uint32_t f = gGPUOwners[i].fence;

		if (f != 0 && !hakios_gpu_done(f) && (best == 0 || (int32_t)(f - best) < 0)) {
			best = f;
			pid = gGPUOwners[i].pid;
		}
	}
	*stuck = best;
	return pid;
}

static void __printflike(1, 2)
blameSay(const char * format, ...)
{
	char line[300];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	loader_log_line(line);
	IOLog("%s", line);
}

static void
gpuBlame(int pid, uint32_t fence)
{
	uint64_t now = mach_absolute_time(), ns = 0;
	char name[32] = "?";

	if (pid <= 0) {
		blameSay("HakiosGPU: hang blame: submission %u has no pid recorded\n", fence);
		return;
	}
	proc_name(pid, name, sizeof(name));
	if (gGPUGuiltyAt != 0) {
		absolutetime_to_nanoseconds(now - gGPUGuiltyAt, &ns);
	}
	if (pid == gGPUGuiltyPid && gGPUGuiltyAt != 0 && ns < (uint64_t)GPU_BLAME_S * NSEC_PER_SEC) {
		if (pid > 1 && strncmp(name, "backboardd", 10) != 0) {
			blameSay("HakiosGPU: hang blame: %s[%d] hung GPU twice (fence %u, %llu s after first): killing\n",
			    name, pid, fence, (unsigned long long)(ns / NSEC_PER_SEC));
			proc_signal(pid, SIGKILL);
		} else {
			blameSay("HakiosGPU: hang blame: %s[%d] hung GPU twice (fence %u): protected system pid kept\n",
			    name, pid, fence);
		}
		gGPUGuiltyPid = -1;
		gGPUGuiltyAt = 0;
		return;
	}
	blameSay("HakiosGPU: hang blame: GPU hung on %s[%d] fence %u (repeat within %us terminates client)\n",
	    name, pid, fence, GPU_BLAME_S);
	gGPUGuiltyPid = pid;
	gGPUGuiltyAt = now;
}

static void
gpuStopped(const char * why)
{
	uint32_t stuck = 0;
	int guilty = gpuStuckOwner(&stuck);

	hakios_gpu_report(why);
	gpuSayWhose();
	__atomic_store_n(&gGPUReported, !hakios_gpu_recover(), __ATOMIC_RELEASE);
	if (!__atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE)) {
		gpuBlame(guilty, stuck);
	} else if (guilty > 0) {
		blameSay("HakiosGPU: hang blame: core stopped on pid %d fence %u\n", guilty, stuck);
	}
}

static IOLock * gSyncobjLock;                   /* standalone leaf lock for DRM syncobj state (never nests outside gGPULock) */
static uint64_t gSyncobjNextEventId = 1ULL;
static uint64_t gSyncobjSeq;
static uint8_t  gSyncobjWake;

static bool
syncobjFenceDone(uint32_t fence, void * ctx __unused)
{
	return fence == 0u || !hakios_gpu_ready() || hakios_gpu_done(fence);
}

static void
syncobjWakeLocked(void)
{
	(void) __atomic_fetch_add(&gSyncobjSeq, 1ULL, __ATOMIC_RELEASE);
	IOLockWakeup(gSyncobjLock, &gSyncobjWake, false);
}

static struct boardgpu_syncobj *
syncobjAllocLocked(uint32_t flags)
{
	struct boardgpu_syncobj * obj = IONew(struct boardgpu_syncobj, 1);
	if (obj == NULL) {
		return NULL;
	}
	uint64_t eid = gSyncobjNextEventId++;
	if (gSyncobjNextEventId == 0ULL) {
		gSyncobjNextEventId = 1ULL;
	}
	boardgpu_syncobj_init(obj, eid, flags);
	return obj;
}

static void
syncobjRetainLocked(struct boardgpu_syncobj * obj)
{
	if (obj != NULL) {
		obj->refcount++;
	}
}

static void
syncobjReleaseLocked(struct boardgpu_syncobj * obj)
{
	if (obj == NULL) {
		return;
	}
	if (obj->refcount > 0u) {
		obj->refcount--;
	}
	if (obj->refcount == 0u) {
		IODelete(obj, struct boardgpu_syncobj, 1);
	}
}

class HakiosSyncobjPortObject : public OSObject
{
	OSDeclareDefaultStructors(HakiosSyncobjPortObject);
public:
	struct boardgpu_syncobj * fSyncobj;
	static HakiosSyncobjPortObject * withSyncobjLocked(struct boardgpu_syncobj * obj);
	virtual void free(void) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosSyncobjPortObject, OSObject);

HakiosSyncobjPortObject *
HakiosSyncobjPortObject::withSyncobjLocked(struct boardgpu_syncobj * obj)
{
	if (obj == NULL) {
		return NULL;
	}
	HakiosSyncobjPortObject * token = OSTypeAlloc(HakiosSyncobjPortObject);
	if (token == NULL) {
		return NULL;
	}
	if (!token->init()) {
		token->release();
		return NULL;
	}
	syncobjRetainLocked(obj);
	token->fSyncobj = obj;
	return token;
}

void
HakiosSyncobjPortObject::free(void)
{
	if (fSyncobj != NULL) {
		if (gSyncobjLock != NULL) {
			IOLockLock(gSyncobjLock);
			syncobjReleaseLocked(fSyncobj);
			IOLockUnlock(gSyncobjLock);
		} else {
			IODelete(fSyncobj, struct boardgpu_syncobj, 1);
		}
		fSyncobj = NULL;
	}
	OSObject::free();
}

static IOReturn
syncobjErrToIOReturn(int rc)
{
	switch (rc) {
	case BOARDGPU_SYNCOBJ_OK:     return kIOReturnSuccess;
	case BOARDGPU_SYNCOBJ_ENOENT: return kIOReturnNotFound;
	case BOARDGPU_SYNCOBJ_ENOSPC: return kIOReturnNoSpace;
	default:                      return kIOReturnBadArgument;
	}
}

static uint64_t
syncobjNowNs(void)
{
	uint64_t ns = 0ULL;
	absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
	return ns;
}

static void
gpuFenceWakeCb(void * ctx __unused)
{
	if (gGPUFastWait != 0u) {
		(void) boardgpu_wait_publish(&gGPUFenceIrqSeq);
		if (boardgpu_wait_has_waiters(&gGPUFenceWaiters)) {
			IOLock * wlock = __atomic_load_n(&gGPUWaitLock, __ATOMIC_ACQUIRE);
			if (wlock != NULL) {
				IOLockWakeup(wlock, &gGPUWaitWake, false);
			}
		}
		(void) boardgpu_wait_publish(&gSyncobjSeq);
		if (boardgpu_wait_has_waiters(&gSyncobjWaiters)) {
			IOLock * slock = __atomic_load_n(&gSyncobjLock, __ATOMIC_ACQUIRE);
			if (slock != NULL) {
				IOLockWakeup(slock, &gSyncobjWake, false);
			}
		}
		return;
	}
	(void) __atomic_fetch_add(&gGPUFenceIrqSeq, 1ULL, __ATOMIC_RELEASE);
	IOLock * wlock = __atomic_load_n(&gGPUWaitLock, __ATOMIC_ACQUIRE);
	if (wlock != NULL) {
		IOLockWakeup(wlock, &gGPUWaitWake, false);
	}
	(void) __atomic_fetch_add(&gSyncobjSeq, 1ULL, __ATOMIC_RELEASE);
	IOLock * slock = __atomic_load_n(&gSyncobjLock, __ATOMIC_ACQUIRE);
	if (slock != NULL) {
		IOLockWakeup(slock, &gSyncobjWake, false);
	}
}

void
HakiosGPUSetSurfaceWriteHook(hakios_gpu_surface_write_hook_t fn)
{
	__atomic_store_n(&gSurfaceWriteHook, fn, __ATOMIC_RELEASE);
}

extern "C" __attribute__((weak)) void
minisurf_note_submitted(MiniIOSurface * surface __unused, uint32_t seq __unused)
{
}

extern "C" __attribute__((weak)) bool
hakios_gpu_waking(void)
{
	return false;
}

extern "C" __attribute__((weak)) uint32_t
hakios_gpu_sleep_epoch(void)
{
	return 0u;
}

void
HakiosGPUNotifySurfaceWriteSubmitted(MiniIOSurface * surface, uint32_t fence)
{
	if (surface == NULL || fence == 0u) {
		return;
	}
	minisurf_note_submitted(surface, fence);
	minisurf_note_submitted64(surface, 0ull);
	hakios_gpu_surface_write_hook_t fn = __atomic_load_n(&gSurfaceWriteHook, __ATOMIC_ACQUIRE);
	if (fn != NULL) {
		fn(surface, fence);
	}
}

/*
 * Wait for the 3D core to retire `fence` WITHOUT holding gGPULock.
 * Sleeps on the standalone leaf lock gGPUWaitLock so waiting threads never contend
 * with compositor submissions on gGPULock. Never calls gpuStopped().
 */
static bool
gpuWaitUnlocked(uint32_t fence, uint64_t milliseconds, bool * outDidWait, bool * outTimedOut)
{
	if (outDidWait != NULL) {
		*outDidWait = false;
	}
	if (outTimedOut != NULL) {
		*outTimedOut = false;
	}
	if (fence == 0u) {
		return true;
	}
	if (hakios_gpu_done(fence)) {
		return true;
	}
	if (milliseconds == 0u || !hakios_gpu_ready() || __atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE)) {
		return false;
	}

	uint64_t began = mach_absolute_time(), patience;
	nanoseconds_to_absolutetime(milliseconds * NSEC_PER_MSEC, &patience);
	IOLock * wlock = __atomic_load_n(&gGPUWaitLock, __ATOMIC_ACQUIRE);

	for (uint32_t iter = 0;; iter++) {
		if (outDidWait != NULL && iter != 0) {
			*outDidWait = true;
		}
		if (gGPUFastWait != 0u && hakios_gpu_fence_irq_active() && wlock != NULL) {
			if (!hakios_gpu_ready() || __atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE)) {
				return false;
			}
			if (mach_absolute_time() - began >= patience) {
				if (outTimedOut != NULL) {
					*outTimedOut = true;
				}
				return false;
			}
			IOLockLock(wlock);
			boardgpu_wait_register(&gGPUFenceWaiters);
			uint64_t deadline;
			clock_interval_to_deadline(BOARDGPU_FENCE_WAKE_US, NSEC_PER_USEC, &deadline);
			/*
			 * Register on &gGPUWaitWake's interrupt-safe waitq BEFORE checking fence completion
			 * and gGPUFenceIrqSeq so a GMU2HOST hard-IRQ (gpuFenceWakeCb, which cannot lock wlock)
			 * firing concurrently can never miss waking this thread.
			 */
			(void) assert_wait_deadline((event_t) &gGPUWaitWake, THREAD_UNINT, deadline);
			uint64_t checkSeq = __atomic_load_n(&gGPUFenceIrqSeq, __ATOMIC_SEQ_CST);
			if (hakios_gpu_done(fence)) {
				clear_wait(current_thread(), THREAD_AWAKENED);
				boardgpu_wait_unregister(&gGPUFenceWaiters);
				IOLockUnlock(wlock);
				return true;
			}
			if (!boardgpu_wait_seq_unchanged(&gGPUFenceIrqSeq, checkSeq)) {
				clear_wait(current_thread(), THREAD_AWAKENED);
				boardgpu_wait_unregister(&gGPUFenceWaiters);
				IOLockUnlock(wlock);
				continue;
			}
			IOLockUnlock(wlock);
			(void) thread_block(THREAD_CONTINUE_NULL);
			boardgpu_wait_unregister(&gGPUFenceWaiters);
			continue;
		}
		uint64_t seenSeq = __atomic_load_n(&gGPUFenceIrqSeq, __ATOMIC_ACQUIRE);
		if (hakios_gpu_done(fence)) {
			return true;
		}
		if (!hakios_gpu_ready() || __atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE)) {
			return false;
		}
		if (mach_absolute_time() - began >= patience) {
			if (outTimedOut != NULL) {
				*outTimedOut = true;
			}
			return false;
		}
		if (hakios_gpu_fence_irq_active() && wlock != NULL) {
			IOLockLock(wlock);
			uint64_t deadline;
			clock_interval_to_deadline(BOARDGPU_FENCE_WAKE_US, NSEC_PER_USEC, &deadline);
			(void) assert_wait_deadline((event_t) &gGPUWaitWake, THREAD_UNINT, deadline);
			if (hakios_gpu_done(fence)) {
				clear_wait(current_thread(), THREAD_AWAKENED);
				IOLockUnlock(wlock);
				return true;
			}
			/* Re-check seq after waitq registration so an IRQ firing right before block cannot be lost. */
			if (__atomic_load_n(&gGPUFenceIrqSeq, __ATOMIC_ACQUIRE) != seenSeq) {
				clear_wait(current_thread(), THREAD_AWAKENED);
				IOLockUnlock(wlock);
				continue;
			}
			IOLockUnlock(wlock);
			(void) thread_block(THREAD_CONTINUE_NULL);
		} else {
			const uint32_t askUs = iter < 8 ? 50 : iter < 16 ? 100 : GPU_ASK_AGAIN_US;
			delay_for_interval(askUs, NSEC_PER_USEC);
		}
	}
}

/* Wait for the 3D core to be done with submission `fence`; with gGPULock held, released across the wait. */
static bool
gpuWait(uint32_t fence, uint64_t milliseconds)
{
	if (fence == 0u || hakios_gpu_done(fence)) {
		return true;
	}
	if (milliseconds == 0u || __atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE)) {
		return false;
	}
	uint64_t began = mach_absolute_time();
	const uint32_t preSleepEpoch = hakios_gpu_sleep_epoch();
	bool didWait = false;
	bool timedOut = false;

	IOLockUnlock(gGPULock);
	bool done = gpuWaitUnlocked(fence, milliseconds, &didWait, &timedOut);
	IOLockLock(gGPULock);

	if (done || hakios_gpu_done(fence)) {
		if (didWait || !done) {
			gGPUStat.waits++;
			gGPUStat.waiting += mach_absolute_time() - began;
		}
		return true;
	}
	/*
	 * A wait of a second or more that actually elapsed while the GPU remained ready: the core
	 * has stopped answering. What it and its SMMU context say is put down, and then, with
	 * boot-arg gpu_recover=1, the core is reset and started again, which gives up the submission
	 * that hung and leaves later ones the core's own. Without that -- or if it does not work --
	 * nothing is waited for again in this run: a GPU that may yet write memory of ours is given
	 * nothing more. If gpuWaitUnlocked() exited early on !hakios_gpu_ready() (e.g., concurrent
	 * gx_sleep transition), the GPU is currently not ready/sleeping, or a sleep/wake transition
	 * occurred across the wait (sleep_epoch changed), do not latch gGPUReported or emit hang blame.
	 * Either way this wait has failed, and says so: the submission did not finish.
	 */
	const uint32_t postSleepEpoch = hakios_gpu_sleep_epoch();
	if (boardgpu_wait_should_report_hang_epoch(milliseconds, timedOut,
	    __atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE),
	    hakios_gpu_ready() && !hakios_gpu_sleeping(),
	    preSleepEpoch, postSleepEpoch)) {
		gpuStopped("no answer");
	}
	return false;
}

/*
 * With two rings: every one of `fences` (0s left out) done, in `milliseconds` together -- as gpuWait, of which this is
 * one call a fence, each with what is left of the time.
 */
static bool __attribute__((unused))
gpuWaitList(const uint32_t * fences, unsigned count, uint64_t milliseconds)
{
	uint64_t began = mach_absolute_time(), ns, used;

	for (unsigned i = 0; i < count; i++) {
		if (fences[i] == 0) {
			continue;
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		used = ns / NSEC_PER_MSEC;
		if (!gpuWait(fences[i], used < milliseconds ? milliseconds - used : 0)) {
			return false;
		}
	}
	return true;
}

bool
MiniIOSurfaceDrawn(MiniIOSurface * surface, uint64_t milliseconds)
{
	uint32_t fence = __atomic_load_n(&surface->drawn, __ATOMIC_ACQUIRE);
	bool done = true;

	if (fence != 0 && gGPULock != NULL) {
		IOLockLock(gGPULock);
		done = !hakios_gpu_ready() || gpuWait(fence, milliseconds);
		IOLockUnlock(gGPULock);
	}
	return done;
}

/*
 * Boot-arg touch_lat=1: a line for every wait of a program's for the GPU that took a millisecond or
 * more ("tl: f KIND US at US"), for telling apart what holds a frame up (tools/frames.py).
 */
static TUNABLE(uint32_t, gWaitLines, "touch_lat", 0);

static void
slowWait(const char * kind, uint64_t began)
{
	uint64_t now = mach_absolute_time(), ns, at;

	if (!gWaitLines) {
		return;
	}
	absolutetime_to_nanoseconds(now - began, &ns);
	if (ns >= NSEC_PER_MSEC) {
		absolutetime_to_nanoseconds(now, &at);
		hakios_tl("tl: f %s %llu at %llu\n", kind, ns / 1000, at / 1000);
	}
}

/* How long from now a time of msm's is, in milliseconds; 0: now or past. */
static uint64_t
millisecondsUntil(const struct msm_timespec * when)
{
	uint64_t now;
	int64_t left, end;

	absolutetime_to_nanoseconds(mach_continuous_time(), &now);
	/* the seconds are the caller's: a number too big to be nanoseconds is a time far ahead (or far behind), not a wrapped one */
	if (__builtin_mul_overflow(when->seconds, (int64_t) NSEC_PER_SEC, &end) || __builtin_add_overflow(end, when->nanoseconds, &end)) {
		return when->seconds > 0 && when->nanoseconds >= 0 ? GPU_PATIENCE_MS : 0;
	}
	if (end <= 0) {
		return 0;                       /* (the clock's reading is never negative: this is past) */
	}
	left = end - (int64_t) now;
	if (left <= 0) {
		return 0;
	}
	return (uint64_t) left / NSEC_PER_MSEC > GPU_PATIENCE_MS ? GPU_PATIENCE_MS : (uint64_t) left / NSEC_PER_MSEC;
}

/*
 * A wait that was to end at a time that had passed when it was asked for, and the GPU was not
 * done: whoever asked goes on as if it were (a picture is shown half drawn). That is what comes
 * of a caller whose clock is not this one, so the first few are told.
 */
static void
waitOver(const struct msm_timespec * when, uint32_t fence)
{
	static uint32_t told;
	uint64_t now;

	gGPUStat.over++;
	if (told < 4) {
		told++;
		absolutetime_to_nanoseconds(mach_continuous_time(), &now);
		IOLog("HakiosGPU: a wait for submission %u, which is not done, until %lld.%09lld s, asked for at %llu.%09llu s: "
		    "over before it began\n", fence, when->seconds, when->nanoseconds, now / NSEC_PER_SEC, now % NSEC_PER_SEC);
	}
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

class HakiosGPU : public IOService
{
	OSDeclareDefaultStructors(HakiosGPU);

public:
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosGPU, IOService);

bool
HakiosGPU::start(IOService * provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientClassKey, "HakiosGPUUserClient");
	setName("HakiosGPU");
	registerService();
	return true;
}

static void spareStart(void);

void
HakiosGPUStart(void)
{
	IOService * provider = IOService::getPlatform();
	HakiosGPU * gpu;
	uint32_t cached = 0;

	gGPUCached = PE_parse_boot_argn("gpu_cached", &cached, sizeof(cached)) && cached != 0;
	(void)PE_parse_boot_argn("gpu_fair_ms", &gGPUFairMs, sizeof(gGPUFairMs));
	uint32_t desktop = 0, cost = 1;
	(void)PE_parse_boot_argn("venice_desktop", &desktop, sizeof(desktop));
	if (!PE_parse_boot_argn("gpu_submit_cost", &cost, sizeof(cost))) {
		cost = 1;
	}
	(void)PE_parse_boot_argn("gpu_wr_ix", &gWriterIndex, sizeof(gWriterIndex));
    uint32_t holdOff = 0;
	(void)PE_parse_boot_argn("gpu_hold_off", &holdOff, sizeof(holdOff));
	uint32_t retire = 3u;
	const bool hasRetireArg = PE_parse_boot_argn("gpu_retire_wait", &retire, sizeof(retire));
	(void)PE_parse_boot_argn("gpu_hold_delay_us", &gHoldDelayUs, sizeof(gHoldDelayUs));
	if (gHoldDelayUs < 50u) {
		gHoldDelayUs = 50u;
	} else if (gHoldDelayUs > 15000u) {
		gHoldDelayUs = 15000u;
	}
	uint32_t fastWait = 1;
	if (!PE_parse_boot_argn("gpu_fast_wait", &fastWait, sizeof(fastWait))) {
		fastWait = 1;
	}
	gGPUFastWait = fastWait != 0u ? 1u : 0u;
	nanoseconds_to_absolutetime(2ULL * NSEC_PER_MSEC, &gCpuBoostMinTicks);
	if (desktop != 1u || holdOff != 0u || (hasRetireArg && retire == 99u)) {
		gShownWaitEnabled = 0u;
	} else if (!hasRetireArg || retire == 0u || retire == 3u) {
		gShownWaitEnabled = 3u;
	} else if (retire == 2u) {
		gShownWaitEnabled = 2u;
	} else {
		gShownWaitEnabled = 1u;
	}
	if (gShownWaitEnabled == 3u) {
		hakios_tl("VENICE-GPU-RETIRE: mode=3 copy_us=%u cap_ms=%u\n", gHoldDelayUs, (unsigned)GPU_SHOWN_WAIT_MS);
	} else if (gShownWaitEnabled == 2u) {
		hakios_tl("VENICE-GPU-RETIRE: mode=2 fallback_us=400\n");
	}
	if (boardgpu_cost_enabled(desktop, cost)) {
		nanoseconds_to_absolutetime(BOARDGPU_COST_THRESHOLD_NS, &gQueueCostThreshold);
	}
	hakios_cputop_start();                         /* (boot-arg cputop=S: who the CPUs work for; bsd/dev/board/cputop.c) */
	gGPUFairMs = MIN(gGPUFairMs, 500u);             /* (a wait of a second is taken for a GPU that has stopped: gpuWait) */
	gGPULock = IOLockAlloc();
	__atomic_store_n(&gGPUWaitLock, IOLockAlloc(), __ATOMIC_RELEASE);
	__atomic_store_n(&gCompWaitLock, IOLockAlloc(), __ATOMIC_RELEASE);
	__atomic_store_n(&gSyncobjLock, IOLockAlloc(), __ATOMIC_RELEASE);
	if (gGPULock != NULL) {
		hakios_gpu_set_fence_wake_cb(gpuFenceWakeCb, NULL);
	}
	spareStart();
	gpu = OSTypeAlloc(HakiosGPU);
	if (gpu == NULL || provider == NULL || !gpu->init() || !gpu->attach(provider)) {
		OSSafeReleaseNULL(gpu);
		IOLog("HakiosGPU: cannot create the service\n");
		return;
	}
	if (!gpu->start(provider)) {
		gpu->detach(provider);
		IOLog("HakiosGPU: the service did not start\n");
	}
	gpu->release();
}

/* The run is ending (board/adreno.c): nobody is in the middle of anything when the GPU goes. */
void
HakiosGPUStop(void)
{
	hakios_gpu_set_fence_wake_cb(NULL, NULL);
	IOLockLock(gGPULock);
	hakios_gpu_stop();
	IOLockUnlock(gGPULock);
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct gpu_buffer {
	IOMemoryDescriptor *            memory;         /* NULL: this handle is free */
	uint8_t *                       kernel;         /* where it is in the kernel */
	MiniIOSurface *                 surface;        /* whose memory it is, when not its own */
	bool                            client;         /* the client's own pages (no kernel view: out of the cache by their physical addresses) */
	bool                            coherent;       /* IO-coherent WB BO under adreno_smmu_wb=2 (skip per-submit flush_dcache64) */
	uint64_t                        address;        /* the GPU's for it */
	uint64_t                        size;
	uint32_t                        flags;
	uint32_t                        seed;           /* the surface's when it was last pushed out of the cache, */
	uint64_t                        pushed;         /* ... and when that was */
	bool                            seen;           /* by the program: mapped, and from then on written by it */
	bool                            seeded;         /* seed has been recorded by at least one flush */
	uint32_t                        fence;          /* the last submission that names it (0: none has) */
	uint64_t                        flushSize;      /* what of it is pushed out of the cache, when not all (0: all) */
	IOMemoryMap *                   map;            /* a kHakiosHost buffer's pages in the kernel (for the cache pushes) */
	uint32_t                        flushed;        /* the submission (fFlushes) that last looked at it for the cache: once a submission */
};

/*
 * A buffer given back while the GPU is still at it: its memory and its place in the GPU's
 * address space are kept until the submission is done, and nobody waits for that. (A window
 * server that makes a surface for every frame gives the last frame's back while the GPU draws
 * this one: waiting there, for all the GPU had been given, cost it some five milliseconds a
 * frame.)
 */
struct gpu_left {
	IOMemoryDescriptor *            memory;
	IOMemoryMap *                   map;            /* gpu_buffer's */
	MiniIOSurface *                 surface;
	bool                            client;
	uint64_t                        address, size;
	uint32_t                        fence, flags;
};
#define GPU_LEFT                64
/*
 * ...and as many as that again, and again, up to GPU_LEFT_MOST, rather than wait: with all GPU_LEFT taken the buffer given
 * back was waited for (up to a second, gGPULock let go), and the program's thread with it -- the window server's, which
 * gives back the textures of a frame as the frame completes: an application closing for the first time (its snapshot,
 * the blur's textures) filled the 64, and its completions stopped for 700-880 ms while the GPU went on drawing, each
 * frame after it reported in a burst (setc2, 26.11). Waited for only at GPU_LEFT_MOST.
 */
#define GPU_LEFT_MOST           4096

/*
 * A buffer of the program's own given back, and done with: kept, memory and place in the GPU's
 * address space, for the next one of the same size and kind. CoreAnimation makes a new texture to
 * draw a blur into for every frame of an animation with one (Search: 1082 x 1226, 6 MB with Mesa's
 * rounding), and gives them back only later, a score at a time; Mesa keeps what is given back for
 * a second and then lets it go. Each made afresh here took 2 to 3.5 ms of the window server's frame
 * (memory got, cleared, made write-combined, and entered page by page into the GPU's address
 * space). A buffer kept is given again as it is, not cleared: it was the same program's (Mesa's own
 * cache gives buffers back the same way). At most GPU_KEPT_BYTES are kept (the one kept longest
 * makes way), none for longer than GPU_KEPT_SECONDS. rc.jobs.fps, Search: 8 such textures made
 * slowly instead of 77, the window server's frames drawn in 6.8 ms instead of 9.3-10 (median).
 */
struct gpu_kept {
	IOMemoryDescriptor *            memory;         /* NULL: this place is free */
	uint8_t *                       kernel;
	uint64_t                        address, size, since;
	uint32_t                        flags;
};
#define GPU_KEPT                96
#define GPU_KEPT_BYTES          BOARDGPU_KEPT_CLIENT_MAX /* 192 MiB per client (was 112 MiB) */
#define GPU_KEPT_GLOBAL_BYTES   BOARDGPU_KEPT_GLOBAL_MAX /* 320 MiB across all clients (was 224 MiB) */
#define GPU_KEPT_SECONDS        60              /* a buffer not asked for again in so long is let go */
#define GPU_KEEP_FROM           (16u << 10)     /* bytes: smaller ones are not worth it */
static TUNABLE(uint32_t, gGPUKeep, "gpu_keep", 1);      /* boot-arg gpu_keep=0 (a test): none kept; gpu_keep=2: kept ones cleared when given again */
static uint64_t gKeptTotalBytes;                /* total kept bytes across all clients (under gGPULock) */

/*
 * Pre-allocated spare GPU buffers (1..32 MiB): a background thread keeps recently allocated sizes wired,
 * zeroed, cache-flushed, and mapped into the GPU SMMU so gemNew serves hot allocations without blocking frames.
 */
#define GPU_SPARE_SIZES         6
#define GPU_SPARE_EACH          BOARDGPU_SPARE_EACH_MAX  /* 1 per hot size (was 2) */
#define GPU_SPARES              (GPU_SPARE_SIZES * GPU_SPARE_EACH)
#define GPU_SPARE_FROM          (1ull << 20)
#define GPU_SPARE_TO            (32ull << 20)
#define GPU_SPARE_BYTES         BOARDGPU_SPARE_MAX_BYTES /* 32 MiB global cap (was 96 MiB) */
#define GPU_SPARE_SECONDS       300
#define GPU_SPARE_RUN           256
#define GPU_SPARE_YIELD_RUN     64              /* v15: yield to compositor every 256 KiB instead of 1 MiB */
#define GPU_SPARE_PRIORITY      20
static TUNABLE(uint32_t, gGPUSpare, "gpu_spare", 1);
struct gpu_spare_size {
	uint64_t                        size, last;
	uint32_t                        asked;
};
struct gpu_spare {
	IOBufferMemoryDescriptor *      memory;
	uint64_t                        address, size;
	bool                            making;
};
static struct gpu_spare_size gSpareSizes[GPU_SPARE_SIZES];
static struct gpu_spare gSpares[GPU_SPARES];
static uint64_t gSpareBytes;
static uint32_t gSpareGiven, gSpareMissed, gSpareMade;
extern "C" kern_return_t kernel_thread_start_priority(thread_continue_t continuation, void * parameter, integer_t priority,
    thread_t * new_thread);
extern "C" void thread_deallocate(thread_t thread);

extern "C" uint64_t hakios_gpu_trim_all(void);

static uint64_t gpuTrimAllLocked(void);
static void spareDrop(struct gpu_spare * s);
static uint64_t spareDropAllLocked(void);

static IOBufferMemoryDescriptor *
gpuMakeMemory(uint64_t size)
{
	IOBufferMemoryDescriptor * memory = NULL;
	uint64_t trimmed = 0;

	for (int attempt = 0; attempt < 2; attempt++) {
		memory = IOBufferMemoryDescriptor::inTaskWithOptions(NULL, kIODirectionInOut |
		    kIOMemoryPageable | (gGPUCached ? 0 : kIOMapWriteCombineCache), (vm_size_t) size, PAGE_SIZE);
		if (memory != NULL && memory->prepare() != kIOReturnSuccess) {
			memory->release();
			memory = NULL;
		}
		if (memory != NULL) {
			if (attempt != 0) {
				gpuRefusalTl("HakiosGPU: recovered op=gemNew stage=gpuMakeMemory sz=%llu trim_kb=%llu\n",
				    (unsigned long long) size, (unsigned long long) (trimmed >> 10));
			}
			break;
		}
		if (attempt != 0) {
			break;
		}
		trimmed = hakios_gpu_trim_all();
		if (trimmed == 0) {
			break;
		}
	}
	if (memory == NULL) {
		gpuRefusalTl("HakiosGPU: refuse op=gemNew stage=gpuMakeMemory sz=%llu free_pg=%u wire_pg=%u trim_kb=%llu\n",
		    (unsigned long long) size, vm_page_free_count, vm_page_wire_count,
		    (unsigned long long) (trimmed >> 10));
	}
	if (memory != NULL) {
		IOMemoryMap * passing = memory->map(kIOMapAnywhere | kIOMapDefaultCache);
		if (passing != NULL) {
			bzero((void *) passing->getVirtualAddress(), (size_t) size);
			hakios_gpu_to_memory((void *) passing->getVirtualAddress(), size);
			passing->release();
		}
	}
	return memory;
}

static void
spareAsked(uint64_t size, bool missed)
{
	struct gpu_spare_size * e = NULL, * least = NULL;

	if (gGPUSpare == 0 || size < GPU_SPARE_FROM || size > GPU_SPARE_TO) {
		return;
	}
	for (uint32_t i = 0; i < GPU_SPARE_SIZES && e == NULL; i++) {
		struct gpu_spare_size * s = &gSpareSizes[i];

		if (s->size == size) {
			e = s;
		} else if (least == NULL || (least->size != 0 && (s->size == 0 || s->last < least->last))) {
			least = s;
		}
	}
	if (e == NULL) {
		if (!missed) {
			return;
		}
		e = least;
		e->size = size;
		e->asked = 0;
	}
	e->last = mach_absolute_time();
	if (missed) {
		e->asked++;
		gSpareMissed++;
	}
	IOLockWakeup(gGPULock, &gSpares, false);
}

static void
spareDrop(struct gpu_spare * s)
{
	if (hakios_gpu_ready()) {
		if (hakios_gpu_unmap(s->address, s->size)) {
			hakios_gpu_address_free(s->address, s->size);
		} else {
			s->memory->retain();
		}
	}
	s->memory->release();
	s->memory = NULL;
	gSpareBytes -= s->size;
	s->size = 0;
}

/* Under gGPULock: release all idle pre-allocated spare buffers (physical RAM + VA + SMMU refs). */
static uint64_t
spareDropAllLocked(void)
{
	uint64_t freed = 0;

	for (uint32_t i = 0; i < GPU_SPARES; i++) {
		if (gSpares[i].memory != NULL && !gSpares[i].making) {
			freed += gSpares[i].size;
			spareDrop(&gSpares[i]);
		}
	}
	return freed;
}

static void __attribute__((noreturn))
spareThread(void * parameter __unused, wait_result_t result __unused)
{
	IOLockLock(gGPULock);
	for (;;) {
		uint64_t now = mach_absolute_time(), old, size = 0, deadline;
		struct gpu_spare * slot = NULL;

		nanoseconds_to_absolutetime(GPU_SPARE_SECONDS * NSEC_PER_SEC, &old);
		for (uint32_t i = 0; i < GPU_SPARE_SIZES; i++) {
			if (gSpareSizes[i].size != 0 && now - gSpareSizes[i].last > old) {
				bzero(&gSpareSizes[i], sizeof(gSpareSizes[i]));
			}
		}
		for (uint32_t i = 0; i < GPU_SPARES; i++) {
			bool wanted = false;

			if (gSpares[i].memory == NULL || gSpares[i].making) {
				continue;
			}
			for (uint32_t j = 0; j < GPU_SPARE_SIZES; j++) {
				wanted |= gSpareSizes[j].size == gSpares[i].size;
			}
			if (!wanted) {
				spareDrop(&gSpares[i]);
			}
		}
		for (uint32_t j = 0; size == 0 && j < GPU_SPARE_SIZES && hakios_gpu_ready(); j++) {
			struct gpu_spare_size * e = &gSpareSizes[j];
			uint32_t have = 0;

			if (e->size == 0 || gSpareBytes + e->size > GPU_SPARE_BYTES) {
				continue;
			}
			for (uint32_t i = 0; i < GPU_SPARES; i++) {
				have += (gSpares[i].memory != NULL || gSpares[i].making) && gSpares[i].size == e->size;
			}
			if (have < MIN(e->asked, (uint32_t) GPU_SPARE_EACH)) {
				size = e->size;
			}
		}
		for (uint32_t i = 0; size != 0 && slot == NULL && i < GPU_SPARES; i++) {
			if (gSpares[i].memory == NULL && !gSpares[i].making) {
				slot = &gSpares[i];
			}
		}
		if (slot == NULL) {
			clock_interval_to_deadline(30, NSEC_PER_SEC, &deadline);
			(void) IOLockSleepDeadline(gGPULock, &gSpares, deadline, THREAD_UNINT);
			continue;
		}
		slot->making = true;
		slot->size = size;
		gSpareBytes += size;
		IOLockUnlock(gGPULock);

		IOBufferMemoryDescriptor * memory = gpuMakeMemory(size);
		uint64_t address = 0;
		bool mapped = memory != NULL;

		IOLockLock(gGPULock);
		if (mapped && (!hakios_gpu_ready() || (address = hakios_gpu_address(size)) == 0)) {
			mapped = false;
		}
		uint32_t spareMapFlags = boardgpu_map_flags_for_spare();
		uint32_t wbMode = hakios_gpu_smmu_wb_mode();
		for (uint64_t offset = 0; mapped && offset < size; offset += 4096) {
			IOByteCount got = 0;
			addr64_t phys = memory->getPhysicalSegment(offset, &got, kIOMemoryMapperNone);

			mapped = phys != 0 && hakios_gpu_map_ex(address + offset, phys, false, spareMapFlags);
			if (mapped) {
				if (boardgpu_map_is_wb(wbMode, spareMapFlags)) {
					gGpuMapBoWbPages++;
				} else {
					gGpuMapSpareNcPages++;
				}
			}
			uint32_t pageIdx = (uint32_t)(offset >> 12);
			bool compYield = mapped && gGPUFastWait != 0u && offset + 4096 < size &&
			    boardgpu_spare_should_yield(pageIdx, GPU_SPARE_YIELD_RUN,
			        __atomic_load_n(&gGPUCompositorWaiting, __ATOMIC_ACQUIRE));
			if (compYield || (mapped && (pageIdx + 1u) % GPU_SPARE_RUN == 0 && offset + 4096 < size)) {
				hakios_gpu_mapped();
				IOLockUnlock(gGPULock);
				if (compYield) {
					delay_for_interval(100, NSEC_PER_USEC);
				}
				IOLockLock(gGPULock);
				mapped = hakios_gpu_ready();
			}
		}
		if (mapped) {
			hakios_gpu_mapped();
			slot->memory = memory;
			slot->address = address;
			gSpareMade++;
		} else {
			if (address != 0 && hakios_gpu_ready()) {
				if (hakios_gpu_unmap(address, size)) {
					hakios_gpu_address_free(address, size);
				} else {
					memory->retain();
				}
			}
			if (memory != NULL) {
				memory->release();
			}
			slot->size = 0;
			gSpareBytes -= size;
			clock_interval_to_deadline(5, NSEC_PER_SEC, &deadline);
			slot->making = false;
			(void) IOLockSleepDeadline(gGPULock, &gSpareMade, deadline, THREAD_UNINT);
			continue;
		}
		slot->making = false;
	}
}

static void
spareStart(void)
{
	thread_t thread;

	if (gGPUSpare != 0 &&
	    kernel_thread_start_priority((thread_continue_t) spareThread, NULL, GPU_SPARE_PRIORITY, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
		IOLog("HakiosGPU: pre-allocated spare buffers enabled (%llu-%llu MiB, %u each, %llu MiB max; gpu_spare=0 to disable)\n",
		    GPU_SPARE_FROM >> 20, GPU_SPARE_TO >> 20, GPU_SPARE_EACH, GPU_SPARE_BYTES >> 20);
	}
}

class HakiosGPUUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(HakiosGPUUserClient);

	task_t                  fTask;
	struct gpu_buffer *     fBuffers;               /* handle n is fBuffers[n - 1] */
	bool                    fClosed;                /* clientClose() gives everything back: nothing more is made (under gGPULock) */
	uint32_t                fNextQueue;
	uint32_t                fNextBuffer;            /* where the search for a free handle starts: one given back is not the next given */
	uint32_t                fBufferCount;
	uint64_t                fBufferBytes;
	uint32_t                fSubmits;
	uint32_t                fFlushes;               /* submissions that pushed buffers out of the cache (gpu_buffer.flushed; never 0) */
	uint32_t                fStrangers;             /* requests that named a buffer the client does not have */
	uint32_t                fLastFence;             /* this client's last submission */
	bool                    fYields;                /* ... which the next waits for (gpu_fair_ms): not the window server */
	bool                    fIsCompositor;          /* backboardd / SpringBoard priority lane on rb[3] */
	char                    fName[32];              /* the program's, for what the log says of a submission that hangs */
	int                     fPid;
	struct gpu_left *       fLeft;                  /* fLeftRoom of them (GPU_LEFT, grown up to GPU_LEFT_MOST) */
	uint32_t                fLeftCount, fLeftRoom;
	struct gpu_kept         fKept[GPU_KEPT];
	uint64_t                fKeptBytes;
	struct boardgpu_syncobj * fSyncobjs[BOARDGPU_SYNCOBJ_HANDLES]; /* protected by gSyncobjLock */

	struct boardgpu_syncobj * syncobjLookupLocked(uint32_t handle);
	uint32_t syncobjInstallLocked(struct boardgpu_syncobj * obj);
	void syncobjCleanupAll(void);
	IOReturn syncobjCreate(struct hakios_syncobj_create * req);
	IOReturn syncobjDestroy(const struct hakios_syncobj_destroy * req);
	IOReturn syncobjResetOrSignal(const struct hakios_syncobj_array * req, bool doSignal);
	IOReturn syncobjTimelineSignal(const struct hakios_syncobj_timeline_array * req);
	IOReturn syncobjQuery(const struct hakios_syncobj_timeline_array * req);
	IOReturn syncobjTransfer(const struct hakios_syncobj_transfer * req);
	IOReturn syncobjWaitCommon(uint64_t handlesAddr, uint64_t pointsAddr, int64_t timeoutNsec,
	    uint32_t count, uint32_t flags, uint32_t * outFirstSignaled);
	IOReturn syncobjExportPort(struct hakios_syncobj_port * req);
	IOReturn syncobjImportPort(struct hakios_syncobj_port * req);

	struct gpu_buffer * buffer(uint32_t handle);
	struct gpu_buffer * newBuffer(IOMemoryDescriptor * memory, uint64_t from, uint64_t size, uint32_t flags, uint32_t * handle,
	    uint64_t shift = 0, uint64_t length = 0);
	struct gpu_buffer * newBufferEx(IOMemoryDescriptor * memory, uint64_t from, uint64_t size, uint32_t flags, uint32_t * handle,
	    uint64_t shift, uint64_t length, uint32_t mapFlags);
	void freeBuffer(struct gpu_buffer * b);
	void giveBack(void);
	bool keep(IOMemoryDescriptor * memory, uint8_t * kernel, uint64_t address, uint64_t size, uint32_t flags);
	IOReturn hostBuffer(struct hakios_host * request);
	IOReturn userBuffer(struct hakios_user_memory * request);
	void dropKept(struct gpu_kept * k);
	void reap(void);
	IOReturn gemNew(struct msm_gem_new * request);
	IOReturn surfaceBuffer(struct hakios_surface * request);
	IOReturn clientSurfaceBuffer(MiniIOSurface * s, struct hakios_surface * request, uint64_t began);
	IOReturn gemInfo(struct msm_gem_info * request);
	IOReturn submit(struct msm_gem_submit * request);
	IOReturn show(const struct hakios_show * request);

public:
	bool says(uint64_t address, const char * which);
	void memoryUse(uint64_t * own, uint64_t * surfaces, uint32_t * buffers, uint64_t * kept) const;
	const char * line(uint64_t own, uint64_t surfaces, uint32_t buffers, uint64_t kept)
	{
		static char text[96];   /* (with gGPULock held: one caller at a time) */

		snprintf(text, sizeof(text), "%6d %-20s %5u buffers, own %5llu MB, surfaces %4llu MB, kept %4llu MB", fPid, fName, buffers,
		    own >> 20, surfaces >> 20, kept >> 20);
		return text;
	}
	uint64_t trimKept(uint64_t now, uint64_t age);
	virtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosGPUUserClient, IOUserClient);

/*
 * The clients there are, for a submission the core does not finish: whose command buffers it was in (gpuSayWhose). A
 * hang during the control centre's animation (scan2's run, 25.11) left a submission and two addresses, and nothing to
 * say which program's work it was.
 */
#define GPU_CLIENTS     64
static HakiosGPUUserClient * gGPUClients[GPU_CLIENTS];

/* With the lock held: what the client has -- its own buffers' bytes, the surfaces' it draws into, how many, what it keeps */
void
HakiosGPUUserClient::memoryUse(uint64_t * own, uint64_t * surfaces, uint32_t * buffers, uint64_t * kept) const
{
	*own = *surfaces = 0;
	*buffers = 0;
	for (uint32_t i = 0; fBuffers != NULL && i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL) {
			(*buffers)++;
			*(fBuffers[i].surface != NULL ? surfaces : own) += fBuffers[i].size;
		}
	}
	*kept = fKeptBytes;
}

/* With the lock held: the kept buffers given back longer than AGE ago let go (AGE 0: all of them); the bytes let go */
uint64_t
HakiosGPUUserClient::trimKept(uint64_t now, uint64_t age)
{
	uint64_t freed = 0;

	for (uint32_t i = 0; i < GPU_KEPT; i++) {
		if (fKept[i].memory != NULL && (age == 0 || now - fKept[i].since > age)) {
			freed += fKept[i].size;
			dropKept(&fKept[i]);
		}
	}
	return freed;
}

/*
 * The kept buffers (struct gpu_kept) were let go only when their own program asked for a buffer again: a program gone to
 * the background, or one that stopped animating, held up to GPU_KEPT_BYTES of them for good -- memory that is no
 * task's, which the memory status (jetsam) neither counts against anybody nor can take back. After a few tours of the
 * system the IOKit's wired memory had grown 620 -> 857 MB (28.11, warm2-4). Now every GPU_TRIM_EVERY seconds, those given
 * back longer than hakios_gpu_kept_seconds ago go, and all of them while the system's memory is low (memorystatus_level
 * under GPU_TRIM_LOW per cent) -- and all of them, every program's, plus idle spares, before a buffer or a surface is
 * refused for want of memory, VA space, or SMMU page tables.
 */
#define GPU_TRIM_EVERY  5
#define GPU_TRIM_LOW    15
extern "C" uint32_t hakios_gpu_kept_seconds;    /* (board/adreno.c: sysctl kern.hakios.gpu_kept_seconds; 0: no trimming) */
extern "C" unsigned int memorystatus_level;     /* (bsd/kern/kern_memorystatus.c: the memory available, per cent) */
static thread_call_t gGPUTrimCall;
static uint64_t gGPUTrimmed;                    /* bytes let go so, for the report */

static uint64_t
gpuTrimAllLocked(void)
{
	uint64_t freed = 0, now = mach_absolute_time();

	for (unsigned i = 0; i < GPU_CLIENTS; i++) {
		if (gGPUClients[i] != NULL) {
			freed += gGPUClients[i]->trimKept(now, 0);
		}
	}
	freed += spareDropAllLocked();
	gGPUTrimmed += freed;
	return freed;
}

extern "C" uint64_t
hakios_gpu_trim_all(void)
{
	uint64_t freed = 0;

	if (gGPULock == NULL) {
		return 0;
	}
	IOLockLock(gGPULock);
	freed = gpuTrimAllLocked();
	IOLockUnlock(gGPULock);
	return freed;
}

static void
gpuTrim(thread_call_param_t unused0 __unused, thread_call_param_t unused1 __unused)
{
	uint32_t seconds = hakios_gpu_kept_seconds;
	uint64_t deadline;

	if (memorystatus_level != 0 && memorystatus_level < GPU_TRIM_LOW) {
		hakios_gpu_trim_all();
	} else if (seconds != 0) {
		uint64_t now = mach_absolute_time(), age, freed = 0;

		nanoseconds_to_absolutetime((uint64_t) seconds * NSEC_PER_SEC, &age);
		IOLockLock(gGPULock);
		for (unsigned i = 0; i < GPU_CLIENTS; i++) {
			if (gGPUClients[i] != NULL) {
				freed += gGPUClients[i]->trimKept(now, age);
			}
		}
		gGPUTrimmed += freed;
		IOLockUnlock(gGPULock);
	}
	clock_interval_to_deadline(GPU_TRIM_EVERY, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(gGPUTrimCall, deadline);
}

/*
 * What the GPU's clients hold, for sysctl kern.hakios.gpu_memory (board/adreno.c): a line a client -- its pid
 * and name, its buffers, the bytes of its own and of the surfaces it draws into, what it keeps for later --, the
 * totals, and the surfaces' (MiniIOSurfaceReport). Asked rarely: every buffer of every client is looked at.
 */
extern "C" int hakios_gpu_memory_report(char * out, size_t room);
extern "C" int
hakios_gpu_memory_report(char * out, size_t room)
{
	size_t at = 0;
	uint64_t allOwn = 0, allSurfaces = 0, allKept = 0;
	uint32_t clients = 0;

	if (gGPULock == NULL || room == 0) {
		return 0;
	}
	IOLockLock(gGPULock);
	for (unsigned i = 0; i < GPU_CLIENTS; i++) {
		HakiosGPUUserClient * c = gGPUClients[i];
		uint64_t own, surfaces, kept;
		uint32_t buffers;

		if (c == NULL) {
			continue;
		}
		c->memoryUse(&own, &surfaces, &buffers, &kept);
		clients++;
		allOwn += own;
		allSurfaces += surfaces;
		allKept += kept;
		if (at < room) {
			at += (size_t) snprintf(out + at, room - at, "%s\n", c->line(own, surfaces, buffers, kept));
		}
	}
	if (at < room) {
		at += (size_t) snprintf(out + at, room - at, "gpu: %u clients, own %llu MB, surfaces %llu MB, kept %llu MB; trimmed %llu MB so far\n",
		    clients, allOwn >> 20, allSurfaces >> 20, allKept >> 20, gGPUTrimmed >> 20);
	}
	IOLockUnlock(gGPULock);
	if (at < room) {
		uint64_t count, bytes, keptBytes;

		MiniIOSurfaceReport(&count, &bytes, &keptBytes);
		at += (size_t) snprintf(out + at, room - at, "surfaces: %llu, %llu MB; %llu MB of memory kept for the next\n", count, bytes >> 20,
		    keptBytes >> 20);
		uint64_t syncs, waits, waited;
		MiniIOSurfaceLockReport(&syncs, &waits, &waited);
		if (at < room) {
			at += (size_t) snprintf(out + at, room - at, "surface locks after the GPU drew: %llu, %llu of them waited for it, %llu us in all\n",
			    syncs, waits, waited);
		}
	}
	return (int) (at < room ? at : room - 1);
}

/* With the lock held: the program whose buffer ADDRESS (the GPU's) is in, said, and whether there was one */
bool
HakiosGPUUserClient::says(uint64_t address, const char * which)
{
	for (uint32_t i = 0; fBuffers != NULL && i < GPU_BUFFERS; i++) {
		const struct gpu_buffer * b = &fBuffers[i];

		if (b->memory != NULL && address >= b->address && address < b->address + b->size) {
			hakios_tl("HakiosGPU: %s at %#llx is %s's (pid %d): its buffer %u of %llu KB, %#llx into it%s; its submissions %u, the last %u\n",
			    which, (unsigned long long) address, fName, fPid, i + 1, (unsigned long long) (b->size >> 10),
			    (unsigned long long) (address - b->address), b->surface != NULL ? ", a surface's" : "", fSubmits, fLastFence);
			return true;
		}
	}
	return false;
}

static void
gpuSayWhose(void)
{
	uint64_t ib[2] = { 0, 0 };
	static const char * const which[2] = { "the first command buffer", "the second command buffer" };

	hakios_gpu_ib(ib);
	for (unsigned k = 0; k < 2; k++) {
		bool said = false;

		for (unsigned i = 0; i < GPU_CLIENTS && !said && ib[k] != 0; i++) {
			said = gGPUClients[i] != NULL && gGPUClients[i]->says(ib[k], which[k]);
		}
		if (!said && ib[k] != 0) {
			hakios_tl("HakiosGPU: %s at %#llx is in no client's buffers\n", which[k], (unsigned long long) ib[k]);
		}
	}
}

bool
HakiosGPUUserClient::initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
		return false;
	}
	/* (held: the requests that wire its pages name it, and a request from whoever has the connection may come after it is gone) */
	fTask = owningTask;
	task_reference(fTask);
	return true;
}

bool
HakiosGPUUserClient::start(IOService * provider)
{
	if (!hakios_gpu_ready() || !IOUserClient::start(provider)) {
		return false;
	}
	fBuffers = IONewZero(struct gpu_buffer, GPU_BUFFERS);
	fLeft = IONewZero(struct gpu_left, GPU_LEFT);
	fLeftRoom = fLeft != NULL ? GPU_LEFT : 0;
	fPid = proc_selfpid();
	proc_name(fPid, fName, sizeof(fName));
	fIsCompositor = boardgpu_is_compositor_name(fName);
	fYields = !fIsCompositor;
	if (fBuffers != NULL) {
		bool first = false;

		IOLockLock(gGPULock);
		for (unsigned i = 0; i < GPU_CLIENTS; i++) {
			if (gGPUClients[i] == NULL) {
				gGPUClients[i] = this;
				break;
			}
		}
		if (gGPUTrimCall == NULL) {
			gGPUTrimCall = thread_call_allocate_with_options(gpuTrim, NULL, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
			first = gGPUTrimCall != NULL;
		}
		IOLockUnlock(gGPULock);
		if (first) {
			uint64_t deadline;

			clock_interval_to_deadline(GPU_TRIM_EVERY, NSEC_PER_SEC, &deadline);
			thread_call_enter_delayed(gGPUTrimCall, deadline);
		}
	}
	return fBuffers != NULL;
}

/*
 * With the lock held, and the GPU done with everything it has been given (`idle`). If it is
 * not -- it has stopped answering -- the buffer's memory stays the GPU's for good: it may yet be
 * written, and must not be somebody else's by then.
 */
void
HakiosGPUUserClient::freeBuffer(struct gpu_buffer * slot)
{
	/*
	 * gpuWait() below lets go of the lock: take the buffer out of its handle first and work on a copy, so that
	 * a second close of the same handle (or the client's closing) cannot free the same memory and address twice.
	 */
	struct gpu_buffer saved = *slot;
	struct gpu_buffer * b = &saved;

	slot->memory = NULL;
	slot->surface = NULL;
	slot->map = NULL;
	slot->client = false;
	fBufferCount--;
	fBufferBytes -= b->size;

	bool busy = hakios_gpu_ready() && b->fence != 0 && !hakios_gpu_done(b->fence);

	if (busy && fLeftCount == fLeftRoom) {
		reap();                                 /* (those the GPU is done with by now make room first) */
	}
	if (busy && fLeftCount == fLeftRoom && fLeftRoom < GPU_LEFT_MOST) {
		/* Allocate & zero the larger fLeft table OUTSIDE gGPULock to avoid stalling compositor submits. */
		const uint32_t oldRoom = fLeftRoom;
		const uint32_t room = MIN(oldRoom != 0 ? 2 * oldRoom : (uint32_t) GPU_LEFT, (uint32_t) GPU_LEFT_MOST);
		IOLockUnlock(gGPULock);
		struct gpu_left * more = IONewZero(struct gpu_left, room);
		IOLockLock(gGPULock);

		if (more != NULL) {
			if (fLeftCount == fLeftRoom && room > fLeftRoom) {
				if (fLeft != NULL) {
					memcpy(more, fLeft, sizeof(*fLeft) * fLeftCount);
					IODelete(fLeft, struct gpu_left, fLeftRoom);
				}
				fLeft = more;
				fLeftRoom = room;
			} else {
				IODelete(more, struct gpu_left, room);
			}
		}
	}
	if (busy && fLeftCount == fLeftRoom) {
		busy = !gpuWait(b->fence, 1000);        /* (nowhere to keep it: this one is waited for) */
	}
	if (busy && fLeftCount < fLeftRoom) {
		struct gpu_left * left = &fLeft[fLeftCount++];

		left->memory = b->memory;
		left->map = b->map;
		left->surface = b->surface;
		left->client = b->client;
		left->address = b->address;
		left->size = b->size;
		left->fence = b->fence;
		left->flags = b->flags;
	} else {
		if (busy) {
			static uint32_t said;

			/*
			 * The GPU may still write it, its SMMU mapping is left: the pages under it are kept for good -- the buffer's own
			 * memory (for a surface made around its maker's memory that is the snapshot or the maker's pages, not the
			 * surface's state page), and the surface itself, whose going would free the snapshot and let the maker's
			 * pages go
			 */
			b->memory->retain();
			if (b->surface != NULL) {
				b->surface->retain();
			}
			if (said++ < 8) {
				IOLog("HakiosGPU: the GPU is not done with what it was given: a buffer of %llu bytes stays its own\n", b->size);
			}
		} else if (b->surface == NULL && !b->client && hakios_gpu_ready() &&
		    keep(b->memory, b->kernel, b->address, b->size, b->flags)) {
			b->memory = NULL;               /* (now the kept one's) */
		} else if (hakios_gpu_ready()) {
			if (hakios_gpu_unmap(b->address, b->size)) {
				hakios_gpu_address_free(b->address, b->size);
			} else {
				if (b->memory != NULL) b->memory->retain();    /* (the 3D core may still reach them: the pages, and the addresses, stay its own) */
			}
		}
		if (b->map != NULL) {
			b->map->release();
		}
		if (b->memory != NULL) {
			b->memory->release();
		}
		if (b->surface != NULL) {
			MiniIOSurfaceDrop(b->surface);
		}
	}
}

/* The buffers that were given back early and that the GPU is done with now: freed. With the lock held. */
void
HakiosGPUUserClient::reap(void)
{
	for (uint32_t i = 0; i < fLeftCount;) {
		struct gpu_left * left = &fLeft[i];

		if (hakios_gpu_ready() && !hakios_gpu_done(left->fence)) {
			i++;
			continue;
		}
		if (left->surface == NULL && !left->client && hakios_gpu_ready() &&
		    keep(left->memory, NULL, left->address, left->size, left->flags)) {
			left->memory = NULL;
		} else if (hakios_gpu_ready()) {
			if (hakios_gpu_unmap(left->address, left->size)) {
				hakios_gpu_address_free(left->address, left->size);
			} else {
				if (left->memory != NULL) left->memory->retain(); /* (the 3D core may still reach them: the pages, and the addresses, stay its own) */
			}
		}
		if (left->map != NULL) {
			left->map->release();
		}
		if (left->memory != NULL) {
			left->memory->release();
		}
		if (left->surface != NULL) {
			MiniIOSurfaceDrop(left->surface);
		}
		*left = fLeft[--fLeftCount];
	}
}

/*
 * Everything of the client's given back, with the lock held (which freeBuffer() may let go of for a while): its buffers,
 * those given back early that the GPU is done with now, and those kept for it.
 */
void
HakiosGPUUserClient::giveBack(void)
{
	for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL) {
			freeBuffer(&fBuffers[i]);
		}
	}
	reap();
	for (uint32_t i = 0; i < GPU_KEPT; i++) {
		dropKept(&fKept[i]);
	}
}

IOReturn
HakiosGPUUserClient::clientClose(void)
{
	if (fBuffers != NULL) {
		IOLockLock(gGPULock);
		for (unsigned i = 0; i < GPU_CLIENTS; i++) {
			if (gGPUClients[i] == this) {
				gGPUClients[i] = NULL;
			}
		}
		fClosed = true;
		if (hakios_gpu_ready() && fLastFence != 0) {
			gpuWait(fLastFence, 1000);
		}
		giveBack();
		if (fLeftCount != 0) {
			IOLog("HakiosGPU: the GPU is not done with %u buffers of a program that is gone: they stay its own\n", fLeftCount);
		}
		IOLockUnlock(gGPULock);
	}
	syncobjCleanupAll();
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
HakiosGPUUserClient::free(void)
{
	syncobjCleanupAll();
	if (fBuffers != NULL) {
		/*
		 * (what is still here: a buffer given back by a call that was waiting for the GPU while the client closed -- early,
		 * to be freed once the GPU is done -- or everything, for a client that never was closed. Given back as at close;
		 * the table is empty after clientClose() otherwise, as nothing is put into it once it has closed.)
		 */
		if (gGPULock != NULL) {
			IOLockLock(gGPULock);
			fClosed = true;
			giveBack();
			IOLockUnlock(gGPULock);
		}
		IODelete(fBuffers, struct gpu_buffer, GPU_BUFFERS);
		fBuffers = NULL;
	}
	if (fTask != NULL) {
		task_deallocate(fTask);
		fTask = NULL;
	}
	if (fLeft != NULL) {
		IODelete(fLeft, struct gpu_left, fLeftRoom);
		fLeft = NULL;
		fLeftRoom = 0;
	}
	IOUserClient::free();
}

struct gpu_buffer *
HakiosGPUUserClient::buffer(uint32_t handle)
{
	if (handle == 0 || handle > GPU_BUFFERS || fBuffers[handle - 1].memory == NULL) {
		/* (a program that names a buffer it has given back draws into somebody else's next: worth knowing) */
		if (handle != 0 && fStrangers++ < 16) {
			IOLog("HakiosGPU: buffer %u is asked for and is not there\n", handle);
		}
		return NULL;
	}
	return &fBuffers[handle - 1];
}

/*
 * A handle and addresses of the GPU's for `size` bytes of a memory descriptor, from byte `from`
 * of it on (wired memory; both in whole pages). With the lock held; NULL: there is no room.
 */
struct gpu_buffer *
HakiosGPUUserClient::newBuffer(IOMemoryDescriptor * memory, uint64_t from, uint64_t size, uint32_t flags, uint32_t * handle,
    uint64_t shift, uint64_t length)
{
	return newBufferEx(memory, from, size, flags, handle, shift, length, boardgpu_map_flags_for_bo(flags));
}

struct gpu_buffer *
HakiosGPUUserClient::newBufferEx(IOMemoryDescriptor * memory, uint64_t from, uint64_t size, uint32_t flags, uint32_t * handle,
    uint64_t shift, uint64_t length, uint32_t mapFlags)
{
	struct gpu_buffer * b = NULL;
	bool mapped = true;

	/*
	 * (the client has closed: clientClose() is giving its buffers back, or has, and one put in now -- the memory of a call
	 * that was on its way, prepared before the lock was taken -- would be nobody's to give back: wired pages, GPU addresses
	 * and a surface held for good. The caller undoes what it made, as for no room.)
	 */
	if (fClosed) {
		return NULL;
	}
	uint64_t trimmed = 0;
	for (uint32_t attempt = 0; attempt < 2u; attempt++) {
		b = NULL;
		for (uint32_t n = 0; n < GPU_BUFFERS; n++) {
			uint32_t i = (fNextBuffer + n) % GPU_BUFFERS;

			if (fBuffers[i].memory == NULL) {
				b = &fBuffers[i];
				*handle = i + 1;
				fNextBuffer = i + 1;
				break;
			}
		}
		if (b == NULL) {
			char msg[256];
			(void) boardgpu_format_refusal_line(msg, sizeof(msg), "newBufferEx", "handles",
			    size, 0, fBufferBytes >> 20, fBufferCount, 0, 0, 0, 0, trimmed >> 10, false);
			gpuRefusalTl("%s", msg);
			if (gpuRefusalSaid()) {
				IOLog("HakiosGPU: no handles left for a buffer of %llu bytes\n", size);
			}
			return NULL;
		}
		if ((b->address = hakios_gpu_address(size)) == 0) {
			uint64_t freed = (attempt == 0u) ? gpuTrimAllLocked() : 0;
			trimmed += freed;
			if (boardgpu_alloc_retry_decision(attempt, false, freed) == BOARDGPU_RETRY_AFTER_TRIM) {
				continue;
			}
			uint64_t used = 0, largest = 0, lost = 0;
			uint32_t live = 0, refused = 0;
			unsigned holes = 0, most = 0;
			hakios_gpu_space(&used, &live, &largest, &holes, &most, &lost, &refused);
			char msg[256];
			(void) boardgpu_format_refusal_line(msg, sizeof(msg), "newBufferEx", "va",
			    size, 0, used >> 20, live, largest >> 20, holes, lost >> 10, refused, trimmed >> 10, false);
			gpuRefusalTl("%s", msg);
			if (gpuRefusalSaid()) {
				IOLog("HakiosGPU: no addresses left for a buffer of %llu bytes\n", size);
			}
			return NULL;
		}
		mapped = true;
		uint64_t failOffset = 0;
		bool failPhys0 = false;
		uint32_t wbMode = hakios_gpu_smmu_wb_mode();
		uint64_t mappedPages = 0;
		bool mappedAsWb = boardgpu_map_is_wb(wbMode, mapFlags);
		for (uint64_t offset = 0; offset < size && mapped; offset += 4096) {
			IOByteCount got = 0;
			addr64_t phys;

			/*
			 * `shift`: memory that does not start on a page of the GPU's (a program's own, which a
			 * surface was made around): GPU page n holds the physical page that byte n * 4096 - shift
			 * of the memory is in, so the memory's first byte is at the buffer's `shift`. No byte past
			 * `length` is asked for: the last page is the one the last byte is in.
			 */
			if (shift != 0 || length != 0) {
				uint64_t at = offset > shift ? offset - shift : 0;

				if (length != 0 && at >= length) {
					at = length - 1;
				}
				phys = memory->getPhysicalSegment(from + at, &got, kIOMemoryMapperNone) & ~(addr64_t) 4095;
			} else {
				phys = memory->getPhysicalSegment(from + offset, &got, kIOMemoryMapperNone);
			}

			if (phys == 0) {
				mapped = false;
				failOffset = offset;
				failPhys0 = true;
			} else if (!hakios_gpu_map_ex(b->address + offset, phys, flags & MSM_BO_GPU_READONLY, mapFlags)) {
				mapped = false;
				failOffset = offset;
				failPhys0 = false;
			} else {
				mappedPages++;
			}
		}
		if (mapped && mappedPages != 0) {
			if (mappedAsWb) {
				gGpuMapBoWbPages += mappedPages;
			} else if (shift != 0 || length != 0) {
				gGpuMapIosurfNcPages += mappedPages;
			} else {
				gGpuMapBoNcPages += mappedPages;
			}
		}
		hakios_gpu_mapped();
		if (mapped) {
			if (attempt != 0u) {
				uint64_t used = 0, largest = 0, lost = 0;
				uint32_t live = 0, refused = 0;
				unsigned holes = 0, most = 0;
				hakios_gpu_space(&used, &live, &largest, &holes, &most, &lost, &refused);
				char msg[256];
				(void) boardgpu_format_refusal_line(msg, sizeof(msg), "newBufferEx", "retry",
				    size, 0, used >> 20, live, largest >> 20, holes, lost >> 10, refused, trimmed >> 10, true);
				gpuRefusalTl("%s", msg);
			}
			break;
		}
		(void)hakios_gpu_unmap(b->address, size);
		hakios_gpu_address_free(b->address, size);
		uint64_t freed = (attempt == 0u && !failPhys0) ? gpuTrimAllLocked() : 0;
		trimmed += freed;
		if (boardgpu_alloc_retry_decision(attempt, failPhys0, freed) == BOARDGPU_RETRY_AFTER_TRIM) {
			continue;
		}
		uint64_t used = 0, largest = 0, lost = 0;
		uint32_t live = 0, refused = 0;
		unsigned holes = 0, most = 0;
		hakios_gpu_space(&used, &live, &largest, &holes, &most, &lost, &refused);
		char msg[256];
		(void) boardgpu_format_refusal_line(msg, sizeof(msg), "newBufferEx",
		    failPhys0 ? "phys" : "smmu_map", size, failOffset,
		    used >> 20, live, largest >> 20, holes, lost >> 10, refused, trimmed >> 10, false);
		gpuRefusalTl("%s", msg);
		IOLog("HakiosGPU: a buffer of %llu bytes cannot be entered into the GPU's address space\n", size);
		return NULL;
	}
	if (b == NULL || !mapped) {
		return NULL;
	}
	b->size = size;
	b->flags = flags;
	b->seed = 0;
	b->pushed = 0;
	b->seen = false;
	b->seeded = false;
	b->fence = 0;
	b->flushSize = 0;
	b->flushed = 0;
	b->surface = NULL;
	b->map = NULL;
	b->client = false;
	b->coherent = false;
	fBufferCount++;
	fBufferBytes += size;
	return b;
}

/* With the lock held. */
void
HakiosGPUUserClient::dropKept(struct gpu_kept * k)
{
	if (k->memory == NULL) {
		return;
	}
	if (hakios_gpu_ready()) {
		if (hakios_gpu_unmap(k->address, k->size)) {
			hakios_gpu_address_free(k->address, k->size);
		} else {
			k->memory->retain();    /* (the 3D core may still reach them: the pages, and the addresses, stay its own) */
		}
	}
	k->memory->release();
	k->memory = NULL;
	fKeptBytes -= k->size;
	gKeptTotalBytes -= k->size;
}

/* With the lock held, the GPU done with the buffer: kept if it is worth it (those kept longest make way). */
bool
HakiosGPUUserClient::keep(IOMemoryDescriptor * memory, uint8_t * kernel, uint64_t address, uint64_t size, uint32_t flags)
{
	if (flags & GPU_BUFFER_HOST) {
		return false;                   /* the program's own pages: never another's */
	}
	if (fClosed) {
		return false;                   /* (the kept ones were given back as the client closed: none is kept after) */
	}
	struct gpu_kept * place = NULL;

	if (gGPUKeep == 0 || size < GPU_KEEP_FROM || size > GPU_KEPT_BYTES / 2 || memory == NULL ||
	    (kernel == NULL && OSDynamicCast(IOBufferMemoryDescriptor, memory) == NULL)) {
		return false;
	}
	for (;;) {
		struct gpu_kept * oldest = NULL;

		place = NULL;
		for (uint32_t i = 0; i < GPU_KEPT; i++) {
			if (fKept[i].memory == NULL) {
				place = place != NULL ? place : &fKept[i];
			} else if (oldest == NULL || fKept[i].since < oldest->since) {
				oldest = &fKept[i];
			}
		}
		if (place != NULL && !boardgpu_kept_exceeds_caps(fKeptBytes, gKeptTotalBytes, size,
		    GPU_KEPT_BYTES, GPU_KEPT_GLOBAL_BYTES)) {
			break;
		}
		if (place == NULL || fKeptBytes + size > GPU_KEPT_BYTES) {
			if (oldest == NULL) {
				return false;
			}
			dropKept(oldest);
			continue;
		}
		/* Global cap reached: evict oldest kept buffer across other clients first, then self. */
		bool droppedAny = false;
		for (unsigned ci = 0; ci < GPU_CLIENTS && !droppedAny; ci++) {
			HakiosGPUUserClient * other = gGPUClients[ci];
			if (other == NULL || other == this) {
				continue;
			}
			struct gpu_kept * victim = NULL;
			for (uint32_t j = 0; j < GPU_KEPT; j++) {
				if (other->fKept[j].memory != NULL && (victim == NULL || other->fKept[j].since < victim->since)) {
					victim = &other->fKept[j];
				}
			}
			if (victim != NULL) {
				other->dropKept(victim);
				droppedAny = true;
			}
		}
		if (!droppedAny) {
			if (oldest == NULL) {
				return false;
			}
			dropKept(oldest);
		}
	}
	place->memory = memory;
	place->kernel = kernel != NULL ? kernel : (uint8_t *) OSDynamicCast(IOBufferMemoryDescriptor, memory)->getBytesNoCopy();
	place->address = address;
	place->size = size;
	place->flags = flags;
	place->since = mach_absolute_time();
	fKeptBytes += size;
	gKeptTotalBytes += size;
	return true;
}

IOReturn
HakiosGPUUserClient::gemNew(struct msm_gem_new * request)
{
	uint64_t size = round_page_64(request->size), began = mach_absolute_time();
	struct gpu_buffer * b;
	IOBufferMemoryDescriptor * memory;

	if (size == 0 || size > GPU_BUFFER_MAX) {
		return kIOReturnBadArgument;
	}
	/* one kept of this size and kind, if there is one (the one kept last: likeliest still in the caches' way) */
	IOLockLock(gGPULock);
	if (fClosed) {
		IOLockUnlock(gGPULock);
		return kIOReturnNotOpen;                /* (nothing is put in the table once the client has closed: newBuffer) */
	}
	struct gpu_kept * found = NULL;
	uint64_t old;

	nanoseconds_to_absolutetime(GPU_KEPT_SECONDS * NSEC_PER_SEC, &old);
	for (uint32_t i = 0; i < GPU_KEPT; i++) {
		struct gpu_kept * k = &fKept[i];

		if (k->memory != NULL && began - k->since > old) {
			dropKept(k);
		}

		if (k->memory != NULL && k->size == size && k->flags == request->flags && (found == NULL || k->since > found->since)) {
			found = k;
		}
	}
	for (uint32_t n = 0; found != NULL && n < GPU_BUFFERS; n++) {
		uint32_t h = (fNextBuffer + n) % GPU_BUFFERS;

		if (fBuffers[h].memory == NULL) {
			b = &fBuffers[h];
			bzero(b, sizeof(*b));
			b->memory = found->memory;
			b->kernel = found->kernel;
			b->address = found->address;
			b->size = found->size;
			b->flags = found->flags;
			b->coherent = boardgpu_bo_is_coherent_ex(hakios_gpu_smmu_wb_mode(),
			    (b->flags & GPU_BO_GPU_ONLY) != 0u, false, (b->flags & GPU_BO_GPU_ONLY) == 0u);
			fNextBuffer = h + 1;
			fBufferCount++;
			fBufferBytes += size;
			request->handle = h + 1;
			found->memory = NULL;
			fKeptBytes -= size;
			gKeptTotalBytes -= size;
			gGPUStat.given_again++;
			IOLockUnlock(gGPULock);
			if (gGPUKeep == 2 && b->kernel != NULL) {
				bzero(b->kernel, (size_t) b->size);
			}
			return kIOReturnSuccess;
		}
	}
	for (uint32_t i = 0; gGPUSpare != 0 && boardgpu_should_record_spare_miss(request->flags) &&
	    i < GPU_SPARES; i++) {
		struct gpu_spare * s = &gSpares[i];

		if (s->memory == NULL || s->making || s->size != size) {
			continue;
		}
		for (uint32_t n = 0; n < GPU_BUFFERS; n++) {
			uint32_t h = (fNextBuffer + n) % GPU_BUFFERS;

			if (fBuffers[h].memory == NULL) {
				b = &fBuffers[h];
				bzero(b, sizeof(*b));
				b->memory = s->memory;
				b->kernel = NULL;
				b->address = s->address;
				b->size = size;
				b->flags = request->flags;
				b->coherent = boardgpu_bo_is_coherent_ex(hakios_gpu_smmu_wb_mode(),
				    (b->flags & GPU_BO_GPU_ONLY) != 0u, false, (b->flags & GPU_BO_GPU_ONLY) == 0u);
				fNextBuffer = h + 1;
				fBufferCount++;
				fBufferBytes += size;
				request->handle = h + 1;
				s->memory = NULL;
				s->size = 0;
				gSpareBytes -= size;
				gSpareGiven++;
				spareAsked(size, false);
				IOLockUnlock(gGPULock);
				return kIOReturnSuccess;
			}
		}
		break;
	}
	IOLockUnlock(gGPULock);
	memory = gpuMakeMemory(size);
	if (memory == NULL) {
		/* Why: the same size from the kernel's shared data range directly, for its error */
		static uint32_t asked;
		if (asked++ < 6) {
			vm_offset_t probe = 0;
			kern_return_t kr = kmem_alloc(kernel_map, &probe, (vm_size_t) size, (kma_flags_t)(KMA_DATA_SHARED | KMA_ZERO), VM_KERN_MEMORY_IOKIT);
			IOLog("HakiosGPU: kmem_alloc of the same %llu bytes: %d; free pages %u, wired %u\n", size, kr, vm_page_free_count,
			    vm_page_wire_count);
			if (kr == KERN_SUCCESS) {
				kmem_free(kernel_map, probe, (vm_size_t) size);
			}
		}
		blameSay("HakiosGPU: no memory for a buffer of %llu bytes (%u buffers, %llu MB with this client)\n", size, fBufferCount,
		    fBufferBytes >> 20);
		return kIOReturnNoMemory;
	}
	IOLockLock(gGPULock);
	b = newBuffer(memory, 0, size, request->flags, &request->handle);
	if (b != NULL) {
		b->memory = memory;
		b->kernel = NULL;               /* (no kernel mapping is kept: gpu_cached=1 and gpu_keep=2 have nothing to clear) */
		b->coherent = boardgpu_bo_is_coherent_ex(hakios_gpu_smmu_wb_mode(),
		    (b->flags & GPU_BO_GPU_ONLY) != 0u, false, (b->flags & GPU_BO_GPU_ONLY) == 0u);
		gGPUStat.made++;
		gGPUStat.making += mach_absolute_time() - began;
		if (boardgpu_should_record_spare_miss(request->flags)) {
			spareAsked(size, true);
		}
	}
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		memory->release();
		gpuRefusalTl("HakiosGPU: refuse op=gemNew stage=newBufferEx sz=%llu pid=%d comm=%s\n",
		    (unsigned long long) size, fPid, fName);
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::hostBuffer(struct hakios_host * request)
{
	const uint64_t start = trunc_page_64(request->address), end = round_page_64(request->address + request->bytes);
	const uint64_t from = request->address - start, size = (request->bytes + 4095) & ~4095ull;
	struct gpu_buffer * b;
	IOMemoryDescriptor * memory;
	IOReturn ret;

	/*
	 * (the size before it is rounded: bytes within 4095 of 2^64 round to a size of 0, which passed, and the GPU address
	 * given for it was given again to the next buffer)
	 */
	if (request->bytes == 0 || request->bytes > GPU_BUFFER_MAX || (request->address & 4095) != 0 || size == 0 ||
	    size > GPU_BUFFER_MAX || end <= start) {
		return kIOReturnBadArgument;
	}
	memory = IOMemoryDescriptor::withAddressRange(start, end - start, kIODirectionInOut, fTask);
	if (memory == NULL) {
		return kIOReturnNoMemory;
	}
	if ((ret = memory->prepare()) != kIOReturnSuccess) {
		memory->release();
		return ret;
	}
	IOMemoryMap * map = memory->map(kIOMapAnywhere);       /* the kernel's view, to push the program's writes out of the cache */
	if (map == NULL) {
		memory->complete();
		memory->release();
		return kIOReturnVMError;
	}
	IOLockLock(gGPULock);
	b = newBuffer(memory, from, size, GPU_BUFFER_HOST | (request->flags & MSM_BO_GPU_READONLY), &request->handle);
	if (b != NULL) {
		b->memory = memory;
		b->map = map;
		b->kernel = (uint8_t *) map->getVirtualAddress() + from;
		b->flushSize = request->bytes;
		b->seen = true;                 /* the program writes it whenever it likes: pushed out for every submission */
		b->coherent = boardgpu_bo_is_coherent_ex(hakios_gpu_smmu_wb_mode(), false, false, true);
	}
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		map->release();
		memory->complete();
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/*
 * The memory of an IOSurface as a buffer: its pixels, from the page after the surface's shared
 * state on (MiniIOSurface.h). The surface is held for as long as the buffer is there. A surface
 * that is a buffer of this client's already is that buffer again, as with Linux's handles: so
 * the client must not be giving that buffer back at the same moment (freedreno asks under the
 * lock it gives buffers back under). Asked only to describe (kHakiosDescribe), no buffer is made.
 */
IOReturn
HakiosGPUUserClient::surfaceBuffer(struct hakios_surface * request)
{
	MiniIOSurface * s = MiniIOSurfaceCopy(request->surface);
	struct gpu_buffer * b = NULL;
	IOMemoryDescriptor * memory;
	uint64_t size, began = mach_absolute_time();

	if (s == NULL) {
		return kIOReturnNotFound;
	}
	if (s->client != NULL) {
		return clientSurfaceBuffer(s, request, began);
	}
	size = round_page_64(s->info.allocSize);
	memory = IOSubMemoryDescriptor::withSubRange(s->memory, PAGE_SIZE, size, kIODirectionInOut);
	if (memory == NULL || size == 0 || size > GPU_BUFFER_MAX) {
		OSSafeReleaseNULL(memory);
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	/*
	 * (the GPU's buffer runs past the surface: freedreno lays an image out with its height aligned to four
	 * rows, and SpringBoard's 2622x1206 surfaces -- 1208 rows of 10496 bytes -- were refused for wanting
	 * 14 KB more than they have; the pages past the end repeat the last one, as for a program's memory)
	 */
	uint64_t mapped = round_page_64(size + 4 * (uint64_t)s->info.bytesPerRow) + PAGE_SIZE;

	request->size = mapped;
	request->offset = s->info.offset;
	request->rowBytes = s->info.bytesPerRow;
	request->width = s->info.width;
	request->height = s->info.height;
	request->pixelFormat = s->info.pixelFormat;
	request->planes = s->info.planeCount;
	if (request->handle == kHakiosDescribe) {
		request->handle = 0;
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	IOLockLock(gGPULock);
	for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL && fBuffers[i].surface == s) {
			b = &fBuffers[i];
			request->handle = i + 1;
			break;
		}
	}
	if (b != NULL) {
		memory->release();
		MiniIOSurfaceDrop(s);
	} else {
		bool isScanout = (s->scanoutPhys != 0);
		uint32_t mapFlags = boardgpu_map_flags_for_surface(isScanout);
		if ((b = newBufferEx(s->memory, PAGE_SIZE, mapped, 0, &request->handle, 0, size, mapFlags)) != NULL) {
			b->memory = memory;
			b->kernel = s->kbase + PAGE_SIZE;
			b->flushSize = size;
			b->surface = s;
			b->coherent = boardgpu_bo_is_coherent_ex(hakios_gpu_smmu_wb_mode(), false, isScanout, true);
			gGPUStat.surfaces++;
		}
	}
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/*
 * A surface made around memory of a program's own (IOSurfaceAddress): its pages are held in place
 * already (MiniIOSurface's prepare()), so they are entered into the GPU's address space as they
 * are. The memory need not start on a page of the GPU's: the buffer starts on the page its first
 * byte is in, and the pixels at that byte's place in it, which goes back to the program as more of
 * the offset. The rows are the program's and the GPU may not take them; that is for the program's
 * side to see in the description (rowBytes). iconservicesagent and SpringBoard hand the window
 * server every icon this way; refused, the home screen's draws had no textures and it stayed black.
 */
IOReturn
HakiosGPUUserClient::clientSurfaceBuffer(MiniIOSurface * s, struct hakios_surface * request, uint64_t began)
{
	struct gpu_buffer * b = NULL;
	uint64_t length = s->info.allocSize, shift = s->clientAddress & 4095, size;

	/* (a page more than the memory: freedreno lays an image out with its height aligned to four
	 * rows, and a 41-row icon was refused for wanting 44; the page past the end repeats the last
	 * one of the memory, so whatever reads there reads the program's own bytes) */
	size = round_page_64(shift + length) + PAGE_SIZE;
	if (length == 0 || size > GPU_BUFFER_MAX) {
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	request->size = size;
	request->offset = (uint32_t) (s->info.offset + shift);
	if (gGPUClientSnapshot && s->kpixels != NULL) {          /* (as the copy below will be) */
		request->size = round_page_64(length + 4 * (uint64_t) s->info.bytesPerRow) + PAGE_SIZE;
		request->offset = (uint32_t) s->info.offset;
	}
	request->rowBytes = s->info.bytesPerRow;
	request->width = s->info.width;
	request->height = s->info.height;
	request->pixelFormat = s->info.pixelFormat;
	request->planes = s->info.planeCount;
	if (request->handle == kHakiosDescribe) {
		request->handle = 0;
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	IOLockLock(gGPULock);
	for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL && fBuffers[i].surface == s) {
			b = &fBuffers[i];
			request->handle = i + 1;
			break;
		}
	}
	if (b != NULL) {
		MiniIOSurfaceDrop(s);
	} else if (gGPUClientSnapshot && s->snapshot != NULL) {
		/* the copy made with the surface (MiniIOSurface.h `snapshot`), again if its maker has written it since */
		IOBufferMemoryDescriptor * copy = s->snapshot;

		s->refreshSnapshot();
		uint64_t mapped = copy->getLength();

		request->size = mapped;
		request->offset = (uint32_t) s->info.offset;
		if ((b = newBufferEx(copy, 0, mapped, 0, &request->handle, 0, mapped,
		    boardgpu_map_flags_for_surface(s->scanoutPhys != 0))) != NULL) {
			copy->retain();
			b->memory = copy;
			b->kernel = (uint8_t *) copy->getBytesNoCopy();
			b->surface = s;
			b->seed = s->snapshotSeed;
			gGPUStat.surfaces++;
		}
	} else if (gGPUClientSnapshot && s->kpixels != NULL) {
		/*
		 * (boot-arg gpu_client_snapshot, default 1) Snapshot allocation + memcpy moved OUTSIDE gGPULock
		 * so multi-MB client icon/surface copies never stall compositor submits. Re-check fClosed and
		 * duplicate surface handles after re-acquiring gGPULock to keep it race-free.
		 */
		IOLockUnlock(gGPULock);
		IOBufferMemoryDescriptor * copy = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
		    kIODirectionInOut | kIOMemoryKernelUserShared | (gGPUCached ? 0 : kIOMapWriteCombineCache),
		    (vm_size_t) round_page_64(length + 4 * (uint64_t) s->info.bytesPerRow) + PAGE_SIZE, PAGE_SIZE);
		if (copy != NULL) {
			memcpy(copy->getBytesNoCopy(), s->kpixels, (size_t) length);
		}
		IOLockLock(gGPULock);
		if (fClosed) {
			OSSafeReleaseNULL(copy);
			gGPUStat.taking += mach_absolute_time() - began;
			IOLockUnlock(gGPULock);
			MiniIOSurfaceDrop(s);
			return kIOReturnNotOpen;
		}
		for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
			if (fBuffers[i].memory != NULL && fBuffers[i].surface == s) {
				b = &fBuffers[i];
				request->handle = i + 1;
				break;
			}
		}
		if (b != NULL) {
			OSSafeReleaseNULL(copy);
			MiniIOSurfaceDrop(s);
		} else if (copy != NULL) {
			uint64_t mapped = copy->getLength();

			request->size = mapped;
			request->offset = (uint32_t) s->info.offset;
			if ((b = newBufferEx(copy, 0, mapped, 0, &request->handle, 0, mapped,
			    boardgpu_map_flags_for_surface(s->scanoutPhys != 0))) != NULL) {
				b->memory = copy;
				b->kernel = (uint8_t *) copy->getBytesNoCopy();
				b->surface = s;
				b->coherent = boardgpu_bo_is_coherent_ex(hakios_gpu_smmu_wb_mode(), false, false, true);
				gGPUStat.surfaces++;
			} else {
				copy->release();
			}
		}
	} else if ((b = newBufferEx(s->client, 0, size, s->clientReadOnly ? MSM_BO_GPU_READONLY : 0, &request->handle, shift,
	    length, boardgpu_map_flags_for_surface(s->scanoutPhys != 0))) != NULL) {
		/* (pages its maker may only read are the GPU's to read only: it reaches them past the maker's mapping, and they
		 * may be a file's, shared with every other program that maps it) */
		s->client->retain();
		b->memory = s->client;
		b->kernel = s->kpixels;
		b->flushSize = length;
		b->surface = s;
		b->coherent = boardgpu_bo_is_coherent_ex(hakios_gpu_smmu_wb_mode(), false, false, true);
		gGPUStat.surfaces++;
	}
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		MiniIOSurfaceDrop(s);
		gpuRefusalTl("HakiosGPU: refuse op=clientSurfaceBuffer stage=no_bo sz=%llu sid=%u pid=%d comm=%s\n",
		    (unsigned long long) size, request->surface, fPid, fName);
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/*
 * Pages of the client's own as a buffer, as Linux's userptr: wired for as long as the buffer is there,
 * entered into the GPU's address space, and seen by the kernel through a mapping of its own (for the
 * cache: they are ordinary memory, pushed out of this processor's cache at every submission that
 * names them). Vulkan's VK_EXT_external_memory_host over it (Turnip, components/metal/tools/mesa/darwin-drm): Metal's
 * no-copy buffers, CoreAnimation's backing stores.
 */
IOReturn
HakiosGPUUserClient::userBuffer(struct hakios_user_memory * request)
{
	IOMemoryDescriptor * memory = NULL;
	struct gpu_buffer * b;
	uint64_t began = mach_absolute_time();

	if ((request->address & PAGE_MASK) || (request->size & PAGE_MASK) || request->size == 0 ||
	    request->size > GPU_BUFFER_MAX) {
		static uint32_t said;

		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: not whole pages of %u bytes\n",
			    request->address, request->size, (unsigned) PAGE_SIZE);
		}
		return kIOReturnBadArgument;
	}
	/* pages the client may only read (a window server's view of another program's backing store): the GPU reads them only */
	IOReturn prepared = kIOReturnNoMemory;
	for (int pass = 0; pass < 2 && prepared != kIOReturnSuccess; pass++) {
		memory = IOMemoryDescriptor::withAddressRange(request->address, request->size,
		    pass == 0 ? kIODirectionInOut : kIODirectionOut, fTask);
		if (memory == NULL) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: no descriptor\n", request->address, request->size);
			return kIOReturnNoMemory;
		}
		prepared = memory->prepare();
		if (prepared != kIOReturnSuccess) {
			memory->release();
			memory = NULL;
		} else if (pass == 1) {
			request->flags |= MSM_BO_GPU_READONLY;
		}
	}
	if (memory == NULL) {
		static uint32_t said;

		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's cannot be wired: %#x\n",
			    request->address, request->size, prepared);
		}
		return kIOReturnVMError;
	}
	IOLockLock(gGPULock);
	uint32_t userFlags = boardgpu_sanitize_user_bo_flags(request->flags);
	b = newBufferEx(memory, 0, request->size, userFlags, &request->handle, 0, 0, BOARDGPU_MAP_NC);
	if (b != NULL) {
		b->memory = memory;             /* (its pages unwired as it goes: IOGeneralMemoryDescriptor::free) */
		b->kernel = NULL;
		b->client = true;
		b->coherent = boardgpu_bo_is_coherent_ex(hakios_gpu_smmu_wb_mode(), false, false, true);
		b->seen = true;
		gGPUStat.surfaces++;
	}
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		static uint32_t said;

		gpuRefusalTl("HakiosGPU: refuse op=userBuffer stage=no_bo sz=%llu pid=%d comm=%s\n",
		    (unsigned long long) request->size, fPid, fName);
		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: no room for them in the GPU\n",
			    request->address, request->size);
		}
		memory->complete();
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::gemInfo(struct msm_gem_info * request)
{
	struct gpu_buffer * b;
	IOReturn ret = kIOReturnSuccess;

	IOLockLock(gGPULock);
	b = buffer(request->handle);
	if (b == NULL) {
		ret = kIOReturnBadArgument;
	} else if (request->info == MSM_INFO_GET_OFFSET) {
		request->value = (uint64_t) request->handle << 32;      /* nobody maps by it here */
	} else if (request->info == MSM_INFO_GET_IOVA) {
		/*
		 * The address the buffer was given when it was made, and the buffer's until it is
		 * given back. Nothing here ever moves a live buffer, so a caller may ask once and
		 * keep the answer -- which is what freedreno does (fd_bo_init_common).
		 */
		request->value = b->address;
	} else if (request->info == MSM_INFO_SET_IOVA) {
		/*
		 * Where a buffer goes is not the program's to choose here: every client is in the
		 * one SMMU context 0, so an address one program picked would be a place in every
		 * other program's space as well. Linux draws the line in the same place for the
		 * two parameters that describe a space -- VA_START and VA_SIZE are refused unless
		 * the client has page tables of its own (adreno_gpu.c, adreno_get_param) -- and
		 * placing a buffer is the stronger request of the two. Said once, by name, rather
		 * than returned as a bare code nobody can look up.
		 */
		if (!gGPUSaidSetIova) {
			gGPUSaidSetIova = true;
			IOLog("HakiosGPU: a program asked to place buffer %u at %#llx itself: refused. There is one "
			    "page table here for every client, so addresses are the kernel's to give and "
			    "MSM_INFO_GET_IOVA is how to learn them\n", request->handle, request->value);
		}
		ret = kIOReturnUnsupported;
	} else if (request->info == MSM_INFO_GET_FLAGS) {
		request->value = b->flags;
	} else if (request->info != MSM_INFO_SET_NAME) {            /* a name for somebody's debugger: not kept */
		ret = kIOReturnUnsupported;
	}
	IOLockUnlock(gGPULock);
	return ret;
}

struct CompositorSubmitGuard {
	bool fActive;
	bool fNeedWake;

	explicit CompositorSubmitGuard(bool isCompositor) : fActive(false), fNeedWake(false)
	{
		if (isCompositor) {
			(void) boardgpu_comp_enter(&gGPUCompositorWaiting);
			fActive = true;
		}
	}

	void decrement(void)
	{
		if (fActive) {
			fActive = false;
			if (boardgpu_comp_leave(&gGPUCompositorWaiting, &gGPUCompDoneSeq)) {
				fNeedWake = true;
			}
		}
	}

	void wakeIfNeeded(void)
	{
		if (fNeedWake) {
			fNeedWake = false;
			if (gGPUFastWait != 0u) {
				(void) boardgpu_wait_publish(&gGPUCompDoneSeq);
				if (!boardgpu_wait_has_waiters(&gCompWaiters)) {
					return;
				}
			}
			IOLock * clock = __atomic_load_n(&gCompWaitLock, __ATOMIC_ACQUIRE);
			if (clock != NULL) {
				IOLockLock(clock);
				IOLockWakeup(clock, &gCompWaitChan, false);
				IOLockUnlock(clock);
			}
		}
	}

	~CompositorSubmitGuard()
	{
		decrement();
		wakeIfNeeded();
	}
};

/*
 * Background client priority handoff: called strictly OUTSIDE gGPULock.
 * Sleeps on gCompWaitLock until gGPUCompositorWaiting drops to 0 (or bounded
 * timeout expires) so backboardd/SpringBoard acquire gGPULock and rb[3] first
 * without spinlock burn.
 */
static bool
gpuYieldToCompositor(uint32_t maxWaitMs, uint64_t * outWaitedTicks)
{
	if (__atomic_load_n(&gGPUCompositorWaiting, __ATOMIC_ACQUIRE) == 0u) {
		return false;
	}
	uint64_t began = mach_absolute_time(), patience;
	nanoseconds_to_absolutetime((uint64_t) maxWaitMs * NSEC_PER_MSEC, &patience);
	IOLock * clock = __atomic_load_n(&gCompWaitLock, __ATOMIC_ACQUIRE);

	while (__atomic_load_n(&gGPUCompositorWaiting, __ATOMIC_ACQUIRE) > 0u) {
		if (mach_absolute_time() - began >= patience) {
			break;
		}
		if (clock != NULL) {
			IOLockLock(clock);
			if (gGPUFastWait != 0u) {
				boardgpu_wait_register(&gCompWaiters);
			}
			if (__atomic_load_n(&gGPUCompositorWaiting, __ATOMIC_SEQ_CST) == 0u) {
				if (gGPUFastWait != 0u) {
					boardgpu_wait_unregister(&gCompWaiters);
				}
				IOLockUnlock(clock);
				break;
			}
			uint64_t deadline;
			clock_interval_to_deadline(BOARDGPU_FENCE_WAKE_US, NSEC_PER_USEC, &deadline);
			(void) IOLockSleepDeadline(clock, &gCompWaitChan, deadline, THREAD_UNINT);
			if (gGPUFastWait != 0u) {
				boardgpu_wait_unregister(&gCompWaiters);
			}
			IOLockUnlock(clock);
		} else {
			delay_for_interval(50, NSEC_PER_USEC);
		}
	}
	if (outWaitedTicks != NULL) {
		*outWaitedTicks = mach_absolute_time() - began;
	}
	return true;
}

IOReturn
HakiosGPUUserClient::submit(struct msm_gem_submit * request)
{
	struct msm_gem_submit_bo * bos = NULL;
	struct msm_gem_submit_cmd * cmds = NULL;
	uint64_t addresses[GPU_SUBMIT_CMDS];
	uint32_t words[GPU_SUBMIT_CMDS], count = 0;
	uint64_t began, nanos, again;
	const bool timedSubmit = gQueueCostThreshold != 0u && fIsCompositor;
	const uint64_t entered = timedSubmit ? mach_absolute_time() : 0u;
	uint64_t lockStart = 0, acquired = 0, ringStart = 0, ringEnd = 0;
	uint32_t heldPolls = 0;
	GPUQueueCost report;
	bool reportReady = false;
	bool didFlushNc = false;
	bool didSkipWb = false;
	uint32_t pendingFairWaits = 0;
	uint64_t pendingFairWaited = 0;
	uint32_t pendingCompWaits = 0;
	IOReturn ret = kIOReturnBadArgument;

	if (request->nr_cmds == 0 || request->nr_cmds > GPU_SUBMIT_CMDS || request->nr_bos == 0 || request->nr_bos > GPU_SUBMIT_BOS) {
		if (gpuRefusalSaid()) {
			IOLog("HakiosGPU: a submission of %u command buffers in %u buffers: not taken\n", request->nr_cmds, request->nr_bos);
		}
		return kIOReturnBadArgument;
	}
	bos = IONew(struct msm_gem_submit_bo, request->nr_bos);
	cmds = IONew(struct msm_gem_submit_cmd, request->nr_cmds);
	if (bos == NULL || cmds == NULL) {
		ret = kIOReturnNoMemory;
		goto out;
	}
	if (copyin((user_addr_t) request->bos, bos, request->nr_bos * sizeof(*bos)) != 0 ||
	    copyin((user_addr_t) request->cmds, cmds, request->nr_cmds * sizeof(*cmds)) != 0) {
		ret = kIOReturnVMError;
		goto out;
	}
	{
	/*
	 * Priority handoff: compositor increments gGPUCompositorWaiting BEFORE acquiring
	 * gGPULock and decrements right after ring submission (guaranteed on every exit path).
	 * Background clients seeing gGPUCompositorWaiting > 0 yield cleanly OUTSIDE gGPULock.
	 */
	CompositorSubmitGuard compGuard(fIsCompositor);
	if (fIsCompositor || hakios_adreno_core_mhz() < 1025u) {
		const uint64_t boostNow = mach_absolute_time();
		const uint64_t prevBoost = __atomic_load_n(&gLastCpuBoostTicks, __ATOMIC_RELAXED);
		if (gCpuBoostMinTicks != 0ULL && boostNow - prevBoost >= gCpuBoostMinTicks) {
			__atomic_store_n(&gLastCpuBoostTicks, boostNow, __ATOMIC_RELAXED);
			hakios_cpufreq_hint();
		}
	}
	if (boardgpu_should_yield_to_compositor(fIsCompositor,
	    __atomic_load_n(&gGPUCompositorWaiting, __ATOMIC_ACQUIRE))) {
		uint64_t yTicks = 0;
		if (gpuYieldToCompositor(boardgpu_comp_yield_timeout_ms(gGPUFairMs), &yTicks) && gGPUFairMs != 0u) {
			pendingFairWaits++;
			pendingFairWaited += yTicks;
			pendingCompWaits++;
		}
	}

	if (hakios_gpu_ready() && hakios_gpu_waking()) {
		for (uint32_t w = 0u; w < 120u && hakios_gpu_ready() && hakios_gpu_waking(); w++) {
			delay_for_interval(500, NSEC_PER_USEC);
		}
	}

	if (timedSubmit) {
		lockStart = mach_absolute_time();
	}
	IOLockLock(gGPULock);
	if (timedSubmit) {
		acquired = mach_absolute_time();
	}
	if (fClosed || fBuffers == NULL) {
		IOLockUnlock(gGPULock);
		ret = kIOReturnNotOpen;
		goto out;
	}
	if (hakios_gpu_ready() && hakios_gpu_waking()) {
		IOLockUnlock(gGPULock);
		for (uint32_t w = 0u; w < 120u && hakios_gpu_ready() && hakios_gpu_waking(); w++) {
			delay_for_interval(500, NSEC_PER_USEC);
		}
		IOLockLock(gGPULock);
		if (timedSubmit) {
			acquired = mach_absolute_time();
		}
		if (fClosed || fBuffers == NULL) {
			IOLockUnlock(gGPULock);
			ret = kIOReturnNotOpen;
			goto out;
		}
	}
	if (!hakios_gpu_ready() || hakios_gpu_sleeping()) {
		IOLockUnlock(gGPULock);
		ret = kIOReturnNotReady;
		goto out;
	}
	/*
	 * A surface this submission draws into that the display's driver is copying to the panel right now: waited for, the
	 * lock let go meanwhile (MiniIOSurface shownReading). A copy takes some 10 ms at most; past GPU_SHOWN_WAIT_MS the
	 * submission goes on all the same, as before.
	 */
	IOLock * const retireLock = gShownWaitEnabled && (fIsCompositor || gShownWaitEnabled == 3u) ?
	    __atomic_load_n(&gCompWaitLock, __ATOMIC_ACQUIRE) : NULL;
	const bool stage = gShownWaitEnabled == 3u;
	const bool shortRetire = stage || (gShownWaitEnabled == 2u && fIsCompositor);
	uint64_t retireDeadline = 0, rescueAt = 0;
	unsigned attempts = 0, outcome = 0;
    WriterPlan indexPlan{};
    WriterStats wr{};
    const bool indexWriters=gWriterIndex==1u && stage && fIsCompositor;
	for (uint32_t waited = 0; waited < GPU_SHOWN_WAIT_MS * 10 || retireDeadline; waited++) {
		/* An unrelated retirement may cause an extra rescan. No surface,
		 * handle lookup result or GPU buffer pointer survives dropping the lock. */
		uint64_t observed = retireLock ? shownObserve(&gShownEvent) : 0;
		uint32_t heldSid = 0, heldMark = 0;
		bool reading = false;

        // Preserve order. A complete first scan and an immutable index from
        // this submission's kernel copy only. Re-look-up every possible writer.
        const uint32_t nrLookups=indexPlan.valid?indexPlan.count:request->nr_bos;
        uint32_t visited=0;
        for (uint32_t rank=0;rank<nrLookups && !reading;++rank) {
            const uint32_t i=indexPlan.valid?indexPlan.index[rank]:rank;
            visited=rank+1u;
			struct gpu_buffer * b = buffer(bos[i].handle);
			uint32_t flags = bos[i].flags;

			reading = b != NULL && b->surface != NULL && __atomic_load_n(&b->surface->shownReading, __ATOMIC_ACQUIRE) != 0 &&
			    ((flags & MSM_SUBMIT_BO_WRITE) != 0 || (flags & (MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE)) == 0);
			if (reading && stage && observed && attempts < 8u) {
				heldSid = b->surface->sid;
				heldMark = __atomic_load_n(&b->surface->drawn, __ATOMIC_ACQUIRE);
			}
		}
        if (indexPlan.valid) {
            ++wr.repeats;
            // The original loop would have stopped at the same held writer.
            const uint32_t baseline=reading ? (uint32_t)indexPlan.index[visited-1u]+1u : request->nr_bos;
            wr.skipped+=baseline-visited;
        }
		if (!reading) {
			break;
		}
		if ((observed || shortRetire) && !retireDeadline) {
			clock_interval_to_deadline(GPU_SHOWN_WAIT_MS, NSEC_PER_MSEC, &retireDeadline);
			if (stage) {
				clock_interval_to_deadline(gHoldDelayUs, NSEC_PER_USEC, &rescueAt);
			}
		}
		if (retireDeadline && mach_absolute_time() >= retireDeadline) {
			/*
			 * Never return kIOReturnBusy (EBUSY) to any Metal submitter at the 30 ms
			 * shownReading safety cap: ArcturusEngine has no EBUSY retry and fails
			 * the MTLCommandBuffer permanently (halting CollectionsPoster / CADisplayLink
			 * render loops). Match Mode 0/1 compatibility pass-through for all clients.
			 */
			if (shortRetire) {
				static uint32_t capPass;
				const uint32_t n = ++capPass;
				if (n <= 4u || (n & (n - 1u)) == 0u) {
					hakios_tl("VENICE-GPU-HOLD: cap_pass=%u outcome=%u\n", n, outcome);
				}
			}
			break;
		}
		if (timedSubmit) {
			++heldPolls;
		}
		if (waited == 1) {
			gGPUStat.shownWaits++;
		}
		IOLockUnlock(gGPULock);
        if (indexWriters && !waited) {
            buildWriterPlan(&indexPlan,bos,request->nr_bos);
            wr.indexed=indexPlan.valid;
            wr.overflow=indexPlan.overflow;
        }
		if (heldSid && heldMark && rescueAt && mach_absolute_time() >= rescueAt) {
			/* After dropping gGPULock, pass only the two numeric lookup guards.
			 * A replacement never grants a write; the next iteration revalidates
			 * all handles and shownReading ownership under gGPULock. */
			++attempts;
			outcome = hakios_mfb_preserve_active(heldSid, heldMark);
			if (outcome == 3u || outcome == 4u || attempts >= 8u) {
				rescueAt = 0;
			} else if (outcome == 0u) {
				clock_interval_to_deadline(250, NSEC_PER_USEC, &rescueAt);
			} else {
				clock_interval_to_deadline(1200, NSEC_PER_USEC, &rescueAt);
			}
		}
		if (observed && (!shortRetire || waited >= 2u || outcome == 3u)) {
			uint64_t step;
			if (shortRetire) {
				clock_interval_to_deadline((outcome == 3u) ? 2000 : 400, NSEC_PER_USEC, &step);
			} else {
				clock_interval_to_deadline(4, NSEC_PER_MSEC, &step);
			}
			shownSleep(&gShownEvent, retireLock, observed, MIN(step, retireDeadline));
		} else {
			if (waited != 0) {
				delay_for_interval(100, NSEC_PER_USEC);
			}
			hakios_display_poll_settle();
		}
		if (boardgpu_should_yield_to_compositor(fIsCompositor,
		    __atomic_load_n(&gGPUCompositorWaiting, __ATOMIC_ACQUIRE))) {
			uint64_t yTicks = 0;
			if (gpuYieldToCompositor(boardgpu_comp_yield_timeout_ms(gGPUFairMs), &yTicks) && gGPUFairMs != 0u) {
				pendingFairWaits++;
				pendingFairWaited += yTicks;
				pendingCompWaits++;
			}
		}
		IOLockLock(gGPULock);
		if (fClosed || fBuffers == NULL) {
			IOLockUnlock(gGPULock);
			ret = kIOReturnNotOpen;
			goto out;
		}
		if (!hakios_gpu_ready() || hakios_gpu_sleeping()) {
			IOLockUnlock(gGPULock);
			ret = kIOReturnNotReady;
			goto out;
		}
	}
	/*
	 * Soft admission priority on rb[3]: ALWAYS release gGPULock before waiting on a fence
	 * or yielding to a compositor, then re-acquire gGPULock and re-validate client state.
	 */
	if (gGPUFairMs != 0 && fYields) {
		uint32_t waitedFence = 0u;
		for (uint32_t pass = 0; pass < BOARDGPU_COMP_YIELD_MAX_RETRIES; pass++) {
			uint32_t selfFence = fLastFence;
			uint64_t compLastNs = __atomic_load_n(&gGPUCompositorLastNs, __ATOMIC_ACQUIRE);
			uint32_t compLastFence = __atomic_load_n(&gGPUCompositorLastFence, __ATOMIC_ACQUIRE);
			uint64_t nowNs = 0;
			absolutetime_to_nanoseconds(mach_absolute_time(), &nowNs);
			bool selfDone = (selfFence == 0u) || hakios_gpu_done(selfFence);
			bool compDone = (compLastFence == 0u) || hakios_gpu_done(compLastFence);
			struct boardgpu_admission adm = boardgpu_admission_decision(
			    fIsCompositor, gGPUFairMs, selfFence, selfDone,
			    compLastFence, compDone, nowNs, compLastNs);
			bool needFenceWait = (adm.wait_compositor || adm.wait_self) &&
			    (adm.target_fence != waitedFence);
			bool compWaiting = boardgpu_should_yield_to_compositor(fIsCompositor,
			    __atomic_load_n(&gGPUCompositorWaiting, __ATOMIC_ACQUIRE));

			if (!needFenceWait && !compWaiting) {
				break;
			}
			IOLockUnlock(gGPULock);
			if (needFenceWait) {
				uint64_t waited = mach_absolute_time();

				(void) gpuWaitUnlocked(adm.target_fence, adm.max_wait_ms, NULL, NULL);
				waitedFence = adm.target_fence;
				pendingFairWaits++;
				pendingFairWaited += mach_absolute_time() - waited;
				if (adm.wait_compositor) {
					pendingCompWaits++;
				}
			}
			if (boardgpu_should_yield_to_compositor(fIsCompositor,
			    __atomic_load_n(&gGPUCompositorWaiting, __ATOMIC_ACQUIRE))) {
				uint64_t yTicks = 0;
				if (gpuYieldToCompositor(boardgpu_comp_yield_timeout_ms(gGPUFairMs), &yTicks)) {
					pendingFairWaits++;
					pendingFairWaited += yTicks;
					pendingCompWaits++;
				}
			}
			IOLockLock(gGPULock);
			if (fClosed || fBuffers == NULL) {
				IOLockUnlock(gGPULock);
				ret = kIOReturnNotOpen;
				goto out;
			}
			if (!hakios_gpu_ready() || hakios_gpu_sleeping()) {
				IOLockUnlock(gGPULock);
				ret = kIOReturnNotReady;
				goto out;
			}
		}
	}
	/*
	 * A soft handoff does not bound outstanding work: a slow client can post
	 * another job every fair_ms. After that handoff, give its own unfinished
	 * fence one bounded drain window. Never sleep with a BO pointer or with
	 * gGPULock held. Compositors retain the original fast lane. A latched
	 * stop prohibits all new ring submissions, including compositor work.
	 */
	IOReturn admissionResult = kIOReturnSuccess;
	unsigned drainPasses = 0;
	if (__atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE)) {
		admissionResult = kIOReturnNotReady;
	} else if (fYields && !fIsCompositor && gGPUFairMs != 0u &&
	    fLastFence != 0u && !hakios_gpu_done(fLastFence)) {
		const uint32_t drainEpoch = hakios_gpu_sleep_epoch();
		const uint64_t start = mach_absolute_time();
		const uint64_t budgetMs = 500;
		/* A concurrent submit may replace the target. Follow it only after
		 * actual completion, within the same budget, at most eight passes. */
		for (;;) {
			const uint32_t target = fLastFence;
			if (target == 0u || hakios_gpu_done(target)) {
				break;
			}
			uint64_t ns = 0;
			const uint64_t before = mach_absolute_time();
			absolutetime_to_nanoseconds(before - start, &ns);
			const uint64_t spentMs = ns / NSEC_PER_MSEC;
			if (spentMs >= budgetMs || drainPasses >= 8u) {
				admissionResult = kIOReturnBusy;
				break;
			}
			drainPasses++;
			IOLockUnlock(gGPULock);
			(void) gpuWaitUnlocked(target, budgetMs - spentMs, NULL, NULL);
			IOLockLock(gGPULock);
			pendingFairWaits++;
			pendingFairWaited += mach_absolute_time() - before;
			if (fClosed || fBuffers == NULL) {
				admissionResult = kIOReturnNotOpen;
				break;
			}
			if (!__atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE) &&
			    hakios_gpu_done(target) && hakios_gpu_ready() &&
			    !hakios_gpu_sleeping() && !hakios_gpu_waking()) {
				if (target == fLastFence) {
					break;
				}
				continue;
			}
			if (__atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE) ||
			    !hakios_gpu_ready() || hakios_gpu_sleeping() || hakios_gpu_waking() ||
			    hakios_gpu_sleep_epoch() != drainEpoch) {
				admissionResult = kIOReturnNotReady;
				break;
			}
			if (!hakios_gpu_done(target)) {
				admissionResult = kIOReturnBusy;
				break;
			}
			if (target == fLastFence) {
				break;
			}
		}
	}
	if (pendingFairWaits != 0u) {
		gGPUFairWaits += pendingFairWaits;
		gGPUFairWaited += pendingFairWaited;
		gGPUCompWaits += pendingCompWaits;
	}
	if (drainPasses || admissionResult != kIOReturnSuccess) {
		static uint32_t drains, rejected;
		const uint32_t n = admissionResult == kIOReturnSuccess ? ++drains : ++rejected;
		if (n <= 4u || (n & (n - 1u)) == 0u) {
			hakios_tl("VENICE-GPU-ADMISSION: drains=%u rejected=%u passes=%u rc=%x\n",
			    drains, rejected, drainPasses, (unsigned)admissionResult);
		}
	}
	if (admissionResult != kIOReturnSuccess) {
		request->fence = 0;
		IOLockUnlock(gGPULock);
		ret = admissionResult;
		goto out;
	}
	/*
	 * The GPU reads memory and writes memory. What this processor's cache holds of an IOSurface
	 * (somebody has written it, or has read it, as the display's driver does, and the GPU is to
	 * draw into it again) goes out of the cache now: when the surface is said to have changed
	 * (its seed: who writes one is to lock it, and so does a program that has had the GPU draw
	 * into one: userland/src/eagl.c), and in any case once in a few milliseconds, which is once
	 * a frame and not once a submission: not everybody who draws into a surface says so (an
	 * application drawing a picture that is on the screen meanwhile). A surface this program
	 * has mapped, every time. The buffers made here need none of that, unless they are
	 * ordinary memory (gpu_cached=1).
	 */
	began = mach_absolute_time();
	nanoseconds_to_absolutetime(GPU_PUSH_AGAIN_MS * NSEC_PER_MSEC, &again);
	if (++fFlushes == 0) {
		fFlushes = 1;
	}
	for (uint32_t i = 0; i < request->nr_bos; i++) {
		struct gpu_buffer * b = buffer(bos[i].handle);

		/*
		 * (a buffer named again in the same submission is not pushed out again: one 256 MB buffer of the program's own named
		 * 8192 times would be 2 TB pushed out of the cache, with the lock every program's GPU work waits for held all along)
		 */
		bool trackOnly = (bos[i].flags & GPU_SUBMIT_BO_TRACK) != 0;
		if (b == NULL || b->flushed == fFlushes) {
			continue;
		}
		if (trackOnly) {
			bool hasSurface = (b->surface != NULL);
			bool isScanout = hasSurface && (b->surface->scanoutPhys != 0);
			uint32_t curSeed = hasSurface ? b->surface->shared()->seed : 0u;
			if (boardgpu_bo_should_skip_track(true, hasSurface, isScanout, b->seeded, curSeed, b->seed)) {
				continue;
			}
		}
		b->flushed = fFlushes;
		if (b->surface != NULL) {
			MiniIOSurface * s = b->surface;
			uint32_t seed = __atomic_load_n(&s->shared()->seed, __ATOMIC_ACQUIRE);
			bool isWcProven = (s->snapshot != NULL && b->memory == s->snapshot) ||
			    (s->client != NULL && b->memory != s->client && !gGPUCached);

			/* a snapshot of its maker's memory (MiniIOSurface.h): taken again only when the maker has written the
			 * surface under a lock since, and then out of the cache; never merely because time has passed, which
			 * would copy whatever the maker has drawn into that memory since */
			if (s->snapshot != NULL && b->memory == s->snapshot) {
				if (!s->refreshSnapshot()) {
					continue;
				}
				b->seed = s->snapshotSeed;
				b->seeded = true;
				b->pushed = began;
			} else if (boardgpu_surface_flush_decision_v12(s->scanoutPhys != 0, isWcProven,
			    b->seeded, seed, b->seed, b->seen) == BOARDGPU_FLUSH_SKIP) {
				/* proven WC or GPU-written scanout64 slot with unchanged seed */
				if (s->scanoutPhys != 0 && hakios_gpu_smmu_wb_mode() == BOARDGPU_SMMU_WB_BO_MODE) {
					didSkipWb = true;
					gGPUWbSkippedBytes += b->flushSize ? b->flushSize : b->size;
				}
				continue;
			} else {
				b->seed = seed;
				b->seeded = true;
				b->pushed = began;
			}
			if (b->coherent) {
				didSkipWb = true;
				gGPUWbSkippedBytes += b->flushSize ? b->flushSize : b->size;
				continue;
			}
		} else if (b->client) {
			if (b->coherent) {
				didSkipWb = true;
				gGPUWbSkippedBytes += b->size;
				continue;
			}
			/* the client's own pages are ordinary memory: out of the cache every time, by their physical addresses */
			for (uint64_t offset = 0; offset < b->size;) {
				IOByteCount length = 0;
				addr64_t phys = b->memory->getPhysicalSegment(offset, &length, kIOMemoryMapperNone);

				if (phys == 0 || length == 0) {
					break;
				}
				length = MIN(length, b->size - offset);
				flush_dcache64(phys, (unsigned) length, TRUE);
				offset += length;
			}
			didFlushNc = true;
			gGPUStat.flushed += b->size;
			continue;
		} else if ((b->flags & GPU_BO_GPU_ONLY) != 0u) {
			if (b->coherent) {
				didSkipWb = true;
				gGPUWbSkippedBytes += b->size;
			}
			continue;
		} else if (!(b->flags & GPU_BUFFER_HOST) && (!b->seen || !gGPUCached)) {
			continue;               /* (a kHakiosHost buffer is the program's cached memory: pushed out every time) */
		} else if (b->coherent) {
			didSkipWb = true;
			gGPUWbSkippedBytes += b->flushSize ? b->flushSize : b->size;
			continue;
		}
		if (b->kernel == NULL) {
			continue;               /* (a buffer of no kernel mapping: write-combined for the program, nothing cached) */
		}
		hakios_gpu_to_memory(b->kernel, b->flushSize ? b->flushSize : b->size);
		didFlushNc = true;
		gGPUStat.flushed += b->flushSize ? b->flushSize : b->size;
	}
	if (didFlushNc) {
		hakios_gpu_to_memory(NULL, 0);          /* (and what was written last is in memory: a barrier) */
	} else if (didSkipWb) {
		__asm__ volatile ("dsb ish" ::: "memory");
	}
	gGPUStat.flushing += mach_absolute_time() - began;
	gGPUStat.buffers += request->nr_bos;
	for (uint32_t i = 0; i < request->nr_cmds; i++) {
		struct gpu_buffer * b = cmds[i].submit_idx < request->nr_bos ? buffer(bos[cmds[i].submit_idx].handle) : NULL;

		if (cmds[i].type != MSM_SUBMIT_CMD_BUF) {
			continue;                               /* the other kinds are for a GPU shared between address spaces */
		}
		/*
		 * (and no more words than an indirect buffer's size field holds, 20 bits: the ring takes the count as it is, and
		 * the GPU would run it modulo 2^20 -- draws dropped, or a packet cut in two and the rest read as commands)
		 */
		if (b == NULL || cmds[i].nr_relocs != 0 || (cmds[i].size & 3) || (cmds[i].submit_offset & 3) ||
		    (uint64_t) cmds[i].submit_offset + cmds[i].size > b->size || cmds[i].size / 4 > GPU_IB_WORDS_MOST) {
			if (gpuRefusalSaid()) {
				IOLog("HakiosGPU: command buffer %u of a submission: buffer %u, offset %u, %u bytes, %u relocations: not taken\n",
				    i, cmds[i].submit_idx, cmds[i].submit_offset, cmds[i].size, cmds[i].nr_relocs);
			}
			IOLockUnlock(gGPULock);
			goto out;
		}
		addresses[count] = b->address + cmds[i].submit_offset;
		words[count++] = cmds[i].size / 4;
	}
	if (count == 0) {
		/* (every one of another kind: nothing for this GPU to run, and nothing to say it ran) */
		if (gpuRefusalSaid()) {
			IOLog("HakiosGPU: a submission of %u command buffers, none of them for this GPU: not taken\n", request->nr_cmds);
		}
		IOLockUnlock(gGPULock);
		goto out;
	}
	/* Re-check after cache flushes / command validation to avoid racing a concurrent gx_sleep. */
	const uint32_t preSleepEpoch = hakios_gpu_sleep_epoch();
	if (!hakios_gpu_ready() || hakios_gpu_sleeping()) {
		IOLockUnlock(gGPULock);
		ret = kIOReturnNotReady;
		goto out;
	}
	if (timedSubmit) {
		ringStart = mach_absolute_time();
	}
	request->fence = hakios_gpu_submit(addresses, words, count);
	/*
	 * The ring is full and the core is not reading it: it has stopped. With gpu_recover=1 it is
	 * reset and given this submission again -- after a reset the ring is empty, so there is
	 * room for it. (A wait of a second or more notices a stopped core first, as a rule; this is
	 * for a program that submits without waiting.) If !hakios_gpu_ready(), hakios_gpu_sleeping(),
	 * or hakios_gpu_sleep_epoch() changed across the submit (e.g., rapid 2->0 sleep abort/wake ABA),
	 * return kIOReturnNotReady without calling gpuStopped() or latching gGPUReported.
	 */
	if (request->fence == 0u) {
		const uint32_t postSleepEpoch = hakios_gpu_sleep_epoch();
		const bool awakeReady = hakios_gpu_ready() && !hakios_gpu_sleeping();
		if (!awakeReady || postSleepEpoch != preSleepEpoch) {
			IOLockUnlock(gGPULock);
			ret = kIOReturnNotReady;
			goto out;
		}
		if (boardgpu_submit_should_report_zero_fence_epoch(request->fence,
		    __atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE), awakeReady,
		    preSleepEpoch, postSleepEpoch)) {
			gpuStopped("the ring is full");
			if (!__atomic_load_n(&gGPUReported, __ATOMIC_ACQUIRE)) {
				const uint32_t retryEpoch = hakios_gpu_sleep_epoch();
				if (!hakios_gpu_ready() || hakios_gpu_sleeping()) {
					IOLockUnlock(gGPULock);
					ret = kIOReturnNotReady;
					goto out;
				}
				request->fence = hakios_gpu_submit(addresses, words, count);
				if (request->fence == 0u &&
				    (!hakios_gpu_ready() || hakios_gpu_sleeping() ||
				     hakios_gpu_sleep_epoch() != retryEpoch)) {
					IOLockUnlock(gGPULock);
					ret = kIOReturnNotReady;
					goto out;
				}
			}
		}
	}
	if (timedSubmit) {
		ringEnd = mach_absolute_time();
	}
	gpuOwnerNote(request->fence, fPid);
	if (fIsCompositor && request->fence != 0) {
		uint64_t nowNs = 0;
		absolutetime_to_nanoseconds(mach_absolute_time(), &nowNs);
		__atomic_store_n(&gGPUCompositorLastFence, request->fence, __ATOMIC_RELEASE);
		__atomic_store_n(&gGPUCompositorLastNs, nowNs, __ATOMIC_RELEASE);
		gGPUCompositorSubmits++;
	}
	/* Decrement gGPUCompositorWaiting right after ring submission and fence publish; wake after unlock. */
	compGuard.decrement();
	/* (after the submission given again, too: clientClose() and gpu_fair_ms wait for this one) */
	fLastFence = request->fence != 0 ? request->fence : fLastFence;
	if (gpu_log && request->fence != 0) {
		/* "tl: Q FENCE at US: N buffers, B of 4 MB or more, W words of commands": what was given (tl: q: what it took) */
		uint32_t big = 0, all_words = 0;
		uint64_t ns;

		for (uint32_t i = 0; i < request->nr_bos; i++) {
			struct gpu_buffer * b = buffer(bos[i].handle);

			big += b != NULL && b->size >= (4u << 20);
		}
		for (uint32_t i = 0; i < count; i++) {
			all_words += words[i];
		}
		absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
		hakios_tl("tl: Q %u at %llu: %u buffers, %u big, %u words\n", request->fence, ns / 1000, request->nr_bos, big, all_words);
	}
	if (request->flags & MSM_SUBMIT_FENCE_FD_OUT) {
		request->fence_fd = -1;
	}
	/*
	 * The surfaces named are being drawn into, or read, until this submission is done: the
	 * display's driver waits for that before it puts one on the panel (MiniIOSurfaceDrawn()).
	 * A surface's "drawn" mark is the last submission that WRITES it, where the client says
	 * which (hakios-metal does: an attachment or a copy's destination is written, a texture read).
	 * Marked by a read too, a surface that a later submission only read looked drawn again when
	 * it was swapped before its own frame's submission had come (show() waits for a newer mark
	 * only when there is none), and the panel showed a picture some frames old: a dismissed alert
	 * back for one frame. freedreno names every buffer for reading and writing alike, and a buffer
	 * with neither flag is taken as written, as before.
	 */
	for (uint32_t i = 0; request->fence != 0 && i < request->nr_bos; i++) {
		struct gpu_buffer * b = buffer(bos[i].handle);
		uint32_t flags = bos[i].flags;

		if (b != NULL) {
			b->fence = request->fence;
			if (b->surface != NULL && ((flags & (MSM_SUBMIT_BO_WRITE | GPU_SUBMIT_BO_TRACK)) != 0 ||
			    (flags & (MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE)) == 0)) {
				if (__atomic_load_n(&b->surface->drawn, __ATOMIC_RELAXED) != request->fence) {
					__atomic_store_n(&b->surface->drawn, request->fence, __ATOMIC_RELEASE);
					HakiosGPUNotifySurfaceWriteSubmitted(b->surface, request->fence);
				}
			}
		}
	}
	reap();
	if (fSubmits++ < 4) {
		/* (addresses and words are only set up to `count`: with no command buffer among the commands, the first would be stack garbage) */
		IOLog("HakiosGPU: submission %u: %u command buffers, the first at %#llx, %u words\n", request->fence, count,
		    count != 0 ? addresses[0] : 0ull, count != 0 ? words[0] : 0u);
	}
	/* every five seconds in which something was submitted: how much, and what it cost here */
	gGPUStat.submissions++;
	gGPUStat.commands += count;
	if (gGPUStat.since == 0) {
		gGPUStat.since = began;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - gGPUStat.since, &nanos);
	if (nanos >= 5 * NSEC_PER_SEC) {
		uint64_t flushing, waiting, taking, worked;
		uint32_t timed, by[7];

		absolutetime_to_nanoseconds(gGPUStat.flushing, &flushing);
		absolutetime_to_nanoseconds(gGPUStat.waiting, &waiting);
		absolutetime_to_nanoseconds(gGPUStat.taking, &taking);
		hakios_gpu_worked(&worked, &timed, by);
		uint64_t making;

		absolutetime_to_nanoseconds(gGPUStat.making, &making);
		IOLog("HakiosGPU: buffers: %u made in %llu us each, %u kept ones given again (%llu MB kept)\n", gGPUStat.made,
		    gGPUStat.made ? making / NSEC_PER_USEC / gGPUStat.made : 0, gGPUStat.given_again, fKeptBytes >> 20);
		char histLine[320];
		(void) boardgpu_format_hist_line_v9(histLine, sizeof(histLine),
		    nanos / NSEC_PER_MSEC, gGPUStat.submissions, timed, worked, by,
		    flushing / NSEC_PER_USEC / gGPUStat.submissions,
		    hakios_gpu_smmu_wb_mode(), hakios_gpu_fence_irq_count(),
		    gGPUFairWaits, gGPUCompositorSubmits, gGPUWbSkippedBytes,
		    gGpuMapBoWbPages, gGpuMapBoNcPages, gGpuMapSpareNcPages, gGpuMapIosurfNcPages);
		hakios_tl("%s", histLine);
		gGPUCompositorSubmits = 0;
		gGPUWbSkippedBytes = 0;
		gGPUCompWaits = 0;
		IOLog("HakiosGPU: %u submissions in %llu ms: %u command buffers and %u buffers named, %llu KB out of the cache "
		    "in %llu us a submission; the GPU worked %llu us on each of %u (%u under 0.1 ms, %u under 0.25, %u under 0.5, "
		    "%u under 1, %u under 2, %u under 4, %u longer; %llu ms in all); %u waits of %llu us, %u over before they "
		    "began; %u IOSurfaces taken as buffers in %llu us each; %u buffers, %llu MB; %u submissions waited for the display's "
		    "copy of a surface they draw into\n",
		    gGPUStat.submissions, nanos / NSEC_PER_MSEC, gGPUStat.commands, gGPUStat.buffers,
		    (gGPUStat.flushed >> 10) / gGPUStat.submissions, flushing / NSEC_PER_USEC / gGPUStat.submissions,
		    timed ? worked / timed : 0, timed, by[0], by[1], by[2], by[3], by[4], by[5], by[6], worked / 1000,
		    gGPUStat.waits, gGPUStat.waits ? waiting / NSEC_PER_USEC / gGPUStat.waits : 0, gGPUStat.over,
		    gGPUStat.surfaces, gGPUStat.surfaces ? taking / NSEC_PER_USEC / gGPUStat.surfaces : 0, fBufferCount,
		    fBufferBytes >> 20, gGPUStat.shownWaits);
		if (gGPUFairMs != 0) {
			uint64_t waited;

			absolutetime_to_nanoseconds(gGPUFairWaited, &waited);
			IOLog("HakiosGPU: %llu submissions waited for their program's last first (gpu_fair_ms=%u), %llu us each\n",
			    gGPUFairWaits, gGPUFairMs, gGPUFairWaits ? waited / 1000 / gGPUFairWaits : 0);
		}
		gGPUFairWaits = gGPUFairWaited = 0;
		if (gpu_va != 0) {
			/*
			 * The address space itself, because nothing else said anything about it: what
			 * argument buffers and heaps are built on is that this allocator holds, and
			 * "lost" and "refused" are the two ways it stops holding (bsd/dev/
			 * board/adreno.c, hakios_gpu_address_free).
			 */
			uint64_t used, largest, lost;
			uint32_t live, refused;
			unsigned holes, most;

			hakios_gpu_space(&used, &live, &largest, &holes, &most, &lost, &refused);
			IOLog("HakiosGPU: addresses: %llu MB in %u buffers, longest run free %llu MB, %u holes "
			    "(%u at most, of 1024), %llu KB lost, %u allocations refused\n", used >> 20, live,
			    largest >> 20, holes, most, lost >> 10, refused);
		}
		bzero(&gGPUStat, sizeof(gGPUStat));
	}
	if (timedSubmit) {
		reportReady = boardgpu_cost_record(&gQueueCost, &report, gQueueCostThreshold,
		    request->fence, heldPolls, entered, lockStart, acquired, began,
		    ringStart, ringEnd, mach_absolute_time());
        if (indexWriters && request->fence) {
            gWriterStats.indexed += wr.indexed;
            gWriterStats.overflow += wr.overflow;
            gWriterStats.repeats += wr.repeats;
            gWriterStats.skipped += wr.skipped;
            if (reportReady) {
                wr=gWriterStats;
                gWriterStats=WriterStats{};
            }
        }
	}
	IOLockUnlock(gGPULock);
	compGuard.wakeIfNeeded();
	ret = request->fence != 0 ? kIOReturnSuccess : kIOReturnTimeout;
	if (stage && outcome == 3u && ret == kIOReturnSuccess) {
		static uint32_t staged;
		const uint32_t n = __atomic_add_fetch(&staged, 1u, __ATOMIC_RELAXED);
		if (n <= 4u || (n & (n - 1u)) == 0u) {
			hakios_tl("VENICE-GPU-HOLD: resumed=%u\n", n);
		}
	}
	if (reportReady) {
        if (indexWriters) {
            hakios_tl("GPU-BOCHECK: n=%u indexed=%llu overflow=%llu repeats=%llu skipped=%llu\n",
                report.count,wr.indexed,wr.overflow,wr.repeats,wr.skipped);
        }
		const uint32_t k = report.slow;
		hakios_tl(BOARDGPU_COST_LINE, report.last, report.count, k, report.held, report.polls,
		    gpuQueueMeanUs(report.setup, k), gpuQueueMeanUs(report.lock, k),
		    gpuQueueMeanUs(report.shown, k), gpuQueueMeanUs(report.prep, k),
		    gpuQueueMeanUs(report.ring, k), gpuQueueMeanUs(report.tail, k));
	}
	}
out:
	if (bos != NULL) {
		IODelete(bos, struct msm_gem_submit_bo, request->nr_bos);
	}
	if (cmds != NULL) {
		IODelete(cmds, struct msm_gem_submit_cmd, request->nr_cmds);
	}
	return ret;
}

/*
 * Pixels of the caller's (32 bits each, blue first) copied to the panel: for a test to show what it has drawn.
 *
 * Only for root (the tests run as root, from launchd's demo job): any other program could paint what it liked over
 * every other's on the panel -- a password prompt, say -- and have the kernel take as much memory as it asked for each
 * time. And no more of the picture is taken in than the panel shows: the rows and columns past its edges, which
 * MiniIOMobileFramebufferShow() would cut off, are not copied in at all.
 */
IOReturn
HakiosGPUUserClient::show(const struct hakios_show * request)
{
	uint32_t panelWidth = 0, panelHeight = 0, columns, rows;
	uint64_t size;
	uint8_t * pixels;
	IOReturn ret = kIOReturnSuccess;

	if (request->width == 0 || request->width > 4096 || request->height == 0 || request->height > 4096 ||
	    request->rowBytes < 4 * request->width) {
		return kIOReturnBadArgument;
	}
	if (clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
		static uint32_t said;

		if (said++ < 4) {
			char name[32] = "?";

			proc_name(proc_selfpid(), name, sizeof(name));
			IOLog("HakiosGPU: %s[%d] asks to put pixels on the panel and is not root: refused\n", name, proc_selfpid());
		}
		return kIOReturnNotPrivileged;
	}
	MiniIOMobileFramebufferPanel(&panelWidth, &panelHeight);
	if (panelWidth == 0 || panelHeight == 0) {
		return kIOReturnSuccess;                /* (no panel to show it on: nothing is shown, as before) */
	}
	columns = MIN(request->width, panelWidth);
	rows = MIN(request->height, panelHeight);
	size = (uint64_t) columns * 4 * rows;           /* (at most the panel's own size) */
	pixels = (uint8_t *) IOMallocData(size);
	if (pixels == NULL) {
		return kIOReturnNoMemory;
	}
	if (request->rowBytes == 4 * columns) {
		/* (rows that follow each other without a gap: all of them at once) */
		if (copyin((user_addr_t) request->pixels, pixels, size) != 0) {
			ret = kIOReturnVMError;
		}
	} else {
		for (uint32_t y = 0; y < rows && ret == kIOReturnSuccess; y++) {
			if (copyin((user_addr_t) (request->pixels + (uint64_t) y * request->rowBytes), pixels + (size_t) y * columns * 4,
			    (size_t) columns * 4) != 0) {
				ret = kIOReturnVMError;
			}
		}
	}
	if (ret == kIOReturnSuccess) {
		MiniIOMobileFramebufferShow(pixels, columns, rows, columns * 4);
	}
	IOFreeData(pixels, size);
	return ret;
}

IOReturn
HakiosGPUUserClient::clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory)
{
	struct gpu_buffer * b;
	IOReturn ret = kIOReturnBadArgument;

	IOLockLock(gGPULock);
	b = fClosed ? NULL : buffer(type);
	if (b != NULL) {
		if (!boardgpu_bo_allow_cpu_map(b->flags)) {
			ret = kIOReturnUnsupported;
		} else {
			b->memory->retain();
			b->seen = true;
			*memory = b->memory;
			*options = 0;
			ret = kIOReturnSuccess;
		}
	}
	IOLockUnlock(gGPULock);
	return ret;
}

struct boardgpu_syncobj *
HakiosGPUUserClient::syncobjLookupLocked(uint32_t handle)
{
	if (handle == 0u || handle > BOARDGPU_SYNCOBJ_HANDLES) {
		return NULL;
	}
	return fSyncobjs[handle - 1u];
}

uint32_t
HakiosGPUUserClient::syncobjInstallLocked(struct boardgpu_syncobj * obj)
{
	for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_HANDLES; i++) {
		if (fSyncobjs[i] == NULL) {
			fSyncobjs[i] = obj;
			return i + 1u;
		}
	}
	return 0u;
}

void
HakiosGPUUserClient::syncobjCleanupAll(void)
{
	if (gSyncobjLock == NULL) {
		return;
	}
	IOLockLock(gSyncobjLock);
	for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_HANDLES; i++) {
		if (fSyncobjs[i] != NULL) {
			struct boardgpu_syncobj * obj = fSyncobjs[i];
			fSyncobjs[i] = NULL;
			syncobjReleaseLocked(obj);
		}
	}
	syncobjWakeLocked();
	IOLockUnlock(gSyncobjLock);
}

IOReturn
HakiosGPUUserClient::syncobjCreate(struct hakios_syncobj_create * req)
{
	if (gSyncobjLock == NULL) {
		return kIOReturnNotReady;
	}
	IOLockLock(gSyncobjLock);
	if (fClosed) {
		IOLockUnlock(gSyncobjLock);
		return kIOReturnNotOpen;
	}
	struct boardgpu_syncobj * obj = syncobjAllocLocked(req->flags);
	if (obj == NULL) {
		IOLockUnlock(gSyncobjLock);
		return kIOReturnNoMemory;
	}
	uint32_t handle = syncobjInstallLocked(obj);
	if (handle == 0u) {
		syncobjReleaseLocked(obj);
		IOLockUnlock(gSyncobjLock);
		return kIOReturnNoSpace;
	}
	req->handle = handle;
	IOLockUnlock(gSyncobjLock);
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::syncobjDestroy(const struct hakios_syncobj_destroy * req)
{
	if (gSyncobjLock == NULL) {
		return kIOReturnNotReady;
	}
	IOLockLock(gSyncobjLock);
	struct boardgpu_syncobj * obj = syncobjLookupLocked(req->handle);
	if (obj == NULL) {
		IOLockUnlock(gSyncobjLock);
		return kIOReturnBadArgument;
	}
	fSyncobjs[req->handle - 1u] = NULL;
	syncobjReleaseLocked(obj);
	syncobjWakeLocked();
	IOLockUnlock(gSyncobjLock);
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::syncobjResetOrSignal(const struct hakios_syncobj_array * req, bool doSignal)
{
	uint32_t handles[BOARDGPU_SYNCOBJ_WAIT_MAX];
	if (gSyncobjLock == NULL) {
		return kIOReturnNotReady;
	}
	if (req->count_handles == 0u || req->count_handles > BOARDGPU_SYNCOBJ_WAIT_MAX || req->handles == 0ULL) {
		return kIOReturnBadArgument;
	}
	if (copyin((user_addr_t) req->handles, handles, req->count_handles * sizeof(uint32_t)) != 0) {
		return kIOReturnVMError;
	}
	IOLockLock(gSyncobjLock);
	for (uint32_t i = 0u; i < req->count_handles; i++) {
		if (syncobjLookupLocked(handles[i]) == NULL) {
			IOLockUnlock(gSyncobjLock);
			return kIOReturnNotFound;
		}
	}
	for (uint32_t i = 0u; i < req->count_handles; i++) {
		struct boardgpu_syncobj * obj = syncobjLookupLocked(handles[i]);
		if (doSignal) {
			(void) boardgpu_syncobj_timeline_signal(obj, 0ULL);
		} else {
			boardgpu_syncobj_reset(obj);
		}
	}
	syncobjWakeLocked();
	IOLockUnlock(gSyncobjLock);
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::syncobjTimelineSignal(const struct hakios_syncobj_timeline_array * req)
{
	uint32_t handles[BOARDGPU_SYNCOBJ_WAIT_MAX];
	uint64_t points[BOARDGPU_SYNCOBJ_WAIT_MAX];
	if (gSyncobjLock == NULL) {
		return kIOReturnNotReady;
	}
	if (req->count_handles == 0u || req->count_handles > BOARDGPU_SYNCOBJ_WAIT_MAX ||
	    req->handles == 0ULL || req->points == 0ULL) {
		return kIOReturnBadArgument;
	}
	if (copyin((user_addr_t) req->handles, handles, req->count_handles * sizeof(uint32_t)) != 0 ||
	    copyin((user_addr_t) req->points, points, req->count_handles * sizeof(uint64_t)) != 0) {
		return kIOReturnVMError;
	}
	IOLockLock(gSyncobjLock);
	/* Validate handles and monotonicity before mutating any entry. */
	for (uint32_t i = 0u; i < req->count_handles; i++) {
		struct boardgpu_syncobj * obj = syncobjLookupLocked(handles[i]);
		if (obj == NULL) {
			IOLockUnlock(gSyncobjLock);
			return kIOReturnNotFound;
		}
		if (points[i] != 0ULL && points[i] < obj->signaled_point) {
			IOLockUnlock(gSyncobjLock);
			return kIOReturnBadArgument;
		}
	}
	IOReturn ret = kIOReturnSuccess;
	for (uint32_t i = 0u; i < req->count_handles; i++) {
		struct boardgpu_syncobj * obj = syncobjLookupLocked(handles[i]);
		int rc = boardgpu_syncobj_timeline_signal(obj, points[i]);
		if (rc != BOARDGPU_SYNCOBJ_OK) {
			ret = syncobjErrToIOReturn(rc);
			break;
		}
	}
	syncobjWakeLocked();
	IOLockUnlock(gSyncobjLock);
	return ret;
}

IOReturn
HakiosGPUUserClient::syncobjQuery(const struct hakios_syncobj_timeline_array * req)
{
	uint32_t handles[BOARDGPU_SYNCOBJ_WAIT_MAX];
	uint64_t points[BOARDGPU_SYNCOBJ_WAIT_MAX];
	if (gSyncobjLock == NULL) {
		return kIOReturnNotReady;
	}
	if (req->count_handles == 0u || req->count_handles > BOARDGPU_SYNCOBJ_WAIT_MAX ||
	    req->handles == 0ULL || req->points == 0ULL) {
		return kIOReturnBadArgument;
	}
	if (copyin((user_addr_t) req->handles, handles, req->count_handles * sizeof(uint32_t)) != 0) {
		return kIOReturnVMError;
	}
	IOLockLock(gSyncobjLock);
	for (uint32_t i = 0u; i < req->count_handles; i++) {
		struct boardgpu_syncobj * obj = syncobjLookupLocked(handles[i]);
		if (obj == NULL) {
			IOLockUnlock(gSyncobjLock);
			return kIOReturnNotFound;
		}
		points[i] = boardgpu_syncobj_query(obj, req->flags, syncobjFenceDone, NULL);
	}
	IOLockUnlock(gSyncobjLock);
	if (copyout(points, (user_addr_t) req->points, req->count_handles * sizeof(uint64_t)) != 0) {
		return kIOReturnVMError;
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::syncobjTransfer(const struct hakios_syncobj_transfer * req)
{
	if (gSyncobjLock == NULL) {
		return kIOReturnNotReady;
	}
	IOLockLock(gSyncobjLock);
	struct boardgpu_syncobj * src = syncobjLookupLocked(req->src_handle);
	struct boardgpu_syncobj * dst = syncobjLookupLocked(req->dst_handle);
	if (src == NULL || dst == NULL) {
		IOLockUnlock(gSyncobjLock);
		return kIOReturnNotFound;
	}
	int rc = boardgpu_syncobj_transfer(src, req->src_point, dst, req->dst_point, syncobjFenceDone, NULL);
	if (rc == BOARDGPU_SYNCOBJ_OK) {
		syncobjWakeLocked();
	}
	IOLockUnlock(gSyncobjLock);
	return syncobjErrToIOReturn(rc);
}

IOReturn
HakiosGPUUserClient::syncobjWaitCommon(uint64_t handlesAddr, uint64_t pointsAddr, int64_t timeoutNsec,
    uint32_t count, uint32_t flags, uint32_t * outFirstSignaled)
{
	uint32_t handles[BOARDGPU_SYNCOBJ_WAIT_MAX];
	uint64_t points[BOARDGPU_SYNCOBJ_WAIT_MAX];
	struct boardgpu_syncobj * objs[BOARDGPU_SYNCOBJ_WAIT_MAX];

	if (gSyncobjLock == NULL) {
		return kIOReturnNotReady;
	}
	if (count == 0u || count > BOARDGPU_SYNCOBJ_WAIT_MAX || handlesAddr == 0ULL) {
		return kIOReturnBadArgument;
	}
	if (copyin((user_addr_t) handlesAddr, handles, count * sizeof(uint32_t)) != 0) {
		return kIOReturnVMError;
	}
	if (pointsAddr != 0ULL) {
		if (copyin((user_addr_t) pointsAddr, points, count * sizeof(uint64_t)) != 0) {
			return kIOReturnVMError;
		}
	} else {
		bzero(points, count * sizeof(uint64_t));
	}

	IOLockLock(gSyncobjLock);
	for (uint32_t i = 0u; i < count; i++) {
		objs[i] = syncobjLookupLocked(handles[i]);
		if (objs[i] == NULL) {
			for (uint32_t j = 0u; j < i; j++) {
				syncobjReleaseLocked(objs[j]);
			}
			IOLockUnlock(gSyncobjLock);
			return kIOReturnNotFound;
		}
		syncobjRetainLocked(objs[i]);
	}

	IOReturn ret = kIOReturnTimeout;
	uint32_t first = 0u;
	for (;;) {
		uint64_t seenSeq = __atomic_load_n(&gSyncobjSeq, __ATOMIC_ACQUIRE);
		if (fClosed) {
			ret = kIOReturnNotOpen;
			break;
		}
		int rc = boardgpu_syncobj_eval_wait(objs, points, count, flags, syncobjFenceDone, NULL, &first);
		if (rc == BOARDGPU_SYNCOBJ_WAIT_DONE) {
			*outFirstSignaled = first;
			ret = kIOReturnSuccess;
			break;
		}
		if (rc == BOARDGPU_SYNCOBJ_ENOENT) {
			ret = kIOReturnNotFound;
			break;
		}
		if (rc != BOARDGPU_SYNCOBJ_WAIT_MORE) {
			ret = kIOReturnBadArgument;
			break;
		}
		if (timeoutNsec <= 0) {
			ret = kIOReturnTimeout;
			break;
		}
		uint64_t nowNs = syncobjNowNs();
		if ((uint64_t) timeoutNsec <= nowNs) {
			ret = kIOReturnTimeout;
			break;
		}
		/* Re-check seq before sleeping so concurrent signal/IRQ cannot be lost. */
		if (__atomic_load_n(&gSyncobjSeq, __ATOMIC_ACQUIRE) != seenSeq) {
			continue;
		}
		uint64_t remNs = (uint64_t) timeoutNsec - nowNs;
		bool anyPending = false;
		for (uint32_t i = 0u; i < count && !anyPending; i++) {
			anyPending = boardgpu_syncobj_has_pending(objs[i]);
		}
		uint64_t maxStepNs = anyPending ? ((uint64_t) BOARDGPU_FENCE_WAKE_US * NSEC_PER_USEC) : (50ULL * NSEC_PER_MSEC);
		if (remNs > maxStepNs) {
			remNs = maxStepNs;
		}
		uint64_t deadline = 0ULL;
		clock_interval_to_deadline((uint32_t) ((remNs + NSEC_PER_USEC - 1ULL) / NSEC_PER_USEC), NSEC_PER_USEC, &deadline);
		if (gGPUFastWait != 0u) {
			boardgpu_wait_register(&gSyncobjWaiters);
			(void) assert_wait_deadline((event_t) &gSyncobjWake, THREAD_UNINT, deadline);
			if (!boardgpu_wait_seq_unchanged(&gSyncobjSeq, seenSeq)) {
				clear_wait(current_thread(), THREAD_AWAKENED);
				boardgpu_wait_unregister(&gSyncobjWaiters);
				continue;
			}
			IOLockUnlock(gSyncobjLock);
			(void) thread_block(THREAD_CONTINUE_NULL);
			boardgpu_wait_unregister(&gSyncobjWaiters);
			IOLockLock(gSyncobjLock);
		} else {
			(void) assert_wait_deadline((event_t) &gSyncobjWake, THREAD_UNINT, deadline);
			if (__atomic_load_n(&gSyncobjSeq, __ATOMIC_ACQUIRE) != seenSeq) {
				clear_wait(current_thread(), THREAD_AWAKENED);
				continue;
			}
			IOLockUnlock(gSyncobjLock);
			(void) thread_block(THREAD_CONTINUE_NULL);
			IOLockLock(gSyncobjLock);
		}
	}

	for (uint32_t i = 0u; i < count; i++) {
		syncobjReleaseLocked(objs[i]);
	}
	IOLockUnlock(gSyncobjLock);
	return ret;
}

IOReturn
HakiosGPUUserClient::syncobjExportPort(struct hakios_syncobj_port * req)
{
	if (gSyncobjLock == NULL || fTask == NULL) {
		return kIOReturnNotReady;
	}
	IOLockLock(gSyncobjLock);
	if (fClosed) {
		IOLockUnlock(gSyncobjLock);
		return kIOReturnNotOpen;
	}
	struct boardgpu_syncobj * obj = syncobjLookupLocked(req->handle);
	if (obj == NULL) {
		IOLockUnlock(gSyncobjLock);
		return kIOReturnNotFound;
	}
	HakiosSyncobjPortObject * token = HakiosSyncobjPortObject::withSyncobjLocked(obj);
	uint64_t eventId = obj->event_id;
	IOLockUnlock(gSyncobjLock);
	if (token == NULL) {
		return kIOReturnNoMemory;
	}
	mach_port_name_t portName = 0u;
	IOReturn ret = IOUserClient::copyPortNameForObjectInTask(fTask, token, &portName);
	token->release();
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	req->port_name = (uint32_t) portName;
	req->event_id = eventId;
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::syncobjImportPort(struct hakios_syncobj_port * req)
{
	if (gSyncobjLock == NULL || fTask == NULL) {
		return kIOReturnNotReady;
	}
	if (req->port_name == 0u) {
		return kIOReturnBadArgument;
	}
	OSObject * raw = NULL;
	IOReturn ret = IOUserClient::copyObjectForPortNameInTask(fTask, (mach_port_name_t) req->port_name, &raw);
	if (ret != kIOReturnSuccess || raw == NULL) {
		return ret != kIOReturnSuccess ? ret : kIOReturnNotFound;
	}
	HakiosSyncobjPortObject * token = OSDynamicCast(HakiosSyncobjPortObject, raw);
	if (token == NULL || token->fSyncobj == NULL) {
		raw->release();
		return kIOReturnBadArgument;
	}
	IOLockLock(gSyncobjLock);
	if (fClosed) {
		IOLockUnlock(gSyncobjLock);
		raw->release();
		return kIOReturnNotOpen;
	}
	if (req->event_id != 0ULL && token->fSyncobj->event_id != req->event_id) {
		IOLockUnlock(gSyncobjLock);
		raw->release();
		return kIOReturnBadArgument;
	}
	uint32_t handle = syncobjInstallLocked(token->fSyncobj);
	if (handle == 0u) {
		IOLockUnlock(gSyncobjLock);
		raw->release();
		return kIOReturnNoSpace;
	}
	syncobjRetainLocked(token->fSyncobj);
	req->handle = handle;
	req->event_id = token->fSyncobj->event_id;
	IOLockUnlock(gSyncobjLock);
	raw->release();
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	union {
		struct msm_param param;
		struct msm_gem_new gemNew;
		struct msm_gem_info gemInfo;
		struct msm_gem_cpu_prep cpuPrep;
		struct msm_gem_submit submit;
		struct msm_wait_fence waitFence;
		struct msm_gem_madvise madvise;
		struct msm_submitqueue queue;
		struct msm_submitqueue_query query;
		struct drm_gem_close close;
		struct hakios_surface surface;
		struct hakios_host host;
		struct hakios_user_memory user;
		struct hakios_show show;
		struct hakios_worked worked;
		struct hakios_boot_progress progress;
		struct hakios_syncobj_create syncCreate;
		struct hakios_syncobj_destroy syncDestroy;
		struct hakios_syncobj_handle syncHandle;
		struct hakios_syncobj_array syncArray;
		struct hakios_syncobj_timeline_array syncTlArray;
		struct hakios_syncobj_timeline_wait syncTlWait;
		struct {
			uint64_t handles;
			int64_t  timeout_nsec;
			uint32_t count_handles;
			uint32_t flags;
			uint32_t first_signaled;
			uint32_t pad;
		} syncBinWait;
		struct hakios_syncobj_transfer syncTransfer;
		struct hakios_syncobj_port syncPort;
	} r;
	size_t size = args->structureInputSize;
	struct gpu_buffer * b;
	IOReturn ret = kIOReturnSuccess;
	uint64_t zero = 0, patience, waitBegan;

	if (args->structureInput == NULL || size > sizeof(r) || fBuffers == NULL) {
		return kIOReturnBadArgument;
	}
	if (fClosed) {
		/* (its buffers were all given back. Read without the lock, this is only the quick answer: a call that passed it as
		 * the client closed is refused under the lock, where a buffer would go into the table: newBuffer, gemNew) */
		return kIOReturnNotOpen;
	}
	if (!hakios_gpu_ready() && selector != kHakiosShow) {
		return kIOReturnNotReady;                       /* given back: the run is ending */
	}
	bzero(&r, sizeof(r));
	memcpy(&r, args->structureInput, size);

	switch (selector) {
	case kMsmGetParam:
		ret = hakios_gpu_parameter(r.param.param, &r.param.value) ? kIOReturnSuccess : kIOReturnBadArgument;
		break;
	case kMsmSetParam:                              /* the program's name, for Linux's lists of who uses the GPU */
	case kMsmGemCpuFini:
	case kMsmSubmitQueueClose:
		break;
	case kMsmGemNew:
		ret = gemNew(&r.gemNew);
		break;
	case kMsmGemInfo:
		ret = gemInfo(&r.gemInfo);
		break;
	case kMsmGemCpuPrep:                            /* is the GPU done with a buffer: with every submission that named it */
		/*
		 * (with all the GPU had been given, before: anybody's -- a widget's wait for its own buffer waited for the wallpaper's
		 * 40-55 ms frames too. A surface's last submission may be another program's: the later of the two.)
		 */
		waitBegan = mach_absolute_time();
		IOLockLock(gGPULock);
		patience = (r.cpuPrep.op & MSM_PREP_NOSYNC) ? 0 : millisecondsUntil(&r.cpuPrep.timeout);
		{
			struct gpu_buffer * b = buffer(r.cpuPrep.handle);
			uint32_t fence = b != NULL ? b->fence : hakios_gpu_last();
			uint32_t surfDrawn = (b != NULL && b->surface != NULL)
			    ? __atomic_load_n(&b->surface->drawn, __ATOMIC_ACQUIRE) : 0u;
			bool done;

			if (surfDrawn != 0u && (int32_t)(surfDrawn - fence) > 0) {
				fence = surfDrawn;
			}
			done = gpuWait(fence, patience);
			if (!done) {
				ret = kIOReturnBusy;
				if (patience == 0 && !(r.cpuPrep.op & MSM_PREP_NOSYNC)) {
					waitOver(&r.cpuPrep.timeout, fence);
				}
			} else if (b != NULL && b->surface != NULL) {
				bool isWcProven = (b->surface->snapshot != NULL && b->memory == b->surface->snapshot) ||
				    (b->surface->client != NULL && b->memory != b->surface->client && !gGPUCached);
				if (b->kernel != NULL && boardgpu_surface_needs_post_gpu_invalidate(
				    true, b->surface->client != NULL, b->surface->clientReadOnly,
				    isWcProven, b->coherent, surfDrawn, done)) {
					hakios_gpu_to_memory(b->kernel, b->flushSize ? b->flushSize : b->size);
					hakios_gpu_to_memory(NULL, 0);
				}
			}
		}
		IOLockUnlock(gGPULock);
		slowWait("cpu-prep", waitBegan);
		break;
	case kMsmGemSubmit:
		ret = submit(&r.submit);
		break;
	case kMsmWaitFence:
		waitBegan = mach_absolute_time();
		IOLockLock(gGPULock);
		/* a fence that was never issued is never done: refuse it, so that waiting for it cannot make gpuWait() declare the GPU dead for every client */
		if ((int32_t)(r.waitFence.fence - hakios_gpu_last()) > 0) {
			IOLockUnlock(gGPULock);
			ret = kIOReturnBadArgument;
			break;
		}
		patience = millisecondsUntil(&r.waitFence.timeout);
		if (!gpuWait(r.waitFence.fence, patience)) {
			ret = kIOReturnTimeout;
			if (patience == 0) {
				waitOver(&r.waitFence.timeout, r.waitFence.fence);
			}
		}
		IOLockUnlock(gGPULock);
		slowWait("fence", waitBegan);
		break;
	case kMsmGemMadvise:
		r.madvise.retained = 1;
		break;
	case kMsmSubmitQueueNew:
		r.queue.id = ++fNextQueue;
		break;
	case kMsmSubmitQueueQuery:                      /* how often the GPU has faulted on this client's commands */
		if (r.query.data != 0 && r.query.len >= sizeof(zero)) {
			copyout(&zero, (user_addr_t) r.query.data, sizeof(zero));
		}
		break;
	case kDrmGemClose:
		IOLockLock(gGPULock);
		b = buffer(r.close.handle);
		if (b == NULL) {
			ret = kIOReturnBadArgument;
		} else {
			freeBuffer(b);
			reap();
		}
		IOLockUnlock(gGPULock);
		break;
	case kHakiosGPUWorked:
		/*
		 * Under gGPULock because hakios_gpu_worked() calls gpu_times(), which reads the
		 * scratch page and advances the same counters the submit path advances -- and
		 * submit() holds this lock while it does exactly that. The output goes back
		 * through the common copy at the end of this method, so a caller that passes a
		 * struct of this size in gets it filled on the way out; one that passes fewer
		 * bytes gets as many as it asked for, and the rest of the numbers are lost with
		 * the reset, which is the one way to misuse this request.
		 */
		IOLockLock(gGPULock);
		hakios_gpu_worked(&r.worked.microseconds, &r.worked.submissions, r.worked.by);
		IOLockUnlock(gGPULock);
		break;
	case kHakiosSurface: {
		static uint32_t said;
		uint32_t asked = r.surface.handle;

		ret = surfaceBuffer(&r.surface);
		/* (the first few, and every refusal of the first forty: which surfaces a program could not have) */
		if (said < 40 && (ret != kIOReturnSuccess || said < 12)) {
			said++;
			IOLog("HakiosGPU: surface %u%s for pid %d: %#x (%ux%u '%c%c%c%c', %u a row, offset %u, %llu bytes)\n",
			    r.surface.surface, asked == kHakiosDescribe ? " described" : "", proc_selfpid(), ret, r.surface.width,
			    r.surface.height, (char) (r.surface.pixelFormat >> 24), (char) (r.surface.pixelFormat >> 16),
			    (char) (r.surface.pixelFormat >> 8), (char) r.surface.pixelFormat, r.surface.rowBytes,
			    r.surface.offset, r.surface.size);
		}
		break;
	}
	case kHakiosShow:
		ret = show(&r.show);
		break;
	case kHakiosBootProgress:
		hakios_boot_progress(r.progress.done, r.progress.expected);
		break;
	case kHakiosHost:
		ret = hostBuffer(&r.host);
		break;
	case kHakiosUserMemory:
		ret = userBuffer(&r.user);
		break;
	case kDrmSyncobjCreate:
		ret = syncobjCreate(&r.syncCreate);
		break;
	case kDrmSyncobjDestroy:
		ret = syncobjDestroy(&r.syncDestroy);
		break;
	case kDrmSyncobjHandleToFd:
	case kDrmSyncobjFdToHandle:
	case kDrmSyncobjEventfd:
		ret = kIOReturnUnsupported;
		break;
	case kDrmSyncobjWait:
		if (size < sizeof(r.syncBinWait)) {
			ret = kIOReturnBadArgument;
		} else if (size >= sizeof(r.syncTlWait)) {
			ret = syncobjWaitCommon(r.syncTlWait.handles, 0ULL, r.syncTlWait.timeout_nsec,
			    r.syncTlWait.count_handles, r.syncTlWait.flags, &r.syncTlWait.first_signaled);
		} else {
			ret = syncobjWaitCommon(r.syncBinWait.handles, 0ULL, r.syncBinWait.timeout_nsec,
			    r.syncBinWait.count_handles, r.syncBinWait.flags, &r.syncBinWait.first_signaled);
		}
		break;
	case kDrmSyncobjReset:
		ret = syncobjResetOrSignal(&r.syncArray, false);
		break;
	case kDrmSyncobjSignal:
		ret = syncobjResetOrSignal(&r.syncArray, true);
		break;
	case kDrmSyncobjTimelineWait:
		ret = syncobjWaitCommon(r.syncTlWait.handles, r.syncTlWait.points, r.syncTlWait.timeout_nsec,
		    r.syncTlWait.count_handles, r.syncTlWait.flags, &r.syncTlWait.first_signaled);
		break;
	case kDrmSyncobjQuery:
		ret = syncobjQuery(&r.syncTlArray);
		break;
	case kDrmSyncobjTransfer:
		ret = syncobjTransfer(&r.syncTransfer);
		break;
	case kDrmSyncobjTimelineSignal:
		ret = syncobjTimelineSignal(&r.syncTlArray);
		break;
	case kHakiosSyncobjExportPort:
		ret = syncobjExportPort(&r.syncPort);
		break;
	case kHakiosSyncobjImportPort:
		ret = syncobjImportPort(&r.syncPort);
		break;
	default:
		if (gpuRefusalSaid()) {
			IOLog("HakiosGPU: request %#x (%zu bytes) is not known here\n", selector, size);
		}
		ret = kIOReturnUnsupported;
		break;
	}
	if (ret == kIOReturnSuccess && args->structureOutput != NULL) {
		if (args->structureOutputSize > size) {
			args->structureOutputSize = (uint32_t) size;
		}
		memcpy(args->structureOutput, &r, args->structureOutputSize);
	}
	return ret;
}
