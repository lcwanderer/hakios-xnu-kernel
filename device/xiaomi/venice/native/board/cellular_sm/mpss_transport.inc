/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * mpss_transport.inc -- SM8950 MPSS PAS SMC + IPCC + SMP2P + GLINK/QRTR +
 * memshare pure-integer state machine. Included by cellular_sm.c so
 * cellular_sm.o remains a single drop-in replacement for v438_32a row 1180.
 */
#include "mpss_transport.h"

static void mpss_copy_name(char dst[12], const char *src)
{
	size_t n = cell_strnlen(src, 11u);
	cell_memcpy(dst, src, n);
	dst[n] = '\0';
}

static bool mpss_streq_16(const char a[16], const char *b)
{
	for (uint32_t i = 0u; i < 16u; i++) {
		char cb = b[i];
		if (a[i] != cb) {
			return false;
		}
		if (cb == '\0') {
			return true;
		}
	}
	return (b[16] == '\0');
}

static void mpss_init_memshare_table(struct mpss_transport *t)
{
	static const struct {
		uint32_t    id;
		const char *name;
		uint32_t    max_bytes;
		bool        boot_time;
		bool        on_req;
		bool        shared;
	} k_ms[MPSS_MEMSHARE_NUM_CLIENTS] = {
		{ VENICE_MEMSHARE_GPS_ID,     "gps",     0x00000000u, true,  false, false },
		{ VENICE_MEMSHARE_DIAG_ID,    "diag",    0x00500000u, false, true,  false },
		{ VENICE_MEMSHARE_FTM_ID,     "ftm",     0x00000000u, false, false, false },
		{ VENICE_MEMSHARE_QMC_DMA_ID, "qmc_dma", 0x01000000u, false, true,  true  },
		{ VENICE_MEMSHARE_QMC_CMA_ID, "qmc_cma", 0x00400000u, false, true,  true  },
		{ VENICE_MEMSHARE_IMS1_ID,    "ims_1",   0x00100000u, false, true,  true  },
		{ VENICE_MEMSHARE_IMS2_ID,    "ims_2",   0x00100000u, false, true,  true  },
	};
	for (uint32_t i = 0u; i < MPSS_MEMSHARE_NUM_CLIENTS; i++) {
		t->memshare[i].client_id = k_ms[i].id;
		mpss_copy_name(t->memshare[i].name, k_ms[i].name);
		t->memshare[i].max_bytes = k_ms[i].max_bytes;
		t->memshare[i].alloc_boot_time = k_ms[i].boot_time;
		t->memshare[i].alloc_on_request = k_ms[i].on_req;
		t->memshare[i].shared = k_ms[i].shared;
		t->memshare[i].allocated = false;
		t->memshare[i].alloc_pa = 0ULL;
		t->memshare[i].alloc_bytes = 0u;
	}
}

void mpss_transport_init(struct mpss_transport *t)
{
	if (!t) {
		return;
	}
	cell_memset(t, 0, sizeof(*t));
	t->initialized = true;
	t->armed = false;
	t->ops_attached = false;
	t->mpss_pas_id = VENICE_MPSS_PAS_ID;
	t->dtb_pas_id = VENICE_MPSS_DTB_PAS_ID;
	t->require_dtb_before_main = true;
	t->dsm_owner_vmid = VENICE_SCM_VMID_HLOS;
	t->pas_state = MPSS_PAS_IDLE;
	t->dtb_pas_state = MPSS_PAS_IDLE;
	t->glink.state = MPSS_GLINK_DOWN;
	t->glink.local_cid = 1u;
	mpss_init_memshare_table(t);
}

int mpss_transport_attach_ops(struct mpss_transport *t,
			      const struct mpss_hw_ops *ops,
			      bool armed)
{
	if (!t || !t->initialized || !ops) {
		return CELL_EINVAL;
	}
	if (!armed) {
		/* Explicitly keep inert when cellular=0 (do not store active HW ops). */
		t->armed = false;
		t->ops_attached = false;
		cell_memset(&t->ops, 0, sizeof(t->ops));
		return CELL_OK;
	}
	t->ops = *ops;
	t->ops_attached = true;
	t->armed = true;
	return CELL_OK;
}

static bool mpss_can_call_smc(const struct mpss_transport *t)
{
	return t && t->initialized && t->armed && t->ops_attached && t->ops.smc_call;
}

static bool mpss_can_mmio(const struct mpss_transport *t)
{
	return t && t->initialized && t->armed && t->ops_attached &&
	       t->ops.mmio_read32 && t->ops.mmio_write32;
}

static int mpss_do_smc(struct mpss_transport *t, uint64_t fn_id, uint64_t arg_info,
		       uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *answer)
{
	uint64_t ans = 0ULL;
	int rc;

	if (!mpss_can_call_smc(t)) {
		return CELL_ESTATE;
	}
	t->stats.smc_calls++;
	rc = t->ops.smc_call(t->ops.ctx, fn_id, arg_info, a0, a1, a2, &ans);
	t->last_smc_rc = rc;
	t->last_smc_answer = ans;
	if (answer) {
		*answer = ans;
	}
	if (rc != 0) {
		t->stats.smc_failures++;
	}
	return rc;
}

int mpss_pas_check_supported(struct mpss_transport *t)
{
	uint64_t ans = 0ULL;
	int rc;

	if (!mpss_can_call_smc(t)) {
		return CELL_ESTATE;
	}
	rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_IS_SUPPORTED,
			 VENICE_SCM_ONE_VALUE, (uint64_t)t->mpss_pas_id, 0ULL, 0ULL, &ans);
	if (rc != 0 || ans == 0ULL) {
		t->pas_supported = false;
		t->dtb_pas_supported = false;
		return CELL_EOPNOTSUPP;
	}
	t->pas_supported = true;

	if (t->dtb_pas_id != 0u) {
		ans = 0ULL;
		rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_IS_SUPPORTED,
				 VENICE_SCM_ONE_VALUE, (uint64_t)t->dtb_pas_id, 0ULL, 0ULL, &ans);
		if (rc != 0 || ans == 0ULL) {
			t->dtb_pas_supported = false;
			return CELL_EOPNOTSUPP;
		}
		t->dtb_pas_supported = true;
	}
	return CELL_OK;
}

int mpss_dtb_pas_init_image(struct mpss_transport *t, uint64_t mdt_pa, uint32_t mdt_size)
{
	uint64_t ans = 0ULL;
	int rc;

	if (!mpss_can_call_smc(t) || t->dtb_pas_id == 0u) {
		return CELL_ESTATE;
	}
	if (mdt_pa == 0ULL || (mdt_pa & 0xfffULL) != 0ULL ||
	    mdt_size == 0u || mdt_size > 0x00080000u) {
		return CELL_EINVAL;
	}
	if (t->dtb_pas_state != MPSS_PAS_IDLE && t->dtb_pas_state != MPSS_PAS_SHUT_DOWN) {
		return CELL_ESTATE;
	}
	rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_INIT_IMAGE,
			 VENICE_SCM_VALUE_AND_BUFFER, (uint64_t)t->dtb_pas_id,
			 mdt_pa, 0ULL, &ans);
	if (rc != 0 || ans != 0ULL) {
		t->dtb_pas_state = MPSS_PAS_FAULT;
		return CELL_EPROTO;
	}
	t->dtb_meta_pinned = true;
	t->dtb_pas_state = MPSS_PAS_HEADER_INITED;
	return CELL_OK;
}

int mpss_dtb_pas_mem_setup(struct mpss_transport *t, const struct cell_pas_seg *segs, uint32_t count)
{
	uint64_t min_pa_4k = 0ULL;
	uint64_t span_4k = 0ULL;
	uint64_t ans = 0ULL;
	int rc;

	if (!mpss_can_call_smc(t) || t->dtb_pas_id == 0u) {
		return CELL_ESTATE;
	}
	if (t->dtb_pas_state != MPSS_PAS_HEADER_INITED) {
		return CELL_ESTATE;
	}
	rc = cell_pas_compute_span_4k(CELL_PAS_MPSS_DTB, segs, count, &min_pa_4k, &span_4k);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_MEM_SETUP,
			 VENICE_SCM_THREE_VALUES, (uint64_t)t->dtb_pas_id,
			 min_pa_4k, span_4k, &ans);
	if (rc != 0 || ans != 0ULL) {
		t->dtb_pas_state = MPSS_PAS_FAULT;
		return CELL_EPROTO;
	}
	t->dtb_mem_min_pa = min_pa_4k;
	t->dtb_mem_span_4k = span_4k;
	t->dtb_pas_state = MPSS_PAS_MEM_READY;
	return CELL_OK;
}

