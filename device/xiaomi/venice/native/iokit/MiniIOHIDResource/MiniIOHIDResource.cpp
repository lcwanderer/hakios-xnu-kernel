/* SPDX-License-Identifier: APSL-2.0 */
/*
 * MiniIOHIDResource.cpp (ios-24c69-iohid-v3):
 *   1. Preserves stock HakiOS IOHIDResource / IOHIDUserDevice / IOHIDResourceDeviceUserClient
 *      verbatim for bluetoothd / user-space HID devices (/dev/hakios-hid).
 *   2. Adds native kernel IOHIDDevice / IOHIDEventService / IOHIDLibUserClient subclasses
 *      (Project Sandcastle / Karabiner-DriverKit standard route) gated by boot-arg
 *      native_iohid=1 (default 0: zero runtime behavior change until enabled).
 *   3. Registers real IORegistryEntry nodes with valid Apple/USB HID Report Descriptors for:
 *        - HakiOSMultiTouchDevice     (0x0d:0x04, DisplayIntegrated=true)
 *        - HakiOSButtonsDevice        (0x0c:0x01 Consumer + 0x07 Keyboard 6KRO)
 *        - HakiOSAccelerometerDevice  (0xff00:0x03)
 *        - HakiOSGyroscopeDevice      (0xff00:0x09)
 *        - HakiOSALSDevice            (0xff00:0x04, ALSSensorType)
 *        - HakiOSMagnetometerDevice   (0xff00:0x0a)
 *        - HakiOSBarometerDevice      (0x20:0x31)
 *        - HakiOSOrientationDevice    (0x20:0x8a)
 *        - HakiOSProximityDevice      (0xff00:0x08)
 *   4. Root-cause fix for r1068 iohid_err=9572 (and r1067 iohid_err=44622):
 *      NATIVE_QUEUE_BYTES=16384 (fits one 16 KiB XNU arm64e page, 0 extra RAM) plus
 *      race-free drop-oldest overwrite when no userland client has mapped the IODataQueue
 *      (fMappedCount == 0), while keeping drop-new backpressure if a consumer IS mapped.
 *   5. Exports clean C producer API hooks (hakios_iohid_api.h) so venice_touch, buttons,
 *      imu_v5, and als can push events directly into IOHIDFamily.
 */
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSUnserialize.h>
#include <sys/proc.h>

#include "MiniDrivers.h"
#include "hakios_iohid_api.h"
#include "hakios_iohid_descriptors.h"

extern "C" void hakios_tl(const char * format, ...) __printflike(1, 2);
/* (bsd/sys/board/input.h is not seen from iokit/: its constants and the function, again) */
extern "C" void hakios_hid_post(uint32_t type, uint32_t device, uint64_t time, const void * data, uint32_t length);
#define HAKIOS_HID_ADD          1
#define HAKIOS_HID_REPORT       2
#define HAKIOS_HID_REMOVE       3

extern "C" boolean_t PE_parse_boot_argn(const char * arg_string, void * arg_ptr, int max_len);

enum {
	kMethodCreate = 0,
	kMethodTerminate = 1,
	kMethodHandleReport = 2,
	kMethodPostReportResponse = 3,
	kMethodPostReportResponseLength = 5,
};

enum {
	kHIDLibMethodOpen = 0,
	kHIDLibMethodClose = 1,
	kHIDLibMethodGetReport = 2,
	kHIDLibMethodSetProperty = 3,
	kHIDLibMethodGetDescriptor = 4,
};

#define QUEUE_BYTES             4096u   /* the request queue: a page */
#define NATIVE_QUEUE_BYTES      16384u  /* input report queue per native HID device: 1 arm64e page */
#define QUEUE_HEADER            12u     /* IODataQueueMemory: queueSize, head, tail */
#define QUEUE_APPENDIX          32u     /* IODataQueueAppendix: a version and a mach_msg_header_t */

/* ============================================================================
 * Part 1: Existing IOHIDResource / IOHIDUserDevice / UserClient (bluetoothd)
 * ========================================================================== */

class IOHIDResource : public IOService
{
	OSDeclareDefaultStructors(IOHIDResource);

public:
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOHIDResource, IOService);

/* the device a program made: a registry entry for IOConnectGetService, its properties for ioreg */
class IOHIDUserDevice : public IOService
{
	OSDeclareDefaultStructors(IOHIDUserDevice);
};

OSDefineMetaClassAndStructors(IOHIDUserDevice, IOService);

class IOHIDResourceDeviceUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IOHIDResourceDeviceUserClient);

	uint32_t fID;                           /* the device's number in /dev/hakios-hid, 0 before it is made */
	uint32_t fReports;
	IOHIDUserDevice * fDevice;
	IOBufferMemoryDescriptor * fQueue;
	char fProcess[33];

	IOReturn create(IOExternalMethodArguments * args);
	IOReturn handleReport(IOExternalMethodArguments * args);
	void end(void);

public:
	virtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual IOService * getService(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOHIDResourceDeviceUserClient, IOUserClient);

static uint32_t gHIDNextID = 1;

bool
IOHIDResource::start(IOService * provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientClassKey, "IOHIDResourceDeviceUserClient");
	registerService();
	return true;
}

bool
IOHIDResourceDeviceUserClient::initWithTask(task_t owningTask, void * securityID, UInt32 type)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type)) {
		return false;
	}
	proc_selfname(fProcess, sizeof(fProcess));
	return true;
}

