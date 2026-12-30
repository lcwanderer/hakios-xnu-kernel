/* SPDX-License-Identifier: APSL-2.0 */
/*
 * /dev/hakios-audio: the sound that Darwin plays (see sys/board/audio.h).
 *
 * What is written goes two ways:
 *
 *   to a sink   a driver that plays it: the virtio sound device under QEMU
 *               (board/virtio_sound.c). On the phone there is none yet (board/speaker.c
 *               is where it begins).
 *
 *   into a recording, with boot-arg rec_sound=N: the first N seconds of sound are also kept
 *               in one piece of memory that is left in place when the kernel returns to the
 *               loader, which hands it to the host ("bench sound"; under QEMU, the monitor's
 *               pmemsave), where tools/sound.py makes a WAV file of it. Only what is played
 *               takes room, the silence in between does not: every write is stored with the
 *               time it was made.
 *
 *                 struct rec_header, then per write: struct rec_block, frames * 4 bytes
 *
 *               With rec_sound_fed=1 as well, the recording has instead what the speakers' guard
 *               let through (board/guard.c, on the phone): what reaches the amplifiers. With
 *               rec_sound_mic=1, what the main microphone hears (board/mic.c, mic=3), in both
 *               channels; not with rec_sound_fed=1 too, which then has the recording (two streams
 *               in one file would be neither).
 *
 * When the writer has stopped, a line in the log says how long it wrote, at what rate, how much
 * of it was not silence and how loud: the only way to "hear" a machine one cannot listen to.
 * (The audio server writes for as long as its device runs, a second or two beyond the sound.)
 *
 * /dev/hakios-out: files for the bench, in the same slot, with boot-arg out_mb=N and no rec_sound. A run's
 * program writes into N MB of one piece (init/to_bench.c packs a directory so) and the loader hands what was
 * written to the host as it hands a recording of the sound ("bench out"): the shader stages the window
 * server compiled, off a phone with no network, for the next image.
 *
 *                 "RWOUT001", the bytes written after it
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/queue.h>
#include <sys/sysctl.h>
#include <sys/board/audio.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>  /* xnu-12377: the KMA flags and kmem_alloc moved to the internal header */
#ifndef HAKIOS_AUDIO_HOST_TEST
#include <mach/vm_inherit.h>
#include <mach/vm_prot.h>
#include <mach/vm_statistics.h>
#include <vm/vm_map_internal.h>
#include <vm/vm_map_xnu.h>
#endif

#include "kernel.h"
#include "hakios_audio_ring.h"
#include "hakios_audio_backend_ops.h"
#include "hakios_audio_bt_ops.h"
#include "hakios_pm_ops.h"

/* Weak fallback so audio.o links standalone against baselines without power_sleep_v5. */
__attribute__((weak)) int
hakios_pm_register_audio_ops(const struct hakios_pm_audio_ops *ops __unused)
{
	return HAKIOS_PM_ERR_ENODEV;
}

void hakios_pm_notify_audio_activity(void);

__attribute__((weak)) void
hakios_pm_notify_audio_activity(void)
{
}

#define CHUNK_FRAMES    1024            /* what one pass of write() moves */
#define QUIET_MS        500             /* no write for this long: the writer has stopped */
#define SILENCE         8               /* samples no larger than this are silence */
#define REC_MAX_SECONDS 1200            /* 220 MB */

struct rec_header {
	char     magic[8];              /* "RWSND001" */
	uint32_t rate, channels;        /* HAKIOS_AUDIO_RATE, HAKIOS_AUDIO_CHANNELS; the samples are 16-bit */
	uint32_t blocks;
	uint32_t reserved;
};
struct rec_block {
	uint64_t nanoseconds;           /* when it was written, since the kernel started */
	uint32_t frames;
	uint32_t reserved;
};

/* { physical address, bytes, kernel address } of the recording, for the loader: osfmk/arm64/loader_return.c */
extern uint64_t loader_sound[3];
extern void loader_log_line(const char *line);

static void audio_tell(const char *format, ...) __printflike(1, 2);

static void
audio_tell(const char *format, ...)
{
	char line[256];
	va_list ap;

	va_start(ap, format);
	int n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n >= (int)sizeof(line)) {
		line[sizeof(line) - 2] = '\n';
		line[sizeof(line) - 1] = '\0';
	}
	printf("%s", line);
	loader_log_line(line);
}

static LCK_GRP_DECLARE(audio_lck_grp, "hakios-audio");
static LCK_MTX_DECLARE(audio_lock, &audio_lck_grp);
static lck_mtx_t audio_log_lock; /* initialized in hakios_audio_init() to keep __init_entry_set delta=0 */
static lck_mtx_t pm_ops_lock;    /* initialized in hakios_audio_init() */
static lck_mtx_t bt_ops_lock;    /* initialized in hakios_audio_init() */
static lck_mtx_t route_lock;     /* initialized in hakios_audio_init() */
static struct hakios_audio_backend_ops g_audio_backend_ops;
static uint32_t g_audio_backend_registered;
static struct hakios_audio_bt_ops g_bt_ops;
static uint32_t g_bt_ops_registered;
static int g_bt_route_opt_in;    /* boot-arg audio_bt_route=1 (default 0) */
static uint32_t g_pm_coord_reg_attempted;
static uint32_t g_pm_coord_registered;
static int g_pm_in_standby;
static int g_sys_pm_standby;     /* 1 iff system-wide PM sleep requested via hakios_audio_pm_enter_standby() */
static int g_bt_local_standby;   /* 1 iff local CS35L43 was placed in standby for active BT route */
static int g_pm_active_snap;
static int g_tx_active;          /* atomic TX capture activity hint */
static int g_bt_stream_active;   /* atomic BT A2DP STREAMING / HFP SCO CONNECTED hint */
static uint32_t g_audio_route;          /* HAKIOS_AUDIO_ROUTE_* (0..3) */
static uint32_t g_audio_fallback_route; /* SPEAKER (0) or EARPIECE (1) */
static uint32_t g_route_epoch;          /* monotonic route transition counter */
static uint32_t g_route_flags;          /* HAKIOS_AUDIO_ROUTE_FLAG_* */
static uint32_t g_route_last_err;       /* 0 or positive errno */
static uint64_t g_route_transition_gen; /* protected briefly by route_lock only */
static uint64_t g_last_audio_activity_ns;
static uint32_t g_ring_consumer_busy; /* atomic SPSC guard across pull/drain */
static int g_ring_owner_pid;     /* 0 = unowned; protected by audio_lock */

static hakios_audio_sink_t audio_sink;
static int audio_sink_ready;
static char audio_sink_name[32] = "nothing";
static uint32_t audio_init_done;
static uint32_t audio_open_logs;
static uint32_t audio_first_write_logged;
static uint32_t audio_ioctl_cnt;
static uint64_t audio_write_cnt;
static uint64_t audio_write_bytes;
#define AUDIO_U_RING_CAP 8u
static char audio_u_ring[AUDIO_U_RING_CAP][160];
static uint32_t audio_u_count;

/*
 * Zero-copy shared PCM ring + ADSP WDONE 48.000 kHz hardware clock anchor.
 * Enabled strictly when boot-arg audio_zerocopy=1 is passed.
 *
 * NOTE: POSIX mmap() on a VCHR /dev/<name> node always returns ENODEV in XNU 12377
 * (bsd/kern/kern_mman.c:606-610, bsd/miscfs/specfs/spec_vnops.c:151). Zero-copy
 * mapping is exported via ioctl(HAKIOS_AUDIO_MAP_RING) using kmem_alloc(
 * KMA_DATA_SHARED | KMA_ZERO) + vm_map_remap(..., copy=FALSE).
 */
static struct hakios_audio_ring_header *audio_ring;
static vm_offset_t audio_ring_va;
static int audio_zerocopy_enabled;
static uint64_t g_wdone_anchor_seq; /* lock-free seqlock for g_wdone_anchor */
static struct hakios_audio_wdone_anchor g_wdone_anchor;
static uint32_t audio_ring_map_logs;
typedef void (*hakios_audio_ring_kicker_t)(void);
static hakios_audio_ring_kicker_t g_ring_kicker;

static uint8_t *rec_base;
static bool rec_fed;                    /* boot-arg rec_sound_fed=1: what the guard let through is recorded, not what was written */
static bool rec_mic;                    /* boot-arg rec_sound_mic=1: what the microphone hears (board/mic.c) */
static uint64_t rec_size, rec_used;
static uint64_t rec_frames, rec_frames_max;

/* the stretch of writing in progress */
static uint64_t stretch_first, stretch_last;    /* mach_absolute_time() of its first and its latest write */
static uint64_t stretch_frames, stretch_latest; /* frames written, and how many of them by the latest write */
static uint64_t stretch_sound, stretch_lost;    /* frames in writes that were not silence; frames the sink did not take */
static uint64_t stretch_first_gap_ns, stretch_max_gap_ns;
static uint32_t stretch_writes;
static uint32_t stretch_peak;                   /* the largest sample, as an absolute value */
static thread_call_t report_call;
static bool report_armed;

