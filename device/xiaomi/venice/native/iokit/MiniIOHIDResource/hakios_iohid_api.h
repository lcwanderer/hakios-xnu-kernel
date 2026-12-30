/* SPDX-License-Identifier: APSL-2.0 */
/*
 * hakios_iohid_api.h: Clean in-kernel C producer API for HakiOS native IOHIDDevice
 * / IOHIDEventService stack (platform/ios-24c69-iohid-v3).
 *
 * All functions are safe no-ops returning -1 when boot-arg native_iohid=1 is not set
 * or before MiniIOHIDResourceStart() completes. Weak-linked try_ wrappers allow
 * venice_touch, buttons, imu_v5, and als to adopt this API incrementally without
 * breaking existing link.filelist configurations.
 */
#ifndef _HAKIOS_IOHID_API_H_
#define _HAKIOS_IOHID_API_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Built-in native HID device kinds (match IORegistry order). */
enum hakios_iohid_kind {
	HAKIOS_IOHID_MULTITOUCH    = 0,
	HAKIOS_IOHID_BUTTONS       = 1,
	HAKIOS_IOHID_ACCELEROMETER = 2,
	HAKIOS_IOHID_GYROSCOPE     = 3,
	HAKIOS_IOHID_ALS           = 4,
	HAKIOS_IOHID_MAGNETOMETER  = 5,
	HAKIOS_IOHID_BAROMETER     = 6,
	HAKIOS_IOHID_ORIENTATION   = 7,
	HAKIOS_IOHID_PROXIMITY     = 8,
	HAKIOS_IOHID_KIND_COUNT    = 9,
};

/* Touch event types (mirror board/input.h HAKIOS_TOUCH_*). */
#define HAKIOS_IOHID_TOUCH_DOWN    1u
#define HAKIOS_IOHID_TOUCH_MOVE    2u
#define HAKIOS_IOHID_TOUCH_UP      3u

/* Button IDs (mirror board/input.h HAKIOS_BUTTON_*). */
#define HAKIOS_IOHID_BTN_LOCK        1u
#define HAKIOS_IOHID_BTN_VOLUME_UP   2u
#define HAKIOS_IOHID_BTN_VOLUME_DOWN 3u
#define HAKIOS_IOHID_BTN_HOME        4u

/* Orientation values (UIDeviceOrientation 0..6, matching hid_orientation.h). */
#define HAKIOS_IOHID_ORIENT_UNKNOWN             0u
#define HAKIOS_IOHID_ORIENT_PORTRAIT            1u
#define HAKIOS_IOHID_ORIENT_PORTRAIT_UPSIDEDOWN 2u
#define HAKIOS_IOHID_ORIENT_LANDSCAPE_LEFT      3u
#define HAKIOS_IOHID_ORIENT_LANDSCAPE_RIGHT     4u
#define HAKIOS_IOHID_ORIENT_FACE_UP             5u
#define HAKIOS_IOHID_ORIENT_FACE_DOWN           6u

/* Return codes. */
#define HAKIOS_IOHID_OK            0
#define HAKIOS_IOHID_ERR_DISABLED  (-1)
#define HAKIOS_IOHID_ERR_BADARG    (-2)
#define HAKIOS_IOHID_ERR_FULL      (-3)

/*
 * Direct kernel producer entry points (exported by MiniIOHIDResource.cpo).
 * Passing time == 0 stamps the report with mach_absolute_time().
 * Non-interrupt thread context required (takes an IOLock internally).
 */
int hakios_iohid_is_enabled(void);
int hakios_iohid_push_touch(uint32_t type, uint32_t finger, uint32_t x, uint32_t y, uint64_t time);
int hakios_iohid_push_button(uint32_t button_id, uint32_t down, uint64_t time);
int hakios_iohid_push_key(uint8_t hid_usage, uint32_t down, uint64_t time);
int hakios_iohid_push_accel(int32_t mg_x, int32_t mg_y, int32_t mg_z, uint64_t time);
int hakios_iohid_push_gyro(int32_t mrad_x, int32_t mrad_y, int32_t mrad_z, uint64_t time);
int hakios_iohid_push_als(uint32_t lux, uint32_t cct_kelvin, uint64_t time);
int hakios_iohid_push_mag(int32_t nut_x, int32_t nut_y, int32_t nut_z, int32_t accuracy, uint64_t time);
int hakios_iohid_push_baro(int32_t mhpa, int32_t temp_mc, uint64_t time);
int hakios_iohid_push_orientation(uint32_t orientation, uint64_t time);
int hakios_iohid_push_proximity(uint32_t near, int32_t dist_mm, uint64_t time);
uint64_t hakios_iohid_get_stats(uint32_t device_kind, uint32_t *dropped_out, uint32_t *interval_us_out);

#ifdef __cplusplus
}
#endif

#endif /* _HAKIOS_IOHID_API_H_ */
