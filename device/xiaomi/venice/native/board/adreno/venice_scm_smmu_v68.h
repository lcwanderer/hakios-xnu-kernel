// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Venice Adreno 845 / Gen8.14.0 (v68):
 * - Pre-init SMMU audit (24 SMR/S2CR, 21 CBAR/CBA2R) and 4-stream CB allocation:
 *     CB0 -> SID 0 (gfx3d_user)
 *     CB1 -> SID 5 (gmu)
 *     CB2 (or first free CB >= 2) -> SID 1 (gfx3d_lpac)
 *     CB3 (or EL2 pre-bound CB for SID 2, else next free CB) -> SID 2 (gfx3d_secure)
 * - TZ SCM calls matching stock SM8950 qcom-scm.ko & secure_buffer.ko disassembly:
 *     qcom_scm_assign_mem_regions:  svc=0xc, cmd=0x16, arginfo=0x1117, owner=2 (SIP)
 *     qcom_scm_kgsl_set_smmu_aperture:      svc=0xc, cmd=0x1b, arginfo=0x4, arg0=0xffff0000|cb
 *     qcom_scm_kgsl_set_smmu_lpac_aperture: svc=0xc, cmd=0x1b, arginfo=0x4, arg0=0xffff0100|cb
 * - Real HFI Type 5 (0x1007 GFX_SECURE) protected allocator with 4x 1,306,624 B records
 *   placed in 0x28fc000 secure GPU VA span at offsets {0, 1306624, 15196160, 29085696}.
 * - Strict reverse teardown with quarantine on any return-to-HLOS failure.
 */
#ifndef VENICE_SCM_SMMU_V68_H
#define VENICE_SCM_SMMU_V68_H

#ifndef VENICE_SMMU_V68_TYPES_DEFINED
#define VENICE_SMMU_V68_TYPES_DEFINED
#define VENICE_SMMU_AUDIT_SMRS              24u
#define VENICE_SMMU_AUDIT_CBS               21u
#define VENICE_TYPE5_REC_COUNT              4u

struct venice_type5_record {
	bool allocated;
	bool assigned_cp_pixel; /* Once true, CPU MUST NEVER touch these physical pages */
	bool mapped;
	bool quarantined;       /* Return-to-HLOS failed; leak forever, never touch or free */
	uint32_t rel_offset;
	uint32_t size;
	uint64_t gpu_va;
	uintptr_t host_va;
	uint32_t region_count;
};

struct venice_type5_state {
	bool valid;
	bool reserved;
	uint64_t gpu_va_base;
	uint32_t span;
	uint32_t flags;
	uint32_t id;
	uint32_t version;
	uint32_t align;
	struct venice_type5_record rec[VENICE_TYPE5_REC_COUNT];
};

struct venice_smmu_audit_report {
	bool audited;
	uint32_t num_smrs;
	uint32_t num_cbs;
	uint32_t smr[VENICE_SMMU_AUDIT_SMRS];
	uint32_t s2cr[VENICE_SMMU_AUDIT_SMRS];
	uint32_t cbar[VENICE_SMMU_AUDIT_CBS];
	uint32_t cba2r[VENICE_SMMU_AUDIT_CBS];
	bool prebound_sid[6];     /* Indexed by SID 0, 1, 2, 5 */
	uint32_t prebound_cb[6];
	uint32_t prebound_smr[6];
	uint32_t lpac_ctx;
	uint32_t lpac_match;
	uint32_t sec_ctx;
	uint32_t sec_match;
	bool sec_el2_prebound;
};
#endif /* VENICE_SMMU_V68_TYPES_DEFINED */

#define VENICE_VMID_HLOS                    3u
#define VENICE_VMID_CP_PIXEL                10u

#define VENICE_PERM_EXEC                    1u
#define VENICE_PERM_WRITE                   2u
#define VENICE_PERM_READ                    4u
#define VENICE_PERM_RW                      (VENICE_PERM_READ | VENICE_PERM_WRITE)       /* 6 */
#define VENICE_PERM_RWX                     (VENICE_PERM_READ | VENICE_PERM_WRITE | VENICE_PERM_EXEC) /* 7 */

/* SCM64 SiP identifiers verified against qcom-scm.ko 0x3d38, 0x42c4, 0x43bc */
#define VENICE_SCM_SVC_MP                   0x0cu
#define VENICE_SCM_CMD_ASSIGN_MEM_REGIONS   0x16u
#define VENICE_SCM_CMD_SET_SMMU_APERTURE    0x1bu
#define VENICE_SCM_FUNC_ASSIGN_MEM_REGIONS  (VENICE_SCM_64 | VENICE_SCM_SIP | \
	    ((uint64_t)VENICE_SCM_SVC_MP << 8) | VENICE_SCM_CMD_ASSIGN_MEM_REGIONS) /* 0x42000c16 */
#define VENICE_SCM_ARGINFO_ASSIGN_MEM       0x1117u /* nargs=7: (RO,VAL,RO,VAL,RO,VAL,VAL) */
#define VENICE_SCM_FUNC_SET_SMMU_APERTURE   (VENICE_SCM_64 | VENICE_SCM_SIP | \
	    ((uint64_t)VENICE_SCM_SVC_MP << 8) | VENICE_SCM_CMD_SET_SMMU_APERTURE) /* 0x42000c1b */
#define VENICE_SCM_ARGINFO_SMMU_APERTURE    0x4u    /* nargs=4: (VAL,VAL,VAL,VAL) */

#define VENICE_SCM_APERTURE_USER_TAG        0xffff0000u
#define VENICE_SCM_APERTURE_LPAC_TAG        0xffff0100u
#define VENICE_SCM_APERTURE_UNUSED          0xffffffffu

#define VENICE_SCM_EAGAIN                   (-11)
#define VENICE_SCM_EBUSY                    (-12)
#define VENICE_SCM_MAX_RETRIES              20u
#define VENICE_SCM_RETRY_DELAY_US           5000u
#define VENICE_SCM_MAX_BATCH_REGIONS        200u /* 200 * 16 = 3200 B; fits w/ src/dst/extra in 1x 4 KiB page */

/* Verified against secure_buffer.ko:batched_hyp_assign (0x1698, 0x16d0, 0x1724): 16 bytes each */
struct venice_scm_mem_map_info {
	uint64_t addr;
	uint64_t size;
};

/* Verified against qcom-scm.ko:qcom_scm_assign_mem_bitmap (0x3aac, 0x3b68..0x3b80)
 * and secure_buffer.ko:_hyp_assign_table (0xdf0..0xe38): 24 bytes (0x18) each */
struct venice_scm_vmperm {
	uint32_t vmid;
	uint32_t perm;
	uint64_t ctx;
	uint32_t ctx_size;
	uint32_t pad;
};

_Static_assert(sizeof(struct venice_scm_mem_map_info) == 16u, "mem_map_info must be 16 bytes");
_Static_assert(sizeof(struct venice_scm_vmperm) == 24u, "vmperm must be 24 bytes");

/* 4-stream SMMU parameters (android.fdt: kgsl-smmu@3da0000) */
#define VENICE_SMMU_LPAC_STREAM             1u /* gfx3d_lpac */
#define VENICE_SMMU_SEC_STREAM              2u /* gfx3d_secure */
#define VENICE_SMMU_DEFAULT_LPAC_CTX        2u
#define VENICE_SMMU_DEFAULT_SEC_CTX         3u
#define VENICE_SMMU_S2CR_TYPE_SHIFT         16u
#define VENICE_SMMU_S2CR_TYPE_MASK          (3u << VENICE_SMMU_S2CR_TYPE_SHIFT)
#define VENICE_SMMU_S2CR_TYPE_TRANS         0u
#define VENICE_SMMU_S2CR_TYPE_BYPASS        1u
#define VENICE_SMMU_S2CR_TYPE_FAULT         2u

