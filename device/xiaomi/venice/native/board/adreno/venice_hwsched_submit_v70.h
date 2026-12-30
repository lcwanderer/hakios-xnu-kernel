// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Venice Adreno 845 / Gen8.14.0 (v70):
 * Real post-CP_INIT HWSCHED GPU command submission selftest verified against
 * stock SM8950 msm_kgsl.ko:
 *   - hfi_context_register   (0x6597c..0x65c90): HFI 0x80 (7 dw), HFI 0x86 (11 dw)
 *   - gen8_hwsched_submit_drawobj (0x6523c..0x65838): HFI 0x82 (11 dw, padded to 12)
 *   - adreno_gmu_context_queue_write (0x75344..0x75428): ctxq hdr (0x30 B), 1012 dw ring
 *   - get_irq_bit (0x65fe8): doorbell HOST2GMU_INTR_SET = (4u << 0) = 4u
 *   - send_context_unregister_hfi (0x664e0..0x667ac): HFI 0x81 (3 dw)
 */
#ifndef VENICE_HWSCHED_SUBMIT_V70_H
#define VENICE_HWSCHED_SUBMIT_V70_H

#define VENICE_HFI_MSG_CONTEXT_REGISTER     128u /* 0x80: 7 dwords (28 B) */
#define VENICE_HFI_MSG_CONTEXT_UNREGISTER   129u /* 0x81: 3 dwords (12 B) */
#define VENICE_HFI_MSG_ISSUE_CMD            130u /* 0x82: 11 dwords (44 B) for 1 IB */
#define VENICE_HFI_MSG_CONTEXT_POINTERS     134u /* 0x86: 11 dwords (44 B) */

#define VENICE_HWSCHED_CTXT_ID              1u
/* gen81400_gmu.bin proof (R757):
 *   - 0x8d02..0x8d0a initializes ws->num_p=4, ws->cur_19=3, ws->cur_p=3 (active RB = rb[3]).
 *   - 0xcd68 maps prio = (ctxt_flags >> 12) & 0xf -> min(prio >> 2, 3) when feature 2 is on.
 *   - 0x19d56..0x19d70 triggers CP_PREEMPT_TRIGGER (0x978c) whenever cur_19 > target_rb.
 *   - With 0x20 (prio=0 -> rb[0]), R757 stalled in CP_PREEMPT_TRIGGER (cc=1, p=[3/0/0/3/4]).
 *   - With 0xc020 (prio=12 -> rb[3]), irq_bit=3, doorbell=0x20 (0xf2e8->0xed24 -> r4=3),
 *     cur_19 == target_rb == 3 skips preemption and calls 0xb38c(&rb[3]) directly. */
#define VENICE_HWSCHED_CTXT_FLAGS           0xc020u /* prio=12 -> rb[3] (active boot RB) */
#define VENICE_HWSCHED_ISSUE_FLAGS          0x20u /* 0x65320: csel w8, w24(0x20), w8 */
#define VENICE_HWSCHED_DOORBELL_BIT         4u    /* 0x657e0: mov w22, #4; lsl w2, w22, irq_bit */
#define VENICE_HWSCHED_TS                   1u
#define VENICE_GMU_RB_ARRAY_VA              0x00331a60u
#define VENICE_GMU_RB_STRIDE                0x388u
#define VENICE_GMU_RB3_VA                   (VENICE_GMU_RB_ARRAY_VA + 3u * VENICE_GMU_RB_STRIDE) /* 0x003324f8 */

#define VENICE_CTXQ_BYTES                   4096u
#define VENICE_CTXQ_HDR_BYTES               0x30u
#define VENICE_CTXQ_RING_DWORDS             ((VENICE_CTXQ_BYTES - VENICE_CTXQ_HDR_BYTES) / 4u) /* 1012 */
#define VENICE_MEMSTORE_SOP_OFF             0x00u
#define VENICE_MEMSTORE_EOP_OFF             0x08u
#define VENICE_MEMSTORE_SCRATCH_OFF         0x100u
#define VENICE_HWSCHED_IB_DWORDS            5u
#define VENICE_HWSCHED_IB_BYTES             (VENICE_HWSCHED_IB_DWORDS * 4u) /* 20 B: GMU 0x7274 shifts >> 2 */

/* Verified against msm_kgsl.ko:0x65b08..0x65b2c & 0x75374..0x75390 */
struct venice_gmu_ctxq_hdr {
	uint32_t version;             /* +0x00 */
	uint32_t start_addr;          /* +0x04: ctxq_gmu_va + 0x30 */
	uint32_t queue_size;          /* +0x08: (size - 0x30) / 4 = 1012 */
	uint32_t out_fence_ts;        /* +0x0c */
	uint32_t sync_obj_ts;         /* +0x10 */
	volatile uint32_t read_index; /* +0x14 */
	uint32_t write_index;         /* +0x18 */
	uint32_t hw_fence_buffer_va;  /* +0x1c */
	uint32_t hw_fence_buffer_sz;  /* +0x20 */
	uint32_t reserved[3];         /* +0x24..0x2f */
};

_Static_assert(sizeof(struct venice_gmu_ctxq_hdr) == VENICE_CTXQ_HDR_BYTES, "ctxq hdr must be 0x30 bytes");

static inline uint64_t
venice_v70_find_free_va(const struct venice_smmu_space *sp,
    uint64_t start, uint64_t limit, uint32_t size)
{
	uint64_t align = 0x10000ULL;
	uint64_t cur = (start + align - 1ULL) & ~(align - 1ULL);
	while (cur + size <= limit) {
		bool used = false;
		for (uint32_t off = 0u; off < size; off += 4096u) {
			if (venice_smmu_lookup_pte(sp, cur + off) != 0ULL) {
				used = true;
				break;
			}
		}
		if (!used) {
			return cur;
		}
		cur += align;
	}
	return 0ULL;
}

static inline void
venice_v70_init_ctxq_hdr(struct venice_gmu_ctxq_hdr *hdr, uint32_t ctxq_gmu_va)
{
	memset(hdr, 0, sizeof(*hdr));
	hdr->version = 0u;
	hdr->start_addr = ctxq_gmu_va + VENICE_CTXQ_HDR_BYTES;
	hdr->queue_size = VENICE_CTXQ_RING_DWORDS;
}

static inline void
venice_v70_build_ib(uint32_t ib[VENICE_HWSCHED_IB_DWORDS], uint64_t scratch_gpu_va, uint32_t magic)
{
	ib[0] = venice_pm4_type7(VENICE_CP_MEM_WRITE, 3u);
	ib[1] = (uint32_t)(scratch_gpu_va & 0xffffffffu);
	ib[2] = (uint32_t)(scratch_gpu_va >> 32);
	ib[3] = magic;
	ib[4] = venice_pm4_type7(VENICE_CP_WAIT_FOR_IDLE, 0u);
}

/* Exact stock get_irq_bit (msm_kgsl.ko:0x65fe8..0x66030).
 * With ctxt_flags=0x20u (priority=0, bit29=0), returns 0 for both preempt modes -> doorbell 0x4. */
static inline uint32_t
venice_v71_get_irq_bit(uint32_t ctxt_flags, bool preempt)
{
	if (!preempt) {
		return (ctxt_flags >> 29) & 1u;
	}
	if ((ctxt_flags & (1u << 29)) != 0u) {
		return 4u;
	}
	uint32_t prio = (ctxt_flags >> 12) & 0xfu;
	uint32_t q = prio >> 2;
	return q < 3u ? q : 3u;
}

/* Exact stock Gen8 11-dword (0x2c B) HFI_H2F_MSG_ISSUE_CMD (0x82) layout
 * verified directly against gen8_hwsched_submit_drawobj (msm_kgsl.ko:0x652d4..0x657d4):
 *   out[0] (+0x00): hdr = 0x82 | (11 << 8) | (seq << 20)
 *   out[1] (+0x04): ctxt_id
 *   out[2] (+0x08): flags (0x20, or 0x120)
 *   out[3] (+0x0c): timestamp
 *   out[4] (+0x10): profile_gpuaddr_lo (0)
 *   out[5] (+0x14): profile_gpuaddr_hi (0)
 *   out[6] (+0x18): numibs (1)
 *   out[7] (+0x1c): ib_list_gpuaddr (0 for inline IB list)
 *   out[8] (+0x20): ib[0].gpuaddr_lo
 *   out[9] (+0x24): ib[0].gpuaddr_hi
 *   out[10] (+0x28): ib[0].size (in BYTES! gen81400_gmu.bin:0x7274 ubfx r1, r1, #2, #20)
 *   out[11] (+0x2c): 0xfafafafa (4-dword ring padding)
 */
static inline void
venice_v70_build_issue_cmd(uint32_t out[12], uint32_t seq, uint32_t ctxt_id,
    uint32_t ts, uint64_t ib_gpu_va, uint32_t ib_bytes)
{
	memset(out, 0, 12u * sizeof(uint32_t));
	out[0] = VENICE_HFI_MSG_ISSUE_CMD | (11u << 8) | ((seq & 0xfffu) << 20);
	out[1] = ctxt_id;
	out[2] = VENICE_HWSCHED_ISSUE_FLAGS;
	out[3] = ts;
	out[4] = 0u; /* profile_gpuaddr_lo */
	out[5] = 0u; /* profile_gpuaddr_hi */
	out[6] = 1u; /* numibs = 1 */
	out[7] = 0u; /* ib_list_gpuaddr = 0 (inline) */
	out[8] = (uint32_t)(ib_gpu_va & 0xffffffffu);
	out[9] = (uint32_t)(ib_gpu_va >> 32);
	out[10] = ib_bytes;
	out[11] = 0xfafafafau; /* 4-dword padding */
}

static inline uintptr_t
venice_v72_gmu_va_to_cpu(const struct venice_adreno_state *st, uint32_t gmu_va, uint32_t len)
{
	if (st == NULL || len == 0u || (uint64_t)gmu_va + (uint64_t)len < (uint64_t)gmu_va) {
		return 0u;
	}
	uint64_t end = (uint64_t)gmu_va + (uint64_t)len;
	for (uint32_t i = 0u; i < VENICE_MAX_HFI_MEM_ALLOCS; i++) {
		const struct venice_hfi_mem_alloc *a = &st->hfi_mem_allocs[i];
		if (!a->valid || a->is_secure || a->host_va == 0u || a->size == 0u) {
			continue;
		}
		uint64_t base = (uint64_t)a->gmu_va;
		uint64_t limit = base + (uint64_t)a->size;
		if ((uint64_t)gmu_va >= base && end <= limit) {
			return a->host_va + (uintptr_t)((uint64_t)gmu_va - base);
		}
	}
	for (uint32_t i = 0u; i < VENICE_MAX_GMU_BLOCKS; i++) {
		const struct venice_gmu_block *b = &st->gmu_blocks[i];
		if (b->host_va == 0u || b->size == 0u) {
			continue;
		}
		uint64_t base = (uint64_t)b->gmu_va;
		uint64_t limit = base + (uint64_t)b->size;
		if ((uint64_t)gmu_va >= base && end <= limit) {
			return b->host_va + (uintptr_t)((uint64_t)gmu_va - base);
		}
	}
	return 0u;
}

