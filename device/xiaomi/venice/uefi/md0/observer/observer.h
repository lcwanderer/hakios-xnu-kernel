// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HAKIOS_BOOT_OBSERVER_H
#define HAKIOS_BOOT_OBSERVER_H
#include <stdint.h>
#include <stddef.h>

#define HBO_MAX_INPUT (2u * 1024u * 1024u)
enum hbo_mode { HBO_MESSAGES=1, HBO_RETURN_LOG, HBO_EXPORTED_WORD };
enum hbo_status { HBO_OK, HBO_NO_RECORD, HBO_BAD_INPUT, HBO_BAD_FRAME, HBO_BAD_RECORD, HBO_BAD_ORDER };
struct hbo_result {
    uint32_t schema, mask, steps, observed_lines;
};
/* Input is ordinary caller-owned data. No device or OS interfaces are used.
 * observed_lines bit 0 is the console line, bit 1 is the later CPU line.
 * Neither the source's authenticity nor the build can be inferred from bits. */
int hbo_decode(const void *data, size_t size, enum hbo_mode mode, struct hbo_result *out);
#endif
