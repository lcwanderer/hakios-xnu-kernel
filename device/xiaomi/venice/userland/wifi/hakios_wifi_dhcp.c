/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stock Darwin native en1 Wi-Fi DHCPv4 registration helper.
 *
 * When wifi=<1..9> is set in kern.bootargs, waits for IEEE 802.11 interface en1
 * (never touching USB-NCM en0), checks SCDynamicStore for an existing en1
 * service, and if absent or down sends ipconfig_set_service("en1", DHCP)
 * (MIG msgh_id 20011) to configd's com.apple.network.IPConfiguration.
 *
 * Zero secrets, zero SSIDs, zero MACs/IPs/service UUIDs logged.
 */
#include "wifi_dhcp_core.h"

#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>
#include <unistd.h>

extern mach_port_t bootstrap_port;
extern kern_return_t bootstrap_look_up(mach_port_t bp, const char *service_name,
    mach_port_t *sp);
typedef const struct __SCDynamicStore *SCDynamicStoreRef;
extern SCDynamicStoreRef SCDynamicStoreCreate(CFAllocatorRef allocator,
    CFStringRef name, void *callout, void *context);
extern CFArrayRef SCDynamicStoreCopyKeyList(SCDynamicStoreRef store,
    CFStringRef pattern);
extern CFPropertyListRef SCDynamicStoreCopyValue(SCDynamicStoreRef store,
    CFStringRef key);

static bool
get_if_flags(int fd, const char *ifname, unsigned int *out_flags)
{
	struct ifreq ifr;
	memset(&ifr, 0, sizeof(ifr));
	strlcpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name));
	if (ioctl(fd, SIOCGIFFLAGS, &ifr) != 0) {
		return false;
	}
	if (out_flags) {
		*out_flags = (unsigned int)(ifr.ifr_flags & 0xffff);
	}
	return true;
}

static bool
is_en1_wifi_present(int fd)
{
	unsigned int idx1 = if_nametoindex("en1");
	unsigned int idx0 = if_nametoindex("en0");
	if (!wifi_dhcp_is_target_if("en1", idx1, idx0)) {
		return false;
	}
	struct ifmediareq mr;
	memset(&mr, 0, sizeof(mr));
	strlcpy(mr.ifm_name, "en1", sizeof(mr.ifm_name));
	if (ioctl(fd, SIOCGIFMEDIA, &mr) != 0) {
		return false;
	}
	return wifi_dhcp_media_is_ieee80211(mr.ifm_current);
}

static bool
configd_has_en1_service(void)
{
	SCDynamicStoreRef store = SCDynamicStoreCreate(kCFAllocatorDefault,
	    CFSTR("com.hakios.wifi_en1_dhcp"), NULL, NULL);
	if (!store) {
		return false;
	}
	bool found = false;
	CFArrayRef keys = SCDynamicStoreCopyKeyList(store,
	    CFSTR("Setup:/Network/Service/[^/]+/Interface"));
	if (keys) {
		CFIndex count = CFArrayGetCount(keys);
		for (CFIndex i = 0; i < count; i++) {
			CFStringRef key = (CFStringRef)CFArrayGetValueAtIndex(keys, i);
			if (!key || CFGetTypeID(key) != CFStringGetTypeID()) {
				continue;
			}
			CFPropertyListRef val = SCDynamicStoreCopyValue(store, key);
			if (!val) {
				continue;
			}
			if (CFGetTypeID(val) == CFDictionaryGetTypeID()) {
				CFTypeRef dev = CFDictionaryGetValue(
				    (CFDictionaryRef)val, CFSTR("DeviceName"));
				if (dev && CFGetTypeID(dev) == CFStringGetTypeID() &&
				    CFStringCompare((CFStringRef)dev, CFSTR("en1"), 0) == kCFCompareEqualTo) {
					found = true;
				}
			}
			CFRelease(val);
			if (found) {
				break;
			}
		}
		CFRelease(keys);
	}
	CFRelease(store);
	return found;
}

