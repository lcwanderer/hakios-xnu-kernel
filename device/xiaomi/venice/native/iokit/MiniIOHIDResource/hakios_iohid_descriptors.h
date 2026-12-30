/* SPDX-License-Identifier: APSL-2.0 */
/*
 * hakios_iohid_descriptors.h: Valid Apple/USB HID Report Descriptors, packed
 * wire report layouts, IORegistry usage metadata, and pure-C descriptor/report
 * codec & validator for HakiOS native IOHIDDevice / IOHIDEventService stack.
 *
 * Shared cleanly between XNU kernel C++ (MiniIOHIDResource.cpp) and host tests
 * (tests/test_iohid_v2.c). Zero CoreFoundation or kernel header dependencies.
 *
 * Audited against 24C69 (D93AP) userland expectations:
 *   - platform/ios-24c69-xpc-full-v3/userland/src/inject.c
 *   - platform/ios-24c69-xpc-full-v3/userland/src/hid_orientation.h
 *   - platform/ios-24c69-xpc-full-v3/userland/src/hid_motion.h
 *   - platform/ios-24c69-xpc-full-v3/userland/src/hid_gyro.h
 *   - platform/ios-24c69-xpc-full-v3/userland/src/hid_parse.h
 *   - platform/ios-24c69-xpc-full-v3/userland/src/coremotion_fix.h
 *   - platform/venice-defaults-v2/imu_v3/REPORT.md
 */
#ifndef _HAKIOS_IOHID_DESCRIPTORS_H_
#define _HAKIOS_IOHID_DESCRIPTORS_H_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "hakios_iohid_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- HID Usage Pages & Usages (audited vs 24C69 userland) ---- */

#define HAKIOS_HID_PAGE_GENERIC_DESKTOP   0x0001u
#define HAKIOS_HID_PAGE_KEYBOARD          0x0007u
#define HAKIOS_HID_PAGE_CONSUMER          0x000cu
#define HAKIOS_HID_PAGE_DIGITIZER         0x000du
#define HAKIOS_HID_PAGE_SENSOR            0x0020u
#define HAKIOS_HID_PAGE_APPLE_VENDOR      0xff00u
#define HAKIOS_HID_PAGE_APPLE_SPU         0xff0cu
#define HAKIOS_HID_PAGE_SENSOR_TIME       0xff15u

#define HAKIOS_HID_USAGE_TOUCH_SCREEN     0x0004u /* 0x0d:0x04 */
#define HAKIOS_HID_USAGE_CONSUMER_CTRL    0x0001u /* 0x0c:0x01 */
#define HAKIOS_HID_USAGE_KEYBOARD         0x0006u /* 0x01:0x06 */
#define HAKIOS_HID_USAGE_POWER            0x0030u /* 0x0c:0x30 lock/side button */
#define HAKIOS_HID_USAGE_MENU             0x0040u /* 0x0c:0x40 home button */
#define HAKIOS_HID_USAGE_VOL_UP           0x00e9u /* 0x0c:0xe9 */
#define HAKIOS_HID_USAGE_VOL_DOWN         0x00eau /* 0x0c:0xea */
#define HAKIOS_HID_USAGE_ACCELEROMETER    0x0003u /* 0xff00:0x03 */
#define HAKIOS_HID_USAGE_ALS              0x0004u /* 0xff00:0x04 */
#define HAKIOS_HID_USAGE_PROXIMITY        0x0008u /* 0xff00:0x08 */
#define HAKIOS_HID_USAGE_GYROSCOPE        0x0009u /* 0xff00:0x09 */
#define HAKIOS_HID_USAGE_COMPASS          0x000au /* 0xff00:0x0a */
#define HAKIOS_HID_USAGE_BAROMETER        0x0031u /* 0x20:0x31 HID Atmospheric Pressure */
#define HAKIOS_HID_USAGE_ORIENTATION      0x008au /* 0x20:0x8a Device Orientation */
#define HAKIOS_HID_USAGE_ORIENT_BASE      0x0064u /* 0x64 + UIDeviceOrientation (1..6) */

#define HAKIOS_HID_MAX_FINGERS            10u
#define HAKIOS_HID_MAX_KEYS               6u
#define HAKIOS_HID_MAX_REPORT_BYTES       96u

/* Report IDs. */
#define HAKIOS_RPT_ID_TOUCH               1u
#define HAKIOS_RPT_ID_TOUCH_MAX           2u /* Feature report: Contact Count Maximum */
#define HAKIOS_RPT_ID_CONSUMER_BTNS       1u
#define HAKIOS_RPT_ID_KEYBOARD            2u
#define HAKIOS_RPT_ID_ACCEL               1u
#define HAKIOS_RPT_ID_GYRO                1u
#define HAKIOS_RPT_ID_ALS                 1u
#define HAKIOS_RPT_ID_MAG                 1u
#define HAKIOS_RPT_ID_BARO                1u
#define HAKIOS_RPT_ID_ORIENT              1u
#define HAKIOS_RPT_ID_PROX                1u

/*
 * Packed wire report structures (little-endian, matching ARM64 & HID spec).
 * Every byte matches the corresponding HID Report Descriptor below bit-for-bit.
 */
struct __attribute__((packed)) hakios_hid_finger_slot {
	uint8_t flags;      /* bit0: Tip Switch (0x42), bit1: In Range (0x32), bit2..7: const pad */
	uint8_t contact_id; /* 0..9 */
	uint16_t x;         /* 0..65535 */
	uint16_t y;         /* 0..65535 */
};

struct __attribute__((packed)) hakios_hid_touch_report {
	uint8_t report_id;  /* HAKIOS_RPT_ID_TOUCH = 1 */
	struct hakios_hid_finger_slot fingers[HAKIOS_HID_MAX_FINGERS];
	uint8_t contact_count; /* 0..10 */
};

