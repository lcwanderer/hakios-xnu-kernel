/* SPDX-License-Identifier: MIT */
/* Passive DHCPv4 accounting for already accepted local STA traffic. */
#ifndef HAKIOS_WLAN_LEASE_H
#define HAKIOS_WLAN_LEASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct wl_lease {
	uint64_t radio, peer, join, deadline;
	uint32_t xid, local, server;
	bool ack;
};
struct wl_meta {
	uint32_t xid, local, server, lease;
	uint8_t type;
};
static inline uint32_t
wl_u32(const uint8_t *b)
{
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}
static inline uint16_t
wl_u16(const uint8_t *b)
{
	return (uint16_t)((b[0] << 8) | b[1]);
}
/* A deployment may reserve a separate USB or test subnet.
 * The policy is supplied by the caller, in host byte order. */
struct wl_policy {
	uint32_t reserved, mask;
};
static inline bool
wl_unicast(uint32_t h, const struct wl_policy *policy)
{
	return h >> 24 && h >> 24 < 224 && h >> 24 != 127 && h >> 16 != 0xa9fe &&
	       (!policy || !policy->mask || ((h ^ policy->reserved) & policy->mask));
}
static inline bool
wl_equal6(const uint8_t *left, const uint8_t *right)
{
	for (unsigned i = 0; i < 6; i++) {
		if (left[i] != right[i]) {
			return false;
		}
	}
	return true;
}
static inline bool
wl_decode(const uint8_t *e, size_t n, const uint8_t *own, bool tx, struct wl_meta *m, const struct wl_policy *policy)
{
	if (!e || !own || !m || n < 14 + 20 + 8 + 240 || wl_u16(e + 12) != 0x0800) {
		return false;
	}
	const uint8_t *ip = e + 14;
	size_t ihl = 4u * (ip[0] & 15u), ip_len = wl_u16(ip + 2);
	if ((ip[0] >> 4) != 4 || ihl < 20 || ip_len > n - 14 || ip_len < ihl + 8 + 240 || ip[9] != 17 ||
	    (wl_u16(ip + 6) & 0xbfffu)) {
		return false;
	}
	const uint8_t *udp = ip + ihl;
	if (wl_u16(udp) != (tx ? 68 : 67) || wl_u16(udp + 2) != (tx ? 67 : 68) || wl_u16(udp + 4) != ip_len - ihl) {
		return false;
	}
	const uint8_t *p = udp + 8;
	size_t end = ip_len - ihl - 8;
	if (p[0] != (tx ? 1 : 2) || p[1] != 1 || p[2] != 6 || !wl_equal6(p + 28, own) || wl_u32(p + 236) != 0x63825363u ||
	    (tx && !wl_equal6(e + 6, own))) {
		return false;
	}
	if (!tx && !wl_equal6(e, own)) {
		for (unsigned i = 0; i < 6; i++) {
			if (e[i] != 255) {
				return false;
			}
		}
	}
	unsigned seen = 0;
	bool ended = false;
	*m = (struct wl_meta){.xid = wl_u32(p + 4), .local = wl_u32(p + (tx ? 12 : 16))};
	for (size_t i = 240; i < end;) {
		unsigned code = p[i++];
		if (code == 0) {
			continue;
		}
		if (code == 255) {
			ended = true;
			break;
		}
		if (i == end) {
			return false;
		}
		size_t len = p[i++];
		if (len > end - i) {
			return false;
		}
		unsigned bit = code == 53 ? 1u : code == 54 ? 2u : code == 51 ? 4u : code == 50 ? 8u : 0u;
		if (code == 52 || (bit && (seen & bit))) {
			return false;
		}
		if (bit) {
			seen |= bit;
			if (len != (code == 53 ? 1u : 4u)) {
				return false;
			}
			if (code == 53) {
				m->type = p[i];
			}
			if (code == 54) {
				m->server = wl_u32(p + i);
			}
			if (code == 51) {
				m->lease = wl_u32(p + i);
			}
			if (code == 50 && tx) {
				if (m->local && m->local != wl_u32(p + i)) {
					return false;
				}
				m->local = wl_u32(p + i);
			}
		}
		i += len;
	}
	if (!ended || !(seen & 1) || ((seen & 2) && !wl_unicast(m->server, policy))) {
		return false;
	}
	if (tx) {
		return m->type == 3 && wl_unicast(m->local, policy);
	}
	if (!(seen & 2)) {
		return false;
	}
	return m->type == 6 || (m->type == 5 && (seen & 4) && m->lease && wl_unicast(m->local, policy));
}

static inline bool
wl_matches(const struct wl_lease *s, uint64_t now, uint64_t radio, uint64_t peer, uint64_t join)
{
	return s && now < s->deadline && radio == s->radio && peer == s->peer && join == s->join;
}
/* Only state transitions produce an observation. Evidence is short-lived
 * even if a server offers a longer lease. No option/lease values exported. */
static inline bool
wl_observe(struct wl_lease *s, const struct wl_meta *m, bool tx, uint64_t now, uint64_t radio, uint64_t peer, uint64_t join,
    const struct wl_policy *policy)
{
	if (!s || !m) {
		return false;
	}
	if (tx) {
		if (m->type != 3 || !wl_unicast(m->local, policy) || now > UINT64_MAX - 30000000ULL) {
			return false;
		}
		*s = (struct wl_lease){.radio = radio,
		    .peer = peer,
		    .join = join,
		    .deadline = now + 30000000ULL,
		    .xid = m->xid,
		    .local = m->local,
		    .server = m->server};
		return true;
	}
	if (!wl_matches(s, now, radio, peer, join) || s->ack || s->xid != m->xid || (s->server && s->server != m->server)) {
		return false;
	}
	if (m->type == 6) {
		*s = (struct wl_lease){0};
		return true;
	}
	if (m->type != 5 || !m->lease || s->local != m->local) {
		return false;
	}
	uint64_t span = (uint64_t)(m->lease > 300 ? 300 : m->lease) * 1000000ULL;
	if (now > UINT64_MAX - span) {
		return false;
	}
	s->ack = true;
	s->deadline = now + span;
	return true;
}

/* Check application separately from the DHCP exchange. A valid reply
 * alone is insufficient to demonstrate an applied address. */
static inline bool
wl_applied(const struct wl_lease *s, uint64_t now, uint64_t radio, uint64_t peer, uint64_t join, uint32_t configured)
{
	return wl_matches(s, now, radio, peer, join) && s->ack && configured != 0 && s->local == configured;
}

#endif
