/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure C SM8950 ("venice", Xiaomi 18 M261DB) Phase 1 read-only USB probe core.
 *
 * Strictly read-only & Hypervisor-safe:
 *   - Shared by kernel driver (src/usb_venice.c) and host unit tests (test/).
 *   - Zero XNU-only headers, zero floating-point, zero dynamic allocations.
 *   - Inspects ONLY non-TZ hardware windows:
 *       * TCSRCC usb2/usb3 clkref enable bits (0x03b13058, 0x03b13048)
 *       * GCC USB30 GDSC + USB CBCRs (0x00139004..0x00139094)
 *       * apps_smmu@2e00000 global SCR0/IDR0/IDR1 + SMR/S2CR SID 0x40 scan
 *       * SPMI1 PMIC arbiter (core 0x0c400000, chnl_map 0x0c403000,
 *         spmi1 chnl_owner 0x0c43b000, obsrvr 0x0c4c0000) reading PMIH010X@7
 *         eusb2-repeater@fd00 registers (0xfd04, 0xfd05, 0xfd46, 0xfde8, 0xfded)
 *       * dwc3@a600000 (0x0d93c) ONLY when gdsc PWR_ON=1 & master/cfg CLK_OFF=0
 *   - NEVER maps or touches TZ-guarded eud@fe0000 / 0x00fe2000 or SPMI chnls.
 */
#ifndef _VENICE_USB_PROBE_CORE_H
#define _VENICE_USB_PROBE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if !defined(KERNEL) || defined(HAKIOS_MMIO_TEST)
#include <stdio.h>
#endif

/* ---- Physical windows (verified from android.fdt & vendor .ko disassembly) ---- */

#define VUSB_TCSRCC_BASE_PHYS           UINT64_C(0x03b13040)
#define VUSB_TCSRCC_SIZE                UINT32_C(0x00000050)
#define VUSB_TCSR_USB3_CLKREF_PHYS      UINT64_C(0x03b13048) /* +0x08 */
#define VUSB_TCSR_USB2_CLKREF_PHYS      UINT64_C(0x03b13058) /* +0x18 */

#define VUSB_GCC_USB_BASE_PHYS          UINT64_C(0x00139000)
#define VUSB_GCC_USB_SIZE               UINT32_C(0x00001000)
#define VUSB_GCC_USB30_PRIM_BCR_PHYS    UINT64_C(0x00139000)
#define VUSB_GCC_USB30_PRIM_GDSC_PHYS   UINT64_C(0x00139004)
#define VUSB_GCC_MASTER_CBCR_PHYS       UINT64_C(0x00139018)
#define VUSB_GCC_SLEEP_CBCR_PHYS        UINT64_C(0x00139028)
#define VUSB_GCC_UTMI_CBCR_PHYS         UINT64_C(0x0013902c)
#define VUSB_GCC_MASTER_CMD_RCGR_PHYS   UINT64_C(0x00139034)
#define VUSB_GCC_MASTER_CFG_RCGR_PHYS   UINT64_C(0x00139038)
#define VUSB_GCC_UTMI_CMD_RCGR_PHYS     UINT64_C(0x0013904c)
#define VUSB_GCC_AUX_CBCR_PHYS          UINT64_C(0x00139068)
#define VUSB_GCC_COM_AUX_CBCR_PHYS      UINT64_C(0x0013906c)
#define VUSB_GCC_PIPE_CBCR_PHYS         UINT64_C(0x00139070)
#define VUSB_GCC_AUX_CMD_RCGR_PHYS      UINT64_C(0x00139078)
#define VUSB_GCC_CFG_NOC_CBCR_PHYS      UINT64_C(0x00139090)
#define VUSB_GCC_AGGR_AXI_CBCR_PHYS     UINT64_C(0x00139094)

#define VUSB_GCC_MASTER_CFG_200MHZ      UINT32_C(0x00000105) /* GPLL0_OUT_MAIN (src=1, pre_div=5 -> 200 MHz) */
#define VUSB_GCC_GDSC_SW_COLLAPSE       UINT32_C(0x00000001)
#define VUSB_GCC_RCGR_UPDATE            UINT32_C(0x00000001)
#define VUSB_GCC_CBCR_CLK_ENABLE        UINT32_C(0x00000001)
#define VUSB_GCC_PWR_ON_BIT             (UINT32_C(1) << 31)
#define VUSB_GCC_CLK_OFF_BIT            (UINT32_C(1) << 31)