static inline void
venice_v72_dump_hwsched_state(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t ctxt_id, const char *tag)
{
	if (ops == NULL || st == NULL) {
		return;
	}
	const char *t = (tag != NULL) ? tag : "post";
	/* Exact addresses verified from gen81400_gmu.bin literals (0xadd0, 0xadd4, 0xade0):
	 *   0x00332f90: hwsched_global (+0x10 db, +0x19 cur_19, +0x1a cur_p, +0x1b tgt_1b,
	 *               +0x1c src_1c, +0x1d num_p, +0x1e flag1e, +0xbc paused, +0xcc cc,
	 *               +0x34c inf_lo, +0x35c lpac_n, +0x364 inf_hi, +0x398 pend,
	 *               +0x39c qmask, +0x3a0 irq_cnt, +0x3a5 a5)
	 *   0x00300000: ctx_array (stride 0xf8 B: +0x00 flags, +0x14 id, +0x44 hdr,
	 *               +0x48 inf_max, +0x49 active_cmds, +0x4a registered, +0x4c state,
	 *               +0x60 ctxq_va, +0x64 rptr, +0x68 next, +0x70 list_head)
	 *   0x00331a60: rb_array (stride 0x388 B: +0x03 active, +0x2d8 base, +0x2e0 size,
	 *               +0x2e4 wptr, +0x2e8 wptr_d, +0x358 cur_ctx, +0x364 head, +0x374 unreg)
	 */
	char buf[256];
	if (ops->rd32 != NULL && st->gmu_va != 0u) {
		uint32_t raw = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_RAW);
		uint32_t en0 = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_EN0);
		uint32_t en1 = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_EN1);
		uint32_t en2 = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_EN2);
		uint32_t ist = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_STATUS);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_h2g %s raw=0x%x en=[0x%x 0x%x 0x%x] st=0x%x\n",
		    t, raw, en0, en1, en2, ist);
		venice_adreno_emit_line(ops, buf);
	}
	uintptr_t ws = venice_v72_gmu_va_to_cpu(st, 0x00332f90u, 0x3b0u);
	if (ws != 0u) {
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, ws, 0x3b0u);
		}
		const volatile uint8_t *w8 = (const volatile uint8_t *)ws;
		const volatile uint32_t *w32 = (const volatile uint32_t *)ws;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_ws %s db=0x%x p=[%u/%u/%u/%u/%u] f1e=%u paused=0x%x cc=0x%x inf=%u/%u qm=0x%x irq=%u p398=0x%x lpac=%u\n",
		    t, w32[0x10u / 4u], w8[0x19u], w8[0x1au], w8[0x1bu], w8[0x1cu], w8[0x1du],
		    w8[0x1eu], w32[0xbcu / 4u], w32[0xccu / 4u],
		    w32[0x34cu / 4u], w32[0x364u / 4u], w32[0x39cu / 4u], w32[0x3a0u / 4u],
		    w32[0x398u / 4u], w8[0x35cu]);
		venice_adreno_emit_line(ops, buf);
	} else {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_ws %s mapped=0\n", t);
		venice_adreno_emit_line(ops, buf);
	}
	uint32_t ctx_va = 0x00300000u + ctxt_id * 0xf8u;
	uintptr_t cx = venice_v72_gmu_va_to_cpu(st, ctx_va, 0xf8u);
	if (cx != 0u) {
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, cx, 0xf8u);
		}
		const volatile uint8_t *c8 = (const volatile uint8_t *)cx;
		const volatile uint32_t *c32 = (const volatile uint32_t *)cx;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_ctx %s va=0x%x fl=0x%x cid=%u max=%u act=%u reg=%u st=%u cq=0x%x rp=%u h=0x%x n=0x%x hdr=0x%x\n",
		    t, ctx_va, c32[0x00u / 4u], c32[0x14u / 4u], c8[0x48u], c8[0x49u], c8[0x4au],
		    c32[0x4cu / 4u], c32[0x60u / 4u], c32[0x64u / 4u],
		    c32[0x70u / 4u], c32[0x68u / 4u], c32[0x44u / 4u]);
		venice_adreno_emit_line(ops, buf);
	} else {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_ctx %s va=0x%x mapped=0\n", t, ctx_va);
		venice_adreno_emit_line(ops, buf);
	}
	uintptr_t rb0 = venice_v72_gmu_va_to_cpu(st, VENICE_GMU_RB_ARRAY_VA, VENICE_GMU_RB_STRIDE);
	if (rb0 != 0u) {
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, rb0, VENICE_GMU_RB_STRIDE);
		}
		const volatile uint8_t *r8 = (const volatile uint8_t *)rb0;
		const volatile uint32_t *r32 = (const volatile uint32_t *)rb0;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_rb0 %s b3=%u base=0x%x sz=%u wp=0x%x wpd=%u cur=0x%x hd=0x%x ur=0x%x sc=%u dw=%u\n",
		    t, r8[0x03u], r32[0x2d8u / 4u], r32[0x2e0u / 4u], r32[0x2e4u / 4u],
		    r32[0x2e8u / 4u], r32[0x358u / 4u], r32[0x364u / 4u], r32[0x374u / 4u],
		    r32[0x2ecu / 4u], r32[0x380u / 4u]);
		venice_adreno_emit_line(ops, buf);
	}
	uintptr_t rb3 = venice_v72_gmu_va_to_cpu(st, VENICE_GMU_RB3_VA, VENICE_GMU_RB_STRIDE);
	if (rb3 != 0u) {
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, rb3, VENICE_GMU_RB_STRIDE);
		}
		const volatile uint8_t *r8 = (const volatile uint8_t *)rb3;
		const volatile uint32_t *r32 = (const volatile uint32_t *)rb3;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_rb3 %s b3=%u base=0x%x sz=%u wp=0x%x wpd=%u cur=0x%x hd=0x%x ur=0x%x sc=%u dw=%u pr=[0x%x 0x%x 0x%x 0x%x]\n",
		    t, r8[0x03u], r32[0x2d8u / 4u], r32[0x2e0u / 4u], r32[0x2e4u / 4u],
		    r32[0x2e8u / 4u], r32[0x358u / 4u], r32[0x364u / 4u], r32[0x374u / 4u],
		    r32[0x2ecu / 4u], r32[0x380u / 4u],
		    r32[0x328u / 4u], r32[0x32cu / 4u], r32[0x330u / 4u], r32[0x334u / 4u]);
		venice_adreno_emit_line(ops, buf);
	}
}

/* Volatile byte/qword IO zero/copy helpers avoid XNU _bzero (dc zva) on WCOMB memory. */
static inline void
venice_v81_zero_io(uintptr_t dst, uint32_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;
	while (len > 0u && (((uintptr_t)p & 7u) != 0u)) {
		*p++ = 0u;
		len--;
	}
	volatile uint64_t *q = (volatile uint64_t *)(uintptr_t)p;
	while (len >= 8u) {
		*q++ = 0ULL;
		len -= 8u;
	}
	p = (volatile uint8_t *)q;
	while (len > 0u) {
		*p++ = 0u;
		len--;
	}
}

static inline void
venice_v81_copy_io(uintptr_t dst, const uint8_t *src, uint32_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dst;
	while (len > 0u && ((((uintptr_t)d | (uintptr_t)src) & 7u) != 0u)) {
		*d++ = *src++;
		len--;
	}
	volatile uint64_t *dq = (volatile uint64_t *)(uintptr_t)d;
	while (len >= 8u) {
		uint64_t v = 0ULL;
		memcpy(&v, src, sizeof(v));
		*dq++ = v;
		src += 8u;
		len -= 8u;
	}
	d = (volatile uint8_t *)dq;
	while (len > 0u) {
		*d++ = *src++;
		len--;
	}
}

/* Post-CP_INIT ZAP shader load (PAS 13, 0x9959c000) + HFI 0x83 {0x70e60001, 0} exit-trust
 * matching msm_kgsl.ko:kgsl_zap_shader_load (0xc0c7c..0xc0dc0) and
 * gen8_hwsched_cp_init (0x64274..0x642f4).
 * Uses ml_io_map_unmappable + volatile IO zero/copy (no _bzero/dc zva), flushes & unmaps
 * 0x9959c000 strictly BEFORE SCM_PAS_AUTH_AND_RESET(13). */
static inline bool
venice_v80_load_zap_and_exit_trust(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, struct venice_adreno_probe_summary *sum)
{
	if (ops == NULL || st == NULL || ops->scm_call == NULL || ops->image_file == NULL ||
	    ops->map_unmappable == NULL || ops->unmap == NULL || ops->alloc_mem == NULL ||
	    ops->kvtophys == NULL) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_zap fail=missing_ops\n");
		return false;
	}
	uint64_t zap_sz = 0ULL;
	const uint8_t *zap = ops->image_file(ops->ctx, "fw", "gen81100_zap.mbn", &zap_sz);
	if (zap == NULL) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_zap fail=missing_fw\n");
		return false;
	}
	struct venice_zap_info zinfo;
	if (!venice_zap_parse_elf32(zap, zap_sz, &zinfo) || zinfo.load_mem_size == 0u ||
	    zinfo.load_mem_size > VENICE_ZAP_REGION_SIZE ||
	    (uint64_t)zinfo.load_off + (uint64_t)zinfo.load_filesz > zap_sz) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_zap fail=bad_elf\n");
		return false;
	}
	char buf[160];
	int32_t init_rc = 0, mem_rc = -1, auth_rc = -1;
	uint64_t init_ans = 0ULL, mem_ans = ~0ULL, auth_ans = ~0ULL;

	if (!st->zap_loaded) {
		uint32_t alloc_sz = (zinfo.mdt_size + 4095u) & ~4095u;
		uintptr_t meta_va = ops->alloc_mem(ops->ctx, alloc_sz);
		if (meta_va == 0u) {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_zap fail=alloc_mdt\n");
			return false;
		}
		uint32_t hdr_sz = zinfo.mdt_size - zinfo.hash_size;
		memset((void *)meta_va, 0, alloc_sz);
		memcpy((void *)meta_va, zap, hdr_sz);
		memcpy((uint8_t *)meta_va + hdr_sz, zap + zinfo.hash_off, zinfo.hash_size);
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, meta_va, alloc_sz);
		}
		venice_cp_posted_write_sync();
		uint64_t meta_phys = ops->kvtophys(ops->ctx, meta_va);
		init_ans = ~0ULL;
		init_rc = ops->scm_call(ops->ctx,
		    VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_INIT_IMAGE,
		    VENICE_SCM_VALUE_AND_BUFFER, VENICE_ADRENO_ZAP_PAS_ID, meta_phys, 0ULL, &init_ans);
		if (init_rc != 0 || init_ans != 0ULL) {
			if (ops->free_mem != NULL) {
				ops->free_mem(ops->ctx, meta_va, alloc_sz);
			}
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 v85_zap init=%d/%llx mem=%d/%llx auth=%d/%llx sz=0x%x\n",
			    init_rc, (unsigned long long)init_ans, mem_rc, (unsigned long long)mem_ans,
			    auth_rc, (unsigned long long)auth_ans, zinfo.load_mem_size);
			venice_adreno_emit_line(ops, buf);
			return false;
		}
		st->zap_loaded = true;
		st->zap_meta_va = meta_va;
		st->zap_meta_alloc_size = alloc_sz;
		if (sum != NULL) {
			sum->zap_tz_init_ok = true;
		}
	}

	mem_rc = ops->scm_call(ops->ctx,
	    VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_MEM_SETUP,
	    VENICE_SCM_THREE_VALUES, VENICE_ADRENO_ZAP_PAS_ID,
	    VENICE_ZAP_REGION_PHYS, (uint64_t)zinfo.load_mem_size, &mem_ans);
	if (mem_rc != 0 || mem_ans != 0ULL) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_zap init=%d/%llx mem=%d/%llx auth=%d/%llx sz=0x%x\n",
		    init_rc, (unsigned long long)init_ans, mem_rc, (unsigned long long)mem_ans,
		    auth_rc, (unsigned long long)auth_ans, zinfo.load_mem_size);
		venice_adreno_emit_line(ops, buf);
		return false;
	}

	uintptr_t mem_va = ops->map_unmappable(ops->ctx, VENICE_ZAP_REGION_PHYS, VENICE_ZAP_REGION_SIZE, true);
	if (mem_va == 0u) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_zap fail=map_region\n");
		return false;
	}
	uint32_t min_paddr = zinfo.load_paddr & ~4095u;
	uint32_t dst_off = zinfo.load_paddr - min_paddr;
	if (dst_off > zinfo.load_mem_size || zinfo.load_filesz > zinfo.load_mem_size - dst_off) {
		ops->unmap(ops->ctx, mem_va, VENICE_ZAP_REGION_SIZE);
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_zap fail=bounds\n");
		return false;
	}
	venice_v81_zero_io(mem_va, zinfo.load_mem_size);
	venice_v81_copy_io(mem_va + dst_off, zap + zinfo.load_off, zinfo.load_filesz);
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, mem_va, zinfo.load_mem_size);
	}
	venice_cp_posted_write_sync();
	/* CRITICAL: unmap 0x9959c000 BEFORE AUTH_AND_RESET; never access it again! */
	ops->unmap(ops->ctx, mem_va, VENICE_ZAP_REGION_SIZE);
	mem_va = 0u;
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=18 v85_zap pre_auth sz=0x%x\n", zinfo.load_mem_size);
	venice_adreno_emit_line(ops, buf);

	auth_ans = ~0ULL;
	auth_rc = ops->scm_call(ops->ctx,
	    VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_AUTH_AND_RESET,
	    VENICE_SCM_ONE_VALUE, VENICE_ADRENO_ZAP_PAS_ID, 0ULL, 0ULL, &auth_ans);
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=18 v85_zap init=%d/%llx mem=%d/%llx auth=%d/%llx sz=0x%x\n",
	    init_rc, (unsigned long long)init_ans, mem_rc, (unsigned long long)mem_ans,
	    auth_rc, (unsigned long long)auth_ans, zinfo.load_mem_size);
	venice_adreno_emit_line(ops, buf);
	venice_adreno_wait_us(ops, 5000u);
	if (auth_rc != 0 || auth_ans != 0ULL) {
		return false;
	}
	st->zap_authed = true;

	/* Send HFI 0x83 (ISSUE_CMD_RAW) {0x70e60001, 0} to exit trusted mode (0x64290..0x642b4). */
	uint32_t exit_cmd[3] = { 0u, 0x70e60001u, 0u };
	uint32_t exit_err = UINT32_MAX;
	bool exit_ack = venice_hfi_send_and_ack(ops, st, VENICE_HFI_MSG_CP_INIT, exit_cmd, 3u, &exit_err);
	uint32_t cx_busy = 0u;
	bool idle = false;
	if (exit_ack && !st->hfi_gpu_fault_seen && st->gmu_va != 0u) {
		for (uint32_t i = 0u; i < 2000u; i++) {
			cx_busy = ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS);
			if ((cx_busy & VENICE_GMU_CX_BUSY_CP_INIT_MASK) == 0u) {
				idle = true;
				break;
			}
			if ((i % 10u) == 0u && !venice_cp_queue_ok(ops, st)) {
				break;
			}
			venice_adreno_wait_us(ops, 100u);
		}
	}
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=18 v85_zap_exit ack=%u err=0x%x busy=0x%x idle=%u\n",
	    exit_ack ? 1u : 0u, exit_err, cx_busy, idle ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);
	return exit_ack && idle;
}

