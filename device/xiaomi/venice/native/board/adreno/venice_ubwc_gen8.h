// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Offline-verified Adreno 845 (SM8950 / gen8_14_0 / 0x00080e00) UBWC 6.0 & GMEM
 * configuration table per A845_GMEM_UBWC_SPEC.md (M261DB truth only).
 *
 * SAFETY & INVARIANTS:
 * - Zero guessed Mesa A830/A840 encodings.
 * - Zero CP_BLIT emission.
 * - Zero alteration of A8xx sysmem 0xc8d009f0 layout.
 * - Zero access to forbidden EL1 secvid registers.
 * - GPU-side UBWC 6.0 render-target compression stays strictly gated OFF
 *   (rt_enabled=false) until live M261DB PM4 IB capture confirms exact
 *   RB/TPL1 descriptor bits, macrotile/swizzle, and flag-buffer pitch math.
 */
#ifndef VENICE_UBWC_GEN8_H
#define VENICE_UBWC_GEN8_H

#include <stdbool.h>
#include <stdint.h>

/* Verified retail M261DB DT / snapshot.txt values */
#define VENICE_M261DB_DDR_DEVICE_TYPE      8u
#define VENICE_M261DB_HBB                  16u
#define VENICE_M261DB_UBWC_MODE            6u
#define VENICE_M261DB_MIN_ACCESS_LEN       32u
#define VENICE_M261DB_GSL_UBWC_ENUM        8u   /* "UBWC version: 6.0" */
#define VENICE_M261DB_GMEM_BASE            0x04000000u
#define VENICE_M261DB_GMEM_BYTES           0x00c00000u /* 12 MiB = 3 slices x 4 MiB */
#define VENICE_M261DB_SLICE_COUNT          3u

/* Exact global kernel-owned register values for (hbb=16, ubwc_mode=6, mal=32) */
#define VENICE_UBWC_REG_8700_VAL           0x00000060u /* PIPE0 & PIPE1 */
#define VENICE_UBWC_REG_8E08_VAL           0x00000046u /* PIPE0 (v111 fix from stale 0x66) */
#define VENICE_UBWC_REG_8F00_VAL           0x00028040u /* PIPE0 */
#define VENICE_UBWC_REG_AE02_VAL           0x00000026u /* HOST_ALL */
#define VENICE_UBWC_REG_B604_VAL           0x00000006u /* HOST_ALL */

/* MSM_PARAM extension queries (read-only; existing 0x10/0x12/0x13 untouched) */
#define VENICE_PARAM_UBWC_MODE             0x14u
#define VENICE_PARAM_MIN_ACCESS_LEN        0x15u
#define VENICE_PARAM_GSL_UBWC_ENUM         0x16u
#define VENICE_PARAM_UBWC_RT_ENABLED       0x17u

struct venice_ubwc_global_regs {
	uint32_t reg_8700;
	uint32_t reg_8e08;
	uint32_t reg_8f00;
	uint32_t reg_ae02;
	uint32_t reg_b604;
	uint32_t hbb;
	uint32_t ubwc_mode;
	uint32_t min_access_len;
	uint32_t gsl_enum;
	bool rt_enabled;
};

/* Exact libgsl.so (0x3daa0..0x3dbf8) KGSL_PROP_UBWC_MODE -> GSL enum translation. */
static inline uint32_t
venice_ubwc_mode_to_gsl_enum(uint32_t ubwc_mode)
{
	switch (ubwc_mode) {
	case 1u: return 0u;
	case 2u: return 1u;
	case 3u: return 2u;
	case 4u: return 4u;
	case 5u: return 7u;
	case 6u: return 8u;   /* M261DB: UBWC version 6.0 */
	case 7u: return 9u;
	case 8u: return 10u;
	default: return 0xffffffffu;
	}
}

/*
 * Exact msm_kgsl.ko gen8_start global UBWC/HBB formula check (A845_GMEM_UBWC_SPEC.md S3).
 * Returns false if inputs are outside the offline-verified M261DB retail tuple so callers
 * never silently program unverified register bitfields.
 */
static inline bool
venice_ubwc_compute_global_regs(uint32_t ddr_type, uint32_t ubwc_mode,
    uint32_t min_access_len, struct venice_ubwc_global_regs *out)
{
	if (out == NULL) {
		return false;
	}
	uint32_t hbb = (ddr_type == 7u) ? 14u : 16u;
	uint32_t gsl_enum = venice_ubwc_mode_to_gsl_enum(ubwc_mode);
	if (gsl_enum == 0xffffffffu || (min_access_len != 32u && min_access_len != 64u)) {
		return false;
	}
	if (hbb < 13u || hbb > 16u) {
		return false;
	}
	if (hbb != VENICE_M261DB_HBB || ubwc_mode != VENICE_M261DB_UBWC_MODE ||
	    min_access_len != VENICE_M261DB_MIN_ACCESS_LEN) {
		return false;
	}
	/* Verified retail M261DB snapshot tuple: (hbb=16, ubwc_mode=6, mal=32).
	 * Note: msm_kgsl.ko encodes a mapped internal 3-bit UBWC selector (bit2=0, bits[1:0]=3
	 * for UBWC 6.0 / hbb=16) rather than raw DT ubwc_mode=6, yielding 0x46/0x26/0x06.
	 * Because non-M261DB tuples are rejected above, emit the exact verified constants. */
	out->reg_8700 = (hbb - 13u) << 5;          /* 0x00000060 */
	out->reg_8e08 = VENICE_UBWC_REG_8E08_VAL;  /* 0x00000046 */
	out->reg_8f00 = VENICE_UBWC_REG_8F00_VAL;  /* 0x00028040 */
	out->reg_ae02 = VENICE_UBWC_REG_AE02_VAL;  /* 0x00000026 */
	out->reg_b604 = VENICE_UBWC_REG_B604_VAL;  /* 0x00000006 */
	out->hbb = hbb;
	out->ubwc_mode = ubwc_mode;
	out->min_access_len = min_access_len;
	out->gsl_enum = gsl_enum;
	/* Strictly gated off until live M261DB PM4 IB capture closes S5 items 1-6. */
	out->rt_enabled = false;
	return true;
}

static inline bool
venice_ubwc_verify_retail_readback(uint32_t r8700, uint32_t r8e08, uint32_t r8f00,
    uint32_t rae02, uint32_t rb604)
{
	return r8700 == VENICE_UBWC_REG_8700_VAL &&
	       r8e08 == VENICE_UBWC_REG_8E08_VAL &&
	       r8f00 == VENICE_UBWC_REG_8F00_VAL &&
	       rae02 == VENICE_UBWC_REG_AE02_VAL &&
	       rb604 == VENICE_UBWC_REG_B604_VAL;
}

#endif /* VENICE_UBWC_GEN8_H */
