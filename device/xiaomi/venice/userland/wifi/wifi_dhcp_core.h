/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure inline helpers and MIG ABI structs for hakios-wifi-dhcp. */
#ifndef HAKIOS_WIFI_DHCP_CORE_H
#define HAKIOS_WIFI_DHCP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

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
		if (len == 6u &&
		    start[0] == 'w' && start[1] == 'i' &&
		    start[2] == 'f' && start[3] == 'i' &&
		    start[4] == '=' &&
		    start[5] >= '1' && start[5] <= '9') {
			return true;
		}
	}
	return false;
}

/* XNU IFM_NMASK = 0xe0, IFM_IEEE80211 = 0x80. */
static inline bool
wifi_dhcp_media_is_ieee80211(int ifm_current)
{
	return (ifm_current & 0xe0) == 0x80;
}

static inline bool
wifi_dhcp_is_target_if(const char *ifname, unsigned en1_idx, unsigned en0_idx)
{
	return ifname != NULL &&
	    strcmp(ifname, "en1") == 0 &&
	    en1_idx != 0u &&
	    en1_idx != en0_idx;
}

#ifdef __APPLE__
#include <mach/mach.h>

/* Matches bootp ipconfig.defs subsystem 20000 routine 11 (msgh_id = 20011):
 *   routine ipconfig_set_service(server; name : array[16] of char;
 *                                method_data : ^array[] of byte;
 *                                out serviceID : array[128] of char;
 *                                out status : int)
 */
#define IPCFG_MSGID_SET_SERVICE 20011

#pragma pack(push, 4)
struct ipcfg_set_request {
	mach_msg_header_t head;
	mach_msg_body_t body;
	mach_msg_ool_descriptor_t method;
	NDR_record_t ndr;
	char name[16];
	mach_msg_type_number_t method_length;
};
struct ipcfg_set_reply {
	mach_msg_header_t head;
	NDR_record_t ndr;
	kern_return_t result;
	char service[128];
	int status;
	mach_msg_max_trailer_t trailer;
};
#pragma pack(pop)

_Static_assert(offsetof(struct ipcfg_set_request, body) == sizeof(mach_msg_header_t),
    "ipcfg_set_request body offset");
_Static_assert(offsetof(struct ipcfg_set_request, method) ==
    offsetof(struct ipcfg_set_request, body) + sizeof(mach_msg_body_t),
    "ipcfg_set_request method offset");
_Static_assert(sizeof(((struct ipcfg_set_request *)0)->name) == 16u,
    "ipcfg_set_request name size");
_Static_assert(sizeof(struct ipcfg_set_request) ==
    offsetof(struct ipcfg_set_request, method_length) + sizeof(mach_msg_type_number_t),
    "ipcfg_set_request tail size");
#endif /* __APPLE__ */

#endif /* HAKIOS_WIFI_DHCP_CORE_H */
