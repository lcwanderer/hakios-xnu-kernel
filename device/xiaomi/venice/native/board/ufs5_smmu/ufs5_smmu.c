// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "ufs5_smmu.h"
#include "ufs5_mmio.h"
#include "ufs5_regs.h"

#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

static void
smmu_zero(void *dst, size_t n)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;

	for (size_t i = 0; i < n; i++) {
		p[i] = 0;
	}
}

static inline uint32_t
smmu_rd(const struct ufs5_smmu_ctx *ctx, uint32_t off)
{
	return ufs5_mmio_rd32(ctx->mmio_base, ctx->phys_base, off);
}

static inline void
smmu_wr(const struct ufs5_smmu_ctx *ctx, uint32_t off, uint32_t val)
{
	ufs5_mmio_wr32(ctx->mmio_base, ctx->phys_base, off, val);
}

const char *
ufs5_smmu_state_name(enum ufs5_smmu_state state)
{
	switch (state) {
	case UFS5_SMMU_STATE_UNPROBED:
		return "unprobed";
	case UFS5_SMMU_STATE_BYPASS_GLOBAL:
		return "bypass-global";
	case UFS5_SMMU_STATE_BYPASS_UNMATCHED:
		return "bypass-unmatched";
	case UFS5_SMMU_STATE_BYPASS_S2CR:
		return "bypass-s2cr";
	case UFS5_SMMU_STATE_TRANSLATE:
		return "translate";
	case UFS5_SMMU_STATE_FAULT_UNMATCHED:
		return "fault-unmatched";
	case UFS5_SMMU_STATE_FAULT_S2CR:
		return "fault-s2cr";
	case UFS5_SMMU_STATE_CONFLICT:
		return "conflict";
	case UFS5_SMMU_STATE_ERROR:
		return "error";
	default:
		return "unknown";
	}
}

