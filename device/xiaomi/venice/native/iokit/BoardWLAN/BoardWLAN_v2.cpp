/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * HakiosWLAN v2: Darwin 27 (24C69) IOKit class hierarchy + IO80211APIUserClient.
 *
 * Replaces iokit/Kernel/BoardWLAN.cpp (row 1105 in link.filelist) while preserving
 * every required IORegistry property and adding:
 *   - Controller chain: IONetworkController -> IOEthernetController -> IO80211Controller
 *   - Interface chain:  IONetworkInterface -> IOSkywalkEthernetInterface ->
 *                       IO80211SkywalkInterface -> HakiosWLAN
 *   - UserClient:       IOUserClient -> IO80211APIUserClient sharing the single
 *                       hakios_apple80211_iouc_req() dispatch table with
 *                       SIOCGA80211 / SIOCSA80211 in apple80211_v2.c.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/libkern.h>

#include "apple80211_24c69.h"

extern "C" void HakiosWLANStart(const char * interface, const uint8_t * address);

/* ---- Controller hierarchy -------------------------------------------------------------------- */

class IONetworkController : public IOService
{
	OSDeclareDefaultStructors(IONetworkController);
};

OSDefineMetaClassAndStructors(IONetworkController, IOService);

class IOEthernetController : public IONetworkController
{
	OSDeclareDefaultStructors(IOEthernetController);
};

OSDefineMetaClassAndStructors(IOEthernetController, IONetworkController);

class IO80211Controller : public IOEthernetController
{
	OSDeclareDefaultStructors(IO80211Controller);
};

OSDefineMetaClassAndStructors(IO80211Controller, IOEthernetController);

/* ---- Interface hierarchy (Darwin 27 / Skywalk) ----------------------------------------------- */

class IONetworkInterface : public IOService
{
	OSDeclareDefaultStructors(IONetworkInterface);
};

OSDefineMetaClassAndStructors(IONetworkInterface, IOService);

class IOSkywalkEthernetInterface : public IONetworkInterface
{
	OSDeclareDefaultStructors(IOSkywalkEthernetInterface);
};

OSDefineMetaClassAndStructors(IOSkywalkEthernetInterface, IONetworkInterface);

class IO80211SkywalkInterface : public IOSkywalkEthernetInterface
{
	OSDeclareDefaultStructors(IO80211SkywalkInterface);
};

OSDefineMetaClassAndStructors(IO80211SkywalkInterface, IOSkywalkEthernetInterface);

/* ---- IO80211APIUserClient -------------------------------------------------------------------- */

class IO80211APIUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IO80211APIUserClient);

private:
	task_t fOwningTask;
	IOService * fProvider;

public:
	virtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type,
	    OSDictionary * properties) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * arguments,
	    IOExternalMethodDispatch * dispatch = NULL, OSObject * target = NULL,
	    void * reference = NULL) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IO80211APIUserClient, IOUserClient);

bool
IO80211APIUserClient::initWithTask(task_t owningTask, void * securityID, UInt32 type,
    OSDictionary * properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
		return false;
	}
	fOwningTask = owningTask;
	fProvider = NULL;
	return true;
}

bool
IO80211APIUserClient::start(IOService * provider)
{
	if (!IOUserClient::start(provider)) {
		return false;
	}
	fProvider = provider;
	return true;
}

IOReturn
IO80211APIUserClient::clientClose(void)
{
	fProvider = NULL;
	terminate();
	return kIOReturnSuccess;
}

