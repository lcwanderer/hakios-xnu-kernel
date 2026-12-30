/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * venice_ipa_v8.c -- Standalone freestanding arm64e kernel driver for SM8950
 * ("venice") Qualcomm IPA v7.0 (hw_ver=0x1b, Table 25, 0x03e00000, PAS ID 15
 * ipa_fws), GSI v3.0+ (gsi_ver=0x0f, EE0=+0x18000, stride=0x12000) DMA
 * TRE/Event rings (ESPI 4592 / 4815), conflict-free global APPS SMMU
 * partition (SMR[22..25], CB[22..25], SIDs 0x01c0/0x01c1/0x01c2/0x01c4),
 * QMAP v5 TX/RX demux, real XNU pdp_ip0/pdp_ip1 ifnet adapter, and
 * venice_ipa_link.h ABI v1 provider registration into p4-conn-v7.
 *
 * v8 fixes:
 *   - All 9 SM8950 IPA v7.0 (0x1b) / GSI v3.0+ (0x0f) fixes (BUG-IPA-01..09).
 *   - mode=1 apps_smmu@0x02e00000 audit maps ONLY 16 KiB-aligned 0x4000
 *     GR0+GR1 and skips blind CB[22..25].SCTLR reads.
 *   - Keeps v7 ipa_clk=off gate and kbridge always-on when cellular>=1.
 *   - Exported entrypoints retain _hakios_p4_ipa_v6_* names for bsd_init_v5/v6.
 */
#include "venice_ipa_v10.h"

/* Compile-time hardware & ABI invariants */
_Static_assert(sizeof(struct ipa_gsi_tre) == 16u, "GSI TRE must be 16 bytes");
_Static_assert(sizeof(struct ipa_gsi_ev_elem) == 16u, "GSI EV element must be 16 bytes");
_Static_assert(VENICE_IPA_CFG_OFFSET + VENICE_IPA_REG_SIZE == VENICE_IPA_BLOCK_SIZE,
	       "IPA cfg offset + reg size must match 2 MiB block size");
_Static_assert(VENICE_IPA_SMMU_SMR_BASE == 22u && VENICE_IPA_SMMU_SMR_CNT == 4u,
	       "IPA SMMU partition must be SMR[22..25]");
_Static_assert(VENICE_IPA_SMMU_CB_BASE == 22u && VENICE_IPA_SMMU_CB_CNT == 4u,
	       "IPA SMMU partition must be CB[22..25]");
_Static_assert(VENICE_SMMU_CLIENT_IPA == 14, "VENICE_SMMU_CLIENT_IPA mismatch");
_Static_assert(VENICE_IPA_SMMU_SID_AP == 0x01c0u && VENICE_IPA_SMMU_SID_WLAN == 0x01c1u &&
	       VENICE_IPA_SMMU_SID_UC == 0x01c2u && VENICE_IPA_SMMU_SID_11AD == 0x01c4u,
	       "SM8950 IPA SIDs mismatch");
_Static_assert(VENICE_IPA_PAS_ID == 15u, "IPA PAS ID must be 15");
_Static_assert(VENICE_GSI_IRQ_INTID == 4592u && VENICE_IPA_IRQ_INTID == 4815u,
	       "GSI/IPA ESPI INTIDs must be 4592/4815");
_Static_assert(VENICE_IPA_GSI_MEM_SIZE == 49152u,
	       "ipa_gsi_region@99590000 must match 48 KiB");
_Static_assert(VENICE_IPA_SMMU_GR_MAP_SIZE == 0x4000u &&
	       (VENICE_IPA_SMMU_PA & 0x3fffULL) == 0ULL,
	       "apps_smmu mode=1 GR0+GR1 window must be 16 KiB aligned");
_Static_assert(VENICE_GSI_CH_AP_WAN_TX != VENICE_GSI_CH_AP_WAN_RX &&
	       VENICE_GSI_CH_AP_CMD_TX != VENICE_GSI_CH_AP_WAN_RX,
	       "SM8950 Table-25 APPS WAN TX / CMD TX / WAN RX channels must be distinct");
_Static_assert(IPA_V5_REG_IRQ_STTS(0u) >= IPA_V5_ENDP_BASE + 36u * IPA_V5_ENDP_STRIDE,
	       "IPA EE0 IRQ must not alias any of the 36 endpoints");
_Static_assert(GSI_V5_EE_BASE_DEFAULT + GSI_V5_EE_STRIDE <= VENICE_IPA_GSI_SIZE,
	       "GSI EE0 must fit cleanly inside VENICE_IPA_GSI_SIZE");
_Static_assert(VENICE_IPA_LINK_ABI_VERSION == 1u, "venice_ipa_link ABI v1 required");
_Static_assert(VENICE_IPA_MUX_DATA_DEFAULT == 1u && VENICE_IPA_MUX_IMS_VOLTE == 2u,
	       "canonical mux IDs must be 1 (pdp_ip0) and 2 (pdp_ip1)");

/* =========================================================================
 * Freestanding integer helpers (zero _bzero / dc zva / FP / SIMD)
 * ========================================================================= */
static void
ipa_memzero(void *dst, size_t n)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;
	for (size_t i = 0u; i < n; i++) {
		p[i] = 0u;
	}
}

static void
ipa_memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0u; i < n; i++) {
		d[i] = s[i];
	}
}

static void
ipa_copy_cstr(char *dst, size_t cap, const char *src)
{
	size_t i = 0u;
	if (dst == NULL || cap == 0u) {
		return;
	}
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	while (i + 1u < cap && src[i] != '\0') {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static inline uint16_t
ipa_rd_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void
ipa_wr_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xffu);
	p[1] = (uint8_t)(v & 0xffu);
}

static inline uint16_t
ipa_rd_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
ipa_rd_le32(const uint8_t *p)
{
	return ((uint32_t)p[0]) |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static inline uint64_t
ipa_rd_le64(const uint8_t *p)
{
	return (uint64_t)ipa_rd_le32(p) | ((uint64_t)ipa_rd_le32(p + 4u) << 32);
}

static inline bool
ipa_is_pow2_u32(uint32_t v)
{
	return (v != 0u) && ((v & (v - 1u)) == 0u);
}

static inline uint32_t
ipa_rd32(const struct venice_ipa_dev *dev, uint64_t pa)
{
	return dev->ops.rd32(dev->ops.ctx, pa);
}

static inline void
ipa_wr32(const struct venice_ipa_dev *dev, uint64_t pa, uint32_t v)
{
	dev->ops.wr32(dev->ops.ctx, pa, v);
}

static inline void
ipa_barrier(const struct venice_ipa_dev *dev)
{
	if (dev->ops.barrier != NULL) {
		dev->ops.barrier(dev->ops.ctx);
	}
}

static inline void
ipa_clean(const struct venice_ipa_dev *dev, uintptr_t start, uintptr_t end)
{
	if (dev->ops.cache_clean != NULL && end > start) {
		dev->ops.cache_clean(dev->ops.ctx, start, end);
	}
}

static inline void
ipa_inval(const struct venice_ipa_dev *dev, uintptr_t start, uintptr_t end)
{
	if (dev->ops.cache_inval != NULL && end > start) {
		dev->ops.cache_inval(dev->ops.ctx, start, end);
	}
}

static inline void
ipa_delay_ms(const struct venice_ipa_dev *dev, uint32_t ms)
{
	if (dev->ops.delay_ms != NULL && ms > 0u) {
		dev->ops.delay_ms(dev->ops.ctx, ms);
	}
}

static inline void
ipa_log(const struct venice_ipa_dev *dev, const char *msg)
{
	if (dev->ops.log != NULL && msg != NULL) {
		dev->ops.log(dev->ops.ctx, msg);
	}
}

static int
ipa_scm_retry(const struct venice_ipa_dev *dev, uint64_t fn, uint64_t args,
	      uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *ans_out)
{
	int rc = IPA_SCM_BUSY;
	uint64_t ans = 0u;

	if (dev->ops.scm_call == NULL) {
		return IPA_EOPNOTSUPP;
	}
	for (uint32_t tries = 0u; tries < IPA_SCM_BUSY_TRIES && rc == IPA_SCM_BUSY; tries++) {
		if (tries > 0u) {
			ipa_delay_ms(dev, IPA_SCM_BUSY_WAIT_MS);
		}
		ans = 0u;
		rc = dev->ops.scm_call(dev->ops.ctx, fn, args, a0, a1, a2, &ans);
	}
	if (ans_out != NULL) {
		*ans_out = ans;
	}
	return rc;
}

static inline uint32_t
ipa_effective_poll_limit(const struct venice_ipa_dev *dev, uint32_t override_lim)
{
	if (override_lim > 0u) {
		return override_lim;
	}
	if (dev->cfg.poll_limit > 0u) {
		return dev->cfg.poll_limit;
	}
	return IPA_POLL_LIMIT_DEFAULT;
}

static inline uint32_t
ipa_effective_ee_base(const struct venice_ipa_dev *dev)
{
	uint32_t ee_base = (dev->cfg.gsi_ee_base_off != 0u) ?
			   dev->cfg.gsi_ee_base_off : GSI_V5_EE_BASE_DEFAULT;
	return GSI_V5_EE_OFF(ee_base, dev->cfg.ee);
}

/* =========================================================================
 * Weak fallbacks for venice_ipa_link.h so standalone v438_32a relinks cleanly;
 * overridden automatically by p4-conn-v5/v6 p4_conn_glue.o strong definitions.
 * ========================================================================= */
__attribute__((weak)) int
hakios_venice_ipa_link_register(const struct venice_ipa_link_ops *ops,
				const struct venice_ipa_link_caps *caps)
{
	(void)ops;
	(void)caps;
	return VENICE_IPA_ESTATE;
}

__attribute__((weak)) void
hakios_venice_ipa_link_unregister(void)
{
}

/* =========================================================================
 * 1. Configuration & Boot-Arg Gating
 * ========================================================================= */
void
venice_ipa_default_config(struct venice_ipa_config *cfg)
{
	if (cfg == NULL) {
		return;
	}
	ipa_memzero(cfg, sizeof(*cfg));
	cfg->boot_cellular         = 0u;
	cfg->boot_cellular_ipa     = 0u;
	cfg->hw_ver_verified       = false;
	cfg->ipa_clk_gate_verified = false;
	cfg->hw_ver                = VENICE_IPA_HW_VER_DT;
	cfg->ee                = VENICE_IPA_EE_DT;
	cfg->gsi_ee_base_off   = GSI_V5_EE_BASE_DEFAULT;
	cfg->poll_limit        = IPA_POLL_LIMIT_DEFAULT;
	cfg->tlb_poll_limit    = IPA_SMMU_TLB_POLL_DEFAULT;
	cfg->tx_ch_id          = VENICE_GSI_CH_AP_WAN_TX;
	cfg->rx_ch_id          = VENICE_GSI_CH_AP_WAN_RX;
	cfg->tx_ev_id          = 0u;
	cfg->rx_ev_id          = 1u;
}

int
venice_ipa_eval_gate(uint32_t cellular_arg, uint32_t cellular_ipa_arg)
{
	if (cellular_ipa_arg > 2u) {
		return IPA_EINVAL;
	}
	if (cellular_arg == 0u || cellular_ipa_arg == 0u) {
		return 0;
	}
	return (int)cellular_ipa_arg;
}

int
venice_ipa_eval_startup_plan(uint32_t cellular_arg, uint32_t cellular_ipa_arg,
			     bool *start_kbridge_out, int *ipa_mode_out)
{
	if (start_kbridge_out != NULL) {
		*start_kbridge_out = false;
	}
	if (ipa_mode_out != NULL) {
		*ipa_mode_out = 0;
	}
	if (cellular_arg == 0u) {
		/* Default boot: 100% inert even if cellular_ipa is non-zero. */
		return IPA_OK;
	}
	/* cellular >= 1: ALWAYS bring up fail-closed /dev/hakios_cellular +
	 * kern.hakios.cellular.* even when cellular_ipa == 0. */
	if (start_kbridge_out != NULL) {
		*start_kbridge_out = true;
	}
	if (cellular_ipa_arg > 2u) {
		return IPA_EINVAL;
	}
	if (ipa_mode_out != NULL) {
		*ipa_mode_out = (int)cellular_ipa_arg;
	}
	return IPA_OK;
}

bool
venice_ipa_check_clk_pwr(const struct venice_ipa_dev *dev, int mode,
			 uint32_t *gdsc_out, uint32_t *cbcr_out)
{
	uint32_t gdsc = 0u, cbcr = 0u;
	bool ok;

	if (gdsc_out != NULL) {
		*gdsc_out = 0u;
	}
	if (cbcr_out != NULL) {
		*cbcr_out = 0u;
	}
	/* SM8950 ipa_gdsc / gcc_ipa_clk offsets are NOT confirmed in
	 * vendor_boot-0-merged.dts (ipa@3e00000 references rpmhcc <0x23d 0x0c>,
	 * no power-domains). Gate IPA_CFG/GSI MMIO strictly behind mode >= 2
	 * so cellular_ipa=1 is 100% SError-proof. */
	if (dev == NULL || mode < 2 || !dev->cfg.ipa_clk_gate_verified ||
	    dev->ops.is_ipa_powered_and_clocked == NULL) {
		return false;
	}
	ok = dev->ops.is_ipa_powered_and_clocked(dev->ops.ctx, &gdsc, &cbcr);
	if (gdsc_out != NULL) {
		*gdsc_out = gdsc;
	}
	if (cbcr_out != NULL) {
		*cbcr_out = cbcr;
	}
	if (!ok) {
		return false;
	}
	return ((gdsc & VENICE_IPA_GDSC_PWR_ON_BIT) != 0u) &&
	       ((cbcr & VENICE_IPA_CBCR_CLK_OFF_BIT) == 0u);
}

static int
ipa_require_gate(const struct venice_ipa_dev *dev, int min_mode, bool require_verified_hw)
{
	int mode;

	if (dev == NULL || !dev->initialized) {
		return IPA_EINVAL;
	}
	mode = venice_ipa_eval_gate(dev->cfg.boot_cellular, dev->cfg.boot_cellular_ipa);
	if (mode < 0) {
		return mode;
	}
	if (mode < min_mode) {
		return IPA_EOPNOTSUPP;
	}
	if (require_verified_hw && dev->cfg.hw_ver == VENICE_IPA_HW_VER_DT &&
	    !dev->cfg.hw_ver_verified) {
		return IPA_EOPNOTSUPP;
	}
	return IPA_OK;
}

static int
ipa_default_pdp_rx_cb(void *ctx, uint8_t mux_id, const uint8_t *ip_pkt,
		      uint32_t ip_len, uint8_t ip_ver)
{
	return venice_ipa_pdp_if_rx_inject((struct venice_ipa_dev *)ctx,
					   mux_id, ip_pkt, ip_len, ip_ver);
}

int
venice_ipa_init(struct venice_ipa_dev *dev,
		const struct venice_ipa_config *cfg,
		const struct venice_ipa_ops *ops)
{
	if (dev == NULL || cfg == NULL || ops == NULL) {
		return IPA_EINVAL;
	}
	if (venice_ipa_eval_gate(cfg->boot_cellular, cfg->boot_cellular_ipa) < 0) {
		return IPA_EINVAL;
	}
	ipa_memzero(dev, sizeof(*dev));
	dev->cfg = *cfg;
	if (dev->cfg.poll_limit == 0u) {
		dev->cfg.poll_limit = IPA_POLL_LIMIT_DEFAULT;
	}
	if (dev->cfg.tlb_poll_limit == 0u) {
		dev->cfg.tlb_poll_limit = IPA_SMMU_TLB_POLL_DEFAULT;
	}
	if (dev->cfg.gsi_ee_base_off == 0u) {
		dev->cfg.gsi_ee_base_off = GSI_V5_EE_BASE_DEFAULT;
	}
	dev->ops = *ops;
	dev->pas.pas_id = VENICE_IPA_PAS_ID;
	dev->mux_pdp0.mux_id = IPA_QMAP_MUX_PDP0;
	dev->mux_pdp0.mtu = IPA_QMAP_DEFAULT_MTU;
	dev->mux_pdp0.use_v5_csum = true;
	dev->mux_pdp0.rx_cb = ipa_default_pdp_rx_cb;
	dev->mux_pdp0.rx_ctx = dev;
	dev->mux_ims.mux_id = IPA_QMAP_MUX_IMS;
	dev->mux_ims.mtu = IPA_QMAP_DEFAULT_MTU;
	dev->mux_ims.use_v5_csum = true;
	dev->mux_ims.rx_cb = ipa_default_pdp_rx_cb;
	dev->mux_ims.rx_ctx = dev;
	(void)venice_ipa_pdp_if_init_state(dev, 0u, IPA_QMAP_MUX_PDP0, false, IPA_QMAP_DEFAULT_MTU);
	(void)venice_ipa_pdp_if_init_state(dev, 1u, IPA_QMAP_MUX_IMS, true, IPA_QMAP_DEFAULT_MTU);
	dev->initialized = true;
	dev->last_rc = IPA_OK;
	return IPA_OK;
}

void
venice_ipa_set_smmu_global_state(struct venice_ipa_dev *dev,
				 struct venice_smmu_global_state *gstate)
{
	if (dev == NULL) {
		return;
	}
	dev->smmu_gstate = gstate;
}

/* =========================================================================
 * 2. Read-Only Probe (cellular_ipa >= 1 && cellular >= 1; ZERO writes)
 *    SError-proof: runs always-clocked apps_smmu SMR[22..25]/CB[22..25] audit
 *    + PAS 15 SCM query; NEVER touches IPA_CFG/GSI MMIO unless mode >= 2 AND
 *    confirmed GDSC PWR_ON=1 && CBCR CLK_OFF=0.
 * ========================================================================= */
int
venice_ipa_probe_ro(struct venice_ipa_dev *dev)
{
	int rc, mode;
	uint32_t idr1, num_smrs, num_cbs, page_sz, gpages;
	uint32_t handoff_ok = 0u, matches = 0u, ee_base;
	uint32_t gdsc = 0u, cbcr = 0u;
	bool clk_on;

	rc = ipa_require_gate(dev, 1, false);
	if (rc != IPA_OK) {
		return rc;
	}
	if (dev->ops.rd32 == NULL) {
		return IPA_EINVAL;
	}
	mode = venice_ipa_eval_gate(dev->cfg.boot_cellular, dev->cfg.boot_cellular_ipa);

	ipa_memzero(&dev->ro, sizeof(dev->ro));
	dev->ro.smmu_scr0 = ipa_rd32(dev, VENICE_IPA_SMMU_PA + VSMMU_GR0_SCR0);
	dev->ro.smmu_idr0 = ipa_rd32(dev, VENICE_IPA_SMMU_PA + VSMMU_GR0_IDR0);
	idr1 = ipa_rd32(dev, VENICE_IPA_SMMU_PA + VSMMU_GR0_IDR1);
	dev->ro.smmu_idr1 = idr1;

	num_smrs = dev->ro.smmu_idr0 & 0xffu;
	if (num_smrs > VENICE_IPA_SMMU_MAX_SMRS) {
		num_smrs = VENICE_IPA_SMMU_MAX_SMRS;
	}
	num_cbs = idr1 & 0xffu;
	if (num_cbs > VENICE_IPA_SMMU_MAX_CBS) {
		num_cbs = VENICE_IPA_SMMU_MAX_CBS;
	}
	page_sz = ((idr1 >> 31) != 0u) ? VENICE_IPA_SMMU_PAGE_SZ_64K : VENICE_IPA_SMMU_PAGE_SZ_4K;
	gpages = 2u << ((idr1 >> 28) & 7u);
	dev->smmu.page_size = page_sz;
	dev->smmu.global_pages = gpages;
	dev->smmu.num_smrs = num_smrs;
	dev->smmu.num_cbs = num_cbs;
	dev->smmu.scr0 = dev->ro.smmu_scr0;
	dev->smmu.idr0 = dev->ro.smmu_idr0;
	dev->smmu.idr1 = idr1;
	dev->smmu.probed = true;

	for (uint32_t i = 0u; i < num_smrs; i++) {
		if (VSMMU_GR0_SMR(i) > VENICE_IPA_SMMU_GR_MAP_SIZE - 4u) {
			break;
		}
		uint32_t smr = ipa_rd32(dev, VENICE_IPA_SMMU_PA + VSMMU_GR0_SMR(i));
		if ((smr & VSMMU_SMR_VALID) == 0u) {
			continue;
		}
		uint16_t id = (uint16_t)(smr & VSMMU_SMR_ID_MASK);
		uint16_t mask = (uint16_t)((smr >> VSMMU_SMR_MASK_SHIFT) & VSMMU_SMR_MASK_MASK);
		if (venice_smmu_ternary_overlap(id, mask, VENICE_IPA_SMMU_HANDOFF_SID, 0u)) {
			handoff_ok++;
		}
		if (venice_smmu_ternary_overlap(id, mask, VENICE_IPA_SMMU_SID_AP, 0u)) {
			matches++;
		}
	}
	dev->ro.smmu_handoff_intact = (handoff_ok > 0u);
	dev->ro.smmu_sid_matches = matches;

	/* Read-only audit of IPA's dedicated conflict-free partition strictly within
	 * the 16 KiB-aligned GR0+GR1 window (0x0000..0x3fff): SMR[22..25]/S2CR[22..25]
	 * and CBAR[22..25]/CBA2R[22..25].
	 * DO NOT read CB[22..25].SCTLR (0x02e96000..0x02e99000) blindly in mode=1 RO
	 * probe because unowned/TZ/HYP-protected context banks can fault on EL1 read. */
	for (uint32_t k = 0u; k < VENICE_IPA_SMMU_SMR_CNT; k++) {
		uint32_t smr_idx = VENICE_IPA_SMMU_SMR_BASE + k;
		if (smr_idx < num_smrs &&
		    VSMMU_GR0_SMR(smr_idx) <= VENICE_IPA_SMMU_GR_MAP_SIZE - 4u &&
		    VSMMU_GR0_S2CR(smr_idx) <= VENICE_IPA_SMMU_GR_MAP_SIZE - 4u) {
			dev->ro.smmu_ipa_smr[k]  = ipa_rd32(dev, VENICE_IPA_SMMU_PA + VSMMU_GR0_SMR(smr_idx));
			dev->ro.smmu_ipa_s2cr[k] = ipa_rd32(dev, VENICE_IPA_SMMU_PA + VSMMU_GR0_S2CR(smr_idx));
		}
	}
	for (uint32_t k = 0u; k < VENICE_IPA_SMMU_CB_CNT; k++) {
		uint32_t cb_idx = VENICE_IPA_SMMU_CB_BASE + k;
		if (cb_idx < num_cbs && page_sz >= VENICE_IPA_SMMU_PAGE_SZ_4K &&
		    (uint64_t)page_sz + VSMMU_GR1_CBA2R(cb_idx) <= (uint64_t)VENICE_IPA_SMMU_GR_MAP_SIZE - 4u) {
			dev->ro.smmu_ipa_cbar[k]  = ipa_rd32(dev, VENICE_IPA_SMMU_PA + page_sz + VSMMU_GR1_CBAR(cb_idx));
			dev->ro.smmu_ipa_cba2r[k] = ipa_rd32(dev, VENICE_IPA_SMMU_PA + page_sz + VSMMU_GR1_CBA2R(cb_idx));
		}
	}
	dev->ro.smmu_cb_sctlr_probed = false;

	/* Always-clocked TrustZone PAS 15 capability query. */
	if (dev->ops.scm_call != NULL) {
		uint64_t ans = 0u;
		int src = ipa_scm_retry(dev, IPA_SCM_PAS_IS_SUPPORTED, IPA_SCM_ONE_VALUE,
					VENICE_IPA_PAS_ID, 0u, 0u, &ans);
		dev->pas.supported_checked = true;
		dev->pas.supported = (src == 0 && ans != 0u);
		dev->pas.last_rc = src;
		dev->pas.last_ans = ans;
		dev->ro.pas15_supported = dev->pas.supported;
		dev->ro.pas15_rc = src;
	} else {
		dev->ro.pas15_supported = false;
		dev->ro.pas15_rc = IPA_EOPNOTSUPP;
	}

	/* Clock/GDSC-gated IPA_CFG / IPA_GSI MMIO reads (strictly skipped when OFF or mode < 2). */
	clk_on = venice_ipa_check_clk_pwr(dev, mode, &gdsc, &cbcr);
	dev->ro.ipa_clk_on = clk_on;
	dev->ro.ipa_gdsc_val = gdsc;
	dev->ro.ipa_cbcr_val = cbcr;
	if (clk_on) {
		dev->ro.ipa_comp_hw_ver = ipa_rd32(dev, VENICE_IPA_CFG_BASE_PA + IPA_V5_REG_COMP_HW_VERSION);
		dev->ro.ipa_version     = ipa_rd32(dev, VENICE_IPA_CFG_BASE_PA + IPA_V5_REG_VERSION);
		dev->ro.ipa_flavor_0    = ipa_rd32(dev, VENICE_IPA_CFG_BASE_PA + IPA_V5_REG_FLAVOR_0);
		dev->ro.ipa_max_pipes   = IPA_V5_FLAVOR0_MAX_PIPES(dev->ro.ipa_flavor_0);
		ee_base = ipa_effective_ee_base(dev);
		dev->ro.gsi_status      = ipa_rd32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_STATUS(ee_base));
		dev->ro.ipa_mmio_probed = true;
		ipa_log(dev, "VENICE-IPA-V9: ro_probe=1 ipa_clk=on cb_ro=0 writes=0\n");
	} else {
		dev->ro.ipa_comp_hw_ver = 0u;
		dev->ro.ipa_version     = 0u;
		dev->ro.ipa_flavor_0    = 0u;
		dev->ro.ipa_max_pipes   = 0u;
		dev->ro.gsi_status      = 0u;
		dev->ro.ipa_mmio_probed = false;
		ipa_log(dev, "VENICE-IPA-V9: ro_probe=1 ipa_clk=off cb_ro=0 writes=0\n");
	}

	dev->ro_probed = true;
	dev->last_rc = IPA_OK;
	return IPA_OK;
}

