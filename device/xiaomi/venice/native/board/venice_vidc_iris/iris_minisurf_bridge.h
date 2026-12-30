// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * iris_minisurf_bridge.h — Zero-Copy NV12 MiniIOSurface <-> videocodecd / VideoToolbox
 * Bridge Contract for HakiOS (24C69 / D93AP).
 *
 * Exact ABI verified read-only against:
 *   - upstream/kernel/drivers/iokit/MiniIOSurface.h
 *   - platform/ios-24c69-minisurf-v4/src/MiniIOSurface.cpp
 *
 * Zero-copy flow:
 *   VideoToolbox -> videocodecd -> IOUserClient(kVidcMethod*)
 *     -> kernel venice_vidc_iris creates/locks NV12 ('420v'/'420f') MiniIOSurface
 *     -> maps backing pages into SMMU cb-ns-pxl (SID 0x1543)
 *     -> queues IOVA directly in HFI_BUFFER_RAW (ZERO CPU memcpy!)
 *     -> on BUFFER_DONE: updates minisurf_shared.attachments[0x3a] (YCbCr matrix)
 *        & bumps seed -> videocodecd returns CVPixelBuffer backed by same IOSurface
 *        to CoreAnimation / Metal (NV12 dual-plane texture import).
 */
#ifndef HAKIOS_IRIS_MINISURF_BRIDGE_H
#define HAKIOS_IRIS_MINISURF_BRIDGE_H

#include "iris_hfi_gen2_proto.h"
#include "iris_hw_pebble.h"
#include <stdbool.h>
#include <stdint.h>

/* -------------------------------------------------------------------------
 * 1. CoreVideo / IOSurface FourCCs & MiniIOSurface Constants
 * ------------------------------------------------------------------------- */