/* SM8950 RPMh command database & APSS RSC sequencer (matches bt_uart_v16 / venice_touch_v54) */
#define VUSB_CMD_DB_PHYS                UINT64_C(0x81c60000)
#define VUSB_CMD_DB_SIZE                UINT32_C(0x00020000)
#define VUSB_RPMH_RSC_PHYS              UINT64_C(0x18920000)
#define VUSB_RPMH_RSC_SIZE              UINT32_C(0x00010000)
#define VUSB_RPMH_TCS_OFF               UINT32_C(0x00000d00)

#define VUSB_SMMU_BASE_PHYS             UINT64_C(0x02e00000)
#define VUSB_SMMU_GLOBAL_SIZE           UINT32_C(0x00004000)
#define VUSB_SMMU_MAX_SIZE              UINT32_C(0x00100000)
#define VUSB_SMMU_SCR0                  UINT32_C(0x0000)
#define VUSB_SMMU_IDR0                  UINT32_C(0x0020)
#define VUSB_SMMU_IDR1                  UINT32_C(0x0024)
#define VUSB_SMMU_SMR(n)                (UINT32_C(0x0800) + 4u * (uint32_t)(n))
#define VUSB_SMMU_S2CR(n)               (UINT32_C(0x0c00) + 4u * (uint32_t)(n))
#define VUSB_SMMU_CBAR(n)               (4u * (uint32_t)(n))
#define VUSB_SMMU_CBA2R(n)              (UINT32_C(0x0800) + 4u * (uint32_t)(n))
#define VUSB_SMMU_CB_SCTLR              UINT32_C(0x0000)
#define VUSB_SMMU_CB_TCR2               UINT32_C(0x0010)
#define VUSB_SMMU_CB_TTBR0_LO           UINT32_C(0x0020)
#define VUSB_SMMU_CB_TTBR0_HI           UINT32_C(0x0024)
#define VUSB_SMMU_CB_TTBR1_LO           UINT32_C(0x0028)
#define VUSB_SMMU_CB_TTBR1_HI           UINT32_C(0x002c)
#define VUSB_SMMU_CB_TCR                UINT32_C(0x0030)
#define VUSB_SMMU_CB_MAIR0              UINT32_C(0x0038)
#define VUSB_SMMU_CB_FSR                UINT32_C(0x0058)
#define VUSB_SMMU_CB_FAR_LO             UINT32_C(0x0060)
#define VUSB_SMMU_CB_FAR_HI             UINT32_C(0x0064)
#define VUSB_SMMU_CBAR_BYPASS_S1        UINT32_C(0x0001f000)
#define VUSB_SMMU_CBA2R_VA64            UINT32_C(0x00000001)
#define VUSB_SMMU_CB_SCTLR_BYPASS       UINT32_C(0x000000e0)
#define VUSB_SMMU_SMR_VALID             (UINT32_C(1) << 31)
/* SM8950 apps_smmu@15000000 IDR0=0x4d017e8c exposes 140 SMRs (SMR[139]=0xa2c < 0xc00, S2CR[139]=0xe2c < 0x1000). */
#define VUSB_SMMU_MAX_SMRS              UINT32_C(140)
#define VUSB_USB_SID                    UINT32_C(0x40)

#define VUSB_SPMI_CORE_PHYS             UINT64_C(0x0c400000)
#define VUSB_SPMI_CORE_SIZE             UINT32_C(0x00001000)
#define VUSB_SPMI_CHNL_MAP_PHYS         UINT64_C(0x0c403000)
#define VUSB_SPMI_CHNL_MAP_SIZE         UINT32_C(0x00008000)
#define VUSB_SPMI1_CHNL_OWNER_PHYS      UINT64_C(0x0c43b000)
#define VUSB_SPMI1_CHNL_OWNER_SIZE      UINT32_C(0x00008000)
#define VUSB_SPMI_OBSRVR_PHYS           UINT64_C(0x0c4c0000)
#define VUSB_SPMI_CHNLS_PHYS            UINT64_C(0x0c900000) /* Write window: NEVER touch in Phase 1 */
#define VUSB_SPMI_CHNLS_SIZE            UINT32_C(0x00400000)

