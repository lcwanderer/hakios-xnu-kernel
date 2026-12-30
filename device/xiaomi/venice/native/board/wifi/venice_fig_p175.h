/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v175 diagnostics and A/B experiments (wifi_p175, default 0).
 * All runtime flags default to 0 so v174 behavior (and keep == true / v173)
 * stays completely untouched when wifi_p175 is omitted or 0.
 *
 * Bitmask (sanitized to 0x0f):
 *   bit 0 (0x01) VENICE_P175_REGDB_PATCH:    verified in-RAM XOR delta patch of
 *                                            staged regdb_xiaomi.bin to match
 *                                            stock AOSP regulatory DB digest.
 *   bit 1 (0x02) VENICE_P175_BTEN_LOW:       drive PMH0104 BT_EN (0x28d) low
 *                                            ONLY when bt bootarg is 0/unset,
 *                                            unconditionally restoring 0x40/
 *                                            0x44/0x46 on all exit/error/
 *                                            quiesce paths.
 *   bit 2 (0x04) VENICE_P175_INITHEX_BLIND:  capture blind INITHEX frames
 *                                            f=8..13 and f=24..28 (max 11
 *                                            frames, <= 1460 B/frame) without
 *                                            colliding with p174 f=16..20.
 *   bit 3 (0x08) VENICE_P175_HOST_CAP_FEAT0: set HOST_CAP feature_list |= 0x01
 *                                            (0x44 -> 0x45).
 *
 * Pure inline helpers only: zero MMIO, zero sleep, zero side effects.
 */
#ifndef VENICE_FIG_P175_H
#define VENICE_FIG_P175_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P175_REGDB_PATCH       (1u << 0)
#define VENICE_P175_BTEN_LOW          (1u << 1)
#define VENICE_P175_INITHEX_BLIND     (1u << 2)
#define VENICE_P175_HOST_CAP_FEAT0    (1u << 3)
#define VENICE_P175_MASK              0x0fu

#define VENICE_P175_BLIND_A_MIN_F     8u
#define VENICE_P175_BLIND_A_MAX_F     13u
#define VENICE_P175_BLIND_B_MIN_F     24u
#define VENICE_P175_BLIND_B_MAX_F     28u
#define VENICE_P175_BLIND_MAX_FRAMES  11u
#define VENICE_P175_BLIND_MAX_BYTES   1460u

#define VENICE_P175_LOG_MAX_BYTES     148u
#define VENICE_P175_LOG_FMT \
	"VENICE-WIFI6-P175: flags=0x%x regdb=%u bten=%u blind=%u feat=%u\n"
#define VENICE_P175_REGDB_LOG_FMT \
	"VENICE-WIFI6-P175-REGDB: ok=%u bytes=%u patched=%u\n"
#define VENICE_P175_BTEN_SKIP_FMT \
	"VENICE-WIFI6-P175-BTEN: skip=bt_on\n"
#define VENICE_P175_BTEN_LOG_FMT \
	"VENICE-WIFI6-P175-BTEN: pre=0x%x/0x%x post=0x%x/0x%x rest=0x%x/0x%x ok=%u\n"
#define VENICE_P175_FEAT_LOG_FMT \
	"VENICE-WIFI6-P175-FEAT: val=0x%llx\n"

struct venice_p175_bten_state {
	bool     attempted;
	bool     modified;
	bool     restored;
	bool     drive_ok;
	bool     ok;
	uint8_t  pre_st;
	uint8_t  orig_mode;
	uint8_t  orig_out;
	uint8_t  orig_en;
	uint8_t  post_st;
	uint8_t  post_out;
	uint8_t  post_en;
	uint8_t  rest_st;
	uint8_t  rest_mode;
	uint8_t  rest_out;
	uint8_t  rest_en;
	uint64_t obs_va;
	uint64_t wr_va;
};

static inline uint32_t
venice_p175_sanitize(uint32_t raw)
{
	return raw & VENICE_P175_MASK;
}

static inline bool
venice_p175_bten_should_run(uint32_t raw_flags, uint32_t bt_arg)
{
	return (venice_p175_sanitize(raw_flags) & VENICE_P175_BTEN_LOW) != 0u &&
	       bt_arg == 0u;
}

static inline bool
venice_p175_bten_skip_bt_on(uint32_t raw_flags, uint32_t bt_arg)
{
	return (venice_p175_sanitize(raw_flags) & VENICE_P175_BTEN_LOW) != 0u &&
	       bt_arg != 0u;
}

static inline int
venice_p175_blind_slot(uint32_t fidx)
{
	if (fidx >= VENICE_P175_BLIND_A_MIN_F && fidx <= VENICE_P175_BLIND_A_MAX_F) {
		return (int)(fidx - VENICE_P175_BLIND_A_MIN_F); /* 0..5 */
	}
	if (fidx >= VENICE_P175_BLIND_B_MIN_F && fidx <= VENICE_P175_BLIND_B_MAX_F) {
		return (int)(6u + (fidx - VENICE_P175_BLIND_B_MIN_F)); /* 6..10 */
	}
	return -1;
}

static inline bool
venice_p175_want_inithex_blind(uint32_t raw_flags, bool dt_ok, uint32_t fidx,
    uint32_t *blind_cnt, uint16_t *seen_mask)
{
	if ((venice_p175_sanitize(raw_flags) & VENICE_P175_INITHEX_BLIND) == 0u) {
		return false;
	}
	if (!dt_ok || blind_cnt == 0 || *blind_cnt >= VENICE_P175_BLIND_MAX_FRAMES) {
		return false;
	}
	int slot = venice_p175_blind_slot(fidx);
	if (slot < 0) {
		return false;
	}
	uint16_t bit = (uint16_t)(1u << (unsigned)slot);
	if (seen_mask != 0) {
		if ((*seen_mask & bit) != 0u) {
			return false;
		}
		*seen_mask = (uint16_t)(*seen_mask | bit);
	}
	(*blind_cnt)++;
	return true;
}

static inline uint64_t
venice_p175_feature_list(uint64_t base_feat, uint32_t raw_flags)
{
	if ((venice_p175_sanitize(raw_flags) & VENICE_P175_HOST_CAP_FEAT0) != 0u) {
		return base_feat | 0x01ULL;
	}
	return base_feat;
}

#endif
