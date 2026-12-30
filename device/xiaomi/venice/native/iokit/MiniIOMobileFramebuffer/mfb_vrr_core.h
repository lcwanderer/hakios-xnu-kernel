/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure-integer VRR / ProMotion mode property calculator for
 * MiniIOMobileFramebuffer (mfb-swap48).
 *
 * Matches AppleCLCD2 TimingElements / IOMFBDisplayRefresh encoding:
 *   - MinimumVariableRefreshRate / MaximumVariableRefreshRate: 16.16 Hz (hz << 16)
 *   - DiscreteMediaRefreshRates: OSArray of 16.16 Hz OSNumber entries
 *   - displayMinRefreshInterval / displayMaxRefreshInterval: Q0.32 seconds ((1<<32) / hz)
 *   - displayRefreshStep: max_interval - min_interval (0 when fixed/off)
 *
 * Safe under -mgeneral-regs-only (zero FP/SIMD, zero heap allocs).
 */
#ifndef VENICE_MFB_VRR_CORE_H
#define VENICE_MFB_VRR_CORE_H

#include <stdint.h>

#define MFB_VRR_OFF          0u
#define MFB_VRR_RANGE        1u
#define MFB_VRR_FIXED        2u
#define MFB_VRR_MIN_BASE_HZ  60u
#define MFB_VRR_NS_PER_SEC   1000000000ULL

struct mfb_vrr_params {
	uint32_t mode;
	uint32_t hz;
	uint32_t min_hz;
	uint32_t max_hz;
	uint32_t min_rate_q16;
	uint32_t max_rate_q16;
	uint32_t media_count;
	uint32_t media_q16[2];
	uint32_t min_interval;
	uint32_t max_interval;
	uint32_t step_interval;
	uint64_t min_ns;
	uint64_t max_ns;
	uint64_t step_ns;
};

static inline void
mfb_vrr_compute(uint32_t hz, uint32_t raw_vrr, struct mfb_vrr_params * out)
{
	uint32_t mode;
	uint32_t min_hz;
	uint32_t max_hz;

	if (hz < 1u || hz > 240u) {
		hz = MFB_VRR_MIN_BASE_HZ;
	}
	mode = (raw_vrr == MFB_VRR_OFF) ? MFB_VRR_OFF
	    : (raw_vrr == MFB_VRR_FIXED ? MFB_VRR_FIXED : MFB_VRR_RANGE);

	out->mode = mode;
	out->hz = hz;
	out->media_q16[0] = 0u;
	out->media_q16[1] = 0u;

	if (mode == MFB_VRR_OFF) {
		uint32_t interval = (uint32_t) ((1ULL << 32) / hz);
		uint64_t ns = MFB_VRR_NS_PER_SEC / hz;

		out->min_hz = 0u;
		out->max_hz = 0u;
		out->min_rate_q16 = 0u;
		out->max_rate_q16 = 0u;
		out->media_count = 0u;
		out->min_interval = interval;
		out->max_interval = interval;
		out->step_interval = 0u;
		out->min_ns = ns;
		out->max_ns = ns;
		out->step_ns = 0ULL;
		return;
	}

	if (mode == MFB_VRR_FIXED) {
		min_hz = hz;
		max_hz = hz;
	} else {
		min_hz = (hz > MFB_VRR_MIN_BASE_HZ) ? MFB_VRR_MIN_BASE_HZ : hz;
		max_hz = hz;
	}

	out->min_hz = min_hz;
	out->max_hz = max_hz;
	out->min_rate_q16 = min_hz << 16;
	out->max_rate_q16 = max_hz << 16;
	if (min_hz != max_hz) {
		out->media_count = 2u;
		out->media_q16[0] = min_hz << 16;
		out->media_q16[1] = max_hz << 16;
	} else {
		out->media_count = 1u;
		out->media_q16[0] = max_hz << 16;
	}
	out->min_interval = (uint32_t) ((1ULL << 32) / max_hz);
	out->max_interval = (uint32_t) ((1ULL << 32) / min_hz);
	out->step_interval = out->max_interval - out->min_interval;
	out->min_ns = MFB_VRR_NS_PER_SEC / max_hz;
	out->max_ns = MFB_VRR_NS_PER_SEC / min_hz;
	out->step_ns = out->max_ns - out->min_ns;
}

#endif /* VENICE_MFB_VRR_CORE_H */
