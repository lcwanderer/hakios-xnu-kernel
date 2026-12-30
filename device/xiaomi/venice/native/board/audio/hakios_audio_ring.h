/* SPDX-License-Identifier: APSL-2.0 */
/*
 * hakios_audio_ring.h: Zero-copy shared memory PCM ring + ADSP WDONE 48.000 kHz
 * hardware clock anchor ABI shared between:
 *   - drivers/xnu-venice-p2-audio-v6 (kernel /dev/hakios-audio)
 *   - drivers/venice-coreaudio-hal-v3 (userland HakiosAudio.driver)
 *
 * NOTE ON XNU 12377 CHAR-DEVICE MMAP:
 *   POSIX mmap() on a VCHR /dev/<name> node ALWAYS returns ENODEV in XNU 12377:
 *     - bsd/kern/kern_mman.c:606-610 rejects vp->v_type == VCHR with ENODEV
 *     - bsd/miscfs/specfs/spec_vnops.c:151 binds vnop_mmap to err_mmap
 *   cdevsw.d_mmap is an unused legacy BSD slot.
 *
 *   Therefore, zero-copy kernel<->userland sharing uses an explicit Mach VM
 *   shared-memory mapping via ioctl(HAKIOS_AUDIO_MAP_RING), backed by
 *   kmem_alloc(kernel_map, ..., KMA_DATA_SHARED | KMA_ZERO, ...) +
 *   vm_map_remap(current_map(), ..., kernel_map, ..., copy=FALSE).
 *   When boot-arg audio_zerocopy=0 (default) or the ioctl fails, the HAL
 *   transparently falls back to write().
 */
#ifndef _HAKIOS_AUDIO_RING_H_
#define _HAKIOS_AUDIO_RING_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if !defined(HAKIOS_AUDIO_RING_NO_IOCTL)
#include <sys/ioccom.h>
#endif

#define HAKIOS_AUDIO_RING_MAGIC        0x48415231u  /* "HAR1" */
#define HAKIOS_AUDIO_RING_VERSION      1u
#define HAKIOS_AUDIO_RING_RATE_HZ      48000u
#define HAKIOS_AUDIO_RING_CHANNELS     2u
#define HAKIOS_AUDIO_RING_FRAME_BYTES  4u           /* stereo 16-bit LE */
#define HAKIOS_AUDIO_RING_HEADER_BYTES 16384u       /* 1x 16 KiB page (4x 4 KiB pages) */
#define HAKIOS_AUDIO_RING_FRAMES       16384u       /* power of 2 = 341.33 ms @ 48 kHz */
#define HAKIOS_AUDIO_RING_MASK         (HAKIOS_AUDIO_RING_FRAMES - 1u)
#define HAKIOS_AUDIO_RING_PCM_BYTES    (HAKIOS_AUDIO_RING_FRAMES * HAKIOS_AUDIO_RING_FRAME_BYTES) /* 65536 */
#define HAKIOS_AUDIO_RING_TOTAL_BYTES  (HAKIOS_AUDIO_RING_HEADER_BYTES + HAKIOS_AUDIO_RING_PCM_BYTES) /* 81920 */
#define HAKIOS_AUDIO_WDONE_PERIOD_DEF  480u         /* 10.000 ms @ 48 kHz */

/* Ring header flags */
#define HAKIOS_AUDIO_RING_FLAG_ENABLED (1u << 0)    /* audio_zerocopy=1 active */

/* WDONE anchor flags */
#define HAKIOS_AUDIO_WDONE_HW_VALID    (1u << 0)    /* real ADSP WDONE counter received */
#define HAKIOS_AUDIO_WDONE_ACTIVE      (1u << 1)    /* clock stream active */

struct hakios_audio_wdone_anchor {
	uint64_t mach_time;             /* mach_absolute_time() at WDONE completion */
	uint64_t adsp_frame_count;      /* cumulative 48 kHz frames completed by ADSP */
	uint32_t sample_rate_hz;        /* nominal/measured rate (48000) */
	uint32_t flags;                 /* HAKIOS_AUDIO_WDONE_* */
	uint32_t period_frames;         /* ADSP DMA period (480 frames = 10 ms) */
	uint32_t reserved;
};
_Static_assert(sizeof(struct hakios_audio_wdone_anchor) == 32u, "wdone anchor ABI must be 32 bytes");

