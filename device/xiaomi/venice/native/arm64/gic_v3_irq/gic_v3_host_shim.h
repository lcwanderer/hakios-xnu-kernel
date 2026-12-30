/* SPDX-License-Identifier: APSL-2.0 */
#ifndef GIC_V3_HOST_SHIM_H
#define GIC_V3_HOST_SHIM_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

#define GENERIC_GIC_V3_IRQ 1
#define MAX_CPUS 8
#define TRUE 1
#define FALSE 0
#define LCK_GRP_NULL NULL
#define ISB_SY 0
#define DSB_SY 0
#ifndef __unused
#define __unused __attribute__((unused))
#endif

typedef int kern_return_t;
typedef uintptr_t vm_offset_t;
typedef size_t vm_size_t;
typedef void *DTEntry;
typedef bool boolean_t;

#define kSuccess 0
#define KERN_SUCCESS 0
#define KERN_INVALID_ARGUMENT 4
#define KERN_FAILURE 5
#define KERN_RESOURCE_SHORTAGE 6
#define KERN_NAME_EXISTS 26
#define KERN_NOT_SUPPORTED 46

#define decl_simple_lock_data(class, name) class int name
#define simple_lock_init(l, flags) (*(l) = 0)
#define simple_lock(l, grp) (*(l) = 1)
#define simple_unlock(l) (*(l) = 0)

#define os_atomic_load(p, ord) atomic_load_explicit((_Atomic __typeof__(*(p)) *)(p), memory_order_##ord)
#define os_atomic_store(p, v, ord) atomic_store_explicit((_Atomic __typeof__(*(p)) *)(p), (v), memory_order_##ord)
#define os_atomic_inc(p, ord) atomic_fetch_add_explicit((_Atomic __typeof__(*(p)) *)(p), 1, memory_order_##ord)
#define os_atomic_dec(p, ord) atomic_fetch_sub_explicit((_Atomic __typeof__(*(p)) *)(p), 1, memory_order_##ord)

struct fake_cpu_data {
	int cpu_decrementer;
};

static inline struct fake_cpu_data *getCpuDatap(void)
{
	static struct fake_cpu_data d;
	return &d;
}

extern int gic_host_cpu_number;
extern uint64_t gic_host_mpidr;
extern uint64_t gic_host_iar_queue[64];
extern unsigned gic_host_iar_head, gic_host_iar_tail;
extern uint64_t gic_host_eoi_log[64];
extern unsigned gic_host_eoi_count;
extern int gic_host_espi_boot_arg;
extern bool gic_host_has_espi_boot_arg;
extern bool gic_host_ds_zero;
extern bool gic_host_block_enable;
extern unsigned gic_host_rwp_hang_count;
extern unsigned gic_host_writes;

extern uint32_t gic_host_mmio_rd32(vm_offset_t addr);
extern void gic_host_mmio_wr32(vm_offset_t addr, uint32_t value);
extern uint64_t gic_host_mmio_rd64(vm_offset_t addr);
extern void gic_host_mmio_wr64(vm_offset_t addr, uint64_t value);

static inline int cpu_number(void) { return gic_host_cpu_number; }
static inline int ml_get_cpu_count(void) { return 8; }
static inline void cpu_signal_handler(void) {}
static inline void psci_smp_stop_here(void) {}
static inline void rtclock_intr(int is_tick) { (void)is_tick; }
static inline uint64_t pe_arm_get_soc_base_phys(void) { return 0x00100000ull; }
extern vm_offset_t ml_io_map(uint64_t phys, vm_size_t size);
extern void ml_install_interrupt_handler(void *nub, int source, void *target,
    void (*handler)(void *, void *, void *, int), void *refCon);
extern int SecureDTLookupEntry(const DTEntry e, const char *path, DTEntry *found);
extern int SecureDTGetProperty(const DTEntry e, const char *name, void const **val, unsigned int *size);
extern boolean_t PE_parse_boot_argn(const char *arg, void *ptr, int max_len);

static inline void gic_host_kprintf(const char *fmt, ...) { (void)fmt; }
#define kprintf gic_host_kprintf
#define panic(...) do { fprintf(stderr, "PANIC: " __VA_ARGS__); fprintf(stderr, "\n"); abort(); } while (0)

static inline uint64_t gic_host_rsr64(const char *reg)
{
	if (strcmp(reg, "MPIDR_EL1") == 0) {
		return gic_host_mpidr;
	}
	if (strcmp(reg, "ICC_IAR1_EL1") == 0) {
		if (gic_host_iar_head < gic_host_iar_tail) {
			return gic_host_iar_queue[gic_host_iar_head++];
		}
		return 1023u;
	}
	return 0;
}

static inline void gic_host_wsr64(const char *reg, uint64_t val)
{
	if (strcmp(reg, "ICC_EOIR1_EL1") == 0 && gic_host_eoi_count < 64) {
		gic_host_eoi_log[gic_host_eoi_count++] = val;
	}
}

#define __builtin_arm_rsr64(r) gic_host_rsr64(r)
#define __builtin_arm_wsr64(r, v) gic_host_wsr64((r), (v))
#define __builtin_arm_isb(x) do { (void)(x); } while (0)
#define __builtin_arm_dsb(x) do { (void)(x); } while (0)

#endif
