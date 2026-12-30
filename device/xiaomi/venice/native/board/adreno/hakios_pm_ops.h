/* SPDX-License-Identifier: APSL-2.0 */
/*
 * hakios_pm_ops.h -- Decoupled runtime Power Management ops registration ABI
 * for SM8950 ("venice", Xiaomi 18 M261DB) deep-sleep & audio-aware coordination.
 *
 * Strictly freestanding (C11 & C++ compatible, no heap, no FP/SIMD).
 * Canonical strong definitions of hakios_pm_register_* live in power_sleep_v5
 * (IOPMrootDomain.cpo, row 1114). Subsystem modules supply per-subsystem
 * __attribute__((weak)) fallback stubs returning HAKIOS_PM_ERR_ENODEV so every
 * module links with unresolved=0 both standalone and combined.
 *
 * Locking contract:
 *   - Registration functions copy ops by value under an internal atomic spin
 *     flag and never invoke callbacks while holding that flag.
 *   - Coordinator invokes all subsystem callbacks strictly OUTSIDE any
 *     internal FSM mutex so callbacks may safely acquire HFI/SPI/QRTR/SCMI locks.
 */
#ifndef HAKIOS_PM_OPS_H
#define HAKIOS_PM_OPS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_PM_OPS_VERSION   1u

#define HAKIOS_PM_ERR_OK        0
#define HAKIOS_PM_ERR_EBUSY     (-16)
#define HAKIOS_PM_ERR_ENODEV    (-19)
#define HAKIOS_PM_ERR_EINVAL    (-22)

enum hakios_pm_cpu_mode {
	HAKIOS_PM_CPU_ACTIVE     = 0u, /* Normal governor / DVFS */
	HAKIOS_PM_CPU_AUDIO_SAFE = 1u, /* Screen off, audio active: low audio-safe floor */
	HAKIOS_PM_CPU_DEEP_IDLE  = 2u, /* Screen off, audio idle: lowest verified OPP + deep WFI */
};

enum hakios_pm_gpu_state {
	HAKIOS_PM_GPU_ACTIVE  = 0u,
	HAKIOS_PM_GPU_SLUMBER = 1u,
};

struct hakios_pm_audio_ops {
	uint32_t version;                  /* HAKIOS_PM_OPS_VERSION */
	void    *ctx;
	int    (*is_active)(void *ctx);    /* >0 active (ADSP/CS35L43/stream), 0 idle, <0 err */
	int    (*enter_standby)(void *ctx);/* called ONLY when audio is idle on screen-off */
	int    (*exit_standby)(void *ctx); /* called on wake/quiesce/audio-promote */
};

struct hakios_pm_gpu_ops {
	uint32_t version;                  /* HAKIOS_PM_OPS_VERSION */
	void    *ctx;
	int    (*enter_sleep)(void *ctx);  /* drain in-flight cmds, then GX Slumber / clock-gate */
	int    (*exit_sleep)(void *ctx);   /* wake GX + restore OPP/clocks cleanly */
};

struct hakios_pm_cpu_ops {
	uint32_t version;                  /* HAKIOS_PM_OPS_VERSION */
	void    *ctx;
	int    (*set_mode)(void *ctx, uint32_t mode); /* enum hakios_pm_cpu_mode */
};

struct hakios_pm_usb_ops {
	uint32_t version;                  /* HAKIOS_PM_OPS_VERSION */
	void    *ctx;
	int    (*set_screen_off)(void *ctx, uint32_t screen_off); /* 1=idle backoff, 0=wake 2ms */
};

struct hakios_pm_imu_ops {
	uint32_t version;                  /* HAKIOS_PM_OPS_VERSION */
	void    *ctx;
	int    (*set_screen_off)(void *ctx, uint32_t screen_off, uint32_t keep_raise_to_wake);
};

struct hakios_pm_touch_ops {
	uint32_t version;                  /* HAKIOS_PM_OPS_VERSION */
	void    *ctx;
	int    (*set_low_power)(void *ctx, uint32_t low_power); /* 1=LP, 0=ACTIVE */
};

#ifdef __cplusplus
static_assert(sizeof(struct hakios_pm_audio_ops) == 40u, "audio_ops ABI");
static_assert(sizeof(struct hakios_pm_gpu_ops) == 32u, "gpu_ops ABI");
static_assert(sizeof(struct hakios_pm_cpu_ops) == 24u, "cpu_ops ABI");
static_assert(sizeof(struct hakios_pm_usb_ops) == 24u, "usb_ops ABI");
static_assert(sizeof(struct hakios_pm_imu_ops) == 24u, "imu_ops ABI");
static_assert(sizeof(struct hakios_pm_touch_ops) == 24u, "touch_ops ABI");
#else
_Static_assert(sizeof(struct hakios_pm_audio_ops) == 40u, "audio_ops ABI");
_Static_assert(sizeof(struct hakios_pm_gpu_ops) == 32u, "gpu_ops ABI");
_Static_assert(sizeof(struct hakios_pm_cpu_ops) == 24u, "cpu_ops ABI");
_Static_assert(sizeof(struct hakios_pm_usb_ops) == 24u, "usb_ops ABI");
_Static_assert(sizeof(struct hakios_pm_imu_ops) == 24u, "imu_ops ABI");
_Static_assert(sizeof(struct hakios_pm_touch_ops) == 24u, "touch_ops ABI");
#endif

/* Pass non-NULL with version == HAKIOS_PM_OPS_VERSION to register; NULL to unregister. */
int hakios_pm_register_audio_ops(const struct hakios_pm_audio_ops *ops);
int hakios_pm_register_gpu_ops(const struct hakios_pm_gpu_ops *ops);
int hakios_pm_register_cpu_ops(const struct hakios_pm_cpu_ops *ops);
int hakios_pm_register_usb_ops(const struct hakios_pm_usb_ops *ops);
int hakios_pm_register_imu_ops(const struct hakios_pm_imu_ops *ops);
int hakios_pm_register_touch_ops(const struct hakios_pm_touch_ops *ops);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_PM_OPS_H */
