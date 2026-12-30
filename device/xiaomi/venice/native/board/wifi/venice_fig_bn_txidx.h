/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 only. STA, one active non-MLO peer, under resident lock.
 * No association, authorization, firmware, or security state is changed.
 * Keep an ephemeral hardware index only; no logging or address copies.
 */
#ifndef VENICE_FIG_BN_TXIDX_H
#define VENICE_FIG_BN_TXIDX_H

#include "venice_fig_p201.h"
#include "venice_fig_p212.h"

struct venice_bn_txidx {
	uint16_t peer;
	uint8_t vdev;
	uint8_t index;
	bool valid;
};

static inline void
venice_bn_txidx_reset(struct venice_bn_txidx *s)
{
	if (s) *s = (struct venice_bn_txidx){0};
}

static inline void
venice_bn_txidx_observe(struct venice_bn_txidx *s, const uint8_t *frame,
    size_t received, size_t capacity, uint8_t htt_ep, bool selected,
    uint32_t vdev, const uint8_t *selected_bss)
{
	if (!s) return;
	if (!selected || vdev >= 6u || !selected_bss) {
		venice_bn_txidx_reset(s);
		return;
	}
	if (!frame || !htt_ep || received < 12u || received > capacity ||
	    frame[0] != htt_ep) return;
	size_t n = venice_p201_r16_le(frame + 2u);
	bool has_tail = (frame[1] & 2u) != 0u;
	size_t tail = has_tail ? frame[4] : 0u;
	if (n > received - 8u || (has_tail && tail < 4u) || n < tail + 4u) return;
	n -= tail;
	const uint8_t *m = frame + 8u;
	uint8_t type = m[0];
	if (vdev != m[1]) return;
	uint16_t peer = venice_p201_r16_le(m + 2u);
	bool same = s->valid && s->peer == peer && s->vdev == m[1];
	/* The stock 0x1f branch is peer UNMAP, despite the v206 label. */
	if (type == 0x04u || type == 0x1fu) {
		if (same) venice_bn_txidx_reset(s);
		return;
	}
	if (type != 0x03u && type != 0x1eu && type != 0x2bu) return;
	if (n < 12u || !v212_match(true, vdev, selected_bss, m[1], m + 4u)) {
		if (same) venice_bn_txidx_reset(s);
		return;
	}
	/* A matching map replaces earlier information. Only 0x2b with a
	 * valid field and a complete word5 conveys an index here. */
	venice_bn_txidx_reset(s);
	if (type != 0x2bu || n < 24u || peer == UINT16_MAX) return;
	uint32_t attr = venice_p201_r32_le(m + 16u);
	if (!(attr & (1u << 19)) || (attr & (1u << 16))) return;
	s->peer = peer;
	s->vdev = m[1];
	s->index = (uint8_t)(venice_p201_r32_le(m + 20u) >> 16);
	s->valid = true;
}

static inline void
venice_bn_txidx_apply(const struct venice_bn_txidx *s, uint8_t *desc,
    bool peer_live, uint32_t vdev)
{
	if (!s || !desc || !peer_live || !s->valid || vdev != s->vdev ||
	    ((venice_p201_r32_le(desc + 8u) >> 7) & 0xffu) != vdev) return;
	/* v234 has no per-packet classify override and initializes this byte
	 * to zero. Preserve a future explicit nonzero packet override. */
	if (!desc[16]) desc[16] = s->index;
}
#endif
