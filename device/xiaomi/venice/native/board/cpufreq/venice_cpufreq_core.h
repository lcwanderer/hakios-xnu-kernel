/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure C SCMI boot-arg policy and level-selection helpers for SM8950 ("venice",
 * Xiaomi 18 M261DB) Oryon CPU frequency scaling.
 *
 * Verified against live R295 SM8950 PDP SCMI telemetry (protocol 4.0, 3 domains):
 *   shmem = 0x81f08080 (0x80), mailbox = 0x19990000 (0x1000), doorbell = 0x104
 *   d0 (Prime,  2 cores): sust=4704000kHz@33, lim=36..0, now=21
 *   d1 (Gold A, 3 cores): sust=3744000kHz@29, lim=29..0, now=14
 *   d2 (Gold B, 3 cores): sust=4032000kHz@33, lim=33..0, now=16
 *
 * Shared by src/board/cpufreq.c and host unit tests (test/). Zero XNU headers.
 */
#ifndef _VENICE_CPUFREQ_CORE_H
#define _VENICE_CPUFREQ_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_SCMI_SHMEM_PA            UINT32_C(0x81f08080)
#define VENICE_SCMI_MAILBOX_PA          UINT32_C(0x19990000)
#define VENICE_SCMI_DOORBELL_OFF        UINT32_C(0x00000104)
#define VENICE_SCMI_EXPECTED_PROTO      UINT32_C(0x00040000) /* SCMI Performance 4.0 */
#define VENICE_SCMI_DOMAINS             3u
#define VENICE_SCMI_PA_LIMIT            UINT64_C(0x10000000000) /* 40-bit PA sanity bound */
#define VENICE_SCMI_REBOOST_MAX_MS      60000u

struct venice_cpufreq_policy {
	bool active;
	bool enable;
	bool probe;
	bool boost_max;
};

static inline void __attribute__((unused))
venice_cpufreq_mode_select(bool has_cf, uint32_t cf_val, bool has_probe, uint32_t probe_val,
    bool has_max, uint32_t max_val, struct venice_cpufreq_policy *out)
{
	out->enable = has_cf && cf_val != 0u;
	out->probe = has_probe && probe_val != 0u;
	out->active = out->enable || out->probe;
	out->boost_max = out->enable && has_max && max_val != 0u;
}

static inline bool __attribute__((unused))
venice_scmi_channel_valid(uint32_t shmem, uint32_t mailbox, uint32_t doorbell, uint32_t mbox_size)
{
	return shmem != 0u && mailbox != 0u && mbox_size >= 4u &&
	    doorbell <= mbox_size - 4u && (doorbell & 3u) == 0u;
}

static inline bool __attribute__((unused))
venice_scmi_fc_valid(uint64_t addr, uint32_t size)
{
	return addr != 0u && (addr & 3u) == 0u && size >= 4u && size <= 0x1000u &&
	    addr < VENICE_SCMI_PA_LIMIT && addr <= UINT64_MAX - (uint64_t)size;
}

static inline uint32_t __attribute__((unused))
venice_scmi_clamp_reboost_ms(uint32_t ms)
{
	return ms > VENICE_SCMI_REBOOST_MAX_MS ? VENICE_SCMI_REBOOST_MAX_MS : ms;
}

static inline void __attribute__((unused))
venice_scmi_normalize_limits(uint32_t word0, uint32_t word1, uint32_t *min_out, uint32_t *max_out)
{
	/*
	 * ARM SCMI DEN0056 specifies LIMITS_GET payload {range_max, range_min} (word0 >= word1).
	 * Live R295 SM8950 PDP firmware returned word0=0, word1={36,29,33} (which logged as
	 * lim=36..0 while sust={33,29,33} and now={21,14,16} sit inside 0..word1). Supporting
	 * both orderings handles standard SCMI and SM8950 PDP firmware without skipping domains.
	 */
	if (word0 >= word1) {
		*min_out = word1;
		*max_out = word0;
	} else {
		*min_out = word0;
		*max_out = word1;
	}
}

static inline uint32_t __attribute__((unused))
venice_scmi_clamp_level(uint32_t level, uint32_t min_level, uint32_t max_level)
{
	if (max_level < min_level) {
		return level;
	}
	if (level < min_level) {
		return min_level;
	}
	if (level > max_level) {
		return max_level;
	}
	return level;
}

/*
 * Selects target SCMI level for cpufreq=1:
 *   - cpufreq_max=1 -> max_level (limits[0], e.g. 36/29/33 on R295 SM8950)
 *   - default cpufreq=1 -> sustained level (attr[3], e.g. 33/29/33 on R295 SM8950),
 *     clamped to firmware [min_level, max_level]. Never downclocks if initial
 *     now_level already exceeds sustained within valid limits.
 */
static inline uint32_t __attribute__((unused))
venice_scmi_select_target(bool boost_max, bool has_sust, uint32_t sust_khz, uint32_t sust_level,
    uint32_t min_level, uint32_t max_level, bool has_now, uint32_t now_level)
{
	uint32_t target;

	if (max_level < min_level) {
		return now_level;
	}
	if (boost_max) {
		return max_level;
	}
	if (has_sust && (sust_level > 0u || sust_khz > 0u || max_level == 0u)) {
		target = venice_scmi_clamp_level(sust_level, min_level, max_level);
	} else {
		target = max_level;
	}
	if (has_now && now_level <= max_level && now_level >= min_level && now_level > target) {
		target = now_level;
	}
	return target;
}

#endif /* _VENICE_CPUFREQ_CORE_H */
