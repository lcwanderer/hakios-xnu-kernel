/* SPDX-License-Identifier: MIT */
/*
 * Model admitted requests in FIFO order. The producer may have one more
 * command prepared. It is not an admitted request until a slot is available.
 */
#include "surface_guard.h"
#include <cassert>
#include <cstdio>
#include <deque>

static MfbDepth
enter(unsigned mode)
{
	MfbDepth d{};
	for (unsigned i = 0; i < 5; ++i) {
		pressureStep(&d, mode, 3, 1, 16667);
		assert(!d.active);
	}
	pressureStep(&d, mode, 3, 1, 16667);
	assert(d.active && d.entered == 1);
	return d;
}

static void
thresholds()
{
	for (unsigned mode = 0; mode < 4; mode++) {
		for (unsigned async = 0; async < 2; async++) {
			for (unsigned depth = 1; depth <= 3; depth++) {
				for (unsigned hz : {60u, 90u, 120u}) {
					bool eligible = (mode == 1 || mode == 2) && async && depth == 3 && hz == 120;
					assert(pressureEligible(mode, async, depth, hz) == eligible);
				}
			}
		}
	}
	for (unsigned mode : {1u, 2u}) {
		MfbDepth d{};
		for (unsigned i = 0; i < 100; ++i) {
			pressureStep(&d, mode, 3, 1, 16666);
			assert(!d.active);
		}
		d = enter(mode);
		assert(pressureLimit(&d, mode, 3) == (mode == 1 ? 2u : 1u));
		assert(pressureLimit(&d, mode, 1) == 1);
		assert(pressureLimit(&d, mode, 2) == 2);
		for (unsigned i = 0; i < 5; ++i) {
			pressureStep(&d, mode, 2, 1, 12499);
			assert(d.active);
		}
		pressureStep(&d, mode, 2, 1, 12500);
		assert(d.active && !d.relief);
		for (unsigned i = 0; i < 6; ++i) {
			pressureStep(&d, mode, 2, 1, 12499);
		}
		assert(!d.active && d.exited == 1);
	}
	MfbDepth d = enter(2);
	for (unsigned i = 0; i < 1000; i++) {
		pressureStep(&d, 2, 1, 1, 22892);
	}
	assert(d.active);
	pressureStep(&d, 2, 1, 0, 22892);
	assert(!d.active);
	d = enter(2);
	pressureStep(&d, 2, 3, 1, 50000);
	assert(!d.active);
	d = enter(1);
	pressureStep(&d, 1, 2, 1, 90000);
	assert(!d.active);
}

static void
fifo()
{
	uint32_t seed = 178;
	unsigned accepted = 0, retired = 0;
	std::deque<uint32_t> pending;
	MfbDepth d{};
	for (unsigned i = 0; i < 1000000; ++i) {
		seed = seed * 1664525u + 1013904223u;
		if ((seed & 3u) && pending.size() < pressureLimit(&d, 2, 3)) {
			pending.push_back(accepted++);
		}
		if (!pending.empty() && (seed >> 30)) {
			auto occupied = static_cast<unsigned>(pending.size());
			pressureStep(&d, 2, occupied, (seed >> 4) & 1u, seed % 54000u);
			assert(retired++ == pending.front());
			pending.pop_front();
		}
		assert(accepted - retired == pending.size() && pending.size() <= 3);
		assert(d.entered - d.exited == d.active);
	}
	assert(d.entered);
	while (!pending.empty()) {
		assert(retired++ == pending.front());
		pending.pop_front();
	}
	assert(accepted == retired);
}

int
main()
{
	thresholds();
	fifo();
	std::puts("Display queue tests passed");
}