/* =========================================================================
 * 3. PAS ID 15 ("ipa_fws") Validation, Boot & Shutdown
 * ========================================================================= */
int
venice_ipa_pas_validate_segs(const struct ipa_pas_seg *segs,
			     uint32_t count,
			     uint64_t carveout_pa,
			     uint32_t carveout_sz,
			     uint32_t *span_4k_out)
{
	uint64_t min_pa = ~0ULL, max_end = 0ULL, carveout_end, total = 0ULL;

	if (segs == NULL || count == 0u || carveout_sz == 0u) {
		return IPA_EINVAL;
	}
	if (carveout_pa > (~0ULL - (uint64_t)carveout_sz)) {
		return IPA_EINVAL;
	}
	carveout_end = carveout_pa + (uint64_t)carveout_sz;

	for (uint32_t i = 0u; i < count; i++) {
		uint64_t pa = segs[i].paddr;
		uint64_t msz = segs[i].memsz;
		uint64_t fsz = segs[i].filesz;
		uint64_t eff_pa_i;
		uint64_t eff_end_i;

		if (msz == 0u || fsz > msz) {
			return IPA_EINVAL;
		}
		if (msz > (uint64_t)carveout_sz || total > (uint64_t)carveout_sz - msz) {
			return IPA_ENOSPC;
		}
		if (pa != 0ULL) {
			if (pa < carveout_pa || pa >= carveout_end || msz > carveout_end - pa) {
				return IPA_ENOSPC;
			}
			eff_pa_i = pa;
		} else {
			/* Relocatable / zero-based segment */
			eff_pa_i = carveout_pa + total;
		}
		eff_end_i = eff_pa_i + msz;

		/* Reject any pairwise overlap across already-validated segments */
		for (uint32_t j = 0u; j < i; j++) {
			uint64_t eff_pa_j = (segs[j].paddr != 0ULL) ? segs[j].paddr : ~0ULL;
			if (eff_pa_j != ~0ULL) {
				uint64_t eff_end_j = eff_pa_j + segs[j].memsz;
				if (eff_pa_i < eff_end_j && eff_pa_j < eff_end_i) {
					return IPA_EINVAL;
				}
			} else if (segs[i].paddr != 0ULL) {
				/* Mixed relocatable + absolute segments are ambiguous: reject */
				return IPA_EINVAL;
			}
		}

		if (eff_pa_i < min_pa) {
			min_pa = eff_pa_i;
		}
		if (eff_end_i > max_end) {
			max_end = eff_end_i;
		}
		total += msz;
	}

	if (span_4k_out != NULL) {
		uint64_t raw_span = (max_end > min_pa) ? (max_end - min_pa) : total;
		if (raw_span > (uint64_t)carveout_sz) {
			return IPA_ENOSPC;
		}
		uint64_t rounded = (raw_span + 0xfffULL) & ~0xfffULL;
		if (rounded > 0xffffffffULL) {
			return IPA_ENOSPC;
		}
		*span_4k_out = (uint32_t)rounded;
	}
	return IPA_OK;
}

int
venice_ipa_pas_parse_mdt_elf(const uint8_t *elf_buf, uint32_t elf_len,
			     struct ipa_pas_seg *segs_out,
			     uint32_t max_segs,
			     uint32_t *seg_count_out)
{
	uint8_t cls, data_enc;
	uint64_t phoff;
	uint16_t phentsize, phnum;
	uint32_t out_n = 0u;

	if (elf_buf == NULL || segs_out == NULL || seg_count_out == NULL || max_segs == 0u) {
		return IPA_EINVAL;
	}
	if (elf_len < 52u || elf_buf[0] != 0x7fu || elf_buf[1] != 'E' ||
	    elf_buf[2] != 'L' || elf_buf[3] != 'F') {
		return IPA_EBADMSG;
	}
	cls = elf_buf[4];
	data_enc = elf_buf[5];
	if (data_enc != 1u) {
		return IPA_EPROTO;
	}

	if (cls == 1u) {
		phoff = (uint64_t)ipa_rd_le32(elf_buf + 28u);
		phentsize = ipa_rd_le16(elf_buf + 42u);
		phnum = ipa_rd_le16(elf_buf + 44u);
		if (phentsize < 32u || phnum == 0u) {
			return IPA_EBADMSG;
		}
	} else if (cls == 2u) {
		if (elf_len < 64u) {
			return IPA_EBADMSG;
		}
		phoff = ipa_rd_le64(elf_buf + 32u);
		phentsize = ipa_rd_le16(elf_buf + 54u);
		phnum = ipa_rd_le16(elf_buf + 56u);
		if (phentsize < 56u || phnum == 0u) {
			return IPA_EBADMSG;
		}
	} else {
		return IPA_EPROTO;
	}

	if (phoff > (uint64_t)elf_len ||
	    (uint64_t)phnum > ((uint64_t)elf_len - phoff) / (uint64_t)phentsize) {
		return IPA_EBADMSG;
	}

	for (uint32_t i = 0u; i < (uint32_t)phnum; i++) {
		const uint8_t *ph = elf_buf + (uint32_t)phoff + i * (uint32_t)phentsize;
		uint32_t p_type = ipa_rd_le32(ph + 0u);
		uint64_t p_paddr, p_filesz, p_memsz;
		uint32_t p_flags;

		if (p_type != 1u) {
			continue;
		}
		if (cls == 1u) {
			p_paddr  = (uint64_t)ipa_rd_le32(ph + 12u);
			p_filesz = (uint64_t)ipa_rd_le32(ph + 16u);
			p_memsz  = (uint64_t)ipa_rd_le32(ph + 20u);
			p_flags  = ipa_rd_le32(ph + 24u);
		} else {
			p_flags  = ipa_rd_le32(ph + 4u);
			p_paddr  = ipa_rd_le64(ph + 24u);
			p_filesz = ipa_rd_le64(ph + 32u);
			p_memsz  = ipa_rd_le64(ph + 40u);
		}
		if (p_memsz == 0u) {
			continue;
		}
		if (p_filesz > p_memsz) {
			return IPA_EBADMSG;
		}
		if (out_n >= max_segs) {
			return IPA_ENOSPC;
		}
		segs_out[out_n].paddr  = p_paddr;
		segs_out[out_n].memsz  = p_memsz;
		segs_out[out_n].filesz = p_filesz;
		segs_out[out_n].flags  = p_flags;
		out_n++;
	}

	if (out_n == 0u) {
		return IPA_ENOENT;
	}
	*seg_count_out = out_n;
	return IPA_OK;
}