void
IOHIDResourceDeviceUserClient::end(void)
{
	if (fID != 0) {
		hakios_hid_post(HAKIOS_HID_REMOVE, fID, mach_absolute_time(), NULL, 0);
		hakios_tl("hid: %s's device %u gone (%u reports)\n", fProcess, fID, fReports);
		fID = 0;
	}
	if (fDevice != NULL) {
		fDevice->detach(this);
		OSSafeReleaseNULL(fDevice);
	}
}

void
IOHIDResourceDeviceUserClient::free(void)
{
	end();
	OSSafeReleaseNULL(fQueue);
	IOUserClient::free();
}

IOReturn
IOHIDResourceDeviceUserClient::clientClose(void)
{
	end();
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

IOService *
IOHIDResourceDeviceUserClient::getService(void)
{
	return fDevice != NULL ? (IOService *) fDevice : getProvider();
}

/* told when a request is queued for the device; none ever is */
IOReturn
IOHIDResourceDeviceUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon)
{
	releaseNotificationPort(port);
	return kIOReturnSuccess;
}

IOReturn
IOHIDResourceDeviceUserClient::clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory)
{
	if (type != 0) {
		return kIOReturnUnsupported;
	}
	if (fQueue == NULL) {
		fQueue = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut | kIOMemoryKernelUserShared,
		    QUEUE_BYTES, page_size);
		if (fQueue == NULL) {
			return kIOReturnNoMemory;
		}
		bzero(fQueue->getBytesNoCopy(), QUEUE_BYTES);
		*(uint32_t *) fQueue->getBytesNoCopy() = QUEUE_BYTES - QUEUE_HEADER - QUEUE_APPENDIX;   /* queueSize; head = tail */
	}
	fQueue->retain();
	*memory = fQueue;
	*options = 0;
	return kIOReturnSuccess;
}

/* a structure input: in the message, or (over 4 KB) a memory descriptor, read into a buffer of ours */
static uint8_t *
structureInput(IOExternalMethodArguments * args, uint32_t * length, bool terminate)
{
	uint32_t n = args->structureInputDescriptor != NULL ? (uint32_t) args->structureInputDescriptor->getLength() :
	    args->structureInputSize;
	uint8_t * bytes;

	if (n == 0 || n > 64 * 1024 || (bytes = (uint8_t *) IOMallocData(n + 1)) == NULL) {
		return NULL;
	}
	if (args->structureInputDescriptor != NULL) {
		if (args->structureInputDescriptor->prepare() != kIOReturnSuccess) {
			IOFreeData(bytes, n + 1);
			return NULL;
		}
		args->structureInputDescriptor->readBytes(0, bytes, n);
		args->structureInputDescriptor->complete();
	} else {
		memcpy(bytes, args->structureInput, n);
	}
	bytes[n] = 0;
	*length = terminate && bytes[n - 1] != 0 ? n + 1 : n;   /* (the XML handed on as a C string) */
	return bytes;
}

IOReturn
IOHIDResourceDeviceUserClient::create(IOExternalMethodArguments * args)
{
	uint32_t length = 0;
	uint8_t * xml;
	OSObject * parsed;
	OSDictionary * properties;
	OSString * error = NULL;
	char product[64] = "?";

	if (fID != 0) {
		return kIOReturnBusy;
	}
	if ((xml = structureInput(args, &length, true)) == NULL) {
		return kIOReturnBadArgument;
	}
	parsed = OSUnserializeXML((const char *) xml, length, &error);
	properties = OSDynamicCast(OSDictionary, parsed);
	if (properties == NULL) {
		hakios_tl("hid: %s's device: its properties do not read (%s)\n", fProcess,
		    error != NULL ? error->getCStringNoCopy() : "not a dictionary");
		OSSafeReleaseNULL(error);
		OSSafeReleaseNULL(parsed);
		IOFreeData(xml, (args->structureInputDescriptor != NULL ? (uint32_t) args->structureInputDescriptor->getLength() :
		    args->structureInputSize) + 1);
		return kIOReturnBadArgument;
	}
	{
		OSString * name = OSDynamicCast(OSString, properties->getObject("Product"));
		OSData * descriptor = OSDynamicCast(OSData, properties->getObject("ReportDescriptor"));

		if (name != NULL) {
			strlcpy(product, name->getCStringNoCopy(), sizeof(product));
		}
		fDevice = OSTypeAlloc(IOHIDUserDevice);
		if (fDevice != NULL && (!fDevice->init(properties) || !fDevice->attach(this))) {
			OSSafeReleaseNULL(fDevice);
		}
		fID = (uint32_t) OSIncrementAtomic((volatile SInt32 *) &gHIDNextID);
		hakios_hid_post(HAKIOS_HID_ADD, fID, mach_absolute_time(), xml, length);
		hakios_tl("hid: %s made device %u, \"%s\": a report descriptor of %u bytes, properties %u bytes\n", fProcess, fID,
		    product, descriptor != NULL ? descriptor->getLength() : 0, length);
	}
	parsed->release();
	IOFreeData(xml, (args->structureInputDescriptor != NULL ? (uint32_t) args->structureInputDescriptor->getLength() :
	    args->structureInputSize) + 1);
	return kIOReturnSuccess;
}

IOReturn
IOHIDResourceDeviceUserClient::handleReport(IOExternalMethodArguments * args)
{
	uint32_t length = 0, size;
	uint64_t time = args->scalarInputCount >= 1 && args->scalarInput[0] != 0 ? args->scalarInput[0] : mach_absolute_time();
	uint8_t * report;

	if (fID == 0) {
		return kIOReturnNotReady;
	}
	size = args->structureInputDescriptor != NULL ? (uint32_t) args->structureInputDescriptor->getLength() :
	    args->structureInputSize;
	if ((report = structureInput(args, &length, false)) == NULL) {
		return kIOReturnBadArgument;
	}
	hakios_hid_post(HAKIOS_HID_REPORT, fID, time, report, length);
	if (fReports++ < 3) {
		hakios_tl("hid: device %u: a report of %u bytes (%02x %02x %02x ...)\n", fID, length, report[0],
		    length > 1 ? report[1] : 0, length > 2 ? report[2] : 0);
	}
	IOFreeData(report, size + 1);
	return kIOReturnSuccess;
}

