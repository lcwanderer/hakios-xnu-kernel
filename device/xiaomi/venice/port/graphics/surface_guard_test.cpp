/* SPDX-License-Identifier: MIT */
/* Synthetic ownership changes only. A successful preflight still needs an owner check. */
#include "mfb_cost.h"
#include "surface_guard.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

struct Surface {
	unsigned id;
};

struct Slot {
	unsigned cookie;
	const Surface *surface;
	int buf;
};

static bool
eligible(unsigned request, unsigned last, const Surface *front, const Slot (&slots)[3], const Surface *current)
{
	if (!current || current->id != request || last != request || (front && front != current)) {
		return false;
	}
	unsigned owners = 0;
	for (const auto &slot : slots) {
		if (slot.cookie) {
			if (slot.surface != current || slot.buf != -1) {
				return false;
			}
			++owners;
		}
	}
	return owners == 1;
}

static void
ownership()
{
	const Surface a{2}, b{3};
	const Surface *objects[] = {nullptr, &a, &b};
	unsigned valid = 0, rejected = 0;
	for (unsigned mask = 0; mask < 8; mask++) {
		for (unsigned which = 0; which < 27; which++) {
			for (unsigned index = 0; index < 8; index++) {
				Slot slots[3]{};
				unsigned k = which;
				for (unsigned i = 0; i < 3; i++) {
					slots[i] = {mask & (1u << i), objects[k % 3], (index & (1u << i)) ? 0 : -1};
					k /= 3;
				}
				for (auto front : objects) {
					for (auto current : objects) {
						for (unsigned last : {2u, 3u}) {
							bool can = eligible(2, last, front, slots, current);
							bool skip = holdPreflight(2, last, front, slots) != 0;
							assert(!(can && skip));
							valid += can;
							rejected += skip;
						}
					}
				}
			}
		}
	}
	assert(valid && rejected);
	Slot slots[3] = {{1, &a, -1}, {}, {}};
	assert(!holdPreflight(2, 2, &a, slots));
	slots[1] = {2, &b, -1};
	assert(!eligible(2, 2, &a, slots, &a));
	assert(holdPreflight(2, 2, &a, slots) == 2);
	slots[1] = {};
	assert(!holdPreflight(2, 2, &a, slots));
}

static void
feedback()
{
	for (unsigned bits = 0; bits < 16; bits++) {
		assert(pressureReason(bits & 1, bits & 2, bits & 4, bits & 8) == ((bits & 1)      ? 0u
										     : (bits & 2) ? 1u
										     : (bits & 4) ? 2u
										     : (bits & 8) ? 3u
												  : 4u));
	}
	for (unsigned bits = 0; bits < 8; bits++) {
		for (unsigned a = 0; a < 4; a++) {
			for (unsigned b = 0; b < 4; b++) {
				for (unsigned c = 0; c < 4; c++) {
					auto mark = mfb_cost_fence(bits & 1, bits & 2, bits & 4, a, b, c);
					assert(bool(mark) == (mfb_depth_reason(bits & 1, bits & 2, bits & 4, a, b, c) == 0));
				}
			}
		}
	}
	for (unsigned bits = 0; bits < 4; bits++) {
		for (unsigned queued = 0; queued < 4; queued++) {
			for (unsigned a = 0; a < 4; a++) {
				for (unsigned b = 0; b < 4; b++) {
					for (unsigned elapsed : {0u, 200u, 16667u, 49999u, 50000u}) {
						MfbDepth d{};
						bool expected =
						    bits == 3 && a && b && a != b && queued == 2 && elapsed && elapsed < 50000u;
						assert(guardPressure(&d, bits & 1, bits & 2, a, b, queued, elapsed) == expected);
						if (!expected) {
							continue;
						}
						assert(pressureLimit(&d, 2, 3) == 1);
						assert(!guardPressure(&d, true, true, 1, 2, 2, 13000));
						for (unsigned i = 0; i < 6; i++) {
							pressureStep(&d, 2, 1, 1, 8500);
						}
						assert(!d.active && d.exited == 1);
					}
				}
			}
		}
	}
}
int
main()
{
	ownership();
	feedback();
	std::puts("Surface guard tests passed");
}
