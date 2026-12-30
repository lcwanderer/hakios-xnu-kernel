// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_HFI_POLICY_H
#define VENICE_HFI_POLICY_H

/* Qualcomm adreno_hfi.h and local msm_kgsl.ko hfi_memkind_strings.
 * Only the normal RAM provider exists. Privileged S1 permissions are
 * not secure memory, and the secure bit can never be emulated by AP. */
#define VENICE_HFI_GFX_ACCESS       (1u << 0)
#define VENICE_HFI_GFX_PRIV         (1u << 1)
#define VENICE_HFI_GFX_WRITE        (1u << 2)
#define VENICE_HFI_GMU_ACCESS       (1u << 3)
#define VENICE_HFI_GMU_PRIV         (1u << 4)
#define VENICE_HFI_GMU_WRITE        (1u << 5)
#define VENICE_HFI_GMU_BUFFERABLE   (1u << 6)
#define VENICE_HFI_GMU_CACHEABLE    (1u << 7)
#define VENICE_HFI_HOST_ACCESS      (1u << 8)
#define VENICE_HFI_HOST_INIT        (1u << 9)
#define VENICE_HFI_GFX_SECURE       (1u << 12)
#define VENICE_HFI_NORMAL_FLAGS     (VENICE_HFI_GFX_ACCESS | VENICE_HFI_GFX_PRIV | VENICE_HFI_GFX_WRITE | \
    VENICE_HFI_GMU_ACCESS | VENICE_HFI_GMU_PRIV | VENICE_HFI_GMU_WRITE | VENICE_HFI_GMU_BUFFERABLE | \
    VENICE_HFI_GMU_CACHEABLE | VENICE_HFI_HOST_ACCESS | VENICE_HFI_HOST_INIT)
#define VENICE_HFI_CSW_PRIV_SECURE  5u
#define VENICE_HFI_AP_UNPRIV        (1ULL << 6)
#define VENICE_HFI_AP_RDONLY        (1ULL << 7)

static inline uint64_t
venice_hfi_alignment(uint32_t shift)
{
	/* The request has already passed the per-domain shift bounds. */
	return 1ull << (shift > 16u ? shift : 16u);
}

static inline const char *
venice_hfi_ordinary_policy(uint32_t kind, uint32_t flags, uint32_t bytes, uint32_t align)
{
	if ((flags & VENICE_HFI_GFX_SECURE) || kind == VENICE_HFI_CSW_PRIV_SECURE)
		return "protected_unavailable";
	if (flags & ~VENICE_HFI_NORMAL_FLAGS) return "unknown_flags";
	if (kind >= 30u) return "unknown_kind";
	/* MMIO, LPAC, external memstore and HW fence resources have separate
	 * providers. Do not fabricate these with an anonymous allocation.
	 * Exception: kind 19 (0x13) with GMU_ACCESS and without GFX_ACCESS is
	 * ordinary GMU RAM (e.g. flags=0x178, size=0x3c0000) per msm_kgsl.ko:0x71c2c..0x71c4c. */
	if (kind == 19u) {
		if ((flags & VENICE_HFI_GFX_ACCESS) || !(flags & VENICE_HFI_GMU_ACCESS))
			return "special_provider";
	} else if ((kind >= 11u && kind <= 13u) || (kind >= 20u && kind <= 23u) || kind == 26u) {
		return "special_provider";
	}
	if (!(flags & (VENICE_HFI_GFX_ACCESS | VENICE_HFI_GMU_ACCESS))) return "missing_access";
	if (!(flags & VENICE_HFI_GFX_ACCESS) && (flags & (VENICE_HFI_GFX_PRIV | VENICE_HFI_GFX_WRITE)))
		return "gfx_flags";
	if (!(flags & VENICE_HFI_GMU_ACCESS) && (flags & (VENICE_HFI_GMU_PRIV | VENICE_HFI_GMU_WRITE |
	    VENICE_HFI_GMU_BUFFERABLE | VENICE_HFI_GMU_CACHEABLE))) return "gmu_flags";
	if ((flags & VENICE_HFI_GMU_CACHEABLE) && (flags & VENICE_HFI_GMU_BUFFERABLE))
		return "cache_conflict";
	if (!bytes || bytes > 0x04000000u) return "size";
	if ((align >> 16) || (align & 255u) >= 24u || (align >> 8) >= 24u) return "alignment";
	return NULL;
}

