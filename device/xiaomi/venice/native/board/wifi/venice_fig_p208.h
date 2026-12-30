/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v208 extended RDDM capture & raw join WMI ring helpers.
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging, zero
 * SSID/passphrase/key/MAC/payload bytes stored.
 */
#ifndef VENICE_FIG_P208_H
#define VENICE_FIG_P208_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_P208_RDDM_WAIT_MS    8000u
#define VENICE_P208_TD_RDDM_WAIT_MS 3000u
#define VENICE_P208_JLAST_CAP       4u

struct venice_p208_jlast {
	uint32_t count;
	uint32_t id[VENICE_P208_JLAST_CAP];
	uint16_t len[VENICE_P208_JLAST_CAP];
};

static inline void
venice_p208_jlast_reset(struct venice_p208_jlast *jl)
{
	if (!jl) return;
	jl->count = 0u;
	for (uint32_t i = 0u; i < VENICE_P208_JLAST_CAP; i++) {
		jl->id[i] = 0u;
		jl->len[i] = 0u;
	}
}

static inline void
venice_p208_jlast_push(struct venice_p208_jlast *jl, uint32_t wmi_id, uint16_t wmi_len)
{
	if (!jl) return;
	uint32_t slot = jl->count % VENICE_P208_JLAST_CAP;
	jl->id[slot] = wmi_id;
	jl->len[slot] = wmi_len;
	jl->count++;
}

static inline bool
venice_p208_need_td_rddm_dump(bool armed, uint32_t prev_nz_words, bool err_seen)
{
	return armed && prev_nz_words == 0u && err_seen;
}

#endif /* VENICE_FIG_P208_H */