int
venice_ipa_pas_boot(struct venice_ipa_dev *dev,
		    const uint8_t *mdt_hdr, uint32_t mdt_hdr_len,
		    uint64_t hdr_pa,
		    const struct ipa_pas_seg *segs, uint32_t seg_count)
{
	uint32_t span_4k = 0u;
	uint64_t ans = 0u;
	int rc;

	rc = ipa_require_gate(dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	if (mdt_hdr == NULL || mdt_hdr_len == 0u || hdr_pa == 0u ||
	    (hdr_pa & 0xfffULL) != 0ULL || segs == NULL || seg_count == 0u) {
		return IPA_EINVAL;
	}
	if (dev->pas.running || dev->pas.inited || dev->pas.xpu_locked) {
		return IPA_EBUSY;
	}
	if (dev->ops.scm_call == NULL) {
		return IPA_EOPNOTSUPP;
	}

	rc = venice_ipa_pas_validate_segs(segs, seg_count,
					  VENICE_IPA_GSI_MEM_PA, VENICE_IPA_GSI_MEM_SIZE,
					  &span_4k);
	if (rc != IPA_OK) {
		dev->pas.last_rc = rc;
		dev->last_rc = rc;
		return rc;
	}

	rc = ipa_scm_retry(dev, IPA_SCM_PAS_IS_SUPPORTED, IPA_SCM_ONE_VALUE,
			   VENICE_IPA_PAS_ID, 0u, 0u, &ans);
	dev->pas.supported_checked = true;
	dev->pas.supported = (rc == 0 && ans != 0u);
	dev->pas.last_rc = rc;
	dev->pas.last_ans = ans;
	if (!dev->pas.supported) {
		dev->last_rc = (rc != 0) ? rc : IPA_EOPNOTSUPP;
		return dev->last_rc;
	}

	ipa_clean(dev, (uintptr_t)mdt_hdr, (uintptr_t)mdt_hdr + (uintptr_t)mdt_hdr_len);
	ipa_barrier(dev);

	ans = 0u;
	rc = ipa_scm_retry(dev, IPA_SCM_PAS_INIT_IMAGE, IPA_SCM_VALUE_AND_BUFFER,
			   VENICE_IPA_PAS_ID, hdr_pa, 0u, &ans);
	dev->pas.last_rc = rc;
	dev->pas.last_ans = ans;
	if (rc != 0 || ans != 0u) {
		dev->last_rc = (rc != 0) ? rc : IPA_EIO;
		return dev->last_rc;
	}
	dev->pas.inited = true;
	dev->pas.shut_down = false;
	dev->pas.carveout_pa = VENICE_IPA_GSI_MEM_PA;
	dev->pas.carveout_sz = VENICE_IPA_GSI_MEM_SIZE;
	dev->pas.span_4k = span_4k;
	dev->pas.seg_count = seg_count;

	ans = 0u;
	rc = ipa_scm_retry(dev, IPA_SCM_PAS_MEM_SETUP, IPA_SCM_THREE_VALUES,
			   VENICE_IPA_PAS_ID, VENICE_IPA_GSI_MEM_PA, (uint64_t)span_4k, &ans);
	dev->pas.last_rc = rc;
	dev->pas.last_ans = ans;
	if (rc != 0 || ans != 0u) {
		(void)venice_ipa_pas_shutdown(dev);
		dev->last_rc = (rc != 0) ? rc : IPA_EIO;
		return dev->last_rc;
	}
	dev->pas.mem_setup_done = true;
	dev->pas.xpu_locked = true;

	/* Step 5: PAS_AUTH_AND_RESET(15) -- XPU locks 0x99590000..0x9959c000 */
	ans = 0u;
	rc = ipa_scm_retry(dev, IPA_SCM_PAS_AUTH_AND_RESET, IPA_SCM_ONE_VALUE,
			   VENICE_IPA_PAS_ID, 0u, 0u, &ans);
	dev->pas.last_rc = rc;
	dev->pas.last_ans = ans;
	if (rc != 0 || ans != 0u) {
		(void)venice_ipa_pas_shutdown(dev);
		dev->last_rc = (rc != 0) ? rc : IPA_EIO;
		return dev->last_rc;
	}

	dev->pas.running = true;
	dev->pas.xpu_locked = true;
	dev->last_rc = IPA_OK;
	ipa_log(dev, "VENICE-IPA-V8: pas15_boot=1\n");
	return IPA_OK;
}

int
venice_ipa_pas_shutdown(struct venice_ipa_dev *dev)
{
	uint64_t ans = 0u;
	int rc;

	if (dev == NULL || !dev->initialized) {
		return IPA_EINVAL;
	}
	if (!dev->pas.inited && !dev->pas.running && !dev->pas.xpu_locked) {
		dev->pas.shut_down = true;
		return IPA_OK;
	}
	if (dev->ops.scm_call == NULL) {
		return IPA_EOPNOTSUPP;
	}
	rc = ipa_scm_retry(dev, IPA_SCM_PAS_SHUTDOWN, IPA_SCM_ONE_VALUE,
			   VENICE_IPA_PAS_ID, 0u, 0u, &ans);
	dev->pas.last_rc = rc;
	dev->pas.last_ans = ans;
	if (rc != 0 || ans != 0u) {
		/* Keep inited/xpu_locked asserted on failed shutdown to prevent XPU fault! */
		dev->pas.shut_down = false;
		return (rc != 0) ? rc : IPA_EIO;
	}
	dev->pas.running = false;
	dev->pas.mem_setup_done = false;
	dev->pas.inited = false;
	dev->pas.xpu_locked = false;
	dev->pas.shut_down = true;
	return IPA_OK;
}

/* =========================================================================
 * 4. Conflict-Free Global APPS SMMU Partition (venice_smmu_global_map.h)
 *    VENICE_SMMU_CLIENT_IPA: SMR[22..25], CB[22..25]
 *    SIDs: 0x01c0 (AP), 0x01c1 (WLAN), 0x01c2 (UC), 0x01c4 (11AD)
 * ========================================================================= */
static uint32_t
ipa_smmu_hw_rd32(void *ctx, uint32_t byte_offset)
{
	const struct venice_ipa_dev *dev = (const struct venice_ipa_dev *)ctx;
	return ipa_rd32(dev, VENICE_IPA_SMMU_PA + (uint64_t)byte_offset);
}

static void
ipa_smmu_hw_wr32(void *ctx, uint32_t byte_offset, uint32_t val)
{
	const struct venice_ipa_dev *dev = (const struct venice_ipa_dev *)ctx;
	ipa_wr32(dev, VENICE_IPA_SMMU_PA + (uint64_t)byte_offset, val);
}

static void
ipa_smmu_hw_udelay(void *ctx, uint32_t usec)
{
	const struct venice_ipa_dev *dev = (const struct venice_ipa_dev *)ctx;
	if (usec >= 1000u) {
		ipa_delay_ms(dev, usec / 1000u);
	}
}

static int
ipa_vsmmu_err_to_ipa(int vrc)
{
	switch (vrc) {
	case VENICE_SMMU_OK:             return IPA_OK;
	case VENICE_SMMU_ERR_INVAL:
	case VENICE_SMMU_ERR_BAD_PHYS:   return IPA_EINVAL;
	case VENICE_SMMU_ERR_SECURE_SID:
	case VENICE_SMMU_ERR_NOT_OWNER:
	case VENICE_SMMU_ERR_HV_DENIED:
	case VENICE_SMMU_ERR_HW_MISMATCH:return IPA_EIO;
	case VENICE_SMMU_ERR_MULTI_MATCH:return IPA_EBUSY;
	case VENICE_SMMU_ERR_NO_FREE_SMR:
	case VENICE_SMMU_ERR_NO_FREE_CB: return IPA_ENOSPC;
	case VENICE_SMMU_ERR_TLB_TIMEOUT:return IPA_ETIMEDOUT;
	default:                         return IPA_EIO;
	}
}

int
venice_ipa_smmu_build_l3_pt(uint8_t *pt_buf_16k, uint32_t pt_buf_sz,
			    const struct venice_ipa_ops *ops,
			    uint64_t iova_base,
			    const uint64_t *phys_pages, uint32_t num_pages,
			    uint64_t *tbl_pa_out)
{
	uint64_t *l1, *l2, *l3;
	uint64_t l1_pa, l2_pa, l3_pa;
	uint32_t l3_idx;

	if (pt_buf_16k == NULL || pt_buf_sz < 16384u || ops == NULL ||
	    ops->virt_to_phys == NULL || phys_pages == NULL || tbl_pa_out == NULL) {
		return IPA_EINVAL;
	}
	if (num_pages == 0u || num_pages > VENICE_IPA_SMMU_MAX_MAP_PGS) {
		return IPA_EINVAL;
	}
	if ((iova_base & 0xfffULL) != 0ULL || (iova_base >> 39) != 0ULL) {
		return IPA_EINVAL;
	}
	l3_idx = (uint32_t)((iova_base >> VENICE_IPA_SMMU_L3_SHIFT) & 0x1ffu);
	if (l3_idx + num_pages > 512u) {
		return IPA_ENOSPC;
	}
	l1_pa = ops->virt_to_phys(ops->ctx, pt_buf_16k);
	l2_pa = ops->virt_to_phys(ops->ctx, pt_buf_16k + 4096u);
	l3_pa = ops->virt_to_phys(ops->ctx, pt_buf_16k + 8192u);
	if (l1_pa == 0ULL || l2_pa == 0ULL || l3_pa == 0ULL ||
	    ((l1_pa | l2_pa | l3_pa) & 0xfffULL) != 0ULL) {
		return IPA_EINVAL;
	}

	ipa_memzero(pt_buf_16k, 16384u);
	l1 = (uint64_t *)(void *)pt_buf_16k;
	l2 = (uint64_t *)(void *)(pt_buf_16k + 4096u);
	l3 = (uint64_t *)(void *)(pt_buf_16k + 8192u);

	l1[(iova_base >> VENICE_IPA_SMMU_L1_SHIFT) & 0x1ffu] = l2_pa | IPA_SMMU_PTE_TABLE;
	l2[(iova_base >> VENICE_IPA_SMMU_L2_SHIFT) & 0x1ffu] = l3_pa | IPA_SMMU_PTE_TABLE;
	for (uint32_t i = 0u; i < num_pages; i++) {
		if (phys_pages[i] == 0ULL || (phys_pages[i] & 0xfffULL) != 0ULL) {
			return IPA_EINVAL;
		}
		l3[l3_idx + i] = phys_pages[i] | IPA_SMMU_PTE_ATTR;
	}

	if (ops->cache_clean != NULL) {
		ops->cache_clean(ops->ctx, (uintptr_t)pt_buf_16k,
				 (uintptr_t)pt_buf_16k + 16384u);
	}
	if (ops->barrier != NULL) {
		ops->barrier(ops->ctx);
	}
	*tbl_pa_out = l1_pa;
	return IPA_OK;
}

int
venice_ipa_smmu_bind_sid(struct venice_ipa_dev *dev,
			 uint64_t tbl_pa, uint64_t iova_base,
			 uint32_t num_pages)
{
	struct venice_smmu_hw_ops hw_ops;
	struct venice_smmu_stream_spec spec;
	struct venice_smmu_lease lease;
	uint64_t ttbr0_list[1];
	int rc, vrc;

	rc = ipa_require_gate(dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	if (dev->ops.rd32 == NULL || dev->ops.wr32 == NULL) {
		return IPA_EINVAL;
	}
	if (tbl_pa == 0ULL || (tbl_pa & 0xfffULL) != 0ULL ||
	    (iova_base & 0xfffULL) != 0ULL || num_pages == 0u ||
	    num_pages > VENICE_IPA_SMMU_MAX_MAP_PGS) {
		return IPA_EINVAL;
	}
	if (dev->smmu.bound) {
		return IPA_EBUSY;
	}

	hw_ops.ctx = dev;
	hw_ops.rd32 = ipa_smmu_hw_rd32;
	hw_ops.wr32 = ipa_smmu_hw_wr32;
	hw_ops.udelay = ipa_smmu_hw_udelay;

	spec.sid = VENICE_IPA_SMMU_SID_AP;
	spec.mask = VENICE_IPA_SMMU_SID_MASK;
	spec.cb_rel_idx = 0u;
	ipa_memzero(&lease, sizeof(lease));

	vrc = venice_smmu_claim_bundle_ex(dev->smmu_gstate,
					  VENICE_SMMU_INST_APPS,
					  VENICE_IPA_SMMU_PA,
					  VENICE_SMMU_CLIENT_IPA,
					  &hw_ops, &spec, 1u, 1u,
					  true, &lease);
	if (vrc != VENICE_SMMU_OK) {
		dev->smmu.last_rc = ipa_vsmmu_err_to_ipa(vrc);
		return dev->smmu.last_rc;
	}

	ttbr0_list[0] = tbl_pa;
	vrc = venice_smmu_program_lease(&hw_ops, &lease, ttbr0_list,
					IPA_SMMU_TCR_39, IPA_SMMU_TCR2_36,
					IPA_SMMU_MAIR0_VAL, 0u, false, false);
	if (vrc != VENICE_SMMU_OK) {
		(void)venice_smmu_release_bundle_ex(dev->smmu_gstate, &hw_ops, &lease, true);
		dev->smmu.last_rc = ipa_vsmmu_err_to_ipa(vrc);
		return dev->smmu.last_rc;
	}

	dev->smmu.page_size       = lease.smmu_pgsz;
	dev->smmu.global_pages    = lease.global_pages;
	dev->smmu.smr_idx         = lease.smrs[0];
	dev->smmu.cb_idx          = lease.cbs[0];
	dev->smmu.bound_sid_count = 1u;
	dev->smmu.bound_sids[0]   = VENICE_IPA_SMMU_SID_AP;
	dev->smmu.tbl_pa          = tbl_pa;
	dev->smmu.iova_base       = iova_base;
	dev->smmu.mapped_pages    = num_pages;
	dev->smmu.lease           = lease;
	dev->smmu.aux_bound       = false;
	dev->smmu.bound           = true;
	dev->smmu.restored        = false;
	dev->smmu.last_rc         = IPA_OK;
	ipa_log(dev, "VENICE-IPA-V8: smmu_bind=1 sid=0x1c0 smr=22 cb=22\n");
	return IPA_OK;
}

int
venice_ipa_smmu_bind_partition(struct venice_ipa_dev *dev,
			       const uint64_t ttbr0_pa_per_cb[VENICE_IPA_SMMU_SID_COUNT],
			       uint64_t iova_base,
			       uint32_t num_pages,
			       bool bypass_aux_sids)
{
	static const struct venice_smmu_stream_spec k_all_specs[VENICE_IPA_SMMU_SID_COUNT] = {
		{ VENICE_IPA_SMMU_SID_AP,   VENICE_IPA_SMMU_SID_MASK, 0u },
		{ VENICE_IPA_SMMU_SID_WLAN, VENICE_IPA_SMMU_SID_MASK, 1u },
		{ VENICE_IPA_SMMU_SID_UC,   VENICE_IPA_SMMU_SID_MASK, 2u },
		{ VENICE_IPA_SMMU_SID_11AD, VENICE_IPA_SMMU_SID_MASK, 3u },
	};
	static const struct venice_smmu_stream_spec k_aux_specs[VENICE_IPA_SMMU_SID_COUNT - 1u] = {
		{ VENICE_IPA_SMMU_SID_WLAN, VENICE_IPA_SMMU_SID_MASK, 0u },
		{ VENICE_IPA_SMMU_SID_UC,   VENICE_IPA_SMMU_SID_MASK, 1u },
		{ VENICE_IPA_SMMU_SID_11AD, VENICE_IPA_SMMU_SID_MASK, 2u },
	};
	struct venice_smmu_hw_ops hw_ops;
	struct venice_smmu_lease ap_lease, aux_lease;
	int rc, vrc;

	rc = ipa_require_gate(dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	if (dev->ops.rd32 == NULL || dev->ops.wr32 == NULL ||
	    ttbr0_pa_per_cb == NULL || (iova_base & 0xfffULL) != 0ULL ||
	    num_pages == 0u || num_pages > VENICE_IPA_SMMU_MAX_MAP_PGS) {
		return IPA_EINVAL;
	}
	if (dev->smmu.bound) {
		return IPA_EBUSY;
	}
	if (ttbr0_pa_per_cb[0] == 0ULL || (ttbr0_pa_per_cb[0] & 0xfffULL) != 0ULL) {
		return IPA_EINVAL;
	}
	if (!bypass_aux_sids) {
		for (uint32_t i = 1u; i < VENICE_IPA_SMMU_SID_COUNT; i++) {
			if (ttbr0_pa_per_cb[i] == 0ULL || (ttbr0_pa_per_cb[i] & 0xfffULL) != 0ULL) {
				return IPA_EINVAL;
			}
		}
	}

	hw_ops.ctx = dev;
	hw_ops.rd32 = ipa_smmu_hw_rd32;
	hw_ops.wr32 = ipa_smmu_hw_wr32;
	hw_ops.udelay = ipa_smmu_hw_udelay;
	ipa_memzero(&ap_lease, sizeof(ap_lease));
	ipa_memzero(&aux_lease, sizeof(aux_lease));

	if (!bypass_aux_sids) {
		vrc = venice_smmu_claim_bundle_ex(dev->smmu_gstate,
						  VENICE_SMMU_INST_APPS,
						  VENICE_IPA_SMMU_PA,
						  VENICE_SMMU_CLIENT_IPA,
						  &hw_ops, k_all_specs,
						  VENICE_IPA_SMMU_SID_COUNT,
						  VENICE_IPA_SMMU_SID_COUNT,
						  true, &ap_lease);
		if (vrc != VENICE_SMMU_OK) {
			dev->smmu.last_rc = ipa_vsmmu_err_to_ipa(vrc);
			return dev->smmu.last_rc;
		}
		vrc = venice_smmu_program_lease(&hw_ops, &ap_lease, ttbr0_pa_per_cb,
						IPA_SMMU_TCR_39, IPA_SMMU_TCR2_36,
						IPA_SMMU_MAIR0_VAL, 0u, false, false);
		if (vrc != VENICE_SMMU_OK) {
			(void)venice_smmu_release_bundle_ex(dev->smmu_gstate, &hw_ops, &ap_lease, true);
			dev->smmu.last_rc = ipa_vsmmu_err_to_ipa(vrc);
			return dev->smmu.last_rc;
		}
		dev->smmu.aux_bound = false;
	} else {
		uint64_t ap_root[1] = { ttbr0_pa_per_cb[0] };
		vrc = venice_smmu_claim_bundle_ex(dev->smmu_gstate,
						  VENICE_SMMU_INST_APPS,
						  VENICE_IPA_SMMU_PA,
						  VENICE_SMMU_CLIENT_IPA,
						  &hw_ops, &k_all_specs[0], 1u, 1u,
						  true, &ap_lease);
		if (vrc != VENICE_SMMU_OK) {
			dev->smmu.last_rc = ipa_vsmmu_err_to_ipa(vrc);
			return dev->smmu.last_rc;
		}
		vrc = venice_smmu_program_lease(&hw_ops, &ap_lease, ap_root,
						IPA_SMMU_TCR_39, IPA_SMMU_TCR2_36,
						IPA_SMMU_MAIR0_VAL, 0u, false, false);
		if (vrc != VENICE_SMMU_OK) {
			(void)venice_smmu_release_bundle_ex(dev->smmu_gstate, &hw_ops, &ap_lease, true);
			dev->smmu.last_rc = ipa_vsmmu_err_to_ipa(vrc);
			return dev->smmu.last_rc;
		}
		vrc = venice_smmu_claim_bundle_ex(dev->smmu_gstate,
						  VENICE_SMMU_INST_APPS,
						  VENICE_IPA_SMMU_PA,
						  VENICE_SMMU_CLIENT_IPA,
						  &hw_ops, k_aux_specs,
						  VENICE_IPA_SMMU_SID_COUNT - 1u,
						  VENICE_IPA_SMMU_SID_COUNT - 1u,
						  true, &aux_lease);
		if (vrc != VENICE_SMMU_OK) {
			(void)venice_smmu_release_bundle_ex(dev->smmu_gstate, &hw_ops, &ap_lease, true);
			dev->smmu.last_rc = ipa_vsmmu_err_to_ipa(vrc);
			return dev->smmu.last_rc;
		}
		vrc = venice_smmu_program_lease(&hw_ops, &aux_lease, NULL,
						0u, 0u, 0u, 0u, false, true);
		if (vrc != VENICE_SMMU_OK) {
			(void)venice_smmu_release_bundle_ex(dev->smmu_gstate, &hw_ops, &aux_lease, true);
			(void)venice_smmu_release_bundle_ex(dev->smmu_gstate, &hw_ops, &ap_lease, true);
			dev->smmu.last_rc = ipa_vsmmu_err_to_ipa(vrc);
			return dev->smmu.last_rc;
		}
		dev->smmu.aux_lease = aux_lease;
		dev->smmu.aux_bound = true;
	}

	dev->smmu.page_size       = ap_lease.smmu_pgsz;
	dev->smmu.global_pages    = ap_lease.global_pages;
	dev->smmu.smr_idx         = ap_lease.smrs[0];
	dev->smmu.cb_idx          = ap_lease.cbs[0];
	dev->smmu.bound_sid_count = VENICE_IPA_SMMU_SID_COUNT;
	dev->smmu.bound_sids[0]   = VENICE_IPA_SMMU_SID_AP;
	dev->smmu.bound_sids[1]   = VENICE_IPA_SMMU_SID_WLAN;
	dev->smmu.bound_sids[2]   = VENICE_IPA_SMMU_SID_UC;
	dev->smmu.bound_sids[3]   = VENICE_IPA_SMMU_SID_11AD;
	dev->smmu.tbl_pa          = ttbr0_pa_per_cb[0];
	dev->smmu.iova_base       = iova_base;
	dev->smmu.mapped_pages    = num_pages;
	dev->smmu.lease           = ap_lease;
	dev->smmu.bound           = true;
	dev->smmu.restored        = false;
	dev->smmu.last_rc         = IPA_OK;
	ipa_log(dev, "VENICE-IPA-V8: smmu_partition_bound=1 smrs=22..25 cbs=22..25\n");
	return IPA_OK;
}

int
venice_ipa_smmu_check_faults(struct venice_ipa_dev *dev,
			     uint32_t *sgfsr_out, uint32_t *cb_fsr_out,
			     uint64_t *cb_far_out)
{
	uint32_t sgfsr, cb_fsr = 0u;
	uint64_t cb_far = 0ULL;

	if (dev == NULL || !dev->initialized || dev->ops.rd32 == NULL) {
		return IPA_EINVAL;
	}
	sgfsr = ipa_rd32(dev, VENICE_IPA_SMMU_PA + VSMMU_GR0_SGFSR);
	dev->smmu.sgfsr = sgfsr;
	if (dev->smmu.bound) {
		uint64_t cb_pa = VENICE_IPA_SMMU_PA +
				 (uint64_t)(dev->smmu.global_pages + dev->smmu.cb_idx) *
				 (uint64_t)dev->smmu.page_size;
		cb_fsr = ipa_rd32(dev, cb_pa + VSMMU_CB_FSR);
		dev->smmu.cb_fsr = cb_fsr;
		if (cb_fsr != 0u) {
			uint32_t lo = ipa_rd32(dev, cb_pa + VSMMU_CB_FAR_LO);
			uint32_t hi = ipa_rd32(dev, cb_pa + VSMMU_CB_FAR_HI);
			cb_far = (uint64_t)lo | ((uint64_t)hi << 32);
			dev->smmu.cb_far = cb_far;
			dev->smmu.cb_fsynr0 = ipa_rd32(dev, cb_pa + VSMMU_CB_FSYNR0);
		}
	}
	if (sgfsr_out != NULL) {
		*sgfsr_out = sgfsr;
	}
	if (cb_fsr_out != NULL) {
		*cb_fsr_out = cb_fsr;
	}
	if (cb_far_out != NULL) {
		*cb_far_out = cb_far;
	}
	return (sgfsr != 0u || cb_fsr != 0u) ? IPA_EIO : IPA_OK;
}

int
venice_ipa_smmu_restore(struct venice_ipa_dev *dev)
{
	struct venice_smmu_hw_ops hw_ops;
	int rc1 = VENICE_SMMU_OK, rc2 = VENICE_SMMU_OK;

	if (dev == NULL || !dev->initialized) {
		return IPA_EINVAL;
	}
	if (!dev->smmu.bound && !dev->smmu.aux_bound) {
		dev->smmu.restored = true;
		return IPA_OK;
	}
	if (dev->ops.wr32 == NULL || dev->ops.rd32 == NULL) {
		return IPA_EINVAL;
	}

	hw_ops.ctx = dev;
	hw_ops.rd32 = ipa_smmu_hw_rd32;
	hw_ops.wr32 = ipa_smmu_hw_wr32;
	hw_ops.udelay = ipa_smmu_hw_udelay;

	if (dev->smmu.aux_bound) {
		rc2 = venice_smmu_release_bundle_ex(dev->smmu_gstate, &hw_ops,
						    &dev->smmu.aux_lease, true);
		dev->smmu.aux_bound = false;
	}
	if (dev->smmu.bound) {
		rc1 = venice_smmu_release_bundle_ex(dev->smmu_gstate, &hw_ops,
						    &dev->smmu.lease, true);
		dev->smmu.bound = false;
	}
	dev->smmu.bound_sid_count = 0u;
	dev->smmu.restored = true;
	dev->smmu.last_rc = ipa_vsmmu_err_to_ipa((rc1 != VENICE_SMMU_OK) ? rc1 : rc2);
	return dev->smmu.last_rc;
}

/* =========================================================================
 * 5. GSI DMA Event & Channel Ring Engine (ESPI 4592 / 4815)
 * ========================================================================= */
int
venice_ipa_gsi_ev_init(struct ipa_gsi_ev_ring *ev, uint8_t ev_id,
		       struct ipa_gsi_ev_elem *elems, uint32_t num_elems,
		       uint64_t ring_iova, uint32_t poll_limit)
{
	if (ev == NULL || elems == NULL || ring_iova == 0ULL) {
		return IPA_EINVAL;
	}
	if (num_elems < IPA_GSI_RING_MIN_ELEMS || num_elems > IPA_GSI_RING_MAX_ELEMS ||
	    !ipa_is_pow2_u32(num_elems)) {
		return IPA_EINVAL;
	}
	if ((((uintptr_t)elems) & 0xfu) != 0u || (ring_iova & 0xfULL) != 0ULL) {
		return IPA_EINVAL;
	}
	ipa_memzero(ev, sizeof(*ev));
	ipa_memzero(elems, (size_t)num_elems * sizeof(*elems));
	ev->ev_id      = ev_id;
	ev->elems      = elems;
	ev->ring_iova  = ring_iova;
	ev->num_elems  = num_elems;
	ev->ring_bytes = num_elems * (uint32_t)sizeof(*elems);
	ev->rp         = ring_iova;
	ev->wp         = ring_iova;
	ev->poll_limit = (poll_limit > 0u) ? poll_limit : IPA_POLL_LIMIT_DEFAULT;
	return IPA_OK;
}

int
venice_ipa_gsi_ch_init(struct ipa_gsi_ch_ring *ch, uint8_t ch_id,
		       uint8_t ev_id, uint8_t dir,
		       struct ipa_gsi_tre *tres, uint32_t num_elems,
		       uint64_t ring_iova, uint32_t poll_limit)
{
	if (ch == NULL || tres == NULL || ring_iova == 0ULL || dir > 1u) {
		return IPA_EINVAL;
	}
	if (num_elems < IPA_GSI_RING_MIN_ELEMS || num_elems > IPA_GSI_RING_MAX_ELEMS ||
	    !ipa_is_pow2_u32(num_elems)) {
		return IPA_EINVAL;
	}
	if ((((uintptr_t)tres) & 0xfu) != 0u || (ring_iova & 0xfULL) != 0ULL) {
		return IPA_EINVAL;
	}
	ipa_memzero(ch, sizeof(*ch));
	ipa_memzero(tres, (size_t)num_elems * sizeof(*tres));
	ch->ch_id      = ch_id;
	ch->ev_id      = ev_id;
	ch->dir        = dir;
	ch->tres       = tres;
	ch->ring_iova  = ring_iova;
	ch->num_elems  = num_elems;
	ch->ring_bytes = num_elems * (uint32_t)sizeof(*tres);
	ch->rp         = ring_iova;
	ch->wp         = ring_iova;
	ch->poll_limit = (poll_limit > 0u) ? poll_limit : IPA_POLL_LIMIT_DEFAULT;
	return IPA_OK;
}

static bool
ipa_gsi_wait_ch_state(const struct venice_ipa_dev *dev, uint32_t cntxt0_off,
		      uint32_t target_state, uint32_t poll_limit)
{
	uint32_t lim = ipa_effective_poll_limit(dev, poll_limit);
	for (uint32_t i = 0u; i < lim; i++) {
		uint32_t v = ipa_rd32(dev, VENICE_IPA_GSI_BASE_PA + cntxt0_off);
		uint32_t st = (v >> GSI_CH_CNTXT0_STATE_SHIFT) & GSI_CH_CNTXT0_STATE_MASK;
		if (st == target_state) {
			return true;
		}
		if (st == GSI_CH_STATE_ERROR && target_state != GSI_CH_STATE_NOT_ALLOCATED) {
			return false;
		}
	}
	return false;
}

int
venice_ipa_gsi_ev_hw_start(struct venice_ipa_dev *dev, struct ipa_gsi_ev_ring *ev)
{
	uint32_t ee_base, c0;
	uint64_t end_db;
	int rc;

	rc = ipa_require_gate(dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	if (ev == NULL || ev->elems == NULL || dev->ops.rd32 == NULL || dev->ops.wr32 == NULL) {
		return IPA_EINVAL;
	}
	if (ev->started) {
		return IPA_EBUSY;
	}

	ee_base = ipa_effective_ee_base(dev);
	ipa_clean(dev, (uintptr_t)ev->elems, (uintptr_t)ev->elems + ev->ring_bytes);
	ipa_barrier(dev);

	c0 = (0x01u << GSI_EV_CNTXT0_TYPE_SHIFT) |
	     (0x01u << GSI_EV_CNTXT0_INTYPE_SHIFT) |
	     (16u << GSI_EV_CNTXT0_ESIZE_SHIFT);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_CNTXT(ee_base, ev->ev_id, GSI_CNTXT_0), c0);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_CNTXT(ee_base, ev->ev_id, GSI_CNTXT_1_R_LENGTH),
		 ev->ring_bytes & GSI_EV_CNTXT1_RLEN_MASK);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_CNTXT(ee_base, ev->ev_id, GSI_CNTXT_2_R_BASE_LSB),
		 (uint32_t)ev->ring_iova);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_CNTXT(ee_base, ev->ev_id, GSI_CNTXT_3_R_BASE_MSB),
		 (uint32_t)(ev->ring_iova >> 32));
	ipa_barrier(dev);

	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_CH_CMD(ee_base),
		 (GSI_CH_CMD_ALLOCATE << GSI_CMD_OPCODE_SHIFT) | ev->ev_id);
	if (!ipa_gsi_wait_ch_state(dev, GSI_V5_EV_CNTXT(ee_base, ev->ev_id, GSI_CNTXT_0),
				   GSI_CH_STATE_ALLOCATED, ev->poll_limit)) {
		return IPA_ETIMEDOUT;
	}
	ev->allocated = true;

	end_db = ev->ring_iova + (uint64_t)(ev->ring_bytes - 16u);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_DB_LO(ee_base, ev->ev_id), (uint32_t)end_db);
	ipa_barrier(dev);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_DB_HI(ee_base, ev->ev_id), (uint32_t)(end_db >> 32));
	ipa_barrier(dev);

	ev->wp = end_db;
	ev->rp = ev->ring_iova;
	ev->started = true;
	return IPA_OK;
}

