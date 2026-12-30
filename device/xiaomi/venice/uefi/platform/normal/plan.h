// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure host calculations. No physical pointer dereferences or ownership grants.
#ifndef HAKI_NORMAL_PLAN_H
#define HAKI_NORMAL_PLAN_H
#include <stddef.h>
#include <stdint.h>

enum hkn_mode { HKN_DIAGNOSTIC = 1, HKN_COMPACT = 2, HKN_UPSTREAM = 3 };
enum hkn_status {
    HKN_OK=0, HKN_BAD_INPUT=-1, HKN_LAYOUT=-2, HKN_RANGE=-3,
    HKN_NO_SPACE=-4, HKN_TABLE_SIZE=-5, HKN_UNCLEARED_TABLES=-6,
    HKN_COMMAND=-7
};
struct hkn_request {
    uint64_t pa, bytes, image_low, image_high, entry, pool, pool_end, rd_bytes;
    uint32_t tree_bytes, mode;
};
struct hkn_plan {
    uint64_t va, extent, image_pa, image_end_pa, entry_pa, pool_pa;
    uint64_t rd_pa, dt_pa, dt_va, args_pa, args_va, top_pa;
    uint64_t normal_minimum, mapped_first_pa, mapped_end_pa;
    uint64_t l2_count, required_table_pages, software_page;
};
// Output is replaced only after complete validation. Geometry is not authority.
int hkn_layout(const struct hkn_request *request, struct hkn_plan *result);
// Build an in-memory ABI fixture from caller-provided public fields. Refuse a
// diagnostic-only geometry and never generate a boot payload or access hardware.
struct boot_args;
int hkn_args(const struct hkn_request *request, const char *command,
             size_t command_bytes, struct boot_args *result);
#endif