#define VUSB_SPMI_ARB_VERSION           UINT32_C(0x0000)
#define VUSB_SPMI_BUS0_FEATURES         UINT32_C(0x0004)
#define VUSB_SPMI_BUS1_FEATURES         UINT32_C(0x0008)
#define VUSB_SPMI_MAX_APIDS             UINT32_C(8192)
#define VUSB_SPMI_V8_OBSRVR_STRIDE      UINT32_C(0x0020)
#define VUSB_SPMI_CMD_REG               UINT32_C(0x0000)
#define VUSB_SPMI_STATUS_REG            UINT32_C(0x0008)
#define VUSB_SPMI_OBSRVR_DATA0          UINT32_C(0x0018)
#define VUSB_SPMI_CMD_EXT_READL         (UINT32_C(1) << 27)
#define VUSB_SPMI_STATUS_DONE           UINT32_C(0x01)
#define VUSB_SPMI_STATUS_ERR_MASK       UINT32_C(0x0e)     /* FAILURE | DENIED | DROPPED */
#define VUSB_SPMI_TIMEOUT_NS            UINT64_C(2000000)  /* 2 ms bounded wait */
#define VUSB_SPMI_MAX_POLL_ITERS        UINT32_C(200000)

#define VUSB_REPEATER_SID               UINT32_C(0x07)
#define VUSB_REPEATER_PERIPH            UINT32_C(0xfd)
#define VUSB_REPEATER_PPID              ((VUSB_REPEATER_SID << 8) | VUSB_REPEATER_PERIPH) /* 0x07fd */
#define VUSB_REPEATER_EE                UINT32_C(0)
#define VUSB_REPEATER_REG_REVISION1     UINT8_C(0x04)
#define VUSB_REPEATER_REG_TYPE          UINT8_C(0x05)
#define VUSB_REPEATER_REG_EN_CTL1       UINT8_C(0x46)
#define VUSB_REPEATER_REG_TUNE_E8       UINT8_C(0xe8)
#define VUSB_REPEATER_REG_TUNE_ED       UINT8_C(0xed)

#define VUSB_DWC3_BASE_PHYS             UINT64_C(0x0a600000)
#define VUSB_DWC3_SIZE                  UINT32_C(0x0000d93c)
#define VUSB_DWC3_GCTL                  UINT32_C(0xc110)
#define VUSB_DWC3_GSTS                  UINT32_C(0xc118)
#define VUSB_DWC3_GSNPSID               UINT32_C(0xc120)
#define VUSB_DWC3_DCTL                  UINT32_C(0xc704)
#define VUSB_DWC3_DSTS                  UINT32_C(0xc70c)

/* TZ-guarded EUD window: strictly forbidden in Phase 1 */
#define VUSB_EUD_BASE_PHYS              UINT64_C(0x00fe0000)
#define VUSB_EUD_END_PHYS               UINT64_C(0x00fe3000)

struct vusb_probe_ops {
	void *ctx;
	uintptr_t (*map)(void *ctx, uint64_t phys, uint32_t size);
	void (*unmap)(void *ctx, uintptr_t va, uint32_t size);
	uint32_t (*rd32)(void *ctx, uintptr_t va);
	void (*wr32)(void *ctx, uintptr_t va, uint32_t val);
	void (*spmi_lock)(void *ctx);
	void (*spmi_unlock)(void *ctx);
	uint64_t (*now_ns)(void *ctx);
	void (*log)(void *ctx, const char *line);
};

struct vusb_probe_result {
	bool tcsr_mapped;
	uint32_t tcsr_usb2_ref;
	uint32_t tcsr_usb3_ref;

	bool gcc_mapped;
	uint32_t gcc_gdsc;
	uint32_t gcc_master;
	uint32_t gcc_sleep;
	uint32_t gcc_utmi;
	uint32_t gcc_aux;
	uint32_t gcc_com_aux;
	uint32_t gcc_pipe;
	uint32_t gcc_cfg_noc;
	uint32_t gcc_aggr_axi;
	bool gdsc_pwr_on;
	bool clocks_unhalted;
	bool all_core_clocks_on;

	bool smmu_mapped;
	uint32_t smmu_scr0;
	uint32_t smmu_idr0;
	uint32_t smmu_idr1;
	uint32_t smmu_nsmrg;
	uint32_t smmu_valid_smrs;
	bool sid40_mapped;
	uint32_t sid40_slot;
	uint32_t sid40_smr;
	uint32_t sid40_s2cr;
	bool cb_probed;
	bool cb_bypass;
	uint32_t cb_idx;
	uint32_t cb_cbar;
	uint32_t cb_cba2r;
	uint32_t cb_sctlr;
	uint32_t cb_tcr;
	uint32_t cb_tcr2;
	uint32_t cb_mair0;
	uint32_t cb_fsr;
	uint64_t cb_ttbr0;
	uint64_t cb_far;