int
venice_ipa_gsi_ch_hw_start(struct venice_ipa_dev *dev, struct ipa_gsi_ch_ring *ch)
{
	uint32_t ee_base, c0;
	int rc;

	rc = ipa_require_gate(dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	if (ch == NULL || ch->tres == NULL || dev->ops.rd32 == NULL || dev->ops.wr32 == NULL) {
		return IPA_EINVAL;
	}
	if (ch->started) {
		return IPA_EBUSY;
	}

	ee_base = ipa_effective_ee_base(dev);
	ipa_clean(dev, (uintptr_t)ch->tres, (uintptr_t)ch->tres + ch->ring_bytes);
	ipa_barrier(dev);

	c0 = (GSI_CH_PROTO_GPI << GSI_CH_CNTXT0_PROTO_SHIFT) |
	     ((uint32_t)(ch->dir & 1u) << GSI_CH_CNTXT0_DIR_SHIFT) |
	     (16u << GSI_CH_CNTXT0_ESIZE_SHIFT);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CNTXT(ee_base, ch->ch_id, GSI_CNTXT_0), c0);
	/* gsi_ver >= 0x0a (SM8950 gsi_ver=0x0f): ERINDEX lives in CH_CNTXT_1[31:24]! */
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CNTXT(ee_base, ch->ch_id, GSI_CNTXT_1_R_LENGTH),
		 (((uint32_t)ch->ev_id) << GSI_CH_CNTXT1_ERINDEX_SHIFT) |
		 (ch->ring_bytes & GSI_CH_CNTXT1_RLEN_MASK));
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CNTXT(ee_base, ch->ch_id, GSI_CNTXT_2_R_BASE_LSB),
		 (uint32_t)ch->ring_iova);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CNTXT(ee_base, ch->ch_id, GSI_CNTXT_3_R_BASE_MSB),
		 (uint32_t)(ch->ring_iova >> 32));
	ipa_barrier(dev);

	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CMD(ee_base),
		 (GSI_CH_CMD_ALLOCATE << GSI_CMD_OPCODE_SHIFT) | ch->ch_id);
	if (!ipa_gsi_wait_ch_state(dev, GSI_V5_CH_CNTXT(ee_base, ch->ch_id, GSI_CNTXT_0),
				   GSI_CH_STATE_ALLOCATED, ch->poll_limit)) {
		return IPA_ETIMEDOUT;
	}
	ch->allocated = true;

	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CMD(ee_base),
		 (GSI_CH_CMD_START << GSI_CMD_OPCODE_SHIFT) | ch->ch_id);
	if (!ipa_gsi_wait_ch_state(dev, GSI_V5_CH_CNTXT(ee_base, ch->ch_id, GSI_CNTXT_0),
				   GSI_CH_STATE_STARTED, ch->poll_limit)) {
		ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CMD(ee_base),
			 (GSI_CH_CMD_DE_ALLOC << GSI_CMD_OPCODE_SHIFT) | ch->ch_id);
		ch->allocated = false;
		return IPA_ETIMEDOUT;
	}
	ch->started = true;
	return IPA_OK;
}

