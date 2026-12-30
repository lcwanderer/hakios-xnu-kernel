/* SPDX-License-Identifier: MIT */
#ifndef VENICE_USB_NTB16_H
#define VENICE_USB_NTB16_H

/* Byte framing for one or more synthetic datagrams. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VNCM_NTH16_SIG                  UINT32_C(0x484d434e) /* "NCMH" */
#define VNCM_NDP16_SIG                  UINT32_C(0x304d434e) /* "NCM0" */
#define VNCM_NTH16_LEN                  12u
#define VNCM_NDP16_MIN_LEN              16u
#define VNCM_NTB_MAX_SIZE               4096u
#define VNCM_MAX_TX_DGRAMS              16u
#define VNCM_ETH_MIN_LEN                14u
#define VNCM_ETH_MAX_LEN                1514u

static inline uint16_t
vncm_rd16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
vncm_rd32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
vncm_wr16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)(v >> 8);
}

static inline void
vncm_wr32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void
vncm_build_ntb_params(uint8_t out[28], uint32_t ntb_max_size)
{
	uint32_t sz = (ntb_max_size >= 2048u) ? ntb_max_size : VNCM_NTB_MAX_SIZE;
	vncm_wr16_le(out + 0, 28u);           /* wLength */
	vncm_wr16_le(out + 2, 0x0001u);       /* bmNtbFormatsSupported: NTB-16 */
	vncm_wr32_le(out + 4, sz);            /* dwNtbInMaxSize */
	vncm_wr16_le(out + 8, 4u);            /* wNdpInDivisor */
	vncm_wr16_le(out + 10, 0u);           /* wNdpInPayloadRemainder */
	vncm_wr16_le(out + 12, 4u);           /* wNdpInAlignment */
	vncm_wr16_le(out + 14, 0u);           /* wReserved */
	vncm_wr32_le(out + 16, sz);           /* dwNtbOutMaxSize */
	vncm_wr16_le(out + 20, 4u);           /* wNdpOutDivisor */
	vncm_wr16_le(out + 22, 0u);           /* wNdpOutPayloadRemainder */
	vncm_wr16_le(out + 24, 4u);           /* wNdpOutAlignment */
	vncm_wr16_le(out + 26, 0u);           /* wNtbOutMaxDatagrams (0 = unlimited within dwNtbOutMaxSize) */
}

static inline void
vncm_build_notif_conn(uint8_t out[8], uint16_t iface, bool connected)
{
	out[0] = 0xa1u;
	out[1] = 0x00u; /* NETWORK_CONNECTION */
	vncm_wr16_le(out + 2, connected ? 1u : 0u);
	vncm_wr16_le(out + 4, iface);
	vncm_wr16_le(out + 6, 0u);
}

static inline void
vncm_build_notif_speed(uint8_t out[16], uint16_t iface, uint32_t bps)
{
	out[0] = 0xa1u;
	out[1] = 0x2au; /* CONNECTION_SPEED_CHANGE */
	vncm_wr16_le(out + 2, 0u);
	vncm_wr16_le(out + 4, iface);
	vncm_wr16_le(out + 6, 8u);
	vncm_wr32_le(out + 8, bps);  /* DLBitRate */
	vncm_wr32_le(out + 12, bps); /* ULBitRate */
}

/*
 * Pack a single Ethernet frame into an NTB-16 block:
 *   [0..11]   NTH16 ("NCMH", wHeaderLength=12, wSequence=seq, wBlockLength=28+frame_len, wNdpIndex=12)
 *   [12..27]  NDP16 ("NCM0", wLength=16, wNextNdpIndex=0, dgram0={28, frame_len}, term={0,0})
 *   [28..]    Ethernet frame
 */
