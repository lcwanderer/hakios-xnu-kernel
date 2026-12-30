/* SPDX-License-Identifier: APSL-2.0 */
/* Cooperative DDR/LLCC RPMh bandwidth scaling entry for the central DVFS worker.
 * Returns 0 on applied/deduplicated vote or negative Darwin errno.
 * VENICE_DDR_EXIT closes runtime admission; hakios_ddr_quiesce() retains
 * exclusive ownership of the loader return handback vote. */
#ifndef VENICE_DDR_COOPERATE_H
#define VENICE_DDR_COOPERATE_H
enum venice_ddr_phase {
	VENICE_DDR_IDLE       = 0, /* Screen-on active idle: 2092 MHz DDR /  600 MHz LLCC */
	VENICE_DDR_LOAD       = 1, /* Sustained multi-core:  3686 MHz DDR / 1066 MHz LLCC */
	VENICE_DDR_TOUCH      = 2, /* 5.01 GHz Prime burst:  5333 MHz DDR / 1350 MHz LLCC */
	VENICE_DDR_EXIT       = 3, /* Quiesce / close cooperative entry */
	VENICE_DDR_DEEP_IDLE  = 4, /* Screen-off deep idle:   547 MHz DDR /  282 MHz LLCC */
	VENICE_DDR_AUDIO_SAFE = 5, /* Screen-off audio safe: 1353 MHz DDR /  350 MHz LLCC */
};
#ifdef __cplusplus
extern "C" {
#endif
int venice_ddr_cooperate(unsigned phase);
#ifdef __cplusplus
}
#endif
#endif
