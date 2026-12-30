/* SPDX-License-Identifier: APSL-2.0 */
/*
 * boardgpu_syncobj.h: Pure C11 DRM syncobj timeline state machine shared by
 * drivers/xnu-venice-boardgpu-v2/src/BoardGPU.cpp and host unit tests.
 *
 * Matches platform/ios-24c69-adreno-metal-v43/include/hakios_syncobj_abi.h
 * and upstream Linux DRM syncobj timeline semantics:
 *   - Strictly monotonic 64-bit timeline points (u64).
 *   - Binary compatibility at point == 0.
 *   - WAIT_ALL, WAIT_FOR_SUBMIT, WAIT_AVAILABLE, and QUERY LAST_SUBMITTED.
 *   - Atomic snapshot-based transfer (safe when src == dst).
 */
#ifndef _BOARDGPU_SYNCOBJ_H
#define _BOARDGPU_SYNCOBJ_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "hakios_syncobj_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOARDGPU_SYNCOBJ_HANDLES   256u
#define BOARDGPU_SYNCOBJ_PENDING   32u
#define BOARDGPU_SYNCOBJ_WAIT_MAX  64u

#define BOARDGPU_SYNCOBJ_OK        0
#define BOARDGPU_SYNCOBJ_WAIT_DONE 1
#define BOARDGPU_SYNCOBJ_WAIT_MORE 0
#define BOARDGPU_SYNCOBJ_EINVAL   (-1)
#define BOARDGPU_SYNCOBJ_ENOSPC   (-2)
#define BOARDGPU_SYNCOBJ_ENOENT   (-3)

typedef bool (*boardgpu_fence_done_fn)(uint32_t fence, void * ctx);

struct boardgpu_syncobj_pending {
	uint64_t point;
	uint32_t fence;
	bool     active;
};

struct boardgpu_syncobj {
	uint32_t refcount;
	uint64_t event_id;
	uint64_t signaled_point;
	uint64_t submitted_point;
	bool     binary_signaled;
	struct boardgpu_syncobj_pending pending[BOARDGPU_SYNCOBJ_PENDING];
};

static inline void
boardgpu_syncobj_init(struct boardgpu_syncobj * obj, uint64_t event_id, uint32_t flags)
{
	if (obj == NULL) {
		return;
	}
	memset(obj, 0, sizeof(*obj));
	obj->refcount = 1u;
	obj->event_id = event_id;
	if ((flags & HAKIOS_SYNCOBJ_CREATE_SIGNALED) != 0u) {
		obj->signaled_point = 1ULL;
		obj->submitted_point = 1ULL;
		obj->binary_signaled = true;
	}
}

static inline void
boardgpu_syncobj_retire(struct boardgpu_syncobj * obj, boardgpu_fence_done_fn done_fn, void * ctx)
{
	if (obj == NULL) {
		return;
	}
	for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_PENDING; i++) {
		struct boardgpu_syncobj_pending * p = &obj->pending[i];
		if (!p->active) {
			continue;
		}
		if (p->fence == 0u || (done_fn != NULL && done_fn(p->fence, ctx))) {
			if (p->point > obj->signaled_point) {
				obj->signaled_point = p->point;
			}
			obj->binary_signaled = true;
			p->active = false;
			p->fence = 0u;
			p->point = 0ULL;
		}
	}
}

static inline bool
boardgpu_syncobj_has_pending(const struct boardgpu_syncobj * obj)
{
	if (obj == NULL) {
		return false;
	}
	for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_PENDING; i++) {
		if (obj->pending[i].active) {
			return true;
		}
	}
	return false;
}

static inline bool
boardgpu_syncobj_is_materialized(const struct boardgpu_syncobj * obj, uint64_t point)
{
	if (obj == NULL) {
		return false;
	}
	if (point == 0ULL) {
		return obj->binary_signaled || obj->signaled_point > 0ULL ||
		       obj->submitted_point > 0ULL || boardgpu_syncobj_has_pending(obj);
	}
	if (obj->signaled_point >= point || obj->submitted_point >= point) {
		return true;
	}
	for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_PENDING; i++) {
		if (obj->pending[i].active && obj->pending[i].point >= point) {
			return true;
		}
	}
	return false;
}