static inline uint32_t
vncm_pack_ntb16(uint8_t *dst, uint32_t dst_cap, uint16_t seq, const uint8_t *frame, uint32_t frame_len)
{
	if (dst == NULL || frame == NULL || frame_len < VNCM_ETH_MIN_LEN || frame_len > VNCM_ETH_MAX_LEN) {
		return 0u;
	}
	uint32_t ntb_total = VNCM_NTH16_LEN + VNCM_NDP16_MIN_LEN + frame_len;
	if (ntb_total > dst_cap || ntb_total > 0xffffu) {
		return 0u;
	}
	vncm_wr32_le(dst + 0, VNCM_NTH16_SIG);
	vncm_wr16_le(dst + 4, VNCM_NTH16_LEN);
	vncm_wr16_le(dst + 6, seq);
	vncm_wr16_le(dst + 8, (uint16_t)ntb_total);
	vncm_wr16_le(dst + 10, VNCM_NTH16_LEN); /* wNdpIndex = 12 (4-byte aligned) */

	vncm_wr32_le(dst + 12, VNCM_NDP16_SIG);
	vncm_wr16_le(dst + 16, VNCM_NDP16_MIN_LEN);
	vncm_wr16_le(dst + 18, 0u); /* wNextNdpIndex */
	vncm_wr16_le(dst + 20, (uint16_t)(VNCM_NTH16_LEN + VNCM_NDP16_MIN_LEN)); /* wDatagramIndex = 28 */
	vncm_wr16_le(dst + 22, (uint16_t)frame_len);
	vncm_wr16_le(dst + 24, 0u); /* terminator index */
	vncm_wr16_le(dst + 26, 0u); /* terminator length */

	for (uint32_t i = 0u; i < frame_len; i++) {
		dst[28u + i] = frame[i];
	}
	return ntb_total;
}

/*
 * Pack 1..max_frames Ethernet frames from a circular TX queue into a single NTB-16 block:
 *   - Strictly obeys CDC-NCM 1.0 4-byte alignment (wNdpInDivisor=4, wNdpInPayloadRemainder=0,
 *     wNdpInAlignment=4) and zero-pads inter-datagram gaps.
 *   - When 1 frame is available, produces the exact 28 + frame_len layout of vncm_pack_ntb16().
 *   - Advances *tail_inout by the number of frames packed and writes *frames_packed_out.
 */
static inline uint32_t
vncm_pack_ntb16_multi(uint8_t *dst, uint32_t dst_cap, uint16_t seq,
    const uint8_t (*q_bufs)[1536], const uint16_t *q_lens,
    uint32_t q_slots_mask, uint32_t head, uint32_t *tail_inout,
    uint32_t *frames_packed_out)
{
	if (frames_packed_out != NULL) {
		*frames_packed_out = 0u;
	}
	if (dst == NULL || q_bufs == NULL || q_lens == NULL || tail_inout == NULL) {
		return 0u;
	}
	uint32_t cap = (dst_cap > 0xffffu) ? 0xffffu : dst_cap;
	uint32_t tail = *tail_inout;
	uint32_t chosen_idx[VNCM_MAX_TX_DGRAMS];
	uint16_t chosen_len[VNCM_MAX_TX_DGRAMS];
	uint32_t count = 0u;
	uint32_t scan = tail;

	/* Pass 1: determine how many valid queued frames fit in [NTH16 + NDP16 + aligned payloads <= cap] */
	while (scan != head && count < VNCM_MAX_TX_DGRAMS) {
		uint32_t slot = scan & q_slots_mask;
		uint16_t flen = q_lens[slot];
		scan = (scan + 1u) & q_slots_mask;
		if (flen < VNCM_ETH_MIN_LEN || flen > VNCM_ETH_MAX_LEN) {
			/* Drop malformed entry if only at head of batch */
			if (count == 0u) {
				tail = scan;
			}
			continue;
		}
		uint32_t next_count = count + 1u;
		uint32_t ndp_len = 8u + 4u * (next_count + 1u);
		uint32_t off = VNCM_NTH16_LEN + ndp_len; /* Always 4-byte aligned (12 + 8 + 4*k) */
		for (uint32_t i = 0u; i < count; i++) {
			off = (off + 3u) & ~3u;
			off += (uint32_t)chosen_len[i];
		}
		off = (off + 3u) & ~3u;
		off += (uint32_t)flen;
		if (off > cap) {
			break;
		}
		chosen_idx[count] = slot;
		chosen_len[count] = flen;
		count = next_count;
		tail = scan;
	}

	*tail_inout = tail;
	if (count == 0u) {
		return 0u;
	}

	/* Pass 2: emit NTH16 + NDP16 + 4-byte aligned Ethernet frames */
	uint32_t ndp_len = 8u + 4u * (count + 1u);
	uint32_t pay_off = VNCM_NTH16_LEN + ndp_len;

	vncm_wr32_le(dst + 12u, VNCM_NDP16_SIG);
	vncm_wr16_le(dst + 16u, (uint16_t)ndp_len);
	vncm_wr16_le(dst + 18u, 0u); /* wNextNdpIndex */

	for (uint32_t i = 0u; i < count; i++) {
		uint32_t aligned = (pay_off + 3u) & ~3u;
		while (pay_off < aligned) {
			dst[pay_off++] = 0u;
		}
		uint16_t flen = chosen_len[i];
		const uint8_t *src = q_bufs[chosen_idx[i]];
		vncm_wr16_le(dst + 20u + 4u * i, (uint16_t)pay_off);
		vncm_wr16_le(dst + 22u + 4u * i, flen);
		for (uint32_t b = 0u; b < (uint32_t)flen; b++) {
			dst[pay_off + b] = src[b];
		}
		pay_off += (uint32_t)flen;
	}
	/* Terminating NDP16 datagram pointer pair {0, 0} */
	vncm_wr16_le(dst + 20u + 4u * count, 0u);
	vncm_wr16_le(dst + 22u + 4u * count, 0u);

	vncm_wr32_le(dst + 0u, VNCM_NTH16_SIG);
	vncm_wr16_le(dst + 4u, VNCM_NTH16_LEN);
	vncm_wr16_le(dst + 6u, seq);
	vncm_wr16_le(dst + 8u, (uint16_t)pay_off);
	vncm_wr16_le(dst + 10u, VNCM_NTH16_LEN);

	if (frames_packed_out != NULL) {
		*frames_packed_out = count;
	}
	return pay_off;
}