/* Type 5 (flags=0x1007, GFX_SECURE) geometry verified against msm_kgsl.ko:0x71f00..0x72170
 * and adreno/venice-protected-provider (12 MiB active GMEM, 13,564 KiB stride). */
#define VENICE_HFI_TYPE5_FLAGS              0x1007u /* GFX_ACCESS | GFX_PRIV | GFX_WRITE | GFX_SECURE */
#define VENICE_TYPE5_SPAN                   0x028fc000u /* 42,975,232 B */
#define VENICE_TYPE5_REC_SIZE               0x0013f000u /* 1,306,624 B */
#define VENICE_TYPE5_REC_PAGES              (VENICE_TYPE5_REC_SIZE / 4096u) /* 319 */
#define VENICE_TYPE5_TOTAL_BYTES            (VENICE_TYPE5_REC_COUNT * VENICE_TYPE5_REC_SIZE) /* 5,226,496 B */

/* Dedicated secure GPU VA window in CB3, disjoint from CB0 (0x10000000..0x20000000)
 * and CB1 (0x60000000..0x70000000), well inside 39-bit Stage-1 LPAE space. */
#define VENICE_SEC_VA_BASE                  UINT64_C(0x20000000)
#define VENICE_SEC_VA_LIMIT                 UINT64_C(0x40000000)

static inline uint32_t
venice_type5_rec_offset(uint32_t idx)
{
	static const uint32_t offsets[VENICE_TYPE5_REC_COUNT] = {
		0u,
		1306624u,   /* 0x0013f000 */
		15196160u,  /* 0x00e7e000 */
		29085696u,  /* 0x01bbd000 */
	};
	return idx < VENICE_TYPE5_REC_COUNT ? offsets[idx] : UINT32_MAX;
}

static inline bool
venice_scm_retryable(int32_t rc)
{
	return rc == VENICE_SCM_EAGAIN || rc == VENICE_SCM_EBUSY;
}

static inline int32_t
venice_scm_call_ext_retry(const struct venice_adreno_probe_ops *ops,
    uint64_t func, uint64_t arginfo,
    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *ans_out)
{
	if (ops == NULL || ops->scm_call_ext == NULL) {
		return -19; /* ENODEV */
	}
	int32_t rc = VENICE_SCM_EBUSY;
	uint64_t ans = 0ULL;
	for (uint32_t attempt = 0u; attempt < VENICE_SCM_MAX_RETRIES; attempt++) {
		if (attempt != 0u && ops->delay_us != NULL) {
			ops->delay_us(ops->ctx, VENICE_SCM_RETRY_DELAY_US);
		}
		ans = 0ULL;
		rc = ops->scm_call_ext(ops->ctx, func, arginfo, a0, a1, a2, a3, &ans);
		if (!venice_scm_retryable(rc)) {
			break;
		}
	}
	if (ans_out != NULL) {
		*ans_out = ans;
	}
	return rc;
}

/* qcom_scm_kgsl_set_smmu_aperture (qcom-scm.ko 0x42c4) */
static inline int32_t
venice_scm_set_smmu_aperture(const struct venice_adreno_probe_ops *ops,
    uint32_t cb_user, uint64_t *ans_out)
{
	uint64_t arg0 = (uint64_t)(VENICE_SCM_APERTURE_USER_TAG | (cb_user & 0xffu));
	uint64_t unused = (uint64_t)VENICE_SCM_APERTURE_UNUSED;
	int32_t rc = venice_scm_call_ext_retry(ops,
	    VENICE_SCM_FUNC_SET_SMMU_APERTURE, VENICE_SCM_ARGINFO_SMMU_APERTURE,
	    arg0, unused, unused, unused, ans_out);
	if (ops != NULL && ops->log != NULL) {
		char buf[160];
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: scm set_smmu_aperture cb=%u arg0=0x%llx rc=%d ans=0x%llx\n",
		    cb_user, (unsigned long long)arg0, rc,
		    (unsigned long long)(ans_out ? *ans_out : 0ULL));
		venice_adreno_emit_line(ops, buf);
	}
	return rc;
}

/* qcom_scm_kgsl_set_smmu_lpac_aperture (qcom-scm.ko 0x43bc) */
static inline int32_t
venice_scm_set_smmu_lpac_aperture(const struct venice_adreno_probe_ops *ops,
    uint32_t cb_lpac, uint64_t *ans_out)
{
	uint64_t arg0 = (uint64_t)(VENICE_SCM_APERTURE_LPAC_TAG | (cb_lpac & 0xffu));
	uint64_t unused = (uint64_t)VENICE_SCM_APERTURE_UNUSED;
	int32_t rc = venice_scm_call_ext_retry(ops,
	    VENICE_SCM_FUNC_SET_SMMU_APERTURE, VENICE_SCM_ARGINFO_SMMU_APERTURE,
	    arg0, unused, unused, unused, ans_out);
	if (ops != NULL && ops->log != NULL) {
		char buf[160];
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: scm set_smmu_lpac_aperture cb=%u arg0=0x%llx rc=%d ans=0x%llx\n",
		    cb_lpac, (unsigned long long)arg0, rc,
		    (unsigned long long)(ans_out ? *ans_out : 0ULL));
		venice_adreno_emit_line(ops, buf);
	}
	return rc;
}

/*
 * qcom_scm_assign_mem_regions (qcom-scm.ko 0x3d38, __scm_smc_call 0xa44..0xaec).
 * Allocates a single physically contiguous 4 KiB page for the SMC indirect arg list
 * (extra[7]), src VMID list, dst vmperm array, and mem_map_info batch so every
 * descriptor buffer is guaranteed physically contiguous and 64-byte aligned,
 * cleaned+invalidated before SMC, with bounded retry on -11 (EAGAIN) / -12 (EBUSY).
 */
