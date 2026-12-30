/* SPDX-License-Identifier: APSL-2.0 */
/* Unconditional hardware-verified core UFS5 defaults (Phase 1, venice-data-live-v5).
 * Every flag remains explicitly overridable via boot-arg foo=0 or foo=N.
 * Note: ufs5_early is gated at the caller in platform/ios-24b119-bsdinit-v8/src/bsd_init.c:1142 (row 624).
 */
#ifndef UFS5_CORE_DEFAULTS_H
#define UFS5_CORE_DEFAULTS_H

#include <stdint.h>

#define UFS5_DEFAULT_EARLY     1u
#define UFS5_DEFAULT_RO        1u
#define UFS5_DEFAULT_RW        1u
#define UFS5_DEFAULT_LOG       1u
#define UFS5_DEFAULT_FAST      1u
#define UFS5_DEFAULT_COHERENT  1u
#define UFS5_DEFAULT_SG        1u

static inline uint32_t
ufs5_boot_arg_u32_def(const char *name, uint32_t default_val)
{
	uint32_t val = default_val;
	if (!PE_parse_boot_argn(name, &val, sizeof(val))) {
		return default_val;
	}
	return val;
}

struct ufs5_core_flags {
	uint32_t early;
	uint32_t ro;
	uint32_t rw;
	uint32_t log;
	uint32_t fast;
	uint32_t coherent;
	uint32_t sg;
	uint32_t probe;
};

static inline void
ufs5_load_core_flags(struct ufs5_core_flags *out)
{
	uint32_t probe_arg = 0u;
	out->early    = ufs5_boot_arg_u32_def("ufs5_early", UFS5_DEFAULT_EARLY);
	out->ro       = ufs5_boot_arg_u32_def("ufs5_ro", UFS5_DEFAULT_RO);
	out->rw       = ufs5_boot_arg_u32_def("ufs5_rw", UFS5_DEFAULT_RW);
	out->log      = ufs5_boot_arg_u32_def("ufs5_log", UFS5_DEFAULT_LOG);
	out->fast     = ufs5_boot_arg_u32_def("ufs5_fast", UFS5_DEFAULT_FAST);
	out->coherent = ufs5_boot_arg_u32_def("ufs5_coherent", UFS5_DEFAULT_COHERENT);
	out->sg       = ufs5_boot_arg_u32_def("ufs5_sg", UFS5_DEFAULT_SG);
	(void)PE_parse_boot_argn("ufs5_probe", &probe_arg, sizeof(probe_arg));
	out->probe    = probe_arg;
}

#endif /* UFS5_CORE_DEFAULTS_H */
