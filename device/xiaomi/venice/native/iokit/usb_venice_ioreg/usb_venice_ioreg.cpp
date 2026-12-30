/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * usb_venice_ioreg.cpp -- Zero-startup-section stock-iOS 24C69 IORegistry USB
 * ecosystem publisher for SM8950 ("venice").
 *
 * Publishes and dynamically updates:
 *   1. Root "HakiosUSBState" dictionary on IOService::getServiceRoot()
 *   2. Real IOService nodes matching stock iOS 24C69 daemons:
 *        - IOPort -> IOPortTransportStateUSB : IOPortTransportState
 *            (matched by powerd: Active, DataRole=1/"Device", TransportType=2/"USB2")
 *        - IOAccessoryManager
 *            (matched by accessoryd / powerd)
 *        - AppleUSBDeviceMux : AppleUSBMux
 *            (matched by lockdownd / usbmuxd: IsActive, USBDeviceFunction="AppleUSBMux")
 *        - IOUSBDeviceInterface
 *            (matched by lockdownd: USBDeviceFunction="AppleUSBMux", idVendor/idProduct)
 *
 * Lazy OSMetaClass registration via OSMetaClass::preModLoad(g_kernel_kmod_info.name)
 * + placement-new MetaClass + OSMetaClass::postModLoad() guarantees:
 *   - startup_sections == 0 (__mod_init_func == 0, __kalloc_type == 0)
 *   - startup_initializers delta == 0
 *   - dc_zva == 0, fp_simd == 0
 */
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>

#include "hakios_usb_ecosystem_kabi.h"

extern "C" kmod_info_t g_kernel_kmod_info;

/*
 * Define a concrete IOService subclass without global C++ constructors or
 * typed-kalloc startup descriptors so startup_sections == 0 strictly holds.
 */
#define HAKIOS_DECLARE_IOSERVICE_SUBCLASS(ClassName, SuperName)                   \
class ClassName : public SuperName {                                              \
public:                                                                           \
	class MetaClass : public OSMetaClass {                                    \
	public:                                                                   \
		explicit MetaClass(const OSMetaClass *inSuper)                    \
		    : OSMetaClass(#ClassName, inSuper,                            \
		          (unsigned int)sizeof(ClassName)) {}                     \
		virtual OSObject *alloc() const APPLE_KEXT_OVERRIDE;              \
		static void *operator new(size_t, void *p) noexcept { return p; } \
		static void operator delete(void *, size_t) noexcept {}           \
	};                                                                        \
	static MetaClass *sMeta;                                                  \
	virtual const OSMetaClass *getMetaClass() const APPLE_KEXT_OVERRIDE       \
	{                                                                         \
		return sMeta;                                                     \
	}                                                                         \
protected:                                                                        \
	explicit ClassName(const OSMetaClass *meta) : SuperName(meta) {}          \
	virtual ~ClassName() APPLE_KEXT_OVERRIDE {}                               \
public:                                                                           \
	ClassName() : SuperName(sMeta)                                            \
	{                                                                         \
		if (sMeta != nullptr) {                                           \
			sMeta->instanceConstructed();                             \
		}                                                                 \
	}                                                                         \
	static void *operator new(size_t size)                                    \
	{                                                                         \
		return OSObject::operator new(size);                              \
	}                                                                         \
	static void operator delete(void *mem, size_t size)                       \
	{                                                                         \
		OSObject::operator delete(mem, size);                             \
	}                                                                         \
};                                                                                \
ClassName::MetaClass *ClassName::sMeta = nullptr;                                 \
OSObject *ClassName::MetaClass::alloc() const                                     \
{                                                                                 \
	return new ClassName;                                                     \
}

HAKIOS_DECLARE_IOSERVICE_SUBCLASS(IOPort, IOService)
HAKIOS_DECLARE_IOSERVICE_SUBCLASS(IOPortTransportState, IOService)
HAKIOS_DECLARE_IOSERVICE_SUBCLASS(IOPortTransportStateUSB, IOPortTransportState)
HAKIOS_DECLARE_IOSERVICE_SUBCLASS(IOAccessoryManager, IOService)
HAKIOS_DECLARE_IOSERVICE_SUBCLASS(AppleUSBMux, IOService)
HAKIOS_DECLARE_IOSERVICE_SUBCLASS(AppleUSBDeviceMux, AppleUSBMux)
HAKIOS_DECLARE_IOSERVICE_SUBCLASS(IOUSBDeviceInterface, IOService)