/* Fail-only CP/CP2GMU + unseen SQE_STAT (0x8f0: 0x0c..0x13) dump. */
static inline void
venice_v75_dump_cp_and_rb3(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uintptr_t ib_va, uintptr_t ms_va, bool skip_gx)
{
	if (ops == NULL || st == NULL) {
		return;
	}
	char buf[224];
	if (!skip_gx && venice_gx_is_on(ops, st) && ops->rd32 != NULL && st->gpu_va != 0u) {
		uint32_t rbbm = 0u, rp = 0u, rp_bv = 0u, wp = 0u;
		uint32_t rbbm1 = 0u, gfx_st = 0u, gfx_st1 = 0u, br_st = 0u, bv_st = 0u, misc_st = 0u;
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_RBBM_STATUS, &rbbm);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00013u), &rbbm1);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00015u), &gfx_st);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00016u), &gfx_st1);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0001au), &br_st);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0001cu), &bv_st);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0001eu), &misc_st);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_CP_RB_RPTR, &rp);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0080au), &rp_bv);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_CP_RB_WPTR, &wp);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_cp rbbm=0x%x rp=%u rp_bv=%u wp=%u\n",
		    rbbm, rp, rp_bv, wp);
		venice_adreno_emit_line(ops, buf);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v99_rbbm st1=0x%x gfx=0x%x gfx1=0x%x br=0x%x bv=0x%x misc=0x%x\n",
		    rbbm1, gfx_st, gfx_st1, br_st, bv_st, misc_st);
		venice_adreno_emit_line(ops, buf);
		static const uint16_t regs[9] = {
			0x00820u, 0x00821u, 0x00822u, 0x00823u,
			0x00824u, 0x008c0u, 0x008cbu, 0x0002fu, 0x0058fu,
		};
		uint32_t rv[9];
		for (uint32_t i = 0u; i < 9u; i++) {
			rv[i] = 0u;
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(regs[i]), &rv[i]);
		}
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_r c=[%x %x %x %x %x] sw=%x/%x int=%x/%x\n",
		    rv[0], rv[1], rv[2], rv[3], rv[4], rv[5], rv[6], rv[7], rv[8]);
		venice_adreno_emit_line(ops, buf);
		static const uint32_t pipes[2] = { VENICE_APERTURE_PIPE0, VENICE_APERTURE_PIPE1 };
		for (uint32_t p = 0u; p < 2u; p++) {
			if (!venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, pipes[p])) {
				break;
			}
			uint32_t st8[8], sqe_pc = 0u;
			(void)venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x08f0u), 0x00u);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x08f1u), &sqe_pc);
			for (uint32_t i = 0u; i < 8u; i++) {
				st8[i] = 0u;
				(void)venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x08f0u), 0x0cu + i);
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x08f1u), &st8[i]);
			}
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 v85_s%u pc=0x%x st=[%x %x %x %x %x %x %x %x]\n",
			    p, sqe_pc, st8[0], st8[1], st8[2], st8[3], st8[4], st8[5], st8[6], st8[7]);
			venice_adreno_emit_line(ops, buf);
			if (p == 0u) {
				uint32_t slo[11];
				for (uint32_t i = 0u; i < 11u; i++) {
					slo[i] = 0u;
					(void)venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x08f0u), 0x01u + i);
					(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x08f1u), &slo[i]);
				}
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=18 v101_s0_lo=[%x %x %x %x %x %x %x %x] mid=[%x %x %x]\n",
				    slo[0], slo[1], slo[2], slo[3], slo[4], slo[5], slo[6], slo[7],
				    slo[8], slo[9], slo[10]);
				venice_adreno_emit_line(ops, buf);
			}
		}
		(void)venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(st));
		venice_cp_posted_write_sync();
		uint32_t ifpc_cnt = (st->gmu_va != 0u && st->cx_on) ?
		    ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_IFPC_COUNT) : 0u;
		uint32_t nc_e01 = 0u, nc_e08 = 0u, nc_f08 = 0u, nc_ae09 = 0u, nc_ae10 = 0u, nc_8b6 = 0u;
		uint32_t nc_8e09 = 0u, nc_84e = 0u, sl_br[3] = { 0u, 0u, 0u };
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00e01u), &nc_e01);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00e08u), &nc_e08);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00f08u), &nc_f08);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0ae09u), &nc_ae09);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0ae10u), &nc_ae10);
		(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x008b6u), &nc_8b6);
		if (venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST,
		    VENICE_APERTURE_PIPE0 | venice_aperture_host_all(st))) {
			venice_cp_posted_write_sync();
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x08e09u), &nc_8e09);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0084eu), &nc_84e);
		}
		for (uint32_t s = 0u; s < 3u; s++) {
			if (venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, s << 16)) {
				venice_cp_posted_write_sync();
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0001au), &sl_br[s]);
			}
		}
		(void)venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(st));
		venice_cp_posted_write_sync();
		{
			/* v103: unit status regs (a6xx.xml A8XX: SP_STATUS 0xae0c, RB_UNSLICE_STATUS 0x8f03, VPC_STATUS 0x9600) per slice */
			uint32_t u_sp[3] = { 0u, 0u, 0u }, u_rb = 0u, u_vpc[3] = { 0u, 0u, 0u }, u_gfx1 = 0u, u_st1 = 0u;
			for (uint32_t s = 0u; s < 3u; s++) {
				if (venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, (s << 16) | VENICE_APERTURE_PIPE0)) {
					venice_cp_posted_write_sync();
					(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0ae0cu), &u_sp[s]);
					(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x09600u), &u_vpc[s]);
				}
			}
			(void)venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(st));
			venice_cp_posted_write_sync();
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x08f03u), &u_rb);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00016u), &u_gfx1);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00013u), &u_st1);
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 v103_units sp=[%x %x %x] vpc=[%x %x %x] rb_un=0x%x gfx1=0x%x st1=0x%x\n",
			    u_sp[0], u_sp[1], u_sp[2], u_vpc[0], u_vpc[1], u_vpc[2], u_rb, u_gfx1, u_st1);
			venice_adreno_emit_line(ops, buf);
		}
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v102_nc ifpc=%u e01=0x%x e08=0x%x f08=0x%x ae09=0x%x ae10=0x%x 8b6=0x%x 8e09=0x%x 84e=0x%x sl=[%x %x %x]\n",
		    ifpc_cnt, nc_e01, nc_e08, nc_f08, nc_ae09, nc_ae10, nc_8b6, nc_8e09, nc_84e,
		    sl_br[0], sl_br[1], sl_br[2]);
		venice_adreno_emit_line(ops, buf);
		{
			/* v105(b): gen8_regs.h verified offsets only -- no guessed addresses.
			 * Slice-domain regs (SP_CHICKEN_BITS etc) need per-slice aperture;
			 * pipe regs need PIPE0; unslice regs need host_all. */
			uint32_t sl_rbbm1[3] = { 0u, 0u, 0u }, sl_gfx[3] = { 0u, 0u, 0u };
			uint32_t sl_gfx1[3] = { 0u, 0u, 0u }, sl_chicken[3] = { 0u, 0u, 0u };
			for (uint32_t s = 0u; s < 3u; s++) {
				if (venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, (s << 16) | VENICE_APERTURE_PIPE0)) {
					venice_cp_posted_write_sync();
					(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0013u), &sl_rbbm1[s]);   /* G8_RBBM_STATUS1 */
					(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0015u), &sl_gfx[s]);     /* G8_RBBM_GFX_STATUS */
					(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0016u), &sl_gfx1[s]);    /* G8_RBBM_GFX_STATUS1 */
					(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0xae03u), &sl_chicken[s]); /* G8_SP_CHICKEN_BITS */
				}
			}
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 v105_sl rbbm1=[%x %x %x] gfx=[%x %x %x] gfx1=[%x %x %x] chicken=[%x %x %x]\n",
			    sl_rbbm1[0], sl_rbbm1[1], sl_rbbm1[2],
			    sl_gfx[0], sl_gfx[1], sl_gfx[2],
			    sl_gfx1[0], sl_gfx1[1], sl_gfx1[2],
			    sl_chicken[0], sl_chicken[1], sl_chicken[2]);
			venice_adreno_emit_line(ops, buf);
			/* pipe regs under PIPE0 */
			if (venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, VENICE_APERTURE_PIPE0)) {
				venice_cp_posted_write_sync();
				uint32_t cp_prot = 0u, cp_hwflt = 0u, cp_irq = 0u, cp_pipe = 0u, cp_sqe = 0u;
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0084fu), &cp_prot);  /* G8_CP_PROTECT_STATUS_PIPE */
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x008b3u), &cp_hwflt); /* G8_CP_HW_FAULT_STATUS_PIPE */
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x008b7u), &cp_irq);   /* G8_CP_INTERRUPT_STATUS_PIPE */
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x008b9u), &cp_pipe);  /* G8_CP_PIPE_STATUS_PIPE */
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x008bbu), &cp_sqe);   /* G8_CP_SQE_STATUS_PIPE */
				(void)snprintf(buf, sizeof(buf),
				    "VENICE-ADRENO: step=18 v105_cp prot=0x%x hwflt=0x%x irq=0x%x pipe=0x%x sqe=0x%x\n",
				    cp_prot, cp_hwflt, cp_irq, cp_pipe, cp_sqe);
				venice_adreno_emit_line(ops, buf);
			}
			/* unslice regs under host_all */
			(void)venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(st));
			venice_cp_posted_write_sync();
			uint32_t rbbm_int = 0u, uche_pf = 0u, iav = 0u, vsi = 0u, cpr = 0u, psi = 0u;
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0006au), &rbbm_int);  /* G8_RBBM_INT_0_STATUS */
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00e11u), &uche_pf);   /* G8_UCHE_CLIENT_PF */
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00380u), &iav);       /* G8_RBBM_PIPESTAT_IAVERTICES */
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00384u), &vsi);       /* G8_RBBM_PIPESTAT_VSINVOCATIONS */
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0038cu), &cpr);       /* G8_RBBM_PIPESTAT_CPRIMITIVES */
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x0038eu), &psi);       /* G8_RBBM_PIPESTAT_PSINVOCATIONS */
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 v105_uns rbbm_int=0x%x uche_pf=0x%x iav=0x%x vsi=0x%x cpr=0x%x psi=0x%x\n",
			    rbbm_int, uche_pf, iav, vsi, cpr, psi);
			venice_adreno_emit_line(ops, buf);
		}
	}
	if (ms_va != 0u) {
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, ms_va, 0x120u);
		}
		const volatile uint32_t *m = (const volatile uint32_t *)ms_va;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_ms s0=0x%x s8=0x%x s48=0x%x s50=0x%x scr=0x%x\n",
		    m[0x00u / 4u], m[0x08u / 4u], m[0x48u / 4u], m[0x50u / 4u],
		    m[VENICE_MEMSTORE_SCRATCH_OFF / 4u]);
		venice_adreno_emit_line(ops, buf);
	}
	(void)ib_va;
}

/* v88: 1-shot fault-time dump (while GX is still on, before teardown reset; never touches secvid reg). */
static inline uint32_t
venice_v95_read_ib_u32(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint64_t base_va, uint32_t word_idx)
{
	uint64_t va = base_va + ((uint64_t)word_idx * 4ULL);
	uint64_t pte = venice_smmu_lookup_pte(&st->core_smmu, va & ~UINT64_C(0xfff));
	if ((pte & 1ULL) == 0ULL) {
		return 0xdead0000u;
	}
	return ops->read_phys_u32(ops->ctx, (pte & VENICE_PTE_ADDR_MASK) | (va & 0xfffULL));
}

