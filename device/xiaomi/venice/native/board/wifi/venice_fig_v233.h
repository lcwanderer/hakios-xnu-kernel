/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v233 RXDMA_DST / RXDMA_DST1 (and REO buf_type==1)
 * rx_msdu_link (256 B) indirect descriptor traversal, 802.3/LLC/SNAP & RAW
 * decap, rx_pkt_tlvs recycle zeroing, and SW2WBM_RELEASE link-desc return.
 *
 * Verified against stock qca_cld3_fig_v2.ko disassembly & R1428 live klog:
 *   - dp_rxdma_err_process @ 0x412800:
 *       ent[0x00..0x07] = rx_mpdu_link_desc_addr_info (bm_id=1 WBM_IDLE_LINK)
 *       ent[0x20] & 0x3 = rxdma_push_reason (0=ERR_DETECTED, 1=ROUTING, 2=FLUSH)
 *       when push_reason==0: (ent[0x18] >> 2) & 0x1f = rxdma_error_code
 *   - hal_get_link_desc_size_fig @ 0x45ba10 = 256 B
 *   - hal_rx_link_desc_msdu0_ptr_fig @ 0x45ba68 = +0x10 (15 * 16 B = 240 B)
 *   - hal_rx_msdu_desc_info_get_ptr_fig @ 0x45ba58 = +0x08 (msdu_len=[16:3])
 *   - hal_rx_msdu_list_get @ 0x40e5b0: next_link at +0x04..+0x0b
 *   - hal_rx_msdu_link_desc_set_be @ 0x4493ac: SW2WBM_RELEASE dw2 = 0x0cu
 *   - R1428 WBMIDLE: nd=256 hp=512 tp=352, JRXW flags=0x120, J231-TX d1=96/96/8.
 *
 * Pure inline header: freestanding (<stdbool.h>, <stddef.h>, <stdint.h> +
 * pure headers venice_fig_p201.h / venice_fig_p209.h), zero MMIO, zero sleep,
 * zero libc, zero float/SIMD, zero secrets.
 */
#ifndef VENICE_FIG_V233_H
#define VENICE_FIG_V233_H

#include "venice_fig_p201.h"
#include "venice_fig_p209.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_V233_LINK_DESC_NEXT_OFF     0x04u
#define VENICE_V233_LINK_DESC_MSDU0_OFF    0x10u
#define VENICE_V233_LINK_DESC_MSDU_STRIDE  0x10u
#define VENICE_V233_LINK_DESC_MAX_MSDUS    15u
#define VENICE_V233_LINK_DESC_CHAIN_MAX    4u
#define VENICE_V233_SW2WBM_LINK_REL_DW2    0x0cu

#define VENICE_V233_DECAP_8023_LLC_SNAP    3u

#define VENICE_V233_J233_FMT \
	"VENICE-WIFI6-J233-LD: ent=%u pr=%u ec=%u ld=%u/%u ms=%u ok=%u err=%u dec=%u l3p=%u ml=%u et=0x%x dr=%u ret=%u\n"

typedef void (*venice_v233_inval_fn)(void *ctx, void *va, size_t len);
typedef void (*venice_v233_flush_fn)(void *ctx, const void *va, size_t len);
typedef void (*venice_v233_barrier_fn)(void *ctx);

struct venice_jdiag233_ld {
	uint32_t ent_cnt;
	uint32_t last_pr;
	uint32_t last_ec;
	uint32_t ld_ok;
	uint32_t ld_bad;
	uint32_t msdu_cnt;
	uint32_t ok_cnt;
	uint32_t err_cnt;
	uint32_t last_dec;
	uint32_t last_l3p;
	uint32_t last_ml;
	uint32_t last_et;
	uint32_t dr_cnt;
	uint32_t ret_cnt;
	bool     armed;
};

static inline void
venice_v233_sat_inc(uint32_t *c)
{
	if (c && *c < 0xffffffffu) (*c)++;
}

static inline uint32_t
venice_v233_clamp(uint32_t v, uint32_t hi)
{
	return v < hi ? v : hi;
}

