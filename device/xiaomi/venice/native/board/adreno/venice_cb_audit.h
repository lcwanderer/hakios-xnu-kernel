// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Step 17, driver-owned memory only. No register or device access.
 * The digest covers the bytes copied to the SQE/AQE allocations, excluding
 * the four-byte file prefix and the padding of the final 4 KiB page. */
#ifndef VENICE_CB_AUDIT_H
#define VENICE_CB_AUDIT_H

#if defined(KERNEL)
#include <libkern/crypto/sha2.h>
#elif defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#else
#include <openssl/sha.h>
#endif

#define VENICE_AUDIT_SQE_BYTES 138768u
#define VENICE_AUDIT_AQE_BYTES 54140u
#define VENICE_AUDIT_PAGE 4096u

static __attribute__((noinline)) bool
venice_audit_digest(uintptr_t addr, uint32_t size, const uint8_t expected[32])
{
	uint8_t digest[32];
#if defined(KERNEL)
	SHA256_CTX ctx;
	SHA256_Init(&ctx);
	SHA256_Update(&ctx, (const void *)addr, size);
	SHA256_Final(digest, &ctx);
#elif defined(__APPLE__)
	if (!CC_SHA256((const void *)addr, size, digest)) return false;
#else
	if (!SHA256((const void *)addr, size, digest)) return false;
#endif
	return memcmp(digest, expected, sizeof(digest)) == 0;
}

static __attribute__((noinline)) bool
venice_audit_ucode(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st,
    bool aqe)
{
	static const uint8_t sqe_hash[32] = {
		0x1e,0x1a,0x2b,0xa4,0xe7,0x97,0x3f,0x78,0x85,0x0f,0x8e,0xee,0x29,0x25,0xda,0xca,
		0xc4,0x44,0x7b,0xb0,0x7f,0xfa,0x99,0xa4,0x91,0x6a,0xf2,0x9a,0x30,0xfd,0x96,0x17
	};
	static const uint8_t aqe_hash[32] = {
		0x66,0xc5,0x89,0x07,0xf7,0x5c,0xe9,0x3a,0xc0,0x95,0xd2,0x9f,0x8d,0xce,0x8c,0xee,
		0x5a,0xfc,0x58,0x47,0x1d,0x45,0x8b,0x99,0xcf,0x28,0xbc,0x1f,0xe0,0x56,0xf0,0x71
	};
	uintptr_t addr = aqe ? st->aqe_va : st->sqe_va;
	uint32_t size = aqe ? st->aqe_size : st->sqe_size;
	uint32_t expected = aqe ? VENICE_AUDIT_AQE_BYTES : VENICE_AUDIT_SQE_BYTES;
	if (!addr || size != expected || (aqe ? st->aqe_alloc_size : st->sqe_alloc_size) !=
	    ((expected + 4095u) & ~4095u)) return false;
	uint32_t head[2];
	memcpy(head, (const void *)addr, sizeof(head));
	bool match = head[0] == (aqe ? 0x01520035u : 0x01520115u) &&
	    head[1] == (aqe ? 0x010034dfu : 0x01008784u);
	bool hash = venice_audit_digest(addr, size, aqe ? aqe_hash : sqe_hash);
	char line[136];
	(void)snprintf(line, sizeof(line),
	    "VENICE-ADRENO: step=17 audit fw=%s bytes=%u head2_match=%u sha256_match=%u\n",
	    aqe ? "aqe" : "sqe", size, match ? 1u : 0u, hash ? 1u : 0u);
	venice_adreno_emit_line(ops, line);
	return match && hash;
}

/* Addresses are never dereferenced from a descriptor. Follow each table
 * only through the corresponding driver-owned registry. */
static inline const char *
venice_audit_leaf(const struct venice_adreno_probe_ops *ops, const struct venice_smmu_space *sp,
    uint64_t va, uint64_t pa, uint64_t attrs)
{
	if (!va || va >> 39 || (va & 4095u)) return "iova";
	uintptr_t table = sp->tables[0].host_va;
	uint64_t expected = sp->tables[0].phys;
	for (unsigned shift = 30u;; shift -= 9u) {
		if (!table || !expected || (expected & ~VENICE_PTE_ADDR_MASK) ||
		    ops->kvtophys(ops->ctx, table) != expected) return "table_owner";
		uint64_t entry = ((const uint64_t *)table)[(va >> shift) & 511u];
		if ((entry & 3u) != 3u) return "missing_page";
		if (shift == 12u) {
			if ((entry & VENICE_PTE_ADDR_MASK) != pa) return "physical";
			if ((entry & ~VENICE_PTE_ADDR_MASK) != (attrs | VENICE_PTE_PAGE)) return "attributes";
			return NULL;
		}
		if ((entry & ~VENICE_PTE_ADDR_MASK) != VENICE_PTE_TABLE) return "table_flags";
		expected = entry & VENICE_PTE_ADDR_MASK;
		table = venice_smmu_find_table(sp, expected);
	}
}