static void
audio_report(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	uint64_t frames, latest, sound, lost, deadline, since = 0, lasted = 0;
	uint64_t first_gap_ns, max_gap_ns;
	uint32_t writes, loudest;

	lck_mtx_lock(&audio_lock);
	absolutetime_to_nanoseconds(mach_absolute_time() - stretch_last, &since);
	if (since < QUIET_MS * NSEC_PER_MSEC) {
		/* still writing: look again later */
		clock_interval_to_deadline(2 * QUIET_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(report_call, deadline);
		lck_mtx_unlock(&audio_lock);
		return;
	}
	absolutetime_to_nanoseconds(stretch_last - stretch_first, &lasted);
	frames = stretch_frames;
	latest = stretch_latest;
	sound = stretch_sound;
	lost = stretch_lost;
	writes = stretch_writes;
	first_gap_ns = stretch_first_gap_ns;
	max_gap_ns = stretch_max_gap_ns;
	loudest = stretch_peak;
	stretch_frames = stretch_sound = stretch_lost = 0;
	stretch_first_gap_ns = stretch_max_gap_ns = 0;
	stretch_writes = 0;
	stretch_peak = 0;
	report_armed = false;
	lck_mtx_unlock(&audio_lock);

	char rline[256];
	size_t roff = 0;
	int w = snprintf(rline, sizeof(rline), "hakios-audio: %llu.%02llu s written", frames / HAKIOS_AUDIO_RATE,
	    frames % HAKIOS_AUDIO_RATE * 100 / HAKIOS_AUDIO_RATE);
	if (w > 0) {
		roff += (size_t)w;
	}
	if (lasted >= NSEC_PER_SEC && frames > latest && roff < sizeof(rline)) {
		/* what was written before the latest write took the time between the first and the latest */
		w = snprintf(rline + roff, sizeof(rline) - roff, " at %llu frames a second",
		    (frames - latest) * NSEC_PER_SEC / lasted);
		if (w > 0) {
			roff += (size_t)w;
		}
	}
	if (roff < sizeof(rline)) {
		w = snprintf(rline + roff, sizeof(rline) - roff, ", %llu.%02llu s of it sound, peak %u%% of full scale",
		    sound / HAKIOS_AUDIO_RATE, sound % HAKIOS_AUDIO_RATE * 100 / HAKIOS_AUDIO_RATE,
		    loudest * 100 / 32768);
		if (w > 0) {
			roff += (size_t)w;
		}
	}
	if (lost && roff < sizeof(rline)) {
		w = snprintf(rline + roff, sizeof(rline) - roff, ", %llu ms lost (the sink was full)",
		    lost * 1000 / HAKIOS_AUDIO_RATE);
		if (w > 0) {
			roff += (size_t)w;
		}
	}
	if (roff + 2 <= sizeof(rline)) {
		rline[roff++] = '\n';
		rline[roff] = '\0';
	} else {
		rline[sizeof(rline) - 2] = '\n';
		rline[sizeof(rline) - 1] = '\0';
	}
	audio_tell("%s", rline);
	if (writes > 1u) {
		audio_tell("hakios-audio: cadence writes=%u first_gap_ms=%llu max_gap_ms=%llu latest=%llu\n",
		    writes, first_gap_ns / NSEC_PER_MSEC, max_gap_ns / NSEC_PER_MSEC, latest);
	}
}

/* With audio_lock held. */
static void
audio_record(const int16_t *frames, uint32_t count)
{
	struct rec_header *header = (struct rec_header *)(void *)rec_base;
	struct rec_block block = { .frames = count };
	uint64_t bytes = (uint64_t)count * HAKIOS_AUDIO_FRAME;

	if (rec_base == NULL || rec_frames >= rec_frames_max || rec_used + sizeof(block) + bytes > rec_size) {
		return;
	}
	/* (copied in: after a write of an odd number of frames a block starts on a 4-byte boundary only) */
	absolutetime_to_nanoseconds(mach_absolute_time(), &block.nanoseconds);
	memcpy(rec_base + rec_used, &block, sizeof(block));
	memcpy(rec_base + rec_used + sizeof(block), frames, bytes);
	rec_used += sizeof(block) + bytes;
	rec_frames += count;
	header->blocks++;
	loader_sound[1] = rec_used;
	if (rec_frames >= rec_frames_max) {
		printf("hakios-audio: recording finished: %llu s in %u writes\n", rec_frames / HAKIOS_AUDIO_RATE, header->blocks);
	}
}

bool
hakios_audio_recording_fed(void)
{
	return rec_fed && rec_base != NULL && rec_frames < rec_frames_max;
}

bool
hakios_audio_recording_mic(void)
{
	return rec_mic && rec_base != NULL && rec_frames < rec_frames_max;
}

/* From the speakers' feeder: what the guard let through, into the recording (rec_sound_fed=1). */
void
hakios_audio_record_fed(const int16_t *frames, uint32_t count)
{
	lck_mtx_lock(&audio_lock);
	audio_record(frames, count);
	lck_mtx_unlock(&audio_lock);
}

static uint64_t
audio_now_ns(void)
{
	uint64_t ns = 0ULL;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

static inline void
audio_note_activity(void)
{
	uint64_t now = audio_now_ns();
	uint64_t prev = __atomic_exchange_n(&g_last_audio_activity_ns, now, __ATOMIC_ACQ_REL);
	if (prev == 0ULL || now < prev || (now - prev) >= HAKIOS_AUDIO_PM_GRACE_NS ||
	    __atomic_load_n(&g_pm_in_standby, __ATOMIC_ACQUIRE) != 0 ||
	    __atomic_load_n(&g_sys_pm_standby, __ATOMIC_ACQUIRE) != 0) {
		hakios_pm_notify_audio_activity();
	}
}

static void
audio_play(const int16_t *frames, uint32_t count)
{
	uint32_t loudest = 0, taken = 0;
	uint64_t deadline;

	for (uint32_t i = 0; i < count * HAKIOS_AUDIO_CHANNELS; i++) {
		uint32_t level = frames[i] < 0 ? -(int32_t)frames[i] : frames[i];

		if (level > loudest) {
			loudest = level;
		}
	}
	if (count > 0u) {
		/* Keep active CoreAudio IO streams alive across >500ms quiet passages / muted playback. */
		audio_note_activity();
	}
	lck_mtx_lock(&audio_lock);
	if (!rec_fed && !rec_mic) {
		audio_record(frames, count);
	}
	if (audio_sink != NULL) {
		taken = audio_sink(frames, count);
		stretch_lost += count - taken;
	}
	uint64_t now = mach_absolute_time();
	uint64_t prev_last = stretch_last;
	stretch_last = now;
	if (stretch_frames == 0) {
		stretch_first = now;
		stretch_writes = 1u;
		stretch_first_gap_ns = 0;
		stretch_max_gap_ns = 0;
	} else {
		uint64_t gap_ns = 0;
		absolutetime_to_nanoseconds(now - prev_last, &gap_ns);
		if (stretch_writes == 1u) {
			stretch_first_gap_ns = gap_ns;
		}
		if (gap_ns > stretch_max_gap_ns) {
			stretch_max_gap_ns = gap_ns;
		}
		stretch_writes++;
	}
	stretch_frames += count;
	stretch_latest = count;
	if (loudest > SILENCE) {
		stretch_sound += count;
	}
	if (loudest > stretch_peak) {
		stretch_peak = loudest;
	}
	if (!report_armed && report_call != NULL) {
		report_armed = true;
		clock_interval_to_deadline(2 * QUIET_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(report_call, deadline);
	}
	lck_mtx_unlock(&audio_lock);
}

void
hakios_audio_set_sink(const char *name, hakios_audio_sink_t sink)
{
	const char *safe = name != NULL ? name : "nothing";
	uint32_t opens, ioctls, ulogs, init_flag;
	uint64_t writes, wbytes;

	if (sink != NULL && !__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		hakios_audio_init();
	}
	lck_mtx_lock(&audio_lock);
	audio_sink = sink;
	audio_sink_ready = (sink != NULL) ? 1 : 0;
	strlcpy(audio_sink_name, safe, sizeof(audio_sink_name));
	opens = __atomic_load_n(&audio_open_logs, __ATOMIC_RELAXED);
	ioctls = __atomic_load_n(&audio_ioctl_cnt, __ATOMIC_RELAXED);
	writes = __atomic_load_n(&audio_write_cnt, __ATOMIC_RELAXED);
	wbytes = __atomic_load_n(&audio_write_bytes, __ATOMIC_RELAXED);
	ulogs = __atomic_load_n(&audio_u_count, __ATOMIC_RELAXED);
	init_flag = __atomic_load_n(&audio_init_done, __ATOMIC_RELAXED);
	lck_mtx_unlock(&audio_lock);
	audio_tell("hakios-audio: sound goes to %s\n", safe);
	if (sink == NULL) {
		audio_tell("hakios-audio: stats init=%u opens=%u ioctls=%u writes=%llu bytes=%llu ulogs=%u\n",
		    init_flag, opens, ioctls, writes, wbytes, ulogs);
	}
}

static int
audio_open(__unused dev_t dev, int flags, __unused int devtype, struct proc *p)
{
	if (os_atomic_inc_orig(&audio_open_logs, relaxed) < 16u) {
		char comm[MAXCOMLEN + 1];
		char sname[32];
		int pid = p != NULL ? proc_pid(p) : -1;
		comm[0] = '\0';
		if (p != NULL) {
			proc_name(pid, comm, (int)sizeof(comm));
		}
		lck_mtx_lock(&audio_lock);
		strlcpy(sname, audio_sink_name, sizeof(sname));
		lck_mtx_unlock(&audio_lock);
		audio_tell("hakios-audio: open pid=%d comm=%s flags=0x%x sink=%s\n",
		    pid, comm[0] != '\0' ? comm : "?", (unsigned)flags, sname);
	}
	return 0;
}

static int
audio_close(__unused dev_t dev, __unused int flags, __unused int devtype, struct proc *p)
{
	int pid = p != NULL ? proc_pid(p) : -1;
	lck_mtx_lock(&audio_lock);
	if (g_ring_owner_pid != 0 && (pid < 0 || g_ring_owner_pid == pid)) {
		g_ring_owner_pid = 0;
	}
	lck_mtx_unlock(&audio_lock);
	return 0;
}

static int
audio_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t frames[CHUNK_FRAMES * HAKIOS_AUDIO_CHANNELS];
	int error = 0;

	if (os_atomic_cmpxchg(&audio_first_write_logged, 0u, 1u, relaxed)) {
		proc_t cp = current_proc();
		char comm[MAXCOMLEN + 1];
		char sname[32];
		int pid = cp != NULL ? proc_pid(cp) : -1;
		comm[0] = '\0';
		if (cp != NULL) {
			proc_name(pid, comm, (int)sizeof(comm));
		}
		lck_mtx_lock(&audio_lock);
		strlcpy(sname, audio_sink_name, sizeof(sname));
		lck_mtx_unlock(&audio_lock);
		audio_tell("hakios-audio: first_write bytes=%lld pid=%d comm=%s sink=%s\n",
		    (long long)uio_resid(uio), pid, comm[0] != '\0' ? comm : "?", sname);
	}

	while (uio_resid(uio) >= HAKIOS_AUDIO_FRAME) {
		user_ssize_t bytes = uio_resid(uio);

		if (bytes > (user_ssize_t)sizeof(frames)) {
			bytes = sizeof(frames);
		}
		bytes -= bytes % HAKIOS_AUDIO_FRAME;
		error = uiomove((caddr_t)frames, (int)bytes, uio);
		if (error) {
			break;
		}
		__atomic_fetch_add(&audio_write_cnt, 1u, __ATOMIC_RELAXED);
		__atomic_fetch_add(&audio_write_bytes, (uint64_t)bytes, __ATOMIC_RELAXED);
		audio_play(frames, (uint32_t)(bytes / HAKIOS_AUDIO_FRAME));
	}
	return error;
}

/* the speakers' volume, as Darwin sets it (sys/board/audio.h): kept for the sink's driver to look at */
static uint32_t volume_below, volume_generation;
static bool volume_muted;
static uint64_t volume_packed; /* (gen << 32) | (muted << 31) | below: lock-free reader snapshot */

static inline void
audio_volume_publish_locked(void)
{
	uint64_t packed = ((uint64_t)volume_generation << 32) |
	    (volume_muted ? (1ULL << 31) : 0ULL) |
	    ((uint64_t)volume_below & 0x7fffffffULL);
	__atomic_store_n(&volume_packed, packed, __ATOMIC_RELEASE);
}

static inline void
wdone_fallback_write(uint64_t mach_time, uint64_t adsp_frame_count, uint32_t rate, uint32_t flags)
{
	uint64_t seq = __atomic_load_n(&g_wdone_anchor_seq, __ATOMIC_RELAXED);
	__atomic_store_n(&g_wdone_anchor_seq, seq + 1u, __ATOMIC_RELEASE);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	g_wdone_anchor.mach_time = mach_time;
	g_wdone_anchor.adsp_frame_count = adsp_frame_count;
	g_wdone_anchor.sample_rate_hz = rate;
	g_wdone_anchor.flags = flags;
	g_wdone_anchor.period_frames = HAKIOS_AUDIO_WDONE_PERIOD_DEF;
	g_wdone_anchor.reserved = 0u;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_store_n(&g_wdone_anchor_seq, seq + 2u, __ATOMIC_RELEASE);
}

static inline bool
wdone_fallback_read(struct hakios_audio_wdone_anchor *out)
{
	for (unsigned retry = 0u; retry < 64u; retry++) {
		uint64_t s1 = __atomic_load_n(&g_wdone_anchor_seq, __ATOMIC_ACQUIRE);
		if (s1 & 1u) {
			continue;
		}
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		struct hakios_audio_wdone_anchor snap = g_wdone_anchor;
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		uint64_t s2 = __atomic_load_n(&g_wdone_anchor_seq, __ATOMIC_ACQUIRE);
		if (s1 == s2) {
			*out = snap;
			return true;
		}
	}
	return false;
}

/*
 * Register a lightweight lock-free ring kicker callback (used by venice-adsp).
 * When registered, HAKIOS_AUDIO_RING_KICK skips audio_lock/audio_play/drain and
 * calls cb() so the feeder pulls directly from the shared ring on WDONE.
 */
void hakios_audio_register_ring_kicker(hakios_audio_ring_kicker_t cb);

void
hakios_audio_register_ring_kicker(hakios_audio_ring_kicker_t cb)
{
	__atomic_store_n(&g_ring_kicker, cb, __ATOMIC_RELEASE);
}

/*
 * Direct lock-free pull from the shared zero-copy ring for the ADSP feeder.
 * Returns number of stereo frames copied into dst (0 if ring unavailable/empty).
 */
uint32_t hakios_audio_ring_pull(int16_t *dst, uint32_t max_frames);

uint32_t
hakios_audio_ring_pull(int16_t *dst, uint32_t max_frames)
{
	struct hakios_audio_ring_header *ring = __atomic_load_n(&audio_ring, __ATOMIC_ACQUIRE);
	uint32_t expected = 0u;
	uint32_t got;

	if (ring == NULL || dst == NULL || max_frames == 0u) {
		return 0u;
	}
	/* Strictly single-consumer even if teardown races with an inline RING_KICK drain. */
	if (!__atomic_compare_exchange_n(&g_ring_consumer_busy, &expected, 1u, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return 0u;
	}
	got = hakios_audio_ring_read(ring, dst, max_frames);
	__atomic_store_n(&g_ring_consumer_busy, 0u, __ATOMIC_RELEASE);
	if (got > 0u) {
		__atomic_fetch_add(&audio_write_cnt, 1u, __ATOMIC_RELAXED);
		__atomic_fetch_add(&audio_write_bytes, (uint64_t)got * HAKIOS_AUDIO_FRAME, __ATOMIC_RELAXED);
		__atomic_fetch_add(&ring->consumer_drains, 1u, __ATOMIC_RELAXED);
		audio_note_activity();
	}
	return got;
}

/*
 * Publish a real ADSP WDONE hardware completion anchor (mach_absolute_time(),
 * cumulative 48 kHz frames completed by ADSP, sample rate). Completely lock-free
 * (zero audio_lock) via ring seqlock + fallback seqlock.
 */
void hakios_audio_wdone_anchor(uint64_t mach_time, uint64_t adsp_frame_count, uint32_t sample_rate_hz);

void
hakios_audio_wdone_anchor(uint64_t mach_time, uint64_t adsp_frame_count, uint32_t sample_rate_hz)
{
	uint32_t rate = sample_rate_hz != 0u ? sample_rate_hz : HAKIOS_AUDIO_RING_RATE_HZ;
	uint32_t flags = HAKIOS_AUDIO_WDONE_ACTIVE | HAKIOS_AUDIO_WDONE_HW_VALID;
	struct hakios_audio_ring_header *ring = __atomic_load_n(&audio_ring, __ATOMIC_ACQUIRE);

	if (ring != NULL) {
		uint32_t prev_flags = __atomic_load_n(&ring->wdone_flags, __ATOMIC_RELAXED);
		if ((prev_flags & HAKIOS_AUDIO_WDONE_HW_VALID) == 0u) {
			uint64_t new_seed = mach_time != 0u ? mach_time : 1u;
			__atomic_store_n(&ring->epoch_seed, new_seed, __ATOMIC_RELEASE);
		}
		hakios_audio_ring_publish_wdone(ring, mach_time, adsp_frame_count, rate,
		    HAKIOS_AUDIO_WDONE_PERIOD_DEF, flags);
	}
	wdone_fallback_write(mach_time, adsp_frame_count, rate, flags);
}

/*
 * Drain pending stereo PCM frames from the zero-copy shared ring into audio_play().
 * Returns total frames drained.
 */
uint32_t hakios_audio_ring_drain(uint32_t max_frames);

uint32_t
hakios_audio_ring_drain(uint32_t max_frames)
{
	struct hakios_audio_ring_header *ring = __atomic_load_n(&audio_ring, __ATOMIC_ACQUIRE);
	int16_t frames[CHUNK_FRAMES * HAKIOS_AUDIO_CHANNELS];
	uint32_t expected = 0u;
	uint32_t drained = 0u;
	uint32_t remaining = max_frames != 0u ? max_frames : HAKIOS_AUDIO_RING_FRAMES;

	if (ring == NULL) {
		return 0u;
	}
	if (!__atomic_compare_exchange_n(&g_ring_consumer_busy, &expected, 1u, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return 0u;
	}
	while (remaining > 0u) {
		uint32_t ask = remaining < CHUNK_FRAMES ? remaining : CHUNK_FRAMES;
		uint32_t got = hakios_audio_ring_read(ring, frames, ask);
		if (got == 0u) {
			break;
		}
		__atomic_fetch_add(&audio_write_cnt, 1u, __ATOMIC_RELAXED);
		__atomic_fetch_add(&audio_write_bytes, (uint64_t)got * HAKIOS_AUDIO_FRAME, __ATOMIC_RELAXED);
		audio_play(frames, got);
		drained += got;
		remaining -= got;
	}
	__atomic_store_n(&g_ring_consumer_busy, 0u, __ATOMIC_RELEASE);
	if (drained > 0u) {
		__atomic_fetch_add(&ring->consumer_drains, 1u, __ATOMIC_RELAXED);
	}
	return drained;
}

/* ---- Internal ADSP backend hub (weak-free), BT route handoff & power_sleep_v5 adapter ---- */

static inline bool
audio_route_is_local(uint32_t route)
{
	return route == HAKIOS_AUDIO_ROUTE_SPEAKER || route == HAKIOS_AUDIO_ROUTE_EARPIECE;
}

static inline bool
audio_route_is_bt(uint32_t route)
{
	return route == HAKIOS_AUDIO_ROUTE_BT_A2DP || route == HAKIOS_AUDIO_ROUTE_BT_HFP;
}

static inline const char *
audio_route_name(uint32_t route)
{
	switch (route) {
	case HAKIOS_AUDIO_ROUTE_SPEAKER:  return "speaker";
	case HAKIOS_AUDIO_ROUTE_EARPIECE: return "earpiece";
	case HAKIOS_AUDIO_ROUTE_BT_A2DP:  return "bt_a2dp";
	case HAKIOS_AUDIO_ROUTE_BT_HFP:   return "bt_hfp";
	default:                          return "unknown";
	}
}

void
hakios_audio_tx_note_active(int active)
{
	int val = active ? 1 : 0;
	int prev = __atomic_exchange_n(&g_tx_active, val, __ATOMIC_ACQ_REL);
	if (val != 0 && (prev == 0 ||
	    __atomic_load_n(&g_pm_in_standby, __ATOMIC_ACQUIRE) != 0 ||
	    __atomic_load_n(&g_sys_pm_standby, __ATOMIC_ACQUIRE) != 0)) {
		hakios_pm_notify_audio_activity();
	}
}

int
hakios_audio_tx_is_active(void)
{
	return __atomic_load_n(&g_tx_active, __ATOMIC_ACQUIRE);
}

void
hakios_audio_bt_note_active(int active)
{
	int val = active ? 1 : 0;
	int prev = __atomic_exchange_n(&g_bt_stream_active, val, __ATOMIC_ACQ_REL);
	if (val != 0 && (prev == 0 ||
	    __atomic_load_n(&g_pm_in_standby, __ATOMIC_ACQUIRE) != 0 ||
	    __atomic_load_n(&g_sys_pm_standby, __ATOMIC_ACQUIRE) != 0)) {
		hakios_pm_notify_audio_activity();
	}
}

int
hakios_audio_bt_is_active(void)
{
	return __atomic_load_n(&g_bt_stream_active, __ATOMIC_ACQUIRE);
}

static void
audio_snapshot_backend_ops(struct hakios_audio_backend_ops *out)
{
	bzero(out, sizeof(*out));
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		return;
	}
	lck_mtx_lock(&pm_ops_lock);
	if (__atomic_load_n(&g_audio_backend_registered, __ATOMIC_ACQUIRE)) {
		*out = g_audio_backend_ops;
	}
	lck_mtx_unlock(&pm_ops_lock);
}

static bool
audio_snapshot_bt_ops(struct hakios_audio_bt_ops *out)
{
	bool have = false;
	bzero(out, sizeof(*out));
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		return false;
	}
	lck_mtx_lock(&bt_ops_lock);
	if (__atomic_load_n(&g_bt_ops_registered, __ATOMIC_ACQUIRE)) {
		*out = g_bt_ops;
		have = true;
	}
	lck_mtx_unlock(&bt_ops_lock);
	return have;
}

static void
audio_bump_vol_gen(bool force_if_zero)
{
	lck_mtx_lock(&audio_lock);
	if (force_if_zero || volume_generation != 0u) {
		volume_generation++;
		audio_volume_publish_locked();
	}
	lck_mtx_unlock(&audio_lock);
}

int
hakios_audio_register_bt_ops(const struct hakios_audio_bt_ops *ops)
{
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		return ENODEV;
	}
	if (ops != NULL &&
	    (ops->version != HAKIOS_AUDIO_BT_OPS_VERSION || ops->struct_size != HAKIOS_AUDIO_BT_OPS_SIZE)) {
		return EINVAL;
	}
	bool unreg = (ops == NULL);
	lck_mtx_lock(&bt_ops_lock);
	if (unreg) {
		bzero(&g_bt_ops, sizeof(g_bt_ops));
		__atomic_store_n(&g_bt_ops_registered, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&g_bt_stream_active, 0, __ATOMIC_RELEASE);
	} else {
		g_bt_ops = *ops;
		__atomic_store_n(&g_bt_ops_registered, 1u, __ATOMIC_RELEASE);
	}
	lck_mtx_unlock(&bt_ops_lock);
	if (unreg && audio_route_is_bt(__atomic_load_n(&g_audio_route, __ATOMIC_ACQUIRE))) {
		(void)hakios_audio_bt_disconnect(ENODEV);
	}
	return 0;
}

int
hakios_audio_get_bt_ops(struct hakios_audio_bt_ops *out)
{
	if (out == NULL) {
		return EINVAL;
	}
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		bzero(out, sizeof(*out));
		return ENODEV;
	}
	if (!audio_snapshot_bt_ops(out)) {
		return ENODEV;
	}
	return 0;
}