static inline void
venice_v95_dump_hex_win(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t p, uint64_t base_va,
    uint32_t total_dw, uint32_t start, uint32_t end, uint32_t max_lines)
{
	if (start >= total_dw) {
		return;
	}
	start &= ~7u;
	if (end > total_dw) {
		end = total_dw;
	}
	uint32_t lines = 0u;
	for (uint32_t off = start; off < end && lines < max_lines; off += 8u, lines++) {
		uint32_t dw[8] = {0};
		uint32_t cnt = (end - off < 8u) ? (end - off) : 8u;
		for (uint32_t k = 0u; k < cnt; k++) {
			dw[k] = venice_v95_read_ib_u32(ops, st, base_va, off + k);
		}
		char lbuf[160];
		(void)snprintf(lbuf, sizeof(lbuf),
		    "VENICE-ADRENO: v95_pm4_p%u[%05u]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
		    p, off, dw[0], dw[1], dw[2], dw[3], dw[4], dw[5], dw[6], dw[7]);
		venice_adreno_emit_line(ops, lbuf);
	}
}

static inline bool
venice_v95_is_interesting_pkt(uint32_t op)
{
	switch (op) {
	case 0x13u: /* v105: CP_WAIT_FOR_ME -- the SQE wait-helper that stalls at pc=0x858 */
	case 0x17u: /* CP_THREAD_CONTROL */
	case 0x26u: /* CP_EVENT_WRITE7 / blit */
	case 0x2au: /* CP_DRAW_INDIRECT_MULTI */
	case 0x2cu: /* v104(c): CP_BLIT -- the 2D engine (metal-v25 fb copy hung here in r953) */
	case 0x32u: /* CP_WAIT_REG_MEM */
	case 0x33u: /* CP_EXEC_CS */
	case 0x34u: /* CP_WAIT_MEM_WRITES */
	case 0x38u: /* CP_DRAW_INDX_OFFSET */
	case 0x3du: /* CP_MEM_WRITE */
	case 0x3eu: /* v105: CP_REG_TO_MEM -- the timestamp packet r955/r956 stalled on */
	case 0x43u: /* CP_SET_DRAW_STATE */
	case 0x46u: /* CP_EVENT_WRITE7 */
	case 0x63u: /* CP_SET_MODE */
	case 0x64u: /* CP_SET_VISIBILITY_OVERRIDE */
	case 0x65u: /* CP_SET_MARKER */
	case 0x75u: /* CP_MEMCPY */
		return true;
	default:
		return false;
	}
}

