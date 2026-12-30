/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Venice side-key event validation for a single producer. */
#ifndef VENICE_MENU_KEYS_H
#define VENICE_MENU_KEYS_H
#include "menu.h"

/* Allocate a separate zeroed input state each time vmc_open succeeds.
 * Submit the first full snapshot followed by changed input groups only. */
struct vmc_input {
    uint64_t epoch;
    uint32_t last_input, source_levels;
};
struct vmc_sample {
    uint64_t epoch,ns;
    uint32_t ordinal; /* per-session, starts at 1, never skips */
    unsigned pending,valid; /* bit 0 PON, bit 1 GPIO. Both are required at start. */
    uint8_t pon_rt, gpio_rt;
    bool merged, stopping;
};

bool vmc_keys(struct vmc_session *session, struct vmc_input *input,
              const struct vmc_sample *event);
#endif