int mpss_dtb_pas_auth_and_reset(struct mpss_transport *t)
{
	uint64_t ans = 0ULL;
	int rc;

	if (!mpss_can_call_smc(t) || t->dtb_pas_id == 0u) {
		return CELL_ESTATE;
	}
	if (t->dtb_pas_state != MPSS_PAS_MEM_READY) {
		return CELL_ESTATE;
	}
	rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_AUTH_AND_RESET,
			 VENICE_SCM_ONE_VALUE, (uint64_t)t->dtb_pas_id, 0ULL, 0ULL, &ans);
	if (rc != 0 || ans != 0ULL) {
		t->dtb_pas_state = MPSS_PAS_FAULT;
		return CELL_EPROTO;
	}
	/* Once PAS_AUTH_AND_RESET(38) completes, TrustZone XPU locks 0x98400000..0x98480000! */
	t->dtb_xpu_locked = true;
	t->dtb_meta_pinned = false; /* free_after_auth_reset = 1 on pebble_mpss_resource */
	t->dtb_pas_state = MPSS_PAS_AUTH_RUNNING;
	return CELL_OK;
}

int mpss_dtb_pas_shutdown(struct mpss_transport *t)
{
	uint64_t ans = 0ULL;
	int rc;

	if (!mpss_can_call_smc(t) || t->dtb_pas_id == 0u) {
		return CELL_ESTATE;
	}
	/* Main MPSS (PAS 4) must be shut down BEFORE DTB (PAS 38)! */
	if (t->pas_state == MPSS_PAS_AUTH_RUNNING || t->main_xpu_locked) {
		return CELL_ESTATE;
	}
	if (t->dtb_pas_state == MPSS_PAS_IDLE || t->dtb_pas_state == MPSS_PAS_SHUT_DOWN) {
		return CELL_OK;
	}
	t->dtb_pas_state = MPSS_PAS_STOPPING;
	rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_SHUTDOWN,
			 VENICE_SCM_ONE_VALUE, (uint64_t)t->dtb_pas_id, 0ULL, 0ULL, &ans);
	if (rc != 0 || ans != 0ULL) {
		t->dtb_pas_state = MPSS_PAS_FAULT;
		return CELL_EPROTO;
	}
	t->dtb_meta_pinned = false;
	t->dtb_xpu_locked = false;
	t->dtb_pas_state = MPSS_PAS_SHUT_DOWN;
	return CELL_OK;
}

int mpss_dsm_assign_to_mss(struct mpss_transport *t)
{
	int rc;

	if (!t || !t->initialized || !t->armed || !t->ops_attached) {
		return CELL_ESTATE;
	}
	if (t->dsm_assigned_to_mss) {
		return CELL_OK;
	}
	if (!t->ops.mp_assign) {
		return CELL_EOPNOTSUPP;
	}
	rc = t->ops.mp_assign(t->ops.ctx, VENICE_DSM_PART1_MEM_PA, VENICE_DSM_PART1_MEM_SIZE,
			      VENICE_SCM_VMID_HLOS, VENICE_SCM_VMID_MSS_MSA, VENICE_SCM_PERM_RW);
	if (rc != 0) {
		return rc;
	}
	rc = t->ops.mp_assign(t->ops.ctx, VENICE_DSM_PART2_MEM_PA, VENICE_DSM_PART2_MEM_SIZE,
			      VENICE_SCM_VMID_HLOS, VENICE_SCM_VMID_MSS_MSA, VENICE_SCM_PERM_RW);
	if (rc != 0) {
		(void)t->ops.mp_assign(t->ops.ctx, VENICE_DSM_PART1_MEM_PA, VENICE_DSM_PART1_MEM_SIZE,
				       VENICE_SCM_VMID_MSS_MSA, VENICE_SCM_VMID_HLOS, VENICE_SCM_PERM_RWX);
		return rc;
	}
	t->dsm_assigned_to_mss = true;
	t->dsm_owner_vmid = VENICE_SCM_VMID_MSS_MSA;
	t->stats.dsm_assigns++;
	return CELL_OK;
}

int mpss_dsm_reclaim_to_hlos(struct mpss_transport *t)
{
	int rc1, rc2;

	if (!t || !t->initialized || !t->armed || !t->ops_attached) {
		return CELL_ESTATE;
	}
	if (!t->dsm_assigned_to_mss) {
		return CELL_OK;
	}
	/* NEVER reclaim DSM XPU regions while MPSS PAS 4 is still running or faulted! */
	if (t->pas_state == MPSS_PAS_AUTH_RUNNING || t->pas_state == MPSS_PAS_FAULT || t->main_xpu_locked) {
		t->stats.xpu_blocked_accesses++;
		return CELL_ESTATE;
	}
	if (!t->ops.mp_assign) {
		return CELL_EOPNOTSUPP;
	}
	rc1 = t->ops.mp_assign(t->ops.ctx, VENICE_DSM_PART1_MEM_PA, VENICE_DSM_PART1_MEM_SIZE,
			       VENICE_SCM_VMID_MSS_MSA, VENICE_SCM_VMID_HLOS, VENICE_SCM_PERM_RWX);
	rc2 = t->ops.mp_assign(t->ops.ctx, VENICE_DSM_PART2_MEM_PA, VENICE_DSM_PART2_MEM_SIZE,
			       VENICE_SCM_VMID_MSS_MSA, VENICE_SCM_VMID_HLOS, VENICE_SCM_PERM_RWX);
	if (rc1 != 0 || rc2 != 0) {
		return (rc1 != 0) ? rc1 : rc2;
	}
	t->dsm_assigned_to_mss = false;
	t->dsm_owner_vmid = VENICE_SCM_VMID_HLOS;
	t->stats.dsm_unassigns++;
	return CELL_OK;
}

int mpss_pas_init_image(struct mpss_transport *t, uint64_t mdt_pa, uint32_t mdt_size)
{
	uint64_t ans = 0ULL;
	int rc;

	if (!t || !t->initialized || !t->armed || !t->ops_attached || !t->ops.smc_call) {
		return CELL_ESTATE;
	}
	if (mdt_pa == 0ULL || (mdt_pa & 0xfffULL) != 0ULL ||
	    mdt_size == 0u || mdt_size > 0x00100000u) {
		return CELL_EINVAL;
	}
	if (t->pas_state != MPSS_PAS_IDLE && t->pas_state != MPSS_PAS_SHUT_DOWN) {
		return CELL_ESTATE;
	}
	/* pebble_mpss_resource (adsp_start @ 0x19e4): modem_dtb PAS 38 must be running first */
	if (t->require_dtb_before_main && t->dtb_pas_id != 0u &&
	    t->dtb_pas_state != MPSS_PAS_AUTH_RUNNING) {
		return CELL_ESTATE;
	}
	rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_INIT_IMAGE,
			 VENICE_SCM_VALUE_AND_BUFFER, (uint64_t)t->mpss_pas_id,
			 mdt_pa, 0ULL, &ans);
	if (rc != 0 || ans != 0ULL) {
		t->pas_state = MPSS_PAS_FAULT;
		return CELL_EPROTO;
	}
	t->meta_pinned = true;
	t->pas_state = MPSS_PAS_HEADER_INITED;
	return CELL_OK;
}

int mpss_pas_mem_setup(struct mpss_transport *t, const struct cell_pas_seg *segs, uint32_t count)
{
	uint64_t min_pa_4k = 0ULL;
	uint64_t span_4k = 0ULL;
	uint64_t ans = 0ULL;
	int rc;

	if (!t || !t->initialized || !t->armed || !t->ops_attached || !t->ops.smc_call) {
		return CELL_ESTATE;
	}
	if (t->pas_state != MPSS_PAS_HEADER_INITED) {
		return CELL_ESTATE;
	}
	/* Strictly validate non-overlapping segments & compute exact 4K-aligned span (qcom_mdt_pas_init)! */
	rc = cell_pas_compute_span_4k(CELL_PAS_MPSS_MAIN, segs, count, &min_pa_4k, &span_4k);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_MEM_SETUP,
			 VENICE_SCM_THREE_VALUES, (uint64_t)t->mpss_pas_id,
			 min_pa_4k, span_4k, &ans);
	if (rc != 0 || ans != 0ULL) {
		t->pas_state = MPSS_PAS_FAULT;
		return CELL_EPROTO;
	}
	t->main_mem_min_pa = min_pa_4k;
	t->main_mem_span_4k = span_4k;
	t->pas_state = MPSS_PAS_MEM_READY;
	return CELL_OK;
}

int mpss_pas_auth_and_reset(struct mpss_transport *t)
{
	uint64_t ans = 0ULL;
	int rc;

	if (!t || !t->initialized || !t->armed || !t->ops_attached || !t->ops.smc_call) {
		return CELL_ESTATE;
	}
	if (t->pas_state != MPSS_PAS_MEM_READY) {
		return CELL_ESTATE;
	}
	if (t->require_dtb_before_main && t->dtb_pas_id != 0u &&
	    t->dtb_pas_state != MPSS_PAS_AUTH_RUNNING) {
		return CELL_ESTATE;
	}
	rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_AUTH_AND_RESET,
			 VENICE_SCM_ONE_VALUE, (uint64_t)t->mpss_pas_id, 0ULL, 0ULL, &ans);
	if (rc != 0 || ans != 0ULL) {
		t->pas_state = MPSS_PAS_FAULT;
		return CELL_EPROTO;
	}
	/* Once PAS_AUTH_AND_RESET(4) succeeds, TrustZone XPU locks the MPSS carveout! */
	t->main_xpu_locked = true;
	t->pas_state = MPSS_PAS_AUTH_RUNNING;
	return CELL_OK;
}