struct __attribute__((packed)) hakios_hid_consumer_report {
	uint8_t report_id;  /* HAKIOS_RPT_ID_CONSUMER_BTNS = 1 */
	uint8_t buttons;    /* bit0: Power(0x30), bit1: Menu(0x40), bit2: VolUp(0xe9), bit3: VolDown(0xea) */
};

struct __attribute__((packed)) hakios_hid_keyboard_report {
	uint8_t report_id;  /* HAKIOS_RPT_ID_KEYBOARD = 2 */
	uint8_t keys[HAKIOS_HID_MAX_KEYS]; /* HID Keyboard/Keypad page 0x07 usages (0..0xe7) */
};

struct __attribute__((packed)) hakios_hid_accel_report {
	uint8_t report_id;  /* 1 */
	int32_t mg_x;       /* milli-g, Darwin +x right */
	int32_t mg_y;       /* milli-g, Darwin +y up */
	int32_t mg_z;       /* milli-g, Darwin +z out of screen (flat face-up ~= -1000) */
	uint32_t seq;
	uint64_t timestamp; /* mach_absolute_time */
};

struct __attribute__((packed)) hakios_hid_gyro_report {
	uint8_t report_id;  /* 1 */
	int32_t mrad_x;     /* milli-rad/s */
	int32_t mrad_y;
	int32_t mrad_z;
	uint32_t seq;
	uint64_t timestamp;
};

struct __attribute__((packed)) hakios_hid_als_report {
	uint8_t report_id;  /* 1 */
	uint32_t lux;       /* ambient illuminance in lux */
	uint32_t cct_kelvin;/* correlated color temp in K (0 if absent, 1500..15000 valid) */
	uint32_t seq;
	uint64_t timestamp;
};

struct __attribute__((packed)) hakios_hid_mag_report {
	uint8_t report_id;  /* 1 */
	int32_t nut_x;      /* nanoTesla (milli-microTesla) */
	int32_t nut_y;
	int32_t nut_z;
	int32_t accuracy;   /* calibration accuracy code */
	uint32_t seq;
	uint64_t timestamp;
};

struct __attribute__((packed)) hakios_hid_baro_report {
	uint8_t report_id;  /* 1 */
	int32_t mhpa;       /* milli-hPa (300000..1200000 valid) */
	int32_t temp_mc;    /* die temperature in milli-Celsius */
	uint32_t seq;
	uint64_t timestamp;
};

struct __attribute__((packed)) hakios_hid_orient_report {
	uint8_t report_id;  /* 1 */
	uint8_t orientation;/* UIDeviceOrientation 0..6 */
	uint8_t usage;      /* 0x64 + orientation (0x64..0x6a) */
	uint32_t seq;
	uint64_t timestamp;
};

struct __attribute__((packed)) hakios_hid_prox_report {
	uint8_t report_id;  /* 1 */
	uint8_t near;       /* 0 far, 1 near */
	int32_t dist_mm;    /* distance in mm (-1 when sensor emits binary near/far only) */
	uint32_t seq;
	uint64_t timestamp;
};

/* ---- Report Descriptors (strict USB HID 1.11 / HUT 1.5 binary encoding) ---- */

/*
 * 1. MultiTouch Digitizer (0x0d:0x04), 10 finger logical collections + Contact Count + Feature Max.
 *    Each finger slot = 6 bytes: flags(1B: Tip[b0], InRange[b1], pad[b2..7]), ContactID(1B), X(2B), Y(2B).
 *    Total input report (ID 1) = 1 + 10*6 + 1 = 62 bytes.
 */
#define HAKIOS_DESC_FINGER_COLLECTION \
	0x09, 0x22,                   /* Usage (Finger) */ \
	0xa1, 0x02,                   /* Collection (Logical) */ \
	0x09, 0x42,                   /*   Usage (Tip Switch) */ \
	0x09, 0x32,                   /*   Usage (In Range) */ \
	0x15, 0x00,                   /*   Logical Minimum (0) */ \
	0x25, 0x01,                   /*   Logical Maximum (1) */ \
	0x75, 0x01,                   /*   Report Size (1) */ \
	0x95, 0x02,                   /*   Report Count (2) */ \
	0x81, 0x02,                   /*   Input (Data, Var, Abs) */ \
	0x95, 0x06,                   /*   Report Count (6) */ \
	0x81, 0x03,                   /*   Input (Const, Var, Abs) - padding */ \
	0x75, 0x08,                   /*   Report Size (8) */ \
	0x95, 0x01,                   /*   Report Count (1) */ \
	0x25, 0x09,                   /*   Logical Maximum (9) */ \
	0x09, 0x51,                   /*   Usage (Contact Identifier) */ \
	0x81, 0x02,                   /*   Input (Data, Var, Abs) */ \
	0x05, 0x01,                   /*   Usage Page (Generic Desktop) */ \
	0x15, 0x00,                   /*   Logical Minimum (0) */ \
	0x27, 0xff, 0xff, 0x00, 0x00, /*   Logical Maximum (65535) */ \
	0x75, 0x10,                   /*   Report Size (16) */ \
	0x95, 0x02,                   /*   Report Count (2) */ \
	0x09, 0x30,                   /*   Usage (X) */ \
	0x09, 0x31,                   /*   Usage (Y) */ \
	0x81, 0x02,                   /*   Input (Data, Var, Abs) */ \
	0x05, 0x0d,                   /*   Usage Page (Digitizers) */ \
	0xc0                          /* End Collection */