typedef void (*vncm_frame_cb_t)(void *ctx, const uint8_t *frame, uint32_t frame_len);

/*
 * Unpack all Ethernet frames from an NTB-16 block (strictly bounds-checked).
 * Returns number of valid Ethernet frames delivered.
 */
static inline uint32_t
vncm_unpack_ntb16(const uint8_t *ntb, uint32_t ntb_len, vncm_frame_cb_t cb, void *ctx)
{
	if (ntb == NULL || ntb_len < (VNCM_NTH16_LEN + VNCM_NDP16_MIN_LEN)) {
		return 0u;
	}
	if (vncm_rd32_le(ntb + 0) != VNCM_NTH16_SIG) {
		return 0u;
	}
	uint16_t hdr_len = vncm_rd16_le(ntb + 4);
	uint16_t blk_len = vncm_rd16_le(ntb + 8);
	uint16_t ndp_idx = vncm_rd16_le(ntb + 10);
	if (hdr_len != VNCM_NTH16_LEN || blk_len == 0u) {
		return 0u;
	}
	uint32_t eff_len = (blk_len < ntb_len) ? (uint32_t)blk_len : ntb_len;
	uint32_t delivered = 0u;

	for (uint32_t ndp_hops = 0u; ndp_hops < 8u && ndp_idx != 0u; ndp_hops++) {
		if ((uint32_t)ndp_idx + VNCM_NDP16_MIN_LEN > eff_len) {
			break;
		}
		const uint8_t *ndp = ntb + ndp_idx;
		if (vncm_rd32_le(ndp + 0) != VNCM_NDP16_SIG) {
			break;
		}
		uint16_t ndp_len = vncm_rd16_le(ndp + 4);
		uint16_t next_ndp = vncm_rd16_le(ndp + 6);
		if (ndp_len < VNCM_NDP16_MIN_LEN || (uint32_t)ndp_idx + (uint32_t)ndp_len > eff_len) {
			break;
		}
		for (uint32_t off = 8u; off + 4u <= (uint32_t)ndp_len; off += 4u) {
			uint16_t dg_idx = vncm_rd16_le(ndp + off);
			uint16_t dg_len = vncm_rd16_le(ndp + off + 2u);
			if (dg_idx == 0u && dg_len == 0u) {
				break;
			}
			if (dg_len < VNCM_ETH_MIN_LEN || dg_len > VNCM_ETH_MAX_LEN) {
				continue;
			}
			if ((uint32_t)dg_idx + (uint32_t)dg_len > eff_len) {
				continue;
			}
			if (cb != NULL) {
				cb(ctx, ntb + dg_idx, (uint32_t)dg_len);
			}
			delivered++;
		}
		ndp_idx = next_ndp;
	}
	return delivered;
}

#endif