IOReturn
IOHIDResourceDeviceUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	static uint32_t unknown;

	switch (selector) {
	case kMethodCreate:
		return create(args);
	case kMethodTerminate:
		end();
		return kIOReturnSuccess;
	case kMethodHandleReport:
		return handleReport(args);
	case kMethodPostReportResponse:
	case kMethodPostReportResponseLength:
		return kIOReturnSuccess;
	default:
		if (unknown++ < 8) {
			hakios_tl("hid: %s asks method %u of its device, which there is not here\n", fProcess, selector);
		}
		return kIOReturnUnsupported;
	}
}

/* ============================================================================
 * Part 2: Native Kernel IOHIDDevice / IOHIDEventService / IOHIDLibUserClient
 *         (Project Sandcastle / Karabiner-DriverKit standard route)
 * ========================================================================== */

static OSArray *
makeUsagePairs(uint32_t page, uint32_t usage, uint32_t altPage, uint32_t altUsage)
{
	OSArray * arr = OSArray::withCapacity(altPage != 0 ? 2 : 1);
	OSDictionary * d1;
	OSNumber * p1;
	OSNumber * u1;

	if (arr == NULL) {
		return NULL;
	}
	d1 = OSDictionary::withCapacity(2);
	p1 = OSNumber::withNumber(page, 32);
	u1 = OSNumber::withNumber(usage, 32);
	if (d1 != NULL && p1 != NULL && u1 != NULL) {
		d1->setObject("DeviceUsagePage", p1);
		d1->setObject("DeviceUsage", u1);
		arr->setObject(d1);
	}
	OSSafeReleaseNULL(d1);
	OSSafeReleaseNULL(p1);
	OSSafeReleaseNULL(u1);

	if (altPage != 0) {
		OSDictionary * d2 = OSDictionary::withCapacity(2);
		OSNumber * p2 = OSNumber::withNumber(altPage, 32);
		OSNumber * u2 = OSNumber::withNumber(altUsage, 32);
		if (d2 != NULL && p2 != NULL && u2 != NULL) {
			d2->setObject("DeviceUsagePage", p2);
			d2->setObject("DeviceUsage", u2);
			arr->setObject(d2);
		}
		OSSafeReleaseNULL(d2);
		OSSafeReleaseNULL(p2);
		OSSafeReleaseNULL(u2);
	}
	return arr;
}

static void
setNumberProperty(IORegistryEntry * entry, const char * key, uint32_t value)
{
	OSNumber * num = OSNumber::withNumber(value, 32);
	if (num != NULL) {
		entry->setProperty(key, num);
		num->release();
	}
}

static void
setBoolProperty(IORegistryEntry * entry, const char * key, bool value)
{
	entry->setProperty(key, value ? kOSBooleanTrue : kOSBooleanFalse);
}

static void
populateCommonHIDProperties(IORegistryEntry * entry, const struct hakios_iohid_dev_spec * spec)
{
	OSArray * pairs;

	setNumberProperty(entry, "PrimaryUsagePage", spec->primary_page);
	setNumberProperty(entry, "PrimaryUsage", spec->primary_usage);
	setNumberProperty(entry, "DeviceUsagePage", spec->primary_page);
	setNumberProperty(entry, "DeviceUsage", spec->primary_usage);
	pairs = makeUsagePairs(spec->primary_page, spec->primary_usage, spec->alt_page, spec->alt_usage);
	if (pairs != NULL) {
		entry->setProperty("DeviceUsagePairs", pairs);
		pairs->release();
	}
	setBoolProperty(entry, "Built-In", true);
	entry->setProperty("Transport", spec->transport);
	entry->setProperty("Manufacturer", "HakiOS");
	entry->setProperty("Product", spec->product);
	setNumberProperty(entry, "VendorID", 0u);
	setNumberProperty(entry, "ProductID", spec->kind + 1u);
	setNumberProperty(entry, "VersionNumber", 0x0200u);
	setNumberProperty(entry, "LocationID", spec->location_id);
	setNumberProperty(entry, "ReportInterval", 100000u); /* default 100 ms (10 Hz) */
	if (spec->display_integrated) {
		setBoolProperty(entry, "DisplayIntegrated", true);
	}
	if (spec->als_sensor_type >= 0) {
		setNumberProperty(entry, "ALSSensorType", (uint32_t) spec->als_sensor_type);
	}
}

/* Paired IORegistryEntry child exposing IOHIDEventService matching & properties. */
class IOHIDEventService : public IOService
{
	OSDeclareDefaultStructors(IOHIDEventService);

	const struct hakios_iohid_dev_spec * fSpec;
	uint32_t fReportIntervalUs;
	int32_t fDetectionMode;
	int32_t fTouchMode;
	bool fOpenedByEventSystem;

public:
	bool initWithSpec(const struct hakios_iohid_dev_spec * spec);
	void updatePropertyValue(const char * key, uint32_t value);
	uint32_t getReportIntervalUs(void) const { return fReportIntervalUs; }
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOHIDEventService, IOService);