static inline void
venice_jdiag233_reset_for_vdev(struct venice_jdiag233_ld *st)
{
	if (!st) return;
	venice_p201_zero(st, (uint32_t)sizeof(*st));
}

static inline void
venice_jdiag233_arm(struct venice_jdiag233_ld *st)
{
	if (!st) return;
	uint32_t kept_dr = st->dr_cnt;
	venice_jdiag233_reset_for_vdev(st);
	st->dr_cnt = kept_dr;
	st->armed = true;
}

static inline bool
venice_v233_is_link_desc_addr(uint32_t dw1)
{
	return ((dw1 >> 8) & 0xfu) == VENICE_P209_WBM_IDLE_BM_ID;
}

static inline bool
venice_v233_link_desc_offset(uint32_t dw0, uint32_t dw1, uint64_t tx_iova,
    uint32_t *out_off)
{
	if (out_off) *out_off = 0u;
	if (!venice_v233_is_link_desc_addr(dw1)) return false;
	uint64_t ld_iova = (uint64_t)dw0 | (((uint64_t)(dw1 & 0xffu)) << 32);
	uint64_t base = tx_iova + (uint64_t)VENICE_P209_OFF_LINK_DESCS;
	uint64_t span = (uint64_t)VENICE_P209_WBM_IDLE_NDESC *
	    (uint64_t)VENICE_P209_LINK_DESC_BYTES;
	if (ld_iova < base) return false;
	uint64_t rel = ld_iova - base;
	if (rel >= span || (rel % (uint64_t)VENICE_P209_LINK_DESC_BYTES) != 0ULL) {
		return false;
	}
	if (out_off) *out_off = VENICE_P209_OFF_LINK_DESCS + (uint32_t)rel;
	return true;
}

static inline bool
venice_v233_is_llc_snap_rfc1042(const uint8_t *p)
{
	return p[0] == 0xaau && p[1] == 0xaau && p[2] == 0x03u &&
	    p[3] == 0x00u && p[4] == 0x00u && p[5] == 0x00u;
}

static inline int
venice_v233_decap_msdu(uint8_t decap_fmt, const uint8_t *pkt, uint32_t pkt_len,
    uint8_t *out_eth, uint32_t out_cap, uint32_t *out_eth_len)
{
	if (out_eth_len) *out_eth_len = 0u;
	if (!pkt || !out_eth) return -22;

	if (decap_fmt == VENICE_P201_DECAP_ETHERNET_8023) {
		if (pkt_len >= 22u &&
		    venice_p201_r16_be(pkt + 12u) <= 1500u &&
		    venice_v233_is_llc_snap_rfc1042(pkt + 14u)) {
			uint32_t pay_len = pkt_len - 22u;
			uint32_t eth_len = 14u + pay_len;
			if (eth_len < VENICE_P201_ETH_MIN ||
			    eth_len > VENICE_P201_ETH_MAX || eth_len > out_cap) {
				return -22;
			}
			venice_p201_copy(out_eth + 0u, pkt + 0u, 6u);
			venice_p201_copy(out_eth + 6u, pkt + 6u, 6u);
			out_eth[12] = pkt[20];
			out_eth[13] = pkt[21];
			if (pay_len > 0u) venice_p201_copy(out_eth + 14u, pkt + 22u, pay_len);
			if (out_eth_len) *out_eth_len = eth_len;
			return 0;
		}
		return venice_p201_decap_to_8023(VENICE_P201_DECAP_ETHERNET_8023,
		    pkt, pkt_len, out_eth, out_cap, out_eth_len);
	}

	if (decap_fmt == VENICE_V233_DECAP_8023_LLC_SNAP) {
		if (pkt_len < 22u || !venice_v233_is_llc_snap_rfc1042(pkt + 14u)) {
			return -22;
		}
		uint32_t pay_len = pkt_len - 22u;
		uint32_t eth_len = 14u + pay_len;
		if (eth_len < VENICE_P201_ETH_MIN ||
		    eth_len > VENICE_P201_ETH_MAX || eth_len > out_cap) {
			return -22;
		}
		venice_p201_copy(out_eth + 0u, pkt + 0u, 6u);
		venice_p201_copy(out_eth + 6u, pkt + 6u, 6u);
		out_eth[12] = pkt[20];
		out_eth[13] = pkt[21];
		if (pay_len > 0u) venice_p201_copy(out_eth + 14u, pkt + 22u, pay_len);
		if (out_eth_len) *out_eth_len = eth_len;
		return 0;
	}

	if (decap_fmt == VENICE_P201_DECAP_RAW ||
	    decap_fmt == VENICE_P201_DECAP_NATIVE_WIFI) {
		uint32_t eth_len = 0u;
		int rc = venice_p201_decap_to_8023(decap_fmt, pkt, pkt_len,
		    out_eth, out_cap, &eth_len);
		if (rc != 0) return rc;
		if (decap_fmt == VENICE_P201_DECAP_RAW && eth_len >= 18u &&
		    venice_p201_r16_be(out_eth + 12u) != VENICE_P201_ETH_EAPOL) {
			eth_len -= 4u;
		}
		if (out_eth_len) *out_eth_len = eth_len;
		return 0;
	}
	return -22;
}

