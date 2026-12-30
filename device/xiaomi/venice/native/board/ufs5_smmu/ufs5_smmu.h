// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * SM8950 apps-smmu@2e00000 (Arm MMU-500 / qcom,qsmmu-v500) diagnostic
 * and non-destructive SID 0x60 bypass verification.
 */
#ifndef HAKIOS_UFS5_SMMU_H
#define HAKIOS_UFS5_SMMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum ufs5_smmu_state {
	UFS5_SMMU_STATE_UNPROBED = 0,
	UFS5_SMMU_STATE_BYPASS_GLOBAL = 1,
	UFS5_SMMU_STATE_BYPASS_UNMATCHED = 2,
	UFS5_SMMU_STATE_BYPASS_S2CR = 3,
	UFS5_SMMU_STATE_TRANSLATE = 4,
	UFS5_SMMU_STATE_FAULT_UNMATCHED = 5,
	UFS5_SMMU_STATE_FAULT_S2CR = 6,
	UFS5_SMMU_STATE_CONFLICT = 7,
	UFS5_SMMU_STATE_ERROR = 8,
};

struct ufs5_smmu_info {
	uint32_t scr0;
	uint32_t idr0;
	uint32_t idr1;
	uint32_t idr2;
	uint32_t idr7;
	uint32_t sgfsr;
	uint32_t sgfsynr1;
	uint32_t page_size;
	uint32_t global_pages;
	uint32_t num_smrs;
	uint32_t num_cbs;
	uint32_t handoff_smr_count;
	uint32_t matched_smr_count;
	uint32_t matched_idx;
	uint32_t matched_smr;
	uint32_t matched_s2cr;
	uint32_t free_smr_idx;
	uint32_t cb_idx;
	uint32_t cb_cbar;
	uint32_t cb_cba2r;
	uint32_t cb_sctlr;
	uint32_t cb_tcr;
	uint32_t cb_fsr;
	uint32_t cb_fsynr0;
	uint64_t cb_ttbr0;
	uint64_t cb_far;
	enum ufs5_smmu_state state;
};

struct ufs5_smmu_ctx {
	uintptr_t mmio_base;
	uint64_t phys_base;
	uint32_t mmio_size;
	uint16_t sid;
	bool probed;
	bool bypass_ready;
	bool modified;
	bool restored;
	uint32_t active_idx;
	uint32_t saved_smr;
	uint32_t saved_s2cr;
	struct ufs5_smmu_info info;
};

/*
 * Non-destructive read-only inspection of apps-smmu@2e00000 for SID 0x60.
 * Never modifies SMRs, S2CRs, SCR0, or fault registers.
 */
int ufs5_smmu_probe(struct ufs5_smmu_ctx *ctx, uintptr_t mmio_base);

/*
 * Verify SID 0x60 can pass DMA without fault, installing a temporary unused
 * SMR+S2CR bypass slot ONLY if SCR0.USFCFG=1 and an unused SMR exists.
 * Never modifies qcom,handoff-smrs (0x400/0x02) or any active SMR.
 */
int ufs5_smmu_prepare_bypass(struct ufs5_smmu_ctx *ctx, uintptr_t mmio_base);

/* Check global SGFSR/SGFSYNR1 and matched CB_FSR for DMA faults. */
int ufs5_smmu_check_faults(const struct ufs5_smmu_ctx *ctx, uint32_t *sgfsr_out,
    uint32_t *sgfsynr1_out, uint32_t *cb_fsr_out);

/* Non-destructive read of global + CB fault/address diagnostic registers. */
void ufs5_smmu_read_diag(const struct ufs5_smmu_ctx *ctx, uint32_t *sgfsr_out,
    uint32_t *sgfsynr1_out, uint32_t *cb_fsr_out, uint64_t *cb_far_out);

/* Restore any temporary SMR/S2CR changes back to pre-probe values. */
int ufs5_smmu_restore(struct ufs5_smmu_ctx *ctx);

const char *ufs5_smmu_state_name(enum ufs5_smmu_state state);

#endif /* HAKIOS_UFS5_SMMU_H */