bool
IOHIDEventService::initWithSpec(const struct hakios_iohid_dev_spec * spec)
{
	if (spec == NULL || !IOService::init()) {
		return false;
	}
	fSpec = spec;
	/* Default values initialized via scalar writes (avoid NEON constant-pair coalescing). */
	*(__volatile uint32_t *)&fReportIntervalUs = 100000u;
	*(__volatile int32_t *)&fDetectionMode = -1;
	*(__volatile int32_t *)&fTouchMode = 0x1;
	fOpenedByEventSystem = false;
	return true;
}

bool
IOHIDEventService::start(IOService * provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	if (fSpec != NULL) {
		populateCommonHIDProperties(this, fSpec);
		setBoolProperty(this, "DeviceOpenedByEventSystem", fOpenedByEventSystem);
		setProperty(kIOUserClientClassKey, "IOHIDLibUserClient");
	}
	registerService();
	return true;
}

void
IOHIDEventService::updatePropertyValue(const char * key, uint32_t value)
{
	if (key == NULL) {
		return;
	}
	if (strcmp(key, "ReportInterval") == 0) {
		fReportIntervalUs = value;
		setNumberProperty(this, "ReportInterval", value);
	} else if (strcmp(key, "DetectionMode") == 0) {
		fDetectionMode = (int32_t) value;
		setNumberProperty(this, "DetectionMode", value);
	} else if (strcmp(key, "TouchDetectionMode") == 0) {
		fTouchMode = (int32_t) value;
		setNumberProperty(this, "TouchDetectionMode", value);
	} else if (strcmp(key, "DeviceOpenedByEventSystem") == 0) {
		fOpenedByEventSystem = (value != 0);
		setBoolProperty(this, "DeviceOpenedByEventSystem", fOpenedByEventSystem);
	}
}

/* Base native kernel IOHIDDevice with real descriptor, IODataQueue ring, and event service child. */
class IOHIDDevice : public IOService
{
	OSDeclareDefaultStructors(IOHIDDevice);

protected:
	const struct hakios_iohid_dev_spec * fSpec;
	IOLock * fLock;
	IOBufferMemoryDescriptor * fQueue;
	IOHIDEventService * fEventService;
	uint8_t fLastReport[HAKIOS_HID_MAX_REPORT_BYTES];
	uint32_t fLastReportLen;
	uint64_t fLastTimestamp;
	uint64_t fReportCount;
	uint32_t fDroppedCount;
	uint32_t fOverwrittenCount;
	uint32_t fMappedCount;
	uint32_t fSeq;

	bool enqueueReportLocked(const void * data, uint32_t length, uint64_t timestamp);

public:
	virtual bool initWithSpec(const struct hakios_iohid_dev_spec * spec);
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;

	virtual IOReturn newReportDescriptor(IOMemoryDescriptor ** descriptor) const;
	virtual IOReturn pushInputReport(const void * data, uint32_t length, uint64_t timestamp);
	virtual IOReturn copyLastReport(void * outBuf, uint32_t * inOutLen, uint64_t * timestampOut);
	virtual IOReturn copyQueueMemory(IOMemoryDescriptor ** memory);
	virtual void noteQueueMapped(bool mapped);
	virtual void setServiceProperty(const char * key, uint32_t value);
	virtual uint64_t getStats(uint32_t * droppedOut, uint32_t * intervalUsOut);
	virtual const struct hakios_iohid_dev_spec * getSpec(void) const { return fSpec; }
};

OSDefineMetaClassAndStructors(IOHIDDevice, IOService);

bool
IOHIDDevice::initWithSpec(const struct hakios_iohid_dev_spec * spec)
{
	if (spec == NULL || !IOService::init()) {
		return false;
	}
	fSpec = spec;
	fLock = IOLockAlloc();
	if (fLock == NULL) {
		return false;
	}
	fQueue = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
	    kIODirectionInOut | kIOMemoryKernelUserShared, NATIVE_QUEUE_BYTES, page_size);
	if (fQueue == NULL) {
		IOLockFree(fLock);
		fLock = NULL;
		return false;
	}
	uint8_t * base = (uint8_t *) fQueue->getBytesNoCopy();
	bzero(base, NATIVE_QUEUE_BYTES);
	uint32_t usable = NATIVE_QUEUE_BYTES - QUEUE_HEADER - QUEUE_APPENDIX;
	memcpy(base, &usable, sizeof(usable)); /* queueSize; head = tail = 0 */
	bzero(fLastReport, sizeof(fLastReport));
	fLastReportLen = 0;
	fLastTimestamp = 0;
	fReportCount = 0;
	fDroppedCount = 0;
	fOverwrittenCount = 0;
	fMappedCount = 0;
	fSeq = 0;
	return true;
}

bool
IOHIDDevice::start(IOService * provider)
{
	OSData * descData;

	if (!IOService::start(provider) || fSpec == NULL) {
		return false;
	}
	populateCommonHIDProperties(this, fSpec);
	descData = OSData::withBytes(fSpec->desc, fSpec->desc_len);
	if (descData != NULL) {
		setProperty("ReportDescriptor", descData);
		descData->release();
	}
	setNumberProperty(this, "MaxInputReportSize", fSpec->max_input_bytes);
	setNumberProperty(this, "MaxFeatureReportSize", fSpec->max_feature_bytes);
	setNumberProperty(this, "MaxOutputReportSize", 0u);
	setProperty(kIOUserClientClassKey, "IOHIDLibUserClient");

	fEventService = OSTypeAlloc(IOHIDEventService);
	if (fEventService != NULL) {
		if (!fEventService->initWithSpec(fSpec) || !fEventService->attach(this) || !fEventService->start(this)) {
			if (fEventService->getProvider() == this) {
				fEventService->detach(this);
			}
			OSSafeReleaseNULL(fEventService);
		}
	}
	registerService();
	return true;
}