struct hakios_audio_ring_map_req {
	uint64_t user_addr;             /* OUT: shared mapping VA in caller's task */
	uint64_t total_bytes;           /* OUT: HAKIOS_AUDIO_RING_TOTAL_BYTES */
	uint32_t ring_frames;           /* OUT: HAKIOS_AUDIO_RING_FRAMES */
	uint32_t header_bytes;          /* OUT: HAKIOS_AUDIO_RING_HEADER_BYTES */
	uint32_t sample_rate_hz;        /* OUT: HAKIOS_AUDIO_RING_RATE_HZ */
	uint32_t flags;                 /* OUT: HAKIOS_AUDIO_RING_FLAG_* */
};
_Static_assert(sizeof(struct hakios_audio_ring_map_req) == 32u, "ring map req ABI must be 32 bytes");

#if !defined(HAKIOS_AUDIO_RING_NO_IOCTL)
#define HAKIOS_AUDIO_MAP_RING   _IOWR('r', 2, struct hakios_audio_ring_map_req)
#define HAKIOS_AUDIO_GET_WDONE  _IOR('r', 3, struct hakios_audio_wdone_anchor)
#define HAKIOS_AUDIO_RING_KICK  _IO('r', 4)
#define HAKIOS_AUDIO_SET_ROUTE        _IOW('r', 5, uint32_t)
#define HAKIOS_AUDIO_GET_ROUTE        _IOR('r', 6, uint32_t)
#define HAKIOS_AUDIO_GET_ROUTE_STATUS _IOR('r', 7, struct hakios_audio_route_status)
#endif

#define HAKIOS_AUDIO_ROUTE_SPEAKER   0u  /* 'ispk': dual CS35L43 stereo 0x40 (L) + 0x41 (R) */
#define HAKIOS_AUDIO_ROUTE_EARPIECE  1u  /* 'rcvr': top CS35L43 receiver 0x40 mono (0x41 off) */
#define HAKIOS_AUDIO_ROUTE_BT_A2DP   2u  /* 'ba2p': Bluetooth A2DP stereo 48 kHz output-only */
#define HAKIOS_AUDIO_ROUTE_BT_HFP    3u  /* 'bhfp': Bluetooth HFP duplex voice route */
#define HAKIOS_AUDIO_ROUTE_COUNT     4u

/* Top CS35L43 earpiece safety ceiling: -6.0 dB (48 eighth-dB, Q15 <= 16384). */
#define HAKIOS_AUDIO_EARPIECE_MIN_BELOW  48u
#define HAKIOS_AUDIO_EARPIECE_Q15_MAX    16384u

/* Bluetooth virtual route capability & status flags. */
#define HAKIOS_AUDIO_BT_CAP_A2DP         (1u << 0) /* A2DP sink connected */
#define HAKIOS_AUDIO_BT_CAP_HFP          (1u << 1) /* HFP duplex SCO connected */
#define HAKIOS_AUDIO_BT_CAP_OPT_IN       (1u << 2) /* boot-arg audio_bt_route=1 */

#define HAKIOS_AUDIO_ROUTE_FLAG_FALLBACK   (1u << 0) /* last change was BT disconnect fallback */
#define HAKIOS_AUDIO_ROUTE_FLAG_EARP_SAFE  (1u << 1) /* earpiece -6.0 dB ceiling active */
#define HAKIOS_AUDIO_ROUTE_FLAG_BT_STBY    (1u << 2) /* local CS35L43 placed in standby for BT */

struct hakios_audio_route_status {
	uint32_t active_route;          /* HAKIOS_AUDIO_ROUTE_* */
	uint32_t fallback_route;        /* SPEAKER (0) or EARPIECE (1) */
	uint32_t bt_caps;               /* HAKIOS_AUDIO_BT_CAP_* */
	uint32_t route_epoch;           /* monotonic counter on each route commit / fallback */
	uint32_t flags;                 /* HAKIOS_AUDIO_ROUTE_FLAG_* */
	uint32_t bt_sample_rate;        /* 0 local, 48000 A2DP, 16000/8000 HFP */
	uint32_t last_err;              /* 0 or positive errno of last failed/fallback transition */
	uint32_t reserved;
};
_Static_assert(sizeof(struct hakios_audio_route_status) == 32u, "route status ABI must be 32 bytes");