	bool spmi_mapped;
	uint32_t spmi_version;
	uint32_t spmi1_base_apid;
	uint32_t spmi1_count;
	int32_t repeater_apid;
	uint32_t repeater_owner;
	uint8_t rep_04;
	uint8_t rep_05;
	uint8_t rep_46;
	uint8_t rep_e8;
	uint8_t rep_ed;
	uint8_t rep_ok_mask;

	bool dwc3_probed;
	bool dwc3_skipped_clk_off;
	uint32_t dwc3_gsnpsid;
	uint32_t dwc3_gsts;
	uint32_t dwc3_gctl;
	uint32_t dwc3_dctl;
	uint32_t dwc3_dsts;
};

static inline bool
vusb_is_forbidden_phys(uint64_t phys, uint32_t size)
{
	uint64_t end = phys + (uint64_t)size;
	if (end < phys) {
		return true;
	}
	if (phys < VUSB_EUD_END_PHYS && end > VUSB_EUD_BASE_PHYS) {
		return true;
	}
	if (phys < VUSB_SPMI_CHNLS_PHYS + VUSB_SPMI_CHNLS_SIZE && end > VUSB_SPMI_CHNLS_PHYS) {
		return true;
	}
	return false;
}

static inline uintptr_t
vusb_map_safe(const struct vusb_probe_ops *ops, uint64_t phys, uint32_t size)
{
	if (!ops || !ops->map || size == 0u || vusb_is_forbidden_phys(phys, size)) {
		return 0u;
	}
	return ops->map(ops->ctx, phys, size);
}

static inline void
vusb_unmap_safe(const struct vusb_probe_ops *ops, uintptr_t va, uint32_t size)
{
	if (ops && ops->unmap && va != 0u && size != 0u) {
		ops->unmap(ops->ctx, va, size);
	}
}

static inline void
vusb_probe_tcsr_gcc(const struct vusb_probe_ops *ops, struct vusb_probe_result *out)
{
	char line[320];
	uintptr_t tcsr_va = vusb_map_safe(ops, VUSB_TCSRCC_BASE_PHYS, VUSB_TCSRCC_SIZE);
	if (tcsr_va != 0u) {
		out->tcsr_mapped = true;
		out->tcsr_usb3_ref = ops->rd32(ops->ctx, tcsr_va + (uintptr_t)(VUSB_TCSR_USB3_CLKREF_PHYS - VUSB_TCSRCC_BASE_PHYS));
		out->tcsr_usb2_ref = ops->rd32(ops->ctx, tcsr_va + (uintptr_t)(VUSB_TCSR_USB2_CLKREF_PHYS - VUSB_TCSRCC_BASE_PHYS));
		vusb_unmap_safe(ops, tcsr_va, VUSB_TCSRCC_SIZE);
	}

	uintptr_t gcc_va = vusb_map_safe(ops, VUSB_GCC_USB_BASE_PHYS, VUSB_GCC_USB_SIZE);
	if (gcc_va != 0u) {
		out->gcc_mapped = true;
		out->gcc_gdsc     = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_USB30_PRIM_GDSC_PHYS - VUSB_GCC_USB_BASE_PHYS));
		out->gcc_master   = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_MASTER_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
		out->gcc_sleep    = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_SLEEP_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
		out->gcc_utmi     = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_UTMI_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
		out->gcc_aux      = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_AUX_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
		out->gcc_com_aux  = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_COM_AUX_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
		out->gcc_pipe     = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_PIPE_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
		out->gcc_cfg_noc  = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_CFG_NOC_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
		out->gcc_aggr_axi = ops->rd32(ops->ctx, gcc_va + (uintptr_t)(VUSB_GCC_AGGR_AXI_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
		vusb_unmap_safe(ops, gcc_va, VUSB_GCC_USB_SIZE);

		out->gdsc_pwr_on = (out->gcc_gdsc & VUSB_GCC_PWR_ON_BIT) != 0u;
		out->clocks_unhalted =
		    ((out->gcc_master & VUSB_GCC_CLK_OFF_BIT) == 0u) &&
		    ((out->gcc_cfg_noc & VUSB_GCC_CLK_OFF_BIT) == 0u);
		out->all_core_clocks_on =
		    out->clocks_unhalted &&
		    ((out->gcc_aggr_axi & VUSB_GCC_CLK_OFF_BIT) == 0u) &&
		    ((out->gcc_sleep & VUSB_GCC_CLK_OFF_BIT) == 0u) &&
		    ((out->gcc_utmi & VUSB_GCC_CLK_OFF_BIT) == 0u) &&
		    ((out->gcc_aux & VUSB_GCC_CLK_OFF_BIT) == 0u) &&
		    ((out->gcc_com_aux & VUSB_GCC_CLK_OFF_BIT) == 0u);
	}

	if (ops->log) {
		snprintf(line, sizeof(line),
		    "VENICE-USB: tcsr usb2_ref=0x%08x usb3_ref=0x%08x (map=%u) gdsc=0x%08x(pwr_on=%u map=%u)\n",
		    out->tcsr_usb2_ref, out->tcsr_usb3_ref, out->tcsr_mapped ? 1u : 0u,
		    out->gcc_gdsc, out->gdsc_pwr_on ? 1u : 0u, out->gcc_mapped ? 1u : 0u);
		ops->log(ops->ctx, line);

		snprintf(line, sizeof(line),
		    "VENICE-USB: gcc master=0x%08x sleep=0x%08x utmi=0x%08x aux=0x%08x com_aux=0x%08x pipe=0x%08x cfg=0x%08x aggr=0x%08x\n",
		    out->gcc_master, out->gcc_sleep, out->gcc_utmi, out->gcc_aux,
		    out->gcc_com_aux, out->gcc_pipe, out->gcc_cfg_noc, out->gcc_aggr_axi);
		ops->log(ops->ctx, line);
	}
}