static inline int32_t
venice_scm_assign_mem_regions_batch(const struct venice_adreno_probe_ops *ops,
    const struct venice_scm_mem_map_info *mem, uint32_t mem_count,
    const uint32_t *src_vmids, uint32_t src_count,
    const struct venice_scm_vmperm *dst_perms, uint32_t dst_count)
{
	if (ops == NULL || ops->scm_call_ext == NULL || ops->alloc_mem == NULL ||
	    ops->free_mem == NULL || ops->kvtophys == NULL ||
	    mem == NULL || mem_count == 0u || mem_count > VENICE_SCM_MAX_BATCH_REGIONS ||
	    src_vmids == NULL || src_count == 0u || src_count > 8u ||
	    dst_perms == NULL || dst_count == 0u || dst_count > 4u) {
		return -22; /* EINVAL */
	}
	/* Layout inside one 4 KiB physically contiguous page (all 64-byte aligned):
	 *   +0x000: uint64_t extra[8]       (64 B, holds args[3..6] for x5 indirect)
	 *   +0x040: uint32_t src_vmids[16]  (64 B)
	 *   +0x080: venice_scm_vmperm dst[4](96 B, padded to 128 B)
	 *   +0x100: venice_scm_mem_map_info mem[<=200] (<=3200 B, ends <= 0xd80 < 0x1000) */
	uintptr_t page_va = ops->alloc_mem(ops->ctx, 4096u);
	if (page_va == 0u) {
		return -12; /* ENOMEM */
	}
	memset((void *)page_va, 0, 4096u);
	uint64_t page_pa = ops->kvtophys(ops->ctx, page_va);
	if (page_pa == 0u || (page_pa & 63ULL) != 0ULL ||
	    ops->kvtophys(ops->ctx, page_va + 4095u) != page_pa + 4095u) {
		ops->free_mem(ops->ctx, page_va, 4096u);
		return -14; /* EFAULT: descriptor page not physically contiguous/aligned */
	}

	uint64_t *extra = (uint64_t *)page_va;
	uint32_t *src_buf = (uint32_t *)(page_va + 0x40u);
	struct venice_scm_vmperm *dst_buf = (struct venice_scm_vmperm *)(page_va + 0x80u);
	struct venice_scm_mem_map_info *mem_buf = (struct venice_scm_mem_map_info *)(page_va + 0x100u);

	uint64_t mem_sz = (uint64_t)mem_count * sizeof(struct venice_scm_mem_map_info);
	uint64_t src_sz = (uint64_t)src_count * sizeof(uint32_t);
	uint64_t dst_sz = (uint64_t)dst_count * sizeof(struct venice_scm_vmperm);

	memcpy(src_buf, src_vmids, (size_t)src_sz);
	memcpy(dst_buf, dst_perms, (size_t)dst_sz);
	memcpy(mem_buf, mem, (size_t)mem_sz);

	uint64_t extra_pa = page_pa;
	uint64_t src_pa = page_pa + 0x40u;
	uint64_t dst_pa = page_pa + 0x80u;
	uint64_t mem_pa = page_pa + 0x100u;

	/* __scm_smc_call (0xab4..0xae4): extra[0..3] = { arg3, arg4, arg5, arg6 } */
	extra[0] = src_sz;
	extra[1] = dst_pa;
	extra[2] = dst_sz;
	extra[3] = 0ULL; /* arg6 = 0 */

	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, page_va, 4096u);
	}

	uint64_t ans = 0ULL;
	int32_t rc = venice_scm_call_ext_retry(ops,
	    VENICE_SCM_FUNC_ASSIGN_MEM_REGIONS, VENICE_SCM_ARGINFO_ASSIGN_MEM,
	    mem_pa, mem_sz, src_pa, extra_pa, &ans);
	ops->free_mem(ops->ctx, page_va, 4096u);
	if (rc == 0 && ans != 0ULL) {
		return (int32_t)ans;
	}
	return rc;
}

static inline int32_t
venice_scm_assign_mem_regions(const struct venice_adreno_probe_ops *ops,
    const struct venice_scm_mem_map_info *mem, uint32_t mem_count,
    const uint32_t *src_vmids, uint32_t src_count,
    const struct venice_scm_vmperm *dst_perms, uint32_t dst_count)
{
	uint32_t done = 0u;
	while (done < mem_count) {
		uint32_t n = mem_count - done;
		if (n > VENICE_SCM_MAX_BATCH_REGIONS) {
			n = VENICE_SCM_MAX_BATCH_REGIONS;
		}
		int32_t rc = venice_scm_assign_mem_regions_batch(ops,
		    mem + done, n, src_vmids, src_count, dst_perms, dst_count);
		if (rc != 0) {
			/* Note: if done > 0, earlier batches are already reassigned.
			 * Callers handle rollback/quarantine for the whole allocation. */
			return rc;
		}
		done += n;
	}
	return 0;
}

static inline uint32_t
venice_build_page_runs(const struct venice_adreno_probe_ops *ops,
    uintptr_t host_va, uint32_t byte_size,
    struct venice_scm_mem_map_info *out_runs, uint32_t max_runs)
{
	if (ops == NULL || ops->kvtophys == NULL || host_va == 0u ||
	    byte_size == 0u || (byte_size & 4095u) != 0u || out_runs == NULL || max_runs == 0u) {
		return 0u;
	}
	uint32_t run_count = 0u;
	for (uint32_t off = 0u; off < byte_size; off += 4096u) {
		uint64_t pa = ops->kvtophys(ops->ctx, host_va + off);
		if (pa == 0ULL || (pa & 4095ULL) != 0ULL) {
			return 0u;
		}
		if (run_count > 0u &&
		    out_runs[run_count - 1u].addr + out_runs[run_count - 1u].size == pa) {
			out_runs[run_count - 1u].size += 4096ULL;
		} else {
			if (run_count >= max_runs) {
				return 0u;
			}
			out_runs[run_count].addr = pa;
			out_runs[run_count].size = 4096ULL;
			run_count++;
		}
	}
	return run_count;
}