#define IRIS_FOURCC(a, b, c, d) \
	(((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
	 ((uint32_t)(uint8_t)(c) << 8)  | ((uint32_t)(uint8_t)(d)))

#define IRIS_PIXFMT_420V                IRIS_FOURCC('4', '2', '0', 'v') /* NV12 video/limited */
#define IRIS_PIXFMT_420F                IRIS_FOURCC('4', '2', '0', 'f') /* NV12 full range */
#define IRIS_PIXFMT_X420                IRIS_FOURCC('x', '4', '2', '0') /* P010 video/limited */
#define IRIS_PIXFMT_XF20                IRIS_FOURCC('x', 'f', '2', '0') /* P010 full range */

/* Mirrors MiniIOSurface.h / MiniIOSurface.cpp */
#define IRIS_MINISURF_ROW_ALIGN         64u
#define IRIS_MINISURF_MAX_DIM           16384u
#define IRIS_MINISURF_SHARED_ATTACH_OFF 0x34u
#define IRIS_MINISURF_YCBCR_MATRIX_OFF  0x3au  /* MINISURF_ATTACHMENT_YCBCR_MATRIX */
#define IRIS_MINISURF_PRIMARIES_OFF     0x34u
#define IRIS_MINISURF_TRANSFER_OFF      0x36u

/* H.273 / CoreVideo YCbCr Matrix Attachment codes (iOS 27 bulk attachments) */
#define IRIS_CV_MATRIX_UNKNOWN          0u
#define IRIS_CV_MATRIX_ITU_R_709_2      1u
#define IRIS_CV_MATRIX_ITU_R_601_4      2u
#define IRIS_CV_MATRIX_ITU_R_2020       4u

/* -------------------------------------------------------------------------
 * 2. videocodecd / VideoToolbox IOUserClient Selector Contract
 * ------------------------------------------------------------------------- */
enum iris_vidc_uc_selector {
	kVidcMethodOpenSession     = 0,  /* in: codec, width, height, flags; out: session_id */
	kVidcMethodConfigure       = 1,  /* in: profile, level, color_info, bit_depth */
	kVidcMethodSubmitBitstream = 2,  /* in: bitstream VA/IOVA, size, pts, eos/config flags */
	kVidcMethodBindSurface     = 3,  /* in: IOSurface sid (NV12 '420v'/'420f') -> cb-ns-pxl */
	kVidcMethodAcquireFrame    = 4,  /* out: sid, pts, crop, matrix, keyframe/corrupt flags */
	kVidcMethodFlush           = 5,  /* seek/discard in-flight buffers */
	kVidcMethodDrain           = 6,  /* EOS drain keeping decoded output frames */
	kVidcMethodCloseSession    = 7,  /* release SMMU mappings & close HFI session */
};

/* -------------------------------------------------------------------------
 * 3. Portable NV12 MiniIOSurface Descriptor (mirrors minisurf_plane geometry)
 * ------------------------------------------------------------------------- */
struct iris_nv12_surface_desc {
	uint32_t sid;
	uint32_t pixel_format;      /* IRIS_PIXFMT_420V or IRIS_PIXFMT_420F */
	uint32_t width;
	uint32_t height;
	uint32_t plane_count;       /* Must be 2 for NV12 */
	uint32_t y_offset;
	uint32_t y_stride;
	uint32_t y_size;
	uint32_t uv_offset;
	uint32_t uv_stride;
	uint32_t uv_size;
	uint32_t alloc_size;
	uint64_t pxl_iova;          /* Mapped in SMMU cb-ns-pxl (SID 0x1543) */
	bool     client_read_only;  /* MiniIOSurface::clientReadOnly */
	bool     is_compressed;     /* minisurf_plane.compression != 0 */
	bool     is_secure;         /* Rejected cleanly in EL1 */
};

static inline uint32_t
iris_nv12_calc_stride(uint32_t width)
{
	uint32_t s = iris_align_up_u32(width, IRIS_NV12_STRIDE_ALIGN);
	if (s < IRIS_MINISURF_ROW_ALIGN)
		return 0u;
	return s;
}

static inline uint32_t
iris_nv12_calc_alloc_size(uint32_t width, uint32_t height, uint32_t *out_y_stride, uint32_t *out_y_size)
{
	if (width < IRIS_MIN_WIDTH || width > IRIS_MAX_WIDTH ||
	    height < IRIS_MIN_HEIGHT || height > IRIS_MAX_HEIGHT)
		return 0u;

	uint32_t stride = iris_nv12_calc_stride(width);
	uint32_t y_scanlines = iris_align_up_u32(height, IRIS_NV12_SCANLINE_ALIGN);
	/* Verified in msm_video.ko video_buffer_size (0x327e4..0x32920):
	 * VPU40/VPU50 aligns BOTH Y scanlines AND UV scanlines independently to 32 rows!
	 * Previously ((y_scanlines + 1) / 2) yielded 240 rows for 480p and 368 rows for 720p
	 * instead of 256 and 384 rows, under-allocating by 2..5 pages -> cb-ns-pxl SMMU fault! */
	uint32_t uv_scanlines = iris_align_up_u32((height + 1u) / 2u, IRIS_NV12_SCANLINE_ALIGN);
	if (!stride || !y_scanlines || !uv_scanlines)
		return 0u;

	uint64_t y_bytes = (uint64_t)stride * y_scanlines;
	uint64_t uv_bytes = (uint64_t)stride * uv_scanlines;
	uint64_t total = y_bytes + uv_bytes;
	if (total > UINT32_MAX)
		return 0u;

	if (out_y_stride)
		*out_y_stride = stride;
	if (out_y_size)
		*out_y_size = (uint32_t)y_bytes;
	return iris_align_up_u32((uint32_t)total, IRIS_DMA_ALIGN_BYTES);
}

static inline int
iris_minisurf_validate_nv12(const struct iris_nv12_surface_desc *d,
                            uint32_t req_width,
                            uint32_t req_height)
{
	if (!d)
		return -IRIS_ERR_INVAL;
	if (d->is_secure)
		return -IRIS_ERR_SECURE_UNAVAILABLE;
	if (d->client_read_only)
		return -IRIS_ERR_INVAL;
	if (d->is_compressed)
		return -IRIS_ERR_UNSUPPORTED;
	if (d->pixel_format != IRIS_PIXFMT_420V && d->pixel_format != IRIS_PIXFMT_420F)
		return -IRIS_ERR_UNSUPPORTED;
	if (d->plane_count != 2u)
		return -IRIS_ERR_INVAL;
	if (d->width < req_width || d->height < req_height ||
	    d->width > IRIS_MAX_WIDTH || d->height > IRIS_MAX_HEIGHT)
		return -IRIS_ERR_INVAL;

	/* Check alignment against Iris VPU40/VPU50 linear NV12 hardware requirements:
	 * 128-byte stride alignment, 32-row Y scanline alignment, 32-row UV scanline alignment,
	 * and 4096-byte total DMA buffer alignment. */
	if (d->y_stride < d->width || (d->y_stride % IRIS_NV12_STRIDE_ALIGN) != 0u)
		return -IRIS_ERR_INVAL;
	if (d->uv_stride < d->width || (d->uv_stride % IRIS_NV12_STRIDE_ALIGN) != 0u)
		return -IRIS_ERR_INVAL;

	uint32_t y_scan = iris_align_up_u32(d->height, IRIS_NV12_SCANLINE_ALIGN);
	uint32_t uv_scan = iris_align_up_u32((d->height + 1u) / 2u, IRIS_NV12_SCANLINE_ALIGN);
	if (!y_scan || !uv_scan)
		return -IRIS_ERR_INVAL;

	uint64_t y_min = (uint64_t)d->y_stride * y_scan;
	uint64_t uv_min = (uint64_t)d->uv_stride * uv_scan;
	if (d->y_size < y_min || d->uv_size < uv_min)
		return -IRIS_ERR_INVAL;

	/* Verify no integer overflow and no plane overlap */
	uint64_t y_end = (uint64_t)d->y_offset + d->y_size;
	uint64_t uv_end = (uint64_t)d->uv_offset + d->uv_size;
	if (y_end > d->alloc_size || uv_end > d->alloc_size)
		return -IRIS_ERR_INVAL;
	if (d->uv_offset < y_end && d->y_offset < uv_end)
		return -IRIS_ERR_INVAL;

	/* Verify cb-ns-pxl IOVA lies inside non-reserved DT partition & 4 KiB DMA aligned */
	if (d->alloc_size == 0u ||
	    (d->alloc_size & (IRIS_DMA_ALIGN_BYTES - 1u)) != 0u ||
	    d->alloc_size > IRIS_CB_NS_PXL_IOVA_LIMIT ||
	    d->pxl_iova < IRIS_CB_NS_PXL_IOVA_BASE ||
	    d->pxl_iova > IRIS_CB_NS_PXL_IOVA_LIMIT - d->alloc_size ||
	    (d->pxl_iova & (IRIS_DMA_ALIGN_BYTES - 1u)) != 0u)
		return -IRIS_ERR_INVAL;

	return IRIS_OK;
}

/* Map H.273 / HFI color matrix into MiniIOSurface bulk attachment byte [0x3a]. */
static inline uint8_t
iris_hfi_color_to_minisurf_matrix(const struct iris_hfi_color_info *ci)
{
	if (!ci)
		return IRIS_CV_MATRIX_UNKNOWN;
	switch (ci->matrix) {
	case 1u:  return IRIS_CV_MATRIX_ITU_R_709_2;
	case 5u:
	case 6u:  return IRIS_CV_MATRIX_ITU_R_601_4;
	case 9u:
	case 10u: return IRIS_CV_MATRIX_ITU_R_2020;
	default:  return IRIS_CV_MATRIX_UNKNOWN;
	}
}

/* Populate minisurf_shared bulk attachment bytes (132B slice at offset 0x34). */
static inline void
iris_minisurf_apply_color_attachments(uint8_t *shared_page,
                                      uint32_t shared_page_bytes,
                                      const struct iris_hfi_color_info *ci)
{
	if (!shared_page || shared_page_bytes < 0x100u || !ci)
		return;
	shared_page[IRIS_MINISURF_PRIMARIES_OFF] = (uint8_t)(ci->primaries & 0xffu);
	shared_page[IRIS_MINISURF_TRANSFER_OFF]  = (uint8_t)(ci->transfer & 0xffu);
	shared_page[IRIS_MINISURF_YCBCR_MATRIX_OFF] = iris_hfi_color_to_minisurf_matrix(ci);
}

#endif /* HAKIOS_IRIS_MINISURF_BRIDGE_H */