struct alignas(alignof(OSMetaClass)) meta_slot {
	uint8_t bytes[sizeof(IOPort::MetaClass)];
};

static meta_slot g_meta_ioport;
static meta_slot g_meta_ioport_ts;
static meta_slot g_meta_ioport_ts_usb;
static meta_slot g_meta_acc_mgr;
static meta_slot g_meta_usb_mux;
static meta_slot g_meta_usb_dev_mux;
static meta_slot g_meta_usb_dev_if;

static uint32_t g_ioreg_spin = 0u;
static bool g_meta_ready = false;
static bool g_meta_attempted = false;

static IOService *g_srv_ioport = nullptr;
static IOService *g_srv_ioport_usb = nullptr;
static IOService *g_srv_acc_mgr = nullptr;
static IOService *g_srv_usb_dev_mux = nullptr;
static IOService *g_srv_usb_dev_if = nullptr;

static bool
ioreg_lock(void)
{
	for (uint32_t i = 0u; i < 200000u; i++) {
		if (__atomic_exchange_n(&g_ioreg_spin, 1u, __ATOMIC_ACQUIRE) == 0u) {
			return true;
		}
	}
	return false;
}

static void
ioreg_unlock(void)
{
	__atomic_store_n(&g_ioreg_spin, 0u, __ATOMIC_RELEASE);
}

static void
set_prop_bool(IORegistryEntry *entry, const char *key, bool val)
{
	if (entry != nullptr) {
		entry->setProperty(key, val);
	}
}

static void
set_prop_u32(IORegistryEntry *entry, const char *key, uint32_t val)
{
	if (entry != nullptr) {
		entry->setProperty(key, (unsigned long long)val, 32);
	}
}

static void
set_prop_s32(IORegistryEntry *entry, const char *key, int32_t val)
{
	if (entry != nullptr) {
		entry->setProperty(key, (unsigned long long)(int64_t)val, 32);
	}
}

static void
set_prop_cstr(IORegistryEntry *entry, const char *key, const char *val)
{
	if (entry != nullptr && val != nullptr) {
		entry->setProperty(key, val);
	}
}

static void
dict_set_u32(OSDictionary *dict, const char *key, uint32_t val)
{
	OSNumber *num = OSNumber::withNumber((unsigned long long)val, 32);
	if (num != nullptr) {
		dict->setObject(key, num);
		num->release();
	}
}

static void
dict_set_s32(OSDictionary *dict, const char *key, int32_t val)
{
	OSNumber *num = OSNumber::withNumber((unsigned long long)(int64_t)val, 32);
	if (num != nullptr) {
		dict->setObject(key, num);
		num->release();
	}
}

static void
dict_set_bool(OSDictionary *dict, const char *key, bool val)
{
	OSBoolean *b = OSBoolean::withBoolean(val);
	if (b != nullptr) {
		dict->setObject(key, b);
		b->release();
	}
}

static void
dict_set_cstr(OSDictionary *dict, const char *key, const char *val)
{
	OSString *s = OSString::withCString(val);
	if (s != nullptr) {
		dict->setObject(key, s);
		s->release();
	}
}

static const OSMetaClass *
lookup_metaclass(const char *cname)
{
	const OSSymbol *sym = OSSymbol::withCStringNoCopy(cname);
	if (sym == nullptr) {
		return nullptr;
	}
	const OSMetaClass *mc = OSMetaClass::getMetaClassWithName(sym);
	sym->release();
	return mc;
}