static const uint8_t hakios_desc_multitouch[] = {
	0x05, 0x0d,                   /* Usage Page (Digitizers) */
	0x09, 0x04,                   /* Usage (Touch Screen) */
	0xa1, 0x01,                   /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_TOUCH,    /*   Report ID (1) */
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	HAKIOS_DESC_FINGER_COLLECTION,
	0x15, 0x00,                   /*   Logical Minimum (0) */
	0x25, 0x0a,                   /*   Logical Maximum (10) */
	0x75, 0x08,                   /*   Report Size (8) */
	0x95, 0x01,                   /*   Report Count (1) */
	0x09, 0x54,                   /*   Usage (Contact Count) */
	0x81, 0x02,                   /*   Input (Data, Var, Abs) */
	0x85, HAKIOS_RPT_ID_TOUCH_MAX,/*   Report ID (2) */
	0x09, 0x55,                   /*   Usage (Contact Count Maximum) */
	0xb1, 0x02,                   /*   Feature (Data, Var, Abs) */
	0xc0                          /* End Collection */
};

/*
 * 2. Buttons: Consumer Control (0x0c:0x01, ID 1) + Keyboard 6KRO (0x01:0x06 / page 0x07, ID 2).
 */
static const uint8_t hakios_desc_buttons[] = {
	/* Collection 1: Consumer Control (Power, Menu/Home, Volume+, Volume-) */
	0x05, 0x0c,                      /* Usage Page (Consumer) */
	0x09, 0x01,                      /* Usage (Consumer Control) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_CONSUMER_BTNS,/*  Report ID (1) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x25, 0x01,                      /*   Logical Maximum (1) */
	0x75, 0x01,                      /*   Report Size (1) */
	0x95, 0x04,                      /*   Report Count (4) */
	0x09, 0x30,                      /*   Usage (Power) */
	0x09, 0x40,                      /*   Usage (Menu) */
	0x09, 0xe9,                      /*   Usage (Volume Increment) */
	0x09, 0xea,                      /*   Usage (Volume Decrement) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x95, 0x04,                      /*   Report Count (4) */
	0x81, 0x03,                      /*   Input (Const, Var, Abs) - padding */
	0xc0,                            /* End Collection */
	/* Collection 2: Keyboard (6-key rollover array, page 0x07) */
	0x05, 0x01,                      /* Usage Page (Generic Desktop) */
	0x09, 0x06,                      /* Usage (Keyboard) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_KEYBOARD,    /*   Report ID (2) */
	0x05, 0x07,                      /*   Usage Page (Keyboard/Keypad) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x26, 0xe7, 0x00,                /*   Logical Maximum (231) */
	0x19, 0x00,                      /*   Usage Minimum (0) */
	0x29, 0xe7,                      /*   Usage Maximum (231) */
	0x75, 0x08,                      /*   Report Size (8) */
	0x95, HAKIOS_HID_MAX_KEYS,       /*   Report Count (6) */
	0x81, 0x00,                      /*   Input (Data, Array, Abs) */
	0xc0                             /* End Collection */
};

/*
 * 3. Accelerometer (Apple Vendor 0xff00:0x03).
 *    Report ID 1: mg_x/y/z (3 x s32), seq (u32), timestamp (2 x u32 LE = u64). Total = 25 bytes.
 */
static const uint8_t hakios_desc_accel[] = {
	0x06, 0x00, 0xff,                /* Usage Page (Apple Vendor 0xff00) */
	0x09, 0x03,                      /* Usage (0x03: Accelerometer) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_ACCEL,       /*   Report ID (1) */
	0x17, 0x00, 0x00, 0x00, 0x80,    /*   Logical Minimum (-2147483648) */
	0x27, 0xff, 0xff, 0xff, 0x7f,    /*   Logical Maximum (2147483647) */
	0x75, 0x20,                      /*   Report Size (32) */
	0x95, 0x03,                      /*   Report Count (3) */
	0x09, 0x30,                      /*   Usage (0x30: X milli-g) */
	0x09, 0x31,                      /*   Usage (0x31: Y milli-g) */
	0x09, 0x32,                      /*   Usage (0x32: Z milli-g) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x27, 0xff, 0xff, 0xff, 0xff,    /*   Logical Maximum (0xffffffff) */
	0x95, 0x03,                      /*   Report Count (3) */
	0x09, 0x50,                      /*   Usage (0x50: sequence) */
	0x09, 0x51,                      /*   Usage (0x51: timestamp lo) */
	0x09, 0x52,                      /*   Usage (0x52: timestamp hi) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0xc0                             /* End Collection */
};

/*
 * 4. Gyroscope (Apple Vendor 0xff00:0x09).
 *    Report ID 1: mrad_x/y/z (3 x s32), seq (u32), timestamp (u64). Total = 25 bytes.
 */
static const uint8_t hakios_desc_gyro[] = {
	0x06, 0x00, 0xff,                /* Usage Page (Apple Vendor 0xff00) */
	0x09, 0x09,                      /* Usage (0x09: Gyroscope) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_GYRO,        /*   Report ID (1) */
	0x17, 0x00, 0x00, 0x00, 0x80,    /*   Logical Minimum (-2147483648) */
	0x27, 0xff, 0xff, 0xff, 0x7f,    /*   Logical Maximum (2147483647) */
	0x75, 0x20,                      /*   Report Size (32) */
	0x95, 0x03,                      /*   Report Count (3) */
	0x09, 0x30,                      /*   Usage (0x30: X milli-rad/s) */
	0x09, 0x31,                      /*   Usage (0x31: Y milli-rad/s) */
	0x09, 0x32,                      /*   Usage (0x32: Z milli-rad/s) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x27, 0xff, 0xff, 0xff, 0xff,    /*   Logical Maximum (0xffffffff) */
	0x95, 0x03,                      /*   Report Count (3) */
	0x09, 0x50,                      /*   Usage (0x50: sequence) */
	0x09, 0x51,                      /*   Usage (0x51: timestamp lo) */
	0x09, 0x52,                      /*   Usage (0x52: timestamp hi) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0xc0                             /* End Collection */
};

