/* SPDX-License-Identifier: MIT */
#ifndef VENICE_CONTROL_THERMAL_H
#define VENICE_CONTROL_THERMAL_H

#include <stdint.h>

/* Each controller contributes a row of 16 deci-Celsius samples.
 * Mark absent readings with TH_NONE. Unused row tails are ignored. */
#define TH_NONE (-2730)
#define VENICE_TSENS_CONTROLLERS        7u
#define VENICE_TSENS_MAX_SENSORS        16u
#define VENICE_TSENS_TOTAL_SENSORS      60u

enum venice_thermal_domain {
	VENICE_TH_DOM_CPU = 0,
	VENICE_TH_DOM_GPU = 1,
	VENICE_TH_DOM_NSP = 2,
	VENICE_TH_DOM_SOC = 3,
};

struct venice_tsens_ctrl_info {
	uint8_t sensors;
	const uint8_t *domains;
};

static const uint8_t venice_tsens0_doms[12] = {
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
};

static const uint8_t venice_tsens1_doms[7] = {
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
	VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC,
};

static const uint8_t venice_tsens2_doms[6] = {
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
};

static const uint8_t venice_tsens3_doms[7] = {
	VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP,
	VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP,
};

static const uint8_t venice_tsens4_doms[9] = {
	VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP,
	VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP,
	VENICE_TH_DOM_NSP,
};

static const uint8_t venice_tsens5_doms[11] = {
	VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU,
	VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU,
	VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU,
};

static const uint8_t venice_tsens6_doms[8] = {
	VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC,
	VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC,
};

static const struct venice_tsens_ctrl_info venice_tsens_table[VENICE_TSENS_CONTROLLERS] = {
	{ 12u, venice_tsens0_doms },
	{ 7u, venice_tsens1_doms },
	{ 6u, venice_tsens2_doms },
	{ 7u, venice_tsens3_doms },
	{ 9u, venice_tsens4_doms },
	{ 11u, venice_tsens5_doms },
	{ 8u, venice_tsens6_doms },
};

struct venice_thermal_snapshot {
	uint32_t valid_count;
	int32_t hottest;
	uint32_t hottest_ctrl;
	uint32_t hottest_sensor;
	int32_t cpu_max;
	int32_t gpu_max;
	int32_t nsp_max;
	int32_t soc_max;
};
static inline void
venice_thermal_analyze(const int32_t *readings, uint32_t num_ctrls, struct venice_thermal_snapshot *out)
{
	uint32_t max_c = num_ctrls < VENICE_TSENS_CONTROLLERS ? num_ctrls : VENICE_TSENS_CONTROLLERS;

	out->valid_count = 0u;
	out->hottest = TH_NONE;
	out->hottest_ctrl = 0u;
	out->hottest_sensor = 0u;
	out->cpu_max = TH_NONE;
	out->gpu_max = TH_NONE;
	out->nsp_max = TH_NONE;
	out->soc_max = TH_NONE;

	for (uint32_t c = 0u; c < max_c; c++) {
		uint32_t cnt = venice_tsens_table[c].sensors;
		for (uint32_t s = 0u; s < cnt; s++) {
			int32_t t = readings[c * VENICE_TSENS_MAX_SENSORS + s];
			if (t == TH_NONE) {
				continue;
			}
			out->valid_count++;
			if (t > out->hottest) {
				out->hottest = t;
				out->hottest_ctrl = c;
				out->hottest_sensor = s;
			}
			uint8_t dom = venice_tsens_table[c].domains[s];
			if (dom == VENICE_TH_DOM_CPU && t > out->cpu_max) {
				out->cpu_max = t;
			} else if (dom == VENICE_TH_DOM_GPU && t > out->gpu_max) {
				out->gpu_max = t;
			} else if (dom == VENICE_TH_DOM_NSP && t > out->nsp_max) {
				out->nsp_max = t;
			} else if (dom == VENICE_TH_DOM_SOC && t > out->soc_max) {
				out->soc_max = t;
			}
		}
	}
}

#endif
