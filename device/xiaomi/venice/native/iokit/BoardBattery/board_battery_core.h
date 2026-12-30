/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure-C helper core for platform/ios-24c69-boardbattery-v1 (BoardBattery.cpp, row 1106).
 * Preserves exact 68-byte ABI of struct hakios_battery_state.
 */
#ifndef HAKIOS_BOARD_BATTERY_CORE_H
#define HAKIOS_BOARD_BATTERY_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define HAKIOS_USB_TYPE_WIRELESS 100

static inline unsigned
hakios_bb_family_code(int usb_type, bool *is_wireless_out)
{
	if (is_wireless_out) {
		*is_wireless_out = (usb_type == HAKIOS_USB_TYPE_WIRELESS);
	}
	switch (usb_type) {
	case 1: return 0xe0004000u;                 /* SDP: kIOPSFamilyCodeUSBHost */
	case 2: return 0xe0004004u;                 /* DCP: kIOPSFamilyCodeUSBChargingPortDedicated */
	case 3: return 0xe0004005u;                 /* CDP: kIOPSFamilyCodeUSBChargingPortDownstream */
	case 5: return 0xe0004009u;                 /* USB-C: kIOPSFamilyCodeUSBCTypeC */
	case 6: case 7: case 8: return 0xe000400au; /* USB-PD: kIOPSFamilyCodeUSBCPD */
	case HAKIOS_USB_TYPE_WIRELESS:
	default: return 0xe0004007u;                /* kIOPSFamilyCodeUSBUnknown (paired with IsWireless=true for WPC) */
	}
}

static inline int
hakios_bb_clamp_percent(int percent_hundredths)
{
	int p = (percent_hundredths + 50) / 100;
	if (p < 0) {
		return 0;
	}
	if (p > 100) {
		return 100;
	}
	return p;
}

static inline bool
hakios_bb_temp_valid(int32_t temp_hundredths)
{
	return temp_hundredths > -27300 && temp_hundredths >= -4000 && temp_hundredths <= 10000;
}

static inline uint32_t
hakios_bb_max_capacity_pct(int32_t full_uah, int32_t design_uah)
{
	if (full_uah <= 0 || design_uah <= 0) {
		return 0u;
	}
	uint64_t pct = ((uint64_t)(uint32_t)full_uah * 100ull + (uint64_t)(uint32_t)design_uah / 2ull) /
	    (uint64_t)(uint32_t)design_uah;
	if (pct > 100ull) {
		pct = 100ull;
	}
	return pct == 0ull ? 1u : (uint32_t)pct;
}

#endif /* HAKIOS_BOARD_BATTERY_CORE_H */