/*
 * 5. Ambient Light Sensor (Apple Vendor 0xff00:0x04).
 *    Report ID 1: lux (u32), cct_kelvin (u32), seq (u32), timestamp (u64). Total = 21 bytes.
 */
static const uint8_t hakios_desc_als[] = {
	0x06, 0x00, 0xff,                /* Usage Page (Apple Vendor 0xff00) */
	0x09, 0x04,                      /* Usage (0x04: Ambient Light Sensor) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_ALS,         /*   Report ID (1) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x27, 0xff, 0xff, 0xff, 0xff,    /*   Logical Maximum (0xffffffff) */
	0x75, 0x20,                      /*   Report Size (32) */
	0x95, 0x05,                      /*   Report Count (5) */
	0x09, 0x30,                      /*   Usage (0x30: illuminance lux) */
	0x09, 0x31,                      /*   Usage (0x31: CCT Kelvin) */
	0x09, 0x50,                      /*   Usage (0x50: sequence) */
	0x09, 0x51,                      /*   Usage (0x51: timestamp lo) */
	0x09, 0x52,                      /*   Usage (0x52: timestamp hi) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0xc0                             /* End Collection */
};

/*
 * 6. Magnetometer / Compass (Apple Vendor 0xff00:0x0a).
 *    Report ID 1: nut_x/y/z (3 x s32), accuracy (s32), seq (u32), timestamp (u64). Total = 29 bytes.
 */
static const uint8_t hakios_desc_mag[] = {
	0x06, 0x00, 0xff,                /* Usage Page (Apple Vendor 0xff00) */
	0x09, 0x0a,                      /* Usage (0x0a: Compass / Magnetometer) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_MAG,         /*   Report ID (1) */
	0x17, 0x00, 0x00, 0x00, 0x80,    /*   Logical Minimum (-2147483648) */
	0x27, 0xff, 0xff, 0xff, 0x7f,    /*   Logical Maximum (2147483647) */
	0x75, 0x20,                      /*   Report Size (32) */
	0x95, 0x04,                      /*   Report Count (4) */
	0x09, 0x30,                      /*   Usage (0x30: X nT) */
	0x09, 0x31,                      /*   Usage (0x31: Y nT) */
	0x09, 0x32,                      /*   Usage (0x32: Z nT) */
	0x09, 0x33,                      /*   Usage (0x33: accuracy) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x27, 0xff, 0xff, 0xff, 0xff,    /*   Logical Maximum (0xffffffff) */
	0x95, 0x03,                      /*   Report Count (3) */
	0x09, 0x50,                      /*   Usage (0x50: sequence) */
	0x09, 0x51,                      /*   Usage (0x51: timestamp lo) */
	0x09, 0x52,                      /*   Usage (0x52: timestamp hi) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0xc0                             /* End Collection */
};

/*
 * 7. Barometer / Atmospheric Pressure (USB HID Sensors 0x20:0x31).
 *    Report ID 1: mhpa (s32), temp_mc (s32), seq (u32), timestamp (u64). Total = 21 bytes.
 */
static const uint8_t hakios_desc_baro[] = {
	0x05, 0x20,                      /* Usage Page (Sensor 0x20) */
	0x09, 0x31,                      /* Usage (0x31: Environmental Atmospheric Pressure) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_BARO,        /*   Report ID (1) */
	0x17, 0x00, 0x00, 0x00, 0x80,    /*   Logical Minimum (-2147483648) */
	0x27, 0xff, 0xff, 0xff, 0x7f,    /*   Logical Maximum (2147483647) */
	0x75, 0x20,                      /*   Report Size (32) */
	0x95, 0x02,                      /*   Report Count (2) */
	0x0a, 0x30, 0x04,                /*   Usage (0x0430: Data Field Atmospheric Pressure) */
	0x0a, 0x34, 0x04,                /*   Usage (0x0434: Data Field Temperature) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x27, 0xff, 0xff, 0xff, 0xff,    /*   Logical Maximum (0xffffffff) */
	0x95, 0x03,                      /*   Report Count (3) */
	0x0a, 0x29, 0x05,                /*   Usage (0x0529: Timestamp sequence) */
	0x0a, 0x28, 0x05,                /*   Usage (0x0528: Timestamp lo) */
	0x0a, 0x2a, 0x05,                /*   Usage (0x052a: Timestamp hi) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0xc0                             /* End Collection */
};

/*
 * 8. Device Orientation (USB HID Sensors 0x20:0x8a).
 *    Report ID 1: orientation (u8, 0..6), usage (u8, 0x64..0x6a), seq (u32), timestamp (u64). Total = 15 bytes.
 */
static const uint8_t hakios_desc_orient[] = {
	0x05, 0x20,                      /* Usage Page (Sensor 0x20) */
	0x09, 0x8a,                      /* Usage (0x8a: Orientation Device Orientation) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_ORIENT,      /*   Report ID (1) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x25, 0x06,                      /*   Logical Maximum (6) */
	0x75, 0x08,                      /*   Report Size (8) */
	0x95, 0x01,                      /*   Report Count (1) */
	0x0a, 0x8b, 0x04,                /*   Usage (0x048b: Orientation raw enum) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x15, 0x64,                      /*   Logical Minimum (0x64) */
	0x25, 0x6a,                      /*   Logical Maximum (0x6a) */
	0x0a, 0x8c, 0x04,                /*   Usage (0x048c: Orientation HID usage 0x64..0x6a) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x27, 0xff, 0xff, 0xff, 0xff,    /*   Logical Maximum (0xffffffff) */
	0x75, 0x20,                      /*   Report Size (32) */
	0x95, 0x03,                      /*   Report Count (3) */
	0x06, 0x15, 0xff,                /*   Usage Page (0xff15: sensor time child page) */
	0x09, 0x01,                      /*   Usage (0x01: sequence) */
	0x09, 0x02,                      /*   Usage (0x02: timestamp lo) */
	0x09, 0x03,                      /*   Usage (0x03: timestamp hi) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0xc0                             /* End Collection */
};