static inline void
venice_v88_on_gpu_fault(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st)
{
	if (ops == NULL || st == NULL || st->fault_dump_done) {
		return;
	}
	st->fault_dump_done = true;
	venice_v75_dump_cp_and_rb3(ops, st, 0u, st->v70_memstore_va, false);
	if (venice_gx_is_on(ops, st) && ops->rd32 != NULL && ops->wr32 != NULL && st->gpu_va != 0u) {
		static const uint32_t pipes[2] = { VENICE_APERTURE_PIPE0, VENICE_APERTURE_PIPE1 };
		uint64_t ib1_va[2] = { 0ULL, 0ULL }, ib2_va[2] = { 0ULL, 0ULL };
		uint32_t ib1_rem[2] = { 0u, 0u }, ib2_rem[2] = { 0u, 0u };
		uint32_t sqe_hdr0 = 0u, sqe_w1_0 = 0u;
		for (uint32_t p = 0u; p < 2u; p++) {
			if (!venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, pipes[p])) {
				break;
			}
			uint32_t ib1_lo = 0u, ib1_hi = 0u, r1 = 0u;
			uint32_t ib2_lo = 0u, ib2_hi = 0u, r2 = 0u;
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00900u), &ib1_lo);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00901u), &ib1_hi);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00902u), &r1);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00904u), &ib2_lo);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00905u), &ib2_hi);
			(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x00906u), &r2);
			ib1_va[p] = ((uint64_t)ib1_hi << 32) | (uint64_t)ib1_lo;
			ib1_rem[p] = r1;
			ib2_va[p] = ((uint64_t)ib2_hi << 32) | (uint64_t)ib2_lo;
			ib2_rem[p] = r2;
			if (p == 0u) {
				/* v105: G8_CP_SQE_STAT_ADDR/DATA_PIPE (gen8_regs.h 0x008f0/0x008f1): index 0x01 is the header of the
				 * packet the SQE is in, 0x03 its second payload dword (r958: 0x703e8003 / 0x3de400a8 = the REG_TO_MEM
				 * @06879 after the WFI). IB1_REM_SIZE counts from the ROQ prefetch front, not from there */
				(void)venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x008f0u), 0x01u);
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x008f1u), &sqe_hdr0);
				(void)venice_gpu_wr32(ops, st, VENICE_GPU_REG_OFF(0x008f0u), 0x03u);
				(void)venice_gpu_rd32(ops, st, VENICE_GPU_REG_OFF(0x008f1u), &sqe_w1_0);
			}
			char fbuf[160];
			(void)snprintf(fbuf, sizeof(fbuf),
			    "VENICE-ADRENO: v88_fault_ib p%u ib1=0x%x:%08x rem=%u ib2=0x%x:%08x rem=%u\n",
			    p, ib1_hi, ib1_lo, r1, ib2_hi, ib2_lo, r2);
			venice_adreno_emit_line(ops, fbuf);
		}
		(void)venice_gpu_wr32(ops, st, VENICE_GPU_CP_APERTURE_CNTL_HOST, venice_aperture_host_all(st));
		if (ops->read_phys_u32 != NULL) {
			for (uint32_t p = 0u; p < 2u; p++) {
				uint64_t match_va = 0ULL;
				uint32_t match_dw = 0u;
				uint32_t match_ts = 0u;
				if (ib1_va[p] != 0ULL) {
					for (uint32_t k = 1u; k <= VENICE_RECENT_IB_SLOTS; k++) {
						uint32_t idx = (st->recent_ib_idx - k) & (VENICE_RECENT_IB_SLOTS - 1u);
						if (st->recent_ib[idx].va == ib1_va[p] &&
						    st->recent_ib[idx].dw > 0u &&
						    ib1_rem[p] <= st->recent_ib[idx].dw) {
							match_va = st->recent_ib[idx].va;
							match_dw = st->recent_ib[idx].dw;
							match_ts = st->recent_ib[idx].ts;
							break;
						}
					}
					if (match_dw == 0u && ib1_va[p] == st->last_ib0_va &&
					    st->last_ib0_dw > 0u && ib1_rem[p] <= st->last_ib0_dw) {
						match_va = st->last_ib0_va;
						match_dw = st->last_ib0_dw;
						match_ts = st->last_ib_ts;
					}
				}
				if (match_dw > 0u && (p == 0u || ib1_rem[p] > 0u)) {
					uint32_t stop = match_dw - ib1_rem[p];
					/* v105: `stop` is the ROQ prefetch front (r958: 7136, 257 dwords past the SQE). The packet the SQE
					 * holds (header = SQE stat 0x01, w1 = 0x03) is looked for in [stop-384, stop]; when found, the
					 * last draw / last executed packet are those before it (r958: the REG_TO_MEM @06879, so the
					 * WFI @06878 and the draw @06855, not the cs @07013 the CP had only prefetched) */
					uint32_t exec_stop = stop, sqe_off = 0u, sqe_hits = 0u;
					if (p == 0u && sqe_hdr0 != 0u && (sqe_hdr0 >> 28) == 7u) {
						uint32_t lo384 = stop > 384u ? stop - 384u : 0u;
						for (uint32_t off = 0u; off < stop && off < match_dw; ) {
							uint32_t hdr = venice_v95_read_ib_u32(ops, st, match_va, off);
							uint32_t type = hdr >> 28;
							uint32_t cnt;
							if (type == 4u) {
								cnt = hdr & 0x7fu;
							} else if (type == 7u) {
								cnt = hdr & 0x7fffu;
								if (off >= lo384 && hdr == sqe_hdr0 &&
								    (cnt < 2u || venice_v95_read_ib_u32(ops, st, match_va, off + 2u) == sqe_w1_0)) {
									if (sqe_hits == 0u) {
										sqe_off = off;
									}
									sqe_hits++;
								}
							} else {
								break;
							}
							if (off + 1u + cnt > match_dw) {
								break;
							}
							off += 1u + cnt;
						}
						if (sqe_hits != 0u) {
							exec_stop = sqe_off;
						}
						char qbuf[192];
						(void)snprintf(qbuf, sizeof(qbuf),
						    "VENICE-ADRENO: v105_sqe_stop p%u hdr=0x%08x w1=0x%08x roq_stop=%u sqe_off=%u hits=%u exec_stop=%u\n",
						    p, sqe_hdr0, sqe_w1_0, stop, sqe_off, sqe_hits, exec_stop);
						venice_adreno_emit_line(ops, qbuf);
					}
					uint32_t win_lo = stop > 640u ? stop - 640u : 0u;
					uint32_t win_hi = (stop + 16u < match_dw) ? (stop + 16u) : match_dw;
					uint32_t n_draws = 0u, n_cs = 0u, pkt_lines = 0u;
					uint32_t last_marker = 0u, last_thr = 0u;
					uint32_t last_exec_off = 0u, last_exec_op = 0u;
					uint32_t rb_cntl = 0u, rb_ccu = 0u;
					uint32_t ps_cntl0 = 0u, ps_a9ae = 0u, ps_cc = 0u, ps_cfg = 0u, ps_il = 0u;
					uint32_t gras_sc = 0u, mrt0_info = 0u;
					uint32_t vs_cntl0 = 0u, vs_cfg = 0u, vs_il = 0u, vs_cc = 0u;
					uint32_t ps_itex = 0u, pid0 = 0u, pid1 = 0u, pid2 = 0u;
					uint32_t gras_i = 0u, rb_i = 0u, rb_psc = 0u;
					uint32_t m0_ctl = 0u, m0_bld = 0u, m0_pch = 0u, m0_apch = 0u;
					uint32_t exec_psc0 = 0u, exec_sc = 0u;
					uint64_t vs_base = 0ULL, ps_base = 0ULL, cs_base = 0ULL, mrt0_base = 0ULL;
					uint64_t tex_base = 0ULL, samp_base = 0ULL;
					uint64_t exec_vs = 0ULL, exec_ps = 0ULL, exec_cs = 0ULL, exec_mrt0 = 0ULL;
					struct venice_v99_draw_snap {
						bool valid;
						uint32_t off, op;
						uint32_t psc0, a9ae, ps_cc, ps_cfg, ps_il, sc, rb_cntl, rb_ccu, mrt0_info;
						uint32_t vs_cntl0, vs_cfg, vs_il, vs_cc;
						uint32_t ps_itex, pid0, pid1, pid2;
						uint32_t gras_i, rb_i, rb_psc;
						uint32_t m0_ctl, m0_bld, m0_pch, m0_apch;
						uint64_t vs, ps, cs, mrt0, tex, samp;
					} prev2_draw, prev_draw, last_draw;
					(void)memset(&prev2_draw, 0, sizeof(prev2_draw));
					(void)memset(&prev_draw, 0, sizeof(prev_draw));
					(void)memset(&last_draw, 0, sizeof(last_draw));
					for (uint32_t off = 0u; off < win_hi; ) {
						uint32_t hdr = venice_v95_read_ib_u32(ops, st, match_va, off);
						uint32_t type = hdr >> 28;
						if (type == 4u) {
							uint32_t reg = (hdr >> 8) & 0x3ffffu;
							uint32_t cnt = hdr & 0x7fu;
							if (off + 1u + cnt > match_dw) {
								char bbuf[128];
								(void)snprintf(bbuf, sizeof(bbuf),
								    "VENICE-ADRENO: v95_badhdr p%u @%05u hdr=0x%08x\n",
								    p, off, hdr);
								venice_adreno_emit_line(ops, bbuf);
								break;
							}
							for (uint32_t j = 0u; j < cnt; j++) {
								uint32_t r = reg + j;
								uint32_t wj = venice_v95_read_ib_u32(ops, st, match_va, off + 1u + j);
								if (r == 0x8800u) rb_cntl = wj;
								else if (r == 0x88e5u) rb_ccu = wj;
								else if (r == 0xa980u) ps_cntl0 = wj;
								else if (r == 0xa9aeu) ps_a9ae = wj;
								else if (r == 0xab03u) ps_cc = wj;
								else if (r == 0xab04u) ps_cfg = wj;
								else if (r == 0xab05u) ps_il = wj;
								else if (r == 0x8230u) gras_sc = wj;
								else if (r == 0x8822u) mrt0_info = wj;
								else if (r == 0x8825u) mrt0_base = (mrt0_base & 0xffffffff00000000ULL) | (uint64_t)wj;
								else if (r == 0x8826u) mrt0_base = (mrt0_base & 0x00000000ffffffffULL) | ((uint64_t)wj << 32);
								else if (r == 0xa81cu) vs_base = (vs_base & 0xffffffff00000000ULL) | (uint64_t)wj;
								else if (r == 0xa81du) vs_base = (vs_base & 0x00000000ffffffffULL) | ((uint64_t)wj << 32);
								else if (r == 0xa983u) ps_base = (ps_base & 0xffffffff00000000ULL) | (uint64_t)wj;
								else if (r == 0xa984u) ps_base = (ps_base & 0x00000000ffffffffULL) | ((uint64_t)wj << 32);
								else if (r == 0xa9b4u) cs_base = (cs_base & 0xffffffff00000000ULL) | (uint64_t)wj;
								else if (r == 0xa9b5u) cs_base = (cs_base & 0x00000000ffffffffULL) | ((uint64_t)wj << 32);
								else if (r == 0xa9e0u) samp_base = (samp_base & 0xffffffff00000000ULL) | (uint64_t)wj;
								else if (r == 0xa9e1u) samp_base = (samp_base & 0x00000000ffffffffULL) | ((uint64_t)wj << 32);
								else if (r == 0xa9e4u) tex_base = (tex_base & 0xffffffff00000000ULL) | (uint64_t)wj;
								else if (r == 0xa9e5u) tex_base = (tex_base & 0x00000000ffffffffULL) | ((uint64_t)wj << 32);
								else if (r == 0xa800u) vs_cntl0 = wj;
								else if (r == 0xa823u) vs_cfg = wj;
								else if (r == 0xa824u) vs_il = wj;
								else if (r == 0xa827u) vs_cc = wj;
								else if (r == 0xa99eu) ps_itex = wj;
								else if (r == 0xa9c8u) pid0 = wj;
								else if (r == 0xa9c9u) pid1 = wj;
								else if (r == 0xa9cau) pid2 = wj;
								else if (r == 0x8080u) gras_i = wj;
								else if (r == 0x8809u) rb_i = wj;
								else if (r == 0x881fu) rb_psc = wj;
								else if (r == 0x8820u) m0_ctl = wj;
								else if (r == 0x8821u) m0_bld = wj;
								else if (r == 0x8823u) m0_pch = wj;
								else if (r == 0x8824u) m0_apch = wj;
							}
							off += 1u + cnt;
						} else if (type == 7u) {
							uint32_t op = (hdr >> 16) & 0x7fu;
							uint32_t cnt = hdr & 0x7fffu;
							if (off + 1u + cnt > match_dw) {
								char bbuf[128];
								(void)snprintf(bbuf, sizeof(bbuf),
								    "VENICE-ADRENO: v95_badhdr p%u @%05u hdr=0x%08x\n",
								    p, off, hdr);
								venice_adreno_emit_line(ops, bbuf);
								break;
							}
							uint32_t w0 = (cnt >= 1u) ? venice_v95_read_ib_u32(ops, st, match_va, off + 1u) : 0u;
							uint32_t w1 = (cnt >= 2u) ? venice_v95_read_ib_u32(ops, st, match_va, off + 2u) : 0u;
							if (op == 0x65u && cnt >= 1u) last_marker = w0;
							else if (op == 0x17u && cnt >= 1u) last_thr = w0;
							else if (op == 0x38u || op == 0x2au) n_draws++;
							else if (op == 0x33u) n_cs++;
							if (off < exec_stop && (op == 0x38u || op == 0x2au || op == 0x33u)) {
								prev2_draw = prev_draw;
								prev_draw = last_draw;
								last_draw.valid = true;
								last_draw.off = off;
								last_draw.op = op;
								last_draw.vs = vs_base;
								last_draw.ps = ps_base;
								last_draw.cs = cs_base;
								last_draw.mrt0 = mrt0_base;
								last_draw.tex = tex_base;
								last_draw.samp = samp_base;
								last_draw.psc0 = ps_cntl0;
								last_draw.a9ae = ps_a9ae;
								last_draw.ps_cc = ps_cc;
								last_draw.ps_cfg = ps_cfg;
								last_draw.ps_il = ps_il;
								last_draw.sc = gras_sc;
								last_draw.rb_cntl = rb_cntl;
								last_draw.rb_ccu = rb_ccu;
								last_draw.mrt0_info = mrt0_info;
								last_draw.vs_cntl0 = vs_cntl0;
								last_draw.vs_cfg = vs_cfg;
								last_draw.vs_il = vs_il;
								last_draw.vs_cc = vs_cc;
								last_draw.ps_itex = ps_itex;
								last_draw.pid0 = pid0;
								last_draw.pid1 = pid1;
								last_draw.pid2 = pid2;
								last_draw.gras_i = gras_i;
								last_draw.rb_i = rb_i;
								last_draw.rb_psc = rb_psc;
								last_draw.m0_ctl = m0_ctl;
								last_draw.m0_bld = m0_bld;
								last_draw.m0_pch = m0_pch;
								last_draw.m0_apch = m0_apch;
							}
							if (off < exec_stop &&
							    (op == 0x38u || op == 0x2au || op == 0x33u ||
							     op == 0x2cu || /* v104(c): CP_BLIT (2D engine) */
							     op == 0x26u || op == 0x75u || op == 0x3du)) {
								last_exec_off = off;
								last_exec_op = op;
								exec_vs = vs_base;
								exec_ps = ps_base;
								exec_cs = cs_base;
								exec_mrt0 = mrt0_base;
								exec_psc0 = ps_cntl0;
								exec_sc = gras_sc;
							}
							if (off >= win_lo && off < win_hi && pkt_lines < 40u &&
							    venice_v95_is_interesting_pkt(op)) {
								char pbuf[160];
								(void)snprintf(pbuf, sizeof(pbuf),
								    "VENICE-ADRENO: v95_pkt p%u @%05u op=0x%02x cnt=%u w0=0x%08x w1=0x%08x\n",
								    p, off, op, cnt, w0, w1);
								venice_adreno_emit_line(ops, pbuf);
								pkt_lines++;
							}
							off += 1u + cnt;
						} else {
							char bbuf[128];
							(void)snprintf(bbuf, sizeof(bbuf),
							    "VENICE-ADRENO: v95_badhdr p%u @%05u hdr=0x%08x\n",
							    p, off, hdr);
							venice_adreno_emit_line(ops, bbuf);
							break;
						}
					}
					{
						char cbuf[320];
						(void)snprintf(cbuf, sizeof(cbuf),
						    "VENICE-ADRENO: v95_ctx p%u ts=%u base=0x%llx dw=%u stop=%u draws=%u cs=%u last_op=0x%x@%u vs=0x%llx ps=0x%llx csb=0x%llx mrt0=0x%llx psc0=0x%x sc=0x%x mk=0x%x thr=0x%x\n",
						    p, match_ts, (unsigned long long)match_va, match_dw, stop,
						    n_draws, n_cs, last_exec_op, last_exec_off,
						    (unsigned long long)(last_exec_op != 0u ? exec_vs : vs_base),
						    (unsigned long long)(last_exec_op != 0u ? exec_ps : ps_base),
						    (unsigned long long)(last_exec_op != 0u ? exec_cs : cs_base),
						    (unsigned long long)(last_exec_op != 0u ? exec_mrt0 : mrt0_base),
						    last_exec_op != 0u ? exec_psc0 : ps_cntl0,
						    last_exec_op != 0u ? exec_sc : gras_sc,
						    last_marker, last_thr);
						venice_adreno_emit_line(ops, cbuf);
					}
					for (uint32_t d_i = 0u; d_i < 3u; d_i++) {
						const struct venice_v99_draw_snap *ds = (d_i == 0u) ? &prev2_draw : ((d_i == 1u) ? &prev_draw : &last_draw);
						const char *role = (d_i == 0u) ? "prev2" : ((d_i == 1u) ? "prev" : "last");
						if (!ds->valid) {
							continue;
						}
						char dbuf[288];
						(void)snprintf(dbuf, sizeof(dbuf),
						    "VENICE-ADRENO: v99_draw role=%s p%u op=0x%x@%u vs=0x%llx ps=0x%llx cs=0x%llx m0=0x%llx/0x%x tx=0x%llx sp=0x%llx psc0=0x%x a9ae=0x%x pcc=0x%x pcfg=0x%x pil=0x%x itx=0x%x sc=0x%x rbc=0x%x ccu=0x%x\n",
						    role, p, ds->op, ds->off,
						    (unsigned long long)ds->vs, (unsigned long long)ds->ps,
						    (unsigned long long)ds->cs, (unsigned long long)ds->mrt0,
						    ds->mrt0_info, (unsigned long long)ds->tex,
						    (unsigned long long)ds->samp,
						    ds->psc0, ds->a9ae, ds->ps_cc, ds->ps_cfg, ds->ps_il,
						    ds->ps_itex, ds->sc, ds->rb_cntl, ds->rb_ccu);
						venice_adreno_emit_line(ops, dbuf);
					}
					if (prev_draw.valid) {
						char psbuf[256];
						(void)snprintf(psbuf, sizeof(psbuf),
						    "VENICE-ADRENO: v100_prev_st p%u vsc0=0x%x vcfg=0x%x vil=0x%x vcc=0x%x itx=0x%x pid=[%x %x %x] gi=0x%x ri=0x%x rbp=0x%x m0=[%x %x %x %x]\n",
						    p, prev_draw.vs_cntl0, prev_draw.vs_cfg, prev_draw.vs_il, prev_draw.vs_cc,
						    prev_draw.ps_itex, prev_draw.pid0, prev_draw.pid1, prev_draw.pid2,
						    prev_draw.gras_i, prev_draw.rb_i, prev_draw.rb_psc,
						    prev_draw.m0_ctl, prev_draw.m0_bld, prev_draw.m0_pch, prev_draw.m0_apch);
						venice_adreno_emit_line(ops, psbuf);
					}
					if (prev_draw.valid && prev_draw.off != 0u &&
					    prev_draw.off + 48u < last_draw.off) {
						uint32_t pv_start = prev_draw.off > 192u ? prev_draw.off - 192u : 0u;
						uint32_t pv_end = prev_draw.off + 12u;
						venice_v95_dump_hex_win(ops, st, p, match_va, match_dw, pv_start, pv_end, 28u);
					}
					if (prev_draw.valid && prev_draw.tex != 0ULL) {
						for (uint32_t ti = 0u; ti < 8u; ti++) {
							uint64_t tva = prev_draw.tex + (uint64_t)ti * 64ULL;
							uint32_t tw[8] = {0};
							uint32_t any_nz = 0u;
							for (uint32_t wi = 0u; wi < 8u; wi++) {
								tw[wi] = venice_v95_read_ib_u32(ops, st, tva, wi);
								any_nz |= tw[wi];
							}
							if (ti != 0u && any_nz == 0u) {
								continue;
							}
							char tbuf[192];
							(void)snprintf(tbuf, sizeof(tbuf),
							    "VENICE-ADRENO: v99_tex p%u[%u] @0x%llx: %08x %08x %08x %08x %08x %08x %08x %08x\n",
							    p, ti, (unsigned long long)tva,
							    tw[0], tw[1], tw[2], tw[3], tw[4], tw[5], tw[6], tw[7]);
							venice_adreno_emit_line(ops, tbuf);
						}
					}
					if (prev_draw.valid && prev_draw.samp != 0ULL) {
						for (uint32_t si = 0u; si < 4u; si++) {
							uint64_t sva = prev_draw.samp + (uint64_t)si * 16ULL;
							uint32_t sw[4] = {0};
							uint32_t any_nz = 0u;
							for (uint32_t wi = 0u; wi < 4u; wi++) {
								sw[wi] = venice_v95_read_ib_u32(ops, st, sva, wi);
								any_nz |= sw[wi];
							}
							if (si != 0u && any_nz == 0u) {
								continue;
							}
							char sbuf[160];
							(void)snprintf(sbuf, sizeof(sbuf),
							    "VENICE-ADRENO: v99_samp p%u[%u] @0x%llx: %08x %08x %08x %08x\n",
							    p, si, (unsigned long long)sva, sw[0], sw[1], sw[2], sw[3]);
							venice_adreno_emit_line(ops, sbuf);
						}
					}
					/* v104(b): no prev_draw.tex inequality guard -- a CS (op 0x33) or a same-address predecessor dropped the dump */
					if (last_draw.valid && last_draw.tex != 0ULL) {
						for (uint32_t ti = 0u; ti < 8u; ti++) {
							uint64_t tva = last_draw.tex + (uint64_t)ti * 64ULL;
							uint32_t tw[8] = {0};
							uint32_t any_nz = 0u;
							for (uint32_t wi = 0u; wi < 8u; wi++) {
								tw[wi] = venice_v95_read_ib_u32(ops, st, tva, wi);
								any_nz |= tw[wi];
							}
							if (ti != 0u && any_nz == 0u) {
								continue;
							}
							char tbuf[192];
							(void)snprintf(tbuf, sizeof(tbuf),
							    "VENICE-ADRENO: v100_ltex p%u[%u] @0x%llx: %08x %08x %08x %08x %08x %08x %08x %08x\n",
							    p, ti, (unsigned long long)tva,
							    tw[0], tw[1], tw[2], tw[3], tw[4], tw[5], tw[6], tw[7]);
							venice_adreno_emit_line(ops, tbuf);
						}
					}
					/* v104(b): no prev_draw.samp inequality guard (same reason as v100_ltex above) */
					if (last_draw.valid && last_draw.samp != 0ULL) {
						for (uint32_t si = 0u; si < 4u; si++) {
							uint64_t sva = last_draw.samp + (uint64_t)si * 16ULL;
							uint32_t sw[4] = {0};
							uint32_t any_nz = 0u;
							for (uint32_t wi = 0u; wi < 4u; wi++) {
								sw[wi] = venice_v95_read_ib_u32(ops, st, sva, wi);
								any_nz |= sw[wi];
							}
							if (si != 0u && any_nz == 0u) {
								continue;
							}
							char sbuf[160];
							(void)snprintf(sbuf, sizeof(sbuf),
							    "VENICE-ADRENO: v100_lsamp p%u[%u] @0x%llx: %08x %08x %08x %08x\n",
							    p, si, (unsigned long long)sva, sw[0], sw[1], sw[2], sw[3]);
							venice_adreno_emit_line(ops, sbuf);
						}
					}
					/* v103: the hanging (last) draw's PS; v100_ps below is the previous draw's */
					if (last_draw.valid && last_draw.ps != 0ULL) {
						/* v104(a): ps_il > 32 caps the dump at 1024 dwords (was 384 -- it truncated a long PS) */
						uint32_t ps_dw = (last_draw.ps_il > 0u) ? (last_draw.ps_il <= 32u ? (last_draw.ps_il * 32u) : 1024u) : 384u;
						for (uint32_t so = 0u; so < ps_dw; so += 8u) {
							uint32_t dw[8] = {0};
							for (uint32_t k = 0u; k < 8u; k++) {
								dw[k] = venice_v95_read_ib_u32(ops, st, last_draw.ps, so + k);
							}
							char lbuf[160];
							(void)snprintf(lbuf, sizeof(lbuf),
							    "VENICE-ADRENO: v103_lps p%u[%03u]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
							    p, so, dw[0], dw[1], dw[2], dw[3], dw[4], dw[5], dw[6], dw[7]);
							venice_adreno_emit_line(ops, lbuf);
						}
					}
					if (prev_draw.valid && prev_draw.ps != 0ULL) {
						uint32_t ps_dw = (prev_draw.ps_il > 0u && prev_draw.ps_il <= 24u) ? (prev_draw.ps_il * 32u) : 256u;
						for (uint32_t so = 0u; so < ps_dw; so += 8u) {
							uint32_t dw[8] = {0};
							for (uint32_t k = 0u; k < 8u; k++) {
								dw[k] = venice_v95_read_ib_u32(ops, st, prev_draw.ps, so + k);
							}
							char lbuf[160];
							(void)snprintf(lbuf, sizeof(lbuf),
							    "VENICE-ADRENO: v100_ps p%u[%03u]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
							    p, so, dw[0], dw[1], dw[2], dw[3], dw[4], dw[5], dw[6], dw[7]);
							venice_adreno_emit_line(ops, lbuf);
						}
					}
					if (prev_draw.valid && prev_draw.vs != 0ULL) {
						for (uint32_t so = 0u; so < 64u; so += 8u) {
							uint32_t dw[8] = {0};
							for (uint32_t k = 0u; k < 8u; k++) {
								dw[k] = venice_v95_read_ib_u32(ops, st, prev_draw.vs, so + k);
							}
							char lbuf[160];
							(void)snprintf(lbuf, sizeof(lbuf),
							    "VENICE-ADRENO: v100_vs p%u[%03u]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
							    p, so, dw[0], dw[1], dw[2], dw[3], dw[4], dw[5], dw[6], dw[7]);
							venice_adreno_emit_line(ops, lbuf);
						}
					}
					uint32_t ex_start = last_exec_off > 32u ? last_exec_off - 32u : 0u;
					uint32_t ex_end = last_exec_off + 24u;
					venice_v95_dump_hex_win(ops, st, p, match_va, match_dw, ex_start, ex_end, 10u);
					/* v106: the window around the SQE's real stop (last_draw / exec_stop), not only prev_draw --
					 * r959/r960 hung here and only the prev_draw window was logged */
					uint32_t es_start = exec_stop > 224u ? exec_stop - 224u : 0u;
					uint32_t es_end = (exec_stop + 16u < match_dw) ? (exec_stop + 16u) : match_dw;
					venice_v95_dump_hex_win(ops, st, p, match_va, match_dw, es_start, es_end, 30u);
					if (stop > last_exec_off + 48u) {
						uint32_t st_start = stop > 32u ? stop - 32u : 0u;
						uint32_t st_end = stop + 16u;
						venice_v95_dump_hex_win(ops, st, p, match_va, match_dw, st_start, st_end, 6u);
					}
				} else if (match_dw > 0u) {
					char sbuf[160];
					(void)snprintf(sbuf, sizeof(sbuf),
					    "VENICE-ADRENO: v95_ctx p%u ts=%u base=0x%llx dw=%u stop=%u done=1\n",
					    p, match_ts, (unsigned long long)match_va, match_dw, match_dw - ib1_rem[p]);
					venice_adreno_emit_line(ops, sbuf);
				}
				if (ib2_va[p] != 0ULL && ib2_rem[p] > 0u) {
					uint32_t n2 = ib2_rem[p] < 16u ? ib2_rem[p] : 16u;
					for (uint32_t off = 0u; off < n2; off += 8u) {
						uint32_t dw[8] = {0};
						uint32_t cnt = (n2 - off < 8u) ? (n2 - off) : 8u;
						for (uint32_t k = 0u; k < cnt; k++) {
							dw[k] = venice_v95_read_ib_u32(ops, st, ib2_va[p], off + k);
						}
						char lbuf[160];
						(void)snprintf(lbuf, sizeof(lbuf),
						    "VENICE-ADRENO: v94_ib2_p%u[%03u]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
						    p, off, dw[0], dw[1], dw[2], dw[3], dw[4], dw[5], dw[6], dw[7]);
						venice_adreno_emit_line(ops, lbuf);
					}
				}
			}
		}
	}
	venice_dump_gmu_diag(ops, st, "fault");
}