static bool
ensure_metaclasses_registered(void)
{
	if (g_meta_ready) {
		return true;
	}
	if (g_meta_attempted) {
		return false;
	}
	const OSMetaClass *ioServiceMeta = &IOService::gMetaClass;
	const char *kmod_name = g_kernel_kmod_info.name;
	if (kmod_name == nullptr || kmod_name[0] == '\0') {
		kmod_name = "com.apple.kernel";
	}

	g_meta_attempted = true;
	void *handle = OSMetaClass::preModLoad(kmod_name);
	if (handle == nullptr) {
		return false;
	}

	if (lookup_metaclass("IOPort") == nullptr) {
		IOPort::sMeta = new (&g_meta_ioport) IOPort::MetaClass(ioServiceMeta);
	}
	const OSMetaClass *tsSuper = lookup_metaclass("IOPortTransportState");
	if (tsSuper == nullptr) {
		IOPortTransportState::sMeta =
		    new (&g_meta_ioport_ts) IOPortTransportState::MetaClass(ioServiceMeta);
		tsSuper = IOPortTransportState::sMeta;
	}
	if (lookup_metaclass("IOPortTransportStateUSB") == nullptr && tsSuper != nullptr) {
		IOPortTransportStateUSB::sMeta =
		    new (&g_meta_ioport_ts_usb) IOPortTransportStateUSB::MetaClass(tsSuper);
	}
	if (lookup_metaclass("IOAccessoryManager") == nullptr) {
		IOAccessoryManager::sMeta =
		    new (&g_meta_acc_mgr) IOAccessoryManager::MetaClass(ioServiceMeta);
	}
	const OSMetaClass *muxSuper = lookup_metaclass("AppleUSBMux");
	if (muxSuper == nullptr) {
		AppleUSBMux::sMeta =
		    new (&g_meta_usb_mux) AppleUSBMux::MetaClass(ioServiceMeta);
		muxSuper = AppleUSBMux::sMeta;
	}
	if (lookup_metaclass("AppleUSBDeviceMux") == nullptr && muxSuper != nullptr) {
		AppleUSBDeviceMux::sMeta =
		    new (&g_meta_usb_dev_mux) AppleUSBDeviceMux::MetaClass(muxSuper);
	}
	if (lookup_metaclass("IOUSBDeviceInterface") == nullptr) {
		IOUSBDeviceInterface::sMeta =
		    new (&g_meta_usb_dev_if) IOUSBDeviceInterface::MetaClass(ioServiceMeta);
	}

	OSReturn rc = OSMetaClass::postModLoad(handle);
	if (rc != kOSReturnSuccess) {
		return false;
	}
	g_meta_ready = true;
	return true;
}

static IOService *
instantiate_service(const char *class_name, IOService *provider, const char *node_name)
{
	if (provider == nullptr) {
		return nullptr;
	}
	OSObject *raw = OSMetaClass::allocClassWithName(class_name);
	IOService *srv = OSDynamicCast(IOService, raw);
	if (srv == nullptr) {
		if (raw != nullptr) {
			raw->release();
		}
		return nullptr;
	}
	if (!srv->init(nullptr)) {
		srv->release();
		return nullptr;
	}
	if (node_name != nullptr) {
		srv->setName(node_name);
	}
	if (!srv->attach(provider)) {
		srv->release();
		return nullptr;
	}
	return srv;
}