uint32_t
hakios_audio_get_fallback_route(void)
{
	uint32_t fb = __atomic_load_n(&g_audio_fallback_route, __ATOMIC_ACQUIRE);
	return audio_route_is_local(fb) ? fb : HAKIOS_AUDIO_ROUTE_SPEAKER;
}

int
hakios_audio_get_route_status(struct hakios_audio_route_status *out)
{
	if (out == NULL) {
		return EINVAL;
	}
	struct hakios_audio_bt_ops bt;
	bool have_bt = audio_snapshot_bt_ops(&bt);
	uint32_t opt_in = __atomic_load_n(&g_bt_route_opt_in, __ATOMIC_ACQUIRE) != 0 ?
	    HAKIOS_AUDIO_BT_CAP_OPT_IN : 0u;
	uint32_t caps = opt_in;
	if (have_bt && bt.get_caps != NULL) {
		caps |= bt.get_caps() & (HAKIOS_AUDIO_BT_CAP_A2DP | HAKIOS_AUDIO_BT_CAP_HFP);
	}
	uint32_t route = __atomic_load_n(&g_audio_route, __ATOMIC_ACQUIRE);
	uint32_t fb = hakios_audio_get_fallback_route();
	uint32_t epoch = __atomic_load_n(&g_route_epoch, __ATOMIC_ACQUIRE);
	uint32_t flags = __atomic_load_n(&g_route_flags, __ATOMIC_ACQUIRE);
	uint32_t last_err = __atomic_load_n(&g_route_last_err, __ATOMIC_ACQUIRE);
	uint32_t bt_rate = 0u;
	if (audio_route_is_bt(route) && have_bt && bt.get_sample_rate != NULL) {
		bt_rate = bt.get_sample_rate(route);
	}
	out->active_route = route;
	out->fallback_route = fb;
	out->bt_caps = caps;
	out->route_epoch = epoch;
	out->flags = flags;
	out->bt_sample_rate = bt_rate;
	out->last_err = last_err;
	out->reserved = 0u;
	return 0;
}