static inline bool
venice_v86_hwsched_selftest_ex(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, struct venice_adreno_probe_summary *sum, bool keep_ctx)
{
	if (ops == NULL || st == NULL || ops->alloc_mem == NULL || ops->free_mem == NULL ||
	    ops->kvtophys == NULL || st->gmu_va == 0u || st->hfi_broken ||
	    st->hfi_gpu_fault_seen || st->dma_retained) {
		return false;
	}
	char buf[224];
	uint64_t base_attrs = (st->feature_flags & VENICE_ADRENO_F_SMMU_WB) ?
	    VENICE_PTE_CORE_WB : VENICE_PTE_GMU;

	/* Reserve collision-free slots in CB0 (user) and CB1 (GMU) */
	uint64_t gmu_start = st->gmu_dyn_next_va ? (uint64_t)st->gmu_dyn_next_va : (uint64_t)VENICE_GMU_DYN_VA_BASE;
	uint64_t gpu_start = st->core_dyn_next_va ? st->core_dyn_next_va : VENICE_CORE_DYN_VA_BASE;

	uint64_t ctxq_gmu = venice_v70_find_free_va(&st->gmu_smmu, gmu_start, VENICE_GMU_DYN_VA_LIMIT, 4096u);
	if (!ctxq_gmu) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v70_exec fail=ctxq_va\n");
		return false;
	}
	uint64_t ms_gmu = venice_v70_find_free_va(&st->gmu_smmu, ctxq_gmu + 0x10000ULL, VENICE_GMU_DYN_VA_LIMIT, 4096u);
	uint64_t ms_gpu = venice_v70_find_free_va(&st->core_smmu, gpu_start, VENICE_CORE_DYN_VA_LIMIT, 4096u);
	uint64_t ib_gpu = ms_gpu ? venice_v70_find_free_va(&st->core_smmu, ms_gpu + 0x10000ULL, VENICE_CORE_DYN_VA_LIMIT, 4096u) : 0ULL;
	if (!ms_gmu || !ms_gpu || !ib_gpu) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v70_exec fail=va_slot\n");
		return false;
	}

	uintptr_t ctxq_va = ops->alloc_mem(ops->ctx, 4096u);
	uintptr_t ms_va = ops->alloc_mem(ops->ctx, 4096u);
	uintptr_t ib_va = ops->alloc_mem(ops->ctx, 4096u);
	if (!ctxq_va || !ms_va || !ib_va) {
		if (ctxq_va) ops->free_mem(ops->ctx, ctxq_va, 4096u);
		if (ms_va) ops->free_mem(ops->ctx, ms_va, 4096u);
		if (ib_va) ops->free_mem(ops->ctx, ib_va, 4096u);
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v70_exec fail=oom\n");
		return false;
	}
	st->v70_ctxq_va = ctxq_va;
	st->v70_memstore_va = ms_va;
	st->v70_ib_va = ib_va;
	memset((void *)ctxq_va, 0, 4096u);
	memset((void *)ms_va, 0, 4096u);
	memset((void *)ib_va, 0, 4096u);

	uint64_t ctxq_pa = ops->kvtophys(ops->ctx, ctxq_va);
	uint64_t ms_pa = ops->kvtophys(ops->ctx, ms_va);
	uint64_t ib_pa = ops->kvtophys(ops->ctx, ib_va);
	/* 3. Map ctxq/ms in CB1 (GMU priv) and ms/ib in CB0 (user unpriv per msm_kgsl.ko:_kgsl_iommu_map 0xd433c..0xd4370). */
	if (!ctxq_pa || !ms_pa || !ib_pa ||
	    !venice_smmu_map_4k(ops, &st->gmu_smmu, ctxq_gmu, ctxq_pa, VENICE_PTE_GMU) ||
	    !venice_smmu_map_4k(ops, &st->gmu_smmu, ms_gmu, ms_pa, VENICE_PTE_GMU) ||
	    !venice_smmu_map_4k(ops, &st->core_smmu, ms_gpu, ms_pa, base_attrs | VENICE_HFI_AP_UNPRIV) ||
	    !venice_smmu_map_4k(ops, &st->core_smmu, ib_gpu, ib_pa, base_attrs | VENICE_HFI_AP_UNPRIV | VENICE_HFI_AP_RDONLY)) {
		st->dma_retained = true;
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v70_exec fail=map\n");
		return false;
	}

	struct venice_gmu_ctxq_hdr *ch = (struct venice_gmu_ctxq_hdr *)ctxq_va;
	venice_v70_init_ctxq_hdr(ch, (uint32_t)ctxq_gmu);
	uint32_t *ib_words = (uint32_t *)ib_va;
	if (ops->nop_ib) {
		uint32_t nop_pkt = venice_pm4_type7(0x10u, 0u); /* CP_NOP(0) = 0x70108000 */
		for (uint32_t k = 0u; k < VENICE_HWSCHED_IB_DWORDS; k++) {
			ib_words[k] = nop_pkt;
		}
	} else {
		venice_v70_build_ib(ib_words, ms_gpu + VENICE_MEMSTORE_SCRATCH_OFF, VENICE_CORE_SCRATCH_MAGIC);
	}

	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, ctxq_va, 4096u);
		ops->cache_flush(ops->ctx, ms_va, 4096u);
		ops->cache_flush(ops->ctx, ib_va, 4096u);
	}
	venice_smmu_flush_tables(ops, &st->gmu_smmu);
	venice_smmu_flush_tables(ops, &st->core_smmu);
	if ((st->gmu_space_is_on && !venice_smmu_tlbi_cb(ops, st, VENICE_SMMU_GMU_CTX)) ||
	    (st->core_space_is_on && !venice_smmu_tlbi_cb(ops, st, VENICE_SMMU_CORE_CTX))) {
		st->dma_retained = true;
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v70_exec fail=tlbi\n");
		return false;
	}

	/* 1. HFI_H2F_MSG_CONTEXT_REGISTER (0x80, 7 dwords) */
	uint64_t ttbr0 = st->core_smmu.tables[0].phys; /* ASID=0 for CB0 */
	uint32_t reg_cmd[7] = {
		0u,
		VENICE_HWSCHED_CTXT_ID,
		VENICE_HWSCHED_CTXT_FLAGS,
		(uint32_t)(ttbr0 & 0xffffffffu),
		(uint32_t)(ttbr0 >> 32),
		VENICE_HWSCHED_CTXT_ID,
		VENICE_SMMU_CORE_CTX,
	};
	uint32_t reg_err = UINT32_MAX;
	bool reg_ok = venice_hfi_send_and_ack(ops, st, VENICE_HFI_MSG_CONTEXT_REGISTER, reg_cmd, 7u, &reg_err) && reg_err == 0u;
	if (sum != NULL) {
		sum->hfi_msgs_sent++;
		if (reg_ok) sum->hfi_acks_recv++;
	}
	if (!reg_ok) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v70_exec reg=0 err=0x%x\n", reg_err);
		venice_adreno_emit_line(ops, buf);
		venice_dump_gmu_diag(ops, st, "v70_reg");
		return false;
	}

	/* 2. HFI_H2F_MSG_CONTEXT_POINTERS (0x86, 11 dwords) */
	uint64_t sop_va = ms_gpu + VENICE_MEMSTORE_SOP_OFF;
	uint64_t eop_va = ms_gpu + VENICE_MEMSTORE_EOP_OFF;
	uint32_t ptr_cmd[11] = {
		0u,
		VENICE_HWSCHED_CTXT_ID,
		(uint32_t)(sop_va & 0xffffffffu),
		(uint32_t)(sop_va >> 32),
		(uint32_t)(eop_va & 0xffffffffu),
		(uint32_t)(eop_va >> 32),
		0u, 0u, /* user_ctxt_record_addr */
		1u,     /* version = 1 (0x65c54) */
		(uint32_t)ctxq_gmu,
		(uint32_t)ms_gmu,
	};
	uint32_t ptr_err = UINT32_MAX;
	bool ptr_ok = venice_hfi_send_and_ack(ops, st, VENICE_HFI_MSG_CONTEXT_POINTERS, ptr_cmd, 11u, &ptr_err) && ptr_err == 0u;
	if (sum != NULL) {
		sum->hfi_msgs_sent++;
		if (ptr_ok) sum->hfi_acks_recv++;
	}
	if (!ptr_ok) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v70_exec reg=1 ptrs=0 err=0x%x\n", ptr_err);
		venice_adreno_emit_line(ops, buf);
		venice_dump_gmu_diag(ops, st, "v70_ptrs");
		goto unreg;
	}

	uint32_t irq_bit = venice_v71_get_irq_bit(VENICE_HWSCHED_CTXT_FLAGS, true);
	uint32_t doorbell = VENICE_HWSCHED_DOORBELL_BIT << irq_bit;
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=18 v85_cfg ctxq_gmu=0x%x ms_gmu=0x%x ms_gpu=0x%llx ib_gpu=0x%llx ib_sz=%u ctxt_flags=0x%x irq_bit=%u db=0x%x nop=%u\n",
	    (uint32_t)ctxq_gmu, (uint32_t)ms_gmu, (unsigned long long)ms_gpu, (unsigned long long)ib_gpu,
	    VENICE_HWSCHED_IB_BYTES, VENICE_HWSCHED_CTXT_FLAGS, irq_bit, doorbell, ops->nop_ib ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);

	/* 3. Write HFI_H2F_MSG_ISSUE_CMD (0x82, 11 dw padded to 12) into ctxq ring & ring doorbell */
	uint32_t issue_seq = (++st->hfi_seq) & 0xfffu;
	if (issue_seq == 0u) {
		issue_seq = (++st->hfi_seq) & 0xfffu;
	}
	uint32_t *ring = (uint32_t *)(ctxq_va + VENICE_CTXQ_HDR_BYTES);
	uint32_t issue_cmd[12];
	/* CRITICAL FIX (v75): gen81400_gmu.bin:0x7274 shifts ib[0].size right by 2 (BYTES -> DWORDS)! */
	venice_v70_build_issue_cmd(issue_cmd, issue_seq, VENICE_HWSCHED_CTXT_ID,
	    VENICE_HWSCHED_TS, ib_gpu, VENICE_HWSCHED_IB_BYTES);
	memcpy(ring, issue_cmd, sizeof(issue_cmd));
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)ring, sizeof(issue_cmd));
	}
	ch->write_index = 12u;
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)ch, VENICE_CTXQ_HDR_BYTES);
	}
	venice_v72_dump_hwsched_state(ops, st, VENICE_HWSCHED_CTXT_ID, "pre");
	ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_SET, doorbell);
	venice_cp_posted_write_sync();
	venice_v72_dump_hwsched_state(ops, st, VENICE_HWSCHED_CTXT_ID, "db");

	/* 4. Poll completion up to 500 ms */
	volatile uint32_t *ms_words = (volatile uint32_t *)ms_va;
	uint32_t rptr = 0u, sop = 0u, eop = 0u, scratch = 0u, poll_it = 0u;
	uintptr_t cb0_fsr_va = (st->smmu_va != 0u && st->smmu_page != 0u && st->smmu_pages != 0u) ?
	    (st->smmu_va + (uintptr_t)(st->smmu_pages + VENICE_SMMU_CORE_CTX) * (uintptr_t)st->smmu_page + VENICE_SMMU_CB_FSR) : 0u;
	bool done = false, cb0_early_flt = false;
	for (uint32_t it = 0u; it < 5000u; it++) {
		poll_it = it;
		if (cb0_fsr_va != 0u && ops->rd32 != NULL && (it == 0u || (it & 15u) == 0u)) {
			uint32_t fsr_now = ops->rd32(ops->ctx, cb0_fsr_va);
			if ((fsr_now & VENICE_SMMU_FSR_FAULT_MASK) != 0u) {
				cb0_early_flt = true;
				break;
			}
		}
		if (it == 100u || it == 500u || it == 1000u || it == 2500u) {
			uint32_t gb = ops->rd32 != NULL ? ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS) : 0u;
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 v85_it%u rp=%u sop=%u eop=%u scr=0x%x m9b=%u gb=0x%x\n",
			    it, rptr, sop, eop, scratch, st->msg9b_count, gb);
			venice_adreno_emit_line(ops, buf);
			venice_adreno_wait_us(ops, 5000u);
		}
		venice_hfi_drain_msgq(ops, st);
		if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, (uintptr_t)ch, VENICE_CTXQ_HDR_BYTES);
			ops->cache_flush(ops->ctx, ms_va, 4096u);
		}
		rptr = ch->read_index;
		sop = ms_words[VENICE_MEMSTORE_SOP_OFF / 4u];
		eop = ms_words[VENICE_MEMSTORE_EOP_OFF / 4u];
		scratch = ms_words[VENICE_MEMSTORE_SCRATCH_OFF / 4u];
		if (it == 0u) {
			(void)snprintf(buf, sizeof(buf),
			    "VENICE-ADRENO: step=18 v85_c0 rp=%u sop=%u eop=%u scr=0x%x m9b=%u\n",
			    rptr, sop, eop, scratch, st->msg9b_count);
			venice_adreno_emit_line(ops, buf);
			venice_adreno_wait_us(ops, 5000u);
		}
		bool ib_done = ops->nop_ib ? (eop >= VENICE_HWSCHED_TS) :
		    (eop >= VENICE_HWSCHED_TS && scratch == VENICE_CORE_SCRATCH_MAGIC);
		if (ib_done) {
			done = true;
			break;
		}
		if (st->hfi_gpu_fault_seen) {
			break;
		}
		venice_adreno_wait_us(ops, 100u);
	}
	uint32_t gb_end = ops->rd32 != NULL ? ops->rd32(ops->ctx, st->gmu_va + VENICE_GMU_AO_GPU_CX_BUSY_STATUS) : 0u;
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=18 v85_poll it=%u rp=%u sop=%u eop=%u scr=0x%x m9b=%u gb=0x%x flt=%u cbf=%u brk=%u\n",
	    poll_it, rptr, sop, eop, scratch, st->msg9b_count, gb_end,
	    st->hfi_gpu_fault_seen ? 1u : 0u, cb0_early_flt ? 1u : 0u, st->hfi_broken ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);
	venice_adreno_wait_us(ops, 5000u);

	uint32_t cb0_flt = 0u;
	if (st->smmu_va != 0u && st->smmu_page != 0u && st->smmu_pages != 0u) {
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_pre_smmu\n");
		venice_adreno_wait_us(ops, 5000u);
		cb0_flt = (venice_smmu_log_and_clear_fault(ops, st, VENICE_SMMU_CORE_CTX, "v70_cb0") & VENICE_SMMU_FSR_FAULT_MASK);
		(void)venice_smmu_log_and_clear_fault(ops, st, VENICE_SMMU_GMU_CTX, "v70_cb1");
		if (st->lpac_ctx < VENICE_SMMU_AUDIT_CBS) {
			(void)venice_smmu_log_and_clear_fault(ops, st, st->lpac_ctx, "v70_cb2");
		}
		if (st->sec_ctx < VENICE_SMMU_AUDIT_CBS) {
			(void)venice_smmu_log_and_clear_fault(ops, st, st->sec_ctx, "v70_cb3");
		}
		venice_adreno_wait_us(ops, 5000u);
	}
	bool ok = done && (cb0_flt == 0u) && !st->hfi_gpu_fault_seen;
	if (sum != NULL) {
		sum->rb_selftest_passed = ok;
	}
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=18 v85_ctxq ver=%u start=0x%x size=%u out_ts=%u sync_ts=%u rptr=%u wptr=%u oob_clr=%u gx_on=%u\n",
	    ch->version, ch->start_addr, ch->queue_size, ch->out_fence_ts, ch->sync_obj_ts,
	    rptr, ch->write_index, st->oob_cleared_post_cp ? 1u : 0u,
	    venice_gx_is_on(ops, st) ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);
	(void)snprintf(buf, sizeof(buf),
	    "VENICE-ADRENO: step=18 v85_exec reg=1 ptrs=1 rptr=%u wptr=%u sop=%u eop=%u scratch=0x%x cb0_flt=%u msg9b=%u last9b=0x%08x nop=%u ok=%u\n",
	    rptr, ch->write_index, sop, eop, scratch, cb0_flt, st->msg9b_count, st->msg9b_last_hdr, ops->nop_ib ? 1u : 0u, ok ? 1u : 0u);
	venice_adreno_emit_line(ops, buf);
	if (st->msg9b_count > 0u) {
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_9b n=%u hdr=0x%08x w=[0x%08x 0x%08x 0x%08x]\n",
		    st->msg9b_count, st->msg9b_last_hdr,
		    st->msg9b_last_w[0], st->msg9b_last_w[1], st->msg9b_last_w[2]);
		venice_adreno_emit_line(ops, buf);
	}
	if (!ok) {
		venice_v72_dump_hwsched_state(ops, st, VENICE_HWSCHED_CTXT_ID, "post");
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_pre_dump\n");
		venice_adreno_wait_us(ops, 5000u);
		if (cb0_flt == 0u && !st->hfi_gpu_fault_seen) {
			venice_v75_dump_cp_and_rb3(ops, st, ib_va, ms_va, false);
		} else {
			venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v85_dump skipped_cb0_flt=1\n");
			venice_v75_dump_cp_and_rb3(ops, st, ib_va, ms_va, true);
		}
		venice_dump_gmu_diag(ops, st, "v85_exec");
	}
	/* 30 ms CDC drain pause BEFORE unreg/teardown/PAS_SHUTDOWN(13) when not keeping ctx. */
	if (ok && keep_ctx && !ops->nop_ib) {
		st->hwsched_ctx_live = true;
		st->hwsched_ctxq_gmu = ctxq_gmu;
		st->hwsched_ms_gmu = ms_gmu;
		st->hwsched_ms_gpu = ms_gpu;
		st->hwsched_ib_gpu = ib_gpu;
		st->hwsched_ctxq_wptr = ch->write_index;
		st->hwsched_ctxq_rptr_cached = (ch->queue_size != 0u) ? (rptr % ch->queue_size) : 0u;
		st->hwsched_last_ts = VENICE_HWSCHED_TS;
		st->hwsched_retired_ts = eop;
		venice_adreno_emit_line(ops, "VENICE-ADRENO: step=18 v86_ctx kept=1\n");
		return true;
	}
	venice_adreno_wait_us(ops, 30000u);