/*
 * Lock-free SPSC TX microphone capture ring helpers aligned 1:1 with
 * /dev/hakios-mic (venice_adsp_tx.h): 48 kHz mono S16_LE, 16384 frames (341.33 ms).
 * Zero raw PCM logging; resynchronizes cleanly if producer/consumer indices corrupt.
 */
#define HAKIOS_AUDIO_MIC_RATE_HZ       48000u
#define HAKIOS_AUDIO_MIC_CHANNELS      1u
#define HAKIOS_AUDIO_MIC_FRAME_BYTES   2u
#define HAKIOS_AUDIO_MIC_PERIOD_FRAMES 480u         /* 10.000 ms @ 48 kHz mono */
#define HAKIOS_AUDIO_MIC_RING_FRAMES   16384u       /* power of 2 = 341.33 ms */
#define HAKIOS_AUDIO_MIC_RING_MASK     (HAKIOS_AUDIO_MIC_RING_FRAMES - 1u)
_Static_assert((HAKIOS_AUDIO_MIC_RING_FRAMES & HAKIOS_AUDIO_MIC_RING_MASK) == 0u,
    "mic ring frame count must be a power of 2");

struct hakios_audio_mic_ring {
	uint32_t sample_rate_hz;
	uint32_t channels;
	uint32_t frame_bytes;
	uint32_t ring_frames;
	_Alignas(64) uint64_t write_head;
	_Alignas(64) uint64_t read_tail;
	uint32_t reader_busy;
	uint32_t paused;
	_Alignas(64) uint64_t frames_in;
	uint64_t frames_out;
	uint64_t dropped_frames;
	int16_t pcm[HAKIOS_AUDIO_MIC_RING_FRAMES];
};

static inline uint32_t
hakios_audio_route_gain_cap_q15(uint32_t route, uint32_t q15)
{
	if (route == HAKIOS_AUDIO_ROUTE_EARPIECE && q15 > HAKIOS_AUDIO_EARPIECE_Q15_MAX) {
		return HAKIOS_AUDIO_EARPIECE_Q15_MAX;
	}
	return q15;
}

static inline void
hakios_audio_mic_ring_init(struct hakios_audio_mic_ring *mr)
{
	if (mr == NULL) {
		return;
	}
	memset(mr, 0, sizeof(*mr));
	mr->sample_rate_hz = HAKIOS_AUDIO_MIC_RATE_HZ;
	mr->channels = HAKIOS_AUDIO_MIC_CHANNELS;
	mr->frame_bytes = HAKIOS_AUDIO_MIC_FRAME_BYTES;
	mr->ring_frames = HAKIOS_AUDIO_MIC_RING_FRAMES;
}

static inline void
hakios_audio_mic_ring_set_paused(struct hakios_audio_mic_ring *mr, bool paused)
{
	if (mr == NULL) {
		return;
	}
	__atomic_store_n(&mr->paused, paused ? 1u : 0u, __ATOMIC_RELEASE);
}

static inline uint32_t
hakios_audio_mic_ring_write(struct hakios_audio_mic_ring *mr, const int16_t *src, uint32_t frames)
{
	if (mr == NULL || src == NULL || frames == 0u ||
	    __atomic_load_n(&mr->paused, __ATOMIC_ACQUIRE) != 0u) {
		return 0u;
	}
	uint64_t head = __atomic_load_n(&mr->write_head, __ATOMIC_RELAXED);
	uint64_t tail = __atomic_load_n(&mr->read_tail, __ATOMIC_ACQUIRE);
	uint64_t used = head - tail;
	if (used >= HAKIOS_AUDIO_MIC_RING_FRAMES) {
		__atomic_fetch_add(&mr->dropped_frames, frames, __ATOMIC_RELAXED);
		return 0u;
	}
	uint32_t space = (uint32_t)(HAKIOS_AUDIO_MIC_RING_FRAMES - used);
	uint32_t take = frames < space ? frames : space;
	uint32_t drop = frames - take;
	uint32_t idx = (uint32_t)(head & HAKIOS_AUDIO_MIC_RING_MASK);
	uint32_t first = HAKIOS_AUDIO_MIC_RING_FRAMES - idx;
	if (first > take) {
		first = take;
	}
	memcpy(mr->pcm + idx, src, (size_t)first * sizeof(int16_t));
	if (take > first) {
		memcpy(mr->pcm, src + first, (size_t)(take - first) * sizeof(int16_t));
	}
	__atomic_store_n(&mr->write_head, head + take, __ATOMIC_RELEASE);
	__atomic_fetch_add(&mr->frames_in, take, __ATOMIC_RELAXED);
	if (drop > 0u) {
		__atomic_fetch_add(&mr->dropped_frames, drop, __ATOMIC_RELAXED);
	}
	return take;
}