static int
audio_pm_ops_is_active(void *ctx __unused)
{
	return hakios_audio_pm_is_active();
}

static int
audio_pm_ops_enter_standby(void *ctx __unused)
{
	int rc = hakios_audio_pm_enter_standby();
	if (rc == 0) {
		return HAKIOS_PM_ERR_OK;
	}
	/* Convert positive BSD errno (e.g. EBUSY=16) to power_sleep_v5 negative errno (-16). */
	return (rc > 0) ? -rc : rc;
}

static int
audio_pm_ops_exit_standby(void *ctx __unused)
{
	int rc = hakios_audio_pm_exit_standby();
	if (rc == 0) {
		return HAKIOS_PM_ERR_OK;
	}
	return (rc > 0) ? -rc : rc;
}

static const struct hakios_pm_audio_ops g_pm_audio_adapter = {
	.version = HAKIOS_PM_OPS_VERSION,
	.ctx = NULL,
	.is_active = audio_pm_ops_is_active,
	.enter_standby = audio_pm_ops_enter_standby,
	.exit_standby = audio_pm_ops_exit_standby,
};

static void
audio_pm_register_coordinator_once(void)
{
	uint32_t expected = 0u;
	if (!__atomic_compare_exchange_n(&g_pm_coord_reg_attempted, &expected, 1u, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return;
	}
	if (hakios_pm_register_audio_ops(&g_pm_audio_adapter) == HAKIOS_PM_ERR_OK) {
		__atomic_store_n(&g_pm_coord_registered, 1u, __ATOMIC_RELEASE);
	}
}

int
hakios_audio_register_backend_ops(const struct hakios_audio_backend_ops *ops)
{
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		return ENODEV;
	}
	if (ops != NULL &&
	    (ops->version != HAKIOS_AUDIO_BACKEND_OPS_VERSION || ops->struct_size != HAKIOS_AUDIO_BACKEND_OPS_SIZE)) {
		return EINVAL;
	}
	lck_mtx_lock(&pm_ops_lock);
	if (ops == NULL) {
		bzero(&g_audio_backend_ops, sizeof(g_audio_backend_ops));
		__atomic_store_n(&g_audio_backend_registered, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&g_pm_in_standby, 0, __ATOMIC_RELEASE);
		__atomic_store_n(&g_sys_pm_standby, 0, __ATOMIC_RELEASE);
	} else {
		g_audio_backend_ops = *ops;
		__atomic_store_n(&g_audio_backend_registered, 1u, __ATOMIC_RELEASE);
	}
	lck_mtx_unlock(&pm_ops_lock);
	if (ops != NULL) {
		audio_pm_register_coordinator_once();
	}
	return 0;
}

int
hakios_audio_get_backend_ops(struct hakios_audio_backend_ops *out)
{
	if (out == NULL) {
		return EINVAL;
	}
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		return ENODEV;
	}
	lck_mtx_lock(&pm_ops_lock);
	if (!__atomic_load_n(&g_audio_backend_registered, __ATOMIC_ACQUIRE)) {
		lck_mtx_unlock(&pm_ops_lock);
		bzero(out, sizeof(*out));
		return ENODEV;
	}
	*out = g_audio_backend_ops;
	lck_mtx_unlock(&pm_ops_lock);
	return 0;
}

