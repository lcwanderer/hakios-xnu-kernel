/* SPDX-License-Identifier: APSL-2.0 */
/*
 * hakios_syncobj_abi.h: Companion kernel ioctl contract for DRM syncobj
 * timeline semaphores and cross-process MTLSharedEvent / IOSurfaceSharedEvent
 * on HakiosGPU (BoardGPU).
 *
 * NOTE: This header is documentation + ABI contract living exclusively in
 * platform/ios-24c69-adreno-metal-v43/include/. It does NOT modify
 * drivers/xnu-venice-adreno-v110/ or drivers/xnu-venice-boardgpu-v1/.
 *
 * Selector allocation (checked against BoardGPU-v1 externalMethod switch):
 *   0x09        : kDrmGemClose
 *   0x40..0x4c  : kMsmGetParam..kMsmSubmitQueueQuery
 *   0x7a..0x7f  : kHakiosBootProgress..kHakiosShow
 *   0xC0..0xCF  : FREE -> reserved below for Linux DRM syncobj timeline ABI
 *   0xD0..0xD1  : FREE -> reserved below for Mach-port syncobj export/import
 *
 * Alignment with upstream Linux uapi/drm/drm.h (DRM_IOCTL_SYNCOBJ_*):
 *   - Binary & timeline syncobjs share the same 32-bit handle namespace per
 *     IOUserClient instance.
 *   - Timeline points are strictly monotonic 64-bit unsigned integers (u64).
 *   - DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE allows Vulkan / Metal wait-before-
 *     signal semantics when a command buffer has not yet materialized the fence.
 *   - On XNU, cross-process transfer uses a Mach send right (mach_port_t) via
 *     kHakiosSyncobjExportPort / kHakiosSyncobjImportPort (matching IOSurface
 *     and MTLSharedEventHandle IPC semantics), while fd-based helpers remain
 *     structurally identical to Linux drm.h for Mesa/Turnip portability.
 *
 * Companion kernel hook points (when integrated into a future BoardGPU-v2):
 *   - Existing adreno-v110 exports already available for wake/progress:
 *       bool     hakios_gpu_done(uint32_t fence);
 *       uint32_t hakios_gpu_last(void);
 *       void     hakios_gpu_set_fence_wake_cb(void (*cb)(void *), void *ctx);
 *       bool     hakios_gpu_fence_irq_active(void);
 *   - In submit(), after hardware fence assignment, advance each entry in
 *     in_syncobjs (wait before ring submit) / out_syncobjs (signal on GMU2HOST
 *     fence retirement IRQ INTID 4464).
 */
#ifndef _HAKIOS_SYNCOBJ_ABI_H
#define _HAKIOS_SYNCOBJ_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* IOKit IOUserClient selectors (all currently unused in BoardGPU-v1). */
enum {
	kDrmSyncobjCreate         = 0xC0,
	kDrmSyncobjDestroy        = 0xC1,
	kDrmSyncobjHandleToFd     = 0xC2,
	kDrmSyncobjFdToHandle     = 0xC3,
	kDrmSyncobjWait           = 0xC4,
	kDrmSyncobjReset          = 0xC5,
	kDrmSyncobjSignal         = 0xC6,
	kDrmSyncobjTimelineWait   = 0xCA,
	kDrmSyncobjQuery          = 0xCB,
	kDrmSyncobjTransfer       = 0xCC,
	kDrmSyncobjTimelineSignal = 0xCD,
	kDrmSyncobjEventfd        = 0xCF,

	/* XNU Mach-port transport companion for MTLSharedEventHandle / XPC. */
	kHakiosSyncobjExportPort  = 0xD0,
	kHakiosSyncobjImportPort  = 0xD1,
};

/* Flags matching include/uapi/drm/drm.h. */
#define HAKIOS_SYNCOBJ_CREATE_SIGNALED              (1u << 0)
#define HAKIOS_SYNCOBJ_HANDLE_TO_FD_EXPORT_SYNCFILE (1u << 0)
#define HAKIOS_SYNCOBJ_FD_TO_HANDLE_IMPORT_SYNCFILE (1u << 0)
#define HAKIOS_SYNCOBJ_WAIT_FLAGS_WAIT_ALL          (1u << 0)
#define HAKIOS_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT   (1u << 1)
#define HAKIOS_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE    (1u << 2)
#define HAKIOS_SYNCOBJ_WAIT_FLAGS_WAIT_DEADLINE     (1u << 3)
#define HAKIOS_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED   (1u << 0)

