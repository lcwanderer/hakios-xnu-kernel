// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HAKIOS_TIMER_DESCRIPTION_H
#define HAKIOS_TIMER_DESCRIPTION_H

#include <stddef.h>
#include <stdint.h>

/* The four slots in this board's archived DT binding. Never a hardware interface. */
enum { HTP_SLOTS = 4, HTP_EL1_VIRTUAL = 2 };
struct htp_ppi {
    uint32_t index;
    uint32_t interrupt_id;
    uint32_t raw_flags;
};
struct htp_timer {
    uint32_t frequency_hz;
    struct htp_ppi slot[HTP_SLOTS];
};
enum htp_result {
    HTP_OK = 0,
    HTP_BAD_ARGUMENT,
    HTP_BAD_SIZE,
    HTP_BAD_FREQUENCY,
    HTP_WRONG_CLASS,
    HTP_BAD_PPI,
    HTP_DUPLICATE_PPI,
    HTP_WRONG_PROFILE
};

/* All inputs are byte arrays copied from archived FDT properties, in big endian.
 * An error leaves *out untouched. Flags never imply permission or active routing. */
enum htp_result htp_decode(const uint8_t *frequency, size_t frequency_size,
    const uint8_t *cells, size_t cells_size,
    const uint8_t *interrupts, size_t interrupts_size,
    struct htp_timer *out);
enum htp_result htp_match_venice(const struct htp_timer *timer, uint32_t reported_hz,
    uint32_t generic_virtual_id);

#endif