void
hakios_audio_pm_notify_standby(int in_standby)
{
	__atomic_store_n(&g_pm_in_standby, in_standby ? 1 : 0, __ATOMIC_RELEASE);
}

int
hakios_audio_pm_in_standby(void)
{
	return __atomic_load_n(&g_pm_in_standby, __ATOMIC_ACQUIRE);
}

int
hakios_audio_pm_is_active(void)
{
	struct hakios_audio_ring_header *ring = __atomic_load_n(&audio_ring, __ATOMIC_ACQUIRE);
	int active = 0;

	if (hakios_audio_tx_is_active() || hakios_audio_bt_is_active()) {
		active = 1;
	}
	if (!active && ring != NULL) {
		uint64_t head = __atomic_load_n(&ring->write_head, __ATOMIC_ACQUIRE);
		uint64_t tail = __atomic_load_n(&ring->read_tail, __ATOMIC_ACQUIRE);
		if (head != tail) {
			active = 1;
		}
	}
	if (!active) {
		uint64_t last_ns = __atomic_load_n(&g_last_audio_activity_ns, __ATOMIC_ACQUIRE);
		uint64_t now_ns = audio_now_ns();
		if (last_ns != 0ULL && now_ns >= last_ns && (now_ns - last_ns) < HAKIOS_AUDIO_PM_GRACE_NS) {
			active = 1;
		}
	}
	if (!active && __atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		struct hakios_audio_backend_ops be;
		audio_snapshot_backend_ops(&be);
		if (be.is_active != NULL && be.is_active() != 0) {
			active = 1;
		}
	}
	__atomic_store_n(&g_pm_active_snap, active, __ATOMIC_RELEASE);
	return active;
}

int
hakios_audio_pm_enter_standby(void)
{
	if (hakios_audio_pm_is_active()) {
		return EBUSY;
	}
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	if (audio_route_is_bt(__atomic_load_n(&g_audio_route, __ATOMIC_ACQUIRE)) &&
	    __atomic_load_n(&g_bt_local_standby, __ATOMIC_ACQUIRE) != 0) {
		__atomic_store_n(&g_sys_pm_standby, 1, __ATOMIC_RELEASE);
		__atomic_store_n(&g_pm_in_standby, 1, __ATOMIC_RELEASE);
		return 0;
	}
	struct hakios_audio_backend_ops be;
	audio_snapshot_backend_ops(&be);
	if (be.enter_standby == NULL) {
		__atomic_store_n(&g_sys_pm_standby, 1, __ATOMIC_RELEASE);
		return 0;
	}
	int rc = be.enter_standby();
	if (rc == 0) {
		__atomic_store_n(&g_sys_pm_standby, 1, __ATOMIC_RELEASE);
		__atomic_store_n(&g_pm_in_standby, 1, __ATOMIC_RELEASE);
	}
	return rc;
}

int
hakios_audio_pm_exit_standby(void)
{
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	if (audio_route_is_bt(__atomic_load_n(&g_audio_route, __ATOMIC_ACQUIRE)) &&
	    __atomic_load_n(&g_bt_local_standby, __ATOMIC_ACQUIRE) != 0) {
		/* Keep local CS35L43 amps in standby while BT actively owns output. */
		__atomic_store_n(&g_sys_pm_standby, 0, __ATOMIC_RELEASE);
		__atomic_store_n(&g_pm_in_standby, 0, __ATOMIC_RELEASE);
		return 0;
	}
	struct hakios_audio_backend_ops be;
	audio_snapshot_backend_ops(&be);
	if (be.exit_standby == NULL) {
		__atomic_store_n(&g_sys_pm_standby, 0, __ATOMIC_RELEASE);
		__atomic_store_n(&g_pm_in_standby, 0, __ATOMIC_RELEASE);
		return 0;
	}
	int rc = be.exit_standby();
	if (rc == 0) {
		__atomic_store_n(&g_sys_pm_standby, 0, __ATOMIC_RELEASE);
		__atomic_store_n(&g_pm_in_standby, 0, __ATOMIC_RELEASE);
	}
	return rc;
}

uint32_t
hakios_audio_get_route(void)
{
	return __atomic_load_n(&g_audio_route, __ATOMIC_ACQUIRE);
}

int
hakios_audio_bt_disconnect(int reason)
{
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	uint32_t prev = 0u, fallback = HAKIOS_AUDIO_ROUTE_SPEAKER;
	int did_bt_standby = 0, sys_standby = 0;
	uint64_t my_gen = 0u;

	lck_mtx_lock(&route_lock);
	prev = __atomic_load_n(&g_audio_route, __ATOMIC_RELAXED);
	if (!audio_route_is_bt(prev)) {
		lck_mtx_unlock(&route_lock);
		return 0;
	}
	fallback = __atomic_load_n(&g_audio_fallback_route, __ATOMIC_RELAXED);
	if (!audio_route_is_local(fallback)) {
		fallback = HAKIOS_AUDIO_ROUTE_SPEAKER;
	}
	did_bt_standby = __atomic_load_n(&g_bt_local_standby, __ATOMIC_RELAXED);
	sys_standby = __atomic_load_n(&g_sys_pm_standby, __ATOMIC_ACQUIRE);
	my_gen = ++g_route_transition_gen;
	lck_mtx_unlock(&route_lock);

	/* Zero blocking locks held across BT deactivation or backend wake/route calls. */
	struct hakios_audio_bt_ops bt;
	if (audio_snapshot_bt_ops(&bt) && bt.deactivate != NULL) {
		(void)bt.deactivate(prev);
	}
	struct hakios_audio_backend_ops be;
	audio_snapshot_backend_ops(&be);
	/* Program target local route BEFORE exiting standby so BT->EARPIECE wakes only 0x40 (never 0x41). */
	int rc = 0;
	if (be.set_route != NULL) {
		rc = be.set_route(fallback);
	}
	if (rc == 0 && did_bt_standby != 0 && sys_standby == 0 && be.exit_standby != NULL) {
		rc = be.exit_standby();
	}

	uint32_t rerr = reason > 0 ? (uint32_t)reason : (uint32_t)ENOTCONN;
	uint32_t new_flags = HAKIOS_AUDIO_ROUTE_FLAG_FALLBACK |
	    (fallback == HAKIOS_AUDIO_ROUTE_EARPIECE ? HAKIOS_AUDIO_ROUTE_FLAG_EARP_SAFE : 0u);
	uint32_t epoch = 0u;
	bool committed = false;

	lck_mtx_lock(&route_lock);
	if (g_route_transition_gen == my_gen) {
		__atomic_store_n(&g_audio_route, fallback, __ATOMIC_RELEASE);
		__atomic_store_n(&g_bt_local_standby, 0, __ATOMIC_RELEASE);
		__atomic_store_n(&g_route_flags, new_flags, __ATOMIC_RELEASE);
		__atomic_store_n(&g_route_last_err, rc != 0 ? (uint32_t)rc : rerr, __ATOMIC_RELEASE);
		epoch = __atomic_add_fetch(&g_route_epoch, 1u, __ATOMIC_RELEASE);
		committed = true;
	}
	lck_mtx_unlock(&route_lock);

	if (committed) {
		audio_bump_vol_gen(true);
	}
	audio_tell("hakios-audio: bt_disconnect prev=%s fallback=%s reason=%u rc=%d epoch=%u\n",
	    audio_route_name(prev), audio_route_name(fallback), rerr, rc, epoch);
	return rc;
}