int mpss_pas_shutdown(struct mpss_transport *t)
{
	uint64_t ans = 0ULL;
	int rc;

	if (!t || !t->initialized || !t->armed || !t->ops_attached || !t->ops.smc_call) {
		return CELL_ESTATE;
	}
	if (t->pas_state != MPSS_PAS_IDLE && t->pas_state != MPSS_PAS_SHUT_DOWN) {
		t->pas_state = MPSS_PAS_STOPPING;
		rc = mpss_do_smc(t, VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_SHUTDOWN,
				 VENICE_SCM_ONE_VALUE, (uint64_t)t->mpss_pas_id, 0ULL, 0ULL, &ans);
		if (rc != 0 || ans != 0ULL) {
			/* Keep meta_pinned & main_xpu_locked = true on failed shutdown! */
			t->pas_state = MPSS_PAS_FAULT;
			return CELL_EPROTO;
		}
		t->meta_pinned = false;
		t->main_xpu_locked = false;
		t->pas_state = MPSS_PAS_SHUT_DOWN;
	}
	if (t->dsm_assigned_to_mss) {
		rc = mpss_dsm_reclaim_to_hlos(t);
		if (rc != CELL_OK) {
			return rc;
		}
	}
	if (t->dtb_pas_id != 0u &&
	    t->dtb_pas_state != MPSS_PAS_IDLE && t->dtb_pas_state != MPSS_PAS_SHUT_DOWN) {
		return mpss_dtb_pas_shutdown(t);
	}
	return CELL_OK;
}

int mpss_pas_check_host_write_allowed(struct mpss_transport *t,
				      enum cell_pas_region region,
				      uint64_t pa, uint64_t len)
{
	uint64_t min_pa = 0ULL;
	uint64_t span = 0ULL;

	if (!t || !t->initialized || !t->armed || len == 0ULL) {
		return CELL_EINVAL;
	}
	/* Host must NEVER touch DSM regions while XPU-assigned to VMID_MSS_MSA (15)! */
	if (t->dsm_assigned_to_mss) {
		uint64_t end = pa + len;
		if (end < pa) {
			return CELL_EINVAL;
		}
		if ((pa < VENICE_DSM_PART1_MEM_PA + VENICE_DSM_PART1_MEM_SIZE &&
		     VENICE_DSM_PART1_MEM_PA < end) ||
		    (pa < VENICE_DSM_PART2_MEM_PA + VENICE_DSM_PART2_MEM_SIZE &&
		     VENICE_DSM_PART2_MEM_PA < end)) {
			t->stats.xpu_blocked_accesses++;
			return CELL_ESTATE;
		}
	}
	if (region == CELL_PAS_MPSS_DTB) {
		if (t->dtb_xpu_locked || t->dtb_pas_state != MPSS_PAS_MEM_READY) {
			t->stats.xpu_blocked_accesses++;
			return CELL_ESTATE;
		}
		min_pa = t->dtb_mem_min_pa;
		span = t->dtb_mem_span_4k;
	} else if (region == CELL_PAS_MPSS_MAIN) {
		if (t->main_xpu_locked || t->pas_state != MPSS_PAS_MEM_READY) {
			t->stats.xpu_blocked_accesses++;
			return CELL_ESTATE;
		}
		min_pa = t->main_mem_min_pa;
		span = t->main_mem_span_4k;
	} else {
		return CELL_EINVAL;
	}
	if (pa < min_pa || pa >= min_pa + span || len > (min_pa + span) - pa) {
		t->stats.xpu_blocked_accesses++;
		return CELL_ENOSPC;
	}
	return CELL_OK;
}

int mpss_pas_validate_dtb_segs(const struct cell_pas_seg *segs, uint32_t count)
{
	return cell_pas_validate_segments(CELL_PAS_MPSS_DTB, segs, count);
}

/* ---- IPCC (0x01106000, ESPI 0x136 / INTID 4406, client 2) ---- */

int mpss_ipcc_enable(struct mpss_transport *t)
{
	uint32_t glink_id = (VENICE_MPSS_IPCC_CLIENT << 16) | VENICE_MPSS_GLINK_SIGNAL;
	uint32_t smp2p_id = (VENICE_MPSS_IPCC_CLIENT << 16) | VENICE_MPSS_SMP2P_SIGNAL;
	int rc;

	if (!mpss_can_mmio(t)) {
		return CELL_ESTATE;
	}
	t->stats.mmio_writes++;
	rc = t->ops.mmio_write32(t->ops.ctx, VENICE_IPCC_MPROC_PA + VENICE_IPCC_ENABLE_OFF, glink_id);
	if (rc != 0) {
		return rc;
	}
	t->stats.mmio_writes++;
	rc = t->ops.mmio_write32(t->ops.ctx, VENICE_IPCC_MPROC_PA + VENICE_IPCC_ENABLE_OFF, smp2p_id);
	if (rc != 0) {
		return rc;
	}
	if (t->ops.irq_enable) {
		rc = t->ops.irq_enable(t->ops.ctx, VENICE_IPCC_INTID);
		if (rc != 0) {
			return rc;
		}
	}
	t->ipcc.enabled = true;
	return CELL_OK;
}

int mpss_ipcc_disable(struct mpss_transport *t)
{
	uint32_t glink_id = (VENICE_MPSS_IPCC_CLIENT << 16) | VENICE_MPSS_GLINK_SIGNAL;
	uint32_t smp2p_id = (VENICE_MPSS_IPCC_CLIENT << 16) | VENICE_MPSS_SMP2P_SIGNAL;

	if (!mpss_can_mmio(t)) {
		return CELL_ESTATE;
	}
	if (t->ops.irq_disable) {
		(void)t->ops.irq_disable(t->ops.ctx, VENICE_IPCC_INTID);
	}
	t->stats.mmio_writes++;
	(void)t->ops.mmio_write32(t->ops.ctx, VENICE_IPCC_MPROC_PA + VENICE_IPCC_DISABLE_OFF, glink_id);
	t->stats.mmio_writes++;
	(void)t->ops.mmio_write32(t->ops.ctx, VENICE_IPCC_MPROC_PA + VENICE_IPCC_DISABLE_OFF, smp2p_id);
	t->ipcc.enabled = false;
	return CELL_OK;
}

int mpss_ipcc_ring(struct mpss_transport *t, uint32_t signal)
{
	uint32_t word;
	int rc;

	if (!mpss_can_mmio(t) || !t->ipcc.enabled) {
		return CELL_ESTATE;
	}
	if (signal != VENICE_MPSS_GLINK_SIGNAL && signal != VENICE_MPSS_SMP2P_SIGNAL) {
		return CELL_EINVAL;
	}
	word = (VENICE_MPSS_IPCC_CLIENT << 16) | signal;
	t->stats.mmio_writes++;
	rc = t->ops.mmio_write32(t->ops.ctx, VENICE_IPCC_MPROC_PA + VENICE_IPCC_SEND_OFF, word);
	if (rc == 0) {
		if (signal == VENICE_MPSS_GLINK_SIGNAL) {
			t->ipcc.glink_tx_rings++;
		} else {
			t->ipcc.smp2p_tx_rings++;
		}
	}
	return rc;
}

int mpss_ipcc_drain_irqs(struct mpss_transport *t, uint32_t max_iters)
{
	if (!mpss_can_mmio(t) || !t->ipcc.enabled) {
		return CELL_ESTATE;
	}
	if (max_iters == 0u || max_iters > 64u) {
		max_iters = 16u;
	}
	for (uint32_t i = 0u; i < max_iters; i++) {
		uint32_t who = VENICE_IPCC_NOBODY;
		uint32_t client, sig;
		int rc;

		t->stats.mmio_reads++;
		rc = t->ops.mmio_read32(t->ops.ctx, VENICE_IPCC_MPROC_PA + VENICE_IPCC_RECV_OFF, &who);
		if (rc != 0) {
			return rc;
		}
		if (who == VENICE_IPCC_NOBODY) {
			break;
		}
		client = who >> 16;
		sig = who & 0xffffu;
		if (client != VENICE_MPSS_IPCC_CLIENT) {
			/* Never clear another subsystem's IPCC doorbell! */
			t->ipcc.foreign_ignored++;
			break;
		}
		t->stats.mmio_writes++;
		rc = t->ops.mmio_write32(t->ops.ctx, VENICE_IPCC_MPROC_PA + VENICE_IPCC_CLEAR_OFF, who);
		if (rc != 0) {
			return rc;
		}
		if (sig == VENICE_MPSS_GLINK_SIGNAL) {
			t->ipcc.glink_rx_irqs++;
		} else if (sig == VENICE_MPSS_SMP2P_SIGNAL) {
			t->ipcc.smp2p_rx_irqs++;
		} else {
			t->ipcc.foreign_ignored++;
		}
	}
	return CELL_OK;
}

/* ---- SMP2P (item 435 remote->AP, item 428 AP->remote) ---- */