static void
update_service_nodes(IOService *root, const struct hakios_usb_live_state *st)
{
	if (!ensure_metaclasses_registered()) {
		return;
	}
	bool new_ioport = false;
	bool new_ioport_usb = false;
	bool new_acc_mgr = false;
	bool new_usb_mux = false;
	bool new_usb_if = false;

	if (g_srv_ioport == nullptr) {
		g_srv_ioport = instantiate_service("IOPort", root, "USB-C@0");
		new_ioport = (g_srv_ioport != nullptr);
	}
	IOService *port_parent = (g_srv_ioport != nullptr) ? g_srv_ioport : root;
	if (g_srv_ioport_usb == nullptr) {
		g_srv_ioport_usb = instantiate_service("IOPortTransportStateUSB", port_parent, "USB2");
		new_ioport_usb = (g_srv_ioport_usb != nullptr);
	}
	if (g_srv_acc_mgr == nullptr) {
		g_srv_acc_mgr = instantiate_service("IOAccessoryManager", root, "IOAccessoryManager");
		new_acc_mgr = (g_srv_acc_mgr != nullptr);
	}
	if (g_srv_usb_dev_mux == nullptr) {
		g_srv_usb_dev_mux = instantiate_service("AppleUSBDeviceMux", root, "AppleUSBDeviceMux");
		new_usb_mux = (g_srv_usb_dev_mux != nullptr);
	}
	if (g_srv_usb_dev_if == nullptr) {
		g_srv_usb_dev_if = instantiate_service("IOUSBDeviceInterface", root, "AppleUSBMux");
		new_usb_if = (g_srv_usb_dev_if != nullptr);
	}

	const bool bus_live = (st->active != 0u) && (st->usb_connected != 0u);
	const bool vbus_on = (st->vbus_present != 0u) || bus_live;
	const bool mux_live = bus_live && (st->configured != 0u);
	const uint32_t data_role = bus_live ? 1u : 0u; /* 1 = Device, 0 = None */
	const char *role_desc = bus_live ? "Device" : "None";
	const char *speed_desc = (st->high_speed != 0u) ? "HighSpeed" : "FullSpeed";

	if (g_srv_ioport != nullptr) {
		set_prop_u32(g_srv_ioport, "PortNumber", 1u);
		set_prop_u32(g_srv_ioport, "PortType", 2u); /* USB-C */
		set_prop_cstr(g_srv_ioport, "PortTypeDescription", "USB-C");
		set_prop_bool(g_srv_ioport, "ConnectionActive", vbus_on);
		set_prop_bool(g_srv_ioport, "DataRoleLockedDevice", st->usb_cons_locked != 0u);
		set_prop_u32(g_srv_ioport, "CurrentDataRole", data_role);
		set_prop_cstr(g_srv_ioport, "CurrentDataRoleDescription", role_desc);
	}

	if (g_srv_ioport_usb != nullptr) {
		set_prop_bool(g_srv_ioport_usb, "Active", bus_live);
		set_prop_u32(g_srv_ioport_usb, "TransportType", 2u);
		set_prop_cstr(g_srv_ioport_usb, "TransportDescription", "USB2");
		set_prop_u32(g_srv_ioport_usb, "DataRole", data_role);
		set_prop_cstr(g_srv_ioport_usb, "DataRoleDescription", role_desc);
		set_prop_cstr(g_srv_ioport_usb, "SpeedDescription", speed_desc);
		set_prop_bool(g_srv_ioport_usb, "Suspended", st->usb_suspended != 0u);
		set_prop_u32(g_srv_ioport_usb, "MaxPowermA", st->max_power_ma);
		set_prop_s32(g_srv_ioport_usb, "VBUSmV", st->vbus_mv);
	}

	if (g_srv_acc_mgr != nullptr) {
		set_prop_u32(g_srv_acc_mgr, "PrimaryPort", 1u);
		set_prop_bool(g_srv_acc_mgr, "AccessoryConnected", vbus_on);
		set_prop_bool(g_srv_acc_mgr, "USBConnectActive", bus_live);
		set_prop_bool(g_srv_acc_mgr, "USBBusConfigured", mux_live);
		set_prop_u32(g_srv_acc_mgr, "USBPowerCurrentLimit", st->max_power_ma);
		set_prop_s32(g_srv_acc_mgr, "USBVoltage", st->vbus_mv);
		set_prop_cstr(g_srv_acc_mgr, "USBMode", bus_live ? "Peripheral" : "Disconnected");
	}

	if (g_srv_usb_dev_mux != nullptr) {
		set_prop_bool(g_srv_usb_dev_mux, "IsActive", mux_live);
		set_prop_bool(g_srv_usb_dev_mux, "USBConnected", bus_live);
		set_prop_bool(g_srv_usb_dev_mux, "NCMBridgeUp", st->bsd_link_up != 0u);
		set_prop_cstr(g_srv_usb_dev_mux, "USBDeviceFunction", "AppleUSBMux");
		set_prop_cstr(g_srv_usb_dev_mux, "BSDInterface", "en0");
		set_prop_u32(g_srv_usb_dev_mux, "idVendor", (uint32_t)st->vid);
		set_prop_u32(g_srv_usb_dev_mux, "idProduct", (uint32_t)st->pid);
	}

	if (g_srv_usb_dev_if != nullptr) {
		set_prop_cstr(g_srv_usb_dev_if, "USBDeviceFunction", "AppleUSBMux");
		set_prop_cstr(g_srv_usb_dev_if, "IOClassNameOverride", "IOUSBDeviceInterface");
		set_prop_bool(g_srv_usb_dev_if, "Active", mux_live);
		set_prop_u32(g_srv_usb_dev_if, "idVendor", (uint32_t)st->vid);
		set_prop_u32(g_srv_usb_dev_if, "idProduct", (uint32_t)st->pid);
		set_prop_u32(g_srv_usb_dev_if, "bConfigurationValue", st->configured);
	}

	if (new_ioport) {
		g_srv_ioport->registerService();
	} else if (g_srv_ioport != nullptr) {
		g_srv_ioport->messageClients(kIOMessageServicePropertyChange);
	}
	if (new_ioport_usb) {
		g_srv_ioport_usb->registerService();
	} else if (g_srv_ioport_usb != nullptr) {
		g_srv_ioport_usb->messageClients(kIOMessageServicePropertyChange);
	}
	if (new_acc_mgr) {
		g_srv_acc_mgr->registerService();
	} else if (g_srv_acc_mgr != nullptr) {
		g_srv_acc_mgr->messageClients(kIOMessageServicePropertyChange);
	}
	if (new_usb_mux) {
		g_srv_usb_dev_mux->registerService();
	} else if (g_srv_usb_dev_mux != nullptr) {
		g_srv_usb_dev_mux->messageClients(kIOMessageServicePropertyChange);
	}
	if (new_usb_if) {
		g_srv_usb_dev_if->registerService();
	} else if (g_srv_usb_dev_if != nullptr) {
		g_srv_usb_dev_if->messageClients(kIOMessageServicePropertyChange);
	}
}

