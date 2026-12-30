/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v173 non-handoff (!keep) Phase 1 selective shared-rail retention
 * helpers. All runtime flags default to 0 so v172 behavior and the BT-owned
 * keep == true (bt_chk=2) handoff path stay completely untouched.
 *
 * Bitmask (sanitized to 0x7f), applied ONLY when cbc_vote_phase == 1u && !keep
 * && allow_sleep on a clean p=1 teardown:
 *   bit 0 (0x01): keep S4C_E0 (idx=1, vrm_voted_mask bit 1)
 *   bit 1 (0x02): keep S7G_E0 (idx=2, vrm_voted_mask bit 2)
 *   bit 2 (0x04): keep S1J_E1 (idx=3, vrm_voted_mask bit 3)
 *   bit 3 (0x08): keep L2D_E0 (idx=4, vrm_voted_mask bit 4)
 *   bit 4 (0x10): keep L4G_E0 (idx=5, vrm_voted_mask bit 5)
 *   bit 5 (0x20): keep L6K_E1 (vrm_l6k_addr)
 *   bit 6 (0x40): keep C1A_E0 (rf_clk_addr)
 *
 * Never suppresses L3K_E1, vrm.wcal, BCM (CN0/SN3), WLAN_EN, PCIe teardown, or
 * final p=2 full unvote/restore. Zero MMIO, zero sleep, zero side effects.
 */
#ifndef VENICE_FIG_P173_H
#define VENICE_FIG_P173_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P173_KEEP_S4C      (1u << 0)
#define VENICE_P173_KEEP_S7G      (1u << 1)
#define VENICE_P173_KEEP_S1J      (1u << 2)
#define VENICE_P173_KEEP_L2D      (1u << 3)
#define VENICE_P173_KEEP_L4G      (1u << 4)
#define VENICE_P173_KEEP_L6K      (1u << 5)
#define VENICE_P173_KEEP_C1A      (1u << 6)
#define VENICE_P173_VRM_KEEP_MASK 0x1fu
#define VENICE_P173_MASK          0x7fu
#define VENICE_P173_LOG_MAX_BYTES 148u

#define VENICE_P173_LOG_FMT \
	"VENICE-WIFI6-P173: p=1 keep_mask=0x%x held=0x%x dropped=0x%x\n"

struct venice_p173_held {
	bool     ran;
	bool     active;
	uint32_t keep_mask;
	uint32_t held_mask;
	uint32_t dropped_mask;
	uint32_t vrm_mask;
	uint32_t vrm_addrs[8];
	uint32_t vrm_l6k_addr;
	uint32_t rf_clk_addr;
	uint32_t tcs_offset;
	uint64_t rsc_va;
};

static inline uint32_t
venice_p173_sanitize(uint32_t raw)
{
	return raw & VENICE_P173_MASK;
}

static inline uint32_t
venice_p173_vrm_bits(uint32_t p173_mask)
{
	return (venice_p173_sanitize(p173_mask) & VENICE_P173_VRM_KEEP_MASK) << 1u;
}

static inline uint32_t
venice_p173_compute(uint32_t raw_mask, uint32_t vrm_voted_mask, const uint32_t vrm_addrs[8],
    bool l6k_voted, uint32_t l6k_addr, bool rf_voted, uint32_t rf_addr,
    uint32_t *held_out, uint32_t *dropped_out)
{
	uint32_t avail = 0u;
	uint32_t req = venice_p173_sanitize(raw_mask);
	for (unsigned i = 0u; i < 5u; i++) {
		unsigned idx = i + 1u;
		if ((vrm_voted_mask & (1u << idx)) != 0u && vrm_addrs != 0 && vrm_addrs[idx] != 0u) {
			avail |= (1u << i);
		}
	}
	if (l6k_voted && l6k_addr != 0u) {
		avail |= VENICE_P173_KEEP_L6K;
	}
	if (rf_voted && rf_addr != 0u) {
		avail |= VENICE_P173_KEEP_C1A;
	}
	uint32_t held = avail & req;
	uint32_t dropped = avail & ~held;
	if (held_out != 0) {
		*held_out = held;
	}
	if (dropped_out != 0) {
		*dropped_out = dropped;
	}
	return held;
}

#endif
