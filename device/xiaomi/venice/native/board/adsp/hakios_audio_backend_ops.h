/* SPDX-License-Identifier: APSL-2.0 */
/*
 * hakios_audio_backend_ops.h -- Internal ADSP/CS35L43 backend & route registration contract
 * shared between:
 *   - drivers/xnu-venice-p2-audio-v9 (row 869: strong export hub + PM coordinator adapter)
 *   - drivers/xnu-venice-p2-adsp-v73  (row 882: CS35L43/ADSP backend)
 *
 * Distinct from power_sleep_v5's canonical hakios_pm_ops.h (row 1114), which owns
 * hakios_pm_register_audio_ops() and struct hakios_pm_audio_ops (40 B, negative errno).
 *
 * Locking contract:
 *   - None of these callbacks may be invoked while holding audio_lock,
 *     glink_lock, pm_ops_lock, or any platform display/backlight mutex.
 *   - When audio is active (playback ring non-empty, ADSP feeder active or
 *     in-flight, TX capture open, or within the 500 ms activity grace window),
 *     hakios_audio_pm_enter_standby() returns EBUSY (16) and NEVER cuts
 *     ADSP/CS35L43 power or drains/stops the ring.
 *   - When audio is idle, hakios_audio_pm_enter_standby() places active
 *     CS35L43 amp(s) into safe hardware low-power standby while keeping the
 *     AudioReach graph, SMMU mapping, Halo firmware/MPU, and HALO_CORE_CTL
 *     bit 7 (0x80) intact so wake is fast and glitch-free.
 */
#ifndef _HAKIOS_AUDIO_BACKEND_OPS_H_
#define _HAKIOS_AUDIO_BACKEND_OPS_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_AUDIO_BACKEND_OPS_VERSION  1u
#define HAKIOS_AUDIO_BACKEND_OPS_SIZE     ((uint32_t)sizeof(struct hakios_audio_backend_ops))
#define HAKIOS_AUDIO_PM_GRACE_NS          500000000ULL /* 500 ms activity grace window */

#define HAKIOS_AUDIO_ROUTE_SPEAKER        0u /* Dual CS35L43 stereo: 0x40 (L) + 0x41 (R) */
#define HAKIOS_AUDIO_ROUTE_EARPIECE       1u /* Top CS35L43 receiver: 0x40 mono (0x41 off) */
#ifndef HAKIOS_AUDIO_ROUTE_BT_A2DP
#define HAKIOS_AUDIO_ROUTE_BT_A2DP        2u /* Bluetooth A2DP virtual route */
#define HAKIOS_AUDIO_ROUTE_BT_HFP         3u /* Bluetooth HFP virtual route */
#endif

struct hakios_audio_backend_ops {
	uint32_t version;                  /* HAKIOS_AUDIO_BACKEND_OPS_VERSION (1) */
	uint32_t struct_size;              /* sizeof(struct hakios_audio_backend_ops) */
	int (*is_active)(void);            /* returns 1 if active, 0 if idle */
	int (*enter_standby)(void);        /* 0 on standby, EBUSY (16) if active, errno otherwise */
	int (*exit_standby)(void);         /* 0 on wake (idempotent), errno otherwise */
	int (*set_route)(uint32_t route);  /* 0=speaker (0x40+0x41), 1=earpiece (0x40 only) */
};

/* Strongly exported (weak-free) by drivers/xnu-venice-p2-audio-v9/out/audio.o (row 869). */
int hakios_audio_register_backend_ops(const struct hakios_audio_backend_ops *ops);
int hakios_audio_get_backend_ops(struct hakios_audio_backend_ops *out);
int hakios_audio_pm_is_active(void);
int hakios_audio_pm_enter_standby(void);
int hakios_audio_pm_exit_standby(void);
int hakios_audio_pm_in_standby(void);
void hakios_audio_pm_notify_standby(int in_standby);

/* Output route control strongly exported by audio-v9 (row 869). */
int hakios_audio_set_route(uint32_t route);
uint32_t hakios_audio_get_route(void);

#ifdef __cplusplus
}
#endif

#endif /* _HAKIOS_AUDIO_BACKEND_OPS_H_ */