int
ufs5_smmu_probe(struct ufs5_smmu_ctx *ctx, uintptr_t mmio_base)
{
	struct ufs5_smmu_info *info;
	uint32_t stream_bits_mask;

	if (ctx == NULL) {
		return -EINVAL;
	}
	smmu_zero(ctx, sizeof(*ctx));
	ctx->mmio_base = mmio_base;
	ctx->phys_base = UFS5_SMMU_PHYS;
	ctx->mmio_size = UFS5_SMMU_MMIO_SIZE;
	ctx->sid = UFS5_UFS_SID;
	info = &ctx->info;
	info->matched_idx = UINT32_MAX;
	info->free_smr_idx = UINT32_MAX;
	info->cb_idx = UINT32_MAX;

#ifndef UFS5_HOST_TEST
	if (mmio_base == 0) {
		info->state = UFS5_SMMU_STATE_ERROR;
		return -ENXIO;
	}
#endif

	info->scr0 = smmu_rd(ctx, UFS5_SMMU_SCR0);
	info->idr0 = smmu_rd(ctx, UFS5_SMMU_IDR0);
	info->idr1 = smmu_rd(ctx, UFS5_SMMU_IDR1);
	info->idr2 = smmu_rd(ctx, UFS5_SMMU_IDR2);
	info->idr7 = smmu_rd(ctx, UFS5_SMMU_IDR7);
	info->sgfsr = smmu_rd(ctx, UFS5_SMMU_SGFSR);
	info->sgfsynr1 = smmu_rd(ctx, UFS5_SMMU_SGFSYNR1);

	info->page_size = (info->idr1 >> 31) ? 0x10000u : 0x1000u;
	info->global_pages = 2u << ((info->idr1 >> 28) & 7u);
	info->num_smrs = info->idr0 & 0xffu;
	info->num_cbs = info->idr1 & 0xffu;

	if (info->num_smrs > 256u ||
	    (uint64_t)info->global_pages * (uint64_t)info->page_size * 2ULL > ctx->mmio_size ||
	    (uint64_t)info->global_pages * (uint64_t)info->page_size +
	    (uint64_t)info->num_cbs * (uint64_t)info->page_size > ctx->mmio_size) {
		info->state = UFS5_SMMU_STATE_ERROR;
		return -EIO;
	}

	stream_bits_mask = (info->scr0 & UFS5_SMMU_SCR0_EXIDENABLE) ? 0xffffu : 0x7fffu;

	for (uint32_t n = 0; n < info->num_smrs && UFS5_SMMU_SMR(n) < 0xc00u; n++) {
		uint32_t smr = smmu_rd(ctx, UFS5_SMMU_SMR(n));
		uint32_t s2cr = smmu_rd(ctx, UFS5_SMMU_S2CR(n));

		if ((smr & UFS5_SMMU_SMR_VALID) == 0) {
			if (info->free_smr_idx == UINT32_MAX) {
				info->free_smr_idx = n;
			}
			continue;
		}
		uint32_t stream = smr & stream_bits_mask;
		uint32_t mask = (smr >> 16) & stream_bits_mask;

		if (((stream ^ UFS5_SMMU_HANDOFF_SMR_ID) & ~mask) == 0) {
			info->handoff_smr_count++;
		}
		if (((stream ^ ctx->sid) & ~mask) == 0) {
			info->matched_smr_count++;
			if (info->matched_smr_count == 1u) {
				info->matched_idx = n;
				info->matched_smr = smr;
				info->matched_s2cr = s2cr;
			}
		}
	}

	if (info->matched_smr_count > 1u) {
		info->state = UFS5_SMMU_STATE_CONFLICT;
		ctx->probed = true;
		return 0;
	}

	if (info->matched_smr_count == 1u) {
		uint32_t s2cr_type = (info->matched_s2cr & UFS5_SMMU_S2CR_TYPE_MASK) >> UFS5_SMMU_S2CR_TYPE_SHIFT;

		if (s2cr_type == UFS5_SMMU_S2CR_TYPE_BYPASS) {
			info->state = UFS5_SMMU_STATE_BYPASS_S2CR;
		} else if (s2cr_type == UFS5_SMMU_S2CR_TYPE_FAULT) {
			info->state = UFS5_SMMU_STATE_FAULT_S2CR;
		} else if (s2cr_type == UFS5_SMMU_S2CR_TYPE_TRANS) {
			uint32_t cb = info->matched_s2cr & 0xffu;

			info->cb_idx = cb;
			if (cb < info->num_cbs) {
				uint32_t cb_off = (info->global_pages + cb) * info->page_size;
				uint32_t lo, hi;

				info->cb_cbar = smmu_rd(ctx, info->page_size + UFS5_SMMU_CBAR(cb));
				info->cb_cba2r = smmu_rd(ctx, info->page_size + UFS5_SMMU_CBA2R(cb));
				info->cb_sctlr = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_SCTLR);
				info->cb_tcr = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_TCR);
				lo = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_TTBR0_LO);
				hi = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_TTBR0_HI);
				info->cb_ttbr0 = ((uint64_t)hi << 32) | lo;
				info->cb_fsr = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_FSR);
				lo = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_FAR_LO);
				hi = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_FAR_HI);
				info->cb_far = ((uint64_t)hi << 32) | lo;
				info->cb_fsynr0 = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_FSYNR0);
				if ((info->cb_sctlr & 1u) == 0u &&
				    ((info->cb_cbar >> 16) & 3u) != 2u) {
					info->state = UFS5_SMMU_STATE_BYPASS_S2CR;
				} else {
					info->state = UFS5_SMMU_STATE_TRANSLATE;
				}
			} else {
				info->state = UFS5_SMMU_STATE_TRANSLATE;
			}
		} else {
			info->state = UFS5_SMMU_STATE_ERROR;
		}
		ctx->probed = true;
		return 0;
	}

	/* No SMR matched SID 0x60 */
	if ((info->scr0 & UFS5_SMMU_SCR0_CLIENTPD) != 0) {
		info->state = UFS5_SMMU_STATE_BYPASS_GLOBAL;
	} else if ((info->scr0 & UFS5_SMMU_SCR0_USFCFG) == 0) {
		info->state = UFS5_SMMU_STATE_BYPASS_UNMATCHED;
	} else {
		info->state = UFS5_SMMU_STATE_FAULT_UNMATCHED;
	}
	ctx->probed = true;
	return 0;
}