static inline uint32_t
hakios_audio_mic_ring_read(struct hakios_audio_mic_ring *mr, int16_t *dst, uint32_t max_frames)
{
	uint32_t expected = 0u;
	if (mr == NULL || dst == NULL || max_frames == 0u ||
	    __atomic_load_n(&mr->paused, __ATOMIC_ACQUIRE) != 0u) {
		return 0u;
	}
	if (!__atomic_compare_exchange_n(&mr->reader_busy, &expected, 1u, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return 0u;
	}
	uint64_t tail = __atomic_load_n(&mr->read_tail, __ATOMIC_RELAXED);
	uint64_t head = __atomic_load_n(&mr->write_head, __ATOMIC_ACQUIRE);
	uint64_t avail = head - tail;
	if (avail == 0u) {
		__atomic_store_n(&mr->reader_busy, 0u, __ATOMIC_RELEASE);
		return 0u;
	}
	if (avail > HAKIOS_AUDIO_MIC_RING_FRAMES) {
		__atomic_store_n(&mr->read_tail, head, __ATOMIC_RELEASE);
		__atomic_fetch_add(&mr->dropped_frames, HAKIOS_AUDIO_MIC_RING_FRAMES, __ATOMIC_RELAXED);
		__atomic_store_n(&mr->reader_busy, 0u, __ATOMIC_RELEASE);
		return 0u;
	}
	uint32_t take = avail < (uint64_t)max_frames ? (uint32_t)avail : max_frames;
	uint32_t idx = (uint32_t)(tail & HAKIOS_AUDIO_MIC_RING_MASK);
	uint32_t first = HAKIOS_AUDIO_MIC_RING_FRAMES - idx;
	if (first > take) {
		first = take;
	}
	memcpy(dst, mr->pcm + idx, (size_t)first * sizeof(int16_t));
	if (take > first) {
		memcpy(dst + first, mr->pcm, (size_t)(take - first) * sizeof(int16_t));
	}
	__atomic_store_n(&mr->read_tail, tail + take, __ATOMIC_RELEASE);
	__atomic_fetch_add(&mr->frames_out, take, __ATOMIC_RELAXED);
	__atomic_store_n(&mr->reader_busy, 0u, __ATOMIC_RELEASE);
	return take;
}

static inline void
hakios_audio_mic_ring_reset(struct hakios_audio_mic_ring *mr)
{
	if (mr == NULL) {
		return;
	}
	uint64_t head = __atomic_load_n(&mr->write_head, __ATOMIC_ACQUIRE);
	__atomic_store_n(&mr->read_tail, head, __ATOMIC_RELEASE);
}

/*
 * Cache-line separated shared ring header occupying exactly 16384 bytes
 * (followed immediately by ring_frames * 4 bytes of stereo int16_t PCM).
 */
struct hakios_audio_ring_header {
	uint32_t magic;
	uint32_t version;
	uint32_t header_bytes;
	uint32_t sample_rate_hz;
	uint32_t channels;
	uint32_t frame_bytes;
	uint32_t ring_frames;
	uint32_t total_bytes;
	uint32_t flags;
	uint32_t reserved0;
	uint64_t epoch_seed;            /* changes only on ring reset / HW anchor transition */

	/* Producer cache line (HAL userland thread) */
	_Alignas(64) uint64_t write_head;

	/* Consumer cache line (kernel / ADSP sink thread) */
	_Alignas(64) uint64_t read_tail;

	/* Lock-free seqlock WDONE clock anchor cache line (kernel writer, HAL reader) */
	_Alignas(64) uint64_t wdone_seq; /* odd = write in progress, even = stable */
	uint64_t wdone_mach_time;
	uint64_t wdone_adsp_frame_count;
	uint32_t wdone_sample_rate_hz;
	uint32_t wdone_flags;
	uint32_t wdone_period_frames;
	uint32_t wdone_reserved;

	/* Telemetry cache line */
	_Alignas(64) uint64_t dropped_frames;
	uint64_t submitted_frames;
	uint64_t producer_kicks;
	uint64_t consumer_drains;

	uint8_t pad[HAKIOS_AUDIO_RING_HEADER_BYTES - 320u];
};
_Static_assert(sizeof(struct hakios_audio_ring_header) == HAKIOS_AUDIO_RING_HEADER_BYTES,
    "ring header must be exactly 16384 bytes");
_Static_assert((HAKIOS_AUDIO_RING_FRAMES & HAKIOS_AUDIO_RING_MASK) == 0u,
    "ring frame count must be a power of 2");

static inline int16_t *
hakios_audio_ring_pcm(struct hakios_audio_ring_header *hdr)
{
	return (int16_t *)(void *)((uint8_t *)(void *)hdr + HAKIOS_AUDIO_RING_HEADER_BYTES);
}

static inline const int16_t *
hakios_audio_ring_pcm_const(const struct hakios_audio_ring_header *hdr)
{
	return (const int16_t *)(const void *)((const uint8_t *)(const void *)hdr + HAKIOS_AUDIO_RING_HEADER_BYTES);
}

static inline void
hakios_audio_ring_init(struct hakios_audio_ring_header *hdr, uint64_t initial_mach_time, uint32_t flags)
{
	memset(hdr, 0, sizeof(*hdr));
	hdr->magic = HAKIOS_AUDIO_RING_MAGIC;
	hdr->version = HAKIOS_AUDIO_RING_VERSION;
	hdr->header_bytes = HAKIOS_AUDIO_RING_HEADER_BYTES;
	hdr->sample_rate_hz = HAKIOS_AUDIO_RING_RATE_HZ;
	hdr->channels = HAKIOS_AUDIO_RING_CHANNELS;
	hdr->frame_bytes = HAKIOS_AUDIO_RING_FRAME_BYTES;
	hdr->ring_frames = HAKIOS_AUDIO_RING_FRAMES;
	hdr->total_bytes = HAKIOS_AUDIO_RING_TOTAL_BYTES;
	hdr->flags = flags;
	hdr->epoch_seed = initial_mach_time != 0u ? initial_mach_time : 1u;
	hdr->wdone_mach_time = initial_mach_time;
	hdr->wdone_adsp_frame_count = 0u;
	hdr->wdone_sample_rate_hz = HAKIOS_AUDIO_RING_RATE_HZ;
	hdr->wdone_flags = HAKIOS_AUDIO_WDONE_ACTIVE;
	hdr->wdone_period_frames = HAKIOS_AUDIO_WDONE_PERIOD_DEF;
	__atomic_store_n(&hdr->wdone_seq, 0u, __ATOMIC_RELEASE);
}

/*
 * Lock-free single-producer write into shared PCM ring.
 * Never blocks; writes as many whole stereo frames as fit and drops any excess.
 * Returns number of frames actually written.
 */
static inline uint32_t
hakios_audio_ring_write(struct hakios_audio_ring_header *hdr, const int16_t *src, uint32_t frames)
{
	if (hdr == NULL || src == NULL || frames == 0u) {
		return 0u;
	}
	uint64_t head = __atomic_load_n(&hdr->write_head, __ATOMIC_RELAXED);
	uint64_t tail = __atomic_load_n(&hdr->read_tail, __ATOMIC_ACQUIRE);
	uint64_t used = head - tail;
	if (used >= HAKIOS_AUDIO_RING_FRAMES) {
		__atomic_fetch_add(&hdr->dropped_frames, frames, __ATOMIC_RELAXED);
		return 0u;
	}
	uint32_t space = (uint32_t)(HAKIOS_AUDIO_RING_FRAMES - used);
	uint32_t take = frames < space ? frames : space;
	uint32_t drop = frames - take;

	int16_t *pcm = hakios_audio_ring_pcm(hdr);
	uint32_t idx = (uint32_t)(head & HAKIOS_AUDIO_RING_MASK);
	uint32_t first = HAKIOS_AUDIO_RING_FRAMES - idx;
	if (first > take) {
		first = take;
	}
	memcpy(pcm + (size_t)idx * HAKIOS_AUDIO_RING_CHANNELS,
	    src, (size_t)first * HAKIOS_AUDIO_RING_FRAME_BYTES);
	if (take > first) {
		uint32_t second = take - first;
		memcpy(pcm,
		    src + (size_t)first * HAKIOS_AUDIO_RING_CHANNELS,
		    (size_t)second * HAKIOS_AUDIO_RING_FRAME_BYTES);
	}
	__atomic_store_n(&hdr->write_head, head + take, __ATOMIC_RELEASE);
	if (drop > 0u) {
		__atomic_fetch_add(&hdr->dropped_frames, drop, __ATOMIC_RELAXED);
	}
	return take;
}

/*
 * Lock-free single-consumer read from shared PCM ring.
 * Returns number of whole stereo frames copied into dst.
 */
static inline uint32_t
hakios_audio_ring_read(struct hakios_audio_ring_header *hdr, int16_t *dst, uint32_t max_frames)
{
	if (hdr == NULL || dst == NULL || max_frames == 0u) {
		return 0u;
	}
	uint64_t tail = __atomic_load_n(&hdr->read_tail, __ATOMIC_RELAXED);
	uint64_t head = __atomic_load_n(&hdr->write_head, __ATOMIC_ACQUIRE);
	uint64_t avail = head - tail;
	if (avail == 0u) {
		return 0u;
	}
	if (avail > HAKIOS_AUDIO_RING_FRAMES) {
		/* Corrupt/wrapped producer/consumer indices: resynchronize safely without reading stale PCM. */
		__atomic_store_n(&hdr->read_tail, head, __ATOMIC_RELEASE);
		__atomic_fetch_add(&hdr->dropped_frames, HAKIOS_AUDIO_RING_FRAMES, __ATOMIC_RELAXED);
		return 0u;
	}
	uint32_t take = avail < (uint64_t)max_frames ? (uint32_t)avail : max_frames;

	const int16_t *pcm = hakios_audio_ring_pcm_const(hdr);
	uint32_t idx = (uint32_t)(tail & HAKIOS_AUDIO_RING_MASK);
	uint32_t first = HAKIOS_AUDIO_RING_FRAMES - idx;
	if (first > take) {
		first = take;
	}
	memcpy(dst,
	    pcm + (size_t)idx * HAKIOS_AUDIO_RING_CHANNELS,
	    (size_t)first * HAKIOS_AUDIO_RING_FRAME_BYTES);
	if (take > first) {
		uint32_t second = take - first;
		memcpy(dst + (size_t)first * HAKIOS_AUDIO_RING_CHANNELS,
		    pcm, (size_t)second * HAKIOS_AUDIO_RING_FRAME_BYTES);
	}
	__atomic_store_n(&hdr->read_tail, tail + take, __ATOMIC_RELEASE);
	__atomic_fetch_add(&hdr->submitted_frames, take, __ATOMIC_RELAXED);
	return take;
}

/*
 * Publish a new ADSP WDONE clock anchor using a lock-free seqlock.
 * Called by kernel ADSP WDONE path (single writer).
 */
static inline void
hakios_audio_ring_publish_wdone(struct hakios_audio_ring_header *hdr,
    uint64_t mach_time, uint64_t adsp_frame_count, uint32_t sample_rate_hz,
    uint32_t period_frames, uint32_t flags)
{
	if (hdr == NULL) {
		return;
	}
	uint32_t rate = sample_rate_hz != 0u ? sample_rate_hz : HAKIOS_AUDIO_RING_RATE_HZ;
	uint32_t period = period_frames != 0u ? period_frames : HAKIOS_AUDIO_WDONE_PERIOD_DEF;
	uint64_t seq = __atomic_load_n(&hdr->wdone_seq, __ATOMIC_RELAXED);
	__atomic_store_n(&hdr->wdone_seq, seq + 1u, __ATOMIC_RELEASE);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	hdr->wdone_mach_time = mach_time;
	hdr->wdone_adsp_frame_count = adsp_frame_count;
	hdr->wdone_sample_rate_hz = rate;
	hdr->wdone_flags = flags;
	hdr->wdone_period_frames = period;
	hdr->wdone_reserved = 0u;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_store_n(&hdr->wdone_seq, seq + 2u, __ATOMIC_RELEASE);
}

/*
 * Lock-free seqlock reader for the ADSP WDONE clock anchor.
 * Returns true if a consistent snapshot was read within 64 retries.
 */
static inline bool
hakios_audio_ring_read_wdone(const struct hakios_audio_ring_header *hdr,
    struct hakios_audio_wdone_anchor *out)
{
	if (hdr == NULL || out == NULL) {
		return false;
	}
	for (unsigned retry = 0u; retry < 64u; retry++) {
		uint64_t s1 = __atomic_load_n(&hdr->wdone_seq, __ATOMIC_ACQUIRE);
		if (s1 & 1u) {
			continue;
		}
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		struct hakios_audio_wdone_anchor snap;
		snap.mach_time = hdr->wdone_mach_time;
		snap.adsp_frame_count = hdr->wdone_adsp_frame_count;
		snap.sample_rate_hz = hdr->wdone_sample_rate_hz;
		snap.flags = hdr->wdone_flags;
		snap.period_frames = hdr->wdone_period_frames;
		snap.reserved = hdr->wdone_reserved;
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		uint64_t s2 = __atomic_load_n(&hdr->wdone_seq, __ATOMIC_ACQUIRE);
		if (s1 == s2) {
			*out = snap;
			return true;
		}
	}
	return false;
}

/*
 * Pure integer 128-bit GetZeroTimeStamp calculation anchored on ADSP WDONE
 * (mach_time, adsp_frame_count, sample_rate_hz=48000).
 *
 * Eliminates floating-point rounding and soft-clock drift:
 *   ticks_per_frame = (1_000_000_000 * tb_denom) / (tb_numer * sample_rate_hz)
 *   frame_now       = anchor_frames + floor((now - anchor_mach) * tb_numer * rate / (1e9 * tb_denom))
 *   z_frames        = (frame_now / period_frames) * period_frames
 *   z_host_time     = anchor_mach +/- exact_ticks(|z_frames - anchor_frames|)
 *
 * Returns false on invalid parameters.
 */
static inline bool
hakios_audio_ring_zero_timestamp(
    const struct hakios_audio_wdone_anchor *anchor,
    uint64_t now_ticks,
    uint32_t tb_numer,
    uint32_t tb_denom,
    uint64_t timestamp_period_frames,
    uint64_t min_sample_frames,
    uint64_t *out_sample_frames,
    uint64_t *out_host_time)
{
	if (anchor == NULL || out_sample_frames == NULL || out_host_time == NULL ||
	    tb_numer == 0u || tb_denom == 0u || timestamp_period_frames == 0u) {
		return false;
	}
	uint64_t rate = anchor->sample_rate_hz != 0u ? (uint64_t)anchor->sample_rate_hz : (uint64_t)HAKIOS_AUDIO_RING_RATE_HZ;
	__uint128_t f_num = (__uint128_t)tb_numer * rate;             /* frames numerator */
	__uint128_t f_den = (__uint128_t)1000000000ull * tb_denom;    /* frames denominator */
	if (f_num == 0u || f_den == 0u) {
		return false;
	}

	uint64_t elapsed_ticks = now_ticks > anchor->mach_time ? (now_ticks - anchor->mach_time) : 0u;
	uint64_t elapsed_frames = (uint64_t)(((__uint128_t)elapsed_ticks * f_num) / f_den);
	uint64_t frame_now = anchor->adsp_frame_count + elapsed_frames;
	uint64_t z_frames = (frame_now / timestamp_period_frames) * timestamp_period_frames;
	if (z_frames < min_sample_frames) {
		z_frames = min_sample_frames;
	}

	uint64_t z_host;
	if (z_frames >= anchor->adsp_frame_count) {
		uint64_t df = z_frames - anchor->adsp_frame_count;
		uint64_t dt = (uint64_t)(((__uint128_t)df * f_den) / f_num);
		z_host = anchor->mach_time + dt;
	} else {
		uint64_t df = anchor->adsp_frame_count - z_frames;
		uint64_t dt = (uint64_t)(((__uint128_t)df * f_den) / f_num);
		z_host = anchor->mach_time > dt ? (anchor->mach_time - dt) : 0u;
	}

	*out_sample_frames = z_frames;
	*out_host_time = z_host;
	return true;
}

#endif /* _HAKIOS_AUDIO_RING_H_ */
