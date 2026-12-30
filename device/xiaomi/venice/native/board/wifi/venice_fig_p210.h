/* SPDX-License-Identifier: APSL-2.0 */
#ifndef VENICE_FIG_P210_H
#define VENICE_FIG_P210_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P210_SPLIT_DRAIN_FMT "VENICE-WIFI6-SPLIT-DRAIN: tx=%u rp=%u\n"

/*
 * Check whether the QRTR worker already drained the single QRTR_RESUME_TX EOT
 * completion on ER1 before venice_wlfw_watch_rc() raised rc_watching.
 * In genuine missing-ACK cases (e.g. host test mode==3), tx_done < tx_sent.
 */
static inline bool
venice_p210_split_resume_already_drained(bool armed, bool resume_before,
    bool has_issue, uint32_t resume_count, uint32_t tx_done, uint32_t tx_sent,
    uint32_t ch20_rp, uint32_t ch20_wp, uint32_t last_cc, uint32_t cc_eot)
{
	return armed && !resume_before && !has_issue &&
	    resume_count == 1u && tx_sent > 0u &&
	    tx_done == tx_sent && ch20_rp == tx_sent && ch20_wp == tx_sent &&
	    last_cc == cc_eot;
}

#endif /* VENICE_FIG_P210_H */
