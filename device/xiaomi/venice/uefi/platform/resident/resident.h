// SPDX-License-Identifier: BSD-2-Clause-Patent
// Half-open interval checks only. All addresses are numbers in supplied metadata.
// A zero mask confirms consistency of those inputs. It never grants physical RAM.
#ifndef HAKIOS_RESIDENT_H
#define HAKIOS_RESIDENT_H
#include <stddef.h>
#include <stdint.h>

#define HRM_IMAGE_BASE   UINT64_C(0xc7800000)
#define HRM_FD_BASE      UINT64_C(0xc7a00000)
#define HRM_WINDOW       UINT64_C(0xc8000000)
#define HRM_CAPACITY     UINT64_C(0x06000000)
#define HRM_SOURCE       UINT64_C(0xce000000)
#define HRM_STACK_LIMIT  UINT64_C(0xcff00000)
#define HRM_GKI          UINT64_C(0xd0000000)
#define HRM_GKI_BYTES    UINT64_C(0x02960000)
#define HRM_GKI_FILE     UINT64_C(42674688)
#define HRM_KERNEL_END   UINT64_C(0xd7800000)

struct hrm_span { uint64_t base, bytes; };
struct hrm_layout {
    struct hrm_span image, gki, dtb, initrd, window, source, stack;
    uint64_t copied_bytes;      // Android v4 kernel_size, excludes the 4096-byte file header
    uint64_t stock_file_bytes;  // Unmodified stock GKI, before Image tail padding
    uint64_t payload_bytes;     // XNUP bytes, excluding the reservation's unused suffix
    uint64_t top_offset;        // topOfKernelData minus window base, includes disk and argument space
};
struct hrm_handoff {
    struct hrm_span outer;      // Independently established incoming range, never inferred from the plan
    struct hrm_span fallback;   // Original GKI and every reserved byte of its Image extent
    struct hrm_span dtb, initrd;
};
struct hrm_desc {
    struct hrm_span span;
    uint64_t type, attribute;   // Normalized descriptors, lengths in bytes
};
struct hrm_claim { uint64_t base, pages, type, status; };
enum hrm_error {
    HRM_INVALID=1u, HRM_IMAGE=2u, HRM_FALLBACK=4u, HRM_DTB=8u, HRM_INITRD=16u,
    HRM_WINDOW_BAD=32u, HRM_SOURCE_BAD=64u, HRM_STACK=128u, HRM_BANK=256u,
    HRM_RESERVED=512u, HRM_MISMATCH=1024u, HRM_OLD_GKI=2048u,
    HRM_MAP=4096u, HRM_BEFORE=8192u, HRM_AFTER=16384u, HRM_CLAIM=32768u
};

// Pass only fixed exclusions applicable at the relevant handoff. If an
// unresolved interval must be protected, include it here. Every bad extent fails.
uint32_t hrm_geometry(const struct hrm_layout *p, const struct hrm_span *banks, size_t nbanks,
                      const struct hrm_span *excluded, size_t nexcluded);
uint32_t hrm_compare_handoff(const struct hrm_layout *p, const struct hrm_handoff *actual);
// Check adjacent snapshots bracketing one AllocateAddress call. Accept a merged
// LoaderData descriptor only if the old XNUP reservation accounts for the suffix.
uint32_t hrm_compare_maps(const struct hrm_layout *p,
                          const struct hrm_desc *before, size_t n_before,
                          const struct hrm_claim *claim,
                          const struct hrm_desc *after, size_t n_after);
#endif