/*
 * 9. Proximity Sensor (Apple Vendor 0xff00:0x08).
 *    Report ID 1: near (u8, 0..1), dist_mm (s32, -1 if unavailable), seq (u32), timestamp (u64). Total = 18 bytes.
 */
static const uint8_t hakios_desc_proximity[] = {
	0x06, 0x00, 0xff,                /* Usage Page (Apple Vendor 0xff00) */
	0x09, 0x08,                      /* Usage (0x08: Proximity) */
	0xa1, 0x01,                      /* Collection (Application) */
	0x85, HAKIOS_RPT_ID_PROX,        /*   Report ID (1) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x25, 0x01,                      /*   Logical Maximum (1) */
	0x75, 0x08,                      /*   Report Size (8) */
	0x95, 0x01,                      /*   Report Count (1) */
	0x09, 0x30,                      /*   Usage (0x30: proximity near flag) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x17, 0x00, 0x00, 0x00, 0x80,    /*   Logical Minimum (-2147483648) */
	0x27, 0xff, 0xff, 0xff, 0x7f,    /*   Logical Maximum (2147483647) */
	0x75, 0x20,                      /*   Report Size (32) */
	0x95, 0x01,                      /*   Report Count (1) */
	0x09, 0x31,                      /*   Usage (0x31: distance mm, -1 if binary-only) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0x15, 0x00,                      /*   Logical Minimum (0) */
	0x27, 0xff, 0xff, 0xff, 0xff,    /*   Logical Maximum (0xffffffff) */
	0x95, 0x03,                      /*   Report Count (3) */
	0x09, 0x50,                      /*   Usage (0x50: sequence) */
	0x09, 0x51,                      /*   Usage (0x51: timestamp lo) */
	0x09, 0x52,                      /*   Usage (0x52: timestamp hi) */
	0x81, 0x02,                      /*   Input (Data, Var, Abs) */
	0xc0                             /* End Collection */
};

/* ---- Device Metadata Table (for IORegistry publishing & tests) ---- */

struct hakios_iohid_dev_spec {
	uint32_t kind;
	const char *class_name;
	const char *product;
	const char *transport;
	uint32_t primary_page;
	uint32_t primary_usage;
	uint32_t alt_page;       /* 0 if single usage pair */
	uint32_t alt_usage;
	uint32_t location_id;
	uint32_t max_input_bytes;
	uint32_t max_feature_bytes;
	bool display_integrated;
	int32_t als_sensor_type; /* -1 if not ALS */
	const uint8_t *desc;
	uint32_t desc_len;
};

static const struct hakios_iohid_dev_spec hakios_iohid_specs[HAKIOS_IOHID_KIND_COUNT] = {
	{
		HAKIOS_IOHID_MULTITOUCH, "HakiOSMultiTouchDevice", "HakiOS touch screen", "SPI",
		HAKIOS_HID_PAGE_DIGITIZER, HAKIOS_HID_USAGE_TOUCH_SCREEN, 0, 0,
		0x48494401u, (uint32_t)sizeof(struct hakios_hid_touch_report), 2u,
		true, -1, hakios_desc_multitouch, (uint32_t)sizeof(hakios_desc_multitouch)
	},
	{
		HAKIOS_IOHID_BUTTONS, "HakiOSButtonsDevice", "HakiOS buttons", "SPI",
		HAKIOS_HID_PAGE_CONSUMER, HAKIOS_HID_USAGE_CONSUMER_CTRL,
		HAKIOS_HID_PAGE_KEYBOARD, 0u,
		0x48494402u, (uint32_t)sizeof(struct hakios_hid_keyboard_report), 0u,
		false, -1, hakios_desc_buttons, (uint32_t)sizeof(hakios_desc_buttons)
	},
	{
		HAKIOS_IOHID_ACCELEROMETER, "HakiOSAccelerometerDevice", "HakiOS accelerometer", "SPI",
		HAKIOS_HID_PAGE_APPLE_VENDOR, HAKIOS_HID_USAGE_ACCELEROMETER, 0, 0,
		0x48494403u, (uint32_t)sizeof(struct hakios_hid_accel_report), 0u,
		false, -1, hakios_desc_accel, (uint32_t)sizeof(hakios_desc_accel)
	},
	{
		HAKIOS_IOHID_GYROSCOPE, "HakiOSGyroscopeDevice", "HakiOS gyroscope", "SPI",
		HAKIOS_HID_PAGE_APPLE_VENDOR, HAKIOS_HID_USAGE_GYROSCOPE, 0, 0,
		0x48494404u, (uint32_t)sizeof(struct hakios_hid_gyro_report), 0u,
		false, -1, hakios_desc_gyro, (uint32_t)sizeof(hakios_desc_gyro)
	},
	{
		HAKIOS_IOHID_ALS, "HakiOSALSDevice", "HakiOS ambient light sensor", "SPI",
		HAKIOS_HID_PAGE_APPLE_VENDOR, HAKIOS_HID_USAGE_ALS, 0, 0,
		0x48494405u, (uint32_t)sizeof(struct hakios_hid_als_report), 0u,
		false, 0, hakios_desc_als, (uint32_t)sizeof(hakios_desc_als)
	},
	{
		HAKIOS_IOHID_MAGNETOMETER, "HakiOSMagnetometerDevice", "HakiOS compass", "SPI",
		HAKIOS_HID_PAGE_APPLE_VENDOR, HAKIOS_HID_USAGE_COMPASS, 0, 0,
		0x48494406u, (uint32_t)sizeof(struct hakios_hid_mag_report), 0u,
		false, -1, hakios_desc_mag, (uint32_t)sizeof(hakios_desc_mag)
	},
	{
		HAKIOS_IOHID_BAROMETER, "HakiOSBarometerDevice", "HakiOS barometer", "SPI",
		HAKIOS_HID_PAGE_SENSOR, HAKIOS_HID_USAGE_BAROMETER, 0, 0,
		0x48494407u, (uint32_t)sizeof(struct hakios_hid_baro_report), 0u,
		false, -1, hakios_desc_baro, (uint32_t)sizeof(hakios_desc_baro)
	},
	{
		HAKIOS_IOHID_ORIENTATION, "HakiOSOrientationDevice", "HakiOS device orientation", "SPI",
		HAKIOS_HID_PAGE_SENSOR, HAKIOS_HID_USAGE_ORIENTATION, 0, 0,
		0x48494408u, (uint32_t)sizeof(struct hakios_hid_orient_report), 0u,
		false, -1, hakios_desc_orient, (uint32_t)sizeof(hakios_desc_orient)
	},
	{
		HAKIOS_IOHID_PROXIMITY, "HakiOSProximityDevice", "HakiOS proximity sensor", "SPI",
		HAKIOS_HID_PAGE_APPLE_VENDOR, HAKIOS_HID_USAGE_PROXIMITY, 0, 0,
		0x48494409u, (uint32_t)sizeof(struct hakios_hid_prox_report), 0u,
		false, -1, hakios_desc_proximity, (uint32_t)sizeof(hakios_desc_proximity)
	},
};

