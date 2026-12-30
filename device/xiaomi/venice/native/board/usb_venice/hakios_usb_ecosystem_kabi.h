/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Shared kernel C ABI for HakiOS SM8950 USB iOS-Parity v6:
 *   - usb_venice.o <-> usb_venice_ioreg.o (live IOKit IOAccessoryManager,
 *     AppleUSBDeviceMux, IOPortTransportStateUSB, IOUSBDeviceInterface)
 *   - usb_venice.o <-> battery.o (live bidirectional VBUS & DWC3 bus fusion
 *     for instant IOPMPowerSource ExternalConnected / IsCharging / AdapterDetails)
 *
 * Pure fixed-width C types; zero floating-point, zero dynamic allocations,
 * zero startup constructors.
 */
#ifndef _HAKIOS_USB_ECOSYSTEM_KABI_H
#define _HAKIOS_USB_ECOSYSTEM_KABI_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_USB_LIVE_STATE_VERSION 1u

struct hakios_usb_live_state {
	uint32_t version;
	uint8_t  active;           /* 1 while DWC3 gadget is active (not quiesced) */
	uint8_t  usb_connected;    /* 1 while USB host bus is attached */
	uint8_t  usb_suspended;    /* 1 while USB bus link is in U3/Suspend */
	uint8_t  configured;       /* 1 while SET_CONFIGURATION(1) is active */
	uint8_t  high_speed;       /* 1 = USB 2.0 HS (480 Mbps), 0 = FS (12 Mbps) */
	uint8_t  ncm_enabled;      /* 1 = Composite CDC-ACM + CDC-NCM 1.0 */
	uint8_t  ncm_alt;          /* IF 3 alternate setting (0 or 1) */
	uint8_t  bsd_link_up;      /* 1 while BSD en<bsd_unit> link is up */
	uint8_t  dtr_active;       /* 1 while host CDC-ACM DTR is asserted */
	uint8_t  vbus_present;     /* 1 while physical VBUS is present (SC8585 or live bus) */
	uint8_t  usb_cons_locked;  /* 1 while usb_cons or usb_net locks Type-C in Device role */
	uint8_t  cold_boot_self;   /* 1 when kernel ran cold-boot RPMh/GCC/SMMU self-bringup */
	uint16_t vid;              /* 0x0525 */
	uint16_t pid;              /* 0xa4a8 (composite) or 0xa4a7 (CDC-only) */
	uint32_t max_power_ma;     /* Negotiated USB max current (500 mA cfg, 100 mA uncfg, 0 disc) */
	int32_t  vbus_mv;          /* Live VBUS in mV (SC8585 ADC or 5000 mV enumerated fallback) */
	uint32_t bsd_unit;         /* BSD interface unit (0 -> en0) */
	uint32_t usb_resets;       /* Cumulative USBRST events */
	uint32_t usb_disconnects;  /* Cumulative DISCONN / VBUS-drop events */
	uint32_t rep_reinit_count; /* Cumulative eUSB2 repeater late-plug / detach heals */
	uint32_t ncm_rx_frames;
	uint32_t ncm_tx_frames;
	uint32_t ncm_tx_ntbs;
	uint32_t bsd_tx_frames;
	uint32_t bsd_tx_drops;
};

/* Exported by usb_venice.o */
void hakios_usb_notify_vbus(bool vbus_present, int32_t vbus_mv);
void hakios_usb_get_live_state(struct hakios_usb_live_state *out);

/* Exported by battery.o (weak fallback in usb_venice.o) */
void hakios_battery_notify_usb_state(bool bus_active, bool configured, uint32_t max_power_ma);

/* Exported by usb_venice_ioreg.o (weak fallback in usb_venice.o) */
int  hakios_usb_ioreg_publish(const struct hakios_usb_live_state *st);
void hakios_usb_ioreg_quiesce(void);

#ifdef __cplusplus
}
#endif

#endif /* _HAKIOS_USB_ECOSYSTEM_KABI_H */