unreg:
	if (!st->hfi_broken && !st->hfi_gpu_fault_seen) {
		uint32_t unreg_ts = (sum != NULL && sum->rb_selftest_passed) ? VENICE_HWSCHED_TS : 0u;
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_pre_unreg ts=%u\n", unreg_ts);
		venice_adreno_emit_line(ops, buf);
		uint32_t unreg_cmd[3] = { 0u, VENICE_HWSCHED_CTXT_ID, unreg_ts };
		uint32_t unreg_err = UINT32_MAX;
		bool unreg_ok = venice_hfi_send_and_ack(ops, st, VENICE_HFI_MSG_CONTEXT_UNREGISTER, unreg_cmd, 3u, &unreg_err);
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: step=18 v85_unreg ts=%u ack=%u err=0x%x\n",
		    unreg_ts, unreg_ok ? 1u : 0u, unreg_err);
		venice_adreno_emit_line(ops, buf);
		if (!unreg_ok) {
			venice_v72_dump_hwsched_state(ops, st, VENICE_HWSCHED_CTXT_ID, "ur");
		}
	}
	return ptr_ok && (sum != NULL ? sum->rb_selftest_passed : false);
}

static inline bool
venice_v70_hwsched_selftest(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, struct venice_adreno_probe_summary *sum)
{
	return venice_v86_hwsched_selftest_ex(ops, st, sum, false);
}