static inline bool
venice_v233_sw2wbm_push(uint8_t *tx_va, uint32_t tx_sz, uint32_t *hp_dw_io,
    uint32_t ld_dw0, uint32_t ld_dw1)
{
	if (!tx_va || !hp_dw_io) return false;
	uint32_t ring_bytes = VENICE_P209_SW2WBM_NENT * (VENICE_P209_SW2WBM_ESZ_DW * 4u);
	if (tx_sz < VENICE_P209_OFF_SW2WBM_RING + ring_bytes) return false;
	uint32_t hp_dw = *hp_dw_io;
	if (hp_dw >= VENICE_P209_SW2WBM_WORDS ||
	    (hp_dw % VENICE_P209_SW2WBM_ESZ_DW) != 0u) {
		return false;
	}
	uint8_t *ent = tx_va + VENICE_P209_OFF_SW2WBM_RING +
	    (hp_dw / VENICE_P209_SW2WBM_ESZ_DW) * (VENICE_P209_SW2WBM_ESZ_DW * 4u);
	venice_p201_w32_le(ent + 0x00u, ld_dw0);
	venice_p201_w32_le(ent + 0x04u, ld_dw1);
	venice_p201_w32_le(ent + 0x08u, VENICE_V233_SW2WBM_LINK_REL_DW2);
	venice_p201_w32_le(ent + 0x0cu, 0u);
	*hp_dw_io = (hp_dw + VENICE_P209_SW2WBM_ESZ_DW) % VENICE_P209_SW2WBM_WORDS;
	return true;
}