int
hakios_audio_set_route(uint32_t route)
{
	if (route >= HAKIOS_AUDIO_ROUTE_COUNT) {
		return EINVAL;
	}
	if (!__atomic_load_n(&audio_init_done, __ATOMIC_ACQUIRE)) {
		if (audio_route_is_bt(route)) {
			__atomic_store_n(&g_route_last_err, (uint32_t)ENOTSUP, __ATOMIC_RELEASE);
			return ENOTSUP;
		}
		__atomic_store_n(&g_audio_route, route, __ATOMIC_RELEASE);
		__atomic_store_n(&g_audio_fallback_route, route, __ATOMIC_RELEASE);
		__atomic_store_n(&g_route_flags,
		    route == HAKIOS_AUDIO_ROUTE_EARPIECE ? HAKIOS_AUDIO_ROUTE_FLAG_EARP_SAFE : 0u,
		    __ATOMIC_RELEASE);
		__atomic_add_fetch(&g_route_epoch, 1u, __ATOMIC_RELEASE);
		return 0;
	}

	struct hakios_audio_bt_ops bt;
	bool have_bt = false;
	if (audio_route_is_bt(route)) {
		if (__atomic_load_n(&g_bt_route_opt_in, __ATOMIC_ACQUIRE) == 0) {
			__atomic_store_n(&g_route_last_err, (uint32_t)ENOTSUP, __ATOMIC_RELEASE);
			return ENOTSUP;
		}
		have_bt = audio_snapshot_bt_ops(&bt);
		if (!have_bt || bt.activate == NULL || bt.get_caps == NULL) {
			__atomic_store_n(&g_route_last_err, (uint32_t)ENODEV, __ATOMIC_RELEASE);
			return ENODEV;
		}
		uint32_t caps = bt.get_caps();
		uint32_t need = (route == HAKIOS_AUDIO_ROUTE_BT_A2DP) ?
		    HAKIOS_AUDIO_BT_CAP_A2DP : HAKIOS_AUDIO_BT_CAP_HFP;
		if ((caps & need) == 0u) {
			__atomic_store_n(&g_route_last_err, (uint32_t)ENOTCONN, __ATOMIC_RELEASE);
			return ENOTCONN;
		}
	} else {
		have_bt = audio_snapshot_bt_ops(&bt);
	}

	uint32_t prev = 0u;
	int prev_bt_stby = 0, sys_standby = 0;
	uint64_t my_gen = 0u;

	lck_mtx_lock(&route_lock);
	prev = __atomic_load_n(&g_audio_route, __ATOMIC_RELAXED);
	prev_bt_stby = __atomic_load_n(&g_bt_local_standby, __ATOMIC_RELAXED);
	sys_standby = __atomic_load_n(&g_sys_pm_standby, __ATOMIC_ACQUIRE);
	my_gen = ++g_route_transition_gen;
	lck_mtx_unlock(&route_lock);

	/* Zero blocking locks held across all backend and BT transitions. */
	struct hakios_audio_backend_ops be;
	audio_snapshot_backend_ops(&be);
	int rc = 0;
	int new_bt_stby = prev_bt_stby;
	bool did_enter_stby = false;
	bool did_bt_activate = false;

	if (audio_route_is_local(route)) {
		if (audio_route_is_bt(prev) && have_bt && bt.deactivate != NULL) {
			(void)bt.deactivate(prev);
		}
		/* Program target local route BEFORE exiting standby so BT->EARPIECE wakes only 0x40 (never 0x41). */
		if (be.set_route != NULL) {
			/* adsp-v73 set_route() receives strictly 0 (SPEAKER) or 1 (EARPIECE). */
			rc = be.set_route(route);
		}
		if (rc == 0 && prev_bt_stby != 0 && sys_standby == 0 && be.exit_standby != NULL) {
			rc = be.exit_standby();
		}
		if (rc == 0) {
			new_bt_stby = 0;
		}
	} else {
		bool deactivated_prev_bt = false;
		if (audio_route_is_bt(prev) && prev != route && bt.deactivate != NULL) {
			(void)bt.deactivate(prev);
			deactivated_prev_bt = true;
		}
		if (audio_route_is_local(prev) && sys_standby == 0 &&
		    be.enter_standby != NULL && !hakios_audio_pm_is_active()) {
			if (be.enter_standby() == 0) {
				did_enter_stby = true;
				new_bt_stby = 1;
			}
		}
		rc = bt.activate(route);
		if (rc != 0) {
			if (did_enter_stby && be.exit_standby != NULL) {
				(void)be.exit_standby();
			}
			__atomic_store_n(&g_route_last_err, rc > 0 ? (uint32_t)rc : (uint32_t)EIO, __ATOMIC_RELEASE);
			if (deactivated_prev_bt) {
				/* Previous BT profile was already torn down; fall back honestly to local route. */
				(void)hakios_audio_bt_disconnect(rc);
				return rc;
			}
			audio_tell("hakios-audio: route=%s rc=%d (fail-closed, kept=%s)\n",
			    audio_route_name(route), rc, audio_route_name(prev));
			return rc;
		}
		did_bt_activate = true;
	}

	bool committed = false;
	bool superseded = false;
	uint32_t epoch = 0u;
	lck_mtx_lock(&route_lock);
	if (g_route_transition_gen == my_gen) {
		if (rc == 0) {
			uint32_t flags = 0u;
			if (route == HAKIOS_AUDIO_ROUTE_EARPIECE) {
				flags |= HAKIOS_AUDIO_ROUTE_FLAG_EARP_SAFE;
			}
			if (new_bt_stby != 0) {
				flags |= HAKIOS_AUDIO_ROUTE_FLAG_BT_STBY;
			}
			__atomic_store_n(&g_audio_route, route, __ATOMIC_RELEASE);
			if (audio_route_is_local(route)) {
				__atomic_store_n(&g_audio_fallback_route, route, __ATOMIC_RELEASE);
			}
			__atomic_store_n(&g_bt_local_standby, new_bt_stby, __ATOMIC_RELEASE);
			__atomic_store_n(&g_route_flags, flags, __ATOMIC_RELEASE);
			__atomic_store_n(&g_route_last_err, 0u, __ATOMIC_RELEASE);
			epoch = __atomic_add_fetch(&g_route_epoch, 1u, __ATOMIC_RELEASE);
			committed = true;
		} else {
			__atomic_store_n(&g_route_last_err, rc > 0 ? (uint32_t)rc : (uint32_t)EIO, __ATOMIC_RELEASE);
		}
	} else {
		superseded = true;
	}
	lck_mtx_unlock(&route_lock);

	if (superseded) {
		if (did_bt_activate && bt.deactivate != NULL) {
			(void)bt.deactivate(route);
		}
		if (did_enter_stby && be.exit_standby != NULL) {
			(void)be.exit_standby();
		}
		audio_tell("hakios-audio: route=%s superseded (rc=ECANCELED)\n", audio_route_name(route));
		return ECANCELED;
	}
	if (committed && (audio_route_is_bt(prev) || audio_route_is_bt(route) ||
	    prev == HAKIOS_AUDIO_ROUTE_EARPIECE || route == HAKIOS_AUDIO_ROUTE_EARPIECE)) {
		audio_bump_vol_gen(audio_route_is_bt(prev) || audio_route_is_bt(route));
	}
	audio_tell("hakios-audio: route=%s rc=%d epoch=%u\n", audio_route_name(route), rc, epoch);
	return rc;
}

#ifndef HAKIOS_AUDIO_HOST_TEST
extern kern_return_t vm_map_remap(
    vm_map_t target_map,
    vm_map_address_t *address,
    vm_map_size_t size,
    vm_map_offset_t mask,
    vm_map_kernel_flags_t vmk_flags,
    vm_map_t src_map,
    vm_map_offset_t memory_address,
    boolean_t copy,
    vm_prot_t *cur_protection,
    vm_prot_t *max_protection,
    vm_inherit_t inheritance);
#endif

static int
audio_map_ring_ioctl(struct hakios_audio_ring_map_req *req, struct proc *p)
{
	struct hakios_audio_ring_header *ring = __atomic_load_n(&audio_ring, __ATOMIC_ACQUIRE);
	int pid = p != NULL ? proc_pid(p) : -1;
	if (req == NULL) {
		return EINVAL;
	}
	if (ring == NULL || !__atomic_load_n(&audio_zerocopy_enabled, __ATOMIC_ACQUIRE)) {
		return ENOTSUP;
	}
	/* Enforce single-producer ownership so two processes cannot corrupt SPSC write_head. */
	bool claimed_owner = false;
	if (pid > 0) {
		lck_mtx_lock(&audio_lock);
		if (g_ring_owner_pid != 0 && g_ring_owner_pid != pid) {
			int cur_owner = g_ring_owner_pid;
			lck_mtx_unlock(&audio_lock);
			audio_tell("hakios-audio: ring remap denied pid=%d owner=%d\n", pid, cur_owner);
			return EBUSY;
		}
		if (g_ring_owner_pid == 0) {
			g_ring_owner_pid = pid;
			claimed_owner = true;
		}
		lck_mtx_unlock(&audio_lock);
	}
	vm_map_offset_t uaddr = 0;
	vm_prot_t cur_prot = VM_PROT_READ | VM_PROT_WRITE;
	vm_prot_t max_prot = VM_PROT_READ | VM_PROT_WRITE;
	vm_map_kernel_flags_t vmk_flags = VM_MAP_KERNEL_FLAGS_ANYWHERE();
	kern_return_t kr = vm_map_remap(
	    current_map(),
	    &uaddr,
	    HAKIOS_AUDIO_RING_TOTAL_BYTES,
	    0,
	    vmk_flags,
	    kernel_map,
	    audio_ring_va,
	    FALSE,
	    &cur_prot,
	    &max_prot,
	    VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS || uaddr == 0) {
		if (claimed_owner) {
			lck_mtx_lock(&audio_lock);
			if (g_ring_owner_pid == pid) {
				g_ring_owner_pid = 0;
			}
			lck_mtx_unlock(&audio_lock);
		}
		audio_tell("hakios-audio: ring remap failed kr=%d pid=%d\n",
		    (int)kr, pid);
		return ENOMEM;
	}
	req->user_addr = (uint64_t)uaddr;
	req->total_bytes = HAKIOS_AUDIO_RING_TOTAL_BYTES;
	req->ring_frames = HAKIOS_AUDIO_RING_FRAMES;
	req->header_bytes = HAKIOS_AUDIO_RING_HEADER_BYTES;
	req->sample_rate_hz = HAKIOS_AUDIO_RING_RATE_HZ;
	req->flags = ring->flags;
	if (os_atomic_inc_orig(&audio_ring_map_logs, relaxed) < 8u) {
		audio_tell("hakios-audio: ring mapped pid=%d va=0x%llx bytes=%u frames=%u\n",
		    p != NULL ? proc_pid(p) : -1, (unsigned long long)req->user_addr,
		    (unsigned)req->total_bytes, (unsigned)req->ring_frames);
	}
	return 0;
}

