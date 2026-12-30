/* SPDX-License-Identifier: MIT */
/* A thermal cancellation can defer the next reduction until the dwell expires. */
#include "ddr_history.h"
#include "../peripherals/control/frame_gate.h"
#include <assert.h>
#include <stdio.h>

int
main(void)
{
	struct ddr_history h = {0};
	struct dv_frame_gate gate = {.enabled = true};
	unsigned phase = 0;

	assert(!ddr_record(NULL, 0, DDR_FAILED));
	assert(!ddr_record(&h, 3, DDR_APPLIED));
	assert(!ddr_record(&h, 6, DDR_APPLIED));
	assert(!ddr_record(&h, UINT32_MAX, DDR_APPLIED));
	assert(!ddr_record(&h, 1, (enum ddr_result)7));

	assert(!dv_fg_request(&gate, 10000, 1, 0, false, true, &phase));
	assert(!dv_fg_request(&gate, 26000, 1, 0, false, true, &phase));
	assert(dv_fg_request(&gate, 58000, 1, 0, false, true, &phase));
	assert(phase == 1 && ddr_record(&h, phase, DDR_APPLIED));
	assert(dv_fg_request(&gate, 65000, 0, 0, false, false, &phase));
	assert(phase == 0 && ddr_record(&h, phase, DDR_HELD));
	assert(!dv_fg_request(&gate, 313999, 0, 0, false, false, &phase));
	assert(dv_fg_request(&gate, 314000, 0, 0, false, false, &phase));
	assert(phase == 0 && ddr_record(&h, phase, DDR_APPLIED));
	assert(!dv_fg_request(&gate, 314001, 0, 0, false, false, &phase));

	assert(ddr_record(&h, 2, DDR_FAILED));
	assert(ddr_record(&h, 0, DDR_UNCHANGED));
	assert(ddr_record(&h, 4, DDR_APPLIED));
	assert(ddr_record(&h, 5, DDR_APPLIED));
	assert(h.same == 1 && h.held == 1 && h.errors == 1);
	assert(h.writes[0] == 1 && h.writes[1] == 1);
	assert(h.writes[2] == 0 && h.writes[3] == 0);
	assert(h.writes[4] == 1 && h.writes[5] == 1);
	puts("Bandwidth accounting tests passed");
}
