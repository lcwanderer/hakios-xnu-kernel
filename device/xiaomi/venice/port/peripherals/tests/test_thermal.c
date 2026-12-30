/* SPDX-License-Identifier: MIT */
#include "control/thermal.h"
#include "control/policy.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    int32_t readings[VENICE_TSENS_CONTROLLERS * VENICE_TSENS_MAX_SENSORS];
    struct venice_thermal_snapshot s;
    for (unsigned i = 0; i < sizeof(readings)/sizeof(readings[0]); ++i)
        readings[i] = TH_NONE;
    venice_thermal_analyze(readings, 7, &s);
    assert(!s.valid_count && s.hottest == TH_NONE);
    for (unsigned c = 0; c < 7; ++c) {
        for (unsigned i = 0; i < venice_tsens_table[c].sensors; ++i)
            readings[c * 16 + i] = 350;
        readings[c * 16 + 15] = 990;
    }
    readings[1] = 388;
    readings[3 * 16] = 401;
    readings[5 * 16 + 3] = 780;
    readings[6 * 16 + 6] = 445;
    venice_thermal_analyze(readings, 7, &s);
    assert(s.valid_count == 60 && s.hottest == 780 && s.gpu_max == 780);
    assert(s.cpu_max == 388 && s.nsp_max == 401 && s.soc_max == 445);
    assert(s.hottest_ctrl == 5 && s.hottest_sensor == 3);
    struct venice_control c = {0};
    struct venice_target t;
    struct venice_sample a = {.time_us = 1, .touch_edge = true, .temperature_dc = s.hottest};
    assert(venice_targets(&c, &a, &t) && !t.turbo);
    assert(t.level[0] == dv_cool[0]);
    readings[5 * 16 + 3] = TH_NONE;
    venice_thermal_analyze(readings, 7, &s);
    assert(s.valid_count == 59 && s.hottest == 445);
    puts("Thermal domain peaks and partial sample tests passed");
}
