/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v253 pure helpers:
 *   1. WBM_REL0 DST SRNG threshold (+0x74) and available words (+0x0c) helpers
 *      verified against qca_cld3_fig_v2.ko hal_fig_attach / hal_srng_dst_*.
 *   2. Pure recognized-code-index ExIPC caller extractor anchored on Q6-SRAM
 *      Copy 2 (never Copy 1 at bp + 0x308). Emits only fig242_code() indices
 *      and small category integers — zero raw addresses, registers, SRAM bytes,
 *      or strings.
 */
#ifndef VENICE_FIG_P253_H
#define VENICE_FIG_P253_H

#include "venice_fig_p252.h"

#define V253_SRNG_DST_AVAIL_WORDS  0x0cu
#define V253_SRNG_DST_PTR_THRESH   0x74u
#define V253_WBM_REL0_PTR_THRESH   ((8u << 16) | 1u)

#define V253_Q6_SRAM_VA            0x01400000u
#define V253_Q6_SRAM_MAX_SZ        0x004a8000u
#define V253_EXIPC_MSG_OFF         0x00011d40u
#define V253_R23_DELTA             0x000004b0u
#define V253_HT_DELTA              0x00001440u
#define V253_HT_BYTES              0x000009f0u

static inline uint32_t
v253_dst_ptr_thresh_word(uint16_t timer, uint8_t batch)
{
	return (((uint32_t)timer) << 16) | ((uint32_t)batch & 0x3fu);
}

static inline uint32_t
v253_dst_avail_words(uint32_t reg0c)
{
	return reg0c >> 16;
}

struct fig253_callers {
	uint32_t anchor;
	uint32_t bva_cat;
	uint32_t lr_code;
	uint32_t n_callers;
	uint32_t callers[6];
	uint32_t n_ht;
	uint32_t ht[6];
};

static inline void
v253_push_code(uint32_t arr[6], uint32_t *cnt, uint32_t code)
{
	if (!code || !cnt || *cnt >= 6u) {
		return;
	}
	for (uint32_t i = 0u; i < *cnt; i++) {
		if (arr[i] == code) {
			return;
		}
	}
	arr[(*cnt)++] = code;
}

static inline struct fig253_callers
fig253_extract_callers(const uint8_t *bp, size_t size,
    struct fig252_exipc ex252)
{
	struct fig253_callers out = {0};
	const size_t min_start = 0x308u + V253_EXIPC_MSG_OFF;
	const size_t tail_need = V253_HT_DELTA + V253_HT_BYTES;
	if (!bp || ex252.ok != 1u || size < min_start + tail_need) {
		return out;
	}
	size_t max_off = size - tail_need;
	size_t match_off = 0u;
	size_t r23_off = 0u;
	size_t sram_off = 0u;
	size_t ht_off = 0u;
	for (size_t off = min_start; off <= max_off; off++) {
		if (bp[off] != 'E' || bp[off + 1u] != 'x' ||
		    bp[off + 2u] != 'I' || bp[off + 3u] != 'P' ||
		    bp[off + 4u] != 'C') {
			continue;
		}
		if (!fig242_at(bp, size, off, "exipc: exception recieved")) {
			continue;
		}
		struct fig252_exipc m =
		    fig252_parse_exipc(bp + off, 80u, FIG242_EXCEPTION);
		if (m.ok != 1u || m.tid != ex252.tid ||
		    m.inst != ex252.inst || m.cause != ex252.cause) {
			continue;
		}
		size_t cand_r23 = off - V253_R23_DELTA;
		if (v212_u32(bp + cand_r23 + 0x0cu) != ex252.inst) {
			continue;
		}
		match_off = off;
		r23_off = cand_r23;
		sram_off = off - V253_EXIPC_MSG_OFF;
		ht_off = off + V253_HT_DELTA;
		out.anchor = 1u;
		break;
	}
	if (!out.anchor || match_off < min_start) {
		return out;
	}

	size_t avail_sram = size - sram_off;
	if (avail_sram > V253_Q6_SRAM_MAX_SZ) {
		avail_sram = V253_Q6_SRAM_MAX_SZ;
	}
	uint32_t sp = v212_u32(bp + r23_off + 0x00u);
	uint32_t fp = v212_u32(bp + r23_off + 0x04u);
	uint32_t lr = v212_u32(bp + r23_off + 0x08u);
	uint32_t badva = v212_u32(bp + r23_off + 0x44u);

	out.lr_code = fig242_code(lr);
	v253_push_code(out.callers, &out.n_callers, out.lr_code);
	out.bva_cat = (badva == 0u) ? 0u :
	    (badva < 0x1000u) ? 1u :
	    (fig242_code(badva) != 0u) ? 2u : 3u;

	uint32_t cur_fp = fp;
	for (unsigned depth = 0u; depth < 6u; depth++) {
		if (cur_fp < V253_Q6_SRAM_VA || (cur_fp & 7u) != 0u ||
		    avail_sram < 8u ||
		    (size_t)(cur_fp - V253_Q6_SRAM_VA) > avail_sram - 8u) {
			break;
		}
		size_t f_off = sram_off + (size_t)(cur_fp - V253_Q6_SRAM_VA);
		uint32_t next_fp = v212_u32(bp + f_off);
		uint32_t saved_lr = v212_u32(bp + f_off + 4u);
		v253_push_code(out.callers, &out.n_callers,
		    fig242_code(saved_lr));
		if (next_fp <= cur_fp || (next_fp - cur_fp) > 0x4000u) {
			break;
		}
		cur_fp = next_fp;
	}

	if (avail_sram >= 212u && sp >= V253_Q6_SRAM_VA + 16u &&
	    (sp & 3u) == 0u &&
	    (size_t)(sp - V253_Q6_SRAM_VA) <= avail_sram - 196u) {
		size_t st_base =
		    sram_off + (size_t)(sp - 16u - V253_Q6_SRAM_VA);
		for (size_t k = 0u; k <= 208u; k += 4u) {
			v253_push_code(out.callers, &out.n_callers,
			    fig242_code(v212_u32(bp + st_base + k)));
		}
	}

	for (size_t k = 0u; k + 4u <= V253_HT_BYTES; k += 4u) {
		v253_push_code(out.ht, &out.n_ht,
		    fig242_code(v212_u32(bp + ht_off + k)));
	}
	return out;
}

#endif /* VENICE_FIG_P253_H */
