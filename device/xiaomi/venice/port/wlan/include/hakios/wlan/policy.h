/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Portable opt-in and target checks from the DHCP helper. */
#ifndef HAKIOS_WLAN_POLICY_H
#define HAKIOS_WLAN_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline bool
wifi_dhcp_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline bool
wifi_dhcp_bootargs_enabled(const char *args)
{
	if (!args) {
		return false;
	}
	const char *p = args;
	while (*p != '\0') {
		while (*p != '\0' && wifi_dhcp_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		const char *start = p;
		while (*p != '\0' && !wifi_dhcp_is_space(*p)) {
			p++;
		}
		size_t len = (size_t)(p - start);
		if (len == 6u && start[0] == 'w' && start[1] == 'i' && start[2] == 'f' && start[3] == 'i' && start[4] == '=' &&
		    start[5] >= '1' && start[5] <= '9') {
			return true;
		}
	}
	return false;
}

/* Resolve logical roles before calling this helper. A missing station
 * or the USB interface must never be used as the DHCP target. */
static inline bool
wifi_dhcp_target(unsigned candidate, unsigned station, unsigned usb, bool wireless)
{
	return wireless && candidate != 0u && candidate == station && station != usb;
}

#endif