void
IOHIDDevice::free(void)
{
	if (fEventService != NULL) {
		fEventService->detach(this);
		OSSafeReleaseNULL(fEventService);
	}
	OSSafeReleaseNULL(fQueue);
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOService::free();
}

IOReturn
IOHIDDevice::newReportDescriptor(IOMemoryDescriptor ** descriptor) const
{
	if (descriptor == NULL || fSpec == NULL) {
		return kIOReturnBadArgument;
	}
	IOBufferMemoryDescriptor * md = IOBufferMemoryDescriptor::withBytes(fSpec->desc, fSpec->desc_len, kIODirectionOut);
	if (md == NULL) {
		return kIOReturnNoMemory;
	}
	*descriptor = md;
	return kIOReturnSuccess;
}

bool
IOHIDDevice::enqueueReportLocked(const void * data, uint32_t length, uint64_t timestamp)
{
	if (fQueue == NULL || length == 0 || length > HAKIOS_HID_MAX_REPORT_BYTES) {
		return false;
	}
	uint8_t * base = (uint8_t *) fQueue->getBytesNoCopy();
	uint32_t evicted = 0u;
	bool allowOverwrite = (fMappedCount == 0u);
	if (!hakios_iohid_ring_enqueue(base, QUEUE_HEADER, data, length, timestamp, allowOverwrite, &evicted)) {
		fDroppedCount++;
		return false;
	}
	fOverwrittenCount += evicted;
	return true;
}

IOReturn
IOHIDDevice::pushInputReport(const void * data, uint32_t length, uint64_t timestamp)
{
	if (data == NULL || length == 0 || length > HAKIOS_HID_MAX_REPORT_BYTES || fLock == NULL) {
		return kIOReturnBadArgument;
	}
	if (timestamp == 0) {
		timestamp = mach_absolute_time();
	}
	IOLockLock(fLock);
	memcpy(fLastReport, data, length);
	fLastReportLen = length;
	fLastTimestamp = timestamp;
	fReportCount++;
	bool queued = enqueueReportLocked(data, length, timestamp);
	IOLockUnlock(fLock);
	return queued ? kIOReturnSuccess : kIOReturnNoSpace;
}

IOReturn
IOHIDDevice::copyLastReport(void * outBuf, uint32_t * inOutLen, uint64_t * timestampOut)
{
	if (outBuf == NULL || inOutLen == NULL || fLock == NULL) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fLock);
	if (fLastReportLen == 0) {
		IOLockUnlock(fLock);
		return kIOReturnNotReady;
	}
	uint32_t n = fLastReportLen < *inOutLen ? fLastReportLen : *inOutLen;
	memcpy(outBuf, fLastReport, n);
	*inOutLen = n;
	if (timestampOut != NULL) {
		*timestampOut = fLastTimestamp;
	}
	IOLockUnlock(fLock);
	return kIOReturnSuccess;
}

IOReturn
IOHIDDevice::copyQueueMemory(IOMemoryDescriptor ** memory)
{
	if (memory == NULL || fQueue == NULL) {
		return kIOReturnNotReady;
	}
	fQueue->retain();
	*memory = fQueue;
	return kIOReturnSuccess;
}

void
IOHIDDevice::noteQueueMapped(bool mapped)
{
	if (fLock == NULL) {
		return;
	}
	IOLockLock(fLock);
	if (mapped) {
		fMappedCount++;
	} else if (fMappedCount > 0u) {
		fMappedCount--;
	}
	IOLockUnlock(fLock);
}

void
IOHIDDevice::setServiceProperty(const char * key, uint32_t value)
{
	if (fEventService != NULL) {
		fEventService->updatePropertyValue(key, value);
	}
	if (key != NULL && strcmp(key, "ReportInterval") == 0) {
		setNumberProperty(this, "ReportInterval", value);
	}
}

uint64_t
IOHIDDevice::getStats(uint32_t * droppedOut, uint32_t * intervalUsOut)
{
	uint64_t count = 0;
	if (fLock == NULL) {
		return 0;
	}
	IOLockLock(fLock);
	count = fReportCount;
	if (droppedOut != NULL) {
		*droppedOut = fDroppedCount;
	}
	if (intervalUsOut != NULL) {
		*intervalUsOut = fEventService != NULL ? fEventService->getReportIntervalUs() : 0u;
	}
	IOLockUnlock(fLock);
	return count;
}

/* UserClient for native IOHIDDevice / IOHIDEventService nodes. */
class IOHIDLibUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IOHIDLibUserClient);

	IOHIDDevice * fOwner;
	bool fOpened;
	bool fMapped;

public:
	virtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual IOService * getService(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOHIDLibUserClient, IOUserClient);

bool
IOHIDLibUserClient::initWithTask(task_t owningTask, void * securityID, UInt32 type)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type)) {
		return false;
	}
	fOwner = NULL;
	fOpened = false;
	fMapped = false;
	return true;
}

bool
IOHIDLibUserClient::start(IOService * provider)
{
	if (!IOUserClient::start(provider)) {
		return false;
	}
	fOwner = OSDynamicCast(IOHIDDevice, provider);
	if (fOwner == NULL && provider != NULL) {
		fOwner = OSDynamicCast(IOHIDDevice, provider->getProvider());
	}
	return fOwner != NULL;
}

IOReturn
IOHIDLibUserClient::clientClose(void)
{
	fOpened = false;
	if (fMapped && fOwner != NULL) {
		fMapped = false;
		fOwner->noteQueueMapped(false);
	}
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

IOService *
IOHIDLibUserClient::getService(void)
{
	return fOwner != NULL ? (IOService *) fOwner : getProvider();
}

IOReturn
IOHIDLibUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon)
{
	releaseNotificationPort(port);
	return kIOReturnSuccess;
}