/* Pre-init SMMU audit: read & log ALL 24 SMR/S2CR and 21 CBAR/CBA2R BEFORE writing any. */
static inline void
venice_smmu_preinit_audit(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st,
    uint32_t hw_smrs, uint32_t hw_cbs)
{
	if (ops == NULL || ops->rd32 == NULL || st == NULL ||
	    st->smmu_va == 0u || st->smmu_page == 0u) {
		return;
	}
	struct venice_smmu_audit_report *ar = &st->smmu_audit;
	memset(ar, 0, sizeof(*ar));
	ar->audited = true;
	ar->num_smrs = hw_smrs < VENICE_SMMU_AUDIT_SMRS ? hw_smrs : VENICE_SMMU_AUDIT_SMRS;
	ar->num_cbs = hw_cbs < VENICE_SMMU_AUDIT_CBS ? hw_cbs : VENICE_SMMU_AUDIT_CBS;
	ar->lpac_ctx = UINT32_MAX;
	ar->lpac_match = UINT32_MAX;
	ar->sec_ctx = UINT32_MAX;
	ar->sec_match = UINT32_MAX;

	bool cb_used[VENICE_SMMU_AUDIT_CBS] = {0};
	bool smr_used[VENICE_SMMU_AUDIT_SMRS] = {0};
	/* Reserve CB0/SMR0 (gfx3d_user) and CB1/SMR1 (gmu) */
	cb_used[VENICE_SMMU_CORE_CTX] = true;
	cb_used[VENICE_SMMU_GMU_CTX] = true;
	smr_used[VENICE_SMMU_CORE_MATCH] = true;
	smr_used[VENICE_SMMU_GMU_MATCH] = true;

	char buf[192];
	uint32_t valid_smrs = 0u;
	uint32_t nonzero_cbs = 0u;

	for (uint32_t i = 0u; i < ar->num_smrs; i++) {
		uint32_t smr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_SMR(i));
		uint32_t s2cr = ops->rd32(ops->ctx, st->smmu_va + VENICE_SMMU_S2CR(i));
		ar->smr[i] = smr;
		ar->s2cr[i] = s2cr;
		if ((smr & VENICE_SMMU_SMR_VALID) != 0u) {
			valid_smrs++;
			smr_used[i] = true;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=8 audit_smr[%u] smr=0x%08x s2cr=0x%08x\n",
			    i, smr, s2cr);
			venice_adreno_emit_line(ops, buf);
			uint32_t sid = smr & 0x7fffu;
			uint32_t mask = (smr >> 16) & 0x7fffu;
			uint32_t cbn = s2cr & 0xffu;
			if (cbn < VENICE_SMMU_AUDIT_CBS) {
				cb_used[cbn] = true;
			}
			const uint32_t watch[4] = { 0u, 1u, 2u, 5u };
			for (unsigned w = 0u; w < 4u; w++) {
				uint32_t target = watch[w];
				if ((target & ~mask) == (sid & ~mask)) {
					ar->prebound_sid[target] = true;
					ar->prebound_cb[target] = cbn;
					ar->prebound_smr[target] = i;
					(void)snprintf(buf, sizeof(buf),
					    "VENICE-ADRENO: step=8 audit_prebound sid=%u smr=%u cb=%u\n",
					    target, i, cbn);
					venice_adreno_emit_line(ops, buf);
				}
			}
		}
	}

	for (uint32_t i = 0u; i < ar->num_cbs; i++) {
		uint32_t cbar = ops->rd32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBAR(i));
		uint32_t cba2r = ops->rd32(ops->ctx, st->smmu_va + st->smmu_page + VENICE_SMMU_CBA2R(i));
		ar->cbar[i] = cbar;
		ar->cba2r[i] = cba2r;
		if (cbar != 0u || cba2r != 0u) {
			nonzero_cbs++;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=8 audit_cb[%u] cbar=0x%08x cba2r=0x%08x\n",
			    i, cbar, cba2r);
			venice_adreno_emit_line(ops, buf);
		}
		/* Treat non-zero CBAR on an unused CB >= 2 as potentially EL2-owned unless bound to SID 2 */
		if (cbar != 0u && i >= 2u &&
		    !(ar->prebound_sid[VENICE_SMMU_SEC_STREAM] &&
		      ar->prebound_cb[VENICE_SMMU_SEC_STREAM] == i)) {
			cb_used[i] = true;
		}
	}
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=8 smmu_audit smrs=%u(valid=%u) cbs=%u(nonzero=%u) (hw %u/%u)\n",
	    ar->num_smrs, valid_smrs, ar->num_cbs, nonzero_cbs, hw_smrs, hw_cbs);
	venice_adreno_emit_line(ops, buf);

	/* Select LPAC CB (CB2 or first free non-prebound CB >= 2) */
	if (ar->prebound_sid[VENICE_SMMU_LPAC_STREAM] &&
	    ar->prebound_cb[VENICE_SMMU_LPAC_STREAM] >= 2u &&
	    ar->prebound_cb[VENICE_SMMU_LPAC_STREAM] < ar->num_cbs) {
		ar->lpac_ctx = ar->prebound_cb[VENICE_SMMU_LPAC_STREAM];
		ar->lpac_match = ar->prebound_smr[VENICE_SMMU_LPAC_STREAM];
	} else {
		for (uint32_t i = VENICE_SMMU_DEFAULT_LPAC_CTX; i < ar->num_cbs; i++) {
			if (!cb_used[i]) {
				ar->lpac_ctx = i;
				cb_used[i] = true;
				break;
			}
		}
		for (uint32_t i = VENICE_SMMU_DEFAULT_LPAC_CTX; i < ar->num_smrs; i++) {
			if (!smr_used[i]) {
				ar->lpac_match = i;
				smr_used[i] = true;
				break;
			}
		}
	}

	/* Select Secure CB (EL2 pre-bound CB for SID 2 if present, else next free CB) */
	if (ar->prebound_sid[VENICE_SMMU_SEC_STREAM] &&
	    ar->prebound_cb[VENICE_SMMU_SEC_STREAM] >= 2u &&
	    ar->prebound_cb[VENICE_SMMU_SEC_STREAM] < ar->num_cbs &&
	    ar->prebound_cb[VENICE_SMMU_SEC_STREAM] != ar->lpac_ctx) {
		ar->sec_ctx = ar->prebound_cb[VENICE_SMMU_SEC_STREAM];
		ar->sec_match = ar->prebound_smr[VENICE_SMMU_SEC_STREAM];
		ar->sec_el2_prebound = true;
	} else {
		for (uint32_t i = VENICE_SMMU_DEFAULT_SEC_CTX; i < ar->num_cbs; i++) {
			if (!cb_used[i]) {
				ar->sec_ctx = i;
				cb_used[i] = true;
				break;
			}
		}
		for (uint32_t i = VENICE_SMMU_DEFAULT_SEC_CTX; i < ar->num_smrs; i++) {
			if (!smr_used[i]) {
				ar->sec_match = i;
				smr_used[i] = true;
				break;
			}
		}
	}

	st->lpac_ctx = ar->lpac_ctx;
	st->lpac_match = ar->lpac_match;
	st->sec_ctx = ar->sec_ctx;
	st->sec_match = ar->sec_match;
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=8 smmu_assign cb0=0(sid=0) cb1=1(sid=5) lpac_cb=%u(smr=%u,sid=1) sec_cb=%u(smr=%u,sid=2,prebound=%u)\n",
	    ar->lpac_ctx, ar->lpac_match, ar->sec_ctx, ar->sec_match,
	    ar->sec_el2_prebound ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);
}

static inline uint32_t
venice_smmu_log_and_clear_fault(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t ctx, const char *label)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || st == NULL ||
	    st->smmu_va == 0u || st->smmu_pages == 0u || st->smmu_page == 0u ||
	    ctx >= VENICE_SMMU_AUDIT_CBS) {
		return 0u;
	}
	uintptr_t cb_off = (uintptr_t)(st->smmu_pages + ctx) * (uintptr_t)st->smmu_page;
	if (cb_off + st->smmu_page > VENICE_SMMU_SIZE) {
		return 0u;
	}
	uint32_t fsr = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FSR);
	if (fsr & VENICE_SMMU_FSR_FAULT_MASK) {
		uint32_t far_lo = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FAR);
		uint32_t far_hi = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FAR + 4u);
		uint32_t fsynr0 = ops->rd32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FSYNR0);
		char buf[192];
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: smmu_fault %s cb=%u fsr=0x%08x far=0x%x:%08x fsynr0=0x%08x\n",
		    label ? label : "cb", ctx, fsr, far_hi, far_lo, fsynr0);
		venice_adreno_emit_line(ops, buf);
		ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_FSR_CLEAR_ALL);
	}
	return fsr;
}

static inline bool
venice_smmu_tlbi_any_cb(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t ctx)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || st == NULL ||
	    st->smmu_va == 0u || st->smmu_pages == 0u || st->smmu_page == 0u ||
	    ctx >= VENICE_SMMU_AUDIT_CBS) {
		return false;
	}
	uintptr_t cb_off = (uintptr_t)(st->smmu_pages + ctx) * (uintptr_t)st->smmu_page;
	if (cb_off + st->smmu_page > VENICE_SMMU_SIZE) {
		return false;
	}
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBIASID, ctx);
	ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBSYNC, 1u);
	return venice_adreno_wait_bits(ops, st->smmu_va + cb_off + VENICE_SMMU_CB_TLBSTATUS,
	    1u, 0u, 200u, 50u);
}

/*
 * Allocate a 4 KiB page-table page for CB3 (gfx3d_secure).
 * Matches qcom_iommu_util.ko:qcom_io_pgtable_alloc_page (0x8db0..0x8e24):
 * zero -> clean+invalidate -> SCM assign {HLOS(3)} -> {{HLOS(3), RW(6)}, {CP_PIXEL(10), R(4)}}.
 */
static inline uintptr_t
venice_smmu_alloc_secure_table(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint64_t *phys_out)
{
	if (ops == NULL || ops->alloc_mem == NULL || ops->kvtophys == NULL ||
	    sp == NULL || sp->table_count >= VENICE_MAX_SMMU_TABLES) {
		return 0u;
	}
	uintptr_t va = ops->alloc_mem(ops->ctx, 4096u);
	if (va == 0u) {
		return 0u;
	}
	memset((void *)va, 0, 4096u);
	uint64_t phys = ops->kvtophys(ops->ctx, va);
	if (phys == 0ULL || (phys & 4095ULL) != 0ULL) {
		if (ops->free_mem != NULL) {
			ops->free_mem(ops->ctx, va, 4096u);
		}
		return 0u;
	}
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, va, 4096u);
	}
	struct venice_scm_mem_map_info region = { .addr = phys, .size = 4096ULL };
	uint32_t src_vmids[1] = { VENICE_VMID_HLOS };
	struct venice_scm_vmperm dst_perms[2] = {
		{ .vmid = VENICE_VMID_HLOS,     .perm = VENICE_PERM_RW,   .ctx = 0ULL, .ctx_size = 0u, .pad = 0u },
		{ .vmid = VENICE_VMID_CP_PIXEL, .perm = VENICE_PERM_READ, .ctx = 0ULL, .ctx_size = 0u, .pad = 0u },
	};
	int32_t rc = venice_scm_assign_mem_regions(ops, &region, 1u, src_vmids, 1u, dst_perms, 2u);
	if (rc != 0) {
		if (ops->log != NULL) {
			char buf[140];
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: sec_pt assign_fail phys=0x%llx rc=%d\n",
			    (unsigned long long)phys, rc);
			venice_adreno_emit_line(ops, buf);
		}
		if (ops->free_mem != NULL) {
			ops->free_mem(ops->ctx, va, 4096u);
		}
		return 0u;
	}
	struct venice_smmu_table *t = &sp->tables[sp->table_count++];
	t->host_va = va;
	t->phys = phys;
	t->assigned_sec_pt = true;
	t->quarantined = false;
	t->pt_state = VENICE_SMMU_PT_ACTIVE;
	t->pt_level = 0u;
	t->next_plus1 = 0u;
	t->reserved = 0u;
	if (phys_out != NULL) {
		*phys_out = phys;
	}
	return va;
}