static void
audio_ring_init(void)
{
	uint32_t zc = 0u;
	vm_offset_t memory = 0;

	if (!PE_parse_boot_argn("audio_zerocopy", &zc, sizeof(zc)) || zc == 0u) {
		return;
	}
	if (kmem_alloc(kernel_map, &memory, HAKIOS_AUDIO_RING_TOTAL_BYTES,
	    KMA_DATA_SHARED | KMA_ZERO, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS || memory == 0) {
		audio_tell("hakios-audio: zero-copy ring alloc failed (%u bytes)\n",
		    (unsigned)HAKIOS_AUDIO_RING_TOTAL_BYTES);
		return;
	}
	struct hakios_audio_ring_header *hdr = (struct hakios_audio_ring_header *)(void *)memory;
	uint64_t now = mach_absolute_time();
	hakios_audio_ring_init(hdr, now, HAKIOS_AUDIO_RING_FLAG_ENABLED);
	audio_ring_va = memory;
	__atomic_store_n(&audio_ring, hdr, __ATOMIC_RELEASE);
	__atomic_store_n(&audio_zerocopy_enabled, 1, __ATOMIC_RELEASE);
	wdone_fallback_write(now, 0u, HAKIOS_AUDIO_RING_RATE_HZ, HAKIOS_AUDIO_WDONE_ACTIVE);
	audio_tell("hakios-audio: zero-copy ring ready bytes=%u frames=%u hdr=%u (mach_vm_remap)\n",
	    (unsigned)HAKIOS_AUDIO_RING_TOTAL_BYTES, (unsigned)HAKIOS_AUDIO_RING_FRAMES,
	    (unsigned)HAKIOS_AUDIO_RING_HEADER_BYTES);
}

static int
audio_ioctl(__unused dev_t dev, u_long command, caddr_t data, __unused int flags, struct proc *p)
{
	if (command == HAKIOS_AUDIO_MAP_RING) {
		return audio_map_ring_ioctl((struct hakios_audio_ring_map_req *)(void *)data, p);
	}
	if (command == HAKIOS_AUDIO_GET_WDONE) {
		struct hakios_audio_wdone_anchor *out = (struct hakios_audio_wdone_anchor *)(void *)data;
		struct hakios_audio_ring_header *ring = __atomic_load_n(&audio_ring, __ATOMIC_ACQUIRE);
		if (out == NULL) {
			return EINVAL;
		}
		/* Zero-copy ring check + atomic single-consumer guard works even while unbound. */
	if (ring != NULL && hakios_audio_ring_read_wdone(ring, out)) {
			return 0;
		}
		if (wdone_fallback_read(out)) {
			return 0;
		}
		return EAGAIN;
	}
	if (command == HAKIOS_AUDIO_RING_KICK) {
		struct hakios_audio_ring_header *ring = __atomic_load_n(&audio_ring, __ATOMIC_ACQUIRE);
		hakios_audio_ring_kicker_t cb;
		if (ring == NULL) {
			return ENOTSUP;
		}
		__atomic_fetch_add(&ring->producer_kicks, 1u, __ATOMIC_RELAXED);
		audio_note_activity();
		cb = __atomic_load_n(&g_ring_kicker, __ATOMIC_ACQUIRE);
		if (cb != NULL) {
			cb();
			return 0;
		}
		/* Bounded inline fallback so an unattached kick never stalls RT threads. */
		(void)hakios_audio_ring_drain(CHUNK_FRAMES * 4u);
		return 0;
	}
	if (command == HAKIOS_AUDIO_SET_ROUTE) {
		const uint32_t *route = (const uint32_t *)(const void *)data;
		if (route == NULL) {
			return EINVAL;
		}
		return hakios_audio_set_route(*route);
	}
	if (command == HAKIOS_AUDIO_GET_ROUTE) {
		uint32_t *out = (uint32_t *)(void *)data;
		if (out == NULL) {
			return EINVAL;
		}
		*out = hakios_audio_get_route();
		return 0;
	}
	if (command == HAKIOS_AUDIO_GET_ROUTE_STATUS) {
		struct hakios_audio_route_status *out = (struct hakios_audio_route_status *)(void *)data;
		if (out == NULL) {
			return EINVAL;
		}
		return hakios_audio_get_route_status(out);
	}
	if (command != HAKIOS_AUDIO_SET_VOLUME) {
		return ENOTTY;
	}
	const struct hakios_audio_volume *volume = (const struct hakios_audio_volume *)(const void *)data;
	bool same;

	if (volume == NULL || volume->below > HAKIOS_AUDIO_BELOW_MOST) {
		/* (any process may open the node: a value that wraps the driver's sum would undo the ceiling under it) */
		return EINVAL;
	}
	__atomic_fetch_add(&audio_ioctl_cnt, 1u, __ATOMIC_RELAXED);
	lck_mtx_lock(&audio_lock);
	/* (said when it changes: any process may open the node, and one setting the same level in a loop filled the log) */
	same = volume_generation != 0 && volume_below == volume->below && volume_muted == (volume->muted != 0);
	volume_below = volume->below;
	volume_muted = volume->muted != 0;
	volume_generation++;
	audio_volume_publish_locked();
	lck_mtx_unlock(&audio_lock);
	if (!same) {
		int pid = p != NULL ? proc_pid(p) : -1;
		audio_tell("hakios-audio: the volume: %s%u.%03u dB under the loudest (pid=%d)\n",
		    volume->muted ? "muted; " : "", volume->below / 8,
		    volume->below % 8 * 125, pid);
	}
	return 0;
}

bool
hakios_audio_volume(uint32_t *below, bool *muted, uint32_t *generation)
{
	uint64_t packed = __atomic_load_n(&volume_packed, __ATOMIC_ACQUIRE);
	uint32_t route = __atomic_load_n(&g_audio_route, __ATOMIC_ACQUIRE);
	uint32_t gen = (uint32_t)(packed >> 32);
	uint32_t b = (uint32_t)(packed & 0x7fffffffULL);
	bool m = ((packed >> 31) & 1ULL) != 0ULL;

	if (audio_route_is_bt(route)) {
		/* Digital silence on local CS35L43 DMA slice while Bluetooth owns output; keep 48 kHz WDONE running. */
		m = true;
	} else if (route == HAKIOS_AUDIO_ROUTE_EARPIECE && b < HAKIOS_AUDIO_EARPIECE_MIN_BELOW) {
		/* Enforce -6.0 dB ceiling on top CS35L43 earpiece even in ch=1 or pre-volume modes. */
		b = HAKIOS_AUDIO_EARPIECE_MIN_BELOW;
	}
	if (below != NULL) *below = b;
	if (muted != NULL) *muted = m;
	if (generation != NULL) *generation = gen;
	return gen != 0u || route == HAKIOS_AUDIO_ROUTE_EARPIECE || audio_route_is_bt(route);
}

#define AUDIO_BTN_STEP_EIGHTHS 24u       /* 3.000 dB per hardware button press (16 steps = 48 dB) */
#define AUDIO_BTN_MAX_BELOW    (48u * 8u)

void hakios_audio_button_step(int step_delta, bool toggle_mute);

void
hakios_audio_button_step(int step_delta, bool toggle_mute)
{
	uint32_t cur_below, cur_gen;
	bool cur_muted;
	int clamped = step_delta;

	if (!toggle_mute && clamped == 0) {
		return;
	}
	if (clamped > 16) {
		clamped = 16;
	} else if (clamped < -16) {
		clamped = -16;
	}

	lck_mtx_lock(&audio_lock);
	if (toggle_mute) {
		volume_muted = !volume_muted;
	} else if (clamped > 0) {
		uint32_t mag = (uint32_t)clamped * AUDIO_BTN_STEP_EIGHTHS;
		if (volume_muted) {
			volume_muted = false;
			if (volume_below > AUDIO_BTN_MAX_BELOW) {
				volume_below = AUDIO_BTN_MAX_BELOW;
			}
		} else {
			volume_below = (volume_below > mag) ? (volume_below - mag) : 0u;
		}
	} else {
		uint32_t mag = (uint32_t)(0 - clamped) * AUDIO_BTN_STEP_EIGHTHS;
		if (volume_below >= AUDIO_BTN_MAX_BELOW || volume_below + mag > AUDIO_BTN_MAX_BELOW) {
			volume_below = AUDIO_BTN_MAX_BELOW;
			volume_muted = true;
		} else {
			volume_below += mag;
		}
	}
	volume_generation++;
	audio_volume_publish_locked();
	cur_below = volume_below;
	cur_muted = volume_muted;
	cur_gen = volume_generation;
	lck_mtx_unlock(&audio_lock);

	audio_tell("hakios-audio: button volume: %s%u.%03u dB under the loudest (step=%+d mute=%u gen=%u)\n",
	    cur_muted ? "muted; " : "", cur_below / 8u, (cur_below % 8u) * 125u,
	    clamped, toggle_mute ? 1u : 0u, cur_gen);
}

static const struct cdevsw audio_cdevsw = {
	.d_open = audio_open, .d_close = audio_close, .d_read = eno_rdwrt, .d_write = audio_write,
	.d_ioctl = audio_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

/* /dev/hakios-out (out_mb=N): what has been written into it, after its magic */
static LCK_MTX_DECLARE(out_lock, &audio_lck_grp);
static uint8_t *out_base;
static uint64_t out_size, out_used;

static int
out_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int error = 0;

	lck_mtx_lock(&out_lock);
	while (uio_resid(uio) > 0) {
		user_ssize_t bytes = uio_resid(uio);

		if (out_used >= out_size) {
			error = ENOSPC;
			break;
		}
		if ((uint64_t)bytes > out_size - out_used) {
			bytes = (user_ssize_t)(out_size - out_used);
		}
		if (bytes > (1 << 20)) {
			bytes = 1 << 20;
		}
		error = uiomove((caddr_t)(out_base + out_used), (int)bytes, uio);
		if (error) {
			break;
		}
		out_used += (uint64_t)bytes;
		loader_sound[1] = out_used;
	}
	lck_mtx_unlock(&out_lock);
	return error;
}

static const struct cdevsw out_cdevsw = {
	.d_open = audio_open, .d_close = audio_close, .d_read = eno_rdwrt, .d_write = out_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void
out_init(void)
{
	uint32_t megabytes = 0;
	vm_offset_t memory = 0;
	int major;

	if (!PE_parse_boot_argn("out_mb", &megabytes, sizeof(megabytes)) || megabytes == 0) {
		return;
	}
	if (rec_base != NULL) {
		printf("hakios-out: not with rec_sound: the recording has the loader's slot\n");
		return;
	}
	if (megabytes > 256) {
		megabytes = 256;
	}
	out_size = (uint64_t)megabytes << 20;
	/* one piece of physical memory: the loader sends it over USB as it lies */
	if (kmem_alloc_contig(kernel_map, &memory, out_size, PAGE_MASK, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		printf("hakios-out: no memory for %u MB\n", megabytes);
		return;
	}
	major = cdevsw_add(-1, &out_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600, "hakios-out") == NULL) {
		printf("hakios-out: cannot create the device\n");
		kmem_free(kernel_map, memory, out_size);
		return;
	}
	out_base = (uint8_t *)memory;
	memcpy(out_base, "RWOUT001", 8);
	out_used = 8;
	loader_sound[0] = kvtophys(memory);
	loader_sound[1] = out_used;
	loader_sound[2] = (uint64_t)memory;
	printf("hakios-out: /dev/hakios-out takes %u MB for the bench (\"bench out\") at %#llx\n", megabytes, loader_sound[0]);
}

static void
audio_recording_init(void)
{
	struct rec_header *header;
	uint32_t seconds = 0, fed = 0;
	vm_offset_t memory = 0;
	uint64_t size;

	if (!PE_parse_boot_argn("rec_sound", &seconds, sizeof(seconds)) || seconds == 0) {
		return;
	}
	if (seconds > REC_MAX_SECONDS) {
		seconds = REC_MAX_SECONDS;
	}
	/* the samples, and a block header for every write of ten milliseconds or more */
	size = sizeof(*header) + (uint64_t)seconds * (HAKIOS_AUDIO_RATE * HAKIOS_AUDIO_FRAME + 100 * sizeof(struct rec_block));
	size = round_page(size);
	/* one piece of physical memory: the loader will send it over USB as it lies */
	if (kmem_alloc_contig(kernel_map, &memory, size, PAGE_MASK, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		printf("hakios-audio: no memory for a recording of %u s (%llu MB)\n", seconds, size >> 20);
		return;
	}
	header = (struct rec_header *)memory;
	memcpy(header->magic, "RWSND001", 8);
	header->rate = HAKIOS_AUDIO_RATE;
	header->channels = HAKIOS_AUDIO_CHANNELS;
	rec_size = size;
	rec_used = sizeof(*header);
	rec_frames_max = (uint64_t)seconds * HAKIOS_AUDIO_RATE;
	rec_base = (uint8_t *)memory;
	loader_sound[0] = kvtophys(memory);
	loader_sound[1] = rec_used;
	loader_sound[2] = (uint64_t)memory;
	PE_parse_boot_argn("rec_sound_fed", &fed, sizeof(fed));
	rec_fed = fed != 0;
	fed = 0;
	PE_parse_boot_argn("rec_sound_mic", &fed, sizeof(fed));
	/* (the guard and the microphone each give their sound as it comes: both in one recording would interleave them) */
	rec_mic = fed != 0 && !rec_fed;
	printf("hakios-audio: recording the first %u s of sound%s%s, into %llu MB at %#llx\n", seconds,
	    rec_fed ? " as the speakers' guard lets it through" : rec_mic ? " the microphone hears (in both channels)" : "",
	    rec_fed && fed != 0 ? " (not the microphone's: rec_sound_fed=1 comes first)" : "", size >> 20, loader_sound[0]);
}

static int
sysctl_audio_log SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[160];
	size_t n = 0;
	int error;

	if (req->newptr == USER_ADDR_NULL || req->newlen == 0) {
		if (req->oldptr == USER_ADDR_NULL) {
			return 0;
		}
		char latest[160];
		lck_mtx_lock(&audio_log_lock);
		if (audio_u_count > 0u) {
			uint32_t last = (audio_u_count - 1u) % AUDIO_U_RING_CAP;
			strlcpy(latest, audio_u_ring[last], sizeof(latest));
		} else {
			latest[0] = '\0';
		}
		lck_mtx_unlock(&audio_log_lock);
		return SYSCTL_OUT(req, latest, strlen(latest) + 1);
	}
	n = req->newlen;
	if (n >= sizeof(buf)) {
		n = sizeof(buf) - 1;
	}
	error = SYSCTL_IN(req, buf, n);
	if (error != 0) {
		return error;
	}
	buf[n] = '\0';
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)buf[i];
		if (c == '\0' || c == '\n' || c == '\r') {
			buf[i] = '\0';
			break;
		}
		if (c < 0x20 || c > 0x7e) {
			buf[i] = '?';
		}
	}
	proc_t cp = current_proc();
	char comm[MAXCOMLEN + 1];
	int pid = cp != NULL ? proc_pid(cp) : -1;
	comm[0] = '\0';
	if (cp != NULL) {
		proc_name(pid, comm, (int)sizeof(comm));
	}
	lck_mtx_lock(&audio_log_lock);
	uint32_t slot = audio_u_count % AUDIO_U_RING_CAP;
	strlcpy(audio_u_ring[slot], buf, sizeof(audio_u_ring[slot]));
	__atomic_store_n(&audio_u_count, audio_u_count + 1u, __ATOMIC_RELAXED);
	lck_mtx_unlock(&audio_log_lock);
	audio_tell("hakios-audio-u: %s[%d]: %s\n", comm[0] != '\0' ? comm : "?", pid, buf);
	return 0;
}