IOReturn
IOHIDLibUserClient::clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory)
{
	if (type != 0 || fOwner == NULL || options == NULL || memory == NULL) {
		return kIOReturnUnsupported;
	}
	*options = 0;
	IOReturn ret = fOwner->copyQueueMemory(memory);
	if (ret == kIOReturnSuccess && !fMapped) {
		fMapped = true;
		fOwner->noteQueueMapped(true);
	}
	return ret;
}

IOReturn
IOHIDLibUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	if (fOwner == NULL) {
		return kIOReturnNotAttached;
	}
	switch (selector) {
	case kHIDLibMethodOpen:
		fOpened = true;
		fOwner->setServiceProperty("DeviceOpenedByEventSystem", 1u);
		return kIOReturnSuccess;
	case kHIDLibMethodClose:
		fOpened = false;
		fOwner->setServiceProperty("DeviceOpenedByEventSystem", 0u);
		return kIOReturnSuccess;
	case kHIDLibMethodGetReport: {
		if (args->structureOutput == NULL || args->structureOutputSize == 0) {
			return kIOReturnBadArgument;
		}
		uint32_t len = args->structureOutputSize;
		uint64_t ts = 0;
		IOReturn ret = fOwner->copyLastReport(args->structureOutput, &len, &ts);
		if (ret == kIOReturnSuccess) {
			args->structureOutputSize = len;
			if (args->scalarOutputCount >= 1) {
				args->scalarOutput[0] = ts;
			}
		}
		return ret;
	}
	case kHIDLibMethodSetProperty: {
		/* scalarInput[0] = property code (1=ReportInterval, 2=DetectionMode, 3=TouchDetectionMode)
		 * scalarInput[1] = value */
		if (args->scalarInputCount < 2) {
			return kIOReturnBadArgument;
		}
		uint32_t propCode = (uint32_t) args->scalarInput[0];
		uint32_t val = (uint32_t) args->scalarInput[1];
		const char * key = propCode == 1u ? "ReportInterval" :
		    propCode == 2u ? "DetectionMode" :
		    propCode == 3u ? "TouchDetectionMode" : NULL;
		if (key == NULL) {
			return kIOReturnUnsupported;
		}
		fOwner->setServiceProperty(key, val);
		return kIOReturnSuccess;
	}
	case kHIDLibMethodGetDescriptor: {
		const struct hakios_iohid_dev_spec * spec = fOwner->getSpec();
		if (spec == NULL || args->structureOutput == NULL || args->structureOutputSize < spec->desc_len) {
			return kIOReturnBadArgument;
		}
		memcpy(args->structureOutput, spec->desc, spec->desc_len);
		args->structureOutputSize = spec->desc_len;
		return kIOReturnSuccess;
	}
	default:
		return kIOReturnUnsupported;
	}
}

/* ============================================================================
 * Part 3: Nine Concrete Built-In IOHIDDevice Subclasses
 * ========================================================================== */

#define DECLARE_NATIVE_HID_CLASS(CLS) \
	class CLS : public IOHIDDevice { \
		OSDeclareDefaultStructors(CLS); \
	}; \
	OSDefineMetaClassAndStructors(CLS, IOHIDDevice)

DECLARE_NATIVE_HID_CLASS(HakiOSMultiTouchDevice);
DECLARE_NATIVE_HID_CLASS(HakiOSButtonsDevice);
DECLARE_NATIVE_HID_CLASS(HakiOSAccelerometerDevice);
DECLARE_NATIVE_HID_CLASS(HakiOSGyroscopeDevice);
DECLARE_NATIVE_HID_CLASS(HakiOSALSDevice);
DECLARE_NATIVE_HID_CLASS(HakiOSMagnetometerDevice);
DECLARE_NATIVE_HID_CLASS(HakiOSBarometerDevice);
DECLARE_NATIVE_HID_CLASS(HakiOSOrientationDevice);
DECLARE_NATIVE_HID_CLASS(HakiOSProximityDevice);

/* Global state for native HID devices & stateful multi-touch/button coalescing. */
static IOHIDDevice * gNativeDevices[HAKIOS_IOHID_KIND_COUNT];
static volatile int32_t gNativeEnabled = 0;

static IOLock * gTouchStateLock;
static struct hakios_hid_finger_slot gTouchSlots[HAKIOS_HID_MAX_FINGERS];
static uint32_t gTouchSeq;

static IOLock * gButtonStateLock;
static uint8_t gConsumerButtons;
static uint8_t gHeldKeys[HAKIOS_HID_MAX_KEYS];

static uint32_t gSensorSeq[HAKIOS_IOHID_KIND_COUNT];

static IOHIDDevice *
allocNativeDevice(uint32_t kind)
{
	switch (kind) {
	case HAKIOS_IOHID_MULTITOUCH:    return OSTypeAlloc(HakiOSMultiTouchDevice);
	case HAKIOS_IOHID_BUTTONS:       return OSTypeAlloc(HakiOSButtonsDevice);
	case HAKIOS_IOHID_ACCELEROMETER: return OSTypeAlloc(HakiOSAccelerometerDevice);
	case HAKIOS_IOHID_GYROSCOPE:     return OSTypeAlloc(HakiOSGyroscopeDevice);
	case HAKIOS_IOHID_ALS:           return OSTypeAlloc(HakiOSALSDevice);
	case HAKIOS_IOHID_MAGNETOMETER:  return OSTypeAlloc(HakiOSMagnetometerDevice);
	case HAKIOS_IOHID_BAROMETER:     return OSTypeAlloc(HakiOSBarometerDevice);
	case HAKIOS_IOHID_ORIENTATION:   return OSTypeAlloc(HakiOSOrientationDevice);
	case HAKIOS_IOHID_PROXIMITY:     return OSTypeAlloc(HakiOSProximityDevice);
	default:                         return NULL;
	}
}