/* Match include/uapi/drm/drm.h binary layout. */
struct hakios_syncobj_create {
	uint32_t handle;
	uint32_t flags;
};

struct hakios_syncobj_destroy {
	uint32_t handle;
	uint32_t pad;
};

struct hakios_syncobj_handle {
	uint32_t handle;
	uint32_t flags;
	int32_t  fd;
	uint32_t pad;
};

struct hakios_syncobj_array {
	uint64_t handles;       /* user_addr_t -> uint32_t[count_handles] */
	uint32_t count_handles;
	uint32_t pad;
};

struct hakios_syncobj_timeline_array {
	uint64_t handles;       /* user_addr_t -> uint32_t[count_handles] */
	uint64_t points;        /* user_addr_t -> uint64_t[count_handles] */
	uint32_t count_handles;
	uint32_t flags;
};

struct hakios_syncobj_timeline_wait {
	uint64_t handles;       /* user_addr_t -> uint32_t[count_handles] */
	uint64_t points;        /* user_addr_t -> uint64_t[count_handles] */
	int64_t  timeout_nsec;  /* absolute CLOCK_MONOTONIC / mach_continuous_time ns */
	uint32_t count_handles;
	uint32_t flags;
	uint32_t first_signaled;
	uint32_t pad;
	uint64_t deadline_nsec;
};

struct hakios_syncobj_transfer {
	uint32_t src_handle;
	uint32_t dst_handle;
	uint64_t src_point;
	uint64_t dst_point;
	uint32_t flags;
	uint32_t pad;
};

/* XNU Mach-port export/import struct for kHakiosSyncobjExportPort/ImportPort. */
struct hakios_syncobj_port {
	uint32_t handle;        /* in (export) / out (import) */
	uint32_t port_name;     /* mach_port_t send right out (export) / in (import) */
	uint32_t flags;
	uint32_t pad;
	uint64_t event_id;      /* kernel-assigned monotonic global ID */
};

/* Match msm_drm.h drm_msm_gem_submit_syncobj (passed via in_syncobjs/out_syncobjs). */
struct hakios_msm_submit_syncobj {
	uint32_t handle;
	uint32_t flags;
	uint64_t point;
};

#if defined(__cplusplus)
static_assert(sizeof(struct hakios_syncobj_create) == 8, "syncobj_create size");
static_assert(sizeof(struct hakios_syncobj_destroy) == 8, "syncobj_destroy size");
static_assert(sizeof(struct hakios_syncobj_handle) == 16, "syncobj_handle size");
static_assert(sizeof(struct hakios_syncobj_array) == 16, "syncobj_array size");
static_assert(sizeof(struct hakios_syncobj_timeline_array) == 24, "syncobj_timeline_array size");
static_assert(sizeof(struct hakios_syncobj_timeline_wait) == 48, "syncobj_timeline_wait size");
static_assert(sizeof(struct hakios_syncobj_transfer) == 32, "syncobj_transfer size");
static_assert(sizeof(struct hakios_syncobj_port) == 24, "syncobj_port size");
static_assert(sizeof(struct hakios_msm_submit_syncobj) == 16, "msm_submit_syncobj size");
#else
_Static_assert(sizeof(struct hakios_syncobj_create) == 8, "syncobj_create size");
_Static_assert(sizeof(struct hakios_syncobj_destroy) == 8, "syncobj_destroy size");
_Static_assert(sizeof(struct hakios_syncobj_handle) == 16, "syncobj_handle size");
_Static_assert(sizeof(struct hakios_syncobj_array) == 16, "syncobj_array size");
_Static_assert(sizeof(struct hakios_syncobj_timeline_array) == 24, "syncobj_timeline_array size");
_Static_assert(sizeof(struct hakios_syncobj_timeline_wait) == 48, "syncobj_timeline_wait size");
_Static_assert(sizeof(struct hakios_syncobj_transfer) == 32, "syncobj_transfer size");
_Static_assert(sizeof(struct hakios_syncobj_port) == 24, "syncobj_port size");
_Static_assert(sizeof(struct hakios_msm_submit_syncobj) == 16, "msm_submit_syncobj size");
#endif

#ifdef __cplusplus
}
#endif

#endif /* _HAKIOS_SYNCOBJ_ABI_H */