extern "C" int
hakios_usb_ioreg_publish(const struct hakios_usb_live_state *st)
{
	if (st == nullptr) {
		return -22;
	}
	IOService *root = IOService::getServiceRoot();
	if (root == nullptr) {
		return -11;
	}
	if (!ioreg_lock()) {
		return -16;
	}

	OSDictionary *dict = OSDictionary::withCapacity(28);
	if (dict == nullptr) {
		ioreg_unlock();
		return -12;
	}
	dict_set_u32(dict, "version", st->version);
	dict_set_bool(dict, "active", st->active != 0u);
	dict_set_bool(dict, "usb_connected", st->usb_connected != 0u);
	dict_set_bool(dict, "usb_suspended", st->usb_suspended != 0u);
	dict_set_bool(dict, "configured", st->configured != 0u);
	dict_set_bool(dict, "high_speed", st->high_speed != 0u);
	dict_set_bool(dict, "ncm_enabled", st->ncm_enabled != 0u);
	dict_set_u32(dict, "ncm_alt", (uint32_t)st->ncm_alt);
	dict_set_bool(dict, "bsd_link_up", st->bsd_link_up != 0u);
	dict_set_bool(dict, "dtr_active", st->dtr_active != 0u);
	dict_set_bool(dict, "vbus_present", st->vbus_present != 0u);
	dict_set_bool(dict, "usb_cons_locked", st->usb_cons_locked != 0u);
	dict_set_bool(dict, "cold_boot_self", st->cold_boot_self != 0u);
	dict_set_u32(dict, "vid", (uint32_t)st->vid);
	dict_set_u32(dict, "pid", (uint32_t)st->pid);
	dict_set_u32(dict, "max_power_ma", st->max_power_ma);
	dict_set_s32(dict, "vbus_mv", st->vbus_mv);
	dict_set_u32(dict, "bsd_unit", st->bsd_unit);
	dict_set_cstr(dict, "bsd_ifname", "en0");
	dict_set_cstr(dict, "data_role", (st->usb_connected != 0u) ? "Device" : "None");
	dict_set_u32(dict, "usb_resets", st->usb_resets);
	dict_set_u32(dict, "usb_disconnects", st->usb_disconnects);
	dict_set_u32(dict, "rep_reinit_count", st->rep_reinit_count);
	dict_set_u32(dict, "ncm_rx_frames", st->ncm_rx_frames);
	dict_set_u32(dict, "ncm_tx_frames", st->ncm_tx_frames);
	dict_set_u32(dict, "ncm_tx_ntbs", st->ncm_tx_ntbs);
	dict_set_u32(dict, "bsd_tx_frames", st->bsd_tx_frames);
	dict_set_u32(dict, "bsd_tx_drops", st->bsd_tx_drops);

	bool ok = root->setProperty("HakiosUSBState", dict);
	dict->release();

	update_service_nodes(root, st);
	ioreg_unlock();
	return ok ? 0 : -1;
}

extern "C" void
hakios_usb_ioreg_quiesce(void)
{
	struct hakios_usb_live_state off;
	uint8_t *p = reinterpret_cast<uint8_t *>(&off);
	for (size_t i = 0u; i < sizeof(off); i++) {
		p[i] = 0u;
	}
	off.version = HAKIOS_USB_LIVE_STATE_VERSION;
	(void)hakios_usb_ioreg_publish(&off);
}