static inline void
vusb_probe_smmu(const struct vusb_probe_ops *ops, struct vusb_probe_result *out)
{
	char line[320];
	uintptr_t smmu_va = vusb_map_safe(ops, VUSB_SMMU_BASE_PHYS, VUSB_SMMU_GLOBAL_SIZE);
	if (smmu_va == 0u) {
		if (ops->log) {
			ops->log(ops->ctx, "VENICE-USB: smmu=map_fail\n");
		}
		return;
	}

	out->smmu_mapped = true;
	out->smmu_scr0 = ops->rd32(ops->ctx, smmu_va + VUSB_SMMU_SCR0);
	out->smmu_idr0 = ops->rd32(ops->ctx, smmu_va + VUSB_SMMU_IDR0);
	out->smmu_idr1 = ops->rd32(ops->ctx, smmu_va + VUSB_SMMU_IDR1);

	uint32_t nsmrg = out->smmu_idr0 & 0xffu;
	if (nsmrg > VUSB_SMMU_MAX_SMRS) {
		nsmrg = VUSB_SMMU_MAX_SMRS;
	}
	out->smmu_nsmrg = nsmrg;

	for (uint32_t i = 0u; i < nsmrg; i++) {
		uint32_t smr = ops->rd32(ops->ctx, smmu_va + VUSB_SMMU_SMR(i));
		if ((smr & VUSB_SMMU_SMR_VALID) == 0u) {
			continue;
		}
		out->smmu_valid_smrs++;
		uint32_t id = smr & 0x7fffu;
		uint32_t mask = (smr >> 16) & 0x7fffu;
		if ((VUSB_USB_SID & ~mask) == (id & ~mask)) {
			uint32_t s2cr = ops->rd32(ops->ctx, smmu_va + VUSB_SMMU_S2CR(i));
			if (!out->sid40_mapped || mask == 0u) {
				out->sid40_mapped = true;
				out->sid40_slot = i;
				out->sid40_smr = smr;
				out->sid40_s2cr = s2cr;
			}
		}
	}

	vusb_unmap_safe(ops, smmu_va, VUSB_SMMU_GLOBAL_SIZE);

	if (out->sid40_mapped) {
		uint32_t s2cr_type = (out->sid40_s2cr >> 16) & 0x3u;
		if (s2cr_type == 1u) {
			out->cb_bypass = true;
		} else if (s2cr_type == 0u) {
			uint32_t cb = out->sid40_s2cr & 0xffu;
			uint32_t page_sz = ((out->smmu_idr1 >> 31) != 0u) ? 0x10000u : 0x1000u;
			uint32_t global_pgs = 2u << ((out->smmu_idr1 >> 28) & 7u);
			uint32_t num_cbs = out->smmu_idr1 & 0xffu;
			uint64_t cb_phys_off = (uint64_t)(global_pgs + cb) * (uint64_t)page_sz;
			out->cb_idx = cb;
			if (cb < num_cbs && (cb_phys_off + page_sz) <= VUSB_SMMU_MAX_SIZE) {
				uintptr_t g1_va = vusb_map_safe(ops, VUSB_SMMU_BASE_PHYS + page_sz, page_sz);
				uintptr_t cb_va = vusb_map_safe(ops, VUSB_SMMU_BASE_PHYS + cb_phys_off, page_sz);
				if (g1_va != 0u && cb_va != 0u) {
					out->cb_probed = true;
					out->cb_cbar = ops->rd32(ops->ctx, g1_va + VUSB_SMMU_CBAR(cb));
					out->cb_cba2r = ops->rd32(ops->ctx, g1_va + VUSB_SMMU_CBA2R(cb));
					out->cb_sctlr = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_SCTLR);
					out->cb_tcr2 = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_TCR2);
					out->cb_tcr = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_TCR);
					uint32_t lo = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_TTBR0_LO);
					uint32_t hi = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_TTBR0_HI);
					out->cb_ttbr0 = ((uint64_t)hi << 32) | lo;
					out->cb_mair0 = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_MAIR0);
					out->cb_fsr = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_FSR);
					uint32_t flo = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_FAR_LO);
					uint32_t fhi = ops->rd32(ops->ctx, cb_va + VUSB_SMMU_CB_FAR_HI);
					out->cb_far = ((uint64_t)fhi << 32) | flo;
					out->cb_bypass = ((out->cb_sctlr & 1u) == 0u && ((out->cb_cbar >> 16) & 3u) != 2u);
				}
				vusb_unmap_safe(ops, cb_va, page_sz);
				vusb_unmap_safe(ops, g1_va, page_sz);
			}
		}
	} else if ((out->smmu_scr0 & 1u) != 0u || (out->smmu_scr0 & (1u << 10)) == 0u) {
		out->cb_bypass = true;
	}

	if (ops->log) {
		if (out->sid40_mapped) {
			uint32_t s2cr_type = (out->sid40_s2cr >> 16) & 0x3u;
			uint32_t cbndx = out->sid40_s2cr & 0xffu;
			snprintf(line, sizeof(line),
			    "VENICE-USB: smmu scr0=0x%08x idr0=0x%08x idr1=0x%08x nsmrg=%u valid=%u sid40=handoff(slot=%u smr=0x%08x s2cr=0x%08x type=%u cb=%u)\n",
			    out->smmu_scr0, out->smmu_idr0, out->smmu_idr1,
			    out->smmu_nsmrg, out->smmu_valid_smrs,
			    out->sid40_slot, out->sid40_smr, out->sid40_s2cr, s2cr_type, cbndx);
			ops->log(ops->ctx, line);
			if (out->cb_probed) {
				snprintf(line, sizeof(line),
				    "VENICE-USB: smmu_cb=%u cbar=0x%08x cba2r=0x%08x sctlr=0x%08x tcr=0x%08x tcr2=0x%08x ttbr0=0x%016llx fsr=0x%08x bypass=%u\n",
				    out->cb_idx, out->cb_cbar, out->cb_cba2r, out->cb_sctlr,
				    out->cb_tcr, out->cb_tcr2, (unsigned long long)out->cb_ttbr0,
				    out->cb_fsr, out->cb_bypass ? 1u : 0u);
				ops->log(ops->ctx, line);
			}
		} else {
			snprintf(line, sizeof(line),
			    "VENICE-USB: smmu scr0=0x%08x idr0=0x%08x idr1=0x%08x nsmrg=%u valid=%u sid40=unmapped\n",
			    out->smmu_scr0, out->smmu_idr0, out->smmu_idr1,
			    out->smmu_nsmrg, out->smmu_valid_smrs);
			ops->log(ops->ctx, line);
		}
	}
}

