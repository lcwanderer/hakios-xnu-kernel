/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v178 T1 GPIO drive profiles (wifi_p178, default 0).
 * When wifi_p178 is omitted or 0, wifi-v178 performs zero extra MMIO
 * maps/reads/writes, zero extra log lines, and zero extra delays —
 * behaviorally identical to wifi-v177 / wifi-v176.
 *
 * Bitmask (sanitized to 0x13; bits 2,3,5..31 reserved):
 *   bits [1:0] VENICE_P178_PROFILE_MASK (0x03): T1 GPIO drive profile for the
 *       6 Surge T1 TLMM GPIOs (68, 83, 94, 110, 118, 143):
 *         0 (none) : disabled (leaves T1 pins untouched; wifi_p177 bit 2 still applies if set)
 *         1 (A)    : "000011" — stock Android _b live connected state (t=32.656s):
 *                      GPIO 68/83/94/110 = OUT LOW (0), GPIO 118/143 = OUT HIGH (1)
 *                      (high mask 0x30)
 *         2 (B)    : "010111" — stock modem.xml WIFI5GL/WIFI5GH ("0101110"/"0101111";
 *                      7th char ignored on 6-pin Venice):
 *                      GPIO 68/94 = OUT LOW (0), GPIO 83/110/118/143 = OUT HIGH (1)
 *                      (high mask 0x3a)
 *         3 (C)    : "010100" — stock modem.xml WIFI2G ("0101000"):
 *                      GPIO 68/94/118/143 = OUT LOW (0), GPIO 83/110 = OUT HIGH (1)
 *                      (high mask 0x0a)
 *   bit 4 (0x10, decimal 16) VENICE_P178_RO_PROBES:
 *       Enables v177 read-only CNSSG1/2 + A1A0 observers pre-SCAN_START and
 *       post-SCAN_DIAG (equivalent to wifi_p177=3) in a single compact token so
 *       full bootargs stay < 700 B.
 *
 * Common decimal values:
 *   0  (0x00): off (identical to v177/v176)
 *   1  (0x01): Profile A (000011) only
 *   2  (0x02): Profile B (010111) only
 *   3  (0x03): Profile C (010100) only
 *   16 (0x10): RO observers only (CNSSG1/2 + A1A0)
 *   17 (0x11): RO observers + Profile A (000011)  [stock Android _b live]
 *   18 (0x12): RO observers + Profile B (010111)  [modem.xml WIFI5GL/5GH]
 *   19 (0x13): RO observers + Profile C (010100)  [modem.xml WIFI2G]
 *
 * Glitch-free TLMM ordering (Qualcomm TLMM: CFG +0x0, IN_OUT +0x4 where bit 1
 * = 0x2 is GPIO_OUT and bit 0 = 0x1 is GPIO_IN):
 *   - Apply: save orig CFG & IN_OUT once per pin; write IN_OUT
 *     ((orig & ~0x2) | (high ? 0x2 : 0)) BEFORE writing CFG = 0x200
 *     (func=0 gpio, pull=0 bias-disable, drv=0 2mA, OE=1).
 *   - Restore: write orig CFG BEFORE restoring orig IN_OUT; clear saved_mask.
 *
 * Pure inline helpers only: zero MMIO, zero sleep, zero logging side effects.
 */
#ifndef VENICE_FIG_P178_H
#define VENICE_FIG_P178_H

#include <stdbool.h>
#include <stdint.h>

#include "venice_fig_p177.h"

#define VENICE_P178_PROFILE_NONE      0u
#define VENICE_P178_PROFILE_A         1u /* 000011: stock Android _b live */
#define VENICE_P178_PROFILE_B         2u /* 010111: modem.xml WIFI5GL/5GH */
#define VENICE_P178_PROFILE_C         3u /* 010100: modem.xml WIFI2G */
#define VENICE_P178_PROFILE_MASK      0x03u

#define VENICE_P178_RO_PROBES         (1u << 4) /* 0x10 = 16: CNSSG1/2 + A1A0 RO */
#define VENICE_P178_MASK              (VENICE_P178_PROFILE_MASK | VENICE_P178_RO_PROBES) /* 0x13 */

/* Bit i corresponds to venice_p177_t1_gpios[i] = { 68, 83, 94, 110, 118, 143 }. */
#define VENICE_P178_HIGH_MASK_A       0x30u /* bits 4,5   -> GPIO 118, 143 */
#define VENICE_P178_HIGH_MASK_B       0x3au /* bits 1,3,4,5 -> GPIO 83, 110, 118, 143 */
#define VENICE_P178_HIGH_MASK_C       0x0au /* bits 1,3   -> GPIO 83, 110 */

#define VENICE_P178_LOG_MAX_BYTES     VENICE_P177_LOG_MAX_BYTES
#define VENICE_P178_LOG_FMT \
	"VENICE-WIFI6-P178: flags=0x%x prof=%u bits=%s ro=%u\n"

static inline uint32_t
venice_p178_sanitize(uint32_t raw)
{
	return raw & VENICE_P178_MASK;
}

static inline uint32_t
venice_p178_profile(uint32_t flags)
{
	return flags & VENICE_P178_PROFILE_MASK;
}

static inline bool
venice_p178_ro_enabled(uint32_t flags)
{
	return (flags & VENICE_P178_RO_PROBES) != 0u;
}

static inline uint32_t
venice_p178_profile_high_mask(uint32_t profile)
{
	switch (profile) {
	case VENICE_P178_PROFILE_A:
		return VENICE_P178_HIGH_MASK_A;
	case VENICE_P178_PROFILE_B:
		return VENICE_P178_HIGH_MASK_B;
	case VENICE_P178_PROFILE_C:
		return VENICE_P178_HIGH_MASK_C;
	default:
		return 0u;
	}
}

static inline const char *
venice_p178_profile_bits(uint32_t profile)
{
	switch (profile) {
	case VENICE_P178_PROFILE_A:
		return "000011";
	case VENICE_P178_PROFILE_B:
		return "010111";
	case VENICE_P178_PROFILE_C:
		return "010100";
	default:
		return "none";
	}
}

static inline bool
venice_p178_pin_high(uint32_t profile, unsigned idx)
{
	if (idx >= VENICE_P177_T1_GPIO_COUNT) {
		return false;
	}
	return (venice_p178_profile_high_mask(profile) & (1u << idx)) != 0u;
}

static inline uint32_t
venice_p178_drive_io(uint32_t orig_io, bool high)
{
	if (high) {
		return orig_io | VENICE_P177_TLMM_OUT_BIT;
	}
	return orig_io & ~VENICE_P177_TLMM_OUT_BIT;
}

static inline uint32_t
venice_p178_drive_cfg(void)
{
	return VENICE_P177_T1_DT_CFG_OUT_LOW; /* 0x200: gpio, no pull, 2mA, OE=1 */
}

#endif /* VENICE_FIG_P178_H */