static inline uint64_t
venice_hfi_pte(uint32_t flags, bool gmu, uint64_t base)
{
	uint32_t priv = gmu ? VENICE_HFI_GMU_PRIV : VENICE_HFI_GFX_PRIV;
	uint32_t write = gmu ? VENICE_HFI_GMU_WRITE : VENICE_HFI_GFX_WRITE;
	return base | ((flags & priv) ? 0ull : VENICE_HFI_AP_UNPRIV) |
	    ((flags & write) ? 0ull : VENICE_HFI_AP_RDONLY);
}

static inline bool
venice_hfi_refuse(const struct venice_adreno_probe_ops *ops, struct venice_adreno_state *st,
    const char *reason, uint32_t kind)
{
	st->hfi_broken = true;
	char msg[128];
	(void)snprintf(msg, sizeof(msg), "VENICE-ADRENO: hfi_alloc_denied reason=%s type=%u ack=0\n", reason, kind);
	venice_adreno_emit_line(ops, msg);
	return false;
}

/* Like the warmboot allocations, stay in the verified gap above the
 * cache firmware and below RB0. This is a GMU VMA choice, not a WB PTE.
 * Track existing ranges by their owners, never by probing device memory. */
static inline uint64_t
venice_hfi_cache_top(const struct venice_adreno_state *st)
{
	uint64_t top = VENICE_CORE_AQE_VA + VENICE_CORE_MAX_UCODE_BYTES;
	for (uint32_t i = 0; i < st->gmu_block_count; i++) {
		const struct venice_gmu_block *b = &st->gmu_blocks[i];
		uint64_t end = (uint64_t)b->gmu_va + b->size;
		if (b->gmu_va < VENICE_WB_CACHE_LIMIT && end > top) top = end;
	}
	for (uint32_t i = 0; i < st->hfi_mem_alloc_count; i++) {
		const struct venice_hfi_mem_alloc *a = &st->hfi_mem_allocs[i];
		uint64_t end = (uint64_t)a->gmu_va + a->size;
		if (a->valid && a->gmu_va && a->gmu_va < VENICE_WB_CACHE_LIMIT && end > top) top = end;
	}
	return top;
}

static inline bool
venice_hfi_entry_matches(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st,
    const struct venice_hfi_mem_alloc *a, uint32_t flags, uint32_t size, uint32_t align, uint32_t ver,
    uint64_t gpu_pte, uint64_t gmu_pte)
{
	if (!a->valid || !a->host_va || !ops->kvtophys || a->flags != flags ||
	    a->request_bytes != size || a->align != align || a->version != ver ||
	    a->size != ((size + 4095u) & ~4095u) ||
	    a->host_va > UINTPTR_MAX - a->size ||
	    (a->gpu_va & (venice_hfi_alignment(align >> 8) - 1u)) ||
	    (a->gmu_va & (venice_hfi_alignment(align & 255u) - 1u)) ||
	    !!a->gpu_va != !!(flags & VENICE_HFI_GFX_ACCESS) ||
	    !!a->gmu_va != !!(flags & VENICE_HFI_GMU_ACCESS)) return false;
	uint64_t low = (flags & VENICE_HFI_GMU_CACHEABLE) ?
	    VENICE_CORE_AQE_VA + VENICE_CORE_MAX_UCODE_BYTES : VENICE_GMU_DYN_VA_BASE;
	uint64_t high = (flags & VENICE_HFI_GMU_CACHEABLE) ? VENICE_CORE_RB_VA : VENICE_GMU_DYN_VA_LIMIT;
	if ((a->gmu_va && (a->gmu_va < low || (uint64_t)a->gmu_va + a->size > high)) ||
	    (a->gpu_va && (a->gpu_va < VENICE_CORE_DYN_VA_BASE || a->gpu_va > VENICE_CORE_DYN_VA_LIMIT - a->size)))
		return false;
	for (uint32_t off = 0; off < a->size; off += 4096u) {
		uint64_t pa = ops->kvtophys(ops->ctx, a->host_va + off);
		if (!pa || (pa & ~VENICE_PTE_ADDR_MASK)) return false;
		if ((a->gpu_va && venice_smmu_lookup_pte(&st->core_smmu, a->gpu_va + off) !=
		    (pa | gpu_pte | VENICE_PTE_PAGE)) ||
		    (a->gmu_va && venice_smmu_lookup_pte(&st->gmu_smmu, a->gmu_va + off) !=
		    (pa | gmu_pte | VENICE_PTE_PAGE))) return false;
	}
	return true;
}
#endif
