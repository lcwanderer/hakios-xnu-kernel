/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v207 RDDM assert capture & forced FWLOG ring tail helpers.
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging, zero
 * SSID/passphrase/key/MAC bytes output.
 */
#ifndef VENICE_FIG_P207_H
#define VENICE_FIG_P207_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "venice_fig_p206.h"

#define VENICE_P207_BHI_DBG2_SENTINEL 0xcafecaceu
#define VENICE_P207_WCFG_RDDM_BIT     0x00200000u

static inline bool
venice_p207_bhi_errdbg2_asserted(uint32_t dbg2)
{
	return dbg2 != 0u && dbg2 != VENICE_P207_BHI_DBG2_SENTINEL;
}

static inline bool
venice_p207_bhi_fw_alive(uint32_t exec_env, uint32_t mhi_status, uint32_t dbg2)
{
	return venice_p206_bhi_fw_alive(exec_env, mhi_status) &&
	    !venice_p207_bhi_errdbg2_asserted(dbg2);
}

static inline uint32_t
venice_p207_want_desk_rddm(uint32_t desk_mode, bool has_fig_rddm,
    uint32_t opt_fig_rddm, uint32_t fig_wcfg)
{
	if (has_fig_rddm) {
		return opt_fig_rddm;
	}
	if (desk_mode != 0u) {
		return 1u;
	}
	return ((fig_wcfg & VENICE_P207_WCFG_RDDM_BIT) != 0u) ? 1u : 0u;
}

static inline bool
venice_p207_want_ring_excerpts(bool opt_wifi_hex, bool force_diag)
{
	return opt_wifi_hex || force_diag;
}

#endif /* VENICE_FIG_P207_H */