/* One entry per distinct 4 KiB backing page. A dual-mapped ring is
 * counted once and must resolve to that page in both CB0 and CB1. */
struct venice_audit_pages {
	uint64_t seen[96];
	uint32_t count, cb0, cb1;
};

static __attribute__((noinline)) const char *
venice_audit_region_attrs(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st,
    struct venice_audit_pages *pages, uintptr_t host, uint32_t length, uint64_t gpu, uint64_t gmu, uint64_t gpu_attrs, uint64_t gmu_attrs)
{
	if (!host || !length || (length & 4095u) || host > UINTPTR_MAX - length ||
	    (!gpu && !gmu) || gpu > (1ULL << 39) - length || gmu > (1ULL << 32) - length)
		return "range";
	for (uint32_t off = 0u; off < length; off += VENICE_AUDIT_PAGE) {
		if (pages->count >= sizeof(pages->seen) / sizeof(pages->seen[0])) return "capacity";
		uint64_t pa = ops->kvtophys(ops->ctx, host + off);
		if (!pa || (pa & ~VENICE_PTE_ADDR_MASK)) return "backing";
		/* XNU's host page can contain several independent 4 KiB PTEs. */
		if (ops->kvtophys(ops->ctx, host + off + 4095u) != pa + 4095u) return "page_end";
		for (uint32_t i = 0u; i < pages->count; ++i)
			if (pages->seen[i] == pa) return "backing_overlap";
		if (venice_smmu_find_table(&st->core_smmu, pa) || venice_smmu_find_table(&st->gmu_smmu, pa))
			return "table_overlap";
		pages->seen[pages->count++] = pa;
		if (gpu) {
			const char *err = venice_audit_leaf(ops, &st->core_smmu, gpu + off, pa, gpu_attrs);
			if (err) return err;
			pages->cb0++;
		}
		if (gmu) {
			const char *err = venice_audit_leaf(ops, &st->gmu_smmu, gmu + off, pa, gmu_attrs);
			if (err) return err;
			pages->cb1++;
		}
	}
	return NULL;
}

static inline const char *
venice_audit_region(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st,
    struct venice_audit_pages *pages, uintptr_t host, uint32_t length, uint64_t gpu, uint64_t gmu)
{
	uint64_t attrs = (st->feature_flags & VENICE_ADRENO_F_SMMU_WB) ?
	    VENICE_PTE_CORE_WB : VENICE_PTE_GMU;
	return venice_audit_region_attrs(ops, st, pages, host, length, gpu, gmu, attrs, VENICE_PTE_GMU);
}