static inline int
venice_v233_deliver_rx_buf_slot(uint8_t *rx_va, uint32_t rx_sz, uint64_t rx_iova,
    uint8_t buf_rings, uint8_t expected_rbm,
    uint32_t m_dw0, uint32_t m_dw1, uint16_t m_msdu_len, bool allow_eapol,
    uint8_t scratch_eth[VENICE_P201_ETH_MAX],
    venice_p201_rx_sink_fn sink, void *sink_ctx,
    struct venice_jdiag233_ld *stats,
    venice_v233_flush_fn flush_fn, void *cache_ctx,
    bool *out_replenished)
{
	if (out_replenished) *out_replenished = false;
	if (!rx_va || rx_sz < 0x40000u || !scratch_eth ||
	    buf_rings == 0u || buf_rings > 3u) {
		if (stats) venice_v233_sat_inc(&stats->err_cnt);
		return -22;
	}
	uint32_t cookie = (m_dw1 >> 12) & 0xfffffu;
	uint8_t rbm = (uint8_t)((m_dw1 >> 8) & 0xfu);
	uint8_t ring_idx = (uint8_t)((cookie >> 16) & 0x3u);
	uint32_t slot1 = cookie & 0xffffu;
	if ((cookie >> 18) != 0u || ring_idx >= buf_rings ||
	    rbm != (expected_rbm & 0xfu) || slot1 == 0u || slot1 > 32u) {
		(void)m_dw0;
		if (stats) venice_v233_sat_inc(&stats->err_cnt);
		return -22;
	}
	uint32_t ring_off = 0u, hp_off = 0u, bufs_off = 0u;
	if (!venice_p201_ring_offsets(ring_idx, &ring_off, &hp_off, &bufs_off)) {
		if (stats) venice_v233_sat_inc(&stats->err_cnt);
		return -22;
	}
	uint32_t buf_pos = bufs_off + (slot1 - 1u) * 2048u;
	if (buf_pos + 2048u > rx_sz) {
		if (stats) venice_v233_sat_inc(&stats->err_cnt);
		return -22;
	}
	uint8_t *slot_va = rx_va + buf_pos;
	uint8_t mac_id = (buf_rings >= 3u) ? (ring_idx == 2u ? 1u : 0u) : ring_idx;
	bool done = venice_p201_rx_tlv_msdu_done(slot_va);
	uint8_t l3_pad = venice_p201_rx_tlv_l3_pad(slot_va);
	uint8_t decap_fmt = venice_p201_rx_tlv_decap_fmt(slot_va);
	uint16_t msdu_len = m_msdu_len != 0u ? m_msdu_len : venice_p201_rx_tlv_msdu_len(slot_va);

	if (stats) {
		venice_v233_sat_inc(&stats->msdu_cnt);
		stats->last_dec = (uint32_t)decap_fmt;
		stats->last_l3p = (uint32_t)l3_pad;
		stats->last_ml = (uint32_t)msdu_len;
	}

	int rc = 0;
	if (!done) {
		rc = -5;
	} else {
		uint32_t pkt_off = VENICE_P201_RX_PKT_TLVS_BYTES + (uint32_t)l3_pad;
		if (msdu_len == 0u || pkt_off + (uint32_t)msdu_len > 2048u) {
			rc = -22;
		} else {
			uint32_t eth_len = 0u;
			rc = venice_v233_decap_msdu(decap_fmt, slot_va + pkt_off,
			    (uint32_t)msdu_len, scratch_eth, VENICE_P201_ETH_MAX, &eth_len);
			if (rc == 0 && eth_len >= VENICE_P201_ETH_MIN && stats) {
				stats->last_et = (uint32_t)venice_p201_r16_be(scratch_eth + 12u);
			}
			if (rc == 0 && !venice_p201_eth_allowed(scratch_eth, eth_len, allow_eapol)) {
				rc = -22;
			}
			if (rc == 0 && sink) {
				sink(sink_ctx, mac_id, ring_idx, scratch_eth, eth_len);
			}
		}
	}

	venice_p201_zero(slot_va, VENICE_P201_RX_PKT_TLVS_BYTES);
	if (flush_fn) flush_fn(cache_ctx, slot_va, VENICE_P201_RX_PKT_TLVS_BYTES);
	bool rep = venice_p201_replenish_rx_buf(rx_va, rx_sz, rx_iova,
	    ring_idx, slot1, cookie, expected_rbm);
	if (out_replenished) *out_replenished = rep;
	if (!rep && rc == 0) rc = -22;
	if (stats) {
		if (rc == 0) venice_v233_sat_inc(&stats->ok_cnt);
		else venice_v233_sat_inc(&stats->err_cnt);
	}
	return rc;
}

