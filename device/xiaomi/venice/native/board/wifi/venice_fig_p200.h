/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v200 clean Pass-1 -> BT -> Pass-2 CBC handoff helpers.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero libc/memcpy/memset, zero float, zero logging side effects.
 *
 * On desktop wifi=6 + bt=3:
 *   - Revert auto-OR of VENICE_P186_KEEP_BT (0x01) so desktop defaults back
 *     to p186=60 (keep=0), giving Pass-1 its 100%-reliable full rail collapse
 *     (CBCR p=1 ok=0x17f full=0x17e) while explicit wifi_p186 is still honored.
 *   - Right after Pass-1 CBC-OFF + gap sleep (with all Wi-Fi locks dropped
 *     and all Pass-1 rails unvoted), invoke venice_bt_wifi_cbc_handoff(1u) so
 *     bt_uart_v18 boots BT on the cold WCN8841 die before Pass-2 begins.
 *   - On every abort/skip/non-CBC/early-return/quiesce path where stage 1 was
 *     not sent, invoke venice_bt_wifi_cbc_handoff(2u) so BT unblocks immediately.
 */
#ifndef VENICE_FIG_P200_H
#define VENICE_FIG_P200_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P200_HANDOFF_READY 1u
#define VENICE_P200_HANDOFF_ABORT 2u

/* Desktop defaults back to p186=60 (keep=0); never auto-OR KEEP_BT (0x01).
 * Explicit wifi_p186 values passed on bootargs are preserved verbatim. */
static inline uint32_t
venice_p200_desktop_eff_p186(uint32_t p186_val)
{
	return p186_val;
}

/* Select stage 1 iff Pass-1 completed cleanly and Pass-2 is about to run;
 * otherwise select stage 2 so bt_uart_v18 unblocks without waiting. */
static inline uint32_t
venice_p200_handoff_stage(bool pass1_ok, bool caldb_ready,
    bool defer_stop, bool qrtr_timeout)
{
	if (pass1_ok && caldb_ready && !defer_stop && !qrtr_timeout) {
		return VENICE_P200_HANDOFF_READY;
	}
	return VENICE_P200_HANDOFF_ABORT;
}

/* Pure once-guard state transition helper (callers wrap with atomic exchange). */
static inline bool
venice_p200_handoff_claim_once(bool *sent_flag)
{
	if (!sent_flag || *sent_flag) {
		return false;
	}
	*sent_flag = true;
	return true;
}

#endif /* VENICE_FIG_P200_H */