int mpss_smp2p_init_local(struct mpss_transport *t)
{
	uint8_t item[40];

	if (!t || !t->initialized || !t->armed) {
		return CELL_ESTATE;
	}
	cell_memset(item, 0, sizeof(item));
	cell_wr_le32(item + 0, VENICE_SMP2P_MAGIC);
	cell_wr_le32(item + 4, VENICE_SMP2P_VERSION | (VENICE_SMP2P_RESTART_ACKS << 8));
	cell_wr_le16(item + 8, (uint16_t)VENICE_AP_LOCAL_PID);
	cell_wr_le16(item + 10, (uint16_t)VENICE_MPSS_REMOTE_PID);
	cell_wr_le16(item + 12, VENICE_SMP2P_MAX_ENTRIES);
	cell_wr_le16(item + 14, 1u); /* valid entries = 1 */
	cell_wr_le32(item + 16, 0u); /* flags */
	cell_memcpy(item + 20, "master-kernel", 13u);
	cell_wr_le32(item + 36, 0u); /* initial bits */

	if (t->ops_attached && t->ops.smem_write) {
		int rc;
		t->stats.smem_writes++;
		rc = t->ops.smem_write(t->ops.ctx, VENICE_MPSS_SMP2P_SMEM_OURS, item, (uint32_t)sizeof(item));
		if (rc != 0) {
			return rc;
		}
	}
	t->smp2p.local_inited = true;
	t->smp2p.local_flags = 0u;
	t->smp2p.local_bits = 0u;
	return CELL_OK;
}

int mpss_smp2p_parse_remote(struct mpss_transport *t, const uint8_t *raw, uint32_t len)
{
	uint32_t magic, ver_word, flags;
	uint16_t total, valid;

	if (!t || !raw || len < 20u) {
		return CELL_EBADMSG;
	}
	magic = cell_rd_le32(raw + 0);
	ver_word = cell_rd_le32(raw + 4);
	total = cell_rd_le16(raw + 12);
	valid = cell_rd_le16(raw + 14);
	flags = cell_rd_le32(raw + 16);

	if (magic != VENICE_SMP2P_MAGIC || (ver_word & 0xffu) != VENICE_SMP2P_VERSION ||
	    valid > VENICE_SMP2P_MAX_ENTRIES || valid > total) {
		return CELL_EPROTO;
	}
	if ((uint32_t)valid > (len - 20u) / 20u) {
		return CELL_EBADMSG;
	}

	t->smp2p.remote_valid = true;
	t->smp2p.remote_flags = flags;
	if ((flags & VENICE_SMP2P_RESTART_DONE) != 0u) {
		t->smp2p.local_flags |= VENICE_SMP2P_RESTART_ACK;
	} else {
		t->smp2p.local_flags &= ~VENICE_SMP2P_RESTART_ACK;
	}

	for (uint32_t i = 0u; i < valid; i++) {
		char name[16];
		uint32_t val;

		cell_memcpy(name, raw + 20u + i * 20u, 16u);
		val = cell_rd_le32(raw + 36u + i * 20u);
		if (mpss_streq_16(name, "slave-kernel")) {
			t->smp2p.remote_bits = val;
			if ((val & (1u << VENICE_MPSS_SMP2P_IN_FATAL)) != 0u) {
				t->smp2p.fatal_seen = true;
			}
			if ((val & (1u << VENICE_MPSS_SMP2P_IN_READY)) != 0u) {
				t->smp2p.ready_seen = true;
			}
			if ((val & (1u << VENICE_MPSS_SMP2P_IN_HANDOVER)) != 0u) {
				t->smp2p.handover_seen = true;
			}
			if ((val & (1u << VENICE_MPSS_SMP2P_IN_STOP_ACK)) != 0u) {
				t->smp2p.stop_ack_seen = true;
			}
			if ((val & (1u << VENICE_MPSS_SMP2P_IN_SHUTDOWN)) != 0u) {
				t->smp2p.shutdown_seen = true;
			}
		}
	}
	return CELL_OK;
}

int mpss_smp2p_set_stop(struct mpss_transport *t, bool asserted)
{
	uint8_t item[40];

	if (!t || !t->initialized || !t->armed || !t->smp2p.local_inited) {
		return CELL_ESTATE;
	}
	if (asserted) {
		t->smp2p.local_bits |= (1u << VENICE_MPSS_SMP2P_OUT_STOP);
	} else {
		t->smp2p.local_bits &= ~(1u << VENICE_MPSS_SMP2P_OUT_STOP);
	}

	cell_memset(item, 0, sizeof(item));
	cell_wr_le32(item + 0, VENICE_SMP2P_MAGIC);
	cell_wr_le32(item + 4, VENICE_SMP2P_VERSION | (VENICE_SMP2P_RESTART_ACKS << 8));
	cell_wr_le16(item + 8, (uint16_t)VENICE_AP_LOCAL_PID);
	cell_wr_le16(item + 10, (uint16_t)VENICE_MPSS_REMOTE_PID);
	cell_wr_le16(item + 12, VENICE_SMP2P_MAX_ENTRIES);
	cell_wr_le16(item + 14, 1u);
	cell_wr_le32(item + 16, t->smp2p.local_flags);
	cell_memcpy(item + 20, "master-kernel", 13u);
	cell_wr_le32(item + 36, t->smp2p.local_bits);

	if (t->ops_attached && t->ops.smem_write) {
		int rc;
		t->stats.smem_writes++;
		rc = t->ops.smem_write(t->ops.ctx, VENICE_MPSS_SMP2P_SMEM_OURS, item, (uint32_t)sizeof(item));
		if (rc != 0) {
			return rc;
		}
	}
	if (t->ipcc.enabled) {
		return mpss_ipcc_ring(t, VENICE_MPSS_SMP2P_SIGNAL);
	}
	return CELL_OK;
}

/* ---- GLINK / QRTR ("IPCRTR") State Machine ---- */

uint64_t mpss_glink_msg_len(uint16_t cmd, uint32_t param2, uint32_t piece)
{
	uint64_t whole = 8ULL;

	if (cmd == MPSS_GLINK_CMD_OPEN) {
		whole += (uint64_t)param2;
	} else if (cmd == MPSS_GLINK_CMD_INTENT) {
		whole += 8ULL * (uint64_t)param2;
	} else if (cmd == MPSS_GLINK_CMD_DATA || cmd == MPSS_GLINK_CMD_DATA_MORE) {
		whole = 16ULL + (uint64_t)piece;
	}
	return (whole + 7ULL) & ~7ULL;
}

int mpss_glink_start_handshake(struct mpss_transport *t)
{
	if (!t || !t->initialized || !t->armed) {
		return CELL_ESTATE;
	}
	if (t->smp2p.fatal_seen || t->smp2p.shutdown_seen) {
		t->glink.state = MPSS_GLINK_ERROR;
		return CELL_ESTATE;
	}
	t->glink.state = MPSS_GLINK_VERSION_SENT;
	return CELL_OK;
}

int mpss_glink_post_dts_intents(struct mpss_transport *t)
{
	if (!t || !t->initialized || !t->armed) {
		return CELL_ESTATE;
	}
	if (t->glink.state != MPSS_GLINK_OPEN_ACKED) {
		return CELL_ESTATE;
	}
	/* DTS qcom,modem_qrtr intents: <0x800 5, 0x2000 3, 0x4400 2> = 10 total */
	t->glink.intents_posted = MPSS_GLINK_MAX_INTENTS;
	t->glink.state = MPSS_GLINK_INTENTS_POSTED;
	if (t->glink.qrtr_hello_rx) {
		t->glink.state = MPSS_GLINK_READY;
	}
	return CELL_OK;
}

int mpss_glink_process_cmd(struct mpss_transport *t, uint16_t cmd,
			   uint16_t param1, uint32_t param2,
			   const uint8_t *payload, uint32_t payload_len)
{
	if (!t || !t->initialized || !t->armed) {
		return CELL_ESTATE;
	}
	if (t->smp2p.fatal_seen || t->smp2p.shutdown_seen) {
		t->glink.state = MPSS_GLINK_ERROR;
		return CELL_ESTATE;
	}
	switch (cmd) {
	case MPSS_GLINK_CMD_VERSION_ACK:
		if (t->glink.state != MPSS_GLINK_VERSION_SENT || param1 != MPSS_GLINK_VERSION_1) {
			t->glink.state = MPSS_GLINK_ERROR;
			return CELL_EPROTO;
		}
		t->glink.negotiated_version = param1;
		t->glink.state = MPSS_GLINK_VERSION_ACKED;
		t->glink.state = MPSS_GLINK_OPEN_SENT;
		return CELL_OK;
	case MPSS_GLINK_CMD_OPEN:
		/* Accept remote OPEN for "IPCRTR" channel */
		if (payload && payload_len >= 6u && cell_memcmp(payload, VENICE_MPSS_GLINK_CH_QRTR, 6u) == 0) {
			t->glink.remote_cid = param1;
		}
		return CELL_OK;
	case MPSS_GLINK_CMD_OPEN_ACK:
		if (t->glink.state != MPSS_GLINK_OPEN_SENT || param1 != t->glink.local_cid) {
			t->glink.state = MPSS_GLINK_ERROR;
			return CELL_EPROTO;
		}
		t->glink.state = MPSS_GLINK_OPEN_ACKED;
		return CELL_OK;
	case MPSS_GLINK_CMD_DATA:
	case MPSS_GLINK_CMD_DATA_MORE:
		if (t->glink.state < MPSS_GLINK_INTENTS_POSTED) {
			return CELL_ESTATE;
		}
		if (!payload || payload_len == 0u) {
			return CELL_EBADMSG;
		}
		return mpss_qrtr_process_rx(t, payload, payload_len);
	case MPSS_GLINK_CMD_CLOSE:
	case MPSS_GLINK_CMD_CLOSE_ACK:
		t->glink.state = MPSS_GLINK_CLOSED;
		t->glink.qrtr_hello_rx = false;
		return CELL_OK;
	case MPSS_GLINK_CMD_INTENT:
	case MPSS_GLINK_CMD_DONE:
	case MPSS_GLINK_CMD_READ_NOTIFY:
	case MPSS_GLINK_CMD_SIGNALS:
		(void)param2;
		return CELL_OK;
	default:
		return CELL_EOPNOTSUPP;
	}
}

