/* SPDX-License-Identifier: MIT */
#include "control/policy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void levels(void)
{
    for (unsigned d = 0; d < 3; ++d) {
        unsigned previous = dv_idle[d];
        for (unsigned load = 0; load <= 100; load++) {
            unsigned level = dv2_load_idx(d, load, false, false, false, 0);
            assert(level <= previous && level >= dv2_sust[d]);
            previous = level;
        }
    }
    struct venice_control c = {0};
    struct venice_target t;
    struct venice_sample s = {.time_us = 1, .temperature_dc = 400};
    assert(venice_targets(&c, &s, &t));
    assert(!t.turbo && t.ddr_request && t.phase == VENICE_DDR_IDLE);
    assert(!memcmp(t.level, dv_idle, sizeof(t.level)));
    s.time_us = 100000;
    s.touch_edge = true;
    assert(venice_targets(&c, &s, &t));
    assert(t.turbo && t.ddr_phase == VENICE_DDR_TOUCH);
    assert(!memcmp(t.level, dv2_peak, sizeof(t.level)));
    s.touch_edge = false;
    s.busy[0] = 92;
    s.time_us = 499999;
    assert(venice_targets(&c, &s, &t) && t.turbo && t.level[0] == 3);
    s.time_us++;
    assert(venice_targets(&c, &s, &t) && !t.turbo && t.level[0] == 12);
    s.time_us += 2999999;
    assert(venice_targets(&c, &s, &t) && !t.turbo);
    s.time_us++;
    assert(venice_targets(&c, &s, &t) && t.turbo);
    s.touch_edge = true;
    s.time_us++;
    s.temperature_dc = 700;
    assert(venice_targets(&c, &s, &t) && !t.turbo);
    s.time_us++;
    s.temperature_dc = 720;
    assert(venice_targets(&c, &s, &t) && !t.turbo);
    assert(!memcmp(t.level, dv2_heat1_cap, sizeof(t.level)));
    s.time_us++;
    s.temperature_dc = 780;
    assert(venice_targets(&c, &s, &t) && !t.turbo);
    assert(!memcmp(t.level, dv_cool, sizeof(t.level)));
    s.temperature_dc = -1;
    s.time_us++;
    assert(venice_targets(&c, &s, &t) && !t.turbo && t.phase == VENICE_DDR_IDLE);
    assert(!venice_targets(&c, &s, &t));
    s.busy[0] = 101;
    s.time_us++;
    assert(!venice_targets(&c, &s, &t));
}

static void memory(void)
{
    const struct cmd_db_bcm aux = {.width = 4, .unit = 1000000};
    assert(ddr_calc_bcm_vote(&aux, 1000000, 40, 6000) == 4000);
    assert(ddr_calc_bcm_vote(&aux, 1000000, 40, 1023) == 1023);
    assert(ddr_calc_bcm_vote(NULL, 0, 40, 1001) == 401);
    assert(ddr_calc_bcm_vote(NULL, 0, 40, 0) == 0);
    assert(ddr_calc_bcm_vote(&aux, 0, 40, 10) == 1);
    struct venice_vote_cache c = {0};
    assert(venice_vote_plan(&c, 50, VENICE_DDR_LOAD) == VENICE_VOTE_SUBMIT);
    assert(venice_vote_finish(&c, true));
    assert(venice_vote_plan(&c, 60, VENICE_DDR_LOAD) == VENICE_VOTE_DUPLICATE);
    assert(venice_vote_plan(&c, 250049, VENICE_DDR_IDLE) == VENICE_VOTE_HOLD);
    assert(venice_vote_plan(&c, 250050, VENICE_DDR_IDLE) == VENICE_VOTE_SUBMIT);
    assert(venice_vote_finish(&c, false));
    assert(venice_vote_plan(&c, 250060, VENICE_DDR_IDLE) == VENICE_VOTE_SUBMIT);
    assert(venice_vote_finish(&c, true));
    assert(venice_vote_plan(&c, 250070, VENICE_DDR_TOUCH) == VENICE_VOTE_SUBMIT);
    assert(venice_vote_finish(&c, true));
    assert(venice_vote_plan(&c, 250080, VENICE_DDR_DEEP_IDLE) == VENICE_VOTE_SUBMIT);
    assert(venice_vote_plan(&c, 250090, VENICE_DDR_EXIT) == VENICE_VOTE_CLOSED);
    assert(!venice_vote_finish(&c, true));
    assert(venice_vote_plan(&c, 250100, VENICE_DDR_LOAD) == VENICE_VOTE_CLOSED);
}

int main(void)
{
    struct venice_control c = {.gate = {.enabled = true}};
    struct venice_sample s = {.frames = 1, .temperature_dc = 700};
    struct venice_target t;
    for (unsigned i = 1; i <= 6; i++) {
        s.time_us = i * 16000;
        if (i == 4) --s.temperature_dc;
        assert(venice_targets(&c, &s, &t) && t.phase == VENICE_DDR_IDLE);
        assert(t.ddr_phase == (i == 6 ? VENICE_DDR_LOAD : VENICE_DDR_IDLE));
    }
    levels();
    memory();
    puts("CPU load, temperature and DDR vote tests passed");
    return 0;
}