static void
startNativeHIDDevices(IOService * resources)
{
	uint32_t enable = 0;
	uint32_t started = 0;

	/* Default OFF until boot-arg native_iohid=1 is explicitly supplied. */
	PE_parse_boot_argn("native_iohid", &enable, sizeof(enable));
	if (enable == 0) {
		hakios_tl("hid: native_iohid=0 (standby; legacy IOHIDResource active)\n");
		return;
	}
	gTouchStateLock = IOLockAlloc();
	gButtonStateLock = IOLockAlloc();
	if (gTouchStateLock == NULL || gButtonStateLock == NULL) {
		hakios_tl("hid: native_iohid: failed to allocate state locks\n");
		return;
	}
	__volatile uint8_t * zslots = (__volatile uint8_t *) gTouchSlots;
	for (size_t z = 0; z < sizeof(gTouchSlots); z++) {
		zslots[z] = 0;
	}
	__volatile uint8_t * zkeys = (__volatile uint8_t *) gHeldKeys;
	for (size_t z = 0; z < sizeof(gHeldKeys); z++) {
		zkeys[z] = 0;
	}
	gConsumerButtons = 0;
	for (uint32_t i = 0; i < HAKIOS_IOHID_KIND_COUNT; i++) {
		const struct hakios_iohid_dev_spec * spec = &hakios_iohid_specs[i];
		IOHIDDevice * dev = allocNativeDevice(i);
		if (dev == NULL || !dev->initWithSpec(spec) || !dev->attach(resources)) {
			OSSafeReleaseNULL(dev);
			hakios_tl("hid: native_iohid: failed to init %s\n", spec->class_name);
			continue;
		}
		if (!dev->start(resources)) {
			dev->detach(resources);
			OSSafeReleaseNULL(dev);
			hakios_tl("hid: native_iohid: failed to start %s\n", spec->class_name);
			continue;
		}
		gNativeDevices[i] = dev;
		started++;
	}
	if (started > 0) {
		__atomic_store_n(&gNativeEnabled, 1, __ATOMIC_RELEASE);
	}
	hakios_tl("hid: native_iohid=1 started %u/%u native IOHIDDevice/IOHIDEventService pairs\n",
	    started, (uint32_t) HAKIOS_IOHID_KIND_COUNT);
}

/* ============================================================================
 * Part 4: Clean In-Kernel Producer C API Hooks (hakios_iohid_api.h)
 * ========================================================================== */

extern "C" int
hakios_iohid_is_enabled(void)
{
	return __atomic_load_n(&gNativeEnabled, __ATOMIC_ACQUIRE);
}