/*
 * _kern is declared with SYSCTL_EXTENSIBLE_NODE (OID_MUTABLE_ANCHOR -> writable
 * sysctl__kern_children_mutable in __DATA,__bss), whereas _kern_hakios is a
 * plain SYSCTL_NODE in read-only __DATA_CONST; calling sysctl_register_oid()
 * under _kern_hakios after machine_lockdown() faults on __DATA_CONST write.
 */
static int
sysctl_audio_route SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val = (int)hakios_audio_get_route();
	int error = sysctl_handle_int(oidp, &val, 0, req);
	if (error != 0 || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	return hakios_audio_set_route((uint32_t)val);
}

static int
sysctl_audio_pm_active SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val = hakios_audio_pm_is_active();
	return SYSCTL_OUT(req, &val, sizeof(val));
}

SYSCTL_DECL(_kern);
SYSCTL_OID_MANUAL(_kern, OID_AUTO, hakios_audio_sink_ready,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &audio_sink_ready, 0, sysctl_handle_int, "I",
    "1 when an audio sink (e.g. venice-adsp) is attached");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, hakios_audio_zerocopy,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &audio_zerocopy_enabled, 0, sysctl_handle_int, "I",
    "1 when zero-copy shared ring (audio_zerocopy=1) is enabled");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, hakios_audio_route,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_audio_route, "I",
    "0=speaker (0x40+0x41), 1=top earpiece (0x40), 2=bt_a2dp, 3=bt_hfp");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, hakios_audio_bt_route,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_bt_route_opt_in, 0, sysctl_handle_int, "I",
    "1 when Bluetooth virtual route handoff (audio_bt_route=1) is enabled");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, hakios_audio_route_epoch,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_route_epoch, 0, sysctl_handle_int, "I",
    "monotonic audio route transition / fallback epoch counter");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, hakios_audio_pm_active,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_audio_pm_active, "I",
    "1 when audio pipeline/ring/grace window is active");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, hakios_audio_pm_standby,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    &g_pm_in_standby, 0, sysctl_handle_int, "I",
    "1 when CS35L43 audio hardware is in PM low-power standby");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, hakios_audio_log,
    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_audio_log, "A", "write userland audio diagnostic line to loader_log");

void
hakios_audio_init(void)
{
	uint32_t expected = 0u;
	uint32_t bt_opt = 0u;
	if (!__atomic_compare_exchange_n(&audio_init_done, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return;
	}
	lck_mtx_init(&audio_log_lock, &audio_lck_grp, LCK_ATTR_NULL);
	lck_mtx_init(&pm_ops_lock, &audio_lck_grp, LCK_ATTR_NULL);
	lck_mtx_init(&bt_ops_lock, &audio_lck_grp, LCK_ATTR_NULL);
	lck_mtx_init(&route_lock, &audio_lck_grp, LCK_ATTR_NULL);
	if (PE_parse_boot_argn("audio_bt_route", &bt_opt, sizeof(bt_opt)) && bt_opt != 0u) {
		__atomic_store_n(&g_bt_route_opt_in, 1, __ATOMIC_RELEASE);
	} else {
		__atomic_store_n(&g_bt_route_opt_in, 0, __ATOMIC_RELEASE);
	}
	int major = cdevsw_add(-1, &audio_cdevsw);
	struct sysctl_oid *kern_first = SLIST_FIRST(&sysctl__kern_children);
	if (kern_first != NULL && kern_first->oid_number == OID_MUTABLE_ANCHOR) {
		sysctl_register_oid(&sysctl__kern_hakios_audio_sink_ready);
		sysctl_register_oid(&sysctl__kern_hakios_audio_zerocopy);
		sysctl_register_oid(&sysctl__kern_hakios_audio_route);
		sysctl_register_oid(&sysctl__kern_hakios_audio_bt_route);
		sysctl_register_oid(&sysctl__kern_hakios_audio_route_epoch);
		sysctl_register_oid(&sysctl__kern_hakios_audio_pm_active);
		sysctl_register_oid(&sysctl__kern_hakios_audio_pm_standby);
		sysctl_register_oid(&sysctl__kern_hakios_audio_log);
	} else {
		audio_tell("hakios-audio: kern sysctl not extensible, skipping sysctl register\n");
	}
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-audio") == NULL) {
		audio_tell("hakios-audio: cannot create the device\n");
		return;
	}
	audio_tell("hakios-audio: /dev/hakios-audio ready (major=%d v=10)\n", major);
	report_call = thread_call_allocate(audio_report, NULL);
	audio_ring_init();
	audio_pm_register_coordinator_once();
	audio_recording_init();
	out_init();
}