int mpss_qrtr_process_rx(struct mpss_transport *t, const uint8_t *frame, uint32_t len)
{
	struct cell_qrtr_hdr qh;
	uint32_t poff = 0u;
	int rc;

	if (!t || !frame) {
		return CELL_EINVAL;
	}
	rc = cell_qrtr_decode(frame, len, &qh, &poff);
	if (rc != CELL_OK) {
		t->glink.qrtr_rx_malformed++;
		return rc;
	}
	t->glink.qrtr_rx_packets++;

	if (qh.type == QRTR_PKT_HELLO) {
		t->glink.qrtr_hello_rx = true;
		t->glink.qrtr_hello_sent = true;
		if (t->glink.state == MPSS_GLINK_INTENTS_POSTED) {
			t->glink.state = MPSS_GLINK_READY;
		}
		return CELL_OK;
	}
	if (qh.type == QRTR_PKT_NEW_SERVER || qh.type == QRTR_PKT_DEL_SERVER) {
		struct cell_qrtr_ctrl ctrl;
		rc = cell_qrtr_decode_ctrl(frame + poff, qh.size, &ctrl);
		if (rc != CELL_OK) {
			t->glink.qrtr_rx_malformed++;
			return rc;
		}
		if (qh.type == QRTR_PKT_NEW_SERVER) {
			for (uint32_t i = 0u; i < MPSS_QRTR_MAX_SERVICES; i++) {
				if (t->glink.services[i].valid &&
				    t->glink.services[i].service == ctrl.service &&
				    t->glink.services[i].instance == ctrl.instance) {
					t->glink.services[i].node = ctrl.node;
					t->glink.services[i].port = ctrl.port;
					return CELL_OK;
				}
			}
			for (uint32_t i = 0u; i < MPSS_QRTR_MAX_SERVICES; i++) {
				if (!t->glink.services[i].valid) {
					t->glink.services[i].valid = true;
					t->glink.services[i].service = ctrl.service;
					t->glink.services[i].instance = ctrl.instance;
					t->glink.services[i].node = ctrl.node;
					t->glink.services[i].port = ctrl.port;
					return CELL_OK;
				}
			}
			return CELL_ENOSPC;
		}
		for (uint32_t i = 0u; i < MPSS_QRTR_MAX_SERVICES; i++) {
			if (t->glink.services[i].valid &&
			    t->glink.services[i].service == ctrl.service &&
			    t->glink.services[i].instance == ctrl.instance) {
				cell_memset(&t->glink.services[i], 0, sizeof(t->glink.services[i]));
			}
		}
		return CELL_OK;
	}
	if (qh.type == QRTR_PKT_BYE) {
		cell_memset(t->glink.services, 0, sizeof(t->glink.services));
		t->glink.qrtr_hello_rx = false;
		return CELL_OK;
	}
	return CELL_OK;
}

const struct mpss_qrtr_svc_entry *mpss_qrtr_find_service(const struct mpss_transport *t,
							 uint32_t service_id)
{
	if (!t) {
		return NULL;
	}
	for (uint32_t i = 0u; i < MPSS_QRTR_MAX_SERVICES; i++) {
		if (t->glink.services[i].valid && t->glink.services[i].service == service_id) {
			return &t->glink.services[i];
		}
	}
	return NULL;
}

/* ---- Memshare (client_id 0, 1, 2, 5, 6, 7, 8) ---- */

static struct mpss_memshare_client *ms_find_mut(struct mpss_transport *t, uint32_t client_id)
{
	for (uint32_t i = 0u; i < MPSS_MEMSHARE_NUM_CLIENTS; i++) {
		if (t->memshare[i].client_id == client_id) {
			return &t->memshare[i];
		}
	}
	return NULL;
}

const struct mpss_memshare_client *mpss_memshare_lookup(const struct mpss_transport *t,
							uint32_t client_id)
{
	if (!t) {
		return NULL;
	}
	for (uint32_t i = 0u; i < MPSS_MEMSHARE_NUM_CLIENTS; i++) {
		if (t->memshare[i].client_id == client_id) {
			return &t->memshare[i];
		}
	}
	return NULL;
}

int mpss_memshare_alloc(struct mpss_transport *t, uint32_t client_id,
			uint32_t req_bytes, uint64_t *out_pa, uint32_t *out_bytes)
{
	struct mpss_memshare_client *c;
	uint64_t pa = 0ULL;
	int rc;

	if (!t || !t->initialized || !out_pa || !out_bytes) {
		return CELL_EINVAL;
	}
	if (!t->armed) {
		return CELL_ESTATE;
	}
	c = ms_find_mut(t, client_id);
	if (!c) {
		t->stats.memshare_rejected++;
		return CELL_ENOENT;
	}
	if (req_bytes > c->max_bytes) {
		t->stats.memshare_rejected++;
		return CELL_ENOSPC;
	}
	if (c->max_bytes == 0u || req_bytes == 0u) {
		*out_pa = 0ULL;
		*out_bytes = 0u;
		return CELL_OK;
	}
	if (c->allocated) {
		if (c->alloc_bytes != req_bytes) {
			return CELL_EBUSY;
		}
		*out_pa = c->alloc_pa;
		*out_bytes = c->alloc_bytes;
		return CELL_OK;
	}
	if (!t->ops_attached || !t->ops.memshare_alloc) {
		return CELL_ENOENT;
	}
	rc = t->ops.memshare_alloc(t->ops.ctx, client_id, req_bytes, &pa);
	if (rc != 0 || pa == 0ULL) {
		return (rc != 0) ? rc : CELL_ENOSPC;
	}
	c->allocated = true;
	c->alloc_pa = pa;
	c->alloc_bytes = req_bytes;
	t->stats.memshare_allocs++;
	*out_pa = pa;
	*out_bytes = req_bytes;
	return CELL_OK;
}

int mpss_memshare_free(struct mpss_transport *t, uint32_t client_id)
{
	struct mpss_memshare_client *c;

	if (!t || !t->initialized) {
		return CELL_EINVAL;
	}
	c = ms_find_mut(t, client_id);
	if (!c) {
		return CELL_ENOENT;
	}
	if (!c->allocated) {
		return CELL_OK;
	}
	if (t->ops_attached && t->ops.memshare_free) {
		t->ops.memshare_free(t->ops.ctx, client_id, c->alloc_pa, c->alloc_bytes);
	}
	c->allocated = false;
	c->alloc_pa = 0ULL;
	c->alloc_bytes = 0u;
	t->stats.memshare_frees++;
	return CELL_OK;
}

void mpss_transport_quiesce(struct mpss_transport *t)
{
	if (!t || !t->initialized) {
		return;
	}
	if (t->armed && t->ipcc.enabled) {
		(void)mpss_ipcc_disable(t);
	}
	for (uint32_t i = 0u; i < MPSS_MEMSHARE_NUM_CLIENTS; i++) {
		if (t->memshare[i].allocated) {
			(void)mpss_memshare_free(t, t->memshare[i].client_id);
		}
	}
	if (t->armed &&
	    ((t->pas_state != MPSS_PAS_IDLE && t->pas_state != MPSS_PAS_SHUT_DOWN) ||
	     (t->dtb_pas_state != MPSS_PAS_IDLE && t->dtb_pas_state != MPSS_PAS_SHUT_DOWN) ||
	     t->dsm_assigned_to_mss)) {
		(void)mpss_pas_shutdown(t);
	}
	t->glink.state = MPSS_GLINK_CLOSED;
	t->glink.qrtr_hello_rx = false;
	t->armed = false;
}

/* ---- Verified PAS Boot Sequence ---- */

int mpss_pas_boot_verified(struct mpss_transport *t, uint64_t mdt_pa, uint32_t mdt_size,
			   const struct cell_pas_seg *main_segs, uint32_t main_count,
			   const struct cell_pas_seg *dtb_segs, uint32_t dtb_count)
{
	int rc;

	if (!t || !t->initialized || !t->armed || !t->ops_attached || !t->ops.smc_call) {
		return CELL_ESTATE;
	}
	rc = cell_pas_validate_segments(CELL_PAS_MPSS_MAIN, main_segs, main_count);
	if (rc != CELL_OK) {
		return rc;
	}
	if (dtb_segs != NULL || dtb_count != 0u) {
		rc = mpss_pas_validate_dtb_segs(dtb_segs, dtb_count);
		if (rc != CELL_OK) {
			return rc;
		}
	}
	rc = mpss_pas_check_supported(t);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = mpss_pas_init_image(t, mdt_pa, mdt_size);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = mpss_pas_mem_setup(t, main_segs, main_count);
	if (rc != CELL_OK) {
		(void)mpss_pas_shutdown(t);
		return rc;
	}
	rc = mpss_pas_auth_and_reset(t);
	if (rc != CELL_OK) {
		(void)mpss_pas_shutdown(t);
		return rc;
	}
	return CELL_OK;
}

