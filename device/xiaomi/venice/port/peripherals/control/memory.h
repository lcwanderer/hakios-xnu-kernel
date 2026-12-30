/* SPDX-License-Identifier: MIT */
#ifndef VENICE_CONTROL_MEMORY_H
#define VENICE_CONTROL_MEMORY_H

#include <stdint.h>
#include <stddef.h>

enum venice_ddr_phase {
	VENICE_DDR_IDLE       = 0, /* Screen-on active idle: 2092 MHz DDR /  600 MHz LLCC */
	VENICE_DDR_LOAD       = 1, /* Sustained multi-core:  3686 MHz DDR / 1066 MHz LLCC */
	VENICE_DDR_TOUCH      = 2, /* 5.01 GHz Prime burst:  5333 MHz DDR / 1350 MHz LLCC */
	VENICE_DDR_EXIT       = 3, /* Quiesce / close cooperative entry */
	VENICE_DDR_DEEP_IDLE  = 4, /* Screen-off deep idle:   547 MHz DDR /  282 MHz LLCC */
	VENICE_DDR_AUDIO_SAFE = 5, /* Screen-off audio safe: 1353 MHz DDR /  350 MHz LLCC */
};

/* Host subset of the bandwidth manager descriptor. */
struct cmd_db_bcm { uint32_t width, unit; };

static inline void
ddr_phase_profile(unsigned phase, uint32_t *ddr_khz, uint32_t *llcc_khz, uint32_t *pct, unsigned *rank)
{
	switch (phase) {
	case VENICE_DDR_DEEP_IDLE:
		*ddr_khz = 547000u;
		*llcc_khz = 282000u;
		*pct = 12u;
		*rank = 0u;
		break;
	case VENICE_DDR_AUDIO_SAFE:
		*ddr_khz = 1353000u;
		*llcc_khz = 350000u;
		*pct = 25u;
		*rank = 1u;
		break;
	case VENICE_DDR_IDLE:
		*ddr_khz = 2092000u;
		*llcc_khz = 600000u;
		*pct = 40u;
		*rank = 2u;
		break;
	case VENICE_DDR_LOAD:
		*ddr_khz = 3686000u;
		*llcc_khz = 1066000u;
		*pct = 72u;
		*rank = 3u;
		break;
	case VENICE_DDR_TOUCH:
	default:
		*ddr_khz = 5333000u;
		*llcc_khz = 1350000u;
		*pct = 100u;
		*rank = 4u;
		break;
	}
}

static inline uint32_t
ddr_calc_bcm_vote(const struct cmd_db_bcm *aux, uint32_t target_khz, uint32_t pct, uint32_t max_vote)
{
	uint64_t raw;

	if (max_vote == 0u) {
		return 0u;
	}
	if (pct >= 100u) {
		return max_vote;
	}
	if (aux != NULL && aux->unit >= 100000u && aux->width != 0u) {
		uint32_t unit_khz = aux->unit / 1000u;
		raw = ((uint64_t)aux->width * (uint64_t)target_khz) / (uint64_t)unit_khz;
	} else {
		raw = ((uint64_t)max_vote * (uint64_t)pct + 99ull) / 100ull;
	}
	if (raw < 1ull) {
		raw = 1ull;
	}
	if (raw > (uint64_t)max_vote) {
		raw = (uint64_t)max_vote;
	}
	return (uint32_t)raw;
}

#endif
