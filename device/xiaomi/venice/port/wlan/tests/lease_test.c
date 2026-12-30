/* SPDX-License-Identifier: MIT */
/* Construct local protocol fixtures on the stack. No socket or interface access. */
#include "hakios/wlan/lease.h"
#include "hakios/wlan/sta.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { HEADER = 14 + 20 + 8, CAPACITY = HEADER + 296 };
static void
be16(uint8_t *p, uint16_t n)
{
	p[0] = (uint8_t)(n >> 8);
	p[1] = (uint8_t)n;
}
static void
be32(uint8_t *p, uint32_t n)
{
	be16(p, (uint16_t)(n >> 16));
	be16(p + 2, (uint16_t)n);
}

/* Only the documentation prefix from RFC 5737 is used for fixture values. */
static uint32_t
example(unsigned n)
{
	return (192u << 24) | (2u << 8) | n;
}
static void
lengths(uint8_t *buf, size_t n)
{
	assert(n <= CAPACITY && n >= HEADER);
	be16(buf + 16, (uint16_t)(n - 14));
	be16(buf + 38, (uint16_t)(n - 34));
}
static size_t
fixture(uint8_t *buf, const uint8_t *client, unsigned type)
{
	bool tx = type == 3;
	memset(buf, 0, CAPACITY);
	if (tx) {
		memset(buf, 255, 6);
	}
	memcpy(buf + (tx ? 6 : 0), client, 6);
	be16(buf + 12, FIG_STA_IPV4);
	uint8_t *ip = buf + 14, *udp = ip + 20, *msg = udp + 8;
	ip[0] = 0x45;
	ip[9] = 17;
	be16(udp, tx ? 68 : 67);
	be16(udp + 2, tx ? 67 : 68);
	msg[0] = tx ? 1 : 2;
	msg[1] = 1;
	msg[2] = 6;
	be32(msg + 4, 17);
	memcpy(msg + 28, client, 6);
	if (type == 5) {
		be32(msg + 16, example(3));
	}
	be32(msg + 236, 0x63825363u);
	uint8_t *p = msg + 240;
	*p++ = 53;
	*p++ = 1;
	*p++ = (uint8_t)type;
	*p++ = 54;
	*p++ = 4;
	be32(p, example(2));
	p += 4;
	if (tx) {
		*p++ = 50;
		*p++ = 4;
		be32(p, example(3));
		p += 4;
	} else if (type == 5) {
		*p++ = 51;
		*p++ = 4;
		be32(p, 600);
		p += 4;
	}
	*p++ = 255;
	size_t n = (size_t)(p - buf);
	lengths(buf, n);
	return n;
}