int mpss_pas_boot_two_phase_verified(struct mpss_transport *t,
				     uint64_t dtb_mdt_pa, uint32_t dtb_mdt_size,
				     const struct cell_pas_seg *dtb_segs, uint32_t dtb_count,
				     uint64_t main_mdt_pa, uint32_t main_mdt_size,
				     const struct cell_pas_seg *main_segs, uint32_t main_count)
{
	int rc;

	if (!t || !t->initialized || !t->armed || !t->ops_attached || !t->ops.smc_call) {
		return CELL_ESTATE;
	}
	rc = mpss_pas_validate_dtb_segs(dtb_segs, dtb_count);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = cell_pas_validate_segments(CELL_PAS_MPSS_MAIN, main_segs, main_count);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = mpss_pas_check_supported(t);
	if (rc != CELL_OK) {
		return rc;
	}
	/* Phase 1: modem_dtb.mdt (PAS ID 38) */
	rc = mpss_dtb_pas_init_image(t, dtb_mdt_pa, dtb_mdt_size);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = mpss_dtb_pas_mem_setup(t, dtb_segs, dtb_count);
	if (rc != CELL_OK) {
		(void)mpss_dtb_pas_shutdown(t);
		return rc;
	}
	rc = mpss_dtb_pas_auth_and_reset(t);
	if (rc != CELL_OK) {
		(void)mpss_dtb_pas_shutdown(t);
		return rc;
	}
	/* Optional DSM MP_ASSIGN (HLOS VMID 3 -> MSS_MSA VMID 15) */
	if (t->ops.mp_assign != NULL) {
		rc = mpss_dsm_assign_to_mss(t);
		if (rc != CELL_OK) {
			(void)mpss_dtb_pas_shutdown(t);
			return rc;
		}
	}
	/* Phase 2: modem.mdt (PAS ID 4) */
	rc = mpss_pas_init_image(t, main_mdt_pa, main_mdt_size);
	if (rc != CELL_OK) {
		(void)mpss_pas_shutdown(t);
		return rc;
	}
	rc = mpss_pas_mem_setup(t, main_segs, main_count);
	if (rc != CELL_OK) {
		(void)mpss_pas_shutdown(t);
		return rc;
	}
	rc = mpss_pas_auth_and_reset(t);
	if (rc != CELL_OK) {
		(void)mpss_pas_shutdown(t);
		return rc;
	}
	return CELL_OK;
}

/* ---- SMEM Partition TOC Parser (0x82700000, 4 MiB) ----
 * Matches Linux drivers/soc/qcom/smem.c and adsp-v75/src/board/smem.h
 * (verified on live SM8950 in r1367: n=28, partition 0-1 at 0x2fb000).
 * Copies out using strictly 32-bit aligned volatile reads when 4B-aligned
 * so VM_WIMG_WCOMB mappings are safe against unaligned faults and peer writes.
 */
static bool mpss_smem_peek(const uint8_t *base, uint32_t total_size,
			   uint64_t offset, void *dst, uint32_t size)
{
	uint8_t *out = (uint8_t *)dst;
	uint32_t off;
	uint32_t i = 0u;

	if (!base || !dst || offset > (uint64_t)total_size ||
	    (uint64_t)size > (uint64_t)total_size - offset) {
		return false;
	}
	if (size == 0u) {
		return true;
	}
	off = (uint32_t)offset;
	if (((uintptr_t)base & 3u) == 0u) {
		const volatile uint32_t *base32 = (const volatile uint32_t *)(const void *)base;
		while (i < size) {
			uint32_t cur = off + i;
			uint32_t word_off = cur & ~3u;
			uint32_t byte_in_word = cur & 3u;
			if (word_off <= total_size - 4u) {
				uint32_t w = base32[word_off >> 2];
				uint32_t take = 4u - byte_in_word;
				if (take > size - i) {
					take = size - i;
				}
				for (uint32_t k = 0u; k < take; k++) {
					out[i + k] = (uint8_t)((w >> (8u * (byte_in_word + k))) & 0xffu);
				}
				i += take;
				continue;
			}
			out[i] = ((const volatile uint8_t *)base)[cur];
			i++;
		}
		return true;
	}
	for (; i < size; i++) {
		out[i] = ((const volatile uint8_t *)base)[off + i];
	}
	return true;
}

static bool mpss_smem_locate_part(const uint8_t *smem_base, uint32_t smem_size,
				  uint32_t host0, uint32_t host1,
				  uint32_t *poff_out, uint32_t *psize_out,
				  uint32_t *cacheline_out, uint32_t *ver_out,
				  uint32_t *cnt_out)
{
	uint8_t thdr[MPSS_SMEM_PTABLE_HDR_SIZE];
	uint32_t ptable_off, magic, ver, num_entries;

	if (!smem_base || smem_size < 4096u || smem_size > VENICE_SMEM_SIZE) {
		return false;
	}
	ptable_off = smem_size - 4096u;
	if (!mpss_smem_peek(smem_base, smem_size, ptable_off, thdr, sizeof(thdr))) {
		return false;
	}
	magic = cell_rd_le32(thdr + 0);
	ver = cell_rd_le32(thdr + 4);
	num_entries = cell_rd_le32(thdr + 8);
	if (magic != MPSS_SMEM_PTABLE_MAGIC || ver != 1u ||
	    num_entries == 0u || num_entries > MPSS_SMEM_PTABLE_MAX_ENTRIES) {
		return false;
	}
	if (ver_out) {
		*ver_out = ver;
	}
	if (cnt_out) {
		*cnt_out = num_entries;
	}
	for (uint32_t i = 0u; i < num_entries; i++) {
		uint8_t ent[MPSS_SMEM_PTABLE_ENT_SIZE];
		uint8_t phdr[MPSS_SMEM_PARTITION_HDR_SIZE];
		uint64_t eoff = (uint64_t)ptable_off + MPSS_SMEM_PTABLE_HDR_SIZE +
				(uint64_t)i * MPSS_SMEM_PTABLE_ENT_SIZE;
		uint32_t poff, psize, eh0, eh1, cacheline;
		uint32_t p_magic, p_size, free_u, free_c;

		if (eoff + MPSS_SMEM_PTABLE_ENT_SIZE > (uint64_t)smem_size) {
			break;
		}
		if (!mpss_smem_peek(smem_base, smem_size, eoff, ent, sizeof(ent))) {
			break;
		}
		poff = cell_rd_le32(ent + 0);
		psize = cell_rd_le32(ent + 4);
		eh0 = cell_rd_le16(ent + 12);
		eh1 = cell_rd_le16(ent + 14);
		cacheline = cell_rd_le32(ent + 16);
		if (poff == 0u || psize == 0u) {
			continue;
		}
		if (!((eh0 == host0 && eh1 == host1) || (eh0 == host1 && eh1 == host0))) {
			continue;
		}
		if (psize < MPSS_SMEM_PARTITION_HDR_SIZE ||
		    (uint64_t)poff + (uint64_t)psize > (uint64_t)ptable_off) {
			return false;
		}
		if (!mpss_smem_peek(smem_base, smem_size, poff, phdr, sizeof(phdr))) {
			return false;
		}
		p_magic = cell_rd_le32(phdr + 0);
		p_size = cell_rd_le32(phdr + 8);
		free_u = cell_rd_le32(phdr + 12);
		free_c = cell_rd_le32(phdr + 16);
		if (p_magic != MPSS_SMEM_PARTITION_MAGIC || p_size != psize ||
		    free_u > p_size || free_c > p_size) {
			return false;
		}
		if (poff_out) {
			*poff_out = poff;
		}
		if (psize_out) {
			*psize_out = psize;
		}
		if (cacheline_out) {
			*cacheline_out = cacheline;
		}
		return true;
	}
	return false;
}

static uint32_t mpss_smem_walk_partition(const uint8_t *smem_base, uint32_t smem_size,
					 uint32_t poff, uint32_t psize, uint32_t cacheline,
					 uint32_t want_item, bool find_one,
					 struct mpss_smem_item_desc *out)
{
	uint8_t phdr[MPSS_SMEM_PARTITION_HDR_SIZE];
	uint32_t p_magic, p_size, free_u, free_c;
	uint32_t at, count = 0u;

	if (!mpss_smem_peek(smem_base, smem_size, poff, phdr, sizeof(phdr))) {
		return 0u;
	}
	p_magic = cell_rd_le32(phdr + 0);
	p_size = cell_rd_le32(phdr + 8);
	free_u = cell_rd_le32(phdr + 12);
	free_c = cell_rd_le32(phdr + 16);
	if (p_magic != MPSS_SMEM_PARTITION_MAGIC || p_size != psize ||
	    free_u > p_size || free_c > p_size ||
	    (uint64_t)poff + (uint64_t)p_size > (uint64_t)smem_size) {
		return 0u;
	}