static __attribute__((noinline)) bool
venice_step17_audit(const struct venice_adreno_probe_ops *ops, const struct venice_adreno_state *st)
{
	struct venice_audit_pages pages = {0};
	const char *item = "state", *err = "invalid";
	char line[200];
	venice_adreno_emit_line(ops, "VENICE-ADRENO: step=17 audit scope=driver_cb0_cb1 lpac=unmapped sid1_context=absent\n");
	if (!ops->kvtophys || !st || !st->gmu_space_is_on || st->core_space_is_on ||
	    !st->core_smmu.table_count || !st->gmu_smmu.table_count ||
	    st->core_smmu.table_count > VENICE_MAX_SMMU_TABLES || st->gmu_smmu.table_count > VENICE_MAX_SMMU_TABLES ||
	    st->hfi_mem_alloc_count > VENICE_MAX_HFI_MEM_ALLOCS || st->gmu_block_count > VENICE_MAX_GMU_BLOCKS ||
	    (st->feature_flags & VENICE_ADRENO_F_SMMU_WB) || (VENICE_SMMU_MAIR0_VAL & 0xffu) != 0x44u) goto bad;

#define AUDIT_REGION(NAME, HOST, LEN, GPU, GMU) do { \
	item = (NAME); \
	err = venice_audit_region(ops, st, &pages, (HOST), (LEN), (GPU), (GMU)); \
	if (err) goto bad; \
} while (0)
	item = "ucode";
	err = "length";
	if (st->sqe_size != VENICE_AUDIT_SQE_BYTES || st->sqe_alloc_size != 34u * VENICE_AUDIT_PAGE ||
	    st->aqe_size != VENICE_AUDIT_AQE_BYTES || st->aqe_alloc_size != 14u * VENICE_AUDIT_PAGE) goto bad;
	AUDIT_REGION("sqe", st->sqe_va, st->sqe_alloc_size, VENICE_CORE_SQE_VA, 0u);
	AUDIT_REGION("aqe", st->aqe_va, st->aqe_alloc_size, VENICE_CORE_AQE_VA, 0u);
	bool sqe_ok = venice_audit_ucode(ops, st, false);
	bool aqe_ok = venice_audit_ucode(ops, st, true);
	if (!sqe_ok || !aqe_ok) {
		item = !sqe_ok ? "sqe" : "aqe";
		err = "content";
		goto bad;
	}

	item = "cp";
	err = "length";
	if (st->pwrup_alloc_size != VENICE_AUDIT_PAGE || st->scratch_alloc_size != VENICE_AUDIT_PAGE) goto bad;
	AUDIT_REGION("cp_list", st->pwrup_va, st->pwrup_alloc_size, VENICE_CORE_PWRUP_PAGE_VA, 0u);
	AUDIT_REGION("cp_scratch", st->scratch_va, st->scratch_alloc_size, VENICE_CORE_SCRATCH_VA, 0u);

	const struct {
		uint32_t idx, size, va;
	} gmu_regions[] = {
		{st->warmboot_idx[0], VENICE_WB_GMU_SIZE, 0x334000u},
		{st->warmboot_idx[1], VENICE_WB_GPU_SIZE, 0x336000u},
		{st->hfi_block_idx, VENICE_GMU_HFI_SIZE, VENICE_GMU_HFI_VA},
		{st->vrb_block_idx, VENICE_GMU_VRB_SIZE, VENICE_GMU_VRB_VA},
	};
	for (unsigned i = 0u; i < sizeof(gmu_regions)/sizeof(gmu_regions[0]); ++i) {
		item = "gmu_buffer";
		err = "descriptor";
		if (gmu_regions[i].idx >= st->gmu_block_count) goto bad;
		const struct venice_gmu_block *b = &st->gmu_blocks[gmu_regions[i].idx];
		if (b->size != gmu_regions[i].size || b->gmu_va != gmu_regions[i].va) goto bad;
		AUDIT_REGION("gmu_buffer", b->host_va, b->size, 0u, b->gmu_va);
	}

	/* R684: LPAC is not advertised. Require exactly four 32 KiB
	 * rings (IDs 26..29), with a shared physical backing per pair. */
	uint32_t rings = 0u;
	for (uint32_t i = 0u; i < st->hfi_mem_alloc_count; ++i) {
		const struct venice_hfi_mem_alloc *a = &st->hfi_mem_allocs[i];
		if (!a->valid || a->mem_type != 1u) continue;
		item = "ring";
		err = "descriptor";
		if (a->id < 26u || a->id > 29u || a->size != VENICE_CORE_RB_SIZE || a->flags != 0x33bu)
			goto bad;
		uint32_t r = a->id - 26u;
		if ((rings & (1u << r)) || a->gpu_va != 0x10030000ULL + (r << 16) ||
		    a->gmu_va != 0x60140000u + (r << 16)) goto bad;
		rings |= 1u << r;
		/* The initial cacheable scratch uses VMA 1. The first ring is
		 * therefore one 64 KiB slot earlier in the noncached window.
		 * GFX reads this ring, GMU can both read and write it. */
		err = venice_audit_region_attrs(ops, st, &pages, a->host_va, a->size,
		    a->gpu_va, a->gmu_va, VENICE_PTE_GMU | VENICE_HFI_AP_RDONLY, VENICE_PTE_GMU);
		if (err) goto bad;
	}
#undef AUDIT_REGION
	if (rings != 0xfu) {
		item = "ring";
		err = "missing";
		goto bad;
	}
	(void)snprintf(line, sizeof(line),
	    "VENICE-ADRENO: step=17 audit map=ok rings=4 cb0_pages=%u cb1_pages=%u unique=%u iova=match ends=match overlap=none attrs=nc_outer\n",
	    pages.cb0, pages.cb1, pages.count);
	venice_adreno_emit_line(ops, line);
	return true;
bad:
	(void)snprintf(line, sizeof(line),
	    "VENICE-ADRENO: step=17 audit map=fail item=%s reason=%s\n", item, err);
	venice_adreno_emit_line(ops, line);
	return false;
}
#endif
