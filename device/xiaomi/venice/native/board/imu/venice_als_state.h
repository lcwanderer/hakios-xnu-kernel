/* SPDX-License-Identifier: APSL-2.0 */
/* No additional device requests. Keep sample quality and timing distinct from
 * the original HID counters. Hub ticks are opaque, never subtracted from AP time. */
#ifndef VENICE_ALS_STATE_H
#define VENICE_ALS_STATE_H
#include <stdbool.h>
#include <stdint.h>
#include "venice_imu_ssc_proto.h"

struct venice_als_state {
	uint64_t hub_tick;
	uint64_t received;
	uint32_t mlux;
	uint32_t accepted;
	uint32_t expired;
	uint32_t delivered;
	uint32_t stale_order;
	uint32_t no_timestamp;
	uint32_t bad_value;
	uint32_t no_quality;
	uint32_t quality_other;
	uint32_t multiple;
	bool usable;
};

enum venice_als_result {
	VALS_ACCEPTED = 1,
	VALS_IGNORE = 0,
	VALS_REJECTED = -1
};

static inline int
venice_als_event(struct venice_als_state *s, const struct vissc_parsed_ind *sample,
    uint64_t received, bool multiple)
{
	if (!sample->is_indication || sample->evt_msg_id != VISSC_EVT_SAMPLE ||
	    sample->sample_float_cnt == 0u || sample->sample_float_cnt > 3u) {
		return VALS_IGNORE;
	}
	if (multiple) {
		s->multiple++;
		s->usable = false;
		return VALS_REJECTED;
	}
	if (sample->sample_ts == 0u || received == 0u) {
		s->no_timestamp++;
		s->usable = false;
		return VALS_REJECTED;
	}
	if (sample->sample_ts <= s->hub_tick || received < s->received) {
		s->stale_order++;
		return VALS_IGNORE;
	}
	s->hub_tick = sample->sample_ts;
	/* v6's decoder uses zero both for missing and explicit zero status.
	 * Keep those observations on the unchanged HID path only. */
	if (sample->sample_status == 0u) {
		s->no_quality++;
		s->usable = false;
		return VALS_REJECTED;
	}
	if (sample->sample_status > 3u) {
		s->quality_other++;
		s->usable = false;
		return VALS_REJECTED;
	}
	/* Above 2,000,000 lx v6 saturates. This is a representation check,
	 * not a statement about the board's physical measurement ceiling.
	 * It also excludes negative, infinite and NaN encodings. */
	if (sample->sample_bits[0] > 0x49f42400u) {
		s->bad_value++;
		s->usable = false;
		return VALS_REJECTED;
	}
	s->mlux = (uint32_t)vissc_float_bits_to_milli(sample->sample_bits[0]);
	s->received = received;
	s->usable = true;
	s->accepted++;
	return VALS_ACCEPTED;
}

/* Periodic subscriptions expire after three missed periods. An on-change
 * reading can remain constant indefinitely, provided a live motion event
 * on this same SSC session corroborates that the stream is still flowing.
 * A three-second liveness budget is local policy, not a panel XML value. */
static inline bool
venice_als_fresh(uint64_t age_ns, uint32_t hz, int32_t kind)
{
	if (hz != 0u) {
		return hz <= 10u && age_ns <= 3000000000ull / hz;
	}
	return kind == 1 && age_ns <= 3000000000ull;
}
#endif