int
ufs5_smmu_prepare_bypass(struct ufs5_smmu_ctx *ctx, uintptr_t mmio_base)
{
	uint32_t idx, want_s2cr, want_smr, got_s2cr, got_smr;
	int rc;

	rc = ufs5_smmu_probe(ctx, mmio_base);
	if (rc != 0) {
		return rc;
	}

	switch (ctx->info.state) {
	case UFS5_SMMU_STATE_BYPASS_GLOBAL:
	case UFS5_SMMU_STATE_BYPASS_UNMATCHED:
	case UFS5_SMMU_STATE_BYPASS_S2CR:
		ctx->bypass_ready = true;
		ctx->modified = false;
		return 0;

	case UFS5_SMMU_STATE_FAULT_UNMATCHED:
		break;

	case UFS5_SMMU_STATE_TRANSLATE:
		return -ENOTSUP;
	case UFS5_SMMU_STATE_FAULT_S2CR:
		return -EACCES;
	case UFS5_SMMU_STATE_CONFLICT:
		return -EEXIST;
	case UFS5_SMMU_STATE_ERROR:
	case UFS5_SMMU_STATE_UNPROBED:
	default:
		return -EPERM;
	}

	/* SCR0.USFCFG=1 with no matching SMR: attempt temporary bypass in an unused SMR slot. */
	idx = ctx->info.free_smr_idx;
	if (idx == UINT32_MAX || idx >= ctx->info.num_smrs) {
		return -ENOSPC;
	}

	ctx->active_idx = idx;
	ctx->saved_smr = smmu_rd(ctx, UFS5_SMMU_SMR(idx));
	ctx->saved_s2cr = smmu_rd(ctx, UFS5_SMMU_S2CR(idx));
	if ((ctx->saved_smr & UFS5_SMMU_SMR_VALID) != 0) {
		return -EBUSY;
	}

	want_s2cr = (UFS5_SMMU_S2CR_TYPE_BYPASS << UFS5_SMMU_S2CR_TYPE_SHIFT);
	want_smr = UFS5_SMMU_SMR_VALID | (uint32_t)ctx->sid;

	smmu_wr(ctx, UFS5_SMMU_S2CR(idx), want_s2cr);
	smmu_wr(ctx, UFS5_SMMU_SMR(idx), want_smr);

	got_s2cr = smmu_rd(ctx, UFS5_SMMU_S2CR(idx));
	got_smr = smmu_rd(ctx, UFS5_SMMU_SMR(idx));
	if (got_smr != want_smr ||
	    (got_s2cr & UFS5_SMMU_S2CR_TYPE_MASK) != want_s2cr) {
		/* Hypervisor rejected bypass or masked S2CR: restore cleanly and refuse. */
		smmu_wr(ctx, UFS5_SMMU_SMR(idx), ctx->saved_smr);
		smmu_wr(ctx, UFS5_SMMU_S2CR(idx), ctx->saved_s2cr);
		return -EACCES;
	}

	ctx->modified = true;
	ctx->bypass_ready = true;
	ctx->restored = false;
	ctx->info.matched_idx = idx;
	ctx->info.matched_smr = got_smr;
	ctx->info.matched_s2cr = got_s2cr;
	ctx->info.matched_smr_count = 1u;
	ctx->info.state = UFS5_SMMU_STATE_BYPASS_S2CR;
	return 0;
}

