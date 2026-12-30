/* SPDX-License-Identifier: APSL-2.0 */
/*
 * minisurf_sync_abi.h: Shared lock-free write-sequence ABI for MiniIOSurface v5,
 * MiniIOMobileFramebuffer (mfb-swap38), BoardGPU, and userland Metal (SA18).
 *
 * Layout inside the mapped shared page (PAGE_SIZE = 16384 on arm64e Darwin):
 *   0x00 .. 0xb7 : struct minisurf_shared (184 bytes, UNCHANGED vs v4)
 *   0xb8 .. 0xbf : 8 bytes zero padding (aligns sync block to 64-byte line)
 *   0xc0 .. 0xff : struct minisurf_sync (64 bytes, 1 cache line)
 *   0x100 .. 0x3ff : reserved zeroed space
 *   0x400 ..     : struct minisurf_aux (UNCHANGED vs v4)
 *
 * Backward compatibility:
 *   - sizeof(struct minisurf_shared) remains 0xb8.
 *   - Old userland (v41 or earlier) never writes offset 0xc0..0xff, so
 *     pendingWriteSeq == submittedWriteSeq == 0 -> safe 0 us fast path.
 *   - Surfaces created by older kernels without MINISURF_SYNC_MAGIC ("SYN5")
 *     are treated as having no pending in-flight writes (zero crash).
 */
#ifndef _MINISURF_SYNC_ABI_H
#define _MINISURF_SYNC_ABI_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MINISURF_SYNC_OFFSET                0xc0u
#define MINISURF_SYNC_SIZE                  0x40u
#define MINISURF_SYNC_MAGIC                 0x53594e35u  /* "SYN5" */
#define MINISURF_SYNC_VERSION               1u

/* Flag bits in struct minisurf_sync::flags */
#define MINISURF_SYNC_FLAG_PRODUCER_ACTIVE  (1u << 0)    /* userland wrote pendingWriteSeq */
#define MINISURF_SYNC_FLAG_SUBMITTED_BY_DRV (1u << 1)    /* kernel driver called minisurf_note_submitted */
#define MINISURF_SYNC_FLAG_TRAP11_ACTIVE    (1u << 2)    /* Trap 11 bumped pendingWriteSeq */

struct minisurf_sync {
	uint32_t magic;                 /* 0xc0: MINISURF_SYNC_MAGIC ("SYN5") */
	uint32_t version;               /* 0xc4: MINISURF_SYNC_VERSION (1) */
	uint32_t pendingWriteSeq;       /* 0xc8: atomic u32, bumped BEFORE enqueueing async commit */
	uint32_t submittedWriteSeq;     /* 0xcc: atomic u32, bumped when BoardGPU::submit accepts write */
	uint32_t lastSubmitFence;       /* 0xd0: atomic u32, mirrors MiniIOSurface::drawn */
	uint32_t flags;                 /* 0xd4: atomic u32, MINISURF_SYNC_FLAG_* */
	uint64_t pendingWriteSeq64;     /* 0xd8: optional atomic u64 pending sequence (0 if unused) */
	uint64_t submittedWriteSeq64;   /* 0xe0: optional atomic u64 submitted sequence (0 if unused) */
	uint64_t lastPendingTime;       /* 0xe8: optional timestamp (diagnostics) */
	uint64_t lastSubmitTime;        /* 0xf0: optional timestamp (diagnostics) */
	uint64_t reserved_f8;           /* 0xf8: zero padding to 64-byte cache line boundary */
};

