// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Fast I/O configuration & low-RAM Device-GRE bounce window sizing for
 * SM8950 (Venice / M261DB) strictly read-only UFSHCI 5.0 driver.
 */
#ifndef HAKIOS_UFS5_FASTIO_H
#define HAKIOS_UFS5_FASTIO_H

#include "ufs5_hc.h"
#include "ufs5_regs.h"
#include <stdbool.h>
#include <stdint.h>

#define UFS5_LOW_DMA_BYTES           0x40000u
#define UFS5_LOW_WS_OFF              0x00000u
#define UFS5_LOW_WS_BYTES            0x08000u  /* 32 KiB: UTRL + UCD0..UCD7 + scratch */
#define UFS5_LOW_BOUNCE_OFF          0x08000u
#define UFS5_LOW_BOUNCE_BYTES        0x10000u  /* 16 blocks (ufs5_fast=0 legacy) */
#define UFS5_LOW_BOUNCE_FAST_BYTES   0x20000u  /* 32 blocks / 128 KiB (ufs5_fast=1) */
#define UFS5_HIGH_BOUNCE_BYTES       0x10000u  /* 16 blocks / 64 KiB cached High-RAM */
#define UFS5_HIGH_BOUNCE_FAST_BYTES  0x80000u  /* 128 blocks / 512 KiB cached High-RAM (slot 0) */
#define UFS5_SLOT_BOUNCE_BYTES       0x20000u  /* 32 blocks / 128 KiB cached High-RAM (slots 1..7) */
#define UFS5_NOLOW_BOUNCE_BYTES      UFS5_BLOCK_BYTES /* Minimal fallback if multi-page bounce alloc fails */

#define UFS5_FAST_WARMUP_CMDS        32u
#define UFS5_FAST_POLL_SPINS         256u
#define UFS5_FAST_POLL_STEP_US       1u

_Static_assert(UFS5_LOW_WS_OFF + UFS5_LOW_WS_BYTES <= UFS5_LOW_BOUNCE_OFF,
    "low DMA workspace must not overlap bounce window");
_Static_assert((UFS5_LOW_BOUNCE_OFF + UFS5_LOW_BOUNCE_FAST_BYTES) <= UFS5_LOW_DMA_BYTES,
    "fast low DMA bounce window must fit inside 256 KiB ufs5_low_pa allocation");
_Static_assert((UFS5_LOW_BOUNCE_FAST_BYTES % UFS5_BLOCK_BYTES) == 0u,
    "fast low DMA bounce bytes must be a multiple of UFS5_BLOCK_BYTES");
_Static_assert((UFS5_LOW_BOUNCE_BYTES % UFS5_BLOCK_BYTES) == 0u,
    "legacy low DMA bounce bytes must be a multiple of UFS5_BLOCK_BYTES");
_Static_assert((UFS5_HIGH_BOUNCE_FAST_BYTES % UFS5_BLOCK_BYTES) == 0u,
    "fast high-RAM bounce bytes must be a multiple of UFS5_BLOCK_BYTES");
_Static_assert((UFS5_SLOT_BOUNCE_BYTES % UFS5_BLOCK_BYTES) == 0u,
    "per-slot high-RAM bounce bytes must be a multiple of UFS5_BLOCK_BYTES");
_Static_assert((UFS5_HIGH_BOUNCE_BYTES % UFS5_BLOCK_BYTES) == 0u,
    "high-RAM bounce bytes must be a multiple of UFS5_BLOCK_BYTES");

static inline uint32_t
ufs5_fastio_bounce_bytes(bool using_low_dma, bool fast_mode)
{
	if (!using_low_dma) {
		return fast_mode ? UFS5_HIGH_BOUNCE_FAST_BYTES : UFS5_HIGH_BOUNCE_BYTES;
	}
	return fast_mode ? UFS5_LOW_BOUNCE_FAST_BYTES : UFS5_LOW_BOUNCE_BYTES;
}

static inline uint32_t
ufs5_fastio_bounce_blocks(bool using_low_dma, bool fast_mode)
{
	return ufs5_fastio_bounce_bytes(using_low_dma, fast_mode) / UFS5_BLOCK_BYTES;
}

static inline int
ufs5_fastio_slice_segs(const struct ufs5_dma_seg *src_segs, size_t src_nsegs,
    size_t want_bytes, struct ufs5_dma_seg *dst_segs, size_t dst_cap, size_t *out_nsegs)
{
	size_t rem = want_bytes;
	size_t count = 0u;

	if (src_segs == NULL || src_nsegs == 0u || want_bytes == 0u ||
	    dst_segs == NULL || dst_cap == 0u || out_nsegs == NULL) {
		return -22; /* -EINVAL */
	}
	for (size_t i = 0u; i < src_nsegs && rem > 0u; i++) {
		size_t take;

		if (src_segs[i].len == 0u || count >= dst_cap) {
			return -22;
		}
		take = (src_segs[i].len < rem) ? src_segs[i].len : rem;
		dst_segs[count].va = src_segs[i].va;
		dst_segs[count].pa = src_segs[i].pa;
		dst_segs[count].len = (uint32_t)take;
		count++;
		rem -= take;
	}
	if (rem != 0u) {
		return -22;
	}
	*out_nsegs = count;
	return 0;
}

#endif /* HAKIOS_UFS5_FASTIO_H */