	/* Bottom-up uncached region: entry header + padding_header + item payload. */
	at = MPSS_SMEM_PARTITION_HDR_SIZE;
	for (uint32_t guard = 0u; guard < 1024u && at + MPSS_SMEM_ENTRY_HDR_SIZE <= free_u; guard++) {
		uint8_t ih[MPSS_SMEM_ENTRY_HDR_SIZE];
		uint16_t canary, iid, pad_data, pad_hdr;
		uint32_t isz;
		uint64_t step;

		if (!mpss_smem_peek(smem_base, smem_size, (uint64_t)poff + at, ih, sizeof(ih))) {
			break;
		}
		canary = cell_rd_le16(ih + 0);
		iid = cell_rd_le16(ih + 2);
		isz = cell_rd_le32(ih + 4);
		pad_data = cell_rd_le16(ih + 8);
		pad_hdr = cell_rd_le16(ih + 10);
		if (canary != 0xa5a5u || isz > p_size || pad_data > isz) {
			break;
		}
		step = (uint64_t)MPSS_SMEM_ENTRY_HDR_SIZE + (uint64_t)pad_hdr + (uint64_t)isz;
		if (step > (uint64_t)(free_u - at)) {
			break;
		}
		if (!find_one || iid == want_item) {
			if (find_one && out && !out->found) {
				out->found = true;
				out->item_id = iid;
				out->offset = poff + at + MPSS_SMEM_ENTRY_HDR_SIZE + pad_hdr;
				out->size = isz - pad_data;
			}
			count++;
			if (find_one && out && out->found) {
				return count;
			}
		}
		at += (uint32_t)step;
	}

	/* Top-down cached region: item payload precedes cacheline-aligned entry header. */
	if (cacheline == 0u || (cacheline & (cacheline - 1u)) != 0u || cacheline > p_size) {
		return count;
	}
	uint32_t step_back = (MPSS_SMEM_ENTRY_HDR_SIZE + cacheline - 1u) & ~(cacheline - 1u);
	if (step_back == 0u || step_back > p_size) {
		return count;
	}
	for (uint32_t guard = 0u, cat = p_size - step_back;
	     guard < 1024u && cat > free_c && cat < p_size;
	     guard++) {
		uint8_t ih[MPSS_SMEM_ENTRY_HDR_SIZE];
		uint16_t canary, iid, pad_data;
		uint32_t isz;

		if (!mpss_smem_peek(smem_base, smem_size, (uint64_t)poff + cat, ih, sizeof(ih))) {
			break;
		}
		canary = cell_rd_le16(ih + 0);
		iid = cell_rd_le16(ih + 2);
		isz = cell_rd_le32(ih + 4);
		pad_data = cell_rd_le16(ih + 8);
		if (canary != 0xa5a5u || isz > cat || pad_data > isz || cat - isz < free_c) {
			break;
		}
		if (!find_one || iid == want_item) {
			if (find_one && out && !out->found) {
				out->found = true;
				out->item_id = iid;
				out->offset = poff + cat - isz;
				out->size = isz - pad_data;
			}
			count++;
			if (find_one && out && out->found) {
				return count;
			}
		}
		if (step_back > cat || isz > cat - step_back) {
			break;
		}
		cat -= (isz + step_back);
	}
	return count;
}

int mpss_smem_find_item(const uint8_t *smem_base, uint32_t smem_size,
			uint32_t host0, uint32_t host1, uint32_t item_id,
			struct mpss_smem_item_desc *out)
{
	uint8_t thdr[MPSS_SMEM_PTABLE_HDR_SIZE];
	uint32_t ptable_off, magic, ver, num_entries;
	uint32_t poff = 0u, psize = 0u, cacheline = 0u;

	if (!smem_base || !out || smem_size < 4096u || smem_size > VENICE_SMEM_SIZE) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	ptable_off = smem_size - 4096u;
	if (!mpss_smem_peek(smem_base, smem_size, ptable_off, thdr, sizeof(thdr))) {
		return CELL_EPROTO;
	}
	magic = cell_rd_le32(thdr + 0);
	ver = cell_rd_le32(thdr + 4);
	num_entries = cell_rd_le32(thdr + 8);
	if (magic != MPSS_SMEM_PTABLE_MAGIC || ver != 1u ||
	    num_entries == 0u || num_entries > MPSS_SMEM_PTABLE_MAX_ENTRIES) {
		return CELL_EPROTO;
	}
	if (!mpss_smem_locate_part(smem_base, smem_size, host0, host1,
				   &poff, &psize, &cacheline, NULL, NULL)) {
		return CELL_ENOENT;
	}
	(void)mpss_smem_walk_partition(smem_base, smem_size, poff, psize, cacheline,
				       item_id, true, out);
	return out->found ? CELL_OK : CELL_ENOENT;
}

int mpss_smem_parse_toc(const uint8_t *smem_base, uint32_t smem_size,
			struct mpss_smem_toc_info *out)
{
	uint8_t thdr[MPSS_SMEM_PTABLE_HDR_SIZE];
	uint32_t ptable_off, magic, ver, num_entries;
	uint32_t poff = 0u, psize = 0u, cacheline = 0u;

	if (!smem_base || !out || smem_size < 4096u || smem_size > VENICE_SMEM_SIZE) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	ptable_off = smem_size - 4096u;
	if (!mpss_smem_peek(smem_base, smem_size, ptable_off, thdr, sizeof(thdr))) {
		return CELL_EPROTO;
	}
	magic = cell_rd_le32(thdr + 0);
	ver = cell_rd_le32(thdr + 4);
	num_entries = cell_rd_le32(thdr + 8);
	if (magic != MPSS_SMEM_PTABLE_MAGIC || ver != 1u ||
	    num_entries == 0u || num_entries > MPSS_SMEM_PTABLE_MAX_ENTRIES) {
		return CELL_EPROTO;
	}
	out->valid = true;
	out->version = ver;
	out->num_entries = num_entries;
	out->total_size = smem_size;
	if (mpss_smem_locate_part(smem_base, smem_size, VENICE_AP_LOCAL_PID,
				  VENICE_MPSS_REMOTE_PID,
				  &poff, &psize, &cacheline, NULL, NULL)) {
		out->part_01_found = true;
		out->part_01_offset = poff;
		out->part_01_size = psize;
		out->part_01_cacheline = cacheline;
		out->part_01_item_count = mpss_smem_walk_partition(
			smem_base, smem_size, poff, psize, cacheline, 0u, false, NULL);
		(void)mpss_smem_walk_partition(smem_base, smem_size, poff, psize, cacheline,
					       VENICE_MPSS_SMP2P_SMEM_OURS, true,
					       &out->item_smp2p_ours);
		(void)mpss_smem_walk_partition(smem_base, smem_size, poff, psize, cacheline,
					       VENICE_MPSS_SMP2P_SMEM_THEIRS, true,
					       &out->item_smp2p_theirs);
		(void)mpss_smem_walk_partition(smem_base, smem_size, poff, psize, cacheline,
					       VENICE_MPSS_GLINK_DESC_ITEM, true,
					       &out->item_glink_desc);
		if (out->item_smp2p_ours.found) {
			out->items_mask |= (1u << 0);
		}
		if (out->item_smp2p_theirs.found) {
			out->items_mask |= (1u << 1);
		}
		if (out->item_glink_desc.found) {
			out->items_mask |= (1u << 2);
		}
	}
	return CELL_OK;
}

int mpss_smem_inspect_p01_diag(const uint8_t *smem_base, uint32_t smem_size,
			       const struct mpss_smem_toc_info *toc,
			       struct mpss_smem_p01_diag *out)
{
	uint8_t phdr[MPSS_SMEM_PARTITION_HDR_SIZE];
	uint32_t poff, psize, cacheline, p_magic, p_size, free_u, free_c;
	uint32_t at, count = 0u, rec = 0u;

	if (!smem_base || !toc || !out || !toc->valid || !toc->part_01_found ||
	    smem_size < 4096u || smem_size > VENICE_SMEM_SIZE) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	poff = toc->part_01_offset;
	psize = toc->part_01_size;
	cacheline = toc->part_01_cacheline;
	if ((uint64_t)poff + (uint64_t)psize > (uint64_t)smem_size) {
		return CELL_EBADMSG;
	}
	if (!mpss_smem_peek(smem_base, smem_size, poff, phdr, sizeof(phdr))) {
		return CELL_EPROTO;
	}
	p_magic = cell_rd_le32(phdr + 0);
	p_size = cell_rd_le32(phdr + 8);
	free_u = cell_rd_le32(phdr + 12);
	free_c = cell_rd_le32(phdr + 16);
	if (p_magic != MPSS_SMEM_PARTITION_MAGIC || p_size != psize ||
	    free_u > p_size || free_c > p_size) {
		return CELL_EBADMSG;
	}