#if defined(__cplusplus)
static_assert(offsetof(struct minisurf_sync, magic) == 0x00, "magic offset");
static_assert(offsetof(struct minisurf_sync, version) == 0x04, "version offset");
static_assert(offsetof(struct minisurf_sync, pendingWriteSeq) == 0x08, "pendingWriteSeq offset");
static_assert(offsetof(struct minisurf_sync, submittedWriteSeq) == 0x0c, "submittedWriteSeq offset");
static_assert(offsetof(struct minisurf_sync, lastSubmitFence) == 0x10, "lastSubmitFence offset");
static_assert(offsetof(struct minisurf_sync, flags) == 0x14, "flags offset");
static_assert(offsetof(struct minisurf_sync, pendingWriteSeq64) == 0x18, "pendingWriteSeq64 offset");
static_assert(offsetof(struct minisurf_sync, submittedWriteSeq64) == 0x20, "submittedWriteSeq64 offset");
static_assert(offsetof(struct minisurf_sync, lastPendingTime) == 0x28, "lastPendingTime offset");
static_assert(offsetof(struct minisurf_sync, lastSubmitTime) == 0x30, "lastSubmitTime offset");
static_assert(offsetof(struct minisurf_sync, reserved_f8) == 0x38, "reserved_f8 offset");
static_assert(sizeof(struct minisurf_sync) == MINISURF_SYNC_SIZE, "minisurf_sync size");
static_assert(MINISURF_SYNC_OFFSET + sizeof(struct minisurf_sync) <= 0x400u, "must precede minisurf_aux");
#else
_Static_assert(offsetof(struct minisurf_sync, magic) == 0x00, "magic offset");
_Static_assert(offsetof(struct minisurf_sync, version) == 0x04, "version offset");
_Static_assert(offsetof(struct minisurf_sync, pendingWriteSeq) == 0x08, "pendingWriteSeq offset");
_Static_assert(offsetof(struct minisurf_sync, submittedWriteSeq) == 0x0c, "submittedWriteSeq offset");
_Static_assert(offsetof(struct minisurf_sync, lastSubmitFence) == 0x10, "lastSubmitFence offset");
_Static_assert(offsetof(struct minisurf_sync, flags) == 0x14, "flags offset");
_Static_assert(offsetof(struct minisurf_sync, pendingWriteSeq64) == 0x18, "pendingWriteSeq64 offset");
_Static_assert(offsetof(struct minisurf_sync, submittedWriteSeq64) == 0x20, "submittedWriteSeq64 offset");
_Static_assert(offsetof(struct minisurf_sync, lastPendingTime) == 0x28, "lastPendingTime offset");
_Static_assert(offsetof(struct minisurf_sync, lastSubmitTime) == 0x30, "lastSubmitTime offset");
_Static_assert(offsetof(struct minisurf_sync, reserved_f8) == 0x38, "reserved_f8 offset");
_Static_assert(sizeof(struct minisurf_sync) == MINISURF_SYNC_SIZE, "minisurf_sync size");
_Static_assert(MINISURF_SYNC_OFFSET + sizeof(struct minisurf_sync) <= 0x400u, "must precede minisurf_aux");
#endif

/* UB-free modular wrap-around comparison: true iff a is strictly ahead of b. */
static inline bool
minisurf_seq32_after(uint32_t a, uint32_t b)
{
	uint32_t diff = a - b;
	return diff != 0u && diff < 0x80000000u;
}

static inline bool
minisurf_seq64_after(uint64_t a, uint64_t b)
{
	uint64_t diff = a - b;
	return diff != 0ull && diff < 0x8000000000000000ull;
}

static inline struct minisurf_sync *
minisurf_sync_from_shared(void * sharedPage)
{
	if (sharedPage == NULL) {
		return NULL;
	}
	return (struct minisurf_sync *)(void *)((uint8_t *)sharedPage + MINISURF_SYNC_OFFSET);
}

static inline bool
minisurf_sync_valid(const struct minisurf_sync * sync)
{
	if (sync == NULL) {
		return false;
	}
	return __atomic_load_n(&sync->magic, __ATOMIC_ACQUIRE) == MINISURF_SYNC_MAGIC &&
	       __atomic_load_n(&sync->version, __ATOMIC_ACQUIRE) == MINISURF_SYNC_VERSION;
}

/* Kernel-side init on surface creation (after shared page is zeroed). */
static inline void
minisurf_sync_init_kernel(struct minisurf_sync * sync)
{
	if (sync == NULL) {
		return;
	}
	__atomic_store_n(&sync->pendingWriteSeq, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->submittedWriteSeq, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->lastSubmitFence, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->flags, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->pendingWriteSeq64, 0ull, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->submittedWriteSeq64, 0ull, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->lastPendingTime, 0ull, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->lastSubmitTime, 0ull, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->reserved_f8, 0ull, __ATOMIC_RELAXED);
	__atomic_store_n(&sync->version, MINISURF_SYNC_VERSION, __ATOMIC_RELEASE);
	__atomic_store_n(&sync->magic, MINISURF_SYNC_MAGIC, __ATOMIC_RELEASE);
}

/*
 * Lock-free userland producer helper (SA18 ArcturusEngineCA.m):
 * Call immediately in -[ArcturusCommandBuffer commit] BEFORE enqueueing on recq.
 * Returns the sequence token assigned to this commit (pass to submit/note_submitted).
 */
static inline uint32_t
minisurf_sync_begin_write_user(void * sharedPage)
{
	struct minisurf_sync * sync = minisurf_sync_from_shared(sharedPage);
	if (!minisurf_sync_valid(sync)) {
		return 0u;
	}
	__atomic_fetch_or(&sync->flags, MINISURF_SYNC_FLAG_PRODUCER_ACTIVE, __ATOMIC_RELAXED);
	return __atomic_add_fetch(&sync->pendingWriteSeq, 1u, __ATOMIC_RELEASE);
}

#ifdef __cplusplus
}
#endif

#endif /* _MINISURF_SYNC_ABI_H */
