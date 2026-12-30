// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HAKIOS_BOOT_OBSERVER_INNER_H
#define HAKIOS_BOOT_OBSERVER_INNER_H
#include "observer.h"

/* The caller supplies exactly the returned klog bytes, before logstore framing.
 * Success describes matching lines only. It does not authenticate the return,
 * session, build or source. Failures leave the separate output untouched. */
int hbo_returned(const void *bytes, size_t n, struct hbo_result *out);
#endif