int
venice_ipa_gsi_ch_hw_stop(struct venice_ipa_dev *dev, struct ipa_gsi_ch_ring *ch)
{
	uint32_t ee_base;
	bool stop_ok = true, dealloc_ok = true;

	if (dev == NULL || ch == NULL) {
		return IPA_EINVAL;
	}
	if (!ch->allocated && !ch->started) {
		return IPA_OK;
	}
	if (dev->ops.rd32 == NULL || dev->ops.wr32 == NULL) {
		return IPA_EINVAL;
	}
	ee_base = ipa_effective_ee_base(dev);

	if (ch->started) {
		ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CMD(ee_base),
			 (GSI_CH_CMD_STOP << GSI_CMD_OPCODE_SHIFT) | ch->ch_id);
		stop_ok = ipa_gsi_wait_ch_state(dev, GSI_V5_CH_CNTXT(ee_base, ch->ch_id, GSI_CNTXT_0),
						GSI_CH_STATE_STOPPED, ch->poll_limit);
		ch->started = false;
	}
	if (ch->allocated) {
		ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_CMD(ee_base),
			 (GSI_CH_CMD_DE_ALLOC << GSI_CMD_OPCODE_SHIFT) | ch->ch_id);
		dealloc_ok = ipa_gsi_wait_ch_state(dev, GSI_V5_CH_CNTXT(ee_base, ch->ch_id, GSI_CNTXT_0),
						   GSI_CH_STATE_NOT_ALLOCATED, ch->poll_limit);
		ch->allocated = false;
	}
	ch->in_flight = 0u;
	ch->rp = ch->ring_iova;
	ch->wp = ch->ring_iova;
	return (stop_ok && dealloc_ok) ? IPA_OK : IPA_ETIMEDOUT;
}

int
venice_ipa_gsi_ev_hw_stop(struct venice_ipa_dev *dev, struct ipa_gsi_ev_ring *ev)
{
	uint32_t ee_base;
	bool ok;

	if (dev == NULL || ev == NULL) {
		return IPA_EINVAL;
	}
	if (!ev->allocated && !ev->started) {
		return IPA_OK;
	}
	if (dev->ops.rd32 == NULL || dev->ops.wr32 == NULL) {
		return IPA_EINVAL;
	}
	ee_base = ipa_effective_ee_base(dev);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_CH_CMD(ee_base),
		 (GSI_CH_CMD_DE_ALLOC << GSI_CMD_OPCODE_SHIFT) | ev->ev_id);
	ok = ipa_gsi_wait_ch_state(dev, GSI_V5_EV_CNTXT(ee_base, ev->ev_id, GSI_CNTXT_0),
				   GSI_CH_STATE_NOT_ALLOCATED, ev->poll_limit);
	ev->allocated = false;
	ev->started = false;
	ev->rp = ev->ring_iova;
	ev->wp = ev->ring_iova;
	return ok ? IPA_OK : IPA_ETIMEDOUT;
}

int
venice_ipa_gsi_submit_tre(struct venice_ipa_dev *dev,
			  struct ipa_gsi_ch_ring *ch,
			  uint64_t buf_iova, uint16_t len,
			  uint8_t tre_type, uint16_t flags,
			  void *cpu_buf_for_clean)
{
	uint32_t ee_base, slot_idx;
	uint64_t next_wp;
	struct ipa_gsi_tre *tre;
	int rc;

	rc = ipa_require_gate(dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	if (ch == NULL || !ch->started || ch->tres == NULL || len == 0u || buf_iova == 0ULL) {
		return IPA_EINVAL;
	}
	if (dev->ops.wr32 == NULL) {
		return IPA_EINVAL;
	}
	if (ch->in_flight >= ch->num_elems - 1u) {
		ch->full_drops++;
		return IPA_ENOSPC;
	}

	slot_idx = (uint32_t)((ch->wp - ch->ring_iova) / 16ULL);
	if (slot_idx >= ch->num_elems) {
		return IPA_ESTATE;
	}

	/* 1. For TX payload (TO_GSI / OUTBOUND = 1), clean buffer to RAM first */
	if (cpu_buf_for_clean != NULL && ch->dir == GSI_CH_DIR_OUTBOUND) {
		ipa_clean(dev, (uintptr_t)cpu_buf_for_clean,
			  (uintptr_t)cpu_buf_for_clean + (uintptr_t)len);
	}

	tre = &ch->tres[slot_idx];
	tre->addr_lo  = (uint32_t)buf_iova;
	tre->addr_hi  = (uint32_t)(buf_iova >> 32);
	tre->len_resv = (uint32_t)len;
	tre->ctrl     = ((uint32_t)tre_type << 16) | (uint32_t)flags;

	ipa_clean(dev, (uintptr_t)tre, (uintptr_t)(tre + 1));
	ipa_barrier(dev);

	next_wp = ch->wp + 16ULL;
	if (next_wp >= ch->ring_iova + (uint64_t)ch->ring_bytes) {
		next_wp = ch->ring_iova;
		ch->wraps++;
	}
	ch->wp = next_wp;
	ch->in_flight++;
	ch->submitted++;

	ee_base = ipa_effective_ee_base(dev);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_DB_LO(ee_base, ch->ch_id),
		 (uint32_t)next_wp);
	ipa_barrier(dev);
	ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_CH_DB_HI(ee_base, ch->ch_id),
		 (uint32_t)(next_wp >> 32));
	ipa_barrier(dev);
	return IPA_OK;
}

int
venice_ipa_gsi_poll_ev(struct venice_ipa_dev *dev,
		       struct ipa_gsi_ev_ring *ev,
		       struct ipa_gsi_ch_ring *ch,
		       struct ipa_gsi_ev_elem *elem_out,
		       void *cpu_buf_for_inval, uint32_t inval_len)
{
	uint32_t ee_base, lim;
	int rc;

	rc = ipa_require_gate(dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	if (ev == NULL || !ev->started || ev->elems == NULL ||
	    dev->ops.rd32 == NULL || dev->ops.wr32 == NULL) {
		return IPA_EINVAL;
	}

	ee_base = ipa_effective_ee_base(dev);
	lim = ipa_effective_poll_limit(dev, ev->poll_limit);

	for (uint32_t i = 0u; i < lim; i++) {
		uint32_t hw_rp_lo = ipa_rd32(dev, VENICE_IPA_GSI_BASE_PA +
					     GSI_V5_EV_CNTXT(ee_base, ev->ev_id, GSI_CNTXT_4_RP_LSB));
		uint32_t hw_rp_hi = ipa_rd32(dev, VENICE_IPA_GSI_BASE_PA +
					     GSI_V5_EV_CNTXT(ee_base, ev->ev_id, GSI_CNTXT_5_RP_MSB));
		uint64_t hw_rp = (uint64_t)hw_rp_lo | ((uint64_t)hw_rp_hi << 32);

		if (hw_rp == ev->rp) {
			continue;
		}
		if (hw_rp < ev->ring_iova || hw_rp >= ev->ring_iova + (uint64_t)ev->ring_bytes ||
		    ((hw_rp - ev->ring_iova) & 0xfULL) != 0ULL) {
			ev->errors++;
			return IPA_EPROTO;
		}

		uint32_t idx = (uint32_t)((ev->rp - ev->ring_iova) / 16ULL);
		struct ipa_gsi_ev_elem *el = &ev->elems[idx];

		ipa_barrier(dev);
		ipa_inval(dev, (uintptr_t)el, (uintptr_t)(el + 1));

		if (elem_out != NULL) {
			*elem_out = *el;
		}
		uint8_t code  = GSI_EV_ELEM_CODE(el);
		uint8_t etype = GSI_EV_ELEM_TYPE(el);
		uint8_t chid  = GSI_EV_ELEM_CHID(el);
		uint32_t xlen = GSI_EV_ELEM_LEN(el);

		uint64_t consumed_rp = ev->rp;
		uint64_t next_rp = consumed_rp + 16ULL;
		if (next_rp >= ev->ring_iova + (uint64_t)ev->ring_bytes) {
			next_rp = ev->ring_iova;
		}
		ev->rp = next_rp;
		ev->wp = consumed_rp;
		ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_DB_LO(ee_base, ev->ev_id),
			 (uint32_t)consumed_rp);
		ipa_barrier(dev);
		ipa_wr32(dev, VENICE_IPA_GSI_BASE_PA + GSI_V5_EV_DB_HI(ee_base, ev->ev_id),
			 (uint32_t)(consumed_rp >> 32));
		ipa_barrier(dev);

		if (ch != NULL) {
			if (chid != ch->ch_id) {
				ev->errors++;
				return IPA_EPROTO;
			}
			if (ch->in_flight > 0u) {
				uint64_t next_ch_rp = ch->rp + 16ULL;
				if (next_ch_rp >= ch->ring_iova + (uint64_t)ch->ring_bytes) {
					next_ch_rp = ch->ring_iova;
				}
				ch->rp = next_ch_rp;
				ch->in_flight--;
				ch->completed++;
			}
		}

		if (cpu_buf_for_inval != NULL && inval_len > 0u) {
			uint32_t inv = (xlen > 0u && xlen < inval_len) ? xlen : inval_len;
			ipa_inval(dev, (uintptr_t)cpu_buf_for_inval,
				  (uintptr_t)cpu_buf_for_inval + (uintptr_t)inv);
		}

		if (etype == GSI_EV_TYPE_XFER_COMP || etype == GSI_EV_TYPE_IMMD_CMD) {
			if (code == GSI_EVT_CODE_EOT || code == GSI_EVT_CODE_EOB ||
			    code == GSI_EVT_CODE_SUCCESS) {
				ev->completions++;
				return IPA_OK;
			}
			ev->errors++;
			return IPA_EIO;
		}
		ev->errors++;
		return IPA_EPROTO;
	}
	return IPA_ETIMEDOUT;
}

/* =========================================================================
 * 6. QMAP v5 Codec & Dual-PDN Demux (pdp_ip0 mux_id=1, pdp_ip1 mux_id=2)
 * ========================================================================= */
static int
venice_ipa_qmap_validate_ip_ext(const uint8_t *pkt, uint32_t len,
				uint8_t *ip_ver_out, uint32_t *ip_exact_len_out)
{
	uint8_t ver;
	uint32_t exact_len;

	if (pkt == NULL || len == 0u) {
		return IPA_EBADMSG;
	}
	ver = (uint8_t)((pkt[0] >> 4) & 0x0fu);
	if (ver == 4u) {
		uint32_t ihl, total_len;
		if (len < 20u) {
			return IPA_EBADMSG;
		}
		ihl = (uint32_t)(pkt[0] & 0x0fu) * 4u;
		total_len = (uint32_t)ipa_rd_be16(pkt + 2u);
		if (ihl < 20u || total_len < ihl || total_len > len) {
			return IPA_EBADMSG;
		}
		exact_len = total_len;
	} else if (ver == 6u) {
		uint32_t pay_len;
		if (len < 40u) {
			return IPA_EBADMSG;
		}
		pay_len = (uint32_t)ipa_rd_be16(pkt + 4u);
		if (pay_len > len - 40u) {
			return IPA_EBADMSG;
		}
		exact_len = 40u + pay_len;
	} else {
		return IPA_EPROTO;
	}
	if (ip_ver_out != NULL) {
		*ip_ver_out = ver;
	}
	if (ip_exact_len_out != NULL) {
		*ip_exact_len_out = exact_len;
	}
	return IPA_OK;
}

int
venice_ipa_qmap_validate_ip(const uint8_t *pkt, uint32_t len, uint8_t *ip_ver_out)
{
	return venice_ipa_qmap_validate_ip_ext(pkt, len, ip_ver_out, NULL);
}

int
venice_ipa_qmap_encode(uint8_t mux_id, bool is_cmd, bool use_v5_csum,
		       bool csum_req, const uint8_t *payload,
		       uint32_t payload_len, uint8_t *out,
		       uint32_t out_cap, uint32_t *out_len)
{
	uint32_t hdr_len, pad_len, wire_pkt_len;

	if (payload == NULL || out == NULL || out_len == NULL || payload_len == 0u) {
		return IPA_EINVAL;
	}
	if (mux_id < IPA_QMAP_MUX_MIN || mux_id > IPA_QMAP_MUX_MAX) {
		return IPA_EINVAL;
	}
	if (!is_cmd) {
		int rc = venice_ipa_qmap_validate_ip(payload, payload_len, NULL);
		if (rc != IPA_OK) {
			return rc;
		}
	}
	pad_len = (4u - (payload_len & 3u)) & 3u;
	if (payload_len > 0xffffu - pad_len) {
		return IPA_ENOSPC;
	}
	wire_pkt_len = payload_len + pad_len;
	hdr_len = IPA_QMAP_HDR_LEN + (use_v5_csum ? IPA_QMAP_V5_EXT_LEN : 0u);
	if (out_cap < hdr_len || wire_pkt_len > out_cap - hdr_len) {
		return IPA_ENOSPC;
	}

	out[0] = (uint8_t)((is_cmd ? IPA_QMAP_F_CD : 0u) |
			   (use_v5_csum ? IPA_QMAP_F_NEXT_HDR : 0u) |
			   (pad_len & IPA_QMAP_F_PAD_MASK));
	out[1] = mux_id;
	ipa_wr_be16(out + 2u, (uint16_t)wire_pkt_len);

	if (use_v5_csum) {
		out[4] = (uint8_t)(IPA_QMAP_V5_HDR_CSUM << 1);
		out[5] = (uint8_t)(csum_req ? IPA_QMAP_V5_CSUM_FLAG : 0u);
		out[6] = 0u;
		out[7] = 0u;
	}
	ipa_memcpy(out + hdr_len, payload, payload_len);
	if (pad_len > 0u) {
		ipa_memzero(out + hdr_len + payload_len, pad_len);
	}
	*out_len = hdr_len + wire_pkt_len;
	return IPA_OK;
}

int
venice_ipa_qmap_decode_one(const uint8_t *in, uint32_t len,
			   struct ipa_qmap_frame *frame, uint32_t *consumed)
{
	uint8_t b0, mux_id, pad_len, ip_ver = 0u;
	uint16_t wire_pkt_len;
	bool is_cmd, next_hdr, has_csum = false, csum_flag = false;
	uint32_t offset = IPA_QMAP_HDR_LEN;

	if (in == NULL || frame == NULL || consumed == NULL) {
		return IPA_EINVAL;
	}
	if (len < IPA_QMAP_HDR_LEN) {
		return IPA_EBADMSG;
	}

	b0           = in[0];
	is_cmd       = ((b0 & IPA_QMAP_F_CD) != 0u);
	next_hdr     = ((b0 & IPA_QMAP_F_NEXT_HDR) != 0u);
	pad_len      = (uint8_t)(b0 & IPA_QMAP_F_PAD_MASK);
	mux_id       = in[1];
	wire_pkt_len = ipa_rd_be16(in + 2u);

	if ((!is_cmd && mux_id < IPA_QMAP_MUX_MIN) || mux_id > IPA_QMAP_MUX_MAX) {
		return IPA_EPROTO;
	}

	if (next_hdr) {
		uint32_t ext_count = 0u;
		bool more = true;
		while (more) {
			if (ext_count >= 4u) {
				return IPA_EPROTO;
			}
			if (offset > len || len - offset < IPA_QMAP_V5_EXT_LEN) {
				return IPA_EBADMSG;
			}
			uint8_t ext_b0 = in[offset];
			more = ((ext_b0 & 0x01u) != 0u);
			uint8_t htype = (uint8_t)((ext_b0 >> 1) & 0x7fu);
			if (htype == IPA_QMAP_V5_HDR_CSUM) {
				has_csum = true;
				csum_flag = ((in[offset + 1u] & IPA_QMAP_V5_CSUM_FLAG) != 0u);
			}
			offset += IPA_QMAP_V5_EXT_LEN;
			ext_count++;
		}
	}

	if (wire_pkt_len == 0u || wire_pkt_len > len - offset) {
		return IPA_EBADMSG;
	}
	if ((uint32_t)pad_len >= (uint32_t)wire_pkt_len) {
		return IPA_EBADMSG;
	}
	uint32_t eff_payload_len = (uint32_t)wire_pkt_len - (uint32_t)pad_len;
	if (!is_cmd) {
		int rc = venice_ipa_qmap_validate_ip_ext(in + offset, eff_payload_len,
							 &ip_ver, &eff_payload_len);
		if (rc != IPA_OK) {
			return rc;
		}
	}

	frame->mux_id            = mux_id;
	frame->is_cmd            = is_cmd;
	frame->has_v5_csum       = has_csum;
	frame->csum_valid_or_req = csum_flag;
	frame->pad_len           = pad_len;
	frame->wire_pkt_len      = wire_pkt_len;
	frame->payload           = in + offset;
	frame->payload_len       = eff_payload_len;
	frame->ip_version        = ip_ver;
	*consumed                = offset + (uint32_t)wire_pkt_len;
	return IPA_OK;
}

int
venice_ipa_qmap_decode_agg(const uint8_t *in, uint32_t len,
			   struct ipa_qmap_frame *frames, uint32_t max_frames,
			   uint32_t *count_out)
{
	uint32_t pos = 0u, count = 0u;

	if (in == NULL || frames == NULL || count_out == NULL || max_frames == 0u) {
		return IPA_EINVAL;
	}
	while (pos < len) {
		uint32_t step = 0u;
		int rc;
		if (count >= max_frames) {
			return IPA_ENOSPC;
		}
		rc = venice_ipa_qmap_decode_one(in + pos, len - pos, &frames[count], &step);
		if (rc != IPA_OK || step == 0u) {
			return (rc != IPA_OK) ? rc : IPA_EBADMSG;
		}
		pos += step;
		count++;
	}
	*count_out = count;
	return IPA_OK;
}

