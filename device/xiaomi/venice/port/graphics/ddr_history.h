/* SPDX-License-Identifier: MIT */
/*
 * Account for a bandwidth request after the caller has decided its outcome.
 * A held or redundant request is not a successful write. The active policy
 * supplies a phase number, the host recorder owns the counters.
 */
#ifndef _HAKIOS_DDR_HISTORY_H
#define _HAKIOS_DDR_HISTORY_H

#include <stdbool.h>
#include <stdint.h>

enum ddr_result { DDR_UNCHANGED, DDR_HELD, DDR_FAILED, DDR_APPLIED };

struct ddr_history {
	uint32_t same, held, errors;
	uint32_t writes[6];
};

/* The stop phase is a lifecycle event and never a bandwidth transaction. */
static inline bool
ddr_record(struct ddr_history *h, unsigned phase, enum ddr_result result)
{
	if (!h || phase == 3u || phase >= sizeof(h->writes) / sizeof(h->writes[0])) {
		return false;
	}
	switch (result) {
	case DDR_UNCHANGED:
		h->same++;
		break;
	case DDR_HELD:
		h->held++;
		break;
	case DDR_FAILED:
		h->errors++;
		break;
	case DDR_APPLIED:
		h->writes[phase]++;
		break;
	default:
		return false;
	}
	return true;
}
#endif