static inline bool
boardgpu_syncobj_is_signaled(struct boardgpu_syncobj * obj, uint64_t point,
    boardgpu_fence_done_fn done_fn, void * ctx)
{
	if (obj == NULL) {
		return false;
	}
	boardgpu_syncobj_retire(obj, done_fn, ctx);
	if (point == 0ULL) {
		return obj->binary_signaled || obj->signaled_point > 0ULL;
	}
	return obj->signaled_point >= point;
}

static inline int
boardgpu_syncobj_timeline_signal(struct boardgpu_syncobj * obj, uint64_t point)
{
	if (obj == NULL) {
		return BOARDGPU_SYNCOBJ_EINVAL;
	}
	if (point == 0ULL) {
		obj->binary_signaled = true;
		if (obj->signaled_point == 0ULL) {
			obj->signaled_point = 1ULL;
		}
		if (obj->submitted_point < obj->signaled_point) {
			obj->submitted_point = obj->signaled_point;
		}
		return BOARDGPU_SYNCOBJ_OK;
	}
	/* Strictly monotonic: reject regression below already signaled point. */
	if (point < obj->signaled_point) {
		return BOARDGPU_SYNCOBJ_EINVAL;
	}
	if (point == obj->signaled_point) {
		obj->binary_signaled = true;
		return BOARDGPU_SYNCOBJ_OK;
	}
	obj->signaled_point = point;
	if (obj->submitted_point < point) {
		obj->submitted_point = point;
	}
	obj->binary_signaled = true;
	for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_PENDING; i++) {
		if (obj->pending[i].active && obj->pending[i].point <= point) {
			obj->pending[i].active = false;
			obj->pending[i].fence = 0u;
			obj->pending[i].point = 0ULL;
		}
	}
	return BOARDGPU_SYNCOBJ_OK;
}

static inline int
boardgpu_syncobj_bind_fence(struct boardgpu_syncobj * obj, uint64_t point, uint32_t fence)
{
	if (obj == NULL) {
		return BOARDGPU_SYNCOBJ_EINVAL;
	}
	if (fence == 0u) {
		return boardgpu_syncobj_timeline_signal(obj, point);
	}
	if (point == 0ULL) {
		point = obj->submitted_point > obj->signaled_point
		    ? obj->submitted_point + 1ULL
		    : obj->signaled_point + 1ULL;
		if (point == 0ULL) {
			return BOARDGPU_SYNCOBJ_EINVAL;
		}
	}
	if (point < obj->signaled_point) {
		return BOARDGPU_SYNCOBJ_EINVAL;
	}
	if (point == obj->signaled_point && obj->binary_signaled) {
		return BOARDGPU_SYNCOBJ_OK;
	}
	if (point > obj->submitted_point) {
		obj->submitted_point = point;
	}
	int free_idx = -1;
	for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_PENDING; i++) {
		if (obj->pending[i].active && obj->pending[i].point == point) {
			/* Keep newer fence for the same timeline point. */
			if ((int32_t)(fence - obj->pending[i].fence) > 0) {
				obj->pending[i].fence = fence;
			}
			return BOARDGPU_SYNCOBJ_OK;
		}
		if (!obj->pending[i].active && free_idx < 0) {
			free_idx = (int)i;
		}
	}
	if (free_idx < 0) {
		return BOARDGPU_SYNCOBJ_ENOSPC;
	}
	obj->pending[free_idx].point = point;
	obj->pending[free_idx].fence = fence;
	obj->pending[free_idx].active = true;
	return BOARDGPU_SYNCOBJ_OK;
}

static inline void
boardgpu_syncobj_reset(struct boardgpu_syncobj * obj)
{
	if (obj == NULL) {
		return;
	}
	obj->signaled_point = 0ULL;
	obj->submitted_point = 0ULL;
	obj->binary_signaled = false;
	memset(obj->pending, 0, sizeof(obj->pending));
}

static inline uint64_t
boardgpu_syncobj_query(struct boardgpu_syncobj * obj, uint32_t flags,
    boardgpu_fence_done_fn done_fn, void * ctx)
{
	if (obj == NULL) {
		return 0ULL;
	}
	boardgpu_syncobj_retire(obj, done_fn, ctx);
	if ((flags & HAKIOS_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED) != 0u) {
		return obj->submitted_point > obj->signaled_point
		    ? obj->submitted_point
		    : obj->signaled_point;
	}
	return obj->signaled_point;
}