/* ---- Pure-C Helpers: Report Encoders ---- */

static inline uint32_t
hakios_iohid_button_bit(uint32_t button_id)
{
	switch (button_id) {
	case HAKIOS_IOHID_BTN_LOCK:        return 1u << 0;
	case HAKIOS_IOHID_BTN_HOME:        return 1u << 1;
	case HAKIOS_IOHID_BTN_VOLUME_UP:   return 1u << 2;
	case HAKIOS_IOHID_BTN_VOLUME_DOWN: return 1u << 3;
	default:                           return 0u;
	}
}

static inline uint32_t
hakios_iohid_button_usage(uint32_t button_id)
{
	switch (button_id) {
	case HAKIOS_IOHID_BTN_LOCK:        return HAKIOS_HID_USAGE_POWER;
	case HAKIOS_IOHID_BTN_HOME:        return HAKIOS_HID_USAGE_MENU;
	case HAKIOS_IOHID_BTN_VOLUME_UP:   return HAKIOS_HID_USAGE_VOL_UP;
	case HAKIOS_IOHID_BTN_VOLUME_DOWN: return HAKIOS_HID_USAGE_VOL_DOWN;
	default:                           return 0u;
	}
}

static inline void
hakios_iohid_encode_accel(struct hakios_hid_accel_report *r, int32_t x, int32_t y, int32_t z, uint32_t seq, uint64_t ts)
{
	memset(r, 0, sizeof(*r));
	r->report_id = HAKIOS_RPT_ID_ACCEL;
	r->mg_x = x;
	r->mg_y = y;
	r->mg_z = z;
	r->seq = seq;
	r->timestamp = ts;
}

static inline void
hakios_iohid_encode_gyro(struct hakios_hid_gyro_report *r, int32_t x, int32_t y, int32_t z, uint32_t seq, uint64_t ts)
{
	memset(r, 0, sizeof(*r));
	r->report_id = HAKIOS_RPT_ID_GYRO;
	r->mrad_x = x;
	r->mrad_y = y;
	r->mrad_z = z;
	r->seq = seq;
	r->timestamp = ts;
}

static inline void
hakios_iohid_encode_als(struct hakios_hid_als_report *r, uint32_t lux, uint32_t cct_kelvin, uint32_t seq, uint64_t ts)
{
	memset(r, 0, sizeof(*r));
	r->report_id = HAKIOS_RPT_ID_ALS;
	r->lux = lux;
	/* Match imu_v3: only plausible Kelvin band 1500..15000 is valid CCT */
	r->cct_kelvin = (cct_kelvin >= 1500u && cct_kelvin <= 15000u) ? cct_kelvin : 0u;
	r->seq = seq;
	r->timestamp = ts;
}

static inline void
hakios_iohid_encode_mag(struct hakios_hid_mag_report *r, int32_t x, int32_t y, int32_t z, int32_t accuracy,
    uint32_t seq, uint64_t ts)
{
	memset(r, 0, sizeof(*r));
	r->report_id = HAKIOS_RPT_ID_MAG;
	r->nut_x = x;
	r->nut_y = y;
	r->nut_z = z;
	r->accuracy = accuracy;
	r->seq = seq;
	r->timestamp = ts;
}

static inline bool
hakios_iohid_encode_baro(struct hakios_hid_baro_report *r, int32_t mhpa, int32_t temp_mc, uint32_t seq, uint64_t ts)
{
	/* Match imu_v3 range check: 300..1200 hPa = 300000..1200000 milli-hPa */
	if (mhpa < 300000 || mhpa > 1200000) {
		return false;
	}
	memset(r, 0, sizeof(*r));
	r->report_id = HAKIOS_RPT_ID_BARO;
	r->mhpa = mhpa;
	r->temp_mc = temp_mc;
	r->seq = seq;
	r->timestamp = ts;
	return true;
}