static inline bool
venice_smmu_map_4k_ext(const struct venice_adreno_probe_ops *ops,
    struct venice_smmu_space *sp, uint64_t iova, uint64_t phys, uint64_t attrs)
{
	if (sp == NULL || (iova >> 39) != 0ULL || (iova & 4095ULL) != 0ULL || (phys & 4095ULL) != 0ULL) {
		return false;
	}
	if (!sp->is_secure) {
		return venice_smmu_map_4k(ops, sp, iova, phys, attrs);
	}
	if (sp->table_count == 0u) {
		if (venice_smmu_alloc_secure_table(ops, sp, NULL) == 0u) {
			return false;
		}
	}
	uint64_t *l1 = (uint64_t *)sp->tables[0].host_va;
	uint32_t idx1 = (uint32_t)((iova >> 30) & 0x1ffu);
	if ((l1[idx1] & 1ULL) == 0ULL) {
		uint64_t l2_phys = 0ULL;
		if (venice_smmu_alloc_secure_table(ops, sp, &l2_phys) == 0u) {
			return false;
		}
		l1[idx1] = (l2_phys & VENICE_PTE_ADDR_MASK) | VENICE_PTE_TABLE;
	}
	uint64_t *l2 = (uint64_t *)venice_smmu_find_table(sp, l1[idx1] & VENICE_PTE_ADDR_MASK);
	if (l2 == NULL) {
		return false;
	}
	uint32_t idx2 = (uint32_t)((iova >> 21) & 0x1ffu);
	if ((l2[idx2] & 1ULL) == 0ULL) {
		uint64_t l3_phys = 0ULL;
		if (venice_smmu_alloc_secure_table(ops, sp, &l3_phys) == 0u) {
			return false;
		}
		l2[idx2] = (l3_phys & VENICE_PTE_ADDR_MASK) | VENICE_PTE_TABLE;
	}
	uint64_t *l3 = (uint64_t *)venice_smmu_find_table(sp, l2[idx2] & VENICE_PTE_ADDR_MASK);
	if (l3 == NULL) {
		return false;
	}
	l3[(iova >> 12) & 0x1ffu] = (phys & VENICE_PTE_ADDR_MASK) | attrs | VENICE_PTE_PAGE;
	return true;
}

static inline bool
venice_smmu_unmap_4k(struct venice_smmu_space *sp, uint64_t iova)
{
	if (sp == NULL || sp->table_count == 0u || (iova >> 39) != 0ULL || (iova & 4095ULL) != 0ULL) {
		return false;
	}
	uint64_t *l1 = (uint64_t *)sp->tables[0].host_va;
	if (l1 == NULL) {
		return false;
	}
	uint64_t e1 = l1[(iova >> 30) & 0x1ffu];
	if ((e1 & 1ULL) == 0ULL) {
		return false;
	}
	uint64_t *l2 = (uint64_t *)venice_smmu_find_table(sp, e1 & VENICE_PTE_ADDR_MASK);
	if (l2 == NULL) {
		return false;
	}
	uint64_t e2 = l2[(iova >> 21) & 0x1ffu];
	if ((e2 & 3ULL) != 3ULL) {
		return false;
	}
	uint64_t *l3 = (uint64_t *)venice_smmu_find_table(sp, e2 & VENICE_PTE_ADDR_MASK);
	if (l3 == NULL) {
		return false;
	}
	l3[(iova >> 12) & 0x1ffu] = 0ULL;
	return true;
}

/*
 * Return CB3 page-table pages from {HLOS(3), CP_PIXEL(10)} back to {HLOS(3), RWX(7)}.
 * Any page whose return-to-HLOS SCM call fails is QUARANTINED (never touched or freed).
 */
static inline uint32_t
venice_smmu_release_secure_tables(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	uint32_t quarantined = 0u;
	struct venice_smmu_space *sp = &st->sec_smmu;
	uint32_t src_vmids[2] = { VENICE_VMID_HLOS, VENICE_VMID_CP_PIXEL };
	struct venice_scm_vmperm dst_perms[1] = {
		{ .vmid = VENICE_VMID_HLOS, .perm = VENICE_PERM_RWX, .ctx = 0ULL, .ctx_size = 0u, .pad = 0u },
	};
	for (uint32_t i = 0u; i < sp->table_count; i++) {
		struct venice_smmu_table *t = &sp->tables[i];
		if (t->host_va == 0u || t->quarantined) {
			if (t->quarantined) {
				quarantined++;
			}
			continue;
		}
		if (t->assigned_sec_pt) {
			struct venice_scm_mem_map_info region = { .addr = t->phys, .size = 4096ULL };
			int32_t rc = venice_scm_assign_mem_regions(ops, &region, 1u,
			    src_vmids, 2u, dst_perms, 1u);
			if (rc != 0) {
				t->quarantined = true;
				quarantined++;
				st->sec_quarantined_count++;
				char buf[140];
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: quarantine sec_pt idx=%u phys=0x%llx rc=%d\n",
				    i, (unsigned long long)t->phys, rc);
				venice_adreno_emit_line(ops, buf);
				continue; /* LEAK FOREVER: NEVER touch or free */
			}
			t->assigned_sec_pt = false;
		}
		if (ops->free_mem != NULL) {
			ops->free_mem(ops->ctx, t->host_va, 4096u);
		}
		t->host_va = 0u;
		t->phys = 0ULL;
	}
	if (quarantined == 0u) {
		sp->table_count = 0u;
	}
	return quarantined;
}

