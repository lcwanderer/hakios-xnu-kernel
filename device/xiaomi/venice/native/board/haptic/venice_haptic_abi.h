/* SPDX-License-Identifier: MIT
 *
 * Shared pure-C ABI contract for SM8950 ("venice") PMIH010X HV-Haptics
 * (/dev/hakios-haptic ioctls + kernel trigger API).
 *
 * Safe for arm64e kernel (-mno-implicit-float), CoreAudio/Actuator plug-ins,
 * CoreHaptics bridges, and host unit tests. Zero XNU-only headers.
 */
#ifndef _VENICE_HAPTIC_ABI_H_
#define _VENICE_HAPTIC_ABI_H_

#include <stdint.h>
#include <sys/ioccom.h>

#define HAKIOS_HAPTIC_DEVICE            "/dev/hakios-haptic"
#define HAKIOS_HAPTIC_ABI_VERSION       2u

/* Built-in tapered LRA FIFO effect IDs (period=0 T_LRA resonant rate, half-sine envelope) */
#define HAKIOS_HAPTIC_EFF_TICK          1u /* 2-3 LRA cycles (~12-18 ms), 70% VMAX cap */
#define HAKIOS_HAPTIC_EFF_CLICK         2u /* 2-3 LRA cycles (~12-18 ms), 100% base VMAX */
#define HAKIOS_HAPTIC_EFF_DOUBLE        3u /* 2x transient ticks, 30 ms gap, 85% VMAX */
#define HAKIOS_HAPTIC_EFF_HEAVY         4u /* 4 LRA cycles tapered, 100% base VMAX */
#define HAKIOS_HAPTIC_EFF_BUZZ          5u /* tapered buzz, bounded <= max_effect_ms */
#define HAKIOS_HAPTIC_EFF_MAX           5u

#define HAKIOS_HAPTIC_EFF_MASK          0x3eu /* bits 1..5 */

/* Effect request flags */
#define HAKIOS_HAPTIC_FLAG_DRY_RUN      (1u << 0)

/* Safety envelopes (aligned with vendor_boot-0-merged.dts qcom,wf-vmax-mv = <0xe10> = 3600 mV) */
#define HAKIOS_HAPTIC_MIN_VMAX_MV       500u
#define HAKIOS_HAPTIC_DEFAULT_VMAX_MV   2400u /* safe 2x lift over 1200 mV nominal (67% of stock wf-vmax 3600 mV) */
#define HAKIOS_HAPTIC_MAX_VMAX_MV       3600u /* hard cap matching stock DTS qcom,wf-vmax-mv = 0xe10 (never 8200 mV) */
#define HAKIOS_HAPTIC_MAX_EFFECT_MS     120u
#define HAKIOS_HAPTIC_MAX_STREAM_MS     1000u
#define HAKIOS_HAPTIC_COOLDOWN_MS       12u
#define HAKIOS_HAPTIC_BUDGET_MVS_SEC    480000u /* 3600 mV * ~133 ms/s rolling 1 s */

struct hakios_haptic_caps {
	uint32_t abi_version;
	uint16_t hw_type;
	uint8_t  armed;
	uint8_t  ro_mode;
	uint32_t step_mv;
	uint32_t base_vmax_mv;
	uint32_t max_vmax_mv;
	uint32_t max_effect_ms;
	uint32_t max_stream_ms;
	uint32_t effect_mask;
	uint32_t budget_mvs_sec;
	uint32_t lra_period_us;
};

struct hakios_haptic_effect {
	uint32_t effect_id;         /* 1..5 (HAKIOS_HAPTIC_EFF_*) */
	uint32_t strength_permille; /* 1..1000 (0 => 1000 default) */
	uint32_t duration_ms;       /* 0 => effect default; clamped <= max_effect_ms */
	uint32_t flags;             /* HAKIOS_HAPTIC_FLAG_* */
};

struct hakios_haptic_status {
	uint8_t  ready;
	uint8_t  armed;
	uint8_t  broken;
	uint8_t  mode;
	uint32_t taps;
	uint32_t loops;
	uint32_t capped;
	uint32_t trig_ok;
	uint32_t trig_dry;
	uint32_t trig_throttled;
	uint32_t trig_err;
	uint32_t energy_mvs_window;
	uint32_t peak_max;
	uint64_t written_frames;
	uint64_t nonzero_frames;
};

_Static_assert(sizeof(struct hakios_haptic_caps) == 40u, "hakios_haptic_caps ABI must be 40 B");
_Static_assert(sizeof(struct hakios_haptic_effect) == 16u, "hakios_haptic_effect ABI must be 16 B");
_Static_assert(sizeof(struct hakios_haptic_status) == 56u, "hakios_haptic_status ABI must be 56 B");

#define HAKIOS_HAPTIC_IOC_GET_CAPS      _IOR('H', 1, struct hakios_haptic_caps)
#define HAKIOS_HAPTIC_IOC_PLAY_EFFECT   _IOW('H', 2, struct hakios_haptic_effect)
#define HAKIOS_HAPTIC_IOC_STOP          _IO('H', 3)
#define HAKIOS_HAPTIC_IOC_GET_STATUS    _IOR('H', 4, struct hakios_haptic_status)

#ifdef KERNEL
int hakios_haptic_get_caps(struct hakios_haptic_caps *out);
int hakios_haptic_get_status(struct hakios_haptic_status *out);
int hakios_haptic_trigger(uint32_t effect_id, uint32_t strength_permille, uint32_t duration_ms);
int hakios_haptic_stop(void);
#endif

#endif /* _VENICE_HAPTIC_ABI_H_ */