static CFDataRef
make_dhcp_plist(void)
{
	const void *keys[1] = { CFSTR("ConfigMethod") };
	const void *vals[1] = { CFSTR("DHCP") };
	CFDictionaryRef dict = CFDictionaryCreate(kCFAllocatorDefault,
	    keys, vals, 1,
	    &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	if (!dict) {
		return NULL;
	}
	CFDataRef data = CFPropertyListCreateData(kCFAllocatorDefault, dict,
	    kCFPropertyListBinaryFormat_v1_0, 0, NULL);
	CFRelease(dict);
	return data;
}

int
main(void)
{
	char bootargs[1024];
	memset(bootargs, 0, sizeof(bootargs));
	size_t blen = sizeof(bootargs) - 1u;
	if (sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0) != 0) {
		return 0;
	}
	bootargs[sizeof(bootargs) - 1u] = '\0';
	if (!wifi_dhcp_bootargs_enabled(bootargs)) {
		return 0;
	}

	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		printf("HAKIOS-WIFI-DHCP: if=en1 socket_fail=1\n");
		fflush(stdout);
		return 0;
	}

	bool ready = false;
	for (unsigned int i = 0u; i < 240u; i++) {
		if (is_en1_wifi_present(fd)) {
			ready = true;
			break;
		}
		usleep(500000u);
	}
	if (!ready) {
		printf("HAKIOS-WIFI-DHCP: if=en1 timeout_if=1\n");
		fflush(stdout);
		close(fd);
		return 0;
	}

	mach_port_t server = MACH_PORT_NULL;
	kern_return_t lkr = KERN_FAILURE;
	for (unsigned int i = 0u; i < 60u; i++) {
		lkr = bootstrap_look_up(bootstrap_port,
		    "com.apple.network.IPConfiguration", &server);
		if (lkr == KERN_SUCCESS && server != MACH_PORT_NULL) {
			break;
		}
		server = MACH_PORT_NULL;
		usleep(500000u);
	}
	if (server == MACH_PORT_NULL) {
		printf("HAKIOS-WIFI-DHCP: if=en1 lookup_kr=0x%x\n", (unsigned int)lkr);
		fflush(stdout);
		close(fd);
		return 0;
	}

	unsigned int flags = 0u;
	(void)get_if_flags(fd, "en1", &flags);
	if (configd_has_en1_service() && (flags & IFF_UP) != 0u) {
		printf("HAKIOS-WIFI-DHCP: if=en1 existing=1 flags=0x%x\n", flags);
		fflush(stdout);
		mach_port_deallocate(mach_task_self(), server);
		close(fd);
		return 0;
	}

	CFDataRef method = make_dhcp_plist();
	if (!method) {
		printf("HAKIOS-WIFI-DHCP: if=en1 plist_fail=1\n");
		fflush(stdout);
		mach_port_deallocate(mach_task_self(), server);
		close(fd);
		return 0;
	}

	const void *mbytes = CFDataGetBytePtr(method);
	CFIndex mlen = CFDataGetLength(method);
	kern_return_t kr = KERN_FAILURE;
	kern_return_t mig_rc = KERN_FAILURE;
	int status = -1;
	mach_port_t reply_port = mig_get_reply_port();

	for (unsigned int attempt = 0u; attempt < 3u; attempt++) {
		union {
			struct ipcfg_set_request req;
			struct ipcfg_set_reply rep;
		} msg;
		memset(&msg, 0, sizeof(msg));
		msg.req.head.msgh_bits = MACH_MSGH_BITS_COMPLEX |
		    MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
		msg.req.head.msgh_size = (mach_msg_size_t)sizeof(msg.req);
		msg.req.head.msgh_remote_port = server;
		msg.req.head.msgh_local_port = reply_port;
		msg.req.head.msgh_id = IPCFG_MSGID_SET_SERVICE;
		msg.req.body.msgh_descriptor_count = 1u;
		msg.req.method.address = (void *)mbytes;
		msg.req.method.size = (mach_msg_size_t)mlen;
		msg.req.method.deallocate = FALSE;
		msg.req.method.copy = MACH_MSG_VIRTUAL_COPY;
		msg.req.method.type = MACH_MSG_OOL_DESCRIPTOR;
		msg.req.ndr = NDR_record;
		strlcpy(msg.req.name, "en1", sizeof(msg.req.name));
		msg.req.method_length = (mach_msg_type_number_t)mlen;

		kr = mach_msg(&msg.req.head, MACH_SEND_MSG | MACH_RCV_MSG,
		    (mach_msg_size_t)sizeof(msg.req), (mach_msg_size_t)sizeof(msg),
		    reply_port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		if (kr == KERN_SUCCESS) {
			mig_rc = msg.rep.result;
			status = msg.rep.status;
			break;
		}
		sleep(1u);
	}

	CFRelease(method);
	mach_port_deallocate(mach_task_self(), server);

	flags = 0u;
	(void)get_if_flags(fd, "en1", &flags);
	printf("HAKIOS-WIFI-DHCP: if=en1 kr=0x%x mig=%d st=%d flags=0x%x\n",
	    (unsigned int)kr, (int)mig_rc, status, flags);
	fflush(stdout);

	for (unsigned int i = 0u; i < 10u; i++) {
		if (get_if_flags(fd, "en1", &flags) && (flags & IFF_UP) != 0u) {
			break;
		}
		usleep(500000u);
	}
	printf("HAKIOS-WIFI-DHCP: if=en1 done up=%u run=%u flags=0x%x\n",
	    (flags & IFF_UP) ? 1u : 0u,
	    (flags & IFF_RUNNING) ? 1u : 0u,
	    flags);
	fflush(stdout);
	close(fd);
	return 0;
}
