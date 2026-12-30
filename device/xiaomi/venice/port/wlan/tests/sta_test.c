/* SPDX-License-Identifier: MIT */
#include "hakios/wlan/credits.h"
#include "hakios/wlan/policy.h"
#include "hakios/wlan/sta.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void
station(void)
{
	uint8_t d[FIG_STA_DESC_BYTES] = {0}, e[96] = {0}, copy[sizeof(d)];
	uint8_t *ip = e + 14;
	fig_w32_le(d + 8, 1u << 7);
	fig_w32_le(d + 20, 7);
	fig_w32_le(d + 24, 1u << 31);
	fig_w32_le(d + 44, 3);
	e[12] = 8;
	ip[0] = 0x46; /* IPv4 with four bytes of options. */
	ip[3] = 32;
	ip[9] = 17;
	ip[27] = 67;
	assert(fig_sta_classify(d, sizeof(d), e, 46));
	assert(fig_r32_le(d + 20) == ((uint32_t)FIG_STA_IPV4 << 16 | 7u));
	assert(fig_r32_le(d + 24) == ((1u << 31) | (1u << 24) | (67u << 8) | 17u));
	assert(fig_r32_le(d + 44) == ((1u << 9) | 3u));
	assert(!fig_sta_apply_index(d, sizeof(d), 1, false, 4));
	assert(!fig_sta_apply_index(d, sizeof(d), 2, true, 4));
	assert(fig_sta_apply_index(d, sizeof(d), 1, true, 4));
	assert(!fig_sta_apply_index(d, sizeof(d), 1, true, 5) && d[16] == 4);
	assert(!fig_sta_select_address(d, sizeof(d), 2));
	assert(fig_sta_select_address(d, sizeof(d), 1));
	assert(fig_r32_le(d + 16) == ((2u << 21) | 4u));
	for (size_t i = 14; i < 46; i++) {
		assert(fig_sta_classify(d, sizeof(d), e, i));
		assert((fig_r32_le(d + 24) & 0xffff00u) == 0);
	}
	ip[6] = 0x20;
	assert(fig_sta_classify(d, sizeof(d), e, 46));
	assert((fig_r32_le(d + 24) & 0xffffffu) == 17u);
	memset(ip, 0, sizeof(e) - 14);
	e[0] = 1;
	e[12] = 0x86;
	e[13] = 0xdd;
	ip[0] = 0x60;
	ip[5] = 20;
	ip[6] = 6;
	ip[42] = 1;
	ip[43] = 187;
	assert(fig_sta_classify(d, sizeof(d), e, 74));
	assert((fig_r32_le(d + 24) & 0x07ffffffu) == ((3u << 24) | (443u << 8) | 6u));
	ip[6] = 44;
	assert(fig_sta_classify(d, sizeof(d), e, 74));
	assert((fig_r32_le(d + 24) & 0x00ffffffu) == 44u);
	memset(e, 255, 6);
	e[12] = 8;
	e[13] = 6;
	assert(fig_sta_classify(d, sizeof(d), e, sizeof(e)));
	assert((fig_r32_le(d + 24) & 0x07ffffffu) == (7u << 24));
	memcpy(copy, d, sizeof(d));
	assert(!fig_sta_classify(d, sizeof(d) - 1, e, sizeof(e)));
	assert(!fig_sta_classify(d, sizeof(d), e, 13));
	e[12] = 0x81;
	e[13] = 0;
	assert(!fig_sta_classify(d, sizeof(d), e, sizeof(e)));
	assert(!memcmp(copy, d, sizeof(d)));
	unsigned ver = 0;
	bool ext = false;
	assert(fig_sta_rx_metadata(true, true, 4u << 26, &ver, &ext) && ver == 4 && ext);
	assert(fig_sta_rx_metadata(true, true, 3u << 26, &ver, &ext) && ver == 2 && !ext);
	assert(fig_sta_rx_metadata(false, false, 1, &ver, &ext) && ver == 1 && !ext);
	assert(!fig_sta_rx_metadata(false, false, 0, &ver, &ext) && !ver && !ext);
}

static void
credits(void)
{
	assert(FIG_RELEASE_NENT == 512u && FIG_RELEASE_WORDS == 2048u);
	for (unsigned a = 0; a < FIG_RELEASE_NENT; a++) {
		for (unsigned b = 0; b < FIG_RELEASE_NENT; b++) {
			unsigned used = (a + FIG_RELEASE_NENT - b) % FIG_RELEASE_NENT;
			assert(fig_pending(4 * a, 4 * b) == used);
			for (unsigned need = 1; need <= 4; need++) {
				assert(fig_room(a * 4, b * 4, need) == (used + need < FIG_RELEASE_NENT));
			}
		}
	}
	assert(!fig_room(0, 0, 0));
	assert(!fig_room(0, 0, 512));
	assert(!fig_room(1, 0, 1));
	assert(!fig_room(0, 2048, 1));
	struct fig_queue q = {.confirmed = 2040};
	assert(fig_refresh(&q, 8, 4, 0, 4));
	assert(!fig_refresh(&q, 8, 4, 8, 4));    /* unpublished item */
	assert(!fig_refresh(&q, 8, 4, 2044, 4)); /* old completion */
	assert(q.invalid == 2 && q.confirmed == 0);
	assert(!fig_refresh(&q, 2044, 2040, 0, 1));
	assert(q.full == 1 && q.refresh == 2);
	q.invalid = UINT32_MAX;
	assert(!fig_refresh(&q, 1, 0, 0, 1) && q.invalid == UINT32_MAX);
	struct fig_release_status s = fig_release_classify(1, 2, 19u << 16, 0xc0, 3, 1, 2, 3);
	assert(s.valid && s.en && s.init && s.base_ok && s.sz_ok && s.tp_ok && s.avail == 19);
	s = fig_release_classify(UINT32_MAX, 2, 0, 0xc0, 3, 1, 2, 3);
	assert(!s.valid);
	s = fig_release_classify(1, 2, 0, 0, 3, 1, 2, 4);
	assert(s.valid && !s.en && !s.tp_ok);
}

static void
policy(void)
{
	assert(!wifi_dhcp_bootargs_enabled(NULL));
	assert(!wifi_dhcp_bootargs_enabled("wifi=0 xwifi=1 wifi=10"));
	assert(wifi_dhcp_bootargs_enabled("other=0\twifi=2\n"));
	assert(wifi_dhcp_target(2, 2, 1, true));
	assert(!wifi_dhcp_target(2, 2, 2, true));
	assert(!wifi_dhcp_target(1, 2, 1, true));
	assert(!wifi_dhcp_target(0, 0, 1, true));
	assert(!wifi_dhcp_target(2, 2, 1, false));
}
int
main(void)
{
	station();
	credits();
	policy();
	puts("PASS station metadata, queue wrap and interface policy");
	return 0;
}
