/* SPDX-License-Identifier: MIT */
/* The history wraps before a trigger, and drains exactly once afterwards. */
#include "mfb_cost.h"
#include <cassert>
#include <cstdio>
int
main()
{
	MfbCostRing r{};
	MfbCostSample s{};
	assert(!mfb_cost_push(&r, 0, &s) && !r.count);
	assert(!mfb_cost_next(&r));
	for (unsigned i = 0; i < 30000; i++) {
		s.interval = (i == 10 || i == 100 || i == 101 || i == 29999) ? 90000 : 9700;
		s.seq = i;
		assert(!mfb_cost_push(&r, 1, &s) && !r.fired);
		assert(!mfb_cost_next(&r));
	}
	s.interval = 35000;
	for (unsigned j = 0; j < 96; j++) {
		s.seq = j + 30000;
		assert(mfb_cost_push(&r, 1, &s) == (j == 95) && r.fired);
		if (j < 95) {
			assert(!mfb_cost_next(&r));
		}
	}
	assert(!mfb_cost_push(&r, 1, &s));
	for (unsigned k = 0; k < 128; k++) {
		const auto *p = mfb_cost_next(&r);
		assert(p && p->seq == 29968 + k);
	}
	assert(!mfb_cost_next(&r) && !mfb_cost_push(&r, 1, &s));
	r = {};
	for (unsigned j = 0; j < 400; j++) {
		s.interval = 40000;
		assert(!mfb_cost_push(&r, 1, &s) && !r.fired);
	}
	r = {};
	s.shown = 154999999;
	assert(!mfb_cost_push(&r, 155, &s) && !r.count);
	s.shown++;
	for (unsigned k = 0; k < 128; k++) {
		assert(mfb_cost_push(&r, 155, &s) == (k == 127));
	}
	assert(mfb_cost_next(&r)->shown == 155000000);
	for (unsigned f = 0; f < 8; f++) {
		assert(mfb_cost_fence(f & 1, f & 2, f & 4, 123, 123, 123) == (f == 7 ? 123u : 0u));
	}
	assert(!mfb_cost_fence(1, 1, 1, 0, 0, 0));
	assert(!mfb_cost_fence(1, 1, 1, 5, 6, 6));
	assert(!mfb_cost_fence(1, 1, 1, 5, 5, 6));
	assert(mfb_cost_delta(65535) == 65535 && mfb_cost_delta(1ull << 36) == UINT32_MAX);

	std::puts("Frame history tests passed");
}