	/* Bottom-up uncached items */
	at = MPSS_SMEM_PARTITION_HDR_SIZE;
	for (uint32_t guard = 0u; guard < 1024u && at + MPSS_SMEM_ENTRY_HDR_SIZE <= free_u; guard++) {
		uint8_t ih[MPSS_SMEM_ENTRY_HDR_SIZE];
		uint16_t canary, iid, pad_data, pad_hdr;
		uint32_t isz;
		uint64_t step;

		if (!mpss_smem_peek(smem_base, smem_size, (uint64_t)poff + at, ih, sizeof(ih))) {
			break;
		}
		canary = cell_rd_le16(ih + 0);
		iid = cell_rd_le16(ih + 2);
		isz = cell_rd_le32(ih + 4);
		pad_data = cell_rd_le16(ih + 8);
		pad_hdr = cell_rd_le16(ih + 10);
		if (canary != 0xa5a5u || isz > p_size || pad_data > isz) {
			break;
		}
		step = (uint64_t)MPSS_SMEM_ENTRY_HDR_SIZE + (uint64_t)pad_hdr + (uint64_t)isz;
		if (step > (uint64_t)(free_u - at)) {
			break;
		}
		if (rec < MPSS_SMEM_DIAG_MAX_ITEMS) {
			out->items[rec].found = true;
			out->items[rec].item_id = iid;
			out->items[rec].offset = poff + at + MPSS_SMEM_ENTRY_HDR_SIZE + pad_hdr;
			out->items[rec].size = isz - pad_data;
			rec++;
		}
		count++;
		at += (uint32_t)step;
	}

	/* Top-down cached items */
	if (cacheline != 0u && (cacheline & (cacheline - 1u)) == 0u && cacheline <= p_size) {
		uint32_t step_back = (MPSS_SMEM_ENTRY_HDR_SIZE + cacheline - 1u) & ~(cacheline - 1u);
		if (step_back != 0u && step_back <= p_size) {
			for (uint32_t guard = 0u, cat = p_size - step_back;
			     guard < 1024u && cat > free_c && cat < p_size;
			     guard++) {
				uint8_t ih[MPSS_SMEM_ENTRY_HDR_SIZE];
				uint16_t canary, iid, pad_data;
				uint32_t isz;

				if (!mpss_smem_peek(smem_base, smem_size, (uint64_t)poff + cat, ih, sizeof(ih))) {
					break;
				}
				canary = cell_rd_le16(ih + 0);
				iid = cell_rd_le16(ih + 2);
				isz = cell_rd_le32(ih + 4);
				pad_data = cell_rd_le16(ih + 8);
				if (canary != 0xa5a5u || isz > cat || pad_data > isz || cat - isz < free_c) {
					break;
				}
				if (rec < MPSS_SMEM_DIAG_MAX_ITEMS) {
					out->items[rec].found = true;
					out->items[rec].item_id = iid;
					out->items[rec].offset = poff + cat - isz;
					out->items[rec].size = isz - pad_data;
					rec++;
				}
				count++;
				if (step_back > cat || isz > cat - step_back) {
					break;
				}
				cat -= (isz + step_back);
			}
		}
	}

	/* Safely peek up to 8 LE32 words of item 478 (GLINK descriptor) if present. */
	if (toc->item_glink_desc.found && toc->item_glink_desc.size >= 16u) {
		uint8_t raw[32];
		uint32_t peek_len = (toc->item_glink_desc.size < sizeof(raw))
				    ? (toc->item_glink_desc.size & ~3u) : (uint32_t)sizeof(raw);
		cell_memset(raw, 0, sizeof(raw));
		if (peek_len >= 16u &&
		    mpss_smem_peek(smem_base, smem_size, toc->item_glink_desc.offset, raw, peek_len)) {
			out->glink_desc_valid = true;
			for (uint32_t w = 0u; w < peek_len / 4u && w < 8u; w++) {
				out->glink_desc_words[w] = cell_rd_le32(raw + w * 4u);
			}
		}
	}
	out->item_count = count;
	out->recorded = rec;
	out->valid = true;
	return CELL_OK;
}

/* ---- GLINK Wire Command Codec & FIFO Ring Helpers ---- */

int mpss_glink_encode_cmd(const struct mpss_glink_wire_cmd *c,
			  const uint8_t *payload, uint32_t payload_len,
			  uint8_t *out, uint32_t cap, uint32_t *out_len)
{
	uint64_t total64;
	uint32_t total;

	if (!c || !out || !out_len) {
		return CELL_EINVAL;
	}
	if (payload_len > 0u && !payload) {
		return CELL_EINVAL;
	}
	total64 = (8ULL + (uint64_t)payload_len + 7ULL) & ~7ULL;
	if (total64 > (uint64_t)cap || total64 > 0x00100000ULL) {
		return CELL_ENOSPC;
	}
	total = (uint32_t)total64;
	cell_memset(out, 0, total);
	cell_wr_le16(out + 0, c->cmd);
	cell_wr_le16(out + 2, c->param1);
	cell_wr_le32(out + 4, c->param2);
	if (payload_len > 0u) {
		cell_memcpy(out + 8, payload, payload_len);
	}
	*out_len = total;
	return CELL_OK;
}

int mpss_glink_decode_cmd(const uint8_t *in, uint32_t len,
			  struct mpss_glink_wire_cmd *out,
			  const uint8_t **payload_out, uint32_t *payload_len_out)
{
	if (!in || !out || len < 8u) {
		return CELL_EBADMSG;
	}
	out->cmd = cell_rd_le16(in + 0);
	out->param1 = cell_rd_le16(in + 2);
	out->param2 = cell_rd_le32(in + 4);
	if (payload_out) {
		*payload_out = (len > 8u) ? (in + 8) : NULL;
	}
	if (payload_len_out) {
		*payload_len_out = len - 8u;
	}
	return CELL_OK;
}

int mpss_glink_fifo_write(uint8_t *fifo, uint32_t fifo_size, uint32_t *head,
			  uint32_t tail, const uint8_t *src, uint32_t len)
{
	uint32_t h, free_bytes, first;

	if (!fifo || !head || !src || fifo_size < 16u ||
	    (fifo_size & (fifo_size - 1u)) != 0u || len == 0u) {
		return CELL_EINVAL;
	}
	h = *head & (fifo_size - 1u);
	tail &= (fifo_size - 1u);
	free_bytes = (tail - h - 1u) & (fifo_size - 1u);
	if (len > free_bytes) {
		return CELL_ENOSPC;
	}
	first = fifo_size - h;
	if (first > len) {
		first = len;
	}
	cell_memcpy(fifo + h, src, first);
	if (len > first) {
		cell_memcpy(fifo, src + first, len - first);
	}
	*head = (h + len) & (fifo_size - 1u);
	return CELL_OK;
}

int mpss_glink_fifo_read(const uint8_t *fifo, uint32_t fifo_size, uint32_t head,
			 uint32_t *tail, uint8_t *dst, uint32_t len)
{
	uint32_t t, avail, first;

	if (!fifo || !tail || !dst || fifo_size < 16u ||
	    (fifo_size & (fifo_size - 1u)) != 0u || len == 0u) {
		return CELL_EINVAL;
	}
	head &= (fifo_size - 1u);
	t = *tail & (fifo_size - 1u);
	avail = (head - t) & (fifo_size - 1u);
	if (len > avail) {
		return CELL_ENOENT;
	}
	first = fifo_size - t;
	if (first > len) {
		first = len;
	}
	cell_memcpy(dst, fifo + t, first);
	if (len > first) {
		cell_memcpy(dst + first, fifo, len - first);
	}
	*tail = (t + len) & (fifo_size - 1u);
	return CELL_OK;
}

int mpss_qmi_send_over_qrtr(struct mpss_transport *t, uint32_t service_id,
			    uint32_t src_port, const uint8_t *qmi_msg, uint32_t qmi_len)
{
	const struct mpss_qrtr_svc_entry *svc;
	struct cell_qrtr_hdr qh;
	uint8_t frame[QRTR_HDR_V1_LEN + 512u];
	uint32_t flen = 0u;
	int rc;

	if (!t || !t->initialized || !t->armed || !qmi_msg || qmi_len == 0u) {
		return CELL_ESTATE;
	}
	if (qmi_len > 512u) {
		return CELL_ENOSPC;
	}
	if (t->glink.state != MPSS_GLINK_READY) {
		return CELL_ESTATE;
	}
	svc = mpss_qrtr_find_service(t, service_id);
	if (!svc) {
		return CELL_ENOENT;
	}
	if (!t->ops_attached || !t->ops.glink_tx_frame) {
		return CELL_ENOENT;
	}
	qh.version = 1u;
	qh.type = QRTR_PKT_DATA;
	qh.src_node = QRTR_NODE_AP;
	qh.src_port = src_port;
	qh.confirm_rx = 0u;
	qh.size = qmi_len;
	qh.dst_node = svc->node;
	qh.dst_port = svc->port;
	rc = cell_qrtr_encode_v1(&qh, qmi_msg, frame, (uint32_t)sizeof(frame), &flen);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = t->ops.glink_tx_frame(t->ops.ctx, frame, flen);
	if (rc == CELL_OK && t->ipcc.enabled) {
		(void)mpss_ipcc_ring(t, VENICE_MPSS_GLINK_SIGNAL);
	}
	return rc;
}