static inline bool
hakios_iohid_encode_orient(struct hakios_hid_orient_report *r, uint32_t orientation, uint32_t seq, uint64_t ts)
{
	if (orientation > 6u) {
		return false;
	}
	memset(r, 0, sizeof(*r));
	r->report_id = HAKIOS_RPT_ID_ORIENT;
	r->orientation = (uint8_t)orientation;
	r->usage = (uint8_t)(HAKIOS_HID_USAGE_ORIENT_BASE + orientation);
	r->seq = seq;
	r->timestamp = ts;
	return true;
}

static inline void
hakios_iohid_encode_prox(struct hakios_hid_prox_report *r, uint32_t near, int32_t dist_mm, uint32_t seq, uint64_t ts)
{
	memset(r, 0, sizeof(*r));
	r->report_id = HAKIOS_RPT_ID_PROX;
	r->near = (near != 0u) ? 1u : 0u;
	r->dist_mm = dist_mm;
	r->seq = seq;
	r->timestamp = ts;
}

/*
 * Shared IODataQueue ring buffer codec (header: [queueSize][head][tail], entries:
 * [uint32_t payload][uint64_t timestamp][report bytes] padded to 4 bytes).
 *
 * Root-cause fix for r1068 iohid_err=9572 (and r1067 iohid_err=44622):
 * When no userland client has mapped the queue (allow_overwrite == true), evict
 * oldest complete entries to keep the newest history without returning FULL.
 * When a userland consumer IS mapped (allow_overwrite == false), preserve head
 * and return false (drop-new) so we never race a concurrent reader.
 */
static inline void
hakios_iohid_ring_read_bytes(const uint8_t *ring, uint32_t qsize, uint32_t off, void *dst, uint32_t len)
{
	uint32_t first = qsize - off;
	if (len <= first) {
		memcpy(dst, ring + off, len);
	} else {
		memcpy(dst, ring + off, first);
		memcpy((uint8_t *)dst + first, ring, len - first);
	}
}

static inline void
hakios_iohid_ring_write_bytes(uint8_t *ring, uint32_t qsize, uint32_t off, const void *src, uint32_t len)
{
	uint32_t first = qsize - off;
	if (len <= first) {
		memcpy(ring + off, src, len);
	} else {
		memcpy(ring + off, src, first);
		memcpy(ring, (const uint8_t *)src + first, len - first);
	}
}

static inline bool
hakios_iohid_ring_enqueue(uint8_t *base, uint32_t header_bytes, const void *data, uint32_t length,
    uint64_t timestamp, bool allow_overwrite, uint32_t *overwritten_out)
{
	if (overwritten_out != NULL) {
		*overwritten_out = 0u;
	}
	if (base == NULL || data == NULL || length == 0u || length > HAKIOS_HID_MAX_REPORT_BYTES) {
		return false;
	}
	uint32_t queueSize = 0u, head = 0u, tail = 0u;
	memcpy(&queueSize, base, 4u);
	memcpy(&head, base + 4u, 4u);
	memcpy(&tail, base + 8u, 4u);

	uint32_t payload = (uint32_t)sizeof(uint64_t) + length;
	uint32_t entryBytes = (uint32_t)(((uint32_t)sizeof(uint32_t) + payload + 3u) & ~3u);
	uint8_t *ring = base + header_bytes;

	if (head >= queueSize || tail >= queueSize || entryBytes >= queueSize || entryBytes > 128u) {
		return false;
	}
	uint32_t freeSpace = (head > tail) ? (head - tail - 1u) : (queueSize - tail + head - 1u);
	if (entryBytes > freeSpace) {
		if (!allow_overwrite) {
			return false;
		}
		uint32_t evicted = 0u;
		while (entryBytes > freeSpace && head != tail) {
			uint32_t oldPayload = 0u;
			hakios_iohid_ring_read_bytes(ring, queueSize, head, &oldPayload, 4u);
			uint32_t oldEntry = (uint32_t)(((uint32_t)sizeof(uint32_t) + oldPayload + 3u) & ~3u);
			if (oldPayload < (uint32_t)sizeof(uint64_t) || oldEntry == 0u || oldEntry >= queueSize) {
				/* Defensive reset on corrupt header while no consumer is mapped. */
				head = 0u;
				tail = 0u;
				freeSpace = queueSize - 1u;
				evicted++;
				break;
			}
			uint32_t used = (tail >= head) ? (tail - head) : (queueSize - head + tail);
			if (oldEntry > used) {
				head = 0u;
				tail = 0u;
				freeSpace = queueSize - 1u;
				evicted++;
				break;
			}
			head += oldEntry;
			if (head >= queueSize) {
				head -= queueSize;
			}
			evicted++;
			freeSpace = (head > tail) ? (head - tail - 1u) : (queueSize - tail + head - 1u);
		}
		if (entryBytes > freeSpace) {
			return false;
		}
		memcpy(base + 4u, &head, 4u);
		if (overwritten_out != NULL) {
			*overwritten_out = evicted;
		}
	}

	uint8_t tmp[128];
	memset(tmp, 0, entryBytes);
	memcpy(tmp, &payload, 4u);
	memcpy(tmp + 4u, &timestamp, 8u);
	memcpy(tmp + 12u, data, length);
	hakios_iohid_ring_write_bytes(ring, queueSize, tail, tmp, entryBytes);
	tail += entryBytes;
	if (tail >= queueSize) {
		tail -= queueSize;
	}
	__atomic_thread_fence(__ATOMIC_RELEASE);
	memcpy(base + 8u, &tail, 4u);
	return true;
}

