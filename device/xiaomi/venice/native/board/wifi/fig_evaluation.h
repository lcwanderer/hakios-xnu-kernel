/* SPDX-License-Identifier: BSD-2-Clause
 * The checked-in header is the unbound (unknown-only) fallback.
 * generate.build_header() specializes it for the pinned board and module.
 * No raw rows, maxima, IDs, thresholds or per-field data are returned.
 */
#ifndef VENICE_FIG_EVALUATION_H
#define VENICE_FIG_EVALUATION_H
#include <stdint.h>

enum fig_eval_state {
    FIG_EVAL_UNKNOWN = 0,
    FIG_EVAL_CHECKED = 1,
    FIG_EVAL_REJECTED = 2
};

struct fig_eval_report {
    uint8_t state;
    uint8_t inputs;
    uint8_t overflow;
    uint8_t underflow;
    uint8_t cx_truncated;
    uint8_t format_error;
    uint8_t ties;
};

/* Input is the value of the verified CAP TLV only, beginning at its count.
 * It must be immutable for this call. Caller owns session checks and must
 * discard the result if the complete response is rejected. */
static inline __attribute__((unused)) enum fig_eval_state
fig_cpr_evaluate(const uint8_t *vfe_value, uint32_t vfe_length, struct fig_eval_report *vfe_out)
{
    if (!vfe_out) return FIG_EVAL_UNKNOWN;
    *vfe_out = (struct fig_eval_report){0};
    if (!vfe_value || vfe_length != 571u || sizeof(uint32_t) != 4u ||
        sizeof(uint16_t) != 2u || sizeof(unsigned int) != 4u ||
        vfe_value[0] != 10u) return FIG_EVAL_UNKNOWN;
    /* VFE_BOUND_BODY */
    return FIG_EVAL_UNKNOWN;
}
#endif