static inline void
venice_type5_release_one_record(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, struct venice_type5_record *rec, uint32_t idx, bool tlb_synced)
{
	if (!rec->allocated || rec->quarantined) {
		return;
	}
	if (rec->mapped) {
		for (uint32_t off = 0u; off < rec->size; off += 4096u) {
			(void)venice_smmu_unmap_4k(&st->sec_smmu, rec->gpu_va + off);
		}
		rec->mapped = false;
	}
	if (!tlb_synced) {
		/* Cannot prove CB3 TLB no longer caches this translation: quarantine. */
		rec->quarantined = true;
		st->sec_quarantined_count++;
		char buf[140];
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: quarantine type5 rec=%u reason=tlb_unsynced\n", idx);
		venice_adreno_emit_line(ops, buf);
		return;
	}
	if (rec->assigned_cp_pixel) {
		/* Build runs strictly from kvtophys() — NEVER read/write/flush the secure pages!
		 * Allocate runs buffer from heap (not XNU 16 KiB kernel stack). */
		uint32_t runs_bytes = (uint32_t)(((VENICE_TYPE5_REC_PAGES * sizeof(struct venice_scm_mem_map_info)) + 4095u) & ~4095u);
		struct venice_scm_mem_map_info *runs = (ops->alloc_mem != NULL) ?
		    (struct venice_scm_mem_map_info *)ops->alloc_mem(ops->ctx, runs_bytes) : NULL;
		int32_t rc = -12;
		if (runs != NULL) {
			uint32_t nruns = venice_build_page_runs(ops, rec->host_va, rec->size,
			    runs, VENICE_TYPE5_REC_PAGES);
			if (nruns > 0u) {
				uint32_t src_vmids[1] = { VENICE_VMID_CP_PIXEL };
				struct venice_scm_vmperm dst_perms[1] = {
					{ .vmid = VENICE_VMID_HLOS, .perm = VENICE_PERM_RWX, .ctx = 0ULL, .ctx_size = 0u, .pad = 0u },
				};
				rc = venice_scm_assign_mem_regions(ops, runs, nruns,
				    src_vmids, 1u, dst_perms, 1u);
			} else {
				rc = -14;
			}
			ops->free_mem(ops->ctx, (uintptr_t)runs, runs_bytes);
		}
		if (rc != 0) {
			rec->quarantined = true;
			st->sec_quarantined_count++;
			char buf[140];
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: quarantine type5 rec=%u gpu=0x%llx rc=%d\n",
			    idx, (unsigned long long)rec->gpu_va, rc);
			venice_adreno_emit_line(ops, buf);
			return; /* LEAK FOREVER: NEVER touch or free */
		}
		rec->assigned_cp_pixel = false;
	}
	if (rec->host_va != 0u && ops->free_mem != NULL) {
		ops->free_mem(ops->ctx, rec->host_va, rec->size);
	}
	rec->host_va = 0u;
	rec->allocated = false;
}

static inline void
venice_type5_rollback_records(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t count)
{
	bool any_mapped = false;
	for (uint32_t i = count; i > 0u; i--) {
		struct venice_type5_record *r = &st->type5.rec[i - 1u];
		if (r->mapped) {
			any_mapped = true;
			for (uint32_t off = 0u; off < r->size; off += 4096u) {
				(void)venice_smmu_unmap_4k(&st->sec_smmu, r->gpu_va + off);
			}
			r->mapped = false;
		}
	}
	bool tlb_synced = true;
	if (any_mapped) {
		venice_smmu_flush_tables(ops, &st->sec_smmu);
		if (st->sec_space_is_on) {
			tlb_synced = venice_smmu_tlbi_any_cb(ops, st, st->sec_ctx);
		}
	}
	for (uint32_t i = count; i > 0u; i--) {
		venice_type5_release_one_record(ops, st, &st->type5.rec[i - 1u], i - 1u, tlb_synced);
	}
}

/*
 * Real Type 5 (flags=0x1007, span=0x28fc000) protected allocator.
 * Reserves 0x28fc000 VA span in CB3, allocates 4x 1,306,624 B non-GMEM records
 * at offsets {0, 1306624, 15196160, 29085696}, assigns each {HLOS(3)} -> {CP_PIXEL(10), RW(6)},
 * NEVER touches those pages from CPU afterward, maps them into CB3 (priv RW),
 * flushes CB3 PTEs, invalidates + syncs CB3 TLB, and replies with real HFI ACK.
 */
static inline bool
venice_hfi_handle_type5_alloc(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st,
    uint32_t r_hdr, uint32_t ver, uint32_t desc[9])
{
	uint32_t flags = desc[2], mem_type = desc[3], id = desc[5];
	uint32_t req_size = desc[7], va_align_word = desc[8];

	if (mem_type != VENICE_HFI_CSW_PRIV_SECURE || flags != VENICE_HFI_TYPE5_FLAGS ||
	    req_size != VENICE_TYPE5_SPAN) {
		return venice_hfi_refuse(ops, st, "protected_invalid", mem_type);
	}
	if ((va_align_word >> 16) || (va_align_word & 255u) >= 24u || (va_align_word >> 8) >= 24u) {
		return venice_hfi_refuse(ops, st, "protected_align", mem_type);
	}
	if (ops->scm_call_ext == NULL || ops->alloc_mem == NULL ||
	    ops->free_mem == NULL || ops->kvtophys == NULL ||
	    st->sec_ctx >= VENICE_SMMU_AUDIT_CBS) {
		return venice_hfi_refuse(ops, st, "protected_unavailable", mem_type);
	}

	/* Handle duplicate identical request cleanly (idempotent ACK) */
	if (st->type5.valid) {
		if (st->type5.flags != flags || st->type5.span != req_size ||
		    st->type5.id != id || st->type5.version != ver ||
		    st->type5.align != va_align_word) {
			return venice_hfi_refuse(ops, st, "protected_mismatch", mem_type);
		}
		goto send_ack;
	}

	uint64_t gpu_align = venice_hfi_alignment(va_align_word >> 8);
	uint64_t next = st->sec_dyn_next_va ? st->sec_dyn_next_va : VENICE_SEC_VA_BASE;
	uint64_t sec_base = (next + gpu_align - 1ULL) & ~(gpu_align - 1ULL);
	if (sec_base < VENICE_SEC_VA_BASE || sec_base > VENICE_SEC_VA_LIMIT - VENICE_TYPE5_SPAN) {
		return venice_hfi_refuse(ops, st, "sec_va_window", mem_type);
	}

	/* Ensure CB3 root & tables are marked secure so every PT page is SCM-assigned */
	st->sec_smmu.is_secure = true;
	memset(&st->type5, 0, sizeof(st->type5));
	st->type5.reserved = true;
	st->type5.gpu_va_base = sec_base;
	st->type5.span = VENICE_TYPE5_SPAN;
	st->type5.flags = flags;
	st->type5.id = id;
	st->type5.version = ver;
	st->type5.align = va_align_word;

	uint32_t src_vmids[1] = { VENICE_VMID_HLOS };
	struct venice_scm_vmperm dst_perms[1] = {
		{ .vmid = VENICE_VMID_CP_PIXEL, .perm = VENICE_PERM_RW, .ctx = 0ULL, .ctx_size = 0u, .pad = 0u },
	};
	uint64_t sec_pte_attrs = VENICE_PTE_GMU; /* AP_UNPRIV=0, AP_RDONLY=0 => EL1/priv RW */

	for (uint32_t i = 0u; i < VENICE_TYPE5_REC_COUNT; i++) {
		uint32_t rel = venice_type5_rec_offset(i);
		uint64_t rec_va = sec_base + rel;
		struct venice_type5_record *rec = &st->type5.rec[i];
		rec->rel_offset = rel;
		rec->size = VENICE_TYPE5_REC_SIZE;
		rec->gpu_va = rec_va;

		uintptr_t host_va = ops->alloc_mem(ops->ctx, VENICE_TYPE5_REC_SIZE);
		if (host_va == 0u) {
			venice_type5_rollback_records(ops, st, i);
			st->type5.reserved = false;
			return venice_hfi_refuse(ops, st, "sec_oom", mem_type);
		}
		rec->host_va = host_va;
		rec->allocated = true;

		/* Zero & clean+invalidate BEFORE handing ownership to CP_PIXEL */
		memset((void *)host_va, 0, VENICE_TYPE5_REC_SIZE);
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, host_va, VENICE_TYPE5_REC_SIZE);
		}

		/* Allocate runs buffer from heap to avoid pressure on XNU's 16 KiB kernel stack. */
		uint32_t runs_bytes = (uint32_t)(((VENICE_TYPE5_REC_PAGES * sizeof(struct venice_scm_mem_map_info)) + 4095u) & ~4095u);
		struct venice_scm_mem_map_info *runs =
		    (struct venice_scm_mem_map_info *)ops->alloc_mem(ops->ctx, runs_bytes);
		if (runs == NULL) {
			venice_type5_rollback_records(ops, st, i + 1u);
			st->type5.reserved = false;
			return venice_hfi_refuse(ops, st, "sec_runs_oom", mem_type);
		}
		uint32_t nruns = venice_build_page_runs(ops, host_va, VENICE_TYPE5_REC_SIZE,
		    runs, VENICE_TYPE5_REC_PAGES);
		if (nruns == 0u) {
			ops->free_mem(ops->ctx, (uintptr_t)runs, runs_bytes);
			venice_type5_rollback_records(ops, st, i + 1u);
			st->type5.reserved = false;
			return venice_hfi_refuse(ops, st, "sec_phys", mem_type);
		}
		rec->region_count = nruns;

		int32_t rc = venice_scm_assign_mem_regions(ops, runs, nruns,
		    src_vmids, 1u, dst_perms, 1u);
		ops->free_mem(ops->ctx, (uintptr_t)runs, runs_bytes);
		if (rc != 0) {
			venice_type5_rollback_records(ops, st, i + 1u);
			st->type5.reserved = false;
			return venice_hfi_refuse(ops, st, "sec_assign", mem_type);
		}
		/* Ownership transferred to CP_PIXEL: CPU MUST NOT access these pages from here on! */
		rec->assigned_cp_pixel = true;

		/* Map all 319 pages at exact offset inside CB3 */
		for (uint32_t off = 0u; off < VENICE_TYPE5_REC_SIZE; off += 4096u) {
			uint64_t pa = ops->kvtophys(ops->ctx, host_va + off);
			if (pa == 0ULL || (pa & ~VENICE_PTE_ADDR_MASK) != 0ULL ||
			    !venice_smmu_map_4k_ext(ops, &st->sec_smmu, rec_va + off, pa, sec_pte_attrs)) {
				rec->mapped = (off > 0u);
				venice_type5_rollback_records(ops, st, i + 1u);
				st->type5.reserved = false;
				return venice_hfi_refuse(ops, st, "sec_map", mem_type);
			}
		}
		rec->mapped = true;
	}

	/* Flush CB3 PTE pages + TLB invalidate + sync */
	venice_smmu_flush_tables(ops, &st->sec_smmu);
	if (st->sec_space_is_on && !venice_smmu_tlbi_any_cb(ops, st, st->sec_ctx)) {
		venice_type5_rollback_records(ops, st, VENICE_TYPE5_REC_COUNT);
		st->type5.reserved = false;
		st->dma_retained = true;
		return venice_hfi_refuse(ops, st, "sec_tlb", mem_type);
	}

	st->type5.valid = true;
	st->sec_dyn_next_va = sec_base + VENICE_TYPE5_SPAN;
	if (st->hfi_mem_alloc_count < VENICE_MAX_HFI_MEM_ALLOCS) {
		struct venice_hfi_mem_alloc *a = &st->hfi_mem_allocs[st->hfi_mem_alloc_count++];
		memset(a, 0, sizeof(*a));
		a->valid = true;
		a->is_secure = true;
		a->mem_type = mem_type;
		a->id = id;
		a->flags = flags;
		a->request_bytes = req_size;
		a->size = VENICE_TYPE5_SPAN;
		a->align = va_align_word;
		a->version = ver;
		a->gpu_va = sec_base;
		a->gmu_va = 0u;
		a->host_va = 0u; /* Managed exclusively by st->type5 (never touch/free generically) */
	}