IOReturn
IO80211APIUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * arguments,
    IOExternalMethodDispatch * dispatch __unused, OSObject * target __unused,
    void * reference __unused)
{
	if (arguments == NULL) {
		return kIOReturnBadArgument;
	}
	switch (selector) {
	case HAKIOS_A80211_IOUC_SEL_REQ_V2: {
		const size_t hdr_sz = sizeof(struct hakios_a80211_iouc_hdr);
		struct hakios_a80211_iouc_hdr hdr;
		uint32_t payload_cap = 0;
		void * payload_ptr = NULL;
		bool privileged = false;

		if (arguments->structureInput == NULL || arguments->structureInputSize < hdr_sz) {
			return kIOReturnBadArgument;
		}
		memcpy(&hdr, arguments->structureInput, hdr_sz);
		if (hdr.version != HAKIOS_A80211_IOUC_REQ_VERSION) {
			return kIOReturnBadArgument;
		}
		if (clientHasPrivilege(fOwningTask, kIOClientPrivilegeAdministrator) == kIOReturnSuccess) {
			privileged = true;
		}
		if (hdr.is_set != 0) {
			if (hdr.req_len > arguments->structureInputSize - hdr_sz) {
				return kIOReturnBadArgument;
			}
			payload_cap = hdr.req_len;
			if (payload_cap > 0) {
				payload_ptr = const_cast<uint8_t *>(
					static_cast<const uint8_t *>(arguments->structureInput) + hdr_sz);
			}
		} else if (arguments->structureOutput != NULL && arguments->structureOutputSize >= hdr_sz) {
			payload_cap = arguments->structureOutputSize - (uint32_t)hdr_sz;
			if (payload_cap > 0) {
				payload_ptr = static_cast<uint8_t *>(arguments->structureOutput) + hdr_sz;
			}
		}
		int err = hakios_apple80211_iouc_req(hdr.is_set, hdr.req_type,
		    &hdr.req_val, &hdr.req_len, payload_ptr, payload_cap, privileged);
		hdr.result_errno = (uint32_t)err;
		if (arguments->structureOutput != NULL && arguments->structureOutputSize >= hdr_sz) {
			memcpy(arguments->structureOutput, &hdr, hdr_sz);
		}
		if (err == 0) {
			return kIOReturnSuccess;
		}
		return err == 1 /* EPERM */ ? kIOReturnNotPrivileged :
		    err == 22 /* EINVAL */ ? kIOReturnBadArgument :
		    err == 45 /* EOPNOTSUPP */ ? kIOReturnUnsupported : kIOReturnError;
	}
	case HAKIOS_A80211_IOUC_SEL_USE_IOUC:
	case HAKIOS_A80211_IOUC_SEL_USE_EVENT_PIPE:
		if (arguments->scalarOutput == NULL || arguments->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		arguments->scalarOutput[0] = 1;
		arguments->scalarOutputCount = 1;
		return kIOReturnSuccess;
	case HAKIOS_A80211_IOUC_SEL_DISPATCH_COUNT: {
		unsigned count = 0;
		if (arguments->scalarOutput == NULL || arguments->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		(void)hakios_apple80211_dispatch_table(&count);
		arguments->scalarOutput[0] = count;
		arguments->scalarOutputCount = 1;
		return kIOReturnSuccess;
	}
	default:
		return kIOReturnUnsupported;
	}
}

/* ---- HakiosWLAN (matches IO80211SkywalkInterface & IOSkywalkEthernetInterface) -------------- */

class HakiosWLAN : public IO80211SkywalkInterface
{
	OSDeclareDefaultStructors(HakiosWLAN);

public:
	virtual IOReturn newUserClient(task_t owningTask, void * securityID, UInt32 type,
	    OSDictionary * properties, IOUserClient ** handler) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosWLAN, IO80211SkywalkInterface);

IOReturn
HakiosWLAN::newUserClient(task_t owningTask, void * securityID, UInt32 type,
    OSDictionary * properties, IOUserClient ** handler)
{
	IO80211APIUserClient * uc;

	if (handler == NULL) {
		return kIOReturnBadArgument;
	}
	*handler = NULL;
	uc = OSTypeAlloc(IO80211APIUserClient);
	if (uc == NULL) {
		return kIOReturnNoMemory;
	}
	if (!uc->initWithTask(owningTask, securityID, type, properties)) {
		uc->release();
		return kIOReturnError;
	}
	if (!uc->attach(this)) {
		uc->release();
		return kIOReturnError;
	}
	if (!uc->start(this)) {
		uc->detach(this);
		uc->release();
		return kIOReturnError;
	}
	*handler = uc;
	return kIOReturnSuccess;
}

static IOService *
publish(IOService * service, IOService * provider, const char * name)
{
	if (service == NULL || !service->attach(provider)) {
		OSSafeReleaseNULL(service);
		return NULL;
	}
	service->setName(name);
	if (!service->start(provider)) {
		service->detach(provider);
		service->release();
		return NULL;
	}
	service->registerService();
	return service;
}

void
HakiosWLANStart(const char * interface, const uint8_t * address)
{
	static bool started;

	if (interface != NULL && interface[0] != '\0') {
		hakios_apple80211_set_ifname(interface);
	}
	if (OSCompareAndSwap8(0, 1, (volatile UInt8 *)&started) == false) {
		IOLog("HakiosWLAN: %s: the radio's services are there already\n", interface);
		return;
	}
	IOService * platform = IOService::getPlatform();
	OSDictionary * match = IOService::nameMatching("wlan");
	IOService * node = match != NULL ? IOService::copyMatchingService(match) : NULL;
	IO80211Controller * controller = OSTypeAlloc(IO80211Controller);
	HakiosWLAN * wlan = OSTypeAlloc(HakiosWLAN);
	OSData * mac;
	OSNumber * number;
	unsigned long long unit = 0;

	if (platform == NULL || controller == NULL || wlan == NULL || !controller->init() || !wlan->init()) {
		OSSafeReleaseNULL(controller);
		OSSafeReleaseNULL(wlan);
		OSSafeReleaseNULL(node);
		OSSafeReleaseNULL(match);
		IOLog("HakiosWLAN: cannot create the services\n");
		started = 0;
		return;
	}
	if ((mac = OSData::withBytes(address, 6)) != NULL) {
		controller->setProperty("IOMACAddress", mac);
		if (node != NULL) {
			node->setProperty("local-mac-address", mac);
		}
		mac->release();
	}
	controller->setProperty("IOBuiltin", true);
	OSSafeReleaseNULL(match);
	controller = (IO80211Controller *)publish(controller, node != NULL ? node : platform, "HakiosWLANController");
	OSSafeReleaseNULL(node);
	if (controller == NULL) {
		wlan->release();
		IOLog("HakiosWLAN: the controller did not start\n");
		started = 0;
		return;
	}

	wlan->setProperty("IOInterfaceName", interface);
	wlan->setProperty("BSD Name", interface);
	wlan->setProperty("IOInterfaceNamePrefix", "en");
	if ((number = OSNumber::withNumber(6ULL, 32)) != NULL) { /* IFT_ETHER */
		wlan->setProperty("IOInterfaceType", number);
		number->release();
	}
	for (const char * digit = interface + 2; *digit >= '0' && *digit <= '9'; digit++) {
		unit = unit * 10 + (unsigned long long)(*digit - '0');
	}
	if ((number = OSNumber::withNumber(unit, 32)) != NULL) {
		wlan->setProperty("IOInterfaceUnit", number);
		number->release();
	}
	wlan->setProperty("IOBuiltin", true);
	wlan->setProperty("IOPrimaryInterface", true);
	wlan->setProperty("IO80211InterfaceRole", "Infrastructure");
	wlan->setProperty("IOUserClientClass", "IO80211APIUserClient");
	if ((number = OSNumber::withNumber(1ULL, 32)) != NULL) { /* STA / Infrastructure */
		wlan->setProperty("IO80211InterfaceRadioMODE", number);
		number->release();
	}
	if (publish(wlan, controller, "HakiosWLAN") == NULL) {
		IOLog("HakiosWLAN: the service did not start\n");
	} else {
		wlan->release();
	}
	controller->release();
}