static void
decode(void)
{
	uint8_t buf[CAPACITY], before[CAPACITY], client[6] = {0};
	client[0] = 2;
	struct wl_meta m = {0};
	size_t n = fixture(buf, client, 3);
	memcpy(before, buf, sizeof(buf));
	for (size_t i = 0; i < n; i++) {
		assert(!wl_decode(buf, i, client, true, &m, NULL));
	}
	assert(wl_decode(buf, n, client, true, &m, NULL));
	assert(m.type == 3 && m.xid == 17 && m.local == example(3) && m.server == example(2));
	assert(!memcmp(buf, before, sizeof(buf)));
	uint8_t d[FIG_STA_DESC_BYTES] = {0};
	assert(fig_sta_classify(d, sizeof(d), buf, n));
	assert(((fig_r32_le(d + 24) >> 8) & 65535u) == 67u);
	assert(!wl_decode(buf, n, client, false, &m, NULL));
	struct wl_policy isolated = {.reserved = example(0), .mask = UINT32_MAX << 8};
	assert(!wl_decode(buf, n, client, true, &m, &isolated));
	assert(!wl_decode(buf, n, client, true, NULL, NULL));
	buf[20] = 0x20;
	assert(!wl_decode(buf, n, client, true, &m, NULL));
	memcpy(buf, before, sizeof(buf));
	buf[HEADER + 28] ^= 4;
	assert(!wl_decode(buf, n, client, true, &m, NULL));
	n = fixture(buf, client, 5);
	assert(wl_decode(buf, n, client, false, &m, NULL));
	assert(m.lease == 600 && m.local == example(3));
	memset(buf, 255, 6);
	assert(wl_decode(buf, n, client, false, &m, NULL));
	buf[0] = 0;
	assert(!wl_decode(buf, n, client, false, &m, NULL));
	n = fixture(buf, client, 5);
	buf[n - 1] = 53;
	buf[n] = 1;
	buf[n + 1] = 5;
	buf[n + 2] = 255;
	lengths(buf, n + 3);
	assert(!wl_decode(buf, n + 3, client, false, &m, NULL));
	n = fixture(buf, client, 5);
	buf[n - 1] = 0;
	assert(!wl_decode(buf, n, client, false, &m, NULL));
	n = fixture(buf, client, 5);
	buf[HEADER + 250] = 8;
	assert(!wl_decode(buf, n, client, false, &m, NULL));
	n = fixture(buf, client, 5);
	buf[HEADER + 249] = 0;
	assert(!wl_decode(buf, n, client, false, &m, NULL));
}

static void
progress(void)
{
	struct wl_lease s = {0};
	struct wl_meta req = {.xid = 5, .type = 3, .local = example(3), .server = example(2)};
	struct wl_meta ack = req;
	ack.type = 5;
	ack.lease = 600;
	assert(!wl_observe(&s, &ack, false, 1, 1, 2, 3, NULL));
	assert(!wl_observe(&s, &req, true, UINT64_MAX, 1, 2, 3, NULL));
	assert(wl_observe(&s, &req, true, 10, 1, 2, 3, NULL));
	assert(!wl_applied(&s, 11, 1, 2, 3, req.local));
	assert(!wl_observe(&s, &ack, false, 11, 2, 2, 3, NULL));
	assert(!wl_observe(&s, &ack, false, 11, 1, 3, 3, NULL));
	assert(!wl_observe(&s, &ack, false, 11, 1, 2, 4, NULL));
	assert(!wl_observe(&s, &ack, false, s.deadline, 1, 2, 3, NULL));
	struct wl_meta wrong = ack;
	wrong.xid++;
	assert(!wl_observe(&s, &wrong, false, 11, 1, 2, 3, NULL));
	wrong = ack;
	wrong.server++;
	assert(!wl_observe(&s, &wrong, false, 11, 1, 2, 3, NULL));
	wrong = ack;
	wrong.local++;
	assert(!wl_observe(&s, &wrong, false, 11, 1, 2, 3, NULL));
	assert(wl_observe(&s, &ack, false, 12, 1, 2, 3, NULL));
	assert(!wl_observe(&s, &ack, false, 13, 1, 2, 3, NULL));
	assert(!wl_applied(&s, 14, 1, 2, 3, example(8)));
	assert(wl_applied(&s, 14, 1, 2, 3, req.local));
	assert(s.deadline == 300000012ULL);
	assert(!wl_applied(&s, s.deadline, 1, 2, 3, req.local));
	assert(!wl_applied(&s, 14, 1, 2, 4, req.local));
	assert(wl_observe(&s, &req, true, 16, 1, 2, 4, NULL));
	uint8_t buf[CAPACITY], client[6] = {0};
	client[0] = 2;
	size_t n = fixture(buf, client, 6);
	struct wl_meta nak;
	assert(wl_decode(buf, n, client, false, &nak, NULL));
	nak.xid = req.xid;
	assert(wl_observe(&s, &nak, false, 17, 1, 2, 4, NULL));
	assert(!s.ack && !s.deadline);
}
int
main(void)
{
	decode();
	progress();
	puts("PASS DHCP request, reply matching, address confirmation and expiry");
	return 0;
}