static inline int
boardgpu_syncobj_transfer(struct boardgpu_syncobj * src, uint64_t src_point,
    struct boardgpu_syncobj * dst, uint64_t dst_point,
    boardgpu_fence_done_fn done_fn, void * ctx)
{
	if (src == NULL || dst == NULL) {
		return BOARDGPU_SYNCOBJ_EINVAL;
	}
	boardgpu_syncobj_retire(src, done_fn, ctx);
	boardgpu_syncobj_retire(dst, done_fn, ctx);

	/* Snapshot source state before mutating dst (safe when src == dst). */
	bool src_sig = false;
	bool src_has_fence = false;
	uint32_t src_fence = 0u;
	uint64_t best_pt = UINT64_MAX;

	if (src_point == 0ULL) {
		src_sig = (src->binary_signaled || src->signaled_point > 0ULL) &&
		          !boardgpu_syncobj_has_pending(src);
		if (!src_sig) {
			/* Find highest pending fence for binary transfer. */
			for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_PENDING; i++) {
				if (src->pending[i].active) {
					if (!src_has_fence || (int32_t)(src->pending[i].fence - src_fence) > 0) {
						src_fence = src->pending[i].fence;
						src_has_fence = true;
					}
				}
			}
		}
	} else {
		if (src->signaled_point >= src_point) {
			src_sig = true;
		} else {
			for (uint32_t i = 0u; i < BOARDGPU_SYNCOBJ_PENDING; i++) {
				if (src->pending[i].active && src->pending[i].point >= src_point &&
				    src->pending[i].point < best_pt) {
					best_pt = src->pending[i].point;
					src_fence = src->pending[i].fence;
					src_has_fence = true;
				}
			}
		}
	}

	if (dst_point == 0ULL) {
		if (src_sig) {
			return boardgpu_syncobj_timeline_signal(dst, 0ULL);
		}
		if (src_has_fence) {
			boardgpu_syncobj_reset(dst);
			return boardgpu_syncobj_bind_fence(dst, 0ULL, src_fence);
		}
		if (src_point == 0ULL) {
			boardgpu_syncobj_reset(dst);
			return BOARDGPU_SYNCOBJ_OK;
		}
		return BOARDGPU_SYNCOBJ_ENOENT;
	}

	/* Timeline destination must stay monotonic. */
	if (dst_point < dst->signaled_point) {
		return BOARDGPU_SYNCOBJ_EINVAL;
	}
	if (src_sig) {
		return boardgpu_syncobj_timeline_signal(dst, dst_point);
	}
	if (src_has_fence) {
		return boardgpu_syncobj_bind_fence(dst, dst_point, src_fence);
	}
	return BOARDGPU_SYNCOBJ_ENOENT;
}

static inline int
boardgpu_syncobj_eval_wait(struct boardgpu_syncobj * const * objs, const uint64_t * points,
    uint32_t count, uint32_t flags, boardgpu_fence_done_fn done_fn, void * ctx,
    uint32_t * out_first_signaled)
{
	if (objs == NULL || count == 0u || count > BOARDGPU_SYNCOBJ_WAIT_MAX) {
		return BOARDGPU_SYNCOBJ_EINVAL;
	}
	const bool wait_all = (flags & HAKIOS_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) != 0u;
	const bool wait_mat = (flags & (HAKIOS_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT |
	                                HAKIOS_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE)) != 0u;
	bool all_sig = true;
	bool any_missing = false;

	for (uint32_t i = 0u; i < count; i++) {
		if (objs[i] == NULL) {
			return BOARDGPU_SYNCOBJ_EINVAL;
		}
		const uint64_t pt = (points != NULL) ? points[i] : 0ULL;
		if (boardgpu_syncobj_is_signaled(objs[i], pt, done_fn, ctx)) {
			if (!wait_all) {
				if (out_first_signaled != NULL) {
					*out_first_signaled = i;
				}
				return BOARDGPU_SYNCOBJ_WAIT_DONE;
			}
		} else {
			all_sig = false;
			if (!boardgpu_syncobj_is_materialized(objs[i], pt)) {
				any_missing = true;
			}
		}
	}

	if (wait_all && all_sig) {
		if (out_first_signaled != NULL) {
			*out_first_signaled = 0u;
		}
		return BOARDGPU_SYNCOBJ_WAIT_DONE;
	}
	if (any_missing && !wait_mat) {
		return BOARDGPU_SYNCOBJ_ENOENT;
	}
	return BOARDGPU_SYNCOBJ_WAIT_MORE;
}

#ifdef __cplusplus
}
#endif

#endif /* _BOARDGPU_SYNCOBJ_H */
