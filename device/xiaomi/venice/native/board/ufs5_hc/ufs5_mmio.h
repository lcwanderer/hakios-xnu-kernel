// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Portable MMIO, exact hypervisor-safe 32-bit ldr/str, and cache maintenance
 * helpers for both arm64e XNU kernel and C11 host simulation.
 */
#ifndef HAKIOS_UFS5_MMIO_H
#define HAKIOS_UFS5_MMIO_H

#include <stddef.h>
#include <stdint.h>

#if defined(UFS5_HOST_TEST)

extern uint32_t ufs5_host_mmio_rd32(uint64_t phys_addr);
extern void ufs5_host_mmio_wr32(uint64_t phys_addr, uint32_t value);
extern void ufs5_host_cache_clean(void *addr, size_t len);
extern void ufs5_host_cache_flush(void *addr, size_t len);
extern void ufs5_host_udelay(uint32_t us);

static inline uint32_t
ufs5_mmio_rd32(uintptr_t base, uint64_t phys_base, uint32_t offset)
{
	(void)base;
	return ufs5_host_mmio_rd32(phys_base + offset);
}

static inline void
ufs5_mmio_wr32(uintptr_t base, uint64_t phys_base, uint32_t offset, uint32_t value)
{
	(void)base;
	ufs5_host_mmio_wr32(phys_base + offset, value);
}

static inline void
ufs5_barrier(void)
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static inline void
ufs5_cache_clean(void *addr, size_t len)
{
	ufs5_host_cache_clean(addr, len);
}

static inline void
ufs5_cache_flush(void *addr, size_t len)
{
	ufs5_host_cache_flush(addr, len);
}

static inline void
ufs5_udelay(uint32_t us)
{
	ufs5_host_udelay(us);
}

#elif defined(KERNEL)

#include <mach/mach_types.h>
#include <kern/clock.h>

extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);

/*
 * Single plain ldr/str of a general-purpose register (never str wzr).
 * Required for Qualcomm hypervisor-trapped SMMU accesses (qcom,qsmmu-v500)
 * and safe for device MMIO.
 */
static uint32_t __attribute__((noinline, unused))
ufs5_exact_rd32(uintptr_t addr)
{
	uint32_t value = 0;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (addr) : "memory");
	return value;
}

static void __attribute__((noinline, unused))
ufs5_exact_wr32(uintptr_t addr, uint32_t value)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (addr) : "memory");
}

static inline uint32_t
ufs5_mmio_rd32(uintptr_t base, uint64_t phys_base, uint32_t offset)
{
	(void)phys_base;
	return ufs5_exact_rd32(base + offset);
}

static inline void
ufs5_mmio_wr32(uintptr_t base, uint64_t phys_base, uint32_t offset, uint32_t value)
{
	(void)phys_base;
	__asm__ volatile ("dsb sy" ::: "memory");
	ufs5_exact_wr32(base + offset, value);
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline void
ufs5_barrier(void)
{
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline void
ufs5_cache_clean(void *addr, size_t len)
{
	FlushPoC_DcacheRegion((vm_offset_t)addr, len);
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline void
ufs5_cache_flush(void *addr, size_t len)
{
	FlushPoC_DcacheRegion((vm_offset_t)addr, len);
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline void
ufs5_udelay(uint32_t us)
{
	delay_for_interval(us, NSEC_PER_USEC);
}

#else
#error "Define either UFS5_HOST_TEST or KERNEL"
#endif

/*
 * DMA-memory accessors for ml_io_map_wcomb() windows (Device-GRE on arm64):
 * `dc zva` (bzero/memset) and unaligned / coalesced accesses (memcpy, memcmp,
 * crc32) FAULT there (R194: ESR=0x96000061 DFSC alignment fault).  All access
 * to DMA memory goes through these helpers: naturally aligned volatile
 * uint64_t bulk accesses plus volatile uint8_t head/tail accesses.  They
 * never call memset/memcpy/bzero and never emit `dc zva`.
 * The RAM side may be arbitrarily aligned (normal memory).
 */
static inline void
ufs5_dma_zero(void *dma, size_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dma;

	while (len > 0u && (((uintptr_t)d) & 7u) != 0u) {
		*d++ = 0u;
		len--;
	}
	while (len >= 8u) {
		*(volatile uint64_t *)(uintptr_t)d = 0u;
		d += 8;
		len -= 8u;
	}
	while (len > 0u) {
		*d++ = 0u;
		len--;
	}
}

static inline void
ufs5_dma_copy_to(void *dst_dma, const void *src_ram, size_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dst_dma;
	const uint8_t *s = (const uint8_t *)src_ram;

	while (len > 0u && (((uintptr_t)d) & 7u) != 0u) {
		*d++ = *s++;
		len--;
	}
	while (len >= 8u) {
		uint64_t v;

		__builtin_memcpy(&v, s, sizeof(v)); /* RAM source: inlined, fixed size */
		*(volatile uint64_t *)(uintptr_t)d = v;
		d += 8;
		s += 8;
		len -= 8u;
	}
	while (len > 0u) {
		*d++ = *s++;
		len--;
	}
}

static inline void
ufs5_dma_copy_from(void *dst_ram, const void *src_dma, size_t len)
{
	uint8_t *d = (uint8_t *)dst_ram;
	const volatile uint8_t *s = (const volatile uint8_t *)src_dma;

	while (len > 0u && (((uintptr_t)s) & 7u) != 0u) {
		*d++ = *s++;
		len--;
	}
	while (len >= 8u) {
		uint64_t v = *(const volatile uint64_t *)(uintptr_t)s;

		__builtin_memcpy(d, &v, sizeof(v)); /* RAM destination: inlined, fixed size */
		d += 8;
		s += 8;
		len -= 8u;
	}
	while (len > 0u) {
		*d++ = *s++;
		len--;
	}
}

#endif /* HAKIOS_UFS5_MMIO_H */