static inline bool
vusb_spmi_read_byte(const struct vusb_probe_ops *ops, uintptr_t obs_va, uint8_t reg, uint8_t *val_out)
{
	if (!ops || !ops->wr32 || !ops->rd32 || obs_va == 0u || val_out == NULL) {
		return false;
	}
	ops->wr32(ops->ctx, obs_va + VUSB_SPMI_CMD_REG,
	    VUSB_SPMI_CMD_EXT_READL | ((uint32_t)reg << 4));

	uint64_t t0 = ops->now_ns ? ops->now_ns(ops->ctx) : 0u;
	uint32_t status = 0u;
	for (uint32_t it = 0u; it < VUSB_SPMI_MAX_POLL_ITERS; it++) {
		status = ops->rd32(ops->ctx, obs_va + VUSB_SPMI_STATUS_REG);
		if ((status & VUSB_SPMI_STATUS_DONE) != 0u) {
			break;
		}
		if (ops->now_ns) {
			uint64_t now = ops->now_ns(ops->ctx);
			if (now >= t0 && (now - t0) >= VUSB_SPMI_TIMEOUT_NS) {
				break;
			}
		}
	}
	if ((status & VUSB_SPMI_STATUS_DONE) == 0u || (status & VUSB_SPMI_STATUS_ERR_MASK) != 0u) {
		return false;
	}
	uint32_t d0 = ops->rd32(ops->ctx, obs_va + VUSB_SPMI_OBSRVR_DATA0);
	*val_out = (uint8_t)(d0 & 0xffu);
	return true;
}