extern "C" int
hakios_iohid_push_touch(uint32_t type, uint32_t finger, uint32_t x, uint32_t y, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_MULTITOUCH];
	struct hakios_hid_touch_report r __attribute__((uninitialized));
	uint8_t count = 0;

	if (!hakios_iohid_is_enabled() || dev == NULL || gTouchStateLock == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	if (finger >= HAKIOS_HID_MAX_FINGERS || (type != HAKIOS_IOHID_TOUCH_DOWN &&
	    type != HAKIOS_IOHID_TOUCH_MOVE && type != HAKIOS_IOHID_TOUCH_UP)) {
		return HAKIOS_IOHID_ERR_BADARG;
	}
	if (x > 65535u) {
		x = 65535u;
	}
	if (y > 65535u) {
		y = 65535u;
	}
	IOLockLock(gTouchStateLock);
	gTouchSlots[finger].contact_id = (uint8_t) finger;
	gTouchSlots[finger].x = (uint16_t) x;
	gTouchSlots[finger].y = (uint16_t) y;
	gTouchSlots[finger].flags = (type == HAKIOS_IOHID_TOUCH_UP) ? 0x00u : 0x03u; /* Tip + InRange */
	r.report_id = HAKIOS_RPT_ID_TOUCH;
	for (uint32_t i = 0; i < HAKIOS_HID_MAX_FINGERS; i++) {
		r.fingers[i] = gTouchSlots[i];
		if ((gTouchSlots[i].flags & 0x01u) != 0) {
			count++;
		}
	}
	r.contact_count = count;
	gTouchSeq++;
	IOLockUnlock(gTouchStateLock);

	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_button(uint32_t button_id, uint32_t down, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_BUTTONS];
	uint32_t bit = hakios_iohid_button_bit(button_id);
	struct hakios_hid_consumer_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL || gButtonStateLock == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	if (bit == 0) {
		return HAKIOS_IOHID_ERR_BADARG;
	}
	IOLockLock(gButtonStateLock);
	if (down != 0) {
		gConsumerButtons |= (uint8_t) bit;
	} else {
		gConsumerButtons &= (uint8_t) ~bit;
	}
	r.report_id = HAKIOS_RPT_ID_CONSUMER_BTNS;
	r.buttons = gConsumerButtons;
	IOLockUnlock(gButtonStateLock);

	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_key(uint8_t hid_usage, uint32_t down, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_BUTTONS];
	struct hakios_hid_keyboard_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL || gButtonStateLock == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	if (hid_usage == 0 || hid_usage > 0xe7u) {
		return HAKIOS_IOHID_ERR_BADARG;
	}
	IOLockLock(gButtonStateLock);
	if (down != 0) {
		bool present = false;
		int freeSlot = -1;
		for (uint32_t i = 0; i < HAKIOS_HID_MAX_KEYS; i++) {
			if (gHeldKeys[i] == hid_usage) {
				present = true;
				break;
			}
			if (gHeldKeys[i] == 0 && freeSlot < 0) {
				freeSlot = (int) i;
			}
		}
		if (!present && freeSlot >= 0) {
			gHeldKeys[freeSlot] = hid_usage;
		}
	} else {
		for (uint32_t i = 0; i < HAKIOS_HID_MAX_KEYS; i++) {
			if (gHeldKeys[i] == hid_usage) {
				gHeldKeys[i] = 0;
			}
		}
	}
	r.report_id = HAKIOS_RPT_ID_KEYBOARD;
	memcpy(r.keys, gHeldKeys, sizeof(r.keys));
	IOLockUnlock(gButtonStateLock);

	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_accel(int32_t mg_x, int32_t mg_y, int32_t mg_z, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_ACCELEROMETER];
	struct hakios_hid_accel_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	uint32_t seq = (uint32_t) OSIncrementAtomic((volatile SInt32 *) &gSensorSeq[HAKIOS_IOHID_ACCELEROMETER]);
	hakios_iohid_encode_accel(&r, mg_x, mg_y, mg_z, seq, time);
	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_gyro(int32_t mrad_x, int32_t mrad_y, int32_t mrad_z, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_GYROSCOPE];
	struct hakios_hid_gyro_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	uint32_t seq = (uint32_t) OSIncrementAtomic((volatile SInt32 *) &gSensorSeq[HAKIOS_IOHID_GYROSCOPE]);
	hakios_iohid_encode_gyro(&r, mrad_x, mrad_y, mrad_z, seq, time);
	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_als(uint32_t lux, uint32_t cct_kelvin, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_ALS];
	struct hakios_hid_als_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	uint32_t seq = (uint32_t) OSIncrementAtomic((volatile SInt32 *) &gSensorSeq[HAKIOS_IOHID_ALS]);
	hakios_iohid_encode_als(&r, lux, cct_kelvin, seq, time);
	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_mag(int32_t nut_x, int32_t nut_y, int32_t nut_z, int32_t accuracy, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_MAGNETOMETER];
	struct hakios_hid_mag_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	uint32_t seq = (uint32_t) OSIncrementAtomic((volatile SInt32 *) &gSensorSeq[HAKIOS_IOHID_MAGNETOMETER]);
	hakios_iohid_encode_mag(&r, nut_x, nut_y, nut_z, accuracy, seq, time);
	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_baro(int32_t mhpa, int32_t temp_mc, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_BAROMETER];
	struct hakios_hid_baro_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	uint32_t seq = (uint32_t) OSIncrementAtomic((volatile SInt32 *) &gSensorSeq[HAKIOS_IOHID_BAROMETER]);
	if (!hakios_iohid_encode_baro(&r, mhpa, temp_mc, seq, time)) {
		return HAKIOS_IOHID_ERR_BADARG;
	}
	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_orientation(uint32_t orientation, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_ORIENTATION];
	struct hakios_hid_orient_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	uint32_t seq = (uint32_t) OSIncrementAtomic((volatile SInt32 *) &gSensorSeq[HAKIOS_IOHID_ORIENTATION]);
	if (!hakios_iohid_encode_orient(&r, orientation, seq, time)) {
		return HAKIOS_IOHID_ERR_BADARG;
	}
	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" int
hakios_iohid_push_proximity(uint32_t near, int32_t dist_mm, uint64_t time)
{
	IOHIDDevice * dev = gNativeDevices[HAKIOS_IOHID_PROXIMITY];
	struct hakios_hid_prox_report r;

	if (!hakios_iohid_is_enabled() || dev == NULL) {
		return HAKIOS_IOHID_ERR_DISABLED;
	}
	uint32_t seq = (uint32_t) OSIncrementAtomic((volatile SInt32 *) &gSensorSeq[HAKIOS_IOHID_PROXIMITY]);
	hakios_iohid_encode_prox(&r, near, dist_mm, seq, time);
	return dev->pushInputReport(&r, (uint32_t) sizeof(r), time) == kIOReturnSuccess ?
	    HAKIOS_IOHID_OK : HAKIOS_IOHID_ERR_FULL;
}

extern "C" uint64_t
hakios_iohid_get_stats(uint32_t device_kind, uint32_t * dropped_out, uint32_t * interval_us_out)
{
	if (device_kind >= HAKIOS_IOHID_KIND_COUNT || gNativeDevices[device_kind] == NULL) {
		if (dropped_out != NULL) {
			*dropped_out = 0;
		}
		if (interval_us_out != NULL) {
			*interval_us_out = 0;
		}
		return 0;
	}
	return gNativeDevices[device_kind]->getStats(dropped_out, interval_us_out);
}

/* ============================================================================
 * Part 5: Entry point called by GenericARMPE (MiniDrivers.h)
 * ========================================================================== */

void
MiniIOHIDResourceStart(void)
{
	IOService * resources = IOService::getResourceService();
	IOHIDResource * service = OSTypeAlloc(IOHIDResource);

	if (resources == NULL || service == NULL || !service->init() || !service->attach(resources)) {
		OSSafeReleaseNULL(service);
		hakios_tl("hid: cannot create IOHIDResource\n");
		return;
	}
	if (!service->start(resources)) {
		service->detach(resources);
	}
	service->release();

	startNativeHIDDevices(resources);
}
