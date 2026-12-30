/* SPDX-License-Identifier: APSL-2.0 */
/*
 * hakios_audio_bt_ops.h -- Optional Bluetooth A2DP/HFP virtual route handoff
 * and TX capture activity contract exported by:
 *   - drivers/xnu-venice-p2-audio-v10 (row 869)
 *
 * Distinct from:
 *   - hakios_audio_backend_ops.h (v1 ABI kept byte-identical with adsp-v73)
 *   - hakios_pm_ops.h (canonical power_sleep_v5 ABI, row 1114)
 *
 * Safety & locking contract:
 *   - Bluetooth virtual routes (BT_A2DP=2, BT_HFP=3) are strictly gated behind
 *     boot-arg audio_bt_route=1 (default 0) AND a registered BT transport with
 *     the requested capability bit set. Otherwise hakios_audio_set_route()
 *     fails closed honestly (ENOTSUP / ENODEV / ENOTCONN).
 *   - Zero blocking locks (route_lock, pm_ops_lock, bt_ops_lock, audio_lock)
 *     are held across any backend or BT callback or logging call.
 *   - adsp-v73 backend set_route() is ONLY ever passed local hardware routes
 *     (HAKIOS_AUDIO_ROUTE_SPEAKER=0 or HAKIOS_AUDIO_ROUTE_EARPIECE=1).
 *   - On BT disconnect (or unregister), audio-v10 automatically falls back to
 *     the last local route (SPEAKER or EARPIECE), increments route_epoch, and
 *     sets HAKIOS_AUDIO_ROUTE_FLAG_FALLBACK in route status.
 */
#ifndef _HAKIOS_AUDIO_BT_OPS_H_
#define _HAKIOS_AUDIO_BT_OPS_H_

#include <stdint.h>

#include "hakios_audio_ring.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_AUDIO_BT_OPS_VERSION  1u
#define HAKIOS_AUDIO_BT_OPS_SIZE     ((uint32_t)sizeof(struct hakios_audio_bt_ops))

struct hakios_audio_bt_ops {
	uint32_t version;                          /* HAKIOS_AUDIO_BT_OPS_VERSION (1) */
	uint32_t struct_size;                      /* sizeof(struct hakios_audio_bt_ops) */
	uint32_t (*get_caps)(void);                /* HAKIOS_AUDIO_BT_CAP_A2DP | HAKIOS_AUDIO_BT_CAP_HFP */
	uint32_t (*get_sample_rate)(uint32_t route); /* 48000 for A2DP, 16000/8000 for HFP, 0 otherwise */
	int (*activate)(uint32_t route);           /* 0 on ok, ENOTCONN/ENODEV on disconnect, errno otherwise */
	int (*deactivate)(uint32_t route);         /* 0 on ok (idempotent), errno otherwise */
};

/* Strongly exported by drivers/xnu-venice-p2-audio-v10/out/audio.o (row 869). */
int hakios_audio_register_bt_ops(const struct hakios_audio_bt_ops *ops);
int hakios_audio_get_bt_ops(struct hakios_audio_bt_ops *out);
int hakios_audio_bt_disconnect(int reason);
int hakios_audio_get_route_status(struct hakios_audio_route_status *out);
uint32_t hakios_audio_get_fallback_route(void);

/* Non-blocking TX capture activity hook (complements adsp-v73's internal TX flag). */
void hakios_audio_tx_note_active(int active);
int hakios_audio_tx_is_active(void);

/* Non-blocking Bluetooth active stream hook (AVDTP STREAMING / HFP SCO CONNECTED). */
void hakios_audio_bt_note_active(int active);
int hakios_audio_bt_is_active(void);

#ifdef __cplusplus
}
#endif

#endif /* _HAKIOS_AUDIO_BT_OPS_H_ */
