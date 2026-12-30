/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v252 pure helpers:
 *   1. WMI_INIT peer_map_unmap_version (wmi_resource_config + 0xe4 = 0x32)
 *      enabling HTT_T2H PEER_MAP3 (0x2b) + PEER_UNMAP2 (0x1f).
 *   2. BN TCL_DATA_CMD DW4 ADDRY_EN (2u << 21 = 0x00400000) for non-TDLS STA.
 *   3. Pure-integer ExIPC hex field parser (tid, inst, cause; zero strings).
 *   4. Metadata-only HTT peer map/unmap header summary (skips MAC/BSSID/AST).
 */
#ifndef VENICE_FIG_P252_H
#define VENICE_FIG_P252_H

#include "venice_fig_p212.h"
#include "venice_fig_p244.h"

#define V252_PEER_MAP_UNMAP_VER_OFF 0xe4u
#define V252_PEER_MAP_UNMAP_VER_VAL 0x32u
#define V252_BN_TX_ADDRY_EN_SHIFT   21u
#define V252_BN_TX_ADDRY_EN_VAL     2u

static inline void
v252_w32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline bool
v252_init_peer_map3(uint8_t *buf, size_t len)
{
	if (!buf || len != 400u || v212_u32(buf + 8u) != 1u ||
	    v212_u32(buf + 12u) != 0x004a001cu || v212_u32(buf + 40u) != 0u ||
	    v212_u32(buf + V212_RSRC) != ((0x4bu << 16) | V212_RLEN)) {
		return false;
	}
	uint8_t *p = buf + V212_RSRC + V252_PEER_MAP_UNMAP_VER_OFF;
	if (v212_u32(p) != 0u) {
		return false;
	}
	p[0] = (uint8_t)V252_PEER_MAP_UNMAP_VER_VAL;
	p[1] = 0u;
	p[2] = 0u;
	p[3] = 0u;
	return true;
}

static inline bool
v252_bn_tx_addry(uint8_t *desc, size_t bytes, uint32_t expected_vdev)
{
	if (!desc || bytes != 64u || expected_vdev >= 6u) {
		return false;
	}
	if (((v212_u32(desc + 8u) >> 7) & 0xffu) != expected_vdev) {
		return false;
	}
	uint32_t dw4 = v212_u32(desc + 16u);
	dw4 = (dw4 & ~(3u << V252_BN_TX_ADDRY_EN_SHIFT)) |
	    (V252_BN_TX_ADDRY_EN_VAL << V252_BN_TX_ADDRY_EN_SHIFT);
	v252_w32(desc + 16u, dw4);
	return true;
}

struct fig252_exipc {
	uint32_t ok;
	uint32_t tid;
	uint32_t inst;
	uint32_t cause;
	uint32_t radix;
};

static inline bool
fig252_parse_hex_u32(const uint8_t *p, size_t begin, size_t end,
    uint32_t *out, bool *is_hex)
{
	if (!p || !out || !is_hex || begin >= end) {
		return false;
	}
	size_t k = begin;
	bool hx = false;
	if (p[k] == '0' && k + 1u < end && (p[k + 1u] == 'x' || p[k + 1u] == 'X')) {
		hx = true;
		k += 2u;
	}
	if (k >= end || end - k > 8u) {
		return false;
	}
	uint32_t v = 0u;
	for (; k < end; k++) {
		unsigned x = p[k];
		uint32_t nib;
		if (x >= '0' && x <= '9') {
			nib = (uint32_t)(x - '0');
		} else if (x >= 'a' && x <= 'f') {
			nib = (uint32_t)(x - 'a' + 10u);
			hx = true;
		} else if (x >= 'A' && x <= 'F') {
			nib = (uint32_t)(x - 'A' + 10u);
			hx = true;
		} else {
			return false;
		}
		v = (v << 4) | nib;
	}
	*out = v;
	*is_hex = hx;
	return true;
}

static inline struct fig252_exipc
fig252_parse_exipc(const uint8_t *p, size_t cap, unsigned kind)
{
	struct fig252_exipc s = {0};
	if (!p || cap < 80u || kind != FIG242_EXCEPTION) {
		return s;
	}
	size_t n = 0u;
	while (n < 80u && p[n] && p[n] != '\n' && p[n] != '\r') {
		n++;
	}
	static const char *const names[] = { "exception", "tid", "inst", "cause" };
	static const uint8_t len[] = { 9u, 3u, 4u, 5u };
	unsigned mask = 0u;
	uint32_t vals[3] = {0};
	uint32_t radix = 0u;
	for (size_t i = 0u; i < n; i++) {
		if (i && !fig244_sep(p[i - 1u])) {
			continue;
		}
		for (unsigned j = 0u; j < 4u; j++) {
			if (!fig242_at(p, n, i, names[j])) {
				continue;
			}
			if (mask & (1u << j)) {
				return s;
			}
			if (j == 0u) {
				mask |= 1u;
				continue;
			}
			size_t a = i + len[j];
			size_t b = 0u;
			if (!fig244_lex(p, n, &a, &b) || (a == 80u && n == 80u)) {
				return s;
			}
			uint32_t v = 0u;
			bool hx = false;
			if (!fig252_parse_hex_u32(p, b, a, &v, &hx)) {
				return s;
			}
			vals[j - 1u] = v;
			if (hx) {
				radix |= (1u << (j - 1u));
			}
			mask |= (1u << j);
		}
	}
	if (mask != 15u) {
		return s;
	}
	s.ok = 1u;
	s.tid = vals[0];
	s.inst = vals[1];
	s.cause = vals[2];
	s.radix = radix;
	return s;
}

struct fig252_htt_map {
	bool     match;
	uint8_t  type;
	uint8_t  vdev;
	uint16_t peer;
	uint16_t plen;
	uint32_t w4;
	uint32_t w5;
};

static inline struct fig252_htt_map
fig252_parse_htt_map(const uint8_t *frame, size_t received, size_t capacity,
    uint8_t htt_ep)
{
	struct fig252_htt_map out = {0};
	if (!frame || !htt_ep || received < 12u || received > capacity ||
	    frame[0] != htt_ep) {
		return out;
	}
	size_t n = (size_t)frame[2] | ((size_t)frame[3] << 8);
	bool has_tail = (frame[1] & 2u) != 0u;
	size_t tail = has_tail ? frame[4] : 0u;
	if (n > received - 8u || (has_tail && tail < 4u) || n < tail + 4u) {
		return out;
	}
	n -= tail;
	const uint8_t *m = frame + 8u;
	uint8_t type = m[0];
	if (type != 0x03u && type != 0x1eu && type != 0x1fu && type != 0x2bu) {
		return out;
	}
	out.match = true;
	out.type = type;
	out.vdev = m[1];
	out.peer = (uint16_t)((uint16_t)m[2] | ((uint16_t)m[3] << 8));
	out.plen = (uint16_t)n;
	/* Skip m[4..15] (peer address / AST hash metadata). */
	out.w4 = (n >= 20u) ? v212_u32(m + 16u) : 0u;
	out.w5 = (n >= 24u) ? v212_u32(m + 20u) : 0u;
	return out;
}

#endif /* VENICE_FIG_P252_H */