static inline bool
hakios_iohid_ring_dequeue(uint8_t *base, uint32_t header_bytes, void *out_buf, uint32_t out_cap,
    uint32_t *out_len, uint64_t *ts_out)
{
	if (base == NULL || out_buf == NULL || out_len == NULL) {
		return false;
	}
	uint32_t queueSize = 0u, head = 0u, tail = 0u;
	memcpy(&queueSize, base, 4u);
	memcpy(&head, base + 4u, 4u);
	memcpy(&tail, base + 8u, 4u);
	if (head == tail || head >= queueSize || tail >= queueSize) {
		return false;
	}
	uint8_t *ring = base + header_bytes;
	uint32_t payload = 0u;
	hakios_iohid_ring_read_bytes(ring, queueSize, head, &payload, 4u);
	if (payload < 8u || payload - 8u > HAKIOS_HID_MAX_REPORT_BYTES) {
		return false;
	}
	uint32_t rlen = payload - 8u;
	uint32_t entryBytes = (uint32_t)(((uint32_t)sizeof(uint32_t) + payload + 3u) & ~3u);
	if (rlen > out_cap) {
		return false;
	}
	uint8_t tmp[128];
	hakios_iohid_ring_read_bytes(ring, queueSize, head, tmp, entryBytes);
	if (ts_out != NULL) {
		memcpy(ts_out, tmp + 4u, 8u);
	}
	memcpy(out_buf, tmp + 12u, rlen);
	*out_len = rlen;
	head += entryBytes;
	if (head >= queueSize) {
		head -= queueSize;
	}
	__atomic_thread_fence(__ATOMIC_RELEASE);
	memcpy(base + 4u, &head, 4u);
	return true;
}

/* ---- Strict USB HID Report Descriptor Validator ---- */

struct hakios_hid_desc_summary {
	bool valid;
	unsigned collection_depth_final;
	unsigned push_pop_depth_final;
	unsigned app_collections;
	unsigned input_items;
	unsigned feature_items;
	unsigned output_items;
	unsigned has_report_ids;
	unsigned input_bits[256];
	unsigned feature_bits[256];
	uint16_t first_app_page;
	uint16_t first_app_usage;
};

static inline bool
hakios_hid_validate_descriptor(const uint8_t *d, uint32_t length, struct hakios_hid_desc_summary *out)
{
	struct {
		uint32_t size;
		uint32_t count;
		uint8_t report_id;
		uint16_t page;
	} g = { 0, 0, 0, 0 }, stack[8];
	unsigned sp = 0, depth = 0;
	uint32_t first_usage = 0;
	bool have_usage = false;

	if (d == NULL || length == 0 || out == NULL) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	for (uint32_t at = 0; at < length;) {
		uint8_t prefix = d[at];
		unsigned bsize = (prefix & 3u) == 3u ? 4u : (prefix & 3u);
		unsigned type = (prefix >> 2) & 3u;
		unsigned tag = prefix & 0xfcu;
		uint32_t val = 0;

		if (prefix == 0xfeu) {
			if (at + 2u >= length) {
				return false;
			}
			at += 3u + d[at + 1u];
			continue;
		}
		if (type == 3u || at + 1u + bsize > length) {
			return false; /* reserved item type or truncated item */
		}
		for (unsigned i = 0; i < bsize; i++) {
			val |= (uint32_t)d[at + 1u + i] << (8u * i);
		}
		at += 1u + bsize;

		switch (tag) {
		case 0x04u: /* Usage Page */
			g.page = (uint16_t)val;
			break;
		case 0x74u: /* Report Size */
			g.size = val;
			break;
		case 0x84u: /* Report ID */
			if (val == 0 || val > 255u) {
				return false;
			}
			g.report_id = (uint8_t)val;
			out->has_report_ids = 1u;
			break;
		case 0x94u: /* Report Count */
			g.count = val;
			break;
		case 0xa4u: /* Push */
			if (sp >= 8u) {
				return false;
			}
			stack[sp++] = g;
			break;
		case 0xb4u: /* Pop */
			if (sp == 0) {
				return false;
			}
			g = stack[--sp];
			break;
		case 0x08u: /* Usage */
		case 0x18u: /* Usage Minimum */
			if (!have_usage) {
				first_usage = val;
				have_usage = true;
			}
			break;
		case 0xa0u: /* Collection */
			if (depth == 0 && val == 1u) {
				if (out->app_collections == 0) {
					out->first_app_page = g.page;
					out->first_app_usage = (uint16_t)first_usage;
				}
				out->app_collections++;
			}
			depth++;
			have_usage = false;
			first_usage = 0;
			break;
		case 0xc0u: /* End Collection */
			if (depth == 0) {
				return false;
			}
			depth--;
			have_usage = false;
			first_usage = 0;
			break;
		case 0x80u: /* Input */
			if (g.size == 0 || g.count == 0) {
				return false;
			}
			out->input_items++;
			out->input_bits[g.report_id] += g.size * g.count;
			have_usage = false;
			first_usage = 0;
			break;
		case 0x90u: /* Output */
			if (g.size == 0 || g.count == 0) {
				return false;
			}
			out->output_items++;
			have_usage = false;
			first_usage = 0;
			break;
		case 0xb0u: /* Feature */
			if (g.size == 0 || g.count == 0) {
				return false;
			}
			out->feature_items++;
			out->feature_bits[g.report_id] += g.size * g.count;
			have_usage = false;
			first_usage = 0;
			break;
		default:
			break;
		}
	}
	out->collection_depth_final = depth;
	out->push_pop_depth_final = sp;
	out->valid = (depth == 0 && sp == 0 && out->app_collections > 0 && out->input_items > 0);
	return out->valid;
}

#ifdef __cplusplus
}
#endif

#endif /* _HAKIOS_IOHID_DESCRIPTORS_H_ */