static inline void
vusb_probe_spmi1_repeater(const struct vusb_probe_ops *ops, struct vusb_probe_result *out)
{
	static const uint8_t k_regs[5] = {
		VUSB_REPEATER_REG_REVISION1,
		VUSB_REPEATER_REG_TYPE,
		VUSB_REPEATER_REG_EN_CTL1,
		VUSB_REPEATER_REG_TUNE_E8,
		VUSB_REPEATER_REG_TUNE_ED,
	};
	char line[320];

	out->repeater_apid = -1;

	uintptr_t core_va = vusb_map_safe(ops, VUSB_SPMI_CORE_PHYS, VUSB_SPMI_CORE_SIZE);
	uintptr_t map_va = vusb_map_safe(ops, VUSB_SPMI_CHNL_MAP_PHYS, VUSB_SPMI_CHNL_MAP_SIZE);
	if (core_va == 0u || map_va == 0u) {
		vusb_unmap_safe(ops, map_va, VUSB_SPMI_CHNL_MAP_SIZE);
		vusb_unmap_safe(ops, core_va, VUSB_SPMI_CORE_SIZE);
		if (ops->log) {
			ops->log(ops->ctx, "VENICE-USB: spmi1=map_fail\n");
		}
		return;
	}

	out->spmi_mapped = true;
	out->spmi_version = ops->rd32(ops->ctx, core_va + VUSB_SPMI_ARB_VERSION);
	uint32_t n0 = ops->rd32(ops->ctx, core_va + VUSB_SPMI_BUS0_FEATURES) & 0x1fffu;
	uint32_t n1 = ops->rd32(ops->ctx, core_va + VUSB_SPMI_BUS1_FEATURES) & 0x1fffu;
	out->spmi1_base_apid = n0;
	out->spmi1_count = n1;

	uintptr_t owner_va = 0u;
	if (n1 > 0u && n0 < VUSB_SPMI_MAX_APIDS) {
		uint32_t avail = VUSB_SPMI_MAX_APIDS - n0;
		uint32_t span = n1 < avail ? n1 : avail;
		uint32_t end_apid = n0 + span;

		owner_va = vusb_map_safe(ops, VUSB_SPMI1_CHNL_OWNER_PHYS, VUSB_SPMI1_CHNL_OWNER_SIZE);
		int32_t found = -1;
		uint32_t found_owner = 0xffu;

		for (uint32_t apid = n0; apid < end_apid; apid++) {
			uint32_t entry = ops->rd32(ops->ctx, map_va + (uintptr_t)(4u * apid));
			if (entry == 0u || (entry & 0x1fffu) != VUSB_REPEATER_PPID) {
				continue;
			}
			uint32_t owner = 0xffu;
			if (owner_va != 0u) {
				owner = ops->rd32(ops->ctx, owner_va + (uintptr_t)(4u * (apid - n0))) & 0x7u;
			}
			if (found < 0 || owner == VUSB_REPEATER_EE) {
				found = (int32_t)apid;
				found_owner = owner;
				if (owner == VUSB_REPEATER_EE) {
					break;
				}
			}
		}

		out->repeater_apid = found;
		out->repeater_owner = found_owner;

		if (found >= 0) {
			uint64_t obs_phys = VUSB_SPMI_OBSRVR_PHYS +
			    ((uint64_t)VUSB_REPEATER_EE << 18) +
			    ((uint64_t)(uint32_t)found * VUSB_SPMI_V8_OBSRVR_STRIDE);
			uintptr_t obs_va = vusb_map_safe(ops, obs_phys, VUSB_SPMI_V8_OBSRVR_STRIDE);
			if (obs_va != 0u) {
				uint8_t vals[5] = { 0, 0, 0, 0, 0 };
				if (ops->spmi_lock) {
					ops->spmi_lock(ops->ctx);
				}
				for (uint32_t i = 0u; i < 5u; i++) {
					if (vusb_spmi_read_byte(ops, obs_va, k_regs[i], &vals[i])) {
						out->rep_ok_mask |= (uint8_t)(1u << i);
					}
				}
				if (ops->spmi_unlock) {
					ops->spmi_unlock(ops->ctx);
				}
				out->rep_04 = vals[0];
				out->rep_05 = vals[1];
				out->rep_46 = vals[2];
				out->rep_e8 = vals[3];
				out->rep_ed = vals[4];
				vusb_unmap_safe(ops, obs_va, VUSB_SPMI_V8_OBSRVR_STRIDE);
			}
		}
	}

	vusb_unmap_safe(ops, owner_va, VUSB_SPMI1_CHNL_OWNER_SIZE);
	vusb_unmap_safe(ops, map_va, VUSB_SPMI_CHNL_MAP_SIZE);
	vusb_unmap_safe(ops, core_va, VUSB_SPMI_CORE_SIZE);

	if (ops->log) {
		snprintf(line, sizeof(line),
		    "VENICE-USB: spmi1 ver=0x%08x base_apid=%u n1=%u fd00_apid=%d owner=%u r04=0x%02x r05=0x%02x r46=0x%02x re8=0x%02x red=0x%02x ok=0x%02x\n",
		    out->spmi_version, out->spmi1_base_apid, out->spmi1_count,
		    (int)out->repeater_apid, out->repeater_owner,
		    out->rep_04, out->rep_05, out->rep_46, out->rep_e8, out->rep_ed, out->rep_ok_mask);
		ops->log(ops->ctx, line);
	}
}

