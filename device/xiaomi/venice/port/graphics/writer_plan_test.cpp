/* SPDX-License-Identifier: MIT */
/*
 * Compare a full walk with a repeated walk through the index. The table of
 * current owners can change on every iteration. Only descriptors are stable.
 */
#include "writer_plan.h"
#include <cassert>
#include <cstdio>
#include <vector>

constexpr unsigned readOnly = 1;
constexpr unsigned write = 2;
constexpr unsigned limit = 8192;
struct Entry {
	unsigned handle, flags;
};
struct Table {
	bool busy[8];
};

static unsigned
first_blocker(const std::vector<Entry> &entries, const Table &table, const WriterPlan *plan)
{
	auto count = plan && plan->valid ? plan->count : static_cast<unsigned>(entries.size());
	for (unsigned rank = 0; rank < count; rank++) {
		unsigned i = plan && plan->valid ? plan->index[rank] : rank;
		assert(i < entries.size());
		const Entry &e = entries[i];
		if (e.handle >= 8) {
			continue;
		}
		if (table.busy[e.handle] && ((e.flags & write) || !(e.flags & (readOnly | write)))) {
			return i;
		}
	}
	return static_cast<unsigned>(entries.size());
}

static void
compare(const std::vector<Entry> &entries)
{
	WriterPlan plan{};
	buildWriterPlan(&plan, entries.data(), static_cast<uint32_t>(entries.size()), limit, readOnly);
	for (unsigned mask = 0; mask < 256; mask++) {
		Table table{};
		for (unsigned i = 0; i < 8; i++) {
			table.busy[i] = (mask & (1u << i)) != 0;
		}
		assert(first_blocker(entries, table, nullptr) == first_blocker(entries, table, &plan));
	}
}

int
main()
{
	WriterPlan p{};
	std::vector<Entry> entries(128, Entry{2, readOnly});
	buildWriterPlan(&p, entries.data(), 128, limit, readOnly);
	assert(!p.valid && !p.overflow);
	for (unsigned i = 0; i < 32; i++) {
		entries[3 * i] = {i % 8, i % 2 ? 0u : 0x8001u};
	}
	buildWriterPlan(&p, entries.data(), 128, limit, readOnly);
	assert(p.valid && p.count == 32);
	for (unsigned i = 0; i < p.count; i++) {
		assert(p.index[i] == 3 * i);
	}
	compare(entries);
	entries[127] = {1, write};
	buildWriterPlan(&p, entries.data(), 128, limit, readOnly);
	assert(p.overflow && !p.valid && p.count == 0);
	compare(entries);
	buildWriterPlan(&p, entries.data(), limit + 1, limit, readOnly);
	assert(!p.valid);
	buildWriterPlan(&p, entries.data(), UINT16_MAX + 1u, UINT32_MAX, readOnly);
	assert(!p.valid);
	buildWriterPlan(&p, entries.data(), 128, limit, 0);
	assert(!p.valid);
	buildWriterPlan<Entry>(&p, nullptr, 1, limit, readOnly);
	assert(!p.valid);
	for (unsigned size : {1u, 7u, 8u, 31u, 32u, 33u, 64u, 128u, 512u, limit}) {
		entries.assign(size, Entry{2, readOnly});
		for (unsigned flag : {0u, 1u, 2u, 3u, 0x8000u, 0x8001u, 0x8002u, 0xffffu}) {
			entries.back() = {0, flag};
			compare(entries);
		}
	}
	uint32_t seed = 54;
	for (unsigned trial = 0; trial < 2048; trial++) {
		entries.assign(8u + trial % 260u, Entry{1, readOnly});
		for (auto &e : entries) {
			seed = seed * 1664525u + 1013904223u;
			if (seed % 13u == 0u) {
				e = {seed % 8u, (seed >> 11) & 0x8003u};
			}
			if (seed % 31u == 0u) {
				e.handle = 9;
			}
		}
		entries.back() = {0, write};
		compare(entries);
	}
	std::puts("Writer index tests passed");
}