static inline void
venice_v233_deliver_link_desc_chain(
    uint8_t *rx_va, uint32_t rx_sz, uint64_t rx_iova, uint8_t buf_rings, uint8_t expected_rbm,
    uint8_t *tx_va, uint32_t tx_sz, uint64_t tx_iova, uint32_t *sw2wbm_hp_dw_io,
    uint32_t start_dw0, uint32_t start_dw1, bool allow_eapol,
    uint8_t scratch_eth[VENICE_P201_ETH_MAX],
    venice_p201_rx_sink_fn sink, void *sink_ctx,
    struct venice_jdiag233_ld *stats,
    venice_v233_inval_fn inval_fn, venice_v233_flush_fn flush_fn,
    venice_v233_barrier_fn barrier_fn, void *cache_ctx,
    uint32_t *out_ok, uint32_t *out_err, uint32_t *out_returned)
{
	uint32_t ok_n = 0u, err_n = 0u, ret_n = 0u;
	uint64_t seen[VENICE_V233_LINK_DESC_CHAIN_MAX];
	uint32_t seen_cnt = 0u;
	uint32_t cur_dw0 = start_dw0, cur_dw1 = start_dw1;

	if (out_ok) *out_ok = 0u;
	if (out_err) *out_err = 0u;
	if (out_returned) *out_returned = 0u;
	if (!rx_va || !tx_va || !sw2wbm_hp_dw_io || !scratch_eth) {
		if (stats) venice_v233_sat_inc(&stats->ld_bad);
		if (out_err) *out_err = 1u;
		return;
	}

	for (uint32_t hop = 0u; hop < VENICE_V233_LINK_DESC_CHAIN_MAX; hop++) {
		uint32_t ld_off = 0u;
		if (!venice_v233_link_desc_offset(cur_dw0, cur_dw1, tx_iova, &ld_off) ||
		    ld_off + VENICE_P209_LINK_DESC_BYTES > tx_sz) {
			if (stats) venice_v233_sat_inc(&stats->ld_bad);
			err_n++;
			break;
		}
		uint64_t cur_iova = (uint64_t)cur_dw0 | (((uint64_t)(cur_dw1 & 0xffu)) << 32);
		bool dup = false;
		for (uint32_t s = 0u; s < seen_cnt; s++) {
			if (seen[s] == cur_iova) {
				dup = true;
				break;
			}
		}
		if (dup) {
			if (stats) venice_v233_sat_inc(&stats->ld_bad);
			err_n++;
			break;
		}
		seen[seen_cnt++] = cur_iova;

		uint8_t *ld_va = tx_va + ld_off;
		if (inval_fn) {
			inval_fn(cache_ctx, ld_va, VENICE_P209_LINK_DESC_BYTES);
			if (barrier_fn) barrier_fn(cache_ctx);
		}
		if (stats) venice_v233_sat_inc(&stats->ld_ok);

		uint32_t next_dw0 = venice_p201_r32_le(ld_va + VENICE_V233_LINK_DESC_NEXT_OFF);
		uint32_t next_dw1 = venice_p201_r32_le(ld_va + VENICE_V233_LINK_DESC_NEXT_OFF + 4u);

		for (uint32_t k = 0u; k < VENICE_V233_LINK_DESC_MAX_MSDUS; k++) {
			const uint8_t *m = ld_va + VENICE_V233_LINK_DESC_MSDU0_OFF +
			    k * VENICE_V233_LINK_DESC_MSDU_STRIDE;
			uint32_t m_dw0 = venice_p201_r32_le(m + 0x00u);
			uint32_t m_dw1 = venice_p201_r32_le(m + 0x04u);
			if (m_dw0 == 0u && (m_dw1 & 0xffu) == 0u) break;
			uint32_t m_info = venice_p201_r32_le(m + 0x08u);
			uint16_t msdu_len_desc = (uint16_t)((m_info >> 3) & 0x3fffu);
			int mrc = venice_v233_deliver_rx_buf_slot(rx_va, rx_sz, rx_iova,
			    buf_rings, expected_rbm, m_dw0, m_dw1, msdu_len_desc, allow_eapol,
			    scratch_eth, sink, sink_ctx, stats, flush_fn, cache_ctx, NULL);
			if (mrc == 0) ok_n++;
			else err_n++;
		}

		venice_p201_zero(ld_va, VENICE_P209_LINK_DESC_BYTES);
		if (flush_fn) flush_fn(cache_ctx, ld_va, VENICE_P209_LINK_DESC_BYTES);
		if (venice_v233_sw2wbm_push(tx_va, tx_sz, sw2wbm_hp_dw_io, cur_dw0, cur_dw1)) {
			ret_n++;
			if (stats) venice_v233_sat_inc(&stats->ret_cnt);
		} else {
			err_n++;
		}

		if (next_dw0 == 0u && (next_dw1 & 0xffu) == 0u) break;
		cur_dw0 = next_dw0;
		cur_dw1 = next_dw1;
	}

	if (out_ok) *out_ok = ok_n;
	if (out_err) *out_err = err_n;
	if (out_returned) *out_returned = ret_n;
}

#endif /* VENICE_FIG_V233_H */
