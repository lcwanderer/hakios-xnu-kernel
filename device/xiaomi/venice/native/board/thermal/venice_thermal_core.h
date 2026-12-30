/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice", Xiaomi 18 M261DB) TSENS v2 controller & thermal-zone table.
 *
 * Verified from live android.fdt:
 *   7 qcom,tsens-v2 controllers, 60 total sensors:
 *     - tsens0 (TM 0x0c22b000, SROT 0x0c222000, 12 sensors): CPU2..CPU7 cores
 *     - tsens1 (TM 0x0c22c000, SROT 0x0c223000,  7 sensors): cpullc-0..1, qmx-0..4
 *     - tsens2 (TM 0x0c22d000, SROT 0x0c224000,  6 sensors): CPU0..CPU1 clusters
 *     - tsens3 (TM 0x0c22e000, SROT 0x0c225000,  7 sensors): nspq6/vxu/llv
 *     - tsens4 (TM 0x0c22f000, SROT 0x0c226000,  9 sensors): nspmxu*
 *     - tsens5 (TM 0x0c230000, SROT 0x0c227000, 11 sensors): gpu-0..2, gpuss-0..1
 *     - tsens6 (TM 0x0c231000, SROT 0x0c228000,  8 sensors): mdmss-0..3, camera-0..1, video, ddr
 *
 * Read-only TM status register: TSENS_STATUS(s) = 0xa0 + 4 * s, valid bit (1 << 21),
 * 12-bit signed tenths of a degree Celsius (deci-Celsius).
 */
#ifndef _VENICE_THERMAL_CORE_H
#define _VENICE_THERMAL_CORE_H

#include <stdint.h>
#include "thermal_core.h"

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
	uint32_t tm_phys;
	uint32_t srot_phys;
	uint8_t sensors;
	const char *const *names;
	const uint8_t *domains;
};

static const char *const venice_tsens0_names[12] = {
	"cpu-3-0", "cpu-3-1", "cpu-5-0", "cpu-5-1", "cpu-7-0", "cpu-7-1",
	"cpu-2-0", "cpu-2-1", "cpu-4-0", "cpu-4-1", "cpu-6-0", "cpu-6-1",
};
static const uint8_t venice_tsens0_doms[12] = {
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
};

static const char *const venice_tsens1_names[7] = {
	"cpullc-0", "cpullc-1", "qmx-0", "qmx-1", "qmx-2", "qmx-3", "qmx-4",
};
static const uint8_t venice_tsens1_doms[7] = {
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
	VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC,
};

static const char *const venice_tsens2_names[6] = {
	"cpu-0-0", "cpu-0-1", "cpu-0-2", "cpu-1-0", "cpu-1-1", "cpu-1-2",
};
static const uint8_t venice_tsens2_doms[6] = {
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
	VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU, VENICE_TH_DOM_CPU,
};

static const char *const venice_tsens3_names[7] = {
	"nspq6", "nspvxu-0", "nspvxu-1", "nspllv-0-0", "nspllv-0-1", "nspllv-1-0", "nspllv-1-1",
};
static const uint8_t venice_tsens3_doms[7] = {
	VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP,
	VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP,
};

static const char *const venice_tsens4_names[9] = {
	"nspmxutop", "nspmxu0-0-0", "nspmxu0-0-1", "nspmxu0-1-0", "nspmxu0-1-1",
	"nspmxu1-0-0", "nspmxu1-0-1", "nspmxu1-1-0", "nspmxu1-1-1",
};
static const uint8_t venice_tsens4_doms[9] = {
	VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP,
	VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP, VENICE_TH_DOM_NSP,
	VENICE_TH_DOM_NSP,
};

static const char *const venice_tsens5_names[11] = {
	"gpu-0-0", "gpu-0-1", "gpu-0-2", "gpu-1-0", "gpu-1-1", "gpu-1-2",
	"gpu-2-0", "gpu-2-1", "gpu-2-2", "gpuss-0", "gpuss-1",
};
static const uint8_t venice_tsens5_doms[11] = {
	VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU,
	VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU,
	VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU, VENICE_TH_DOM_GPU,
};

static const char *const venice_tsens6_names[8] = {
	"mdmss-0", "mdmss-1", "mdmss-2", "mdmss-3", "camera-0", "camera-1", "video", "ddr",
};
static const uint8_t venice_tsens6_doms[8] = {
	VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC,
	VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC, VENICE_TH_DOM_SOC,
};

static const struct venice_tsens_ctrl_info venice_tsens_table[VENICE_TSENS_CONTROLLERS] = {
	{ 0x0c22b000u, 0x0c222000u, 12u, venice_tsens0_names, venice_tsens0_doms },
	{ 0x0c22c000u, 0x0c223000u,  7u, venice_tsens1_names, venice_tsens1_doms },
	{ 0x0c22d000u, 0x0c224000u,  6u, venice_tsens2_names, venice_tsens2_doms },
	{ 0x0c22e000u, 0x0c225000u,  7u, venice_tsens3_names, venice_tsens3_doms },
	{ 0x0c22f000u, 0x0c226000u,  9u, venice_tsens4_names, venice_tsens4_doms },
	{ 0x0c230000u, 0x0c227000u, 11u, venice_tsens5_names, venice_tsens5_doms },
	{ 0x0c231000u, 0x0c228000u,  8u, venice_tsens6_names, venice_tsens6_doms },
};

struct venice_thermal_snapshot {
	uint32_t valid_count;
	int32_t hottest;
	uint32_t hottest_ctrl;
	uint32_t hottest_sensor;
	const char *hottest_name;
	int32_t cpu_max;
	int32_t gpu_max;
	int32_t nsp_max;
	int32_t soc_max;
};

static inline const char *
venice_thermal_zone_name(uint32_t ctrl, uint32_t sensor)
{
	if (ctrl < VENICE_TSENS_CONTROLLERS && sensor < venice_tsens_table[ctrl].sensors) {
		return venice_tsens_table[ctrl].names[sensor];
	}
	return "unknown";
}

static inline void
venice_thermal_analyze(const int32_t *readings, uint32_t num_ctrls, struct venice_thermal_snapshot *out)
{
	uint32_t max_c = num_ctrls < VENICE_TSENS_CONTROLLERS ? num_ctrls : VENICE_TSENS_CONTROLLERS;

	out->valid_count = 0u;
	out->hottest = TH_NONE;
	out->hottest_ctrl = 0u;
	out->hottest_sensor = 0u;
	out->hottest_name = "none";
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
				out->hottest_name = venice_tsens_table[c].names[s];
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

#endif /* _VENICE_THERMAL_CORE_H */