int
venice_ipa_mux_set_link(struct ipa_qmap_mux *mux,
			bool wda_qmap_v5_ready, bool carrier_up)
{
	if (mux == NULL) {
		return IPA_EINVAL;
	}
	if (carrier_up && !wda_qmap_v5_ready) {
		mux->wda_qmap_v5_ready = false;
		mux->carrier_up = false;
		return IPA_ESTATE;
	}
	mux->wda_qmap_v5_ready = wda_qmap_v5_ready;
	mux->carrier_up = carrier_up;
	return IPA_OK;
}

static struct ipa_qmap_mux *
ipa_find_mux(struct venice_ipa_dev *dev, uint8_t mux_id)
{
	if (mux_id == IPA_QMAP_MUX_PDP0) {
		return &dev->mux_pdp0;
	}
	if (mux_id == IPA_QMAP_MUX_IMS) {
		return &dev->mux_ims;
	}
	return NULL;
}

static struct venice_ipa_pdp_if *
ipa_find_pdp_if(struct venice_ipa_dev *dev, uint8_t mux_id)
{
	for (uint32_t i = 0u; i < VENICE_PDP_IF_COUNT; i++) {
		if (dev->pdp[i].mux_id == mux_id) {
			return &dev->pdp[i];
		}
	}
	return NULL;
}

