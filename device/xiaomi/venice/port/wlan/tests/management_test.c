/* SPDX-License-Identifier: MIT */
/* Synthetic status TLVs only, no real management or network frames. */
#include "hakios/wlan/management.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define PUT(p, v) fig_w32_le((p), (v))

static void
single(void)
{
	uint8_t ce[68] = {0};
	ce[0] = 2u;
	ce[2] = 52u;
	PUT(ce + 8, MG_DONE_SINGLE);
	PUT(ce + 12, 0x01a7002cu);
	for (unsigned code = 0; code <= 4; code++) {
		struct mg_done s = {0};
		mg_note(&s, 1, true);
		PUT(ce + 16, 1);
		PUT(ce + 20, code);
		mg_done_ce2(&s, ce, 60, sizeof(ce), 1);
		assert(s.c.pending == 1u && !s.c.single);
		mg_done_ce2(&s, ce, 60, sizeof(ce), 2);
		assert(s.c.single == 1 && !s.c.pending);
		assert(s.c.ok == (code == 0) && s.c.discard == (code == 1));
		assert(s.c.inspect == (code == 2) && s.c.noack == (code == 3));
		assert(s.c.other == (code == 4));
		mg_done_ce2(&s, ce, 60, sizeof(ce), 2);
		assert(s.c.unmatched == 1 && !s.c.pending);
	}
	struct mg_done s = {0};
	mg_note(&s, 1, true);
	PUT(ce + 20, 0u);
	for (size_t n = 0; n < 60; n++) {
		mg_done_ce2(&s, ce, n, sizeof(ce), 2);
	}
	assert(!s.c.ok && s.c.pending == 1);
	ce[1] = 2;
	ce[2] = 60;
	ce[4] = 8;
	mg_done_ce2(&s, ce, sizeof(ce), sizeof(ce), 2);
	assert(s.c.ok == 1 && !s.c.pending);
}
static void
bundle(void)
{
	uint8_t b[64] = {0};
	PUT(b, MG_DONE_BATCH);
	PUT(b + 4, 0x02280004);
	PUT(b + 8, 2);
	PUT(b + 12, 0x00100008);
	PUT(b + 16, 2);
	PUT(b + 20, 1);
	PUT(b + 24, 0x00100008);
	PUT(b + 28, 3);
	PUT(b + 32, 0);
	struct mg_done s = {0};
	mg_note(&s, 1, true);
	mg_note(&s, 2, true);
	for (size_t n = 0; n < 36; n++) {
		assert(!mg_done_wmi(&s, b, n));
	}
	assert(s.c.pending == 2 && !s.c.batch && !s.c.ok);
	PUT(b + 36, 0x00100000);
	PUT(b + 40, 0x00100000);
	PUT(b + 44, 0x00120000);
	assert(!mg_done_wmi(&s, b, 47));
	assert(s.c.pending == 2);
	assert(mg_done_wmi(&s, b, 48));
	assert(s.c.batch == 1 && !s.c.pending && s.c.ok == 1 && s.c.noack == 1);
	mg_note(&s, 1, true);
	mg_note(&s, 2, true);
	PUT(b + 8, 192);
	assert(!mg_done_wmi(&s, b, 36));
	PUT(b + 8, 0);
	assert(!mg_done_wmi(&s, b, 36));
	PUT(b + 8, 2);
	PUT(b + 24, 0x00100004);
	assert(!mg_done_wmi(&s, b, 36));
	PUT(b + 24, 0x00110008);
	assert(!mg_done_wmi(&s, b, 36));
	assert(s.c.pending == 2 && s.c.batch == 1);
	PUT(b + 24, 0x00100008);
	assert(mg_done_wmi(&s, b, 36));
	assert(!s.c.pending && s.c.batch == 2);
}
static void
duplicate(void)
{
	struct mg_done s = {0};
	mg_note(&s, 1, true);
	mg_note(&s, 2, true);
	mg_report(&s, 1, 0);
	assert(!s.pending[0] && s.pending[1] == 2u);
	mg_note(&s, 2, true);
	assert(s.c.pending == 1 && !s.pending[0] && s.pending[1] == 2 && s.c.missed == 1);
	mg_report(&s, 2, 3);
	mg_report(&s, 2, 0);
	assert(!s.c.pending && s.c.unmatched == 1 && s.c.noack == 1 && s.c.ok == 1);
	mg_note(&s, 0, true);
	mg_note(&s, 65536, true);
	mg_note(&s, 3, false);
	assert(s.c.missed == 3 && s.c.failed == 1);
	for (unsigned i = 1; i <= 5; i++) {
		mg_note(&s, i, true);
	}
	assert(s.c.missed == 4 && s.c.pending == 4);
	mg_report(&s, 7, 0);
	assert(s.c.pending == 4 && s.c.unmatched == 2);
}
int
main(void)
{
	single();
	bundle();
	duplicate();
	puts("PASS management completion and descriptor matching");
	return 0;
}