void
ufs5_smmu_read_diag(const struct ufs5_smmu_ctx *ctx, uint32_t *sgfsr_out,
    uint32_t *sgfsynr1_out, uint32_t *cb_fsr_out, uint64_t *cb_far_out)
{
	uint32_t sgfsr = 0u, sgfsynr1 = 0u, cb_fsr = 0u;
	uint64_t cb_far = 0u;

	if (ctx != NULL && ctx->probed) {
		sgfsr = smmu_rd(ctx, UFS5_SMMU_SGFSR);
		sgfsynr1 = smmu_rd(ctx, UFS5_SMMU_SGFSYNR1);
		if ((ctx->info.state == UFS5_SMMU_STATE_TRANSLATE ||
		     (ctx->info.state == UFS5_SMMU_STATE_BYPASS_S2CR &&
		      (ctx->info.matched_s2cr & UFS5_SMMU_S2CR_TYPE_MASK) == 0u)) &&
		    ctx->info.cb_idx < ctx->info.num_cbs) {
			uint32_t cb_off = (ctx->info.global_pages + ctx->info.cb_idx) * ctx->info.page_size;
			uint32_t far_lo, far_hi;

			cb_fsr = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_FSR);
			far_lo = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_FAR_LO);
			far_hi = smmu_rd(ctx, cb_off + UFS5_SMMU_CB_FAR_HI);
			cb_far = ((uint64_t)far_hi << 32) | far_lo;
		}
	}
	if (sgfsr_out != NULL) {
		*sgfsr_out = sgfsr;
	}
	if (sgfsynr1_out != NULL) {
		*sgfsynr1_out = sgfsynr1;
	}
	if (cb_fsr_out != NULL) {
		*cb_fsr_out = cb_fsr;
	}
	if (cb_far_out != NULL) {
		*cb_far_out = cb_far;
	}
}

int
ufs5_smmu_check_faults(const struct ufs5_smmu_ctx *ctx, uint32_t *sgfsr_out,
    uint32_t *sgfsynr1_out, uint32_t *cb_fsr_out)
{
	uint32_t sgfsr = 0u, sgfsynr1 = 0u, cb_fsr = 0u;

	if (ctx == NULL || !ctx->probed) {
		return -EINVAL;
	}
	ufs5_smmu_read_diag(ctx, &sgfsr, &sgfsynr1, &cb_fsr, NULL);
	if (sgfsr_out != NULL) {
		*sgfsr_out = sgfsr;
	}
	if (sgfsynr1_out != NULL) {
		*sgfsynr1_out = sgfsynr1;
	}
	if (cb_fsr_out != NULL) {
		*cb_fsr_out = cb_fsr;
	}
	if (sgfsr != 0 && (sgfsynr1 & 0xffffu) == ctx->sid) {
		return -EIO;
	}
	if ((cb_fsr & 0xc00001feu) != 0) {
		return -EIO;
	}
	return 0;
}

int
ufs5_smmu_restore(struct ufs5_smmu_ctx *ctx)
{
	uint32_t got_smr, got_s2cr;

	if (ctx == NULL) {
		return -EINVAL;
	}
	if (!ctx->modified) {
		ctx->bypass_ready = false;
		ctx->restored = true;
		return 0;
	}
	smmu_wr(ctx, UFS5_SMMU_SMR(ctx->active_idx), ctx->saved_smr);
	smmu_wr(ctx, UFS5_SMMU_S2CR(ctx->active_idx), ctx->saved_s2cr);
	got_smr = smmu_rd(ctx, UFS5_SMMU_SMR(ctx->active_idx));
	got_s2cr = smmu_rd(ctx, UFS5_SMMU_S2CR(ctx->active_idx));
	ctx->bypass_ready = false;
	if (got_smr != ctx->saved_smr || got_s2cr != ctx->saved_s2cr) {
		return -EIO;
	}
	ctx->modified = false;
	ctx->restored = true;
	return 0;
}
