/* SPDX-License-Identifier: MIT */
/* Exercise the worker with synthetic ticks, pauses and thermal cancellation. */
#include "../peripherals/control/frame_gate.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static struct dv_frame_gate dv_fg;
static unsigned phase;
static bool
step(uint64_t t, unsigned hints, unsigned base, bool changed, bool cool)
{
	bool rc = dv_fg_request(&dv_fg, t, hints, base, changed, cool, &phase);
	assert(phase == base || (base == 0 && phase == 1 && cool && dv_fg.enabled));
	if (base == 2u) {
		assert(phase == 2u);
	}
	return rc;
}
static void
reset(void)
{
	dv_fg = (struct dv_frame_gate){.enabled = true};
}
static void
train(uint64_t t)
{
	assert(!step(t, 1, 0, false, true));
	assert(!step(t + 16000, 1, 0, false, true));
	assert(step(t + 48000, 1, 0, false, true) && phase == 1);
}
int
main(void)
{
	/* Default off, no changes to requests. */
	for (unsigned i = 1; i < 5000; i++) {
		unsigned base = i % 3;
		bool changed = (i % 17) == 0;
		assert(step(i * 8000ULL, i % 4, base, changed, true) == changed && phase == base);
	}
	/* Single or two isolated frames must not elevate. */
	reset();
	for (unsigned i = 1; i < 100; i++) {
		assert(!step(i * 100000ULL, 1, 0, false, true));
		assert(!step(i * 100000ULL + 10000, 1, 0, false, true));
	}
	/* Repeat same tick, zero hints, stale time and wrap. */
	reset();
	assert(!step(1, 1, 0, false, true));
	assert(!step(1, 1, 0, false, true));
	assert(!step(1, 1, 0, false, true));
	assert(!step(100, 0, 0, false, true));
	assert(!step(0, 5, 0, false, true));
	train(10000);
	assert(step(2, 1, 0, false, true) && phase == 0);
	reset();
	train(UINT64_MAX - 100000);
	assert(step(30, 1, 0, false, true) && phase == 0);
	/* 50ms active boundary. */
	reset();
	assert(!step(1000, 1, 0, false, true));
	assert(!step(51000, 1, 0, false, true));
	assert(step(101000, 1, 0, false, true) && phase == 1);
	assert(!step(356999, 0, 0, false, true) && phase == 1);
	assert(step(357000, 0, 0, false, true) && phase == 0);
	assert(!step(357001, 0, 0, false, true));
	reset();
	for (unsigned i = 1; i < 20; i++) {
		assert(!step(i * 50001, 1, 0, false, true));
	}
	/* Original pulse always outranks this hint. */
	reset();
	train(10000);
	assert(step(65000, 1, 2, true, true) && phase == 2);
	assert(step(81000, 1, 1, true, true) && phase == 1);
	/* Heat cancels immediately. One post-guard recheck for DDR's 250ms hysteresis. */
	reset();
	train(10000);
	assert(step(65000, 1, 0, false, false) && phase == 0);
	assert(!step(66000, 1, 0, false, false) && phase == 0);
	assert(!step(313999, 1, 0, false, false) && phase == 0);
	assert(step(314000, 1, 0, false, false) && phase == 0);
	assert(!step(314001, 1, 0, false, false) && phase == 0);
	assert(dv_fg.rechecks == 1 && dv_fg.load_calls == 1 && dv_fg.idle_calls == 2);
	/* Repeated wake and heat cannot bypass the admission test. */
	reset();
	for (unsigned i = 1; i < 1000; i++) {
		assert(!step(i * 16000, 1, 0, false, false) && phase == 0);
	}
	train(18000000);
	dv_fg_reset_window(&dv_fg);
	dv_fg.active = false;
	dv_fg.promoted = 0;
	assert(!step(18080000, 1, 0, false, true));
	/* Synthetic frame streams only, all bins have one hint at most. */
	for (unsigned period = 1; period <= 3; period++) {
		reset();
		for (unsigned i = 1; i <= 600; i++) {
			bool notify = step(i * 16000ULL, i % period == 0, 0, false, true);
			assert(notify == (i == 3 * period));
			if (i >= 3 * period) {
				assert(phase == 1);
			}
		}
		for (unsigned i = 601; i <= 618; i++) {
			bool notify = step(i * 16000ULL, 0, 0, false, true);
			assert(notify == (i == 616));
		}
		assert(dv_fg.load_calls == 1 && dv_fg.idle_calls == 1 && !dv_fg.active);
	}
	/* A primary LOAD across a brief pulse must not strand our vote. */
	reset();
	train(10000);
	assert(step(60000, 0, 1, true, true));
	assert(step(62000, 0, 0, true, false) && phase == 0);
	assert(step(314000, 0, 0, false, true) && phase == 0);
	puts("Frame hint tests passed");
}