static inline void
vusb_probe_dwc3(const struct vusb_probe_ops *ops, struct vusb_probe_result *out)
{
	char line[256];

	if (!out->gcc_mapped || !out->gdsc_pwr_on || !out->clocks_unhalted) {
		out->dwc3_skipped_clk_off = true;
		if (ops->log) {
			snprintf(line, sizeof(line),
			    "VENICE-USB: dwc3=skipped(clk_off) gdsc=0x%08x master=0x%08x cfg=0x%08x\n",
			    out->gcc_gdsc, out->gcc_master, out->gcc_cfg_noc);
			ops->log(ops->ctx, line);
		}
		return;
	}

	uintptr_t dwc_va = vusb_map_safe(ops, VUSB_DWC3_BASE_PHYS, VUSB_DWC3_SIZE);
	if (dwc_va == 0u) {
		if (ops->log) {
			ops->log(ops->ctx, "VENICE-USB: dwc3=map_fail\n");
		}
		return;
	}

	out->dwc3_probed = true;
	out->dwc3_gsnpsid = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GSNPSID);
	out->dwc3_gsts    = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GSTS);
	out->dwc3_gctl    = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_GCTL);
	out->dwc3_dctl    = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DCTL);
	out->dwc3_dsts    = ops->rd32(ops->ctx, dwc_va + VUSB_DWC3_DSTS);
	vusb_unmap_safe(ops, dwc_va, VUSB_DWC3_SIZE);

	if (ops->log) {
		snprintf(line, sizeof(line),
		    "VENICE-USB: dwc3 gsnpsid=0x%08x gsts=0x%08x gctl=0x%08x dctl=0x%08x dsts=0x%08x\n",
		    out->dwc3_gsnpsid, out->dwc3_gsts, out->dwc3_gctl, out->dwc3_dctl, out->dwc3_dsts);
		ops->log(ops->ctx, line);
	}
}

static inline void
vusb_run_phase1_probe(const struct vusb_probe_ops *ops, struct vusb_probe_result *out)
{
	if (!ops || !ops->rd32) {
		return;
	}
	if (out) {
		memset(out, 0, sizeof(*out));
		out->repeater_apid = -1;
	} else {
		return;
	}

	vusb_probe_tcsr_gcc(ops, out);
	vusb_probe_smmu(ops, out);
	vusb_probe_spmi1_repeater(ops, out);
	vusb_probe_dwc3(ops, out);
}

#endif /* _VENICE_USB_PROBE_CORE_H */