send_ack:
	desc[0] = (uint32_t)(st->type5.gpu_va_base & 0xffffffffu);
	desc[1] = (uint32_t)(st->type5.gpu_va_base >> 32);
	desc[4] = desc[5];
	desc[6] = 0u; /* No GMU mapping required for Type 5 (0x1007) */

	uint32_t reply_words[11];
	uint32_t reply_seq = (++st->hfi_seq) & 0xfffu;
	if (reply_seq == 0u) {
		reply_seq = (++st->hfi_seq) & 0xfffu;
	}
	uint32_t reply_hdr = VENICE_HFI_MSG_MEM_ALLOC | (11u << 8) |
	    (VENICE_HFI_ACK_TYPE << 16) | (reply_seq << 20);
	reply_words[0] = reply_hdr;
	reply_words[1] = r_hdr;
	memcpy(&reply_words[2], desc, 9u * sizeof(uint32_t));
	if (!venice_hfi_write_cmdq(ops, st, reply_hdr, reply_words, 11u)) {
		return venice_hfi_refuse(ops, st, "sec_queue", mem_type);
	}
	if (ops->log != NULL) {
		char buf[192];
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: hfi_alloc_type5 ok cb=%u gpu_va=0x%llx span=0x%x recs=4 payload=0x%x pt_pages=%u\n",
		    st->sec_ctx, (unsigned long long)st->type5.gpu_va_base,
		    VENICE_TYPE5_SPAN, VENICE_TYPE5_TOTAL_BYTES, st->sec_smmu.table_count);
		venice_adreno_emit_line(ops, buf);
	}
	return true;
}

/*
 * Configure CB2 (gfx3d_lpac, SID 1) with an independent 64-bit Stage-1 LPAE page table
 * sharing the 4 ordinary HFI rings (RO), SQE/AQE microcode, and cp_list/scratch mappings
 * (matching kgsl_iommu_bind 0xd1974 / kgsl_iommu_default_map 0xd36cc).
 * Then invoke TZ SCM set_smmu_aperture(CB0) and set_smmu_lpac_aperture(CB2).
 */
static inline bool
venice_lpac_setup_and_apertures(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	if (ops == NULL || st == NULL || st->lpac_ctx >= VENICE_SMMU_AUDIT_CBS ||
	    st->lpac_match >= VENICE_SMMU_AUDIT_SMRS) {
		return false;
	}
	st->lpac_smmu.is_secure = false;
	uint64_t ucode_attrs = (st->feature_flags & VENICE_ADRENO_F_SMMU_WB) ?
	    VENICE_PTE_CORE_WB : VENICE_PTE_GMU;

	/* Mirror SQE & AQE microcode */
	if (st->sqe_va != 0u && st->sqe_alloc_size != 0u) {
		for (uint32_t off = 0u; off < st->sqe_alloc_size; off += 4096u) {
			uint64_t pa = ops->kvtophys(ops->ctx, st->sqe_va + off);
			if (!pa || !venice_smmu_map_4k(ops, &st->lpac_smmu, VENICE_CORE_SQE_VA + off, pa, ucode_attrs)) {
				return false;
			}
		}
	}
	if (st->aqe_va != 0u && st->aqe_alloc_size != 0u) {
		for (uint32_t off = 0u; off < st->aqe_alloc_size; off += 4096u) {
			uint64_t pa = ops->kvtophys(ops->ctx, st->aqe_va + off);
			if (!pa || !venice_smmu_map_4k(ops, &st->lpac_smmu, VENICE_CORE_AQE_VA + off, pa, ucode_attrs)) {
				return false;
			}
		}
	}
	/* Mirror pwrup_list & scratch */
	if (st->pwrup_va != 0u && st->pwrup_alloc_size != 0u) {
		for (uint32_t off = 0u; off < st->pwrup_alloc_size; off += 4096u) {
			uint64_t pa = ops->kvtophys(ops->ctx, st->pwrup_va + off);
			if (!pa || !venice_smmu_map_4k(ops, &st->lpac_smmu, VENICE_CORE_PWRUP_PAGE_VA + off, pa, ucode_attrs)) {
				return false;
			}
		}
	}
	if (st->scratch_va != 0u && st->scratch_alloc_size != 0u) {
		for (uint32_t off = 0u; off < st->scratch_alloc_size; off += 4096u) {
			uint64_t pa = ops->kvtophys(ops->ctx, st->scratch_va + off);
			if (!pa || !venice_smmu_map_4k(ops, &st->lpac_smmu, VENICE_CORE_SCRATCH_VA + off, pa, ucode_attrs)) {
				return false;
			}
		}
	}
	/* Mirror the 4 ordinary HFI rings (IDs 26..29, GFX RO) and other non-secure global GFX mappings */
	for (uint32_t i = 0u; i < st->hfi_mem_alloc_count && i < VENICE_MAX_HFI_MEM_ALLOCS; i++) {
		const struct venice_hfi_mem_alloc *a = &st->hfi_mem_allocs[i];
		if (!a->valid || a->is_secure || a->gpu_va == 0ULL || a->host_va == 0u) {
			continue;
		}
		uint64_t pte = venice_hfi_pte(a->flags, false, ucode_attrs);
		for (uint32_t off = 0u; off < a->size; off += 4096u) {
			uint64_t pa = ops->kvtophys(ops->ctx, a->host_va + off);
			if (!pa || !venice_smmu_map_4k(ops, &st->lpac_smmu, a->gpu_va + off, pa, pte)) {
				return false;
			}
		}
	}

	if (!venice_smmu_configure_cb(ops, st, &st->lpac_smmu,
	    st->lpac_ctx, st->lpac_match, VENICE_SMMU_LPAC_STREAM, 0u,
	    VENICE_SMMU_SCTLR_SERVE_FAULT, "step=17_lpac")) {
		return false;
	}
	st->lpac_space_is_on = true;

	/* Invoke TZ SCM SMMU aperture calls (qcom-scm.ko 0x42c4 & 0x43bc) */
	uint64_t ans_user = 0ULL, ans_lpac = 0ULL;
	st->aperture_user_rc = venice_scm_set_smmu_aperture(ops, VENICE_SMMU_CORE_CTX, &ans_user);
	st->aperture_lpac_rc = venice_scm_set_smmu_lpac_aperture(ops, st->lpac_ctx, &ans_lpac);
	return true;
}