int
venice_ipa_tx_pdp(struct venice_ipa_dev *dev, uint8_t mux_id,
		  const uint8_t *ip_pkt, uint32_t ip_len,
		  uint8_t *dma_tx_buf, uint32_t dma_tx_cap,
		  uint64_t dma_tx_iova)
{
	struct ipa_qmap_mux *mux;
	uint32_t wire_len = 0u;
	int rc;

	rc = ipa_require_gate(dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	mux = ipa_find_mux(dev, mux_id);
	if (mux == NULL || ip_pkt == NULL || dma_tx_buf == NULL ||
	    ip_len == 0u || dma_tx_iova == 0ULL) {
		return IPA_EINVAL;
	}
	if (!mux->carrier_up || !mux->wda_qmap_v5_ready) {
		mux->stats.tx_drop_gate++;
		return IPA_ESTATE;
	}
	if (ip_len > mux->mtu) {
		mux->stats.tx_drop_mtu++;
		return IPA_ENOSPC;
	}
	if (dma_tx_cap > 0xffffu) {
		dma_tx_cap = 0xffffu;
	}
	rc = venice_ipa_qmap_encode(mux->mux_id, false, mux->use_v5_csum,
				    mux->use_v5_csum, ip_pkt, ip_len,
				    dma_tx_buf, dma_tx_cap, &wire_len);
	if (rc != IPA_OK) {
		mux->stats.tx_drop_err++;
		return rc;
	}
	rc = venice_ipa_gsi_submit_tre(dev, &dev->tx_ch, dma_tx_iova,
				       (uint16_t)wire_len, GSI_TRE_TYPE_XFER,
				       GSI_TRE_FLAG_IEOT | GSI_TRE_FLAG_BEI,
				       dma_tx_buf);
	if (rc != IPA_OK) {
		mux->stats.tx_drop_err++;
		return rc;
	}
	mux->stats.tx_ok++;
	mux->stats.tx_bytes += ip_len;
	return IPA_OK;
}

int
venice_ipa_rx_demux(struct venice_ipa_dev *dev,
		    const uint8_t *agg_buf, uint32_t agg_len,
		    uint32_t *delivered_out)
{
	struct ipa_qmap_frame frames[IPA_QMAP_MAX_AGG_FRAMES];
	uint32_t count = 0u, delivered = 0u;
	int rc;

	if (dev == NULL || !dev->initialized || agg_buf == NULL || agg_len == 0u) {
		return IPA_EINVAL;
	}
	rc = venice_ipa_qmap_decode_agg(agg_buf, agg_len, frames,
					IPA_QMAP_MAX_AGG_FRAMES, &count);
	if (rc != IPA_OK) {
		dev->mux_pdp0.stats.rx_drop_bad++;
		return rc;
	}
	for (uint32_t i = 0u; i < count; i++) {
		struct ipa_qmap_mux *mux;
		if (frames[i].is_cmd && frames[i].mux_id == 0u) {
			dev->mux_pdp0.stats.rx_cmd++;
			continue;
		}
		mux = ipa_find_mux(dev, frames[i].mux_id);
		if (mux == NULL) {
			dev->mux_pdp0.stats.rx_drop_mux++;
			continue;
		}
		if (!mux->carrier_up || !mux->wda_qmap_v5_ready) {
			mux->stats.rx_drop_gate++;
			continue;
		}
		if (frames[i].is_cmd) {
			mux->stats.rx_cmd++;
			continue;
		}
		if (frames[i].payload_len > mux->mtu || mux->rx_cb == NULL) {
			mux->stats.rx_drop_bad++;
			continue;
		}
		rc = mux->rx_cb(mux->rx_ctx, mux->mux_id, frames[i].payload,
				frames[i].payload_len, frames[i].ip_version);
		if (rc == IPA_OK) {
			mux->stats.rx_ok++;
			mux->stats.rx_bytes += frames[i].payload_len;
			delivered++;
		} else {
			mux->stats.rx_drop_bad++;
		}
	}
	if (delivered_out != NULL) {
		*delivered_out = delivered;
	}
	return IPA_OK;
}

/* =========================================================================
 * 7. PDP Raw-IP ifnet State Machine (pdp_ip0 mux_id=1, pdp_ip1 mux_id=2)
 * ========================================================================= */
int
venice_ipa_pdp_if_init_state(struct venice_ipa_dev *dev, uint32_t unit,
			     uint8_t mux_id, bool is_ims, uint16_t mtu)
{
	struct venice_ipa_pdp_if *p;

	if (dev == NULL || unit >= VENICE_PDP_IF_COUNT ||
	    mux_id < IPA_QMAP_MUX_MIN || mux_id > IPA_QMAP_MUX_MAX ||
	    mtu < IPA_QMAP_MIN_MTU || mtu > IPA_QMAP_MAX_MTU) {
		return IPA_EINVAL;
	}
	p = &dev->pdp[unit];
	ipa_memzero(p, sizeof(*p));
	p->owner   = dev;
	p->is_ims  = is_ims;
	p->mux_id  = mux_id;
	p->unit    = unit;
	p->mtu     = mtu;
	p->flags   = (uint16_t)(VENICE_PDP_IFF_POINTOPOINT | VENICE_PDP_IFF_NOARP);
	ipa_copy_cstr(p->ifname, sizeof(p->ifname),
		      (unit == 0u) ? HKCELL_DEFAULT_PDP_IFNAME : HKCELL_DEFAULT_IMS_IFNAME);
	return IPA_OK;
}

#ifndef VENICE_IPA_HOST_TEST
static void ipa_kern_ifnet_sync_flags(struct venice_ipa_pdp_if *p);
static void ipa_kern_ifnet_sync_mtu(struct venice_ipa_pdp_if *p);
static int  ipa_kern_ifnet_rx_mbuf(struct venice_ipa_pdp_if *p,
				   const uint8_t *ip_pkt, uint32_t ip_len);
#endif

int
venice_ipa_pdp_if_set_carrier(struct venice_ipa_dev *dev, uint8_t mux_id, bool up)
{
	struct venice_ipa_pdp_if *p;
	struct ipa_qmap_mux *mux;

	if (dev == NULL || !dev->initialized) {
		return IPA_EINVAL;
	}
	p = ipa_find_pdp_if(dev, mux_id);
	mux = ipa_find_mux(dev, mux_id);
	if (p == NULL || mux == NULL) {
		return IPA_ENOENT;
	}
	if (up && !mux->wda_qmap_v5_ready) {
		return IPA_ESTATE;
	}
	if (up) {
		p->flags |= (uint16_t)(VENICE_PDP_IFF_UP | VENICE_PDP_IFF_RUNNING);
	} else {
		p->flags &= (uint16_t)~(VENICE_PDP_IFF_UP | VENICE_PDP_IFF_RUNNING);
	}
#ifndef VENICE_IPA_HOST_TEST
	ipa_kern_ifnet_sync_flags(p);
#endif
	return IPA_OK;
}

int
venice_ipa_pdp_if_tx_raw(struct venice_ipa_dev *dev, uint8_t mux_id,
			 const uint8_t *ip_pkt, uint32_t ip_len)
{
	struct venice_ipa_pdp_if *p;
	int rc;

	if (dev == NULL || !dev->initialized || ip_pkt == NULL || ip_len == 0u) {
		return IPA_EINVAL;
	}
	p = ipa_find_pdp_if(dev, mux_id);
	if (p == NULL) {
		return IPA_ENOENT;
	}
	if ((p->flags & (VENICE_PDP_IFF_UP | VENICE_PDP_IFF_RUNNING)) !=
	    (VENICE_PDP_IFF_UP | VENICE_PDP_IFF_RUNNING)) {
		p->stats.tx_drops++;
		return IPA_ESTATE;
	}
	if (ip_len > p->mtu) {
		p->stats.tx_drops++;
		return IPA_ENOSPC;
	}
	if (dev->tx_stage_buf == NULL || dev->tx_stage_cap == 0u || dev->tx_stage_iova == 0ULL) {
		p->stats.tx_errors++;
		return IPA_ESTATE;
	}
	rc = venice_ipa_tx_pdp(dev, mux_id, ip_pkt, ip_len,
			       dev->tx_stage_buf, dev->tx_stage_cap,
			       dev->tx_stage_iova);
	if (rc == IPA_OK) {
		p->stats.tx_packets++;
		p->stats.tx_bytes += ip_len;
	} else {
		p->stats.tx_errors++;
	}
	return rc;
}

int
venice_ipa_pdp_if_rx_inject(struct venice_ipa_dev *dev, uint8_t mux_id,
			    const uint8_t *ip_pkt, uint32_t ip_len,
			    uint8_t ip_ver)
{
	struct venice_ipa_pdp_if *p;
	uint8_t checked_ver = 0u;
	int rc;

	if (dev == NULL || !dev->initialized || ip_pkt == NULL || ip_len == 0u) {
		return IPA_EINVAL;
	}
	p = ipa_find_pdp_if(dev, mux_id);
	if (p == NULL) {
		return IPA_ENOENT;
	}
	if ((p->flags & (VENICE_PDP_IFF_UP | VENICE_PDP_IFF_RUNNING)) !=
	    (VENICE_PDP_IFF_UP | VENICE_PDP_IFF_RUNNING)) {
		p->stats.rx_drops++;
		return IPA_ESTATE;
	}
	if (ip_len > p->mtu) {
		p->stats.rx_drops++;
		return IPA_ENOSPC;
	}
	rc = venice_ipa_qmap_validate_ip(ip_pkt, ip_len, &checked_ver);
	if (rc != IPA_OK || (ip_ver != 0u && checked_ver != ip_ver)) {
		p->stats.rx_errors++;
		return (rc != IPA_OK) ? rc : IPA_EPROTO;
	}
#ifndef VENICE_IPA_HOST_TEST
	if (p->xnu_ifp != NULL) {
		rc = ipa_kern_ifnet_rx_mbuf(p, ip_pkt, ip_len);
		if (rc != IPA_OK) {
			p->stats.rx_errors++;
			return rc;
		}
	}
#endif
	p->stats.rx_packets++;
	p->stats.rx_bytes += ip_len;
	return IPA_OK;
}

/* =========================================================================
 * 8. venice_ipa_link.h ABI v1 Provider Wiring (p4-ipa-v6 -> p4-conn-v5/v6)
 * ========================================================================= */
void
venice_ipa_set_tx_stage(struct venice_ipa_dev *dev, uint8_t *buf,
			uint32_t cap, uint64_t iova)
{
	if (dev == NULL) {
		return;
	}
	dev->tx_stage_buf  = buf;
	dev->tx_stage_cap  = cap;
	dev->tx_stage_iova = iova;
}

static bool
ipa_link_is_hw_ready(void *ctx)
{
	const struct venice_ipa_dev *dev = (const struct venice_ipa_dev *)ctx;
	if (dev == NULL || !dev->initialized || !dev->active || dev->quiesced) {
		return false;
	}
	return dev->pas.running && dev->smmu.bound &&
	       dev->tx_ch.started && dev->rx_ch.started;
}

static int
ipa_link_tx_submit(void *ctx, const struct venice_ipa_tx_desc *desc)
{
	struct venice_ipa_dev *dev = (struct venice_ipa_dev *)ctx;
	struct ipa_qmap_mux *mux;
	struct venice_ipa_pdp_if *p;
	int rc;

	if (dev == NULL || desc == NULL || desc->qmap_buf == NULL || desc->qmap_len == 0u) {
		return VENICE_IPA_EINVAL;
	}
	if (!dev->initialized || !dev->active || dev->quiesced || !dev->tx_ch.started) {
		return VENICE_IPA_ESTATE;
	}
	mux = ipa_find_mux(dev, desc->mux_id);
	p = ipa_find_pdp_if(dev, desc->mux_id);
	if (mux == NULL || p == NULL) {
		return VENICE_IPA_ENOENT;
	}
	if (!mux->carrier_up || !mux->wda_qmap_v5_ready) {
		mux->stats.tx_drop_gate++;
		return VENICE_IPA_ESTATE;
	}
	if (dev->tx_stage_buf == NULL || dev->tx_stage_iova == 0ULL ||
	    desc->qmap_len > dev->tx_stage_cap || desc->qmap_len > 0xffffu) {
		mux->stats.tx_drop_err++;
		return VENICE_IPA_ENOSPC;
	}
	ipa_memcpy(dev->tx_stage_buf, desc->qmap_buf, desc->qmap_len);
	rc = venice_ipa_gsi_submit_tre(dev, &dev->tx_ch, dev->tx_stage_iova,
				       (uint16_t)desc->qmap_len, GSI_TRE_TYPE_XFER,
				       GSI_TRE_FLAG_IEOT | GSI_TRE_FLAG_BEI,
				       dev->tx_stage_buf);
	if (rc == IPA_OK) {
		mux->stats.tx_ok++;
		mux->stats.tx_bytes += desc->qmap_len;
		p->stats.tx_packets++;
		p->stats.tx_bytes += desc->qmap_len;
		return VENICE_IPA_OK;
	}
	mux->stats.tx_drop_err++;
	p->stats.tx_errors++;
	return rc;
}

static int
ipa_link_mux_configure(void *ctx, const struct venice_ipa_mux_binding *binding)
{
	struct venice_ipa_dev *dev = (struct venice_ipa_dev *)ctx;
	struct ipa_qmap_mux *mux;
	struct venice_ipa_pdp_if *p;
	int rc;

	if (dev == NULL || !dev->initialized || binding == NULL) {
		return VENICE_IPA_EINVAL;
	}
	mux = ipa_find_mux(dev, binding->mux_id);
	p = ipa_find_pdp_if(dev, binding->mux_id);
	if (mux == NULL || p == NULL) {
		return VENICE_IPA_ENOENT;
	}
	if (binding->mtu < IPA_QMAP_MIN_MTU || binding->mtu > IPA_QMAP_MAX_MTU) {
		return VENICE_IPA_EINVAL;
	}
	mux->mtu = binding->mtu;
	mux->use_v5_csum = (binding->use_v5_csum_hdr != 0u);
	if (mux->rx_cb == NULL) {
		mux->rx_cb = ipa_default_pdp_rx_cb;
		mux->rx_ctx = dev;
	}
	p->mtu = binding->mtu;
	p->is_ims = (binding->is_ims != 0u);
	if (binding->ifname[0] != '\0') {
		ipa_copy_cstr(p->ifname, sizeof(p->ifname), binding->ifname);
	}
#ifndef VENICE_IPA_HOST_TEST
	ipa_kern_ifnet_sync_mtu(p);
#endif
	rc = venice_ipa_mux_set_link(mux, binding->active != 0u, binding->active != 0u);
	if (rc != IPA_OK) {
		return rc;
	}
	return venice_ipa_pdp_if_set_carrier(dev, binding->mux_id, binding->active != 0u);
}

static int
ipa_link_ifnet_rx_override(void *ctx, uint8_t mux_id,
			   const uint8_t *ip_pkt, uint32_t ip_len,
			   uint8_t ip_ver)
{
	struct venice_ipa_dev *dev = (struct venice_ipa_dev *)ctx;
	return venice_ipa_pdp_if_rx_inject(dev, mux_id, ip_pkt, ip_len, ip_ver);
}

int
venice_ipa_link_build_ops(struct venice_ipa_dev *dev,
			  struct venice_ipa_link_ops *ops_out,
			  struct venice_ipa_link_caps *caps_out)
{
	if (dev == NULL || ops_out == NULL) {
		return VENICE_IPA_EINVAL;
	}
	ipa_memzero(ops_out, sizeof(*ops_out));
	ops_out->ctx               = dev;
	ops_out->tx_submit         = ipa_link_tx_submit;
	ops_out->mux_configure     = ipa_link_mux_configure;
	ops_out->ifnet_rx_override = ipa_link_ifnet_rx_override;
	ops_out->is_hw_ready       = ipa_link_is_hw_ready;

	if (caps_out != NULL) {
		ipa_memzero(caps_out, sizeof(*caps_out));
		caps_out->abi_version   = VENICE_IPA_LINK_ABI_VERSION;
		caps_out->flags         = VENICE_IPA_LINK_F_RAW_IP |
					  VENICE_IPA_LINK_F_QMAP_V5 |
					  VENICE_IPA_LINK_F_CSUM_EXT |
					  VENICE_IPA_LINK_F_MULTI_PDN |
					  (ipa_link_is_hw_ready(dev) ? VENICE_IPA_LINK_F_HW_READY : 0u);
		caps_out->ep_type       = 5u; /* QMI DATA_EP_TYPE_EMBEDDED (IPA GSI) */
		caps_out->iface_id      = 1u;
		caps_out->dl_max_dgrams = 32u;
		caps_out->dl_max_size   = 16384u;
		caps_out->max_mtu       = IPA_QMAP_MAX_MTU;
	}
	return VENICE_IPA_OK;
}

int
venice_ipa_link_attach(struct venice_ipa_dev *dev,
		       const struct venice_ipa_link_caps *caps)
{
	struct venice_ipa_link_ops lops;
	struct venice_ipa_link_caps def_caps;
	int rc;

	if (dev == NULL || !dev->initialized) {
		return VENICE_IPA_EINVAL;
	}
	(void)venice_ipa_link_build_ops(dev, &lops, &def_caps);
	rc = hakios_venice_ipa_link_register(&lops, (caps != NULL) ? caps : &def_caps);
	if (rc == VENICE_IPA_OK) {
		dev->link_registered = true;
	}
	return rc;
}

void
venice_ipa_link_detach(struct venice_ipa_dev *dev)
{
	if (dev == NULL) {
		return;
	}
	if (dev->link_registered) {
		hakios_venice_ipa_link_unregister();
		dev->link_registered = false;
	}
}

/* =========================================================================
 * 9. Full Quiesce
 * ========================================================================= */
int
venice_ipa_quiesce(struct venice_ipa_dev *dev)
{
	int rc_tx, rc_rx, rc_tev, rc_rev, rc_smmu, rc_pas;

	if (dev == NULL || !dev->initialized) {
		return IPA_EINVAL;
	}
	venice_ipa_link_detach(dev);
	(void)venice_ipa_pdp_if_set_carrier(dev, IPA_QMAP_MUX_PDP0, false);
	(void)venice_ipa_pdp_if_set_carrier(dev, IPA_QMAP_MUX_IMS, false);
	rc_tx   = venice_ipa_gsi_ch_hw_stop(dev, &dev->tx_ch);
	rc_rx   = venice_ipa_gsi_ch_hw_stop(dev, &dev->rx_ch);
	rc_tev  = venice_ipa_gsi_ev_hw_stop(dev, &dev->tx_ev);
	rc_rev  = venice_ipa_gsi_ev_hw_stop(dev, &dev->rx_ev);
	rc_smmu = venice_ipa_smmu_restore(dev);
	rc_pas  = venice_ipa_pas_shutdown(dev);

	dev->mux_pdp0.carrier_up = false;
	dev->mux_ims.carrier_up = false;
	dev->active = false;
	dev->quiesced = true;

	if (rc_tx != IPA_OK) {
		return rc_tx;
	}
	if (rc_rx != IPA_OK) {
		return rc_rx;
	}
	if (rc_tev != IPA_OK) {
		return rc_tev;
	}
	if (rc_rev != IPA_OK) {
		return rc_rev;
	}
	if (rc_smmu != IPA_OK) {
		return rc_smmu;
	}
	return rc_pas;
}

/* =========================================================================
 * 10. XNU Kernel Glue (ifnet_allocate/ifnet_attach, MMIO, SMC, Boot Gate)
 *     Default boot (cellular=0 / cellular_ipa=0): strictly zero side effects.
 * ========================================================================= */
#ifndef VENICE_IPA_HOST_TEST

typedef void *hk_ifnet_t;
typedef void *hk_mbuf_t;
typedef uint32_t hk_ifnet_family_t;
typedef uint32_t hk_protocol_family_t;
typedef int hk_errno_t;
struct sockaddr;
struct sockaddr_dl;
struct kev_msg;
struct ifnet_demux_desc;

struct hk_ifnet_init_params {
	const void *uniqueid;
	uint32_t    uniqueid_len;
	const char *name;
	uint32_t    unit;
	hk_ifnet_family_t family;
	uint32_t    type;
	hk_errno_t (*output)(hk_ifnet_t ifp, hk_mbuf_t data);
	hk_errno_t (*demux)(hk_ifnet_t ifp, hk_mbuf_t pkt, char *hdr, hk_protocol_family_t *proto);
	hk_errno_t (*add_proto)(hk_ifnet_t ifp, hk_protocol_family_t proto,
				const struct ifnet_demux_desc *arr, uint32_t cnt);
	hk_errno_t (*del_proto)(hk_ifnet_t ifp, hk_protocol_family_t proto);
	hk_errno_t (*check_multi)(hk_ifnet_t ifp, const struct sockaddr *mcast);
	hk_errno_t (*framer)(hk_ifnet_t ifp, hk_mbuf_t *pkt, const struct sockaddr *dest,
			     const char *dest_ll, const char *frame_type,
			     uint32_t *prepend_len, uint32_t *postpend_len);
	void       *softc;
	hk_errno_t (*ioctl)(hk_ifnet_t ifp, unsigned long cmd, void *data);
	hk_errno_t (*set_bpf_tap)(hk_ifnet_t ifp, uint32_t mode, void *cb);
	void      (*detach)(hk_ifnet_t ifp);
	void      (*event)(hk_ifnet_t ifp, const struct kev_msg *msg);
	const void *broadcast_addr;
	uint32_t    broadcast_len;
};

struct hk_ifnet_stat_inc {
	uint32_t packets_in;
	uint32_t bytes_in;
	uint32_t errors_in;
	uint32_t packets_out;
	uint32_t bytes_out;
	uint32_t errors_out;
	uint32_t collisions;
	uint32_t dropped;
};

struct hk_ifreq_hdr {
	char ifr_name[16];
	union {
		short flags;
		int   mtu;
		uint8_t raw[16];
	} u;
};

_Static_assert(sizeof(struct hk_ifnet_stat_inc) == 32u, "ifnet_stat_increment_param size");
_Static_assert(sizeof(struct hk_ifreq_hdr) == 32u, "ifreq size on LP64 Darwin");

#define HK_MBUF_DONTWAIT        1
#define HK_PF_INET              2u
#define HK_PF_INET6             30u
#define HK_DARWIN_EPROTONOSUPP  43
#define HK_DARWIN_EOPNOTSUPP    102
#define HK_SIOCSIFFLAGS         0x80206910UL
#define HK_SIOCGIFFLAGS         0xc0206911UL
#define HK_SIOCGIFMTU           0xc0206933UL
#define HK_SIOCSIFMTU           0x80206934UL

extern hk_errno_t ifnet_allocate_internal(const struct hk_ifnet_init_params *init, hk_ifnet_t *out);
extern hk_errno_t ifnet_attach(hk_ifnet_t ifp, const struct sockaddr_dl *ll_addr);
extern hk_errno_t ifnet_detach(hk_ifnet_t ifp);
extern hk_errno_t ifnet_release(hk_ifnet_t ifp);
extern hk_errno_t ifnet_input(hk_ifnet_t ifp, hk_mbuf_t first, const struct hk_ifnet_stat_inc *stats);
extern hk_errno_t ifnet_set_flags(hk_ifnet_t ifp, uint16_t new_flags, uint16_t mask);
extern uint16_t   ifnet_flags(hk_ifnet_t ifp);
extern hk_errno_t ifnet_set_mtu(hk_ifnet_t ifp, uint32_t mtu);
extern hk_errno_t ifnet_set_hdrlen(hk_ifnet_t ifp, uint8_t hdrlen);
extern hk_errno_t ifnet_set_addrlen(hk_ifnet_t ifp, uint8_t addrlen);
extern void      *ifnet_softc(hk_ifnet_t ifp);

extern hk_errno_t mbuf_allocpacket(int how, size_t packetlen, unsigned int *maxchunks, hk_mbuf_t *mbuf);
extern hk_errno_t mbuf_copyback(hk_mbuf_t mbuf, size_t offset, size_t length, const void *data, int how);
extern hk_errno_t mbuf_copydata(const hk_mbuf_t mbuf, size_t offset, size_t length, void *out_data);
extern size_t     mbuf_pkthdr_len(const hk_mbuf_t mbuf);
extern void       mbuf_pkthdr_setlen(hk_mbuf_t mbuf, size_t len);
extern hk_errno_t mbuf_pkthdr_setrcvif(hk_mbuf_t mbuf, hk_ifnet_t ifp);
extern void       mbuf_freem(hk_mbuf_t mbuf);

extern int        PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);
extern void       hakios_tl(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
struct hk_smmu_lck_opaque {
	uint64_t w[2];
} __attribute__((aligned(16)));
extern struct hk_smmu_lck_opaque hakios_smmu_lock;
extern void       lck_mtx_lock(void *lck);
extern void       lck_mtx_unlock(void *lck);
extern uintptr_t  ml_io_map_unmappable(uintptr_t phys_addr, uint64_t size, uint32_t flags);
extern void       ml_io_unmap(uintptr_t addr, uint64_t size);
extern uint64_t   kvtophys(uintptr_t va);
extern void       delay_for_interval(uint32_t interval, uint32_t scale_factor);

#define IPA_KERN_VM_WIMG_IO     7u
#define IPA_KERN_NSEC_PER_MSEC  1000000u

struct ipa_kern_map {
	uintptr_t smmu_va;
	uint64_t  smmu_size;
	uintptr_t ipa_cfg_va;
	uintptr_t gsi_va;
};

static struct venice_ipa_dev g_ipa_dev;
static struct ipa_kern_map   g_ipa_maps;

static void
ipa_kern_ifnet_sync_flags(struct venice_ipa_pdp_if *p)
{
	if (p == NULL || p->xnu_ifp == NULL) {
		return;
	}
	uint16_t mask = (uint16_t)(VENICE_PDP_IFF_UP | VENICE_PDP_IFF_RUNNING |
				   VENICE_PDP_IFF_POINTOPOINT | VENICE_PDP_IFF_NOARP);
	(void)ifnet_set_flags(p->xnu_ifp, p->flags, mask);
}

static void
ipa_kern_ifnet_sync_mtu(struct venice_ipa_pdp_if *p)
{
	if (p == NULL || p->xnu_ifp == NULL) {
		return;
	}
	(void)ifnet_set_mtu(p->xnu_ifp, (uint32_t)p->mtu);
}

static int
ipa_kern_ifnet_rx_mbuf(struct venice_ipa_pdp_if *p,
		       const uint8_t *ip_pkt, uint32_t ip_len)
{
	hk_mbuf_t m = NULL;
	unsigned int maxchunks = 1u;
	struct hk_ifnet_stat_inc inc;
	hk_errno_t err;

	if (p == NULL || p->xnu_ifp == NULL || ip_pkt == NULL || ip_len == 0u) {
		return IPA_EINVAL;
	}
	err = mbuf_allocpacket(HK_MBUF_DONTWAIT, (size_t)ip_len, &maxchunks, &m);
	if (err != 0 || m == NULL) {
		return IPA_ENOSPC;
	}
	err = mbuf_copyback(m, 0u, (size_t)ip_len, ip_pkt, HK_MBUF_DONTWAIT);
	if (err != 0) {
		mbuf_freem(m);
		return IPA_EIO;
	}
	mbuf_pkthdr_setlen(m, (size_t)ip_len);
	(void)mbuf_pkthdr_setrcvif(m, p->xnu_ifp);
	ipa_memzero(&inc, sizeof(inc));
	inc.packets_in = 1u;
	inc.bytes_in = ip_len;
	err = ifnet_input(p->xnu_ifp, m, &inc);
	return (err == 0) ? IPA_OK : IPA_EIO;
}

static hk_errno_t
ipa_kern_pdp_output(hk_ifnet_t ifp, hk_mbuf_t m)
{
	struct venice_ipa_pdp_if *p = (struct venice_ipa_pdp_if *)ifnet_softc(ifp);
	uint8_t raw_ip[IPA_QMAP_MAX_MTU];
	size_t pkt_len;
	int rc;

	if (p == NULL || p->owner == NULL || m == NULL) {
		if (m != NULL) {
			mbuf_freem(m);
		}
		return 22; /* EINVAL */
	}
	pkt_len = mbuf_pkthdr_len(m);
	if (pkt_len == 0u || pkt_len > p->mtu || pkt_len > sizeof(raw_ip)) {
		p->stats.tx_drops++;
		mbuf_freem(m);
		return 40; /* EMSGSIZE */
	}
	if (mbuf_copydata(m, 0u, pkt_len, raw_ip) != 0) {
		p->stats.tx_errors++;
		mbuf_freem(m);
		return 5; /* EIO */
	}
	mbuf_freem(m);
	rc = venice_ipa_pdp_if_tx_raw(p->owner, p->mux_id, raw_ip, (uint32_t)pkt_len);
	return (rc == IPA_OK) ? 0 : 64; /* EHOSTDOWN */
}

static hk_errno_t
ipa_kern_pdp_demux(hk_ifnet_t ifp, hk_mbuf_t m, char *hdr, hk_protocol_family_t *proto)
{
	uint8_t first = 0u;

	(void)ifp;
	(void)hdr;
	if (m == NULL || proto == NULL || mbuf_copydata(m, 0u, 1u, &first) != 0) {
		return HK_DARWIN_EPROTONOSUPP;
	}
	uint8_t ver = (uint8_t)((first >> 4) & 0x0fu);
	if (ver == 4u) {
		*proto = HK_PF_INET;
		return 0;
	}
	if (ver == 6u) {
		*proto = HK_PF_INET6;
		return 0;
	}
	return HK_DARWIN_EPROTONOSUPP;
}

static hk_errno_t
ipa_kern_pdp_add_proto(hk_ifnet_t ifp, hk_protocol_family_t proto,
		       const struct ifnet_demux_desc *arr, uint32_t cnt)
{
	(void)ifp;
	(void)arr;
	(void)cnt;
	return (proto == HK_PF_INET || proto == HK_PF_INET6) ? 0 : HK_DARWIN_EPROTONOSUPP;
}

static hk_errno_t
ipa_kern_pdp_del_proto(hk_ifnet_t ifp, hk_protocol_family_t proto)
{
	(void)ifp;
	(void)proto;
	return 0;
}

static hk_errno_t
ipa_kern_pdp_ioctl(hk_ifnet_t ifp, unsigned long cmd, void *data)
{
	struct venice_ipa_pdp_if *p = (struct venice_ipa_pdp_if *)ifnet_softc(ifp);
	struct hk_ifreq_hdr *ifr = (struct hk_ifreq_hdr *)data;

	if (p == NULL || ifr == NULL) {
		return 22;
	}
	if (cmd == HK_SIOCGIFFLAGS) {
		ifr->u.flags = (short)ifnet_flags(ifp);
		return 0;
	}
	if (cmd == HK_SIOCSIFFLAGS) {
		uint16_t want = (uint16_t)ifr->u.flags;
		bool req_up = ((want & VENICE_PDP_IFF_UP) != 0u);
		int rc = venice_ipa_pdp_if_set_carrier(p->owner, p->mux_id, req_up);
		return (rc == IPA_OK) ? 0 : 64;
	}
	if (cmd == HK_SIOCGIFMTU) {
		ifr->u.mtu = (int)p->mtu;
		return 0;
	}
	if (cmd == HK_SIOCSIFMTU) {
		struct ipa_qmap_mux *mux;
		if (ifr->u.mtu < (int)IPA_QMAP_MIN_MTU || ifr->u.mtu > (int)IPA_QMAP_MAX_MTU) {
			return 22;
		}
		p->mtu = (uint16_t)ifr->u.mtu;
		if (p->owner != NULL) {
			mux = ipa_find_mux(p->owner, p->mux_id);
			if (mux != NULL) {
				mux->mtu = p->mtu;
			}
		}
		return ifnet_set_mtu(ifp, (uint32_t)p->mtu);
	}
	return HK_DARWIN_EOPNOTSUPP;
}

static void
ipa_kern_pdp_detach(hk_ifnet_t ifp)
{
	struct venice_ipa_pdp_if *p = (struct venice_ipa_pdp_if *)ifnet_softc(ifp);
	if (p != NULL) {
		p->attached = false;
		p->xnu_ifp = NULL;
	}
}

static int
ipa_kern_attach_pdp_ifnets(struct venice_ipa_dev *dev)
{
	for (uint32_t u = 0u; u < VENICE_PDP_IF_COUNT; u++) {
		struct venice_ipa_pdp_if *p = &dev->pdp[u];
		struct hk_ifnet_init_params params;
		hk_ifnet_t ifp = NULL;
		hk_errno_t err;

		if (p->attached) {
			continue;
		}
		ipa_memzero(&params, sizeof(params));
		params.uniqueid     = p->ifname;
		params.uniqueid_len = (uint32_t)sizeof("pdp_ip0") - 1u;
		params.name         = VENICE_PDP_IF_FAMILY_NAME;
		params.unit         = p->unit;
		params.family       = VENICE_PDP_IFNET_FAMILY;
		params.type         = VENICE_PDP_IFT_CELLULAR;
		params.output       = ipa_kern_pdp_output;
		params.demux        = ipa_kern_pdp_demux;
		params.add_proto    = ipa_kern_pdp_add_proto;
		params.del_proto    = ipa_kern_pdp_del_proto;
		params.softc        = p;
		params.ioctl        = ipa_kern_pdp_ioctl;
		params.detach       = ipa_kern_pdp_detach;

		err = ifnet_allocate_internal(&params, &ifp);
		if (err != 0 || ifp == NULL) {
			return IPA_EIO;
		}
		(void)ifnet_set_hdrlen(ifp, 0u);
		(void)ifnet_set_addrlen(ifp, 0u);
		(void)ifnet_set_mtu(ifp, p->mtu);
		(void)ifnet_set_flags(ifp, p->flags,
				      (uint16_t)(VENICE_PDP_IFF_UP | VENICE_PDP_IFF_RUNNING |
						 VENICE_PDP_IFF_POINTOPOINT | VENICE_PDP_IFF_NOARP));
		err = ifnet_attach(ifp, NULL);
		if (err != 0) {
			(void)ifnet_release(ifp);
			return IPA_EIO;
		}
		p->xnu_ifp = ifp;
		p->attached = true;
	}
	return IPA_OK;
}

static void
ipa_kern_detach_pdp_ifnets(struct venice_ipa_dev *dev)
{
	for (uint32_t u = 0u; u < VENICE_PDP_IF_COUNT; u++) {
		struct venice_ipa_pdp_if *p = &dev->pdp[u];
		if (p->xnu_ifp != NULL) {
			hk_ifnet_t ifp = p->xnu_ifp;
			p->attached = false;
			p->xnu_ifp = NULL;
			(void)ifnet_detach(ifp);
			(void)ifnet_release(ifp);
		}
	}
}

static uint64_t
ipa_kern_pa_to_va(uint64_t pa)
{
	if (g_ipa_maps.smmu_va != 0u &&
	    g_ipa_maps.smmu_size >= 4u &&
	    pa >= VENICE_IPA_SMMU_PA &&
	    pa - VENICE_IPA_SMMU_PA <= g_ipa_maps.smmu_size - 4u) {
		return (uint64_t)(g_ipa_maps.smmu_va + (uintptr_t)(pa - VENICE_IPA_SMMU_PA));
	}
	if (g_ipa_maps.ipa_cfg_va != 0u &&
	    pa >= VENICE_IPA_CFG_BASE_PA &&
	    pa < VENICE_IPA_CFG_BASE_PA + VENICE_IPA_REG_SIZE &&
	    ((pa - VENICE_IPA_CFG_BASE_PA) <= VENICE_IPA_REG_SIZE - 4u)) {
		return (uint64_t)(g_ipa_maps.ipa_cfg_va + (uintptr_t)(pa - VENICE_IPA_CFG_BASE_PA));
	}
	if (g_ipa_maps.gsi_va != 0u &&
	    pa >= VENICE_IPA_GSI_BASE_PA &&
	    pa < VENICE_IPA_GSI_BASE_PA + VENICE_IPA_GSI_SIZE &&
	    ((pa - VENICE_IPA_GSI_BASE_PA) <= VENICE_IPA_GSI_SIZE - 4u)) {
		return (uint64_t)(g_ipa_maps.gsi_va + (uintptr_t)(pa - VENICE_IPA_GSI_BASE_PA));
	}
	return 0ULL;
}

static uint32_t
ipa_kern_rd32(void *ctx, uint64_t pa)
{
	(void)ctx;
	uint64_t va = ipa_kern_pa_to_va(pa);
	return (va == 0ULL) ? 0xffffffffu : *(volatile uint32_t *)(uintptr_t)va;
}

static void
ipa_kern_wr32(void *ctx, uint64_t pa, uint32_t val)
{
	(void)ctx;
	uint64_t va = ipa_kern_pa_to_va(pa);
	if (va != 0ULL) {
		*(volatile uint32_t *)(uintptr_t)va = val;
	}
}

static void
ipa_kern_barrier(void *ctx)
{
	(void)ctx;
#if defined(__arm64__) || defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#else
	__asm__ volatile("" ::: "memory");
#endif
}

static void
ipa_kern_cache_clean(void *ctx, uintptr_t start, uintptr_t end)
{
	(void)ctx;
#if defined(__arm64__) || defined(__aarch64__)
	for (uintptr_t line = start & ~(uintptr_t)63u; line < end; line += 64u) {
		__asm__ volatile("dc cvac, %0" : : "r"(line) : "memory");
	}
	__asm__ volatile("dsb sy" ::: "memory");
#else
	(void)start;
	(void)end;
#endif
}

static void
ipa_kern_cache_inval(void *ctx, uintptr_t start, uintptr_t end)
{
	(void)ctx;
#if defined(__arm64__) || defined(__aarch64__)
	for (uintptr_t line = start & ~(uintptr_t)63u; line < end; line += 64u) {
		__asm__ volatile("dc ivac, %0" : : "r"(line) : "memory");
	}
	__asm__ volatile("dsb sy" ::: "memory");
#else
	(void)start;
	(void)end;
#endif
}

static int
ipa_kern_scm_call(void *ctx, uint64_t fn, uint64_t args,
		  uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *ans)
{
	(void)ctx;
#if defined(__arm64__) || defined(__aarch64__)
	uint64_t session = 0u;
	for (uint32_t i = 0u; i < IPA_SCM_RESUMES_MAX; i++) {
		register uint64_t x0 __asm__("x0") = (i == 0u) ? fn : (uint64_t)IPA_SCM_INTERRUPTED;
		register uint64_t x1 __asm__("x1") = args;
		register uint64_t x2 __asm__("x2") = a0;
		register uint64_t x3 __asm__("x3") = a1;
		register uint64_t x4 __asm__("x4") = a2;
		register uint64_t x5 __asm__("x5") = 0u;
		register uint64_t x6 __asm__("x6") = session;
		register uint64_t x7 __asm__("x7") = 0u;
		__asm__ volatile("smc #0"
				 : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
				   "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
				 :
				 : "x8", "x9", "x10", "x11", "x12", "x13",
				   "x14", "x15", "x16", "x17", "memory");
		session = x6;
		if ((int32_t)x0 != IPA_SCM_INTERRUPTED) {
			if (ans != NULL) {
				*ans = x1;
			}
			return (int32_t)x0;
		}
	}
#else
	(void)fn;
	(void)args;
	(void)a0;
	(void)a1;
	(void)a2;
	(void)ans;
#endif
	return IPA_SCM_GAVE_UP;
}

static void
ipa_kern_delay_ms(void *ctx, uint32_t ms)
{
	(void)ctx;
	delay_for_interval(ms, IPA_KERN_NSEC_PER_MSEC);
}

static uint64_t
ipa_kern_v2p(void *ctx, const void *va)
{
	(void)ctx;
	return kvtophys((uintptr_t)va);
}

static void
ipa_kern_log(void *ctx, const char *msg)
{
	(void)ctx;
	hakios_tl("%s", msg);
}

static const struct venice_ipa_ops k_ipa_kern_ops = {
	.ctx          = NULL,
	.rd32         = ipa_kern_rd32,
	.wr32         = ipa_kern_wr32,
	.scm_call     = ipa_kern_scm_call,
	.cache_clean  = ipa_kern_cache_clean,
	.cache_inval  = ipa_kern_cache_inval,
	.barrier      = ipa_kern_barrier,
	.delay_ms     = ipa_kern_delay_ms,
	.virt_to_phys               = ipa_kern_v2p,
	.log                        = ipa_kern_log,
	/* SM8950 ipa_gdsc / gcc_ipa_clk offsets unconfirmed in DTS/inputs -> NULL (ipa_clk=off). */
	.is_ipa_powered_and_clocked = NULL,
};

static void
ipa_kern_unmap_all(void)
{
	if (g_ipa_maps.smmu_va != 0u) {
		ml_io_unmap(g_ipa_maps.smmu_va, g_ipa_maps.smmu_size);
		g_ipa_maps.smmu_va = 0u;
		g_ipa_maps.smmu_size = 0u;
	}
	if (g_ipa_maps.ipa_cfg_va != 0u) {
		ml_io_unmap(g_ipa_maps.ipa_cfg_va, VENICE_IPA_REG_SIZE);
		g_ipa_maps.ipa_cfg_va = 0u;
	}
	if (g_ipa_maps.gsi_va != 0u) {
		ml_io_unmap(g_ipa_maps.gsi_va, VENICE_IPA_GSI_SIZE);
		g_ipa_maps.gsi_va = 0u;
	}
}

int
hakios_p4_ipa_v6_attach_conn_link(void)
{
	if (!g_ipa_dev.initialized) {
		return VENICE_IPA_ESTATE;
	}
	return venice_ipa_link_attach(&g_ipa_dev, NULL);
}

int
hakios_p4_ipa_v6_attach_pdp_ifnets(void)
{
	int rc;

	rc = ipa_require_gate(&g_ipa_dev, 2, true);
	if (rc != IPA_OK) {
		return rc;
	}
	return ipa_kern_attach_pdp_ifnets(&g_ipa_dev);
}

int
hakios_p4_ipa_v6_probe_start(void)
{
	uint32_t cell_val = 0u, ipa_val = 0u;
	int has_cell = PE_parse_boot_argn("cellular", &cell_val, (int)sizeof(cell_val));
	int has_ipa  = PE_parse_boot_argn("cellular_ipa", &ipa_val, (int)sizeof(ipa_val));
	bool start_kbridge = false;
	int mode = 0, plan_rc, rc;
	struct venice_ipa_config cfg;

	if (has_cell == 0) {
		cell_val = 0u;
	}
	if (has_ipa == 0) {
		ipa_val = 0u;
	}

	plan_rc = venice_ipa_eval_startup_plan(cell_val, ipa_val, &start_kbridge, &mode);
	if (start_kbridge) {
		/* Bring up fail-closed /dev/hakios_cellular & kern.hakios.cellular.*
		 * whenever cellular >= 1, even when cellular_ipa == 0. */
		(void)hakios_cellular_kbridge_start(cell_val);
	}
	if (plan_rc < 0 || mode <= 0) {
		/* cellular=0 => 100% inert; cellular>=1 & cellular_ipa=0 => kbridge only,
		 * zero MMIO, zero SMC, zero ifnet attach. */
		return (plan_rc < 0) ? plan_rc : IPA_OK;
	}

	venice_ipa_default_config(&cfg);
	cfg.boot_cellular         = cell_val;
	cfg.boot_cellular_ipa     = ipa_val;
	cfg.ipa_clk_gate_verified = false;
	rc = venice_ipa_init(&g_ipa_dev, &cfg, &k_ipa_kern_ops);
	if (rc != IPA_OK) {
		return rc;
	}

	/* SError-proof mapping: in mode=1 (and while ipa_clk_gate_verified==false),
	 * map ONLY the 16 KiB-aligned GR0+GR1 page (0x4000) of always-clocked
	 * apps_smmu@0x02e00000 (matching adsp-v75/venice_adsp_graph.h). NEVER map
	 * or touch CB[22..25].SCTLR (0x02e96000..0x02e99000), IPA_CFG (0x03f14000),
	 * or IPA_GSI (0x03e00000) in mode=1. */
	if (mode >= 2 && cfg.ipa_clk_gate_verified &&
	    k_ipa_kern_ops.is_ipa_powered_and_clocked != NULL) {
		g_ipa_maps.smmu_size = VENICE_IPA_SMMU_SIZE;
		g_ipa_maps.smmu_va = ml_io_map_unmappable((uintptr_t)VENICE_IPA_SMMU_PA,
							  g_ipa_maps.smmu_size, IPA_KERN_VM_WIMG_IO);
		g_ipa_maps.ipa_cfg_va = ml_io_map_unmappable((uintptr_t)VENICE_IPA_CFG_BASE_PA,
							     VENICE_IPA_REG_SIZE, IPA_KERN_VM_WIMG_IO);
		g_ipa_maps.gsi_va     = ml_io_map_unmappable((uintptr_t)VENICE_IPA_GSI_BASE_PA,
							     VENICE_IPA_GSI_SIZE, IPA_KERN_VM_WIMG_IO);
	} else {
		g_ipa_maps.smmu_size = VENICE_IPA_SMMU_GR_MAP_SIZE;
		g_ipa_maps.smmu_va = ml_io_map_unmappable((uintptr_t)VENICE_IPA_SMMU_PA,
							  g_ipa_maps.smmu_size, IPA_KERN_VM_WIMG_IO);
	}
	if (g_ipa_maps.smmu_va == 0u) {
		ipa_kern_unmap_all();
		hakios_tl("VENICE-IPA-V8: smmu_map_failed\n");
		return IPA_EIO;
	}

	lck_mtx_lock(&hakios_smmu_lock);
	rc = venice_ipa_probe_ro(&g_ipa_dev);
	lck_mtx_unlock(&hakios_smmu_lock);
	if (rc != IPA_OK) {
		ipa_kern_unmap_all();
		return rc;
	}

	hakios_tl("VENICE-IPA-V9: mode=%d clk=%s mmio=%u hw=0x%x chw=0x%x ver=0x%x flv=0x%x pipes=%u gsi=0x%x pas15=%u rc=%d espi=%u/%u\n",
		  mode, g_ipa_dev.ro.ipa_clk_on ? "on" : "off",
		  g_ipa_dev.ro.ipa_mmio_probed ? 1u : 0u,
		  VENICE_IPA_HW_VER_DT, g_ipa_dev.ro.ipa_comp_hw_ver, g_ipa_dev.ro.ipa_version,
		  g_ipa_dev.ro.ipa_flavor_0, g_ipa_dev.ro.ipa_max_pipes, g_ipa_dev.ro.gsi_status,
		  g_ipa_dev.ro.pas15_supported ? 1u : 0u, g_ipa_dev.ro.pas15_rc,
		  VENICE_GSI_IRQ_INTID, VENICE_IPA_IRQ_INTID);
	hakios_tl("VENICE-IPA-V9-SMMU: map=0x%llx scr0=0x%x idr0=0x%x idr1=0x%x nsmr=%u ncb=%u pg=0x%x sid=%u ho=%u cb=%u\n",
		  (unsigned long long)g_ipa_maps.smmu_size,
		  g_ipa_dev.ro.smmu_scr0, g_ipa_dev.ro.smmu_idr0, g_ipa_dev.ro.smmu_idr1,
		  g_ipa_dev.smmu.num_smrs, g_ipa_dev.smmu.num_cbs, g_ipa_dev.smmu.page_size,
		  g_ipa_dev.ro.smmu_sid_matches, g_ipa_dev.ro.smmu_handoff_intact ? 1u : 0u,
		  g_ipa_dev.ro.smmu_cb_sctlr_probed ? 1u : 0u);
	hakios_tl("VENICE-IPA-V9-CTX: smr=%x,%x,%x,%x s2cr=%x,%x,%x,%x cbar=%x,%x,%x,%x cba2r=%x,%x,%x,%x\n",
		  g_ipa_dev.ro.smmu_ipa_smr[0], g_ipa_dev.ro.smmu_ipa_smr[1],
		  g_ipa_dev.ro.smmu_ipa_smr[2], g_ipa_dev.ro.smmu_ipa_smr[3],
		  g_ipa_dev.ro.smmu_ipa_s2cr[0], g_ipa_dev.ro.smmu_ipa_s2cr[1],
		  g_ipa_dev.ro.smmu_ipa_s2cr[2], g_ipa_dev.ro.smmu_ipa_s2cr[3],
		  g_ipa_dev.ro.smmu_ipa_cbar[0], g_ipa_dev.ro.smmu_ipa_cbar[1],
		  g_ipa_dev.ro.smmu_ipa_cbar[2], g_ipa_dev.ro.smmu_ipa_cbar[3],
		  g_ipa_dev.ro.smmu_ipa_cba2r[0], g_ipa_dev.ro.smmu_ipa_cba2r[1],
		  g_ipa_dev.ro.smmu_ipa_cba2r[2], g_ipa_dev.ro.smmu_ipa_cba2r[3]);

	if (mode == 2) {
		hakios_tl("VENICE-IPA-V9: active_blocked=hw_ver_0x1b_unverified_and_ipa_clk_unconfirmed\n");
		ipa_kern_unmap_all();
		return IPA_EOPNOTSUPP;
	}

	ipa_kern_unmap_all();
	return IPA_OK;
}

int
hakios_p4_ipa_v6_quiesce(void)
{
	int rc = IPA_OK;

	if (g_ipa_dev.initialized) {
		ipa_kern_detach_pdp_ifnets(&g_ipa_dev);
		lck_mtx_lock(&hakios_smmu_lock);
		rc = venice_ipa_quiesce(&g_ipa_dev);
		lck_mtx_unlock(&hakios_smmu_lock);
		ipa_kern_unmap_all();
	}
	hakios_cellular_kbridge_stop();
	return rc;
}

#endif /* !VENICE_IPA_HOST_TEST */