/* fastsubmit-v4: submit 1..batch_max IBs in a single ctxq ring write, 1 hdr flush, 1 doorbell! */
static inline bool
venice_v86_hwsched_submit_batch(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, const uint64_t *ib_gpu_vas, const uint32_t *ib_bytes_arr,
    uint32_t count, uint32_t *last_ts_out, uint32_t *doorbells_out)
{
	if (doorbells_out != NULL) {
		*doorbells_out = 0u;
	}
	if (ops == NULL || st == NULL || !st->hwsched_ctx_live || st->v70_ctxq_va == 0u ||
	    st->v70_memstore_va == 0u || ops->wr32 == NULL || st->gmu_va == 0u ||
	    st->hfi_broken || st->hfi_gpu_fault_seen || ib_gpu_vas == NULL ||
	    ib_bytes_arr == NULL || count == 0u) {
		return false;
	}
	for (uint32_t i = 0u; i < count; i++) {
		if (ib_gpu_vas[i] == 0ULL || ib_bytes_arr[i] == 0u || (ib_bytes_arr[i] & 3u) != 0u) {
			return false;
		}
	}
	struct venice_gmu_ctxq_hdr *ch = (struct venice_gmu_ctxq_hdr *)st->v70_ctxq_va;
	uint32_t qsz = ch->queue_size;
	if (qsz < 24u || qsz > VENICE_CTXQ_RING_DWORDS) {
		return false;
	}
	bool fast = (ops->fast_submit != 0u);
	uint32_t irq_bit = venice_v71_get_irq_bit(VENICE_HWSCHED_CTXT_FLAGS, true);
	uint32_t doorbell = VENICE_HWSCHED_DOORBELL_BIT << irq_bit;
	uint32_t *ring = (uint32_t *)(st->v70_ctxq_va + VENICE_CTXQ_HDR_BYTES);
	uint32_t done_idx = 0u;
	uint32_t last_ts = 0u;
	uint32_t db_count = 0u;

	while (done_idx < count) {
		uint32_t wptr = st->hwsched_ctxq_wptr % qsz;
		uint32_t free_dw = 0u;
		if (fast) {
			uint32_t rptr_c = st->hwsched_ctxq_rptr_cached % qsz;
			uint32_t used_c = (wptr >= rptr_c) ? (wptr - rptr_c) : (qsz - rptr_c + wptr);
			free_dw = (qsz > used_c + 1u) ? (qsz - used_c - 1u) : 0u;
		}
		for (uint32_t i = 0u; free_dw < 12u && i < 20000u; i++) {
			venice_hfi_drain_msgq(ops, st);
			if (st->hfi_broken || st->hfi_gpu_fault_seen) {
				return false;
			}
			if (fast) {
				venice_cache_flush_nb(ops, (uintptr_t)ch, VENICE_CTXQ_HDR_BYTES);
				venice_cache_sync(ops);
			} else if (ops->cache_flush != NULL) {
				ops->cache_flush(ops->ctx, (uintptr_t)ch, VENICE_CTXQ_HDR_BYTES);
			}
			uint32_t rptr = ch->read_index % qsz;
			st->hwsched_ctxq_rptr_cached = rptr;
			uint32_t used = (wptr >= rptr) ? (wptr - rptr) : (qsz - rptr + wptr);
			free_dw = (qsz > used + 1u) ? (qsz - used - 1u) : 0u;
			if (free_dw >= 12u) {
				break;
			}
			venice_adreno_wait_us(ops, 100u);
		}
		if (free_dw < 12u) {
			return false;
		}
		uint32_t max_cmds = free_dw / 12u;
		uint32_t rem_cmds = count - done_idx;
		uint32_t batch = fast ? (rem_cmds < max_cmds ? rem_cmds : max_cmds) : 1u;
		uint32_t total_dw = batch * 12u;

		for (uint32_t b = 0u; b < batch; b++) {
			uint32_t next_ts = st->hwsched_last_ts + 1u;
			if (next_ts == 0u) {
				next_ts = 1u;
			}
			uint32_t issue_seq = (++st->hfi_seq) & 0xfffu;
			if (issue_seq == 0u) {
				issue_seq = (++st->hfi_seq) & 0xfffu;
			}
			uint32_t issue_cmd[12];
			venice_v70_build_issue_cmd(issue_cmd, issue_seq, VENICE_HWSCHED_CTXT_ID,
			    next_ts, ib_gpu_vas[done_idx + b], ib_bytes_arr[done_idx + b]);
			uint32_t off_dw = (wptr + b * 12u) % qsz;
			for (uint32_t k = 0u; k < 12u; k++) {
				ring[(off_dw + k) % qsz] = issue_cmd[k];
			}
			st->hwsched_last_ts = next_ts;
			last_ts = next_ts;
		}
		if (fast) {
			if (wptr + total_dw <= qsz) {
				venice_cache_flush_nb(ops, (uintptr_t)&ring[wptr], total_dw * sizeof(uint32_t));
			} else {
				uint32_t first = qsz - wptr;
				venice_cache_flush_nb(ops, (uintptr_t)&ring[wptr], first * sizeof(uint32_t));
				venice_cache_flush_nb(ops, (uintptr_t)&ring[0], (total_dw - first) * sizeof(uint32_t));
			}
		} else if (ops->cache_flush != NULL) {
			if (wptr + total_dw <= qsz) {
				ops->cache_flush(ops->ctx, (uintptr_t)&ring[wptr], total_dw * sizeof(uint32_t));
			} else {
				uint32_t first = qsz - wptr;
				ops->cache_flush(ops->ctx, (uintptr_t)&ring[wptr], first * sizeof(uint32_t));
				ops->cache_flush(ops->ctx, (uintptr_t)&ring[0], (total_dw - first) * sizeof(uint32_t));
			}
		}
		uint32_t new_wptr = (wptr + total_dw) % qsz;
		ch->write_index = new_wptr;
		if (fast) {
			/* Coalesced with venice_cp_posted_write_sync() dsb sy immediately below. */
			venice_cache_flush_nb(ops, (uintptr_t)ch, VENICE_CTXQ_HDR_BYTES);
		} else if (ops->cache_flush != NULL) {
			ops->cache_flush(ops->ctx, (uintptr_t)ch, VENICE_CTXQ_HDR_BYTES);
		}
		/* v106: ring words and write_index must reach memory before GMU doorbell. */
		venice_cp_posted_write_sync();
		ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_SET, doorbell);
		venice_cp_posted_write_sync();
		st->hwsched_ctxq_wptr = new_wptr;
		done_idx += batch;
		db_count++;
	}
	if (last_ts_out != NULL) {
		*last_ts_out = last_ts;
	}
	if (doorbells_out != NULL) {
		*doorbells_out = db_count;
	}
	return true;
}

/* v86: submit one IB (4-byte-aligned size in bytes) over the live HWSCHED ctxq (rb[3], db=0x20). */
static inline bool
venice_v86_hwsched_submit_ib(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint64_t ib_gpu_va, uint32_t ib_bytes, uint32_t *ts_out)
{
	return venice_v86_hwsched_submit_batch(ops, st, &ib_gpu_va, &ib_bytes, 1u, ts_out, NULL);
}

/* v106: where the live ctxq stands. The GMU's read_index is fetched afresh; the write side is ours. */
static inline bool
venice_v106_ctxq_state(const struct venice_adreno_probe_ops *ops,
    const struct venice_adreno_state *st, uint32_t *rptr, uint32_t *wptr)
{
	if (ops == NULL || st == NULL || !st->hwsched_ctx_live || st->v70_ctxq_va == 0u) {
		return false;
	}
	struct venice_gmu_ctxq_hdr *ch = (struct venice_gmu_ctxq_hdr *)st->v70_ctxq_va;
	if (ops->cache_flush != NULL) {
		ops->cache_flush(ops->ctx, (uintptr_t)ch, VENICE_CTXQ_HDR_BYTES);
	}
	uint32_t qsz = ch->queue_size;
	if (qsz < 24u || qsz > VENICE_CTXQ_RING_DWORDS) {
		return false;
	}
	*rptr = ch->read_index % qsz;
	*wptr = st->hwsched_ctxq_wptr % qsz;
	return true;
}

/*
 * v106: ring the context doorbell again for commands already in the ctxq (nothing is written to the
 * ring). Only when the GMU has not taken them (read_index != write_index). The doorbell is idempotent:
 * every submit already rings it with earlier commands still queued, the GMU then reads from its own
 * read_index. HOST2GMU_INTR_SET is a GMU (CX) register, reachable while GX is collapsed by IFPC.
 */
static inline bool
venice_v106_hwsched_rekick(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, uint32_t *rptr_out, uint32_t *wptr_out)
{
	uint32_t rptr = 0u, wptr = 0u;
	if (ops == NULL || st == NULL || ops->wr32 == NULL || st->gmu_va == 0u ||
	    st->hfi_broken || st->hfi_gpu_fault_seen ||
	    !venice_v106_ctxq_state(ops, st, &rptr, &wptr)) {
		return false;
	}
	if (rptr_out != NULL) *rptr_out = rptr;
	if (wptr_out != NULL) *wptr_out = wptr;
	if (rptr == wptr) {
		return false;
	}
	uint32_t doorbell = VENICE_HWSCHED_DOORBELL_BIT << venice_v71_get_irq_bit(VENICE_HWSCHED_CTXT_FLAGS, true);
	venice_cp_posted_write_sync();
	ops->wr32(ops->ctx, st->gmu_va + VENICE_GMU_HOST2GMU_INTR_SET, doorbell);
	venice_cp_posted_write_sync();
	return true;
}

static inline void
venice_v86_hwsched_unreg_ctx(const struct venice_adreno_probe_ops *ops,
    struct venice_adreno_state *st, bool wait_hw)
{
	if (ops == NULL || st == NULL || !st->hwsched_ctx_live) {
		return;
	}
	st->hwsched_ctx_live = false;
	if (wait_hw && !st->hfi_broken && !st->hfi_gpu_fault_seen &&
	    st->hfi_block_idx < st->gmu_block_count && st->gmu_blocks[st->hfi_block_idx].host_va != 0u) {
		uint32_t unreg_ts = (st->hwsched_retired_ts >= st->hwsched_last_ts) ?
		    st->hwsched_last_ts : 0u;
		uint32_t unreg_cmd[3] = { 0u, VENICE_HWSCHED_CTXT_ID, unreg_ts };
		uint32_t unreg_err = UINT32_MAX;
		bool unreg_ok = venice_hfi_send_and_ack(ops, st, VENICE_HFI_MSG_CONTEXT_UNREGISTER,
		    unreg_cmd, 3u, &unreg_err);
		char buf[128];
		(void)snprintf(buf, sizeof(buf),
		    "VENICE-ADRENO: v86_unreg cid=%u ts=%u ack=%u err=0x%x\n",
		    VENICE_HWSCHED_CTXT_ID, unreg_ts, unreg_ok ? 1u : 0u, unreg_err);
		venice_adreno_emit_line(ops, buf);
	}
}

#endif /* VENICE_HWSCHED_SUBMIT_V70_H */
