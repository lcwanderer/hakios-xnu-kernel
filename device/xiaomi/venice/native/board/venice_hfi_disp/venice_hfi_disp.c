// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * venice_hfi_disp.c — SM8950 ("venice", Xiaomi 18 M261DB) Stage V7
 * Minimal HFI Warm-Attach Display Driver + Stage-3/4 IPCC Hardening,
 * Pre-Attach Brightness Latch, & Opt-In OLED Screen-Off / Light-Standby
 *
 * Stage V7 fixes (post-R993/R970-fail/R915/R916/R932 audit):
 *   1. Stage-4 (0x000d0006) & Stage-3 (0x000d0005) IPCC hardening: post-POWER settle,
 *      late duplicate 0x000d0005 drain, SWI readback verification, bounded doorbell
 *      re-ring with SMMU-fault fast-abort, 50 ms fail-teardown POWER_OFF wait,
 *      5-attempt backoff lazy-attach, and rich VENICE-DISP-ATTACH-FAIL telemetry.
 *   2. Pre-attach brightness latch: avoids -EBUSY (-16) spam in backlight.c when
 *      attach holds busy==1 and preserves backboardd's level for c=1.
 *   3. Opt-in OLED screen-off / light-standby (venice_disp_bl_off=1,
 *      venice_disp_standby=1, venice_disp_standby_pause_ka=1) + venice_hfi_disp_set_power().
 *
 * Stage D1af fixes (post-D1ae R532..R535 hardware + dcp.mbn/msm_drm.ko/DT audit):
 *   1. Replaced broken 0x00020017 COMMIT_SEQ_ID ({seq, 0}) with MDP_CORE_CLK (660 MHz):
 *      dcp.mbn 0xa00b0c10 -> commit_ctx->0x50..0x54 -> dcp_physdisp_apply_clk_bw_vote
 *      (0xa00f91fa -> clk_set_rate("disp_cc_mdss_mdp_clk")) + msm_drm.ko crtc_map[9].
 *      Keep 0x0002001A SCAN_SEQ_ID on every commit matching hfi_enc_kickoff (0x86fb4).
 *   2. Added opt-in venice_disp_idle_ctrl=4 (VENICE_DISP_IDLE_CTRL_C2_DISABLE):
 *      omits 0x0002001B on c=1 so CMD IRQs arm cleanly (ev_rx live), then sends
 *      0x0002001B {1,0} on c>=2 to latch idle_timer->0x4=-1 (K_FOREVER) past 52ms gaps.
 *   3. Drained stale HFI RX around DISPLAY_DISABLE (0x02000008), added disable_us &
 *      idle_ctrl_mode/clk telemetry in VENICE-DISP-COMMIT.
 *
 * Stage D1ae fixes (post-D1ad R490..R522 hardware & dcp.mbn/msm_drm.ko audit):
 *   1. Default opt_idle_ctrl=false (idle_ctrl_mode=0): R497 proved commit-time
 *      0x0002001B {1,0} sets idle_timer->0x04/-1 before c=1 CMD IRQs arm (ev_rx=0,
 *      10/10 200.5ms scan-start timeouts), while Linux msm_drm.ko only sends {0,0}.
 *      Opt-in venice_disp_idle_ctrl=1 sends 0x0200000F(2) strictly AFTER c=1; =2
 *      reproduces commit-time 0x0002001B {1,0}; =3 sends Linux {0,0}.
 *   2. Fixed 0x00020035 macro/handler: dcp.mbn 0xa00b0afe is CUSTOM_WD_TE {wd_te, fps},
 *      not autorefresh; R518 proved {1,0} fails _set_prop_display:2157. Make
 *      venice_disp_autorefresh_clr a safe no-op and add validated venice_disp_custom_wd_te.
 *   3. R522 (gap=65ms > 52ms DT idle timer) permanently wedged wr_ptr_irq_cb (ev_rx=4);
 *      widened props_stage to 256 words with bounds guards; added pre-commit &
 *      post-commit fb_snap capture in venice_hfi_disp_selftest().
 *
 * Stage D1j reverse-engineering fixes (post-R315/R316):
 *   1. Root-caused R316 DPU SSPP stuck scanout (panel full-width 1120px lit, yet
 *      DPU continued scanning UEFI PA 0xf8c60000 stride 4608 instead of 0xf9460000 stride 4480):
 *      - dcp_physdisp_commit (0xa00f87bc) derives mdp_ctx->0x194 from disp_req->0x1dc, and
 *        mdp_commit (0xa00fc486/0xa00fc86e) gates mdp_commit_layer_config (0xa00fd252 ->
 *        mdp_layer_commit 0xa00ff822 SSPP HW writes) and CTL_FLUSH on (0x194 & 0x01/0x81).
 *      - Added VENICE_HFI_PROP_DISPLAY_DIM_LAYERS (0x0002002d, 0B -> 0x1dc |= 0x2001) and
 *        VENICE_HFI_PROP_DISPLAY_RESOURCE_CFG (0x00020030, 20B -> 0x220=1, 0x1dc |= 0x8000)
 *        per msm_drm.ko hfi_crtc_add_hfi_cmds (0x83594..0x83638), 48B (12-dword)
 *        LAYER_SRC_ADDR + full base layer props (MULTIRECT/CACHE/SECURITY/EXCLUDE_RECT)
 *        per hfi_plane_atomic_update (0x8dadc), and VENICE_HFI_TX_RESP_REQ on SET_PROPERTY.
 *   2. Safe defaults & teardown:
 *      - Default to cont_splash=0 + bl=2048 whenever venice_disp_enable=1 or
 *        venice_disp_live=1 is active (explicitly overridable).
 *      - Keep venice_disp_disable_mode=0 default to avoid R316 dm=2 teardown reset.
 */

#include "venice_hfi_disp.h"
#include "venice_boot_window.h"
#include "m261db_dsi_on_cmd.h"

#if defined(VENICE_HFI_HOST_TEST)

#include <stdio.h>

#define VENICE_EIO       5
#define VENICE_ENOMEM    12
#define VENICE_EACCES    13
#define VENICE_EBUSY     16
#define VENICE_ENODEV    19
#define VENICE_EINVAL    22
#define VENICE_ETIMEDOUT 60

static inline uint32_t
venice_mmio_rd32(uintptr_t base, uint64_t phys_base, uint32_t offset)
{
	(void)base;
	return venice_host_mmio_rd32(phys_base + offset);
}

static inline void
venice_mmio_wr32(uintptr_t base, uint64_t phys_base, uint32_t offset, uint32_t value)
{
	(void)base;
	venice_host_mmio_wr32(phys_base + offset, value);
}

static inline void
venice_barrier(void)
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static inline void
venice_cache_clean(void *addr, size_t len)
{
	venice_host_cache_clean(addr, len);
}

static inline uint64_t
venice_now_us(void)
{
	return venice_host_now_us();
}

static inline void
venice_udelay(uint32_t us)
{
	venice_host_udelay(us);
}

static inline uintptr_t
venice_map_mmio(uint64_t phys_addr, size_t size)
{
	(void)size;
	return (uintptr_t)phys_addr;
}

static inline void *
venice_map_wcomb(uint64_t phys_addr, size_t size)
{
	return venice_host_map_wcomb(phys_addr, size);
}

static inline void *
venice_alloc_hlos(size_t size, uint64_t *out_pa)
{
	return venice_host_alloc_hlos(size, out_pa);
}

static inline void *
venice_alloc_contig_hlos(size_t size, uint64_t *out_pa)
{
	return venice_host_alloc_hlos(size, out_pa);
}

static inline void
venice_free_hlos(void *va, size_t size)
{
	venice_host_free_hlos(va, size);
}

static inline uint64_t
venice_kvtophys(const void *va)
{
	return venice_host_kvtophys(va);
}

static inline bool
venice_get_boot_arg_u32(const char *name, uint32_t *out_val)
{
	return venice_host_boot_arg_u32(name, out_val);
}

static inline uint32_t
venice_disp_desktop_u32(const char *name, uint32_t desktop_val)
{
	uint32_t d = 0u;
	uint32_t v = (venice_get_boot_arg_u32("venice_desktop", &d) && d != 0u) ? desktop_val : 0u;
	(void)venice_get_boot_arg_u32(name, &v);
	return v;
}

static void venice_log_str(const char *line);

static void
venice_query_boot_video(uint64_t *out_ba_pa, uint32_t *out_ba_w, uint32_t *out_ba_h,
                        uint32_t *out_ba_stride, uint32_t *out_ba_disp,
                        uint64_t *out_vc_pa, uint32_t *out_vc_w, uint32_t *out_vc_h,
                        uint32_t *out_vc_stride, uint32_t *out_vc_disp)
{
	uint32_t v = 0u;
	*out_ba_pa     = venice_get_boot_arg_u32("venice_host_ba_fb_pa", &v) ? (uint64_t)v : 0u;
	*out_ba_w      = venice_get_boot_arg_u32("venice_host_ba_w", &v) ? v : 0u;
	*out_ba_h      = venice_get_boot_arg_u32("venice_host_ba_h", &v) ? v : 0u;
	*out_ba_stride = venice_get_boot_arg_u32("venice_host_ba_stride", &v) ? v : 0u;
	*out_ba_disp   = venice_get_boot_arg_u32("venice_host_ba_disp", &v) ? v : 0u;

	*out_vc_pa     = venice_get_boot_arg_u32("venice_host_vc_fb_pa", &v) ? (uint64_t)v : 0u;
	*out_vc_w      = venice_get_boot_arg_u32("venice_host_vc_w", &v) ? v : 0u;
	*out_vc_h      = venice_get_boot_arg_u32("venice_host_vc_h", &v) ? v : 0u;
	*out_vc_stride = venice_get_boot_arg_u32("venice_host_vc_stride", &v) ? v : 0u;
	*out_vc_disp   = venice_get_boot_arg_u32("venice_host_vc_disp", &v) ? v : 0u;
}

static void venice_log_str(const char *line);
#elif defined(KERNEL)

#include <kern/thread_call.h>
#include <mach/mach_types.h>
#include <pexpert/arm64/boot.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>

#define VENICE_EIO       EIO
#define VENICE_ENOMEM    ENOMEM
#define VENICE_EACCES    EACCES
#define VENICE_EBUSY     EBUSY
#define VENICE_ENODEV    ENODEV
#define VENICE_EINVAL    EINVAL
#define VENICE_ETIMEDOUT ETIMEDOUT

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_wcomb(vm_offset_t phys_addr, vm_size_t size);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
extern void loader_log_line(const char *line);
extern uint64_t kvtophys(vm_offset_t va);
extern void IOSleep(unsigned int milliseconds);
extern boolean_t ml_get_interrupts_enabled(void);

/*
 * Exact single GPR ldr/str (never str wzr) for Qualcomm QSMMU-v500
 * hypervisor-trapped accesses and general MMIO.
 */
static uint32_t __attribute__((noinline))
venice_exact_rd32(uintptr_t addr)
{
	uint32_t value = 0u;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (addr) : "memory");
	return value;
}

static void __attribute__((noinline))
venice_exact_wr32(uintptr_t addr, uint32_t value)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (addr) : "memory");
}

static inline uint32_t
venice_mmio_rd32(uintptr_t base, uint64_t phys_base, uint32_t offset)
{
	(void)phys_base;
	return venice_exact_rd32(base + (uintptr_t)offset);
}

static inline void
venice_mmio_wr32(uintptr_t base, uint64_t phys_base, uint32_t offset, uint32_t value)
{
	(void)phys_base;
	__asm__ volatile ("dsb sy" ::: "memory");
	venice_exact_wr32(base + (uintptr_t)offset, value);
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline void
venice_barrier(void)
{
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline void
venice_cache_clean(void *addr, size_t len)
{
	FlushPoC_DcacheRegion((vm_offset_t)addr, len);
	__asm__ volatile ("dsb sy" ::: "memory");
}

static uint64_t
venice_cntfrq_hz(void)
{
	uint64_t frq = 0u;

	__asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (frq));
	return (frq != 0u) ? frq : UINT64_C(19200000);
}

static uint64_t
venice_now_us(void)
{
	uint64_t cnt = 0u;
	uint64_t frq = venice_cntfrq_hz();

	__asm__ volatile ("isb\n\tmrs %0, cntvct_el0" : "=r" (cnt) :: "memory");
	uint64_t sec = cnt / frq;
	uint64_t rem = cnt % frq;
	return sec * UINT64_C(1000000) + (rem * UINT64_C(1000000)) / frq;
}

static void
venice_udelay(uint32_t us)
{
	if (us == 0u) {
		return;
	}
	uint64_t frq = venice_cntfrq_hz();
	uint64_t ticks = ((uint64_t)us * frq + UINT64_C(999999)) / UINT64_C(1000000);
	if (ticks == 0u) {
		ticks = 1u;
	}
	uint64_t start = 0u;
	uint64_t cur = 0u;
	__asm__ volatile ("isb\n\tmrs %0, cntvct_el0" : "=r" (start) :: "memory");
	do {
		__asm__ volatile ("yield\n\tmrs %0, cntvct_el0" : "=r" (cur) :: "memory");
	} while ((cur - start) < ticks);
}

static inline uintptr_t
venice_map_mmio(uint64_t phys_addr, size_t size)
{
	return (uintptr_t)ml_io_map((vm_offset_t)phys_addr, (vm_size_t)size);
}

static inline void *
venice_map_wcomb(uint64_t phys_addr, size_t size)
{
	return (void *)ml_io_map_wcomb((vm_offset_t)phys_addr, (vm_size_t)size);
}

static void *
venice_alloc_hlos(size_t size, uint64_t *out_pa)
{
	vm_offset_t va = 0u;
	kern_return_t kr = kmem_alloc(kernel_map, &va, (vm_size_t)size,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT);
	if (kr != KERN_SUCCESS || va == 0u) {
		return NULL;
	}
	if (out_pa != NULL) {
		*out_pa = kvtophys(va);
	}
	return (void *)va;
}

static void *
venice_alloc_contig_hlos(size_t size, uint64_t *out_pa)
{
	vm_offset_t va = 0u;
	vm_size_t alloc_sz = (vm_size_t)((size + (size_t)16383u) & ~(size_t)16383u);
	if (alloc_sz == 0u) {
		return NULL;
	}
	kern_return_t kr = kmem_alloc_contig(kernel_map, &va, alloc_sz, 0, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT);
	if (kr != KERN_SUCCESS || va == 0u) {
		return NULL;
	}
	if (out_pa != NULL) {
		*out_pa = kvtophys(va);
	}
	return (void *)va;
}

static void
venice_free_hlos(void *va, size_t size)
{
	if (va != NULL && size > 0u) {
		kmem_free(kernel_map, (vm_offset_t)va, (vm_size_t)size);
	}
}

static inline uint64_t
venice_kvtophys(const void *va)
{
	return kvtophys((vm_offset_t)va);
}

static inline bool
venice_get_boot_arg_u32(const char *name, uint32_t *out_val)
{
	return PE_parse_boot_argn(name, out_val, (int)sizeof(*out_val)) != 0;
}

static inline bool
venice_disp_desktop_on(void)
{
	uint32_t d = 0u;
	return venice_get_boot_arg_u32("venice_desktop", &d) && d != 0u;
}

static inline uint32_t
venice_disp_desktop_u32(const char *name, uint32_t desktop_val)
{
	uint32_t v = venice_disp_desktop_on() ? desktop_val : 0u;
	(void)venice_get_boot_arg_u32(name, &v);
	return v;
}

static void venice_log_str(const char *line);
static PE_Video g_venice_vinfo;

static void
venice_query_boot_video(uint64_t *out_ba_pa, uint32_t *out_ba_w, uint32_t *out_ba_h,
                        uint32_t *out_ba_stride, uint32_t *out_ba_disp,
                        uint64_t *out_vc_pa, uint32_t *out_vc_w, uint32_t *out_vc_h,
                        uint32_t *out_vc_stride, uint32_t *out_vc_disp)
{
	const boot_args *ba = (const boot_args *)PE_state.bootArgs;
	if (ba != NULL) {
		*out_ba_pa     = (uint64_t)ba->Video.v_baseAddr;
		*out_ba_w      = (uint32_t)ba->Video.v_width;
		*out_ba_h      = (uint32_t)ba->Video.v_height;
		*out_ba_stride = (uint32_t)ba->Video.v_rowBytes;
		*out_ba_disp   = (uint32_t)ba->Video.v_display;
	} else {
		*out_ba_pa = 0u;
		*out_ba_w = *out_ba_h = *out_ba_stride = *out_ba_disp = 0u;
	}

	for (size_t i = 0u; i < sizeof(g_venice_vinfo); i++) {
		((volatile uint8_t *)&g_venice_vinfo)[i] = 0u;
	}
	(void)PE_current_console(&g_venice_vinfo);
	if (g_venice_vinfo.v_baseAddr >= UINT64_C(0xffff000000000000)) {
		*out_vc_pa = kvtophys((vm_offset_t)g_venice_vinfo.v_baseAddr);
	} else {
		*out_vc_pa = (uint64_t)g_venice_vinfo.v_baseAddr;
	}
	*out_vc_w      = (uint32_t)g_venice_vinfo.v_width;
	*out_vc_h      = (uint32_t)g_venice_vinfo.v_height;
	*out_vc_stride = (uint32_t)g_venice_vinfo.v_rowBytes;
	*out_vc_disp   = (uint32_t)g_venice_vinfo.v_display;
}

#else
#error "Define either VENICE_HFI_HOST_TEST or KERNEL"
#endif

#include "fb_snap_core.h"

/* -------------------------------------------------------------------------
 * Compile-time backing memory layout validation (stock msmxxxx_data 4q + 1q)
 * ------------------------------------------------------------------------- */
#define VENICE_Q0_DESCS                 32u
#define VENICE_Q1_DESCS                 32u
#define VENICE_Q2_DESCS                 64u
#define VENICE_Q3_DESCS                 16u /* Stock msm_hfi_core.ko msmxxxx_data */

#define VENICE_Q0_BUF_SIZE              4096u
#define VENICE_Q1_BUF_SIZE              4096u
#define VENICE_Q2_BUF_SIZE              8192u
#define VENICE_Q3_BUF_SIZE              4096u

#define VENICE_Q0_POOL_OFF              (VENICE_HFI_OFF_BUF_POOL)
#define VENICE_Q1_POOL_OFF              (VENICE_Q0_POOL_OFF + 2u * VENICE_Q0_DESCS * VENICE_Q0_BUF_SIZE)
#define VENICE_Q2_POOL_OFF              (VENICE_Q1_POOL_OFF + 2u * VENICE_Q1_DESCS * VENICE_Q1_BUF_SIZE)
#define VENICE_Q3_POOL_OFF              (VENICE_Q2_POOL_OFF + 2u * VENICE_Q2_DESCS * VENICE_Q2_BUF_SIZE)
#define VENICE_POOL_END_OFF             (VENICE_Q3_POOL_OFF + 2u * VENICE_Q3_DESCS * VENICE_Q3_BUF_SIZE)

_Static_assert(VENICE_POOL_END_OFF == 0x001b0000u,
    "Stock 4q msmxxxx_data pool end must be 1.69 MiB (0x001b0000)");
_Static_assert(VENICE_POOL_END_OFF <= VENICE_HFI_CORE_SPAN,
    "4q pool must fit strictly inside 2 MiB core span for compact 3 MiB mode");
_Static_assert(VENICE_HFI_COMPACT_OFF_TRACE == VENICE_HFI_CORE_SPAN,
    "Compact trace region starts right after 2 MiB core span");
_Static_assert(VENICE_HFI_COMPACT_OFF_TRACE + VENICE_HFI_SIZE_TRACE_EVENTS <= VENICE_HFI_COMPACT_OFF_LOG,
    "Compact trace region must not overlap log buffer");
_Static_assert(VENICE_HFI_COMPACT_OFF_LOG + VENICE_HFI_SIZE_LOG_BUFFER <= VENICE_SIZE_COMPACT_BACKING,
    "Compact trace+log must fit strictly inside 3 MiB compact backing");
_Static_assert(VENICE_HFI_OFF_TRACE_EVENTS + VENICE_HFI_SIZE_TRACE_EVENTS <= VENICE_HFI_OFF_LOG_BUFFER,
    "Legacy 8 MiB trace-events region must not overlap log buffer");
_Static_assert(VENICE_HFI_OFF_LOG_BUFFER + VENICE_HFI_SIZE_LOG_BUFFER <= VENICE_SIZE_HFI_BACKING,
    "Legacy 8 MiB log buffer must fit inside 8 MiB HFI backing window");
_Static_assert(VENICE_PHYS_RDUMP_PT + VENICE_SIZE_HFI_PT <= VENICE_PHYS_FREE_SPLASH_MIN,
    "rdump PT must stay inside disp_rdump_region below 0xf9460000");
_Static_assert(VENICE_PHYS_RDUMP_BACKING + VENICE_SIZE_COMPACT_BACKING <= VENICE_PHYS_RDUMP_PT,
    "rdump 3 MiB backing must not overlap rdump PT");
_Static_assert(VENICE_PHYS_HFI_PT + VENICE_SIZE_HFI_PT <= VENICE_PHYS_HFI_BACKING,
    "Default PT must not overlap default HFI backing region");
_Static_assert((VENICE_PHYS_HFI_BACKING & 0x1fffffULL) == 0ULL,
    "Default HFI backing PA must be 2 MiB aligned");
_Static_assert(VENICE_PHYS_HFI_BACKING >= VENICE_PHYS_FREE_SPLASH_MIN &&
    VENICE_PHYS_HFI_BACKING + VENICE_SIZE_HFI_BACKING <= VENICE_PHYS_FREE_SPLASH_END,
    "Default HFI backing PA must stay strictly inside free splash_region");
_Static_assert(VENICE_HFI_IOVA_SLOT18_BASE == 0x8a600000u,
    "Slot 18 DCP VA for PA 0xfa600000 must be 0x8a600000");
_Static_assert(VENICE_HFI_IOVA_RDUMP_SLOT18 == 0x89000000u,
    "Slot 18 DCP VA for PA 0xf9000000 must be 0x89000000");
_Static_assert(VENICE_HFI_IOVA_UEFI_DEINIT_BUF == 0x88ff0000u,
    "Slot 18 DCP VA for PA 0xf8ff0000 must be 0x88ff0000");

/* TLMM GPIO register offsets (SM8950 pinctrl-pebble.ko) */
#define VENICE_TLMM_REG_CFG             0x00u
#define VENICE_TLMM_REG_INOUT           0x04u

/* Reversible test banner dimensions (~140 KiB) */
#define VENICE_SPLASH_BAR_Y             64u
#define VENICE_SPLASH_BAR_H             32u
#define VENICE_SPLASH_BAR_MAX_BYTES     (VENICE_SPLASH_BAR_H * VENICE_DISP_STRIDE)

/* -------------------------------------------------------------------------
 * Device-GRE / wcomb Safe Volatile DMA & RAM Helpers (ZERO dc zva / memset)
 * ------------------------------------------------------------------------- */
static void
venice_ram_zero(void *dst, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;

	for (size_t i = 0u; i < len; i++) {
		p[i] = 0u;
	}
}

static void
venice_dma_zero(void *dma, size_t len)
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

static void
venice_dma_copy_to(void *dma, const void *ram, size_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dma;
	const uint8_t *s = (const uint8_t *)ram;

	while (len > 0u && (((uintptr_t)d) & 7u) != 0u) {
		*d++ = *s++;
		len--;
	}
	while (len >= 8u) {
		uint64_t v =
		    ((uint64_t)s[0]) |
		    ((uint64_t)s[1] << 8) |
		    ((uint64_t)s[2] << 16) |
		    ((uint64_t)s[3] << 24) |
		    ((uint64_t)s[4] << 32) |
		    ((uint64_t)s[5] << 40) |
		    ((uint64_t)s[6] << 48) |
		    ((uint64_t)s[7] << 56);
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

static void
venice_dma_copy_from(void *ram, const void *dma, size_t len)
{
	uint8_t *d = (uint8_t *)ram;
	const volatile uint8_t *s = (const volatile uint8_t *)dma;

	while (len > 0u && (((uintptr_t)s) & 7u) != 0u) {
		*d++ = *s++;
		len--;
	}
	while (len >= 8u) {
		uint64_t v = *(const volatile uint64_t *)(uintptr_t)s;
		d[0] = (uint8_t)(v & 0xffu);
		d[1] = (uint8_t)((v >> 8) & 0xffu);
		d[2] = (uint8_t)((v >> 16) & 0xffu);
		d[3] = (uint8_t)((v >> 24) & 0xffu);
		d[4] = (uint8_t)((v >> 32) & 0xffu);
		d[5] = (uint8_t)((v >> 40) & 0xffu);
		d[6] = (uint8_t)((v >> 48) & 0xffu);
		d[7] = (uint8_t)((v >> 56) & 0xffu);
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
venice_dma_wr16(uint8_t *base, uint32_t off, uint16_t val)
{
	uintptr_t p = (uintptr_t)(base + off);

	if ((p & 1u) == 0u) {
		*(volatile uint16_t *)p = val;
	} else {
		volatile uint8_t *b = (volatile uint8_t *)p;
		b[0] = (uint8_t)(val & 0xffu);
		b[1] = (uint8_t)(val >> 8);
	}
}

static inline uint16_t
venice_dma_rd16(const uint8_t *base, uint32_t off)
{
	uintptr_t p = (uintptr_t)(base + off);

	if ((p & 1u) == 0u) {
		return *(const volatile uint16_t *)p;
	} else {
		const volatile uint8_t *b = (const volatile uint8_t *)p;
		return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
	}
}

/* Alignment-safe for 2-byte aligned RX split vrings (addr % 4 == 2) */
static inline void
venice_dma_wr32(uint8_t *base, uint32_t off, uint32_t val)
{
	uintptr_t p = (uintptr_t)(base + off);

	if ((p & 3u) == 0u) {
		*(volatile uint32_t *)p = val;
	} else if ((p & 1u) == 0u) {
		volatile uint16_t *h = (volatile uint16_t *)p;
		h[0] = (uint16_t)(val & 0xffffu);
		h[1] = (uint16_t)(val >> 16);
	} else {
		volatile uint8_t *b = (volatile uint8_t *)p;
		b[0] = (uint8_t)(val & 0xffu);
		b[1] = (uint8_t)((val >> 8) & 0xffu);
		b[2] = (uint8_t)((val >> 16) & 0xffu);
		b[3] = (uint8_t)((val >> 24) & 0xffu);
	}
}

static inline uint32_t
venice_dma_rd32(const uint8_t *base, uint32_t off)
{
	uintptr_t p = (uintptr_t)(base + off);

	if ((p & 3u) == 0u) {
		return *(const volatile uint32_t *)p;
	} else if ((p & 1u) == 0u) {
		const volatile uint16_t *h = (const volatile uint16_t *)p;
		return (uint32_t)h[0] | ((uint32_t)h[1] << 16);
	} else {
		const volatile uint8_t *b = (const volatile uint8_t *)p;
		return ((uint32_t)b[0]) |
		       ((uint32_t)b[1] << 8) |
		       ((uint32_t)b[2] << 16) |
		       ((uint32_t)b[3] << 24);
	}
}

static inline uint64_t
venice_dma_rd64(const uint8_t *base, uint32_t off)
{
	uintptr_t p = (uintptr_t)(base + off);

	if ((p & 7u) == 0u) {
		return *(const volatile uint64_t *)p;
	} else {
		return (uint64_t)venice_dma_rd32(base, off) |
		       ((uint64_t)venice_dma_rd32(base, off + 4u) << 32);
	}
}

static inline void
venice_dma_wr64(uint8_t *base, uint32_t off, uint64_t val)
{
	uintptr_t p = (uintptr_t)(base + off);

	if ((p & 7u) == 0u) {
		*(volatile uint64_t *)p = val;
	} else {
		venice_dma_wr32(base, off, (uint32_t)(val & 0xffffffffu));
		venice_dma_wr32(base, off + 4u, (uint32_t)(val >> 32));
	}
}

static inline uint32_t
venice_ram_rd32(const uint8_t *buf, size_t off)
{
	return ((uint32_t)buf[off + 0u]) |
	       ((uint32_t)buf[off + 1u] << 8) |
	       ((uint32_t)buf[off + 2u] << 16) |
	       ((uint32_t)buf[off + 3u] << 24);
}

static inline void
venice_ram_wr32(uint8_t *buf, size_t off, uint32_t val)
{
	buf[off + 0u] = (uint8_t)(val & 0xffu);
	buf[off + 1u] = (uint8_t)((val >> 8) & 0xffu);
	buf[off + 2u] = (uint8_t)((val >> 16) & 0xffu);
	buf[off + 3u] = (uint8_t)((val >> 24) & 0xffu);
}

static inline void
venice_ram_wr64(uint8_t *buf, size_t off, uint64_t val)
{
	venice_ram_wr32(buf, off + 0u, (uint32_t)(val & 0xffffffffu));
	venice_ram_wr32(buf, off + 4u, (uint32_t)(val >> 32));
}

static uint32_t
venice_clamp_us(uint64_t t0, uint64_t t1)
{
	uint64_t dt = (t1 >= t0) ? (t1 - t0) : 0u;
	return (dt > UINT32_MAX) ? UINT32_MAX : (uint32_t)dt;
}

/* -------------------------------------------------------------------------
 * Driver Internal State
 * ------------------------------------------------------------------------- */
struct venice_smmu_saved {
	bool     valid;
	bool     wrote_actlr;
	uint32_t pagesize;
	uint32_t num_pages;
	uint32_t num_smrs;
	uint32_t num_cbs;
	uint32_t smr_idx;
	uint32_t cb_idx;
	uint32_t cb_off;

	/* Exact mpss.c / fastrpc.c minimal restore tuple (+ optional ACTLR) */
	uint32_t orig_smr;
	uint32_t orig_s2cr;
	uint32_t orig_sctlr;
	uint32_t orig_actlr;
};

struct venice_vq_state {
	uint32_t priority;
	uint32_t num;            /* descriptors per direction (8, 16, 32, or 64) */
	uint32_t buf_size;       /* 4096 or 8192 */
	uint32_t tx_vring_off;
	uint32_t rx_vring_off;
	uint32_t tx_desc_off;
	uint32_t tx_avail_off;
	uint32_t tx_used_off;
	uint32_t rx_desc_off;
	uint32_t rx_avail_off;
	uint32_t rx_used_off;
	uint32_t tx_buf_pool_off;
	uint32_t rx_buf_pool_off;
	uint16_t tx_avail_idx;
	uint16_t tx_last_used_idx;
	uint16_t rx_avail_idx;
	uint16_t rx_last_used_idx;
};

struct venice_uefi_chan_info {
	bool     valid;
	uint32_t num_queues;
	uint32_t total_descs;
	uint32_t vring_iova;
	uint32_t num_per_dir;
	uint32_t tx_desc_off;
	uint32_t tx_avail_off;
	uint32_t tx_used_off;
	uint32_t rx_desc_off;
	uint32_t rx_avail_off;
	uint32_t rx_used_off;
	uint32_t rx_end_off;
	uint16_t tx_avail_pre;
	uint16_t tx_used_pre;
	uint16_t rx_avail_pre;
	uint16_t rx_used_pre;
	uint32_t last_tx_iova;
	uint32_t last_tx_len;
	uint32_t last_tx_cmd;
};

struct venice_splash_scan_res {
	uint64_t ba_fb_pa;
	uint32_t ba_w;
	uint32_t ba_h;
	uint32_t ba_stride;
	uint32_t ba_disp;
	uint64_t vc_fb_pa;
	uint32_t vc_w;
	uint32_t vc_h;
	uint32_t vc_stride;
	uint32_t vc_disp;
	uint64_t first_nz_pa;
	uint64_t last_nz_pa;
	uint64_t best_fb_pa;
	uint32_t total_nz_pages;
	uint32_t free_nz_pages;
	uint32_t te_edges;
	uint32_t te_period_us;
};

_Static_assert(VENICE_PHYS_UEFI_MIRROR_FB == UINT64_C(0xf8c60000),
    "UEFI mirror FB must start at 0xf8c60000");
_Static_assert(VENICE_DISP_UEFI_MIRROR_END <= VENICE_PHYS_HFI_PT,
    "Default SPLASH PT/backing must remain strictly above UEFI mirror scanout window");
_Static_assert(VENICE_PHYS_MIRROR_SHADOW_TOP >= VENICE_PHYS_HFI_BACKING + VENICE_SIZE_HFI_BACKING,
    "Mirror overlap shadow TOP must start above SPLASH HFI backing");
_Static_assert(VENICE_PHYS_MIRROR_SHADOW_BOT == VENICE_PHYS_MIRROR_SHADOW_TOP + VENICE_SIZE_MIRROR_SHADOW,
    "Mirror overlap shadow BOT must follow TOP contiguously");
_Static_assert(VENICE_PHYS_MIRROR_SHADOW_BOT + VENICE_SIZE_MIRROR_SHADOW <= VENICE_PHYS_UEFI_TAIL_BASE,
    "Mirror overlap shadow buffers must stay strictly below UEFI tail pages");
_Static_assert(VENICE_PHYS_DEFAULT_FB >= VENICE_DISP_UEFI_MIRROR_END,
    "Default 4480B FB (0xf9720000) must stay strictly above UEFI 4608B mirror window (..0xf9713000)");
_Static_assert(VENICE_PHYS_DEFAULT_FB + VENICE_DISP_FB_BYTES_16K <= VENICE_PHYS_HFI_PT,
    "Default FB (0xf9720000..0xfa18bfff) must stay strictly below SPLASH PT (0xfa400000)");
_Static_assert(VENICE_DISP_UEFI_MIRROR_END - VENICE_PHYS_FREE_SPLASH_MIN <= VENICE_SIZE_MIRROR_SHADOW,
    "Mirror overlap shadow size must cover legacy 0xf9460000..0xf9713000 overlap if caller passes ba_fb");

struct venice_hfi_disp_ctx {
	uint32_t busy;
	bool     mmio_mapped;
	bool     attached;
	bool     swi_saved;
	bool     ipcc_enabled;
	bool     dcp_powered;
	bool     queues_created;
	bool     tried_enable_fallback;
	bool     display_enabled_by_us;
	bool     opt_set_mode;
	bool     did_set_mode;
	bool     has_mode_flags_arg;
	uint32_t mode_flags_arg;
	uint32_t last_mode_flags;
	bool     opt_reinit;
	bool     reinit_attempted;
	int      reinit_dis_rc;
	int      reinit_post_dis_rc;
	uint32_t reinit_dis_us;
	int      event_reg_rc;
	bool     event_reg_done;
	bool     first_events_seen;
	bool     first_timeout_seen;
	bool     detached_stale_layers;
	bool     pre_enable_mirror_synced;
	uint32_t fwlog_lvl;
	int      fwlog_rc;
	bool     fwlog_enabled;
	uint32_t panel_rst_mode;
	uint32_t dcs_on_mode;
	bool     panel_rst_done;
	uint32_t rst210_cfg_seen;
	uint32_t te86_cfg0;
	uint32_t te86_cfg1;
	uint32_t te86_edg0;
	uint32_t te86_edg1;
	int      dcs_1c_rc;
	int      dcs_0e_rc;
	uint32_t dcs_0e_sent;
	uint32_t dcs_0e_slow;
	uint32_t dcs_on_us;
	bool     enable_fwlog_dumped;
	bool     trig0_fwlog_dumped;
	bool     trig1_fwlog_dumped;
	bool     trig2_fwlog_dumped;
	bool     opt_autorefresh_clr;
	bool     opt_slim_flip;
	bool     opt_full_res_cfg;
	bool     opt_bl_hfi;
	uint32_t bl_mode;
	bool     opt_fb_clean;
	bool     opt_hash_dedup;
	bool     opt_idle_ctrl;
	uint32_t idle_ctrl_mode;
	uint32_t custom_wd_te_fps;
	uint64_t mdp_core_clk_hz;
	uint32_t display_disable_us;
	bool     idle_timer_disabled;
	int      idle_ctrl_rc;
	bool     opt_detach_splash;
	bool     opt_cmd_events;
	bool     opt_wait_tx_done;
	bool     opt_handoff;
	bool     handoff_done;
	uint32_t opt_min_gap_ms;
	/* xnu-venice-disp-vsync-v2: opt-in read-only GPIO 86 (mdp_vsync_p) TE VSync alignment */
	uint32_t opt_te_sync;
	uint32_t opt_target_hz;
	uint32_t opt_te_phase_us;
	uint32_t opt_te_timeout_us;
	uint32_t opt_te_max_wait_us;
	bool     opt_te_max_wait_set;
	bool     opt_te_late_bypass;
	uint32_t opt_te_spin_us;
	bool     te_sync_active;
	bool     te_sync_fallback;
	bool     te_sync_cal_done;
	uint32_t te_sync_cfg_seen;
	uint32_t te_sync_cal_edges;
	uint32_t te_sync_cal_per_us;
	uint32_t te_sync_est_per_us;
	uint32_t te_sync_hits;
	uint32_t te_sync_tmo;
	uint32_t te_sync_consec_tmo;
	uint32_t te_sync_skipped_edges;
	uint32_t te_sync_late_bypass;
	uint32_t te_sync_cap_bypass;
	uint64_t te_sync_sleep_us;
	uint64_t te_sync_spin_us;
	uint32_t te_sync_per_min_us;
	uint32_t te_sync_per_max_us;
	uint32_t te_sync_per_last_us;
	uint32_t te_sync_wait_max_us;
	uint32_t te_sync_wait_samples;
	uint64_t te_sync_wait_total_us;
	uint64_t te_sync_last_edge_us;
	uint64_t te_sync_prev_commit_us;
	uint32_t te_sync_cadence_total;
	uint32_t te_sync_cadence_over18;
	uint32_t te_sync_cadence_over_tgt;
	uint64_t last_commit_done_us;
	uint32_t ev_rx_cnt;
	bool     flip_modeset_valid;
	uint32_t flip_w;
	uint32_t flip_h;
	uint32_t flip_dst_w;
	uint32_t flip_dst_h;
	uint32_t flip_stride;
	uint32_t flip_layer_id;
	uint32_t init_pipe_count;
	uint32_t init_pipe_ids[VENICE_MAX_INIT_PIPES];
	uint32_t fwlog_last_widx;
	bool     fwlog_cursor_valid;
	bool     caps_logged;
	bool     opt_boot_logo;
	bool     boot_logo_drawn;
	bool     opt_dram_flip_test;
	bool     dram_flip_tested;
	bool     opt_scale_test;
	bool     scale_tested;
	bool     qup_audit_done;
	bool     vig_scale_ok;
	bool     vig_scale_failed;
	bool     opt_hfi_scanout;
	bool     in_present_lazy_attach;
	bool     has_cont_splash_arg;
	bool     opt_sde_smmu;
	bool     sde_smmu_modified;
	bool     opt_sde_s1;
	bool     opt_sde_wbwa;
	bool     sde_s1_active;
	bool     sde_s1_eligible;
	uint32_t sde_cb_idx_saved;
	uint32_t sde_cb_off_s1;
	uint32_t sde_gr1_base;
	uint32_t sde_orig_cbar;
	uint32_t sde_orig_cba2r;
	uint32_t sde_orig_sctlr_s1;
	uint32_t sde_orig_actlr;
	uint32_t sde_orig_tcr;
	uint32_t sde_orig_tcr2;
	uint32_t sde_orig_ttbr0_lo;
	uint32_t sde_orig_ttbr0_hi;
	uint32_t sde_orig_ttbr1_lo;
	uint32_t sde_orig_ttbr1_hi;
	uint32_t sde_orig_mair0;
	uint32_t sde_orig_mair1;
	uint8_t *sde_pt_va;
	uint64_t sde_pt_pa;
	size_t   sde_pt_alloc_size;
	struct {
		bool     valid;
		uint64_t base_pa;
		uint32_t num_pages;
		uint64_t last_use;
	} sde_slots[VENICE_SDE_IOVA_NUM_SLOTS];
	uint64_t sde_lru_seq;
	uint64_t sde_active_base_pa;
	uint32_t sde_map_hits;
	uint32_t sde_map_misses;
	uint32_t sde_map_evicts;
	bool     has_layer_override;
	bool     bl_applied;
	bool     use_slot18;
	bool     use_wbwa;
	bool     write_actlr;
	bool     use_1q;
	bool     opt_uefi_deinit;
	bool     use_uefi_clone;
	bool     boot_attach_tried;
	uint32_t boot_attach_attempts;
	uint64_t last_attach_fail_us;
	bool     keep_alive_boot;
	uint32_t cont_splash_val;
	uint32_t sde_cb_off_saved;
	uint32_t sde_orig_sctlr;
	uint32_t layer_override;
	uint32_t bl_level;
	uint32_t bl_preattach_level;
	uint32_t bl_pending_preattach;
	int      bl_last_rc;
	uint32_t bl_last_sent_level;
	uint64_t bl_last_sent_us;
	uint32_t bl_send_cnt;
	uint32_t bl_err_cnt;
	uint32_t bl_skip_cnt;
	uint32_t bl_runtime_log_cnt;
	bool     opt_bl_off;
	bool     opt_standby;
	bool     opt_standby_pause_ka;
	bool     panel_blanked;
	bool     panel_dcs_off;
	uint32_t pwr_settle_us;
	uint32_t xfer_timeout_ms;
	uint32_t xfer_retries;
	uint32_t attach_max_retries;
	uint32_t last_ipcc_raw;
	uint32_t last_ipcc_other;
	uint32_t ipcc_other_cnt;
	uint32_t ipcc_pwr_dup_cnt;
	uint32_t last_xfer_kicks;
	/* Preserve evidence BEFORE the fail path issues its own POWER request. */
	struct {
		uint32_t pk, pre, settle, xlast, raw, other, other_n, phase0, phase4;
		uint32_t a5, a6, xk, pdup;
		bool valid;
	} xproof;
	uint32_t swi_fail_status;
	uint32_t swi_fail_power;
	uint32_t swi_fail_setup;
	uint32_t swi_fail_iova_lo;
	uint32_t swi_fail_collapse;
	uint32_t last_setprop_rx_flags;
	bool     last_setprop_rx_valid;
	bool     opt_async;
	uint32_t gram_mode;
	bool     gram_relatched;
	bool     first_gram_committed;
	bool     last_gram_hash_valid;
	uint32_t last_gram_hash;
	uint32_t gram_commits;
	uint32_t frame_commits;
	uint32_t mirror_sync_cnt;
	uint32_t fast_trig_cnt;
	uint32_t slow_trig_cnt;
	uint32_t min_trig_us;
	uint32_t last_trig_us;
	uint32_t async_sched_count;
	uint32_t async_skip_dup_count;
	uint32_t async_coalesce_count;
	bool     has_mirror_splash_arg;
	uint32_t mirror_splash_arg;
	bool     mirror_splash_used;
	bool     native_trigger_slow;
	bool     mirror_shadow_valid;
	bool     mirror_kick_valid;
	bool     cont_splash_cleared_sent;
	bool     last_commit_rx_valid;
	int      last_setprop_rc;
	int      last_commit_rc;
	uint32_t setprop_us;
	uint32_t commit_us;
	uint32_t native_slow_trig_us;
	uint32_t mirror_kick_min_us;
	uint32_t mirror_last_kicked_hash;
	uint32_t mirror_kick_count;
	uint32_t mirror_kick_skip_count;
	uint64_t mirror_last_kick_us;
#if !defined(VENICE_HFI_HOST_TEST)
	thread_call_t mirror_kick_call;
	thread_call_t keepalive_call;
#endif
	uint32_t quiescing;
	uint32_t quiesced;
	uint32_t present_latch_lock;
	uint32_t pending_latch_gen;
	uint32_t pending_present;
	uint64_t pending_present_fb;
	uint32_t pending_present_w;
	uint32_t pending_present_h;
	uint32_t pending_present_dst_w;
	uint32_t pending_present_dst_h;
	uint32_t pending_present_stride;
	uint64_t pending_present_cookie;
	bool waiting_first; /* fGraphics is false on the first swap: zero is a real cookie here. */
	uint64_t waiting_cookie; /* cancellation only, no extra reference or DMA address */
	uint64_t active_cookie;
	venice_disp_retire_cb_t retire_cb;
	void    *retire_ctx;
	uint32_t pending_present_latched_count;
	uint32_t pending_present_flushed_count;
	bool     mirror_kick_pending;
	uint32_t mirror_pending_hash;
	uint32_t mirror_pending_w;
	uint32_t mirror_pending_h;
	uint32_t mirror_defer_kick_count;
	uint32_t mirror_defer_sched_count;
	uint32_t mirror_defer_retry_count;
	bool     opt_live_keepalive;
	uint32_t opt_keepalive_ms;
	uint32_t keepalive_kick_cnt;
	uint64_t last_commit_fb_pa;
	uint32_t last_commit_w;
	uint32_t last_commit_h;
	uint32_t last_commit_dst_w;
	uint32_t last_commit_dst_h;
	uint32_t last_commit_stride;
	uint64_t mirror_shadow_fb_pa;
	uint64_t mirror_shadow_ovl_start;
	size_t   mirror_shadow_ovl_bytes;
	void    *mirror_map_va;
	size_t   mirror_map_size;
	void    *mirror_shadow_top_va;
	void    *mirror_shadow_bot_va;
	uint32_t disable_mode;
	uint32_t backing_mode;
	uint32_t client_id;
	uint32_t num_queues;
	uint32_t cmd_queue_idx;
	uint32_t hfi_iova_base;
	uint64_t pt_base_pa;
	uint64_t hfi_base_pa;
	size_t   pt_alloc_size;
	size_t   hfi_alloc_size;
	size_t   uefi_lo_size;

	uintptr_t smmu_va;
	uintptr_t swi_va;
	uintptr_t ipcc_va;
	uintptr_t tlmm_va;
	uint8_t  *pt_va;
	uint8_t  *hfi_va;
	uint8_t  *uefi_va;
	uint8_t  *uefi_tail_va;
	uint8_t  *splash_va;
	void     *fb_map_va;
	uint64_t  fb_map_pa;
	size_t    fb_map_size;

	struct venice_smmu_saved smmu;
	struct venice_vq_state   vq[VENICE_HFI_NUM_HLOS_QUEUES];

	uint32_t swi_orig_power;
	uint32_t swi_orig_setup;
	uint32_t swi_orig_iova_hi;
	uint32_t swi_orig_iova_lo;

	uint32_t fb_w;
	uint32_t fb_h;
	uint32_t fb_stride;
	uint64_t fb_pa;

	uint32_t seq_id;
	uint32_t display_id;
	uint32_t layer_id;

	uint8_t  tx_stage[1024];
	uint32_t props_stage[VENICE_DISP_PROPS_STAGE_WORDS];
	uint8_t  rx_stage[2048];
	char     log_stage[512];
	char     attach_log[320];
	fb_snap_state_t fb_snap_state;
	uint32_t audit_mb_nz[43];
	struct venice_uefi_chan_info audit_uinfo;
	struct venice_splash_scan_res audit_res;

	struct venice_hfi_disp_status status;
};

static struct venice_hfi_disp_ctx g_venice;
/* v4/v5/v6 counters & opt-in tuning outside the shared ABI. Updated by the serial TE waiter. */
static uint32_t g_te_tail_waits, g_te_tail_hits, g_te_sleep_rises;
static uint32_t g_te_opt_120;
static uint32_t g_te_opt_lead_us = VENICE_DISP_TE_LEAD_DEFAULT_US;
static bool     g_te_last_was_edge = true;
static uint32_t g_te_sleep_est_us = VENICE_DISP_TE_SYNC_SLEEP_THRESH_US;
static uint32_t g_te_sleep_cnt, g_te_sleep_over_cnt, g_te_sleep_over_max_us;
static uint64_t g_te_sleep_over_sum_us;
static uint32_t g_te_gap_suppressed, g_te_relock_cnt, g_te_late_defer_cnt;
static uint64_t g_te_prev_sched_edge_us;
static uint32_t g_te_lead_since_anchor, g_te_reanchor_cnt, g_te_lead_submit_cnt;
static uint32_t g_te_long_trig_streak;
static uint32_t g_te_ra_frames_cnt, g_te_ra_time_cnt, g_te_ra_streak_cnt;
static uint32_t g_te_ra_tmo_cnt, g_te_lead_cap_cnt;
static uint32_t g_te_ra_backoff_rem, g_te_ra_backoff_skip_cnt;
static bool     g_te_last_commit_used_lead;
static uint32_t g_te_trig_hist[5]; /* <1ms, 1-2ms, 2-4ms, 4-6ms, >=6ms */
static uint8_t g_splash_backup[VENICE_SPLASH_BAR_MAX_BYTES];

static void
venice_log_str(const char *line)
{
	char *buf = g_venice.log_stage;
	size_t cap = sizeof(g_venice.log_stage);
	size_t n = 0u;

	if (line == NULL) {
		return;
	}
	if (line != buf) {
		while (n + 2u < cap && line[n] != '\0') {
			buf[n] = line[n];
			n++;
		}
	} else {
		while (n + 2u < cap && buf[n] != '\0') {
			n++;
		}
	}
	if (n == 0u || buf[n - 1u] != '\n') {
		buf[n++] = '\n';
	}
	buf[n] = '\0';
#if defined(VENICE_HFI_HOST_TEST)
	venice_host_log(buf);
#elif defined(KERNEL)
	loader_log_line(buf);
	printf("%s", buf);
#endif
}

/* -------------------------------------------------------------------------
 * MMIO Helpers (SMMU, SWI, IPCC, TLMM)
 * ------------------------------------------------------------------------- */
static int
venice_ensure_mmio_mapped(bool need_tlmm)
{
	if (!g_venice.mmio_mapped) {
		g_venice.smmu_va = venice_map_mmio(VENICE_PHYS_APPS_SMMU, VENICE_SIZE_APPS_SMMU);
		g_venice.swi_va  = venice_map_mmio(VENICE_PHYS_SWI_DEV0, VENICE_SIZE_SWI_DEV0);
		g_venice.ipcc_va = venice_map_mmio(VENICE_PHYS_IPCC_MPROC, VENICE_SIZE_IPCC_MPROC);
		if (g_venice.smmu_va == 0u || g_venice.swi_va == 0u || g_venice.ipcc_va == 0u) {
			return -VENICE_ENOMEM;
		}
		g_venice.mmio_mapped = true;
	}
	if (need_tlmm && g_venice.tlmm_va == 0u) {
		g_venice.tlmm_va = venice_map_mmio(VENICE_PHYS_TLMM_BASE, UINT64_C(0x00200000));
		if (g_venice.tlmm_va == 0u) {
			return -VENICE_ENOMEM;
		}
	}
	return 0;
}

static uint32_t
smmu_rd(uint32_t off)
{
	return venice_mmio_rd32(g_venice.smmu_va, VENICE_PHYS_APPS_SMMU, off);
}

static void
smmu_wr(uint32_t off, uint32_t val)
{
	venice_mmio_wr32(g_venice.smmu_va, VENICE_PHYS_APPS_SMMU, off, val);
}

static inline uint32_t
swi_rd(uint32_t off)
{
	return venice_mmio_rd32(g_venice.swi_va, VENICE_PHYS_SWI_DEV0, off);
}

static inline void
swi_wr(uint32_t off, uint32_t val)
{
	venice_mmio_wr32(g_venice.swi_va, VENICE_PHYS_SWI_DEV0, off, val);
}

static inline uint32_t
ipcc_rd(uint32_t off)
{
	return venice_mmio_rd32(g_venice.ipcc_va, VENICE_PHYS_IPCC_MPROC, off);
}

static inline void
ipcc_wr(uint32_t off, uint32_t val)
{
	venice_mmio_wr32(g_venice.ipcc_va, VENICE_PHYS_IPCC_MPROC, off, val);
}

static inline uint32_t
tlmm_rd(uint32_t gpio, uint32_t reg)
{
	return venice_mmio_rd32(g_venice.tlmm_va, VENICE_PHYS_TLMM_BASE,
	    gpio * VENICE_TLMM_GPIO_STRIDE + reg);
}

static inline void
tlmm_wr(uint32_t gpio, uint32_t reg, uint32_t val)
{
	venice_mmio_wr32(g_venice.tlmm_va, VENICE_PHYS_TLMM_BASE,
	    gpio * VENICE_TLMM_GPIO_STRIDE + reg, val);
}

static uint32_t
ipcc_read_recv_tracked(void)
{
	uint32_t w = ipcc_rd(VENICE_IPCC_REG_RECV);
	if (w != VENICE_IPCC_RECV_EMPTY) {
		g_venice.status.ipcc_recv_last = w;
	}
	return w;
}

static uint32_t
ipcc_drain_dcp_signals(void)
{
	uint32_t drained = 0u;
	for (uint32_t i = 0u; i < 32u; i++) {
		uint32_t w = ipcc_read_recv_tracked();
		if (w == VENICE_IPCC_RECV_EMPTY) {
			break;
		}
		if (w == VENICE_IPCC_WORD_DCP_POWER || w == VENICE_IPCC_WORD_DCP_XFER) {
			ipcc_wr(VENICE_IPCC_REG_CLEAR, w);
			drained += (w == VENICE_IPCC_WORD_DCP_POWER) ? 1u : 256u;
		} else {
			break;
		}
	}
	return drained;
}

static inline uint32_t
venice_ipcc_obs_snapshot(uint32_t word)
{
	if (word == VENICE_IPCC_WORD_DCP_POWER) {
		return venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP5);
	}
	if (word == VENICE_IPCC_WORD_DCP_XFER) {
		return venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP6);
	}
	return 0u;
}

/* Capture only words already sampled by this wait. Constant NULL on all
 * legacy callers folds away, including the original lazy POWER/XFER paths. */
static inline __attribute__((always_inline)) int
ipcc_wait_observed_fwd(uint32_t expected_word, uint32_t timeout_us, bool track_pdup,
                       uint32_t *last_nonempty, bool use_obs_fwd, uint32_t obs_base)
{
	uint64_t start = venice_now_us();

	for (;;) {
		uint32_t w = ipcc_read_recv_tracked();
		g_venice.last_ipcc_raw = w;
		if (last_nonempty != NULL && w != VENICE_IPCC_RECV_EMPTY) {
			*last_nonempty = w;
		}
		if (track_pdup && w != VENICE_IPCC_RECV_EMPTY) {
			g_venice.xproof.xlast = w;
			if ((w >> 16) != VENICE_IPCC_CLIENT_DCP) {
				g_venice.xproof.other = w;
				g_venice.xproof.other_n++;
			}
		}
		if (w == expected_word) {
			ipcc_wr(VENICE_IPCC_REG_CLEAR, w);
			return 0;
		}
		if (use_obs_fwd &&
		    (expected_word == VENICE_IPCC_WORD_DCP_POWER ||
		     expected_word == VENICE_IPCC_WORD_DCP_XFER) &&
		    venice_ipcc_obs_snapshot(expected_word) != obs_base) {
			/* Shared IPCC_MPROC CLEAR_ON_RECV_RD: ADSP doorbells() observed & popped our DCP word. */
			ipcc_wr(VENICE_IPCC_REG_CLEAR, expected_word);
			g_venice.status.ipcc_recv_last = expected_word;
			if (last_nonempty != NULL) {
				*last_nonempty = expected_word;
			}
			if (track_pdup) {
				g_venice.xproof.xlast = expected_word;
			}
			return 0;
		}
		if (w == VENICE_IPCC_WORD_DCP_POWER || w == VENICE_IPCC_WORD_DCP_XFER) {
			if (track_pdup && w == VENICE_IPCC_WORD_DCP_POWER) {
				g_venice.ipcc_pwr_dup_cnt++;
			}
			ipcc_wr(VENICE_IPCC_REG_CLEAR, w);
		} else if (w != VENICE_IPCC_RECV_EMPTY) {
			/* Never clear or mask another subsystem's IPCC signal (e.g. ADSP 0x00030000). */
			g_venice.last_ipcc_other = w;
			g_venice.ipcc_other_cnt++;
		}
		uint64_t elapsed = venice_now_us() - start;
		if (timeout_us == 0u || elapsed >= (uint64_t)timeout_us) {
			break;
		}
		if (w != VENICE_IPCC_RECV_EMPTY && (w >> 16) != VENICE_IPCC_CLIENT_DCP) {
#if defined(KERNEL)
			IOSleep(1u);
#else
			venice_udelay(50u);
#endif
		} else if (elapsed >= UINT64_C(2000)) {
#if defined(KERNEL)
			IOSleep(1u);
#else
			venice_udelay(50u);
#endif
		} else {
			venice_udelay(50u);
		}
	}
	return -VENICE_ETIMEDOUT;
}

static void
venice_swi_snapshot_diag(void)
{
	if (g_venice.swi_va == 0u) {
		return;
	}
	g_venice.swi_fail_status   = swi_rd(VENICE_SWI_REG_STATUS);
	g_venice.swi_fail_power    = swi_rd(VENICE_SWI_REG_POWER_CTRL);
	g_venice.swi_fail_setup    = swi_rd(VENICE_SWI_REG_SETUP_FLAGS);
	g_venice.swi_fail_iova_lo  = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_LO);
	g_venice.swi_fail_collapse = swi_rd(VENICE_SWI_REG_COLLAPSE_STATUS);
}

/* -------------------------------------------------------------------------
 * Backing PA Selection & Allocation/Cleanup (SPLASH / RDUMP / HLOS_RAM)
 * ------------------------------------------------------------------------- */
static uint64_t
venice_pt_page_pa(uint32_t off)
{
	if (g_venice.backing_mode == VENICE_BACKING_HLOS_RAM) {
		return venice_kvtophys(g_venice.pt_va + off);
	}
	return g_venice.pt_base_pa + (uint64_t)off;
}

static uint64_t
venice_hfi_page_pa(uint32_t off)
{
	if (g_venice.backing_mode == VENICE_BACKING_HLOS_RAM) {
		return venice_kvtophys(g_venice.hfi_va + off);
	}
	return g_venice.hfi_base_pa + (uint64_t)off;
}

static void
venice_release_dma_backing(void)
{
	if (g_venice.backing_mode == VENICE_BACKING_HLOS_RAM) {
		if (g_venice.pt_va != NULL) {
			venice_free_hlos(g_venice.pt_va, g_venice.pt_alloc_size);
		}
		if (g_venice.hfi_va != NULL) {
			venice_free_hlos(g_venice.hfi_va, g_venice.hfi_alloc_size);
		}
	}
	if (g_venice.sde_pt_va != NULL) {
		venice_free_hlos(g_venice.sde_pt_va, g_venice.sde_pt_alloc_size);
		g_venice.sde_pt_va         = NULL;
		g_venice.sde_pt_pa         = 0u;
		g_venice.sde_pt_alloc_size = 0u;
	}
	g_venice.pt_va          = NULL;
	g_venice.hfi_va         = NULL;
	g_venice.pt_base_pa     = 0u;
	g_venice.hfi_base_pa    = 0u;
	g_venice.pt_alloc_size  = 0u;
	g_venice.hfi_alloc_size = 0u;
}

static int
venice_prepare_dma_backing(void)
{
	venice_release_dma_backing();

	if (g_venice.backing_mode == VENICE_BACKING_HLOS_RAM) {
		if (g_venice.use_slot18) {
			return -VENICE_EINVAL;
		}
		uint64_t pt_pa = 0u;
		uint64_t hfi_pa = 0u;
		g_venice.pt_alloc_size  = (size_t)VENICE_SIZE_HLOS_PT_ALLOC;
		g_venice.hfi_alloc_size = (size_t)VENICE_SIZE_COMPACT_BACKING;
		g_venice.pt_va  = (uint8_t *)venice_alloc_hlos(g_venice.pt_alloc_size, &pt_pa);
		g_venice.hfi_va = (uint8_t *)venice_alloc_hlos(g_venice.hfi_alloc_size, &hfi_pa);
		if (g_venice.pt_va == NULL || g_venice.hfi_va == NULL ||
		    pt_pa == 0u || hfi_pa == 0u ||
		    (pt_pa & UINT64_C(0xfff)) != 0u || (hfi_pa & UINT64_C(0xfff)) != 0u) {
			venice_release_dma_backing();
			return -VENICE_ENOMEM;
		}
		g_venice.pt_base_pa  = pt_pa;
		g_venice.hfi_base_pa = hfi_pa;
	} else if (g_venice.backing_mode == VENICE_BACKING_RDUMP) {
		g_venice.pt_base_pa     = VENICE_PHYS_RDUMP_PT;
		g_venice.hfi_base_pa    = VENICE_PHYS_RDUMP_BACKING;
		g_venice.pt_alloc_size  = (size_t)VENICE_SIZE_HFI_PT;
		g_venice.hfi_alloc_size = (size_t)VENICE_SIZE_COMPACT_BACKING;
		g_venice.pt_va  = (uint8_t *)venice_map_wcomb(g_venice.pt_base_pa, g_venice.pt_alloc_size);
		g_venice.hfi_va = (uint8_t *)venice_map_wcomb(g_venice.hfi_base_pa, g_venice.hfi_alloc_size);
		if (g_venice.pt_va == NULL || g_venice.hfi_va == NULL) {
			venice_release_dma_backing();
			return -VENICE_ENOMEM;
		}
	} else if (g_venice.backing_mode == VENICE_BACKING_UEFI_CLONE) {
		g_venice.pt_base_pa     = 0u;
		g_venice.hfi_base_pa    = VENICE_PHYS_UEFI_HFI_BASE;
		g_venice.pt_alloc_size  = 0u;
		g_venice.hfi_alloc_size = (size_t)VENICE_SIZE_UEFI_DUMP_LO;
		g_venice.pt_va          = NULL;
		g_venice.hfi_va         = (g_venice.uefi_va != NULL &&
		                           g_venice.uefi_lo_size >= g_venice.hfi_alloc_size)
		    ? g_venice.uefi_va
		    : (uint8_t *)venice_map_wcomb(g_venice.hfi_base_pa, g_venice.hfi_alloc_size);
		if (g_venice.hfi_va == NULL) {
			venice_release_dma_backing();
			return -VENICE_ENOMEM;
		}
		g_venice.uefi_va      = g_venice.hfi_va;
		g_venice.uefi_lo_size = g_venice.hfi_alloc_size;
	} else {
		g_venice.pt_base_pa     = VENICE_PHYS_HFI_PT;
		g_venice.hfi_base_pa    = VENICE_PHYS_HFI_BACKING;
		g_venice.pt_alloc_size  = (size_t)VENICE_SIZE_HFI_PT;
		g_venice.hfi_alloc_size = (size_t)VENICE_SIZE_HFI_BACKING;
		g_venice.pt_va  = (uint8_t *)venice_map_wcomb(g_venice.pt_base_pa, g_venice.pt_alloc_size);
		g_venice.hfi_va = (uint8_t *)venice_map_wcomb(g_venice.hfi_base_pa, g_venice.hfi_alloc_size);
		if (g_venice.pt_va == NULL || g_venice.hfi_va == NULL) {
			venice_release_dma_backing();
			return -VENICE_ENOMEM;
		}
	}

	g_venice.status.hfi_backing_pa = g_venice.hfi_base_pa;
	g_venice.status.hfi_pt_pa      = g_venice.pt_base_pa;
	return 0;
}

/* -------------------------------------------------------------------------
 * APPS SMMU Stage-1 Setup & Restore for SID 0x15a3 (QSMMU-v500 Safe, 36-bit L3)
 * ------------------------------------------------------------------------- */
static int
smmu_cb_tlbiasid_sync(uint32_t cb_off, uint32_t asid)
{
	smmu_wr(cb_off + VENICE_SMMU_CB_TLBIASID, asid);
	smmu_wr(cb_off + VENICE_SMMU_CB_TLBSYNC, 1u);
	uint64_t start = venice_now_us();
	for (;;) {
		if ((smmu_rd(cb_off + VENICE_SMMU_CB_TLBSTATUS) & 1u) == 0u) {
			return 0;
		}
		if ((venice_now_us() - start) >= UINT64_C(100000)) {
			break;
		}
		venice_udelay(200u);
	}
	return -VENICE_ETIMEDOUT;
}

static void
venice_smmu_snapshot_smrs(uint32_t num_smrs)
{
	for (uint32_t i = 0u; i < VENICE_SMMU_SNAP_SMR_COUNT; i++) {
		if (i < num_smrs) {
			g_venice.status.smmu_smr_snap[i]  = smmu_rd(VENICE_SMMU_GR0_SMR(i));
			g_venice.status.smmu_s2cr_snap[i] = smmu_rd(VENICE_SMMU_GR0_S2CR(i));
		} else {
			g_venice.status.smmu_smr_snap[i]  = 0u;
			g_venice.status.smmu_s2cr_snap[i] = 0u;
		}
	}
}

static void
venice_smmu_snapshot_faults(void)
{
	struct venice_smmu_saved *s = &g_venice.smmu;

	if (g_venice.smmu_va == 0u) {
		return;
	}
	g_venice.status.smmu_sgfsr = smmu_rd(VENICE_SMMU_GR0_SGFSR);

	uint32_t idr1      = smmu_rd(VENICE_SMMU_GR0_IDR1);
	uint32_t num_cbs   = idr1 & 0xffu;
	uint32_t pagesize  = (idr1 & (1u << 31)) ? 65536u : 4096u;
	uint32_t num_pages = 1u << (((idr1 >> 28) & 7u) + 1u);
	if (g_venice.status.smmu_sde_cb_idx < num_cbs && pagesize == 4096u &&
	    ((uint64_t)(num_pages + num_cbs) * (uint64_t)pagesize) <= VENICE_SIZE_APPS_SMMU) {
		uint32_t sde_off = num_pages * pagesize + g_venice.status.smmu_sde_cb_idx * pagesize;
		uint32_t sde_fsr = smmu_rd(sde_off + VENICE_SMMU_CB_FSR);
		uint32_t sfar_lo = smmu_rd(sde_off + VENICE_SMMU_CB_FAR_LO);
		uint32_t sfar_hi = smmu_rd(sde_off + VENICE_SMMU_CB_FAR_HI);
		g_venice.status.smmu_sde_fsr        = sde_fsr;
		g_venice.status.smmu_sde_fsr_masked = sde_fsr & VENICE_SMMU_CB_FSR_ALL;
		g_venice.status.smmu_sde_ttbr0_lo   = smmu_rd(sde_off + VENICE_SMMU_CB_TTBR0_LO);
		g_venice.status.smmu_sde_far        = (uint64_t)sfar_lo | ((uint64_t)sfar_hi << 32);
	}

	if (!s->valid) {
		return;
	}
	uint32_t fsr = smmu_rd(s->cb_off + VENICE_SMMU_CB_FSR);
	g_venice.status.smmu_cb_fsr        = fsr;
	g_venice.status.smmu_cb_fsr_masked = fsr & VENICE_SMMU_CB_FSR_ALL;
	g_venice.status.smmu_cb_fsynr0     = smmu_rd(s->cb_off + VENICE_SMMU_CB_FSYNR0);
	uint32_t far_lo = smmu_rd(s->cb_off + VENICE_SMMU_CB_FAR_LO);
	uint32_t far_hi = smmu_rd(s->cb_off + VENICE_SMMU_CB_FAR_HI);
	g_venice.status.smmu_cb_far        = (uint64_t)far_lo | ((uint64_t)far_hi << 32);
}

static int
venice_smmu_map_range_l3(uint8_t *pt, uint32_t l3_blk, uint32_t start_pg,
                         uint32_t count_pg, uint32_t hfi_off_start, uint64_t pte_flags)
{
	uint32_t l3_off = 0x2000u + l3_blk * 0x1000u;

	for (uint32_t i = 0u; i < count_pg; i++) {
		uint32_t pg = start_pg + i;
		uint32_t hfi_off = hfi_off_start + i * 0x1000u;
		uint64_t page_pa = venice_hfi_page_pa(hfi_off);
		if (page_pa == 0u || page_pa > UINT64_C(0xfffffffff) ||
		    (page_pa & UINT64_C(0xfff)) != 0u) {
			return -VENICE_EACCES;
		}
		uint64_t l3_ent = (page_pa & UINT64_C(0x0000fffffffff000)) | pte_flags;
		venice_dma_wr64(pt, l3_off + pg * 8u, l3_ent);
	}
	return 0;
}

static int
venice_smmu_build_s1_tables(void)
{
	uint8_t *pt = g_venice.pt_va;
	const bool is_compact = (g_venice.backing_mode != VENICE_BACKING_SPLASH);
	const uint64_t pte_flags = g_venice.use_wbwa
	    ? VENICE_PTE_L3_WBWA_FLAGS
	    : VENICE_PTE_L3_NC_FLAGS;

	venice_dma_zero(pt, g_venice.pt_alloc_size);

	uint64_t l1_pa = venice_pt_page_pa(0x0000u);
	uint64_t l2_pa = venice_pt_page_pa(0x1000u);
	if (l1_pa == 0u || l2_pa == 0u ||
	    l1_pa > UINT64_C(0xfffffffff) || l2_pa > UINT64_C(0xfffffffff)) {
		return -VENICE_EACCES;
	}
	g_venice.pt_base_pa        = l1_pa;
	g_venice.status.hfi_pt_pa  = l1_pa;

	venice_dma_wr64(pt, 2u * 8u, (l2_pa & UINT64_C(0x0000fffffffff000)) | VENICE_PTE_TABLE);

	for (uint32_t blk = 0u; blk < 4u; blk++) {
		if (is_compact && blk == 1u) {
			continue;
		}
		uint32_t l3_off = 0x2000u + blk * 0x1000u;
		uint64_t l3_pa  = venice_pt_page_pa(l3_off);
		if (l3_pa == 0u || l3_pa > UINT64_C(0xfffffffff)) {
			return -VENICE_EACCES;
		}
		venice_dma_wr64(pt, 0x1000u + (32u + blk) * 8u,
		    (l3_pa & UINT64_C(0x0000fffffffff000)) | VENICE_PTE_TABLE);
	}

	int rc = 0;
	if (!is_compact) {
		for (uint32_t blk = 0u; blk < 4u; blk++) {
			rc = venice_smmu_map_range_l3(pt, blk, 0u, 512u, blk * 0x200000u, pte_flags);
			if (rc != 0) {
				return rc;
			}
		}
	} else {
		/* Compact 3 MiB mode: map 2 MiB core + 0x76000 trace + 0x40000 log via per-4K PA */
		rc = venice_smmu_map_range_l3(pt, 0u, 0u, 512u, 0u, pte_flags);
		if (rc != 0) {
			return rc;
		}
		rc = venice_smmu_map_range_l3(pt, 2u,
		    (VENICE_HFI_IOVA_TRACE_EVENTS - 0x84400000u) >> 12,
		    VENICE_HFI_SIZE_TRACE_EVENTS >> 12,
		    VENICE_HFI_COMPACT_OFF_TRACE, pte_flags);
		if (rc != 0) {
			return rc;
		}
		rc = venice_smmu_map_range_l3(pt, 3u,
		    (VENICE_HFI_IOVA_LOG_BUFFER - 0x84600000u) >> 12,
		    VENICE_HFI_SIZE_LOG_BUFFER >> 12,
		    VENICE_HFI_COMPACT_OFF_LOG, pte_flags);
		if (rc != 0) {
			return rc;
		}
	}

	venice_cache_clean(pt, g_venice.pt_alloc_size);
	venice_barrier();
	return 0;
}

static void
venice_sde_smmu_restore_s1(void)
{
	if (!g_venice.sde_s1_active || g_venice.smmu_va == 0u) {
		return;
	}
	uint32_t cb     = g_venice.sde_cb_idx_saved;
	uint32_t cb_off = g_venice.sde_cb_off_s1;
	uint32_t gr1    = g_venice.sde_gr1_base;

	smmu_wr(cb_off + VENICE_SMMU_CB_SCTLR,
	    g_venice.sde_orig_sctlr_s1 & ~VENICE_SMMU_CB_SCTLR_M);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR0_LO, g_venice.sde_orig_ttbr0_lo);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR0_HI, g_venice.sde_orig_ttbr0_hi);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR1_LO, g_venice.sde_orig_ttbr1_lo);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR1_HI, g_venice.sde_orig_ttbr1_hi);
	smmu_wr(cb_off + VENICE_SMMU_CB_TCR,      g_venice.sde_orig_tcr);
	smmu_wr(cb_off + VENICE_SMMU_CB_TCR2,     g_venice.sde_orig_tcr2);
	smmu_wr(cb_off + VENICE_SMMU_CB_MAIR0,    g_venice.sde_orig_mair0);
	smmu_wr(cb_off + VENICE_SMMU_CB_MAIR1,    g_venice.sde_orig_mair1);
	smmu_wr(cb_off + VENICE_SMMU_CB_ACTLR,    g_venice.sde_orig_actlr);
	smmu_wr(gr1 + VENICE_SMMU_GR1_CBAR(cb),   g_venice.sde_orig_cbar);
	smmu_wr(gr1 + VENICE_SMMU_GR1_CBA2R(cb),  g_venice.sde_orig_cba2r);
	smmu_wr(cb_off + VENICE_SMMU_CB_FSR,      VENICE_SMMU_CB_FSR_ALL);
	(void)smmu_cb_tlbiasid_sync(cb_off, cb);
	smmu_wr(cb_off + VENICE_SMMU_CB_SCTLR,    g_venice.sde_orig_sctlr_s1);

	g_venice.sde_s1_active      = false;
	g_venice.sde_active_base_pa = 0u;
	venice_ram_zero(g_venice.sde_slots, sizeof(g_venice.sde_slots));
}

static uint64_t
venice_sde_pt_page_pa(uint32_t pg_idx)
{
#if defined(VENICE_HFI_HOST_TEST)
	return venice_kvtophys(g_venice.sde_pt_va + (size_t)pg_idx * 4096u);
#else
	return g_venice.sde_pt_pa + (uint64_t)pg_idx * UINT64_C(4096);
#endif
}

static void
venice_sde_smmu_install_s1(uint32_t num_pages, uint32_t num_cbs, uint32_t pagesize)
{
	if (!g_venice.opt_sde_s1 || g_venice.opt_sde_smmu || !g_venice.sde_s1_eligible) {
		return;
	}
	uint32_t cb = g_venice.status.smmu_sde_cb_idx;
	if (cb >= num_cbs || pagesize != 4096u) {
		return;
	}
	if (g_venice.sde_s1_active) {
		return;
	}

	uint64_t pt_pa = 0u;
	uint8_t *pt = (uint8_t *)venice_alloc_contig_hlos((size_t)VENICE_SDE_PT_BYTES, &pt_pa);
	if (pt == NULL || pt_pa == 0u || (pt_pa & UINT64_C(0xfff)) != 0u ||
	    pt_pa > UINT64_C(0xfffffffff) ||
	    (pt_pa + (uint64_t)VENICE_SDE_PT_BYTES) > (UINT64_C(1) << 36)) {
		if (pt != NULL) {
			venice_free_hlos(pt, (size_t)VENICE_SDE_PT_BYTES);
		}
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-SDE-SMMU: ok=0 cb=%u err=alloc_pt pa=0x%llx",
		    cb, (unsigned long long)pt_pa);
		venice_log_str(g_venice.log_stage);
		return;
	}

	g_venice.sde_pt_va         = pt;
	g_venice.sde_pt_pa         = pt_pa;
	g_venice.sde_pt_alloc_size = (size_t)VENICE_SDE_PT_BYTES;
	venice_dma_zero(pt, (size_t)VENICE_SDE_PT_BYTES);

	const uint64_t blk_flags = g_venice.opt_sde_wbwa
	    ? VENICE_PTE_L2_BLOCK_WBWA_FLAGS
	    : VENICE_PTE_L2_BLOCK_NC_FLAGS;

	/* L1: [1] -> L2_dyn (page 1), [2] -> L2_id2 (page 2), [3] -> L2_id3 (page 3) */
	uint64_t l2_dyn_pa = venice_sde_pt_page_pa(1u);
	uint64_t l2_id2_pa = venice_sde_pt_page_pa(2u);
	uint64_t l2_id3_pa = venice_sde_pt_page_pa(3u);
	venice_dma_wr64(pt, 1u * 8u, (l2_dyn_pa & UINT64_C(0x0000fffffffff000)) | VENICE_PTE_TABLE);
	venice_dma_wr64(pt, 2u * 8u, (l2_id2_pa & UINT64_C(0x0000fffffffff000)) | VENICE_PTE_TABLE);
	venice_dma_wr64(pt, 3u * 8u, (l2_id3_pa & UINT64_C(0x0000fffffffff000)) | VENICE_PTE_TABLE);

	/* L2_dyn[0..63] -> 64 L3 pages (8 slots x 8 L3 pages = 128 MiB at 0x40000000..0x47ffffff) */
	uint32_t l3_pages = VENICE_SDE_IOVA_NUM_SLOTS * VENICE_SDE_SLOT_L3_PAGES;
	for (uint32_t i = 0u; i < l3_pages; i++) {
		uint64_t l3_pa = venice_sde_pt_page_pa(4u + i);
		venice_dma_wr64(pt, 0x1000u + i * 8u,
		    (l3_pa & UINT64_C(0x0000fffffffff000)) | VENICE_PTE_TABLE);
	}

	/* L2_id2[0..511]: 2 MiB block identity map 0x80000000..0xbfffffff */
	for (uint32_t i = 0u; i < 512u; i++) {
		uint64_t pa = UINT64_C(0x80000000) + ((uint64_t)i << 21);
		venice_dma_wr64(pt, 0x2000u + i * 8u, pa | blk_flags);
	}
	/* L2_id3[0..511]: 2 MiB block identity map 0xc0000000..0xffffffff */
	for (uint32_t i = 0u; i < 512u; i++) {
		uint64_t pa = UINT64_C(0xc0000000) + ((uint64_t)i << 21);
		venice_dma_wr64(pt, 0x3000u + i * 8u, pa | blk_flags);
	}

	venice_cache_clean(pt, (size_t)VENICE_SDE_PT_BYTES);
	venice_barrier();

	uint32_t gr1    = pagesize;
	uint32_t cb_off = (num_pages + cb) * pagesize;

	g_venice.sde_cb_idx_saved  = cb;
	g_venice.sde_cb_off_s1     = cb_off;
	g_venice.sde_gr1_base      = gr1;
	g_venice.sde_orig_cbar     = smmu_rd(gr1 + VENICE_SMMU_GR1_CBAR(cb));
	g_venice.sde_orig_cba2r    = smmu_rd(gr1 + VENICE_SMMU_GR1_CBA2R(cb));
	g_venice.sde_orig_sctlr_s1 = smmu_rd(cb_off + VENICE_SMMU_CB_SCTLR);
	g_venice.sde_orig_actlr    = smmu_rd(cb_off + VENICE_SMMU_CB_ACTLR);
	g_venice.sde_orig_tcr      = smmu_rd(cb_off + VENICE_SMMU_CB_TCR);
	g_venice.sde_orig_tcr2     = smmu_rd(cb_off + VENICE_SMMU_CB_TCR2);
	g_venice.sde_orig_ttbr0_lo = smmu_rd(cb_off + VENICE_SMMU_CB_TTBR0_LO);
	g_venice.sde_orig_ttbr0_hi = smmu_rd(cb_off + VENICE_SMMU_CB_TTBR0_HI);
	g_venice.sde_orig_ttbr1_lo = smmu_rd(cb_off + VENICE_SMMU_CB_TTBR1_LO);
	g_venice.sde_orig_ttbr1_hi = smmu_rd(cb_off + VENICE_SMMU_CB_TTBR1_HI);
	g_venice.sde_orig_mair0    = smmu_rd(cb_off + VENICE_SMMU_CB_MAIR0);
	g_venice.sde_orig_mair1    = smmu_rd(cb_off + VENICE_SMMU_CB_MAIR1);

	const uint64_t l1_pa    = venice_sde_pt_page_pa(0u);
	const uint64_t ttbr0    = l1_pa | ((uint64_t)cb << 48);
	const uint32_t ttbr0_lo = (uint32_t)(ttbr0 & 0xffffffffu);
	const uint32_t ttbr0_hi = (uint32_t)(ttbr0 >> 32);

	smmu_wr(cb_off + VENICE_SMMU_CB_SCTLR, 0u);
	smmu_wr(gr1 + VENICE_SMMU_GR1_CBA2R(cb), VENICE_SMMU_CBA2R_VA64);
	smmu_wr(gr1 + VENICE_SMMU_GR1_CBAR(cb), VENICE_SMMU_CBAR_STAGE_1);
	smmu_wr(cb_off + VENICE_SMMU_CB_ACTLR, VENICE_SMMU_CB_ACTLR_HFI_VAL);
	smmu_wr(cb_off + VENICE_SMMU_CB_TCR2, VENICE_SMMU_TCR2_VAL);
	smmu_wr(cb_off + VENICE_SMMU_CB_TCR, VENICE_SMMU_TCR_36_BITS);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR0_LO, ttbr0_lo);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR0_HI, ttbr0_hi);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR1_LO, 0u);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR1_HI, 0u);
	smmu_wr(cb_off + VENICE_SMMU_CB_MAIR0, VENICE_SMMU_MAIR0_VAL);
	smmu_wr(cb_off + VENICE_SMMU_CB_MAIR1, 0u);
	smmu_wr(cb_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_CB_FSR_ALL);

	g_venice.sde_s1_active = true;
	int sync_rc = smmu_cb_tlbiasid_sync(cb_off, cb);
	if (sync_rc != 0) {
		venice_sde_smmu_restore_s1();
		venice_free_hlos(pt, (size_t)VENICE_SDE_PT_BYTES);
		g_venice.sde_pt_va         = NULL;
		g_venice.sde_pt_pa         = 0u;
		g_venice.sde_pt_alloc_size = 0u;
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-SDE-SMMU: ok=0 cb=%u err=tlbsync rc=%d", cb, sync_rc);
		venice_log_str(g_venice.log_stage);
		return;
	}

	smmu_wr(cb_off + VENICE_SMMU_CB_SCTLR, VENICE_SMMU_CB_SCTLR_EN_VAL);

	uint32_t got_sctlr    = smmu_rd(cb_off + VENICE_SMMU_CB_SCTLR);
	uint32_t got_ttbr0_lo = smmu_rd(cb_off + VENICE_SMMU_CB_TTBR0_LO);
	uint32_t got_ttbr0_hi = smmu_rd(cb_off + VENICE_SMMU_CB_TTBR0_HI);
	uint32_t got_tcr      = smmu_rd(cb_off + VENICE_SMMU_CB_TCR);
	uint32_t got_cbar     = smmu_rd(gr1 + VENICE_SMMU_GR1_CBAR(cb));
	uint32_t got_cba2r    = smmu_rd(gr1 + VENICE_SMMU_GR1_CBA2R(cb));
	uint32_t got_actlr    = smmu_rd(cb_off + VENICE_SMMU_CB_ACTLR);
	uint32_t got_fsr      = smmu_rd(cb_off + VENICE_SMMU_CB_FSR);

	if ((got_sctlr & VENICE_SMMU_CB_SCTLR_M) == 0u ||
	    got_ttbr0_lo != ttbr0_lo ||
	    got_ttbr0_hi != ttbr0_hi ||
	    (got_tcr & 0x3fu) != VENICE_SMMU_TCR_T0SZ_36 ||
	    got_cbar != VENICE_SMMU_CBAR_STAGE_1 ||
	    got_cba2r != VENICE_SMMU_CBA2R_VA64) {
		venice_sde_smmu_restore_s1();
		venice_free_hlos(pt, (size_t)VENICE_SDE_PT_BYTES);
		g_venice.sde_pt_va         = NULL;
		g_venice.sde_pt_pa         = 0u;
		g_venice.sde_pt_alloc_size = 0u;
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-SDE-SMMU: ok=0 cb=%u err=verify sctlr=0x%x cbar=0x%x cba2r=0x%x tcr=0x%x ttbr=0x%x:%x",
		    cb, got_sctlr, got_cbar, got_cba2r, got_tcr, got_ttbr0_hi, got_ttbr0_lo);
		venice_log_str(g_venice.log_stage);
		return;
	}

	g_venice.status.smmu_sde_sctlr = got_sctlr;
	venice_ram_zero(g_venice.sde_slots, sizeof(g_venice.sde_slots));
	g_venice.sde_lru_seq        = 0u;
	g_venice.sde_active_base_pa = 0u;
	g_venice.sde_map_hits       = 0u;
	g_venice.sde_map_misses     = 0u;
	g_venice.sde_map_evicts     = 0u;
	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-DISP-SDE-SMMU: ok=1 cb=%u pt=0x%llx sctlr=0x%x->0x%x cbar=0x%x cba2r=0x%x actlr=0x%x fsr=0x%x",
	    cb, (unsigned long long)l1_pa, g_venice.sde_orig_sctlr_s1, got_sctlr,
	    got_cbar, got_cba2r, got_actlr, got_fsr);
	venice_log_str(g_venice.log_stage);
}

static int
venice_sde_smmu_map_fb(uint64_t fb_pa, uint64_t bytes, uint32_t *out_iova)
{
	if (out_iova == NULL) {
		return -VENICE_EINVAL;
	}
	if (fb_pa < UINT64_C(0x100000000) && bytes <= (UINT64_C(0x100000000) - fb_pa)) {
		*out_iova = (uint32_t)fb_pa;
		return 0;
	}
	if (!g_venice.sde_s1_active || g_venice.sde_pt_va == NULL) {
		return -VENICE_EACCES;
	}
	if (bytes == 0u || bytes > (UINT64_C(1) << 36) ||
	    fb_pa > ((UINT64_C(1) << 36) - bytes)) {
		return -VENICE_EINVAL;
	}

	uint64_t base_pa  = fb_pa & ~UINT64_C(0xfff);
	uint32_t page_off = (uint32_t)(fb_pa & UINT64_C(0xfff));
	uint64_t end_pa   = (fb_pa + bytes + UINT64_C(0xfff)) & ~UINT64_C(0xfff);
	if (end_pa <= base_pa || end_pa > (UINT64_C(1) << 36)) {
		return -VENICE_EINVAL;
	}
	uint64_t span_pg = (end_pa - base_pa) >> 12;
	if (span_pg == 0u || span_pg > (uint64_t)VENICE_SDE_SLOT_MAX_PAGES) {
		return -VENICE_EINVAL;
	}
	uint32_t num_pages = (uint32_t)span_pg;

	/* Fast path: cache hit */
	for (uint32_t i = 0u; i < VENICE_SDE_IOVA_NUM_SLOTS; i++) {
		if (g_venice.sde_slots[i].valid &&
		    g_venice.sde_slots[i].base_pa == base_pa &&
		    num_pages <= g_venice.sde_slots[i].num_pages) {
			g_venice.sde_slots[i].last_use = ++g_venice.sde_lru_seq;
			g_venice.sde_map_hits++;
			*out_iova = VENICE_SDE_IOVA_DYN_BASE +
			    (i << VENICE_SDE_IOVA_SLOT_SHIFT) + page_off;
			return 0;
		}
	}

	/* Cache miss: pick free slot, or LRU inactive slot (never evict active scanout slot) */
	uint32_t pick = VENICE_SDE_IOVA_NUM_SLOTS;
	for (uint32_t i = 0u; i < VENICE_SDE_IOVA_NUM_SLOTS; i++) {
		if (!g_venice.sde_slots[i].valid) {
			pick = i;
			break;
		}
	}
	if (pick == VENICE_SDE_IOVA_NUM_SLOTS) {
		uint64_t best_use = UINT64_MAX;
		for (uint32_t i = 0u; i < VENICE_SDE_IOVA_NUM_SLOTS; i++) {
			if (g_venice.sde_slots[i].base_pa == g_venice.sde_active_base_pa) {
				continue;
			}
			if (g_venice.sde_slots[i].last_use < best_use) {
				best_use = g_venice.sde_slots[i].last_use;
				pick = i;
			}
		}
		if (pick == VENICE_SDE_IOVA_NUM_SLOTS) {
			return -VENICE_ENOMEM;
		}
		g_venice.sde_map_evicts++;
	}

	const uint64_t l3_flags = g_venice.opt_sde_wbwa
	    ? VENICE_PTE_L3_WBWA_FLAGS
	    : VENICE_PTE_L3_NC_FLAGS;
	uint8_t *slot_l3_va = g_venice.sde_pt_va +
	    (size_t)(4u + pick * VENICE_SDE_SLOT_L3_PAGES) * 4096u;
	size_t slot_l3_bytes = (size_t)VENICE_SDE_SLOT_L3_PAGES * 4096u;

	for (uint32_t p = 0u; p < num_pages; p++) {
		uint64_t pa = base_pa + ((uint64_t)p << 12);
		venice_dma_wr64(slot_l3_va, p * 8u, (pa & UINT64_C(0x0000fffffffff000)) | l3_flags);
	}
	for (uint32_t p = num_pages; p < VENICE_SDE_SLOT_MAX_PAGES; p++) {
		venice_dma_wr64(slot_l3_va, p * 8u, 0u);
	}

	venice_cache_clean(slot_l3_va, slot_l3_bytes);
	venice_barrier();
	int sync_rc = smmu_cb_tlbiasid_sync(g_venice.sde_cb_off_s1, g_venice.sde_cb_idx_saved);
	if (sync_rc != 0) {
		return sync_rc;
	}

	g_venice.sde_slots[pick].valid     = true;
	g_venice.sde_slots[pick].base_pa   = base_pa;
	g_venice.sde_slots[pick].num_pages = num_pages;
	g_venice.sde_slots[pick].last_use  = ++g_venice.sde_lru_seq;
	g_venice.sde_map_misses++;
	*out_iova = VENICE_SDE_IOVA_DYN_BASE +
	    (pick << VENICE_SDE_IOVA_SLOT_SHIFT) + page_off;
	return 0;
}

static void
venice_smmu_restore(void)
{
	struct venice_smmu_saved *s = &g_venice.smmu;

	if (g_venice.smmu_va == 0u ||
	    (!s->valid && !g_venice.sde_smmu_modified && !g_venice.sde_s1_active)) {
		return;
	}

	venice_smmu_snapshot_faults();

	if (s->valid) {
		smmu_wr(VENICE_SMMU_GR0_SMR(s->smr_idx), s->orig_smr);
		smmu_wr(VENICE_SMMU_GR0_S2CR(s->smr_idx), s->orig_s2cr);
		smmu_wr(s->cb_off + VENICE_SMMU_CB_SCTLR, s->orig_sctlr);
		if (s->wrote_actlr) {
			smmu_wr(s->cb_off + VENICE_SMMU_CB_ACTLR, s->orig_actlr);
		}
		s->valid       = false;
		s->wrote_actlr = false;
	}

	if (g_venice.sde_s1_active) {
		venice_sde_smmu_restore_s1();
	}

	if (g_venice.sde_smmu_modified) {
		smmu_wr(g_venice.sde_cb_off_saved + VENICE_SMMU_CB_SCTLR, g_venice.sde_orig_sctlr);
		g_venice.sde_smmu_modified = false;
		g_venice.sde_cb_off_saved  = 0u;
	}

	g_venice.status.smmu_installed = false;
}

static int
venice_smmu_install_hfi_s1(void)
{
	uint32_t scr0 = smmu_rd(VENICE_SMMU_GR0_SCR0);
	uint32_t idr0 = smmu_rd(VENICE_SMMU_GR0_IDR0);
	uint32_t idr1 = smmu_rd(VENICE_SMMU_GR0_IDR1);
	uint32_t idr2 = smmu_rd(VENICE_SMMU_GR0_IDR2);
	uint32_t num_smrs = idr0 & 0xffu;
	uint32_t num_cbs  = idr1 & 0xffu;
	uint32_t pagesize = (idr1 & (1u << 31)) ? 65536u : 4096u;
	uint32_t num_pages = 1u << (((idr1 >> 28) & 7u) + 1u);

	if ((scr0 & (1u << 3)) != 0u ||
	    num_smrs < 8u || num_smrs > 160u || num_cbs < 8u || num_cbs > 128u ||
	    pagesize != 4096u || (idr2 & (1u << 12)) == 0u ||
	    ((uint64_t)(num_pages + num_cbs) * (uint64_t)pagesize) > VENICE_SIZE_APPS_SMMU) {
		return -VENICE_ENODEV;
	}

	uint8_t cb_used[128];
	venice_ram_zero(cb_used, sizeof(cb_used));

	uint32_t free_smr = 0xffffffffu;
	uint32_t existing_hfi_smr = 0xffffffffu;
	bool     found_sid_15a4_bypass = false;
	g_venice.status.smmu_sde_smr_idx = 0xffffffffu;
	g_venice.status.smmu_sde_cb_idx  = 0xffffffffu;
	g_venice.status.smmu_sde_sctlr   = 0xffffffffu;
	g_venice.sde_s1_eligible         = false;

	for (uint32_t i = 0u; i < num_smrs && VENICE_SMMU_GR0_SMR(i) < 0xc00u; i++) {
		uint32_t smr = smmu_rd(VENICE_SMMU_GR0_SMR(i));
		if ((smr & VENICE_SMMU_SMR_VALID) == 0u) {
			if (free_smr == 0xffffffffu) {
				free_smr = i;
			}
			continue;
		}
		uint32_t s2cr = smmu_rd(VENICE_SMMU_GR0_S2CR(i));
		uint32_t type = (s2cr >> VENICE_SMMU_S2CR_TYPE_SHIFT) & VENICE_SMMU_S2CR_TYPE_MASK;
		uint32_t cb   = s2cr & VENICE_SMMU_S2CR_CBNDX_MASK;
		if (cb < num_cbs) {
			cb_used[cb] = 1u;
		}

		uint32_t mask = (smr >> VENICE_SMMU_SMR_MASK_SHIFT) & VENICE_SMMU_SMR_MASK_MASK;
		uint32_t id   = smr & VENICE_SMMU_SMR_ID_MASK;

		if ((VENICE_SMMU_SID_SDE_UNSEC & ~mask) == (id & ~mask) &&
		    g_venice.status.smmu_sde_smr_idx == 0xffffffffu) {
			g_venice.status.smmu_sde_smr_idx = i;
			g_venice.status.smmu_sde_cb_idx  = cb;
			if (type == VENICE_SMMU_S2CR_TYPE_TRANS && cb < num_cbs) {
				uint32_t sde_cb_off = (num_pages + cb) * pagesize;
				uint32_t sde_sctlr  = smmu_rd(sde_cb_off + VENICE_SMMU_CB_SCTLR);
				g_venice.status.smmu_sde_sctlr = sde_sctlr;
				g_venice.sde_s1_eligible = true;
				if (g_venice.opt_sde_smmu) {
					uint32_t sde_fsr = smmu_rd(sde_cb_off + VENICE_SMMU_CB_FSR);
					if ((sde_fsr & VENICE_SMMU_CB_FSR_ALL) != 0u) {
						smmu_wr(sde_cb_off + VENICE_SMMU_CB_FSR,
						    VENICE_SMMU_CB_FSR_ALL);
					}
					if ((sde_sctlr & VENICE_SMMU_CB_SCTLR_M) != 0u) {
						g_venice.sde_cb_off_saved  = sde_cb_off;
						g_venice.sde_orig_sctlr    = sde_sctlr;
						smmu_wr(sde_cb_off + VENICE_SMMU_CB_SCTLR,
						    sde_sctlr & ~VENICE_SMMU_CB_SCTLR_M);
						g_venice.sde_smmu_modified = true;
						g_venice.status.smmu_sde_sctlr =
						    smmu_rd(sde_cb_off + VENICE_SMMU_CB_SCTLR);
					}
				}
			}
		}

		if ((VENICE_SMMU_SID_HFI_ALT & ~mask) == (id & ~mask)) {
			if (type == VENICE_SMMU_S2CR_TYPE_BYPASS) {
				found_sid_15a4_bypass = true;
			} else if (type == VENICE_SMMU_S2CR_TYPE_TRANS && cb < num_cbs) {
				uint32_t alt_cb_off = (num_pages + cb) * pagesize;
				if ((smmu_rd(alt_cb_off + VENICE_SMMU_CB_SCTLR) & VENICE_SMMU_CB_SCTLR_M) == 0u) {
					found_sid_15a4_bypass = true;
				}
			}
		}

		if ((VENICE_SMMU_SID_HFI_CORE & ~mask) == (id & ~mask) &&
		    existing_hfi_smr == 0xffffffffu) {
			existing_hfi_smr = i;
		}
	}

	if (g_venice.use_slot18 || g_venice.use_uefi_clone) {
		venice_smmu_snapshot_smrs(num_smrs);
		g_venice.status.smmu_smr_idx = 0xffffffffu;
		g_venice.status.smmu_cb_idx  = 0xffffffffu;
		g_venice.status.smmu_sgfsr   = smmu_rd(VENICE_SMMU_GR0_SGFSR);
		if (found_sid_15a4_bypass) {
			venice_sde_smmu_install_s1(num_pages, num_cbs, pagesize);
			return 0;
		}
		return -VENICE_ENODEV;
	}

	uint32_t smr_idx = (existing_hfi_smr != 0xffffffffu) ? existing_hfi_smr : free_smr;
	if (smr_idx == 0xffffffffu) {
		return -VENICE_ENOMEM;
	}

	uint32_t cb_idx = 0xffffffffu;
	uint32_t orig_sctlr = 0u;
	for (uint32_t cb = 0u; cb < num_cbs; cb++) {
		if (cb_used[cb] != 0u) {
			continue;
		}
		uint32_t cand_off = (num_pages + cb) * pagesize;
		uint32_t cand_sctlr = smmu_rd(cand_off + VENICE_SMMU_CB_SCTLR);
		if ((cand_sctlr & VENICE_SMMU_CB_SCTLR_M) != 0u) {
			continue;
		}
		cb_idx = cb;
		orig_sctlr = cand_sctlr;
		break;
	}
	if (cb_idx == 0xffffffffu) {
		return -VENICE_ENOMEM;
	}

	uint32_t gr1_base = pagesize;
	uint32_t cb_off   = (num_pages + cb_idx) * pagesize;

	struct venice_smmu_saved *s = &g_venice.smmu;
	s->pagesize    = pagesize;
	s->num_pages   = num_pages;
	s->num_smrs    = num_smrs;
	s->num_cbs     = num_cbs;
	s->smr_idx     = smr_idx;
	s->cb_idx      = cb_idx;
	s->cb_off      = cb_off;
	s->orig_smr    = smmu_rd(VENICE_SMMU_GR0_SMR(smr_idx));
	s->orig_s2cr   = smmu_rd(VENICE_SMMU_GR0_S2CR(smr_idx));
	s->orig_sctlr  = orig_sctlr;
	s->orig_actlr  = smmu_rd(cb_off + VENICE_SMMU_CB_ACTLR);
	s->wrote_actlr = false;
	s->valid       = true;

	int pt_rc = venice_smmu_build_s1_tables();
	if (pt_rc != 0) {
		s->valid = false;
		return pt_rc;
	}

	const uint64_t ttbr0      = g_venice.pt_base_pa | ((uint64_t)cb_idx << 48);
	const uint32_t ttbr0_lo   = (uint32_t)(ttbr0 & 0xffffffffu);
	const uint32_t ttbr0_hi   = (uint32_t)(ttbr0 >> 32);
	const uint32_t want_s2cr  = (VENICE_SMMU_S2CR_TYPE_TRANS << VENICE_SMMU_S2CR_TYPE_SHIFT) | cb_idx;
	const uint32_t want_smr   = VENICE_SMMU_SMR_VALID | VENICE_SMMU_SID_HFI_CORE;

	smmu_wr(cb_off + VENICE_SMMU_CB_SCTLR, 0u);
	smmu_wr(gr1_base + VENICE_SMMU_GR1_CBA2R(cb_idx), VENICE_SMMU_CBA2R_VA64);
	smmu_wr(gr1_base + VENICE_SMMU_GR1_CBAR(cb_idx), VENICE_SMMU_CBAR_STAGE_1);
	if (g_venice.write_actlr) {
		smmu_wr(cb_off + VENICE_SMMU_CB_ACTLR, VENICE_SMMU_CB_ACTLR_HFI_VAL);
		s->wrote_actlr = true;
	}
	smmu_wr(cb_off + VENICE_SMMU_CB_TCR2, VENICE_SMMU_TCR2_VAL);
	smmu_wr(cb_off + VENICE_SMMU_CB_TCR, VENICE_SMMU_TCR_36_BITS);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR0_LO, ttbr0_lo);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR0_HI, ttbr0_hi);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR1_LO, 0u);
	smmu_wr(cb_off + VENICE_SMMU_CB_TTBR1_HI, 0u);
	smmu_wr(cb_off + VENICE_SMMU_CB_MAIR0, VENICE_SMMU_MAIR0_VAL);
	smmu_wr(cb_off + VENICE_SMMU_CB_MAIR1, 0u);
	smmu_wr(cb_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_CB_FSR_ALL);

	if (smmu_cb_tlbiasid_sync(cb_off, cb_idx) != 0) {
		venice_smmu_restore();
		return -VENICE_ETIMEDOUT;
	}

	smmu_wr(cb_off + VENICE_SMMU_CB_SCTLR, VENICE_SMMU_CB_SCTLR_EN_VAL);
	smmu_wr(VENICE_SMMU_GR0_S2CR(smr_idx), want_s2cr);
	smmu_wr(VENICE_SMMU_GR0_SMR(smr_idx), want_smr);

	uint32_t got_smr      = smmu_rd(VENICE_SMMU_GR0_SMR(smr_idx));
	uint32_t got_s2cr     = smmu_rd(VENICE_SMMU_GR0_S2CR(smr_idx));
	uint32_t got_sctlr    = smmu_rd(cb_off + VENICE_SMMU_CB_SCTLR);
	uint32_t got_ttbr0_lo = smmu_rd(cb_off + VENICE_SMMU_CB_TTBR0_LO);
	uint32_t got_ttbr0_hi = smmu_rd(cb_off + VENICE_SMMU_CB_TTBR0_HI);
	uint32_t got_tcr      = smmu_rd(cb_off + VENICE_SMMU_CB_TCR);
	uint32_t got_tcr2     = smmu_rd(cb_off + VENICE_SMMU_CB_TCR2);
	uint32_t got_actlr    = smmu_rd(cb_off + VENICE_SMMU_CB_ACTLR);

	g_venice.status.smmu_cb_tcr   = got_tcr;
	g_venice.status.smmu_cb_tcr2  = got_tcr2;
	g_venice.status.smmu_cb_actlr = got_actlr;
	g_venice.status.smmu_cb_sctlr = got_sctlr;
	g_venice.status.wrote_actlr   = s->wrote_actlr;
	venice_smmu_snapshot_smrs(num_smrs);

	if (got_smr != want_smr ||
	    (got_s2cr & 0x300ffu) != cb_idx ||
	    (got_sctlr & VENICE_SMMU_CB_SCTLR_M) == 0u ||
	    got_ttbr0_lo != ttbr0_lo ||
	    got_ttbr0_hi != ttbr0_hi ||
	    (got_tcr & 0x3fu) != VENICE_SMMU_TCR_T0SZ_36) {
		venice_smmu_restore();
		return -VENICE_EACCES;
	}

	g_venice.status.smmu_installed = true;
	g_venice.status.smmu_smr_idx   = smr_idx;
	g_venice.status.smmu_cb_idx    = cb_idx;
	venice_sde_smmu_install_s1(num_pages, num_cbs, pagesize);
	venice_smmu_snapshot_faults();
	return 0;
}

/* -------------------------------------------------------------------------
 * Read-Only UEFI Live HFI Vring Telemetry, uefi_dump=1 & uefi_tx_test=1
 * ------------------------------------------------------------------------- */
static uint8_t *
venice_ensure_uefi_lo_va(size_t min_size)
{
	if (g_venice.splash_va != NULL) {
		if (g_venice.uefi_va == NULL || g_venice.uefi_lo_size < VENICE_SIZE_UEFI_DUMP_LO) {
			g_venice.uefi_va      = g_venice.splash_va;
			g_venice.uefi_lo_size = (size_t)VENICE_SIZE_UEFI_DUMP_LO;
		}
		return g_venice.uefi_va;
	}
	if (g_venice.uefi_va != NULL && g_venice.uefi_lo_size >= min_size) {
		return g_venice.uefi_va;
	}
	size_t want = (min_size <= (size_t)VENICE_SIZE_UEFI_HFI_WINDOW)
	    ? (size_t)VENICE_SIZE_UEFI_HFI_WINDOW : (size_t)VENICE_SIZE_UEFI_DUMP_LO;
	uint8_t *va = (uint8_t *)venice_map_wcomb(VENICE_PHYS_UEFI_HFI_BASE, want);
	if (va != NULL) {
		g_venice.uefi_va      = va;
		g_venice.uefi_lo_size = want;
	}
	return g_venice.uefi_va;
}

static bool
venice_uefi_map_splash_slice(uint64_t pa, size_t len, const uint8_t **out_base, uint32_t *out_off)
{
	if (len == 0u || pa < VENICE_PHYS_SPLASH_REGION ||
	    len > (size_t)VENICE_SIZE_SPLASH_REGION ||
	    pa > VENICE_PHYS_FREE_SPLASH_END - (uint64_t)len) {
		return false;
	}
	if (g_venice.splash_va != NULL) {
		*out_base = g_venice.splash_va;
		*out_off  = (uint32_t)(pa - VENICE_PHYS_SPLASH_REGION);
		return true;
	}
	if (g_venice.uefi_va != NULL &&
	    pa >= VENICE_PHYS_UEFI_DUMP_LO_BASE &&
	    (uint64_t)len <= (uint64_t)g_venice.uefi_lo_size &&
	    pa <= VENICE_PHYS_UEFI_DUMP_LO_BASE + (uint64_t)g_venice.uefi_lo_size - (uint64_t)len) {
		*out_base = g_venice.uefi_va;
		*out_off  = (uint32_t)(pa - VENICE_PHYS_UEFI_DUMP_LO_BASE);
		return true;
	}
	if (g_venice.uefi_tail_va != NULL &&
	    pa >= VENICE_PHYS_UEFI_TAIL_BASE &&
	    (uint64_t)len <= VENICE_SIZE_UEFI_TAIL &&
	    pa <= VENICE_PHYS_UEFI_TAIL_BASE + VENICE_SIZE_UEFI_TAIL - (uint64_t)len) {
		*out_base = g_venice.uefi_tail_va;
		*out_off  = (uint32_t)(pa - VENICE_PHYS_UEFI_TAIL_BASE);
		return true;
	}
	uint64_t page_pa  = pa & ~UINT64_C(0xfff);
	uint64_t end_pa   = (pa + (uint64_t)len + UINT64_C(0xfff)) & ~UINT64_C(0xfff);
	uint64_t map_span = end_pa - page_pa;
	if (end_pa > VENICE_PHYS_FREE_SPLASH_END || map_span == 0u || map_span > UINT64_C(0x10000)) {
		return false;
	}
	const uint8_t *va = (const uint8_t *)venice_map_wcomb(page_pa, (size_t)map_span);
	if (va == NULL) {
		return false;
	}
	*out_base = va;
	*out_off  = (uint32_t)(pa - page_pa);
	return true;
}

static bool
venice_uefi_translate_iova(uint64_t iova, uint64_t min_span, uint64_t *out_pa)
{
	if ((iova >> 32) != 0u || min_span == 0u) {
		return false;
	}
	uint64_t pa = iova + (uint64_t)VENICE_HFI_SLOT18_DELTA;
	if (pa < VENICE_PHYS_SPLASH_REGION ||
	    min_span > (size_t)VENICE_SIZE_SPLASH_REGION ||
	    pa > VENICE_PHYS_FREE_SPLASH_END - min_span) {
		return false;
	}
	*out_pa = pa;
	return true;
}

static uint32_t
venice_uefi_probe_tx_cmd(uint64_t tx_iova, uint32_t tx_len)
{
	if (tx_len < 64u) {
		return 0u;
	}
	uint64_t tx_pa = 0u;
	if (!venice_uefi_translate_iova(tx_iova, 40u, &tx_pa)) {
		return 0u;
	}
	const uint8_t *buf_va = NULL;
	uint32_t off = 0u;
	if (!venice_uefi_map_splash_slice(tx_pa, 40u, &buf_va, &off)) {
		return 0u;
	}
	uint32_t num_pkts = venice_dma_rd32(buf_va, off + 0x1cu);
	if (num_pkts >= 1u && num_pkts <= 64u) {
		return venice_dma_rd32(buf_va, off + 36u);
	}
	return 0u;
}

static void
venice_uefi_inspect_channel(struct venice_uefi_chan_info *info)
{
	venice_ram_zero(info, sizeof(*info));

	uint8_t *base = venice_ensure_uefi_lo_va((size_t)VENICE_SIZE_UEFI_HFI_WINDOW);
	if (base == NULL) {
		return;
	}

	uint32_t tbl_ver     = venice_dma_rd32(base, 0x00u);
	uint32_t tbl_size    = venice_dma_rd32(base, 0x04u);
	uint32_t res_off     = venice_dma_rd32(base, 0x08u);
	uint32_t res_ent_sz  = venice_dma_rd32(base, 0x0cu);
	uint32_t num_res     = venice_dma_rd32(base, 0x10u);

	if (tbl_ver != 1u || tbl_size < 0x14u || num_res == 0u ||
	    res_off < 0x14u || res_ent_sz < 0x18u ||
	    res_off + res_ent_sz > VENICE_SIZE_UEFI_HFI_WINDOW) {
		return;
	}

	uint32_t ent_type   = venice_dma_rd32(base, res_off + 0x04u);
	uint32_t vq_iova_hi = venice_dma_rd32(base, res_off + 0x0cu);
	uint32_t vq_iova_lo = venice_dma_rd32(base, res_off + 0x10u);
	uint32_t vq_sz      = venice_dma_rd32(base, res_off + 0x14u);
	if (ent_type != 1u || vq_iova_hi != 0u || vq_iova_lo < 0x88c60000u) {
		return;
	}
	uint64_t vq_pa = (uint64_t)vq_iova_lo + (uint64_t)VENICE_HFI_SLOT18_DELTA;
	if (vq_pa < VENICE_PHYS_UEFI_HFI_BASE ||
	    vq_pa + sizeof(struct venice_hfi_vq_res_hdr) + sizeof(struct venice_hfi_vq_desc) >
	        VENICE_PHYS_UEFI_HFI_BASE + VENICE_SIZE_UEFI_HFI_WINDOW ||
	    vq_sz < sizeof(struct venice_hfi_vq_res_hdr) + sizeof(struct venice_hfi_vq_desc)) {
		return;
	}

	uint32_t vq_off = (uint32_t)(vq_pa - VENICE_PHYS_UEFI_HFI_BASE);
	uint32_t num_queues = venice_dma_rd32(base, vq_off + 0x08u);
	if (num_queues == 0u || num_queues > 4u) {
		return;
	}
	info->num_queues = num_queues;

	/* Select priority-0 queue if multiple queues exist, else queue 0 */
	uint32_t sel_idx = 0u;
	for (uint32_t q = 0u; q < num_queues; q++) {
		uint32_t vd_off = vq_off + (uint32_t)sizeof(struct venice_hfi_vq_res_hdr) +
		                  q * (uint32_t)sizeof(struct venice_hfi_vq_desc);
		if (vd_off + sizeof(struct venice_hfi_vq_desc) > VENICE_SIZE_UEFI_HFI_WINDOW) {
			break;
		}
		if (venice_dma_rd32(base, vd_off + 0x04u) == 0u) {
			sel_idx = q;
			break;
		}
	}

	uint32_t vd_off = vq_off + (uint32_t)sizeof(struct venice_hfi_vq_res_hdr) +
	                  sel_idx * (uint32_t)sizeof(struct venice_hfi_vq_desc);
	uint32_t dir         = venice_dma_rd32(base, vd_off + 0x08u);
	uint32_t total_descs = venice_dma_rd32(base, vd_off + 0x0cu);
	uint32_t vr_iova_lo  = venice_dma_rd32(base, vd_off + 0x10u);
	uint32_t vr_iova_hi  = venice_dma_rd32(base, vd_off + 0x14u);
	if (dir != VENICE_HFI_VQ_DIR_BIDIR || total_descs < 2u || (total_descs & 1u) != 0u ||
	    total_descs > 256u || vr_iova_hi != 0u || vr_iova_lo < 0x88c60000u) {
		return;
	}

	uint32_t num = total_descs >> 1;
	uint32_t vsz = venice_vring_size(num, VENICE_HFI_VRING_ALIGN);
	uint64_t tx_pa = (uint64_t)vr_iova_lo + (uint64_t)VENICE_HFI_SLOT18_DELTA;
	uint64_t rx_pa = tx_pa + (uint64_t)vsz;
	if (tx_pa < VENICE_PHYS_UEFI_HFI_BASE ||
	    rx_pa + (uint64_t)vsz > VENICE_PHYS_UEFI_HFI_BASE + VENICE_SIZE_UEFI_HFI_WINDOW) {
		return;
	}

	info->total_descs   = total_descs;
	info->vring_iova    = vr_iova_lo;
	info->num_per_dir   = num;
	info->tx_desc_off   = (uint32_t)(tx_pa - VENICE_PHYS_UEFI_HFI_BASE);
	info->tx_avail_off  = info->tx_desc_off + 16u * num;
	info->tx_used_off   = venice_vring_used_iova(vr_iova_lo, num, VENICE_HFI_VRING_ALIGN) -
	                      0x88c60000u;
	info->rx_desc_off   = (uint32_t)(rx_pa - VENICE_PHYS_UEFI_HFI_BASE);
	info->rx_avail_off  = info->rx_desc_off + 16u * num;
	info->rx_used_off   = venice_vring_used_iova(vr_iova_lo + vsz, num, VENICE_HFI_VRING_ALIGN) -
	                      0x88c60000u;
	info->rx_end_off    = info->tx_desc_off + vsz * 2u;

	info->tx_avail_pre = venice_dma_rd16(base, info->tx_avail_off + 2u);
	info->tx_used_pre  = venice_dma_rd16(base, info->tx_used_off + 2u);
	info->rx_avail_pre = venice_dma_rd16(base, info->rx_avail_off + 2u);
	info->rx_used_pre  = venice_dma_rd16(base, info->rx_used_off + 2u);
	info->valid        = true;

	if (info->tx_avail_pre > 0u) {
		uint16_t slot = (uint16_t)((info->tx_avail_pre - 1u) % (uint16_t)num);
		uint16_t did  = venice_dma_rd16(base, info->tx_avail_off + 4u + (uint32_t)slot * 2u);
		if ((uint32_t)did < num) {
			uint32_t doff = info->tx_desc_off + (uint32_t)did * 16u;
			uint64_t addr = venice_dma_rd64(base, doff + 0u);
			uint32_t len  = venice_dma_rd32(base, doff + 8u);
			if (addr <= UINT32_MAX) {
				info->last_tx_iova = (uint32_t)addr;
				info->last_tx_len  = len;
				info->last_tx_cmd  = venice_uefi_probe_tx_cmd(addr, len);
			}
		}
	}

	g_venice.status.uefi_ring_valid   = info->valid;
	g_venice.status.uefi_num_queues   = info->num_queues;
	g_venice.status.uefi_total_descs  = info->total_descs;
	g_venice.status.uefi_vring_iova   = info->vring_iova;
	g_venice.status.uefi_tx_avail_pre = info->tx_avail_pre;
	g_venice.status.uefi_tx_used_pre  = info->tx_used_pre;
	g_venice.status.uefi_rx_avail_pre = info->rx_avail_pre;
	g_venice.status.uefi_rx_used_pre  = info->rx_used_pre;
	g_venice.status.uefi_tx_used_post = info->tx_used_pre;
	g_venice.status.uefi_rx_used_post = info->rx_used_pre;
	g_venice.status.uefi_last_tx_iova = info->last_tx_iova;
	g_venice.status.uefi_last_tx_len  = info->last_tx_len;
	g_venice.status.uefi_last_tx_cmd  = info->last_tx_cmd;
}

static void
venice_hfi_write_hdr(uint8_t *tx_buf, uint32_t total_bytes, uint32_t buf_type,
                     uint16_t header_id, uint32_t seq, uint32_t client_id,
                     uint32_t num_packets)
{
	venice_ram_wr32(tx_buf, 0x00u, venice_hfi_buf_info(total_bytes, buf_type));
	venice_ram_wr32(tx_buf, 0x04u, venice_hfi_flags_id(0u, header_id));
	venice_ram_wr32(tx_buf, 0x10u, venice_hfi_seq_num(seq, client_id));
	venice_ram_wr32(tx_buf, 0x1cu, num_packets);
}

static void
venice_build_device_simple_pkt(uint8_t *tx_buf, uint32_t cmd, uint32_t seq, uint32_t client_id)
{
	const uint32_t total_bytes = (uint32_t)(sizeof(struct venice_hfi_header) + sizeof(struct venice_hfi_packet));
	venice_ram_zero(tx_buf, total_bytes);
	venice_hfi_write_hdr(tx_buf, total_bytes, VENICE_HFI_BUF_TYPE_DEVICE, 0u, seq, client_id, 1u);

	venice_ram_wr32(tx_buf, 32u + 0u,  venice_hfi_pkt_info(32u, VENICE_HFI_PAYLOAD_NONE));
	venice_ram_wr32(tx_buf, 32u + 4u,  cmd);
	venice_ram_wr32(tx_buf, 32u + 8u,  VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ |
	                                   VENICE_HFI_TX_NON_DISCARDABLE);
	venice_ram_wr32(tx_buf, 32u + 16u, seq);
}

static inline size_t
venice_pos_clamp(size_t pos, int wrote, size_t cap)
{
	if (wrote <= 0 || pos >= cap) {
		return (pos > cap) ? cap : pos;
	}
	size_t add = (size_t)wrote;
	return (add < cap - pos) ? (pos + add) : cap;
}

/* Strictly READ-ONLY: dumps UEFI res_tbl, vring TX/RX rings & descriptors, SWI/SMMU, and page scans */
static void
venice_uefi_dump_descs(const char *dir_name, const uint8_t *lo_va,
                       uint32_t desc_off, uint32_t num_per_dir)
{
	uint32_t cnt = (num_per_dir > 16u) ? 16u : num_per_dir;
	uint32_t empty_cnt = 0u;

	for (uint32_t i = 0u; i < cnt; i++) {
		uint32_t doff   = desc_off + i * 16u;
		uint64_t addr64 = venice_dma_rd64(lo_va, doff + 0u);
		uint32_t dlen   = venice_dma_rd32(lo_va, doff + 8u);
		uint16_t dflg   = venice_dma_rd16(lo_va, doff + 12u);

		if (addr64 == 0u && dlen == 0u && dflg == 0u) {
			empty_cnt++;
			continue;
		}

		uint64_t pa = 0u;
		uint32_t words[32];
		uint32_t nwords = 0u;
		bool any_nz = false;
		const uint8_t *buf_va = NULL;
		uint32_t buf_off = 0u;

		bool valid_iova = venice_uefi_translate_iova(addr64, 4u, &pa);
		if (valid_iova && dlen >= 4u) {
			uint64_t zone_end = (pa < VENICE_PHYS_UEFI_TAIL_BASE)
			    ? (VENICE_PHYS_UEFI_DUMP_LO_BASE + VENICE_SIZE_UEFI_DUMP_LO)
			    : VENICE_PHYS_FREE_SPLASH_END;
			uint32_t max_zone_words = (pa < zone_end)
			    ? (uint32_t)((zone_end - pa) / 4ULL) : 0u;
			uint32_t avail_words = dlen / 4u;
			if (avail_words > 32u) {
				avail_words = 32u;
			}
			if (avail_words > max_zone_words) {
				avail_words = max_zone_words;
			}
			if (avail_words > 0u &&
			    venice_uefi_map_splash_slice(pa, 4u, &buf_va, &buf_off)) {
				uint32_t w0 = venice_dma_rd32(buf_va, buf_off);
				uint32_t want_words = 12u;
				if (w0 != 0u) {
					uint32_t hdr_bytes = w0 & 0x00ffffffu;
					if (hdr_bytes >= 4u && hdr_bytes <= dlen) {
						want_words = (hdr_bytes + 3u) / 4u;
						if (want_words < 12u) {
							want_words = 12u;
						} else if (want_words > 32u) {
							want_words = 32u;
						}
					}
				}
				if (want_words > avail_words) {
					want_words = avail_words;
				}
				if (venice_uefi_map_splash_slice(pa, (size_t)want_words * 4u, &buf_va, &buf_off)) {
					nwords = want_words;
					for (uint32_t w = 0u; w < nwords; w++) {
						words[w] = venice_dma_rd32(buf_va, buf_off + w * 4u);
						if (words[w] != 0u) {
							any_nz = true;
						}
					}
				}
			}
		}

		char *line = g_venice.log_stage;
		size_t cap = sizeof(g_venice.log_stage) - 2u;
		size_t pos = venice_pos_clamp(0u, snprintf(line, cap,
		    "VENICE-UEFI-VRING: %s[%u]=(0x%llx,len=%u,flg=0x%x)",
		    dir_name, i, (unsigned long long)addr64, dlen, (uint32_t)dflg), cap);
		if (!valid_iova) {
			pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos, " oob"), cap);
		} else if (dlen < 4u || nwords == 0u) {
			pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos, " short_or_unmapped"), cap);
		} else if (!any_nz) {
			pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos, " pa=0x%llx zero",
			    (unsigned long long)pa), cap);
		} else {
			uint32_t first_end = (nwords > 12u) ? 12u : nwords;
			pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos, " pa=0x%llx w0..%u=",
			    (unsigned long long)pa, first_end - 1u), cap);
			for (uint32_t w = 0u; w < first_end && pos + 10u < cap; w++) {
				pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos, " %08x", words[w]), cap);
			}
		}
		venice_log_str(line);

		if (any_nz && nwords > 12u) {
			for (uint32_t base_w = 12u; base_w < nwords; base_w += 12u) {
				uint32_t end_w = (base_w + 12u <= nwords) ? (base_w + 12u) : nwords;
				size_t wpos = venice_pos_clamp(0u, snprintf(line, cap,
				    "VENICE-UEFI-VRING: %s[%u] w%u..%u=",
				    dir_name, i, base_w, end_w - 1u), cap);
				for (uint32_t w = base_w; w < end_w && wpos + 10u < cap; w++) {
					wpos = venice_pos_clamp(wpos, snprintf(line + wpos, cap - wpos,
					    " %08x", words[w]), cap);
				}
				venice_log_str(line);
			}
		}
	}
	if (empty_cnt > 0u) {
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-UEFI-VRING: %s empty_slots=%u/%u", dir_name, empty_cnt, cnt);
		venice_log_str(g_venice.log_stage);
	}
}

static void
venice_uefi_dump_ring_indices(const char *tag, const uint8_t *lo_va,
                              uint32_t avail_off, uint32_t used_off, uint32_t num_per_dir)
{
	uint32_t cnt = (num_per_dir > 16u) ? 16u : num_per_dir;
	uint16_t aidx = venice_dma_rd16(lo_va, avail_off + 2u);
	uint16_t uidx = venice_dma_rd16(lo_va, used_off + 2u);
	char *line = g_venice.log_stage;
	size_t cap = sizeof(g_venice.log_stage) - 2u;
	size_t pos = venice_pos_clamp(0u, snprintf(line, cap,
	    "VENICE-UEFI-VRING: %s avail_idx=%u [", tag, (uint32_t)aidx), cap);
	for (uint32_t i = 0u; i < cnt && pos + 8u < cap; i++) {
		uint16_t v = venice_dma_rd16(lo_va, avail_off + 4u + i * 2u);
		pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos,
		    i == 0u ? "%u" : ",%u", (uint32_t)v), cap);
	}
	pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos,
	    "] used_idx=%u [", (uint32_t)uidx), cap);
	for (uint32_t i = 0u; i < cnt && pos + 16u < cap; i++) {
		uint32_t eoff = used_off + 4u + i * 8u;
		uint32_t id  = venice_dma_rd32(lo_va, eoff + 0u);
		uint32_t len = venice_dma_rd32(lo_va, eoff + 4u);
		pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos,
		    i == 0u ? "(%u,%u)" : ",(%u,%u)", id, len), cap);
	}
	if (pos + 2u < cap) {
		line[pos++] = ']';
		line[pos] = '\0';
	}
	venice_log_str(line);
}

static uint32_t
venice_uefi_scan_nz_pages(const char *zone_name, const uint8_t *va,
                          uint64_t base_pa, uint32_t num_pages)
{
	uint32_t nz_cnt = 0u;

	if (va == NULL) {
		return 0u;
	}
	for (uint32_t pg = 0u; pg < num_pages; pg++) {
		uint32_t pg_off = pg * 0x1000u;
		bool any_nz = false;
		for (uint32_t w = 0u; w < 1024u; w++) {
			if (venice_dma_rd32(va, pg_off + w * 4u) != 0u) {
				any_nz = true;
				break;
			}
		}
		if (!any_nz) {
			continue;
		}
		nz_cnt++;
		uint32_t w0 = venice_dma_rd32(va, pg_off + 0x00u);
		uint32_t w1 = venice_dma_rd32(va, pg_off + 0x04u);
		uint32_t w2 = venice_dma_rd32(va, pg_off + 0x08u);
		uint32_t w3 = venice_dma_rd32(va, pg_off + 0x0cu);
		uint32_t w4 = venice_dma_rd32(va, pg_off + 0x10u);
		uint32_t w5 = venice_dma_rd32(va, pg_off + 0x14u);
		uint32_t w6 = venice_dma_rd32(va, pg_off + 0x18u);
		uint32_t w7 = venice_dma_rd32(va, pg_off + 0x1cu);
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-UEFI-PG: zone=%s pa=0x%llx off=0x%x w0..7= %08x %08x %08x %08x %08x %08x %08x %08x",
		    zone_name, (unsigned long long)(base_pa + (uint64_t)pg_off), pg_off,
		    w0, w1, w2, w3, w4, w5, w6, w7);
		venice_log_str(g_venice.log_stage);
	}
	return nz_cnt;
}

static void
venice_uefi_dump_run(void)
{
	g_venice.status.tried_uefi_dump = true;

	uint8_t *lo_va = venice_ensure_uefi_lo_va((size_t)VENICE_SIZE_UEFI_DUMP_LO);
	if (g_venice.uefi_tail_va == NULL) {
		if (g_venice.splash_va != NULL) {
			g_venice.uefi_tail_va = g_venice.splash_va +
			    (size_t)(VENICE_PHYS_UEFI_TAIL_BASE - VENICE_PHYS_SPLASH_REGION);
		} else {
			g_venice.uefi_tail_va = (uint8_t *)venice_map_wcomb(
			    VENICE_PHYS_UEFI_TAIL_BASE, (size_t)VENICE_SIZE_UEFI_TAIL);
		}
	}

	struct venice_uefi_chan_info *uinfo = &g_venice.audit_uinfo;
	venice_uefi_inspect_channel(uinfo);

	/* 1. Read-only SWI_DEV0 + APPS SMMU SID 0x15a4 / 0x15a3 audit (ZERO writes!) */
	uint32_t swi_offs[16];
	uint32_t swi_vals[16];
	uint32_t swi_nz_cnt = 0u;
	uint32_t sgfsr = 0u, s15a4_smr = 0u, s15a4_s2cr = 0u, s15a3_smr = 0u, s15a3_s2cr = 0u;
	uint32_t cb15a4 = 0xffffffffu, cb_sctlr = 0u, cb_tcr = 0u, cb_ttbr0 = 0u, cb_fsr = 0u;

	if (venice_ensure_mmio_mapped(false) == 0) {
		for (uint32_t off = 0u; off < 0x20u; off += 4u) {
			uint32_t v = swi_rd(off);
			if (v != 0u && swi_nz_cnt < 16u) {
				swi_offs[swi_nz_cnt] = off;
				swi_vals[swi_nz_cnt] = v;
				swi_nz_cnt++;
			}
		}

		uint32_t idr0 = smmu_rd(VENICE_SMMU_GR0_IDR0);
		uint32_t idr1 = smmu_rd(VENICE_SMMU_GR0_IDR1);
		uint32_t nsmr = idr0 & 0xffu;
		uint32_t ncbs = idr1 & 0xffu;
		uint32_t psz  = (idr1 & (1u << 31)) ? 65536u : 4096u;
		uint32_t npgs = 1u << (((idr1 >> 28) & 7u) + 1u);
		sgfsr = smmu_rd(VENICE_SMMU_GR0_SGFSR);
		if (psz == 4096u && nsmr <= 160u && ncbs <= 128u &&
		    ((uint64_t)(npgs + ncbs) * (uint64_t)psz) <= VENICE_SIZE_APPS_SMMU) {
			for (uint32_t i = 0u; i < nsmr && VENICE_SMMU_GR0_SMR(i) < 0xc00u; i++) {
				uint32_t smr = smmu_rd(VENICE_SMMU_GR0_SMR(i));
				if ((smr & VENICE_SMMU_SMR_VALID) == 0u) {
					continue;
				}
				uint32_t mask = (smr >> VENICE_SMMU_SMR_MASK_SHIFT) & VENICE_SMMU_SMR_MASK_MASK;
				uint32_t id   = smr & VENICE_SMMU_SMR_ID_MASK;
				uint32_t s2cr = smmu_rd(VENICE_SMMU_GR0_S2CR(i));
				if ((VENICE_SMMU_SID_HFI_CORE & ~mask) == (id & ~mask)) {
					s15a3_smr  = smr;
					s15a3_s2cr = s2cr;
				}
				if ((VENICE_SMMU_SID_HFI_ALT & ~mask) == (id & ~mask) && cb15a4 == 0xffffffffu) {
					s15a4_smr  = smr;
					s15a4_s2cr = s2cr;
					cb15a4 = s2cr & VENICE_SMMU_S2CR_CBNDX_MASK;
					if (cb15a4 < ncbs) {
						uint32_t cboff = (npgs + cb15a4) * psz;
						cb_sctlr = smmu_rd(cboff + VENICE_SMMU_CB_SCTLR);
						cb_tcr   = smmu_rd(cboff + VENICE_SMMU_CB_TCR);
						cb_ttbr0 = smmu_rd(cboff + VENICE_SMMU_CB_TTBR0_LO);
						cb_fsr   = smmu_rd(cboff + VENICE_SMMU_CB_FSR);
					}
				}
			}
		}
	}

	/* 2. Print VENICE-UEFI-RTBL: first 24 uint32_t words of 0xf8c60000 + non-zero SWI regs */
	if (lo_va != NULL) {
		uint32_t rw[24];
		for (uint32_t i = 0u; i < 24u; i++) {
			rw[i] = venice_dma_rd32(lo_va, i * 4u);
		}
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-UEFI-RTBL: w0..11= %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x",
		    rw[0], rw[1], rw[2], rw[3], rw[4], rw[5], rw[6], rw[7], rw[8], rw[9], rw[10], rw[11]);
		venice_log_str(g_venice.log_stage);

		char *line = g_venice.log_stage;
		size_t cap = sizeof(g_venice.log_stage) - 2u;
		size_t pos = venice_pos_clamp(0u, snprintf(line, cap,
		    "VENICE-UEFI-RTBL: w12..23= %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x swi0_nz(%u)=",
		    rw[12], rw[13], rw[14], rw[15], rw[16], rw[17], rw[18], rw[19], rw[20], rw[21], rw[22], rw[23],
		    swi_nz_cnt), cap);
		for (uint32_t k = 0u; k < swi_nz_cnt && pos + 18u < cap; k++) {
			pos = venice_pos_clamp(pos, snprintf(line + pos, cap - pos,
			    " +0x%02x:%08x", swi_offs[k], swi_vals[k]), cap);
		}
		venice_log_str(line);
	}

	if (lo_va != NULL) {
		uint32_t vw[VENICE_SIZE_UEFI_VQRES_BYTES / 4u];
		for (uint32_t i = 0u; i < (VENICE_SIZE_UEFI_VQRES_BYTES / 4u); i++) {
			vw[i] = venice_dma_rd32(lo_va, VENICE_HFI_OFF_VQ_RES + i * 4u);
		}
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-UEFI-VQRES: w0..11= %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x",
		    vw[0], vw[1], vw[2], vw[3], vw[4], vw[5], vw[6], vw[7], vw[8], vw[9], vw[10], vw[11]);
		venice_log_str(g_venice.log_stage);
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-UEFI-VQRES: w12..18= %08x %08x %08x %08x %08x %08x %08x",
		    vw[12], vw[13], vw[14], vw[15], vw[16], vw[17], vw[18]);
		venice_log_str(g_venice.log_stage);
	}

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-UEFI-SMMU: swi_pa=0x09c61000 sgfsr=0x%x s15a4=(smr=0x%x,s2cr=0x%x,cb=%u,sctlr=0x%x,tcr=0x%x,ttbr0=0x%x,fsr=0x%x) s15a3=(smr=0x%x,s2cr=0x%x)",
	    sgfsr, s15a4_smr, s15a4_s2cr, cb15a4, cb_sctlr, cb_tcr, cb_ttbr0, cb_fsr, s15a3_smr, s15a3_s2cr);
	venice_log_str(g_venice.log_stage);

	/* 3. Print VENICE-UEFI-VRING: avail/used rings & TX/RX descriptors + 12 words */
	if (!uinfo->valid || lo_va == NULL) {
		venice_log_str("VENICE-UEFI-VRING: valid=0");
	} else {
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-UEFI-VRING: valid=1 nq=%u total=%u per_dir=%u vr=0x%x tx=%u/%u rx=%u/%u last_tx=(0x%x,len=%u,cmd=0x%08x)",
		    uinfo->num_queues, uinfo->total_descs, uinfo->num_per_dir, uinfo->vring_iova,
		    uinfo->tx_avail_pre, uinfo->tx_used_pre, uinfo->rx_avail_pre, uinfo->rx_used_pre,
		    uinfo->last_tx_iova, uinfo->last_tx_len, uinfo->last_tx_cmd);
		venice_log_str(g_venice.log_stage);

		venice_uefi_dump_ring_indices("tx", lo_va, uinfo->tx_avail_off, uinfo->tx_used_off, uinfo->num_per_dir);
		venice_uefi_dump_ring_indices("rx", lo_va, uinfo->rx_avail_off, uinfo->rx_used_off, uinfo->num_per_dir);
		venice_uefi_dump_descs("tx", lo_va, uinfo->tx_desc_off, uinfo->num_per_dir);
		venice_uefi_dump_descs("rx", lo_va, uinfo->rx_desc_off, uinfo->num_per_dir);
	}

	/* 4. Exact 4 KiB page scan over 0xf8c60000..0xf8c80000 (32 pgs) & 0xfb75c000..0xfb760000 (4 tail pgs) */
	uint32_t lo_nz   = venice_uefi_scan_nz_pages("lo", lo_va, VENICE_PHYS_UEFI_DUMP_LO_BASE,
	    VENICE_SIZE_UEFI_SCAN_LO / 0x1000u);
	uint32_t tail_nz = venice_uefi_scan_nz_pages("tail", g_venice.uefi_tail_va, VENICE_PHYS_UEFI_TAIL_BASE,
	    (uint32_t)(VENICE_SIZE_UEFI_TAIL / 0x1000u));
	g_venice.status.uefi_dump_lo_nz_pages   = lo_nz;
	g_venice.status.uefi_dump_tail_nz_pages = tail_nz;

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-UEFI-SCAN: lo_nz=%u/32(0xf8c60000..0xf8c80000) tail_nz=%u/4(0xfb75c000..0xfb760000)",
	    lo_nz, tail_nz);
	venice_log_str(g_venice.log_stage);
}

static bool
venice_uefi_pa_overlaps(uint64_t a, uint64_t a_len, uint64_t b, uint64_t b_len)
{
	return (a < b + b_len) && (b < a + a_len);
}

/* Locate an existing UEFI-mapped TX descriptor buffer in [0xf8c62000..0xf8c90000) without touching 0x88ff0000 */
static int
venice_uefi_find_tx_buf(const struct venice_uefi_chan_info *info, uint16_t *out_did,
                        uint32_t *out_iova, uint64_t *out_pa)
{
	const uint8_t *base = venice_ensure_uefi_lo_va((size_t)VENICE_SIZE_UEFI_DUMP_LO);
	if (base == NULL || !info->valid || info->num_per_dir == 0u) {
		return -VENICE_ENODEV;
	}

	uint32_t num = info->num_per_dir;
	if (num > 16u) {
		num = 16u;
	}
	uint64_t vr_lo = VENICE_PHYS_UEFI_HFI_BASE + (uint64_t)info->tx_desc_off;
	uint64_t vr_sz = (uint64_t)(info->rx_end_off - info->tx_desc_off);

	uint16_t cands[18];
	uint32_t ncand = 0u;
	uint16_t slot_cur  = (uint16_t)(info->tx_avail_pre % (uint16_t)info->num_per_dir);
	uint16_t slot_prev = (info->tx_avail_pre > 0u)
	    ? (uint16_t)((info->tx_avail_pre - 1u) % (uint16_t)info->num_per_dir) : 0u;
	uint16_t did_cur   = venice_dma_rd16(base, info->tx_avail_off + 4u + (uint32_t)slot_cur * 2u);
	uint16_t did_prev  = venice_dma_rd16(base, info->tx_avail_off + 4u + (uint32_t)slot_prev * 2u);
	if (did_cur < num) {
		cands[ncand++] = did_cur;
	}
	if (did_prev < num && did_prev != did_cur) {
		cands[ncand++] = did_prev;
	}
	for (uint32_t d = 0u; d < num; d++) {
		cands[ncand++] = (uint16_t)d;
	}

	for (uint32_t c = 0u; c < ncand; c++) {
		uint16_t did = cands[c];
		uint32_t doff = info->tx_desc_off + (uint32_t)did * 16u;
		uint64_t addr64 = venice_dma_rd64(base, doff + 0u);
		uint32_t dlen   = venice_dma_rd32(base, doff + 8u);
		if (dlen < 64u || (addr64 >> 32) != 0u) {
			continue;
		}
		uint64_t pa = addr64 + (uint64_t)VENICE_HFI_SLOT18_DELTA;
		if (pa < VENICE_PHYS_UEFI_HFI_BASE + UINT64_C(0x2000) ||
		    pa > VENICE_PHYS_UEFI_DUMP_LO_BASE + VENICE_SIZE_UEFI_DUMP_LO - UINT64_C(64)) {
			continue;
		}
		if (venice_uefi_pa_overlaps(pa, 64u, vr_lo, vr_sz)) {
			continue;
		}
		bool hits_rx = false;
		for (uint32_t r = 0u; r < num; r++) {
			uint32_t rdoff = info->rx_desc_off + r * 16u;
			uint64_t raddr = venice_dma_rd64(base, rdoff + 0u);
			uint32_t rlen  = venice_dma_rd32(base, rdoff + 8u);
			if (rlen > 0u && (raddr >> 32) == 0u) {
				uint64_t rpa = raddr + (uint64_t)VENICE_HFI_SLOT18_DELTA;
				if (venice_uefi_pa_overlaps(pa, 64u, rpa, (uint64_t)rlen)) {
					hits_rx = true;
					break;
				}
			}
		}
		if (hits_rx) {
			continue;
		}
		*out_did  = did;
		*out_iova = (uint32_t)addr64;
		*out_pa   = pa;
		return 0;
	}
	return -VENICE_ENODEV;
}

static int
venice_uefi_tx_channel_once(const struct venice_uefi_chan_info *info, uint32_t cmd,
                            bool skip_if_already_deinit, bool disable_ipcc_after,
                            uint32_t *out_iova, uint32_t *out_rx_cmd, uint32_t *out_rx_flags)
{
	if (out_iova != NULL)     *out_iova = 0u;
	if (out_rx_cmd != NULL)   *out_rx_cmd = 0u;
	if (out_rx_flags != NULL) *out_rx_flags = 0u;

	if (venice_ensure_mmio_mapped(false) != 0) {
		return -VENICE_ENOMEM;
	}
	uint8_t *base = venice_ensure_uefi_lo_va((size_t)VENICE_SIZE_UEFI_DUMP_LO);
	if (!info->valid || base == NULL) {
		return -VENICE_ENODEV;
	}
	if (skip_if_already_deinit && info->last_tx_cmd == VENICE_HFI_CMD_DEVICE_DEINIT) {
		return 0;
	}

	uint16_t did = 0u;
	uint32_t tx_iova = 0u;
	uint64_t tx_pa = 0u;
	int rc = venice_uefi_find_tx_buf(info, &did, &tx_iova, &tx_pa);
	if (rc != 0) {
		return rc;
	}
	if (out_iova != NULL) {
		*out_iova = tx_iova;
	}

	uint8_t *tx_va = base + (size_t)(tx_pa - VENICE_PHYS_UEFI_DUMP_LO_BASE);

	ipcc_wr(VENICE_IPCC_REG_ENABLE, VENICE_IPCC_WORD_DCP_POWER);
	ipcc_wr(VENICE_IPCC_REG_ENABLE, VENICE_IPCC_WORD_DCP_XFER);
	g_venice.ipcc_enabled = true;
	ipcc_drain_dcp_signals();

	uint32_t orig_pwr = swi_rd(VENICE_SWI_REG_POWER_CTRL);
	swi_wr(VENICE_SWI_REG_POWER_CTRL, orig_pwr & ~VENICE_SWI_POWER_OFF_BIT);
	uint32_t obs_pwr = venice_ipcc_obs_snapshot(VENICE_IPCC_WORD_DCP_POWER);
	ipcc_wr(VENICE_IPCC_REG_SEND, VENICE_IPCC_WORD_DCP_POWER);
	rc = ipcc_wait_observed_fwd(VENICE_IPCC_WORD_DCP_POWER, 300000u, false, NULL, true, obs_pwr);
	if (rc != 0) {
		swi_wr(VENICE_SWI_REG_POWER_CTRL, orig_pwr);
		if (disable_ipcc_after) {
			ipcc_drain_dcp_signals();
			ipcc_wr(VENICE_IPCC_REG_DISABLE, VENICE_IPCC_WORD_DCP_POWER);
			ipcc_wr(VENICE_IPCC_REG_DISABLE, VENICE_IPCC_WORD_DCP_XFER);
			g_venice.ipcc_enabled = false;
		}
		return rc;
	}

	uint32_t seq = ++g_venice.seq_id;
	venice_build_device_simple_pkt(g_venice.tx_stage, cmd, seq, VENICE_HFI_CLIENT_ID_UEFI);
	venice_dma_copy_to(tx_va, g_venice.tx_stage, 64u);
	venice_cache_clean(tx_va, 64u);

	uint16_t slot = (uint16_t)(info->tx_avail_pre % (uint16_t)info->num_per_dir);
	uint32_t doff = info->tx_desc_off + (uint32_t)did * 16u;
	venice_dma_wr64(base, doff + 0u, (uint64_t)tx_iova);
	venice_dma_wr32(base, doff + 8u, 64u);
	venice_dma_wr16(base, doff + 12u, 0u);
	venice_dma_wr16(base, doff + 14u, 0u);

	venice_dma_wr16(base, info->tx_avail_off + 4u + (uint32_t)slot * 2u, did);
	venice_barrier();
	venice_dma_wr16(base, info->tx_avail_off + 2u, (uint16_t)(info->tx_avail_pre + 1u));
	uint32_t vr_sz = venice_vring_size(info->num_per_dir, VENICE_HFI_VRING_ALIGN);
	venice_cache_clean(base + info->tx_desc_off, vr_sz);
	venice_barrier();

	ipcc_wr(VENICE_IPCC_REG_SEND, VENICE_IPCC_WORD_DCP_XFER);

	rc = -VENICE_ETIMEDOUT;
	uint64_t start = venice_now_us();
	uint16_t rx_seen = info->rx_used_pre;
	uint16_t rx_avail_cur = info->rx_avail_pre;
	for (;;) {
		uint32_t w = ipcc_read_recv_tracked();
		if (w == VENICE_IPCC_WORD_DCP_XFER || w == VENICE_IPCC_WORD_DCP_POWER) {
			ipcc_wr(VENICE_IPCC_REG_CLEAR, w);
		}
		venice_barrier();
		uint16_t rx_used_now = venice_dma_rd16(base, info->rx_used_off + 2u);
		while (rx_seen != rx_used_now) {
			uint16_t rpos = (uint16_t)(rx_seen % (uint16_t)info->num_per_dir);
			uint32_t eoff = info->rx_used_off + 4u + (uint32_t)rpos * 8u;
			uint32_t rdid = venice_dma_rd32(base, eoff + 0u);
			uint32_t rlen = venice_dma_rd32(base, eoff + 4u);
			rx_seen++;
			if (rdid < info->num_per_dir) {
				uint32_t rdoff = info->rx_desc_off + rdid * 16u;
				uint64_t raddr = venice_dma_rd64(base, rdoff + 0u);
				uint64_t rpa = 0u;
				const uint8_t *rva = NULL;
				uint32_t roff = 0u;
				if (rlen >= 64u &&
				    venice_uefi_translate_iova(raddr, 64u, &rpa) &&
				    venice_uefi_map_splash_slice(rpa, 64u, &rva, &roff)) {
					uint32_t n_pkts = venice_dma_rd32(rva, roff + 0x1cu);
					uint32_t rx_c   = (n_pkts >= 1u) ? venice_dma_rd32(rva, roff + 36u) : 0u;
					uint32_t rx_flg = (n_pkts >= 1u) ? venice_dma_rd32(rva, roff + 40u) : 0u;
					if (out_rx_cmd != NULL)   *out_rx_cmd = rx_c;
					if (out_rx_flags != NULL) *out_rx_flags = rx_flg;
					if (rx_c == cmd) {
						rc = ((rx_flg & (VENICE_HFI_RX_DEV_ERR | VENICE_HFI_RX_SYS_ERR)) != 0u)
						    ? -VENICE_EIO : 0;
					}
				}
				uint16_t aslot = (uint16_t)(rx_avail_cur % (uint16_t)info->num_per_dir);
				venice_dma_wr16(base, info->rx_avail_off + 4u + (uint32_t)aslot * 2u, (uint16_t)rdid);
				venice_barrier();
				rx_avail_cur++;
				venice_dma_wr16(base, info->rx_avail_off + 2u, rx_avail_cur);
			}
		}
		if (rc != -VENICE_ETIMEDOUT) {
			break;
		}
		if ((venice_now_us() - start) >= UINT64_C(50000)) {
			break;
		}
		venice_udelay(50u);
	}

	g_venice.status.uefi_tx_used_post = venice_dma_rd16(base, info->tx_used_off + 2u);
	g_venice.status.uefi_rx_used_post = venice_dma_rd16(base, info->rx_used_off + 2u);

	swi_wr(VENICE_SWI_REG_POWER_CTRL, orig_pwr | VENICE_SWI_POWER_OFF_BIT);
	uint32_t obs_poff = venice_ipcc_obs_snapshot(VENICE_IPCC_WORD_DCP_POWER);
	ipcc_wr(VENICE_IPCC_REG_SEND, VENICE_IPCC_WORD_DCP_POWER);
	(void)ipcc_wait_observed_fwd(VENICE_IPCC_WORD_DCP_POWER, 30000u, false, NULL, true, obs_poff);
	swi_wr(VENICE_SWI_REG_POWER_CTRL, orig_pwr);

	if (disable_ipcc_after) {
		ipcc_drain_dcp_signals();
		ipcc_wr(VENICE_IPCC_REG_DISABLE, VENICE_IPCC_WORD_DCP_POWER);
		ipcc_wr(VENICE_IPCC_REG_DISABLE, VENICE_IPCC_WORD_DCP_XFER);
		g_venice.ipcc_enabled = false;
	}

	return rc;
}

static int
venice_uefi_send_deinit(const struct venice_uefi_chan_info *info)
{
	g_venice.status.tried_uefi_deinit = true;
	uint32_t used_iova = 0u, rx_cmd = 0u, rx_flg = 0u;
	int rc = venice_uefi_tx_channel_once(info, VENICE_HFI_CMD_DEVICE_DEINIT,
	    true, false, &used_iova, &rx_cmd, &rx_flg);
	g_venice.status.uefi_deinit_rc = rc;
	if (used_iova != 0u) {
		g_venice.status.uefi_tx_test_iova = used_iova;
	}
	return rc;
}

static void
venice_uefi_tx_test_run(void)
{
	struct venice_uefi_chan_info *uinfo = &g_venice.audit_uinfo;
	venice_uefi_inspect_channel(uinfo);

	uint32_t used_iova = 0u, rx_cmd = 0u, rx_flg = 0u;
	g_venice.status.tried_uefi_tx_test = true;
	g_venice.status.uefi_tx_test_cmd   = VENICE_HFI_CMD_DEVICE_DEINIT;
	int rc = venice_uefi_tx_channel_once(uinfo, VENICE_HFI_CMD_DEVICE_DEINIT,
	    false, true, &used_iova, &rx_cmd, &rx_flg);
	g_venice.status.uefi_tx_test_rc       = rc;
	g_venice.status.uefi_tx_test_iova     = used_iova;
	g_venice.status.uefi_tx_test_rx_cmd   = rx_cmd;
	g_venice.status.uefi_tx_test_rx_flags = rx_flg;

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-UEFI-TX-TEST: rc=%d cmd=0x%08x buf_iova=0x%x valid=%u tx=%u/%u->%u rx=%u/%u->%u rx_cmd=0x%08x rx_flg=0x%x",
	    rc, VENICE_HFI_CMD_DEVICE_DEINIT, used_iova,
	    uinfo->valid ? 1u : 0u,
	    uinfo->tx_avail_pre, uinfo->tx_used_pre, g_venice.status.uefi_tx_used_post,
	    uinfo->rx_avail_pre, uinfo->rx_used_pre, g_venice.status.uefi_rx_used_post,
	    rx_cmd, rx_flg);
	venice_log_str(g_venice.log_stage);
}

/* -------------------------------------------------------------------------
 * HFI Resource Table & Split Virtqueues Initialization (4q msmxxxx_data or 1q)
 * ------------------------------------------------------------------------- */
static void
venice_init_res_tbl_and_vrings(void)
{
	uint8_t *base = g_venice.hfi_va;
	const uint32_t iova_base = g_venice.hfi_iova_base;
	const bool use_clone = (g_venice.backing_mode == VENICE_BACKING_UEFI_CLONE);
	const bool use_1q = use_clone || g_venice.use_1q;
	const uint32_t nq = use_1q ? 1u : VENICE_HFI_NUM_HLOS_QUEUES;
	const uint32_t clone_span = VENICE_HFI_UEFI_CLONE_POOL_OFF +
	                            16u * VENICE_HFI_UEFI_CLONE_BUF_SIZE;

	if (use_clone) {
		venice_dma_zero(base + VENICE_HFI_OFF_RES_TBL, clone_span);
	} else {
		venice_dma_zero(base + VENICE_HFI_OFF_RES_TBL, VENICE_HFI_OFF_BUF_POOL);
		if (g_venice.backing_mode == VENICE_BACKING_SPLASH) {
			venice_dma_zero(base + VENICE_HFI_OFF_TRACE_EVENTS, VENICE_HFI_SIZE_TRACE_EVENTS);
			venice_dma_zero(base + VENICE_HFI_OFF_LOG_BUFFER, VENICE_HFI_SIZE_LOG_BUFFER);
		} else {
			venice_dma_zero(base + VENICE_HFI_COMPACT_OFF_TRACE, VENICE_HFI_SIZE_TRACE_EVENTS);
			venice_dma_zero(base + VENICE_HFI_COMPACT_OFF_LOG, VENICE_HFI_SIZE_LOG_BUFFER);
		}
	}

	struct venice_hfi_res_tbl_hdr tbl;
	venice_ram_zero(&tbl, sizeof(tbl));
	tbl.version        = 1u;
	tbl.size           = (uint32_t)sizeof(struct venice_hfi_res_tbl_hdr);
	tbl.res_hdr_offset = (uint32_t)sizeof(struct venice_hfi_res_tbl_hdr);
	tbl.res_hdr_size   = (uint32_t)sizeof(struct venice_hfi_res_entry_hdr);
	tbl.num_resources  = 1u;

	struct venice_hfi_res_entry_hdr ent;
	venice_ram_zero(&ent, sizeof(ent));
	ent.version  = 1u;
	ent.res_type = 1u;
	ent.flags    = 1u;
	ent.addr_hi  = 0u;
	ent.addr_lo  = iova_base + VENICE_HFI_OFF_VQ_RES;
	ent.res_size = (uint32_t)(sizeof(struct venice_hfi_vq_res_hdr) +
	               nq * sizeof(struct venice_hfi_vq_desc)); /* 4q: 0x10c, 1q: 0x4c */

	venice_dma_copy_to(base + VENICE_HFI_OFF_RES_TBL, &tbl, sizeof(tbl));
	venice_dma_copy_to(base + VENICE_HFI_OFF_RES_TBL + sizeof(tbl), &ent, sizeof(ent));

	struct venice_hfi_vq_res_hdr vq_hdr;
	venice_ram_zero(&vq_hdr, sizeof(vq_hdr));
	vq_hdr.version    = use_1q ? 0u : 1u;
	vq_hdr.reserved   = 0u;
	vq_hdr.num_queues = nq;
	venice_dma_copy_to(base + VENICE_HFI_OFF_VQ_RES, &vq_hdr, sizeof(vq_hdr));

	/* Stock msm_hfi_core.ko msmxxxx_data (4q) vs UEFI-identical 1q (Q0 prio=0 8+8 4K) */
	const uint32_t prios_4q[4]     = { 1u, 2u, 0u, 3u };
	const uint32_t num_dir_4q[4]   = { VENICE_Q0_DESCS, VENICE_Q1_DESCS, VENICE_Q2_DESCS, VENICE_Q3_DESCS };
	const uint32_t buf_sz_4q[4]    = { VENICE_Q0_BUF_SIZE, VENICE_Q1_BUF_SIZE, VENICE_Q2_BUF_SIZE, VENICE_Q3_BUF_SIZE };
	const uint32_t vring_off_4q[4] = {
		VENICE_HFI_OFF_VQ0_VRING,
		VENICE_HFI_OFF_VQ1_VRING,
		VENICE_HFI_OFF_VQ2_VRING,
		VENICE_HFI_OFF_VQ3_VRING,
	};
	const uint32_t pool_off_4q[4] = {
		VENICE_Q0_POOL_OFF,
		VENICE_Q1_POOL_OFF,
		VENICE_Q2_POOL_OFF,
		VENICE_Q3_POOL_OFF,
	};

	for (uint32_t q = 0u; q < nq; q++) {
		struct venice_vq_state *vs = &g_venice.vq[q];
		uint32_t prio  = use_1q ? 0u : prios_4q[q];
		uint32_t num   = use_1q ? 8u : num_dir_4q[q];
		uint32_t bsz   = use_clone ? VENICE_HFI_UEFI_CLONE_BUF_SIZE
		               : (use_1q ? 4096u : buf_sz_4q[q]);
		uint32_t voff  = use_1q ? VENICE_HFI_OFF_VQ0_VRING : vring_off_4q[q];
		uint32_t poff  = use_clone ? VENICE_HFI_UEFI_CLONE_POOL_OFF
		               : (use_1q ? VENICE_HFI_OFF_BUF_POOL : pool_off_4q[q]);

		uint32_t tx_iova = iova_base + voff;
		uint32_t vr_sz   = venice_vring_size(num, VENICE_HFI_VRING_ALIGN);
		uint32_t rx_iova = tx_iova + vr_sz;

		vs->priority         = prio;
		vs->num              = num;
		vs->buf_size         = bsz;
		vs->tx_vring_off     = voff;
		vs->rx_vring_off     = voff + vr_sz;
		vs->tx_desc_off      = vs->tx_vring_off;
		vs->tx_avail_off     = vs->tx_vring_off + 16u * num;
		vs->tx_used_off      = venice_vring_used_iova(tx_iova, num, VENICE_HFI_VRING_ALIGN) - iova_base;
		vs->rx_desc_off      = vs->rx_vring_off;
		vs->rx_avail_off     = vs->rx_vring_off + 16u * num;
		vs->rx_used_off      = venice_vring_used_iova(rx_iova, num, VENICE_HFI_VRING_ALIGN) - iova_base;
		if (use_clone) {
			/* Match UEFI R273 pool order: RX[0..7]@0x88c63000, TX[0..7]@0x88c73000 (8192 B each) */
			vs->rx_buf_pool_off = poff;
			vs->tx_buf_pool_off = poff + num * bsz;
		} else {
			vs->tx_buf_pool_off = poff;
			vs->rx_buf_pool_off = poff + num * bsz;
		}
		vs->tx_avail_idx     = 0u;
		vs->tx_last_used_idx = 0u;
		vs->rx_avail_idx     = 0u;
		vs->rx_last_used_idx = 0u;

		struct venice_hfi_vq_desc vd;
		venice_ram_zero(&vd, sizeof(vd));
		vd.flags         = 0u;
		vd.priority      = prio;
		vd.direction     = VENICE_HFI_VQ_DIR_BIDIR;
		vd.total_descs   = num * 2u;
		vd.start_addr_lo = tx_iova;
		vd.start_addr_hi = 0u;
		vd.page_size     = VENICE_HFI_VQ_PAGE_SIZE;
		vd.queue_size    = vr_sz * 2u;

		uint32_t vd_off = VENICE_HFI_OFF_VQ_RES + (uint32_t)sizeof(struct venice_hfi_vq_res_hdr) +
		                  q * (uint32_t)sizeof(struct venice_hfi_vq_desc);
		venice_dma_copy_to(base + vd_off, &vd, sizeof(vd));

		for (uint32_t i = 0u; i < num; i++) {
			uint32_t desc_off = vs->rx_desc_off + i * 16u;
			uint64_t buf_iova = (uint64_t)(iova_base + vs->rx_buf_pool_off + i * vs->buf_size);

			venice_dma_wr64(base, desc_off + 0u, buf_iova);
			venice_dma_wr32(base, desc_off + 8u, vs->buf_size);
			venice_dma_wr16(base, desc_off + 12u, (uint16_t)VENICE_VRING_DESC_F_WRITE);
			venice_dma_wr16(base, desc_off + 14u, 0u);
			venice_dma_wr16(base, vs->rx_avail_off + 4u + i * 2u, (uint16_t)i);
		}
		vs->rx_avail_idx = (uint16_t)num;
		venice_barrier();
		venice_dma_wr16(base, vs->rx_avail_off + 2u, vs->rx_avail_idx);
	}

	if (use_clone) {
		venice_cache_clean(base, clone_span);
	} else {
		venice_cache_clean(base, VENICE_HFI_OFF_BUF_POOL);
		if (g_venice.backing_mode == VENICE_BACKING_SPLASH) {
			venice_cache_clean(base + VENICE_HFI_OFF_TRACE_EVENTS, VENICE_HFI_SIZE_TRACE_EVENTS);
			venice_cache_clean(base + VENICE_HFI_OFF_LOG_BUFFER, VENICE_HFI_SIZE_LOG_BUFFER);
		} else {
			venice_cache_clean(base + VENICE_HFI_COMPACT_OFF_TRACE, VENICE_HFI_SIZE_TRACE_EVENTS);
			venice_cache_clean(base + VENICE_HFI_COMPACT_OFF_LOG, VENICE_HFI_SIZE_LOG_BUFFER);
		}
	}
	venice_barrier();
}

/* -------------------------------------------------------------------------
 * VirtIO Split Vring TX Submit & RX Poll
 * ------------------------------------------------------------------------- */
static uint64_t
venice_vq_peek_next_tx_iova(uint32_t q_idx)
{
	const struct venice_vq_state *vs = &g_venice.vq[q_idx];
	uint16_t slot = (uint16_t)(vs->tx_avail_idx % (uint16_t)vs->num);
	uint32_t buf_off = vs->tx_buf_pool_off + (uint32_t)slot * vs->buf_size;
	return (uint64_t)(g_venice.hfi_iova_base + buf_off);
}

static int
venice_vq_submit_tx_with_scratch(uint32_t q_idx, const uint8_t *ram_pkt, uint32_t pkt_len,
                                 const uint8_t *scratch_src, uint32_t scratch_off,
                                 uint32_t scratch_len)
{
	struct venice_vq_state *vs = &g_venice.vq[q_idx];
	uint8_t *base = g_venice.hfi_va;
	const uint32_t iova_base = g_venice.hfi_iova_base;

	if (pkt_len == 0u || pkt_len > vs->buf_size) {
		return -VENICE_EINVAL;
	}
	if (scratch_len > 0u) {
		if (scratch_src == NULL || scratch_off < pkt_len ||
		    scratch_off + scratch_len > vs->buf_size) {
			return -VENICE_EINVAL;
		}
	}

	vs->tx_last_used_idx = venice_dma_rd16(base, vs->tx_used_off + 2u);

	uint16_t slot = (uint16_t)(vs->tx_avail_idx % (uint16_t)vs->num);
	uint32_t buf_off = vs->tx_buf_pool_off + (uint32_t)slot * vs->buf_size;
	uint64_t buf_iova = (uint64_t)(iova_base + buf_off);

	venice_dma_copy_to(base + buf_off, ram_pkt, pkt_len);
	if (scratch_len > 0u) {
		venice_dma_copy_to(base + buf_off + scratch_off, scratch_src, scratch_len);
		venice_cache_clean(base + buf_off, scratch_off + scratch_len);
	} else {
		venice_cache_clean(base + buf_off, pkt_len);
	}

	uint32_t desc_off = vs->tx_desc_off + (uint32_t)slot * 16u;
	venice_dma_wr64(base, desc_off + 0u, buf_iova);
	venice_dma_wr32(base, desc_off + 8u, pkt_len);
	venice_dma_wr16(base, desc_off + 12u, 0u);
	venice_dma_wr16(base, desc_off + 14u, 0u);

	venice_dma_wr16(base, vs->tx_avail_off + 4u + (uint32_t)slot * 2u, slot);
	venice_barrier();
	vs->tx_avail_idx++;
	venice_dma_wr16(base, vs->tx_avail_off + 2u, vs->tx_avail_idx);
	venice_cache_clean(base + vs->tx_vring_off, venice_vring_size(vs->num, VENICE_HFI_VRING_ALIGN));
	venice_barrier();

	ipcc_wr(VENICE_IPCC_REG_SEND, VENICE_IPCC_WORD_DCP_XFER);
	return 0;
}

static int
venice_vq_submit_tx(uint32_t q_idx, const uint8_t *ram_pkt, uint32_t pkt_len)
{
	return venice_vq_submit_tx_with_scratch(q_idx, ram_pkt, pkt_len, NULL, 0u, 0u);
}

static int
venice_vq_poll_rx(uint32_t q_idx, uint8_t *ram_out, uint32_t cap,
                  uint32_t *out_len, uint32_t timeout_us)
{
	struct venice_vq_state *vs = &g_venice.vq[q_idx];
	uint8_t *base = g_venice.hfi_va;
	const uint32_t iova_base = g_venice.hfi_iova_base;
	uint64_t start = venice_now_us();
	uint32_t foreign_iters = 0u;

	for (;;) {
		uint32_t w = ipcc_read_recv_tracked();
		if (w == VENICE_IPCC_WORD_DCP_XFER || w == VENICE_IPCC_WORD_DCP_POWER) {
			ipcc_wr(VENICE_IPCC_REG_CLEAR, w);
			foreign_iters = 0u;
		} else if (w == VENICE_IPCC_RECV_EMPTY || (w >> 16) == VENICE_IPCC_CLIENT_DCP) {
			foreign_iters = 0u;
		} else {
			foreign_iters++;
		}

		venice_barrier();
		uint16_t used_idx = venice_dma_rd16(base, vs->rx_used_off + 2u);
		if (used_idx != vs->rx_last_used_idx) {
			uint16_t ring_pos = (uint16_t)(vs->rx_last_used_idx % (uint16_t)vs->num);
			uint32_t elem_off = vs->rx_used_off + 4u + (uint32_t)ring_pos * 8u;
			uint32_t desc_id  = venice_dma_rd32(base, elem_off + 0u);
			uint32_t rx_len   = venice_dma_rd32(base, elem_off + 4u);

			vs->rx_last_used_idx++;
			if (desc_id >= vs->num) {
				return -VENICE_EIO;
			}

			uint32_t copy_len = rx_len;
			if (copy_len > vs->buf_size) {
				copy_len = vs->buf_size;
			}
			if (copy_len > cap) {
				copy_len = cap;
			}

			uint32_t buf_off = vs->rx_buf_pool_off + desc_id * vs->buf_size;
			if (copy_len > 0u) {
				venice_dma_copy_from(ram_out, base + buf_off, copy_len);
			}

			uint32_t desc_off = vs->rx_desc_off + desc_id * 16u;
			uint64_t buf_iova = (uint64_t)(iova_base + buf_off);
			venice_dma_wr64(base, desc_off + 0u, buf_iova);
			venice_dma_wr32(base, desc_off + 8u, vs->buf_size);
			venice_dma_wr16(base, desc_off + 12u, (uint16_t)VENICE_VRING_DESC_F_WRITE);
			venice_dma_wr16(base, desc_off + 14u, 0u);

			uint16_t avail_slot = (uint16_t)(vs->rx_avail_idx % (uint16_t)vs->num);
			venice_dma_wr16(base, vs->rx_avail_off + 4u + (uint32_t)avail_slot * 2u, (uint16_t)desc_id);
			venice_barrier();
			vs->rx_avail_idx++;
			venice_dma_wr16(base, vs->rx_avail_off + 2u, vs->rx_avail_idx);
			venice_barrier();

			*out_len = copy_len;
			return 0;
		}
		if (timeout_us == 0u || (venice_now_us() - start) >= (uint64_t)timeout_us) {
			break;
		}
		if (foreign_iters >= 10u) {
			foreign_iters = 0u;
#if defined(KERNEL)
			IOSleep(1u);
#else
			venice_udelay(50u);
#endif
		} else {
			venice_udelay(50u);
		}
	}
	return -VENICE_ETIMEDOUT;
}

/* -------------------------------------------------------------------------
 * HFI Packet Builders & Response Parsers
 * ------------------------------------------------------------------------- */
static void
venice_record_rx_snapshot(const uint8_t *buf, uint32_t len)
{
	g_venice.status.last_rx_len = len;
	for (uint32_t i = 0u; i < 8u; i++) {
		if ((i + 1u) * 4u <= len) {
			g_venice.status.last_rx_words[i] = venice_ram_rd32(buf, (size_t)i * 4u);
		} else {
			g_venice.status.last_rx_words[i] = 0u;
		}
	}
	for (uint32_t i = 0u; i < 5u; i++) {
		size_t off = 32u + (size_t)i * 4u;
		if (off + 4u <= len) {
			g_venice.status.last_rx_pkt_words[i] = venice_ram_rd32(buf, off);
		} else {
			g_venice.status.last_rx_pkt_words[i] = 0u;
		}
	}
}

static void
venice_parse_kv_props(const uint8_t *payload, uint32_t payload_bytes, bool has_count_hdr,
                      bool *got_dsi, bool *got_vig, bool *got_dma,
                      uint32_t *first_vig, uint32_t *first_dma)
{
	if (payload_bytes < 4u) {
		return;
	}
	/*
	 * Verified dcp.mbn (device_hfi_cmd_device_init 0xa00b3dd4): BOTH 0x01000001
	 * (0xa00b4080) and 0x01000002 (0xa00b4470) pack uncounted [key, val...]
	 * directly at payload[0]. has_count_hdr=false handles native dcp.mbn
	 * streams while still tolerating counted legacy/mock blobs if encountered.
	 */
	uint32_t w0 = venice_ram_rd32(payload, 0u);
	uint32_t num_props;
	uint32_t off;
	if (has_count_hdr) {
		if ((w0 & 0x000f0000u) != 0u && (w0 >> 24) != 0u) {
			num_props = payload_bytes / 4u + 1u;
			off = 0u;
		} else {
			num_props = w0;
			off = 4u;
		}
	} else {
		if ((w0 >> 24) == 0u && (w0 & 0x000f0000u) == 0u && w0 > 0u && w0 <= 64u) {
			num_props = w0;
			off = 4u;
		} else {
			num_props = payload_bytes / 4u + 1u;
			off = 0u;
		}
	}

	for (uint32_t p = 0u; p < num_props && off + 4u <= payload_bytes; p++) {
		uint32_t key = venice_ram_rd32(payload, off);
		uint32_t prop_id = key & 0x000fffffu;
		uint32_t ndwords = (key >> 24) & 0xffu;
		off += 4u;
		if (ndwords > (payload_bytes - off) / 4u) {
			break;
		}
		const uint8_t *val = payload + off;
		off += ndwords * 4u;

		if (prop_id == VENICE_HFI_PROP_DEV_DCP_HW_VER && ndwords >= 1u) {
			g_venice.status.dcp_hw_ver = venice_ram_rd32(val, 0u);
		} else if (prop_id == VENICE_HFI_PROP_DEV_MDSS_HW_VER && ndwords >= 1u) {
			g_venice.status.mdss_hw_ver = venice_ram_rd32(val, 0u);
		} else if (prop_id == VENICE_HFI_PROP_DEV_DCP_FW_VER && ndwords >= 1u) {
			g_venice.status.dcp_fw_ver = venice_ram_rd32(val, 0u);
		} else if (prop_id == VENICE_HFI_PROP_DEV_DSI_INDICES && ndwords >= 2u) {
			uint32_t cnt = venice_ram_rd32(val, 0u);
			if (cnt > ndwords - 1u) {
				cnt = ndwords - 1u;
			}
			g_venice.status.dsi_count = cnt;
			if (cnt > 0u && !(*got_dsi)) {
				g_venice.display_id = venice_ram_rd32(val, 4u) & 0xffffu;
				g_venice.status.display_id = g_venice.display_id;
				*got_dsi = true;
			}
		} else if (prop_id == VENICE_HFI_PROP_DEV_VIG_INDICES && ndwords >= 2u) {
			uint32_t cnt = venice_ram_rd32(val, 0u);
			if (cnt > ndwords - 1u) {
				cnt = ndwords - 1u;
			}
			for (uint32_t i = 0u; i < cnt; i++) {
				uint32_t idx_val = venice_ram_rd32(val, 4u + i * 4u);
				if ((idx_val >> 24) == 0u) {
					g_venice.status.vig_count++;
					bool seen = false;
					for (uint32_t k = 0u; k < g_venice.init_pipe_count; k++) {
						if (g_venice.init_pipe_ids[k] == idx_val) {
							seen = true;
							break;
						}
					}
					if (!seen && g_venice.init_pipe_count < VENICE_MAX_INIT_PIPES) {
						g_venice.init_pipe_ids[g_venice.init_pipe_count++] = idx_val;
					}
					if (!(*got_vig)) {
						*first_vig = idx_val;
						*got_vig = true;
					}
				}
			}
		} else if (prop_id == VENICE_HFI_PROP_DEV_DMA_INDICES && ndwords >= 2u) {
			uint32_t cnt = venice_ram_rd32(val, 0u);
			if (cnt > ndwords - 1u) {
				cnt = ndwords - 1u;
			}
			for (uint32_t i = 0u; i < cnt; i++) {
				uint32_t idx_val = venice_ram_rd32(val, 4u + i * 4u);
				if ((idx_val >> 24) == 0u) {
					g_venice.status.dma_count++;
					bool seen = false;
					for (uint32_t k = 0u; k < g_venice.init_pipe_count; k++) {
						if (g_venice.init_pipe_ids[k] == idx_val) {
							seen = true;
							break;
						}
					}
					if (!seen && g_venice.init_pipe_count < VENICE_MAX_INIT_PIPES) {
						g_venice.init_pipe_ids[g_venice.init_pipe_count++] = idx_val;
					}
					if (!(*got_dma)) {
						*first_dma = idx_val;
						*got_dma = true;
					}
				}
			}
		}
	}
}

static int
venice_send_device_init(void)
{
	uint8_t *tx_buf = g_venice.tx_stage;
	uint8_t *rx_buf = g_venice.rx_stage;
	uint32_t seq = ++g_venice.seq_id;
	uint32_t total_bytes = (uint32_t)(sizeof(struct venice_hfi_header) + sizeof(struct venice_hfi_packet));

	venice_build_device_simple_pkt(tx_buf, VENICE_HFI_CMD_DEVICE_INIT, seq, g_venice.client_id);

	int rc = venice_vq_submit_tx(g_venice.cmd_queue_idx, tx_buf, total_bytes);
	if (rc != 0) {
		return rc;
	}

	uint32_t rx_len = 0u;
	rc = venice_vq_poll_rx(g_venice.cmd_queue_idx, rx_buf, sizeof(g_venice.rx_stage), &rx_len, 100000u);
	if (rc != 0) {
		return rc;
	}
	venice_record_rx_snapshot(rx_buf, rx_len);
	if (rx_len < 64u) {
		return -VENICE_EIO;
	}

	uint32_t buf_size = venice_ram_rd32(rx_buf, 0x00u) & 0x00ffffffu;
	uint32_t num_pkts = venice_ram_rd32(rx_buf, 0x1cu);
	if (buf_size > rx_len) {
		buf_size = rx_len;
	}

	bool got_dsi = false;
	bool got_vig = false;
	bool got_dma = false;
	uint32_t first_vig = 0u;
	uint32_t first_dma = 0u;
	uint32_t init_flags = 0u;
	g_venice.init_pipe_count = 0u;

	uint32_t off = 32u;
	for (uint32_t i = 0u; i < num_pkts && off + 32u <= buf_size; i++) {
		uint32_t pinfo = venice_ram_rd32(rx_buf, off + 0u);
		uint32_t psize = pinfo & 0x001fffffu;
		uint32_t pcmd  = venice_ram_rd32(rx_buf, off + 4u);
		uint32_t pflag = venice_ram_rd32(rx_buf, off + 8u);
		if (psize < 32u || off + psize > buf_size) {
			break;
		}
		if (pcmd == VENICE_HFI_CMD_DEVICE_INIT) {
			init_flags = pflag;
			uint32_t plen = psize - 32u;
			g_venice.status.init_pkt0_len = plen;
			for (uint32_t w = 0u; w < 8u; w++) {
				g_venice.status.init_pkt0_w[w] = ((w + 1u) * 4u <= plen)
				    ? venice_ram_rd32(rx_buf, off + 32u + w * 4u) : 0u;
			}
			venice_parse_kv_props(rx_buf + off + 32u, plen, false,
			    &got_dsi, &got_vig, &got_dma, &first_vig, &first_dma);
		} else if (pcmd == VENICE_HFI_CMD_DEVICE_INIT_CAPS) {
			uint32_t plen = psize - 32u;
			g_venice.status.init_pkt1_len = plen;
			for (uint32_t w = 0u; w < 8u; w++) {
				g_venice.status.init_pkt1_w[w] = ((w + 1u) * 4u <= plen)
				    ? venice_ram_rd32(rx_buf, off + 32u + w * 4u) : 0u;
			}
			venice_parse_kv_props(rx_buf + off + 32u, plen, false,
			    &got_dsi, &got_vig, &got_dma, &first_vig, &first_dma);
		}
		off += psize;
	}

	g_venice.status.init_rx_flags = init_flags;
	if ((init_flags & (VENICE_HFI_RX_DEV_ERR | VENICE_HFI_RX_SYS_ERR)) != 0u) {
		return -VENICE_EIO;
	}

	if (g_venice.has_layer_override) {
		g_venice.layer_id = g_venice.layer_override;
	} else if (got_vig) {
		g_venice.layer_id = first_vig;
	} else if (got_dma) {
		g_venice.layer_id = first_dma;
	} else {
		g_venice.layer_id = 0u;
	}
	g_venice.status.layer_id   = g_venice.layer_id;
	g_venice.status.display_id = g_venice.display_id;
	return 0;
}

static void
venice_vq_process_rx_pkts(const uint8_t *rx_buf, uint32_t rx_len,
                          uint32_t expected_cmd, bool has_expected,
                          bool *out_matched, uint32_t *out_matched_flags)
{
	if (rx_len < 64u) {
		return;
	}

	uint32_t num_pkts = venice_ram_rd32(rx_buf, 0x1cu);
	uint32_t buf_sz   = venice_ram_rd32(rx_buf, 0x00u) & 0x00ffffffu;
	if (buf_sz > rx_len) {
		buf_sz = rx_len;
	}
	bool     matched       = false;
	uint32_t matched_flags = 0u;
	uint32_t poff          = 32u;
	for (uint32_t p = 0u; p < num_pkts && poff + 32u <= buf_sz; p++) {
		uint32_t ps = venice_ram_rd32(rx_buf, poff + 0u) & 0x001fffffu;
		uint32_t pc = venice_ram_rd32(rx_buf, poff + 4u);
		uint32_t pf = venice_ram_rd32(rx_buf, poff + 8u);
		if (ps < 32u || poff + ps > buf_sz) {
			break;
		}
		if (pc == VENICE_HFI_CMD_DISPLAY_SET_PROPERTY) {
			g_venice.last_setprop_rx_flags = pf;
			g_venice.last_setprop_rx_valid = true;
		} else if (pc == VENICE_HFI_CMD_DISPLAY_FRAME_TRIGGER) {
			g_venice.status.last_commit_rx_flags = pf;
			g_venice.last_commit_rx_valid        = true;
		} else if (!has_expected || pc != expected_cmd) {
			g_venice.ev_rx_cnt++;
		}
		if (has_expected && pc == expected_cmd) {
			matched       = true;
			matched_flags = pf;
		}
		poff += ps;
	}
	if (out_matched != NULL) {
		*out_matched = matched;
	}
	if (out_matched_flags != NULL) {
		*out_matched_flags = matched_flags;
	}
}

static void
venice_vq_drain_rx_nonblock(uint32_t first_timeout_us)
{
	if (!g_venice.queues_created || g_venice.hfi_va == NULL) {
		return;
	}
	const struct venice_vq_state *vs = &g_venice.vq[g_venice.cmd_queue_idx];
	uint32_t max_drain = (vs->num > 0u) ? (vs->num * 2u) : 16u;
	uint8_t *rx_buf    = g_venice.rx_stage;
	for (uint32_t i = 0u; i < max_drain; i++) {
		uint32_t rx_len = 0u;
		uint32_t tmo    = (i == 0u) ? first_timeout_us : 0u;
		int rc = venice_vq_poll_rx(g_venice.cmd_queue_idx, rx_buf, 512u, &rx_len, tmo);
		if (rc != 0) {
			break;
		}
		venice_vq_process_rx_pkts(rx_buf, rx_len, 0u, false, NULL, NULL);
	}
}

/*
 * Poll cmd_queue RX ring across the full timeout budget, continuing cleanly
 * through 50 ms -VENICE_ETIMEDOUT slices (eliminates R327 premature 50 ms
 * abort while dcp.mbn _wait_for_scan_start waits up to 200 ms) and draining
 * straggling SET_PROPERTY / FRAME_TRIGGER / async event packets while waiting
 * for expected_cmd.
 */
static int
venice_vq_wait_cmd_rx(uint32_t expected_cmd, uint32_t total_budget_us, uint32_t *out_rx_flags)
{
	uint8_t *rx_buf = g_venice.rx_stage;
	uint64_t t_start = venice_now_us();

	for (;;) {
		uint64_t elapsed = venice_now_us() - t_start;
		if (elapsed >= (uint64_t)total_budget_us) {
			break;
		}
		uint64_t rem = (uint64_t)total_budget_us - elapsed;
		uint32_t step_us = (rem > 50000u) ? 50000u : (uint32_t)rem;
		uint32_t rx_len = 0u;
		int rc = venice_vq_poll_rx(g_venice.cmd_queue_idx, rx_buf, 512u, &rx_len, step_us);
		if (rc == -VENICE_ETIMEDOUT) {
			continue;
		}
		if (rc != 0) {
			return rc;
		}
		venice_record_rx_snapshot(rx_buf, rx_len);
		bool     matched       = false;
		uint32_t matched_flags = 0u;
		venice_vq_process_rx_pkts(rx_buf, rx_len, expected_cmd, true, &matched, &matched_flags);
		if (matched) {
			venice_vq_drain_rx_nonblock(0u);
			if (out_rx_flags != NULL) {
				*out_rx_flags = matched_flags;
			}
			return ((matched_flags & (VENICE_HFI_RX_DEV_ERR | VENICE_HFI_RX_SYS_ERR)) != 0u)
			    ? -VENICE_EIO : 0;
		}
	}
	/* The already mapped DMA shadow is sampled once, without MMIO,
	 * queue mutation, new doorbells or a change to the time budget. */
	if (!g_venice.first_timeout_seen && g_venice.status.frames_presented == 0u &&
	    g_venice.hfi_va != NULL && g_venice.cmd_queue_idx < VENICE_HFI_NUM_HLOS_QUEUES &&
	    !__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE)) {
		g_venice.first_timeout_seen = true;
		const struct venice_vq_state *v = &g_venice.vq[g_venice.cmd_queue_idx];
		if (v->num != 0u) {
			char line[144];
			uint32_t tx_used = venice_dma_rd16(g_venice.hfi_va, v->tx_used_off + 2u);
			uint32_t rx_used = venice_dma_rd16(g_venice.hfi_va, v->rx_used_off + 2u);
			(void)snprintf(line, sizeof(line),
			    "VENICE-DISP-FIRST-TMO: cmd=0x%x us=%u tx=%u/%u/%u rx=%u/%u q=%u\n",
			    expected_cmd, total_budget_us, (unsigned)v->tx_avail_idx,
			    (unsigned)v->tx_last_used_idx, tx_used, (unsigned)v->rx_last_used_idx,
			    rx_used, g_venice.cmd_queue_idx);
			venice_log_str(line);
		}
	}
	return -VENICE_ETIMEDOUT;
}

static int
venice_send_device_deinit(void)
{
	uint8_t *tx_buf = g_venice.tx_stage;
	uint32_t seq = ++g_venice.seq_id;
	uint32_t total_bytes = (uint32_t)(sizeof(struct venice_hfi_header) + sizeof(struct venice_hfi_packet));

	venice_build_device_simple_pkt(tx_buf, VENICE_HFI_CMD_DEVICE_DEINIT, seq, g_venice.client_id);

	int rc = venice_vq_submit_tx(g_venice.cmd_queue_idx, tx_buf, total_bytes);
	if (rc != 0) {
		return rc;
	}

	return venice_vq_wait_cmd_rx(VENICE_HFI_CMD_DEVICE_DEINIT, 400000u, NULL);
}

static int
venice_send_hfi_pkt_scratch_timeout(uint32_t buf_type, uint16_t header_id,
                                    uint32_t cmd, uint32_t payload_type,
                                    const uint8_t *payload, uint32_t payload_bytes,
                                    uint32_t pkt_flags, uint32_t dev_id,
                                    uint32_t timeout_us, uint32_t *out_rx_flags,
                                    const uint8_t *scratch_src, uint32_t scratch_off,
                                    uint32_t scratch_len)
{
	uint8_t *tx_buf = g_venice.tx_stage;

	if (64u + payload_bytes > sizeof(g_venice.tx_stage)) {
		return -VENICE_EINVAL;
	}
	venice_ram_zero(tx_buf, 64u + payload_bytes);

	uint32_t seq = ++g_venice.seq_id;
	uint32_t pkt_sz = 32u + payload_bytes;
	uint32_t total_bytes = 32u + pkt_sz;

	venice_hfi_write_hdr(tx_buf, total_bytes, buf_type,
	    header_id, seq, g_venice.client_id, 1u);

	venice_ram_wr32(tx_buf, 32u + 0u,  venice_hfi_pkt_info(pkt_sz, payload_type));
	venice_ram_wr32(tx_buf, 32u + 4u,  cmd);
	venice_ram_wr32(tx_buf, 32u + 8u,  pkt_flags);
	venice_ram_wr32(tx_buf, 32u + 12u, dev_id);
	venice_ram_wr32(tx_buf, 32u + 16u, seq);

	for (uint32_t i = 0u; i < payload_bytes; i++) {
		tx_buf[64u + i] = payload[i];
	}

	int rc = venice_vq_submit_tx_with_scratch(g_venice.cmd_queue_idx, tx_buf, total_bytes,
	    scratch_src, scratch_off, scratch_len);
	if (rc != 0) {
		return rc;
	}

	return venice_vq_wait_cmd_rx(cmd, timeout_us, out_rx_flags);
}

static int
venice_send_display_cmd_timeout(uint32_t cmd, uint32_t payload_type,
                                const uint8_t *payload, uint32_t payload_bytes,
                                uint32_t timeout_us, uint32_t *out_rx_flags)
{
	return venice_send_hfi_pkt_scratch_timeout(VENICE_HFI_BUF_TYPE_DISPLAY,
	    (uint16_t)g_venice.display_id, cmd, payload_type, payload, payload_bytes,
	    VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ | VENICE_HFI_TX_NON_DISCARDABLE,
	    g_venice.display_id, timeout_us, out_rx_flags, NULL, 0u, 0u);
}

static int
venice_send_simple_display_cmd(uint32_t cmd, uint32_t payload_type,
                               const uint8_t *payload, uint32_t payload_bytes,
                               uint32_t *out_rx_flags)
{
	return venice_send_display_cmd_timeout(cmd, payload_type, payload, payload_bytes,
	    VENICE_DISP_CMD_TIMEOUT_US, out_rx_flags);
}

static void
prop_add(uint32_t *words, uint32_t *used, uint32_t prop_id, const uint32_t *vals, uint8_t nvals)
{
	if (*used + 1u + (uint32_t)nvals > VENICE_DISP_PROPS_STAGE_WORDS) {
		return;
	}
	words[(*used)++] = venice_hfi_prop_key(prop_id, nvals);
	for (uint8_t i = 0u; i < nvals; i++) {
		words[(*used)++] = (vals != NULL) ? vals[i] : 0u;
	}
	words[0]++;
}

static void
prop_add_layer(uint32_t *words, uint32_t *used, uint32_t prop_id, uint32_t layer_id,
               const uint32_t *vals, uint8_t nvals)
{
	words[(*used)++] = venice_hfi_prop_key(prop_id, (uint8_t)(nvals + 1u));
	words[(*used)++] = layer_id;
	for (uint8_t i = 0u; i < nvals; i++) {
		words[(*used)++] = vals[i];
	}
	words[0]++;
}

static uint32_t
venice_clamp_brightness(uint32_t level)
{
	if (level == 0u) {
		return 0u;
	}
	if (level < VENICE_DISP_BL_MIN) {
		return VENICE_DISP_BL_MIN;
	}
	if (level > VENICE_DISP_BL_MAX) {
		return VENICE_DISP_BL_MAX;
	}
	return level;
}

static int
venice_send_dsi_xfer_cmd_ex(uint8_t vc, uint8_t dtype, uint16_t hfi_flags,
                             const uint8_t *cmd_pay, uint32_t dlen,
                             uint32_t ctrl_flags, uint32_t ctrl_idx,
                             uint32_t desc40_val, uint32_t tx_extra_flags,
                             uint32_t *out_rx_flags)
{
	if (dlen > 252u) {
		return -VENICE_EINVAL;
	}
	uint8_t desc[56];
	venice_ram_zero(desc, sizeof(desc));
	uint64_t tx_iova = (dlen > 0u)
	    ? (venice_vq_peek_next_tx_iova(g_venice.cmd_queue_idx) + 256u)
	    : 0ULL;
	/*
	 * Crash-free SM8950 layout ((desc[36] & 0x80) == 0 -> FIFO CPU lbu path 0xa00c92ee):
	 *   +0x04 u8=vc, +0x05 u8=dtype, +0x06 u16=hfi_flags (bit 1: LPM=0x0002, HS=0x0000),
	 *   +0x08 u32=dlen, +0x0c u64=tx_iova (+256 inside SID 0x15a3 HFI TX buf),
	 *   +0x20 u32=ctrl_idx, +0x24 u32=ctrl_flags (0x40 LAST_COMMAND / 0x240, bit 7=0!),
	 *   +0x28 u32=desc40_val (0 or 1 per dcp.mbn 0xa00dcc5c), +0x2c post_wait=0.
	 */
	desc[4] = vc;
	desc[5] = dtype;
	desc[6] = (uint8_t)(hfi_flags & 0xffu);
	desc[7] = (uint8_t)((hfi_flags >> 8) & 0xffu);
	venice_ram_wr32(desc, 8u,  dlen);
	venice_ram_wr64(desc, 12u, tx_iova);
	venice_ram_wr32(desc, 32u, ctrl_idx);
	venice_ram_wr32(desc, 36u, ctrl_flags);
	venice_ram_wr32(desc, 40u, desc40_val);
	venice_ram_wr32(desc, 44u, 0u);

	uint32_t rx_flags = 0u;
	int rc = venice_send_hfi_pkt_scratch_timeout(
	    VENICE_HFI_BUF_TYPE_DISPLAY, (uint16_t)g_venice.display_id,
	    VENICE_HFI_CMD_DISPLAY_DSI_XFER, VENICE_HFI_PAYLOAD_U32_ARRAY,
	    desc, (uint32_t)sizeof(desc),
	    VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ | tx_extra_flags,
	    g_venice.display_id, VENICE_DISP_CMD_TIMEOUT_US, &rx_flags,
	    (dlen > 0u) ? cmd_pay : NULL, (dlen > 0u) ? 256u : 0u, dlen);
	if (out_rx_flags != NULL) {
		*out_rx_flags = rx_flags;
	}
	return rc;
}

static int
venice_send_dsi_xfer_cmd(uint8_t vc, uint8_t dtype, uint16_t hfi_flags,
                         const uint8_t *cmd_pay, uint32_t dlen,
                         uint32_t ctrl_flags, uint32_t ctrl_idx,
                         uint32_t tx_extra_flags, uint32_t *out_rx_flags)
{
	return venice_send_dsi_xfer_cmd_ex(vc, dtype, hfi_flags, cmd_pay, dlen,
	    ctrl_flags, ctrl_idx, ctrl_idx, tx_extra_flags, out_rx_flags);
}

static void venice_keepalive_teardown(void);
static void venice_keepalive_arm_locked(void);

static int
venice_send_dcs_power_locked(bool on)
{
	uint8_t cmd = on ? 0x29u : 0x28u; /* DCS Display On (0x29) / Display Off (0x28); keeps PHY/HFI warm */
	uint32_t bl_ctrl_flags = VENICE_DSI_CTRL_FLAG_LAST_COMMAND;
	uint32_t bl_desc40 = 0u;
	if (g_venice.bl_mode == VENICE_DISP_BL_MODE_DCS_HS_ALT) {
		bl_ctrl_flags |= VENICE_DSI_CTRL_FLAG_ASYNC_UNPREP;
		bl_desc40 = 1u;
	}
	uint32_t flags = 0u;
	int rc = venice_send_dsi_xfer_cmd_ex(0u, 0x05u, VENICE_DSI_HFI_FLAG_HS,
	    &cmd, 1u, bl_ctrl_flags, 0u, bl_desc40,
	    VENICE_HFI_TX_NON_DISCARDABLE, &flags);
	if (rc == 0) {
		g_venice.panel_dcs_off = !on;
	}
	return rc;
}

static int
venice_send_brightness_locked(uint32_t level)
{
	uint32_t clamped = venice_clamp_brightness(level);
	bool is_blank_req = (clamped == 0u);
	if (is_blank_req && !g_venice.opt_bl_off && !g_venice.opt_standby) {
		return 0;
	}
	if (!g_venice.opt_bl_hfi || g_venice.bl_mode == VENICE_DISP_BL_MODE_SKIP) {
		g_venice.bl_applied = true;
		g_venice.bl_last_rc = 0;
		return 0;
	}
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u && !is_blank_req) {
		/* Allow wake/restore during quiesce; only block blanking during teardown. */
	} else if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		g_venice.bl_skip_cnt++;
		return 0;
	}
	/* Dcp.mbn 0xa00f9934 requires mdp_mode->0x1ac==1 (set at first commit); defer until post-c=1 */
	if (!g_venice.first_gram_committed || g_venice.gram_commits == 0u) {
		g_venice.bl_applied = false;
		return 0;
	}
	/* Safety interlock: skip brightness write when DCP CMD engine is timing out on c=2+ */
	if (g_venice.slow_trig_cnt > 0u && g_venice.fast_trig_cnt <= 1u) {
		g_venice.bl_skip_cnt++;
		return 0;
	}
	bool waking_panel = (!is_blank_req && (g_venice.panel_blanked || g_venice.panel_dcs_off));
	if (!waking_panel && g_venice.bl_send_cnt > 0u && g_venice.bl_last_rc == 0) {
		if (clamped == g_venice.bl_last_sent_level &&
		    (!is_blank_req || !g_venice.opt_standby || g_venice.panel_dcs_off)) {
			return 0;
		}
		if (!is_blank_req) {
			uint32_t delta = (clamped > g_venice.bl_last_sent_level)
			    ? (clamped - g_venice.bl_last_sent_level)
			    : (g_venice.bl_last_sent_level - clamped);
			uint64_t now = venice_now_us();
			if (g_venice.gram_commits > 0u &&
			    now >= g_venice.bl_last_sent_us &&
			    (now - g_venice.bl_last_sent_us) < VENICE_DISP_BL_DEBOUNCE_US &&
			    delta < VENICE_DISP_BL_DEBOUNCE_DELTA) {
				g_venice.bl_skip_cnt++;
				return 0;
			}
		}
	}

	uint32_t saved_sp_flags = g_venice.last_setprop_rx_flags;
	bool     saved_sp_valid = g_venice.last_setprop_rx_valid;
	int rc = 0;
	if (!is_blank_req && g_venice.panel_dcs_off) {
		rc = venice_send_dcs_power_locked(true);
		if (rc != 0) {
			g_venice.last_setprop_rx_flags = saved_sp_flags;
			g_venice.last_setprop_rx_valid = saved_sp_valid;
			g_venice.bl_last_rc = rc;
			g_venice.bl_err_cnt++;
			return rc;
		}
	}

	uint32_t flags = 0u;
	g_venice.bl_send_cnt++;
	g_venice.bl_last_sent_us = venice_now_us();
	if (g_venice.bl_mode == VENICE_DISP_BL_MODE_PROP) {
		uint32_t props[4];
		uint32_t used = 1u;
		props[0] = 0u;
		prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_BRIGHTNESS, &clamped, 1u);

		uint8_t payload[12];
		for (uint32_t i = 0u; i < used; i++) {
			venice_ram_wr32(payload, i * 4u, props[i]);
		}
		rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_SET_PROPERTY,
		    VENICE_HFI_PAYLOAD_U32_ARRAY, payload, used * 4u, &flags);
	} else {
		/*
		 * D1AJ/D1AL: M261DB DT specifies qcom,mdss-dsi-bl-inverted-dbv (MSB-first DCS 0x51),
		 * whereas dcp_dtb leaves *(panel_info+0x84)==0 so 0x00020034 sends little-endian
		 * {0x51, level&0xff, level>>8} and dcp_physdisp_set_display_brightness (0xa00f994a)
		 * rejects values > max (blocking bswap16). Send 3-byte HS DCS Long Write 0x39
		 * directly via 0x0200000E ((desc[36] & 0x80) == 0 FIFO CPU lbu path):
		 *   bl_mode=0: desc[36]=0x40, desc[40]=0 (verified R625/R626);
		 *   bl_mode=3: desc[36]=0x240, desc[40]=1 (exact dcp.mbn 0xa00dcbd4 flags).
		 */
		uint8_t dcs_bl[3];
		dcs_bl[0] = 0x51u;
		dcs_bl[1] = (uint8_t)((clamped >> 8) & 0xffu);
		dcs_bl[2] = (uint8_t)(clamped & 0xffu);
		uint32_t bl_ctrl_flags = VENICE_DSI_CTRL_FLAG_LAST_COMMAND;
		uint32_t bl_desc40 = 0u;
		if (g_venice.bl_mode == VENICE_DISP_BL_MODE_DCS_HS_ALT) {
			bl_ctrl_flags |= VENICE_DSI_CTRL_FLAG_ASYNC_UNPREP;
			bl_desc40 = 1u;
		}
		rc = venice_send_dsi_xfer_cmd_ex(0u, 0x39u, VENICE_DSI_HFI_FLAG_HS,
		    dcs_bl, 3u, bl_ctrl_flags, 0u, bl_desc40,
		    VENICE_HFI_TX_NON_DISCARDABLE, &flags);
	}
	if (rc == 0) {
		g_venice.bl_last_sent_level = clamped;
		g_venice.panel_blanked      = is_blank_req;
		if (is_blank_req && g_venice.opt_standby && !g_venice.panel_dcs_off) {
			int dcs_rc = venice_send_dcs_power_locked(false);
			if (dcs_rc != 0) {
				rc = dcs_rc;
			}
		}
		if (is_blank_req && rc == 0 &&
		    g_venice.opt_standby_pause_ka && g_venice.idle_timer_disabled) {
			/* Only pause keepalive when DCP idle timer is disabled (K_FOREVER; R522 guard). */
			venice_keepalive_teardown();
		} else if (waking_panel && rc == 0) {
			venice_keepalive_arm_locked();
		}
	} else {
		g_venice.bl_err_cnt++;
	}
	/* Keep layer SET_PROPERTY rx telemetry uncorrupted by brightness updates */
	g_venice.last_setprop_rx_flags = saved_sp_flags;
	g_venice.last_setprop_rx_valid = saved_sp_valid;
	g_venice.bl_applied = (rc == 0);
	g_venice.bl_last_rc = rc;
	if (g_venice.gram_commits >= 50u && g_venice.bl_runtime_log_cnt < VENICE_DISP_BL_RUNTIME_LOG_MAX) {
		g_venice.bl_runtime_log_cnt++;
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-BL: lv=%u raw=%u rc=%d m=%u%s",
		    level, clamped, rc, g_venice.bl_mode,
		    g_venice.panel_dcs_off ? " dcs=off" : (g_venice.panel_blanked ? " bl=0" : ""));
		venice_log_str(g_venice.log_stage);
	}
	return rc;
}

static int
venice_send_cont_splash_sts(uint32_t status_bit)
{
	uint32_t v = status_bit & 1u;
	if (v == 0u && g_venice.cont_splash_cleared_sent) {
		return 0;
	}
	uint8_t pay[4];
	venice_ram_wr32(pay, 0u, v);
	uint32_t flags = 0u;
	int rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_CONT_SPLASH_STS,
	    VENICE_HFI_PAYLOAD_U32, pay, (uint32_t)sizeof(pay), &flags);
	if (rc == 0) {
		g_venice.cont_splash_cleared_sent = (v == 0u);
	}
	return rc;
}

static int
venice_send_display_disable(void)
{
	if (g_venice.disable_mode == VENICE_DISP_DISABLE_NONE) {
		g_venice.status.sent_display_disable = false;
		g_venice.status.display_disable_rc   = 0;
		return 0;
	}
	if (!g_venice.did_set_mode) {
		/*
		 * Guard against R291 DCP panic: host_dsi_post_disable() passes (ctrl_array + 0x8)
		 * and (ctrl_array + 0x2c8) without checking ctrl_array == NULL, and ctrl_array
		 * is allocated exclusively by host_dsi_pre_enable() during DISPLAY_SET_MODE.
		 */
		g_venice.status.sent_display_disable = false;
		g_venice.status.display_disable_rc   = -VENICE_EINVAL;
		return -VENICE_EINVAL;
	}
	uint32_t flags = 0u;
	venice_vq_drain_rx_nonblock(0u);
	uint64_t dt0 = venice_now_us();
	int rc = venice_send_display_cmd_timeout(VENICE_HFI_CMD_DISPLAY_DISABLE,
	    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, VENICE_DISP_DISABLE_TIMEOUT_US, &flags);
	g_venice.display_disable_us          = venice_clamp_us(dt0, venice_now_us());
	g_venice.status.sent_display_disable = true;
	g_venice.status.display_disable_rc   = rc;
	if (rc != 0) {
		/* Flush late async RX packets so DEVICE_DEINIT does not inherit stale state */
		venice_vq_drain_rx_nonblock(0u);
		return rc;
	}
	if (g_venice.disable_mode < VENICE_DISP_DISABLE_FULL) {
		return rc;
	}
	venice_udelay(VENICE_DISP_POST_DIS_DELAY_US);
	rc = venice_send_display_cmd_timeout(VENICE_HFI_CMD_DISPLAY_POST_DISABLE,
	    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, VENICE_DISP_ENABLE_TIMEOUT_US, &flags);
	g_venice.status.display_disable_rc = rc;
	return rc;
}

/* Register CMD-mode events (2, 7) + FRAME_SCAN_START (3) via HFI_COMMAND_DISPLAY_EVENT_REGISTER (0x02000004) */
static int
venice_send_event_register_scan_start(uint32_t *out_flags)
{
	/* Retain exact event order and command budget. Do not issue another
	 * indistinguishable EVENT_REGISTER after a reply timeout. A late
	 * response to this opcode is not proof of a subsequent registration.
	 * The original startup path can still submit a real SET_PROPERTY. */
	const uint32_t events[] = { VENICE_HFI_EVENT_VSYNC, VENICE_HFI_EVENT_CMD_MODE,
	                           VENICE_HFI_EVENT_FRAME_SCAN_START };
	uint8_t ev_bytes[4];
	uint32_t flags = 0u, sent = 0u;
	int result[3] = {0,0,0}, rc = 0;
	for (unsigned i = g_venice.opt_cmd_events ? 0u : 2u; i < 3u; ++i) {
		venice_ram_wr32(ev_bytes, 0u, events[i]);
		flags = 0u;
		sent |= 1u << i;
		rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_EVENT_REGISTER,
		    VENICE_HFI_PAYLOAD_U32, ev_bytes, (uint32_t)sizeof(ev_bytes), &flags);
		result[i] = rc;
		if (rc == -VENICE_ETIMEDOUT) break;
	}
	g_venice.event_reg_rc = rc;
	if (rc == 0) {
		g_venice.event_reg_done = true;
	}
	if (out_flags != NULL) {
		*out_flags = flags;
	}
	if (!g_venice.first_events_seen) {
		g_venice.first_events_seen = true;
		char line[128];
		(void)snprintf(line, sizeof(line),
		    "VENICE-DISP-EV-FIRST: sent=%u e2=%d e7=%d e3=%d rc=%d\n",
		    sent, result[0], result[1], result[2], rc);
		venice_log_str(line);
	}
	return rc;
}

/* Enable live DCP ASCII log ring (id=2 @ IOVA 0x847ba000); omit uninitialized id=1 */
static void
venice_send_fwlog_enable(void)
{
	if (g_venice.backing_mode == VENICE_BACKING_UEFI_CLONE) {
		return;
	}
	uint8_t trace_pay[16];
	static const uint32_t trace_words[4] = {
		1u,
		VENICE_HFI_TRACE_PROP_LOG_ENABLE, 2u, 1u
	};
	for (uint32_t i = 0u; i < 4u; i++) {
		venice_ram_wr32(trace_pay, i * 4u, trace_words[i]);
	}
	uint32_t rx_flags = 0u;
	g_venice.fwlog_rc = venice_send_hfi_pkt_scratch_timeout(
	    VENICE_HFI_BUF_TYPE_DEBUG, 0u,
	    VENICE_HFI_CMD_DEBUG_SET_TRACE_CFG, VENICE_HFI_PAYLOAD_U32_ARRAY,
	    trace_pay, (uint32_t)sizeof(trace_pay),
	    VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ | VENICE_HFI_TX_NON_DISCARDABLE,
	    0u, 100000u, &rx_flags, NULL, 0u, 0u);
	if (g_venice.fwlog_rc == 0) {
		g_venice.fwlog_enabled = true;
	}

	if (g_venice.fwlog_lvl > 0u) {
		uint8_t lvl_pay[8];
		for (uint32_t feat = 0u; feat < 8u; feat++) {
			venice_ram_wr32(lvl_pay, 0u, feat);
			venice_ram_wr32(lvl_pay, 4u, g_venice.fwlog_lvl);
			int lrc = venice_send_hfi_pkt_scratch_timeout(
			    VENICE_HFI_BUF_TYPE_DEBUG, 0u,
			    VENICE_HFI_CMD_DEBUG_SET_LOG_LVL, VENICE_HFI_PAYLOAD_U32_ARRAY,
			    lvl_pay, (uint32_t)sizeof(lvl_pay),
			    VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ | VENICE_HFI_TX_NON_DISCARDABLE,
			    0u, 100000u, &rx_flags, NULL, 0u, 0u);
			if (lrc < 0) {
				break;
			}
		}
	}
}

/* Disable DCP firmware log levels & trace ring BEFORE DEVICE_DEINIT / SMMU restore */
static void
venice_send_fwlog_disable(void)
{
	if (g_venice.backing_mode == VENICE_BACKING_UEFI_CLONE || !g_venice.fwlog_enabled ||
	    !g_venice.queues_created || g_venice.hfi_va == NULL || g_venice.ipcc_va == 0u) {
		g_venice.fwlog_enabled = false;
		return;
	}
	uint32_t rx_flags = 0u;
	if (g_venice.fwlog_lvl > 0u) {
		uint8_t lvl_pay[8];
		for (uint32_t feat = 0u; feat < 8u; feat++) {
			venice_ram_wr32(lvl_pay, 0u, feat);
			venice_ram_wr32(lvl_pay, 4u, 0u);
			if (venice_send_hfi_pkt_scratch_timeout(
			    VENICE_HFI_BUF_TYPE_DEBUG, 0u,
			    VENICE_HFI_CMD_DEBUG_SET_LOG_LVL, VENICE_HFI_PAYLOAD_U32_ARRAY,
			    lvl_pay, (uint32_t)sizeof(lvl_pay),
			    VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ | VENICE_HFI_TX_NON_DISCARDABLE,
			    0u, 50000u, &rx_flags, NULL, 0u, 0u) < 0) {
				break;
			}
		}
	}
	uint8_t trace_pay[16];
	static const uint32_t trace_off[4] = {
		1u,
		VENICE_HFI_TRACE_PROP_LOG_ENABLE, 2u, 0u
	};
	for (uint32_t i = 0u; i < 4u; i++) {
		venice_ram_wr32(trace_pay, i * 4u, trace_off[i]);
	}
	(void)venice_send_hfi_pkt_scratch_timeout(
	    VENICE_HFI_BUF_TYPE_DEBUG, 0u,
	    VENICE_HFI_CMD_DEBUG_SET_TRACE_CFG, VENICE_HFI_PAYLOAD_U32_ARRAY,
	    trace_pay, (uint32_t)sizeof(trace_pay),
	    VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ | VENICE_HFI_TX_NON_DISCARDABLE,
	    0u, 50000u, &rx_flags, NULL, 0u, 0u);
	g_venice.fwlog_enabled = false;
}

/* Control DCP 52ms CMD-mode idle timer (0x0200000F -> 0xa00fa360: 2=disable, 0=restore DT) */
static int
venice_send_idle_timer_ctrl(uint32_t mode)
{
	uint8_t pay[4];
	venice_ram_wr32(pay, 0u, mode);
	uint32_t flags = 0u;
	int rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_IDLE_TIMER_CTRL,
	    VENICE_HFI_PAYLOAD_U32, pay, (uint32_t)sizeof(pay), &flags);
	if (rc == 0) {
		g_venice.idle_timer_disabled = (mode == VENICE_DISP_IDLE_TIMER_DISABLE);
	}
	g_venice.idle_ctrl_rc = rc;
	return rc;
}

/* Parse bounded sanitized ASCII lines from DCP log ring at IOVA 0x847ba000 (64B hdr + 0x3ffc0B ring) */
static void
venice_dump_fwlog(const char *tag, uint32_t max_lines)
{
	if (g_venice.hfi_va == NULL || g_venice.backing_mode == VENICE_BACKING_UEFI_CLONE || max_lines == 0u) {
		return;
	}
	uint32_t log_off = (g_venice.backing_mode == VENICE_BACKING_SPLASH)
	    ? VENICE_HFI_OFF_LOG_BUFFER
	    : VENICE_HFI_COMPACT_OFF_LOG;
	uint8_t *log_base = g_venice.hfi_va + log_off;
	venice_cache_clean(log_base, VENICE_HFI_SIZE_LOG_BUFFER);
	venice_barrier();

	const uint32_t ring_cap = VENICE_HFI_SIZE_LOG_BUFFER - VENICE_HFI_LOG_HDR_BYTES;
	uint32_t widx = venice_dma_rd32(log_base, 0x00u);
	uint32_t ridx = venice_dma_rd32(log_base, 0x04u);
	if (widx >= ring_cap) {
		return;
	}
	uint32_t cur = g_venice.fwlog_cursor_valid ? g_venice.fwlog_last_widx : ((ridx < ring_cap) ? ridx : 0u);
	if (cur >= ring_cap) {
		cur = 0u;
	}
	if (cur == widx) {
		g_venice.fwlog_cursor_valid = true;
		g_venice.fwlog_last_widx    = widx;
		return;
	}

	uint32_t avail = (widx >= cur) ? (widx - cur) : (ring_cap - cur + widx);
	if (avail > 8192u) {
		uint32_t skip = avail - 8192u;
		cur = (cur + skip) % ring_cap;
		avail = 8192u;
	}

	const volatile uint8_t *ring = (const volatile uint8_t *)(log_base + VENICE_HFI_LOG_HDR_BYTES);
	char line[164];
	uint32_t llen = 0u;
	uint32_t emitted = 0u;
	uint32_t next_cur = cur;
	const char *tag_s = (tag != NULL) ? tag : "dcp";

	for (uint32_t i = 0u; i < avail; i++) {
		uint32_t pos = cur + i;
		if (pos >= ring_cap) {
			pos -= ring_cap;
		}
		uint8_t ch = ring[pos];
		if (ch == '\n' || ch == '\r' || ch == '\0') {
			if (llen > 0u) {
				line[llen] = '\0';
				(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
				    "VENICE-DISP-FWLOG: [%s] %s", tag_s, line);
				venice_log_str(g_venice.log_stage);
				llen = 0u;
				emitted++;
				next_cur = pos + 1u;
				if (next_cur >= ring_cap) {
					next_cur = 0u;
				}
				if (emitted >= max_lines) {
					g_venice.fwlog_cursor_valid = true;
					g_venice.fwlog_last_widx    = next_cur;
					return;
				}
			}
		} else {
			if (ch == '\t') {
				ch = ' ';
			}
			if (ch >= 0x20u && ch <= 0x7eu && llen < 160u) {
				line[llen++] = (char)ch;
			}
		}
	}

	if (llen > 0u && emitted < max_lines) {
		line[llen] = '\0';
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-FWLOG: [%s] %s", tag_s, line);
		venice_log_str(g_venice.log_stage);
	}
	g_venice.fwlog_cursor_valid = true;
	g_venice.fwlog_last_widx    = widx;
}

static void
venice_build_m261db_mode_bytes(uint8_t *mode_bytes, uint32_t width, uint32_t height)
{
	venice_ram_zero(mode_bytes, sizeof(struct venice_hfi_display_mode_info));

	venice_ram_wr32(mode_bytes, 0u,  (uint32_t)sizeof(struct venice_hfi_display_mode_info));
	venice_ram_wr32(mode_bytes, 4u,  width);
	venice_ram_wr32(mode_bytes, 8u,  VENICE_DISP_M261DB_HBP);
	venice_ram_wr32(mode_bytes, 12u, VENICE_DISP_M261DB_HPW);
	venice_ram_wr32(mode_bytes, 16u, VENICE_DISP_M261DB_HFP);
	venice_ram_wr32(mode_bytes, 28u, height);
	venice_ram_wr32(mode_bytes, 32u, VENICE_DISP_M261DB_VBP);
	venice_ram_wr32(mode_bytes, 36u, VENICE_DISP_M261DB_VPW);
	venice_ram_wr32(mode_bytes, 40u, VENICE_DISP_M261DB_VFP);
	venice_ram_wr32(mode_bytes, 48u, VENICE_DISP_M261DB_FPS);
	venice_ram_wr32(mode_bytes, 52u, (uint32_t)(VENICE_DISP_M261DB_PCLK_HZ & UINT64_C(0xffffffff)));
	venice_ram_wr32(mode_bytes, 56u, (uint32_t)(VENICE_DISP_M261DB_PCLK_HZ >> 32));
	/*
	 * dsi_display_hfi_prepare (0x92bb0..0x92ea8): on cont_splash CMD mode takeover
	 * (!reinit_attempted), mode+0x3c MUST include CONT_SPLASH_CMD (0x80) -> 0x1080 so
	 * dcp.mbn handle_set_mode (0xa00b27fc) and host_dsi_pre_enable (0xa00df8a0) take the
	 * cont_splash fast-path instead of resetting the live DSI PHY/controller. After cold
	 * DISPLAY_DISABLE+POST_DISABLE (reinit_attempted == true), send VALID_IDX (0x1000) only.
	 */
	uint32_t mode_flags = !g_venice.reinit_attempted
	    ? (VENICE_HFI_MODE_FLAG_VALID_IDX | VENICE_HFI_MODE_FLAG_CONT_SPLASH_CMD)
	    : VENICE_HFI_MODE_FLAG_VALID_IDX;
	if (g_venice.has_mode_flags_arg) {
		mode_flags = g_venice.mode_flags_arg;
	}
	g_venice.last_mode_flags = mode_flags;
	venice_ram_wr32(mode_bytes, 60u, mode_flags);
	venice_ram_wr32(mode_bytes, 68u, 0u);
}

/*
 * Execute display mode/enable/post_enable/brightness sequence cleanly.
 * When allow_reinit is false (default reinit=0 and mirror GRAM re-kick path), skips
 * DISPLAY_DISABLE so UEFI's stripe-free 0xf8c60000 2-LM/DSC pipe stays intact while
 * kicking a fresh Command-Mode OLED GRAM frame in <1 ms.
 */
/* Sample GPIO 86 TE (mdp_vsync_p) rising+falling edge count over 20 ms at 50 us step */
static uint32_t
venice_te86_sample_edges(uint32_t *out_cfg)
{
	if (g_venice.tlmm_va == 0u && venice_ensure_mmio_mapped(true) != 0) {
		if (out_cfg != NULL) {
			*out_cfg = 0u;
		}
		return 0u;
	}
	uint32_t cfg = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_CFG);
	if (out_cfg != NULL) {
		*out_cfg = cfg;
	}
	uint32_t prev = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
	uint32_t edges = 0u;
	const uint32_t steps = VENICE_DISP_TE_POLL_US / VENICE_DISP_TE_STEP_US;
	for (uint32_t i = 0u; i < steps; i++) {
		venice_udelay(VENICE_DISP_TE_STEP_US);
		uint32_t cur = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
		if (cur != prev) {
			edges++;
			prev = cur;
		}
	}
	return edges;
}

static void
venice_te86_restore_func1(void)
{
	if (g_venice.tlmm_va == 0u && venice_ensure_mmio_mapped(true) != 0) {
		return;
	}
	uint32_t te_cfg = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_CFG);
	if ((te_cfg & VENICE_TLMM_CFG_FUNC_MASK) == 0u) {
		tlmm_wr(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_CFG,
		    (te_cfg & ~VENICE_TLMM_CFG_FUNC_MASK) |
		    (1u << VENICE_TLMM_CFG_FUNC_SHIFT));
	}
}

/* Pulse M261DB OLED reset GPIO 210 per qcom,mdss-dsi-reset-sequence = <1 5 0 5 1 25> */
static void
venice_panel_reset_210(void)
{
	if (g_venice.tlmm_va == 0u && venice_ensure_mmio_mapped(true) != 0) {
		return;
	}
	uint32_t orig_cfg = tlmm_rd(VENICE_TLMM_GPIO_PANEL_RST, VENICE_TLMM_REG_CFG);
	g_venice.rst210_cfg_seen = orig_cfg;
	uint32_t out_cfg = (orig_cfg & ~VENICE_TLMM_CFG_FUNC_MASK) | VENICE_TLMM_CFG_OE_BIT;
	if (out_cfg != orig_cfg) {
		tlmm_wr(VENICE_TLMM_GPIO_PANEL_RST, VENICE_TLMM_REG_CFG, out_cfg);
	}
	tlmm_wr(VENICE_TLMM_GPIO_PANEL_RST, VENICE_TLMM_REG_INOUT, 2u);
	venice_udelay(5000u);
	tlmm_wr(VENICE_TLMM_GPIO_PANEL_RST, VENICE_TLMM_REG_INOUT, 0u);
	venice_udelay(5000u);
	tlmm_wr(VENICE_TLMM_GPIO_PANEL_RST, VENICE_TLMM_REG_INOUT, 2u);
	venice_udelay(25000u);
	g_venice.panel_rst_done = true;
}

static int
venice_send_dcs_on_1c(uint32_t *out_flags)
{
	uint8_t pay[12];
	venice_ram_wr32(pay, 0u, VENICE_DSI_CMD_SET_ON);
	venice_ram_wr32(pay, 4u, 0u);
	venice_ram_wr32(pay, 8u, 0u);
	return venice_send_hfi_pkt_scratch_timeout(
	    VENICE_HFI_BUF_TYPE_DISPLAY, (uint16_t)g_venice.display_id,
	    VENICE_HFI_CMD_DISPLAY_EXEC_DCS_CMD_TYPE, VENICE_HFI_PAYLOAD_U32_ARRAY,
	    pay, (uint32_t)sizeof(pay),
	    VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ,
	    g_venice.display_id, VENICE_DISP_ENABLE_TIMEOUT_US, out_flags,
	    NULL, 0u, 0u);
}

/* Stream M261DB DT qcom,mdss-dsi-on-command sequence via DISPLAY_DSI_XFER (0x0200000e) without 0x80 */
static int
venice_send_dcs_on_0e_dt(uint32_t *out_flags)
{
	uint32_t off = 0u;
	uint32_t flags = 0u;
	uint32_t slow_cnt = 0u;
	int rc = 0;

	g_venice.dcs_0e_sent = 0u;
	g_venice.dcs_0e_slow = 0u;

	const uint32_t total_len = (uint32_t)sizeof(venice_m261db_dsi_on_cmds);

	while (off + 7u <= total_len) {
		uint8_t  dtype   = venice_m261db_dsi_on_cmds[off + 0u];
		uint8_t  vc      = venice_m261db_dsi_on_cmds[off + 2u];
		uint32_t wait_ms = (uint32_t)venice_m261db_dsi_on_cmds[off + 4u];
		uint32_t dlen    = ((uint32_t)venice_m261db_dsi_on_cmds[off + 5u] << 8) |
		                   (uint32_t)venice_m261db_dsi_on_cmds[off + 6u];
		off += 7u;
		if (off + dlen > total_len || dlen > 252u) {
			rc = -VENICE_EINVAL;
			break;
		}
		const uint8_t *cmd_pay = &venice_m261db_dsi_on_cmds[off];
		off += dlen;

		uint64_t cmd_t0 = venice_now_us();
		rc = venice_send_dsi_xfer_cmd(vc, dtype, VENICE_DSI_HFI_FLAG_LPM_LAST,
		    cmd_pay, dlen, VENICE_DSI_CTRL_FLAG_LAST_COMMAND, 0u, 0u, &flags);
		g_venice.dcs_0e_sent++;
		uint32_t cmd_us = venice_clamp_us(cmd_t0, venice_now_us());
		if (cmd_us >= VENICE_DISP_DCS_0E_SLOW_US) {
			slow_cnt++;
			g_venice.dcs_0e_slow = slow_cnt;
			if (slow_cnt >= VENICE_DISP_DCS_0E_MAX_SLOW) {
				rc = -VENICE_ETIMEDOUT;
				break;
			}
		}
		if (rc != 0) {
			break;
		}
		if (wait_ms > 0u) {
			venice_udelay(wait_ms * 1000u);
		}
	}
	if (out_flags != NULL) {
		*out_flags = flags;
	}
	return rc;
}

static int
venice_enable_display_seq(uint32_t width, uint32_t height, bool force_set_mode,
                          bool allow_reinit, uint32_t *out_last_flags)
{
	uint32_t flags = 0u;
	int rc = -1;

	if (g_venice.has_cont_splash_arg && g_venice.cont_splash_val == 0u &&
	    !g_venice.cont_splash_cleared_sent) {
		(void)venice_send_cont_splash_sts(0u);
	}

	if (!allow_reinit) {
		venice_te86_restore_func1();
		g_venice.te86_edg0 = venice_te86_sample_edges(&g_venice.te86_cfg0);
	}

	if (!force_set_mode) {
		rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_ENABLE,
		    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, &flags);
		if (rc == 0) {
			g_venice.display_enabled_by_us = true;
			rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_POST_ENABLE,
			    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, &flags);
			if (!g_venice.reinit_attempted) {
				venice_te86_restore_func1();
				g_venice.te86_edg1 = venice_te86_sample_edges(&g_venice.te86_cfg1);
			}
			if (rc == 0 && !g_venice.event_reg_done) {
				uint32_t ev_flags = 0u;
				(void)venice_send_event_register_scan_start(&ev_flags);
			}
			if (out_last_flags != NULL) {
				*out_last_flags = flags;
			}
			return rc;
		}
	}

	uint8_t mode_bytes[sizeof(struct venice_hfi_display_mode_info)];
	venice_build_m261db_mode_bytes(mode_bytes, width, height);

	/*
	 * Cold-Allocation Reinit Handoff (R385 root cause in dcp.mbn 0xa00f9d2a..0xa00fa288):
	 *   Step A: SET_MODE -> DISPLAY_ENABLE allocates dsi_ctx->ctrl_array safely.
	 *   Step B: DISPLAY_DISABLE (1,500 ms) -> 20 ms -> DISPLAY_POST_DISABLE (800 ms) tears down
	 *           UEFI splash pingpong/TE (0xa01014be) and restores mdp_ctx->0x2ec & mode->0x78.
	 *   Step C: SET_MODE -> DISPLAY_ENABLE -> POST_ENABLE -> EVENT_REGISTER(SCAN_START) -> BRIGHTNESS.
	 */
	if (allow_reinit) {
		rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_SET_MODE,
		    VENICE_HFI_PAYLOAD_U32_ARRAY, mode_bytes, (uint32_t)sizeof(mode_bytes), &flags);
		if (rc != 0) {
			if (out_last_flags != NULL) {
				*out_last_flags = flags;
			}
			return rc;
		}
		g_venice.did_set_mode        = true;
		g_venice.status.did_set_mode = true;

		rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_ENABLE,
		    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, &flags);
		if (rc != 0) {
			if (out_last_flags != NULL) {
				*out_last_flags = flags;
			}
			return rc;
		}

		uint64_t rt0 = venice_now_us();
		rc = venice_send_display_cmd_timeout(VENICE_HFI_CMD_DISPLAY_DISABLE,
		    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, VENICE_DISP_DISABLE_TIMEOUT_US, &flags);
		g_venice.reinit_attempted = true;
		g_venice.reinit_dis_rc    = rc;
		if (rc != 0) {
			g_venice.reinit_dis_us = venice_clamp_us(rt0, venice_now_us());
			if (out_last_flags != NULL) {
				*out_last_flags = flags;
			}
			return rc;
		}
		venice_udelay(VENICE_DISP_POST_DIS_DELAY_US);
		rc = venice_send_display_cmd_timeout(VENICE_HFI_CMD_DISPLAY_POST_DISABLE,
		    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, VENICE_DISP_ENABLE_TIMEOUT_US, &flags);
		g_venice.reinit_post_dis_rc = rc;
		g_venice.reinit_dis_us      = venice_clamp_us(rt0, venice_now_us());
		if (rc != 0) {
			if (out_last_flags != NULL) {
				*out_last_flags = flags;
			}
			return rc;
		}
		/* Re-build mode_bytes now that reinit_attempted == true -> 0x1000 (cold Step C) */
		venice_build_m261db_mode_bytes(mode_bytes, width, height);
	}

	rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_SET_MODE,
	    VENICE_HFI_PAYLOAD_U32_ARRAY, mode_bytes, (uint32_t)sizeof(mode_bytes), &flags);
	if (rc != 0) {
		if (out_last_flags != NULL) {
			*out_last_flags = flags;
		}
		return rc;
	}
	g_venice.did_set_mode         = true;
	g_venice.status.did_set_mode  = true;
	rc = venice_send_display_cmd_timeout(VENICE_HFI_CMD_DISPLAY_ENABLE,
	    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, VENICE_DISP_ENABLE_TIMEOUT_US, &flags);
	if (rc != 0) {
		if (out_last_flags != NULL) {
			*out_last_flags = flags;
		}
		return rc;
	}
	g_venice.display_enabled_by_us = true;

	/*
	 * Run DISPLAY_POST_ENABLE (0x02000007) FIRST so host_dsi_enable + host_dsi_post_enable
	 * natively execute UEFI's uncorrupted M261DB DSI_CMD_SET_ON/POST_ON from 0xf8c9ac00.
	 */
	rc = venice_send_simple_display_cmd(VENICE_HFI_CMD_DISPLAY_POST_ENABLE,
	    VENICE_HFI_PAYLOAD_NONE, NULL, 0u, &flags);

	if (g_venice.reinit_attempted) {
		venice_te86_restore_func1();
		venice_dump_fwlog("pre_dcs", 20u);
		g_venice.te86_edg0 = venice_te86_sample_edges(&g_venice.te86_cfg0);

		if (rc == 0) {
			bool need_rst = (g_venice.panel_rst_mode == VENICE_DISP_PANEL_RST_FORCE) ||
			                (g_venice.panel_rst_mode == VENICE_DISP_PANEL_RST_AUTO &&
			                 g_venice.te86_edg0 == 0u);
			bool do_1c    = (g_venice.dcs_on_mode == VENICE_DISP_DCS_ON_BOTH);
			bool need_0e  = (g_venice.dcs_on_mode == VENICE_DISP_DCS_ON_RAW_ONLY) ||
			                (g_venice.dcs_on_mode == VENICE_DISP_DCS_ON_AUTO &&
			                 g_venice.te86_edg0 == 0u);

			if (!need_rst && !do_1c && !need_0e) {
				/* Panel already awake with active TE: keep live OLED untouched! */
				g_venice.te86_cfg1 = g_venice.te86_cfg0;
				g_venice.te86_edg1 = g_venice.te86_edg0;
			} else {
				if (need_rst) {
					venice_panel_reset_210();
				}
				uint64_t dt0 = venice_now_us();
				uint32_t dcs_flags = 0u;
				if (do_1c) {
					g_venice.dcs_1c_rc = venice_send_dcs_on_1c(&dcs_flags);
					venice_te86_restore_func1();
					uint32_t edg_mid = venice_te86_sample_edges(&g_venice.te86_cfg1);
					if (g_venice.dcs_1c_rc != 0 || edg_mid == 0u) {
						need_0e = true;
					}
				}
				if (need_0e) {
					g_venice.dcs_0e_rc = venice_send_dcs_on_0e_dt(&dcs_flags);
				}
				g_venice.dcs_on_us = venice_clamp_us(dt0, venice_now_us());
				venice_te86_restore_func1();
				g_venice.te86_edg1 = venice_te86_sample_edges(&g_venice.te86_cfg1);
				venice_dump_fwlog("post_dcs", 20u);
			}
		}
	} else {
		venice_te86_restore_func1();
		g_venice.te86_edg1 = venice_te86_sample_edges(&g_venice.te86_cfg1);
	}
	if (rc == 0) {
		uint32_t ev_flags = 0u;
		(void)venice_send_event_register_scan_start(&ev_flags);
	}
	if (!g_venice.enable_fwlog_dumped) {
		g_venice.enable_fwlog_dumped = true;
		venice_dump_fwlog("enable", 24u);
	}
	if (out_last_flags != NULL) {
		*out_last_flags = flags;
	}
	return rc;
}

static int
venice_enable_display_fallback(uint32_t width, uint32_t height)
{
	return venice_enable_display_seq(width, height, g_venice.opt_set_mode, g_venice.opt_reinit, NULL);
}

static int
venice_submit_frame_trigger_only(uint32_t *out_rx_flags)
{
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		return -VENICE_EBUSY;
	}
	uint8_t *tx_buf = g_venice.tx_stage;
	uint32_t seq = ++g_venice.seq_id;
	uint32_t pkt_sz = 32u + 4u;
	uint32_t total_bytes = 32u + pkt_sz;

	venice_ram_zero(tx_buf, total_bytes);
	venice_hfi_write_hdr(tx_buf, total_bytes, VENICE_HFI_BUF_TYPE_DISPLAY,
	    (uint16_t)g_venice.display_id, seq, g_venice.client_id, 1u);

	venice_ram_wr32(tx_buf, 32u + 0u,  venice_hfi_pkt_info(pkt_sz, VENICE_HFI_PAYLOAD_U32));
	venice_ram_wr32(tx_buf, 32u + 4u,  VENICE_HFI_CMD_DISPLAY_FRAME_TRIGGER);
	venice_ram_wr32(tx_buf, 32u + 8u,  VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ |
	                                   VENICE_HFI_TX_NON_DISCARDABLE);
	venice_ram_wr32(tx_buf, 32u + 12u, g_venice.display_id);
	venice_ram_wr32(tx_buf, 32u + 16u, seq);
	venice_ram_wr32(tx_buf, 32u + 32u, VENICE_HFI_COMMIT_EXEC);

	uint64_t t0 = venice_now_us();
	int rc = venice_vq_submit_tx(g_venice.cmd_queue_idx, tx_buf, total_bytes);
	if (rc == 0) {
		uint32_t trig_flags = 0u;
		rc = venice_vq_wait_cmd_rx(VENICE_HFI_CMD_DISPLAY_FRAME_TRIGGER, 500000u, &trig_flags);
		if (out_rx_flags != NULL && g_venice.last_commit_rx_valid) {
			*out_rx_flags = trig_flags;
		}
	}
	g_venice.commit_us      = venice_clamp_us(t0, venice_now_us());
	g_venice.last_commit_rc = rc;
	if (rc == 0 && g_venice.opt_wait_tx_done) {
		venice_vq_drain_rx_nonblock(VENICE_DISP_TX_DONE_DRAIN_US);
	}
	if (!g_venice.trig0_fwlog_dumped) {
		g_venice.trig0_fwlog_dumped = true;
		venice_dump_fwlog("trig0", 24u);
	} else if (!g_venice.trig1_fwlog_dumped && g_venice.gram_commits >= 1u) {
		g_venice.trig1_fwlog_dumped = true;
		venice_dump_fwlog("trig1", 16u);
	} else if (!g_venice.trig2_fwlog_dumped && g_venice.gram_commits >= 2u) {
		g_venice.trig2_fwlog_dumped = true;
		venice_dump_fwlog("trig2", 16u);
	}
	return rc;
}

static bool
venice_append_idle_disable_prop(uint32_t *props, uint32_t *used, bool is_c1, uint32_t *out_val)
{
	uint32_t mode = g_venice.idle_ctrl_mode;
	bool     emit = false;
	uint32_t val0 = 0u;

	if (mode == VENICE_DISP_IDLE_CTRL_COMMIT_PROP) {
		emit = true;
		val0 = 1u;
	} else if (mode == VENICE_DISP_IDLE_CTRL_LINUX_ZERO) {
		emit = true;
		val0 = 0u;
	} else if (mode == VENICE_DISP_IDLE_CTRL_C2_DISABLE && !is_c1) {
		emit = true;
		val0 = 1u;
	}
	if (!emit) {
		return false;
	}
	uint32_t idle_dis[2] = { val0, 0u };
	prop_add(props, used, VENICE_HFI_PROP_DISPLAY_IDLE_DISABLE, idle_dis, 2u);
	if (out_val != NULL) {
		*out_val = val0;
	}
	return true;
}

static int
venice_submit_set_property_once(uint64_t fb_addr, uint32_t src_w, uint32_t src_h,
                                uint32_t row_bytes, uint32_t dst_w, uint32_t dst_h,
                                uint32_t *out_rx_flags)
{
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		return -VENICE_EBUSY;
	}
	uint32_t *props = g_venice.props_stage;
	uint32_t  used  = 1u;
	props[0] = 0u;

	if (dst_w == 0u) {
		dst_w = src_w;
	}
	if (dst_h == 0u) {
		dst_h = src_h;
	}
	uint32_t seq      = ++g_venice.seq_id;
	uint32_t layer_id = g_venice.layer_id;
	uint32_t lm_roi_w = (dst_w >= VENICE_DISP_M261DB_TOPOLOGY_LM)
	    ? (dst_w / VENICE_DISP_M261DB_TOPOLOGY_LM) : dst_w;
	uint64_t map_bytes = (uint64_t)src_h * (uint64_t)row_bytes;
	uint32_t dpu_iova  = 0u;
	int map_rc = venice_sde_smmu_map_fb(fb_addr, map_bytes, &dpu_iova);
	if (map_rc != 0) {
		return map_rc;
	}
	g_venice.sde_active_base_pa = (fb_addr >= UINT64_C(0x100000000))
	    ? (fb_addr & ~UINT64_C(0xfff)) : 0u;

	uint32_t src_roi[4] = { 0u, 0u, src_w, src_h };
	uint32_t dst_roi[4] = { 0u, 0u, dst_w, dst_h };
	uint32_t excl[4]    = { 0u, 0u, 0u, 0u };
	uint32_t addrs[12]  = { dpu_iova, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
	uint32_t strd[4]    = { row_bytes, 0u, 0u, 0u };
	uint32_t mdp_clk[2] = {
		(uint32_t)(g_venice.mdp_core_clk_hz & UINT64_C(0xffffffff)),
		(uint32_t)(g_venice.mdp_core_clk_hz >> 32)
	};
	bool     is_c1            = !g_venice.first_gram_committed;
	bool     sent_idle_dis_1  = false;
	uint32_t idle_dis_val     = 0u;

	bool same_modeset = g_venice.flip_modeset_valid &&
	                    g_venice.flip_w == src_w &&
	                    g_venice.flip_h == src_h &&
	                    g_venice.flip_dst_w == dst_w &&
	                    g_venice.flip_dst_h == dst_h &&
	                    g_venice.flip_stride == row_bytes &&
	                    g_venice.flip_layer_id == layer_id;
	bool do_slim = g_venice.opt_slim_flip && g_venice.detached_stale_layers && same_modeset;

	if (!do_slim) {
		uint32_t cache_a[2] = { 0u, 0u };
		uint32_t fmt        = VENICE_HFI_FMT_BGRX8888;
		uint32_t rot        = VENICE_HFI_ROTATION_0;
		uint32_t zpos       = VENICE_HFI_BLEND_STAGE_0;
		uint32_t alpha      = VENICE_HFI_ALPHA_16_OPAQUE;
		uint32_t bg_alpha   = VENICE_HFI_ALPHA_16_OPAQUE;
		uint32_t blend      = VENICE_HFI_BLEND_OP_OPAQUE;
		uint32_t mrect_m    = 0u;
		uint32_t sec_mode   = 0u;
		uint32_t sec        = VENICE_HFI_SEC_POLICY_NON_SECURE;

		/* a) One-shot detach of stale UEFI splash pipes (only when reinit_attempted || opt_detach_splash) + optional CUSTOM_WD_TE */
		if (!g_venice.detached_stale_layers) {
			if (g_venice.reinit_attempted || g_venice.opt_detach_splash) {
				for (uint32_t k = 0u; k < g_venice.init_pipe_count &&
				     used + 96u <= VENICE_DISP_PROPS_STAGE_WORDS; k++) {
					uint32_t pid = g_venice.init_pipe_ids[k];
					if (pid != layer_id) {
						prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_DETACH_LAYER, &pid, 1u);
					}
				}
			}
			/* R518: 0x00020035 is CUSTOM_WD_TE {wd_te, fps} and rejects {1,0}; send only validated fps */
			if (g_venice.custom_wd_te_fps >= 1u && g_venice.custom_wd_te_fps <= 360u) {
				uint32_t wd_te[2] = { 1u, g_venice.custom_wd_te_fps };
				prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_CUSTOM_WD_TE, wd_te, 2u);
			}
		}

		/*
		 * dcp.mbn clears disp_req->0x1dc each commit:
		 * b) Full commits emit ATTACH_LAYER (0x00020018), MDP_CORE_CLK (0x00020017 = 660 MHz u64),
		 *    SCAN_SEQ_ID (0x0002001a), and DIM_LAYERS (0x0002002d -> disp_req->0x1dc bit 0).
		 * c) Emit 2-LM DISPLAY_RESOURCE_CFG (0x00020030, m=0..1, out_x = ((m * lm_roi_w) << 16))
		 *    matching dcp.mbn (0xa00b0f88..0xa00b1090) ONLY on !same_modeset (c=1 / modeset) or opt_full_res_cfg.
		 */
		prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_ATTACH_LAYER, &layer_id, 1u);
		if (g_venice.mdp_core_clk_hz > 0u) {
			prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_MDP_CORE_CLK, mdp_clk, 2u);
		}
		prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_SCAN_SEQ_ID, &seq, 1u);
		if (venice_append_idle_disable_prop(props, &used, is_c1, &idle_dis_val) &&
		    idle_dis_val == 1u) {
			sent_idle_dis_1 = true;
		}
		prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_DIM_LAYERS, NULL, 0u);
		if (!same_modeset || g_venice.opt_full_res_cfg) {
			for (uint32_t m = 0u; m < VENICE_DISP_M261DB_TOPOLOGY_LM; m++) {
				uint32_t out_x = ((m * lm_roi_w) & 0xffffu) << 16;
				uint32_t res_cfg[5] = { 1u, m, lm_roi_w, dst_h, out_x };
				prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_RESOURCE_CFG, res_cfg, 5u);
			}
		}
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SRC_ROI, layer_id, src_roi, 4u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_DEST_ROI, layer_id, dst_roi, 4u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SRC_ADDR, layer_id, addrs, 12u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_STRIDE, layer_id, strd, 4u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SRC_FORMAT, layer_id, &fmt, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SRC_IMG_W, layer_id, &src_w, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SRC_IMG_H, layer_id, &src_h, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_FLAGS, layer_id, &rot, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_ZPOS, layer_id, &zpos, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_ALPHA, layer_id, &alpha, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_BLEND_TYPE, layer_id, &blend, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_MULTIRECT_MODE, layer_id, &mrect_m, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_BG_ALPHA, layer_id, &bg_alpha, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_CACHE_ATTR, layer_id, cache_a, 2u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SECURITY_MODE, layer_id, &sec_mode, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SECURITY_POLICY, layer_id, &sec, 1u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_EXCLUDE_RECT, layer_id, excl, 4u);
	} else {
		/* Fast page-flip on Commits 2..N: keep MDP_CORE_CLK latched and avoid re-dirtying static props */
		prop_add(props, &used, VENICE_HFI_PROP_DISPLAY_SCAN_SEQ_ID, &seq, 1u);
		if (venice_append_idle_disable_prop(props, &used, is_c1, &idle_dis_val) &&
		    idle_dis_val == 1u) {
			sent_idle_dis_1 = true;
		}
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SRC_ADDR, layer_id, addrs, 12u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_STRIDE, layer_id, strd, 4u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_SRC_ROI, layer_id, src_roi, 4u);
		prop_add_layer(props, &used, VENICE_HFI_PROP_LAYER_DEST_ROI, layer_id, dst_roi, 4u);
	}

	uint32_t prop_bytes  = used * 4u;
	uint32_t pkt0_sz     = 32u + prop_bytes;
	uint32_t total_bytes = 32u + pkt0_sz;

	uint8_t *tx_buf = g_venice.tx_stage;
	if (total_bytes > sizeof(g_venice.tx_stage)) {
		return -VENICE_EINVAL;
	}
	venice_ram_zero(tx_buf, total_bytes);

	venice_hfi_write_hdr(tx_buf, total_bytes, VENICE_HFI_BUF_TYPE_DISPLAY,
	    (uint16_t)g_venice.display_id, seq, g_venice.client_id, 1u);

	venice_ram_wr32(tx_buf, 32u + 0u,  venice_hfi_pkt_info(pkt0_sz, VENICE_HFI_PAYLOAD_U32_ARRAY));
	venice_ram_wr32(tx_buf, 32u + 4u,  VENICE_HFI_CMD_DISPLAY_SET_PROPERTY);
	venice_ram_wr32(tx_buf, 32u + 8u,  VENICE_HFI_TX_INTR_REQ | VENICE_HFI_TX_RESP_REQ |
	                                   VENICE_HFI_TX_NON_DISCARDABLE);
	venice_ram_wr32(tx_buf, 32u + 12u, g_venice.display_id);
	venice_ram_wr32(tx_buf, 32u + 16u, seq);
	for (uint32_t i = 0u; i < used; i++) {
		venice_ram_wr32(tx_buf, 64u + i * 4u, props[i]);
	}

	uint64_t t0 = venice_now_us();
	int rc = venice_vq_submit_tx(g_venice.cmd_queue_idx, tx_buf, total_bytes);
	if (rc == 0) {
		uint32_t sp_flags = 0u;
		rc = venice_vq_wait_cmd_rx(VENICE_HFI_CMD_DISPLAY_SET_PROPERTY, 200000u, &sp_flags);
		if (out_rx_flags != NULL && g_venice.last_setprop_rx_valid) {
			*out_rx_flags = sp_flags;
		}
	}
	g_venice.setprop_us      = venice_clamp_us(t0, venice_now_us());
	g_venice.last_setprop_rc = rc;
	if (rc == 0) {
		g_venice.detached_stale_layers = true;
		g_venice.flip_modeset_valid    = true;
		g_venice.flip_w                = src_w;
		g_venice.flip_h                = src_h;
		g_venice.flip_dst_w            = dst_w;
		g_venice.flip_dst_h            = dst_h;
		g_venice.flip_stride           = row_bytes;
		g_venice.flip_layer_id         = layer_id;
		if (sent_idle_dis_1) {
			g_venice.idle_timer_disabled = true;
		}
	}
	return rc;
}

static int
venice_submit_commit_once(uint64_t fb_addr, uint32_t src_w, uint32_t src_h,
                          uint32_t row_bytes, uint32_t dst_w, uint32_t dst_h,
                          uint32_t *out_rx_flags)
{
	/* Independent Transaction 1: DISPLAY_SET_PROPERTY (0x02000001) */
	uint32_t sp_flags = 0u;
	int rc = venice_submit_set_property_once(fb_addr, src_w, src_h, row_bytes, dst_w, dst_h, &sp_flags);
	if (rc != 0) {
		if (out_rx_flags != NULL) {
			*out_rx_flags = sp_flags;
		}
		return rc;
	}

	/* Independent Transaction 2: DISPLAY_FRAME_TRIGGER (0x02000003) */
	rc = venice_submit_frame_trigger_only(out_rx_flags);
	g_venice.last_commit_done_us = venice_now_us();
	return rc;
}

static bool
venice_ranges_overlap_u64(uint64_t a0, size_t a_len, uint64_t b0, size_t b_len)
{
	if (a_len == 0u || b_len == 0u) {
		return false;
	}
	uint64_t a1 = a0 + (uint64_t)a_len;
	uint64_t b1 = b0 + (uint64_t)b_len;
	return (a0 < b1) && (b0 < a1);
}

static void *venice_map_fb_cached(uint64_t fb_pa, uint32_t row_bytes, uint32_t height, size_t *out_bytes);

/*
 * Software mirror path into UEFI's live cont_splash scanout window
 * (PA 0xf8c60000, stride 4608, verified live in R316 & R327) + bare
 * DISPLAY_FRAME_TRIGGER (0x02000003). Never overwrites active HFI/PT buffers.
 */
static void
venice_wcomb_copy(void *dst_p, const void *src_p, size_t len)
{
	volatile uint8_t       *d = (volatile uint8_t *)dst_p;
	const volatile uint8_t *s = (const volatile uint8_t *)src_p;

	if (len == 0u || d == s) {
		return;
	}
	if (((((uintptr_t)d) | ((uintptr_t)s)) & 7u) == 0u) {
		while (len >= 8u) {
			*(volatile uint64_t *)(uintptr_t)d = *(const volatile uint64_t *)(uintptr_t)s;
			d += 8;
			s += 8;
			len -= 8u;
		}
	}
	if (((((uintptr_t)d) | ((uintptr_t)s)) & 3u) == 0u) {
		while (len >= 4u) {
			*(volatile uint32_t *)(uintptr_t)d = *(const volatile uint32_t *)(uintptr_t)s;
			d += 4;
			s += 4;
			len -= 4u;
		}
	}
	while (len > 0u) {
		*d++ = *s++;
		len--;
	}
}

static uint32_t
venice_mirror_sample_hash(const uint8_t *src_base, const uint8_t *top_va, const uint8_t *dst_base,
                          uint64_t fb_phys, uint64_t ovl_start, uint64_t ovl_end,
                          bool use_shadow, bool same_inplace,
                          uint32_t width, uint32_t height, uint32_t row_bytes)
{
	uint32_t hash   = UINT32_C(2166136261);
	uint32_t y_step = (height > 128u) ? (height / 128u) : 1u;
	uint32_t x_step = (width > 16u) ? (width / 16u) : 1u;

	hash = (hash ^ width) * UINT32_C(16777619);
	hash = (hash ^ height) * UINT32_C(16777619);
	for (uint32_t y = 0u; y < height; y += y_step) {
		for (uint32_t x = 0u; x < width; x += x_step) {
			uint32_t px = 0u;
			if (same_inplace) {
				size_t off = (size_t)y * (size_t)VENICE_DISP_UEFI_MIRROR_STRIDE + (size_t)x * 4u;
				px = *(const volatile uint32_t *)(const void *)(dst_base + off);
			} else {
				uint64_t off_in_fb = (uint64_t)y * (uint64_t)row_bytes + (uint64_t)x * 4u;
				uint64_t px_pa     = fb_phys + off_in_fb;
				if (use_shadow && top_va != NULL && px_pa >= ovl_start && (px_pa + 4u) <= ovl_end) {
					px = *(const volatile uint32_t *)(const void *)(top_va + (size_t)(px_pa - ovl_start));
				} else {
					px = *(const volatile uint32_t *)(const void *)(src_base + (size_t)off_in_fb);
				}
			}
			hash = (hash ^ px) * UINT32_C(16777619);
		}
	}
	return hash;
}

static void
venice_mirror_reconstruct_top(uint8_t *top_va, const uint8_t *bot_va, const uint8_t *ovl_src,
                              uint64_t ovl_start, uint64_t dst_pa, uint64_t fb_phys,
                              uint32_t copy_bytes, size_t ovl_bytes)
{
	bool need_full_init = !g_venice.mirror_shadow_valid ||
	    g_venice.mirror_shadow_fb_pa != fb_phys ||
	    g_venice.mirror_shadow_ovl_start != ovl_start ||
	    g_venice.mirror_shadow_ovl_bytes != ovl_bytes ||
	    ((((uintptr_t)ovl_src) | ((uintptr_t)top_va) | ((uintptr_t)bot_va)) & 3u) != 0u;

	if (need_full_init) {
		venice_wcomb_copy(top_va, ovl_src, ovl_bytes);
		return;
	}

	uint32_t ovl_words         = (uint32_t)(ovl_bytes / 4u);
	uint32_t col               = (uint32_t)((ovl_start - dst_pa) % VENICE_DISP_UEFI_MIRROR_STRIDE);
	uint32_t dirty_w           = 0u;
	uint32_t pad_w             = 0u;
	uint32_t pad_dirty         = 0u;
	uint32_t w                 = 0u;
	bool     run_black_cleared = false;
	bool     can_u64           = ((((uintptr_t)ovl_src) | ((uintptr_t)top_va) | ((uintptr_t)bot_va)) & 7u) == 0u;

	while (w < ovl_words) {
		/* Fast 64-bit diff only when both words lie safely before the mirror row padding window */
		if (can_u64 && (w & 1u) == 0u && (w + 2u) <= ovl_words && (col + 8u) <= copy_bytes) {
			size_t   off   = (size_t)w * 4u;
			uint64_t cur64 = *(const volatile uint64_t *)(const void *)(ovl_src + off);
			uint64_t bot64 = *(const volatile uint64_t *)(const void *)(bot_va + off);
			if (cur64 != bot64) {
				uint32_t c0 = (uint32_t)(cur64 & 0xffffffffu);
				uint32_t b0 = (uint32_t)(bot64 & 0xffffffffu);
				uint32_t c1 = (uint32_t)(cur64 >> 32);
				uint32_t b1 = (uint32_t)(bot64 >> 32);
				if (c0 != b0) {
					*(volatile uint32_t *)(uintptr_t)(top_va + off) = c0;
					dirty_w++;
					run_black_cleared = (c0 == 0u);
				} else if (c0 != 0u) {
					run_black_cleared = false;
				}
				if (c1 != b1) {
					*(volatile uint32_t *)(uintptr_t)(top_va + off + 4u) = c1;
					dirty_w++;
					run_black_cleared = (c1 == 0u);
				} else if (c1 != 0u) {
					run_black_cleared = false;
				}
			} else if (cur64 != 0u) {
				run_black_cleared = false;
			}
			col += 8u;
			w   += 2u;
			continue;
		}

		size_t   off   = (size_t)w * 4u;
		uint32_t cur_w = *(const volatile uint32_t *)(const void *)(ovl_src + off);
		uint32_t bot_w = *(const volatile uint32_t *)(const void *)(bot_va + off);
		if (col >= copy_bytes) {
			pad_w++;
			if (cur_w != bot_w) {
				*(volatile uint32_t *)(uintptr_t)(top_va + off) = cur_w;
				dirty_w++;
				pad_dirty++;
				run_black_cleared = false;
			} else if (run_black_cleared) {
				/* Propagate contiguous black clears across 128B mirror stride padding gaps */
				*(volatile uint32_t *)(uintptr_t)(top_va + off) = 0u;
			}
		} else {
			if (cur_w != bot_w) {
				*(volatile uint32_t *)(uintptr_t)(top_va + off) = cur_w;
				dirty_w++;
				run_black_cleared = (cur_w == 0u);
			} else if (cur_w != 0u) {
				run_black_cleared = false;
			}
		}
		col += 4u;
		if (col >= VENICE_DISP_UEFI_MIRROR_STRIDE) {
			col -= VENICE_DISP_UEFI_MIRROR_STRIDE;
		}
		w++;
	}

	/* Handle non-word byte tail safely if present */
	size_t tail_off = (size_t)ovl_words * 4u;
	for (size_t i = tail_off; i < ovl_bytes; i++) {
		uint8_t cb = ((const volatile uint8_t *)ovl_src)[i];
		uint8_t bb = ((const volatile uint8_t *)bot_va)[i];
		if (cb != bb) {
			((volatile uint8_t *)top_va)[i] = cb;
			dirty_w++;
		}
	}

	/*
	 * If >=25% of overlap words changed (e.g. solid black / full frame swap) OR
	 * >=50% of zeroed 4608B stride-padding gaps became non-zero (e.g. solid
	 * white full redraw matching bottom band), copy the entire overlap window.
	 */
	if ((ovl_words > 0u && (dirty_w * 4u) >= ovl_words) ||
	    (pad_w > 0u && (pad_dirty * 2u) >= pad_w)) {
		venice_wcomb_copy(top_va, ovl_src, ovl_bytes);
	}
}

static void
venice_mirror_copy_rows_with_shadow(uint8_t *dst_base, const uint8_t *src_base, const uint8_t *top_va,
                                    uint64_t fb_phys, uint64_t ovl_start, uint64_t ovl_end,
                                    uint32_t copy_bytes, uint32_t height, uint32_t row_bytes)
{
	for (uint32_t y = 0u; y < height; y++) {
		const uint8_t *src_row     = src_base + (size_t)y * (size_t)row_bytes;
		uint8_t       *dst_row     = dst_base + (size_t)y * (size_t)VENICE_DISP_UEFI_MIRROR_STRIDE;
		uint64_t       row_pa      = fb_phys + (uint64_t)y * (uint64_t)row_bytes;
		uint64_t       row_end_pa  = row_pa + (uint64_t)copy_bytes;

		if (row_end_pa <= ovl_start || row_pa >= ovl_end) {
			venice_wcomb_copy(dst_row, src_row, copy_bytes);
		} else if (row_pa >= ovl_start && row_end_pa <= ovl_end) {
			venice_wcomb_copy(dst_row, top_va + (size_t)(row_pa - ovl_start), copy_bytes);
		} else {
			uint32_t pos = 0u;
			if (row_pa < ovl_start) {
				uint32_t pre = (uint32_t)(ovl_start - row_pa);
				venice_wcomb_copy(dst_row + pos, src_row + pos, pre);
				pos += pre;
			}
			uint64_t mid_pa  = row_pa + (uint64_t)pos;
			uint64_t mid_end = (row_end_pa < ovl_end) ? row_end_pa : ovl_end;
			if (mid_end > mid_pa) {
				uint32_t mid = (uint32_t)(mid_end - mid_pa);
				venice_wcomb_copy(dst_row + pos, top_va + (size_t)(mid_pa - ovl_start), mid);
				pos += mid;
			}
			if (pos < copy_bytes) {
				venice_wcomb_copy(dst_row + pos, src_row + pos, copy_bytes - pos);
			}
		}

		venice_dma_zero(dst_row + copy_bytes, VENICE_DISP_UEFI_MIRROR_STRIDE - copy_bytes);
	}
}

static int
venice_mirror_sync_fb_to_splash(uint64_t fb_phys, uint32_t width, uint32_t height,
                                uint32_t row_bytes, bool for_pre_enable, uint32_t *out_frame_hash)
{
	if (width == 0u || height == 0u ||
	    width > VENICE_DISP_PANEL_W || height > VENICE_DISP_PANEL_H ||
	    row_bytes < width * 4u) {
		return -VENICE_EINVAL;
	}

	uint32_t copy_bytes = width * 4u;
	size_t   dst_bytes  = (size_t)height * (size_t)VENICE_DISP_UEFI_MIRROR_STRIDE;
	size_t   map_bytes  = (dst_bytes + (size_t)0x3fffu) & ~(size_t)0x3fffu;

	if (venice_ranges_overlap_u64(VENICE_PHYS_UEFI_MIRROR_FB, map_bytes,
	        g_venice.hfi_base_pa, g_venice.hfi_alloc_size) ||
	    venice_ranges_overlap_u64(VENICE_PHYS_UEFI_MIRROR_FB, map_bytes,
	        g_venice.pt_base_pa, g_venice.pt_alloc_size)) {
		return -VENICE_EBUSY;
	}

	size_t src_bytes = 0u;
	const uint8_t *src_base = (const uint8_t *)venice_map_fb_cached(fb_phys, row_bytes, height, &src_bytes);
	if (src_base == NULL || src_bytes == 0u) {
		return -VENICE_ENOMEM;
	}

	uint8_t *dst_base = (uint8_t *)g_venice.mirror_map_va;
	if (dst_base == NULL || g_venice.mirror_map_size < map_bytes) {
		if (g_venice.splash_va != NULL && (uint64_t)map_bytes <= VENICE_SIZE_SPLASH_REGION) {
			dst_base = g_venice.splash_va;
		} else {
			void *mapped = venice_map_wcomb(VENICE_PHYS_UEFI_MIRROR_FB, map_bytes);
			if (mapped == NULL) {
				return -VENICE_ENOMEM;
			}
			g_venice.mirror_map_va   = mapped;
			g_venice.mirror_map_size = map_bytes;
			dst_base = (uint8_t *)mapped;
		}
	}

	uint64_t dst_pa    = VENICE_PHYS_UEFI_MIRROR_FB;
	uint64_t dst_end   = dst_pa + (uint64_t)dst_bytes;
	uint64_t src_span  = (uint64_t)height * (uint64_t)row_bytes;
	uint64_t src_end   = fb_phys + src_span;
	uint64_t ovl_start = (fb_phys > dst_pa) ? fb_phys : dst_pa;
	uint64_t ovl_end   = (src_end < dst_end) ? src_end : dst_end;
	size_t   ovl_bytes = (ovl_end > ovl_start) ? (size_t)(ovl_end - ovl_start) : 0u;
	bool     same_inplace = (fb_phys == dst_pa && row_bytes == VENICE_DISP_UEFI_MIRROR_STRIDE);

	bool use_shadow = !same_inplace &&
	    (ovl_bytes > 0u) &&
	    ((uint64_t)ovl_bytes <= VENICE_SIZE_MIRROR_SHADOW) &&
	    !venice_ranges_overlap_u64(VENICE_PHYS_MIRROR_SHADOW_TOP, VENICE_SIZE_MIRROR_SHADOW * 2u,
	        fb_phys, src_span) &&
	    !venice_ranges_overlap_u64(VENICE_PHYS_MIRROR_SHADOW_TOP, VENICE_SIZE_MIRROR_SHADOW * 2u,
	        g_venice.hfi_base_pa, g_venice.hfi_alloc_size) &&
	    !venice_ranges_overlap_u64(VENICE_PHYS_MIRROR_SHADOW_TOP, VENICE_SIZE_MIRROR_SHADOW * 2u,
	        g_venice.pt_base_pa, g_venice.pt_alloc_size);

	uint8_t *top_va = NULL;
	uint8_t *bot_va = NULL;
	if (use_shadow) {
		if (g_venice.mirror_shadow_top_va == NULL) {
			g_venice.mirror_shadow_top_va =
			    venice_map_wcomb(VENICE_PHYS_MIRROR_SHADOW_TOP, (size_t)VENICE_SIZE_MIRROR_SHADOW);
		}
		if (g_venice.mirror_shadow_bot_va == NULL) {
			g_venice.mirror_shadow_bot_va =
			    venice_map_wcomb(VENICE_PHYS_MIRROR_SHADOW_BOT, (size_t)VENICE_SIZE_MIRROR_SHADOW);
		}
		top_va = (uint8_t *)g_venice.mirror_shadow_top_va;
		bot_va = (uint8_t *)g_venice.mirror_shadow_bot_va;
		if (top_va == NULL || bot_va == NULL) {
			use_shadow = false;
		}
	}

	if (same_inplace) {
		for (uint32_t y = 0u; y < height; y++) {
			uint8_t *dst_row = dst_base + (size_t)y * (size_t)VENICE_DISP_UEFI_MIRROR_STRIDE;
			venice_dma_zero(dst_row + copy_bytes, VENICE_DISP_UEFI_MIRROR_STRIDE - copy_bytes);
		}
		venice_barrier();
		if (out_frame_hash != NULL) {
			*out_frame_hash = venice_mirror_sample_hash(src_base, top_va, dst_base,
			    fb_phys, ovl_start, ovl_end, false, true, width, height, row_bytes);
		}
	} else if (use_shadow) {
		const uint8_t *ovl_src = src_base + (size_t)(ovl_start - fb_phys);
		uint8_t       *ovl_dst = dst_base + (size_t)(ovl_start - dst_pa);

		venice_mirror_reconstruct_top(top_va, bot_va, ovl_src, ovl_start,
		    dst_pa, fb_phys, copy_bytes, ovl_bytes);
		venice_barrier();
		if (out_frame_hash != NULL) {
			*out_frame_hash = venice_mirror_sample_hash(src_base, top_va, dst_base,
			    fb_phys, ovl_start, ovl_end, true, false, width, height, row_bytes);
		}
		venice_mirror_copy_rows_with_shadow(dst_base, src_base, top_va, fb_phys,
		    ovl_start, ovl_end, copy_bytes, height, row_bytes);
		venice_barrier();
		venice_wcomb_copy(bot_va, ovl_dst, ovl_bytes);
		venice_barrier();

		g_venice.mirror_shadow_fb_pa     = fb_phys;
		g_venice.mirror_shadow_ovl_start = ovl_start;
		g_venice.mirror_shadow_ovl_bytes = ovl_bytes;
		g_venice.mirror_shadow_valid     = true;
		g_venice.pre_enable_mirror_synced = for_pre_enable;
	} else {
		if (out_frame_hash != NULL) {
			*out_frame_hash = venice_mirror_sample_hash(src_base, top_va, dst_base,
			    fb_phys, ovl_start, ovl_end, false, false, width, height, row_bytes);
		}
		bool reverse = (fb_phys < dst_pa && src_end > dst_pa);
		for (uint32_t step = 0u; step < height; step++) {
			uint32_t y = reverse ? (height - 1u - step) : step;
			const uint8_t *src_row = src_base + (size_t)y * (size_t)row_bytes;
			uint8_t       *dst_row = dst_base + (size_t)y * (size_t)VENICE_DISP_UEFI_MIRROR_STRIDE;
			venice_wcomb_copy(dst_row, src_row, copy_bytes);
			venice_dma_zero(dst_row + copy_bytes, VENICE_DISP_UEFI_MIRROR_STRIDE - copy_bytes);
		}
		venice_barrier();
		g_venice.pre_enable_mirror_synced = false;
	}

	venice_cache_clean(dst_base, dst_bytes);
	venice_barrier();
	if (!for_pre_enable) {
		g_venice.mirror_sync_cnt++;
	}
	return 0;
}

static void
venice_mirror_restore_pre_enable_top(uint64_t fb_phys, uint32_t width, uint32_t height, uint32_t row_bytes)
{
	if (!g_venice.pre_enable_mirror_synced) {
		return;
	}
	g_venice.pre_enable_mirror_synced = false;

	if (!g_venice.mirror_shadow_valid ||
	    g_venice.mirror_shadow_fb_pa != fb_phys ||
	    g_venice.mirror_shadow_top_va == NULL ||
	    g_venice.mirror_shadow_ovl_bytes == 0u ||
	    width == 0u || height == 0u || row_bytes < width * 4u) {
		g_venice.mirror_shadow_valid = false;
		return;
	}

	size_t fb_bytes = 0u;
	uint8_t *fb_va = (uint8_t *)venice_map_fb_cached(fb_phys, row_bytes, height, &fb_bytes);
	uint64_t ovl_off = g_venice.mirror_shadow_ovl_start - fb_phys;
	size_t ovl_sz = g_venice.mirror_shadow_ovl_bytes;
	if (fb_va != NULL && ovl_off + (uint64_t)ovl_sz <= (uint64_t)fb_bytes) {
		uint8_t *ovl_dst = fb_va + (size_t)ovl_off;
		venice_wcomb_copy(ovl_dst, g_venice.mirror_shadow_top_va, ovl_sz);
		venice_barrier();
		venice_cache_clean(ovl_dst, ovl_sz);
	}
	/* fb_phys now holds its uncorrupted top rows again; reset shadow baseline */
	g_venice.mirror_shadow_valid = false;
}

static int
venice_enable_display_seq(uint32_t width, uint32_t height, bool force_set_mode,
                          bool allow_reinit, uint32_t *out_last_flags);
static uint32_t
venice_clamp_us(uint64_t start_us, uint64_t end_us);

#if !defined(VENICE_HFI_HOST_TEST)
static void venice_mirror_defer_kick_run(void);
static void venice_keepalive_run(void);

static void
venice_mirror_defer_kick_xnu_cb(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	venice_mirror_defer_kick_run();
}

static void
venice_keepalive_xnu_cb(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	venice_keepalive_run();
}

static void
venice_defer_init(void)
{
	if (g_venice.mirror_kick_call == NULL) {
		g_venice.mirror_kick_call = thread_call_allocate(venice_mirror_defer_kick_xnu_cb, NULL);
	}
	if (g_venice.keepalive_call == NULL) {
		g_venice.keepalive_call = thread_call_allocate(venice_keepalive_xnu_cb, NULL);
	}
}

static void
venice_defer_schedule(uint32_t delay_us)
{
	if (g_venice.mirror_kick_call != NULL &&
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u) {
		uint64_t deadline = 0u;
		uint32_t d_us = (delay_us == 0u) ? 1u : delay_us;
		clock_interval_to_deadline(d_us, (uint32_t)NSEC_PER_USEC, &deadline);
		(void)thread_call_enter_delayed(g_venice.mirror_kick_call, deadline);
	}
}

static void
venice_keepalive_schedule(uint32_t delay_us)
{
	if (g_venice.keepalive_call != NULL &&
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u) {
		uint64_t deadline = 0u;
		uint32_t d_us = (delay_us == 0u) ? 1u : delay_us;
		clock_interval_to_deadline(d_us, (uint32_t)NSEC_PER_USEC, &deadline);
		(void)thread_call_enter_delayed(g_venice.keepalive_call, deadline);
	}
}

static void
venice_defer_teardown(void)
{
	if (g_venice.mirror_kick_call != NULL) {
		thread_call_t call = g_venice.mirror_kick_call;
		(void)thread_call_cancel_wait(call);
		if (thread_call_free(call)) {
			g_venice.mirror_kick_call = NULL;
		}
	}
}

static void
venice_keepalive_teardown(void)
{
	if (g_venice.keepalive_call != NULL) {
		thread_call_t call = g_venice.keepalive_call;
		(void)thread_call_cancel_wait(call);
		if (thread_call_free(call)) {
			g_venice.keepalive_call = NULL;
		}
	}
}
#else
static inline void
venice_defer_init(void)
{
}

static inline void
venice_defer_schedule(uint32_t delay_us)
{
	venice_host_sched_defer_kick(delay_us);
}

static inline void
venice_keepalive_schedule(uint32_t delay_us)
{
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u) {
		venice_host_sched_keepalive(delay_us);
	}
}

static inline void
venice_defer_teardown(void)
{
	venice_host_cancel_defer_kick();
}

static inline void
venice_keepalive_teardown(void)
{
	venice_host_cancel_keepalive();
}
#endif

static void
venice_keepalive_arm_locked(void)
{
	if (!g_venice.opt_live_keepalive || g_venice.opt_keepalive_ms == 0u ||
	    g_venice.idle_timer_disabled ||
	    !g_venice.first_gram_committed || !g_venice.queues_created ||
	    g_venice.last_commit_fb_pa == 0u ||
	    ((g_venice.panel_blanked || g_venice.panel_dcs_off) &&
	     g_venice.opt_standby_pause_ka && g_venice.idle_timer_disabled) ||
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		return;
	}
	uint64_t ka_us   = (uint64_t)g_venice.opt_keepalive_ms * UINT64_C(1000);
	uint64_t now     = venice_now_us();
	uint64_t elapsed = (now >= g_venice.last_commit_done_us)
	    ? (now - g_venice.last_commit_done_us) : 0u;
	uint32_t rem_us  = (elapsed >= ka_us) ? 1000u : (uint32_t)(ka_us - elapsed);
	if (rem_us < 1000u) {
		rem_us = 1000u;
	}
	venice_keepalive_schedule(rem_us);
}

static void
venice_fire_retire_cb(uint64_t retired_cookie, uint64_t active_cookie, int rc)
{
	if (retired_cookie == 0u) {
		return;
	}
	venice_disp_retire_cb_t cb = NULL;
	void *ctx = NULL;
	while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
	}
	cb  = g_venice.retire_cb;
	ctx = g_venice.retire_ctx;
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
	if (cb != NULL) {
		cb(retired_cookie, active_cookie, rc, ctx);
	}
}

static int venice_present_locked(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                                 uint32_t row_bytes, uint32_t dst_w, uint32_t dst_h,
                                 uint64_t cookie);
static void *venice_map_fb_cached(uint64_t fb_pa, uint32_t row_bytes, uint32_t height, size_t *out_bytes);
static void venice_clean_fb_dcache(uint64_t fb_pa, uint32_t row_bytes, uint32_t height);

static void
venice_fb_sample_hash_and_clean(uint64_t fb_phys, uint32_t width, uint32_t height,
                                uint32_t row_bytes, uint64_t cookie, uint32_t *out_hash)
{
	/* VA-leak guard: never call ml_io_map_wcomb() on rotating high-DRAM flip buffers or MiniIOSurface. */
	if (cookie != 0u) {
		venice_barrier();
		if (out_hash != NULL) {
			*out_hash = 0u;
		}
		return;
	}
	venice_clean_fb_dcache(fb_phys, row_bytes, height);
	if (out_hash == NULL || !g_venice.opt_hash_dedup) {
		if (out_hash != NULL) {
			*out_hash = 0u;
		}
		return;
	}
	size_t fb_bytes = 0u;
	const uint8_t *fb_va = (const uint8_t *)venice_map_fb_cached(fb_phys, row_bytes, height, &fb_bytes);
	if (fb_va == NULL || fb_bytes == 0u) {
		*out_hash = 0u;
		return;
	}
	*out_hash = venice_mirror_sample_hash(fb_va, NULL, NULL,
	    fb_phys, 0u, 0u, false, false, width, height, row_bytes);
}

static int
venice_commit_with_enable_fallback(uint64_t commit_pa, uint32_t src_w, uint32_t src_h,
                                   uint32_t commit_stride, uint32_t dst_w, uint32_t dst_h,
                                   uint32_t *out_rx_flags)
{
	uint32_t rx_flags = 0u;
	int rc = venice_submit_commit_once(commit_pa, src_w, src_h, commit_stride, dst_w, dst_h, &rx_flags);
	if (rc != 0 && (rx_flags & VENICE_HFI_RX_DEV_ERR) != 0u && !g_venice.tried_enable_fallback) {
		g_venice.tried_enable_fallback      = true;
		g_venice.status.did_enable_fallback = true;
		if (venice_enable_display_fallback(dst_w, dst_h) == 0) {
			rx_flags = 0u;
			rc = venice_submit_commit_once(commit_pa, src_w, src_h, commit_stride, dst_w, dst_h, &rx_flags);
		}
	}
	if (out_rx_flags != NULL) {
		*out_rx_flags = rx_flags;
	}
	return rc;
}

static uint32_t
venice_te_min_cadence_us(void)
{
	if (g_venice.opt_target_hz == 60u) {
		return VENICE_DISP_CADENCE_60HZ_US;
	}
	if (g_venice.opt_target_hz == 90u) {
		return VENICE_DISP_CADENCE_90HZ_US;
	}
	if (g_venice.opt_target_hz == 120u) {
		return VENICE_DISP_CADENCE_120HZ_US;
	}
	return g_venice.opt_min_gap_ms * 1000u;
}

static uint32_t
venice_te_auto_max_wait_us(void)
{
	uint32_t est = g_venice.te_sync_est_per_us;
	if (est >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US && est <= 8800u) {
		uint32_t cap = est + 600u;
		return (cap <= 9000u) ? cap : 9000u;
	}
	if (g_venice.opt_target_hz == 120u) {
		return VENICE_DISP_TE_SYNC_MAX_WAIT_120_US;
	}
	if (g_venice.opt_target_hz == 90u) {
		return VENICE_DISP_TE_SYNC_MAX_WAIT_90_US;
	}
	return VENICE_DISP_TE_SYNC_MAX_WAIT_60_US;
}

static uint32_t
venice_te_late_thresh_us(void)
{
	if (g_venice.opt_target_hz == 120u) {
		return VENICE_DISP_TE_SYNC_LATE_120_US;
	}
	if (g_venice.opt_target_hz == 90u) {
		return VENICE_DISP_TE_SYNC_LATE_90_US;
	}
	return VENICE_DISP_TE_SYNC_LATE_60_US;
}

static void
venice_te_sleep_1ms(void)
{
#ifdef VENICE_HFI_HOST_TEST
	venice_udelay(1000u);
#else
	IOSleep(1u);
#endif
}

static void
venice_te_record_edge_period(uint64_t now)
{
	if (g_venice.te_sync_last_edge_us != 0u && now > g_venice.te_sync_last_edge_us) {
		uint32_t p = venice_clamp_us(g_venice.te_sync_last_edge_us, now);
		if (p >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US &&
		    p <= VENICE_DISP_TE_SYNC_MAX_PERIOD_US) {
			g_venice.te_sync_per_last_us = p;
			if (g_venice.te_sync_per_min_us == 0u || p < g_venice.te_sync_per_min_us) {
				g_venice.te_sync_per_min_us = p;
			}
			if (p > g_venice.te_sync_per_max_us) {
				g_venice.te_sync_per_max_us = p;
			}
			uint32_t ref_per = g_venice.te_sync_cal_per_us
			    ? g_venice.te_sync_cal_per_us : g_venice.te_sync_est_per_us;
			bool single_period = (ref_per < VENICE_DISP_TE_SYNC_MIN_PERIOD_US) ||
			    (p >= (ref_per * 4u) / 5u && p <= (ref_per * 5u) / 4u);
			if (single_period) {
				if (g_venice.te_sync_est_per_us == 0u) {
					g_venice.te_sync_est_per_us = p;
				} else {
					g_venice.te_sync_est_per_us =
					    (g_venice.te_sync_est_per_us * 7u + p) / 8u;
				}
			}
		}
	}
	g_venice.te_sync_last_edge_us = now;
}

static void
venice_te_record_cadence(uint64_t commit_us)
{
	if (g_venice.te_sync_prev_commit_us != 0u && commit_us > g_venice.te_sync_prev_commit_us) {
		uint32_t dt = venice_clamp_us(g_venice.te_sync_prev_commit_us, commit_us);
		if (dt < 50000u) {
			g_venice.te_sync_cadence_total++;
			if (dt > VENICE_DISP_TE_SYNC_LATE_60_US) {
				g_venice.te_sync_cadence_over18++;
			}
			if (dt > venice_te_late_thresh_us()) {
				g_venice.te_sync_cadence_over_tgt++;
			}
		}
	}
	g_venice.te_sync_prev_commit_us = commit_us;
}

static void
venice_te_sync_reset_stats(void)
{
	g_venice.te_sync_active          = false;
	g_venice.te_sync_fallback        = false;
	g_venice.te_sync_cal_done        = false;
	g_venice.te_sync_cfg_seen        = 0u;
	g_venice.te_sync_cal_edges       = 0u;
	g_venice.te_sync_cal_per_us      = 0u;
	g_venice.te_sync_est_per_us      = 0u;
	g_venice.te_sync_hits            = 0u;
	g_venice.te_sync_tmo             = 0u;
	g_venice.te_sync_consec_tmo      = 0u;
	g_venice.te_sync_skipped_edges   = 0u;
	g_venice.te_sync_late_bypass     = 0u;
	g_venice.te_sync_cap_bypass      = 0u;
	g_venice.te_sync_sleep_us        = 0u;
	g_venice.te_sync_spin_us         = 0u;
	g_venice.te_sync_per_min_us      = 0u;
	g_venice.te_sync_per_max_us      = 0u;
	g_venice.te_sync_per_last_us     = 0u;
	g_venice.te_sync_wait_max_us     = 0u;
	g_venice.te_sync_wait_samples    = 0u;
	g_venice.te_sync_wait_total_us   = 0u;
	g_venice.te_sync_last_edge_us    = 0u;
	g_venice.te_sync_prev_commit_us  = 0u;
	g_venice.te_sync_cadence_total   = 0u;
	g_te_tail_waits = g_te_tail_hits = g_te_sleep_rises = 0u;
	g_te_last_was_edge = true;
	g_te_sleep_est_us = VENICE_DISP_TE_SYNC_SLEEP_THRESH_US;
	g_te_sleep_cnt = g_te_sleep_over_cnt = g_te_sleep_over_max_us = 0u;
	g_te_sleep_over_sum_us = 0u;
	g_te_gap_suppressed = g_te_relock_cnt = g_te_late_defer_cnt = 0u;
	g_te_prev_sched_edge_us = 0u;
	g_te_lead_since_anchor = g_te_reanchor_cnt = g_te_lead_submit_cnt = 0u;
	g_te_long_trig_streak = 0u;
	g_te_ra_frames_cnt = g_te_ra_time_cnt = g_te_ra_streak_cnt = 0u;
	g_te_ra_tmo_cnt = g_te_lead_cap_cnt = 0u;
	g_te_ra_backoff_rem = g_te_ra_backoff_skip_cnt = 0u;
	g_te_last_commit_used_lead = false;
	for (uint32_t i = 0u; i < 5u; i++) {
		g_te_trig_hist[i] = 0u;
	}
	g_venice.te_sync_cadence_over18  = 0u;
	g_venice.te_sync_cadence_over_tgt = 0u;
}

/* Strictly read-only GPIO 86 (mdp_vsync_p) TE rising-edge period calibration */
static void
venice_te_sync_calibrate_ro(void)
{
	if (g_venice.te_sync_cal_done || g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_OFF) {
		return;
	}
	g_venice.te_sync_cal_done = true;
	if (g_venice.tlmm_va == 0u && venice_ensure_mmio_mapped(true) != 0) {
		g_venice.te_sync_active = false;
		g_venice.te_sync_fallback = (g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_ON ||
		                             g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_LEGACY);
		return;
	}
	uint32_t cfg = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_CFG);
	g_venice.te_sync_cfg_seen = cfg;
	bool func_ok = ((cfg & VENICE_TLMM_CFG_FUNC_MASK) == (1u << VENICE_TLMM_CFG_FUNC_SHIFT));
	uint32_t prev = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
	uint64_t t_start = venice_now_us();
	uint64_t t_prev_rise = 0u;
	uint64_t per_sum = 0u;
	uint32_t per_cnt = 0u;
	uint32_t rise_edges = 0u;

	const uint32_t max_steps = (VENICE_DISP_TE_SYNC_CAL_WINDOW_US / VENICE_DISP_TE_SYNC_STEP_US) + 2u;
	for (uint32_t i = 0u; i < max_steps; i++) {
		if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
			break;
		}
		venice_udelay(VENICE_DISP_TE_SYNC_STEP_US);
		uint64_t now = venice_now_us();
		uint32_t cur = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
		if (prev == 0u && cur != 0u) {
			rise_edges++;
			if (t_prev_rise != 0u && now > t_prev_rise) {
				uint32_t p = venice_clamp_us(t_prev_rise, now);
				per_sum += p;
				per_cnt++;
				if (g_venice.te_sync_per_min_us == 0u || p < g_venice.te_sync_per_min_us) {
					g_venice.te_sync_per_min_us = p;
				}
				if (p > g_venice.te_sync_per_max_us) {
					g_venice.te_sync_per_max_us = p;
				}
				g_venice.te_sync_per_last_us = p;
			}
			t_prev_rise = now;
		}
		prev = cur;
		if (now >= t_start && (now - t_start) >= VENICE_DISP_TE_SYNC_CAL_WINDOW_US) {
			break;
		}
	}
	g_venice.te_sync_cal_edges = rise_edges;
	uint32_t avg_per = (per_cnt > 0u) ? (uint32_t)(per_sum / per_cnt) : 0u;
	g_venice.te_sync_cal_per_us = avg_per;
	g_venice.te_sync_est_per_us = avg_per;
	bool per_ok = (avg_per >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US &&
	               avg_per <= VENICE_DISP_TE_SYNC_MAX_PERIOD_US);
	if (g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_ON ||
	    g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_LEGACY) {
		if (func_ok && per_ok) {
			g_venice.te_sync_active   = true;
			g_venice.te_sync_fallback = false;
			g_venice.te_sync_last_edge_us = t_prev_rise;
		} else {
			g_venice.te_sync_active   = false;
			g_venice.te_sync_fallback = true;
		}
	}
	uint32_t hz_x10 = (avg_per > 0u) ? (uint32_t)(10000000ull / avg_per) : 0u;
	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-DISP-TE-CAL: mode=%u cfg=0x%x func_ok=%u edges=%u per_us=%u min=%u max=%u hz_x10=%u target_hz=%u active=%u fb=%u",
	    g_venice.opt_te_sync, cfg, func_ok ? 1u : 0u, rise_edges, avg_per,
	    g_venice.te_sync_per_min_us, g_venice.te_sync_per_max_us, hz_x10,
	    g_venice.opt_target_hz,
	    g_venice.te_sync_active ? 1u : 0u,
	    g_venice.te_sync_fallback ? 1u : 0u);
	venice_log_str(g_venice.log_stage);
}

/*
 * Predict microseconds from `now` until the next rising TE edge that satisfies
 * cadence_us relative to te_sync_prev_commit_us. Returns 0 if anchor unavailable.
 */
static uint32_t
venice_te_predict_wait_us(uint64_t now, uint32_t cadence_us)
{
	uint32_t per = g_venice.te_sync_est_per_us;
	uint64_t anchor = g_venice.te_sync_last_edge_us;
	if (per < VENICE_DISP_TE_SYNC_MIN_PERIOD_US || anchor == 0u || now < anchor) {
		return 0u;
	}
	uint64_t delta = now - anchor;
	uint64_t rem = per - (delta % per);
	uint64_t next_edge = now + rem;
	if (g_venice.te_sync_prev_commit_us != 0u && cadence_us > 0u &&
	    next_edge >= g_venice.te_sync_prev_commit_us &&
	    (next_edge - g_venice.te_sync_prev_commit_us) < (uint64_t)cadence_us) {
		uint64_t need = (uint64_t)cadence_us - (next_edge - g_venice.te_sync_prev_commit_us);
		uint64_t extra_periods = (need + per - 1u) / per;
		next_edge += extra_periods * per;
	}
	return (next_edge > now) ? venice_clamp_us(now, next_edge) : 0u;
}

static void
venice_te_record_sleep_sample(uint64_t slp)
{
	g_venice.te_sync_sleep_us += slp;
	g_te_sleep_cnt++;
	if (slp > 1000u) {
		uint32_t ov = (slp > 100000u) ? 99000u : (uint32_t)(slp - 1000u);
		if (ov > g_te_sleep_over_max_us) {
			g_te_sleep_over_max_us = ov;
		}
		/* v6: count material IOSleep(1) overshoot (> 500 us above 1 ms) so normal
		 * XNU timer wakeup slack (~1163 us avg in R1256) does not report 100% ov. */
		if (slp > VENICE_DISP_TE_SYNC_SLEEP_OVER_US) {
			g_te_sleep_over_cnt++;
			g_te_sleep_over_sum_us += ov;
		}
	}
	uint32_t cl = (slp < 1000u) ? 1000u : (slp > 3500u ? 3500u : (uint32_t)slp);
	if (cl > g_te_sleep_est_us) {
		g_te_sleep_est_us = (g_te_sleep_est_us + cl) / 2u;
	} else {
		g_te_sleep_est_us = (g_te_sleep_est_us * 7u + cl) / 8u;
	}
}

static uint32_t
venice_te_dyn_sleep_guard_us(uint32_t spin_guard)
{
	uint32_t sleep_guard = VENICE_DISP_TE_SYNC_SLEEP_THRESH_US;
	uint32_t est_s = (g_te_sleep_est_us >= 1000u) ? g_te_sleep_est_us : 1500u;
	uint32_t dyn = est_s + spin_guard;
	if (dyn > 4500u) {
		dyn = 4500u;
	}
	if (dyn > sleep_guard) {
		sleep_guard = dyn;
	}
	return sleep_guard;
}

static uint64_t
venice_te_predict_next_edge_abs(uint64_t now, uint64_t anchor, uint32_t per,
                                uint64_t prev_sched_us, uint32_t cadence_us)
{
	uint64_t delta = now - anchor;
	uint64_t rem = per - (delta % per);
	uint64_t next_edge = now + rem;
	if (prev_sched_us != 0u && cadence_us > 0u &&
	    next_edge >= prev_sched_us &&
	    (next_edge - prev_sched_us) < (uint64_t)cadence_us) {
		uint64_t need = (uint64_t)cadence_us - (next_edge - prev_sched_us);
		uint64_t extra_periods = (need + per - 1u) / per;
		next_edge += extra_periods * per;
	}
	return next_edge;
}

/*
 * xnu-venice-disp-vsync-v6 (venice_disp_te_120=2):
 *   Pre-TE phase-lead pacing @ 120 Hz. Breaks the R1256 wait(5.24ms) + trig(>=6ms)
 *   double-wait (16.65ms / 60Hz) by submitting SET_PROPERTY + DISPLAY_FRAME_TRIGGER
 *   lead_us (default 2500 us) BEFORE the next predicted GPIO 86 TE rising edge so
 *   DCP latches the frame onto that edge in ~lead_us - sp_us instead of stalling
 *   for an extra ~8.15 ms period. Periodically re-anchors onto a real read-only
 *   GPIO 86 rising edge (every ~120 frames, >= 2 s, or after 2 consecutive >= 6 ms
 *   triggers on aimed submits) with multi-period sub-microsecond period refinement.
 */
static void
venice_te_sync_wait_lead_120(uint64_t t0, uint32_t cadence_us, uint32_t max_wait_us)
{
	if (max_wait_us == 0u) {
		g_venice.te_sync_cap_bypass++;
		g_te_last_was_edge = false;
		g_te_last_commit_used_lead = false;
		venice_te_record_cadence(t0);
		return;
	}
	uint32_t budget_us = g_venice.opt_te_timeout_us;
	if (budget_us < VENICE_DISP_TE_SYNC_TIMEOUT_MIN_US) {
		budget_us = VENICE_DISP_TE_SYNC_TIMEOUT_DEFAULT_US;
	}
	uint32_t spin_guard = g_venice.opt_te_spin_us;
	uint32_t sleep_guard = venice_te_dyn_sleep_guard_us(spin_guard);
	uint32_t per = g_venice.te_sync_est_per_us;
	uint64_t now = t0;

	bool ra_no_anchor = (g_venice.te_sync_last_edge_us == 0u) ||
	    (now < g_venice.te_sync_last_edge_us);
	bool ra_frames = (g_te_lead_since_anchor >= VENICE_DISP_TE_REANCHOR_FRAMES);
	bool ra_time = !ra_no_anchor &&
	    ((now - g_venice.te_sync_last_edge_us) >= VENICE_DISP_TE_REANCHOR_US);
	bool ra_streak = (g_te_long_trig_streak >= VENICE_DISP_TE_LONG_TRIG_STREAK_MAX);
	bool need_reanchor = false;
	if (ra_no_anchor) {
		need_reanchor = true;
	} else if (g_te_ra_backoff_rem > 0u) {
		g_te_ra_backoff_rem--;
		if (ra_streak || ra_time || ra_frames) {
			g_te_ra_backoff_skip_cnt++;
		}
	} else if (ra_streak) {
		need_reanchor = true;
		g_te_ra_streak_cnt++;
	} else if (ra_time) {
		need_reanchor = true;
		g_te_ra_time_cnt++;
	} else if (ra_frames) {
		need_reanchor = true;
		g_te_ra_frames_cnt++;
	}
	if (need_reanchor) {
		uint64_t old_anchor = g_venice.te_sync_last_edge_us;
		uint64_t ra_limit = (uint64_t)per + 2000u;
		if (ra_limit > (uint64_t)budget_us) {
			ra_limit = (uint64_t)budget_us;
		}
		uint32_t ra_sleep_guard = (sleep_guard > VENICE_DISP_TE_REANCHOR_SPIN_GUARD_US)
		    ? sleep_guard : VENICE_DISP_TE_REANCHOR_SPIN_GUARD_US;
		uint32_t prev = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
		bool got_edge = false;
		uint64_t edge_us = now;
		uint32_t max_steps = (uint32_t)(ra_limit / VENICE_DISP_TE_SYNC_STEP_US) + 4u;
		for (uint32_t i = 0u; i < max_steps; i++) {
			if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
				return;
			}
			uint64_t before = venice_now_us();
			uint64_t elapsed = (before >= t0) ? (before - t0) : 0u;
			if (elapsed >= ra_limit) {
				break;
			}
			uint64_t rem_b = ra_limit - elapsed;
			uint32_t rem_p = venice_te_predict_wait_us(before, 0u);
			bool do_sleep = (rem_b > ra_sleep_guard) &&
			    (old_anchor == 0u || before < old_anchor || rem_p > ra_sleep_guard);
			if (do_sleep) {
				venice_te_sleep_1ms();
				uint64_t after = venice_now_us();
				if (after > before) {
					venice_te_record_sleep_sample(after - before);
				}
				uint32_t woke = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
				if (prev == 0u && woke != 0u) {
					g_te_sleep_rises++;
				}
				prev = woke;
				continue;
			}
			venice_udelay(VENICE_DISP_TE_SYNC_STEP_US);
			uint64_t cur_t = venice_now_us();
			if (cur_t > before) {
				g_venice.te_sync_spin_us += (cur_t - before);
			}
			uint32_t cur = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
			if (prev == 0u && cur != 0u) {
				got_edge = true;
				edge_us = cur_t;
				break;
			}
			prev = cur;
		}
		if (!got_edge) {
			uint64_t done = venice_now_us();
			uint32_t wait_us = (done >= t0) ? venice_clamp_us(t0, done) : 0u;
			g_venice.te_sync_wait_total_us += wait_us;
			g_venice.te_sync_wait_samples++;
			if (wait_us > g_venice.te_sync_wait_max_us) {
				g_venice.te_sync_wait_max_us = wait_us;
			}
			g_venice.te_sync_cap_bypass++;
			g_te_ra_tmo_cnt++;
			g_te_lead_since_anchor = 0u;
			g_te_long_trig_streak = 0u;
			g_te_prev_sched_edge_us = 0u;
			g_te_ra_backoff_rem = VENICE_DISP_TE_REANCHOR_BACKOFF_FRAMES;
			g_te_last_was_edge = false;
			g_te_last_commit_used_lead = false;
			venice_te_record_cadence(done);
			return;
		}
		if (old_anchor != 0u && edge_us > old_anchor) {
			uint64_t elapsed_a = edge_us - old_anchor;
			if (elapsed_a <= VENICE_DISP_TE_SYNC_MAX_PERIOD_US) {
				venice_te_record_edge_period(edge_us);
			} else if (elapsed_a >= 60000u && elapsed_a <= 5000000u && per >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US) {
				uint64_t k = (elapsed_a + (uint64_t)(per / 2u)) / (uint64_t)per;
				if (k >= 1u) {
					uint64_t expected = k * (uint64_t)per;
					uint64_t err = (elapsed_a > expected) ? (elapsed_a - expected) : (expected - elapsed_a);
					if (err < (uint64_t)(per / 4u)) {
						uint32_t m_per = (uint32_t)((elapsed_a + k / 2u) / k);
						if (m_per >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US && m_per <= 8800u) {
							g_venice.te_sync_est_per_us = (g_venice.te_sync_est_per_us * 3u + m_per) / 4u;
						}
					}
				}
				g_venice.te_sync_last_edge_us = edge_us;
			} else {
				g_venice.te_sync_last_edge_us = edge_us;
			}
		} else {
			g_venice.te_sync_last_edge_us = edge_us;
		}
		per = g_venice.te_sync_est_per_us;
		g_te_lead_since_anchor = 0u;
		g_te_long_trig_streak = 0u;
		g_te_prev_sched_edge_us = 0u;
		g_te_ra_backoff_rem = 0u;
		g_te_reanchor_cnt++;
		g_venice.te_sync_consec_tmo = 0u;
		g_te_last_was_edge = true;
		now = edge_us;
	}

	uint32_t lead_us = g_te_opt_lead_us;
	if (lead_us + 500u >= per) {
		lead_us = (per > 1000u) ? (per - 1000u) : 0u;
	}
	uint64_t target_edge = venice_te_predict_next_edge_abs(
	    now, g_venice.te_sync_last_edge_us, per, g_te_prev_sched_edge_us, cadence_us);
	if (g_venice.opt_te_late_bypass && g_venice.te_sync_prev_commit_us != 0u &&
	    t0 >= g_venice.te_sync_prev_commit_us &&
	    (t0 - g_venice.te_sync_prev_commit_us) >= (uint64_t)venice_te_late_thresh_us()) {
		uint64_t rem_to_edge = (target_edge > now) ? (target_edge - now) : 0u;
		if (rem_to_edge > 0u && rem_to_edge <= 1000u && rem_to_edge <= max_wait_us) {
			g_te_late_defer_cnt++;
		} else {
			g_venice.te_sync_late_bypass++;
			g_te_last_was_edge = false;
			g_te_last_commit_used_lead = false;
			venice_te_record_cadence(now);
			return;
		}
	}

	uint64_t target_submit = (target_edge > (uint64_t)lead_us) ? (target_edge - (uint64_t)lead_us) : now;
	uint64_t wait_limit_us = (uint64_t)budget_us;
	if (!need_reanchor && (uint64_t)max_wait_us < wait_limit_us) {
		wait_limit_us = (uint64_t)max_wait_us;
	}
	if (target_submit > now) {
		uint64_t needed = target_submit - now;
		if (needed > wait_limit_us && !need_reanchor) {
			uint64_t done = venice_now_us();
			uint32_t wait_us = (done >= t0) ? venice_clamp_us(t0, done) : 0u;
			g_venice.te_sync_wait_total_us += wait_us;
			g_venice.te_sync_wait_samples++;
			if (wait_us > g_venice.te_sync_wait_max_us) {
				g_venice.te_sync_wait_max_us = wait_us;
			}
			g_venice.te_sync_cap_bypass++;
			g_te_lead_cap_cnt++;
			g_te_last_was_edge = false;
			g_te_last_commit_used_lead = false;
			venice_te_record_cadence(done);
			return;
		}
		uint32_t max_steps = (uint32_t)(wait_limit_us / VENICE_DISP_TE_SYNC_STEP_US) + 4u;
		for (uint32_t i = 0u; i < max_steps; i++) {
			if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
				return;
			}
			uint64_t before = venice_now_us();
			uint64_t elapsed = (before >= t0) ? (before - t0) : 0u;
			if (elapsed >= wait_limit_us || before >= target_submit) {
				break;
			}
			uint64_t rem_target = target_submit - before;
			uint64_t rem_budget = wait_limit_us - elapsed;
			if (rem_target > sleep_guard && rem_budget > sleep_guard) {
				venice_te_sleep_1ms();
				uint64_t after = venice_now_us();
				if (after > before) {
					venice_te_record_sleep_sample(after - before);
				}
				continue;
			}
			venice_udelay(VENICE_DISP_TE_SYNC_STEP_US);
			uint64_t cur_t = venice_now_us();
			if (cur_t > before) {
				g_venice.te_sync_spin_us += (cur_t - before);
			}
		}
	}

	uint64_t done = venice_now_us();
	uint32_t wait_us = (done >= t0) ? venice_clamp_us(t0, done) : 0u;
	g_venice.te_sync_wait_total_us += wait_us;
	g_venice.te_sync_wait_samples++;
	if (wait_us > g_venice.te_sync_wait_max_us) {
		g_venice.te_sync_wait_max_us = wait_us;
	}
	uint32_t rem_edge_done = (target_edge > done) ? venice_clamp_us(done, target_edge) : 0u;
	g_venice.te_sync_hits++;
	g_venice.te_sync_consec_tmo = 0u;
	g_te_last_was_edge = true;
	g_te_prev_sched_edge_us = target_edge;
	g_te_lead_submit_cnt++;
	g_te_lead_since_anchor++;
	g_te_last_commit_used_lead = (rem_edge_done >= VENICE_DISP_TE_LEAD_SAFE_SUBMIT_US);
	venice_te_record_cadence(done);
}

/*
 * xnu-venice-disp-vsync-v2:
 *   mode 1 (smart): deadline / non-blocking TE phase alignment.
 *     - Bypasses TE wait immediately when already past target late threshold
 *       (late_bypass=1) so late frames never burn another 8-16 ms spinning.
 *     - Caps total wait per commit to max_wait_us (default 2.5 ms @ 120 Hz,
 *       3.5 ms @ 90 Hz, 4.0 ms @ 60 Hz; 0 = pure non-blocking check).
 *     - Uses IOSleep(1) when > 1.5 ms remains to yield CPU to GPU/compositor,
 *       and short udelay(50) only in the final window.
 *   mode 3 (legacy): exact vsync-v1 blocking TE wait (for A/B comparison).
 * Strictly read-only on TLMM GPIO 86.
 */
static void
venice_te_sync_wait_edge(bool is_keepalive)
{
	if (is_keepalive || (g_venice.opt_te_sync != VENICE_DISP_TE_SYNC_ON &&
	                     g_venice.opt_te_sync != VENICE_DISP_TE_SYNC_LEGACY)) {
		return;
	}
	if (!g_venice.te_sync_cal_done) {
		venice_te_sync_calibrate_ro();
	}
	if (!g_venice.te_sync_active || g_venice.te_sync_fallback) {
		return;
	}
	bool smart = (g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_ON);
	uint64_t t0 = venice_now_us();
	uint32_t cadence_us = venice_te_min_cadence_us();

	if (smart) {
		uint32_t late_us = venice_te_late_thresh_us();
		uint32_t max_wait_us = g_venice.opt_te_max_wait_set
		    ? g_venice.opt_te_max_wait_us
		    : venice_te_auto_max_wait_us();
		if (g_te_opt_120 == VENICE_DISP_TE_120_LEAD &&
		    g_venice.opt_target_hz == 120u &&
		    g_venice.te_sync_est_per_us >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US &&
		    g_venice.te_sync_est_per_us <= 8800u) {
			venice_te_sync_wait_lead_120(t0, cadence_us, max_wait_us);
			return;
		}
		uint32_t pred_us = venice_te_predict_wait_us(t0, cadence_us);
		if (g_venice.opt_te_late_bypass && g_venice.te_sync_prev_commit_us != 0u &&
		    t0 >= g_venice.te_sync_prev_commit_us &&
		    (t0 - g_venice.te_sync_prev_commit_us) >= (uint64_t)late_us) {
			/* v5: when te_120=1 and an aligned 120 Hz edge is imminent (<= 1 ms), wait tear-free. */
			if (g_te_opt_120 != VENICE_DISP_TE_120_OFF && g_venice.opt_target_hz == 120u &&
			    max_wait_us > 0u &&
			    g_venice.te_sync_est_per_us >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US &&
			    g_venice.te_sync_est_per_us <= 8800u &&
			    pred_us > 0u && pred_us <= 1000u && pred_us <= max_wait_us) {
				g_te_late_defer_cnt++;
			} else {
				/* Frame is already late: commit immediately with zero stall. */
				g_venice.te_sync_late_bypass++;
				g_te_last_was_edge = false;
				venice_te_record_cadence(t0);
				return;
			}
		}
		if (max_wait_us == 0u) {
			/* Pure non-blocking mode: commit immediately. */
			g_venice.te_sync_cap_bypass++;
			g_te_last_was_edge = false;
			venice_te_record_cadence(t0);
			return;
		}
		uint32_t eff_max_wait_us = max_wait_us;
		if (pred_us > max_wait_us + 200u) {
			/* v5: break post-bypass feedback loop with one bounded re-lock wait onto TE phase. */
			if (g_te_opt_120 != VENICE_DISP_TE_120_OFF && !g_venice.opt_te_max_wait_set &&
			    g_venice.opt_target_hz == 120u && !g_te_last_was_edge &&
			    g_venice.te_sync_est_per_us >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US &&
			    g_venice.te_sync_est_per_us <= 8800u) {
				uint32_t relock_cap = g_venice.te_sync_est_per_us + 7000u;
				if (relock_cap > eff_max_wait_us) {
					eff_max_wait_us = relock_cap;
				}
				g_te_relock_cnt++;
			} else {
				/* Next aligned edge is too far away: avoid burning max_wait_us in vain. */
				g_venice.te_sync_cap_bypass++;
				g_te_last_was_edge = false;
				venice_te_record_cadence(t0);
				return;
			}
		}

		uint32_t budget_us = g_venice.opt_te_timeout_us;
		if (budget_us < VENICE_DISP_TE_SYNC_TIMEOUT_MIN_US) {
			budget_us = VENICE_DISP_TE_SYNC_TIMEOUT_DEFAULT_US;
		}
		uint64_t wait_limit_us = (eff_max_wait_us < budget_us) ? (uint64_t)eff_max_wait_us : (uint64_t)budget_us;
		uint32_t prev = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
		bool got_edge = false;
		uint64_t edge_us = t0;
		uint32_t spin_guard = g_venice.opt_te_spin_us;
		uint32_t sleep_guard = (g_te_opt_120 != VENICE_DISP_TE_120_OFF)
		    ? venice_te_dyn_sleep_guard_us(spin_guard)
		    : VENICE_DISP_TE_SYNC_SLEEP_THRESH_US;
		/* Prediction wraps to the next period even when this edge is a few
		 * microseconds late. Preserve fine polling in that narrow tail instead
		 * of taking another 1ms sleep over an imminent low-to-high transition.
		 * Never extend the v3 wait budget or infer an edge from the clock. */
		const uint32_t tail_us = spin_guard < 500u ? spin_guard : 500u;
		uint32_t tail_steps = 0u;
		uint32_t max_steps = (uint32_t)(wait_limit_us / VENICE_DISP_TE_SYNC_STEP_US) + 4u;

		for (uint32_t i = 0u; i < max_steps; i++) {
			if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
				return;
			}
			uint64_t before = venice_now_us();
			uint64_t elapsed = (before >= t0) ? (before - t0) : 0u;
			if (elapsed >= wait_limit_us) {
				break;
			}
			uint64_t rem_budget = wait_limit_us - elapsed;
			uint32_t rem_pred = venice_te_predict_wait_us(before, cadence_us);
			const bool would_sleep = rem_budget > sleep_guard &&
			    rem_pred > sleep_guard && rem_pred > spin_guard;
			const uint32_t period = g_venice.te_sync_est_per_us;
			const bool tail = would_sleep && prev == 0u && g_venice.opt_target_hz == 120u &&
			    period >= VENICE_DISP_TE_SYNC_MIN_PERIOD_US && period <= 8800u &&
			    rem_pred <= period && period - rem_pred < tail_us &&
			    before >= g_venice.te_sync_prev_commit_us &&
			    before - g_venice.te_sync_prev_commit_us >= cadence_us &&
			    tail_steps < tail_us / VENICE_DISP_TE_SYNC_STEP_US;
			if (would_sleep && !tail) {
				venice_te_sleep_1ms();
				uint64_t after = venice_now_us();
				if (after > before) {
					venice_te_record_sleep_sample(after - before);
				}
				const uint32_t woke = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
				if (prev == 0u && woke != 0u) {
					/* Coarse wake samples have unknown phase. Count only. */
					g_te_sleep_rises++;
				}
				prev = woke;
				continue;
			}
			if (tail && tail_steps++ == 0u) {
				g_te_tail_waits++;
			}
			venice_udelay(VENICE_DISP_TE_SYNC_STEP_US);
			uint64_t now = venice_now_us();
			if (now > before) {
				g_venice.te_sync_spin_us += (now - before);
			}
			uint32_t cur = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
			bool past_cadence = (g_venice.te_sync_prev_commit_us == 0u ||
			                     cadence_us == 0u ||
			                     now < g_venice.te_sync_prev_commit_us ||
			                     (now - g_venice.te_sync_prev_commit_us) >= (uint64_t)cadence_us);
			if (prev == 0u && cur != 0u) {
				venice_te_record_edge_period(now);
				if (past_cadence) {
					if (tail) {
						g_te_tail_hits++;
					}
					got_edge = true;
					edge_us = now;
					break;
				}
				g_venice.te_sync_skipped_edges++;
			}
			prev = cur;
		}

		uint64_t done = venice_now_us();
		uint32_t wait_us = (done >= t0) ? venice_clamp_us(t0, done) : 0u;
		g_venice.te_sync_wait_total_us += wait_us;
		g_venice.te_sync_wait_samples++;
		if (wait_us > g_venice.te_sync_wait_max_us) {
			g_venice.te_sync_wait_max_us = wait_us;
		}
		if (got_edge) {
			g_venice.te_sync_hits++;
			g_venice.te_sync_consec_tmo = 0u;
			g_te_last_was_edge = true;
			if (g_venice.opt_te_phase_us > 0u &&
			    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u) {
				venice_udelay(g_venice.opt_te_phase_us);
			}
			venice_te_record_cadence(edge_us);
		} else {
			/* Wait cap reached cleanly: proceed without stalling or false fallback. */
			g_venice.te_sync_cap_bypass++;
			g_te_last_was_edge = false;
			venice_te_record_cadence(done);
		}
		return;
	}

	/* Legacy mode 3: exact vsync-v1 blocking TE wait (for A/B comparison). */
	uint32_t budget_us = g_venice.opt_te_timeout_us;
	if (budget_us < VENICE_DISP_TE_SYNC_TIMEOUT_MIN_US) {
		budget_us = VENICE_DISP_TE_SYNC_TIMEOUT_DEFAULT_US;
	}
	uint64_t wait_limit_us = (uint64_t)budget_us + (uint64_t)cadence_us;
	uint32_t prev = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
	bool got_edge = false;
	uint64_t edge_us = t0;

	uint32_t max_steps = (uint32_t)(wait_limit_us / VENICE_DISP_TE_SYNC_STEP_US) + 2u;
	for (uint32_t i = 0u; i < max_steps; i++) {
		if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
			return;
		}
		venice_udelay(VENICE_DISP_TE_SYNC_STEP_US);
		uint64_t now = venice_now_us();
		g_venice.te_sync_spin_us += VENICE_DISP_TE_SYNC_STEP_US;
		uint32_t cur = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
		bool past_cadence = (g_venice.te_sync_prev_commit_us == 0u ||
		                     cadence_us == 0u ||
		                     now < g_venice.te_sync_prev_commit_us ||
		                     (now - g_venice.te_sync_prev_commit_us) >= (uint64_t)cadence_us);
		if (prev == 0u && cur != 0u) {
			venice_te_record_edge_period(now);
			if (past_cadence) {
				got_edge = true;
				edge_us = now;
				break;
			}
			g_venice.te_sync_skipped_edges++;
		}
		prev = cur;
		if (now >= t0 && (now - t0) >= wait_limit_us) {
			break;
		}
	}

	uint64_t done = venice_now_us();
	uint32_t wait_us = (done >= t0) ? venice_clamp_us(t0, done) : 0u;
	g_venice.te_sync_wait_total_us += wait_us;
	g_venice.te_sync_wait_samples++;
	if (wait_us > g_venice.te_sync_wait_max_us) {
		g_venice.te_sync_wait_max_us = wait_us;
	}
	if (got_edge) {
		g_venice.te_sync_hits++;
		g_venice.te_sync_consec_tmo = 0u;
		if (g_venice.opt_te_phase_us > 0u &&
		    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u) {
			venice_udelay(g_venice.opt_te_phase_us);
		}
		venice_te_record_cadence(edge_us);
	} else {
		g_venice.te_sync_tmo++;
		g_venice.te_sync_consec_tmo++;
		g_venice.te_sync_prev_commit_us = done;
		if (g_venice.te_sync_consec_tmo >= VENICE_DISP_TE_SYNC_MAX_CONSEC_TMO) {
			g_venice.te_sync_fallback = true;
			g_venice.te_sync_active   = false;
			(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
			    "VENICE-DISP-TE-FALLBACK: consec_tmo=%u total_tmo=%u hits=%u -> min_gap_ms=%u",
			    g_venice.te_sync_consec_tmo, g_venice.te_sync_tmo,
			    g_venice.te_sync_hits, g_venice.opt_min_gap_ms);
			venice_log_str(g_venice.log_stage);
		}
	}
}

static void
venice_pace_commit_gap(void)
{
	if (g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_AUDIT && !g_venice.te_sync_cal_done) {
		venice_te_sync_calibrate_ro();
	}
	if (g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_ON ||
	    g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_LEGACY) {
		if (!g_venice.te_sync_cal_done) {
			venice_te_sync_calibrate_ro();
		}
		if (g_venice.te_sync_active && !g_venice.te_sync_fallback) {
			venice_te_sync_wait_edge(false);
			return;
		}
	}
	if (g_venice.opt_min_gap_ms == 0u || g_venice.last_commit_done_us == 0u) {
		return;
	}
	uint64_t gap_us = (uint64_t)g_venice.opt_min_gap_ms * UINT64_C(1000);
	uint64_t now    = venice_now_us();
	if (now < g_venice.last_commit_done_us) {
		return;
	}
	uint64_t elapsed = now - g_venice.last_commit_done_us;
	if (elapsed >= gap_us) {
		return;
	}
	uint64_t rem = gap_us - elapsed;
	while (rem > 0u) {
		if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
			break;
		}
		uint32_t chunk = (rem > 10000u) ? 10000u : (uint32_t)rem;
		venice_udelay(chunk);
		rem -= chunk;
	}
}

static uint32_t
venice_defer_gap_delay_us(void)
{
	/* v5: avoid stacking min_gap delay on top of active 120 Hz TE wait (cadence_us guards spacing). */
	if (g_te_opt_120 != VENICE_DISP_TE_120_OFF &&
	    g_venice.opt_te_sync == VENICE_DISP_TE_SYNC_ON &&
	    g_venice.opt_target_hz == 120u &&
	    g_venice.te_sync_active && !g_venice.te_sync_fallback) {
		g_te_gap_suppressed++;
		return 0u;
	}
	if (g_venice.opt_min_gap_ms == 0u || g_venice.last_commit_done_us == 0u) {
		return 0u;
	}
	uint64_t gap_us = (uint64_t)g_venice.opt_min_gap_ms * UINT64_C(1000);
	uint64_t now    = venice_now_us();
	if (now <= g_venice.last_commit_done_us) {
		return (uint32_t)gap_us;
	}
	uint64_t elapsed = now - g_venice.last_commit_done_us;
	return (elapsed < gap_us) ? (uint32_t)(gap_us - elapsed) : 0u;
}

static void
venice_record_commit_telemetry_locked(uint64_t commit_fb, uint32_t src_w, uint32_t src_h,
                                      uint32_t commit_stride, uint32_t dst_w, uint32_t dst_h,
                                      uint32_t rx_flags, bool apply_bl, bool is_keepalive)
{
	uint32_t tus = g_venice.commit_us;
	if (rx_flags == 0u) {
		rx_flags = VENICE_HFI_RX_SUCCESS;
	}
	if (g_venice.gram_commits == 0u || tus < g_venice.min_trig_us) {
		g_venice.min_trig_us = tus;
	}
	g_venice.last_trig_us = tus;
	g_venice.gram_commits++;
	if (!is_keepalive) {
		g_venice.frame_commits++;
		if (tus < 1000u) {
			g_te_trig_hist[0]++;
		} else if (tus < 2000u) {
			g_te_trig_hist[1]++;
		} else if (tus < 4000u) {
			g_te_trig_hist[2]++;
		} else if (tus < 6000u) {
			g_te_trig_hist[3]++;
		} else {
			g_te_trig_hist[4]++;
		}
		if (g_te_opt_120 == VENICE_DISP_TE_120_LEAD && g_te_last_commit_used_lead) {
			if (tus >= VENICE_DISP_TE_LONG_TRIG_US) {
				g_te_long_trig_streak++;
			} else {
				g_te_long_trig_streak = 0u;
			}
		}
		g_te_last_commit_used_lead = false;
	}
	if (tus < VENICE_DISP_SLOW_COMMIT_US) {
		g_venice.fast_trig_cnt++;
	} else {
		g_venice.slow_trig_cnt++;
		g_venice.native_trigger_slow = true;
		g_venice.native_slow_trig_us = tus;
	}
	g_venice.first_gram_committed = true;
	g_venice.mirror_kick_valid    = true;
	g_venice.mirror_last_kick_us  = venice_now_us();
	g_venice.mirror_kick_count++;
	g_venice.last_commit_rc       = 0;
	g_venice.last_commit_rx_valid = true;
	g_venice.status.last_commit_rx_flags = rx_flags;
	g_venice.last_commit_fb_pa  = commit_fb;
	g_venice.last_commit_w      = src_w;
	g_venice.last_commit_h      = src_h;
	g_venice.last_commit_dst_w  = dst_w;
	g_venice.last_commit_dst_h  = dst_h;
	g_venice.last_commit_stride = commit_stride;
	if (is_keepalive) {
		g_venice.keepalive_kick_cnt++;
	}
	/* Apply opt-in HFI 0x00020034 brightness ONLY after first GRAM commit sets mdp_mode->0x1ac */
	if (apply_bl && g_venice.bl_level > 0u &&
	    !g_venice.bl_applied && __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u) {
		(void)venice_send_brightness_locked(g_venice.bl_level);
	}
	if (g_venice.gram_commits == 1u || g_venice.gram_commits == 2u ||
	    g_venice.gram_commits == 3u || g_venice.gram_commits == 5u ||
	    g_venice.gram_commits == 10u || g_venice.gram_commits == 20u ||
	    g_venice.gram_commits == 30u || g_venice.gram_commits == 50u) {
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-SNAP: c=%u mode_flg=0x%x te86=(0x%x->0x%x,%u->%u) sp=(%d,0x%x,%u) trig=(%d,0x%x,%u) min_us=%u last_us=%u fast=%u slow=%u msync=%u bl=(%u,%u,%d) ev_rx=%u",
		    g_venice.gram_commits,
		    g_venice.last_mode_flags,
		    g_venice.te86_cfg0,
		    g_venice.te86_cfg1,
		    g_venice.te86_edg0,
		    g_venice.te86_edg1,
		    g_venice.last_setprop_rc,
		    g_venice.last_setprop_rx_valid ? g_venice.last_setprop_rx_flags : 0u,
		    g_venice.setprop_us,
		    g_venice.last_commit_rc,
		    g_venice.status.last_commit_rx_flags,
		    g_venice.commit_us,
		    g_venice.min_trig_us,
		    g_venice.last_trig_us,
		    g_venice.fast_trig_cnt,
		    g_venice.slow_trig_cnt,
		    g_venice.mirror_sync_cnt,
		    g_venice.bl_last_sent_level,
		    g_venice.bl_send_cnt,
		    g_venice.bl_last_rc,
		    g_venice.ev_rx_cnt);
		venice_log_str(g_venice.log_stage);
	}
	venice_keepalive_arm_locked();
}

static int
venice_commit_to_gram_locked(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                             uint32_t row_bytes, uint32_t dst_w, uint32_t dst_h,
                             uint64_t cookie, uint32_t *out_rx_flags)
{
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		return -VENICE_EBUSY;
	}
	if (dst_w == 0u) {
		dst_w = src_w;
	}
	if (dst_h == 0u) {
		dst_h = src_h;
	}
	uint32_t rx_flags = 0u;
	int      rc       = 0;

	uint64_t fb_span         = (uint64_t)src_h * (uint64_t)row_bytes;
	bool     overlaps_mirror = venice_ranges_overlap_u64(fb_phys, fb_span,
	    VENICE_PHYS_UEFI_MIRROR_FB, VENICE_DISP_UEFI_MIRROR_BYTES);
	bool     mirror_opt_in      = (g_venice.has_mirror_splash_arg && g_venice.mirror_splash_arg == 1u);
	bool     mirror_forbidden   = (g_venice.has_mirror_splash_arg && g_venice.mirror_splash_arg == 0u);
	bool     force_mirror       = !mirror_forbidden && (cookie == 0u) &&
	    ((g_venice.gram_mode == VENICE_DISP_GRAM_MODE_MIRROR) || mirror_opt_in);
	bool     use_mirror_buf     = force_mirror;
	(void)fb_span;
	(void)overlaps_mirror;

	/* Drain any stale async HFI events from RX ring and pace CMD-mode inter-commit gap */
	venice_vq_drain_rx_nonblock(0u);
	venice_pace_commit_gap();
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		return -VENICE_EBUSY;
	}

	uint64_t commit_fb     = fb_phys;
	uint32_t commit_w      = src_w;
	uint32_t commit_h      = src_h;
	uint32_t commit_stride = row_bytes;
	if (g_venice.gram_mode == VENICE_DISP_GRAM_MODE_RELATCH) {
		if (!g_venice.gram_relatched) {
			uint32_t rflags = 0u;
			int      erc    = venice_enable_display_seq(dst_w, dst_h, true, true, &rflags);
			if (erc == 0) {
				g_venice.gram_relatched = true;
			}
		}
		if (cookie == 0u) {
			venice_mirror_restore_pre_enable_top(fb_phys, src_w, src_h, row_bytes);
		}
		rc = venice_submit_commit_once(fb_phys, src_w, src_h, row_bytes, dst_w, dst_h, &rx_flags);
	} else if (use_mirror_buf && !mirror_forbidden) {
		uint32_t sync_hash = 0u;
		rc = venice_mirror_sync_fb_to_splash(fb_phys, src_w, src_h, row_bytes, false, &sync_hash);
		if (rc == 0) {
			g_venice.pre_enable_mirror_synced = false;
			g_venice.mirror_splash_used       = true;
			commit_fb     = VENICE_PHYS_UEFI_MIRROR_FB;
			commit_stride = VENICE_DISP_UEFI_MIRROR_STRIDE;
			rc = venice_commit_with_enable_fallback(commit_fb, commit_w, commit_h,
			    commit_stride, dst_w, dst_h, &rx_flags);
		}
	} else {
		if (cookie == 0u) {
			venice_mirror_restore_pre_enable_top(fb_phys, src_w, src_h, row_bytes);
		}
		rc = venice_commit_with_enable_fallback(fb_phys, src_w, src_h, row_bytes, dst_w, dst_h, &rx_flags);
		if (rc != 0 && force_mirror) {
			uint32_t sync_hash = 0u;
			int      mrc       = venice_mirror_sync_fb_to_splash(
			    fb_phys, src_w, src_h, row_bytes, false, &sync_hash);
			if (mrc == 0) {
				uint32_t mrx_flags = 0u;
				g_venice.pre_enable_mirror_synced = false;
				g_venice.mirror_splash_used       = true;
				commit_fb     = VENICE_PHYS_UEFI_MIRROR_FB;
				commit_stride = VENICE_DISP_UEFI_MIRROR_STRIDE;
				mrc = venice_submit_commit_once(commit_fb, commit_w, commit_h,
				    commit_stride, dst_w, dst_h, &mrx_flags);
				if (mrc == 0) {
					rc       = 0;
					rx_flags = mrx_flags;
				}
			}
		}
	}

	if (rc == 0) {
		uint32_t passes = (!g_venice.reinit_attempted && g_venice.opt_handoff &&
		                   !g_venice.handoff_done && g_venice.gram_commits == 0u) ? 2u : 1u;
		for (uint32_t pass = 0u; pass < passes; pass++) {
			if (pass == 1u) {
				/* Flush one-shot c=2 disp_mode->0x174 HW autorefresh teardown right after c=1 */
				uint32_t hflags = 0u;
				int hrc = venice_submit_commit_once(commit_fb, commit_w, commit_h,
				    commit_stride, dst_w, dst_h, &hflags);
				g_venice.handoff_done = true;
				if (hrc != 0) {
					break;
				}
				rx_flags = hflags;
			}
			venice_record_commit_telemetry_locked(commit_fb, commit_w, commit_h,
			    commit_stride, dst_w, dst_h, rx_flags, (pass == 0u), false);
		}
		uint64_t old_active = g_venice.active_cookie;
		g_venice.active_cookie = cookie;
		if (old_active != 0u && old_active != cookie) {
			venice_fire_retire_cb(old_active, cookie, 0);
		}
	} else {
		if (src_w != dst_w || src_h != dst_h) {
			g_venice.vig_scale_failed = true;
		}
		g_venice.last_commit_rc       = rc;
		g_venice.last_commit_rx_valid = (rx_flags != 0u);
		if (rx_flags != 0u) {
			g_venice.status.last_commit_rx_flags = rx_flags;
		}
		if (cookie != 0u && cookie != g_venice.active_cookie) {
			venice_fire_retire_cb(cookie, g_venice.active_cookie, rc);
		}
	}
	if (out_rx_flags != NULL) {
		*out_rx_flags = rx_flags;
	}
	return rc;
}

static uint64_t
venice_latch_pending_present_locked(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                                    uint32_t row_bytes, uint32_t dst_w, uint32_t dst_h,
                                    uint64_t cookie, bool count_contention)
{
	uint64_t dropped_cookie = 0u;
	if (__atomic_load_n(&g_venice.pending_present, __ATOMIC_RELAXED) != 0u) {
		g_venice.async_coalesce_count++;
		dropped_cookie = g_venice.pending_present_cookie;
	}
	g_venice.pending_present_fb     = fb_phys;
	g_venice.pending_present_w      = src_w;
	g_venice.pending_present_h      = src_h;
	g_venice.pending_present_dst_w  = dst_w;
	g_venice.pending_present_dst_h  = dst_h;
	g_venice.pending_present_stride = row_bytes;
	g_venice.pending_present_cookie = cookie;
	if (count_contention) {
		g_venice.pending_present_latched_count++;
	}
	__atomic_fetch_add(&g_venice.pending_latch_gen, 1u, __ATOMIC_RELAXED);
	__atomic_store_n(&g_venice.pending_present, 1u, __ATOMIC_RELEASE);
	return dropped_cookie;
}

static void
venice_latch_pending_present(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                             uint32_t row_bytes, uint32_t dst_w, uint32_t dst_h,
                             uint64_t cookie, bool count_contention)
{
	while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
	}
	uint64_t dropped = venice_latch_pending_present_locked(fb_phys, src_w, src_h, row_bytes,
	    dst_w, dst_h, cookie, count_contention);
	uint64_t act = g_venice.active_cookie;
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
	if (dropped != 0u && dropped != cookie) {
		venice_fire_retire_cb(dropped, act, 0);
	}
}

static void
venice_latch_pending_present_if_gen(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                                    uint32_t row_bytes, uint32_t dst_w, uint32_t dst_h,
                                    uint64_t cookie, uint32_t expected_gen)
{
	uint64_t dropped = 0u;
	uint64_t act = 0u;
	while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
	}
	act = g_venice.active_cookie;
	if (__atomic_load_n(&g_venice.pending_latch_gen, __ATOMIC_RELAXED) == expected_gen) {
		dropped = venice_latch_pending_present_locked(fb_phys, src_w, src_h, row_bytes,
		    dst_w, dst_h, cookie, false);
	} else {
		/* A newer contended swap arrived while D-cache clean ran; coalesce without clobbering it. */
		g_venice.async_coalesce_count++;
		dropped = cookie;
	}
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
	if (dropped != 0u) {
		venice_fire_retire_cb(dropped, act, 0);
	}
}

static bool
venice_pop_pending_present(uint64_t *out_fb, uint32_t *out_w, uint32_t *out_h,
                           uint32_t *out_stride, uint32_t *out_dst_w, uint32_t *out_dst_h,
                           uint64_t *out_cookie, bool count_flushed)
{
	while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
	}
	uint32_t has = __atomic_load_n(&g_venice.pending_present, __ATOMIC_RELAXED);
	if (has != 0u) {
		*out_fb     = g_venice.pending_present_fb;
		*out_w      = g_venice.pending_present_w;
		*out_h      = g_venice.pending_present_h;
		*out_stride = g_venice.pending_present_stride;
		*out_dst_w  = g_venice.pending_present_dst_w;
		*out_dst_h  = g_venice.pending_present_dst_h;
		*out_cookie = g_venice.pending_present_cookie;
		g_venice.pending_present_cookie = 0u;
		__atomic_store_n(&g_venice.pending_present, 0u, __ATOMIC_RELEASE);
		if (count_flushed) {
			g_venice.pending_present_flushed_count++;
		}
	}
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
	return (has != 0u);
}

static void
venice_release_busy_with_pending_ex(bool immediate_defer)
{
	for (;;) {
		if (g_venice.opt_async && g_venice.first_gram_committed) {
			if (__atomic_load_n(&g_venice.pending_present, __ATOMIC_ACQUIRE) != 0u &&
			    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u &&
			    g_venice.attached && g_venice.queues_created) {
				g_venice.mirror_kick_pending = true;
				g_venice.mirror_defer_sched_count++;
				g_venice.async_sched_count++;
				venice_defer_schedule(immediate_defer ? 0u : venice_defer_gap_delay_us());
			}
			__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_SEQ_CST);
			return;
		}

		for (uint32_t iter = 0u; iter < VENICE_DISP_PRESENT_DRAIN_MAX; iter++) {
			if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u ||
			    !g_venice.attached) {
				break;
			}
			uint64_t fb = 0u, ck = 0u;
			uint32_t w = 0u, h = 0u, st = 0u, dw = 0u, dh = 0u;
			if (!venice_pop_pending_present(&fb, &w, &h, &st, &dw, &dh, &ck, true)) {
				break;
			}
			(void)venice_present_locked(fb, w, h, st, dw, dh, ck);
		}

		__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_SEQ_CST);
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u ||
		    !g_venice.attached) {
			return;
		}
		if (__atomic_load_n(&g_venice.pending_present, __ATOMIC_SEQ_CST) == 0u) {
			return;
		}
		if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
			return;
		}
		immediate_defer = false;
	}
}

static inline void
venice_release_busy_with_pending(void)
{
	venice_release_busy_with_pending_ex(false);
}

static void
venice_mirror_defer_kick_run(void)
{
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		return;
	}
	if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
		if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u) {
			__atomic_fetch_add(&g_venice.mirror_defer_retry_count, 1u, __ATOMIC_RELAXED);
			venice_defer_schedule(VENICE_DISP_DEFER_RETRY_US);
		}
		return;
	}

	g_venice.mirror_kick_pending = false;

	for (uint32_t iter = 0u; iter < VENICE_DISP_PRESENT_DRAIN_MAX; iter++) {
		if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u ||
		    !g_venice.attached || !g_venice.queues_created ||
		    g_venice.hfi_va == NULL || g_venice.ipcc_va == 0u) {
			break;
		}

		uint64_t fb = 0u, ck = 0u;
		uint32_t w = 0u, h = 0u, st = 0u, dw = 0u, dh = 0u;
		if (!venice_pop_pending_present(&fb, &w, &h, &st, &dw, &dh, &ck, true)) {
			break;
		}

		uint32_t frame_hash = 0u;
		venice_fb_sample_hash_and_clean(fb, w, h, st, ck, &frame_hash);

		if (g_venice.opt_hash_dedup && ck == 0u) {
			bool hash_changed = !g_venice.last_gram_hash_valid ||
			    (frame_hash != g_venice.last_gram_hash);
			if (!hash_changed) {
				g_venice.async_skip_dup_count++;
				g_venice.mirror_kick_skip_count++;
				g_venice.last_commit_rc       = 0;
				g_venice.status.last_err      = 0;
				g_venice.last_commit_rx_valid = true;
				continue;
			}
		}

		uint32_t kflags = 0u;
		int rc = venice_commit_to_gram_locked(fb, w, h, st, dw, dh, ck, &kflags);
		if (g_venice.smmu.valid) {
			venice_smmu_snapshot_faults();
		}
		g_venice.status.last_err = rc;
		if (rc == 0) {
			if (g_venice.opt_hash_dedup && ck == 0u) {
				g_venice.last_gram_hash          = frame_hash;
				g_venice.last_gram_hash_valid    = true;
				g_venice.mirror_last_kicked_hash = frame_hash;
			}
			g_venice.mirror_defer_kick_count++;
		} else {
			g_venice.status.fail_stage = 6u;
			g_venice.status.present_errors++;
		}
	}

	/*
	 * If a continuous high-rate swap burst kept latching beyond DRAIN_MAX,
	 * re-arm mirror_kick_call immediately so the settled frame still hits GRAM.
	 */
	if (__atomic_load_n(&g_venice.pending_present, __ATOMIC_ACQUIRE) != 0u &&
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u &&
	    g_venice.attached && g_venice.queues_created) {
		g_venice.mirror_kick_pending = true;
		g_venice.mirror_defer_sched_count++;
		g_venice.async_sched_count++;
		venice_defer_schedule(venice_defer_gap_delay_us());
	}

	__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_SEQ_CST);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	if (__atomic_load_n(&g_venice.pending_present, __ATOMIC_SEQ_CST) != 0u &&
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u &&
	    g_venice.attached && g_venice.queues_created) {
		if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) == 0u) {
			if (__atomic_load_n(&g_venice.pending_present, __ATOMIC_ACQUIRE) != 0u &&
			    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u &&
			    g_venice.attached && g_venice.queues_created) {
				g_venice.mirror_kick_pending = true;
				g_venice.mirror_defer_sched_count++;
				g_venice.async_sched_count++;
				venice_defer_schedule(venice_defer_gap_delay_us());
			}
			__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_SEQ_CST);
		}
	}
}

static void
venice_keepalive_run(void)
{
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		return;
	}
	if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
		if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u &&
		    g_venice.opt_live_keepalive && g_venice.opt_keepalive_ms > 0u) {
			venice_keepalive_schedule(VENICE_DISP_DEFER_RETRY_US);
		}
		return;
	}

	bool ka_committed = false;

	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u &&
	    g_venice.attached && g_venice.queues_created &&
	    g_venice.hfi_va != NULL && g_venice.ipcc_va != 0u &&
	    g_venice.opt_live_keepalive && g_venice.opt_keepalive_ms > 0u &&
	    !g_venice.idle_timer_disabled &&
	    !((g_venice.panel_blanked || g_venice.panel_dcs_off) &&
	      g_venice.opt_standby_pause_ka && g_venice.idle_timer_disabled) &&
	    g_venice.first_gram_committed && g_venice.last_commit_fb_pa != 0u) {
		if (__atomic_load_n(&g_venice.pending_present, __ATOMIC_ACQUIRE) == 0u) {
			uint64_t ka_us   = (uint64_t)g_venice.opt_keepalive_ms * UINT64_C(1000);
			uint64_t now     = venice_now_us();
			uint64_t elapsed = (now >= g_venice.last_commit_done_us)
			    ? (now - g_venice.last_commit_done_us) : 0u;
			if (elapsed < ka_us) {
				uint64_t rem = ka_us - elapsed;
				venice_keepalive_schedule((rem < 1000u) ? 1000u : (uint32_t)rem);
			} else {
				uint32_t kflags = 0u;
				venice_vq_drain_rx_nonblock(0u);
				int rc = venice_submit_commit_once(g_venice.last_commit_fb_pa,
				    g_venice.last_commit_w, g_venice.last_commit_h,
				    g_venice.last_commit_stride,
				    g_venice.last_commit_dst_w, g_venice.last_commit_dst_h, &kflags);
				if (g_venice.smmu.valid) {
					venice_smmu_snapshot_faults();
				}
				g_venice.status.last_err = rc;
				if (rc == 0) {
					venice_record_commit_telemetry_locked(g_venice.last_commit_fb_pa,
					    g_venice.last_commit_w, g_venice.last_commit_h,
					    g_venice.last_commit_stride,
					    g_venice.last_commit_dst_w, g_venice.last_commit_dst_h,
					    kflags, false, true);
					ka_committed = true;
				} else {
					g_venice.last_commit_rc       = rc;
					g_venice.last_commit_rx_valid = (kflags != 0u);
					if (kflags != 0u) {
						g_venice.status.last_commit_rx_flags = kflags;
					}
					g_venice.status.fail_stage = 6u;
					g_venice.status.present_errors++;
					venice_keepalive_arm_locked();
				}
			}
		}
	}

	/*
	 * D1AK: If a real swap latched into pending_present while keepalive committed,
	 * schedule the async worker immediately (0u) before releasing busy so the next
	 * swap does not stall behind a full min_gap_ms wait.
	 */
	venice_release_busy_with_pending_ex(ka_committed);
}

#if defined(VENICE_HFI_HOST_TEST)
void
venice_hfi_disp_run_deferred_kick_for_test(void)
{
	venice_mirror_defer_kick_run();
}

void
venice_hfi_disp_run_keepalive_for_test(void)
{
	venice_keepalive_run();
}

void
venice_hfi_disp_set_busy_for_test(uint32_t busy)
{
	__atomic_store_n(&g_venice.busy, busy != 0u ? 1u : 0u, __ATOMIC_SEQ_CST);
}

void
venice_hfi_disp_reset_quiesced_for_test(void)
{
	__atomic_store_n(&g_venice.quiesced, 0u, __ATOMIC_RELEASE);
	g_venice.bl_level           = 0u;
	g_venice.bl_preattach_level = 0u;
}

uint32_t
venice_hfi_disp_test_prop_stage_fill(uint32_t prop_count, uint32_t *out_used)
{
	uint32_t stage[VENICE_DISP_PROPS_STAGE_WORDS];
	venice_ram_zero(stage, sizeof(stage));
	uint32_t used = 1u;
	uint32_t val = 0x12345678u;
	for (uint32_t i = 0u; i < prop_count; i++) {
		prop_add(stage, &used, VENICE_HFI_PROP_DISPLAY_SCAN_SEQ_ID, &val, 1u);
	}
	if (out_used != NULL) {
		*out_used = used;
	}
	return stage[0];
}

void
venice_hfi_disp_get_vsync_diag(struct venice_disp_vsync_diag *out)
{
	if (out == NULL) {
		return;
	}
	venice_ram_zero(out, sizeof(*out));
	out->opt_te_sync         = g_venice.opt_te_sync;
	out->opt_target_hz       = g_venice.opt_target_hz;
	out->opt_te_phase_us     = g_venice.opt_te_phase_us;
	out->opt_te_timeout_us   = g_venice.opt_te_timeout_us;
	out->opt_te_max_wait_us  = g_venice.opt_te_max_wait_us;
	out->opt_te_max_wait_set = g_venice.opt_te_max_wait_set;
	out->opt_te_late_bypass  = g_venice.opt_te_late_bypass;
	out->opt_te_spin_us      = g_venice.opt_te_spin_us;
	out->active              = g_venice.te_sync_active;
	out->fallback            = g_venice.te_sync_fallback;
	out->cal_done            = g_venice.te_sync_cal_done;
	out->cfg_seen            = g_venice.te_sync_cfg_seen;
	out->cal_edges           = g_venice.te_sync_cal_edges;
	out->cal_per_us          = g_venice.te_sync_cal_per_us;
	out->est_per_us          = g_venice.te_sync_est_per_us;
	out->hits                = g_venice.te_sync_hits;
	out->timeouts            = g_venice.te_sync_tmo;
	out->consec_tmo          = g_venice.te_sync_consec_tmo;
	out->skipped_edges       = g_venice.te_sync_skipped_edges;
	out->late_bypass         = g_venice.te_sync_late_bypass;
	out->cap_bypass          = g_venice.te_sync_cap_bypass;
	out->sleep_us            = g_venice.te_sync_sleep_us;
	out->spin_us             = g_venice.te_sync_spin_us;
	out->per_min_us          = g_venice.te_sync_per_min_us;
	out->per_max_us          = g_venice.te_sync_per_max_us;
	out->per_last_us         = g_venice.te_sync_per_last_us;
	out->wait_max_us         = g_venice.te_sync_wait_max_us;
	out->wait_total_us       = g_venice.te_sync_wait_total_us;
	out->cadence_total       = g_venice.te_sync_cadence_total;
	out->cadence_over18      = g_venice.te_sync_cadence_over18;
	out->cadence_over_tgt    = g_venice.te_sync_cadence_over_tgt;
	out->ra_tmo              = g_te_ra_tmo_cnt;
	out->lead_cap            = g_te_lead_cap_cnt;
	out->ra_reason_frames    = g_te_ra_frames_cnt;
	out->ra_reason_time      = g_te_ra_time_cnt;
	out->ra_reason_streak    = g_te_ra_streak_cnt;
	out->ra_backoff_skips    = g_te_ra_backoff_skip_cnt;
}

void
venice_hfi_disp_te_cal_for_test(void)
{
	venice_te_sync_calibrate_ro();
}

void
venice_hfi_disp_te_wait_for_test(bool is_keepalive)
{
	venice_te_sync_wait_edge(is_keepalive);
}

uint32_t
venice_hfi_disp_defer_gap_us_for_test(void)
{
	return venice_defer_gap_delay_us();
}

void
venice_hfi_disp_set_last_was_edge_for_test(bool was_edge)
{
	g_te_last_was_edge = was_edge;
}

void
venice_hfi_disp_set_prev_sched_for_test(uint64_t edge_us)
{
	g_te_prev_sched_edge_us = edge_us;
}

void
venice_hfi_disp_record_trig_for_test(uint32_t trig_us)
{
	if (g_te_opt_120 == VENICE_DISP_TE_120_LEAD && g_te_last_commit_used_lead) {
		if (trig_us >= VENICE_DISP_TE_LONG_TRIG_US) {
			g_te_long_trig_streak++;
		} else {
			g_te_long_trig_streak = 0u;
		}
	}
	g_te_last_commit_used_lead = false;
}
#endif

/* -------------------------------------------------------------------------
 * Opt-In cont_splash Inheritance Audit & Reversible Test Stripe
 * ------------------------------------------------------------------------- */

static bool
venice_pa_in_free_fb_window(uint64_t pa, size_t span_bytes)
{
	return pa >= VENICE_PHYS_FREE_SPLASH_MIN &&
	       span_bytes <= (size_t)(VENICE_PHYS_FREE_SPLASH_END - VENICE_PHYS_FREE_SPLASH_MIN) &&
	       (pa + (uint64_t)span_bytes) <= VENICE_PHYS_FREE_SPLASH_END;
}

static bool
venice_pa_in_safe_splash_fb(uint64_t pa, size_t span_bytes)
{
	/* Write-protect 0xf8c60000..0xf945ffff (disp_rdump_region); allow only >= 0xf9460000 */
	uint64_t min_safe = VENICE_PHYS_FREE_SPLASH_MIN; /* >= 0xf9460000 */
	return pa >= min_safe &&
	       span_bytes <= (size_t)(VENICE_PHYS_FREE_SPLASH_END - min_safe) &&
	       (pa + (uint64_t)span_bytes) <= VENICE_PHYS_FREE_SPLASH_END;
}

static uint32_t
venice_fnv1a_32(const uint8_t *buf, size_t len)
{
	uint32_t h = 0x811c9dc5u;
	for (size_t i = 0u; i < len; i++) {
		h ^= (uint32_t)buf[i];
		h *= 0x01000193u;
	}
	return h;
}

static void
venice_splash_audit_run(struct venice_splash_scan_res *out, bool log_output)
{
	venice_ram_zero(out, sizeof(*out));
	venice_query_boot_video(&out->ba_fb_pa, &out->ba_w, &out->ba_h, &out->ba_stride, &out->ba_disp,
	    &out->vc_fb_pa, &out->vc_w, &out->vc_h, &out->vc_stride, &out->vc_disp);

	if (g_venice.splash_va == NULL) {
		g_venice.splash_va = (uint8_t *)venice_map_wcomb(
		    VENICE_PHYS_SPLASH_REGION, VENICE_SIZE_SPLASH_REGION);
	}

	uint32_t *mb_nz = g_venice.audit_mb_nz;
	venice_ram_zero(mb_nz, sizeof(g_venice.audit_mb_nz));
	uint64_t best_free_nz_pa = 0u;
	uint32_t best_run = 0u;
	uint32_t cur_run = 0u;
	uint64_t cur_run_start = 0u;

	if (g_venice.splash_va != NULL) {
		const uint8_t *sp = g_venice.splash_va;
		for (uint32_t mb = 0u; mb < 43u; mb++) {
			uint32_t nz_pg = 0u;
			uint32_t mb_off = mb * 0x100000u;
			for (uint32_t pg = 0u; pg < 256u; pg++) {
				uint32_t pg_off = mb_off + pg * 0x1000u;
				uint64_t pa = VENICE_PHYS_SPLASH_REGION + (uint64_t)pg_off;
				uint32_t w0 = venice_dma_rd32(sp, pg_off + 0x000u);
				uint32_t w1 = venice_dma_rd32(sp, pg_off + 0x400u);
				uint32_t w2 = venice_dma_rd32(sp, pg_off + 0x800u);
				uint32_t w3 = venice_dma_rd32(sp, pg_off + 0xc00u);
				bool is_nz = (w0 != 0u || w1 != 0u || w2 != 0u || w3 != 0u);
				if (is_nz) {
					nz_pg++;
					out->total_nz_pages++;
					if (out->first_nz_pa == 0u) {
						out->first_nz_pa = pa;
					}
					out->last_nz_pa = pa;
					if (pa >= VENICE_PHYS_FREE_SPLASH_MIN) {
						out->free_nz_pages++;
						if (cur_run == 0u) {
							cur_run_start = pa;
						}
						cur_run++;
						if (cur_run > best_run) {
							best_run = cur_run;
							best_free_nz_pa = cur_run_start;
						}
					}
				} else if (pa >= VENICE_PHYS_FREE_SPLASH_MIN) {
					cur_run = 0u;
				}
			}
			mb_nz[mb] = nz_pg;
		}
	}

	if (venice_pa_in_safe_splash_fb(out->ba_fb_pa, VENICE_DISP_FB_BYTES_RAW)) {
		out->best_fb_pa = out->ba_fb_pa;
	} else if (venice_pa_in_safe_splash_fb(out->vc_fb_pa, VENICE_DISP_FB_BYTES_RAW)) {
		out->best_fb_pa = out->vc_fb_pa;
	} else if (best_free_nz_pa != 0u &&
	           venice_pa_in_free_fb_window(best_free_nz_pa, VENICE_DISP_FB_BYTES_RAW)) {
		out->best_fb_pa = best_free_nz_pa;
	} else {
		out->best_fb_pa = VENICE_PHYS_DEFAULT_FB;
	}

	/* Read-only UEFI live HFI vring telemetry (writes zero bytes) */
	struct venice_uefi_chan_info *uinfo = &g_venice.audit_uinfo;
	venice_uefi_inspect_channel(uinfo);

	/* Safe EL1 DPU/DCP proxy audit (SWI + IPCC + SMMU SID 0x400/0x15a3/0x15a4 + TLMM GPIO86 TE) */
	uint32_t swi_pwr = 0u, swi_setup = 0u, swi_iova = 0u, swi_col = 0u;
	uint32_t ipcc_ver = 0u, ipcc_recv = VENICE_IPCC_RECV_EMPTY;
	uint32_t sde_cb = 0xffffffffu, sde_sctlr = 0xffffffffu;
	uint32_t sid15a3_smr = 0u, sid15a4_smr = 0u, smmu_sgfsr = 0u;
	uint32_t te_cfg = 0u, te_in = 0u, dvdd_in = 0u, rst_in = 0u;

	if (venice_ensure_mmio_mapped(true) == 0) {
		swi_pwr   = swi_rd(VENICE_SWI_REG_POWER_CTRL);
		swi_setup = swi_rd(VENICE_SWI_REG_SETUP_FLAGS);
		swi_iova  = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_LO);
		swi_col   = swi_rd(VENICE_SWI_REG_COLLAPSE_STATUS);

		ipcc_ver  = ipcc_rd(VENICE_IPCC_REG_VERSION);
		ipcc_recv = ipcc_rd(VENICE_IPCC_REG_RECV);

		uint32_t idr0 = smmu_rd(VENICE_SMMU_GR0_IDR0);
		uint32_t idr1 = smmu_rd(VENICE_SMMU_GR0_IDR1);
		uint32_t nsmr = idr0 & 0xffu;
		uint32_t ncbs = idr1 & 0xffu;
		uint32_t psz  = (idr1 & (1u << 31)) ? 65536u : 4096u;
		uint32_t npgs = 1u << (((idr1 >> 28) & 7u) + 1u);
		smmu_sgfsr    = smmu_rd(VENICE_SMMU_GR0_SGFSR);
		if (psz == 4096u && nsmr <= 160u && ncbs <= 128u &&
		    ((uint64_t)(npgs + ncbs) * (uint64_t)psz) <= VENICE_SIZE_APPS_SMMU) {
			for (uint32_t i = 0u; i < nsmr && VENICE_SMMU_GR0_SMR(i) < 0xc00u; i++) {
				uint32_t smr = smmu_rd(VENICE_SMMU_GR0_SMR(i));
				if ((smr & VENICE_SMMU_SMR_VALID) == 0u) {
					continue;
				}
				uint32_t mask = (smr >> VENICE_SMMU_SMR_MASK_SHIFT) & VENICE_SMMU_SMR_MASK_MASK;
				uint32_t id   = smr & VENICE_SMMU_SMR_ID_MASK;
				uint32_t s2cr = smmu_rd(VENICE_SMMU_GR0_S2CR(i));
				uint32_t type = (s2cr >> VENICE_SMMU_S2CR_TYPE_SHIFT) & VENICE_SMMU_S2CR_TYPE_MASK;
				uint32_t cb   = s2cr & VENICE_SMMU_S2CR_CBNDX_MASK;
				if ((VENICE_SMMU_SID_SDE_UNSEC & ~mask) == (id & ~mask) && sde_cb == 0xffffffffu) {
					sde_cb = cb;
					if (type == VENICE_SMMU_S2CR_TYPE_TRANS && cb < ncbs) {
						sde_sctlr = smmu_rd((npgs + cb) * psz + VENICE_SMMU_CB_SCTLR);
					}
				}
				if ((VENICE_SMMU_SID_HFI_CORE & ~mask) == (id & ~mask)) {
					sid15a3_smr = smr;
				}
				if ((VENICE_SMMU_SID_HFI_ALT & ~mask) == (id & ~mask)) {
					sid15a4_smr = smr;
				}
			}
		}

		/* Safe RO TLMM audit + 20 ms TE vsync edge sample via real-time CNTVCT_EL0 */
		te_cfg  = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_CFG);
		te_in   = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT);
		dvdd_in = tlmm_rd(VENICE_TLMM_GPIO_DVDD, VENICE_TLMM_REG_INOUT);
		rst_in  = tlmm_rd(VENICE_TLMM_GPIO_PANEL_RST, VENICE_TLMM_REG_INOUT);

		uint32_t prev = te_in & 1u;
		if (log_output) {
			uint64_t t_start = venice_now_us();
			uint64_t t_prev_edge = 0u;
			for (;;) {
				uint32_t cur = tlmm_rd(VENICE_TLMM_GPIO_TE, VENICE_TLMM_REG_INOUT) & 1u;
				if (cur != prev && prev == 0u) {
					uint64_t now = venice_now_us();
					out->te_edges++;
					if (t_prev_edge != 0u) {
						out->te_period_us = venice_clamp_us(t_prev_edge, now);
					}
					t_prev_edge = now;
				}
				prev = cur;
				if ((venice_now_us() - t_start) >= UINT64_C(20000)) {
					break;
				}
				venice_udelay(100u);
			}
		}
	}

	if (!log_output) {
		return;
	}

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-SPLASH-AUDIT: ba_fb=0x%llx(%ux%u str=%u disp=%u) vc_fb=0x%llx(%ux%u str=%u disp=%u) "
	    "best_fb=0x%llx nz_pgs=%u(free=%u) nz_span=0x%llx..0x%llx",
	    (unsigned long long)out->ba_fb_pa, out->ba_w, out->ba_h, out->ba_stride, out->ba_disp,
	    (unsigned long long)out->vc_fb_pa, out->vc_w, out->vc_h, out->vc_stride, out->vc_disp,
	    (unsigned long long)out->best_fb_pa, out->total_nz_pages, out->free_nz_pages,
	    (unsigned long long)out->first_nz_pa, (unsigned long long)out->last_nz_pa);
	venice_log_str(g_venice.log_stage);

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-SPLASH-AUDIT-MB: 0..15=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u "
	    "16..31=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u 32..42=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",
	    mb_nz[0], mb_nz[1], mb_nz[2], mb_nz[3], mb_nz[4], mb_nz[5], mb_nz[6], mb_nz[7],
	    mb_nz[8], mb_nz[9], mb_nz[10], mb_nz[11], mb_nz[12], mb_nz[13], mb_nz[14], mb_nz[15],
	    mb_nz[16], mb_nz[17], mb_nz[18], mb_nz[19], mb_nz[20], mb_nz[21], mb_nz[22], mb_nz[23],
	    mb_nz[24], mb_nz[25], mb_nz[26], mb_nz[27], mb_nz[28], mb_nz[29], mb_nz[30], mb_nz[31],
	    mb_nz[32], mb_nz[33], mb_nz[34], mb_nz[35], mb_nz[36], mb_nz[37], mb_nz[38], mb_nz[39],
	    mb_nz[40], mb_nz[41], mb_nz[42]);
	venice_log_str(g_venice.log_stage);

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-SPLASH-AUDIT-HW: swi=(0x%x,0x%x,0x%x,col=0x%x) ipcc=(v=0x%x,recv=0x%x) "
	    "smmu=(sde_cb=%u,sde_sctlr=0x%x,15a3=0x%x,15a4=0x%x,sgfsr=0x%x) "
	    "tlmm=(te_cfg=0x%x,te_in=0x%x,edges=%u,per_us=%u,dvdd=0x%x,rst=0x%x) "
	    "dpu_mmio=skipped_dcp_owned(0x09800000/0x09ac0000)",
	    swi_pwr, swi_setup, swi_iova, swi_col, ipcc_ver, ipcc_recv,
	    sde_cb, sde_sctlr, sid15a3_smr, sid15a4_smr, smmu_sgfsr,
	    te_cfg, te_in, out->te_edges, out->te_period_us, dvdd_in, rst_in);
	venice_log_str(g_venice.log_stage);

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-SPLASH-AUDIT-UEFI: valid=%u nq=%u descs=%u vr=0x%x tx=%u/%u rx=%u/%u "
	    "last_tx=(0x%x,len=%u,cmd=0x%08x)",
	    uinfo->valid ? 1u : 0u, uinfo->num_queues, uinfo->total_descs, uinfo->vring_iova,
	    uinfo->tx_avail_pre, uinfo->tx_used_pre, uinfo->rx_avail_pre, uinfo->rx_used_pre,
	    uinfo->last_tx_iova, uinfo->last_tx_len, uinfo->last_tx_cmd);
	venice_log_str(g_venice.log_stage);
}

static void
venice_splash_reversible_bar_run(const struct venice_splash_scan_res *audit)
{
	uint64_t fb_pa = (audit != NULL && audit->best_fb_pa != 0u)
	    ? audit->best_fb_pa : VENICE_PHYS_DEFAULT_FB;
	uint32_t width = (audit != NULL && audit->ba_w > 0u && audit->ba_w <= VENICE_DISP_PANEL_W)
	    ? audit->ba_w : VENICE_DISP_PANEL_W;
	uint32_t height = (audit != NULL && audit->ba_h > 0u && audit->ba_h <= VENICE_DISP_PANEL_H)
	    ? audit->ba_h : VENICE_DISP_PANEL_H;
	uint32_t stride = (audit != NULL && audit->ba_stride >= width * 4u &&
	                   audit->ba_stride <= VENICE_DISP_STRIDE)
	    ? audit->ba_stride : (width * 4u);

	uint32_t bar_y = (height >= VENICE_SPLASH_BAR_Y + VENICE_SPLASH_BAR_H)
	    ? VENICE_SPLASH_BAR_Y : 0u;
	uint32_t bar_h = (height >= VENICE_SPLASH_BAR_H) ? VENICE_SPLASH_BAR_H : height;
	size_t bar_bytes = (size_t)bar_h * (size_t)stride;

	if (bar_bytes == 0u || bar_bytes > sizeof(g_splash_backup) ||
	    !venice_pa_in_safe_splash_fb(fb_pa + (uint64_t)bar_y * (uint64_t)stride, bar_bytes)) {
		venice_log_str("VENICE-SPLASH-BAR: skipped unsafe FB range");
		return;
	}

	uint8_t *banner_va = NULL;
	uint64_t bar_pa = fb_pa + (uint64_t)bar_y * (uint64_t)stride;
	if (g_venice.splash_va != NULL &&
	    bar_pa >= VENICE_PHYS_SPLASH_REGION &&
	    bar_pa + (uint64_t)bar_bytes <= VENICE_PHYS_SPLASH_REGION + VENICE_SIZE_SPLASH_REGION) {
		banner_va = g_venice.splash_va + (size_t)(bar_pa - VENICE_PHYS_SPLASH_REGION);
	} else {
		banner_va = (uint8_t *)venice_map_wcomb(bar_pa, bar_bytes);
	}
	if (banner_va == NULL) {
		venice_log_str("VENICE-SPLASH-BAR: map_wcomb failed");
		return;
	}

	/* 1. Save original framebuffer band bytes */
	venice_dma_copy_from(g_splash_backup, banner_va, bar_bytes);
	uint32_t before_crc = venice_fnv1a_32(g_splash_backup, bar_bytes);

	/* 2. Draw crisp reversible cyan/amber/white stripe pattern & clean PoC */
	for (uint32_t y = 0u; y < bar_h; y++) {
		uint32_t px = (y < bar_h / 3u) ? 0x0000e5ffu
		            : (y < (2u * bar_h) / 3u) ? 0x00ffaa00u
		            : 0x00ffffffu;
		uint64_t pair = ((uint64_t)px << 32) | (uint64_t)px;
		uint8_t *row = banner_va + (size_t)y * (size_t)stride;
		uint32_t x = 0u;
		while (x + 2u <= width && (((uintptr_t)(row + x * 4u)) & 7u) == 0u) {
			*(volatile uint64_t *)(uintptr_t)(row + x * 4u) = pair;
			x += 2u;
		}
		while (x < width) {
			*(volatile uint32_t *)(uintptr_t)(row + x * 4u) = px;
			x++;
		}
	}
	venice_cache_clean(banner_va, bar_bytes);

	uint32_t drawn_sample = venice_dma_rd32(banner_va, 0u);
	uint32_t dwell_ms = 50u;
	if (venice_get_boot_arg_u32("venice_disp_splash_bar_ms", &dwell_ms)) {
		if (dwell_ms > 5000u) {
			dwell_ms = 5000u;
		}
	}
	if (dwell_ms > 0u) {
		venice_udelay(dwell_ms * 1000u);
	}

	/* 3. Restore original framebuffer bytes verbatim & verify FNV-1a match */
	venice_dma_copy_to(banner_va, g_splash_backup, bar_bytes);
	venice_cache_clean(banner_va, bar_bytes);

	/* Re-read from wcomb into stage buffer slice to verify exact restoration */
	uint32_t after_crc = 0x811c9dc5u;
	for (size_t off = 0u; off < bar_bytes; ) {
		size_t chunk = bar_bytes - off;
		if (chunk > sizeof(g_venice.rx_stage)) {
			chunk = sizeof(g_venice.rx_stage);
		}
		venice_dma_copy_from(g_venice.rx_stage, banner_va + off, chunk);
		for (size_t i = 0u; i < chunk; i++) {
			after_crc ^= (uint32_t)g_venice.rx_stage[i];
			after_crc *= 0x01000193u;
		}
		off += chunk;
	}

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-SPLASH-BAR: fb=0x%llx y=%u h=%u stride=%u bytes=0x%zx dwell_ms=%u "
	    "px0=0x%08x crc_pre=0x%08x crc_post=0x%08x restored=%u",
	    (unsigned long long)fb_pa, bar_y, bar_h, stride, bar_bytes, dwell_ms,
	    drawn_sample, before_crc, after_crc, (after_crc == before_crc) ? 1u : 0u);
	venice_log_str(g_venice.log_stage);
}

/* -------------------------------------------------------------------------
 * Framebuffer Cached WCOMB Mapping, PoC D-Cache Clean & Boot Splash Logo
 * ------------------------------------------------------------------------- */
static void *
venice_map_fb_cached(uint64_t fb_pa, uint32_t row_bytes, uint32_t height, size_t *out_bytes)
{
	if (fb_pa == 0u || fb_pa > VENICE_DISP_PA_MAX_48 ||
	    row_bytes == 0u || height == 0u) {
		return NULL;
	}
	uint64_t raw_bytes = (uint64_t)row_bytes * (uint64_t)height;
	uint64_t aligned   = (raw_bytes + UINT64_C(0xfff)) & ~UINT64_C(0xfff);
	if (aligned == 0u || aligned > VENICE_SIZE_SPLASH_REGION) {
		return NULL;
	}
	size_t bytes = (size_t)aligned;
	if (out_bytes != NULL) {
		*out_bytes = bytes;
	}

	if (g_venice.fb_map_va != NULL && g_venice.fb_map_pa == fb_pa &&
	    g_venice.fb_map_size >= bytes) {
		return g_venice.fb_map_va;
	}
	if (g_venice.splash_va != NULL && fb_pa >= VENICE_PHYS_SPLASH_REGION) {
		uint64_t rel = fb_pa - VENICE_PHYS_SPLASH_REGION;
		if (rel + (uint64_t)bytes <= VENICE_SIZE_SPLASH_REGION) {
			return g_venice.splash_va + (size_t)rel;
		}
	}

	void *va = venice_map_wcomb(fb_pa, bytes);
	if (va != NULL) {
		g_venice.fb_map_va   = va;
		g_venice.fb_map_pa   = fb_pa;
		g_venice.fb_map_size = bytes;
	}
	return va;
}

static void
venice_clean_fb_dcache(uint64_t fb_pa, uint32_t row_bytes, uint32_t height)
{
	/*
	 * D1AK safety: On SM8950 (board_table.h scanout_pipe==0), MiniIOMobileFramebuffer renders
	 * solely into vinfo.v_baseaddr (0xf9720000), mapped VM_WIMG_WCOMB (Normal Write-Combining).
	 * With venice_disp_fb_clean=0 (default), only dsb sy is needed; keep fb_clean=1 for WB paths.
	 */
	if (!g_venice.opt_fb_clean) {
		venice_barrier();
		return;
	}
	size_t bytes = 0u;
	void *va = venice_map_fb_cached(fb_pa, row_bytes, height, &bytes);
	if (va != NULL && bytes > 0u) {
		venice_cache_clean(va, bytes);
	} else {
		venice_barrier();
	}
}

/* Draw full-width (2-LM) HakiOS/Venice boot splash banner + RGBW calibration band */
static void
venice_draw_boot_logo(void *fb_va, uint32_t width, uint32_t height, uint32_t stride)
{
	uint8_t *base = (uint8_t *)fb_va;
	uint32_t hdr_end    = height / 12u;
	uint32_t stripe_end = hdr_end + ((height / 120u) > 0u ? (height / 120u) : 4u);
	uint32_t cal_top    = (height * 3u) / 8u;
	uint32_t cal_bot    = (height * 5u) / 8u;
	uint32_t q_w        = width / 4u;

	if (hdr_end < 8u) {
		hdr_end = 8u;
	}
	if (q_w == 0u) {
		q_w = 1u;
	}

	for (uint32_t y = 0u; y < height; y++) {
		uint8_t *row = base + (size_t)y * (size_t)stride;
		bool in_cal = (y >= cal_top && y < cal_bot);
		bool in_cal_border = in_cal &&
		    (y < cal_top + 6u || y + 6u >= cal_bot);

		if (!in_cal) {
			uint32_t px = (y < hdr_end) ? 0x00f4f7fcu
			            : (y < stripe_end) ? 0x0000c8ffu
			            : 0x00121824u;
			uint64_t pair = ((uint64_t)px << 32) | (uint64_t)px;
			uint32_t x = 0u;
			while (x + 2u <= width && (((uintptr_t)(row + x * 4u)) & 7u) == 0u) {
				*(volatile uint64_t *)(uintptr_t)(row + x * 4u) = pair;
				x += 2u;
			}
			while (x < width) {
				*(volatile uint32_t *)(uintptr_t)(row + x * 4u) = px;
				x++;
			}
		} else {
			static const uint32_t quad[4] = {
				0x00ff0000u, /* Red   */
				0x0000ff00u, /* Green */
				0x000000ffu, /* Blue  */
				0x00ffffffu, /* White */
			};
			for (uint32_t x = 0u; x < width; x++) {
				uint32_t q = x / q_w;
				if (q > 3u) {
					q = 3u;
				}
				uint32_t px = (in_cal_border || x < 6u || x + 6u >= width)
				    ? 0x00ffffffu : quad[q];
				*(volatile uint32_t *)(uintptr_t)(row + x * 4u) = px;
			}
		}
	}
	venice_barrier();
}

/* -------------------------------------------------------------------------
 * Public API Implementation
 * ------------------------------------------------------------------------- */
static int
venice_hfi_disp_attach_internal(uint64_t fb_pa, uint32_t w, uint32_t h,
                                uint32_t stride, uint32_t target_step,
                                bool boot_attach_defaults)
{
	if (fb_pa == 0u || fb_pa > VENICE_DISP_PA_MAX_48 ||
	    w == 0u || h == 0u || stride < w * 4u) {
		return -VENICE_EINVAL;
	}

	if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
		return -VENICE_EBUSY;
	}

	if (g_venice.in_present_lazy_attach &&
	    (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) ||
	     __atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE))) {
		__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
		return -VENICE_EBUSY;
	}
	if (g_venice.attached) {
		g_venice.fb_pa     = fb_pa;
		g_venice.fb_w      = w;
		g_venice.fb_h      = h;
		g_venice.fb_stride = stride;
		__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
		return 0;
	}

	uint32_t arg_val = 0u;
	bool opt_slot18       = (venice_get_boot_arg_u32("venice_disp_slot18", &arg_val) && arg_val == 1u);
	arg_val = 0u;
	bool opt_wbwa         = (venice_get_boot_arg_u32("venice_disp_wbwa", &arg_val) && arg_val == 1u);
	arg_val = 0u;
	bool opt_actlr        = (venice_get_boot_arg_u32("venice_disp_actlr", &arg_val) && arg_val == 1u);
	arg_val = 0u;
	bool has_1q_arg       = venice_get_boot_arg_u32("venice_disp_1q", &arg_val);
	bool opt_1q           = has_1q_arg ? (arg_val == 1u) : boot_attach_defaults;
	arg_val = 0u;
	bool opt_uefi_deinit  = (venice_get_boot_arg_u32("venice_disp_uefi_deinit", &arg_val) && arg_val == 1u);
	arg_val = 0u;
	bool opt_uefi_clone   = (venice_get_boot_arg_u32("venice_disp_uefi_clone", &arg_val) && arg_val == 1u);
	arg_val = 0u;
	bool opt_rdump        = (venice_get_boot_arg_u32("venice_disp_rdump", &arg_val) && arg_val == 1u);
	arg_val = 0u;
	bool opt_hlos_ram     = (venice_get_boot_arg_u32("venice_disp_hlos_ram", &arg_val) && arg_val == 1u);
	arg_val = 0u;
	bool opt_splash_mem   = (venice_get_boot_arg_u32("venice_disp_splash_mem", &arg_val) && arg_val == 1u);
	arg_val = 0u;
	bool opt_force_enable = (venice_disp_desktop_u32("venice_disp_enable", 1u) == 1u);
	uint32_t set_mode_arg = 0u;
	bool has_set_mode_arg = venice_get_boot_arg_u32("venice_disp_set_mode", &set_mode_arg);
	bool opt_set_mode     = (has_set_mode_arg && set_mode_arg == 1u);
	uint32_t reinit_arg = 0u;
	bool has_reinit_arg = venice_get_boot_arg_u32("venice_disp_reinit", &reinit_arg);
	if (opt_force_enable && has_reinit_arg && reinit_arg != 0u && !has_set_mode_arg) {
		opt_set_mode = true;
	}
	/* Default venice_disp_reinit=0: preserve UEFI DSI0 PHY/panel/TE when is_cont_splash_enabled==1 */
	bool opt_reinit = (has_reinit_arg && reinit_arg != 0u);
	uint32_t async_arg = 1u;
	bool has_async_arg = venice_get_boot_arg_u32("venice_disp_async", &async_arg);
	bool opt_async     = has_async_arg ? (async_arg != 0u) : true;
	uint32_t gram_mode = VENICE_DISP_GRAM_MODE_AUTO;
	arg_val = 0u;
	if (venice_get_boot_arg_u32("venice_disp_gram_mode", &arg_val) &&
	    arg_val <= VENICE_DISP_GRAM_MODE_MAX) {
		gram_mode = arg_val;
	}
	uint32_t kick_min_us = VENICE_DISP_MIRROR_KICK_MIN_US;
	if (venice_get_boot_arg_u32("venice_disp_kick_ms", &arg_val)) {
		if (arg_val > VENICE_DISP_KICK_MS_MAX) {
			arg_val = VENICE_DISP_KICK_MS_MAX;
		}
		kick_min_us = arg_val * 1000u;
	}
	arg_val = 0u;
	arg_val = 0u;
	uint32_t disable_mode = VENICE_DISP_DISABLE_NONE;
	{
		uint32_t dm_arg = venice_disp_desktop_u32("venice_disp_disable_mode", 1u);
		if (dm_arg <= VENICE_DISP_DISABLE_FULL) {
			disable_mode = dm_arg;
		}
	}
	if (opt_force_enable && disable_mode != VENICE_DISP_DISABLE_NONE && !has_set_mode_arg) {
		/* Allocate dsi_ctx->ctrl_array via 120 Hz SET_MODE before allowing DISPLAY_DISABLE */
		opt_set_mode = true;
	}

	bool has_live_eq1 = (venice_disp_desktop_u32("venice_disp_live", 1u) == 1u);

	bool     has_bl_arg = venice_get_boot_arg_u32("venice_disp_bl", &arg_val);
	uint32_t bl_pend    = __atomic_exchange_n(&g_venice.bl_pending_preattach, 0u, __ATOMIC_ACQ_REL);
	if (bl_pend > 0u) {
		g_venice.bl_preattach_level = venice_clamp_brightness(bl_pend);
	}
	uint32_t bl_val     = VENICE_DISP_BL_DEFAULT;
	if (has_bl_arg) {
		bl_val = venice_clamp_brightness(arg_val);
	} else if (g_venice.bl_preattach_level > 0u) {
		bl_val = g_venice.bl_preattach_level;
	}
	uint32_t layer_ovr_val = 0u;
	bool has_layer_override = venice_get_boot_arg_u32("venice_disp_layer", &layer_ovr_val) &&
	                          layer_ovr_val <= VENICE_DISP_LAYER_MAX;
	/*
	 * D1AG Fix 2: Only emit CONT_SPLASH_STS (0x03000004) when explicitly requested via
	 * venice_disp_cont_splash=0|1. Auto-sending CONT_SPLASH_STS(0) in D1AF cleared UEFI's
	 * warm ctrl_array->elem[i]->0x290 (cmd_buf_sz=0 via 0xa00f9c8e/0xa00dddfe), causing
	 * host_dsi_ctrl_message_tx:969: Accumulated cmd size (8) exceeds (0) on 0x00020034.
	 */
	uint32_t cont_splash_arg = 0u;
	bool has_cont_splash_arg = venice_get_boot_arg_u32("venice_disp_cont_splash", &cont_splash_arg);
	arg_val = 0u;
	bool opt_sde_smmu = (venice_get_boot_arg_u32("venice_disp_sde_smmu", &arg_val) && arg_val == 1u);
	uint32_t logo_arg = 0u;
	bool has_logo_arg = venice_get_boot_arg_u32("venice_disp_boot_logo", &logo_arg);
	bool opt_boot_logo = has_logo_arg ? (logo_arg == 1u) : (boot_attach_defaults && has_live_eq1);

	uint32_t backing_mode;
	if (opt_uefi_clone) {
		backing_mode = VENICE_BACKING_UEFI_CLONE;
		opt_1q = true;
	} else if (opt_hlos_ram) {
		backing_mode = VENICE_BACKING_HLOS_RAM;
	} else if (opt_rdump) {
		backing_mode = VENICE_BACKING_RDUMP;
	} else if (opt_splash_mem) {
		backing_mode = VENICE_BACKING_SPLASH;
	} else {
		/* Default SPLASH (PA 0xfa600000, PT 0xfa400000): keeps 0xf8c60000..0xf9713000 100% free */
		(void)boot_attach_defaults;
		backing_mode = VENICE_BACKING_SPLASH;
	}

	uint32_t client_id = opt_uefi_clone ? VENICE_HFI_CLIENT_ID_UEFI : VENICE_HFI_CLIENT_ID_HLOS;

	venice_ram_zero(&g_venice.status, sizeof(g_venice.status));
	g_venice.status.last_step      = target_step;
	g_venice.status.ipcc_recv_last = VENICE_IPCC_RECV_EMPTY;
	g_venice.use_slot18            = opt_slot18;
	g_venice.use_wbwa              = opt_wbwa;
	g_venice.write_actlr           = opt_actlr;
	g_venice.use_1q                = opt_1q;
	g_venice.opt_uefi_deinit       = opt_uefi_deinit;
	g_venice.use_uefi_clone        = opt_uefi_clone;
	g_venice.client_id             = client_id;
	g_venice.backing_mode          = backing_mode;
	g_venice.num_queues            = opt_1q ? 1u : VENICE_HFI_NUM_HLOS_QUEUES;
	g_venice.cmd_queue_idx         = opt_1q ? VENICE_HFI_CMD_QUEUE_IDX_1Q : VENICE_HFI_CMD_QUEUE_IDX_4Q;

	if (backing_mode == VENICE_BACKING_UEFI_CLONE) {
		g_venice.hfi_iova_base = VENICE_HFI_IOVA_UEFI_CLONE_BASE;
	} else if (backing_mode == VENICE_BACKING_SPLASH) {
		g_venice.hfi_iova_base = opt_slot18 ? VENICE_HFI_IOVA_SLOT18_BASE : VENICE_HFI_IOVA_BASE;
	} else if (backing_mode == VENICE_BACKING_RDUMP) {
		g_venice.hfi_iova_base = opt_slot18 ? VENICE_HFI_IOVA_RDUMP_SLOT18 : VENICE_HFI_IOVA_BASE;
	} else {
		g_venice.hfi_iova_base = VENICE_HFI_IOVA_BASE;
	}

	g_venice.status.use_slot18     = opt_slot18;
	g_venice.status.use_wbwa       = opt_wbwa;
	g_venice.status.wrote_actlr    = opt_actlr;
	g_venice.status.use_1q         = opt_1q;
	g_venice.status.use_uefi_clone = opt_uefi_clone;
	g_venice.status.force_enable   = opt_force_enable;
	g_venice.status.opt_set_mode   = opt_set_mode;
	g_venice.opt_set_mode          = opt_set_mode;
	g_venice.did_set_mode          = false;
	g_venice.has_mode_flags_arg    = venice_get_boot_arg_u32("venice_disp_mode_flags", &arg_val);
	g_venice.mode_flags_arg        = g_venice.has_mode_flags_arg ? arg_val : 0u;
	g_venice.last_mode_flags       = 0u;
	g_venice.opt_reinit            = opt_reinit;
	g_venice.reinit_attempted      = false;
	g_venice.reinit_dis_rc         = 0;
	g_venice.reinit_post_dis_rc    = 0;
	g_venice.reinit_dis_us         = 0u;
	g_venice.event_reg_rc          = 0;
	g_venice.event_reg_done        = false;
	g_venice.detached_stale_layers = false;
	g_venice.fwlog_last_widx       = 0u;
	g_venice.fwlog_cursor_valid    = false;
	g_venice.pre_enable_mirror_synced = false;
	g_venice.caps_logged           = false;
	g_venice.opt_boot_logo         = opt_boot_logo;
	g_venice.boot_logo_drawn       = false;
	g_venice.has_cont_splash_arg   = has_cont_splash_arg;
	g_venice.cont_splash_val       = cont_splash_arg & 1u;
	g_venice.opt_sde_smmu          = opt_sde_smmu;
	g_venice.sde_smmu_modified     = false;
	g_venice.opt_sde_s1            = !opt_sde_smmu &&
	    (venice_disp_desktop_u32("venice_disp_sde_s1", 1u) != 0u);
	g_venice.opt_sde_wbwa          = (venice_disp_desktop_u32("venice_disp_sde_wbwa", 0u) != 0u);
	g_venice.sde_s1_active         = false;
	g_venice.sde_s1_eligible       = false;
	g_venice.sde_active_base_pa    = 0u;
	g_venice.sde_lru_seq           = 0u;
	g_venice.sde_map_hits          = 0u;
	g_venice.sde_map_misses        = 0u;
	g_venice.sde_map_evicts        = 0u;
	venice_ram_zero(g_venice.sde_slots, sizeof(g_venice.sde_slots));
	g_venice.sde_cb_off_saved      = 0u;
	g_venice.sde_orig_sctlr        = 0u;
	g_venice.has_layer_override    = has_layer_override;
	g_venice.layer_override        = layer_ovr_val;
	arg_val = VENICE_DISP_FWLOG_LVL_DEFAULT;
	g_venice.fwlog_lvl = VENICE_DISP_FWLOG_LVL_DEFAULT;
	if (venice_get_boot_arg_u32("venice_disp_fwlog_lvl", &arg_val)) {
		g_venice.fwlog_lvl = (arg_val <= VENICE_DISP_FWLOG_LVL_MAX) ? arg_val : VENICE_DISP_FWLOG_LVL_MAX;
	} else {
		g_venice.fwlog_lvl = VENICE_DISP_FWLOG_LVL_DEFAULT;
	}
	g_venice.fwlog_rc              = 0;
	g_venice.fwlog_enabled         = false;
	arg_val = VENICE_DISP_PANEL_RST_AUTO;
	if (venice_get_boot_arg_u32("venice_disp_panel_rst", &arg_val) &&
	    arg_val <= VENICE_DISP_PANEL_RST_FORCE) {
		g_venice.panel_rst_mode = arg_val;
	} else {
		g_venice.panel_rst_mode = VENICE_DISP_PANEL_RST_AUTO;
	}
	arg_val = VENICE_DISP_DCS_ON_DEFAULT;
	if (venice_get_boot_arg_u32("venice_disp_dcs_on", &arg_val) &&
	    arg_val <= VENICE_DISP_DCS_ON_BOTH) {
		g_venice.dcs_on_mode = arg_val;
	} else {
		g_venice.dcs_on_mode = VENICE_DISP_DCS_ON_DEFAULT;
	}
	g_venice.panel_rst_done        = false;
	g_venice.rst210_cfg_seen       = 0u;
	g_venice.te86_cfg0             = 0u;
	g_venice.te86_cfg1             = 0u;
	g_venice.te86_edg0             = 0u;
	g_venice.te86_edg1             = 0u;
	g_venice.dcs_1c_rc             = 0;
	g_venice.dcs_0e_rc             = 0;
	g_venice.dcs_0e_sent           = 0u;
	g_venice.dcs_0e_slow           = 0u;
	g_venice.dcs_on_us             = 0u;
	g_venice.enable_fwlog_dumped   = false;
	g_venice.trig0_fwlog_dumped    = false;
	g_venice.first_events_seen = false;
	g_venice.first_timeout_seen = false;
	g_venice.trig1_fwlog_dumped    = false;
	g_venice.trig2_fwlog_dumped    = false;
	venice_ram_zero(&g_venice.fb_snap_state, sizeof(g_venice.fb_snap_state));
	arg_val = 0u;
	g_venice.opt_autorefresh_clr   = (venice_get_boot_arg_u32("venice_disp_autorefresh_clr", &arg_val) &&
	                                  arg_val != 0u);
	arg_val = 0u;
	if (venice_get_boot_arg_u32("venice_disp_custom_wd_te", &arg_val) &&
	    arg_val >= 1u && arg_val <= 360u) {
		g_venice.custom_wd_te_fps = arg_val;
	} else {
		g_venice.custom_wd_te_fps = 0u;
	}
	arg_val = 0u;
	g_venice.opt_slim_flip         = (venice_get_boot_arg_u32("venice_disp_slim_flip", &arg_val) &&
	                                  arg_val != 0u);
	arg_val = 0u;
	g_venice.opt_full_res_cfg      = (venice_get_boot_arg_u32("venice_disp_full_prop", &arg_val) &&
	                                  arg_val != 0u);
	arg_val = 0u;
	g_venice.opt_bl_hfi            = (venice_disp_desktop_u32("venice_disp_bl_hfi", 1u) != 0u);
	arg_val = VENICE_DISP_BL_MODE_DEFAULT;
	if (venice_get_boot_arg_u32("venice_disp_bl_mode", &arg_val) &&
	    arg_val <= VENICE_DISP_BL_MODE_MAX) {
		g_venice.bl_mode = arg_val;
	} else {
		g_venice.bl_mode = VENICE_DISP_BL_MODE_DEFAULT;
	}
	arg_val = VENICE_DISP_FB_CLEAN_DEFAULT;
	g_venice.opt_fb_clean          = (venice_get_boot_arg_u32("venice_disp_fb_clean", &arg_val) &&
	                                  arg_val != 0u);
	arg_val = VENICE_DISP_HASH_DEDUP_DEFAULT;
	g_venice.opt_hash_dedup        = (venice_get_boot_arg_u32("venice_disp_hash_dedup", &arg_val) &&
	                                  arg_val != 0u);
	arg_val = VENICE_DISP_IDLE_CTRL_OFF;
	if (venice_get_boot_arg_u32("venice_disp_idle_ctrl", &arg_val) &&
	    arg_val <= VENICE_DISP_IDLE_CTRL_C2_DISABLE) {
		g_venice.idle_ctrl_mode = arg_val;
	} else {
		g_venice.idle_ctrl_mode = VENICE_DISP_IDLE_CTRL_OFF;
	}
	g_venice.opt_idle_ctrl         = (g_venice.idle_ctrl_mode != VENICE_DISP_IDLE_CTRL_OFF);
	g_venice.idle_timer_disabled   = false;
	g_venice.idle_ctrl_rc          = 0;
	g_venice.display_disable_us    = 0u;
	g_venice.mdp_core_clk_hz       = VENICE_DISP_MDP_CORE_CLK_HZ;
	if (venice_get_boot_arg_u32("venice_disp_mdp_clk_hz", &arg_val)) {
		if (arg_val == 0u) {
			g_venice.mdp_core_clk_hz = 0u;
		} else {
			uint64_t hz = (uint64_t)arg_val;
			if (hz < VENICE_DISP_MDP_CORE_CLK_MIN_HZ) {
				hz = VENICE_DISP_MDP_CORE_CLK_MIN_HZ;
			} else if (hz > VENICE_DISP_MDP_CORE_CLK_HZ) {
				hz = VENICE_DISP_MDP_CORE_CLK_HZ;
			}
			g_venice.mdp_core_clk_hz = hz;
		}
	}
	arg_val = 1u;
	g_venice.opt_detach_splash     = !(venice_get_boot_arg_u32("venice_disp_detach_splash", &arg_val) &&
	                                   arg_val == 0u);
	arg_val = 0u;
	g_venice.opt_cmd_events        = (venice_disp_desktop_u32("venice_disp_cmd_events", 1u) != 0u);
	arg_val = g_venice.opt_cmd_events ? 1u : 0u;
	if (venice_get_boot_arg_u32("venice_disp_wait_tx_done", &arg_val)) {
		g_venice.opt_wait_tx_done = (arg_val != 0u);
	} else {
		g_venice.opt_wait_tx_done = g_venice.opt_cmd_events;
	}
	arg_val = 0u;
	g_venice.opt_handoff           = (venice_get_boot_arg_u32("venice_disp_handoff", &arg_val) &&
	                                  arg_val != 0u);
	g_venice.handoff_done          = false;
	arg_val = VENICE_DISP_MIN_GAP_MS_DEFAULT;
	if (venice_get_boot_arg_u32("venice_disp_min_gap_ms", &arg_val)) {
		if (arg_val > VENICE_DISP_MIN_GAP_MS_MAX) {
			arg_val = VENICE_DISP_MIN_GAP_MS_MAX;
		}
		g_venice.opt_min_gap_ms = arg_val;
	} else {
		g_venice.opt_min_gap_ms = VENICE_DISP_MIN_GAP_MS_DEFAULT;
	}
	/* xnu-venice-disp-vsync-v2: opt-in GPIO 86 TE VSync alignment boot-args */
	venice_te_sync_reset_stats();
	arg_val = VENICE_DISP_TE_SYNC_OFF;
	if (venice_get_boot_arg_u32("venice_disp_te_sync", &arg_val)) {
		g_venice.opt_te_sync = (arg_val > VENICE_DISP_TE_SYNC_LEGACY)
		    ? VENICE_DISP_TE_SYNC_LEGACY : arg_val;
	} else {
		g_venice.opt_te_sync = VENICE_DISP_TE_SYNC_OFF;
	}
	arg_val = 0u;
	if (venice_get_boot_arg_u32("venice_disp_target_hz", &arg_val)) {
		if (arg_val == 60u || arg_val == 90u || arg_val == 120u) {
			g_venice.opt_target_hz = arg_val;
		} else {
			g_venice.opt_target_hz = 0u;
		}
	} else {
		g_venice.opt_target_hz = 0u;
	}
	arg_val = 0u;
	if (venice_get_boot_arg_u32("venice_disp_te_phase_us", &arg_val)) {
		g_venice.opt_te_phase_us = (arg_val > VENICE_DISP_TE_SYNC_PHASE_MAX_US)
		    ? VENICE_DISP_TE_SYNC_PHASE_MAX_US : arg_val;
	} else {
		g_venice.opt_te_phase_us = 0u;
	}
	arg_val = VENICE_DISP_TE_SYNC_TIMEOUT_DEFAULT_US;
	if (venice_get_boot_arg_u32("venice_disp_te_timeout_us", &arg_val)) {
		if (arg_val < VENICE_DISP_TE_SYNC_TIMEOUT_MIN_US) {
			arg_val = VENICE_DISP_TE_SYNC_TIMEOUT_MIN_US;
		} else if (arg_val > VENICE_DISP_TE_SYNC_TIMEOUT_MAX_US) {
			arg_val = VENICE_DISP_TE_SYNC_TIMEOUT_MAX_US;
		}
		g_venice.opt_te_timeout_us = arg_val;
	} else {
		g_venice.opt_te_timeout_us = VENICE_DISP_TE_SYNC_TIMEOUT_DEFAULT_US;
	}
	arg_val = 0u;
	if (venice_get_boot_arg_u32("venice_disp_te_max_wait_us", &arg_val)) {
		g_venice.opt_te_max_wait_set = true;
		g_venice.opt_te_max_wait_us = (arg_val > VENICE_DISP_TE_SYNC_MAX_WAIT_HARD_US)
		    ? VENICE_DISP_TE_SYNC_MAX_WAIT_HARD_US : arg_val;
	} else {
		g_venice.opt_te_max_wait_set = false;
		g_venice.opt_te_max_wait_us = venice_te_auto_max_wait_us();
	}
	arg_val = 0u;
	if (venice_get_boot_arg_u32("venice_disp_te_late_bypass", &arg_val)) {
		g_venice.opt_te_late_bypass = (arg_val != 0u);
	} else {
		/* vsync-v3: align late frames to the next 8.33 ms TE edge (<= 9 ms) instead of tearing mid-scanout. */
		g_venice.opt_te_late_bypass = false;
	}
	arg_val = VENICE_DISP_TE_SYNC_SPIN_DEFAULT_US;
	if (venice_get_boot_arg_u32("venice_disp_te_spin_us", &arg_val)) {
		g_venice.opt_te_spin_us = (arg_val > VENICE_DISP_TE_SYNC_SPIN_MAX_US)
		    ? VENICE_DISP_TE_SYNC_SPIN_MAX_US : arg_val;
	} else {
		g_venice.opt_te_spin_us = VENICE_DISP_TE_SYNC_SPIN_DEFAULT_US;
	}
	arg_val = 0u;
	if (venice_get_boot_arg_u32("venice_disp_te_120", &arg_val)) {
		g_te_opt_120 = (arg_val > VENICE_DISP_TE_120_LEAD)
		    ? VENICE_DISP_TE_120_LEAD : arg_val;
	} else {
		g_te_opt_120 = VENICE_DISP_TE_120_OFF;
	}
	arg_val = VENICE_DISP_TE_LEAD_DEFAULT_US;
	if (venice_get_boot_arg_u32("venice_disp_te_lead_us", &arg_val)) {
		if (arg_val < VENICE_DISP_TE_LEAD_MIN_US) {
			arg_val = VENICE_DISP_TE_LEAD_MIN_US;
		} else if (arg_val > VENICE_DISP_TE_LEAD_MAX_US) {
			arg_val = VENICE_DISP_TE_LEAD_MAX_US;
		}
		g_te_opt_lead_us = arg_val;
	} else {
		g_te_opt_lead_us = VENICE_DISP_TE_LEAD_DEFAULT_US;
	}
	arg_val = 0u;
	g_venice.opt_dram_flip_test    = (venice_get_boot_arg_u32("venice_disp_dram_flip_test", &arg_val) &&
	                                  arg_val != 0u);
	g_venice.dram_flip_tested      = false;
	arg_val = 0u;
	g_venice.opt_scale_test        = (venice_get_boot_arg_u32("venice_disp_scale_test", &arg_val) &&
	                                  arg_val != 0u);
	g_venice.scale_tested          = false;
	g_venice.qup_audit_done        = false;
	g_venice.vig_scale_ok          = false;
	g_venice.vig_scale_failed      = false;
	arg_val = 0u;
	g_venice.opt_hfi_scanout       = (venice_disp_desktop_u32("venice_hfi_scanout", 1u) != 0u);
	arg_val = VENICE_DISP_KEEPALIVE_MS_DEFAULT;
	bool has_keepalive_arg = venice_get_boot_arg_u32("venice_disp_keepalive_ms", &arg_val);
	if (has_keepalive_arg) {
		if (arg_val > VENICE_DISP_KEEPALIVE_MS_MAX) {
			arg_val = VENICE_DISP_KEEPALIVE_MS_MAX;
		}
		g_venice.opt_keepalive_ms = arg_val;
	} else {
		g_venice.opt_keepalive_ms = VENICE_DISP_KEEPALIVE_MS_DEFAULT;
	}
	g_venice.opt_live_keepalive    = (g_venice.opt_keepalive_ms > 0u) &&
	                                 (has_live_eq1 || has_keepalive_arg);
	g_venice.keepalive_kick_cnt    = 0u;
	g_venice.last_commit_fb_pa     = 0u;
	g_venice.last_commit_w         = 0u;
	g_venice.last_commit_h         = 0u;
	g_venice.last_commit_dst_w     = 0u;
	g_venice.last_commit_dst_h     = 0u;
	g_venice.last_commit_stride    = 0u;
	g_venice.last_commit_done_us   = 0u;
	g_venice.ev_rx_cnt             = 0u;
	g_venice.flip_modeset_valid    = false;
	g_venice.flip_w                = 0u;
	g_venice.flip_h                = 0u;
	g_venice.flip_dst_w            = 0u;
	g_venice.flip_dst_h            = 0u;
	g_venice.flip_stride           = 0u;
	g_venice.flip_layer_id         = 0u;
	g_venice.bl_level              = bl_val;
	g_venice.bl_applied            = false;
	g_venice.bl_last_rc            = 0;
	g_venice.bl_last_sent_level    = 0u;
	g_venice.bl_last_sent_us       = 0u;
	g_venice.bl_send_cnt           = 0u;
	g_venice.bl_err_cnt            = 0u;
	g_venice.bl_skip_cnt           = 0u;
	g_venice.bl_runtime_log_cnt    = 0u;
	arg_val = 0u;
	g_venice.opt_standby           = (venice_get_boot_arg_u32("venice_disp_standby", &arg_val) &&
	                                  arg_val != 0u);
	arg_val = 0u;
	g_venice.opt_bl_off            = g_venice.opt_standby ||
	                                 (venice_get_boot_arg_u32("venice_disp_bl_off", &arg_val) &&
	                                  arg_val != 0u);
	arg_val = 0u;
	g_venice.opt_standby_pause_ka  = (venice_get_boot_arg_u32("venice_disp_standby_pause_ka", &arg_val) &&
	                                  arg_val != 0u);
	g_venice.panel_blanked         = false;
	g_venice.panel_dcs_off         = false;
	arg_val = VENICE_DISP_PWR_SETTLE_US_DEFAULT;
	if (venice_get_boot_arg_u32("venice_disp_pwr_settle_us", &arg_val)) {
		if (arg_val > VENICE_DISP_PWR_SETTLE_US_MAX) {
			arg_val = VENICE_DISP_PWR_SETTLE_US_MAX;
		}
		g_venice.pwr_settle_us = arg_val;
	} else {
		g_venice.pwr_settle_us = VENICE_DISP_PWR_SETTLE_US_DEFAULT;
	}
	arg_val = VENICE_DISP_XFER_TIMEOUT_MS_DEFAULT;
	if (venice_get_boot_arg_u32("venice_disp_xfer_timeout_ms", &arg_val)) {
		if (arg_val < VENICE_DISP_XFER_TIMEOUT_MS_MIN) {
			arg_val = VENICE_DISP_XFER_TIMEOUT_MS_MIN;
		} else if (arg_val > VENICE_DISP_XFER_TIMEOUT_MS_MAX) {
			arg_val = VENICE_DISP_XFER_TIMEOUT_MS_MAX;
		}
		g_venice.xfer_timeout_ms = arg_val;
	} else {
		g_venice.xfer_timeout_ms = VENICE_DISP_XFER_TIMEOUT_MS_DEFAULT;
	}
	arg_val = VENICE_DISP_XFER_RETRIES_DEFAULT;
	if (venice_get_boot_arg_u32("venice_disp_xfer_retries", &arg_val)) {
		if (arg_val < 1u) {
			arg_val = 1u;
		} else if (arg_val > VENICE_DISP_XFER_RETRIES_MAX) {
			arg_val = VENICE_DISP_XFER_RETRIES_MAX;
		}
		g_venice.xfer_retries = arg_val;
	} else {
		g_venice.xfer_retries = VENICE_DISP_XFER_RETRIES_DEFAULT;
	}
	arg_val = VENICE_DISP_ATTACH_RETRIES_DEFAULT;
	if (venice_get_boot_arg_u32("venice_disp_attach_retries", &arg_val)) {
		if (arg_val < 1u) {
			arg_val = 1u;
		} else if (arg_val > VENICE_DISP_ATTACH_RETRIES_MAX) {
			arg_val = VENICE_DISP_ATTACH_RETRIES_MAX;
		}
		g_venice.attach_max_retries = arg_val;
	} else {
		g_venice.attach_max_retries = VENICE_DISP_ATTACH_RETRIES_DEFAULT;
	}
	g_venice.last_ipcc_raw         = VENICE_IPCC_RECV_EMPTY;
	g_venice.last_ipcc_other       = 0u;
	g_venice.ipcc_other_cnt        = 0u;
	g_venice.ipcc_pwr_dup_cnt      = 0u;
	g_venice.last_xfer_kicks       = 0u;
	venice_ram_zero(&g_venice.xproof, sizeof(g_venice.xproof));
	g_venice.xproof.xlast = VENICE_IPCC_RECV_EMPTY;
	g_venice.swi_fail_status       = 0u;
	g_venice.swi_fail_power        = 0u;
	g_venice.swi_fail_setup        = 0u;
	g_venice.swi_fail_iova_lo      = 0u;
	g_venice.swi_fail_collapse     = 0u;
	g_venice.last_setprop_rx_flags = 0u;
	g_venice.last_setprop_rx_valid = false;
	g_venice.has_mirror_splash_arg   = venice_get_boot_arg_u32("venice_disp_mirror_splash", &arg_val);
	g_venice.mirror_splash_arg       = g_venice.has_mirror_splash_arg ? arg_val : 0u;
	g_venice.opt_async               = opt_async;
	g_venice.gram_mode               = gram_mode;
	g_venice.gram_relatched          = opt_reinit;
	g_venice.first_gram_committed    = false;
	g_venice.last_gram_hash_valid    = false;
	g_venice.last_gram_hash          = 0u;
	g_venice.gram_commits            = 0u;
	g_venice.frame_commits           = 0u;
	g_venice.mirror_sync_cnt         = 0u;
	g_venice.fast_trig_cnt           = 0u;
	g_venice.slow_trig_cnt           = 0u;
	g_venice.min_trig_us             = 0u;
	g_venice.last_trig_us            = 0u;
	g_venice.async_sched_count       = 0u;
	g_venice.async_skip_dup_count    = 0u;
	g_venice.async_coalesce_count    = 0u;
	g_venice.mirror_splash_used      = false;
	g_venice.native_trigger_slow     = false;
	g_venice.native_slow_trig_us     = 0u;
	g_venice.mirror_shadow_valid     = false;
	g_venice.mirror_kick_valid       = false;
	g_venice.cont_splash_cleared_sent = false;
	g_venice.mirror_kick_min_us      = kick_min_us;
	g_venice.mirror_last_kicked_hash = 0u;
	g_venice.mirror_kick_count       = 0u;
	g_venice.mirror_kick_skip_count  = 0u;
	g_venice.mirror_last_kick_us     = 0u;
	if (!g_venice.in_present_lazy_attach) {
		__atomic_store_n(&g_venice.quiescing, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&g_venice.quiesced, 0u, __ATOMIC_RELEASE);
	}
	g_venice.mirror_kick_pending     = false;
	g_venice.mirror_pending_hash     = 0u;
	g_venice.mirror_pending_w        = 0u;
	g_venice.mirror_pending_h        = 0u;
	g_venice.mirror_defer_kick_count  = 0u;
	g_venice.mirror_defer_sched_count = 0u;
	g_venice.mirror_defer_retry_count = 0u;
	__atomic_store_n(&g_venice.pending_present, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_venice.pending_latch_gen, 0u, __ATOMIC_RELEASE);
	g_venice.pending_present_fb       = 0u;
	g_venice.pending_present_w        = 0u;
	g_venice.pending_present_h        = 0u;
	g_venice.pending_present_dst_w    = 0u;
	g_venice.pending_present_dst_h    = 0u;
	g_venice.pending_present_stride   = 0u;
	g_venice.pending_present_cookie   = 0u;
	g_venice.active_cookie            = 0u;
	g_venice.pending_present_latched_count = 0u;
	g_venice.pending_present_flushed_count = 0u;
	g_venice.mirror_shadow_fb_pa     = 0u;
	g_venice.mirror_shadow_ovl_start = 0u;
	g_venice.mirror_shadow_ovl_bytes = 0u;
	g_venice.last_commit_rx_valid    = false;
	g_venice.last_setprop_rc       = 0;
	g_venice.last_commit_rc        = 0;
	g_venice.setprop_us            = 0u;
	g_venice.commit_us             = 0u;
	g_venice.disable_mode          = disable_mode;
	g_venice.status.disable_mode   = (uint8_t)disable_mode;
	g_venice.display_enabled_by_us = false;
	g_venice.status.client_id_used = client_id;
	g_venice.status.backing_mode   = backing_mode;
	g_venice.status.hfi_iova_base  = g_venice.hfi_iova_base;
	g_venice.tried_enable_fallback = false;
	g_venice.queues_created        = false;
	g_venice.display_id            = 0u;
	g_venice.layer_id              = 0u;
	g_venice.fb_pa                 = fb_pa;
	g_venice.fb_w                  = w;
	g_venice.fb_h                  = h;
	g_venice.fb_stride             = stride;

	int rc = 0;

	if (venice_ensure_mmio_mapped(false) != 0) {
		g_venice.status.fail_stage = 1u;
		rc = -VENICE_ENOMEM;
		goto fail;
	}

	rc = venice_prepare_dma_backing();
	if (rc != 0) {
		g_venice.status.fail_stage = 1u;
		goto fail;
	}

	/* Read-only telemetry of UEFI live HFI channel before modifying SMMU/SWI */
	struct venice_uefi_chan_info uinfo;
	venice_uefi_inspect_channel(&uinfo);

	if (opt_uefi_deinit && target_step >= 3u) {
		rc = venice_uefi_send_deinit(&uinfo);
		if (rc != 0) {
			g_venice.status.fail_stage = 3u;
			goto fail;
		}
	}

	/* Step 2: Install temporary 36-bit 3-level L3 SMMU S1 for SID 0x15a3 (zero SWI/IPCC writes) */
	rc = venice_smmu_install_hfi_s1();
	if (rc != 0) {
		g_venice.status.fail_stage = 2u;
		goto fail;
	}
	if (target_step == 2u) {
		venice_smmu_snapshot_faults();
		g_venice.status.last_err = 0;
		__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
		return 0;
	}

	/* Step 3: Build res_tbl/vrings, unmask IPCC, SWI POWER_OFF=0 + IPCC POWER ACK */
	venice_init_res_tbl_and_vrings();
	g_venice.xproof.phase0 = venice_hfi_adsp_rx_handoff(VBOOT_RX_PHASE);
	g_venice.xproof.a5 = venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP5);
	g_venice.xproof.a6 = venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP6);

	ipcc_wr(VENICE_IPCC_REG_ENABLE, VENICE_IPCC_WORD_DCP_POWER);
	ipcc_wr(VENICE_IPCC_REG_ENABLE, VENICE_IPCC_WORD_DCP_XFER);
	g_venice.ipcc_enabled = true;
	g_venice.xproof.pre = ipcc_drain_dcp_signals();

	g_venice.swi_orig_power   = swi_rd(VENICE_SWI_REG_POWER_CTRL);
	g_venice.swi_orig_setup   = swi_rd(VENICE_SWI_REG_SETUP_FLAGS);
	g_venice.swi_orig_iova_hi = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_HI);
	g_venice.swi_orig_iova_lo = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_LO);
	g_venice.swi_saved        = true;
	g_venice.status.swi_orig_power   = g_venice.swi_orig_power;
	g_venice.status.swi_orig_setup   = g_venice.swi_orig_setup;
	g_venice.status.swi_orig_iova_hi = g_venice.swi_orig_iova_hi;
	g_venice.status.swi_orig_iova_lo = g_venice.swi_orig_iova_lo;

	uint64_t t0 = venice_now_us();
	swi_wr(VENICE_SWI_REG_POWER_CTRL, g_venice.swi_orig_power & ~VENICE_SWI_POWER_OFF_BIT);
	rc = -VENICE_ETIMEDOUT;
	for (uint32_t pk = 0u; pk < VENICE_DISP_PWR_RETRIES_DEFAULT; pk++) {
		uint32_t slice_us = (pk == 0u) ? 100000u : 200000u;
		g_venice.xproof.pk = pk + 1u;
		uint32_t obs_pwr = venice_ipcc_obs_snapshot(VENICE_IPCC_WORD_DCP_POWER);
		ipcc_wr(VENICE_IPCC_REG_SEND, VENICE_IPCC_WORD_DCP_POWER);
		rc = ipcc_wait_observed_fwd(VENICE_IPCC_WORD_DCP_POWER, slice_us, false, NULL, true, obs_pwr);
		if (rc == 0) {
			break;
		}
		if (g_venice.ipcc_other_cnt > 0u) {
			venice_udelay(1000u);
		}
	}
	g_venice.status.pwr_on_us = venice_clamp_us(t0, venice_now_us());
	if (rc != 0) {
		venice_swi_snapshot_diag();
		g_venice.status.fail_stage = 3u;
		goto fail;
	}
	g_venice.dcp_powered = true;
	if (target_step == 3u) {
		g_venice.status.swi_after_power   = swi_rd(VENICE_SWI_REG_POWER_CTRL);
		g_venice.status.swi_after_setup   = swi_rd(VENICE_SWI_REG_SETUP_FLAGS);
		g_venice.status.swi_after_iova_hi = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_HI);
		g_venice.status.swi_after_iova_lo = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_LO);
		venice_smmu_snapshot_faults();
		g_venice.status.last_err = 0;
		__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
		return 0;
	}

	/*
	 * V7 post-POWER settle: let DCP RV32 finish power_notification / UEFI queue teardown
	 * before SWI SETUP_FLAGS/RES_TBL_IOVA writes and IPCC XFER doorbell (prevents
	 * r915/r916/r970-fail/r993 stage=4 race and r932 duplicate power req).
	 */
	if (g_venice.pwr_settle_us > 0u && target_step != VENICE_DISP_STEP_SWI_ONLY) {
		venice_udelay(g_venice.pwr_settle_us);
		g_venice.xproof.settle = ipcc_drain_dcp_signals();
	}

	/*
	 * Step 40 / Step 4: Exact msm_hfi_core.ko:swi_setup_resources write order:
	 *   1) +0x0c (SETUP_FLAGS) |= 0x01000001
	 *   2) +0x10 (RES_TBL_IOVA_HI) = 0
	 *   3) +0x14 (RES_TBL_IOVA_LO) = hfi_iova_base
	 */
	uint32_t want_setup = g_venice.swi_orig_setup | VENICE_SWI_SETUP_READY_MASK;
	swi_wr(VENICE_SWI_REG_SETUP_FLAGS, want_setup);
	swi_wr(VENICE_SWI_REG_RES_TBL_IOVA_HI, 0u);
	swi_wr(VENICE_SWI_REG_RES_TBL_IOVA_LO, g_venice.hfi_iova_base);

	g_venice.status.swi_after_power   = swi_rd(VENICE_SWI_REG_POWER_CTRL);
	g_venice.status.swi_after_setup   = swi_rd(VENICE_SWI_REG_SETUP_FLAGS);
	g_venice.status.swi_after_iova_hi = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_HI);
	g_venice.status.swi_after_iova_lo = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_LO);

	if (target_step == VENICE_DISP_STEP_SWI_ONLY) {
		venice_smmu_snapshot_faults();
		g_venice.status.last_err = 0;
		__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
		return 0;
	}

	t0 = venice_now_us();
	uint32_t xfer_budget_us = g_venice.xfer_timeout_ms * 1000u;
	uint32_t xfer_kicks     = (g_venice.xfer_retries > 0u) ? g_venice.xfer_retries : 1u;
	uint32_t xfer_spent_us  = 0u;
	rc = -VENICE_ETIMEDOUT;
	for (uint32_t xk = 0u; xk < xfer_kicks; xk++) {
		if (xk > 0u) {
			venice_smmu_snapshot_faults();
			if (g_venice.status.smmu_sgfsr != 0u ||
			    g_venice.status.smmu_cb_fsr_masked != 0u) {
				/* SMMU fault while DCP fetched res_tbl: abort immediately. */
				break;
			}
			uint32_t cur_setup = swi_rd(VENICE_SWI_REG_SETUP_FLAGS);
			uint32_t cur_lo    = swi_rd(VENICE_SWI_REG_RES_TBL_IOVA_LO);
			if ((cur_setup & VENICE_SWI_SETUP_READY_MASK) != VENICE_SWI_SETUP_READY_MASK ||
			    cur_lo != g_venice.hfi_iova_base) {
				swi_wr(VENICE_SWI_REG_SETUP_FLAGS, want_setup);
				swi_wr(VENICE_SWI_REG_RES_TBL_IOVA_HI, 0u);
				swi_wr(VENICE_SWI_REG_RES_TBL_IOVA_LO, g_venice.hfi_iova_base);
			}
			venice_barrier();
		}
		uint32_t rem_us = (xfer_spent_us < xfer_budget_us)
		    ? (xfer_budget_us - xfer_spent_us) : 0u;
		uint32_t slice_us = rem_us;
		if (xk + 1u < xfer_kicks && rem_us > 0u) {
			uint32_t rem_kicks = xfer_kicks - xk;
			slice_us = (xk == 0u && rem_us >= 750000u) ? 250000u : (rem_us / rem_kicks);
			if (slice_us < 50000u) {
				slice_us = 50000u;
			}
			if (slice_us > rem_us) {
				slice_us = rem_us;
			}
		}
		g_venice.last_xfer_kicks = xk + 1u;
		uint32_t obs_xfer = venice_ipcc_obs_snapshot(VENICE_IPCC_WORD_DCP_XFER);
		ipcc_wr(VENICE_IPCC_REG_SEND, VENICE_IPCC_WORD_DCP_XFER);
		rc = ipcc_wait_observed_fwd(VENICE_IPCC_WORD_DCP_XFER, slice_us, true, NULL, true, obs_xfer);
		xfer_spent_us = venice_clamp_us(t0, venice_now_us());
		if (rc == 0) {
			break;
		}
	}
	g_venice.status.xfer_ack_us = venice_clamp_us(t0, venice_now_us());
	g_venice.xproof.raw = g_venice.last_ipcc_raw;
	g_venice.xproof.xk = g_venice.last_xfer_kicks;
	g_venice.xproof.pdup = g_venice.ipcc_pwr_dup_cnt;
	g_venice.xproof.phase4 = venice_hfi_adsp_rx_handoff(VBOOT_RX_PHASE);
	g_venice.xproof.a5 = venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP5) - g_venice.xproof.a5;
	g_venice.xproof.a6 = venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP6) - g_venice.xproof.a6;
	g_venice.xproof.valid = true;
	if (rc != 0) {
		venice_swi_snapshot_diag();
		venice_smmu_snapshot_faults();
		g_venice.status.fail_stage = 4u;
		goto fail;
	}
	g_venice.queues_created = true;
	if (target_step == 4u) {
		venice_smmu_snapshot_faults();
		g_venice.status.last_err = 0;
		__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
		return 0;
	}

	/* Step 5: HFI DEVICE_INIT (0x01000001) -> parse 0x01000002 capabilities */
	t0 = venice_now_us();
	rc = venice_send_device_init();
	g_venice.status.dev_init_us = venice_clamp_us(t0, venice_now_us());
	if (rc != 0) {
		g_venice.status.fail_stage = 5u;
		goto fail;
	}
	venice_send_fwlog_enable();
	venice_dump_fwlog("init", 16u);

	if (opt_force_enable) {
		if (g_venice.opt_boot_logo && !g_venice.in_present_lazy_attach && !g_venice.boot_logo_drawn) {
			size_t fb_bytes = 0u;
			void *fb_va = venice_map_fb_cached(fb_pa, stride, h, &fb_bytes);
			if (fb_va != NULL && fb_bytes > 0u) {
				venice_draw_boot_logo(fb_va, w, h, stride);
				venice_barrier();
				venice_cache_clean(fb_va, fb_bytes);
				g_venice.boot_logo_drawn = true;
			}
		}
		bool pre_mirror_opt_in    = (g_venice.has_mirror_splash_arg && g_venice.mirror_splash_arg == 1u);
		bool pre_mirror_forbidden = (g_venice.has_mirror_splash_arg && g_venice.mirror_splash_arg == 0u);
		if (!pre_mirror_forbidden &&
		    (pre_mirror_opt_in || g_venice.gram_mode == VENICE_DISP_GRAM_MODE_MIRROR)) {
			(void)venice_mirror_sync_fb_to_splash(fb_pa, w, h, stride, true, NULL);
		}
		g_venice.tried_enable_fallback      = true;
		g_venice.status.did_enable_fallback = true;
		rc = venice_enable_display_fallback(w, h);
		if (rc != 0) {
			g_venice.status.fail_stage = 5u;
			goto fail;
		}
	} else {
		if (g_venice.has_cont_splash_arg && g_venice.cont_splash_val == 0u &&
		    !g_venice.cont_splash_cleared_sent) {
			(void)venice_send_cont_splash_sts(0u);
		}
	}

	venice_dump_fwlog("attach", 8u);
	venice_smmu_snapshot_faults();
	venice_defer_init();
	uint32_t late_bl = __atomic_exchange_n(&g_venice.bl_pending_preattach, 0u, __ATOMIC_ACQ_REL);
	if (late_bl > 0u && !g_venice.first_gram_committed) {
		g_venice.bl_level = venice_clamp_brightness(late_bl);
	}
	__atomic_store_n(&g_venice.attached, true, __ATOMIC_RELEASE);
	g_venice.status.attached    = true;
	g_venice.bl_preattach_level = 0u;
	g_venice.status.last_err = 0;
	__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
	return 0;

fail:
	g_venice.status.last_err = rc;
	venice_swi_snapshot_diag();
	if (g_venice.queues_created && g_venice.hfi_va != NULL && g_venice.ipcc_va != 0u) {
		if (g_venice.idle_timer_disabled) {
			(void)venice_send_idle_timer_ctrl(VENICE_DISP_IDLE_TIMER_ENABLE);
		}
		if (g_venice.display_enabled_by_us) {
			(void)venice_send_display_disable();
			g_venice.display_enabled_by_us = false;
		}
		if (g_venice.has_cont_splash_arg && g_venice.cont_splash_val != 0u) {
			(void)venice_send_cont_splash_sts(g_venice.cont_splash_val);
		}
		venice_send_fwlog_disable();
		uint64_t dt0 = venice_now_us();
		int d_rc = venice_send_device_deinit();
		g_venice.status.deinit_us = venice_clamp_us(dt0, venice_now_us());
		g_venice.status.sent_device_deinit = true;
		g_venice.status.device_deinit_rc   = d_rc;
		g_venice.queues_created = false;
	}
	if (g_venice.dcp_powered && g_venice.swi_va != 0u && g_venice.ipcc_va != 0u) {
		uint64_t pt0 = venice_now_us();
		swi_wr(VENICE_SWI_REG_POWER_CTRL, g_venice.swi_orig_power | VENICE_SWI_POWER_OFF_BIT);
		uint32_t obs_foff = venice_ipcc_obs_snapshot(VENICE_IPCC_WORD_DCP_POWER);
		ipcc_wr(VENICE_IPCC_REG_SEND, VENICE_IPCC_WORD_DCP_POWER);
		(void)ipcc_wait_observed_fwd(VENICE_IPCC_WORD_DCP_POWER, VENICE_DISP_FAIL_PWROFF_WAIT_US, false, NULL, true, obs_foff);
		g_venice.status.pwr_off_us = venice_clamp_us(pt0, venice_now_us());
		g_venice.dcp_powered = false;
	}
	if (g_venice.ipcc_enabled && g_venice.ipcc_va != 0u) {
		ipcc_drain_dcp_signals();
		ipcc_wr(VENICE_IPCC_REG_DISABLE, VENICE_IPCC_WORD_DCP_POWER);
		ipcc_wr(VENICE_IPCC_REG_DISABLE, VENICE_IPCC_WORD_DCP_XFER);
		g_venice.ipcc_enabled = false;
	}
	if (g_venice.swi_saved && g_venice.swi_va != 0u) {
		swi_wr(VENICE_SWI_REG_SETUP_FLAGS, g_venice.swi_orig_setup);
		swi_wr(VENICE_SWI_REG_RES_TBL_IOVA_HI, g_venice.swi_orig_iova_hi);
		swi_wr(VENICE_SWI_REG_RES_TBL_IOVA_LO, g_venice.swi_orig_iova_lo);
		swi_wr(VENICE_SWI_REG_POWER_CTRL, g_venice.swi_orig_power);
		g_venice.swi_saved = false;
	}
	if (g_venice.smmu.valid || g_venice.sde_smmu_modified || g_venice.sde_s1_active) {
		venice_smmu_restore();
	} else {
		venice_smmu_snapshot_faults();
	}
	venice_release_dma_backing();
	g_venice.use_uefi_clone         = false;
	g_venice.opt_set_mode           = false;
	g_venice.did_set_mode           = false;
	g_venice.has_mode_flags_arg     = false;
	g_venice.mode_flags_arg         = 0u;
	g_venice.last_mode_flags        = 0u;
	g_venice.opt_reinit             = false;
	g_venice.reinit_attempted       = false;
	g_venice.reinit_dis_rc          = 0;
	g_venice.reinit_post_dis_rc     = 0;
	g_venice.reinit_dis_us          = 0u;
	g_venice.event_reg_rc           = 0;
	g_venice.event_reg_done         = false;
	g_venice.detached_stale_layers  = false;
	g_venice.init_pipe_count        = 0u;
	g_venice.fwlog_last_widx        = 0u;
	g_venice.fwlog_cursor_valid     = false;
	g_venice.fwlog_lvl              = VENICE_DISP_FWLOG_LVL_DEFAULT;
	g_venice.fwlog_rc               = 0;
	g_venice.fwlog_enabled          = false;
	g_venice.panel_rst_mode         = VENICE_DISP_PANEL_RST_AUTO;
	g_venice.dcs_on_mode            = VENICE_DISP_DCS_ON_DEFAULT;
	g_venice.panel_rst_done         = false;
	g_venice.rst210_cfg_seen        = 0u;
	g_venice.te86_cfg0              = 0u;
	g_venice.te86_cfg1              = 0u;
	g_venice.te86_edg0              = 0u;
	g_venice.te86_edg1              = 0u;
	g_venice.dcs_1c_rc              = 0;
	g_venice.dcs_0e_rc              = 0;
	g_venice.dcs_0e_sent            = 0u;
	g_venice.dcs_0e_slow            = 0u;
	g_venice.dcs_on_us              = 0u;
	g_venice.enable_fwlog_dumped    = false;
	g_venice.trig0_fwlog_dumped     = false;
	g_venice.first_events_seen = false;
	g_venice.first_timeout_seen = false;
	g_venice.trig1_fwlog_dumped     = false;
	g_venice.trig2_fwlog_dumped     = false;
	g_venice.opt_autorefresh_clr    = false;
	g_venice.opt_slim_flip          = false;
	g_venice.opt_full_res_cfg       = false;
	g_venice.opt_bl_hfi             = false;
	g_venice.bl_mode                = VENICE_DISP_BL_MODE_DEFAULT;
	g_venice.opt_fb_clean           = false;
	g_venice.opt_hash_dedup         = false;
	g_venice.opt_idle_ctrl          = false;
	g_venice.idle_ctrl_mode         = VENICE_DISP_IDLE_CTRL_OFF;
	g_venice.custom_wd_te_fps       = 0u;
	g_venice.idle_timer_disabled    = false;
	g_venice.idle_ctrl_rc           = 0;
	g_venice.display_disable_us     = 0u;
	g_venice.mdp_core_clk_hz        = VENICE_DISP_MDP_CORE_CLK_HZ;
	g_venice.opt_detach_splash      = false;
	g_venice.opt_cmd_events         = false;
	g_venice.opt_wait_tx_done       = false;
	g_venice.opt_handoff            = false;
	g_venice.handoff_done           = false;
	g_venice.opt_min_gap_ms         = VENICE_DISP_MIN_GAP_MS_DEFAULT;
	g_venice.opt_live_keepalive     = false;
	g_venice.opt_keepalive_ms       = VENICE_DISP_KEEPALIVE_MS_DEFAULT;
	g_venice.keepalive_kick_cnt     = 0u;
	g_venice.last_commit_fb_pa      = 0u;
	g_venice.last_commit_w          = 0u;
	g_venice.last_commit_h          = 0u;
	g_venice.last_commit_stride     = 0u;
	g_venice.last_commit_done_us    = 0u;
	g_venice.ev_rx_cnt              = 0u;
	g_venice.mirror_sync_cnt        = 0u;
	g_venice.fast_trig_cnt          = 0u;
	g_venice.slow_trig_cnt          = 0u;
	g_venice.flip_modeset_valid     = false;
	g_venice.flip_w                 = 0u;
	g_venice.flip_h                 = 0u;
	g_venice.flip_dst_w             = 0u;
	g_venice.flip_dst_h             = 0u;
	g_venice.flip_stride            = 0u;
	g_venice.flip_layer_id          = 0u;
	g_venice.disable_mode           = VENICE_DISP_DISABLE_NONE;
	g_venice.caps_logged            = false;
	g_venice.opt_boot_logo          = false;
	g_venice.boot_logo_drawn        = false;
	g_venice.has_cont_splash_arg    = false;
	g_venice.cont_splash_val        = 0u;
	g_venice.opt_sde_smmu           = false;
	g_venice.opt_sde_s1             = false;
	g_venice.opt_sde_wbwa           = false;
	g_venice.sde_s1_eligible        = false;
	g_venice.has_layer_override     = false;
	g_venice.layer_override         = 0u;
	g_venice.bl_level               = g_venice.bl_preattach_level;
	{
		uint32_t pend = __atomic_load_n(&g_venice.bl_pending_preattach, __ATOMIC_ACQUIRE);
		if (pend > 0u) {
			g_venice.bl_preattach_level = venice_clamp_brightness(pend);
			g_venice.bl_level           = g_venice.bl_preattach_level;
		}
	}
	g_venice.bl_applied             = false;
	g_venice.bl_last_rc             = 0;
	g_venice.bl_last_sent_level     = 0u;
	g_venice.bl_last_sent_us        = 0u;
	g_venice.bl_send_cnt            = 0u;
	g_venice.bl_err_cnt             = 0u;
	g_venice.bl_skip_cnt            = 0u;
	g_venice.bl_runtime_log_cnt     = 0u;
	g_venice.opt_bl_off             = false;
	g_venice.opt_standby            = false;
	g_venice.opt_standby_pause_ka   = false;
	g_venice.panel_blanked          = false;
	g_venice.panel_dcs_off          = false;
	g_venice.last_setprop_rx_flags  = 0u;
	g_venice.last_setprop_rx_valid  = false;
	g_venice.fb_map_va              = NULL;
	g_venice.fb_map_pa              = 0u;
	g_venice.fb_map_size            = 0u;
	g_venice.display_enabled_by_us  = false;
	g_venice.client_id              = VENICE_HFI_CLIENT_ID_HLOS;
	__atomic_store_n(&g_venice.attached, false, __ATOMIC_RELEASE);
	g_venice.status.attached        = false;
	g_venice.keep_alive_boot        = false;
	g_venice.status.keep_alive_boot = false;
	g_venice.qup_audit_done         = false;
	__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
	return rc;
}

static int
venice_hfi_disp_attach_steps(uint64_t fb_pa, uint32_t w, uint32_t h,
                             uint32_t stride, uint32_t target_step)
{
	return venice_hfi_disp_attach_internal(fb_pa, w, h, stride, target_step, false);
}

int
venice_hfi_disp_probe_and_attach(uint64_t fb_pa, uint32_t w, uint32_t h, uint32_t stride)
{
	return venice_hfi_disp_attach_internal(fb_pa, w, h, stride, 5u, false);
}

int
venice_hfi_disp_set_brightness(uint32_t level)
{
	if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
		/*
		 * While attach holds busy==1 (!attached), latch pre-attach brightness atomically
		 * and return -ENODEV so backlight.c caches quietly instead of spamming rc=-16.
		 */
		if (!__atomic_load_n(&g_venice.attached, __ATOMIC_ACQUIRE) &&
		    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u &&
		    __atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE) == 0u) {
			if (level > 0u) {
				__atomic_store_n(&g_venice.bl_pending_preattach,
				    venice_clamp_brightness(level), __ATOMIC_RELEASE);
			}
			return -VENICE_ENODEV;
		}
		return -VENICE_EBUSY;
	}
	int rc = -VENICE_ENODEV;
	if (__atomic_load_n(&g_venice.attached, __ATOMIC_ACQUIRE) && g_venice.queues_created &&
	    g_venice.hfi_va != NULL && g_venice.ipcc_va != 0u) {
		uint32_t clamped = venice_clamp_brightness(level);
		if (clamped > 0u) {
			g_venice.bl_level = clamped;
		}
		g_venice.bl_preattach_level = 0u;
		__atomic_store_n(&g_venice.bl_pending_preattach, 0u, __ATOMIC_RELEASE);
		rc = venice_send_brightness_locked(clamped);
	} else if (level > 0u &&
	           __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u &&
	           __atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE) == 0u) {
		/* Cache early backlight level (e.g. boot 1340/1190) for c=1 commit instead of flashing default */
		uint32_t clamped = venice_clamp_brightness(level);
		g_venice.bl_level           = clamped;
		g_venice.bl_preattach_level = clamped;
		__atomic_store_n(&g_venice.bl_pending_preattach, clamped, __ATOMIC_RELEASE);
	}
	__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
	return rc;
}

int
venice_hfi_disp_set_power(uint32_t on)
{
	if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
		return -VENICE_EBUSY;
	}
	int rc = -VENICE_ENODEV;
	if (__atomic_load_n(&g_venice.attached, __ATOMIC_ACQUIRE) && g_venice.queues_created &&
	    g_venice.hfi_va != NULL && g_venice.ipcc_va != 0u &&
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) == 0u) {
		if (!g_venice.opt_bl_off && !g_venice.opt_standby) {
			rc = 0;
		} else if (on == 0u) {
			rc = venice_send_brightness_locked(0u);
		} else {
			uint32_t restore = (g_venice.bl_level > 0u)
			    ? venice_clamp_brightness(g_venice.bl_level)
			    : VENICE_DISP_BL_DEFAULT;
			g_venice.bl_level = restore;
			rc = venice_send_brightness_locked(restore);
			if (rc == 0 && g_venice.first_gram_committed && g_venice.last_commit_fb_pa != 0u) {
				uint32_t kflags = 0u;
				int crc = venice_submit_commit_once(g_venice.last_commit_fb_pa,
				    g_venice.last_commit_w, g_venice.last_commit_h,
				    g_venice.last_commit_stride,
				    g_venice.last_commit_dst_w, g_venice.last_commit_dst_h, &kflags);
				if (crc == 0) {
					venice_record_commit_telemetry_locked(g_venice.last_commit_fb_pa,
					    g_venice.last_commit_w, g_venice.last_commit_h,
					    g_venice.last_commit_stride,
					    g_venice.last_commit_dst_w, g_venice.last_commit_dst_h,
					    kflags, false, false);
				} else {
					rc = crc;
				}
			}
		}
	}
	__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
	return rc;
}

static int
venice_present_locked(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                      uint32_t row_bytes, uint32_t dst_w, uint32_t dst_h,
                      uint64_t cookie)
{
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		return -VENICE_EBUSY;
	}
	if (dst_w == 0u) {
		dst_w = src_w;
	}
	if (dst_h == 0u) {
		dst_h = src_h;
	}
	uint32_t frame_hash = 0u;
	venice_fb_sample_hash_and_clean(fb_phys, src_w, src_h, row_bytes, cookie, &frame_hash);

	uint32_t rx_flags = 0u;
	int rc = venice_commit_to_gram_locked(fb_phys, src_w, src_h, row_bytes, dst_w, dst_h, cookie, &rx_flags);

	g_venice.status.last_commit_rx_flags = rx_flags;
	g_venice.status.last_err = rc;
	if (g_venice.smmu.valid) {
		venice_smmu_snapshot_faults();
	}
	if (rc == 0) {
		bool first_commit = (g_venice.status.frames_presented == 0u);
		if (g_venice.opt_hash_dedup && cookie == 0u) {
			g_venice.last_gram_hash          = frame_hash;
			g_venice.last_gram_hash_valid    = true;
			g_venice.mirror_last_kicked_hash = frame_hash;
		}
		g_venice.status.frames_presented++;
		if (first_commit) {
			venice_dump_fwlog("commit1", 8u);
			if (g_venice.idle_ctrl_mode == VENICE_DISP_IDLE_CTRL_POST_C1 &&
			    !g_venice.idle_timer_disabled) {
				(void)venice_send_idle_timer_ctrl(VENICE_DISP_IDLE_TIMER_DISABLE);
			}
		}
		if (first_commit && g_venice.opt_dram_flip_test && !g_venice.dram_flip_tested) {
			g_venice.dram_flip_tested = true;
			size_t dram_sz = (size_t)VENICE_DISP_FB_BYTES_16K;
			size_t fb_need = (size_t)src_h * (size_t)row_bytes;
			if (fb_need > dram_sz) {
				dram_sz = (fb_need + (size_t)16383u) & ~(size_t)16383u;
			}
			uint64_t dram_pa = 0u;
			void *dram_va = venice_alloc_contig_hlos(dram_sz, &dram_pa);
			char dfbuf[224];
			if (dram_va == NULL || dram_pa == 0u) {
				if (dram_va != NULL) {
					venice_free_hlos(dram_va, dram_sz);
				}
				(void)snprintf(dfbuf, sizeof(dfbuf),
				    "VENICE-DISP-DRAMFLIP: alloc=0 pa=0x0 rc=-12 rx=0x0 trig_us=0 sde_cb=%u sde_sctlr=0x%x sde_fsr=0x%x sde_far=0x0 sgfsr=0x%x restore_rc=0\n",
				    g_venice.status.smmu_sde_cb_idx,
				    g_venice.status.smmu_sde_sctlr,
				    g_venice.status.smmu_sde_fsr,
				    g_venice.status.smmu_sgfsr);
				venice_log_str(dfbuf);
			} else {
				size_t src_bytes = 0u;
				const uint8_t *src_va = (cookie == 0u)
				    ? (const uint8_t *)venice_map_fb_cached(fb_phys, row_bytes, src_h, &src_bytes)
				    : NULL;
				if (src_va != NULL && src_bytes >= fb_need &&
				    (((uintptr_t)src_va & 7u) == 0u)) {
					const volatile uint64_t *s64 = (const volatile uint64_t *)(uintptr_t)src_va;
					volatile uint64_t *d64 = (volatile uint64_t *)(uintptr_t)dram_va;
					size_t n64 = fb_need / 8u;
					for (size_t i = 0u; i < n64; i++) {
						d64[i] = s64[i];
					}
				} else {
					volatile uint64_t *d64 = (volatile uint64_t *)(uintptr_t)dram_va;
					size_t n64 = fb_need / 8u;
					for (size_t i = 0u; i < n64; i++) {
						d64[i] = UINT64_C(0x0011223300112233);
					}
				}
				venice_cache_clean(dram_va, dram_sz);
				uint32_t dram_rx = 0u;
				uint32_t saved_commit_us = g_venice.commit_us;
				int dram_rc = venice_submit_commit_once(dram_pa, src_w, src_h, row_bytes, dst_w, dst_h, &dram_rx);
				uint32_t dram_trig_us = g_venice.commit_us;
				venice_smmu_snapshot_faults();
				uint32_t d_fsr = g_venice.status.smmu_sde_fsr;
				uint64_t d_far = g_venice.status.smmu_sde_far;
				uint32_t d_sgfsr = g_venice.status.smmu_sgfsr;
				uint32_t rst_rx = 0u;
				int rst_rc = venice_submit_commit_once(fb_phys, src_w, src_h, row_bytes, dst_w, dst_h, &rst_rx);
				g_venice.commit_us = saved_commit_us;
				venice_free_hlos(dram_va, dram_sz);
				(void)snprintf(dfbuf, sizeof(dfbuf),
				    "VENICE-DISP-DRAMFLIP: alloc=1 pa=0x%llx rc=%d rx=0x%x trig_us=%u sde_cb=%u sde_sctlr=0x%x sde_fsr=0x%x sde_far=0x%llx sgfsr=0x%x restore_rc=%d\n",
				    (unsigned long long)dram_pa, dram_rc, dram_rx, dram_trig_us,
				    g_venice.status.smmu_sde_cb_idx,
				    g_venice.status.smmu_sde_sctlr,
				    d_fsr, (unsigned long long)d_far, d_sgfsr, rst_rc);
				venice_log_str(dfbuf);
			}
		}
		if (first_commit && g_venice.opt_scale_test && !g_venice.scale_tested) {
			g_venice.scale_tested = true;
			const uint32_t tw = VENICE_DISP_SCALE_TEST_W;
			const uint32_t th = VENICE_DISP_SCALE_TEST_H;
			const uint32_t ts = VENICE_DISP_SCALE_TEST_STRIDE;
			size_t scale_raw = (size_t)th * (size_t)ts;
			size_t scale_sz = (scale_raw + (size_t)16383u) & ~(size_t)16383u;
			uint64_t scale_pa = 0u;
			void *scale_va = venice_alloc_contig_hlos(scale_sz, &scale_pa);
			char sbuf[256];
			if (scale_va == NULL || scale_pa == 0u) {
				if (scale_va != NULL) {
					venice_free_hlos(scale_va, scale_sz);
				}
				(void)snprintf(sbuf, sizeof(sbuf),
				    "VENICE-DISP-SCALETEST: alloc=0 pa=0x0 src=%ux%u(%u) dst=%ux%u rc=-12 rx=0x0 trig_us=0 sde_fsr=0x%x->0x%x sgfsr=0x%x restore_rc=0 scale_ok=0\n",
				    tw, th, ts, dst_w, dst_h,
				    g_venice.status.smmu_sde_fsr, g_venice.status.smmu_sde_fsr,
				    g_venice.status.smmu_sgfsr);
				venice_log_str(sbuf);
			} else {
				uint8_t *base = (uint8_t *)(uintptr_t)scale_va;
				for (uint32_t y = 0u; y < th; y++) {
					uint32_t px = ((y & 64u) != 0u) ? 0x00103060u : 0x000090c0u;
					uint64_t pair = ((uint64_t)px << 32) | (uint64_t)px;
					uint8_t *row = base + (size_t)y * (size_t)ts;
					if (((uintptr_t)row & 7u) == 0u) {
						volatile uint64_t *r64 = (volatile uint64_t *)(uintptr_t)row;
						uint32_t n64 = ts / 8u;
						for (uint32_t x = 0u; x < n64; x++) {
							r64[x] = pair;
						}
					}
				}
				venice_cache_clean(scale_va, scale_sz);
				venice_smmu_snapshot_faults();
				uint32_t pre_fsr = g_venice.status.smmu_sde_fsr;
				uint32_t scale_rx = 0u;
				uint32_t saved_commit_us = g_venice.commit_us;
				int scale_rc = venice_submit_commit_once(scale_pa, tw, th, ts, dst_w, dst_h, &scale_rx);
				uint32_t scale_trig_us = g_venice.commit_us;
				venice_smmu_snapshot_faults();
				uint32_t post_fsr = g_venice.status.smmu_sde_fsr;
				uint32_t post_sgfsr = g_venice.status.smmu_sgfsr;
				uint32_t rst_rx = 0u;
				int rst_rc = venice_submit_commit_once(fb_phys, src_w, src_h, row_bytes, dst_w, dst_h, &rst_rx);
				g_venice.commit_us = saved_commit_us;
				venice_free_hlos(scale_va, scale_sz);
				bool ok = (scale_rc == 0 && post_sgfsr == 0u && post_fsr == pre_fsr);
				g_venice.vig_scale_ok = ok;
				if (!ok) {
					g_venice.vig_scale_failed = true;
				}
				(void)snprintf(sbuf, sizeof(sbuf),
				    "VENICE-DISP-SCALETEST: alloc=1 pa=0x%llx src=%ux%u(%u) dst=%ux%u rc=%d rx=0x%x trig_us=%u sde_fsr=0x%x->0x%x sgfsr=0x%x restore_rc=%d scale_ok=%u\n",
				    (unsigned long long)scale_pa, tw, th, ts, dst_w, dst_h,
				    scale_rc, scale_rx, scale_trig_us,
				    pre_fsr, post_fsr, post_sgfsr, rst_rc, ok ? 1u : 0u);
				venice_log_str(sbuf);
			}
		}
	} else {
		g_venice.status.fail_stage = 6u;
		g_venice.status.present_errors++;
	}
	return rc;
}

static int
venice_boot_attach_with_fb(uint64_t fb_pa, uint32_t width, uint32_t height, uint32_t stride)
{
	if (g_venice.attached) {
		g_venice.status.boot_attached   = true;
		g_venice.status.boot_attach_rc  = 0;
		g_venice.keep_alive_boot        = true;
		g_venice.status.keep_alive_boot = true;
		return 0;
	}
	int rc = venice_hfi_disp_attach_internal(fb_pa, width, height, stride, 5u, true);
	g_venice.status.boot_attached   = true;
	g_venice.status.boot_attach_rc  = rc;
	g_venice.keep_alive_boot        = (rc == 0);
	g_venice.status.keep_alive_boot = (rc == 0);

	if (rc == 0 && g_venice.opt_boot_logo && !g_venice.in_present_lazy_attach &&
	    g_venice.status.frames_presented == 0u) {
		if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) == 0u) {
			if (!g_venice.boot_logo_drawn) {
				size_t fb_bytes = 0u;
				void *fb_va = venice_map_fb_cached(g_venice.fb_pa,
				    g_venice.fb_stride, g_venice.fb_h, &fb_bytes);
				if (fb_va != NULL && fb_bytes > 0u) {
					venice_draw_boot_logo(fb_va, g_venice.fb_w, g_venice.fb_h,
					    g_venice.fb_stride);
					g_venice.boot_logo_drawn = true;
				}
			}
			if (g_venice.boot_logo_drawn) {
				(void)venice_present_locked(g_venice.fb_pa,
				    g_venice.fb_w, g_venice.fb_h, g_venice.fb_stride,
				    g_venice.fb_w, g_venice.fb_h, 0u);
			}
			venice_release_busy_with_pending();
		}
	}
	return rc;
}

int
venice_hfi_disp_boot_attach(void)
{
	return venice_boot_attach_with_fb(VENICE_PHYS_DEFAULT_FB,
	    VENICE_DISP_PANEL_W, VENICE_DISP_PANEL_H, VENICE_DISP_STRIDE);
}

int
hakios_display_hfi_flip_ready(void)
{
	uint32_t live = venice_disp_desktop_u32("venice_disp_live", 1u);
	if (live == 0u) {
		return 0;
	}
	uint32_t gmode = VENICE_DISP_GRAM_MODE_AUTO;
	(void)venice_get_boot_arg_u32("venice_disp_gram_mode", &gmode);
	if (gmode == VENICE_DISP_GRAM_MODE_MIRROR) {
		return 0;
	}
	if (g_venice.attached && g_venice.gram_mode == VENICE_DISP_GRAM_MODE_MIRROR) {
		return 0;
	}
	return 1;
}

int
hakios_display_hfi_scale_ready(void)
{
	if (g_venice.vig_scale_failed) {
		return 0;
	}
	if (g_venice.vig_scale_ok) {
		return 1;
	}
	if (g_venice.opt_hfi_scanout ||
	    venice_disp_desktop_u32("venice_hfi_scanout", 1u) != 0u) {
		return 1;
	}
	return 0;
}

static void venice_request_mfb(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint64_t, bool, bool);

/* Exactly one delayed first submit. No borrowed zero-cookie surface may
 * escape the caller. Nonzero cookies pin MFB's registered in-flight slot
 * until retirement or flipQuiesce, which unregisters and joins us first. */
static struct {
	uint64_t fb, cookie, since;
	uint32_t w, h, stride, dw, dh;
	bool armed, running;
#ifndef VENICE_HFI_HOST_TEST
	thread_call_t call;
	uint32_t joiners;
#endif
} cold_frame;

static void cold_tick(void);
static void
cold_lock(void)
{
	while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE)) {}
}
static void
cold_unlock(void)
{
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
}

#ifndef VENICE_HFI_HOST_TEST
static void
cold_xnu_cb(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	cold_tick();
}
#else
void venice_cold_tick_for_test(void) { cold_tick(); }
#endif

/* Current worker runs to completion without holding the latch. A pending
 * dispatch is cancelled under it. Never block with the latch or busy held. */
static void
cold_join(bool unregister)
{
	cold_lock();
	if (cold_frame.armed) {
		cold_frame.armed = false;
		/* A live callback is retired by the ordinary quiesce path.
		 * Otherwise MFB reclaims its own slots after this function. */
		if (unregister) {
			g_venice.waiting_first = false;
			g_venice.waiting_cookie = 0u;
		}
	}
#ifndef VENICE_HFI_HOST_TEST
	thread_call_t call = cold_frame.call;
	/* The legacy panic path parks secondary CPUs and masks interrupts.
	 * It cannot block in thread_call_cancel_wait. CLOSED prevents
	 * rearming. Normal shutdown joins and frees with IRQs enabled. */
	if (call && !ml_get_interrupts_enabled()) { cold_unlock(); return; }
	if (call) cold_frame.joiners++;
	cold_unlock();
	if (call) {
		(void)thread_call_cancel_wait(call);
		cold_lock();
		bool last = --cold_frame.joiners == 0u;
		if (last) cold_frame.call = NULL;
		cold_unlock();
		if (last) (void)thread_call_free(call);
	}
#else
	cold_unlock();
#endif
}

/* Called under the slot lock. The worker first acquires this same lock,
 * so no signal can be queued after unregister has closed the slot. */
static void
cold_schedule_locked(void)
{
#ifndef VENICE_HFI_HOST_TEST
	uint64_t deadline = 0u;
	clock_interval_to_deadline(2000u, (uint32_t)NSEC_PER_USEC, &deadline);
	(void)thread_call_enter_delayed(cold_frame.call, deadline);
#endif
}

static bool
cold_arm(uint64_t fb, uint32_t w, uint32_t h, uint32_t stride,
         uint32_t dw, uint32_t dh, uint64_t cookie)
{
	if (!cookie && !(fb == VENICE_PHYS_DEFAULT_FB && w == VENICE_DISP_PANEL_W &&
	    h == VENICE_DISP_PANEL_H && stride == VENICE_DISP_STRIDE && dw == w && dh == h)) return false;
	if (!cookie) {
		uint64_t a, b;
		uint32_t x, y, s, d, x2, y2, s2, d2;
		venice_query_boot_video(&a,&x,&y,&s,&d,&b,&x2,&y2,&s2,&d2);
		if (a != fb || b != fb || x != w || y != h || s != stride ||
		    x2 != w || y2 != h || s2 != stride) return false;
	}
#ifndef VENICE_HFI_HOST_TEST
	/* Allocation may sleep. It cannot be done with the latch held. */
	if (!ml_get_interrupts_enabled()) return false;
	thread_call_t temp = thread_call_allocate_with_options(cold_xnu_cb, NULL,
	    THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
#endif
	cold_lock();
	bool ok = g_venice.waiting_first && g_venice.waiting_cookie == cookie &&
	    (!cookie || (g_venice.retire_cb && g_venice.retire_ctx)) &&
	    !cold_frame.armed && !cold_frame.running &&
	    !__atomic_load_n(&g_venice.attached, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE) &&
	    !(venice_hfi_adsp_rx_handoff(VBOOT_READ) & (VBOOT_CLOSED | VBOOT_STOPPED));
#ifndef VENICE_HFI_HOST_TEST
	if (cold_frame.joiners) ok = false;
	if (ok && !cold_frame.call) {
		cold_frame.call = temp;
		temp = NULL;
		if (!cold_frame.call) ok = false;
	}
#endif
	if (ok) {
		cold_frame.fb = fb; cold_frame.w = w; cold_frame.h = h;
		cold_frame.stride = stride; cold_frame.dw = dw; cold_frame.dh = dh;
		cold_frame.cookie = cookie; cold_frame.since = venice_now_us();
		cold_frame.armed = true;
		cold_schedule_locked();
	}
	cold_unlock();
#ifndef VENICE_HFI_HOST_TEST
	if (temp) (void)thread_call_free(temp);
#endif
	return ok;
}

static void
cold_tick(void)
{
	cold_lock();
	if (!cold_frame.armed || cold_frame.running) { cold_unlock(); return; }
	uint32_t phase = venice_hfi_adsp_rx_handoff(VBOOT_READ);
	bool owner = g_venice.waiting_first && g_venice.waiting_cookie == cold_frame.cookie;
	bool cancel = !owner || (phase & (VBOOT_STOPPED | VBOOT_CLOSED)) ||
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE);
	uint64_t age = venice_now_us() - cold_frame.since;
	if (!cancel && (phase & VBOOT_AUDIO) && age < 7000000u) {
		cold_schedule_locked();
		cold_unlock();
		return;
	}
	cancel = cancel || (phase & VBOOT_AUDIO);
	cold_frame.armed = false;
	cold_frame.running = true;
	if (owner) {
		g_venice.waiting_first = false;
		g_venice.waiting_cookie = 0u;
	}
	cold_unlock();
	if (!cancel) {
		venice_request_mfb(cold_frame.fb, cold_frame.w, cold_frame.h, cold_frame.stride,
		    cold_frame.dw, cold_frame.dh, cold_frame.cookie, false, true);
	} else if (owner && cold_frame.cookie) {
		venice_fire_retire_cb(cold_frame.cookie, g_venice.active_cookie, -VENICE_EBUSY);
	}
	char line[100];
	(void)snprintf(line, sizeof(line), "VENICE-DISP-RESUME: age_us=%llu cancel=%u phase=%u\n",
	    (unsigned long long)age, cancel ? 1u : 0u, phase);
	venice_log_str(line);
	cold_lock();
	cold_frame.running = false;
	cold_unlock();
}

/* The registered MFB has already published its boot buffer and released
 * fFlipLock. Validate the PE boot descriptor against the current console,
 * and both against this board's reserved FB; never guess an address. */
static void
venice_prime_mfb(void)
{
	uint32_t allow = 0u;
	if (!venice_get_boot_arg_u32("venice_disp_prime", &allow) || allow != 1u ||
	    venice_disp_desktop_u32("venice_disp_live", 1u) != 1u ||
	    venice_hfi_adsp_rx_handoff(VBOOT_READ) != VBOOT_OFFERED ||
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&g_venice.attached, __ATOMIC_ACQUIRE)) return;
	uint64_t a, b;
	uint32_t w, h, s, d, w2, h2, s2, d2;
	venice_query_boot_video(&a,&w,&h,&s,&d,&b,&w2,&h2,&s2,&d2);
	bool boot = a == VENICE_PHYS_DEFAULT_FB && w == VENICE_DISP_PANEL_W &&
	    h == VENICE_DISP_PANEL_H && s == VENICE_DISP_STRIDE;
	bool console = b == VENICE_PHYS_DEFAULT_FB && w2 == VENICE_DISP_PANEL_W &&
	    h2 == VENICE_DISP_PANEL_H && s2 == VENICE_DISP_STRIDE;
	char line[96];
	(void)snprintf(line, sizeof(line), "VENICE-DISP-PRIME: boot=%u console=%u\n",
	    boot ? 1u : 0u, console ? 1u : 0u);
	venice_log_str(line);
	if (boot && console) venice_request_mfb(a,w,h,s,w,h,0u,true,false);
}

void
hakios_display_set_retire_cb(venice_disp_retire_cb_t cb, void *ctx)
{
	while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
	}
	/* Publish the reader before the register call returns to MFB. No work is
	 * scheduled, and the callback lock is never held across a wait. */
	if (cb == NULL) {
		(void)venice_hfi_adsp_rx_handoff(VBOOT_UNREGISTER);
	} else if (!__atomic_load_n(&g_venice.attached, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE)) {
		(void)venice_hfi_adsp_rx_handoff(VBOOT_REGISTER);
	}
	g_venice.retire_cb  = cb;
	g_venice.retire_ctx = ctx;
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
	if (cb == NULL) cold_join(true);
	else if (ctx != NULL) venice_prime_mfb();
}

/* No caller-side wait beyond 400 ms. If GLINK still owns RX,
 * only a pinned or resident frame can continue via the cold work item. */
static bool
venice_first_present_window(bool zero_cookie, bool prime, bool *late)
{
	uint64_t start = venice_now_us();
	uint32_t first = venice_hfi_adsp_rx_handoff(VBOOT_PRESENT);
	uint32_t last = first;
	if (prime && (first & VBOOT_AUDIO)) return false;
	bool timeout = false;
	while ((last & VBOOT_AUDIO) && !(last & (VBOOT_CLOSED | VBOOT_DISPLAY | VBOOT_STOPPED))) {
		if (venice_now_us() - start >= 400000u) {
			last = venice_hfi_adsp_rx_handoff(VBOOT_PRESENT_EXPIRE);
			timeout = (last & VBOOT_AUDIO) != 0u;
			break;
		}
		venice_te_sleep_1ms();
		last = venice_hfi_adsp_rx_handoff(VBOOT_PRESENT);
	}
	bool claimed = !(last & (VBOOT_CLOSED | VBOOT_DISPLAY | VBOOT_AUDIO | VBOOT_STOPPED));
	*late = timeout && !(last & (VBOOT_CLOSED | VBOOT_DISPLAY | VBOOT_STOPPED));
	bool cancel = !claimed ||
	    __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE);
	if (cancel && claimed) (void)venice_hfi_adsp_rx_handoff(VBOOT_PRESENT_DONE);
	char log[144];
	(void)snprintf(log, sizeof(log),
	    "VENICE-DISP-HANDOFF: pre=%u last=%u wait_us=%u timeout=%u cancel=%u zero=%u\n",
	    first, last, venice_clamp_us(start, venice_now_us()), timeout ? 1u : 0u,
	    cancel ? 1u : 0u, zero_cookie ? 1u : 0u);
	venice_log_str(log);
	return !cancel;
}

static void venice_qup_smmu_audit_run(uint32_t mode);

static void
venice_request_mfb(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                          uint32_t src_stride, uint32_t dst_w, uint32_t dst_h,
                          uint64_t cookie, bool prime, bool resume)
{
	if (fb_phys == 0u || fb_phys > VENICE_DISP_PA_MAX_48 ||
	    src_w == 0u || src_h == 0u || src_stride < src_w * 4u) {
		if (cookie != 0u) {
			venice_fire_retire_cb(cookie, g_venice.active_cookie, -VENICE_EINVAL);
		}
		return;
	}
	if (dst_w == 0u) {
		dst_w = src_w;
	}
	if (dst_h == 0u) {
		dst_h = src_h;
	}
	if (__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u ||
	    __atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE) != 0u) {
		if (cookie != 0u) {
			venice_fire_retire_cb(cookie, g_venice.active_cookie, -VENICE_EBUSY);
		}
		return;
	}

	uint32_t max_attempts = VENICE_DISP_ATTACH_RETRIES_DEFAULT;
	{
		uint32_t ma = 0u;
		if (venice_get_boot_arg_u32("venice_disp_attach_retries", &ma)) {
			if (ma < 1u) {
				ma = 1u;
			} else if (ma > VENICE_DISP_ATTACH_RETRIES_MAX) {
				ma = VENICE_DISP_ATTACH_RETRIES_MAX;
			}
			max_attempts = ma;
		}
	}
	if (!__atomic_load_n(&g_venice.attached, __ATOMIC_ACQUIRE) &&
	    g_venice.boot_attach_attempts < max_attempts) {
		uint32_t ba = 0u;
		bool want_auto = (venice_get_boot_arg_u32("venice_disp_boot_attach", &ba) && ba == 1u) ||
		                 (venice_disp_desktop_u32("venice_disp_live", 1u) == 1u);
		uint64_t now_us = venice_now_us();
		uint32_t shift = (g_venice.boot_attach_attempts > 0u) ? (g_venice.boot_attach_attempts - 1u) : 0u;
		if (shift > 3u) {
			shift = 3u;
		}
		uint64_t backoff_us = UINT64_C(500000) << shift;
		bool retry_ok = (g_venice.last_attach_fail_us == 0u) ||
		                (now_us >= g_venice.last_attach_fail_us &&
		                 (now_us - g_venice.last_attach_fail_us) >= backoff_us);
		if (prime && g_venice.boot_attach_attempts != 0u) return;
		if (want_auto && retry_ok) {
			/* A failed first attach can race the same GLINK start on retry. */
			{
				/* A zero-cookie boot-FB present is a real first frame. Claim
				 * with a separate flag so 0 is never a slot sentinel. Both
				 * publish and quiesce consume use the existing latch lock. */
				while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE)) {}
				bool claimed = !g_venice.waiting_first && (!cold_frame.running || resume) &&
				    !__atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) &&
				    !__atomic_load_n(&g_venice.quiesced, __ATOMIC_ACQUIRE);
				if (claimed) {
					g_venice.waiting_cookie = cookie;
					g_venice.waiting_first = true;
				}
				__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
				if (!claimed) {
					if (cookie) venice_fire_retire_cb(cookie, g_venice.active_cookie, -VENICE_EBUSY);
					return;
				}
				bool late = false;
				bool ready = venice_first_present_window(cookie == 0u, prime, &late);
				if (!ready && late && !prime && !resume &&
				    cold_arm(fb_phys, src_w, src_h, src_stride, dst_w, dst_h, cookie)) return;
				while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE)) {}
				bool owner = g_venice.waiting_first && g_venice.waiting_cookie == cookie;
				if (owner) {
					g_venice.waiting_first = false;
					g_venice.waiting_cookie = 0u;
				}
				__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
				if (!ready || !owner) {
					if (ready) (void)venice_hfi_adsp_rx_handoff(VBOOT_PRESENT_DONE);
					if (owner && cookie) venice_fire_retire_cb(cookie, g_venice.active_cookie, -VENICE_EBUSY);
					return;
				}
			}
			g_venice.boot_attach_tried = true;
			g_venice.boot_attach_attempts++;
			uint32_t attempt = g_venice.boot_attach_attempts;
			g_venice.in_present_lazy_attach = true;
			int arc = venice_boot_attach_with_fb(fb_phys, dst_w, dst_h, dst_w * 4u);
			g_venice.in_present_lazy_attach = false;
			(void)venice_hfi_adsp_rx_handoff(VBOOT_PRESENT_DONE);
			char *abuf = g_venice.attach_log;
			const size_t abuf_sz = sizeof(g_venice.attach_log);
			if (arc != 0) {
				g_venice.last_attach_fail_us = venice_now_us();
				(void)snprintf(abuf, abuf_sz,
				    "VENICE-DISP-ATTACH-FAIL: try=%u rc=%d stage=%u ipcc=0x%x raw=0x%x oth=0x%x/%u pdup=%u xkicks=%u swi=(0x%x,0x%x,0x%x,0x%x,0x%x) smr=%u cb=%u sgfsr=0x%x cbfsr=0x%x far=0x%llx pwr_us=%u xfer_us=%u dev_us=%u\n",
				    attempt, arc, g_venice.status.fail_stage,
				    g_venice.status.ipcc_recv_last,
				    g_venice.last_ipcc_raw,
				    g_venice.last_ipcc_other, g_venice.ipcc_other_cnt,
				    g_venice.ipcc_pwr_dup_cnt, g_venice.last_xfer_kicks,
				    g_venice.swi_fail_power, g_venice.swi_fail_setup,
				    g_venice.swi_fail_iova_lo, g_venice.swi_fail_collapse,
				    g_venice.swi_fail_status,
				    g_venice.status.smmu_smr_idx, g_venice.status.smmu_cb_idx,
				    g_venice.status.smmu_sgfsr, g_venice.status.smmu_cb_fsr,
				    (unsigned long long)g_venice.status.smmu_cb_far,
				    g_venice.status.pwr_on_us, g_venice.status.xfer_ack_us,
				    g_venice.status.dev_init_us);
			} else {
				g_venice.last_attach_fail_us = 0u;
				(void)snprintf(abuf, abuf_sz,
				    "VENICE-DISP-ATTACH-OK: try=%u pwr_us=%u xfer_us=%u dev_us=%u disp=%u layer=0x%x xkicks=%u\n",
				    attempt, g_venice.status.pwr_on_us, g_venice.status.xfer_ack_us,
				    g_venice.status.dev_init_us, g_venice.status.display_id,
				    g_venice.status.layer_id, g_venice.last_xfer_kicks);
			}
			venice_log_str(abuf);
			if ((arc == 0 || g_venice.status.fail_stage >= 4u) && g_venice.xproof.valid &&
			    arc != -VENICE_EBUSY) {
				const __typeof__(g_venice.xproof) *x = &g_venice.xproof;
				(void)snprintf(abuf, abuf_sz,
				    "VENICE-DISP-RX4: try=%u pk=%u xk=%u xlast=0x%x raw=0x%x other=0x%x n=%u dup=%u pre=%u/%u settle=%u/%u rx=%u/%u a5=%u a6=%u\n",
				    attempt, x->pk, x->xk, x->xlast, x->raw, x->other, x->other_n,
				    x->pdup, x->pre & 255u, x->pre >> 8u, x->settle & 255u,
				    x->settle >> 8u, x->phase0, x->phase4, x->a5, x->a6);
				venice_log_str(abuf);
			}
			if (arc == 0) {
				uint32_t qup_arg = 0u;
				if (venice_get_boot_arg_u32("venice_qup_smmu_audit", &qup_arg) && qup_arg > 0u) {
					venice_qup_smmu_audit_run(qup_arg);
				}
			}
		}
	}

	if (prime) return; /* Do not submit, retire, or retain a frame during registration. */

	if (!g_venice.attached || __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		if (cookie != 0u) {
			venice_fire_retire_cb(cookie, g_venice.active_cookie, -VENICE_ENODEV);
		}
		return;
	}

	if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
		venice_latch_pending_present(fb_phys, src_w, src_h, src_stride, dst_w, dst_h, cookie, true);
		if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_SEQ_CST) != 0u) {
			if (g_venice.opt_async && g_venice.first_gram_committed) {
				g_venice.status.frames_presented++;
			}
			return;
		}
		if (!g_venice.attached || __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
			uint64_t pck = 0u, act = 0u;
			while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
			}
			pck = g_venice.pending_present_cookie;
			act = g_venice.active_cookie;
			g_venice.pending_present_cookie = 0u;
			__atomic_store_n(&g_venice.pending_present, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
			__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
			if (pck != 0u) {
				venice_fire_retire_cb(pck, act, -VENICE_EBUSY);
			}
			return;
		}
		if (g_venice.opt_async && g_venice.first_gram_committed) {
			g_venice.status.frames_presented++;
		}
		venice_release_busy_with_pending();
		return;
	}

	if (!g_venice.attached || __atomic_load_n(&g_venice.quiescing, __ATOMIC_ACQUIRE) != 0u) {
		__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
		if (cookie != 0u) {
			venice_fire_retire_cb(cookie, g_venice.active_cookie, -VENICE_EBUSY);
		}
		return;
	}

	if (!g_venice.first_gram_committed || !g_venice.opt_async) {
		(void)venice_present_locked(fb_phys, src_w, src_h, src_stride, dst_w, dst_h, cookie);
		venice_release_busy_with_pending();
		return;
	}

	uint32_t gen0       = __atomic_load_n(&g_venice.pending_latch_gen, __ATOMIC_ACQUIRE);
	uint32_t frame_hash = 0u;
	venice_fb_sample_hash_and_clean(fb_phys, src_w, src_h, src_stride, cookie, &frame_hash);
	bool has_pending = (__atomic_load_n(&g_venice.pending_present, __ATOMIC_ACQUIRE) != 0u) ||
	                   (__atomic_load_n(&g_venice.pending_latch_gen, __ATOMIC_ACQUIRE) != gen0);
	if (g_venice.opt_hash_dedup && cookie == 0u && !has_pending &&
	    g_venice.last_gram_hash_valid && frame_hash == g_venice.last_gram_hash) {
		g_venice.async_skip_dup_count++;
		g_venice.mirror_kick_skip_count++;
		g_venice.status.frames_presented++;
		g_venice.last_commit_rc  = 0;
		g_venice.status.last_err = 0;
		venice_release_busy_with_pending();
		return;
	}

	venice_latch_pending_present_if_gen(fb_phys, src_w, src_h, src_stride, dst_w, dst_h, cookie, gen0);
	g_venice.status.frames_presented++;
	g_venice.mirror_kick_pending = true;
	g_venice.mirror_defer_sched_count++;
	g_venice.async_sched_count++;
	venice_defer_schedule(venice_defer_gap_delay_us());
	__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_SEQ_CST);
}

void
hakios_display_present_ex(uint64_t fb_phys, uint32_t src_w, uint32_t src_h,
                          uint32_t src_stride, uint32_t dst_w, uint32_t dst_h,
                          uint64_t cookie)
{
	venice_request_mfb(fb_phys, src_w, src_h, src_stride, dst_w, dst_h, cookie, false, false);
}

void
hakios_display_present(uint64_t fb_phys, uint32_t width, uint32_t height, uint32_t row_bytes)
{
	hakios_display_present_ex(fb_phys, width, height, row_bytes, width, height, 0u);
}

static void
venice_selftest_fb_snap(const void *fb_va, uint64_t fb_pa, uint32_t width,
                        uint32_t height, uint32_t stride, uint64_t beat,
                        uint32_t swaps, uint32_t fb_hash, bool *out_emitted,
                        uint32_t *out_seq)
{
	if (out_emitted != NULL) {
		*out_emitted = false;
	}
	if (out_seq != NULL) {
		*out_seq = 0u;
	}
	if (fb_va == NULL || width == 0u || height == 0u) {
		return;
	}
	uint32_t mode = 0u, w = 0u, h = 0u, max_n = 0u, every = 0u;
	bool hm = venice_get_boot_arg_u32("fb_snap", &mode);
	bool hw = venice_get_boot_arg_u32("fb_snap_w", &w);
	bool hh = venice_get_boot_arg_u32("fb_snap_h", &h);
	bool hx = venice_get_boot_arg_u32("fb_snap_max", &max_n);
	bool he = venice_get_boot_arg_u32("fb_snap_every", &every);
	fb_snap_cfg_t cfg = fb_snap_resolve_cfg(hm, mode, hw, w, hh, h, hx, max_n, he, every);
	if (cfg.mode == FB_SNAP_MODE_OFF) {
		return;
	}
	fb_snap_summary_t sum;
	venice_ram_zero(&sum, sizeof(sum));
	bool em = fb_snap_emit(&cfg, &g_venice.fb_snap_state, (uintptr_t)fb_va, fb_pa,
	    width, height, stride, 32u, beat, swaps, fb_hash, false,
	    venice_log_str, &sum);
	if (out_emitted != NULL) {
		*out_emitted = em;
	}
	if (out_seq != NULL) {
		*out_seq = em ? g_venice.fb_snap_state.seq : 0u;
	}
}

void
venice_hfi_disp_quiesce(void)
{
	__atomic_store_n(&g_venice.quiescing, 1u, __ATOMIC_RELEASE);
	(void)venice_hfi_adsp_rx_handoff(VBOOT_UNREGISTER);
	cold_join(false);
	uint64_t spin_t0 = venice_now_us();
	for (;;) {
		if (__atomic_exchange_n(&g_venice.busy, 1u, __ATOMIC_ACQUIRE) == 0u) {
			break;
		}
		if ((venice_now_us() - spin_t0) >= VENICE_DISP_QUIESCE_WAIT_US) {
			return;
		}
		venice_udelay(50u);
	}

	uint64_t q_pending_cookie = 0u;
	uint64_t q_active_cookie  = 0u;
	venice_disp_retire_cb_t q_cb = NULL;
	void *q_ctx = NULL;
	while (__atomic_exchange_n(&g_venice.present_latch_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
	}
	uint64_t q_waiting_cookie = g_venice.waiting_first ? g_venice.waiting_cookie : 0u;
	g_venice.waiting_first = false;
	g_venice.waiting_cookie = 0u;
	q_pending_cookie = g_venice.pending_present_cookie;
	q_active_cookie  = g_venice.active_cookie;
	q_cb             = g_venice.retire_cb;
	q_ctx            = g_venice.retire_ctx;
	g_venice.pending_present_cookie = 0u;
	g_venice.retire_cb              = NULL;
	g_venice.retire_ctx             = NULL;
	__atomic_store_n(&g_venice.pending_present, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
	g_venice.mirror_kick_pending = false;
	venice_defer_teardown();
	venice_keepalive_teardown();
	if (q_cb != NULL && q_waiting_cookie != 0u) {
		q_cb(q_waiting_cookie, q_active_cookie, -VENICE_EBUSY, q_ctx);
	}
	if (q_cb != NULL && q_pending_cookie != 0u) {
		q_cb(q_pending_cookie, q_active_cookie, -VENICE_EBUSY, q_ctx);
	}

	bool emit_caps = g_venice.attached || g_venice.queues_created ||
	                 g_venice.dcp_powered || g_venice.smmu.valid ||
	                 g_venice.status.boot_attached ||
	                 (g_venice.status.frames_presented > 0u);

	/* 1. Restore panel power/brightness, idle timer, flush live fwlog & disable tracing BEFORE DEVICE_DEINIT / SMMU teardown */
	if (g_venice.queues_created && g_venice.hfi_va != NULL && g_venice.ipcc_va != 0u) {
		if (g_venice.panel_dcs_off || g_venice.panel_blanked) {
			uint32_t restore = (g_venice.bl_level > 0u)
			    ? venice_clamp_brightness(g_venice.bl_level)
			    : VENICE_DISP_BL_DEFAULT;
			(void)venice_send_brightness_locked(restore);
		}
		if (g_venice.idle_timer_disabled) {
			(void)venice_send_idle_timer_ctrl(VENICE_DISP_IDLE_TIMER_ENABLE);
		}
		if (g_venice.display_enabled_by_us) {
			if (g_venice.disable_mode != VENICE_DISP_DISABLE_NONE &&
			    g_venice.did_set_mode && g_venice.smmu_va != 0u) {
				venice_smmu_snapshot_faults();
			}
			(void)venice_send_display_disable();
			g_venice.display_enabled_by_us = false;
		}
		if (g_venice.has_cont_splash_arg && g_venice.cont_splash_val != 0u) {
			(void)venice_send_cont_splash_sts(g_venice.cont_splash_val);
		}
		venice_dump_fwlog("quiesce", 24u);
		venice_send_fwlog_disable();
		uint64_t dt0 = venice_now_us();
		int d_rc = venice_send_device_deinit();
		g_venice.status.deinit_us = venice_clamp_us(dt0, venice_now_us());
		g_venice.status.sent_device_deinit = true;
		g_venice.status.device_deinit_rc   = d_rc;
		g_venice.queues_created = false;
	}

	/* 2. Power off DCP HFI cleanly BEFORE tearing down SMMU */
	bool off_waited = false;
	int off_rc = 0;
	/* Per invocation, so an old POWER word cannot masquerade as an ACK.
	 * RX_PHASE and RX_DCP* are existing counters in v66 RAM, not MMIO. */
	uint32_t off_last = VENICE_IPCC_RECV_EMPTY, off_raw = VENICE_IPCC_RECV_EMPTY;
	uint32_t off_other = 0u, off_n = 0u, off_drain = 0u, off_drain_valid = 0u;
	uint32_t off_rx0 = 0u, off_rx1 = 0u, off_a5 = 0u, off_a6 = 0u;
	if (g_venice.dcp_powered && g_venice.swi_va != 0u && g_venice.ipcc_va != 0u) {
		off_rx0 = venice_hfi_adsp_rx_handoff(VBOOT_RX_PHASE);
		off_a5 = venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP5);
		off_a6 = venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP6);
		uint32_t other_before = g_venice.ipcc_other_cnt;
		uint64_t pt0 = venice_now_us();
		swi_wr(VENICE_SWI_REG_POWER_CTRL, g_venice.swi_orig_power | VENICE_SWI_POWER_OFF_BIT);
		uint32_t obs_qoff = venice_ipcc_obs_snapshot(VENICE_IPCC_WORD_DCP_POWER);
		ipcc_wr(VENICE_IPCC_REG_SEND, VENICE_IPCC_WORD_DCP_POWER);
		off_rc = ipcc_wait_observed_fwd(VENICE_IPCC_WORD_DCP_POWER, 30000u, false, &off_last, true, obs_qoff);
		g_venice.status.pwr_off_us = venice_clamp_us(pt0, venice_now_us());
		off_waited = true;
		/* Freeze before the original drain. Unsigned subtraction handles
		 * wrap. Counters describe observations, not unique IRQs or clears. */
		off_raw = g_venice.last_ipcc_raw;
		off_n = g_venice.ipcc_other_cnt - other_before;
		if (off_n != 0u) off_other = g_venice.last_ipcc_other;
		off_rx1 = venice_hfi_adsp_rx_handoff(VBOOT_RX_PHASE);
		off_a5 = venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP5) - off_a5;
		off_a6 = venice_hfi_adsp_rx_handoff(VBOOT_RX_DCP6) - off_a6;
		g_venice.dcp_powered = false;
	}

	/* 3. Disable our IPCC DCP signal enables & clear any pending signals */
	if (g_venice.ipcc_enabled && g_venice.ipcc_va != 0u) {
		off_drain = ipcc_drain_dcp_signals();
		off_drain_valid = 1u;
		ipcc_wr(VENICE_IPCC_REG_DISABLE, VENICE_IPCC_WORD_DCP_POWER);
		ipcc_wr(VENICE_IPCC_REG_DISABLE, VENICE_IPCC_WORD_DCP_XFER);
		g_venice.ipcc_enabled = false;
	}

	/* 4. Restore original swi_dev0 registers for UEFI/Android return */
	if (g_venice.swi_saved && g_venice.swi_va != 0u) {
		swi_wr(VENICE_SWI_REG_SETUP_FLAGS, g_venice.swi_orig_setup);
		swi_wr(VENICE_SWI_REG_RES_TBL_IOVA_HI, g_venice.swi_orig_iova_hi);
		swi_wr(VENICE_SWI_REG_RES_TBL_IOVA_LO, g_venice.swi_orig_iova_lo);
		swi_wr(VENICE_SWI_REG_POWER_CTRL, g_venice.swi_orig_power);
		g_venice.swi_saved = false;
	}

	/* 5. Snapshot post-present faults & restore APPS SMMU SMR/S2CR/CB cleanly */
	if (g_venice.smmu.valid || g_venice.sde_smmu_modified || g_venice.sde_s1_active) {
		venice_smmu_restore();
	} else {
		venice_smmu_snapshot_faults();
	}

	/* 6. Release kernel HLOS RAM backing ONLY after DCP & SMMU are completely torn down */
	venice_release_dma_backing();

	/* 7. Emit compact caps + SDE fault status on active quiesce (incl. venice_disp_live=1 path) */
	if (emit_caps && !g_venice.caps_logged) {
		g_venice.caps_logged = true;
		char pipes_str[72];
		size_t ppos = 0u;
		pipes_str[0] = '\0';
		uint32_t show_pipes = (g_venice.init_pipe_count < 8u) ? g_venice.init_pipe_count : 8u;
		for (uint32_t pi = 0u; pi < show_pipes && ppos + 12u < sizeof(pipes_str); pi++) {
			int n = snprintf(pipes_str + ppos, sizeof(pipes_str) - ppos,
			    "%s0x%x", (pi == 0u) ? "" : ",", g_venice.init_pipe_ids[pi]);
			if (n <= 0) {
				break;
			}
			ppos += (size_t)n;
		}
		if (g_venice.init_pipe_count == 0u) {
			(void)snprintf(pipes_str, sizeof(pipes_str), "none");
		}
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-CAPS: vig=%u dma=%u dsi=%u setprop_flg=0x%x sde=(cb=%u,fsr=0x%x,m=0x%x) layer=0x%x init_pipes=(%s) sde_sctlr=0x%x sde_s1=(%u,h=%u,m=%u,ev=%u) off_wait=(sent=%u,rc=%d)"
		    " off_obs=(last=0x%x,raw=0x%x,oth=0x%x,n=%u,d=%u/%u/%u,rx=%u/%u,a5=%u,a6=%u)",
		    g_venice.status.vig_count,
		    g_venice.status.dma_count,
		    g_venice.status.dsi_count,
		    g_venice.last_setprop_rx_valid ? g_venice.last_setprop_rx_flags : 0u,
		    g_venice.status.smmu_sde_cb_idx,
		    g_venice.status.smmu_sde_fsr,
		    g_venice.status.smmu_sde_fsr_masked,
		    g_venice.layer_id,
		    pipes_str,
		    g_venice.status.smmu_sde_sctlr,
		    (g_venice.opt_sde_s1 && !g_venice.opt_sde_smmu && g_venice.sde_s1_eligible) ? 1u : 0u,
		    g_venice.sde_map_hits,
		    g_venice.sde_map_misses,
		    g_venice.sde_map_evicts, off_waited ? 1u : 0u, off_rc,
		    off_last, off_raw, off_other, off_n, off_drain_valid, off_drain & 255u,
		    off_drain >> 8u, off_rx0, off_rx1, off_a5, off_a6);
		venice_log_str(g_venice.log_stage);

		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-COMMIT: sp=(rc=%d,flg=0x%x,us=%u) trig=(rc=%d,flg=0x%x,us=%u) mirror=%u slow_us=%u reinit=(dis_rc=%d,us=%u) post_dis_rc=%d ev_reg_rc=%d te86=(0x%x->0x%x,%u->%u) rst210=(0x%x,%u) dcs_on=(%u,%d,%d,%u/%u,%u) fwlog_rc=%d mkick=%u/%u(def=%u) pdrop=%u/%u gram_commits=%u fc=%u min_trig_us=%u last_trig_us=%u fast=%u slow=%u msync=%u async=%u(sch=%u,dup=%u,coal=%u) gmode=%u bl=(%u,%u,%u,%d,m=%u) ev_rx=%u gap=%u idle=(%u,%d) ic=%u clk=%llu dis=(%d,%u) ka=(%u,%u)",
		    g_venice.last_setprop_rc,
		    g_venice.last_setprop_rx_valid ? g_venice.last_setprop_rx_flags : 0u,
		    g_venice.setprop_us,
		    g_venice.last_commit_rc,
		    g_venice.last_commit_rx_valid ? g_venice.status.last_commit_rx_flags : 0u,
		    g_venice.commit_us,
		    g_venice.mirror_splash_used ? 1u : 0u,
		    g_venice.native_slow_trig_us,
		    g_venice.reinit_attempted ? g_venice.reinit_dis_rc : 0,
		    g_venice.reinit_attempted ? g_venice.reinit_dis_us : 0u,
		    g_venice.reinit_attempted ? g_venice.reinit_post_dis_rc : 0,
		    g_venice.event_reg_rc,
		    g_venice.te86_cfg0,
		    g_venice.te86_cfg1,
		    g_venice.te86_edg0,
		    g_venice.te86_edg1,
		    g_venice.rst210_cfg_seen,
		    g_venice.panel_rst_done ? 1u : 0u,
		    g_venice.dcs_on_mode,
		    g_venice.dcs_1c_rc,
		    g_venice.dcs_0e_rc,
		    g_venice.dcs_0e_sent,
		    g_venice.dcs_0e_slow,
		    g_venice.dcs_on_us,
		    g_venice.fwlog_rc,
		    g_venice.mirror_kick_count,
		    g_venice.mirror_kick_skip_count,
		    g_venice.mirror_defer_kick_count,
		    g_venice.pending_present_latched_count,
		    g_venice.pending_present_flushed_count,
		    g_venice.gram_commits,
		    g_venice.frame_commits,
		    g_venice.min_trig_us,
		    g_venice.last_trig_us,
		    g_venice.fast_trig_cnt,
		    g_venice.slow_trig_cnt,
		    g_venice.mirror_sync_cnt,
		    g_venice.opt_async ? 1u : 0u,
		    g_venice.async_sched_count,
		    g_venice.async_skip_dup_count,
		    g_venice.async_coalesce_count,
		    g_venice.gram_mode,
		    g_venice.bl_last_sent_level,
		    g_venice.bl_send_cnt,
		    g_venice.bl_skip_cnt,
		    g_venice.bl_last_rc,
		    g_venice.bl_mode,
		    g_venice.ev_rx_cnt,
		    g_venice.opt_min_gap_ms,
		    g_venice.opt_idle_ctrl ? 1u : 0u,
		    g_venice.idle_ctrl_rc,
		    g_venice.idle_ctrl_mode,
		    (unsigned long long)(g_venice.mdp_core_clk_hz / UINT64_C(1000000)),
		    g_venice.status.display_disable_rc,
		    g_venice.display_disable_us,
		    g_venice.opt_live_keepalive ? g_venice.opt_keepalive_ms : 0u,
		    g_venice.keepalive_kick_cnt);
		venice_log_str(g_venice.log_stage);

		if (g_venice.opt_te_sync != VENICE_DISP_TE_SYNC_OFF) {
			(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
			    "VENICE-DISP-TE-TAIL: guards=%u hits=%u sleep_rises=%u",
			    g_te_tail_waits, g_te_tail_hits, g_te_sleep_rises);
			venice_log_str(g_venice.log_stage);
			uint32_t ov_avg = (g_te_sleep_over_cnt > 0u)
			    ? (uint32_t)(g_te_sleep_over_sum_us / (uint64_t)g_te_sleep_over_cnt)
			    : 0u;
			(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
			    "VENICE-DISP-TE120: en=%u slp=(%u,ov=%u,avg=%u,max=%u,est=%u) gap_sk=%u rlk=%u ld=%u lead=(%u,%u,%u) trig=(%u,%u,%u,%u,%u)",
			    g_te_opt_120, g_te_sleep_cnt, g_te_sleep_over_cnt,
			    ov_avg, g_te_sleep_over_max_us, g_te_sleep_est_us,
			    g_te_gap_suppressed, g_te_relock_cnt, g_te_late_defer_cnt,
			    (g_te_opt_120 == VENICE_DISP_TE_120_LEAD) ? g_te_opt_lead_us : 0u,
			    g_te_reanchor_cnt, g_te_lead_submit_cnt,
			    g_te_trig_hist[0], g_te_trig_hist[1], g_te_trig_hist[2],
			    g_te_trig_hist[3], g_te_trig_hist[4]);
			venice_log_str(g_venice.log_stage);
			(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
			    "VENICE-DISP-TE-RA: reason=(f=%u,t=%u,s=%u) cap=(ra_tmo=%u,lead_cap=%u) bo_skip=%u",
			    g_te_ra_frames_cnt, g_te_ra_time_cnt, g_te_ra_streak_cnt,
			    g_te_ra_tmo_cnt, g_te_lead_cap_cnt, g_te_ra_backoff_skip_cnt);
			venice_log_str(g_venice.log_stage);
			uint32_t samples = g_venice.te_sync_wait_samples;
			uint32_t avg_wait = (samples > 0u)
			    ? (uint32_t)(g_venice.te_sync_wait_total_us / (uint64_t)samples)
			    : 0u;
			(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
			    "VENICE-DISP-VSYNC: mode=%u active=%u fb=%u hz=%u phase_us=%u tmo_us=%u "
			    "cfg=0x%x cal=(%u,%u) hits=%u tmo=%u skip=%u per=(%u,%u,%u) "
			    "wait=(avg=%u,max=%u) over18=%u/%u "
			    "bypass=%u cap=%u sleep_us=%llu spin_us=%llu est_per=%u over_tgt=%u/%u",
			    g_venice.opt_te_sync,
			    g_venice.te_sync_active ? 1u : 0u,
			    g_venice.te_sync_fallback ? 1u : 0u,
			    g_venice.opt_target_hz,
			    g_venice.opt_te_phase_us,
			    g_venice.opt_te_timeout_us,
			    g_venice.te_sync_cfg_seen,
			    g_venice.te_sync_cal_edges,
			    g_venice.te_sync_cal_per_us,
			    g_venice.te_sync_hits,
			    g_venice.te_sync_tmo,
			    g_venice.te_sync_skipped_edges,
			    g_venice.te_sync_per_min_us,
			    g_venice.te_sync_per_max_us,
			    g_venice.te_sync_per_last_us,
			    avg_wait,
			    g_venice.te_sync_wait_max_us,
			    g_venice.te_sync_cadence_over18,
			    g_venice.te_sync_cadence_total,
			    g_venice.te_sync_late_bypass,
			    g_venice.te_sync_cap_bypass,
			    (unsigned long long)g_venice.te_sync_sleep_us,
			    (unsigned long long)g_venice.te_sync_spin_us,
			    g_venice.te_sync_est_per_us,
			    g_venice.te_sync_cadence_over_tgt,
			    g_venice.te_sync_cadence_total);
			venice_log_str(g_venice.log_stage);
		}
	}

	g_venice.use_uefi_clone          = false;
	g_venice.opt_set_mode            = false;
	g_venice.did_set_mode            = false;
	g_venice.has_mode_flags_arg      = false;
	g_venice.mode_flags_arg          = 0u;
	g_venice.last_mode_flags         = 0u;
	g_venice.opt_reinit              = false;
	g_venice.reinit_attempted        = false;
	g_venice.reinit_dis_rc           = 0;
	g_venice.reinit_post_dis_rc      = 0;
	g_venice.reinit_dis_us           = 0u;
	g_venice.event_reg_rc            = 0;
	g_venice.event_reg_done          = false;
	g_venice.detached_stale_layers   = false;
	g_venice.init_pipe_count         = 0u;
	g_venice.fwlog_last_widx         = 0u;
	g_venice.fwlog_cursor_valid      = false;
	g_venice.fwlog_lvl               = VENICE_DISP_FWLOG_LVL_DEFAULT;
	g_venice.fwlog_rc                = 0;
	g_venice.fwlog_enabled           = false;
	g_venice.panel_rst_mode          = VENICE_DISP_PANEL_RST_AUTO;
	g_venice.dcs_on_mode             = VENICE_DISP_DCS_ON_DEFAULT;
	g_venice.panel_rst_done          = false;
	g_venice.rst210_cfg_seen         = 0u;
	g_venice.te86_cfg0               = 0u;
	g_venice.te86_cfg1               = 0u;
	g_venice.te86_edg0               = 0u;
	g_venice.te86_edg1               = 0u;
	g_venice.dcs_1c_rc               = 0;
	g_venice.dcs_0e_rc               = 0;
	g_venice.dcs_0e_sent             = 0u;
	g_venice.dcs_0e_slow             = 0u;
	g_venice.dcs_on_us               = 0u;
	g_venice.enable_fwlog_dumped     = false;
	g_venice.trig0_fwlog_dumped      = false;
	g_venice.first_events_seen = false;
	g_venice.first_timeout_seen = false;
	g_venice.trig1_fwlog_dumped      = false;
	g_venice.trig2_fwlog_dumped      = false;
	g_venice.opt_autorefresh_clr     = false;
	g_venice.opt_slim_flip           = false;
	g_venice.opt_full_res_cfg        = false;
	g_venice.opt_bl_hfi              = false;
	g_venice.bl_mode                 = VENICE_DISP_BL_MODE_DEFAULT;
	g_venice.opt_fb_clean            = false;
	g_venice.opt_hash_dedup          = false;
	g_venice.opt_idle_ctrl           = false;
	g_venice.idle_ctrl_mode          = VENICE_DISP_IDLE_CTRL_OFF;
	g_venice.custom_wd_te_fps        = 0u;
	g_venice.idle_timer_disabled     = false;
	g_venice.idle_ctrl_rc            = 0;
	g_venice.display_disable_us      = 0u;
	g_venice.mdp_core_clk_hz         = VENICE_DISP_MDP_CORE_CLK_HZ;
	g_venice.opt_detach_splash       = false;
	g_venice.opt_cmd_events          = false;
	g_venice.opt_wait_tx_done        = false;
	g_venice.opt_handoff             = false;
	g_venice.handoff_done            = false;
	g_venice.opt_min_gap_ms          = VENICE_DISP_MIN_GAP_MS_DEFAULT;
	g_venice.opt_te_sync             = VENICE_DISP_TE_SYNC_OFF;
	g_venice.opt_target_hz           = 0u;
	g_venice.opt_te_phase_us         = 0u;
	g_venice.opt_te_timeout_us       = VENICE_DISP_TE_SYNC_TIMEOUT_DEFAULT_US;
	g_venice.opt_te_max_wait_us      = VENICE_DISP_TE_SYNC_MAX_WAIT_60_US;
	g_venice.opt_te_max_wait_set     = false;
	g_venice.opt_te_late_bypass      = true;
	g_venice.opt_te_spin_us          = VENICE_DISP_TE_SYNC_SPIN_DEFAULT_US;
	g_te_opt_120                     = VENICE_DISP_TE_120_OFF;
	g_te_opt_lead_us                 = VENICE_DISP_TE_LEAD_DEFAULT_US;
	venice_te_sync_reset_stats();
	g_venice.opt_live_keepalive      = false;
	g_venice.opt_keepalive_ms        = VENICE_DISP_KEEPALIVE_MS_DEFAULT;
	g_venice.keepalive_kick_cnt      = 0u;
	g_venice.last_commit_fb_pa       = 0u;
	g_venice.last_commit_w           = 0u;
	g_venice.last_commit_h           = 0u;
	g_venice.last_commit_stride      = 0u;
	g_venice.last_commit_done_us     = 0u;
	g_venice.ev_rx_cnt               = 0u;
	g_venice.flip_modeset_valid      = false;
	g_venice.flip_w                  = 0u;
	g_venice.flip_h                  = 0u;
	g_venice.flip_stride             = 0u;
	g_venice.flip_layer_id           = 0u;
	g_venice.pre_enable_mirror_synced = false;
	g_venice.disable_mode            = VENICE_DISP_DISABLE_NONE;
	g_venice.display_enabled_by_us   = false;
	g_venice.client_id               = VENICE_HFI_CLIENT_ID_HLOS;
	g_venice.boot_attach_tried       = false;
	g_venice.boot_attach_attempts    = 0u;
	g_venice.last_attach_fail_us     = 0u;
	g_venice.opt_boot_logo           = false;
	g_venice.boot_logo_drawn         = false;
	g_venice.in_present_lazy_attach  = false;
	g_venice.has_cont_splash_arg     = false;
	g_venice.cont_splash_val         = 0u;
	g_venice.opt_sde_smmu            = false;
	g_venice.opt_sde_s1              = false;
	g_venice.opt_sde_wbwa            = false;
	g_venice.sde_s1_eligible         = false;
	g_venice.has_layer_override      = false;
	g_venice.layer_override          = 0u;
	g_venice.bl_level                = 0u;
	g_venice.bl_preattach_level      = 0u;
	__atomic_store_n(&g_venice.bl_pending_preattach, 0u, __ATOMIC_RELEASE);
	g_venice.bl_applied              = false;
	g_venice.bl_last_rc              = 0;
	g_venice.bl_last_sent_level      = 0u;
	g_venice.bl_last_sent_us         = 0u;
	g_venice.bl_send_cnt             = 0u;
	g_venice.bl_err_cnt              = 0u;
	g_venice.bl_skip_cnt             = 0u;
	g_venice.bl_runtime_log_cnt      = 0u;
	g_venice.opt_bl_off              = false;
	g_venice.opt_standby             = false;
	g_venice.opt_standby_pause_ka    = false;
	g_venice.panel_blanked           = false;
	g_venice.panel_dcs_off           = false;
	g_venice.last_setprop_rx_flags   = 0u;
	g_venice.last_setprop_rx_valid   = false;
	g_venice.has_mirror_splash_arg   = false;
	g_venice.mirror_splash_arg       = 0u;
	g_venice.opt_async               = true;
	g_venice.gram_mode               = VENICE_DISP_GRAM_MODE_AUTO;
	g_venice.gram_relatched          = false;
	g_venice.first_gram_committed    = false;
	g_venice.last_gram_hash_valid    = false;
	g_venice.last_gram_hash          = 0u;
	g_venice.gram_commits            = 0u;
	g_venice.frame_commits           = 0u;
	g_venice.mirror_sync_cnt         = 0u;
	g_venice.fast_trig_cnt           = 0u;
	g_venice.slow_trig_cnt           = 0u;
	g_venice.min_trig_us             = 0u;
	g_venice.last_trig_us            = 0u;
	g_venice.async_sched_count       = 0u;
	g_venice.async_skip_dup_count    = 0u;
	g_venice.async_coalesce_count    = 0u;
	g_venice.mirror_splash_used      = false;
	g_venice.native_trigger_slow     = false;
	g_venice.native_slow_trig_us     = 0u;
	g_venice.mirror_shadow_valid     = false;
	g_venice.mirror_kick_valid       = false;
	g_venice.cont_splash_cleared_sent = false;
	g_venice.mirror_kick_min_us      = VENICE_DISP_MIRROR_KICK_MIN_US;
	g_venice.mirror_last_kicked_hash = 0u;
	g_venice.mirror_kick_count       = 0u;
	g_venice.mirror_kick_skip_count  = 0u;
	g_venice.mirror_last_kick_us     = 0u;
	g_venice.mirror_kick_pending     = false;
	g_venice.mirror_pending_hash     = 0u;
	g_venice.mirror_pending_w        = 0u;
	g_venice.mirror_pending_h        = 0u;
	g_venice.mirror_defer_kick_count  = 0u;
	g_venice.mirror_defer_sched_count = 0u;
	g_venice.mirror_defer_retry_count = 0u;
	__atomic_store_n(&g_venice.pending_present, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_venice.present_latch_lock, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_venice.pending_latch_gen, 0u, __ATOMIC_RELEASE);
	g_venice.pending_present_fb       = 0u;
	g_venice.pending_present_w        = 0u;
	g_venice.pending_present_h        = 0u;
	g_venice.pending_present_dst_w    = 0u;
	g_venice.pending_present_dst_h    = 0u;
	g_venice.pending_present_stride   = 0u;
	g_venice.pending_present_cookie   = 0u;
	g_venice.active_cookie            = 0u;
	g_venice.pending_present_latched_count = 0u;
	g_venice.pending_present_flushed_count = 0u;
	g_venice.mirror_shadow_fb_pa     = 0u;
	g_venice.mirror_shadow_ovl_start = 0u;
	g_venice.mirror_shadow_ovl_bytes = 0u;
	g_venice.last_commit_rx_valid    = false;
	g_venice.last_setprop_rc         = 0;
	g_venice.last_commit_rc          = 0;
	g_venice.setprop_us              = 0u;
	g_venice.commit_us               = 0u;
	g_venice.mirror_map_va           = NULL;
	g_venice.mirror_map_size         = 0u;
	g_venice.mirror_shadow_top_va    = NULL;
	g_venice.mirror_shadow_bot_va    = NULL;
	g_venice.fb_map_va              = NULL;
	g_venice.fb_map_pa              = 0u;
	g_venice.fb_map_size            = 0u;
	g_venice.attached               = false;
	g_venice.status.attached        = false;
	g_venice.keep_alive_boot        = false;
	g_venice.status.keep_alive_boot = false;
	g_venice.qup_audit_done         = false;
	__atomic_store_n(&g_venice.quiesced, 1u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_venice.quiescing, 0u, __ATOMIC_RELEASE);

	__atomic_store_n(&g_venice.busy, 0u, __ATOMIC_RELEASE);
}

/* Draw crisp 4-band RGBW pattern in Darwin BGRA / HFI BGRX8888 (aligned volatile u64) */
static void
venice_draw_rgbw_pattern(void *fb_va, uint32_t width, uint32_t height, uint32_t stride)
{
	static const uint32_t colors[4] = {
		0x00ff0000u, /* Red   */
		0x0000ff00u, /* Green */
		0x000000ffu, /* Blue  */
		0x00ffffffu, /* White */
	};
	uint32_t band_h = height / 4u;
	if (band_h == 0u) {
		band_h = 1u;
	}

	uint8_t *base = (uint8_t *)fb_va;
	for (uint32_t y = 0u; y < height; y++) {
		uint32_t band = y / band_h;
		if (band > 3u) {
			band = 3u;
		}
		uint32_t px = colors[band];
		uint64_t pair = ((uint64_t)px << 32) | (uint64_t)px;
		uint8_t *row = base + (size_t)y * (size_t)stride;
		uint32_t x = 0u;
		while (x + 2u <= width && (((uintptr_t)(row + x * 4u)) & 7u) == 0u) {
			*(volatile uint64_t *)(uintptr_t)(row + x * 4u) = pair;
			x += 2u;
		}
		while (x < width) {
			*(volatile uint32_t *)(uintptr_t)(row + x * 4u) = px;
			x++;
		}
	}
	venice_barrier();
}

/* Draw rotating 4-band RGBW + shifting bright bar pattern for multi-frame probe (f = 2..N) */
static void
venice_draw_probe_pattern(void *fb_va, uint32_t width, uint32_t height,
                          uint32_t stride, uint32_t frame_idx)
{
	static const uint32_t colors[4] = {
		0x00ff0000u, /* Red   */
		0x0000ff00u, /* Green */
		0x000000ffu, /* Blue  */
		0x00ffffffu, /* White */
	};
	uint32_t band_h = height / 4u;
	if (band_h == 0u) {
		band_h = 1u;
	}
	uint32_t bar_y0 = (((frame_idx - 1u) * 64u) % height);
	uint32_t bar_y1 = bar_y0 + 128u;
	uint32_t bar_px = ((frame_idx & 1u) == 0u) ? 0x0000ffffu : 0x00ffff00u; /* Cyan / Yellow bar */

	uint8_t *base = (uint8_t *)fb_va;
	for (uint32_t y = 0u; y < height; y++) {
		uint32_t px;
		if ((y >= bar_y0 && y < bar_y1) ||
		    (bar_y1 > height && y < (bar_y1 - height))) {
			px = bar_px;
		} else {
			uint32_t band = ((y / band_h) + frame_idx) & 3u;
			px = colors[band];
		}
		uint64_t pair = ((uint64_t)px << 32) | (uint64_t)px;
		uint8_t *row  = base + (size_t)y * (size_t)stride;
		uint32_t x    = 0u;
		while (x + 2u <= width && (((uintptr_t)(row + x * 4u)) & 7u) == 0u) {
			*(volatile uint64_t *)(uintptr_t)(row + x * 4u) = pair;
			x += 2u;
		}
		while (x < width) {
			*(volatile uint32_t *)(uintptr_t)(row + x * 4u) = px;
			x++;
		}
	}
	venice_barrier();
}

static void
venice_qup_smmu_audit_run(uint32_t mode)
{
	if (mode == 0u || g_venice.qup_audit_done ||
	    venice_ensure_mmio_mapped(true) != 0 || g_venice.smmu_va == 0u) {
		return;
	}
	uint32_t scr0 = smmu_rd(VENICE_SMMU_GR0_SCR0);
	uint32_t idr0 = smmu_rd(VENICE_SMMU_GR0_IDR0);
	uint32_t idr1 = smmu_rd(VENICE_SMMU_GR0_IDR1);
	uint32_t nsmr = idr0 & 0xffu;
	uint32_t ncbs = idr1 & 0xffu;
	uint32_t psz  = (idr1 & (1u << 31)) ? 65536u : 4096u;
	uint32_t npgs = 1u << (((idr1 >> 28) & 7u) + 1u);
	if (psz != 4096u || nsmr > 160u || ncbs > 128u ||
	    ((uint64_t)(npgs + ncbs) * (uint64_t)psz) > VENICE_SIZE_APPS_SMMU) {
		return;
	}
	g_venice.qup_audit_done = true;
	uint32_t free_cnt = 0u, valid_cnt = 0u;
	int first_free_smr = -1;
	int idx_d6 = -1, idx_136 = -1, idx_c3 = -1, idx_123 = -1;
	uint32_t s2cr_d6 = 0u, s2cr_136 = 0u, s2cr_c3 = 0u, s2cr_123 = 0u;
	char map_buf[240];
	size_t map_pos = (size_t)snprintf(map_buf, sizeof(map_buf), "VENICE-QUP-SMMU-MAP:");
	uint32_t map_shown = 0u;

	for (uint32_t i = 0u; i < nsmr && VENICE_SMMU_GR0_SMR(i) < 0xc00u; i++) {
		uint32_t smr = smmu_rd(VENICE_SMMU_GR0_SMR(i));
		if ((smr & VENICE_SMMU_SMR_VALID) == 0u) {
			free_cnt++;
			if (first_free_smr < 0) {
				first_free_smr = (int)i;
			}
			continue;
		}
		valid_cnt++;
		uint32_t mask = (smr >> VENICE_SMMU_SMR_MASK_SHIFT) & VENICE_SMMU_SMR_MASK_MASK;
		uint32_t id   = smr & VENICE_SMMU_SMR_ID_MASK;
		uint32_t s2cr = smmu_rd(VENICE_SMMU_GR0_S2CR(i));
		uint32_t type = (s2cr >> VENICE_SMMU_S2CR_TYPE_SHIFT) & VENICE_SMMU_S2CR_TYPE_MASK;
		uint32_t cb   = s2cr & VENICE_SMMU_S2CR_CBNDX_MASK;
		if ((0x00d6u & ~mask) == (id & ~mask) && idx_d6 < 0) { idx_d6 = (int)i; s2cr_d6 = s2cr; }
		if ((0x0136u & ~mask) == (id & ~mask) && idx_136 < 0) { idx_136 = (int)i; s2cr_136 = s2cr; }
		if ((0x00c3u & ~mask) == (id & ~mask) && idx_c3 < 0) { idx_c3 = (int)i; s2cr_c3 = s2cr; }
		if ((0x0123u & ~mask) == (id & ~mask) && idx_123 < 0) { idx_123 = (int)i; s2cr_123 = s2cr; }
		if (map_shown < 16u && map_pos + 24u < sizeof(map_buf)) {
			int w = snprintf(map_buf + map_pos, sizeof(map_buf) - map_pos,
			    " %u:%x/%x->t%u:cb%u", i, id, mask, type, cb);
			if (w > 0) {
				map_pos += (size_t)w;
				map_shown++;
			}
		}
	}
	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-QUP-SMMU: scr0=0x%x nsmr=%u valid=%u free_smr=%u(idx=%d) ncbs=%u d6=(%d,0x%x) 136=(%d,0x%x) c3=(%d,0x%x) 123=(%d,0x%x)",
	    scr0, nsmr, valid_cnt, free_cnt, first_free_smr, ncbs,
	    idx_d6, s2cr_d6, idx_136, s2cr_136, idx_c3, s2cr_c3, idx_123, s2cr_123);
	venice_log_str(g_venice.log_stage);
	venice_log_str(map_buf);

	/* mode >= 2: opt-in write-probe using ONLY the already-known bypass SDE CB (never unknown CBs). */
	uint32_t known_byp_cb = g_venice.status.smmu_sde_cb_idx;
	bool known_byp_ok = (known_byp_cb < ncbs && g_venice.status.smmu_sde_sctlr != 0xffffffffu &&
	                     (g_venice.status.smmu_sde_sctlr & 1u) == 0u);
	if (mode >= 2u && first_free_smr >= 0 && known_byp_ok) {
		uint32_t idx = (uint32_t)first_free_smr;
		uint32_t saved_smr  = smmu_rd(VENICE_SMMU_GR0_SMR(idx));
		uint32_t saved_s2cr = smmu_rd(VENICE_SMMU_GR0_S2CR(idx));
		if ((saved_smr & VENICE_SMMU_SMR_VALID) == 0u) {
			uint32_t want_s2cr = (VENICE_SMMU_S2CR_TYPE_TRANS << VENICE_SMMU_S2CR_TYPE_SHIFT) | known_byp_cb;
			uint32_t want_smr  = VENICE_SMMU_SMR_VALID | 0x00d6u;
			smmu_wr(VENICE_SMMU_GR0_S2CR(idx), want_s2cr);
			smmu_wr(VENICE_SMMU_GR0_SMR(idx), want_smr);
			venice_barrier();
			uint32_t got_s2cr = smmu_rd(VENICE_SMMU_GR0_S2CR(idx));
			uint32_t got_smr  = smmu_rd(VENICE_SMMU_GR0_SMR(idx));
			smmu_wr(VENICE_SMMU_GR0_SMR(idx), saved_smr);
			smmu_wr(VENICE_SMMU_GR0_S2CR(idx), saved_s2cr);
			venice_barrier();
			uint32_t rst_smr  = smmu_rd(VENICE_SMMU_GR0_SMR(idx));
			uint32_t rst_s2cr = smmu_rd(VENICE_SMMU_GR0_S2CR(idx));
			bool trans_ok = (got_smr == want_smr && got_s2cr == want_s2cr);
			bool restored = (rst_smr == saved_smr && rst_s2cr == saved_s2cr);
			(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
			    "VENICE-QUP-SMMU-PROBE: idx=%d cb=%u trans_ok=%u got_smr=0x%x got_s2cr=0x%x restored=%u",
			    first_free_smr, known_byp_cb, trans_ok ? 1u : 0u, got_smr, got_s2cr, restored ? 1u : 0u);
			venice_log_str(g_venice.log_stage);
		}
	}
}

void
venice_hfi_disp_selftest(void)
{
	uint32_t enable_arg = 0u;
	uint32_t splash_audit_arg = 0u;
	uint32_t splash_bar_arg = 0u;
	uint32_t uefi_dump_arg = 0u;
	uint32_t uefi_tx_test_arg = 0u;
	uint32_t uefi_clone_arg = 0u;
	uint32_t boot_attach_arg = 0u;
	uint32_t qup_smmu_audit_arg = 0u;
	uint32_t hold_ms = 0u;
	uint32_t probe_frames = VENICE_DISP_PROBE_FRAMES_DEFAULT;

	bool opt_disp         = (venice_get_boot_arg_u32("venice_disp", &enable_arg) && enable_arg == 1u);
	bool opt_audit        = (venice_get_boot_arg_u32("venice_disp_splash_audit", &splash_audit_arg) && splash_audit_arg == 1u);
	bool opt_bar          = (venice_get_boot_arg_u32("venice_disp_splash_bar", &splash_bar_arg) && splash_bar_arg == 1u);
	bool opt_uefi_dump    = (venice_get_boot_arg_u32("venice_disp_uefi_dump", &uefi_dump_arg) && uefi_dump_arg == 1u);
	bool opt_uefi_tx_test = (venice_get_boot_arg_u32("venice_disp_uefi_tx_test", &uefi_tx_test_arg) && uefi_tx_test_arg == 1u);
	bool opt_uefi_clone   = (venice_get_boot_arg_u32("venice_disp_uefi_clone", &uefi_clone_arg) && uefi_clone_arg == 1u);
	bool opt_boot_live    = (venice_get_boot_arg_u32("venice_disp_boot_attach", &boot_attach_arg) && boot_attach_arg == 1u) ||
	                        (venice_disp_desktop_u32("venice_disp_live", 1u) == 1u);
	(void)venice_get_boot_arg_u32("venice_qup_smmu_audit", &qup_smmu_audit_arg);
	if (venice_get_boot_arg_u32("venice_disp_hold_ms", &hold_ms) && hold_ms > VENICE_DISP_HOLD_MS_MAX) {
		hold_ms = VENICE_DISP_HOLD_MS_MAX;
	}
	if (venice_get_boot_arg_u32("venice_disp_probe_frames", &probe_frames)) {
		if (probe_frames < VENICE_DISP_PROBE_FRAMES_DEFAULT) {
			probe_frames = VENICE_DISP_PROBE_FRAMES_DEFAULT;
		} else if (probe_frames > VENICE_DISP_PROBE_FRAMES_MAX) {
			probe_frames = VENICE_DISP_PROBE_FRAMES_MAX;
		}
	}

	if (!opt_disp && !opt_audit && !opt_bar && !opt_uefi_dump &&
	    !opt_uefi_tx_test && !opt_uefi_clone && !opt_boot_live &&
	    qup_smmu_audit_arg == 0u) {
		return;
	}

	if (qup_smmu_audit_arg > 0u) {
		venice_qup_smmu_audit_run(qup_smmu_audit_arg);
	}

	struct venice_splash_scan_res *audit_res = &g_venice.audit_res;
	venice_ram_zero(audit_res, sizeof(*audit_res));
	if (!opt_disp && !opt_uefi_clone && !opt_boot_live) {
		venice_ram_zero(&g_venice.status, sizeof(g_venice.status));
	}

	if (opt_uefi_dump) {
		venice_uefi_dump_run();
	}
	if (opt_audit || opt_bar) {
		venice_splash_audit_run(audit_res, opt_audit);
	}
	if (opt_bar) {
		venice_splash_reversible_bar_run(audit_res);
	}
	if (opt_uefi_tx_test) {
		venice_uefi_tx_test_run();
	}

	if (!opt_disp && !opt_uefi_clone) {
		if (!opt_boot_live) {
			return;
		}
		int brc = venice_hfi_disp_boot_attach();
		const struct venice_hfi_disp_status *bst = &g_venice.status;
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-HFI: boot_attach rc=%d iova=0x%x pa=0x%llx pt=0x%llx q=%s client=%u "
		    "disp=%u layer=0x%x dcp_hw=0x%x mdss=0x%x fw=0x%x live=%u frames=%u logo=%u bl=%u(%d) mirror=%u reinit=(dis_rc=%d,us=%u)",
		    brc, bst->hfi_iova_base, (unsigned long long)bst->hfi_backing_pa,
		    (unsigned long long)bst->hfi_pt_pa, bst->use_1q ? "1q" : "4q", bst->client_id_used,
		    bst->display_id, bst->layer_id, bst->dcp_hw_ver, bst->mdss_hw_ver, bst->dcp_fw_ver,
		    bst->keep_alive_boot ? 1u : 0u, bst->frames_presented,
		    g_venice.boot_logo_drawn ? 1u : 0u, g_venice.bl_level, g_venice.bl_last_rc,
		    g_venice.mirror_splash_used ? 1u : 0u,
		    g_venice.reinit_attempted ? g_venice.reinit_dis_rc : 0,
		    g_venice.reinit_attempted ? g_venice.reinit_dis_us : 0u);
		venice_log_str(g_venice.log_stage);
		return;
	}

	uint32_t steps = 5u;
	if (venice_get_boot_arg_u32("venice_disp_steps", &steps)) {
		if (steps != VENICE_DISP_STEP_SWI_ONLY) {
			if (steps < 1u) {
				steps = 1u;
			} else if (steps > 5u) {
				steps = 5u;
			}
		}
	}

	const uint64_t fb_pa  = VENICE_PHYS_DEFAULT_FB;
	const uint32_t width  = VENICE_DISP_PANEL_W;
	const uint32_t height = VENICE_DISP_PANEL_H;
	const uint32_t stride = VENICE_DISP_STRIDE;

	/* Step 1: map FB (0xf9720000), draw 4-band RGBW, flush PoC (zero SMMU/SWI/IPCC writes) */
	void *fb_va = venice_map_wcomb(fb_pa, VENICE_DISP_FB_BYTES_16K);
	if (fb_va == NULL) {
		venice_log_str("VENICE-DISP-HFI: step=1 map_wcomb(fb) failed");
		return;
	}

	venice_draw_rgbw_pattern(fb_va, width, height, stride);
	venice_cache_clean(fb_va, VENICE_DISP_FB_BYTES_16K);

	if (steps == 1u) {
		venice_ram_zero(&g_venice.status, sizeof(g_venice.status));
		g_venice.status.last_step = 1u;
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-HFI: step=1 rc=0 fb=0x%llx w=%u h=%u stride=%u bytes=0x%x",
		    (unsigned long long)fb_pa, width, height, stride, VENICE_DISP_FB_BYTES_16K);
		venice_log_str(g_venice.log_stage);
		return;
	}

	/* Steps 2, 3, 40, 4, 5: incremental attach & optional present */
	int rc = venice_hfi_disp_attach_steps(fb_pa, width, height, stride, steps);
	if (steps == 5u && rc == 0) {
		uint32_t probe_max_trig_us = 0u;
		bool saved_opt_async = g_venice.opt_async;
		if (probe_frames > 1u) {
			/* Multi-frame early probe executes synchronously respecting opt_min_gap_ms */
			g_venice.opt_async = false;
		}
		uint32_t pre_fb_hash = venice_mirror_sample_hash((const uint8_t *)fb_va,
		    NULL, NULL, fb_pa, 0u, 0u, false, false, width, height, stride);
		bool snap_pre_em = false;
		uint32_t snap_pre_seq = 0u;
		venice_selftest_fb_snap(fb_va, fb_pa, width, height, stride,
		    100u, 0u, pre_fb_hash, &snap_pre_em, &snap_pre_seq);

		hakios_display_present(fb_pa, width, height, stride);
		if (g_venice.last_trig_us > probe_max_trig_us) {
			probe_max_trig_us = g_venice.last_trig_us;
		}
		for (uint32_t f = 2u; f <= probe_frames; f++) {
			venice_draw_probe_pattern(fb_va, width, height, stride, f);
			venice_cache_clean(fb_va, VENICE_DISP_FB_BYTES_16K);
			hakios_display_present(fb_pa, width, height, stride);
			if (g_venice.last_trig_us > probe_max_trig_us) {
				probe_max_trig_us = g_venice.last_trig_us;
			}
		}
		g_venice.opt_async = saved_opt_async;
		if (hold_ms > 0u) {
			g_venice.status.hold_ms_actual = hold_ms;
			uint32_t rem = hold_ms;
			while (rem > 0u) {
				uint32_t chunk = (rem > 50u) ? 50u : rem;
				venice_udelay(chunk * 1000u);
				rem -= chunk;
			}
		}
		uint32_t post_fb_hash = venice_mirror_sample_hash((const uint8_t *)fb_va,
		    NULL, NULL, fb_pa, 0u, 0u, false, false, width, height, stride);
		uint32_t post_swaps = (g_venice.status.frames_presented > 0u)
		    ? g_venice.status.frames_presented
		    : 1u;
		bool snap_post_em = false;
		uint32_t snap_post_seq = 0u;
		venice_selftest_fb_snap(fb_va, fb_pa, width, height, stride,
		    100u + (uint64_t)probe_frames + 60u, post_swaps, post_fb_hash,
		    &snap_post_em, &snap_post_seq);
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-FBSNAP: pre=(em=%u,seq=%u,hash=0x%x) post=(em=%u,seq=%u,hash=0x%x)",
		    snap_pre_em ? 1u : 0u, snap_pre_seq, pre_fb_hash,
		    snap_post_em ? 1u : 0u, snap_post_seq, post_fb_hash);
		venice_log_str(g_venice.log_stage);

		if (probe_frames > 1u) {
			venice_dump_fwlog("probe_done", 24u);
			(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
			    "VENICE-DISP-PROBE: n=%u fast=%u slow=%u min_us=%u max_us=%u last_us=%u bl=(%u,cnt=%u,skip=%u,rc=%d) ev_rx=%u mode_flg=0x%x",
			    probe_frames,
			    g_venice.fast_trig_cnt,
			    g_venice.slow_trig_cnt,
			    g_venice.min_trig_us,
			    probe_max_trig_us,
			    g_venice.last_trig_us,
			    g_venice.bl_last_sent_level,
			    g_venice.bl_send_cnt,
			    g_venice.bl_skip_cnt,
			    g_venice.bl_last_rc,
			    g_venice.ev_rx_cnt,
			    g_venice.last_mode_flags);
			venice_log_str(g_venice.log_stage);
		}
	}

	const struct venice_hfi_disp_status *st = &g_venice.status;

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-DISP-HFI: step=%u attach_rc=%d present_rc=%d stage=%u frames=%u fb=0x%llx iova=0x%x "
	    "pa=0x%llx pt=0x%llx mode=%u q=%s smr=%u cb=%u sde_cb=%u sde_sctlr=0x%x sgfsr=0x%x cbfsr=0x%x(m=0x%x) "
	    "disp=%u layer=0x%x fb_en=%u mirror=%u slow_us=%u sp=%d/%uus trig=%d/%uus",
	    steps, rc, st->last_err, st->fail_stage, st->frames_presented, (unsigned long long)fb_pa,
	    st->hfi_iova_base, (unsigned long long)st->hfi_backing_pa, (unsigned long long)st->hfi_pt_pa,
	    st->backing_mode, st->use_1q ? "1q" : "4q", st->smmu_smr_idx, st->smmu_cb_idx,
	    st->smmu_sde_cb_idx, st->smmu_sde_sctlr, st->smmu_sgfsr, st->smmu_cb_fsr, st->smmu_cb_fsr_masked,
	    st->display_id, st->layer_id, st->did_enable_fallback ? 1u : 0u,
	    g_venice.mirror_splash_used ? 1u : 0u,
	    g_venice.native_slow_trig_us,
	    g_venice.last_setprop_rc, g_venice.setprop_us,
	    g_venice.last_commit_rc, g_venice.commit_us);
	venice_log_str(g_venice.log_stage);

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-DISP-HFI: step=%u cb_tcr=0x%x cb_tcr2=0x%x cb_actlr=0x%x cb_sctlr=0x%x "
	    "opts=s18:%u,wb:%u,act:%u,1q:%u,ude:%u,uc:%u,sm:%u,dm:%u,reinit:%u,cid:%u,hold:%u vig=%u dma=%u dsi=%u "
	    "smr0..8=%x,%x,%x,%x,%x,%x,%x,%x,%x",
	    steps, st->smmu_cb_tcr, st->smmu_cb_tcr2, st->smmu_cb_actlr, st->smmu_cb_sctlr,
	    st->use_slot18 ? 1u : 0u, st->use_wbwa ? 1u : 0u, st->wrote_actlr ? 1u : 0u,
	    st->use_1q ? 1u : 0u, st->tried_uefi_deinit ? 1u : 0u, st->use_uefi_clone ? 1u : 0u,
	    st->opt_set_mode ? 1u : 0u, (unsigned)st->disable_mode,
	    g_venice.opt_reinit ? 1u : 0u, st->client_id_used, st->hold_ms_actual,
	    st->vig_count, st->dma_count, st->dsi_count,
	    st->smmu_smr_snap[0], st->smmu_smr_snap[1], st->smmu_smr_snap[2],
	    st->smmu_smr_snap[3], st->smmu_smr_snap[4], st->smmu_smr_snap[5],
	    st->smmu_smr_snap[6], st->smmu_smr_snap[7], st->smmu_smr_snap[8]);
	venice_log_str(g_venice.log_stage);

	if (steps >= 3u && (st->init_pkt0_len > 0u || st->init_pkt1_len > 0u)) {
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-HFI: step=%u caps vig=%u dma=%u dsi=%u "
		    "p0(%u)=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x "
		    "p1(%u)=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x",
		    steps, st->vig_count, st->dma_count, st->dsi_count,
		    st->init_pkt0_len,
		    st->init_pkt0_w[0], st->init_pkt0_w[1], st->init_pkt0_w[2], st->init_pkt0_w[3],
		    st->init_pkt0_w[4], st->init_pkt0_w[5], st->init_pkt0_w[6], st->init_pkt0_w[7],
		    st->init_pkt1_len,
		    st->init_pkt1_w[0], st->init_pkt1_w[1], st->init_pkt1_w[2], st->init_pkt1_w[3],
		    st->init_pkt1_w[4], st->init_pkt1_w[5], st->init_pkt1_w[6], st->init_pkt1_w[7]);
		venice_log_str(g_venice.log_stage);
	}

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-DISP-HFI: uefi valid=%u nq=%u descs=%u vr=0x%x tx=%u/%u->%u rx=%u/%u->%u "
	    "last_tx=(0x%x,len=%u,cmd=0x%08x) udeinit=%u(rc=%d)",
	    st->uefi_ring_valid ? 1u : 0u, st->uefi_num_queues, st->uefi_total_descs,
	    st->uefi_vring_iova, st->uefi_tx_avail_pre, st->uefi_tx_used_pre, st->uefi_tx_used_post,
	    st->uefi_rx_avail_pre, st->uefi_rx_used_pre, st->uefi_rx_used_post,
	    st->uefi_last_tx_iova, st->uefi_last_tx_len, st->uefi_last_tx_cmd,
	    st->tried_uefi_deinit ? 1u : 0u, st->uefi_deinit_rc);
	venice_log_str(g_venice.log_stage);

	if (steps >= 3u) {
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-HFI: step=%u swi0=0x%x,0x%x,0x%x swi_wr=0x%x,0x%x,0x%x,0x%x "
		    "dcp_hw=0x%x mdss=0x%x fw=0x%x init_flg=0x%x setprop_flg=0x%x commit_flg=0x%x rx_len=%u pkt0=0x%08x,0x%08x,0x%08x ipcc=0x%x",
		    steps, st->swi_orig_power, st->swi_orig_setup, st->swi_orig_iova_lo,
		    st->swi_after_power, st->swi_after_setup, st->swi_after_iova_hi, st->swi_after_iova_lo,
		    st->dcp_hw_ver, st->mdss_hw_ver, st->dcp_fw_ver, st->init_rx_flags,
		    g_venice.last_setprop_rx_valid ? g_venice.last_setprop_rx_flags : 0u,
		    st->last_commit_rx_flags,
		    st->last_rx_len, st->last_rx_pkt_words[0], st->last_rx_pkt_words[1], st->last_rx_pkt_words[2],
		    st->ipcc_recv_last);
		venice_log_str(g_venice.log_stage);
	}

	if (st->smmu_cb_fsr_masked != 0u || st->smmu_sgfsr != 0u || st->smmu_sde_fsr_masked != 0u) {
		(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
		    "VENICE-DISP-HFI: fault cb=%u fsr=0x%x(m=0x%x) far=0x%llx fsynr0=0x%x sgfsr=0x%x "
		    "sde=(cb=%u,fsr=0x%x,m=0x%x,far=0x%llx)",
		    st->smmu_cb_idx, st->smmu_cb_fsr, st->smmu_cb_fsr_masked,
		    (unsigned long long)st->smmu_cb_far, st->smmu_cb_fsynr0, st->smmu_sgfsr,
		    st->smmu_sde_cb_idx, st->smmu_sde_fsr, st->smmu_sde_fsr_masked,
		    (unsigned long long)st->smmu_sde_far);
		venice_log_str(g_venice.log_stage);
	}

	if (opt_boot_live && steps == 5u && rc == 0) {
		g_venice.status.boot_attached   = true;
		g_venice.status.boot_attach_rc  = 0;
		g_venice.keep_alive_boot        = true;
		g_venice.status.keep_alive_boot = true;
		return;
	}

	/* Snapshot before quiesce so bl_level/reinit/deinit_us/pwr_off_us are all captured accurately! */
	uint32_t saved_bl_level  = g_venice.bl_level;
	bool     saved_bl_ok     = g_venice.bl_applied;
	int      saved_bl_rc     = g_venice.bl_last_rc;
	bool     saved_reinit    = g_venice.reinit_attempted;
	int      saved_reinit_rc = g_venice.reinit_dis_rc;
	uint32_t saved_reinit_us = g_venice.reinit_dis_us;
	venice_hfi_disp_quiesce();

	(void)snprintf(g_venice.log_stage, sizeof(g_venice.log_stage) - 2u,
	    "VENICE-DISP-HFI: timings_us pwr_on=%u xfer=%u dev_init=%u dis=%u(rc=%d,sm=%u,dm=%u) "
	    "reinit=(ran=%u,dis_rc=%d,us=%u) deinit=%u(sent=%u,rc=%d) pwr_off=%u "
	    "sde=(cb=%u,fsr=0x%x,m=0x%x,ttbr0=0x%x,far=0x%llx) bl=%u(ok=%u,rc=%d)",
	    st->pwr_on_us, st->xfer_ack_us, st->dev_init_us,
	    st->sent_display_disable ? 1u : 0u, st->display_disable_rc, st->did_set_mode ? 1u : 0u,
	    (unsigned)st->disable_mode,
	    saved_reinit ? 1u : 0u, saved_reinit_rc, saved_reinit_us,
	    st->deinit_us, st->sent_device_deinit ? 1u : 0u, st->device_deinit_rc,
	    st->pwr_off_us, st->smmu_sde_cb_idx, st->smmu_sde_fsr, st->smmu_sde_fsr_masked,
	    st->smmu_sde_ttbr0_lo, (unsigned long long)st->smmu_sde_far,
	    saved_bl_level, saved_bl_ok ? 1u : 0u, saved_bl_rc);
	venice_log_str(g_venice.log_stage);
}

void
venice_hfi_disp_get_status(struct venice_hfi_disp_status *out)
{
	if (out == NULL) {
		return;
	}
	const uint8_t *src = (const uint8_t *)&g_venice.status;
	uint8_t *dst = (uint8_t *)out;
	for (size_t i = 0u; i < sizeof(*out); i++) {
		dst[i] = src[i];
	}
}