/*
 * Strict reverse teardown of CB3 (Type 5 records + CB3 PT pages) and CB2 (LPAC).
 * Called after CP + GMU quiesce (PREPARE_SLUMBER + idle + CM3_SYSRESET).
 */
static inline bool
venice_v68_teardown_sec_and_lpac(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, bool smmu_accessible)
{
	bool sec_ok = true;
	bool lpac_ok = true;

	/* 0. Sample & log CB0/CB1/CB2/CB3 FSR/FAR/FSYNR0 on any fault before disabling */
	if (smmu_accessible && st->smmu_va != 0u && st->smmu_page != 0u && st->smmu_pages != 0u) {
		uint32_t fsr0 = venice_smmu_log_and_clear_fault(ops, st, VENICE_SMMU_CORE_CTX, "teardown_cb0");
		uint32_t fsr1 = venice_smmu_log_and_clear_fault(ops, st, VENICE_SMMU_GMU_CTX, "teardown_cb1");
		uint32_t fsr2 = (st->lpac_ctx < VENICE_SMMU_AUDIT_CBS) ?
		    venice_smmu_log_and_clear_fault(ops, st, st->lpac_ctx, "teardown_cb2") : 0u;
		uint32_t fsr3 = (st->sec_ctx < VENICE_SMMU_AUDIT_CBS) ?
		    venice_smmu_log_and_clear_fault(ops, st, st->sec_ctx, "teardown_cb3") : 0u;
		char fbuf[160];
		(void)snprintf(fbuf, sizeof(fbuf),
		    "VENICE-ADRENO: v69 cb_fsr cb0=0x%x cb1=0x%x cb2(%u)=0x%x cb3(%u)=0x%x\n",
		    fsr0, fsr1, st->lpac_ctx, fsr2, st->sec_ctx, fsr3);
		venice_adreno_emit_line(ops, fbuf);
	}

	/* 1. Unmap all Type 5 records from CB3, flush PTEs, TLB invalidate + sync */
	bool any_mapped = false;
	for (uint32_t i = VENICE_TYPE5_REC_COUNT; i > 0u; i--) {
		struct venice_type5_record *r = &st->type5.rec[i - 1u];
		if (r->mapped) {
			any_mapped = true;
			for (uint32_t off = 0u; off < r->size; off += 4096u) {
				(void)venice_smmu_unmap_4k(&st->sec_smmu, r->gpu_va + off);
			}
			r->mapped = false;
		}
	}
	bool tlb_synced = true;
	if (any_mapped) {
		venice_smmu_flush_tables(ops, &st->sec_smmu);
		if (st->sec_space_is_on && smmu_accessible) {
			tlb_synced = venice_smmu_tlbi_any_cb(ops, st, st->sec_ctx);
		} else if (st->sec_space_is_on) {
			tlb_synced = false;
		}
	}

	/* 2. Return each Type 5 record {CP_PIXEL(10)} -> {HLOS(3), RWX(7)}; quarantine on failure */
	for (uint32_t i = VENICE_TYPE5_REC_COUNT; i > 0u; i--) {
		struct venice_type5_record *r = &st->type5.rec[i - 1u];
		venice_type5_release_one_record(ops, st, r, i - 1u, tlb_synced);
		if (r->quarantined) {
			sec_ok = false;
		}
	}
	st->type5.valid = false;
	st->type5.reserved = false;

	/* 3. Disable CB3 (S2CR -> FAULT, SCTLR -> 0, TLBI + sync), log & clear faults */
	if (st->sec_space_is_on && smmu_accessible && st->smmu_va != 0u && st->smmu_page != 0u) {
		(void)venice_smmu_log_and_clear_fault(ops, st, st->sec_ctx, "teardown_sec");
		uintptr_t cb_off = (uintptr_t)(st->smmu_pages + st->sec_ctx) * (uintptr_t)st->smmu_page;
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_SMR(st->sec_match), 0u);
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_S2CR(st->sec_match), VENICE_SMMU_S2CR_FAULT);
		if (cb_off + st->smmu_page <= VENICE_SMMU_SIZE) {
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR, 0u);
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_FSR_CLEAR_ALL);
		}
		sec_ok = venice_smmu_tlbi_any_cb(ops, st, st->sec_ctx) && sec_ok;
		st->sec_space_is_on = false;
	}

	/* 4. Return CB3 PT pages {HLOS(3), CP_PIXEL(10)} -> {HLOS(3), RWX(7)}; quarantine on failure */
	if (st->sec_smmu.table_count != 0u) {
		if (venice_smmu_release_secure_tables(ops, st) != 0u) {
			sec_ok = false;
		}
	}

	/* 5. Disable CB2 (LPAC), log & clear faults, free LPAC tables */
	if (st->lpac_space_is_on && smmu_accessible && st->smmu_va != 0u && st->smmu_page != 0u) {
		(void)venice_smmu_log_and_clear_fault(ops, st, st->lpac_ctx, "teardown_lpac");
		uintptr_t cb_off = (uintptr_t)(st->smmu_pages + st->lpac_ctx) * (uintptr_t)st->smmu_page;
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_SMR(st->lpac_match), 0u);
		ops->wr32(ops->ctx, st->smmu_va + VENICE_SMMU_S2CR(st->lpac_match), VENICE_SMMU_S2CR_FAULT);
		if (cb_off + st->smmu_page <= VENICE_SMMU_SIZE) {
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_SCTLR, 0u);
			ops->wr32(ops->ctx, st->smmu_va + cb_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_FSR_CLEAR_ALL);
		}
		lpac_ok = venice_smmu_tlbi_any_cb(ops, st, st->lpac_ctx);
		st->lpac_space_is_on = false;
	}
	if (st->lpac_smmu.table_count != 0u) {
		venice_smmu_free_space(ops, &st->lpac_smmu);
	}
	return sec_ok && lpac_ok;
}

#endif /* VENICE_SCM_SMMU_V68_H */
