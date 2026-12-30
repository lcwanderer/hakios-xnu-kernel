/* SPDX-License-Identifier: MIT
 *
 * venice_touch.c — SM8950 ("venice", Xiaomi 18 M261DB) Stage D3b-v6
 * Goodix GT9926 QUP GENI SPI Probe + RPMh cmd-db/RSC + Corrected gpi_dma4 GPII0 + SMMU SCR0
 *
 * Safety invariants:
 *   - Disabled by default (0 MMIO reads/writes unless venice_touch=1..4 or explicit config).
 *   - Default Mode 1 (TLMM_ONLY) and Mode 2 (QUP_RO) are 100% read-only on GCC/QUP/TLMM/GPI/SMMU/RPMh.
 *   - Opt-in venice_touch_rpmh_audit=1: strictly read-only cmd-db (0x81c60000), apps_rsc_drv2
 *     (0x18920000), and apps_smmu (0x02e00000 SCR0/IDR1/SMR) audit.
 *   - Opt-in venice_touch_gpi_probe=1: read-only gpi_dma4 GPII0 (+0x10000) & apps_smmu audit +
 *     reversible GENI_DMA_MODE_EN check.
 *   - Opt-in venice_touch_probe_id=1/2: reversible RPMh VRM power-on (L10B_E0 1.8V + L2B_E0 3.008V),
 *     TLMM active/reset pulse, 1-shot gpi_dma4 GPII0 (mode 1) or bit-bang (mode 2 / fallback)
 *     0x10010 chip-ID read, followed by full restore of TLMM, GPII0, GCC, and RPMh VRM enables.
 *
 * v43 (GPI correctness pass; all offsets/bits cited against Linux source @19ccdec1):
 *   - TRE flags IEOB b8, IEOT b9, BEI b10, LINK b11 (gpi.c:26-31); DUPLEX GO = CHAIN|LINK with
 *     dw2 RX_LEN=0 (spi-geni-qcom.c:449-458); TX DMA carries IEOT only (gpi.c:1773-1787).
 *   - EV doorbell stride 0x8 (gpi.c:138). UNSOURCED +0x3000/+0x30b0/+0x3210 never accessed;
 *     ERROR_LOG cleared by writing 0 (gpi.c:661,819).
 *   - SE enters GPI mode exactly as geni_se_select_gpi_mode (qcom-geni-se.c:436-456).
 *   - Completion detected from the EV ring in memory (xfer_compl_event, gpi.c:242-249),
 *     RING_RP as a secondary signal; bounded poll; multi-line timeout diagnostic.
 *   - Opt-in venice_touch_gpi_ro=1: zero-write GPI/SE probe at init (design §4).
 */

#include "venice_touch.h"
#include "thp_v33.h"
#include "thp_follow.h"
#include "venice_smmu_global_map.h"

#if defined(VENICE_TOUCH_HOST_TEST)

#include <stdio.h>
#if defined(VENICE_TOUCH_HOST_GPI_SIM)
#include <dlfcn.h>
#include <pthread.h>
#endif

static inline uint32_t
vt_mmio_rd32(uintptr_t base, uint64_t phys_base, uint32_t offset)
{
	(void)base;
	return venice_touch_host_mmio_rd32(phys_base + (uint64_t)offset);
}

static inline void
vt_mmio_wr32(uintptr_t base, uint64_t phys_base, uint32_t offset, uint32_t value)
{
	(void)base;
	venice_touch_host_mmio_wr32(phys_base + (uint64_t)offset, value);
}

static inline uintptr_t
vt_map_mmio(uint64_t phys_addr, uint64_t size)
{
	(void)size;
	return (uintptr_t)phys_addr;
}

static inline uintptr_t
vt_map_wcomb(uint64_t phys_addr, uint64_t size)
{
	(void)size;
	return (uintptr_t)venice_touch_host_cmd_db_ptr(phys_addr);
}

static inline uint64_t
vt_kvtophys(const void *ptr)
{
	return venice_touch_host_kvtophys(ptr);
}

static inline void
vt_dcache_flush(const void *ptr, size_t len)
{
	(void)ptr;
	(void)len;
}

static inline void
vt_rpmh_lock(void)
{
}

static inline void
vt_rpmh_unlock(void)
{
}

static inline void
vt_udelay(uint32_t us)
{
	venice_touch_host_udelay(us);
}

static inline bool
vt_get_boot_arg_u32(const char *name, uint32_t *out_val)
{
	return venice_touch_host_boot_arg_u32(name, out_val);
}

static inline uint64_t
vt_now_us(void)
{
	return venice_touch_host_now_us();
}

static inline uint64_t
vt_mach_abs_time(void)
{
	return venice_touch_host_now_us() * 1000ull;
}

static inline uint64_t
vt_abs_to_us(uint64_t abs)
{
	return abs / 1000ull;
}

static inline void
vt_touch_post(uint32_t type, uint32_t finger, uint32_t x, uint32_t y)
{
	venice_touch_host_touch_post(type, finger, x, y);
}

static inline void
vt_hid_post(uint32_t type, uint32_t device, uint64_t time, const void *data, uint32_t length)
{
	venice_touch_host_hid_post(type, device, time, data, length);
}

static void
vt_log_str(const char *line)
{
	venice_touch_host_log(line);
}

__attribute__((weak)) int
venice_touch_host_irq_attach(uint32_t intid, bool edge,
                             void (*handler)(void *ctx, uint32_t intid), void *ctx)
{
	(void)intid;
	(void)edge;
	(void)handler;
	(void)ctx;
	return -4; /* KERN_INVALID_ARGUMENT (ESPI unsupported by default) */
}

__attribute__((weak)) void
venice_touch_host_irq_detach(uint32_t intid)
{
	(void)intid;
}

__attribute__((weak)) void
venice_touch_host_irq_wakeup(void)
{
}

__attribute__((weak)) int
venice_screen_sm_event(uint32_t evt)
{
	(void)evt;
	return 0;
}

__attribute__((weak)) int
venice_screen_sm_is_screen_off(void)
{
	return 0;
}

static inline int
vt_irq_spi_attach(uint32_t intid, bool edge, void (*handler)(void *ctx, uint32_t intid), void *ctx)
{
	return venice_touch_host_irq_attach(intid, edge, handler, ctx);
}

static inline void
vt_irq_spi_detach(uint32_t intid)
{
	venice_touch_host_irq_detach(intid);
}

static inline void
vt_irq_wakeup(void *event)
{
	(void)event;
	venice_touch_host_irq_wakeup();
}

#elif defined(KERNEL)

#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_wcomb(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
extern void hakios_rpmh_lock(void);
extern void hakios_rpmh_unlock(void);
extern void loader_log_line(const char *line);
extern void IOSleep(unsigned int milliseconds);
extern kern_return_t thread_terminate(thread_t thread);
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge,
                                       void (*handler)(void *context, uint32_t intid),
                                       void *context);
extern void gic_v3_spi_detach(uint32_t intid);
extern void venice_dvfs_input(unsigned source);
extern void hakios_touch_post(uint32_t type, uint32_t finger, uint32_t x, uint32_t y);
extern void hakios_hid_post(uint32_t type, uint32_t device, uint64_t time,
                            const void *data, uint32_t length);
extern int  venice_screen_sm_event(uint32_t evt);
extern int  venice_screen_sm_is_screen_off(void);

static inline int
vt_irq_spi_attach(uint32_t intid, bool edge, void (*handler)(void *ctx, uint32_t intid), void *ctx)
{
	return (int)gic_v3_spi_attach(intid, edge, handler, ctx);
}

static inline void
vt_irq_spi_detach(uint32_t intid)
{
	gic_v3_spi_detach(intid);
}

static inline void
vt_irq_wakeup(void *event)
{
	(void)thread_wakeup((event_t)event);
}

#if defined(KERNEL)
static inline void
vt_irq_wait_ms(void *event, uint32_t ms)
{
	if (ms == 0u) {
		return;
	}
	(void)assert_wait_timeout((event_t)event, THREAD_UNINT, ms, NSEC_PER_MSEC);
	(void)thread_block(THREAD_CONTINUE_NULL);
}
#endif

static uint32_t __attribute__((noinline))
vt_exact_rd32(uintptr_t addr)
{
	uint32_t value = 0u;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (addr) : "memory");
	return value;
}

static void __attribute__((noinline))
vt_exact_wr32(uintptr_t addr, uint32_t value)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (addr) : "memory");
}

static inline uint32_t
vt_mmio_rd32(uintptr_t base, uint64_t phys_base, uint32_t offset)
{
	(void)phys_base;
	return vt_exact_rd32(base + (uintptr_t)offset);
}

static inline void
vt_mmio_wr32(uintptr_t base, uint64_t phys_base, uint32_t offset, uint32_t value)
{
	(void)phys_base;
	__asm__ volatile ("dsb sy" ::: "memory");
	vt_exact_wr32(base + (uintptr_t)offset, value);
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline uintptr_t
vt_map_mmio(uint64_t phys_addr, uint64_t size)
{
	return (uintptr_t)ml_io_map((vm_offset_t)phys_addr, (vm_size_t)size);
}

static inline uintptr_t
vt_map_wcomb(uint64_t phys_addr, uint64_t size)
{
	return (uintptr_t)ml_io_map_wcomb((vm_offset_t)phys_addr, (vm_size_t)size);
}

static inline uint64_t
vt_kvtophys(const void *ptr)
{
	return kvtophys((vm_offset_t)ptr);
}

static inline void
vt_dcache_flush(const void *ptr, size_t len)
{
	FlushPoC_DcacheRegion((vm_offset_t)ptr, len);
}

static inline void
vt_rpmh_lock(void)
{
	hakios_rpmh_lock();
}

static inline void
vt_rpmh_unlock(void)
{
	hakios_rpmh_unlock();
}

static inline void
vt_udelay(uint32_t us)
{
	delay_for_interval(us, NSEC_PER_USEC);
}

static inline bool
vt_get_boot_arg_u32(const char *name, uint32_t *out_val)
{
	return PE_parse_boot_argn(name, out_val, (int)sizeof(*out_val)) != 0;
}

static inline uint64_t
vt_now_us(void)
{
	uint64_t ns = 0u;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000ull;
}

static inline uint64_t
vt_mach_abs_time(void)
{
	return mach_absolute_time();
}

static inline uint64_t
vt_abs_to_us(uint64_t abs)
{
	uint64_t ns = 0u;

	absolutetime_to_nanoseconds(abs, &ns);
	return ns / 1000ull;
}

static inline void
vt_touch_post(uint32_t type, uint32_t finger, uint32_t x, uint32_t y)
{
	venice_dvfs_input(1u);
	hakios_touch_post(type, finger, x, y);
}

static inline void
vt_hid_post(uint32_t type, uint32_t device, uint64_t time, const void *data, uint32_t length)
{
	hakios_hid_post(type, device, time, data, length);
}

static void
vt_log_str(const char *line)
{
	loader_log_line(line);
	printf("%s", line);
}

#else
#error "Define either VENICE_TOUCH_HOST_TEST or KERNEL"
#endif

/* ========================================================================== */
/* Small, dc-zva-free, SIMD-free byte utilities                               */
/* ========================================================================== */

#if defined(VENICE_TOUCH_HOST_GPI_SIM)
/* ---- v42: dispatch real vendor Qualcomm gpi.ko / spi-geni-qcom.ko on a shim ------ */
extern void vt_gpi_sim_set_paths(const char *gpi_ko, const char *spi_ko,
                                 const char *dtb_path, const char *spi_node);
extern int  vt_gpi_sim_gpi_dmas(const char *node, int *out_ch0, int *out_gpii);
extern int  vt_gpi_sim_xfer(const uint8_t *tx, uint32_t xfer_len, uint8_t *rx);
extern void vt_gpi_sim_bringup(const char *gpi_ko, const char *spi_ko,
                               const char *dtb_path, const char *spi_node);
extern void vt_gpi_sim_thread_pause(void);
extern void vt_gpi_sim_thread_resume(void);
extern int  vt_gpi_sim_mode(void);
extern int  vt_gpi_sim_get_gpii(void);
extern const char *vt_gpi_sim_last_err(void);
extern const char *vt_gpi_sim_path_gpi;
extern const char *vt_gpi_sim_path_spi;
extern const char *vt_gpi_sim_path_dtb;
extern const char *vt_gpi_sim_path_node;

#define VT_GPI_SIM_OBS_SLOTS 512u
struct vt_gpi_sim_obs {
	pthread_t                    thread;
	bool                         started;
	pthread_mutex_t              lock;
	uint64_t                     tre_pa[VT_GPI_SIM_OBS_SLOTS];
	uint32_t                     tre_dw[VT_GPI_SIM_OBS_SLOTS][4];
	uint32_t                     n;
};
static struct vt_gpi_sim_obs g_vt_gpi_sim_obs;

static void
vt_gpi_sim_record_tre(uint64_t pa, const void *buf)
{
	const uint8_t *b = (const uint8_t *)buf;
	pthread_mutex_lock(&g_vt_gpi_sim_obs.lock);
	uint32_t slot = g_vt_gpi_sim_obs.n;
	if (slot < VT_GPI_SIM_OBS_SLOTS) {
		g_vt_gpi_sim_obs.tre_pa[slot] = pa;
		for (uint32_t i = 0u; i < 4u; i++) {
			uint32_t v = 0u;
			for (uint32_t j = 0u; j < 4u; j++) {
				v |= (uint32_t)b[i * 4u + j] << (8u * j);
			}
			g_vt_gpi_sim_obs.tre_dw[slot][i] = v;
		}
		g_vt_gpi_sim_obs.n = slot + 1u;
	}
	pthread_mutex_unlock(&g_vt_gpi_sim_obs.lock);
}

/* Called by venice_gpi_sim.c's hardware engine for every TRE it fetches. */
void
vt_gpi_sim_observe_tre(uint64_t pa, const void *tre16)
{
	vt_gpi_sim_record_tre(pa, tre16);
}

static void *
vt_gpi_sim_thread(void *arg)
{
	(void)arg;
	vt_gpi_sim_bringup(vt_gpi_sim_path_gpi, vt_gpi_sim_path_spi,
	                   vt_gpi_sim_path_dtb, vt_gpi_sim_path_node);
	return NULL;
}
#endif /* VENICE_TOUCH_HOST_GPI_SIM */


static inline void
vt_zero(void *dst, size_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dst;

	for (size_t i = 0u; i < len; i++) {
		d[i] = 0u;
	}
}

static inline void
vt_copy(void *dst, const void *src, size_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;

	for (size_t i = 0u; i < len; i++) {
		d[i] = s[i];
	}
}

static inline uint32_t
vt_rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static bool
vt_bytes_all_blank(const uint8_t *buf, size_t len)
{
	bool all_zero = true;
	bool all_ff = true;

	if (!buf || len == 0u) {
		return true;
	}
	for (size_t i = 0u; i < len; i++) {
		if (buf[i] != 0x00u) {
			all_zero = false;
		}
		if (buf[i] != 0xffu) {
			all_ff = false;
		}
	}
	return all_zero || all_ff;
}

static bool
vt_reg_looks_dead(uint32_t v)
{
	return v == 0x00000000u || v == 0xffffffffu || v == 0xdeadbeefu;
}

static bool
vt_cbcr_is_on(uint32_t cbcr)
{
	return (cbcr != 0xffffffffu) && ((cbcr & VENICE_GCC_CBCR_CLK_OFF) == 0u);
}

/* ========================================================================== */
/* MiniIOHIDResource / /dev/hakios-hid Virtual Multitouch Descriptor          */
/* ========================================================================== */

static const char vt_hid_xml_props[] =
	"<dict>"
	"<key>Product</key><string>Goodix GT9926 Touch</string>"
	"<key>Transport</key><string>SPI</string>"
	"<key>VendorID</key><integer>10182</integer>"
	"<key>ProductID</key><integer>39206</integer>"
	"<key>PrimaryUsagePage</key><integer>13</integer>"
	"<key>PrimaryUsage</key><integer>4</integer>"
	"<key>ReportDescriptor</key>"
	"<data>"
	"BQ0JBKEBhQEJVBUAJQp1CJUBgQIFDQkioQIJQhUAJQF1AZUBgQIJUXUHlQElf4ECBQEJMAkx"
	"J///AAA1AEf//wAAdRCVAoECwAUNCSKhAglCFQAlAXUBlQGBAglRdQeVASV/gQIFAQkwCTEn"
	"//8AADUAR///AAB1EJUCgQLABQ0JIqECCUIVACUBdQGVAYECCVF1B5UBJX+BAgUBCTAJMSf/"
	"/wAANQBH//8AAHUQlQKBAsAFDQkioQIJQhUAJQF1AZUBgQIJUXUHlQElf4ECBQEJMAkxJ///"
	"AAA1AEf//wAAdRCVAoECwAUNCSKhAglCFQAlAXUBlQGBAglRdQeVASV/gQIFAQkwCTEn//8A"
	"ADUAR///AAB1EJUCgQLABQ0JIqECCUIVACUBdQGVAYECCVF1B5UBJX+BAgUBCTAJMSf//wAA"
	"NQBH//8AAHUQlQKBAsAFDQkioQIJQhUAJQF1AZUBgQIJUXUHlQElf4ECBQEJMAkxJ///AAA1"
	"AEf//wAAdRCVAoECwAUNCSKhAglCFQAlAXUBlQGBAglRdQeVASV/gQIFAQkwCTEn//8AADUA"
	"R///AAB1EJUCgQLABQ0JIqECCUIVACUBdQGVAYECCVF1B5UBJX+BAgUBCTAJMSf//wAANQBH"
	"//8AAHUQlQKBAsAFDQkioQIJQhUAJQF1AZUBgQIJUXUHlQElf4ECBQEJMAkxJ///AAA1AEf/"
	"/wAAdRCVAoECwAUNCVUVCiUKdQiVAbECwA=="
	"</data>"
	"</dict>";

const char *
venice_touch_hid_xml_props(size_t *out_len)
{
	if (out_len) {
		*out_len = sizeof(vt_hid_xml_props);
	}
	return vt_hid_xml_props;
}

/* ========================================================================== */
/* cmd-db & RPMh Layout Definitions                                           */
/* ========================================================================== */

struct vt_cmd_db_slave {
	uint16_t id;
	uint16_t header_offset;
	uint16_t data_offset;
	uint16_t count;
	uint16_t version;
	uint16_t reserved[3];
};

struct vt_cmd_db_header {
	uint32_t               version;
	uint8_t                magic[4];
	struct vt_cmd_db_slave slave[VENICE_CMD_DB_SLAVES];
	uint32_t               checksum;
	uint32_t               reserved;
	uint8_t                data[];
};

struct vt_cmd_db_entry {
	char     id[8];
	uint32_t priority[2];
	uint32_t address;
	uint16_t length;
	uint16_t offset;
};

struct vt_rpmh_layout {
	uint32_t wait;
	uint32_t control;
	uint32_t status;
	uint32_t cmd_enable;
	uint32_t msgid;
	uint32_t stride;
};

struct vt_gpi_tre {
	uint32_t dw[4];
};

/* v43: SE registers touched by geni_se_select_gpi_mode (qcom-geni-se.c:438-456) plus the
 * v42 CGC_CTRL/OUTPUT_CTRL writes; saved before GPI mode and restored on teardown. */
struct vt_gpi_se_save {
	uint32_t dma_mode_en;  /* 0x258 geni-se.h:97 */
	uint32_t gsi_event_en; /* 0xe18 geni-se.h:151 */
	uint32_t m_irq_en;     /* 0x614 geni-se.h:101 */
	uint32_t se_irq_en;    /* 0xe1c geni-se.h:152 */
	uint32_t cgc;          /* 0x028 qcom-geni-se.c:205 */
	uint32_t out_ctrl;     /* 0x024 geni-se.h:87 */
};

/* Single 16 KiB-aligned contiguous DMA region (guaranteed 1 physical page in XNU).
 * Stock gpi.ko ring geometry: EV=256 (4096 B, +0x0000), TX=64 (1024 B, +0x1000),
 * RX=64 (1024 B, +0x1400), tx_buf=2048 B (+0x1800), rx_buf=2048 B (+0x2000).
 * Total 0x2800 = 10,240 B <= 16,384 B; no ring or buffer crosses a 4 KiB boundary. */
#define VT_GPI_EV_SLOTS 256u
#define VT_GPI_EV_MASK  (VT_GPI_EV_SLOTS - 1u)
#define VT_GPI_CH_SLOTS 64u
#define VT_GPI_CH_MASK  (VT_GPI_CH_SLOTS - 1u)

struct vt_gpi_dma_area {
	struct vt_gpi_tre ev_ring[VT_GPI_EV_SLOTS];
	struct vt_gpi_tre tx_ring[VT_GPI_CH_SLOTS];
	struct vt_gpi_tre rx_ring[VT_GPI_CH_SLOTS];
	uint8_t           tx_buf[VENICE_GPI_DMA_BUF_LEN];
	uint8_t           rx_buf[VENICE_GPI_DMA_BUF_LEN];
};

_Static_assert(sizeof(struct vt_gpi_dma_area) <= 16384u,
               "vt_gpi_dma_area must fit in a single 16 KiB physical page");

static struct vt_gpi_dma_area g_vt_dma __attribute__((aligned(16384)));

/* Static 3-level 4 KiB Stage-1 page table (3 x 4 KiB = 12 KiB) for APPS SMMU */
struct vt_gpi_pt_area {
	uint64_t l1[512];
	uint64_t l2[512];
	uint64_t l3[512];
};

_Static_assert(sizeof(struct vt_gpi_pt_area) == 12288u,
               "vt_gpi_pt_area must be exactly three 4 KiB pages");

static struct vt_gpi_pt_area g_vt_pt __attribute__((aligned(16384)));

/* ========================================================================== */
/* Driver State (static, zero dynamic allocation, zero STARTUP constructors)  */
/* ========================================================================== */

struct vt_contact_slot {
	bool     down;
	bool     seen;
	uint32_t x;
	uint32_t y;
	/* v55: lift-off rapid-decay centroid freeze / velocity hold state */
	int32_t  last_energy;
	int32_t  prev_step_x;
	int32_t  prev_step_y;
	uint64_t prev_dt_us;
	uint8_t  liftoff_freeze_cnt;
	bool     liftoff_seen;
};

struct vt_gcc_vote_state {
	bool     active;
	bool     rcg_modified;
	uint64_t gcc_phys;
	uint32_t vote_reg_off;
	uint32_t vote_mask;
	uint32_t saved_vote;
	uint32_t cmd_rcgr_off;
	uint32_t saved_cfg_rcgr;
};

struct vt_dma_mode_save {
	bool     active;
	uint64_t se_phys;
	uint32_t saved_dma_en;
};

struct vt_tlmm_pin_save {
	uint32_t pin;
	uint32_t cfg;
	uint32_t io;
};

struct vt_probe_id_save {
	bool                    tlmm_saved;
	struct vt_tlmm_pin_save pins[6]; /* rst(122), irq(158), spi48..51 */
	bool                    l10_voted;
	bool                    l2_voted;
	uint32_t                l10_addr;
	uint32_t                l2_addr;
};

struct vt_driver_state {
	bool                           initialized;
	bool                           leaving;
	bool                           poll_thread_started;
	bool                           poll_thread_exited;
	bool                           hid_registered;
	struct venice_touch_config     cfg;
	struct venice_touch_probe_info info;
	struct venice_touch_bridge_stats stats;
	struct vt_gcc_vote_state       vote_state;
	struct vt_dma_mode_save        dma_save;
	struct vt_probe_id_save        id_save;

	uintptr_t                      tlmm_va;
	uint64_t                       tlmm_mapped_pa;
	uintptr_t                      gcc_va;
	uint64_t                       gcc_mapped_pa;
	uintptr_t                      spmi_core_va;
	uint64_t                       spmi_core_mapped_pa;
	uintptr_t                      spmi_map_va;
	uint64_t                       spmi_map_mapped_pa;
	uintptr_t                      spmi_obs_va;
	uint64_t                       spmi_obs_mapped_pa;
	uintptr_t                      cmd_db_va;
	uint64_t                       cmd_db_mapped_pa;
	uintptr_t                      rsc_va;
	uint64_t                       rsc_mapped_pa;
	uintptr_t                      gpi_va;
	uint64_t                       gpi_mapped_pa;
	uintptr_t                      smmu_va;
	uint64_t                       smmu_mapped_pa;
	uintptr_t                      wrap_va;
	uint64_t                       wrap_mapped_pa;
	uintptr_t                      se_va;
	uint64_t                       se_mapped_pa;

	struct vt_contact_slot         contacts[GT9926_MAX_TOUCHES];
	uint8_t                        tx_buf[GT9926_THP_SPI_BUF_BYTES];
	uint8_t                        rx_buf[GT9926_THP_SPI_BUF_BYTES];
	uint8_t                        ic_info_buf[GT9926_IC_INFO_MAX_LEN];
	uint8_t                        report_buf[GT9926_MAX_REPORT_LEN];

	/* Stage D3b-v14 private fields (keep probe_info & bridge_stats ABI identical to v13) */
	bool                           raw_cmd_attempted;
	int32_t                        raw_cmd_rc;
	uint8_t                        raw_cmd_ack;
	bool                           coord_val_set;
	uint8_t                        coord_val;
	uint8_t                        empty_int_en;
	bool                           empty_int_attempted;
	int32_t                        empty_int_rc;
	uint8_t                        empty_int_ack;
	uint32_t                       recoveries;
	uint64_t                       last_recover_us;
	uint32_t                       alive_logs;
	uint32_t                       pt_logs;
	uint32_t                       raw_logs;

	/* Stage D3b-v15 boot-arg THP config (reset ONLY in venice_touch_init) */
	bool                           thp_enabled;
	uint8_t                        thp_pol_override;
	uint16_t                       thp_thresh_override;
	uint8_t                        thp_layout;
	bool                           thp_swap_xy;
	uint8_t                        thp_bb_us_override;
	bool                           thp_flip_x_set;
	bool                           thp_flip_y_set;
	uint8_t                        thp_flip_x;
	uint8_t                        thp_flip_y;
	uint8_t                        thp_src_override;
	uint16_t                       thp_off_override;
	bool                           thp_off_set;

	/* Stage D3b-v15 parsed ic_info v2 private fields (reset in venice_touch_probe) */
	uint8_t                        ic_drv_num;
	uint8_t                        ic_sen_num;
	uint16_t                       ic_frame_head_len;
	uint32_t                       ic_mutual_diff_addr;
	uint32_t                       ic_mutual_ref_addr;
	uint32_t                       ic_self_raw_addr;
	uint32_t                       ic_self_diff_addr;

	/* Stage D3b-v15/v16 fast bit-bang & THP runtime state (reset in venice_touch_probe) */
	uint8_t                        thp_bb_delay_us;
	uint8_t                        thp_bb_mode;
	bool                           thp_bb_fast_ok;
	uint8_t                        thp_active_src;
	uint16_t                       thp_mat_off;
	uint16_t                       thp_expected_flen;
	bool                           thp_loc_done;
	uint32_t                       thp_torn_drops;
	uint32_t                       thp_single_cell_drops;
	uint32_t                       thp_row_tear_drops;
	uint32_t                       thp_recal_count;
	uint32_t                       thp_hdr_retries;
	uint32_t                       thp_stuck_frames;
	bool                           thp_mdiff_mid_logged;
	bool                           thp_mdiff_touch_logged;
	uint8_t                        thp_last_seq;
	bool                           thp_has_seq;
	uint8_t                        thp_auto_pol;
	uint32_t                       thp_frames_ok;
	uint32_t                       thp_frames_bad_hdr;
	uint32_t                       thp_frames_bad_cksum;
	uint32_t                       thp_stalls;
	uint32_t                       thp_kicks;
	uint32_t                       thp_cal_frames;
	bool                           thp_cal_done;
	int32_t                        thp_noise_floor;
	int32_t                        thp_cal_max_delta;
	uint32_t                       thp_last_read_us;
	uint32_t                       v21_full, v21_roi, v21_expand, v21_checked, v21_rejected;
	uint32_t                       v21_stale, v21_full_us, v21_roi_us;
	uint32_t                       v22_budget, v22_pass, v22_weak, v22_strong, v22_quiet;
	bool                           v22_hold;
	bool                           no_sparse;
	int32_t                        swipe_vx, swipe_vy;
	uint32_t                       swipe_continued, swipe_split;
	uint32_t                       scan_parity, scan_bytes, sparse_n, sparse_us;
	uint32_t                       scan_n, scan_us, scan_bus, scan_roi_n, scan_roi_us;
	uint8_t                        v21_run, v21_row, v22_col;
	bool                           v21_track, v21_no_roi;
	struct {
		bool     valid;
		uint8_t  br;
		uint8_t  bc;
		uint8_t  hits;
		uint16_t raw_x;
		uint16_t raw_y;
		uint32_t nx;
		uint32_t ny;
		uint16_t peak_w;
		uint64_t first_us;
	} v32_pending[GT9926_THP_MAX_PEAKS];
	uint32_t                       v32_pending_n;
	uint32_t                       v32_debounce_drops;
	uint32_t                       v32_seq_tears;
	uint8_t                        v33_gpi_probe;
	bool                           ic_has_exact_mat_off;
	uint16_t                       ic_exact_hdr_len;
	uint16_t                       ic_exact_mat_off;
	int32_t                        v33_mad_nf;
	int32_t                        v33_th_up;
	int32_t                        v33_th_dn;
	uint32_t                       v33_ck_hdr_ok;
	uint32_t                       v33_ck_hdr_tot;
	uint32_t                       v33_ck_body_ok;
	uint32_t                       v33_ck_body_tot;
	bool                           v33_last_seq_torn;
	struct thp_v33_drop_stats      v33_drops;
	uint32_t                       v37_seq_retries;
	uint32_t                       v37_rereads_skipped;
	uint16_t                       v39_scan_row_mask;
	int32_t                        v33_base_q8[GT9926_THP_MAX_CELLS];
	int32_t                        v33_scratch[GT9926_THP_MAX_CELLS];
	uint8_t                        v33_labels[GT9926_THP_MAX_CELLS];
	struct thp_v33_euro_state      v33_euro_x[THP_V33_MAX_CONTACTS];
	struct thp_v33_euro_state      v33_euro_y[THP_V33_MAX_CONTACTS];
	uint64_t                       v33_euro_ts[THP_V33_MAX_CONTACTS];
	struct thp_follow_axis         follow_x[THP_V33_MAX_CONTACTS];
	struct thp_follow_axis         follow_y[THP_V33_MAX_CONTACTS];
	bool                           follow_disabled;
	/* v35 Tier 2: opt-in venice_touch_gpi_dma=1 8 MHz gpi_dma4 SPI DMA state */
	bool                           gpi_dma_req;
	bool                           gpi_dma_active;
	bool                           gpi_dma_fallback;
	bool                           gpi_dma_smmu_mod;
	bool                           gpi_dma_smmu_restored;
	bool                           gpi_dma_tlmm_saved;
	bool                           gpi_dma_geni_saved;
	int32_t                        gpi_dma_smr_idx;
	int32_t                        gpi_dma_cb_idx;
	uint32_t                       gpi_dma_cb_off;
	uint32_t                       gpi_dma_saved_smr;
	uint32_t                       gpi_dma_saved_s2cr;
	uint32_t                       gpi_dma_saved_sctlr;
	uint32_t                       gpi_dma_active_s2cr;
	uint64_t                       gpi_dma_iova_base;
	uint32_t                       gpi_dma_sgfsr;
	uint32_t                       gpi_dma_cbfsr;
	uint64_t                       gpi_dma_cbfar;
	uint32_t                       gpi_dma_ev_code_last;   /* v43: last xfer_compl_event code (gpi.c:242-249) */
	uint32_t                       gpi_dma_errlog_last;
	struct vt_gpi_se_save          gpi_dma_se;              /* v43: SE regs saved before GPI mode */
	uint32_t                       gpi_dma_rp_only;         /* v43: completions seen only via RING_RP */
	uint32_t                       gpi_dma_ev_errs;         /* v43: events with code 16 (UNEXP_ERR) */
	bool                           gpi_ro_req;              /* v43: venice_touch_gpi_ro=1 */
	bool                           gpi_ro_ran;              /* v43: RO probe is run once per boot */
	uint32_t                       gpi_dma_delay_s;         /* v44: venice_touch_gpi_delay_s=<N> */
	bool                           gpi_dma_delayed_tried;   /* v44: run delayed stream_init once */
	bool                           gpi_dma_xfer_trace;      /* v44: breadcrumb first xfer */
	uint32_t                       gpi_dma_diag;            /* v45: venice_touch_gpi_diag bitmask */
	int32_t                        gpi_dma_smr2_idx;        /* v45: optional SID 0x123 SMR slot */
	uint32_t                       gpi_dma_saved_smr2;
	uint32_t                       gpi_dma_saved_s2cr2;
	bool                           gpi_dma_smr2_mod;
	uint32_t                       gpi_dma_cbar_rb;
	uint32_t                       gpi_dma_cba2r_rb;
	uint32_t                       gpi_dma_sctlr_rb;
	uint64_t                       gpi_dma_ttbr0_rb;
	struct vt_tlmm_pin_save        gpi_dma_pins[4];
	int32_t                        gpi_dma_init_rc;
	uint32_t                       gpi_dma_div;
	uint32_t                       gpi_dma_tx_wp;
	uint32_t                       gpi_dma_rx_wp;
	uint32_t                       gpi_dma_ev_idx;
	uint32_t                       gpi_dma_ev_cnt;
	uint32_t                       gpi_dma_last_xfer_us;
	uint32_t                       gpi_dma_errs;
	uint32_t                       gpi_dma_consec_err;
	uint32_t                       gpi_dma_ck_hdr_ok;
	uint32_t                       gpi_dma_ck_hdr_tot;
	uint32_t                       gpi_dma_ck_body_ok;
	uint32_t                       gpi_dma_ck_body_tot;
	uint32_t                       gpi_dma_ck_retries;
	uint32_t                       gpi_dma_ck_retry_ok;
	uint32_t                       gpi_dma_ck_both_bad;
	uint32_t                       gpi_dma_seq_mismatch;
	uint32_t                       gpi_dma_xfer_max_us;
	uint32_t                       gpi_dma_bad_logs;
	uint32_t                       v47_dma_retries_cfg;
	uint32_t                       v47_deb_n_cfg;
	uint32_t                       v47_deb_ms_cfg;
	bool                           v47_deb_ms_set;
	uint32_t                       v47_jitter_cfg;
	bool                           v47_jitter_set;
	uint32_t                       v47_palm_area_cfg;
	uint32_t                       v47_edge_ene_cfg;
	uint32_t                       v47_jitter_suppressed;
	uint32_t                       v47_palm_drops;
	uint32_t                       v47_edge_deb_drops;
	uint32_t                       v47_fast_birth_blocked;
	/* v48: opt-in GPIO 158 TLMM + GIC SPI/ESPI IRQ-woken dispatch */
	uint32_t                       irq_mode;
	uint32_t                       irq_trig;
	uint32_t                       irq_intid;
	uint32_t                       irq_poll_ms;
	uint32_t                       irq_hb_ms;
	bool                           irq_tlmm_saved;
	bool                           irq_tlmm_modified;
	bool                           irq_gic_attached;
	bool                           irq_hw_active;
	bool                           irq_fallback_latch;
	bool                           irq_quiesce_verified;
	bool                           irq_ro_ran;
	int32_t                        irq_attach_rc;
	uint32_t                       irq_saved_cfg;
	uint32_t                       irq_saved_intr_cfg;
	uint32_t                       irq_saved_intr_status;
	uint32_t                       irq_ro_cfg;
	uint32_t                       irq_ro_inout;
	uint32_t                       irq_ro_intr_cfg;
	uint32_t                       irq_ro_intr_st;
	volatile uint32_t              irq_pending;
	volatile uint32_t              irq_hw_cnt;
	volatile uint32_t              irq_spurious_cnt;
	uint32_t                       irq_wake_cnt;
	uint32_t                       irq_hb_wake_cnt;
	uint32_t                       irq_wait_event;
	/* v50: PDC direct-SPI & read-only GICD diagnostic peek state */
	uintptr_t                      pdc_va;
	uintptr_t                      gicd_va;
	bool                           irq_use_pdc;
	bool                           irq_pdc_saved;
	bool                           irq_pdc_modified;
	uint32_t                       irq_saved_pdc_en;
	uint32_t                       irq_saved_pdc_cfg;
	uint32_t                       irq_last_set_icfg;
	uint32_t                       irq_diag_first_done;
	uint32_t                       irq_diag_timeout_done;
	/* v52: opt-in venice_screen_sm=1 non-destructive LP suspend/resume + PDC126/double-tap wake */
	bool                           screen_sm_enabled;
	bool                           screen_sm_wake_on_tap;
	bool                           screen_lp_active;
	bool                           irq_pdc_v32_ok;
	uint32_t                       irq_pdc_version;
	volatile uint32_t              screen_lp_pdc_wake_pending;
	uint32_t                       screen_lp_enter_cnt;
	uint32_t                       screen_lp_exit_cnt;
	uint32_t                       screen_lp_suppressed_cnt;
	uint32_t                       screen_lp_wake_cnt;
	uint32_t                       screen_lp_pdc_wake_cnt;
	uint32_t                       screen_lp_dtap_cnt;
	bool                           screen_lp_tap_down;
	uint64_t                       screen_lp_tap_down_us;
	uint32_t                       screen_lp_tap_down_x;
	uint32_t                       screen_lp_tap_down_y;
	uint64_t                       screen_lp_last_tap_us;
	uint32_t                       screen_lp_last_tap_x;
	uint32_t                       screen_lp_last_tap_y;
	bool                           gpi_dma_logged_init;
	uint32_t                       thp_logs;
	uint32_t                       thp_touch_logs;
	uint32_t                       thp_ck_logs;
	bool                           thp_hdr_logged;
	/* v55: full-scan control, irq_ts alignment, lift-off & single-row telemetry */
	bool                           v55_full_scan;
	uint32_t                       v55_full_scan_cnt;
	uint32_t                       v55_single_row_births;
	uint32_t                       v55_fast_single_row_births;
	uint32_t                       v55_liftoff_freeze_cnt;
	uint32_t                       v55_liftoff_velhold_cnt;
	uint32_t                       v55_smmu_cb_cbar_skipped;
	uint32_t                       v55_gpi_log_errs;
	uint32_t                       v55_gpi_log_sgfsr;
	uint32_t                       v55_gpi_log_cbfsr;
	uint32_t                       v55_gpi_log_both_bad;
	uint32_t                       v55_gpi_log_retries;
	bool                           v55_gpi_log_fallback;
	volatile uint64_t              irq_ts_abs;
	volatile uint64_t              irq_ts_us;
	uint64_t                       frame_ts_abs;
	uint64_t                       last_hid_ts_abs;
	bool                           frame_has_irq_ts;
	bool                           frame_ts_from_thread;
	uint32_t                       irq_ts_aligned_cnt;
	uint8_t                        thp_frame_buf[GT9926_THP_MAX_FRAME_LEN];
	int32_t                        thp_base_q4[GT9926_THP_MAX_CELLS];
	int32_t                        thp_delta_buf[GT9926_THP_MAX_CELLS];
	uint8_t                        thp_suppressed[GT9926_THP_MAX_CELLS];
};

_Static_assert(sizeof(struct venice_touch_probe_info) == 1016u, "probe_info ABI must stay 1016 B");
_Static_assert(sizeof(struct venice_touch_bridge_stats) == 120u, "bridge_stats ABI must stay 120 B");

static struct vt_driver_state g_vt;

/* ========================================================================== */
/* Configuration Defaults                                                     */
/* ========================================================================== */

static void
vt_apply_se_clock_mapping(struct venice_touch_config *cfg)
{
	if (cfg->se_phys == VENICE_TOUCH_PHYS_QUP4_SE0_FDT) {
		cfg->qup_wrap_phys      = VENICE_TOUCH_PHYS_QUP4_WRAP;
		cfg->gpi_dma_phys       = VENICE_TOUCH_PHYS_GPI_DMA4;
		cfg->gcc_se_cbcr_off    = VENICE_GCC_QUP4_S0_CBCR;
		cfg->gcc_m_ahb_cbcr_off = VENICE_GCC_QUP4_M_AHB_CBCR;
		cfg->gcc_s_ahb_cbcr_off = VENICE_GCC_QUP4_S_AHB_CBCR;
		cfg->gcc_cmd_rcgr_off   = VENICE_GCC_QUP4_S0_CMD_RCGR;
		cfg->gcc_vote_reg_off   = VENICE_GCC_QUP4_VOTE_REG;
		cfg->gcc_vote_mask      = VENICE_GCC_QUP4_VOTE_MASK;
	} else if (cfg->se_phys == VENICE_TOUCH_PHYS_QUP1_SE0_FDT) {
		cfg->qup_wrap_phys      = VENICE_TOUCH_PHYS_QUP1_WRAP;
		cfg->gpi_dma_phys       = 0u;
		cfg->gcc_se_cbcr_off    = VENICE_GCC_QUP1_S0_CBCR;
		cfg->gcc_m_ahb_cbcr_off = VENICE_GCC_QUP1_M_AXI_CBCR;
		cfg->gcc_s_ahb_cbcr_off = VENICE_GCC_QUP1_S_AHB_CBCR;
		cfg->gcc_cmd_rcgr_off   = VENICE_GCC_QUP1_S0_CMD_RCGR;
		cfg->gcc_vote_reg_off   = VENICE_GCC_QUP1_VOTE_REG;
		cfg->gcc_vote_mask      = VENICE_GCC_QUP1_VOTE_MASK;
	} else if (cfg->se_phys == VENICE_TOUCH_PHYS_QUP4_SE0) {
		cfg->qup_wrap_phys      = VENICE_TOUCH_PHYS_QUP2_WRAP;
		cfg->gpi_dma_phys       = 0u;
		cfg->gcc_se_cbcr_off    = VENICE_GCC_QUP2_S0_CBCR;
		cfg->gcc_m_ahb_cbcr_off = VENICE_GCC_QUP2_M_AHB_CBCR;
		cfg->gcc_s_ahb_cbcr_off = VENICE_GCC_QUP2_S_AHB_CBCR;
		cfg->gcc_cmd_rcgr_off   = VENICE_GCC_QUP2_S0_CMD_RCGR;
		cfg->gcc_vote_reg_off   = VENICE_GCC_QUP2_VOTE_REG;
		cfg->gcc_vote_mask      = VENICE_GCC_QUP2_VOTE_MASK;
	}
}

void
venice_touch_default_config(struct venice_touch_config *cfg)
{
	if (!cfg) {
		return;
	}
	vt_zero(cfg, sizeof(*cfg));
	cfg->mode               = VENICE_TOUCH_MODE_DISABLED;
	cfg->se_phys            = VENICE_TOUCH_PHYS_QUP4_SE0;
	cfg->qup_wrap_phys      = 0u;
	cfg->gpi_dma_phys       = 0u;
	cfg->smmu_phys          = VENICE_TOUCH_PHYS_SMMU;
	cfg->cmd_db_phys        = VENICE_TOUCH_PHYS_CMD_DB;
	cfg->rsc_phys           = VENICE_TOUCH_PHYS_APPS_RSC_DRV2;
	cfg->rsc_tcs_offset     = VENICE_TOUCH_RSC_TCS_OFFSET;
	cfg->tlmm_phys          = VENICE_TOUCH_PHYS_TLMM;
	cfg->gcc_phys           = VENICE_TOUCH_PHYS_GCC;
	cfg->spmi_core_phys     = VENICE_SPMI_PHYS_CORE;
	cfg->spmi_chnl_map_phys = VENICE_SPMI_PHYS_CHNL_MAP;
	cfg->spmi_observer_phys = VENICE_SPMI_PHYS_OBSERVER;
	cfg->gcc_se_cbcr_off    = VENICE_GCC_QUP2_S0_CBCR;
	cfg->gcc_m_ahb_cbcr_off = VENICE_GCC_QUP2_M_AHB_CBCR;
	cfg->gcc_s_ahb_cbcr_off = VENICE_GCC_QUP2_S_AHB_CBCR;
	cfg->gcc_cmd_rcgr_off   = VENICE_GCC_QUP2_S0_CMD_RCGR;
	cfg->gcc_vote_reg_off   = VENICE_GCC_QUP2_VOTE_REG;
	cfg->gcc_vote_mask      = VENICE_GCC_QUP2_VOTE_MASK;
	cfg->gpio_int           = VENICE_TOUCH_R207_GPIO_INT;
	cfg->gpio_rst           = VENICE_TOUCH_R207_GPIO_RST;
	cfg->gpio_miso          = VENICE_TOUCH_GPIO_SPI_MISO;
	cfg->gpio_mosi          = VENICE_TOUCH_GPIO_SPI_MOSI;
	cfg->gpio_clk           = VENICE_TOUCH_GPIO_SPI_CLK;
	cfg->gpio_cs            = VENICE_TOUCH_GPIO_SPI_CS;
	cfg->se_src_hz          = 19200000u;
	cfg->spi_hz             = 1000000u;
	cfg->max_x              = GT9926_DT_MAX_X;
	cfg->max_y              = GT9926_DT_MAX_Y;
	cfg->flip_mask          = 0u;
	cfg->audit_spmi         = true;
	cfg->rpmh_audit         = false;
	cfg->probe_id_mode      = 0u;
	cfg->qup_mmio_armed     = false;
	cfg->require_clock_on   = true;
	cfg->vote_gcc           = false;
	cfg->gpi_probe          = false;
	cfg->allow_qup_config   = false;
	cfg->allow_spi_writes   = false;
	cfg->enable_hid_bridge  = false;
	cfg->poll_iters_limit   = VENICE_TOUCH_MAX_POLL_ITERS;
	cfg->poll_ms            = 0u;
}

void
venice_touch_fdt_config(struct venice_touch_config *cfg)
{
	venice_touch_default_config(cfg);
	if (!cfg) {
		return;
	}
	cfg->se_phys            = VENICE_TOUCH_PHYS_QUP4_SE0_FDT;
	cfg->qup_wrap_phys      = VENICE_TOUCH_PHYS_QUP4_WRAP;
	cfg->gpi_dma_phys       = VENICE_TOUCH_PHYS_GPI_DMA4;
	cfg->gcc_phys           = VENICE_TOUCH_PHYS_GCC;
	vt_apply_se_clock_mapping(cfg);
	cfg->gpio_int           = VENICE_TOUCH_FDT_GPIO_INT;
	cfg->gpio_rst           = VENICE_TOUCH_FDT_GPIO_RST;
}

/* ========================================================================== */
/* Mapping Helpers                                                            */
/* ========================================================================== */

static int
vt_ensure_tlmm_map(const struct venice_touch_config *cfg)
{
	if (cfg->tlmm_phys == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (g_vt.tlmm_va == 0u || g_vt.tlmm_mapped_pa != cfg->tlmm_phys) {
		g_vt.tlmm_va = vt_map_mmio(cfg->tlmm_phys, VENICE_TOUCH_TLMM_SIZE);
		g_vt.tlmm_mapped_pa = cfg->tlmm_phys;
	}
	return g_vt.tlmm_va != 0u ? VENICE_TOUCH_OK : VENICE_TOUCH_ERR_NODEV;
}

static int
vt_ensure_gcc_map(const struct venice_touch_config *cfg)
{
	if (cfg->gcc_phys == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (g_vt.gcc_va == 0u || g_vt.gcc_mapped_pa != cfg->gcc_phys) {
		g_vt.gcc_va = vt_map_mmio(cfg->gcc_phys, VENICE_TOUCH_GCC_SIZE);
		g_vt.gcc_mapped_pa = cfg->gcc_phys;
	}
	return g_vt.gcc_va != 0u ? VENICE_TOUCH_OK : VENICE_TOUCH_ERR_NODEV;
}

static int
vt_ensure_spmi_map(const struct venice_touch_config *cfg)
{
	if (cfg->spmi_core_phys == 0u || cfg->spmi_chnl_map_phys == 0u ||
	    cfg->spmi_observer_phys == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (g_vt.spmi_core_va == 0u || g_vt.spmi_core_mapped_pa != cfg->spmi_core_phys) {
		g_vt.spmi_core_va = vt_map_mmio(cfg->spmi_core_phys, VENICE_SPMI_CORE_SIZE);
		g_vt.spmi_core_mapped_pa = cfg->spmi_core_phys;
	}
	if (g_vt.spmi_map_va == 0u || g_vt.spmi_map_mapped_pa != cfg->spmi_chnl_map_phys) {
		g_vt.spmi_map_va = vt_map_mmio(cfg->spmi_chnl_map_phys, VENICE_SPMI_CHNL_MAP_SIZE);
		g_vt.spmi_map_mapped_pa = cfg->spmi_chnl_map_phys;
	}
	if (g_vt.spmi_obs_va == 0u || g_vt.spmi_obs_mapped_pa != cfg->spmi_observer_phys) {
		g_vt.spmi_obs_va = vt_map_mmio(cfg->spmi_observer_phys, VENICE_SPMI_OBSERVER_SIZE);
		g_vt.spmi_obs_mapped_pa = cfg->spmi_observer_phys;
	}
	return (g_vt.spmi_core_va != 0u && g_vt.spmi_map_va != 0u && g_vt.spmi_obs_va != 0u) ?
	    VENICE_TOUCH_OK : VENICE_TOUCH_ERR_NODEV;
}

static void
vt_ensure_rpmh_maps(const struct venice_touch_config *cfg)
{
	if (cfg->cmd_db_phys != 0u &&
	    (g_vt.cmd_db_va == 0u || g_vt.cmd_db_mapped_pa != cfg->cmd_db_phys)) {
		g_vt.cmd_db_va = vt_map_wcomb(cfg->cmd_db_phys, VENICE_TOUCH_CMD_DB_SIZE);
		g_vt.cmd_db_mapped_pa = cfg->cmd_db_phys;
	}
	if (cfg->rsc_phys != 0u &&
	    (g_vt.rsc_va == 0u || g_vt.rsc_mapped_pa != cfg->rsc_phys)) {
		g_vt.rsc_va = vt_map_mmio(cfg->rsc_phys, VENICE_TOUCH_APPS_RSC_SIZE);
		g_vt.rsc_mapped_pa = cfg->rsc_phys;
	}
}

static int
vt_ensure_se_map(const struct venice_touch_config *cfg)
{
	if (cfg->se_phys == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (g_vt.se_va == 0u || g_vt.se_mapped_pa != cfg->se_phys) {
		g_vt.se_va = vt_map_mmio(cfg->se_phys, VENICE_TOUCH_QUP_SE_SIZE);
		g_vt.se_mapped_pa = cfg->se_phys;
	}
	if (g_vt.se_va == 0u) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	if (cfg->qup_wrap_phys != 0u &&
	    (g_vt.wrap_va == 0u || g_vt.wrap_mapped_pa != cfg->qup_wrap_phys)) {
		g_vt.wrap_va = vt_map_mmio(cfg->qup_wrap_phys, VENICE_TOUCH_QUP_WRAP_SIZE);
		g_vt.wrap_mapped_pa = cfg->qup_wrap_phys;
	}
	return VENICE_TOUCH_OK;
}

static void
vt_ensure_gpi_smmu_maps(const struct venice_touch_config *cfg)
{
	if (cfg->gpi_dma_phys != 0u &&
	    (g_vt.gpi_va == 0u || g_vt.gpi_mapped_pa != cfg->gpi_dma_phys)) {
		g_vt.gpi_va = vt_map_mmio(cfg->gpi_dma_phys, VENICE_TOUCH_GPI_DMA4_SIZE);
		g_vt.gpi_mapped_pa = cfg->gpi_dma_phys;
	}
	if (cfg->smmu_phys != 0u &&
	    (g_vt.smmu_va == 0u || g_vt.smmu_mapped_pa != cfg->smmu_phys)) {
		g_vt.smmu_va = vt_map_mmio(cfg->smmu_phys, VENICE_TOUCH_SMMU_SIZE);
		g_vt.smmu_mapped_pa = cfg->smmu_phys;
	}
}

/* ========================================================================== */
/* Stage 0a: Read-Only TLMM (FDT + R207)                                      */
/* ========================================================================== */

static void
vt_read_tlmm_pin(const struct venice_touch_config *cfg, uint32_t pin,
                 uint32_t *out_cfg, uint32_t *out_io)
{
	uint32_t off = pin * VENICE_TOUCH_TLMM_STRIDE;

	*out_cfg = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off);
	*out_io  = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + 4u);
}

static int
vt_probe_tlmm_ro(const struct venice_touch_config *cfg)
{
	int err = vt_ensure_tlmm_map(cfg);

	if (err != VENICE_TOUCH_OK) {
		return err;
	}
	if (cfg->gpio_int >= 256u || cfg->gpio_rst >= 256u) {
		return VENICE_TOUCH_ERR_INVAL;
	}

	vt_read_tlmm_pin(cfg, cfg->gpio_int, &g_vt.info.tlmm_int_cfg, &g_vt.info.tlmm_int_io);
	vt_read_tlmm_pin(cfg, cfg->gpio_rst, &g_vt.info.tlmm_rst_cfg, &g_vt.info.tlmm_rst_io);

	vt_read_tlmm_pin(cfg, VENICE_TOUCH_FDT_GPIO_RST, &g_vt.info.fdt_rst_cfg, &g_vt.info.fdt_rst_io);
	vt_read_tlmm_pin(cfg, VENICE_TOUCH_FDT_GPIO_INT, &g_vt.info.fdt_irq_cfg, &g_vt.info.fdt_irq_io);
	for (uint32_t i = 0u; i < 4u; i++) {
		vt_read_tlmm_pin(cfg, VENICE_TOUCH_GPIO_SPI_MISO + i,
		                 &g_vt.info.fdt_spi_cfg[i], &g_vt.info.fdt_spi_io[i]);
	}

	vt_read_tlmm_pin(cfg, VENICE_TOUCH_R207_GPIO_INT, &g_vt.info.r207_int_cfg, &g_vt.info.r207_int_io);
	vt_read_tlmm_pin(cfg, VENICE_TOUCH_R207_GPIO_RST, &g_vt.info.r207_rst_cfg, &g_vt.info.r207_rst_io);

	g_vt.info.tlmm_probed = true;
	return VENICE_TOUCH_OK;
}

/* ========================================================================== */
/* Stage 0b: Read-Only SPMI V8 Audit of PMH0101 L10B (0xca) & L2B (0xc2)      */
/* ========================================================================== */

static int
vt_spmi_observer_read(const struct venice_touch_config *cfg, uint16_t channel,
                      uint8_t reg, uint8_t *out, uint32_t count)
{
	if (!out || count == 0u || count > 8u || channel >= VENICE_SPMI_MAX_CHANNELS) {
		return VENICE_TOUCH_ERR_INVAL;
	}

	uint32_t ch_off = (uint32_t)channel * VENICE_SPMI_V8_OBS_STRIDE;
	uint32_t cmd = VENICE_SPMI_CMD_READ | ((uint32_t)reg << 4) | (count - 1u);

	vt_mmio_wr32(g_vt.spmi_obs_va, cfg->spmi_observer_phys,
	             ch_off + VENICE_SPMI_OBS_COMMAND, cmd);

	uint32_t status = 0u;
	for (uint32_t i = 0u; i < VENICE_SPMI_POLL_ITERS; i++) {
		status = vt_mmio_rd32(g_vt.spmi_obs_va, cfg->spmi_observer_phys,
		                      ch_off + VENICE_SPMI_OBS_STATUS);
		if ((status & VENICE_SPMI_STATUS_DONE) != 0u) {
			break;
		}
		vt_udelay(VENICE_SPMI_POLL_STEP_US);
	}
	if ((status & VENICE_SPMI_STATUS_DONE) == 0u) {
		return VENICE_TOUCH_ERR_TIMEDOUT;
	}
	if ((status & (VENICE_SPMI_STATUS_FAILURE | VENICE_SPMI_STATUS_DENIED |
	               VENICE_SPMI_STATUS_DROPPED)) != 0u) {
		return VENICE_TOUCH_ERR_IO;
	}

	uint32_t d0 = vt_mmio_rd32(g_vt.spmi_obs_va, cfg->spmi_observer_phys,
	                           ch_off + VENICE_SPMI_OBS_DATA0);
	uint32_t d1 = count > 4u ? vt_mmio_rd32(g_vt.spmi_obs_va, cfg->spmi_observer_phys,
	                                        ch_off + VENICE_SPMI_OBS_DATA1) : 0u;
	for (uint32_t i = 0u; i < count; i++) {
		uint32_t word = (i < 4u) ? d0 : d1;
		out[i] = (uint8_t)(word >> (8u * (i % 4u)));
	}
	return VENICE_TOUCH_OK;
}

static void
vt_spmi_read_ldo_rail(const struct venice_touch_config *cfg, uint16_t channel,
                      uint8_t sid, uint8_t pid, uint8_t type, uint8_t subtype,
                      struct venice_touch_pmic_rail *rail)
{
	uint8_t status1 = 0u;
	uint8_t regs[7];

	vt_zero(rail, sizeof(*rail));
	rail->found   = true;
	rail->sid     = sid;
	rail->pid     = pid;
	rail->channel = channel;
	rail->type    = type;
	rail->subtype = subtype;

	if (vt_spmi_observer_read(cfg, channel, VENICE_PMIC_VREG_STATUS1_REG, &status1, 1u) != VENICE_TOUCH_OK) {
		return;
	}
	vt_zero(regs, sizeof(regs));
	if (vt_spmi_observer_read(cfg, channel, VENICE_PMIC_VREG_VSET_LB_REG, regs, sizeof(regs)) != VENICE_TOUCH_OK) {
		return;
	}

	rail->valid      = true;
	rail->status1    = status1;
	rail->ready      = (status1 & VENICE_PMIC_VREG_READY_BIT) != 0u;
	rail->vset_mv    = (uint16_t)((uint16_t)regs[0] | ((uint16_t)regs[1] << 8));
	rail->mode       = regs[VENICE_PMIC_VREG_MODE_REG - VENICE_PMIC_VREG_VSET_LB_REG];
	rail->enable_ctl = regs[VENICE_PMIC_VREG_ENABLE_REG - VENICE_PMIC_VREG_VSET_LB_REG];
	rail->enabled    = (rail->enable_ctl & VENICE_PMIC_VREG_ENABLE_BIT) != 0u;
}

static void
vt_probe_spmi_pmh0101_rails_ro(const struct venice_touch_config *cfg)
{
	if (!cfg->audit_spmi || cfg->spmi_core_phys == 0u) {
		return;
	}
	if (vt_ensure_spmi_map(cfg) != VENICE_TOUCH_OK) {
		return;
	}

	uint32_t ver = vt_mmio_rd32(g_vt.spmi_core_va, cfg->spmi_core_phys, VENICE_SPMI_ARB_VERSION);
	uint32_t feat = vt_mmio_rd32(g_vt.spmi_core_va, cfg->spmi_core_phys, VENICE_SPMI_ARB_FEATURES);
	uint32_t channels = feat & 0x1fffu;

	g_vt.info.spmi_version = ver;
	g_vt.info.spmi_channels = channels;
	if (ver == 0xffffffffu || ver < VENICE_SPMI_ARB_VERSION_V8 ||
	    channels == 0u || channels > VENICE_SPMI_MAX_CHANNELS) {
		return;
	}

	g_vt.info.spmi_probed = true;

	uint8_t seen_pid[256];
	uint32_t ldo_count = 0u;
	uint32_t probes = 0u;

	vt_zero(seen_pid, sizeof(seen_pid));
	vt_zero(&g_vt.info.pmic_l10_iovdd, sizeof(g_vt.info.pmic_l10_iovdd));
	vt_zero(&g_vt.info.pmic_l2_avdd, sizeof(g_vt.info.pmic_l2_avdd));

	for (uint32_t ch = 0u; ch < channels && probes < VENICE_SPMI_MAX_SID_PROBES; ch++) {
		uint32_t entry = vt_mmio_rd32(g_vt.spmi_map_va, cfg->spmi_chnl_map_phys, 4u * ch) & 0x1fffu;
		uint8_t sid = (uint8_t)((entry >> 8) & 0x1fu);
		uint8_t pid = (uint8_t)(entry & 0xffu);
		uint8_t head[2] = { 0u, 0u };

		if (entry == 0u || sid != VENICE_PMIC_SID_PMH0101 || seen_pid[pid] != 0u) {
			continue;
		}
		seen_pid[pid] = 1u;
		probes++;

		int err = vt_spmi_observer_read(cfg, (uint16_t)ch, VENICE_PMIC_VREG_TYPE_REG, head, 2u);
		if (err == VENICE_TOUCH_ERR_TIMEDOUT) {
			break;
		}
		if (err != VENICE_TOUCH_OK || head[0] != VENICE_PMIC_VREG_TYPE_LDO) {
			continue;
		}

		struct venice_touch_pmic_rail r;
		vt_spmi_read_ldo_rail(cfg, (uint16_t)ch, VENICE_PMIC_SID_PMH0101,
		                      pid, head[0], head[1], &r);

		if (ldo_count < VENICE_SPMI_MAX_LDO_LIST) {
			g_vt.info.sid1_ldo_list[ldo_count] = r;
		}
		ldo_count++;

		if (pid == VENICE_PMIC_PID_L2B_AVDD && !g_vt.info.pmic_l2_avdd.found) {
			g_vt.info.pmic_l2_avdd = r;
		}
		if (pid == VENICE_PMIC_PID_L10B_IOVDD && !g_vt.info.pmic_l10_iovdd.found) {
			g_vt.info.pmic_l10_iovdd = r;
		}
	}
	g_vt.info.spmi_sid1_ldos = ldo_count;
}

/* ========================================================================== */
/* Stage 0c: Read-Only cmd-db, apps_rsc_drv2 & apps_smmu Audit                */
/* ========================================================================== */

static bool
vt_cmd_db_id_eq(const char entry_id[8], const char *name)
{
	char padded[8];

	vt_zero(padded, sizeof(padded));
	for (uint32_t i = 0u; i < 8u && name[i] != '\0'; i++) {
		padded[i] = name[i];
	}
	for (uint32_t i = 0u; i < 8u; i++) {
		if (entry_id[i] != padded[i]) {
			return false;
		}
	}
	return true;
}

static uint32_t
vt_rd_le32_bytes(const uint8_t *p)
{
	return ((uint32_t)p[0]) |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static uint32_t
vt_cmd_db_lookup_vrm(const struct vt_cmd_db_header *db, uint32_t db_size,
                     const char *name, uint32_t *out_vrm_count)
{
	if (!db || db_size < sizeof(*db)) {
		return 0u;
	}
	if (db->magic[0] != 0xdbu || db->magic[1] != 0x30u ||
	    db->magic[2] != 0x03u || db->magic[3] != 0x0cu) {
		return 0u;
	}

	uint32_t vrm_count = 0u;
	uint32_t found = 0u;
	uint32_t body_cap = db_size - (uint32_t)sizeof(*db);

	for (uint32_t s = 0u; s < VENICE_CMD_DB_SLAVES; s++) {
		const struct vt_cmd_db_slave *sl = &db->slave[s];

		if (sl->id != VENICE_CMD_DB_KIND_VRM || sl->count > VENICE_CMD_DB_MAX_ENTRIES) {
			continue;
		}
		if ((uint64_t)sl->header_offset + (uint64_t)sl->count * sizeof(struct vt_cmd_db_entry) > body_cap) {
			continue;
		}
		const uint8_t *base = db->data + sl->header_offset;
		for (uint32_t i = 0u; i < sl->count; i++) {
			const uint8_t *ent = base + (size_t)i * sizeof(struct vt_cmd_db_entry);
			uint32_t addr = vt_rd_le32_bytes(ent + 16u);
			vrm_count++;
			if (found == 0u && name && vt_cmd_db_id_eq((const char *)ent, name) &&
			    ((addr >> 16) & 0x7u) == VENICE_CMD_DB_KIND_VRM) {
				found = addr;
			}
		}
	}
	if (out_vrm_count) {
		*out_vrm_count = vrm_count;
	}
	return found;
}

/* v45: read-only generic cmd-db lookup across all slave types (e.g. BCM "QUP4", "SN2"). */
static uint32_t
vt_cmd_db_lookup_any(const struct vt_cmd_db_header *db, uint32_t db_size, const char *name)
{
	if (!db || !name || db_size < sizeof(*db)) {
		return 0u;
	}
	if (db->magic[0] != 0xdbu || db->magic[1] != 0x30u ||
	    db->magic[2] != 0x03u || db->magic[3] != 0x0cu) {
		return 0u;
	}
	uint32_t body_cap = db_size - (uint32_t)sizeof(*db);
	for (uint32_t s = 0u; s < VENICE_CMD_DB_SLAVES; s++) {
		const struct vt_cmd_db_slave *sl = &db->slave[s];
		if (sl->id == 0u || sl->count > VENICE_CMD_DB_MAX_ENTRIES) {
			continue;
		}
		if ((uint64_t)sl->header_offset + (uint64_t)sl->count * sizeof(struct vt_cmd_db_entry) > body_cap) {
			continue;
		}
		const uint8_t *base = db->data + sl->header_offset;
		for (uint32_t i = 0u; i < sl->count; i++) {
			const uint8_t *ent = base + (size_t)i * sizeof(struct vt_cmd_db_entry);
			if (vt_cmd_db_id_eq((const char *)ent, name)) {
				return vt_rd_le32_bytes(ent + 16u);
			}
		}
	}
	return 0u;
}

static struct vt_rpmh_layout
vt_rpmh_layout_for_major(uint32_t major)
{
	if (major >= 3u) {
		struct vt_rpmh_layout v3 = { 0x20u, 0x24u, 0x28u, 0x2cu, 0x34u, 24u };
		return v3;
	}
	struct vt_rpmh_layout v2 = { 0x10u, 0x14u, 0x18u, 0x1cu, 0x30u, 20u };
	return v2;
}

static void
vt_probe_rpmh_audit_ro(const struct venice_touch_config *cfg)
{
	if (!cfg->rpmh_audit && cfg->probe_id_mode == 0u &&
	    cfg->mode != VENICE_TOUCH_MODE_ACTIVE) {
		return;
	}
	vt_ensure_rpmh_maps(cfg);
	g_vt.info.rpmh_audited = true;

	if (g_vt.cmd_db_va != 0u) {
		const struct vt_cmd_db_header *db = (const struct vt_cmd_db_header *)g_vt.cmd_db_va;
		if (db->magic[0] == 0xdbu && db->magic[1] == 0x30u &&
		    db->magic[2] == 0x03u && db->magic[3] == 0x0cu) {
			g_vt.info.cmd_db_valid = true;
			uint32_t a10 = vt_cmd_db_lookup_vrm(db, (uint32_t)VENICE_TOUCH_CMD_DB_SIZE,
			                                    "L10B_E0", &g_vt.info.cmd_db_vrm_count);
			if (a10 == 0u) {
				a10 = vt_cmd_db_lookup_vrm(db, (uint32_t)VENICE_TOUCH_CMD_DB_SIZE,
				                           "ldob10", NULL);
			}
			uint32_t a2 = vt_cmd_db_lookup_vrm(db, (uint32_t)VENICE_TOUCH_CMD_DB_SIZE,
			                                   "L2B_E0", NULL);
			if (a2 == 0u) {
				a2 = vt_cmd_db_lookup_vrm(db, (uint32_t)VENICE_TOUCH_CMD_DB_SIZE,
				                          "ldob2", NULL);
			}
			g_vt.info.cmd_db_l10_addr = a10;
			g_vt.info.cmd_db_l2_addr  = a2;
		}
	}

	if (g_vt.rsc_va != 0u && cfg->rsc_phys != 0u) {
		uint32_t drv_id = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, VENICE_RSC_DRV_ID);
		uint32_t maj = (drv_id >> 16) & 0xffu;
		struct vt_rpmh_layout l = vt_rpmh_layout_for_major(maj);
		uint32_t tcs = cfg->rsc_tcs_offset;

		g_vt.info.rsc_drv_id      = drv_id;
		g_vt.info.rsc_major       = maj;
		g_vt.info.rsc_irq_enable  = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + VENICE_TCS_IRQ_ENABLE);
		g_vt.info.rsc_irq_status  = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + VENICE_TCS_IRQ_STATUS);
		g_vt.info.rsc_tcs_control = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control);
		g_vt.info.rsc_tcs_status  = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.status);
	}
}

/* ========================================================================== */
/* Stage 0d: Read-Only GCC CBCR Audit                                         */
/* ========================================================================== */

static void
vt_refresh_gcc_snapshot_ro(const struct venice_touch_config *cfg)
{
	g_vt.info.gcc_qup4_s0_cbcr     = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP4_S0_CBCR);
	g_vt.info.gcc_qup4_m_ahb_cbcr  = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP4_M_AHB_CBCR);
	g_vt.info.gcc_qup4_s_ahb_cbcr  = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP4_S_AHB_CBCR);
	g_vt.info.gcc_qup4_core_cbcr   = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP4_CORE_CBCR);
	g_vt.info.gcc_qup4_core2x_cbcr = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP4_CORE2X_CBCR);

	g_vt.info.gcc_qup1_s0_cbcr     = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP1_S0_CBCR);
	g_vt.info.gcc_qup1_m_axi_cbcr  = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP1_M_AXI_CBCR);
	g_vt.info.gcc_qup1_s_ahb_cbcr  = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP1_S_AHB_CBCR);

	g_vt.info.gcc_qup2_s0_cbcr     = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP2_S0_CBCR);
	g_vt.info.gcc_qup2_m_ahb_cbcr  = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP2_M_AHB_CBCR);
	g_vt.info.gcc_qup2_s_ahb_cbcr  = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, VENICE_GCC_QUP2_S_AHB_CBCR);
}

static int
vt_probe_gcc_ro(const struct venice_touch_config *cfg)
{
	if (cfg->gcc_phys == 0u) {
		g_vt.info.gcc_audit_probed = false;
		g_vt.info.clock_checked = false;
		g_vt.info.clock_on = false;
		return cfg->require_clock_on ? VENICE_TOUCH_ERR_NODEV : VENICE_TOUCH_OK;
	}
	int err = vt_ensure_gcc_map(cfg);

	if (err != VENICE_TOUCH_OK) {
		return err;
	}

	vt_refresh_gcc_snapshot_ro(cfg);
	if (cfg->gcc_vote_reg_off != 0u) {
		g_vt.info.gcc_vote_before = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_vote_reg_off);
		g_vt.info.gcc_vote_after = g_vt.info.gcc_vote_before;
	}
	if (cfg->gcc_cmd_rcgr_off != 0u) {
		g_vt.info.gcc_cmd_rcgr_before = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_cmd_rcgr_off);
		g_vt.info.gcc_cfg_rcgr_before = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_cmd_rcgr_off + 4u);
		g_vt.info.gcc_cfg_rcgr_after = g_vt.info.gcc_cfg_rcgr_before;
	}
	g_vt.info.gcc_audit_probed = true;

	if (cfg->gcc_se_cbcr_off == 0u) {
		g_vt.info.clock_checked = false;
		g_vt.info.clock_on = false;
		return VENICE_TOUCH_OK;
	}

	uint32_t cbcr = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_se_cbcr_off);
	g_vt.info.gcc_se_cbcr = cbcr;
	g_vt.info.gcc_se_cbcr_voted = cbcr;
	g_vt.info.clock_checked = true;
	g_vt.info.clock_on = vt_cbcr_is_on(cbcr);
	return VENICE_TOUCH_OK;
}

/* ========================================================================== */
/* Stage 0e: Opt-In Bounded GCC Vote / XO RCG / Restore                       */
/* ========================================================================== */

static void
vt_rcg_trigger_update(uint64_t gcc_phys, uint32_t cmd_rcgr_off)
{
	uint32_t cmd = vt_mmio_rd32(g_vt.gcc_va, gcc_phys, cmd_rcgr_off);

	vt_mmio_wr32(g_vt.gcc_va, gcc_phys, cmd_rcgr_off, cmd | VENICE_GCC_RCG_CMD_UPDATE);
	for (uint32_t i = 0u; i < 100u; i++) {
		if ((vt_mmio_rd32(g_vt.gcc_va, gcc_phys, cmd_rcgr_off) &
		     VENICE_GCC_RCG_CMD_UPDATE) == 0u) {
			break;
		}
		vt_udelay(5u);
	}
}

static void
vt_dma_mode_restore(void)
{
	if (!g_vt.dma_save.active || g_vt.se_va == 0u) {
		g_vt.dma_save.active = false;
		return;
	}
	vt_mmio_wr32(g_vt.se_va, g_vt.dma_save.se_phys, VENICE_GENI_DMA_MODE_EN,
	             g_vt.dma_save.saved_dma_en);
	g_vt.dma_save.active = false;
	g_vt.info.dma_mode_restored = true;
}

static void
vt_gcc_vote_restore(void)
{
	vt_dma_mode_restore();
	if (!g_vt.vote_state.active || g_vt.gcc_va == 0u) {
		g_vt.vote_state.active = false;
		return;
	}

	uint64_t gcc_phys = g_vt.vote_state.gcc_phys;
	uint32_t vote_off = g_vt.vote_state.vote_reg_off;
	uint32_t mask     = g_vt.vote_state.vote_mask;

	if (vote_off != 0u && mask != 0u) {
		uint32_t cur = vt_mmio_rd32(g_vt.gcc_va, gcc_phys, vote_off);
		uint32_t restored = (cur & ~mask) | (g_vt.vote_state.saved_vote & mask);
		vt_mmio_wr32(g_vt.gcc_va, gcc_phys, vote_off, restored);
	}

	if (g_vt.vote_state.rcg_modified && g_vt.vote_state.cmd_rcgr_off != 0u) {
		vt_mmio_wr32(g_vt.gcc_va, gcc_phys, g_vt.vote_state.cmd_rcgr_off + 4u,
		             g_vt.vote_state.saved_cfg_rcgr);
		vt_rcg_trigger_update(gcc_phys, g_vt.vote_state.cmd_rcgr_off);
	}

	g_vt.vote_state.active = false;
	g_vt.vote_state.rcg_modified = false;
	g_vt.info.gcc_restored = true;
}

static int
vt_gcc_vote_enable(const struct venice_touch_config *cfg)
{
	int err = vt_ensure_gcc_map(cfg);

	if (err != VENICE_TOUCH_OK) {
		return err;
	}
	if (cfg->gcc_vote_reg_off == 0u || cfg->gcc_vote_mask == 0u || cfg->gcc_se_cbcr_off == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}

	uint32_t saved_vote = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_vote_reg_off);
	uint32_t saved_cmd  = 0u;
	uint32_t saved_cfg  = 0u;

	if (cfg->gcc_cmd_rcgr_off != 0u) {
		saved_cmd = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_cmd_rcgr_off);
		saved_cfg = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_cmd_rcgr_off + 4u);
	}

	g_vt.info.gcc_vote_before     = saved_vote;
	g_vt.info.gcc_cmd_rcgr_before = saved_cmd;
	g_vt.info.gcc_cfg_rcgr_before = saved_cfg;
	g_vt.info.gcc_cfg_rcgr_after  = saved_cfg;

	vt_zero(&g_vt.vote_state, sizeof(g_vt.vote_state));
	g_vt.vote_state.active         = true;
	g_vt.vote_state.gcc_phys       = cfg->gcc_phys;
	g_vt.vote_state.vote_reg_off   = cfg->gcc_vote_reg_off;
	g_vt.vote_state.vote_mask      = cfg->gcc_vote_mask;
	g_vt.vote_state.saved_vote     = saved_vote;
	g_vt.vote_state.cmd_rcgr_off   = cfg->gcc_cmd_rcgr_off;
	g_vt.vote_state.saved_cfg_rcgr = saved_cfg;

	if (cfg->gcc_cmd_rcgr_off != 0u &&
	    (saved_cfg & VENICE_GCC_RCG_CFG_MASK) != VENICE_GCC_RCG_CFG_XO_19M2) {
		uint32_t xo_cfg = (saved_cfg & ~VENICE_GCC_RCG_CFG_MASK) | VENICE_GCC_RCG_CFG_XO_19M2;

		vt_mmio_wr32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_cmd_rcgr_off + 4u, xo_cfg);
		vt_rcg_trigger_update(cfg->gcc_phys, cfg->gcc_cmd_rcgr_off);
		g_vt.vote_state.rcg_modified = true;
		g_vt.info.gcc_rcg_switched   = true;
		g_vt.info.gcc_cfg_rcgr_after = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys,
		                                            cfg->gcc_cmd_rcgr_off + 4u);
	}

	vt_mmio_wr32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_vote_reg_off,
	             saved_vote | cfg->gcc_vote_mask);
	g_vt.info.gcc_voted      = true;
	g_vt.info.gcc_vote_after = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_vote_reg_off);

	uint32_t cbcr = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_se_cbcr_off);
	for (uint32_t i = 0u; i < VENICE_GCC_VOTE_POLL_ITERS; i++) {
		if (vt_cbcr_is_on(cbcr)) {
			break;
		}
		vt_udelay(VENICE_GCC_VOTE_POLL_STEP_US);
		cbcr = vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_se_cbcr_off);
	}

	g_vt.info.gcc_se_cbcr_voted = cbcr;
	g_vt.info.gcc_se_cbcr       = cbcr;
	g_vt.info.clock_checked     = true;
	g_vt.info.clock_on          = vt_cbcr_is_on(cbcr);
	vt_refresh_gcc_snapshot_ro(cfg);

	if (!g_vt.info.clock_on) {
		vt_gcc_vote_restore();
		return VENICE_TOUCH_ERR_NODEV;
	}
	return VENICE_TOUCH_OK;
}

/* ========================================================================== */
/* Stage 1: Read-Only gpi_dma4 GPII0 (+0x10000) & apps_smmu SCR0/SMR Audit    */
/* ========================================================================== */

static uint32_t
vt_fifo_depth_from_param(uint32_t hw_param, uint32_t qup_hw_ver)
{
	uint32_t maj = qup_hw_ver >> 28;
	uint32_t min = (qup_hw_ver >> 16) & 0xfffu;
	uint32_t mask = (maj > 3u || (maj == 3u && min >= 10u)) ? 0xffu : 0x3fu;

	return (hw_param >> 16) & mask;
}

static void
vt_probe_gpi_and_smmu_ro(const struct venice_touch_config *cfg)
{
	if (!cfg->gpi_probe && !cfg->rpmh_audit && cfg->probe_id_mode == 0u) {
		return;
	}
	vt_ensure_gpi_smmu_maps(cfg);

	if ((cfg->gpi_probe || cfg->probe_id_mode != 0u) &&
	    cfg->gpi_dma_phys != 0u && g_vt.gpi_va != 0u) {
		g_vt.info.gpi_ch0_cntxt0 = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
		                                        VENICE_GPI_CH_CNTXT_0(0u, 0u));
		g_vt.info.gpi_ch1_cntxt0 = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
		                                        VENICE_GPI_CH_CNTXT_0(0u, 1u));
		g_vt.info.gpi_ev0_cntxt0 = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
		                                        VENICE_GPI_EV_CNTXT_0(0u, 0u));
		/* v43: gpi_gsi_status (ABI field kept) is no longer read: +0x3000 is UNSOURCED. */
		g_vt.info.gpi_gsi_status = 0u;
		g_vt.info.gpi_error_log  = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
		                                        VENICE_GPI_ERROR_LOG(0u));
		g_vt.info.gpi_probed = true;
	}

	if (cfg->smmu_phys != 0u && g_vt.smmu_va != 0u) {
		uint32_t scr0 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SCR0);
		uint32_t idr0 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_IDR0);
		uint32_t idr1 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_IDR1);
		uint32_t smrs = idr0 & 0xffu;

		if (smrs == 0u || smrs > 255u) {
			smrs = 140u;
		}
		g_vt.info.smmu_probed    = true;
		g_vt.info.smmu_scr0      = scr0;
		g_vt.info.smmu_idr1      = idr1;
		g_vt.info.smmu_smr_count = smrs;
		g_vt.info.smmu_136_idx   = -1;
		g_vt.info.smmu_123_idx   = -1;
		for (uint32_t n = 0u; n < smrs; n++) {
			uint32_t smr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(n));
			if ((smr & (1u << 31)) == 0u) {
				continue;
			}
			uint32_t sid = smr & 0x7fffu;
			if (sid == VENICE_SMMU_SID_GPI_DMA4 && g_vt.info.smmu_136_idx < 0) {
				g_vt.info.smmu_136_idx  = (int32_t)n;
				g_vt.info.smmu_136_s2cr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys,
				                                       VENICE_SMMU_S2CR(n));
			}
			if (sid == VENICE_SMMU_SID_QUP4_WRAP && g_vt.info.smmu_123_idx < 0) {
				g_vt.info.smmu_123_idx  = (int32_t)n;
				g_vt.info.smmu_123_s2cr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys,
				                                       VENICE_SMMU_S2CR(n));
			}
		}
		g_vt.info.smmu_bypass_ready =
			((scr0 & VENICE_SMMU_SCR0_CLIENTPD) != 0u) ||
			((scr0 & VENICE_SMMU_SCR0_USFCFG) == 0u) ||
			(g_vt.info.smmu_136_idx >= 0);

		/* Opt-in SID 0x0136 SMR/S2CR audit:
		 *   venice_touch_gpi_probe=1: strictly read-only log (0 SMMU writes).
		 *   venice_touch_gpi_probe=2: non-destructive free-SMR (valid=0) write/readback/restore test.
		 * Never modifies SCR0 or active streams. */
		if (g_vt.v33_gpi_probe != 0u) {
			int32_t free_idx = -1;
			for (uint32_t n = 0u; n < smrs; n++) {
				uint32_t smr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(n));
				if (smr == 0u) {
					free_idx = (int32_t)n;
					break;
				}
			}
			bool writable = false;
			uint32_t rb = 0u;
			uint32_t wtest = (g_vt.v33_gpi_probe >= 2u) ? 1u : 0u;
			if (wtest != 0u && free_idx >= 0) {
				uint32_t off = VENICE_SMMU_SMR((uint32_t)free_idx);
				uint32_t test_val = VENICE_SMMU_SID_GPI_DMA4 & 0x7fffu; /* valid bit 31 = 0 */
				vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, off, test_val);
				rb = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, off);
				writable = (rb == test_val);
				vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, off, 0u);
			}
			char pline[192];
			snprintf(pline, sizeof(pline),
			         "VENICE-TOUCH-GPI-PROBE: scr0=0x%x idr0=0x%x idr1=0x%x smrs=%u free_idx=%d "
			         "sid136_idx=%d s2cr136=0x%x wtest=%u writable=%u rb=0x%x\n",
			         scr0, idr0, idr1, smrs, free_idx, g_vt.info.smmu_136_idx,
			         g_vt.info.smmu_136_s2cr, wtest, writable ? 1u : 0u, rb);
			vt_log_str(pline);
		}
	}
}

static void vt_gpi_ro_probe(const struct venice_touch_config *cfg, uint32_t fw_rev);

static int
vt_probe_qup_ro(const struct venice_touch_config *cfg)
{
	int err;

	if (cfg->require_clock_on && (!g_vt.info.clock_checked || !g_vt.info.clock_on)) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	if (!cfg->qup_mmio_armed) {
		return VENICE_TOUCH_ERR_ACCES;
	}
	err = vt_ensure_se_map(cfg);
	if (err != VENICE_TOUCH_OK) {
		return err;
	}

	vt_probe_gpi_and_smmu_ro(cfg);

	if (cfg->qup_wrap_phys != 0u && g_vt.wrap_va != 0u) {
		g_vt.info.qup_hw_ver = vt_mmio_rd32(g_vt.wrap_va, cfg->qup_wrap_phys,
		                                    VENICE_QUP_HW_VER_REG);
	} else {
		g_vt.info.qup_hw_ver = 0u;
	}

	uint32_t fw_rev   = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_FW_REVISION_RO);
	uint32_t s_fw_rev = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_S_FW_REVISION_RO);
	uint32_t if_dis   = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_IF_DISABLE_RO);
	uint32_t status   = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_STATUS);
	uint32_t m_clk    = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_SER_M_CLK_CFG);
	uint32_t dma_en   = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN);
	uint32_t ios      = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_IOS);
	uint32_t hp0      = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_HW_PARAM_0);
	uint32_t hp1      = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_HW_PARAM_1);

	g_vt.info.geni_fw_rev           = fw_rev;
	g_vt.info.geni_s_fw_rev         = s_fw_rev;
	g_vt.info.geni_if_disable       = if_dis;
	g_vt.info.geni_if_disable_dma0  = if_dis;
	g_vt.info.geni_status           = status;
	g_vt.info.geni_m_clk_cfg        = m_clk;
	g_vt.info.geni_dma_mode_en      = dma_en;
	g_vt.info.geni_ios              = ios;
	g_vt.info.geni_hw_param0        = hp0;
	g_vt.info.geni_hw_param1        = hp1;
	g_vt.info.geni_protocol         = (fw_rev >> 8) & 0xffu;
	g_vt.info.tx_fifo_depth         = vt_fifo_depth_from_param(hp0, g_vt.info.qup_hw_ver);
	g_vt.info.rx_fifo_depth         = vt_fifo_depth_from_param(hp1, g_vt.info.qup_hw_ver);
	g_vt.info.tx_fifo_width         = (hp0 >> 24) & 0x3fu;
	g_vt.info.qup_ro_probed         = true;

	/* v43: opt-in read-only GPI/SE probe (venice_touch_gpi_ro=1). Init path only: after the
	 * clock check (above / vt_probe_gcc_ro) and the SE map (vt_ensure_se_map). Runs once. */
	vt_gpi_ro_probe(cfg, fw_rev);

	if (vt_reg_looks_dead(fw_rev) || vt_reg_looks_dead(hp0)) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	if (g_vt.info.geni_protocol != VENICE_GENI_PROTO_SPI) {
		return VENICE_TOUCH_ERR_NODEV;
	}

	if (cfg->gpi_probe &&
	    (cfg->probe_id_mode == 0u || (cfg->probe_id_mode == 1u && !g_vt.info.smmu_bypass_ready)) &&
	    (if_dis & VENICE_GENI_IF_DISABLE_FIFO) != 0u) {
		g_vt.dma_save.active       = true;
		g_vt.dma_save.se_phys      = cfg->se_phys;
		g_vt.dma_save.saved_dma_en = dma_en;
		vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN, dma_en & ~1u);
		uint32_t if_after = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_IF_DISABLE_RO);
		g_vt.info.dma_mode_tested       = true;
		g_vt.info.geni_if_disable_dma0  = if_after;
		g_vt.info.fifo_unlocked_by_dma0 = ((if_after & VENICE_GENI_IF_DISABLE_FIFO) == 0u);
		if (!g_vt.info.fifo_unlocked_by_dma0 || cfg->mode == VENICE_TOUCH_MODE_QUP_RO) {
			vt_dma_mode_restore();
		}
		if_dis = if_after;
	}

	if (cfg->probe_id_mode == 0u && (if_dis & VENICE_GENI_IF_DISABLE_FIFO) != 0u) {
		if (cfg->mode != VENICE_TOUCH_MODE_ACTIVE) {
			return VENICE_TOUCH_ERR_NODEV;
		}
	}
	if (g_vt.info.tx_fifo_depth < 4u || g_vt.info.rx_fifo_depth < 4u ||
	    g_vt.info.tx_fifo_width != 32u) {
		return VENICE_TOUCH_ERR_NODEV;
	}

	g_vt.info.qup_ready   = ((if_dis & VENICE_GENI_IF_DISABLE_FIFO) == 0u);
	g_vt.info.use_bitbang = (cfg->probe_id_mode == 2u) ||
	                        ((if_dis & VENICE_GENI_IF_DISABLE_FIFO) != 0u &&
	                         (cfg->mode == VENICE_TOUCH_MODE_ACTIVE || cfg->probe_id_mode == 1u));
	return VENICE_TOUCH_OK;
}

/* ========================================================================== */
/* Stage 2: Opt-In Reversible RPMh Power + TLMM Active + GPII0 / Bit-Bang     */
/* ========================================================================== */

static int
vt_rpmh_send_writes(const struct venice_touch_config *cfg,
                    const uint32_t *addrs, const uint32_t *vals, uint32_t count)
{
	if (!addrs || !vals || count == 0u || count > VENICE_RPMH_MAX_CMDS) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (g_vt.rsc_va == 0u || cfg->rsc_phys == 0u) {
		return VENICE_TOUCH_ERR_NODEV;
	}

	uint32_t drv_id = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, VENICE_RSC_DRV_ID);
	struct vt_rpmh_layout l = vt_rpmh_layout_for_major((drv_id >> 16) & 0xffu);
	uint32_t tcs = cfg->rsc_tcs_offset;
	int err = VENICE_TOUCH_ERR_TIMEDOUT;

	if (!g_vt.leaving) {
		vt_rpmh_lock();
	}

	uint32_t irq_en = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + VENICE_TCS_IRQ_ENABLE);
	bool idle = false;
	for (uint32_t i = 0u; i < VENICE_RPMH_POLL_ITERS; i++) {
		if (vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.status) != 0u) {
			idle = true;
			break;
		}
		vt_udelay(100u);
	}
	if (!idle) {
		if (!g_vt.leaving) {
			vt_rpmh_unlock();
		}
		return VENICE_TOUCH_ERR_BUSY;
	}

	uint32_t ctrl = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control, ctrl & ~VENICE_TCS_CONTROL_TRIGGER);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control,
	             ctrl & ~(VENICE_TCS_CONTROL_TRIGGER | VENICE_TCS_CONTROL_ENABLE));
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + VENICE_TCS_IRQ_CLEAR, 1u);

	for (uint32_t i = 0u; i < count; i++) {
		uint32_t base = tcs + l.msgid + l.stride * i;
		vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, base + 0u, VENICE_TCS_MSGID_WRITE4);
		vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, base + 4u, addrs[i]);
		vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, base + 8u, vals[i]);
	}

	uint32_t mask = (uint32_t)((1ull << count) - 1ull);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.wait, mask);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.cmd_enable, mask);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + VENICE_TCS_IRQ_ENABLE, irq_en | 1u);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control, VENICE_TCS_CONTROL_ENABLE);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control,
	             VENICE_TCS_CONTROL_ENABLE | VENICE_TCS_CONTROL_TRIGGER);

	for (uint32_t i = 0u; i < VENICE_RPMH_POLL_ITERS; i++) {
		if ((vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + VENICE_TCS_IRQ_STATUS) & 1u) != 0u) {
			err = VENICE_TOUCH_OK;
			break;
		}
		vt_udelay(100u);
	}

	ctrl = vt_mmio_rd32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control, ctrl & ~VENICE_TCS_CONTROL_TRIGGER);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.control,
	             ctrl & ~(VENICE_TCS_CONTROL_TRIGGER | VENICE_TCS_CONTROL_ENABLE));
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.cmd_enable, 0u);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + l.wait, 0u);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + VENICE_TCS_IRQ_CLEAR, 1u);
	vt_mmio_wr32(g_vt.rsc_va, cfg->rsc_phys, tcs + VENICE_TCS_IRQ_ENABLE, irq_en);

	if (!g_vt.leaving) {
		vt_rpmh_unlock();
	}
	return err;
}

static void
vt_tlmm_save_pin(const struct venice_touch_config *cfg, uint32_t idx, uint32_t pin)
{
	g_vt.id_save.pins[idx].pin = pin;
	vt_read_tlmm_pin(cfg, pin, &g_vt.id_save.pins[idx].cfg, &g_vt.id_save.pins[idx].io);
}

static void
vt_tlmm_restore_saved(const struct venice_touch_config *cfg)
{
	if (!g_vt.id_save.tlmm_saved || g_vt.tlmm_va == 0u) {
		return;
	}
	for (uint32_t i = 0u; i < 6u; i++) {
		uint32_t off = g_vt.id_save.pins[i].pin * VENICE_TOUCH_TLMM_STRIDE;
		vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + 4u, g_vt.id_save.pins[i].io);
		vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off, g_vt.id_save.pins[i].cfg);
	}
	g_vt.id_save.tlmm_saved = false;
	g_vt.info.tlmm_restored = true;
}

static void
vt_probe_id_restore(const struct venice_touch_config *cfg)
{
	vt_tlmm_restore_saved(cfg);

	if (g_vt.id_save.l2_voted && g_vt.id_save.l2_addr != 0u) {
		uint32_t a = g_vt.id_save.l2_addr + VENICE_VRM_ENABLE_OFF;
		uint32_t v = 0u;
		if (vt_rpmh_send_writes(cfg, &a, &v, 1u) == VENICE_TOUCH_OK) {
			g_vt.id_save.l2_voted = false;
		}
	}
	if (g_vt.id_save.l10_voted && g_vt.id_save.l10_addr != 0u) {
		uint32_t a = g_vt.id_save.l10_addr + VENICE_VRM_ENABLE_OFF;
		uint32_t v = 0u;
		if (vt_rpmh_send_writes(cfg, &a, &v, 1u) == VENICE_TOUCH_OK) {
			g_vt.id_save.l10_voted = false;
		}
	}
	if (!g_vt.id_save.l10_voted && !g_vt.id_save.l2_voted &&
	    (g_vt.info.rpmh_l10_voted || g_vt.info.rpmh_l2_voted)) {
		g_vt.info.rpmh_restored = true;
	}
}

static int
vt_gsi_cmd_wait(const struct venice_touch_config *cfg, bool is_ev,
                uint32_t id, uint32_t opcode, uint32_t wanted_state)
{
	uint32_t cmd_off = is_ev ? VENICE_GPI_EV_CH_CMD(0u) : VENICE_GPI_CH_CMD(0u);
	uint32_t cnt_off = is_ev ? VENICE_GPI_EV_CNTXT_0(0u, id) : VENICE_GPI_CH_CNTXT_0(0u, id);
	uint32_t clr_off = is_ev ? VENICE_GPI_SRC_EV_IRQ_CLR(0u) : VENICE_GPI_SRC_CH_IRQ_CLR(0u);

	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, cmd_off, (opcode << 24) | (id & 0xffu));
	uint32_t state = 0xffu;
	for (uint32_t i = 0u; i < 200u; i++) {
		state = (vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, cnt_off) >> 20) & 0xfu;
		if (state == wanted_state) {
			break;
		}
		vt_udelay(50u);
	}
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, clr_off, 1u << id);
	return (state == wanted_state) ? VENICE_TOUCH_OK : VENICE_TOUCH_ERR_TIMEDOUT;
}

static void
vt_gpi_teardown_gpii0(const struct venice_touch_config *cfg)
{
	(void)vt_gsi_cmd_wait(cfg, false, 0u, VENICE_GSI_CH_CMD_STOP, VENICE_GSI_STATE_STOPPED);
	(void)vt_gsi_cmd_wait(cfg, false, 1u, VENICE_GSI_CH_CMD_STOP, VENICE_GSI_STATE_STOPPED);
	(void)vt_gsi_cmd_wait(cfg, false, 0u, VENICE_GSI_CH_CMD_RESET, VENICE_GSI_STATE_ALLOCATED);
	(void)vt_gsi_cmd_wait(cfg, false, 1u, VENICE_GSI_CH_CMD_RESET, VENICE_GSI_STATE_ALLOCATED);
	(void)vt_gsi_cmd_wait(cfg, false, 0u, VENICE_GSI_CH_CMD_DEALLOC, VENICE_GSI_STATE_NOT_ALLOC);
	(void)vt_gsi_cmd_wait(cfg, false, 1u, VENICE_GSI_CH_CMD_DEALLOC, VENICE_GSI_STATE_NOT_ALLOC);
	(void)vt_gsi_cmd_wait(cfg, true,  0u, VENICE_GSI_CH_CMD_RESET, VENICE_GSI_STATE_ALLOCATED);
	(void)vt_gsi_cmd_wait(cfg, true,  0u, VENICE_GSI_CH_CMD_DEALLOC, VENICE_GSI_STATE_NOT_ALLOC);
}

/* ========================================================================== */
/* v43: SE GPI-mode entry/restore, IRQ-status clear, TRE build, event-ring    */
/*      completion poll, timeout diagnostic. Every offset/bit is cited in     */
/*      venice_touch.h against Linux source (commit 19ccdec1).            */
/* ========================================================================== */

static void
vt_gpi_se_save(const struct venice_touch_config *cfg, struct vt_gpi_se_save *sv)
{
	sv->dma_mode_en  = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN);
	sv->gsi_event_en = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_GSI_EVENT_EN);
	sv->m_irq_en     = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_EN);
	sv->se_irq_en    = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_IRQ_EN);
	sv->cgc          = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_CGC_CTRL);
	sv->out_ctrl     = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_OUTPUT_CTRL);
}

/* Exact geni_se_select_gpi_mode() order (qcom-geni-se.c:438-456):
 *   geni_se_irq_clear (qcom-geni-se.c:353-358): GSI_EVENT_EN=0; clear_irq_status
 *     (qcom-geni-se.c:345-351: M/S/DMA_TX/DMA_RX IRQ_CLR=~0); SE_IRQ_EN=~0
 *   SE_IRQ_EN=0 (444); M_IRQ_EN &= ~(CMD_DONE|TX_WM|RX_WM|RX_LAST) (446-449);
 *   DMA_MODE_EN=GENI_DMA_MODE_EN (451); GSI_EVENT_EN |= DMA_RX|DMA_TX|GENI_M|GENI_S (453-455).
 * CGC_CTRL/OUTPUT_CTRL=0x7f are kept from v42 (written after, as v42 did): 0x7f =
 * DEFAULT_CGC_EN GENMASK(6,0) (qcom-geni-se.c:259,1546) and DEFAULT_IO_OUTPUT_CTRL_MSK
 * GENMASK(6,0) (qcom-geni-se.c:247,341). */
static void
vt_gpi_se_select_gpi_mode(const struct venice_touch_config *cfg)
{
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_GSI_EVENT_EN, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_CLEAR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_S_IRQ_CLEAR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_DMA_TX_IRQ_CLR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_DMA_RX_IRQ_CLR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_IRQ_EN, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_IRQ_EN, 0u);
	uint32_t m_en = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_EN);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_EN, m_en & ~VENICE_GENI_M_IRQ_GPI_MASK);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN, VENICE_GENI_DMA_MODE_EN_BIT);
	uint32_t ev_en = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_GSI_EVENT_EN);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_GSI_EVENT_EN, ev_en | VENICE_SE_GSI_EVENT_EN_ALL);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_CGC_CTRL, 0x7fu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_OUTPUT_CTRL, 0x7fu);
}

static void
vt_gpi_se_restore(const struct venice_touch_config *cfg, const struct vt_gpi_se_save *sv)
{
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN, sv->dma_mode_en);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_GSI_EVENT_EN, sv->gsi_event_en);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_CGC_CTRL, sv->cgc);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_OUTPUT_CTRL, sv->out_ctrl);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_EN, sv->m_irq_en);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_IRQ_EN, sv->se_irq_en);
}

/* GPII0 polled-mode IRQ config. All masks stay 0 (we poll the event ring).
 * Matches gpi.c:650-661 ordering: zero masks, clear latched GLOB/GPII status by writing
 * back *_STTS, zero MSI_BASE_LSB/MSB, CNTXT_SCRATCH_0/1, ERROR_LOG, then INTSET=1 last. */
static void
vt_gpi_config_polled_irqs(const struct venice_touch_config *cfg)
{
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_TYPE_IRQ_MSK(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_SRC_CH_IRQ_MSK(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_SRC_EV_IRQ_MSK(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_SRC_IEOB_MSK(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GLOB_IRQ_EN(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GPII_IRQ_EN(0u), 0u);
	uint32_t glob = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GLOB_IRQ_STTS(0u));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GLOB_IRQ_CLR(0u), glob);
	uint32_t gen = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GPII_IRQ_STTS(0u));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GPII_IRQ_CLR(0u), gen);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_MSI_BASE_LSB(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_MSI_BASE_MSB(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CNTXT_SCRATCH_0(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CNTXT_SCRATCH_1(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_ERROR_LOG(0u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CNTXT_INTSET(0u), 1u);
}

/* Full-duplex SPI TRE set, matching gpi_create_spi_tre() (gpi.c:1702-1790) for SPI_DUPLEX:
 *   TX CONFIG0: dw0 WORD_SZ[4:0] | TX_PACK b24 | RX_PACK b25 (gpi.c:34,39-40),
 *               dw2 CLK_DIV[11:0] (gpi.c:43), CLK_SRC[19:16]=0 (gpi.c:44, see U4),
 *               dw3 TYPE_CONFIG0 | CHAIN (gpi.c:1729-1730)
 *   TX GO:      dw0 CMD=DUPLEX, CS=0 (gpi.c:47-48), dw2 RX_LEN=0 for DUPLEX
 *               (spi-geni-qcom.c:449-458 sets rx_len only for SPI_TX/SPI_RX), dw3 GO | CHAIN | LINK
 *               (gpi.c:1750-1753)
 *   TX DMA:     dw3 TYPE_DMA or TYPE_DMA_IMM (<= 8 B) | IEOT (MEM_TO_DEV only, gpi.c:1773-1787)
 *   RX DMA:     dw3 TYPE_DMA, no IEOB/IEOT (gpi.c:1786: IEOT = (direction == MEM_TO_DEV)) */
static void
vt_gpi_build_duplex_tres(struct vt_gpi_tre *t0, struct vt_gpi_tre *t1, struct vt_gpi_tre *t2,
                         struct vt_gpi_tre *r0, uint32_t div, uint32_t xfer_len,
                         const uint8_t *txbuf, uint64_t txb_pa, uint64_t rxb_pa)
{
	t0->dw[0] = ((8u - 4u) & 0x1fu) | VENICE_GPI_CONFIG0_PACK_EN;
	t0->dw[1] = 0u;
	t0->dw[2] = div & 0xfffu;
	t0->dw[3] = VENICE_GPI_TRE_TYPE_CONFIG0 | VENICE_GPI_TRE_CHAIN;

	t1->dw[0] = VENICE_GPI_SPI_GO_CMD_DUPLEX;
	t1->dw[1] = 0u;
	t1->dw[2] = 0u;
	t1->dw[3] = VENICE_GPI_TRE_TYPE_GO | VENICE_GPI_TRE_LINK | VENICE_GPI_TRE_CHAIN;

	if (xfer_len <= 8u) {
		t2->dw[0] = 0u;
		t2->dw[1] = 0u;
		vt_copy(&t2->dw[0], txbuf, xfer_len);
		t2->dw[2] = xfer_len & 0xffffffu;
		t2->dw[3] = VENICE_GPI_TRE_TYPE_DMA_IMM | VENICE_GPI_TRE_IEOT;
	} else {
		t2->dw[0] = (uint32_t)txb_pa;
		t2->dw[1] = (uint32_t)(txb_pa >> 32);
		t2->dw[2] = xfer_len & 0xffffffu;
		t2->dw[3] = VENICE_GPI_TRE_TYPE_DMA | VENICE_GPI_TRE_IEOT;
	}

	r0->dw[0] = (uint32_t)rxb_pa;
	r0->dw[1] = (uint32_t)(rxb_pa >> 32);
	r0->dw[2] = xfer_len & 0xffffffu;
	r0->dw[3] = VENICE_GPI_TRE_TYPE_DMA;
}

struct vt_gpi_poll {
	uint32_t ev_rp0;       /* EV0 RING_RP_LSB before the doorbells */
	uint32_t want_tx_rp;   /* CH0 RING_RP_LSB expected after the TX TREs */
	uint32_t want_rx_rp;   /* CH1 RING_RP_LSB expected after the RX TRE */
	uint32_t ch0_rp, ch1_rp, ev_rp;
	uint32_t sw_idx0;      /* software EV read index at start */
	uint32_t n_ev;         /* events consumed from memory */
	uint32_t first_ev[4];  /* first event's dwords (gpi.c:242-249 layout) */
	uint32_t code;         /* code of the TX completion event, or 0 */
	bool     ok;
	bool     err;
	bool     rp_only;      /* completion seen only via RING_RP (no visible event) */
};

static uint32_t
vt_gpi_ev_scan(uint32_t *sw_idx, struct vt_gpi_poll *p)
{
	uint32_t found = 0u;
	/* FlushPoC (clean+invalidate) so device-written event lines are re-fetched. Consumed
	 * slots are zeroed and flushed before reuse, so there are no dirty lines to write back. */
	vt_dcache_flush(&g_vt_dma.ev_ring[0], sizeof(g_vt_dma.ev_ring));
	for (uint32_t n = 0u; n < VT_GPI_EV_SLOTS; n++) {
		const volatile uint32_t *ev = (const volatile uint32_t *)&g_vt_dma.ev_ring[*sw_idx & VT_GPI_EV_MASK].dw[0];
		uint32_t d0 = ev[0], d1 = ev[1], d2 = ev[2], d3 = ev[3];
		uint32_t type = VENICE_GPI_EV_DW3_TYPE(d3);
		if (type == 0u) {
			break; /* empty (zeroed) slot: hardware has not written further */
		}
		if (p->n_ev == 0u) {
			p->first_ev[0] = d0; p->first_ev[1] = d1; p->first_ev[2] = d2; p->first_ev[3] = d3;
		}
		p->n_ev++;
		found++;
		*sw_idx = (*sw_idx + 1u) & VT_GPI_EV_MASK;
		if (type == VENICE_GPI_EV_TYPE_XFER_COMPL &&
		    VENICE_GPI_EV_DW3_CHID(d3) == VENICE_GPI_TX_CHID) {
			uint32_t code = VENICE_GPI_EV_DW2_CODE(d2);
			if (code == VENICE_GPI_EV_CODE_SUCCESS || code == VENICE_GPI_EV_CODE_EOT) {
				p->code = code;
				p->ok = true;
			} else if (code == VENICE_GPI_EV_CODE_UNEXP_ERR) {
				p->code = code;
				p->err = true;
			}
		}
		/* STALE (0xff, gpi.c:279) and other chids/types are consumed and ignored,
		 * as gpi_process_events does (gpi.c:1097-1120). */
	}
	return found;
}

/* Bounded poll: `iters` x `step_us`, no sleeps beyond vt_udelay, no unbounded loops.
 * Primary signal: XFER_COMPLETE event for the TX channel in EV ring memory.
 * Secondary signal: CH0/CH1 RING_RP reached the expected WP and EV0 RING_RP moved
 * (CNTXT_4, gpi.c:126). */
static void
vt_gpi_poll_completion(const struct venice_touch_config *cfg, uint32_t *sw_idx,
                       uint32_t iters, uint32_t step_us, struct vt_gpi_poll *p)
{
	p->sw_idx0 = *sw_idx;
	p->ch0_rp = p->ch1_rp = 0u;
	p->ev_rp = p->ev_rp0;
	uint32_t rp_settle = 0u;
	for (uint32_t i = 0u; i < iters; i++) {
		(void)vt_gpi_ev_scan(sw_idx, p);
		if (p->ok || p->err) {
			break;
		}
		p->ch0_rp = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
		                         VENICE_GPI_CH_CNTXT_REG(0u, 0u, VENICE_GPI_CNTXT_RING_RP_LSB));
		p->ch1_rp = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
		                         VENICE_GPI_CH_CNTXT_REG(0u, 1u, VENICE_GPI_CNTXT_RING_RP_LSB));
		p->ev_rp  = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
		                         VENICE_GPI_EV_CNTXT_REG(0u, 0u, VENICE_GPI_CNTXT_RING_RP_LSB));
		if (p->ch0_rp == p->want_tx_rp && p->ch1_rp == p->want_rx_rp && p->ev_rp != p->ev_rp0) {
			/* Allow duplex TX completion event to follow RX event before declaring rp_only. */
			(void)vt_gpi_ev_scan(sw_idx, p);
			if (p->ok || p->err) {
				break;
			}
			if (++rp_settle >= 5u) {
				p->ok = true;
				p->rp_only = true;
				break;
			}
		}
		vt_udelay(step_us);
	}
}

/* Recycle consumed events like gpi_process_events (gpi.c:1118-1125): zero the slots, ring
 * the EV doorbell with WP = ev_pa + ((rp + N - 1) % N) * 16 (initial WP is base+len-el_size,
 * gpi.c:1320; DB stride 8, gpi.c:138), then clear IEOB with BIT(0) (gpi.c:1125). */
static void
vt_gpi_ev_recycle(const struct venice_touch_config *cfg, uint64_t ev_pa,
                  uint32_t from_idx, uint32_t to_idx)
{
	uint32_t idx = from_idx & VT_GPI_EV_MASK;
	for (uint32_t n = 0u; n < VT_GPI_EV_SLOTS && idx != (to_idx & VT_GPI_EV_MASK); n++) {
		vt_zero(&g_vt_dma.ev_ring[idx], sizeof(g_vt_dma.ev_ring[idx]));
		idx = (idx + 1u) & VT_GPI_EV_MASK;
	}
	vt_dcache_flush(&g_vt_dma.ev_ring[0], sizeof(g_vt_dma.ev_ring));
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#endif
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_DOORBELL(0u, 0u),
	             (uint32_t)(ev_pa + (uint64_t)((to_idx + VT_GPI_EV_SLOTS - 1u) & VT_GPI_EV_MASK) * 16u));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_SRC_IEOB_CLR(0u), VENICE_GPI_SRC_IEOB_CLR_BIT);
}

static void
vt_gpi_diag_cntxt_line(const struct venice_touch_config *cfg, const char *tag, const char *name,
                       bool is_ev, uint32_t k, uint32_t extra)
{
	uint32_t r[8];
	for (uint32_t i = 0u; i < 8u; i++) {
		/* CNTXT_0..CNTXT_7 (gpi.c:121-129) */
		r[i] = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
		                    is_ev ? VENICE_GPI_EV_CNTXT_REG(0u, 0u, i) : VENICE_GPI_CH_CNTXT_REG(0u, k, i));
	}
	char l[300];
	snprintf(l, sizeof(l),
	         "VENICE-TOUCH-GPIDMA-DIAG: %s %s=[%x %x %x %x %x %x %x %x] want=0x%x\n",
	         tag, name, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], extra);
	vt_log_str(l);
}

/* Timeout / error diagnostic. Read-only. Every line < 300 chars. */
static void
vt_gpi_log_timeout_diag(const struct venice_touch_config *cfg, const char *tag,
                        const struct vt_gpi_poll *p)
{
	char l[300];
	vt_gpi_diag_cntxt_line(cfg, tag, "ch0", false, 0u, p->want_tx_rp);
	vt_gpi_diag_cntxt_line(cfg, tag, "ch1", false, 1u, p->want_rx_rp);
	vt_gpi_diag_cntxt_line(cfg, tag, "ev0", true, 0u, p->ev_rp0);

	uint32_t errlog = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_ERROR_LOG(0u));
	uint32_t glob   = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GLOB_IRQ_STTS(0u));
	uint32_t gen    = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GPII_IRQ_STTS(0u));
	g_vt.gpi_dma_errlog_last = errlog;
	snprintf(l, sizeof(l),
	         "VENICE-TOUCH-GPIDMA-DIAG: %s err_log=0x%x glob_stts=0x%x gpii_stts=0x%x n_ev=%u sw_idx=%u->%u "
	         "ev=[%08x %08x %08x %08x] code=%u rp_only=%u err=%u\n",
	         tag, errlog, glob, gen, p->n_ev, p->sw_idx0, g_vt.gpi_dma_ev_idx,
	         p->first_ev[0], p->first_ev[1], p->first_ev[2], p->first_ev[3],
	         p->code, p->rp_only ? 1u : 0u, p->err ? 1u : 0u);
	vt_log_str(l);

	if (g_vt.se_va != 0u && cfg->se_phys != 0u) {
		snprintf(l, sizeof(l),
		         "VENICE-TOUCH-GPIDMA-DIAG: %s se status=0x%x if_dis=0x%x fw=0x%x clk_sel=0x%x m_clk=0x%x "
		         "dma_en=0x%x gsi_ev=0x%x se_irq=0x%x\n",
		         tag,
		         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_STATUS),
		         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_IF_DISABLE_RO),
		         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_FW_REVISION_RO),
		         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_CLK_SEL),
		         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_SER_M_CLK_CFG),
		         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN),
		         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_GSI_EVENT_EN),
		         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_IRQ_EN));
		vt_log_str(l);
	}

	if (g_vt.smmu_va != 0u && cfg->smmu_phys != 0u) {
		uint32_t sgfsr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSR);
		uint32_t gs0   = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSYNR0);
		uint32_t gs1   = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSYNR1);
		uint32_t gs2   = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSYNR2);
		uint32_t cbfsr = 0u, far_lo = 0u, far_hi = 0u, fsynr0 = 0u;
		if (g_vt.gpi_dma_cb_idx >= 0 && g_vt.gpi_dma_cb_off != 0u) {
			uint32_t cb = g_vt.gpi_dma_cb_off;
			cbfsr  = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb + VENICE_SMMU_CB_FSR);
			far_lo = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb + VENICE_SMMU_CB_FAR_LO);
			far_hi = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb + VENICE_SMMU_CB_FAR_HI);
			fsynr0 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb + VENICE_SMMU_CB_FSYNR0);
		}
		g_vt.gpi_dma_sgfsr = sgfsr;
		g_vt.gpi_dma_cbfsr = cbfsr;
		snprintf(l, sizeof(l),
		         "VENICE-TOUCH-GPIDMA-DIAG: %s smmu sgfsr=0x%x sgfsynr0=0x%x sgfsynr1=0x%x sgfsynr2=0x%x "
		         "cb=%d cbfsr=0x%x far=0x%08x%08x fsynr0=0x%x\n",
		         tag, sgfsr, gs0, gs1, gs2, g_vt.gpi_dma_cb_idx, cbfsr, far_hi, far_lo, fsynr0);
		vt_log_str(l);
		if (sgfsr != 0u) {
			snprintf(l, sizeof(l),
			         "VENICE-TOUCH-GPIDMA-DIAG: %s smmu_global_fault sgfsr=0x%x sgfsynr1=0x%x\n",
			         tag, sgfsr, gs1);
			vt_log_str(l);
		}
	}
}

/* v43 read-only GPI/SE probe (design §4). Boot arg venice_touch_gpi_ro=1, default 0. Runs at
 * most once per boot, from vt_probe_qup_ro (init path) after the SE map and clock check.
 * Never called from quiesce/shutdown/teardown. Zero MMIO writes. It does NOT read doorbells
 * (+0x2000/+0x2100), CMD (+0x3008/+0x3010), any *_CLR, or UNSOURCED 0x3000/0x30b0/0x3210. */
static void
vt_gpi_ro_probe(const struct venice_touch_config *cfg, uint32_t fw_rev)
{
	if (!g_vt.gpi_ro_req || g_vt.gpi_ro_ran) {
		return;
	}
	g_vt.gpi_ro_ran = true;
	char l[300];
	const char *skip = NULL;

	/* Precondition 1 (design §4.1): SE/M_AHB/S_AHB CBCR CLK_OFF (bit31) == 0, read fresh. */
	if (g_vt.gcc_va == 0u || cfg->gcc_phys == 0u || cfg->gcc_se_cbcr_off == 0u ||
	    cfg->gcc_m_ahb_cbcr_off == 0u || cfg->gcc_s_ahb_cbcr_off == 0u) {
		skip = "gcc_unmapped";
	} else if (!vt_cbcr_is_on(vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_se_cbcr_off)) ||
	           !vt_cbcr_is_on(vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_m_ahb_cbcr_off)) ||
	           !vt_cbcr_is_on(vt_mmio_rd32(g_vt.gcc_va, cfg->gcc_phys, cfg->gcc_s_ahb_cbcr_off))) {
		skip = "clk_off";
	} else if (fw_rev == 0xffffffffu || ((fw_rev >> 8) & 0xffu) != VENICE_GENI_PROTO_SPI) {
		/* Precondition 2: FW_REVISION_RO != ~0 and proto[15:8] == SPI (design §4.1). */
		skip = "fw";
	} else {
		vt_ensure_gpi_smmu_maps(cfg);
		if (cfg->gpi_dma_phys == 0u || g_vt.gpi_va == 0u) {
			skip = "gpi_unmapped";
		}
	}
	if (skip != NULL) {
		snprintf(l, sizeof(l), "VENICE-TOUCH-GPIRO: skip=%s\n", skip);
		vt_log_str(l);
		return;
	}

	uint32_t qupver = (cfg->qup_wrap_phys != 0u && g_vt.wrap_va != 0u) ?
	                  vt_mmio_rd32(g_vt.wrap_va, cfg->qup_wrap_phys, VENICE_QUP_HW_VER_REG) : 0u;
	snprintf(l, sizeof(l),
	         "VENICE-TOUCH-GPIRO: se status=0x%x m_clk=0x%x if_dis=0x%x fw=0x%x clk_sel=0x%x dma_en=0x%x "
	         "m_irq_en=0x%x gsi_ev=0x%x se_irq=0x%x dma_if=0x%x hw0=0x%x hw1=0x%x qupver=0x%x\n",
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_STATUS),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_SER_M_CLK_CFG),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_IF_DISABLE_RO),
	         fw_rev,
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_CLK_SEL),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_EN),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_GSI_EVENT_EN),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_IRQ_EN),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_DMA_IF_EN_RO),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_HW_PARAM_0),
	         vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_HW_PARAM_1),
	         qupver);
	vt_log_str(l);

	for (uint32_t n = 0u; n < VENICE_GPI_RO_PROBE_GPII_MAX; n++) {
		uint32_t c0[8], c1[8], e0[8];
		c0[0] = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(n, 0u, 0u));
		if (n == 0u && c0[0] == 0xffffffffu) {
			/* design §4.4: first read returns all-ones -> stop */
			vt_log_str("VENICE-TOUCH-GPIRO: skip=dead_read g0 ch0_cntxt0=0xffffffff\n");
			return;
		}
		for (uint32_t r = 1u; r < 8u; r++) {
			c0[r] = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(n, 0u, r));
		}
		for (uint32_t r = 0u; r < 8u; r++) {
			c1[r] = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(n, 1u, r));
			e0[r] = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(n, 0u, r));
		}
		uint32_t sc0 = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH_0(n, 0u));
		uint32_t sc1 = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH_0(n, 1u));
		snprintf(l, sizeof(l),
		         "VENICE-TOUCH-GPIRO: g%u ch0=[%x %x %x %x %x %x %x %x] ch1=[%x %x %x %x %x %x %x %x] sc0=%x/%x\n",
		         n, c0[0], c0[1], c0[2], c0[3], c0[4], c0[5], c0[6], c0[7],
		         c1[0], c1[1], c1[2], c1[3], c1[4], c1[5], c1[6], c1[7], sc0, sc1);
		vt_log_str(l);
		snprintf(l, sizeof(l),
		         "VENICE-TOUCH-GPIRO: g%u ev0=[%x %x %x %x %x %x %x %x] type=%x msk=%x src_ch=%x src_ev=%x "
		         "glob=%x gen=%x intset=%x err=%x\n",
		         n, e0[0], e0[1], e0[2], e0[3], e0[4], e0[5], e0[6], e0[7],
		         vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_TYPE_IRQ(n)),
		         vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_TYPE_IRQ_MSK(n)),
		         vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_SRC_GPII_CH_IRQ(n)),
		         vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_SRC_EV_CH_IRQ(n)),
		         vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GLOB_IRQ_STTS(n)),
		         vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GPII_IRQ_STTS(n)),
		         vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CNTXT_INTSET(n)),
		         vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_ERROR_LOG(n)));
		vt_log_str(l);
	}
}

static int
vt_gpi_oneshot_gt9926_read(const struct venice_touch_config *cfg,
                           uint32_t reg_addr, uint8_t *out, uint32_t len)
{
	const uint32_t ev_slots = VT_GPI_EV_SLOTS;
	const uint32_t ev_ring_bytes = ev_slots * 16u;
	const uint32_t ch_ring_bytes = VT_GPI_CH_SLOTS * 16u;
	const uint32_t xfer_len = GT9926_SPI_READ_HDR_LEN + len;

	if (cfg->gpi_dma_phys == 0u || g_vt.gpi_va == 0u || g_vt.se_va == 0u || !out ||
	    xfer_len > sizeof(g_vt_dma.tx_buf)) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (!g_vt.info.smmu_bypass_ready) {
		return VENICE_TOUCH_ERR_ACCES;
	}

	g_vt.info.gpi_xfer_attempted = true;
	vt_zero(&g_vt_dma, sizeof(g_vt_dma));
	gt9926_build_spi_read(g_vt_dma.tx_buf, sizeof(g_vt_dma.tx_buf), reg_addr, len);

	uint64_t dma_pa = vt_kvtophys(&g_vt_dma);
	if (dma_pa == 0u) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	uint64_t ev_pa  = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, ev_ring);
	uint64_t tx_pa  = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, tx_ring);
	uint64_t rx_pa  = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, rx_ring);
	uint64_t txb_pa = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, tx_buf);
	uint64_t rxb_pa = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, rx_buf);

	/* SE into GPI mode exactly as geni_se_select_gpi_mode; every SE register written here is
	 * restored on every exit path (v42 left DMA_MODE_EN/GSI_EVENT_EN/CGC/OUTPUT_CTRL modified). */
	struct vt_gpi_se_save sv;
	vt_gpi_se_save(cfg, &sv);
	vt_gpi_se_select_gpi_mode(cfg);
	vt_gpi_config_polled_irqs(cfg);

	/* Allocate EV0 (gpi_alloc_ev_chan, gpi.c:1290-1333) */
	int err = vt_gsi_cmd_wait(cfg, true, 0u, VENICE_GSI_CH_CMD_ALLOC, VENICE_GSI_STATE_ALLOCATED);
	if (err != VENICE_TOUCH_OK) {
		goto out_restore;
	}
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 0u),
	             2u | (1u << 16) | (16u << 24));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 1u), ev_ring_bytes);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 2u), (uint32_t)ev_pa);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 3u), (uint32_t)(ev_pa >> 32));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_DOORBELL_HI(0u, 0u), (uint32_t)(ev_pa >> 32));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 8u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 10u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 11u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 12u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 13u), 0u);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#endif
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_DOORBELL(0u, 0u),
	             (uint32_t)(ev_pa + (uint64_t)(ev_slots - 1u) * 16u));

	/* Allocate TX ch0 & RX ch1 (gpi_alloc_chan, gpi.c:1252-1287) */
	err = vt_gsi_cmd_wait(cfg, false, 0u, VENICE_GSI_CH_CMD_ALLOC, VENICE_GSI_STATE_ALLOCATED);
	if (err != VENICE_TOUCH_OK) {
		goto out_teardown;
	}
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 0u, 0u),
	             2u | (1u << 3) | (16u << 24));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 0u, 1u), ch_ring_bytes);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 0u, 2u), (uint32_t)tx_pa);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 0u, 3u), (uint32_t)(tx_pa >> 32));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_DOORBELL_HI(0u, 0u), (uint32_t)(tx_pa >> 32));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 0u, 0u), 0x00010010u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 0u, 1u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 0u, 2u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 0u, 3u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_QOS(0u, 0u), 1u);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#endif

	err = vt_gsi_cmd_wait(cfg, false, 1u, VENICE_GSI_CH_CMD_ALLOC, VENICE_GSI_STATE_ALLOCATED);
	if (err != VENICE_TOUCH_OK) {
		goto out_teardown;
	}
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 1u, 0u),
	             2u | (16u << 24));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 1u, 1u), ch_ring_bytes);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 1u, 2u), (uint32_t)rx_pa);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 1u, 3u), (uint32_t)(rx_pa >> 32));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_DOORBELL_HI(0u, 1u), (uint32_t)(rx_pa >> 32));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 1u, 0u), 0x00000010u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 1u, 1u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 1u, 2u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 1u, 3u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_QOS(0u, 1u), 1u);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#endif

	err = vt_gsi_cmd_wait(cfg, false, 0u, VENICE_GSI_CH_CMD_START, VENICE_GSI_STATE_STARTED);
	if (err == VENICE_TOUCH_OK) {
		err = vt_gsi_cmd_wait(cfg, false, 1u, VENICE_GSI_CH_CMD_START, VENICE_GSI_STATE_STARTED);
	}
	if (err != VENICE_TOUCH_OK) {
		goto out_teardown;
	}

	uint32_t div = (cfg->se_src_hz != 0u && cfg->spi_hz != 0u) ?
	               ((cfg->se_src_hz + cfg->spi_hz - 1u) / cfg->spi_hz) : 20u;
	if (div == 0u) {
		div = 1u;
	}
	vt_gpi_build_duplex_tres(&g_vt_dma.tx_ring[0], &g_vt_dma.tx_ring[1], &g_vt_dma.tx_ring[2],
	                         &g_vt_dma.rx_ring[0], div, xfer_len, g_vt_dma.tx_buf, txb_pa, rxb_pa);
	vt_dcache_flush(&g_vt_dma, sizeof(g_vt_dma));
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#endif

	struct vt_gpi_poll p;
	vt_zero(&p, sizeof(p));
	p.want_tx_rp = (uint32_t)(tx_pa + 48u);
	p.want_rx_rp = (uint32_t)(rx_pa + 16u);
	p.ev_rp0 = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
	                        VENICE_GPI_EV_CNTXT_REG(0u, 0u, VENICE_GPI_CNTXT_RING_RP_LSB));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_DOORBELL(0u, 1u), p.want_rx_rp);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_DOORBELL(0u, 0u), p.want_tx_rp);

	uint32_t sw_idx = 0u;
	vt_gpi_poll_completion(cfg, &sw_idx, 400u, 50u, &p);
	vt_dcache_flush(g_vt_dma.rx_buf, sizeof(g_vt_dma.rx_buf));
	g_vt.gpi_dma_ev_code_last = p.code;
	if (!p.ok || p.err) {
		vt_gpi_log_timeout_diag(cfg, p.err ? "oneshot_err" : "oneshot_timeout", &p);
		err = p.err ? VENICE_TOUCH_ERR_IO : VENICE_TOUCH_ERR_TIMEDOUT;
	} else {
		err = VENICE_TOUCH_OK;
	}
	g_vt.info.gpi_error_log = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_ERROR_LOG(0u));

out_teardown:
	vt_gpi_teardown_gpii0(cfg);
out_restore:
	vt_gpi_se_restore(cfg, &sv);
	if (err != VENICE_TOUCH_OK) {
		return err;
	}
	vt_copy(out, g_vt_dma.rx_buf + GT9926_SPI_READ_HDR_LEN, len);
	g_vt.info.gpi_xfer_ok = !vt_bytes_all_blank(out, len);
	return g_vt.info.gpi_xfer_ok ? VENICE_TOUCH_OK : VENICE_TOUCH_ERR_NODEV;
}

/* ========================================================================== */
/* v35 Tier 2: Opt-in 8 MHz gpi_dma4 Persistent SPI DMA + SMMU Save/Restore   */
/* ========================================================================== */

static void vt_tlmm_apply_spi_apps_func1(const struct venice_touch_config *cfg);
static size_t vt_build_spi_read_hdr(uint8_t *tx, size_t cap, uint32_t reg_addr,
                                    size_t read_len, uint32_t hdr_len);

static void
vt_gpi_log_summary(void)
{
	if (!g_vt.gpi_dma_req) {
		return;
	}
	char line[384];
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-GPIDMA: en=1 active=%u smr_idx=%d cb=%d s2cr=0x%x iova=0x%llx init_rc=%d div=%u "
	         "ev_cnt=%u xfer_us=%u max_us=%u ck_hdr=%u/%u ck_body=%u/%u retry=%u/%u both=%u seqm=%u "
	         "err=%u sgfsr=0x%x cbfsr=0x%x code=%u rp_only=%u errlog=0x%x fallback=%u restored=%u\n",
	         g_vt.gpi_dma_active ? 1u : 0u,
	         g_vt.gpi_dma_smr_idx,
	         g_vt.gpi_dma_cb_idx,
	         g_vt.gpi_dma_active_s2cr,
	         (unsigned long long)g_vt.gpi_dma_iova_base,
	         g_vt.gpi_dma_init_rc,
	         g_vt.gpi_dma_div,
	         g_vt.gpi_dma_ev_cnt,
	         g_vt.gpi_dma_last_xfer_us,
	         g_vt.gpi_dma_xfer_max_us,
	         g_vt.gpi_dma_ck_hdr_ok, g_vt.gpi_dma_ck_hdr_tot,
	         g_vt.gpi_dma_ck_body_ok, g_vt.gpi_dma_ck_body_tot,
	         g_vt.gpi_dma_ck_retry_ok, g_vt.gpi_dma_ck_retries,
	         g_vt.gpi_dma_ck_both_bad,
	         g_vt.gpi_dma_seq_mismatch,
	         g_vt.gpi_dma_errs,
	         g_vt.gpi_dma_sgfsr,
	         g_vt.gpi_dma_cbfsr,
	         g_vt.gpi_dma_ev_code_last,
	         g_vt.gpi_dma_rp_only,
	         g_vt.gpi_dma_errlog_last,
	         g_vt.gpi_dma_fallback ? 1u : 0u,
	         g_vt.gpi_dma_smmu_restored ? 1u : 0u);
	vt_log_str(line);
}

static int
vt_gpi_cb_tlb_sync(const struct venice_touch_config *cfg, uint32_t cb_off, uint32_t asid)
{
	vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TLBIASID, asid);
	vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TLBSYNC, 1u);
	for (uint32_t i = 0u; i < 1000u; i++) {
		if ((vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TLBSTATUS) & 1u) == 0u) {
			return VENICE_TOUCH_OK;
		}
		vt_udelay(10u);
	}
	return VENICE_TOUCH_ERR_TIMEDOUT;
}

static int
vt_gpi_smmu_build_pt(uint64_t *out_l1_pa)
{
	vt_zero(&g_vt_pt, sizeof(g_vt_pt));
	uint64_t l1_pa = vt_kvtophys(&g_vt_pt.l1[0]);
	uint64_t l2_pa = vt_kvtophys(&g_vt_pt.l2[0]);
	uint64_t l3_pa = vt_kvtophys(&g_vt_pt.l3[0]);
	if (l1_pa == 0u || l2_pa == 0u || l3_pa == 0u ||
	    l1_pa > UINT64_C(0xfffffffff) || l2_pa > UINT64_C(0xfffffffff) ||
	    l3_pa > UINT64_C(0xfffffffff) ||
	    ((l1_pa | l2_pa | l3_pa) & UINT64_C(0xfff)) != 0u) {
		return VENICE_TOUCH_ERR_ACCES;
	}
	const uint32_t l1_idx = (uint32_t)((VENICE_TOUCH_GPI_IOVA_BASE >> 30) & 0x1ffu);
	const uint32_t l2_idx = (uint32_t)((VENICE_TOUCH_GPI_IOVA_BASE >> 21) & 0x1ffu);
	const uint32_t l3_base = (uint32_t)((VENICE_TOUCH_GPI_IOVA_BASE >> 12) & 0x1ffu);
	if (l3_base + 4u > 512u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	g_vt_pt.l1[l1_idx] = (l2_pa & UINT64_C(0x0000fffffffff000)) | VENICE_PTE_TABLE;
	g_vt_pt.l2[l2_idx] = (l3_pa & UINT64_C(0x0000fffffffff000)) | VENICE_PTE_TABLE;
	const uint8_t *dma_base = (const uint8_t *)&g_vt_dma;
	uint64_t pte_flags = ((g_vt.gpi_dma_diag & 0x4u) != 0u) ?
	                     VENICE_PTE_L3_WBWA_FLAGS : VENICE_PTE_L3_NC_FLAGS;
	for (uint32_t p = 0u; p < 4u; p++) {
		uint64_t pg_pa = vt_kvtophys(dma_base + (size_t)p * 4096u);
		if (pg_pa == 0u || pg_pa > UINT64_C(0xfffffffff) || (pg_pa & UINT64_C(0xfff)) != 0u) {
			return VENICE_TOUCH_ERR_ACCES;
		}
		g_vt_pt.l3[l3_base + p] = (pg_pa & UINT64_C(0x0000fffffffff000)) | pte_flags;
	}
	vt_dcache_flush(&g_vt_pt, sizeof(g_vt_pt));
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb sy" ::: "memory");
#endif
	*out_l1_pa = l1_pa;
	return VENICE_TOUCH_OK;
}

static int
vt_gpi_smmu_arm(const struct venice_touch_config *cfg)
{
	g_vt.gpi_dma_smr_idx = -1;
	g_vt.gpi_dma_smr2_idx = -1;
	g_vt.gpi_dma_smr2_mod = false;
	g_vt.gpi_dma_saved_smr2 = 0u;
	g_vt.gpi_dma_saved_s2cr2 = 0u;
	g_vt.gpi_dma_cb_idx = -1;
	g_vt.gpi_dma_cb_off = 0u;
	g_vt.gpi_dma_saved_sctlr = 0u;
	g_vt.gpi_dma_smmu_mod = false;
	g_vt.gpi_dma_smmu_restored = false;
	g_vt.gpi_dma_active_s2cr = 0u;
	g_vt.gpi_dma_iova_base = 0u;
	g_vt.gpi_dma_sgfsr = 0u;
	g_vt.gpi_dma_cbfsr = 0u;
	g_vt.gpi_dma_cbfar = 0u;
	g_vt.gpi_dma_cbar_rb = 0u;
	g_vt.gpi_dma_cba2r_rb = 0u;
	g_vt.gpi_dma_sctlr_rb = 0u;
	g_vt.gpi_dma_ttbr0_rb = 0u;

	if (cfg->smmu_phys == 0u || g_vt.smmu_va == 0u) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	uint32_t scr0 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SCR0);
	uint32_t idr0 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_IDR0);
	uint32_t idr1 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_IDR1);
	uint32_t num_smrs = idr0 & 0xffu;
	uint32_t num_cbs = idr1 & 0xffu;
	uint32_t pagesize = (idr1 & (1u << 31)) ? 65536u : 4096u;
	uint32_t num_pages = 1u << (((idr1 >> 28) & 7u) + 1u);

	if ((scr0 & VENICE_SMMU_SCR0_CLIENTPD) != 0u ||
	    (scr0 & VENICE_SMMU_SCR0_USFCFG) == 0u) {
		/* Unmatched streams already bypass; no SMMU write required. */
		g_vt.gpi_dma_iova_base = vt_kvtophys(&g_vt_dma);
		g_vt.gpi_dma_smmu_restored = true;
		return VENICE_TOUCH_OK;
	}
	if (pagesize != 4096u || num_smrs < 8u || num_smrs > 160u ||
	    num_cbs < 8u || num_cbs > 128u ||
	    ((uint64_t)(num_pages + num_cbs) * (uint64_t)pagesize) > VENICE_TOUCH_SMMU_SIZE) {
		return VENICE_TOUCH_ERR_NODEV;
	}

	struct venice_smmu_inst_state *gst =
	    &g_venice_smmu_global_state.inst[VENICE_SMMU_INST_APPS];
	vsmmu_spin_lock(&gst->spinlock);
	venice_smmu_init_inst_locked(gst, VENICE_SMMU_INST_APPS);

	uint8_t cb_used[128];
	vt_zero(cb_used, sizeof(cb_used));
	for (uint32_t c = 0u; c < num_cbs && c < VSMMU_MAX_CBS; c++) {
		if (vsmmu_bmap_test(gst->cb_active_bmap, c)) {
			cb_used[c] = 1u;
		}
	}
	int32_t free_idx = -1;
	int32_t free_idx2 = -1;
	bool sid123_matched = false;

	/* Scan all SMRs: track used CBs and check if SID 0x0136 / 0x0123 already match. */
	for (uint32_t n = 0u; n < num_smrs && VENICE_SMMU_SMR(n) < 0xc00u; n++) {
		uint32_t smr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(n));
		if ((smr & VENICE_SMMU_SMR_VALID) == 0u) {
			continue;
		}
		uint32_t s2cr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(n));
		uint32_t stype = (s2cr & VENICE_SMMU_S2CR_TYPE_MASK) >> VENICE_SMMU_S2CR_TYPE_SHIFT;
		uint32_t cb = s2cr & VENICE_SMMU_S2CR_CBNDX_MASK;
		if (stype == VENICE_SMMU_S2CR_TYPE_TRANS && cb < num_cbs) {
			cb_used[cb] = 1u;
		}
		uint32_t stream = smr & 0x7fffu;
		uint32_t mask = (smr >> 16) & 0x7fffu;
		if (((stream ^ VENICE_SMMU_SID_QUP4_WRAP) & ~mask) == 0u) {
			sid123_matched = true;
		}
		if (((stream ^ VENICE_SMMU_SID_GPI_DMA4) & ~mask) != 0u) {
			continue;
		}
		g_vt.gpi_dma_smr_idx = (int32_t)n;
		g_vt.gpi_dma_active_s2cr = s2cr;
		if (stype == VENICE_SMMU_S2CR_TYPE_BYPASS) {
			vsmmu_spin_unlock(&gst->spinlock);
			g_vt.gpi_dma_iova_base = vt_kvtophys(&g_vt_dma);
			g_vt.gpi_dma_smmu_restored = true;
			return VENICE_TOUCH_OK;
		}
		gst->multi_match_prevented_cnt++;
		vsmmu_spin_unlock(&gst->spinlock);
		return VENICE_TOUCH_ERR_ACCES;
	}

	/* Strictly allocate from Touch's dedicated SMR[17..19] (never SMR[16] owned by USB Cold!),
	 * falling back only to dynamic pool SMR[48..135]. */
	for (uint32_t pass = 0u; pass < 2u; pass++) {
		uint32_t s_start = (pass == 0u) ? VSMMU_APPS_TOUCH_SMR_BASE : VSMMU_APPS_DYN_SMR_BASE;
		uint32_t s_end = (pass == 0u) ?
		    (VSMMU_APPS_TOUCH_SMR_BASE + VSMMU_APPS_TOUCH_SMR_CNT) : VSMMU_APPS_DYN_SMR_LIMIT;
		if (s_end > num_smrs) {
			s_end = num_smrs;
		}
		for (uint32_t n = s_start; n < s_end && VENICE_SMMU_SMR(n) < 0xc00u; n++) {
			if (vsmmu_bmap_test(gst->smr_active_bmap, n)) {
				continue;
			}
			uint32_t smr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(n));
			if ((smr & VENICE_SMMU_SMR_VALID) != 0u) {
				continue;
			}
			if (free_idx < 0) {
				free_idx = (int32_t)n;
			} else if (!sid123_matched && free_idx2 < 0) {
				free_idx2 = (int32_t)n;
				break;
			}
		}
		if (free_idx >= 0 && (sid123_matched || free_idx2 >= 0)) {
			break;
		}
	}
	if (free_idx < 0 || (!sid123_matched && free_idx2 < 0)) {
		vsmmu_spin_unlock(&gst->spinlock);
		g_vt.gpi_dma_smmu_restored = true;
		return VENICE_TOUCH_ERR_NODEV;
	}

	const bool bypass_cb = ((g_vt.gpi_dma_diag & 0x1u) != 0u);
	uint32_t idx = (uint32_t)free_idx;
	uint32_t saved_smr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx));
	uint32_t saved_s2cr = 0u;
	if ((saved_smr & VENICE_SMMU_SMR_VALID) != 0u) {
		vsmmu_spin_unlock(&gst->spinlock);
		return VENICE_TOUCH_ERR_ACCES;
	}
	saved_smr = 0u;

	uint64_t l1_pa = 0u;
	if (!bypass_cb) {
		int pt_rc = vt_gpi_smmu_build_pt(&l1_pa);
		if (pt_rc != VENICE_TOUCH_OK) {
			vsmmu_spin_unlock(&gst->spinlock);
			g_vt.gpi_dma_smmu_restored = true;
			return pt_rc;
		}
	}

	/* Strictly allocate from Touch's dedicated CB[17..19] (never USB CB[16], never XBL CB[0..5],
	 * never TZ/HYP CB[84..86]), with fallback only to dynamic pool CB[36..83].
	 * Allow reclaiming Touch's own Stage-1 CB (0x10000) across sleep/wake cycles so CBAR=0x1f300
	 * left by vt_gpi_smmu_restore never leaks CBs! */
	uint32_t want_cbar = bypass_cb ? VENICE_SMMU_CBAR_BYPASS_S1 : VENICE_SMMU_CBAR_STAGE_1;
	int32_t cb_sel = -1;
	uint32_t cb_off = 0u;
	uint32_t saved_sctlr = 0u;
	uint32_t got_cba2r = 0u;
	uint32_t got_cbar = 0u;
	const uint32_t cb_ranges[2][2] = {
		{ VSMMU_APPS_TOUCH_CB_BASE,
		  num_cbs < (VSMMU_APPS_TOUCH_CB_BASE + VSMMU_APPS_TOUCH_CB_CNT) ?
		      num_cbs : (VSMMU_APPS_TOUCH_CB_BASE + VSMMU_APPS_TOUCH_CB_CNT) },
		{ VSMMU_APPS_DYN_CB_BASE,
		  num_cbs < VSMMU_APPS_DYN_CB_LIMIT ? num_cbs : VSMMU_APPS_DYN_CB_LIMIT },
	};
	for (uint32_t pass = 0u; pass < 2u && cb_sel < 0; pass++) {
		uint32_t start = cb_ranges[pass][0];
		uint32_t end = cb_ranges[pass][1];
		for (uint32_t cb = start; cb < end; cb++) {
			if (cb_used[cb] != 0u) {
				continue;
			}
			uint32_t cand_off = (num_pages + cb) * pagesize;
			uint32_t cand_sctlr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cand_off + VENICE_SMMU_CB_SCTLR);
			if ((cand_sctlr & VENICE_SMMU_CB_SCTLR_M) != 0u) {
				continue;
			}
			uint32_t ocbar = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_GR1_CBAR(cb));
			uint32_t ocba2r = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_GR1_CBA2R(cb));
			/* Skip EL2-locked / Stage-2 / Fault / S1+S2 banks, while permitting Stage-1 (0x10000)
			 * reuse inside Touch's own dedicated CB[17..19] across sleep/wake cycles! */
			if (ocbar == 0xffffffffu ||
			    (ocba2r != 0u && (ocba2r & ~1u) != 0u) ||
			    (ocbar != 0u && ((ocbar & 0x30000u) != 0x10000u || pass != 0u))) {
				g_vt.v55_smmu_cb_cbar_skipped++;
				continue;
			}
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cand_off + VENICE_SMMU_CB_SCTLR, 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_GR1_CBA2R(cb), VENICE_SMMU_CBA2R_VA64);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_GR1_CBAR(cb), want_cbar);
			uint32_t rb_cba2r = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_GR1_CBA2R(cb));
			uint32_t rb_cbar = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_GR1_CBAR(cb));
			if ((rb_cba2r & 1u) == 0u || (rb_cbar & 0x30000u) != 0x10000u) {
				vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cand_off + VENICE_SMMU_CB_SCTLR, 0u);
				continue;
			}
			cb_sel = (int32_t)cb;
			cb_off = cand_off;
			saved_sctlr = 0u; /* Never restore uninitialized power-on SRAM garbage */
			got_cba2r = rb_cba2r;
			got_cbar = rb_cbar;
			break;
		}
	}
	if (cb_sel < 0) {
		vsmmu_spin_unlock(&gst->spinlock);
		g_vt.gpi_dma_smmu_restored = true;
		return VENICE_TOUCH_ERR_NODEV;
	}

	uint32_t cb_idx = (uint32_t)cb_sel;
	uint64_t ttbr0 = bypass_cb ? 0u : (l1_pa | ((uint64_t)cb_idx << 48));
	uint32_t ttbr0_lo = (uint32_t)(ttbr0 & 0xffffffffu);
	uint32_t ttbr0_hi = (uint32_t)(ttbr0 >> 32);
	uint32_t want_s2cr = (VENICE_SMMU_S2CR_TYPE_TRANS << VENICE_SMMU_S2CR_TYPE_SHIFT) | cb_idx;
	uint32_t want_smr = VENICE_SMMU_SMR_VALID | VENICE_SMMU_SID_GPI_DMA4;

	/* Exact venice_hfi_disp / wifi hypervisor-accepted Stage-1 CB sequence (or bypass CB diag) */
	if (bypass_cb) {
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TCR2, 0x60u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TCR, 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR0_LO, 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR0_HI, 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR1_LO, 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR1_HI, 0u);
	} else {
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TCR2, VENICE_SMMU_TCR2_VAL);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TCR, VENICE_SMMU_TCR_36_BITS);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR0_LO, ttbr0_lo);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR0_HI, ttbr0_hi);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR1_LO, 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR1_HI, 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_MAIR0, VENICE_SMMU_MAIR0_VAL);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_MAIR1, 0u);
	}
	vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_FSR, VENICE_SMMU_CB_FSR_ALL);

	if (vt_gpi_cb_tlb_sync(cfg, cb_off, cb_idx) != VENICE_TOUCH_OK) {
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_SCTLR, 0u);
		vsmmu_spin_unlock(&gst->spinlock);
		g_vt.gpi_dma_smmu_restored = true;
		return VENICE_TOUCH_ERR_TIMEDOUT;
	}

	vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_SCTLR,
	             bypass_cb ? VENICE_SMMU_CB_SCTLR_BYP_VAL : VENICE_SMMU_CB_SCTLR_EN_VAL);
	vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx), want_s2cr);
	vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx), want_smr);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dmb sy" ::: "memory");
#endif
	uint32_t got_smr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx));
	uint32_t got_s2cr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx));
	uint32_t got_sctlr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_SCTLR);
	uint32_t got_ttbr0_lo = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR0_LO);
	uint32_t got_ttbr0_hi = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR0_HI);
	uint32_t got_tcr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TCR);

	bool ok = (got_smr == want_smr && (got_s2cr & 0x300ffu) == cb_idx);
	if (bypass_cb) {
		ok = ok && ((got_sctlr & VENICE_SMMU_CB_SCTLR_M) == 0u);
	} else {
		ok = ok &&
		     ((got_sctlr & VENICE_SMMU_CB_SCTLR_M) != 0u) &&
		     (got_ttbr0_lo == ttbr0_lo) &&
		     (got_ttbr0_hi == ttbr0_hi) &&
		     ((got_tcr & 0x3fu) == VENICE_SMMU_TCR_T0SZ_36);
	}
	if (!ok) {
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx), 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx), 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_SCTLR, 0u);
		(void)vt_gpi_cb_tlb_sync(cfg, cb_off, cb_idx);
#if !defined(VENICE_TOUCH_HOST_TEST)
		__asm__ volatile ("dmb sy" ::: "memory");
#endif
		vsmmu_spin_unlock(&gst->spinlock);
		g_vt.gpi_dma_smmu_restored = true;
		return VENICE_TOUCH_ERR_ACCES;
	}

	g_vt.gpi_dma_smr_idx = (int32_t)idx;
	g_vt.gpi_dma_cb_idx = (int32_t)cb_idx;
	g_vt.gpi_dma_cb_off = cb_off;
	g_vt.gpi_dma_saved_smr = saved_smr;
	g_vt.gpi_dma_saved_s2cr = saved_s2cr;
	g_vt.gpi_dma_saved_sctlr = saved_sctlr;
	g_vt.gpi_dma_active_s2cr = got_s2cr;
	g_vt.gpi_dma_cbar_rb = got_cbar;
	g_vt.gpi_dma_cba2r_rb = got_cba2r;
	g_vt.gpi_dma_sctlr_rb = got_sctlr;
	g_vt.gpi_dma_ttbr0_rb = ((uint64_t)got_ttbr0_hi << 32) | (uint64_t)got_ttbr0_lo;
	g_vt.gpi_dma_iova_base = bypass_cb ? vt_kvtophys(&g_vt_dma) : VENICE_TOUCH_GPI_IOVA_BASE;
	g_vt.gpi_dma_smmu_mod = true;
	g_vt.gpi_dma_smmu_restored = false;

	if (free_idx2 >= 0) {
		uint32_t idx2 = (uint32_t)free_idx2;
		uint32_t saved_smr2 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx2));
		if ((saved_smr2 & VENICE_SMMU_SMR_VALID) != 0u) {
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx), 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx), 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_SCTLR, 0u);
			(void)vt_gpi_cb_tlb_sync(cfg, cb_off, cb_idx);
#if !defined(VENICE_TOUCH_HOST_TEST)
			__asm__ volatile ("dmb sy" ::: "memory");
#endif
			vsmmu_spin_unlock(&gst->spinlock);
			g_vt.gpi_dma_smmu_mod = false;
			g_vt.gpi_dma_smmu_restored = true;
			return VENICE_TOUCH_ERR_ACCES;
		}
		uint32_t want_smr2 = VENICE_SMMU_SMR_VALID | VENICE_SMMU_SID_QUP4_WRAP;
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx2), want_s2cr);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx2), want_smr2);
#if !defined(VENICE_TOUCH_HOST_TEST)
		__asm__ volatile ("dmb sy" ::: "memory");
#endif
		uint32_t got_smr2 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx2));
		uint32_t got_s2cr2 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx2));
		if (got_smr2 != want_smr2 || (got_s2cr2 & 0x300ffu) != cb_idx) {
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx2), 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx2), 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx), 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx), 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_SCTLR, 0u);
			(void)vt_gpi_cb_tlb_sync(cfg, cb_off, cb_idx);
#if !defined(VENICE_TOUCH_HOST_TEST)
			__asm__ volatile ("dmb sy" ::: "memory");
#endif
			vsmmu_spin_unlock(&gst->spinlock);
			g_vt.gpi_dma_smmu_mod = false;
			g_vt.gpi_dma_smmu_restored = true;
			return VENICE_TOUCH_ERR_ACCES;
		}
		g_vt.gpi_dma_smr2_idx = (int32_t)idx2;
		g_vt.gpi_dma_saved_smr2 = 0u;
		g_vt.gpi_dma_saved_s2cr2 = 0u;
		g_vt.gpi_dma_smr2_mod = true;
		if (idx2 < VSMMU_MAX_SMRS) {
			vsmmu_bmap_set(gst->smr_active_bmap, idx2);
			gst->smr_owner[idx2] = (uint8_t)VENICE_SMMU_CLIENT_TOUCH_GPI;
		}
	}
	if (idx < VSMMU_MAX_SMRS) {
		vsmmu_bmap_set(gst->smr_active_bmap, idx);
		gst->smr_owner[idx] = (uint8_t)VENICE_SMMU_CLIENT_TOUCH_GPI;
	}
	if (cb_idx < VSMMU_MAX_CBS) {
		vsmmu_bmap_set(gst->cb_active_bmap, cb_idx);
		gst->cb_owner[cb_idx] = (uint8_t)VENICE_SMMU_CLIENT_TOUCH_GPI;
	}
	vsmmu_spin_unlock(&gst->spinlock);
	return VENICE_TOUCH_OK;
}

static void
vt_gpi_smmu_restore(const struct venice_touch_config *cfg)
{
	if (!g_vt.gpi_dma_smmu_mod || g_vt.gpi_dma_smr_idx < 0 ||
	    cfg->smmu_phys == 0u || g_vt.smmu_va == 0u) {
		if (!g_vt.gpi_dma_smmu_mod) {
			g_vt.gpi_dma_smmu_restored = true;
		}
		return;
	}
	uint32_t idx = (uint32_t)g_vt.gpi_dma_smr_idx;
	uint32_t cb_off = g_vt.gpi_dma_cb_off;
	g_vt.gpi_dma_sgfsr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSR);
	if (g_vt.gpi_dma_cb_idx >= 0) {
		g_vt.gpi_dma_cbfsr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_FSR);
		uint32_t far_lo = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_FAR_LO);
		uint32_t far_hi = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_FAR_HI);
		g_vt.gpi_dma_cbfar = (uint64_t)far_lo | ((uint64_t)far_hi << 32);
	}
	struct venice_smmu_inst_state *gst =
	    &g_venice_smmu_global_state.inst[VENICE_SMMU_INST_APPS];
	vsmmu_spin_lock(&gst->spinlock);
	venice_smmu_init_inst_locked(gst, VENICE_SMMU_INST_APPS);

	bool smr2_ok = true;
	int32_t restored_idx2 = -1;
	if (g_vt.gpi_dma_smr2_mod && g_vt.gpi_dma_smr2_idx >= 0) {
		restored_idx2 = g_vt.gpi_dma_smr2_idx;
		uint32_t idx2 = (uint32_t)restored_idx2;
		uint32_t cur_smr2 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx2));
		uint32_t expect_smr2 = VENICE_SMMU_SMR_VALID | VENICE_SMMU_SID_QUP4_WRAP;
		if ((cur_smr2 & VENICE_SMMU_SMR_VALID) == 0u || cur_smr2 == expect_smr2) {
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx2), 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx2), 0u);
			if (idx2 < VSMMU_MAX_SMRS) {
				gst->smr_owner[idx2] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
				vsmmu_bmap_clear(gst->smr_active_bmap, idx2);
			}
		} else {
			gst->foreign_teardown_prevented_cnt++;
			smr2_ok = false;
		}
		g_vt.gpi_dma_smr2_mod = false;
	}
	/* Never write CBAR/CBA2R during restore; verify ownership before clearing SMR/S2CR/CB */
	uint32_t cur_smr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx));
	uint32_t expect_smr = VENICE_SMMU_SMR_VALID | VENICE_SMMU_SID_GPI_DMA4;
	bool sctlr_ok = true;
	if ((cur_smr & VENICE_SMMU_SMR_VALID) == 0u || cur_smr == expect_smr) {
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx), 0u);
		vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx), 0u);
		if (idx < VSMMU_MAX_SMRS) {
			gst->smr_owner[idx] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
			vsmmu_bmap_clear(gst->smr_active_bmap, idx);
		}
		if (g_vt.gpi_dma_cb_idx >= 0) {
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_SCTLR, 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR0_LO, 0u);
			vt_mmio_wr32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_TTBR0_HI, 0u);
			(void)vt_gpi_cb_tlb_sync(cfg, cb_off, (uint32_t)g_vt.gpi_dma_cb_idx);
			sctlr_ok = (vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb_off + VENICE_SMMU_CB_SCTLR) == 0u);
			if ((uint32_t)g_vt.gpi_dma_cb_idx < VSMMU_MAX_CBS) {
				gst->cb_owner[(uint32_t)g_vt.gpi_dma_cb_idx] =
				    (uint8_t)VENICE_SMMU_CLIENT_NONE;
				vsmmu_bmap_clear(gst->cb_active_bmap, (uint32_t)g_vt.gpi_dma_cb_idx);
			}
		}
	} else {
		gst->foreign_teardown_prevented_cnt++;
		sctlr_ok = false;
	}
	vsmmu_spin_unlock(&gst->spinlock);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dmb sy" ::: "memory");
#endif
	if (restored_idx2 >= 0) {
		uint32_t idx2 = (uint32_t)restored_idx2;
		uint32_t got_smr2 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx2));
		uint32_t got_s2cr2 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx2));
		smr2_ok = (got_smr2 == g_vt.gpi_dma_saved_smr2 &&
		           got_s2cr2 == g_vt.gpi_dma_saved_s2cr2);
	}
	uint32_t got_smr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SMR(idx));
	uint32_t got_s2cr = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_S2CR(idx));
	g_vt.gpi_dma_smmu_mod = false;
	g_vt.gpi_dma_smmu_restored = (got_smr == g_vt.gpi_dma_saved_smr &&
	                              got_s2cr == g_vt.gpi_dma_saved_s2cr &&
	                              sctlr_ok && smr2_ok);
}

static void
vt_gpi_stream_teardown(const struct venice_touch_config *cfg, bool for_fallback)
{
	if (g_vt.gpi_va != 0u && cfg->gpi_dma_phys != 0u &&
	    (g_vt.gpi_dma_active || g_vt.gpi_dma_geni_saved)) {
		g_vt.gpi_dma_errlog_last = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_ERROR_LOG(0u));
		vt_gpi_teardown_gpii0(cfg);
	}
	g_vt.gpi_dma_active = false;
	if (g_vt.gpi_dma_geni_saved && g_vt.se_va != 0u && cfg->se_phys != 0u) {
		/* v43: also restores M_IRQ_EN (0x614) and SE_IRQ_EN (0xe1c) */
		vt_gpi_se_restore(cfg, &g_vt.gpi_dma_se);
		g_vt.gpi_dma_geni_saved = false;
	}
	if (g_vt.gpi_dma_tlmm_saved && g_vt.tlmm_va != 0u && cfg->tlmm_phys != 0u) {
		for (uint32_t i = 0u; i < 4u; i++) {
			uint32_t off = g_vt.gpi_dma_pins[i].pin * VENICE_TOUCH_TLMM_STRIDE;
			vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + 4u, g_vt.gpi_dma_pins[i].io);
			vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off, g_vt.gpi_dma_pins[i].cfg);
		}
		g_vt.gpi_dma_tlmm_saved = false;
	}
	vt_gpi_smmu_restore(cfg);
	if (for_fallback) {
		g_vt.gpi_dma_fallback = true;
		g_vt.info.use_bitbang = true;
	}
	if (g_vt.gpi_dma_req &&
	    (g_vt.gpi_dma_active || g_vt.gpi_dma_smmu_mod || g_vt.gpi_dma_geni_saved ||
	     g_vt.gpi_dma_tlmm_saved || g_vt.gpi_dma_init_rc != 0 ||
	     for_fallback || g_vt.gpi_dma_logged_init)) {
		vt_gpi_log_summary();
	}
}

/* v44/v45: per-step live USB CDC breadcrumb (active only when venice_touch_gpi_delay_s > 0). */
static void
vt_gpi_crumb_ms(const char *tag, uint64_t v0, uint64_t v1, uint32_t sleep_ms)
{
	if (g_vt.gpi_dma_delay_s == 0u) {
		return;
	}
	char l[160];
	snprintf(l, sizeof(l), "VENICE-TOUCH-GPIDMA-STEP: %s a=0x%llx b=0x%llx\n",
	         tag, (unsigned long long)v0, (unsigned long long)v1);
	vt_log_str(l);
#if defined(KERNEL)
	IOSleep(sleep_ms);
#else
	(void)sleep_ms;
#endif
}

static void
vt_gpi_crumb(const char *tag, uint64_t v0, uint64_t v1)
{
	vt_gpi_crumb_ms(tag, v0, v1, 150u);
}

static int
vt_gpi_stream_xfer(const struct venice_touch_config *cfg,
                   const uint8_t *tx, uint8_t *rx, uint32_t xfer_len)
{
#if defined(VENICE_TOUCH_HOST_GPI_SIM)
	/* Host-only: route the same xfer through the vendor gpi.ko DMA engine. */
	if (vt_gpi_sim_mode() == 1) {
		if (!g_vt.gpi_dma_active || !tx || xfer_len == 0u) {
			return VENICE_TOUCH_ERR_INVAL;
		}
		uint64_t t0 = vt_now_us();
		int rc = vt_gpi_sim_xfer(tx, xfer_len, rx);
		uint64_t t1 = vt_now_us();
		g_vt.gpi_dma_last_xfer_us = t1 >= t0 ? (uint32_t)(t1 - t0) : 0u;
		if (rc != 0) {
			g_vt.gpi_dma_errs++;
			g_vt.gpi_dma_consec_err++;
			return VENICE_TOUCH_ERR_TIMEDOUT;
		}
		g_vt.gpi_dma_ev_cnt++;
		g_vt.gpi_dma_consec_err = 0u;
		return VENICE_TOUCH_OK;
	}
#endif
	if (!g_vt.gpi_dma_active || !tx || xfer_len == 0u || xfer_len > VENICE_GPI_DMA_BUF_LEN) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	uint64_t dma_pa = g_vt.gpi_dma_iova_base != 0u ? g_vt.gpi_dma_iova_base : vt_kvtophys(&g_vt_dma);
	if (dma_pa == 0u) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	uint64_t t0 = vt_now_us();
	uint64_t ev_pa  = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, ev_ring);
	uint64_t tx_pa  = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, tx_ring);
	uint64_t rx_pa  = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, rx_ring);
	uint64_t txb_pa = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, tx_buf);
	uint64_t rxb_pa = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, rx_buf);

	vt_copy(g_vt_dma.tx_buf, tx, xfer_len);
	vt_zero(g_vt_dma.rx_buf, xfer_len);

	uint32_t t0_idx = g_vt.gpi_dma_tx_wp & VT_GPI_CH_MASK;
	uint32_t t1_idx = (g_vt.gpi_dma_tx_wp + 1u) & VT_GPI_CH_MASK;
	uint32_t t2_idx = (g_vt.gpi_dma_tx_wp + 2u) & VT_GPI_CH_MASK;
	uint32_t r0_idx = g_vt.gpi_dma_rx_wp & VT_GPI_CH_MASK;
	const bool diag_cfg0_only = ((g_vt.gpi_dma_diag & 0x10u) != 0u);
	const bool diag_tx_only   = (!diag_cfg0_only && (g_vt.gpi_dma_diag & 0x08u) != 0u);

	if (diag_cfg0_only) {
		g_vt_dma.tx_ring[t0_idx].dw[0] = ((8u - 4u) & 0x1fu) | VENICE_GPI_CONFIG0_PACK_EN;
		g_vt_dma.tx_ring[t0_idx].dw[1] = 0u;
		g_vt_dma.tx_ring[t0_idx].dw[2] = g_vt.gpi_dma_div & 0xfffu;
		g_vt_dma.tx_ring[t0_idx].dw[3] = VENICE_GPI_TRE_TYPE_CONFIG0 | VENICE_GPI_TRE_IEOT;
	} else {
		vt_gpi_build_duplex_tres(&g_vt_dma.tx_ring[t0_idx], &g_vt_dma.tx_ring[t1_idx],
		                         &g_vt_dma.tx_ring[t2_idx], &g_vt_dma.rx_ring[r0_idx],
		                         g_vt.gpi_dma_div, xfer_len, g_vt_dma.tx_buf, txb_pa, rxb_pa);
		if (diag_tx_only) {
			g_vt_dma.tx_ring[t1_idx].dw[0] = VENICE_GPI_SPI_GO_CMD_TX;
			g_vt_dma.tx_ring[t1_idx].dw[2] = 0u;
			g_vt_dma.tx_ring[t1_idx].dw[3] = VENICE_GPI_TRE_TYPE_GO | VENICE_GPI_TRE_CHAIN;
		}
	}

	vt_dcache_flush(&g_vt_dma.tx_ring[0], sizeof(g_vt_dma.tx_ring));
	vt_dcache_flush(&g_vt_dma.rx_ring[0], sizeof(g_vt_dma.rx_ring));
	vt_dcache_flush(g_vt_dma.tx_buf, xfer_len);
	vt_dcache_flush(g_vt_dma.rx_buf, xfer_len);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#endif

	uint32_t next_rx = (diag_cfg0_only || diag_tx_only) ?
	                   (g_vt.gpi_dma_rx_wp & VT_GPI_CH_MASK) :
	                   ((g_vt.gpi_dma_rx_wp + 1u) & VT_GPI_CH_MASK);
	uint32_t next_tx = diag_cfg0_only ?
	                   ((g_vt.gpi_dma_tx_wp + 1u) & VT_GPI_CH_MASK) :
	                   ((g_vt.gpi_dma_tx_wp + 3u) & VT_GPI_CH_MASK);
	struct vt_gpi_poll p;
	vt_zero(&p, sizeof(p));
	p.want_tx_rp = (uint32_t)(tx_pa + (uint64_t)next_tx * 16u);
	p.want_rx_rp = (uint32_t)(rx_pa + (uint64_t)next_rx * 16u);
	p.ev_rp0 = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
	                        VENICE_GPI_EV_CNTXT_REG(0u, 0u, VENICE_GPI_CNTXT_RING_RP_LSB));
	uint32_t sw_idx = g_vt.gpi_dma_ev_idx & VT_GPI_EV_MASK;
	const uint32_t sw_idx0 = sw_idx;
	if (g_vt.gpi_dma_xfer_trace) {
		vt_gpi_crumb("S18_pre_db", p.want_tx_rp, p.want_rx_rp);
	}
	if (!diag_cfg0_only && !diag_tx_only) {
		vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_DOORBELL(0u, 1u), p.want_rx_rp);
		if (g_vt.gpi_dma_xfer_trace) {
			vt_gpi_crumb("S19_post_db1", p.want_rx_rp, 0u);
			if (g_vt.smmu_va != 0u && cfg->smmu_phys != 0u) {
				uint32_t sg = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSR);
				uint32_t s1 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSYNR1);
				uint32_t cf = (g_vt.gpi_dma_cb_idx >= 0 && g_vt.gpi_dma_cb_off != 0u) ?
				              vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, g_vt.gpi_dma_cb_off + VENICE_SMMU_CB_FSR) : 0u;
				vt_gpi_crumb("S19b_db1_smmu", ((uint64_t)sg << 32) | cf, s1);
			}
			{
				uint32_t ch1_rp = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
				                               VENICE_GPI_CH_CNTXT_REG(0u, 1u, VENICE_GPI_CNTXT_RING_RP_LSB));
				uint32_t el = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_ERROR_LOG(0u));
				uint32_t ti = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_TYPE_IRQ(0u));
				vt_gpi_crumb("S19c_db1_gpi", ((uint64_t)ch1_rp << 32) | el, ti);
			}
		}
	}
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_DOORBELL(0u, 0u), p.want_tx_rp);
	if (g_vt.gpi_dma_xfer_trace) {
		vt_gpi_crumb_ms("S20_post_db0", p.ev_rp0, (uint64_t)g_vt.gpi_dma_diag, 500u);
		/* S20a_woke_ram: ZERO MMIO reads! Inspect ev_ring & rx_buf purely in RAM. */
		vt_dcache_flush(&g_vt_dma.ev_ring[0], sizeof(g_vt_dma.ev_ring));
		vt_dcache_flush(g_vt_dma.rx_buf, sizeof(g_vt_dma.rx_buf));
		const volatile uint32_t *evp = (const volatile uint32_t *)&g_vt_dma.ev_ring[sw_idx & VT_GPI_EV_MASK].dw[0];
		uint32_t ev_d2 = evp[2], ev_d3 = evp[3];
		uint32_t rx8_11 = 0u;
		if (xfer_len >= 12u) {
			rx8_11 = ((uint32_t)g_vt_dma.rx_buf[8]) |
			         ((uint32_t)g_vt_dma.rx_buf[9] << 8) |
			         ((uint32_t)g_vt_dma.rx_buf[10] << 16) |
			         ((uint32_t)g_vt_dma.rx_buf[11] << 24);
		}
		vt_gpi_crumb("S20a_woke_ram", ((uint64_t)ev_d3 << 32) | ev_d2, rx8_11);
		/* S20b_smmu: SMMU ONLY! */
		if (g_vt.smmu_va != 0u && cfg->smmu_phys != 0u) {
			uint32_t sg = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSR);
			uint32_t s1 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSYNR1);
			uint32_t cf = 0u, far_lo = 0u, far_hi = 0u, fsynr0 = 0u;
			if (g_vt.gpi_dma_cb_idx >= 0 && g_vt.gpi_dma_cb_off != 0u) {
				uint32_t cb = g_vt.gpi_dma_cb_off;
				cf     = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb + VENICE_SMMU_CB_FSR);
				far_lo = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb + VENICE_SMMU_CB_FAR_LO);
				far_hi = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb + VENICE_SMMU_CB_FAR_HI);
				fsynr0 = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, cb + VENICE_SMMU_CB_FSYNR0);
			}
			uint64_t far = ((uint64_t)far_hi << 32) | far_lo;
			vt_gpi_crumb("S20b_smmu", ((uint64_t)sg << 32) | cf, s1);
			vt_gpi_crumb("S20b2_far", far, fsynr0);
		}
		/* S20c_se: SE0 ONLY! */
		if (g_vt.se_va != 0u && cfg->se_phys != 0u) {
			uint32_t st = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_STATUS);
			uint32_t mi = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_STATUS);
			uint32_t io = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_IOS);
			vt_gpi_crumb("S20c_se", ((uint64_t)st << 32) | mi, io);
		}
		/* S20d_gpi_err: GPI ERR ONLY! */
		{
			uint32_t el = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_ERROR_LOG(0u));
			uint32_t ti = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_TYPE_IRQ(0u));
			uint32_t gl = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GLOB_IRQ_STTS(0u));
			uint32_t gn = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_GPII_IRQ_STTS(0u));
			vt_gpi_crumb("S20d_gpi_err", ((uint64_t)el << 32) | ti, ((uint64_t)gl << 32) | gn);
		}
		/* S20e_gpi_rp: GPI RP ONLY! */
		{
			uint32_t c0rp = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
			                             VENICE_GPI_CH_CNTXT_REG(0u, 0u, VENICE_GPI_CNTXT_RING_RP_LSB));
			uint32_t c1rp = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
			                             VENICE_GPI_CH_CNTXT_REG(0u, 1u, VENICE_GPI_CNTXT_RING_RP_LSB));
			uint32_t e0rp = vt_mmio_rd32(g_vt.gpi_va, cfg->gpi_dma_phys,
			                             VENICE_GPI_EV_CNTXT_REG(0u, 0u, VENICE_GPI_CNTXT_RING_RP_LSB));
			vt_gpi_crumb("S20e_gpi_rp", ((uint64_t)c0rp << 32) | c1rp, e0rp);
		}
	}

	/* v42 bound kept: 1000 x 20 us */
	vt_gpi_poll_completion(cfg, &sw_idx, 1000u, 20u, &p);
	if (g_vt.gpi_dma_xfer_trace) {
		vt_gpi_crumb("S21_post_poll",
		             ((uint64_t)(p.ok ? 1u : 0u) << 16) | ((uint64_t)(p.err ? 1u : 0u) << 8) | p.code,
		             ((uint64_t)p.ch0_rp << 32) | p.ch1_rp);
	}
	uint64_t t1 = vt_now_us();
	g_vt.gpi_dma_last_xfer_us = t1 >= t0 ? (uint32_t)(t1 - t0) : 0u;
	if (g_vt.gpi_dma_last_xfer_us > g_vt.gpi_dma_xfer_max_us) {
		g_vt.gpi_dma_xfer_max_us = g_vt.gpi_dma_last_xfer_us;
	}
	g_vt.gpi_dma_ev_code_last = p.code;

	if (!p.ok || p.err) {
		g_vt.gpi_dma_ev_idx = sw_idx;
		if (p.err) {
			g_vt.gpi_dma_ev_errs++;
		}
		vt_gpi_log_timeout_diag(cfg, p.err ? "xfer_err" : "xfer_timeout", &p);
		if (sw_idx != sw_idx0) {
			/* Return consumed event slots to hardware even on error. */
			vt_gpi_ev_recycle(cfg, ev_pa, sw_idx0, sw_idx);
		}
		g_vt.gpi_dma_errs++;
		g_vt.gpi_dma_consec_err++;
		return p.err ? VENICE_TOUCH_ERR_IO : VENICE_TOUCH_ERR_TIMEDOUT;
	}
	if (p.rp_only) {
		/* RP-only completion (no event visible in memory): derive the index from EV0
		 * RING_RP (CNTXT_4, gpi.c:126) like gpi_process_events does (gpi.c:1084-1085). */
		g_vt.gpi_dma_rp_only++;
		sw_idx = ((p.ev_rp - (uint32_t)ev_pa) / 16u) & VT_GPI_EV_MASK;
	}
	vt_dcache_flush(g_vt_dma.rx_buf, xfer_len);
	vt_gpi_ev_recycle(cfg, ev_pa, sw_idx0, sw_idx);
	g_vt.gpi_dma_ev_idx = sw_idx;
	g_vt.gpi_dma_tx_wp = next_tx;
	g_vt.gpi_dma_rx_wp = next_rx;
	g_vt.gpi_dma_ev_cnt++;
	g_vt.gpi_dma_consec_err = 0u;
	if (rx) {
		vt_copy(rx, g_vt_dma.rx_buf, xfer_len);
	}
	return VENICE_TOUCH_OK;
}

static int
vt_gpi_stream_init(const struct venice_touch_config *cfg)
{
	const uint32_t ev_slots = VT_GPI_EV_SLOTS;
	const uint32_t ev_ring_bytes = ev_slots * 16u;
	const uint32_t ch_ring_bytes = VT_GPI_CH_SLOTS * 16u;

#if defined(VENICE_TOUCH_HOST_GPI_SIM)
	/* Host-only: hand the whole bring-up to the real vendor gpi.ko + spi-geni-qcom.ko. */
	if (vt_gpi_sim_mode() == 1 && !g_vt_gpi_sim_obs.started) {
		g_vt_gpi_sim_obs.started = true;
		pthread_create(&g_vt_gpi_sim_obs.thread, NULL, vt_gpi_sim_thread, NULL);
	}
#endif
	g_vt.gpi_dma_active = false;
	g_vt.gpi_dma_fallback = false;
	g_vt.gpi_dma_init_rc = 0;
	vt_gpi_crumb("S0_enter", cfg->gpi_dma_phys, cfg->smmu_phys);
	if (g_vt.gpi_dma_delay_s > 0u) {
		uint32_t qup4_addr = 0u, sn2_addr = 0u;
		if (g_vt.cmd_db_va != 0u) {
			const struct vt_cmd_db_header *db = (const struct vt_cmd_db_header *)g_vt.cmd_db_va;
			qup4_addr = vt_cmd_db_lookup_any(db, (uint32_t)VENICE_TOUCH_CMD_DB_SIZE, "QUP4");
			sn2_addr  = vt_cmd_db_lookup_any(db, (uint32_t)VENICE_TOUCH_CMD_DB_SIZE, "SN2");
		}
		vt_gpi_crumb("S0b_cmdb", qup4_addr, sn2_addr);
	}

	if (cfg->gpi_dma_phys == 0u || cfg->smmu_phys == 0u ||
	    cfg->se_phys == 0u || cfg->tlmm_phys == 0u) {
		g_vt.gpi_dma_init_rc = VENICE_TOUCH_ERR_NODEV;
		g_vt.gpi_dma_fallback = true;
		vt_gpi_log_summary();
		return VENICE_TOUCH_ERR_NODEV;
	}
	if (g_vt.gpi_va == 0u) {
		g_vt.gpi_va = vt_map_mmio(cfg->gpi_dma_phys, VENICE_TOUCH_GPI_DMA4_SIZE);
		g_vt.gpi_mapped_pa = cfg->gpi_dma_phys;
	}
	if (g_vt.smmu_va == 0u) {
		g_vt.smmu_va = vt_map_mmio(cfg->smmu_phys, VENICE_TOUCH_SMMU_SIZE);
		g_vt.smmu_mapped_pa = cfg->smmu_phys;
	}
	if (g_vt.gpi_va == 0u || g_vt.smmu_va == 0u || g_vt.se_va == 0u || g_vt.tlmm_va == 0u) {
		g_vt.gpi_dma_init_rc = VENICE_TOUCH_ERR_NODEV;
		g_vt.gpi_dma_fallback = true;
		vt_gpi_log_summary();
		return VENICE_TOUCH_ERR_NODEV;
	}

	int err = vt_gpi_smmu_arm(cfg);
	vt_gpi_crumb("S1_smmu", (uint64_t)(uint32_t)err,
	             ((uint64_t)(uint32_t)g_vt.gpi_dma_smr_idx << 32) | (uint32_t)g_vt.gpi_dma_cb_idx);
	if (g_vt.gpi_dma_delay_s > 0u) {
		uint32_t sg = 0u, cf = 0u;
		if (g_vt.smmu_va != 0u && cfg->smmu_phys != 0u) {
			sg = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, VENICE_SMMU_SGFSR);
			if (g_vt.gpi_dma_cb_idx >= 0 && g_vt.gpi_dma_cb_off != 0u) {
				cf = vt_mmio_rd32(g_vt.smmu_va, cfg->smmu_phys, g_vt.gpi_dma_cb_off + VENICE_SMMU_CB_FSR);
			}
		}
		vt_gpi_crumb("S1b_smmu_cb",
		             ((uint64_t)g_vt.gpi_dma_cbar_rb << 32) | g_vt.gpi_dma_cba2r_rb,
		             ((uint64_t)g_vt.gpi_dma_sctlr_rb << 32) | (g_vt.gpi_dma_ttbr0_rb & 0xffffffffu));
		vt_gpi_crumb("S1c_smmu_pa", vt_kvtophys(&g_vt_dma), ((uint64_t)sg << 32) | cf);
	}
	if (err != VENICE_TOUCH_OK) {
		g_vt.gpi_dma_init_rc = err;
		g_vt.gpi_dma_fallback = true;
		vt_gpi_log_summary();
		return err;
	}

	/* Save TLMM gpio48..51 (currently bitbang or boot default) and switch to QUP func=1. */
	uint32_t pins[4] = { cfg->gpio_miso, cfg->gpio_mosi, cfg->gpio_clk, cfg->gpio_cs };
	for (uint32_t i = 0u; i < 4u; i++) {
		g_vt.gpi_dma_pins[i].pin = pins[i];
		vt_read_tlmm_pin(cfg, pins[i], &g_vt.gpi_dma_pins[i].cfg, &g_vt.gpi_dma_pins[i].io);
	}
	g_vt.gpi_dma_tlmm_saved = true;
	vt_tlmm_apply_spi_apps_func1(cfg);
	vt_gpi_crumb("S2_tlmm", 0u, 0u);

	/* Save SE regs & switch SE0 to GPI/GSI mode exactly as geni_se_select_gpi_mode
	 * (qcom-geni-se.c:438-456); restored by vt_gpi_stream_teardown. */
	vt_gpi_se_save(cfg, &g_vt.gpi_dma_se);
	g_vt.gpi_dma_geni_saved = true;
	vt_gpi_se_select_gpi_mode(cfg);
	vt_gpi_crumb("S3_se_gpi", 0u, 0u);

	vt_zero(&g_vt_dma, sizeof(g_vt_dma));
	uint64_t dma_pa = g_vt.gpi_dma_iova_base != 0u ? g_vt.gpi_dma_iova_base : vt_kvtophys(&g_vt_dma);
	if (dma_pa == 0u) {
		g_vt.gpi_dma_init_rc = VENICE_TOUCH_ERR_NODEV;
		vt_gpi_stream_teardown(cfg, true);
		return VENICE_TOUCH_ERR_NODEV;
	}
	uint64_t ev_pa = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, ev_ring);
	uint64_t tx_pa = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, tx_ring);
	uint64_t rx_pa = dma_pa + (uint64_t)offsetof(struct vt_gpi_dma_area, rx_ring);

	vt_gpi_config_polled_irqs(cfg);
	vt_gpi_crumb("S4_irqs", 0u, 0u);

	err = vt_gsi_cmd_wait(cfg, true, 0u, VENICE_GSI_CH_CMD_ALLOC, VENICE_GSI_STATE_ALLOCATED);
	vt_gpi_crumb("S5_ev_alloc", (uint64_t)(uint32_t)err, ev_pa);
	if (err != VENICE_TOUCH_OK) {
		g_vt.gpi_dma_init_rc = err;
		vt_gpi_stream_teardown(cfg, true);
		return err;
	}
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 0u),
	             2u | (1u << 16) | (16u << 24));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 1u), ev_ring_bytes);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 2u), (uint32_t)ev_pa);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 3u), (uint32_t)(ev_pa >> 32));
	vt_gpi_crumb("S6_ev_ctx03", ev_pa, ev_ring_bytes);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_DOORBELL_HI(0u, 0u), (uint32_t)(ev_pa >> 32));
	vt_gpi_crumb("S7_ev_dbhi", ev_pa >> 32, 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 8u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 10u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 11u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 12u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_CNTXT_REG(0u, 0u, 13u), 0u);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#else
	vt_gpi_sim_thread_pause();
#endif
	vt_gpi_crumb("S8_ev_ctx813", 0u, 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_EV_DOORBELL(0u, 0u),
	             (uint32_t)(ev_pa + (uint64_t)(ev_slots - 1u) * 16u));
	vt_gpi_crumb("S9_ev_db", (uint32_t)(ev_pa + (uint64_t)(ev_slots - 1u) * 16u), 0u);

	err = vt_gsi_cmd_wait(cfg, false, 0u, VENICE_GSI_CH_CMD_ALLOC, VENICE_GSI_STATE_ALLOCATED);
	if (err != VENICE_TOUCH_OK) {
		vt_gpi_crumb("S10_ch0_ctx03", (uint64_t)(uint32_t)err, tx_pa);
		g_vt.gpi_dma_init_rc = err;
		vt_gpi_stream_teardown(cfg, true);
		return err;
	}
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 0u, 0u),
	             2u | (1u << 3) | (16u << 24));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 0u, 1u), ch_ring_bytes);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 0u, 2u), (uint32_t)tx_pa);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 0u, 3u), (uint32_t)(tx_pa >> 32));
	vt_gpi_crumb("S10_ch0_ctx03", (uint64_t)(uint32_t)err, tx_pa);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_DOORBELL_HI(0u, 0u), (uint32_t)(tx_pa >> 32));
	vt_gpi_crumb("S11_ch0_dbhi", tx_pa >> 32, 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 0u, 0u), 0x00010010u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 0u, 1u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 0u, 2u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 0u, 3u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_QOS(0u, 0u), 1u);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#else
	vt_gpi_sim_thread_pause();
#endif
	vt_gpi_crumb("S12_ch0_scqos", 0u, 0u);

	err = vt_gsi_cmd_wait(cfg, false, 1u, VENICE_GSI_CH_CMD_ALLOC, VENICE_GSI_STATE_ALLOCATED);
	if (err != VENICE_TOUCH_OK) {
		vt_gpi_crumb("S13_ch1_ctx03", (uint64_t)(uint32_t)err, rx_pa);
		g_vt.gpi_dma_init_rc = err;
		vt_gpi_stream_teardown(cfg, true);
		return err;
	}
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 1u, 0u),
	             2u | (16u << 24));
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 1u, 1u), ch_ring_bytes);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 1u, 2u), (uint32_t)rx_pa);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_CNTXT_REG(0u, 1u, 3u), (uint32_t)(rx_pa >> 32));
	vt_gpi_crumb("S13_ch1_ctx03", (uint64_t)(uint32_t)err, rx_pa);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_DOORBELL_HI(0u, 1u), (uint32_t)(rx_pa >> 32));
	vt_gpi_crumb("S14_ch1_dbhi", rx_pa >> 32, 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 1u, 0u), 0x00000010u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 1u, 1u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 1u, 2u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_SCRATCH(0u, 1u, 3u), 0u);
	vt_mmio_wr32(g_vt.gpi_va, cfg->gpi_dma_phys, VENICE_GPI_CH_QOS(0u, 1u), 1u);
#if !defined(VENICE_TOUCH_HOST_TEST)
	__asm__ volatile ("dsb st" ::: "memory");
#else
	vt_gpi_sim_thread_pause();
#endif
	vt_gpi_crumb("S15_ch1_scqos", 0u, 0u);

	err = vt_gsi_cmd_wait(cfg, false, 0u, VENICE_GSI_CH_CMD_START, VENICE_GSI_STATE_STARTED);
	if (err == VENICE_TOUCH_OK) {
		err = vt_gsi_cmd_wait(cfg, false, 1u, VENICE_GSI_CH_CMD_START, VENICE_GSI_STATE_STARTED);
	}
	vt_gpi_crumb("S16_ch_start", (uint64_t)(uint32_t)err, (uint64_t)((cfg->se_src_hz != 0u ? cfg->se_src_hz : 19200000u) + VENICE_GPI_SPI_HZ_FAST - 1u) / VENICE_GPI_SPI_HZ_FAST);
	if (err != VENICE_TOUCH_OK) {
		g_vt.gpi_dma_init_rc = err;
		vt_gpi_stream_teardown(cfg, true);
		return err;
	}

	/* 9.6 MHz target: with 19.2 MHz XO root, div=2 gives 9.6 MHz (~1.66 ms for 1,994 B). */
	uint32_t src_hz = cfg->se_src_hz != 0u ? cfg->se_src_hz : 19200000u;
	uint32_t div = (src_hz + VENICE_GPI_SPI_HZ_FAST - 1u) / VENICE_GPI_SPI_HZ_FAST;
	if (div == 0u) div = 1u;
	if (div > 0xfffu) div = 0xfffu;
	g_vt.gpi_dma_div = div;
	g_vt.gpi_dma_tx_wp = 0u;
	g_vt.gpi_dma_rx_wp = 0u;
	g_vt.gpi_dma_ev_idx = 0u;
	g_vt.gpi_dma_consec_err = 0u;
	g_vt.gpi_dma_rp_only = 0u;
	g_vt.gpi_dma_ev_errs = 0u;
	g_vt.gpi_dma_ev_code_last = 0u;
	g_vt.gpi_dma_active = true;

	/* Self-test 16-byte 0x10010 chip-ID DMA read with bounded retry (r994 audit).
	 * On real GT9926 silicon, 0x10010..0x10013 can differ across boots (e.g. r993
	 * 5447e683 vs r994 545fe783 with identical r14="BERLIN\x02\x00"), while a
	 * transient first-transfer SPI settle glitch disagrees with the probe read.
	 * Accept when non-blank and matching probe chip_id_10010[0..3] (when probed
	 * ready), or legacy "TG" (0x54,0x47) when unprobed. Retry up to 3x @ 200 us. */
	uint8_t tx_id[GT9926_SPI_READ_HDR_LEN + GT9926_CHIP_ID_PROBE_LEN];
	uint8_t rx_id[GT9926_SPI_READ_HDR_LEN + GT9926_CHIP_ID_PROBE_LEN];
	vt_zero(tx_id, sizeof(tx_id));
	vt_zero(rx_id, sizeof(rx_id));
	size_t xlen = vt_build_spi_read_hdr(tx_id, sizeof(tx_id),
	                                    GT9926_REG_CHIP_ID_PROBE,
	                                    GT9926_CHIP_ID_PROBE_LEN,
	                                    GT9926_SPI_READ_HDR_LEN);
	const uint32_t max_attempts = (g_vt.gpi_dma_diag & 0x18u) != 0u ? 1u : 3u;
	bool st_ok = false;
	bool has_ref_id = g_vt.info.chip_ready &&
	                  !vt_bytes_all_blank(g_vt.info.chip_id_10010, 4u);
	vt_gpi_crumb("S17_pre_xfer", (uint64_t)xlen, g_vt.gpi_dma_iova_base);
	for (uint32_t att = 1u; att <= max_attempts; att++) {
		if (att > 1u) {
			vt_udelay(200u);
		}
		vt_zero(rx_id, sizeof(rx_id));
		err = vt_gpi_stream_xfer(cfg, tx_id, rx_id, (uint32_t)xlen);
		vt_gpi_crumb("S22_post_xfer", (uint64_t)(uint32_t)err,
		             ((uint64_t)rx_id[GT9926_SPI_READ_HDR_LEN] << 8) | rx_id[GT9926_SPI_READ_HDR_LEN + 1u]);
		if ((g_vt.gpi_dma_diag & 0x18u) != 0u) {
			char dline[160];
			snprintf(dline, sizeof(dline),
			         "VENICE-TOUCH-GPIDMA-DIAG: bisect_done diag=0x%x rc=%d ev_cnt=%u code=%u\n",
			         g_vt.gpi_dma_diag, err, g_vt.gpi_dma_ev_cnt, g_vt.gpi_dma_ev_code_last);
			vt_log_str(dline);
			g_vt.gpi_dma_init_rc = err;
			vt_gpi_stream_teardown(cfg, true);
			return err;
		}
		if (err == VENICE_TOUCH_OK &&
		    !vt_bytes_all_blank(rx_id + GT9926_SPI_READ_HDR_LEN, GT9926_CHIP_ID_PROBE_LEN)) {
			const uint8_t *pay = rx_id + GT9926_SPI_READ_HDR_LEN;
			bool match_ref = has_ref_id &&
			                 pay[0] == g_vt.info.chip_id_10010[0] &&
			                 pay[1] == g_vt.info.chip_id_10010[1] &&
			                 pay[2] == g_vt.info.chip_id_10010[2] &&
			                 pay[3] == g_vt.info.chip_id_10010[3];
			bool match_tg = (!has_ref_id && pay[0] == 0x54u && pay[1] == 0x47u);
			bool match_berlin = (pay[4] == 'B' && pay[5] == 'E' && pay[6] == 'R' &&
			                     pay[7] == 'L' && pay[8] == 'I' && pay[9] == 'N');
			if (match_ref || match_tg || (has_ref_id && match_berlin && pay[0] == g_vt.info.chip_id_10010[0])) {
				if (att > 1u) {
					char rline[192];
					snprintf(rline, sizeof(rline),
					         "VENICE-TOUCH-GPIDMA-DIAG: selftest_recovered attempt=%u/%u xlen=%u rx=%02x%02x%02x%02x\n",
					         att, max_attempts, (unsigned)xlen,
					         pay[0], pay[1], pay[2], pay[3]);
					vt_log_str(rline);
				}
				st_ok = true;
				break;
			}
		}
		if (err == VENICE_TOUCH_OK) {
			const uint8_t *pay = rx_id + GT9926_SPI_READ_HDR_LEN;
			char rline[192];
			snprintf(rline, sizeof(rline),
			         "VENICE-TOUCH-GPIDMA-DIAG: selftest_mismatch attempt=%u/%u xlen=%u rx=%02x%02x%02x%02x exp=%02x%02x%02x%02x\n",
			         att, max_attempts, (unsigned)xlen,
			         pay[0], pay[1], pay[2], pay[3],
			         g_vt.info.chip_id_10010[0], g_vt.info.chip_id_10010[1],
			         g_vt.info.chip_id_10010[2], g_vt.info.chip_id_10010[3]);
			vt_log_str(rline);
		} else {
			char rline[160];
			snprintf(rline, sizeof(rline),
			         "VENICE-TOUCH-GPIDMA-DIAG: selftest_err attempt=%u/%u rc=%d xlen=%u\n",
			         att, max_attempts, err, (unsigned)xlen);
			vt_log_str(rline);
			break; /* transport error/timeout: tear down immediately, no blind retry */
		}
	}
	if (!st_ok) {
		g_vt.gpi_dma_init_rc = (err != VENICE_TOUCH_OK) ? err : VENICE_TOUCH_ERR_IO;
		vt_gpi_stream_teardown(cfg, true);
		return g_vt.gpi_dma_init_rc;
	}
	g_vt.gpi_dma_init_rc = VENICE_TOUCH_OK;
	g_vt.info.use_bitbang = false;
	g_vt.gpi_dma_logged_init = true;
	vt_gpi_log_summary();
	return VENICE_TOUCH_OK;
}

static void
vt_tlmm_set_gpio(const struct venice_touch_config *cfg, uint32_t pin, uint32_t cfg_val, uint32_t io_val)
{
	uint32_t off = pin * VENICE_TOUCH_TLMM_STRIDE;

	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + 4u, io_val);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off, cfg_val);
}

static void
vt_tlmm_set_apps_spi_pin(const struct venice_touch_config *cfg, uint32_t pin,
                         uint32_t cfg_val, uint32_t io_val)
{
	uint32_t off = pin * VENICE_TOUCH_TLMM_STRIDE;
	uint32_t cur_cfg = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off);

	/* pinctrl-msm.ko: bit 12 (EGPIO_ENABLE=1) grants APPS ownership before GPIO_IO write */
	if ((cur_cfg & VENICE_TLMM_CFG_EGPIO_ENABLE) == 0u) {
		vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off,
		             (cur_cfg & ~VENICE_TLMM_CFG_OUTPUT) | VENICE_TLMM_CFG_EGPIO_ENABLE);
	}
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + 4u, io_val);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off, cfg_val | VENICE_TLMM_CFG_EGPIO_ENABLE);
}

static void
vt_tlmm_apply_spi_apps_func1(const struct venice_touch_config *cfg)
{
	vt_tlmm_set_apps_spi_pin(cfg, cfg->gpio_miso,
	                         VENICE_TLMM_PULL_DOWN | VENICE_TLMM_CFG_FUNC(1u) | VENICE_TLMM_CFG_DRIVE_MA(4u), 0u);
	vt_tlmm_set_apps_spi_pin(cfg, cfg->gpio_mosi,
	                         VENICE_TLMM_PULL_DOWN | VENICE_TLMM_CFG_FUNC(1u) | VENICE_TLMM_CFG_DRIVE_MA(6u), 0u);
	vt_tlmm_set_apps_spi_pin(cfg, cfg->gpio_clk,
	                         VENICE_TLMM_PULL_DOWN | VENICE_TLMM_CFG_FUNC(1u) | VENICE_TLMM_CFG_DRIVE_MA(6u), 0u);
	vt_tlmm_set_apps_spi_pin(cfg, cfg->gpio_cs,
	                         VENICE_TLMM_PULL_UP | VENICE_TLMM_CFG_FUNC(1u) | VENICE_TLMM_CFG_DRIVE_MA(6u), 0u);
	g_vt.info.tlmm_active_applied = true;
}

static void
vt_bitbang_prepare_pins(const struct venice_touch_config *cfg)
{
	/* Take APPS ownership (EGPIO_ENABLE=1) and set CS=HIGH, CLK=LOW (CPOL=0), MOSI=LOW, MISO=IN(PULL_DOWN) */
	vt_tlmm_set_apps_spi_pin(cfg, cfg->gpio_cs,
	                         VENICE_TLMM_PULL_UP | VENICE_TLMM_CFG_DRIVE_MA(6u) | VENICE_TLMM_CFG_OUTPUT, 2u);
	vt_tlmm_set_apps_spi_pin(cfg, cfg->gpio_clk,
	                         VENICE_TLMM_PULL_DOWN | VENICE_TLMM_CFG_DRIVE_MA(6u) | VENICE_TLMM_CFG_OUTPUT, 0u);
	vt_tlmm_set_apps_spi_pin(cfg, cfg->gpio_mosi,
	                         VENICE_TLMM_PULL_DOWN | VENICE_TLMM_CFG_DRIVE_MA(6u) | VENICE_TLMM_CFG_OUTPUT, 0u);
	vt_tlmm_set_apps_spi_pin(cfg, cfg->gpio_miso,
	                         VENICE_TLMM_PULL_DOWN | VENICE_TLMM_CFG_DRIVE_MA(4u), 0u);
	vt_udelay(50u);
}

static int
vt_bitbang_spi_xfer_speed(const struct venice_touch_config *cfg,
                          const uint8_t *tx, uint8_t *rx, uint32_t xfer_len,
                          uint32_t bit_delay_us)
{
	if (!tx || xfer_len == 0u || xfer_len > GT9926_THP_MAX_SPI_XFER_BYTES ||
	    cfg->tlmm_phys == 0u || g_vt.tlmm_va == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}

	uint32_t cs_io   = cfg->gpio_cs * VENICE_TOUCH_TLMM_STRIDE + 4u;
	uint32_t clk_io  = cfg->gpio_clk * VENICE_TOUCH_TLMM_STRIDE + 4u;
	uint32_t mosi_io = cfg->gpio_mosi * VENICE_TOUCH_TLMM_STRIDE + 4u;
	uint32_t miso_io = cfg->gpio_miso * VENICE_TOUCH_TLMM_STRIDE + 4u;
	uint32_t cs_idle_us = (bit_delay_us == 0u) ? 5u : (bit_delay_us == 1u ? 10u : 50u);
	uint32_t cs_lead_us = (bit_delay_us == 0u) ? 2u : (bit_delay_us == 1u ? 5u : 20u);

	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, cs_io, 2u);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, clk_io, 0u);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, mosi_io, 0u);
	vt_udelay(cs_idle_us);

	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, cs_io, 0u);
	vt_udelay(cs_lead_us);
	for (uint32_t i = 0u; i < xfer_len; i++) {
		uint8_t ob = tx[i];
		uint8_t ib = 0u;

		for (int b = 7; b >= 0; b--) {
			vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, mosi_io, ((ob >> b) & 1u) ? 2u : 0u);
			if (bit_delay_us != 0u) {
				vt_udelay(bit_delay_us);
			}
			vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, clk_io, 2u);
			if (bit_delay_us != 0u) {
				vt_udelay(bit_delay_us);
			}
			ib = (uint8_t)((ib << 1) | (vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, miso_io) & 1u));
			vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, clk_io, 0u);
			if (bit_delay_us != 0u) {
				vt_udelay(bit_delay_us);
			}
		}
		if (rx) {
			rx[i] = ib;
		}
	}
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, mosi_io, 0u);
	vt_udelay(cs_lead_us);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, cs_io, 2u);
	vt_udelay(cs_idle_us);
	return VENICE_TOUCH_OK;
}

static int
vt_bitbang_spi_xfer_turbo(const struct venice_touch_config *cfg,
                          const uint8_t *tx, uint8_t *rx, uint32_t xfer_len,
                          uint32_t nops)
{
	if (!tx || xfer_len == 0u || xfer_len > GT9926_THP_MAX_SPI_XFER_BYTES ||
	    cfg->tlmm_phys == 0u || g_vt.tlmm_va == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
#if defined(KERNEL)
	volatile uint32_t *cs_reg   = (volatile uint32_t *)(g_vt.tlmm_va + (uintptr_t)(cfg->gpio_cs * VENICE_TOUCH_TLMM_STRIDE + 4u));
	volatile uint32_t *clk_reg  = (volatile uint32_t *)(g_vt.tlmm_va + (uintptr_t)(cfg->gpio_clk * VENICE_TOUCH_TLMM_STRIDE + 4u));
	volatile uint32_t *mosi_reg = (volatile uint32_t *)(g_vt.tlmm_va + (uintptr_t)(cfg->gpio_mosi * VENICE_TOUCH_TLMM_STRIDE + 4u));
	volatile uint32_t *miso_reg = (volatile uint32_t *)(g_vt.tlmm_va + (uintptr_t)(cfg->gpio_miso * VENICE_TOUCH_TLMM_STRIDE + 4u));

	__asm__ volatile ("dsb sy" ::: "memory");
	*cs_reg = 2u;
	*clk_reg = 0u;
	*mosi_reg = 0u;
	uint32_t last_mosi = 0u;
	vt_udelay(2u);
	*cs_reg = 0u;
	vt_udelay(1u);

	for (uint32_t i = 0u; i < xfer_len; i++) {
		uint8_t ob = tx[i];
		uint8_t ib = 0u;
		for (int b = 7; b >= 0; b--) {
			uint32_t mosi_val = ((ob >> b) & 1u) ? 2u : 0u;
			if (mosi_val != last_mosi) {
				*mosi_reg = mosi_val;
				last_mosi = mosi_val;
			}
			for (uint32_t k = 0u; k < nops; k++) {
				__asm__ volatile ("nop");
			}
			*clk_reg = 2u;
			/* v37 speedup #1: cs/clk/mosi/miso are all nGnRnE Device MMIO on TLMM
			 * (0x0f100000), already ordered by ARMv8 without ~5,360 dmb sy/frame. */
			for (uint32_t k = 0u; k < nops; k++) {
				__asm__ volatile ("nop");
			}
			ib = (uint8_t)((ib << 1) | (*miso_reg & 1u));
			*clk_reg = 0u;
		}
		if (rx) {
			rx[i] = ib;
		}
	}
	if (last_mosi != 0u) {
		*mosi_reg = 0u;
	}
	vt_udelay(1u);
	*cs_reg = 2u;
	__asm__ volatile ("dsb sy" ::: "memory");
	vt_udelay(2u);
	return VENICE_TOUCH_OK;
#else
	(void)nops;
	return vt_bitbang_spi_xfer_speed(cfg, tx, rx, xfer_len, 0u);
#endif
}

static int
vt_bitbang_spi_xfer_mode(const struct venice_touch_config *cfg,
                         const uint8_t *tx, uint8_t *rx, uint32_t xfer_len,
                         uint32_t mode)
{
	switch (mode) {
	case 0u: return vt_bitbang_spi_xfer_turbo(cfg, tx, rx, xfer_len, 0u);
	case 1u: return vt_bitbang_spi_xfer_turbo(cfg, tx, rx, xfer_len, 40u);
	case 2u: return vt_bitbang_spi_xfer_turbo(cfg, tx, rx, xfer_len, 160u);
	case 3u: return vt_bitbang_spi_xfer_speed(cfg, tx, rx, xfer_len, 0u);
	case 4u: return vt_bitbang_spi_xfer_speed(cfg, tx, rx, xfer_len, 1u);
	default: return vt_bitbang_spi_xfer_speed(cfg, tx, rx, xfer_len, 5u);
	}
}

static int
vt_bitbang_spi_xfer(const struct venice_touch_config *cfg,
                    const uint8_t *tx, uint8_t *rx, uint32_t xfer_len)
{
	return vt_bitbang_spi_xfer_speed(cfg, tx, rx, xfer_len, 5u);
}

static size_t
vt_build_spi_read_hdr(uint8_t *tx, size_t cap, uint32_t reg_addr, size_t read_len, uint32_t hdr_len)
{
	if (!tx || (hdr_len != 8u && hdr_len != 9u) || hdr_len + read_len > cap) {
		return 0u;
	}
	vt_zero(tx, hdr_len + read_len);
	tx[0] = GT9926_SPI_OP_READ;
	tx[1] = (uint8_t)(reg_addr >> 24);
	tx[2] = (uint8_t)(reg_addr >> 16);
	tx[3] = (uint8_t)(reg_addr >> 8);
	tx[4] = (uint8_t)(reg_addr);
	for (uint32_t i = 5u; i < hdr_len; i++) {
		tx[i] = GT9926_SPI_DUMMY_BYTE;
	}
	return hdr_len + read_len;
}

static int
vt_bitbang_gt9926_read_hdr(const struct venice_touch_config *cfg,
                           uint32_t reg_addr, uint32_t hdr_len,
                           uint8_t *out, uint32_t len,
                           uint8_t *raw_wire, uint32_t raw_cap)
{
	uint8_t tx[64];
	uint8_t rx[64];
	size_t xfer_len = vt_build_spi_read_hdr(tx, sizeof(tx), reg_addr, len, hdr_len);

	if (xfer_len == 0u || !out || xfer_len > sizeof(rx)) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	vt_zero(rx, sizeof(rx));
	int err = vt_bitbang_spi_xfer(cfg, tx, rx, (uint32_t)xfer_len);
	if (err != VENICE_TOUCH_OK) {
		return err;
	}
	if (raw_wire && raw_cap > 0u) {
		uint32_t copy_n = (uint32_t)xfer_len < raw_cap ? (uint32_t)xfer_len : raw_cap;
		vt_copy(raw_wire, rx, copy_n);
	}
	vt_copy(out, rx + hdr_len, len);
	return vt_bytes_all_blank(out, len) ? VENICE_TOUCH_ERR_NODEV : VENICE_TOUCH_OK;
}

static void
vt_bitbang_cs_loopback_and_snap(const struct venice_touch_config *cfg)
{
	g_vt.info.bitbang_attempted = true;
	vt_bitbang_prepare_pins(cfg);

	/* CS output/input loopback check: verify APPS GPIO_IO OUT=1->IN=1 and OUT=0->IN=0 */
	uint32_t cs_io_off = cfg->gpio_cs * VENICE_TOUCH_TLMM_STRIDE + 4u;
	vt_udelay(10u);
	g_vt.info.bb_cs_hi_io = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, cs_io_off);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, cs_io_off, 0u);
	vt_udelay(10u);
	g_vt.info.bb_cs_lo_io = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, cs_io_off);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, cs_io_off, 2u);
	vt_udelay(50u);
	g_vt.info.bb_cs_loopback_ok = ((g_vt.info.bb_cs_hi_io & 1u) == 1u) &&
	                              ((g_vt.info.bb_cs_lo_io & 1u) == 0u);

	const uint32_t spi_pins[4] = {
		cfg->gpio_miso, cfg->gpio_mosi, cfg->gpio_clk, cfg->gpio_cs
	};
	for (uint32_t i = 0u; i < 4u; i++) {
		vt_read_tlmm_pin(cfg, spi_pins[i],
		                 &g_vt.info.bb_spi_cfg_snap[i], &g_vt.info.bb_spi_io_snap[i]);
	}
	g_vt.info.bb_miso_idle = g_vt.info.bb_spi_io_snap[0] & 1u;
}

static void
vt_bitbang_dev_confirm(const struct venice_touch_config *cfg)
{
	uint8_t cfm_tx[16];
	uint8_t cfm_rx[16];
	uint8_t cfm_rd[8];
	uint8_t aa8[8] = { 0xaau, 0xaau, 0xaau, 0xaau, 0xaau, 0xaau, 0xaau, 0xaau };

	vt_zero(cfm_tx, sizeof(cfm_tx));
	vt_zero(cfm_rx, sizeof(cfm_rx));
	size_t wlen = gt9926_build_spi_write(cfm_tx, sizeof(cfm_tx), 0x00010000u, aa8, 8u);
	if (wlen > 0u) {
		(void)vt_bitbang_spi_xfer(cfg, cfm_tx, cfm_rx, (uint32_t)wlen);
		vt_udelay(5000u);
	}
	vt_zero(cfm_rd, sizeof(cfm_rd));
	if (vt_bitbang_gt9926_read_hdr(cfg, 0x00010000u, GT9926_SPI_READ_HDR_LEN,
	                               cfm_rd, 8u,
	                               g_vt.info.bb_raw_10000, sizeof(g_vt.info.bb_raw_10000)) == VENICE_TOUCH_OK) {
		bool eq_aa = true;
		for (uint32_t i = 0u; i < 8u; i++) {
			if (cfm_rd[i] != 0xaau) {
				eq_aa = false;
				break;
			}
		}
		g_vt.info.bb_dev_confirm_ok = !eq_aa;
	}
}

static int
vt_bitbang_gt9926_probe_all(const struct venice_touch_config *cfg)
{
	uint8_t fw_tmp[GT9926_FW_VERSION_LEN];
	uint8_t id_tmp[GT9926_CHIP_ID_PROBE_LEN];

	vt_bitbang_cs_loopback_and_snap(cfg);

	/* 1. Try goodix_core_9926.ko exact ic_type=9 read: 8B hdr [0xF1, addr, 3*0xFF] @ 0x10014 (28B) & 0x10010 (16B) */
	vt_zero(fw_tmp, sizeof(fw_tmp));
	vt_zero(id_tmp, sizeof(id_tmp));
	int err14 = vt_bitbang_gt9926_read_hdr(cfg, GT9926_REG_FW_VERSION, GT9926_SPI_READ_HDR_LEN,
	                                       fw_tmp, GT9926_FW_VERSION_LEN,
	                                       g_vt.info.bb_raw_10014, sizeof(g_vt.info.bb_raw_10014));
	int err10 = vt_bitbang_gt9926_read_hdr(cfg, GT9926_REG_CHIP_ID_PROBE, GT9926_SPI_READ_HDR_LEN,
	                                       id_tmp, GT9926_CHIP_ID_PROBE_LEN,
	                                       g_vt.info.bb_raw_10010, sizeof(g_vt.info.bb_raw_10010));

	/* 2. If blank, perform brl_dev_confirm (write 0xAA*8 @ 0x10000 -> read 0x10000) and retry 0x10014/0x10010 */
	if (err14 != VENICE_TOUCH_OK && err10 != VENICE_TOUCH_OK) {
		vt_bitbang_dev_confirm(cfg);
		err14 = vt_bitbang_gt9926_read_hdr(cfg, GT9926_REG_FW_VERSION, GT9926_SPI_READ_HDR_LEN,
		                                   fw_tmp, GT9926_FW_VERSION_LEN,
		                                   g_vt.info.bb_raw_10014, sizeof(g_vt.info.bb_raw_10014));
		err10 = vt_bitbang_gt9926_read_hdr(cfg, GT9926_REG_CHIP_ID_PROBE, GT9926_SPI_READ_HDR_LEN,
		                                   id_tmp, GT9926_CHIP_ID_PROBE_LEN,
		                                   g_vt.info.bb_raw_10010, sizeof(g_vt.info.bb_raw_10010));
	}

	uint32_t irq_cfg_tmp = 0u;
	vt_read_tlmm_pin(cfg, cfg->gpio_int, &irq_cfg_tmp, &g_vt.info.bb_irq_post);
	g_vt.info.bb_irq_post &= 1u;

	if (err10 == VENICE_TOUCH_OK || err14 == VENICE_TOUCH_OK) {
		g_vt.info.bb_hdr_used = 8u;
		if (err10 == VENICE_TOUCH_OK) {
			vt_copy(g_vt.info.chip_id_10010, id_tmp, GT9926_CHIP_ID_PROBE_LEN);
			g_vt.info.chip_id_probed = true;
		}
		if (err14 == VENICE_TOUCH_OK) {
			vt_copy(g_vt.info.fw_version, fw_tmp, GT9926_FW_VERSION_LEN);
			g_vt.info.fw_checksum_ok = gt9926_checksum_ok(g_vt.info.fw_version, GT9926_FW_VERSION_LEN);
		}
		g_vt.info.chip_ready = true;
		return VENICE_TOUCH_OK;
	}

	/* 3. Diagnostic check of goodix_spi_read_bra 9-byte header (4 dummy 0xFF bytes) @ 0x10014 */
	uint8_t h9_fw[GT9926_FW_VERSION_LEN];
	vt_zero(h9_fw, sizeof(h9_fw));
	if (vt_bitbang_gt9926_read_hdr(cfg, GT9926_REG_FW_VERSION, 9u,
	                               h9_fw, GT9926_FW_VERSION_LEN, NULL, 0u) == VENICE_TOUCH_OK) {
		vt_copy(g_vt.info.bb_rx_10014_h9, h9_fw, sizeof(g_vt.info.bb_rx_10014_h9));
		vt_copy(g_vt.info.fw_version, h9_fw, GT9926_FW_VERSION_LEN);
		g_vt.info.fw_checksum_ok = gt9926_checksum_ok(g_vt.info.fw_version, GT9926_FW_VERSION_LEN);
		g_vt.info.bb_hdr_used = 9u;
		if (vt_bitbang_gt9926_read_hdr(cfg, GT9926_REG_CHIP_ID_PROBE, 9u,
		                               g_vt.info.chip_id_10010, GT9926_CHIP_ID_PROBE_LEN,
		                               NULL, 0u) == VENICE_TOUCH_OK) {
			g_vt.info.chip_id_probed = true;
		}
		g_vt.info.chip_ready = true;
		return VENICE_TOUCH_OK;
	}
	vt_copy(g_vt.info.bb_rx_10014_h9, h9_fw, sizeof(g_vt.info.bb_rx_10014_h9));
	return VENICE_TOUCH_ERR_NODEV;
}

static int vt_geni_spi_init(const struct venice_touch_config *cfg);
static int vt_probe_gt9926_id_and_info(const struct venice_touch_config *cfg);

static const uint16_t vt_se_save_regs[] = {
	VENICE_SE_GSI_EVENT_EN,
	VENICE_GENI_CGC_CTRL,
	VENICE_SE_DMA_GENERAL_CFG,
	VENICE_GENI_OUTPUT_CTRL,
	VENICE_GENI_FORCE_DEFAULT,
	VENICE_GENI_DMA_MODE_EN,
	VENICE_GENI_RX_WATERMARK,
	VENICE_GENI_RX_RFR_WATERMARK,
	VENICE_GENI_TX_WATERMARK,
	VENICE_SE_IRQ_EN,
	VENICE_GENI_M_IRQ_EN,
	VENICE_SPI_LOOPBACK,
	VENICE_SPI_DEMUX_SEL,
	VENICE_SPI_CPHA,
	VENICE_SPI_CPOL,
	VENICE_SPI_DEMUX_OUTPUT_INV,
	VENICE_SPI_TRANS_CFG,
	VENICE_SPI_DELAY_COUNTERS,
	VENICE_GENI_TX_PACKING_CFG0,
	VENICE_GENI_TX_PACKING_CFG1,
	VENICE_GENI_RX_PACKING_CFG0,
	VENICE_GENI_RX_PACKING_CFG1,
	VENICE_GENI_BYTE_GRAN,
	VENICE_SPI_WORD_LEN,
	VENICE_GENI_CLK_SEL,
	VENICE_GENI_SER_M_CLK_CFG,
};
#define VT_SE_SAVE_COUNT (sizeof(vt_se_save_regs) / sizeof(vt_se_save_regs[0]))

static int
vt_fifo_oneshot_gt9926_probe(const struct venice_touch_config *cfg)
{
	uint32_t saved_se[VT_SE_SAVE_COUNT];
	struct venice_touch_config fifo_cfg = *cfg;
	int err;

	if (g_vt.se_va == 0u || !g_vt.info.qup_ready ||
	    (g_vt.info.geni_if_disable_dma0 & VENICE_GENI_IF_DISABLE_FIFO) != 0u) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	for (size_t i = 0u; i < VT_SE_SAVE_COUNT; i++) {
		saved_se[i] = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, vt_se_save_regs[i]);
	}
	g_vt.info.fifo_id_attempted = true;
	fifo_cfg.allow_qup_config = true;
	err = vt_geni_spi_init(&fifo_cfg);
	if (err == VENICE_TOUCH_OK) {
		err = vt_probe_gt9926_id_and_info(&fifo_cfg);
	}
	for (size_t i = 0u; i < VT_SE_SAVE_COUNT; i++) {
		vt_mmio_wr32(g_vt.se_va, cfg->se_phys, vt_se_save_regs[i], saved_se[i]);
	}
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_CLEAR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_S_IRQ_CLEAR, 0xffffffffu);
	g_vt.info.fifo_id_ok = (err == VENICE_TOUCH_OK);
	return err;
}

static void
vt_snapshot_post_power_tlmm(const struct venice_touch_config *cfg)
{
	vt_read_tlmm_pin(cfg, cfg->gpio_rst, &g_vt.info.fdt_rst_cfg, &g_vt.info.fdt_rst_io);
	vt_read_tlmm_pin(cfg, cfg->gpio_int, &g_vt.info.fdt_irq_cfg, &g_vt.info.fdt_irq_io);
	for (uint32_t i = 0u; i < 4u; i++) {
		vt_read_tlmm_pin(cfg, VENICE_TOUCH_GPIO_SPI_MISO + i,
		                 &g_vt.info.fdt_spi_cfg[i], &g_vt.info.fdt_spi_io[i]);
	}
}

static int
vt_power_and_reset_gt9926(const struct venice_touch_config *cfg)
{
	int err;

	vt_probe_rpmh_audit_ro(cfg);
	if (!g_vt.info.cmd_db_valid || g_vt.info.cmd_db_l10_addr == 0u ||
	    g_vt.info.cmd_db_l2_addr == 0u) {
		return VENICE_TOUCH_ERR_NODEV;
	}

	/* 1. Save TLMM pins; keep RST=LOW, IRQ=PULL_UP, and CS=HIGH BEFORE rails power up */
	vt_tlmm_save_pin(cfg, 0u, cfg->gpio_rst);
	vt_tlmm_save_pin(cfg, 1u, cfg->gpio_int);
	vt_tlmm_save_pin(cfg, 2u, cfg->gpio_miso);
	vt_tlmm_save_pin(cfg, 3u, cfg->gpio_mosi);
	vt_tlmm_save_pin(cfg, 4u, cfg->gpio_clk);
	vt_tlmm_save_pin(cfg, 5u, cfg->gpio_cs);
	g_vt.id_save.tlmm_saved = true;
	g_vt.id_save.l10_addr = g_vt.info.cmd_db_l10_addr;
	g_vt.id_save.l2_addr  = g_vt.info.cmd_db_l2_addr;

	vt_tlmm_set_gpio(cfg, cfg->gpio_rst,
	                 VENICE_TLMM_CFG_DRIVE_MA(6u) | VENICE_TLMM_CFG_OUTPUT, 0u);
	vt_tlmm_set_gpio(cfg, cfg->gpio_int, VENICE_TLMM_PULL_UP, 0u);
	vt_bitbang_prepare_pins(cfg);

	/* 2. Power up L10B_E0 (iovdd 1800 mV) then L2B_E0 (avdd 3008 mV) via RPMh */
	uint32_t a10[3] = {
		g_vt.info.cmd_db_l10_addr + VENICE_VRM_VOLTAGE_OFF,
		g_vt.info.cmd_db_l10_addr + VENICE_VRM_MODE_OFF,
		g_vt.info.cmd_db_l10_addr + VENICE_VRM_ENABLE_OFF,
	};
	uint32_t d10[3] = { 1800u, VENICE_PMIC5_LDO_MODE_HPM, 1u };
	err = vt_rpmh_send_writes(cfg, a10, d10, 3u);
	if (err != VENICE_TOUCH_OK) {
		if (err == VENICE_TOUCH_ERR_TIMEDOUT) {
			g_vt.id_save.l10_voted = true;
			g_vt.info.rpmh_l10_voted = true;
		}
		return err;
	}
	g_vt.id_save.l10_voted = true;
	g_vt.info.rpmh_l10_voted = true;
	vt_udelay(3000u);

	uint32_t a2[3] = {
		g_vt.info.cmd_db_l2_addr + VENICE_VRM_VOLTAGE_OFF,
		g_vt.info.cmd_db_l2_addr + VENICE_VRM_MODE_OFF,
		g_vt.info.cmd_db_l2_addr + VENICE_VRM_ENABLE_OFF,
	};
	uint32_t d2[3] = { 3008u, VENICE_PMIC5_LDO_MODE_HPM, 1u };
	err = vt_rpmh_send_writes(cfg, a2, d2, 3u);
	if (err != VENICE_TOUCH_OK) {
		if (err == VENICE_TOUCH_ERR_TIMEDOUT) {
			g_vt.id_save.l2_voted = true;
			g_vt.info.rpmh_l2_voted = true;
		}
		return err;
	}
	g_vt.id_save.l2_voted = true;
	g_vt.info.rpmh_l2_voted = true;

	/* goodix_core_9926.ko brl_power_on: 15 ms rail settle, RST=HIGH, then 100+ ms boot wait */
	vt_udelay(15000u);
	vt_probe_spmi_pmh0101_rails_ro(cfg);

	vt_udelay(5000u);
	vt_tlmm_set_gpio(cfg, cfg->gpio_rst,
	                 VENICE_TLMM_CFG_DRIVE_MA(6u) | VENICE_TLMM_CFG_OUTPUT, 2u);
	vt_udelay(105000u);
	return VENICE_TOUCH_OK;
}

static int
vt_run_probe_id_sequence(const struct venice_touch_config *cfg)
{
	int err = vt_power_and_reset_gt9926(cfg);

	if (err != VENICE_TOUCH_OK) {
		return err;
	}

	const bool use_gpi = (cfg->probe_id_mode == 1u) && g_vt.info.smmu_bypass_ready;
	const bool use_fifo = (cfg->probe_id_mode == 1u) && !use_gpi &&
	                      g_vt.info.qup_ready &&
	                      ((g_vt.info.geni_if_disable_dma0 & VENICE_GENI_IF_DISABLE_FIFO) == 0u);

	/* 3. Switch gpio48..51 to QUP func=1 (with EGPIO_ENABLE=1) when GPII0 DMA or FIFO will execute */
	if (use_gpi || use_fifo) {
		vt_tlmm_apply_spi_apps_func1(cfg);
	}

	vt_snapshot_post_power_tlmm(cfg);

	if (use_gpi) {
		err = vt_gpi_oneshot_gt9926_read(cfg, GT9926_REG_CHIP_ID_PROBE,
		                                 g_vt.info.chip_id_10010, GT9926_CHIP_ID_PROBE_LEN);
		if (err == VENICE_TOUCH_OK) {
			g_vt.info.chip_id_probed = true;
			if (vt_gpi_oneshot_gt9926_read(cfg, GT9926_REG_FW_VERSION,
			                               g_vt.info.fw_version, GT9926_FW_VERSION_LEN) == VENICE_TOUCH_OK) {
				g_vt.info.fw_checksum_ok = gt9926_checksum_ok(g_vt.info.fw_version, GT9926_FW_VERSION_LEN);
			}
			g_vt.info.chip_ready = true;
			return VENICE_TOUCH_OK;
		}
	}

	if (use_fifo) {
		err = vt_fifo_oneshot_gt9926_probe(cfg);
		if (err == VENICE_TOUCH_OK) {
			return VENICE_TOUCH_OK;
		}
	}

	if (cfg->probe_id_mode == 2u || cfg->probe_id_mode == 1u) {
		return vt_bitbang_gt9926_probe_all(cfg);
	}

	return VENICE_TOUCH_ERR_ACCES;
}

/* ========================================================================== */
/* Stage 3: Bounded GENI SPI Engine Init & Full-Duplex Transfer (FIFO mode)   */
/* ========================================================================== */

static uint32_t
vt_poll_limit(const struct venice_touch_config *cfg)
{
	uint32_t lim = cfg->poll_iters_limit;

	if (lim == 0u || lim > 5000u) {
		lim = VENICE_TOUCH_MAX_POLL_ITERS;
	}
	return lim;
}

static int
vt_geni_spi_init(const struct venice_touch_config *cfg)
{
	uint32_t depth = g_vt.info.tx_fifo_depth;
	uint32_t src_hz = cfg->se_src_hz != 0u ? cfg->se_src_hz : 19200000u;
	uint32_t spi_hz = cfg->spi_hz != 0u ? cfg->spi_hz : 1000000u;
	uint32_t divider;

	if (!g_vt.info.qup_ready || depth < 4u) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	if (!cfg->allow_qup_config) {
		if ((g_vt.info.geni_m_clk_cfg & VENICE_GENI_SER_CLK_EN) == 0u) {
			return VENICE_TOUCH_ERR_ACCES;
		}
		return VENICE_TOUCH_OK;
	}

	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_GSI_EVENT_EN, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_CLEAR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_S_IRQ_CLEAR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_DMA_TX_IRQ_CLR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_DMA_RX_IRQ_CLR, 0xffffffffu);

	uint32_t cgc = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_CGC_CTRL);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_CGC_CTRL, cgc | 0x7fu);

	uint32_t dgc = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_DMA_GENERAL_CFG);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_DMA_GENERAL_CFG, dgc | 0xfu);

	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_OUTPUT_CTRL, 0x7fu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_FORCE_DEFAULT, 1u);

	uint32_t dma_en = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_DMA_MODE_EN, dma_en & ~1u);

	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_RX_WATERMARK, depth - 3u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_RX_RFR_WATERMARK, depth - 2u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_TX_WATERMARK, 0u);

	uint32_t se_irq = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SE_IRQ_EN);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SE_IRQ_EN, se_irq | 0xfu);

	uint32_t m_irq = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_EN);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_EN, m_irq | 0x7fc0007fu);

	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_LOOPBACK, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_DEMUX_SEL, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_CPHA, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_CPOL, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_DEMUX_OUTPUT_INV, 0u);

	uint32_t tcfg = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_SPI_TRANS_CFG);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_TRANS_CFG, tcfg & ~2u);

	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_DELAY_COUNTERS, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_TX_PACKING_CFG0, 0x0007f8feu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_TX_PACKING_CFG1, 0x000ffefeu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_RX_PACKING_CFG0, 0x0007f8feu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_RX_PACKING_CFG1, 0x000ffefeu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_BYTE_GRAN, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_WORD_LEN, 8u - 4u);

	divider = (src_hz + spi_hz - 1u) / spi_hz;
	if (divider == 0u) {
		divider = 1u;
	}
	if (divider > 0xfffu) {
		divider = 0xfffu;
	}
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_CLK_SEL, 0u);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_SER_M_CLK_CFG,
	             (divider << 4) | VENICE_GENI_SER_CLK_EN);
	return VENICE_TOUCH_OK;
}

static void
vt_geni_drain(const struct venice_touch_config *cfg, uint8_t *rx,
              uint32_t length, uint32_t *received)
{
	uint32_t status = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_RX_FIFO_STATUS);
	uint32_t words;
	uint32_t max_words;
	uint32_t bytes;

	if (status == 0xffffffffu) {
		return;
	}
	words = status & 0x01ffffffu;
	max_words = (length + 3u) / 4u;
	if (words > max_words) {
		words = max_words;
	}
	bytes = words * 4u;
	if ((status & 0x80000000u) != 0u) {
		uint32_t valid = (status >> 28) & 7u;

		if (valid != 0u && valid < 4u && bytes >= (4u - valid)) {
			bytes -= (4u - valid);
		}
	}
	for (uint32_t i = 0u; i < words; i++) {
		uint32_t word = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_RX_FIFO);

		for (uint32_t j = 0u; j < 4u && bytes > 0u; j++, bytes--) {
			if (*received < length) {
				if (rx) {
					rx[*received] = (uint8_t)(word >> (8u * j));
				}
				(*received)++;
			}
		}
	}
}

static void
vt_geni_recover(const struct venice_touch_config *cfg)
{
	uint32_t lim = vt_poll_limit(cfg);
	uint32_t rx_cap = g_vt.info.rx_fifo_depth != 0u ? g_vt.info.rx_fifo_depth : 64u;

	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_CMD_CTRL, 1u << 2);
	for (uint32_t i = 0u; i < lim; i++) {
		if ((vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_STATUS) &
		     VENICE_GENI_M_CMD_CANCEL) != 0u) {
			break;
		}
		vt_udelay(20u);
	}
	if ((vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_STATUS) &
	     VENICE_GENI_M_CMD_CANCEL) == 0u) {
		vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_CMD_CTRL, 1u << 1);
		for (uint32_t i = 0u; i < lim; i++) {
			if ((vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_STATUS) &
			     VENICE_GENI_M_CMD_ABORT) != 0u) {
				break;
			}
			vt_udelay(20u);
		}
	}
	for (uint32_t i = 0u; i < rx_cap; i++) {
		if ((vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_RX_FIFO_STATUS) &
		     0x01ffffffu) == 0u) {
			break;
		}
		(void)vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_RX_FIFO);
	}
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_CLEAR, 0xffffffffu);
}

static int
vt_geni_xfer(const struct venice_touch_config *cfg,
             const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	uint32_t lim = vt_poll_limit(cfg);
	uint32_t depth = g_vt.info.tx_fifo_depth;
	uint32_t sent = 0u;
	uint32_t received = 0u;
	bool idle = false;

	if (!g_vt.info.qup_ready || depth < 4u) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	if (length == 0u || length > GT9926_MAX_SPI_XFER_BYTES) {
		return VENICE_TOUCH_ERR_INVAL;
	}

	for (uint32_t i = 0u; i < lim; i++) {
		if ((vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_STATUS) &
		     VENICE_GENI_STATUS_M_ACTIVE) == 0u) {
			idle = true;
			break;
		}
		vt_udelay(20u);
	}
	if (!idle) {
		vt_geni_recover(cfg);
		if ((vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_STATUS) &
		     VENICE_GENI_STATUS_M_ACTIVE) != 0u) {
			return VENICE_TOUCH_ERR_BUSY;
		}
	}

	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_CLEAR, 0xffffffffu);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_TX_TRANS_LEN, length);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_SPI_RX_TRANS_LEN, length);
	vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_CMD0, VENICE_GENI_SPI_FULL_DUPLEX);

	for (uint32_t iter = 0u; iter < lim; iter++) {
		uint32_t tx_used = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_TX_FIFO_STATUS) & 0x0fffffffu;

		while (sent < length && (tx_used + 1u) < depth) {
			uint32_t word = 0u;

			for (uint32_t j = 0u; j < 4u && sent < length; j++, sent++) {
				word |= (uint32_t)(tx ? tx[sent] : 0u) << (8u * j);
			}
			vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_TX_FIFO, word);
			tx_used++;
		}

		uint32_t irq = vt_mmio_rd32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_STATUS);
		vt_geni_drain(cfg, rx, length, &received);

		if ((irq & VENICE_GENI_M_ERRORS) != 0u) {
			vt_geni_recover(cfg);
			return VENICE_TOUCH_ERR_IO;
		}
		if ((irq & VENICE_GENI_M_CMD_DONE) != 0u) {
			vt_geni_drain(cfg, rx, length, &received);
			vt_mmio_wr32(g_vt.se_va, cfg->se_phys, VENICE_GENI_M_IRQ_CLEAR, irq);
			if (received == length) {
				return VENICE_TOUCH_OK;
			}
			vt_geni_recover(cfg);
			return VENICE_TOUCH_ERR_IO;
		}
		vt_udelay(20u);
	}

	vt_geni_recover(cfg);
	return VENICE_TOUCH_ERR_TIMEDOUT;
}

/* ========================================================================== */
/* Goodix GT9926 Bounded SPI Read/Write & Probe                               */
/* ========================================================================== */

static int
vt_spi_xfer(const struct venice_touch_config *cfg,
            const uint8_t *tx, uint8_t *rx, uint32_t xfer_len)
{
	if (g_vt.gpi_dma_active && xfer_len <= VENICE_GPI_DMA_BUF_LEN) {
		int err = vt_gpi_stream_xfer(cfg, tx, rx, xfer_len);
		if (err != VENICE_TOUCH_OK && g_vt.gpi_dma_consec_err >= VENICE_GPI_DMA_CONSEC_ERR_MAX) {
			vt_gpi_stream_teardown(cfg, true);
			return vt_bitbang_spi_xfer(cfg, tx, rx, xfer_len);
		}
		return err;
	}
	if (g_vt.info.use_bitbang) {
		return vt_bitbang_spi_xfer(cfg, tx, rx, xfer_len);
	}
	return vt_geni_xfer(cfg, tx, rx, xfer_len);
}

static int
vt_gt9926_read(const struct venice_touch_config *cfg,
               uint32_t reg_addr, uint8_t *out, size_t len)
{
	if (!out || len == 0u || len > GT9926_IC_INFO_MAX_LEN) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	size_t xfer_len = gt9926_build_spi_read(g_vt.tx_buf, sizeof(g_vt.tx_buf), reg_addr, len);
	if (xfer_len == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	vt_zero(g_vt.rx_buf, xfer_len);
	int err = vt_spi_xfer(cfg, g_vt.tx_buf, g_vt.rx_buf, (uint32_t)xfer_len);
	if (err != VENICE_TOUCH_OK) {
		return err;
	}
	vt_copy(out, g_vt.rx_buf + GT9926_SPI_READ_HDR_LEN, len);
	return VENICE_TOUCH_OK;
}

static int
vt_gt9926_write_speed(const struct venice_touch_config *cfg,
                      uint32_t reg_addr, const uint8_t *data, size_t len, uint32_t bit_delay_us)
{
	if (!cfg->allow_spi_writes) {
		return VENICE_TOUCH_ERR_ACCES;
	}
	if (!data || len == 0u || len > GT9926_IC_INFO_MAX_LEN) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	size_t xfer_len = gt9926_build_spi_write(g_vt.tx_buf, sizeof(g_vt.tx_buf),
	                                         reg_addr, data, len);
	if (xfer_len == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (g_vt.gpi_dma_active && xfer_len <= VENICE_GPI_DMA_BUF_LEN) {
		int err = vt_gpi_stream_xfer(cfg, g_vt.tx_buf, NULL, (uint32_t)xfer_len);
		if (err != VENICE_TOUCH_OK && g_vt.gpi_dma_consec_err >= VENICE_GPI_DMA_CONSEC_ERR_MAX) {
			vt_gpi_stream_teardown(cfg, true);
			return vt_bitbang_spi_xfer_speed(cfg, g_vt.tx_buf, NULL,
			                                 (uint32_t)xfer_len, bit_delay_us);
		}
		return err;
	}
	if (g_vt.info.use_bitbang) {
		return vt_bitbang_spi_xfer_speed(cfg, g_vt.tx_buf, NULL,
		                                 (uint32_t)xfer_len, bit_delay_us);
	}
	return vt_geni_xfer(cfg, g_vt.tx_buf, NULL, (uint32_t)xfer_len);
}

static int
vt_gt9926_write(const struct venice_touch_config *cfg,
                uint32_t reg_addr, const uint8_t *data, size_t len)
{
	return vt_gt9926_write_speed(cfg, reg_addr, data, len, 5u);
}

static bool
vt_bytes_eq(const uint8_t *a, const uint8_t *b, size_t len)
{
	for (size_t i = 0u; i < len; i++) {
		if (a[i] != b[i]) {
			return false;
		}
	}
	return true;
}

static int
vt_gt9926_read_bulk_mode(const struct venice_touch_config *cfg,
                         uint32_t reg_addr, uint8_t *out, size_t len, uint32_t bb_mode)
{
	if (!out || len == 0u || len > GT9926_THP_MAX_FRAME_LEN) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	size_t xfer_len = vt_build_spi_read_hdr(g_vt.tx_buf, sizeof(g_vt.tx_buf),
	                                        reg_addr, len, GT9926_SPI_READ_HDR_LEN);
	if (xfer_len == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	vt_zero(g_vt.rx_buf, xfer_len);
	int err;
	if (g_vt.gpi_dma_active && xfer_len <= VENICE_GPI_DMA_BUF_LEN) {
		err = vt_gpi_stream_xfer(cfg, g_vt.tx_buf, g_vt.rx_buf, (uint32_t)xfer_len);
		if (err != VENICE_TOUCH_OK) {
			if (g_vt.gpi_dma_consec_err >= VENICE_GPI_DMA_CONSEC_ERR_MAX) {
				vt_gpi_stream_teardown(cfg, true);
				err = vt_bitbang_spi_xfer_mode(cfg, g_vt.tx_buf, g_vt.rx_buf,
				                               (uint32_t)xfer_len, bb_mode);
			}
		}
	} else if (g_vt.info.use_bitbang) {
		err = vt_bitbang_spi_xfer_mode(cfg, g_vt.tx_buf, g_vt.rx_buf,
		                               (uint32_t)xfer_len, bb_mode);
	} else {
		if (xfer_len > GT9926_MAX_SPI_XFER_BYTES) {
			return VENICE_TOUCH_ERR_INVAL;
		}
		err = vt_geni_xfer(cfg, g_vt.tx_buf, g_vt.rx_buf, (uint32_t)xfer_len);
	}
	if (err != VENICE_TOUCH_OK) {
		return err;
	}
	vt_copy(out, g_vt.rx_buf + GT9926_SPI_READ_HDR_LEN, len);
	return VENICE_TOUCH_OK;
}

static int
vt_gt9926_write_mode(const struct venice_touch_config *cfg,
                     uint32_t reg_addr, const uint8_t *data, size_t len, uint32_t bb_mode)
{
	if (!cfg->allow_spi_writes) {
		return VENICE_TOUCH_ERR_ACCES;
	}
	if (!data || len == 0u || len > GT9926_IC_INFO_MAX_LEN) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	size_t xfer_len = gt9926_build_spi_write(g_vt.tx_buf, sizeof(g_vt.tx_buf),
	                                         reg_addr, data, len);
	if (xfer_len == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (g_vt.gpi_dma_active && xfer_len <= VENICE_GPI_DMA_BUF_LEN) {
		int err = vt_gpi_stream_xfer(cfg, g_vt.tx_buf, NULL, (uint32_t)xfer_len);
		if (err != VENICE_TOUCH_OK && g_vt.gpi_dma_consec_err >= VENICE_GPI_DMA_CONSEC_ERR_MAX) {
			vt_gpi_stream_teardown(cfg, true);
			return vt_bitbang_spi_xfer_mode(cfg, g_vt.tx_buf, NULL,
			                                (uint32_t)xfer_len, bb_mode);
		}
		return err;
	}
	if (g_vt.info.use_bitbang) {
		return vt_bitbang_spi_xfer_mode(cfg, g_vt.tx_buf, NULL,
		                                (uint32_t)xfer_len, bb_mode);
	}
	return vt_geni_xfer(cfg, g_vt.tx_buf, NULL, (uint32_t)xfer_len);
}

static void
vt_thp_calibrate_bb_speed(const struct venice_touch_config *cfg)
{
	g_vt.thp_bb_mode = 5u;
	g_vt.thp_bb_delay_us = 5u;
	g_vt.thp_bb_fast_ok = false;
	g_vt.thp_active_src = 0u;
	g_vt.thp_mat_off = 0u;
	g_vt.thp_expected_flen = 0u;
	g_vt.thp_loc_done = false;
	g_vt.thp_torn_drops = 0u;
	g_vt.thp_single_cell_drops = 0u;
	g_vt.thp_row_tear_drops = 0u;
	g_vt.thp_recal_count = 0u;
	g_vt.thp_hdr_retries = 0u;
	g_vt.thp_stuck_frames = 0u;
	g_vt.v21_full = g_vt.v21_roi = g_vt.v21_expand = 0u;
	g_vt.v21_checked = g_vt.v21_rejected = g_vt.v21_stale = 0u;
	g_vt.v21_roi_us = g_vt.v21_full_us = 0u;
	g_vt.v21_track = false;
	g_vt.v21_run = 0u;
	g_vt.swipe_vx = g_vt.swipe_vy = 0;
	g_vt.swipe_continued = g_vt.swipe_split = 0u;
	g_vt.scan_parity = g_vt.scan_bytes = g_vt.sparse_n = g_vt.sparse_us = 0u;
	g_vt.scan_n = g_vt.scan_us = g_vt.scan_bus = g_vt.scan_roi_n = g_vt.scan_roi_us = 0u;
	g_vt.v22_budget = g_vt.v22_pass = g_vt.v22_weak = g_vt.v22_strong = g_vt.v22_quiet = 0u;
	g_vt.v22_hold = false;
	vt_zero(g_vt.v32_pending, sizeof(g_vt.v32_pending));
	g_vt.v32_pending_n = 0u;
	g_vt.v32_debounce_drops = 0u;
	g_vt.v32_seq_tears = 0u;
	g_vt.v37_seq_retries = 0u;
	g_vt.v37_rereads_skipped = 0u;
	g_vt.v39_scan_row_mask = 0xffffu;
	g_vt.v33_mad_nf = 12;
	g_vt.v33_th_up = 85;
	g_vt.v33_th_dn = 48;
	g_vt.v33_ck_hdr_ok = g_vt.v33_ck_hdr_tot = 0u;
	g_vt.v33_ck_body_ok = g_vt.v33_ck_body_tot = 0u;
	g_vt.v33_last_seq_torn = false;
	vt_zero(&g_vt.v33_drops, sizeof(g_vt.v33_drops));
	g_vt.gpi_dma_ck_retries = 0u;
	g_vt.gpi_dma_ck_retry_ok = 0u;
	g_vt.gpi_dma_ck_both_bad = 0u;
	g_vt.gpi_dma_seq_mismatch = 0u;
	g_vt.gpi_dma_xfer_max_us = 0u;
	g_vt.gpi_dma_bad_logs = 0u;
	g_vt.v47_jitter_suppressed = 0u;
	g_vt.v47_palm_drops = 0u;
	g_vt.v47_edge_deb_drops = 0u;
	g_vt.v47_fast_birth_blocked = 0u;
	vt_zero(g_vt.v33_base_q8, sizeof(g_vt.v33_base_q8));
	vt_zero(g_vt.v33_labels, sizeof(g_vt.v33_labels));
	vt_zero(g_vt.v33_euro_x, sizeof(g_vt.v33_euro_x));
	vt_zero(g_vt.v33_euro_y, sizeof(g_vt.v33_euro_y));
	vt_zero(g_vt.v33_euro_ts, sizeof(g_vt.v33_euro_ts));
	vt_zero(g_vt.follow_x, sizeof(g_vt.follow_x));
	vt_zero(g_vt.follow_y, sizeof(g_vt.follow_y));
	g_vt.thp_mdiff_mid_logged = false;
	g_vt.thp_mdiff_touch_logged = false;
	if (!g_vt.info.use_bitbang) {
		return;
	}
	if (g_vt.thp_bb_us_override != 0xffu) {
		uint8_t m = g_vt.thp_bb_us_override > 5u ? 5u : g_vt.thp_bb_us_override;
		g_vt.thp_bb_mode = m;
		g_vt.thp_bb_delay_us = (m == 5u) ? 5u : (m == 4u ? 1u : 0u);
		g_vt.thp_bb_fast_ok = (m < 5u);
		return;
	}
	uint8_t id1[GT9926_CHIP_ID_PROBE_LEN];
	uint8_t id2[GT9926_CHIP_ID_PROBE_LEN];
	uint8_t fw1[GT9926_FW_VERSION_LEN];
	for (uint32_t m = 0u; m < 5u; m++) {
		vt_zero(id1, sizeof(id1));
		vt_zero(id2, sizeof(id2));
		vt_zero(fw1, sizeof(fw1));
		if (vt_gt9926_read_bulk_mode(cfg, GT9926_REG_CHIP_ID_PROBE, id1, sizeof(id1), m) == VENICE_TOUCH_OK &&
		    vt_gt9926_read_bulk_mode(cfg, GT9926_REG_CHIP_ID_PROBE, id2, sizeof(id2), m) == VENICE_TOUCH_OK &&
		    vt_gt9926_read_bulk_mode(cfg, GT9926_REG_FW_VERSION, fw1, sizeof(fw1), m) == VENICE_TOUCH_OK &&
		    vt_bytes_eq(id1, g_vt.info.chip_id_10010, sizeof(id1)) &&
		    vt_bytes_eq(id2, g_vt.info.chip_id_10010, sizeof(id2)) &&
		    vt_bytes_eq(fw1, g_vt.info.fw_version, sizeof(fw1))) {
			/* v33: upgrade calibration to full 209 B ic_info checksum x2 when available. */
			bool ic_ok = true;
			if (g_vt.info.ic_info_len >= 16u && g_vt.info.ic_info_len <= GT9926_IC_INFO_MAX_LEN) {
				uint8_t ic_tmp[GT9926_IC_INFO_MAX_LEN];
				for (uint32_t pass = 0u; pass < 2u; pass++) {
					if (vt_gt9926_read_bulk_mode(cfg, GT9926_REG_IC_INFO, ic_tmp,
					                             g_vt.info.ic_info_len, m) != VENICE_TOUCH_OK ||
					    vt_bytes_all_blank(ic_tmp, g_vt.info.ic_info_len) ||
					    !gt9926_checksum_ok(ic_tmp, g_vt.info.ic_info_len)) {
						ic_ok = false;
						break;
					}
				}
			}
			if (!ic_ok) continue;
			g_vt.thp_bb_mode = (uint8_t)m;
			g_vt.thp_bb_delay_us = (m == 4u) ? 1u : 0u;
			g_vt.thp_bb_fast_ok = true;
			return;
		}
	}
}

/* goodix_core_9926.ko: struct goodix_ts_cmd (16B) + goodix_append_checksum(..., U8_LE)
 * Wire layout at cmd_addr:
 *   [0] state = 0x00
 *   [1] ack   = 0x00
 *   [2] len   = 4 + data_len  (0x05 for 0x91 with 1B data)
 *   [3] cmd   = cmd_id        (0x91 for goodix_htc_enable_touch_coord)
 *   [4..4+data_len-1] data[]  (0x01 to enable coordinate reporting)
 *   [4+data_len..5+data_len] LE16 sum of bytes [2 .. 3+data_len]
 *   remaining bytes zero-padded to 16 bytes.
 */
size_t
venice_touch_build_brl_cmd(uint8_t cmd_id, const uint8_t *data, size_t data_len,
                           uint8_t out_buf[GT9926_CMD_BUF_LEN])
{
	uint32_t sum = 0u;
	uint8_t cmd_len;

	if (!out_buf || data_len > GT9926_CMD_MAX_DATA_LEN || (data_len > 0u && !data)) {
		return 0u;
	}
	vt_zero(out_buf, GT9926_CMD_BUF_LEN);
	cmd_len = (uint8_t)(4u + data_len);
	out_buf[2] = cmd_len;
	out_buf[3] = cmd_id;
	for (size_t i = 0u; i < data_len; i++) {
		out_buf[4u + i] = data[i];
	}
	for (size_t i = 0u; i < (size_t)(cmd_len - 2u); i++) {
		sum += out_buf[2u + i];
	}
	out_buf[2u + (size_t)(cmd_len - 2u)] = (uint8_t)(sum & 0xffu);
	out_buf[2u + (size_t)(cmd_len - 1u)] = (uint8_t)((sum >> 8) & 0xffu);
	return GT9926_CMD_BUF_LEN;
}

/* goodix_core_9926.ko: brl_send_cmd (0x6728)
 *   6 outer retries x 6 inner ACK polls reading 16B from cmd_addr:
 *   - ack == 0x80 (OK): 4 ms settle, return 0
 *   - ack == 0x00 (IDLE) or 0x02 (BUF_OVERFLOW): 1 ms delay, continue inner poll
 *   - ack == 0x03 (BUSY): 10 ms + 1 ms delay, retry outer write
 *   - other ack (e.g. 0x01 ERROR): 1 ms delay, retry outer write
 *   - exhausted retries: return -EINVAL (-22)
 */
static int
vt_brl_send_cmd(const struct venice_touch_config *cfg, uint32_t cmd_addr,
                uint8_t cmd_id, const uint8_t *data, size_t data_len,
                uint8_t *out_ack)
{
	uint8_t cmd_buf[GT9926_CMD_BUF_LEN];
	uint8_t ack_buf[GT9926_CMD_BUF_LEN];
	uint8_t last_ack = 0u;

	if (out_ack) {
		*out_ack = 0u;
	}
	if (!cfg || cmd_addr == 0u) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (!cfg->allow_spi_writes) {
		return VENICE_TOUCH_ERR_ACCES;
	}
	if (venice_touch_build_brl_cmd(cmd_id, data, data_len, cmd_buf) != GT9926_CMD_BUF_LEN) {
		return VENICE_TOUCH_ERR_INVAL;
	}

	for (uint32_t retry = 0u; retry < GT9926_CMD_RETRY_MAX; retry++) {
		int err = vt_gt9926_write(cfg, cmd_addr, cmd_buf, GT9926_CMD_BUF_LEN);
		if (err != VENICE_TOUCH_OK) {
			if (out_ack) {
				*out_ack = last_ack;
			}
			return err;
		}
		for (uint32_t poll = 0u; poll < GT9926_CMD_ACK_POLL_MAX; poll++) {
			vt_zero(ack_buf, sizeof(ack_buf));
			err = vt_gt9926_read(cfg, cmd_addr, ack_buf, GT9926_CMD_BUF_LEN);
			if (err != VENICE_TOUCH_OK) {
				if (out_ack) {
					*out_ack = last_ack;
				}
				return err;
			}
			last_ack = ack_buf[1];
			if (last_ack == GT9926_CMD_ACK_OK) {
				vt_udelay(4000u);
				if (out_ack) {
					*out_ack = last_ack;
				}
				return VENICE_TOUCH_OK;
			}
			if ((last_ack & ~GT9926_CMD_ACK_BUF_OVERFLOW) == 0u) {
				vt_udelay(1000u);
				continue;
			}
			if (last_ack == GT9926_CMD_ACK_BUSY) {
				vt_udelay(10000u);
			}
			vt_udelay(1000u);
			break;
		}
	}

	if (out_ack) {
		*out_ack = last_ack;
	}
	return VENICE_TOUCH_ERR_INVAL;
}

int
venice_touch_brl_send_cmd(uint8_t cmd_id, const uint8_t *data, size_t data_len,
                          uint8_t *out_ack)
{
	if (!g_vt.initialized || g_vt.leaving || g_vt.info.cmd_addr == 0u) {
		if (out_ack) {
			*out_ack = 0u;
		}
		return VENICE_TOUCH_ERR_NODEV;
	}
	return vt_brl_send_cmd(&g_vt.cfg, g_vt.info.cmd_addr, cmd_id, data, data_len, out_ack);
}

static void
vt_enable_touch_coord_mode(const struct venice_touch_config *cfg)
{
	const uint8_t disable_raw = 0u;
	const uint8_t coord_v = g_vt.coord_val_set ? g_vt.coord_val : 1u;
	uint8_t ack = 0u;

	if (!cfg || !cfg->allow_spi_writes || g_vt.info.cmd_addr == 0u) {
		return;
	}

	/* goodix_core_9926.ko goodix_htc_enable(0):
	 *   1) goodix_htc_enable_touch_raw(0)   -> cmd 0x90 {0x00}
	 *   2) goodix_htc_enable_touch_coord(1) -> cmd 0x91 {coord_v}
	 */
	g_vt.raw_cmd_attempted = true;
	g_vt.raw_cmd_rc = vt_brl_send_cmd(cfg, g_vt.info.cmd_addr,
	                                  GT9926_CMD_HTC_TOUCH_RAW, &disable_raw, 1u, &ack);
	g_vt.raw_cmd_ack = ack;

	ack = 0u;
	g_vt.info.coord_cmd_attempted = true;
	g_vt.info.coord_cmd_rc = vt_brl_send_cmd(cfg, g_vt.info.cmd_addr,
	                                         GT9926_CMD_HTC_TOUCH_COORD, &coord_v, 1u, &ack);
	g_vt.info.coord_cmd_ack = ack;

	if (g_vt.empty_int_en != 0u) {
		const uint8_t empty_data[2] = { 0x01u, 0x01u };
		ack = 0u;
		g_vt.empty_int_attempted = true;
		g_vt.empty_int_rc = vt_brl_send_cmd(cfg, g_vt.info.cmd_addr,
		                                    GT9926_CMD_HTC_EMPTY_INT, empty_data, 2u, &ack);
		g_vt.empty_int_ack = ack;
	}
}

static void
vt_log_raw_packet(const uint8_t *buf, size_t len, int err, uint32_t reason)
{
	if (g_vt.raw_logs >= 4u || !buf || len == 0u) {
		return;
	}
	g_vt.raw_logs++;
	size_t show = len < 16u ? len : 16u;
	char hex[40];
	int pos = 0;
	for (size_t i = 0u; i < show && pos < (int)sizeof(hex) - 3; i++) {
		pos += snprintf(hex + pos, sizeof(hex) - (size_t)pos, "%02x", buf[i]);
	}
	hex[pos] = '\0';
	char line[192];
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-RAW: len=%zu err=%d r=%u b0..15=%s\n",
	         len, err, reason, hex);
	vt_log_str(line);
}

static void
vt_log_pt_transition(const char *kind, uint32_t id, uint16_t rx, uint16_t ry,
                     uint32_t nx, uint32_t ny, uint8_t n)
{
	if (g_vt.pt_logs >= 48u) {
		return;
	}
	g_vt.pt_logs++;
	char line[160];
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-PT: t=%s id=%u raw=(%u,%u) norm=(%u,%u) n=%u\n",
	         kind, id, (unsigned int)rx, (unsigned int)ry, nx, ny, (unsigned int)n);
	vt_log_str(line);
}

static void
vt_health_audit_and_recover(uint64_t now_us, bool allow_recover)
{
	uint32_t rst_cfg = 0u, rst_io = 0u;
	uint32_t irq_cfg = 0u, irq_io = 0u;
	uint32_t spi_cfg[4] = { 0u, 0u, 0u, 0u };
	uint32_t spi_io[4] = { 0u, 0u, 0u, 0u };
	uint8_t id4[4] = { 0u, 0u, 0u, 0u };
	uint8_t hdr8[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
	uint8_t frm8[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
	bool pins_stolen = false;
	bool id_dead = false;

	if (!g_vt.initialized || !g_vt.info.chip_ready ||
	    g_vt.info.tlmm_restored || g_vt.info.gcc_restored ||
	    g_vt.tlmm_va == 0u || g_vt.cfg.tlmm_phys == 0u) {
		return;
	}

	vt_read_tlmm_pin(&g_vt.cfg, g_vt.cfg.gpio_rst, &rst_cfg, &rst_io);
	vt_read_tlmm_pin(&g_vt.cfg, g_vt.cfg.gpio_int, &irq_cfg, &irq_io);
	const uint32_t spi_pins[4] = {
		g_vt.cfg.gpio_miso, g_vt.cfg.gpio_mosi, g_vt.cfg.gpio_clk, g_vt.cfg.gpio_cs
	};
	for (uint32_t i = 0u; i < 4u; i++) {
		vt_read_tlmm_pin(&g_vt.cfg, spi_pins[i], &spi_cfg[i], &spi_io[i]);
	}

	if (g_vt.info.use_bitbang) {
		for (uint32_t i = 0u; i < 4u; i++) {
			if (((spi_cfg[i] >> 2) & 0xfu) != 0u) {
				pins_stolen = true;
			}
		}
		if ((spi_cfg[1] & VENICE_TLMM_CFG_OUTPUT) == 0u ||
		    (spi_cfg[2] & VENICE_TLMM_CFG_OUTPUT) == 0u ||
		    (spi_cfg[3] & VENICE_TLMM_CFG_OUTPUT) == 0u ||
		    (rst_cfg & VENICE_TLMM_CFG_OUTPUT) == 0u ||
		    (rst_io & 3u) == 0u) {
			pins_stolen = true;
		}
	}

	(void)vt_gt9926_read(&g_vt.cfg, GT9926_REG_CHIP_ID_PROBE, id4, sizeof(id4));
	if (g_vt.info.touch_addr != 0u) {
		(void)vt_gt9926_read(&g_vt.cfg, g_vt.info.touch_addr, hdr8, sizeof(hdr8));
	}
	if (g_vt.info.frame_addr != 0u) {
		(void)vt_gt9926_read(&g_vt.cfg, g_vt.info.frame_addr, frm8, sizeof(frm8));
	}
	id_dead = vt_bytes_all_blank(id4, sizeof(id4));

	if (g_vt.alive_logs < 12u) {
		g_vt.alive_logs++;
		char line[384];
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-ALIVE: p=%u rst=(0x%x/0x%x) irq=(0x%x/%u,cnt=%u) spi=(0x%x,0x%x,0x%x,0x%x) id=%02x%02x%02x%02x hdr=%02x%02x%02x%02x%02x%02x%02x%02x frm=%02x%02x%02x%02x%02x%02x%02x%02x raw=(%d,0x%02x) coord=(%d,0x%02x) posts=%u rec=%u\n",
		         g_vt.stats.polls,
		         rst_cfg, rst_io,
		         irq_cfg, irq_io & 1u, g_vt.stats.irq_cnt,
		         spi_cfg[0], spi_cfg[1], spi_cfg[2], spi_cfg[3],
		         id4[0], id4[1], id4[2], id4[3],
		         hdr8[0], hdr8[1], hdr8[2], hdr8[3],
		         hdr8[4], hdr8[5], hdr8[6], hdr8[7],
		         frm8[0], frm8[1], frm8[2], frm8[3],
		         frm8[4], frm8[5], frm8[6], frm8[7],
		         g_vt.raw_cmd_rc, (unsigned int)g_vt.raw_cmd_ack,
		         g_vt.info.coord_cmd_rc, (unsigned int)g_vt.info.coord_cmd_ack,
		         g_vt.stats.touch_posts, g_vt.recoveries);
		vt_log_str(line);
	}

	if (allow_recover && g_vt.info.use_bitbang && g_vt.cfg.allow_spi_writes &&
	    (pins_stolen || id_dead) && g_vt.recoveries < 4u &&
	    (g_vt.last_recover_us == 0u ||
	     (now_us >= g_vt.last_recover_us && (now_us - g_vt.last_recover_us) >= 5000000ull))) {
		uint8_t id_post[4] = { 0u, 0u, 0u, 0u };

		vt_bitbang_prepare_pins(&g_vt.cfg);
		vt_tlmm_set_gpio(&g_vt.cfg, g_vt.cfg.gpio_int, VENICE_TLMM_PULL_UP, 0u);
		if ((rst_io & 3u) == 0u || id_dead) {
			vt_tlmm_set_gpio(&g_vt.cfg, g_vt.cfg.gpio_rst,
			                 VENICE_TLMM_CFG_DRIVE_MA(6u) | VENICE_TLMM_CFG_OUTPUT, 2u);
#if defined(KERNEL)
			IOSleep(105u);
#else
			vt_udelay(105000u);
#endif
		}
		(void)vt_gt9926_read(&g_vt.cfg, GT9926_REG_CHIP_ID_PROBE, id_post, sizeof(id_post));
		if (g_vt.thp_enabled && g_vt.info.frame_addr != 0u) {
			const uint8_t kick_raw = 0x81u;
			const uint8_t zero = 0u;
			uint8_t ack = 0u;
			if (g_vt.info.cmd_addr != 0u) {
				g_vt.raw_cmd_attempted = true;
				g_vt.raw_cmd_rc = vt_brl_send_cmd(&g_vt.cfg, g_vt.info.cmd_addr,
				                                  GT9926_CMD_HTC_TOUCH_RAW, &kick_raw, 1u, &ack);
				g_vt.raw_cmd_ack = ack;
				g_vt.thp_kicks++;
			}
			(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
			                           g_vt.thp_bb_mode);
		} else {
			vt_enable_touch_coord_mode(&g_vt.cfg);
		}
		g_vt.recoveries++;
		g_vt.last_recover_us = now_us;

		char line[224];
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-RECOVER: n=%u stolen=%u dead=%u id_post=%02x%02x%02x%02x raw=(%d,0x%02x) coord=(%d,0x%02x)\n",
		         g_vt.recoveries, pins_stolen ? 1u : 0u, id_dead ? 1u : 0u,
		         id_post[0], id_post[1], id_post[2], id_post[3],
		         g_vt.raw_cmd_rc, (unsigned int)g_vt.raw_cmd_ack,
		         g_vt.info.coord_cmd_rc, (unsigned int)g_vt.info.coord_cmd_ack);
		vt_log_str(line);
	}
}

static int
vt_parse_ic_info(const struct venice_touch_config *cfg, uint16_t ic_len)
{
	if (ic_len < GT9926_IC_INFO_MISC_MIN_LEN || ic_len >= GT9926_IC_INFO_MAX_LEN) {
		return VENICE_TOUCH_ERR_IO;
	}
	g_vt.info.ic_info_ver = g_vt.ic_info_buf[3];
	g_vt.info.cmd_addr    = 0u;
	g_vt.info.touch_addr  = 0u;
	g_vt.info.frame_addr  = 0u;
	g_vt.info.mutual_addr = 0u;
	g_vt.ic_drv_num       = 0u;
	g_vt.ic_sen_num       = 0u;
	g_vt.ic_frame_head_len = 0u;
	g_vt.ic_mutual_diff_addr = 0u;
	g_vt.ic_mutual_ref_addr  = 0u;
	g_vt.ic_self_raw_addr    = 0u;
	g_vt.ic_self_diff_addr   = 0u;
	g_vt.info.max_x       = cfg->max_x != 0u ? cfg->max_x : GT9926_DT_MAX_X;
	g_vt.info.max_y       = cfg->max_y != 0u ? cfg->max_y : GT9926_DT_MAX_Y;

	g_vt.ic_has_exact_mat_off = thp_v33_parse_ic_mat_off(
		g_vt.ic_info_buf, ic_len, &g_vt.ic_exact_hdr_len, &g_vt.ic_exact_mat_off);
	if (g_vt.info.ic_info_ver == 2u) {
		/* goodix_core_9926.ko: parse_ic_info_v2 + goodix_compatible_ic_info
		 * TLV 0x014 -> +0=drv_num, +1=sen_num
		 * TLV 0x078 -> ic_info_v2+0x87: +0=cmd_addr
		 * TLV 0x0a0 -> ic_info_v2+0xa3: +0=frame_data_addr, +4=frame_head_len, +7=touch_data_addr
		 * TLV 0x0e6 -> ic_info_v2+0xbb: +10=panel_max_x, +12=panel_max_y
		 * TLV 0x12c -> ic_info_v2+0xd7: +0=mutual_raw, +4=mutual_diff, +8=mutual_ref, +12=self_raw, +16=self_diff
		 */
		uint32_t off = 12u;
		uint32_t end = (uint32_t)ic_len - 2u;
		while (off + 4u <= end) {
			uint32_t hdr = vt_rd_le32(g_vt.ic_info_buf + off);
			uint32_t type = hdr >> 20;
			uint32_t blk_len = hdr & 0xffu;

			if (blk_len < 4u || off + blk_len > end) {
				break;
			}
			const uint8_t *payload = g_vt.ic_info_buf + off + 4u;
			uint32_t plen = blk_len - 4u;
			if (type == 0x014u && plen >= 2u) {
				g_vt.ic_drv_num = payload[0];
				g_vt.ic_sen_num = payload[1];
			} else if (type == 0x078u && plen >= 4u) {
				g_vt.info.cmd_addr = vt_rd_le32(payload + 0u);
			} else if (type == 0x0a0u && plen >= 11u) {
				g_vt.info.frame_addr = vt_rd_le32(payload + 0u);
				g_vt.ic_frame_head_len = gt9926_rd_le16(payload + 4u);
				g_vt.info.touch_addr = vt_rd_le32(payload + 7u);
			} else if (type == 0x0e6u && plen >= 14u) {
				uint16_t ix = gt9926_rd_le16(payload + 10u);
				uint16_t iy = gt9926_rd_le16(payload + 12u);
				if (ix != 0u && iy != 0u) {
					g_vt.info.max_x = ix;
					g_vt.info.max_y = iy;
				}
			} else if (type == 0x12cu) {
				if (plen >= 4u)  g_vt.info.mutual_addr    = vt_rd_le32(payload + 0u);
				if (plen >= 8u)  g_vt.ic_mutual_diff_addr = vt_rd_le32(payload + 4u);
				if (plen >= 12u) g_vt.ic_mutual_ref_addr  = vt_rd_le32(payload + 8u);
				if (plen >= 16u) g_vt.ic_self_raw_addr    = vt_rd_le32(payload + 12u);
				if (plen >= 20u) g_vt.ic_self_diff_addr   = vt_rd_le32(payload + 16u);
			}
			off += blk_len;
		}
	} else {
		/* goodix_core_9926.ko: convert_ic_info (v1: off=32 + 5 var lists -> +56 cmd, +88 touch, +144 max_x) */
		uint32_t off = 32u;
		for (uint32_t i = 0u; i < 5u; i++) {
			if (off >= ic_len) {
				return VENICE_TOUCH_ERR_IO;
			}
			off += 1u + 2u * (uint32_t)g_vt.ic_info_buf[off];
		}
		if (off + 94u > ic_len) {
			return VENICE_TOUCH_ERR_IO;
		}
		g_vt.info.cmd_addr   = vt_rd_le32(g_vt.ic_info_buf + off + 56u);
		g_vt.info.touch_addr = vt_rd_le32(g_vt.ic_info_buf + off + 88u);
		if (off + 150u <= ic_len) {
			uint16_t ix = gt9926_rd_le16(g_vt.ic_info_buf + off + 144u);
			uint16_t iy = gt9926_rd_le16(g_vt.ic_info_buf + off + 146u);
			if (ix != 0u && iy != 0u) {
				g_vt.info.max_x = ix;
				g_vt.info.max_y = iy;
			}
		}
	}

	return (g_vt.info.touch_addr != 0u) ? VENICE_TOUCH_OK : VENICE_TOUCH_ERR_IO;
}

static int
vt_probe_gt9926_id_and_info(const struct venice_touch_config *cfg)
{
	int err;

	err = vt_gt9926_read(cfg, GT9926_REG_CHIP_ID_PROBE,
	                     g_vt.info.chip_id_10010, GT9926_CHIP_ID_PROBE_LEN);
	if (err == VENICE_TOUCH_OK &&
	    vt_bytes_all_blank(g_vt.info.chip_id_10010, GT9926_CHIP_ID_PROBE_LEN) &&
	    g_vt.info.use_bitbang && cfg->allow_spi_writes) {
		vt_bitbang_dev_confirm(cfg);
		err = vt_gt9926_read(cfg, GT9926_REG_CHIP_ID_PROBE,
		                     g_vt.info.chip_id_10010, GT9926_CHIP_ID_PROBE_LEN);
	}
	if (err != VENICE_TOUCH_OK) {
		g_vt.info.fail_stage = VENICE_TOUCH_STAGE_CHIP_ID;
		return err;
	}
	if (vt_bytes_all_blank(g_vt.info.chip_id_10010, GT9926_CHIP_ID_PROBE_LEN)) {
		g_vt.info.fail_stage = VENICE_TOUCH_STAGE_CHIP_ID;
		return VENICE_TOUCH_ERR_NODEV;
	}
	g_vt.info.chip_id_probed = true;
	if (g_vt.info.use_bitbang) {
		g_vt.info.bb_hdr_used = GT9926_SPI_READ_HDR_LEN;
		vt_copy(g_vt.info.bb_raw_10010 + GT9926_SPI_READ_HDR_LEN,
		        g_vt.info.chip_id_10010, GT9926_CHIP_ID_PROBE_LEN);
	}

	err = vt_gt9926_read(cfg, GT9926_REG_FW_VERSION,
	                     g_vt.info.fw_version, GT9926_FW_VERSION_LEN);
	if (err != VENICE_TOUCH_OK) {
		g_vt.info.fail_stage = VENICE_TOUCH_STAGE_FW_VER;
		return err;
	}
	g_vt.info.fw_checksum_ok = gt9926_checksum_ok(g_vt.info.fw_version, GT9926_FW_VERSION_LEN);
	if (g_vt.info.use_bitbang) {
		vt_copy(g_vt.info.bb_raw_10014 + GT9926_SPI_READ_HDR_LEN,
		        g_vt.info.fw_version, sizeof(g_vt.info.bb_raw_10014) - GT9926_SPI_READ_HDR_LEN);
	}
	if (!g_vt.info.fw_checksum_ok) {
		g_vt.info.fail_stage = VENICE_TOUCH_STAGE_FW_VER;
		return VENICE_TOUCH_ERR_IO;
	}

	/* goodix_core_9926.ko brl_get_ic_info: read 2B len @ 0x10070, read len bytes, verify checksum */
	uint16_t ic_len = 0u;
	err = VENICE_TOUCH_ERR_IO;
	for (uint32_t attempt = 0u; attempt < 5u; attempt++) {
		uint8_t len_hdr[2] = { 0u, 0u };
		err = vt_gt9926_read(cfg, GT9926_REG_IC_INFO, len_hdr, sizeof(len_hdr));
		if (err != VENICE_TOUCH_OK) {
			break;
		}
		ic_len = gt9926_rd_le16(len_hdr);
		g_vt.info.ic_info_len = ic_len;
		if (ic_len >= GT9926_IC_INFO_MISC_MIN_LEN && ic_len < GT9926_IC_INFO_MAX_LEN) {
			err = vt_gt9926_read(cfg, GT9926_REG_IC_INFO, g_vt.ic_info_buf, ic_len);
			if (err != VENICE_TOUCH_OK) {
				break;
			}
			if (!vt_bytes_all_blank(g_vt.ic_info_buf, ic_len) &&
			    gt9926_checksum_ok(g_vt.ic_info_buf, ic_len)) {
				err = vt_parse_ic_info(cfg, ic_len);
				if (err == VENICE_TOUCH_OK) {
					break;
				}
			} else {
				err = VENICE_TOUCH_ERR_IO;
			}
		} else {
			err = VENICE_TOUCH_ERR_IO;
		}
		vt_udelay(5000u);
	}
	if (err != VENICE_TOUCH_OK) {
		g_vt.info.fail_stage = VENICE_TOUCH_STAGE_IC_INFO;
		return err;
	}

	if (g_vt.thp_enabled && g_vt.info.frame_addr != 0u) {
		/* Native THP raw capacitive matrix mode: do NOT send 0x90 {0x00} or 0x91 {0x01}! */
		vt_thp_calibrate_bb_speed(cfg);
		uint8_t peek16[16];
		vt_zero(peek16, sizeof(peek16));
		(void)vt_gt9926_read_bulk_mode(cfg, g_vt.info.frame_addr, peek16, sizeof(peek16),
		                               g_vt.thp_bb_mode);
		vt_copy(g_vt.info.sample_hdr, peek16, GT9926_REPORT_HDR_LEN);
		if (cfg->allow_spi_writes && g_vt.info.cmd_addr != 0u &&
		    (g_vt.info.sample_hdr[0] & 0x80u) == 0u) {
			const uint8_t start_raw = 0x81u;
			const uint8_t zero = 0u;
			uint8_t ack = 0u;
			g_vt.raw_cmd_attempted = true;
			g_vt.raw_cmd_rc = vt_brl_send_cmd(cfg, g_vt.info.cmd_addr,
			                                  GT9926_CMD_HTC_TOUCH_RAW, &start_raw, 1u, &ack);
			g_vt.raw_cmd_ack = ack;
			(void)vt_gt9926_write_mode(cfg, g_vt.info.frame_addr, &zero, 1u,
			                           g_vt.thp_bb_mode);
		}
	} else {
		/* goodix_core_9926.ko goodix_htc_enable(0): disable THP raw mode (0x90 {0x00})
		 * then enable coordinate mode (0x91 {coord_val}, default 1). */
		if (cfg->allow_spi_writes && g_vt.info.cmd_addr != 0u) {
			vt_enable_touch_coord_mode(cfg);
		}
		/* Peek initial 8B event header from touch_addr (non-destructive) */
		(void)vt_gt9926_read(cfg, g_vt.info.touch_addr,
		                     g_vt.info.sample_hdr, GT9926_REPORT_HDR_LEN);
	}
	if (g_vt.info.use_bitbang && g_vt.tlmm_va != 0u && cfg->tlmm_phys != 0u) {
		uint32_t irq_cfg_tmp = 0u;
		vt_read_tlmm_pin(cfg, cfg->gpio_int, &irq_cfg_tmp, &g_vt.info.bb_irq_post);
		g_vt.info.bb_irq_post &= 1u;
	}
	g_vt.info.chip_ready = true;
	return VENICE_TOUCH_OK;
}

/* ========================================================================== */
/* Touch Coordinate Bridge (/dev/hakios-touch + MiniIOHIDResource)            */
/* ========================================================================== */

size_t
venice_touch_format_hid_report(const struct gt9926_report_parsed *parsed,
                               uint32_t max_x, uint32_t max_y, uint8_t flip_mask,
                               uint8_t *out, size_t cap)
{
	if (!parsed || !out || cap < VENICE_TOUCH_HID_REPORT_BYTES) {
		return 0u;
	}
	vt_zero(out, VENICE_TOUCH_HID_REPORT_BYTES);
	out[0] = VENICE_TOUCH_HID_REPORT_ID;
	uint8_t cnt = parsed->count <= GT9926_MAX_TOUCHES ? parsed->count : GT9926_MAX_TOUCHES;
	out[1] = cnt;
	for (uint8_t i = 0u; i < cnt; i++) {
		const struct gt9926_contact *c = &parsed->contacts[i];
		uint32_t nx = gt9926_normalize_coord(c->raw_x, max_x,
		                                     (flip_mask & VENICE_TOUCH_FLIP_X) != 0u);
		uint32_t ny = gt9926_normalize_coord(c->raw_y, max_y,
		                                     (flip_mask & VENICE_TOUCH_FLIP_Y) != 0u);
		uint8_t *slot = out + 2u + 5u * (size_t)i;
		slot[0] = (uint8_t)(1u | ((c->id & 0x7fu) << 1));
		slot[1] = (uint8_t)(nx & 0xffu);
		slot[2] = (uint8_t)((nx >> 8) & 0xffu);
		slot[3] = (uint8_t)(ny & 0xffu);
		slot[4] = (uint8_t)((ny >> 8) & 0xffu);
	}
	return VENICE_TOUCH_HID_REPORT_BYTES;
}

static void
vt_ensure_hid_registered(void)
{
	if (!g_vt.cfg.enable_hid_bridge || g_vt.hid_registered) {
		return;
	}
	vt_hid_post(VENICE_HAKIOS_HID_ADD, VENICE_TOUCH_HID_DEVICE_ID,
	            vt_mach_abs_time(), vt_hid_xml_props,
	            (uint32_t)sizeof(vt_hid_xml_props));
	g_vt.hid_registered = true;
	g_vt.stats.hid_adds++;
}

static void
vt_emit_hid_snapshot(const struct gt9926_report_parsed *parsed)
{
	uint8_t hid_rep[VENICE_TOUCH_HID_REPORT_BYTES];

	if (!g_vt.cfg.enable_hid_bridge) {
		return;
	}
	vt_ensure_hid_registered();
	size_t n = venice_touch_format_hid_report(parsed,
	                                          g_vt.info.max_x != 0u ? g_vt.info.max_x : g_vt.cfg.max_x,
	                                          g_vt.info.max_y != 0u ? g_vt.info.max_y : g_vt.cfg.max_y,
	                                          g_vt.cfg.flip_mask,
	                                          hid_rep, sizeof(hid_rep));
	if (n > 0u) {
		uint64_t ev_ts = (g_vt.frame_has_irq_ts && g_vt.frame_ts_abs != 0u) ?
		                 g_vt.frame_ts_abs : vt_mach_abs_time();
		if (g_vt.frame_has_irq_ts && g_vt.frame_ts_abs != 0u) {
			g_vt.irq_ts_aligned_cnt++;
		}
		if (g_vt.last_hid_ts_abs != 0u && ev_ts < g_vt.last_hid_ts_abs) {
			ev_ts = g_vt.last_hid_ts_abs;
		}
		g_vt.last_hid_ts_abs = ev_ts;
		vt_hid_post(VENICE_HAKIOS_HID_REPORT, VENICE_TOUCH_HID_DEVICE_ID,
		            ev_ts, hid_rep, (uint32_t)n);
		g_vt.stats.hid_reports++;
	}
}

/* v52: Matches power_sleep_v4/src/venice_screen_sm.h enum vsm_event */
#define VT_VSM_EVT_TAP_TO_WAKE          3u
#define VT_DTAP_MAX_HOLD_US             300000ull
#define VT_DTAP_MIN_GAP_US              40000ull
#define VT_DTAP_MAX_GAP_US              500000ull
#define VT_DTAP_MAX_DIST                12000u

static uint32_t
vt_u32_abs_diff(uint32_t a, uint32_t b)
{
	return (a >= b) ? (a - b) : (b - a);
}

static inline bool
vt_lp_is_suppressed(void)
{
	if (!g_vt.screen_sm_enabled) {
		return false;
	}
	return g_vt.screen_lp_active || (venice_screen_sm_is_screen_off() != 0);
}

static void
vt_lp_reset_dtap(void)
{
	g_vt.screen_lp_tap_down = false;
	g_vt.screen_lp_tap_down_us = 0u;
	g_vt.screen_lp_tap_down_x = 0u;
	g_vt.screen_lp_tap_down_y = 0u;
	g_vt.screen_lp_last_tap_us = 0u;
	g_vt.screen_lp_last_tap_x = 0u;
	g_vt.screen_lp_last_tap_y = 0u;
}

/* Non-destructive LP suspend/resume: strictly preserves gpi_dma4 cb=16 dual-SID
 * 0x0136 + 0x0123 SMR/S2CR/CB mappings, HID registration, and hardware IRQ state
 * so resume is instant and terminal venice_touch_quiesce() restores everything cleanly. */
int
venice_touch_set_low_power(uint32_t low_power)
{
	if (!g_vt.screen_sm_enabled) {
		return VENICE_TOUCH_OK;
	}
	if (low_power != 0u) {
		if (!g_vt.screen_lp_active) {
			g_vt.screen_lp_active = true;
			g_vt.screen_lp_enter_cnt++;
			__atomic_store_n(&g_vt.screen_lp_pdc_wake_pending, 0u, __ATOMIC_RELEASE);
			vt_lp_reset_dtap();
			venice_touch_release_all(vt_now_us());
		}
	} else {
		if (g_vt.screen_lp_active) {
			g_vt.screen_lp_active = false;
			g_vt.screen_lp_exit_cnt++;
			__atomic_store_n(&g_vt.screen_lp_pdc_wake_pending, 0u, __ATOMIC_RELEASE);
			vt_lp_reset_dtap();
		}
	}
	return VENICE_TOUCH_OK;
}

static void
vt_lp_sync_and_dispatch_wake(uint64_t now_us)
{
	(void)now_us;
	if (!g_vt.screen_sm_enabled) {
		return;
	}
	bool screen_off = (venice_screen_sm_is_screen_off() != 0);
	if (screen_off && !g_vt.screen_lp_active) {
		(void)venice_touch_set_low_power(1u);
	} else if (!screen_off && g_vt.screen_lp_active) {
		(void)venice_touch_set_low_power(0u);
	}
	if (__atomic_exchange_n(&g_vt.screen_lp_pdc_wake_pending, 0u, __ATOMIC_ACQ_REL) != 0u) {
		if (g_vt.screen_lp_active && g_vt.screen_sm_wake_on_tap) {
			g_vt.screen_lp_pdc_wake_cnt++;
			g_vt.screen_lp_wake_cnt++;
			vt_lp_reset_dtap();
			(void)venice_screen_sm_event(VT_VSM_EVT_TAP_TO_WAKE);
			if (venice_screen_sm_is_screen_off() == 0) {
				(void)venice_touch_set_low_power(0u);
			}
		}
	}
}

static void
vt_lp_handle_frame(uint32_t count, uint32_t nx, uint32_t ny, uint64_t now_us)
{
	if (count > 0u) {
		g_vt.screen_lp_suppressed_cnt++;
	}
	if (!g_vt.screen_sm_wake_on_tap) {
		vt_lp_reset_dtap();
		return;
	}
	if (count > 1u) {
		/* Multi-touch cancels any tap candidate (reject palm / pocket touches). */
		vt_lp_reset_dtap();
		return;
	}
	if (count == 1u) {
		if (!g_vt.screen_lp_tap_down) {
			g_vt.screen_lp_tap_down = true;
			g_vt.screen_lp_tap_down_us = now_us;
			g_vt.screen_lp_tap_down_x = nx;
			g_vt.screen_lp_tap_down_y = ny;
		} else {
			uint32_t slide = vt_u32_abs_diff(nx, g_vt.screen_lp_tap_down_x) +
			                 vt_u32_abs_diff(ny, g_vt.screen_lp_tap_down_y);
			if (slide > VT_DTAP_MAX_DIST ||
			    (now_us >= g_vt.screen_lp_tap_down_us &&
			     (now_us - g_vt.screen_lp_tap_down_us) > VT_DTAP_MAX_HOLD_US)) {
				vt_lp_reset_dtap();
			}
		}
		return;
	}
	/* count == 0: finger released */
	if (!g_vt.screen_lp_tap_down) {
		return;
	}
	g_vt.screen_lp_tap_down = false;
	if (now_us < g_vt.screen_lp_tap_down_us ||
	    (now_us - g_vt.screen_lp_tap_down_us) > VT_DTAP_MAX_HOLD_US) {
		g_vt.screen_lp_last_tap_us = 0u;
		return;
	}
	if (g_vt.screen_lp_last_tap_us != 0u &&
	    g_vt.screen_lp_tap_down_us >= g_vt.screen_lp_last_tap_us) {
		uint64_t gap = g_vt.screen_lp_tap_down_us - g_vt.screen_lp_last_tap_us;
		uint32_t dist = vt_u32_abs_diff(g_vt.screen_lp_tap_down_x, g_vt.screen_lp_last_tap_x) +
		                vt_u32_abs_diff(g_vt.screen_lp_tap_down_y, g_vt.screen_lp_last_tap_y);
		if (gap >= VT_DTAP_MIN_GAP_US && gap <= VT_DTAP_MAX_GAP_US && dist <= VT_DTAP_MAX_DIST) {
			vt_lp_reset_dtap();
			g_vt.screen_lp_dtap_cnt++;
			g_vt.screen_lp_wake_cnt++;
			(void)venice_screen_sm_event(VT_VSM_EVT_TAP_TO_WAKE);
			return;
		}
	}
	g_vt.screen_lp_last_tap_us = now_us;
	g_vt.screen_lp_last_tap_x = g_vt.screen_lp_tap_down_x;
	g_vt.screen_lp_last_tap_y = g_vt.screen_lp_tap_down_y;
}

void
venice_touch_release_all(uint64_t now_us)
{
	g_vt.swipe_vx = g_vt.swipe_vy = 0;
	vt_zero(g_vt.v32_pending, sizeof(g_vt.v32_pending));
	g_vt.v32_pending_n = 0u;
	bool any = false;

	for (uint32_t id = 0u; id < GT9926_MAX_TOUCHES; id++) {
		if (g_vt.contacts[id].down) {
			g_vt.contacts[id].down = false;
			g_vt.contacts[id].seen = false;
			g_vt.contacts[id].last_energy = 0;
			g_vt.contacts[id].prev_step_x = 0;
			g_vt.contacts[id].prev_step_y = 0;
			g_vt.contacts[id].prev_dt_us = 0u;
			g_vt.contacts[id].liftoff_freeze_cnt = 0u;
			g_vt.contacts[id].liftoff_seen = false;
			g_vt.stats.active_mask &= ~(1u << id);
			vt_touch_post(VENICE_HAKIOS_TOUCH_UP, id,
			              g_vt.contacts[id].x, g_vt.contacts[id].y);
			g_vt.stats.events_up++;
			g_vt.stats.touch_posts++;
			any = true;
		}
	}
	if (any && g_vt.cfg.enable_hid_bridge) {
		struct gt9926_report_parsed empty;
		vt_zero(&empty, sizeof(empty));
		vt_emit_hid_snapshot(&empty);
	}
	(void)now_us;
}

static bool
vt_parse_berlin_report(const uint8_t *buf, size_t len,
                       struct gt9926_report_parsed *out)
{
	uint8_t raw_n;
	size_t body_len;

	if (!buf || !out || len < GT9926_REPORT_HDR_LEN) {
		return false;
	}
	if (!gt9926_checksum_ok(buf, GT9926_REPORT_HDR_LEN)) {
		g_vt.stats.bad_hdr_cksum++;
		g_vt.stats.drop_reason = VENICE_TOUCH_DROP_HDR_CKSUM;
		return false;
	}
	vt_zero(out, sizeof(*out));
	out->status = buf[0];
	if ((out->status & GT9926_STATUS_TOUCH) == 0u) {
		return true;
	}
	raw_n = (uint8_t)(buf[2] & 0x0fu);
	g_vt.stats.raw_touch_num = raw_n;
	if (raw_n > g_vt.stats.max_raw_touch_num) {
		g_vt.stats.max_raw_touch_num = raw_n;
	}
	if (raw_n > GT9926_MAX_TOUCHES) {
		g_vt.stats.drop_reason = VENICE_TOUCH_DROP_TOO_MANY;
		return false;
	}
	if (raw_n > 0u) {
		body_len = (size_t)raw_n * GT9926_POINT_BYTES + GT9926_CHECKSUM_LEN;
		if (len < GT9926_REPORT_HDR_LEN + body_len ||
		    !gt9926_checksum_ok(buf + GT9926_REPORT_HDR_LEN, body_len)) {
			g_vt.stats.bad_body_cksum++;
			g_vt.stats.drop_reason = VENICE_TOUCH_DROP_BODY_CKSUM;
			return false;
		}
	}
	uint8_t valid = 0u;
	for (uint8_t i = 0u; i < raw_n; i++) {
		const uint8_t *p = buf + GT9926_REPORT_HDR_LEN + (size_t)i * GT9926_POINT_BYTES;
		uint8_t id = (uint8_t)(p[0] >> 4);
		/* goodix_core_9926.ko goodix_parse_finger: rejects only id >= 10 (p[0] >= 0xa0) */
		if (id >= GT9926_MAX_TOUCHES) {
			g_vt.stats.dropped_contacts++;
			g_vt.stats.drop_reason = VENICE_TOUCH_DROP_BAD_ID;
			continue;
		}
		out->contacts[valid].id    = id;
		out->contacts[valid].kind  = (uint8_t)(p[0] & 0x0fu);
		out->contacts[valid].raw_x = gt9926_rd_le16(p + 2u);
		out->contacts[valid].raw_y = gt9926_rd_le16(p + 4u);
		out->contacts[valid].width = gt9926_rd_le16(p + 6u);
		valid++;
	}
	out->count = valid;
	return true;
}

int
venice_touch_ingest_report(const uint8_t *buf, size_t len, uint64_t now_us)
{
	struct gt9926_report_parsed parsed;

	if (!buf || len < GT9926_REPORT_HDR_LEN) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (!vt_parse_berlin_report(buf, len, &parsed)) {
		g_vt.stats.bad_reports++;
		vt_log_raw_packet(buf, len, VENICE_TOUCH_ERR_IO, g_vt.stats.drop_reason);
		return VENICE_TOUCH_ERR_IO;
	}

	if (g_vt.stats.active_mask == 0u) {
		g_vt.v21_track = false;
	}
	g_vt.stats.reports++;
	if ((parsed.status & GT9926_STATUS_REQUEST) != 0u) {
		if ((buf[2] & 0x0fu) == GT9926_REQUEST_RESET || buf[2] == GT9926_REQUEST_RESET) {
			g_vt.stats.reset_requests++;
			venice_touch_release_all(now_us);
		}
		g_vt.stats.non_touch_frames++;
		g_vt.stats.drop_reason = VENICE_TOUCH_DROP_REQUEST;
		vt_log_raw_packet(buf, len, VENICE_TOUCH_OK, g_vt.stats.drop_reason);
		return VENICE_TOUCH_OK;
	}
	if ((parsed.status & GT9926_STATUS_TOUCH) == 0u) {
		g_vt.stats.non_touch_frames++;
		g_vt.stats.drop_reason = VENICE_TOUCH_DROP_NON_TOUCH;
		vt_log_raw_packet(buf, len, VENICE_TOUCH_OK, g_vt.stats.drop_reason);
		return VENICE_TOUCH_OK;
	}
	if (parsed.count == 0u) {
		g_vt.stats.zero_touch_frames++;
		g_vt.stats.drop_reason = VENICE_TOUCH_DROP_ZERO_TOUCH;
	} else if (g_vt.stats.drop_reason != VENICE_TOUCH_DROP_BAD_ID) {
		g_vt.stats.drop_reason = VENICE_TOUCH_DROP_NONE;
		vt_log_raw_packet(buf, len, VENICE_TOUCH_OK, g_vt.stats.drop_reason);
	}

	g_vt.stats.last_believed_us = now_us;
	uint32_t max_x = g_vt.info.max_x != 0u ? g_vt.info.max_x :
	                 (g_vt.cfg.max_x != 0u ? g_vt.cfg.max_x : GT9926_DT_MAX_X);
	uint32_t max_y = g_vt.info.max_y != 0u ? g_vt.info.max_y :
	                 (g_vt.cfg.max_y != 0u ? g_vt.cfg.max_y : GT9926_DT_MAX_Y);
	bool inv_x = (g_vt.cfg.flip_mask & VENICE_TOUCH_FLIP_X) != 0u;
	bool inv_y = (g_vt.cfg.flip_mask & VENICE_TOUCH_FLIP_Y) != 0u;

	if (g_vt.screen_sm_enabled) {
		vt_lp_sync_and_dispatch_wake(now_us);
		if (vt_lp_is_suppressed()) {
			uint32_t dnx = 0u, dny = 0u;
			if (parsed.count > 0u) {
				dnx = gt9926_normalize_coord(parsed.contacts[0].raw_x, max_x, inv_x);
				dny = gt9926_normalize_coord(parsed.contacts[0].raw_y, max_y, inv_y);
			}
			vt_lp_handle_frame(parsed.count, dnx, dny, now_us);
			return VENICE_TOUCH_OK;
		}
	}

	for (uint32_t id = 0u; id < GT9926_MAX_TOUCHES; id++) {
		g_vt.contacts[id].seen = false;
	}
	for (uint8_t i = 0u; i < parsed.count; i++) {
		const struct gt9926_contact *c = &parsed.contacts[i];
		uint32_t id = c->id;
		uint32_t nx = gt9926_normalize_coord(c->raw_x, max_x, inv_x);
		uint32_t ny = gt9926_normalize_coord(c->raw_y, max_y, inv_y);

		if (id >= GT9926_MAX_TOUCHES) {
			continue;
		}
		g_vt.contacts[id].seen = true;
		if (!g_vt.contacts[id].down) {
			vt_touch_post(VENICE_HAKIOS_TOUCH_DOWN, id, nx, ny);
			vt_log_pt_transition("DOWN", id, c->raw_x, c->raw_y, nx, ny, parsed.count);
			g_vt.stats.events_down++;
			g_vt.stats.touch_posts++;
		} else if (g_vt.contacts[id].x != nx || g_vt.contacts[id].y != ny) {
			vt_touch_post(VENICE_HAKIOS_TOUCH_MOVE, id, nx, ny);
			vt_log_pt_transition("MOVE", id, c->raw_x, c->raw_y, nx, ny, parsed.count);
			g_vt.stats.events_move++;
			g_vt.stats.touch_posts++;
		}
		g_vt.contacts[id].down = true;
		g_vt.contacts[id].x = nx;
		g_vt.contacts[id].y = ny;
		g_vt.stats.active_mask |= (1u << id);
	}
	for (uint32_t id = 0u; id < GT9926_MAX_TOUCHES; id++) {
		if (g_vt.contacts[id].down && !g_vt.contacts[id].seen) {
			g_vt.contacts[id].down = false;
			g_vt.stats.active_mask &= ~(1u << id);
			vt_touch_post(VENICE_HAKIOS_TOUCH_UP, id,
			              g_vt.contacts[id].x, g_vt.contacts[id].y);
			vt_log_pt_transition("UP", id, 0u, 0u,
			                     g_vt.contacts[id].x, g_vt.contacts[id].y, parsed.count);
			g_vt.stats.events_up++;
			g_vt.stats.touch_posts++;
		}
	}
	vt_emit_hid_snapshot(&parsed);
	return VENICE_TOUCH_OK;
}

/* ========================================================================== */
/* Public Probe / Poll / Quiesce API                                          */
/* ========================================================================== */

static int
vt_finish_probe(int err, uint32_t stage, bool keep_vote, struct venice_touch_probe_info *out)
{
	if (!keep_vote) {
		if (g_vt.initialized && g_vt.cfg.mode == VENICE_TOUCH_MODE_ACTIVE) {
		vt_health_audit_and_recover(vt_now_us(), false);
	}
	/* v35: unconditionally quiesce GPII0 channels & restore SMMU SMR/S2CR + TLMM/GENI
	 * before returning control to ABL/Android gpi.ko + goodix_core_9926.ko. */
	vt_gpi_stream_teardown(&g_vt.cfg, false);
	vt_probe_id_restore(&g_vt.cfg);
		vt_gcc_vote_restore();
	}
	g_vt.info.fail_stage = stage;
	g_vt.info.last_err = err;
	if (out) {
		*out = g_vt.info;
	}
	return err;
}

int
venice_touch_probe(const struct venice_touch_config *cfg, struct venice_touch_probe_info *out)
{
	int err = VENICE_TOUCH_OK;

	if (!cfg) {
		return VENICE_TOUCH_ERR_INVAL;
	}
	if (g_vt.initialized && g_vt.cfg.mode == VENICE_TOUCH_MODE_ACTIVE) {
		vt_health_audit_and_recover(vt_now_us(), false);
	}
	/* v35: unconditionally quiesce GPII0 channels & restore SMMU SMR/S2CR + TLMM/GENI
	 * before returning control to ABL/Android gpi.ko + goodix_core_9926.ko. */
	vt_gpi_stream_teardown(&g_vt.cfg, false);
	vt_probe_id_restore(&g_vt.cfg);
	vt_gcc_vote_restore();
	vt_zero(&g_vt.info, sizeof(g_vt.info));
	vt_zero(&g_vt.stats, sizeof(g_vt.stats));
	vt_zero(g_vt.contacts, sizeof(g_vt.contacts));
	vt_zero(&g_vt.id_save, sizeof(g_vt.id_save));
	g_vt.raw_cmd_attempted = false;
	g_vt.raw_cmd_rc = 0;
	g_vt.raw_cmd_ack = 0u;
	g_vt.empty_int_attempted = false;
	g_vt.empty_int_rc = 0;
	g_vt.empty_int_ack = 0u;
	g_vt.recoveries = 0u;
	g_vt.last_recover_us = 0u;
	g_vt.alive_logs = 0u;
	g_vt.pt_logs = 0u;
	g_vt.raw_logs = 0u;
	g_vt.ic_drv_num = 0u;
	g_vt.ic_sen_num = 0u;
	g_vt.ic_frame_head_len = 0u;
	g_vt.ic_mutual_diff_addr = 0u;
	g_vt.ic_mutual_ref_addr = 0u;
	g_vt.ic_self_raw_addr = 0u;
	g_vt.ic_self_diff_addr = 0u;
	g_vt.thp_bb_delay_us = 5u;
	g_vt.thp_bb_mode = 5u;
	g_vt.thp_bb_fast_ok = false;
	g_vt.thp_active_src = 0u;
	g_vt.thp_mat_off = 0u;
	g_vt.thp_expected_flen = 0u;
	g_vt.thp_loc_done = false;
	g_vt.thp_torn_drops = 0u;
	g_vt.thp_single_cell_drops = 0u;
	g_vt.thp_row_tear_drops = 0u;
	g_vt.thp_recal_count = 0u;
	g_vt.thp_hdr_retries = 0u;
	g_vt.thp_stuck_frames = 0u;
	g_vt.v21_full = g_vt.v21_roi = g_vt.v21_expand = 0u;
	g_vt.v21_checked = g_vt.v21_rejected = g_vt.v21_stale = 0u;
	g_vt.v21_roi_us = g_vt.v21_full_us = 0u;
	g_vt.v21_track = false;
	g_vt.v21_run = 0u;
	g_vt.swipe_vx = g_vt.swipe_vy = 0;
	g_vt.swipe_continued = g_vt.swipe_split = 0u;
	g_vt.scan_parity = g_vt.scan_bytes = g_vt.sparse_n = g_vt.sparse_us = 0u;
	g_vt.scan_n = g_vt.scan_us = g_vt.scan_bus = g_vt.scan_roi_n = g_vt.scan_roi_us = 0u;
	g_vt.v22_budget = g_vt.v22_pass = g_vt.v22_weak = g_vt.v22_strong = g_vt.v22_quiet = 0u;
	g_vt.v22_hold = false;
	vt_zero(g_vt.v32_pending, sizeof(g_vt.v32_pending));
	g_vt.v32_pending_n = 0u;
	g_vt.v32_debounce_drops = 0u;
	g_vt.v32_seq_tears = 0u;
	g_vt.v37_seq_retries = 0u;
	g_vt.v37_rereads_skipped = 0u;
	g_vt.v39_scan_row_mask = 0xffffu;
	g_vt.v33_mad_nf = 12;
	g_vt.v33_th_up = 85;
	g_vt.v33_th_dn = 48;
	g_vt.v33_ck_hdr_ok = g_vt.v33_ck_hdr_tot = 0u;
	g_vt.v33_ck_body_ok = g_vt.v33_ck_body_tot = 0u;
	g_vt.v33_last_seq_torn = false;
	vt_zero(&g_vt.v33_drops, sizeof(g_vt.v33_drops));
	g_vt.gpi_dma_ck_retries = 0u;
	g_vt.gpi_dma_ck_retry_ok = 0u;
	g_vt.gpi_dma_ck_both_bad = 0u;
	g_vt.gpi_dma_seq_mismatch = 0u;
	g_vt.gpi_dma_xfer_max_us = 0u;
	g_vt.gpi_dma_bad_logs = 0u;
	g_vt.v47_jitter_suppressed = 0u;
	g_vt.v47_palm_drops = 0u;
	g_vt.v47_edge_deb_drops = 0u;
	g_vt.v47_fast_birth_blocked = 0u;
	vt_zero(g_vt.v33_base_q8, sizeof(g_vt.v33_base_q8));
	vt_zero(g_vt.v33_labels, sizeof(g_vt.v33_labels));
	vt_zero(g_vt.v33_euro_x, sizeof(g_vt.v33_euro_x));
	vt_zero(g_vt.v33_euro_y, sizeof(g_vt.v33_euro_y));
	vt_zero(g_vt.v33_euro_ts, sizeof(g_vt.v33_euro_ts));
	vt_zero(g_vt.follow_x, sizeof(g_vt.follow_x));
	vt_zero(g_vt.follow_y, sizeof(g_vt.follow_y));
	g_vt.thp_mdiff_mid_logged = false;
	g_vt.thp_mdiff_touch_logged = false;
	g_vt.thp_last_seq = 0u;
	g_vt.thp_has_seq = false;
	g_vt.thp_auto_pol = 0u;
	g_vt.thp_frames_ok = 0u;
	g_vt.thp_frames_bad_hdr = 0u;
	g_vt.thp_frames_bad_cksum = 0u;
	g_vt.thp_stalls = 0u;
	g_vt.thp_kicks = 0u;
	g_vt.thp_cal_frames = 0u;
	g_vt.thp_cal_done = false;
	g_vt.thp_noise_floor = 12;
	g_vt.thp_cal_max_delta = 0;
	g_vt.thp_last_read_us = 0u;
	g_vt.thp_logs = 0u;
	g_vt.thp_touch_logs = 0u;
	g_vt.thp_ck_logs = 0u;
	g_vt.thp_hdr_logged = false;
	g_vt.cfg = *cfg;
	g_vt.leaving = false;
	g_vt.poll_thread_started = false;
	g_vt.poll_thread_exited = false;
	g_vt.info.mode = cfg->mode;
	g_vt.info.poll_ms = cfg->poll_ms;
	g_vt.info.se_phys = cfg->se_phys;
	g_vt.info.max_x = cfg->max_x != 0u ? cfg->max_x : GT9926_DT_MAX_X;
	g_vt.info.max_y = cfg->max_y != 0u ? cfg->max_y : GT9926_DT_MAX_Y;
	g_vt.info.smmu_136_idx = -1;
	g_vt.info.smmu_123_idx = -1;

	if (cfg->mode == VENICE_TOUCH_MODE_DISABLED) {
		g_vt.initialized = false;
		return vt_finish_probe(VENICE_TOUCH_OK, VENICE_TOUCH_STAGE_OK, false, out);
	}

	err = vt_probe_tlmm_ro(cfg);
	if (err != VENICE_TOUCH_OK) {
		return vt_finish_probe(err, VENICE_TOUCH_STAGE_TLMM, false, out);
	}

	vt_probe_spmi_pmh0101_rails_ro(cfg);
	vt_probe_rpmh_audit_ro(cfg);

	if (cfg->rpmh_audit && !cfg->gpi_probe && !cfg->qup_mmio_armed) {
		vt_probe_gpi_and_smmu_ro(cfg);
	}

	err = vt_probe_gcc_ro(cfg);
	if (err != VENICE_TOUCH_OK) {
		return vt_finish_probe(err, VENICE_TOUCH_STAGE_CLOCK, false, out);
	}

	if (cfg->mode == VENICE_TOUCH_MODE_TLMM_ONLY) {
		g_vt.initialized = true;
		return vt_finish_probe(VENICE_TOUCH_OK, VENICE_TOUCH_STAGE_OK, false, out);
	}

	if (cfg->vote_gcc && cfg->qup_mmio_armed && (!g_vt.info.clock_checked || !g_vt.info.clock_on)) {
		err = vt_gcc_vote_enable(cfg);
		if (err != VENICE_TOUCH_OK) {
			return vt_finish_probe(err, VENICE_TOUCH_STAGE_CLOCK, false, out);
		}
	}

	if (cfg->require_clock_on && (!g_vt.info.clock_checked || !g_vt.info.clock_on)) {
		return vt_finish_probe(VENICE_TOUCH_ERR_NODEV, VENICE_TOUCH_STAGE_CLOCK, false, out);
	}

	err = vt_probe_qup_ro(cfg);
	if (err != VENICE_TOUCH_OK) {
		uint32_t st = (err == VENICE_TOUCH_ERR_ACCES) ?
		    VENICE_TOUCH_STAGE_GATING : VENICE_TOUCH_STAGE_QUP_RO;
		return vt_finish_probe(err, st, false, out);
	}

	if (cfg->probe_id_mode != 0u) {
		err = vt_run_probe_id_sequence(cfg);
		if (err != VENICE_TOUCH_OK) {
			return vt_finish_probe(err, VENICE_TOUCH_STAGE_CHIP_ID, false, out);
		}
		g_vt.initialized = true;
		return vt_finish_probe(VENICE_TOUCH_OK, VENICE_TOUCH_STAGE_OK, false, out);
	}

	if (cfg->mode == VENICE_TOUCH_MODE_QUP_RO) {
		g_vt.initialized = true;
		return vt_finish_probe(VENICE_TOUCH_OK, VENICE_TOUCH_STAGE_OK, false, out);
	}

	if (cfg->mode == VENICE_TOUCH_MODE_ACTIVE) {
		err = vt_power_and_reset_gt9926(cfg);
		if (err != VENICE_TOUCH_OK) {
			return vt_finish_probe(err, VENICE_TOUCH_STAGE_CHIP_ID, false, out);
		}
		if (g_vt.info.use_bitbang) {
			vt_bitbang_cs_loopback_and_snap(cfg);
		} else {
			vt_tlmm_apply_spi_apps_func1(cfg);
			err = vt_geni_spi_init(cfg);
			if (err != VENICE_TOUCH_OK) {
				return vt_finish_probe(err, VENICE_TOUCH_STAGE_QUP_INIT, false, out);
			}
		}
		vt_snapshot_post_power_tlmm(cfg);
	} else {
		err = vt_geni_spi_init(cfg);
		if (err != VENICE_TOUCH_OK) {
			return vt_finish_probe(err, VENICE_TOUCH_STAGE_QUP_INIT, false, out);
		}
	}

	err = vt_probe_gt9926_id_and_info(cfg);
	if (err != VENICE_TOUCH_OK) {
		return vt_finish_probe(err, g_vt.info.fail_stage, false, out);
	}

	if (cfg->mode == VENICE_TOUCH_MODE_ID_PROBE) {
		g_vt.initialized = true;
		return vt_finish_probe(VENICE_TOUCH_OK, VENICE_TOUCH_STAGE_OK, false, out);
	}

	if (cfg->mode == VENICE_TOUCH_MODE_ACTIVE && cfg->enable_hid_bridge) {
		vt_ensure_hid_registered();
	}

	g_vt.initialized = true;
	return vt_finish_probe(VENICE_TOUCH_OK, VENICE_TOUCH_STAGE_OK, true, out);
}

/* ========================================================================== */
/* Stage D3b-v15: GT9926N THP Raw Capacitive Matrix Reader & Tracker          */
/* (pure integer arithmetic; zero FP/SIMD, zero dc zva, -mstrict-align safe)  */
/* ========================================================================== */

static void
vt_thp_get_geometry(uint32_t *out_drv, uint32_t *out_sen, uint32_t *out_fhdr_len)
{
	uint32_t drv = g_vt.ic_drv_num;
	uint32_t sen = g_vt.ic_sen_num;
	uint32_t fhdr = g_vt.ic_frame_head_len;

	if (drv < 2u || drv > GT9926_THP_MAX_DRV ||
	    sen < 2u || sen > GT9926_THP_MAX_SEN ||
	    drv * sen > GT9926_THP_MAX_CELLS) {
		drv = GT9926_THP_DEFAULT_DRV;
		sen = GT9926_THP_DEFAULT_SEN;
	}
	if (fhdr < 8u || fhdr > 32u) {
		fhdr = GT9926_THP_DEFAULT_HEAD_LEN;
	}
	*out_drv = drv;
	*out_sen = sen;
	*out_fhdr_len = fhdr;
}

static bool
vt_thp_u16_checksum_ok(const uint8_t *buf, size_t len)
{
	if (!buf || len < 6u || (len & 1u) != 0u) {
		return false;
	}
	uint32_t sum = 0u;
	for (size_t i = 0u; i + 2u <= len - 4u; i += 2u) {
		sum += (uint32_t)gt9926_rd_le16(buf + i);
	}
	return sum == vt_rd_le32(buf + len - 4u);
}

static uint8_t
vt_thp_effective_flip_mask(void)
{
	uint8_t fm = g_vt.cfg.flip_mask;
	if (g_vt.thp_flip_x_set) {
		if (g_vt.thp_flip_x != 0u) fm |= VENICE_TOUCH_FLIP_X;
		else fm &= (uint8_t)~VENICE_TOUCH_FLIP_X;
	}
	if (g_vt.thp_flip_y_set) {
		if (g_vt.thp_flip_y != 0u) fm |= VENICE_TOUCH_FLIP_Y;
		else fm &= (uint8_t)~VENICE_TOUCH_FLIP_Y;
	}
	return fm;
}

static bool
vt_thp_read_samples_8(uint32_t addr, int16_t out[8])
{
	uint8_t raw[16];
	vt_zero(out, sizeof(int16_t) * 8u);
	if (addr == 0u) {
		return false;
	}
	vt_zero(raw, sizeof(raw));
	if (vt_gt9926_read_bulk_mode(&g_vt.cfg, addr, raw, sizeof(raw), g_vt.thp_bb_mode) != VENICE_TOUCH_OK) {
		return false;
	}
	for (uint32_t i = 0u; i < 8u; i++) {
		out[i] = (int16_t)gt9926_rd_le16(raw + i * 2u);
	}
	return true;
}

static bool
vt_thp_locate_matrix(uint16_t flen, uint32_t fhdr_len, uint32_t cells,
                     const int16_t mraw[8], bool mraw_valid, uint16_t *out_off)
{
	uint32_t mat_bytes = cells * 2u;
	if ((uint32_t)flen < fhdr_len + mat_bytes + 4u) {
		return false;
	}
	uint32_t end_off = (uint32_t)flen - mat_bytes - 4u;
	uint32_t start_off = (fhdr_len & ~1u);
	if (start_off < 16u) start_off = 16u;

	if (mraw_valid) {
		bool     have_edge = false;
		uint32_t edge_hits = 0u;
		uint64_t edge_err  = UINT64_MAX;
		uint16_t edge_off  = 0u;
		uint32_t any_hits  = 0u;
		uint64_t any_err   = UINT64_MAX;
		uint16_t any_off   = 0u;
		for (uint32_t off = start_off; off <= end_off; off += 2u) {
			uint32_t hits = 0u;
			uint64_t err = 0u;
			for (uint32_t i = 0u; i < 8u; i++) {
				int32_t v = (int32_t)(int16_t)gt9926_rd_le16(g_vt.thp_frame_buf + off + i * 2u);
				int32_t d = v - (int32_t)mraw[i];
				if (d < 0) d = -d;
				if (d <= 400) hits++;
				err += (uint64_t)(uint32_t)d;
			}
			if (hits < 6u) {
				continue;
			}
			bool is_edge = false;
			if (off < start_off + 4u) {
				is_edge = true;
			} else {
				int32_t prev1 = (int32_t)(int16_t)gt9926_rd_le16(g_vt.thp_frame_buf + off - 2u);
				int32_t prev2 = (int32_t)(int16_t)gt9926_rd_le16(g_vt.thp_frame_buf + off - 4u);
				int32_t d1 = prev1 - (int32_t)mraw[0]; if (d1 < 0) d1 = -d1;
				int32_t d2 = prev2 - (int32_t)mraw[0]; if (d2 < 0) d2 = -d2;
				if (d1 > 1500 || d2 > 1500) {
					is_edge = true;
				}
			}
			if (is_edge && (!have_edge || hits > edge_hits || (hits == edge_hits && err < edge_err))) {
				have_edge = true;
				edge_hits = hits;
				edge_err = err;
				edge_off = (uint16_t)off;
			}
			if (hits > any_hits || (hits == any_hits && err < any_err)) {
				any_hits = hits;
				any_err = err;
				any_off = (uint16_t)off;
			}
		}
		if (have_edge) {
			*out_off = edge_off;
			return true;
		}
		if (any_hits >= 6u) {
			*out_off = any_off;
			return true;
		}
	}

	for (uint32_t off = start_off; off <= end_off; off += 2u) {
		int32_t mn = 32767;
		int32_t mx = -32768;
		bool ok = true;
		for (uint32_t s = 0u; s < 16u; s++) {
			uint32_t ci = (s * (cells - 1u)) / 15u;
			int32_t v = (int32_t)(int16_t)gt9926_rd_le16(g_vt.thp_frame_buf + off + ci * 2u);
			if (v < 1500 || v > 28000) {
				ok = false;
				break;
			}
			if (v < mn) mn = v;
			if (v > mx) mx = v;
		}
		if (ok && (mx - mn) < 6000) {
			*out_off = (uint16_t)off;
			return true;
		}
	}
	return false;
}

static void
vt_thp_log_and_select_src(uint16_t flen, uint32_t fhdr_len, uint32_t cells,
                          bool hdr_ok, bool ck_ok)
{
	if (g_vt.thp_hdr_logged) {
		return;
	}
	g_vt.thp_hdr_logged = true;

	int16_t mraw[8], mdiff[8], sraw[8], sdiff[8];
	bool mraw_ok = vt_thp_read_samples_8(g_vt.info.mutual_addr, mraw);
	(void)vt_thp_read_samples_8(g_vt.ic_mutual_diff_addr, mdiff);
	(void)vt_thp_read_samples_8(g_vt.ic_self_raw_addr, sraw);
	(void)vt_thp_read_samples_8(g_vt.ic_self_diff_addr, sdiff);

	char line[384];
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-THP-MAP: mraw=%d,%d,%d,%d mdiff=%d,%d,%d,%d sraw=%d,%d,%d,%d sdiff=%d,%d,%d,%d\n",
	         (int)mraw[0], (int)mraw[1], (int)mraw[2], (int)mraw[3],
	         (int)mdiff[0], (int)mdiff[1], (int)mdiff[2], (int)mdiff[3],
	         (int)sraw[0], (int)sraw[1], (int)sraw[2], (int)sraw[3],
	         (int)sdiff[0], (int)sdiff[1], (int)sdiff[2], (int)sdiff[3]);
	vt_log_str(line);

	bool mraw_valid = mraw_ok && mraw[0] > 500 && mraw[0] < 30000;
	uint16_t found_off = 0u;
	bool found = vt_thp_locate_matrix(flen, fhdr_len, cells, mraw, mraw_valid, &found_off);

	uint8_t src = 1u;
	uint16_t off = (uint16_t)(fhdr_len + GT9926_THP_SUB_HDR_LEN);
	if (g_vt.thp_off_set) {
		src = 1u;
		uint32_t max_off = ((uint32_t)flen > cells * 2u) ? ((uint32_t)flen - cells * 2u) : 0u;
		off = g_vt.thp_off_override <= max_off ? g_vt.thp_off_override : (uint16_t)max_off;
	} else if (g_vt.thp_src_override != 0u) {
		src = g_vt.thp_src_override;
		if (src == 1u) {
			if (g_vt.ic_has_exact_mat_off && (uint32_t)g_vt.ic_exact_mat_off + cells * 2u <= (uint32_t)flen) {
				off = g_vt.ic_exact_mat_off;
			} else if (found) {
				off = found_off;
			}
		}
		if (src == 3u) off = 0u;
	} else {
		/* D3b-v20: prefer GT9926N hardware-DSP mutual_diff (0x110dc, 85:1 SNR,
		 * base=0 exact, zero OLED drift or Frame-1 offset-locate needed).
		 * Fall back to exact ic_info offset or located raw matrix if ic_mutual_diff_addr == 0. */
		if (g_vt.ic_mutual_diff_addr != 0u) {
			src = 3u;
			off = 0u;
		} else if (g_vt.ic_has_exact_mat_off && (uint32_t)g_vt.ic_exact_mat_off + cells * 2u <= (uint32_t)flen) {
			src = 1u;
			off = g_vt.ic_exact_mat_off;
		} else if (found) {
			src = 1u;
			off = found_off;
		} else if (mraw_valid) {
			src = 2u;
		} else {
			src = 1u;
		}
	}
	g_vt.thp_active_src = src;
	g_vt.thp_mat_off = off;
	g_vt.thp_expected_flen = flen;
	g_vt.thp_loc_done = true;

	/* Fix THP-LOC mat0..3 log bug: dump actual selected source instead of 0x10400 header. */
	int16_t mat_s[4] = { 0, 0, 0, 0 };
	if (src == 3u && g_vt.ic_mutual_diff_addr != 0u) {
		for (uint32_t i = 0u; i < 4u; i++) mat_s[i] = mdiff[i];
	} else if (src == 2u && g_vt.info.mutual_addr != 0u) {
		for (uint32_t i = 0u; i < 4u; i++) mat_s[i] = mraw[i];
	} else if ((uint32_t)off + 8u <= (uint32_t)flen) {
		for (uint32_t i = 0u; i < 4u; i++) {
			mat_s[i] = (int16_t)gt9926_rd_le16(g_vt.thp_frame_buf + off + i * 2u);
		}
	}
	char hex[72];
	int pos = 0;
	for (uint32_t i = 16u; i < 48u && i < (uint32_t)flen && pos < (int)sizeof(hex) - 3; i++) {
		pos += snprintf(hex + pos, sizeof(hex) - (size_t)pos, "%02x", g_vt.thp_frame_buf[i]);
	}
	hex[pos] = '\0';
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-THP-LOC: flen=%u hok=%u ck=%u us=%u found=%u off=%u src=%u bb_mode=%u mat0..3=%d,%d,%d,%d b16..47=%s\n",
	         (unsigned int)flen, hdr_ok ? 1u : 0u, ck_ok ? 1u : 0u, g_vt.thp_last_read_us,
	         found ? 1u : 0u, (unsigned int)off, (unsigned int)src,
	         (unsigned int)g_vt.thp_bb_mode,
	         (int)mat_s[0], (int)mat_s[1], (int)mat_s[2], (int)mat_s[3], hex);
	vt_log_str(line);
}

static uint32_t
vt_thp_manhattan(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
	uint32_t dx = x0 > x1 ? (x0 - x1) : (x1 - x0);
	uint32_t dy = y0 > y1 ? (y0 - y1) : (y1 - y0);
	return dx + dy;
}

static void
vt_thp_trigger_recal(uint64_t now_us)
{
	g_vt.thp_cal_done = false;
	g_vt.thp_cal_frames = 0u;
	g_vt.thp_cal_max_delta = 0;
	g_vt.thp_stuck_frames = 0u;
	g_vt.thp_recal_count++;
	venice_touch_release_all(now_us);
}

/* Detect single-byte high-byte flip tear signature on signed 16-bit mutual_diff:
 * quiet value near 0 whose high byte flipped by +/-1 (low byte within +/-20 of 0). */
static bool
vt_is_hi_byte_tear_val(int32_t val)
{
	int32_t dpos = val - 256;
	int32_t dneg = val + 256;
	if (dpos < 0) dpos = -dpos;
	if (dneg < 0) dneg = -dneg;
	return dpos < 20 || dneg < 20;
}

/* A torn signed word can look like +255 in a near-zero differential map.
 * R635/R838 edge peaks read back close to zero. Re-sample only its
 * small neighbourhood, without waiting a whole frame to validate a tap. */
static bool
vt_confirm_peak(uint32_t row, uint32_t col, uint32_t drv, uint32_t sen,
                uint8_t pol, int32_t threshold, bool suspect)
{
	/* Allow two cells of movement while a full transfer completes. Keep
	 * the narrower check for the 224..270 signed-byte tear band. */
	uint32_t span = suspect ? 1u : 2u;
	uint32_t lo = col >= span ? col - span : 0u;
	uint32_t hi = col + span < sen ? col + span : sen - 1u;
	uint32_t previous = 0u, previous_strong = 0u;
	bool brand_new = (g_vt.stats.active_mask == 0u);
	/* R630/R635/R838 show edge ghosts and repeated +255 noise. Before starting
	 * a contact, never treat +/-224..270 tear-band values as strong evidence
	 * without a non-tear neighbor >= threshold*3/5. */
	bool edge = suspect && !g_vt.no_sparse && brand_new &&
	            (row == 0u || col == 0u || row + 1u == drv || col + 1u == sen);
	bool connected = false, shoulder = false, has_non_tear_strong = !brand_new;
	g_vt.v21_checked++;
	for (uint32_t r = row >= span ? row - span : 0u; r < drv && r <= row + span; r++) {
		uint8_t data[10];
		uint32_t addr = g_vt.ic_mutual_diff_addr + 2u * (r * sen + lo);
		if (vt_gt9926_read_bulk_mode(&g_vt.cfg, addr, data, 2u * (hi - lo + 1u),
		                             g_vt.thp_bb_mode) != VENICE_TOUCH_OK) {
			g_vt.stats.spi_errors++;
			return false;
		}
		uint32_t hit = 0u, strong = 0u;
		for (uint32_t i = 0u; i <= hi - lo; i++) {
			int32_t val = (int16_t)gt9926_rd_le16(data + 2u * i);
			if (pol == 2u) val = -val;
			if (val > 6000) continue;
			bool in_tear = (val >= 224 && val <= 270) || (val <= -224 && val >= -270);
			if (val >= threshold / 3) {
				hit |= 1u << i;
				if (!in_tear) shoulder = true;
			}
			if (val >= threshold * 3 / 5) {
				if (!brand_new || !in_tear) {
					strong |= 1u << i;
					has_non_tear_strong = true;
				}
			}
		}
		/* Insist on connected evidence: not two unrelated corner spikes. */
		if (((previous_strong | (previous_strong << 1) | (previous_strong >> 1)) & hit) ||
		    ((previous | (previous << 1) | (previous >> 1)) & strong)) connected = true;
		if (connected && has_non_tear_strong && (!edge || shoulder)) return true;
		previous = hit;
		previous_strong = strong;
	}
	return false;
}

/* An active vertical swipe needs seven contiguous drive lines (490 bytes).
 * Always scan all 16 lines on acquisition, at least every third sample,
 * when the contact leaves the window or fades, and for multitouch. Never
 * pass stale rows or synthetic empty data to the tracker on missing contact. */
static int
vt_read_differential(uint32_t addr, uint32_t drv, uint32_t sen, bool *partial)
{
	uint8_t *buf = g_vt.thp_frame_buf;
	uint32_t size = 2u * drv * sen;
	*partial = false;
	if (g_vt.gpi_dma_active || g_vt.v55_full_scan || !g_vt.v21_track ||
	    !g_vt.stats.active_mask || g_vt.v21_run >= 2u ||
	    g_vt.v21_no_roi || drv != 16u || sen != 35u || g_vt.thp_layout != 0u ||
	    !g_vt.info.use_bitbang || g_vt.thp_bb_mode != 0u) {
		g_vt.v21_run = 0u;
		return vt_gt9926_read_bulk_mode(&g_vt.cfg, addr, buf, size, g_vt.thp_bb_mode);
	}
	uint32_t start = g_vt.v21_row > 3u ? g_vt.v21_row - 3u : 0u;
	if (start > drv - 7u) start = drv - 7u;
	uint32_t offset = start * 2u * sen, count = 7u * 2u * sen;
	vt_zero(buf, size);
	int err = vt_gt9926_read_bulk_mode(&g_vt.cfg, addr + offset, buf + offset, count, 0u);
	if (err != VENICE_TOUCH_OK) return err;
	bool edge = false, found = false;
	int32_t threshold = g_vt.thp_thresh_override ? g_vt.thp_thresh_override : GT9926_THP_MDIFF_THRESH;
	if (threshold < 40) threshold = 40;
	if (threshold > 2000) threshold = 2000;
	threshold = threshold * 6 / 10; /* Same active threshold as the full scan. */
	for (uint32_t i = 0u; i < 7u * sen; i++) {
		int32_t v = (int16_t)gt9926_rd_le16(buf + offset + i * 2u);
		if (g_vt.thp_pol_override == 2u) v = -v;
		if (v < threshold) continue;
		if ((i < sen && start) || (i >= 6u * sen && offset + count < size)) {
			edge = true;
		} else {
			/* One isolated 0xff byte must not prevent expansion. */
			for (uint32_t j = i >= sen ? i - sen : i + sen; j < 7u * sen; j += 2u * sen) {
				for (int dc = -1; dc <= 1; dc++) {
					int32_t c = (int32_t)(j % sen) + dc;
					if (c < 0 || c >= (int32_t)sen) continue;
					uint32_t index = j - (j % sen) + (uint32_t)c;
					int32_t nb = (int16_t)gt9926_rd_le16(buf + offset + index * 2u);
					if (g_vt.thp_pol_override == 2u) nb = -nb;
					if (nb >= threshold / 3) found = true;
				}
			}
		}
	}
	if (found && !edge) {
		g_vt.v21_run++;
		*partial = true;
		return VENICE_TOUCH_OK;
	}
	g_vt.v21_run = 0u;
	g_vt.v21_expand++;
	if (offset) {
		err = vt_gt9926_read_bulk_mode(&g_vt.cfg, addr, buf, offset, 0u);
		if (err != VENICE_TOUCH_OK) return err;
	}
	uint32_t end = offset + count;
	return end < size ? vt_gt9926_read_bulk_mode(&g_vt.cfg, addr + end, buf + end, size - end, 0u)
	                  : VENICE_TOUCH_OK;
}

#include "sparse_scan.h"
#include "continuity.h"

static void
vt_thp_process_matrix(const uint8_t *mat, uint32_t drv, uint32_t sen,
                      uint8_t seq, uint16_t flen, bool ck_ok, uint64_t now_us)
{
	uint32_t cells = drv * sen;
	int32_t min_v = 32767;
	int32_t max_v = -32768;
	int32_t max_pos = 0;
	int32_t max_neg = 0;
	uint32_t pos_r = 0u, pos_c = 0u;
	uint32_t neg_r = 0u, neg_c = 0u;

	g_vt.thp_cal_frames++;
	bool is_mdiff = (g_vt.thp_active_src == 3u && g_vt.ic_mutual_diff_addr != 0u);
	if (is_mdiff) {
		/* Hardware-DSP mutual_diff (0x110dc): zero baseline exact, no software cal needed. */
		g_vt.thp_cal_done = true;
		g_vt.thp_noise_floor = 12;
	}
	if (!g_vt.thp_cal_done) {
		int32_t cal_row_tmp[GT9926_THP_MAX_SEN];
		for (uint32_t r = 0u; r < drv; r++) {
			for (uint32_t c = 0u; c < sen; c++) {
				uint32_t idx = r * sen + c;
				uint32_t src_i = (g_vt.thp_layout == 1u) ? (c * drv + r) : idx;
				int32_t val = (int32_t)(int16_t)gt9926_rd_le16(mat + src_i * 2u);
				if (val < min_v) min_v = val;
				if (val > max_v) max_v = val;
				int32_t val_q4 = val * 16;
				if (g_vt.thp_cal_frames == 1u) {
					g_vt.thp_base_q4[idx] = val_q4;
				} else {
					int32_t diff_q4 = val_q4 - g_vt.thp_base_q4[idx];
					g_vt.thp_base_q4[idx] += diff_q4 / 4;
				}
				if (g_vt.thp_cal_frames >= 5u) {
					int32_t base_v = g_vt.thp_base_q4[idx] / 16;
					g_vt.thp_delta_buf[idx] = val - base_v;
				}
			}
			if (g_vt.thp_cal_frames >= 5u) {
				for (uint32_t c = 0u; c < sen; c++) {
					int32_t v = g_vt.thp_delta_buf[r * sen + c];
					uint32_t j = c;
					while (j > 0u && cal_row_tmp[j - 1u] > v) {
						cal_row_tmp[j] = cal_row_tmp[j - 1u];
						j--;
					}
					cal_row_tmp[j] = v;
				}
				int32_t med = (sen > 0u) ? cal_row_tmp[sen / 2u] : 0;
				for (uint32_t c = 0u; c < sen; c++) {
					int32_t d = g_vt.thp_delta_buf[r * sen + c] - med;
					int32_t ad = d < 0 ? -d : d;
					if (ad > g_vt.thp_cal_max_delta) {
						g_vt.thp_cal_max_delta = ad;
					}
					if (d > max_pos) { max_pos = d; pos_r = r; pos_c = c; }
					if (-d > max_neg) { max_neg = -d; neg_r = r; neg_c = c; }
				}
			}
		}
		if (g_vt.thp_cal_frames >= GT9926_THP_CAL_FRAMES) {
			g_vt.thp_noise_floor = g_vt.thp_cal_max_delta > 12 ? g_vt.thp_cal_max_delta : 12;
			g_vt.thp_cal_done = true;
		}
		if ((g_vt.thp_cal_frames == 1u || g_vt.thp_cal_frames == GT9926_THP_CAL_FRAMES) &&
		    g_vt.thp_logs < 24u) {
			g_vt.thp_logs++;
			char line[256];
			snprintf(line, sizeof(line),
			         "VENICE-TOUCH-THP: f=%u seq=%u flen=%u ck=%u us=%u min=%d max=%d pos=%d neg=%d@(%u,%u) nf=%d th=%d pol=%u n=0 recal=%u sdrop=%u rdrop=%u posts=%u\n",
			         g_vt.thp_frames_ok, (unsigned int)seq, (unsigned int)flen, ck_ok ? 1u : 0u,
			         g_vt.thp_last_read_us, min_v, max_v, max_pos, max_neg,
			         neg_r, neg_c, g_vt.thp_noise_floor, 0,
			         (unsigned int)g_vt.thp_auto_pol,
			         g_vt.thp_recal_count, g_vt.thp_single_cell_drops,
			         g_vt.thp_row_tear_drops,
			         g_vt.stats.touch_posts);
			vt_log_str(line);
		}
		return;
	}

	bool torn = false;
	for (uint32_t r = 0u; r < drv; r++) {
		for (uint32_t c = 0u; c < sen; c++) {
			uint32_t idx = r * sen + c;
			uint32_t src_i = (g_vt.thp_layout == 1u) ? (c * drv + r) : idx;
			int32_t val = (int32_t)(int16_t)gt9926_rd_le16(mat + src_i * 2u);
			int32_t d = is_mdiff ? val : (val - (g_vt.thp_base_q4[idx] / 16));
			int32_t ad = d < 0 ? -d : d;
			if (ad > 6000) {
				torn = true;
			}
			g_vt.thp_delta_buf[idx] = d;
			g_vt.thp_suppressed[idx] = 0u;
			if (val < min_v) min_v = val;
			if (val > max_v) max_v = val;
		}
	}
	if (torn) {
		g_vt.thp_torn_drops++;
		g_vt.thp_frames_bad_cksum++;
		g_vt.stats.bad_body_cksum++;
		return;
	}

	/* v33 Part B: pure-integer THP signal-processing pipeline for hardware DSP
	 * mutual_diff (src=3, 0x110dc). Raw mutual-cap fallback (src=1/2) keeps legacy path. */
	if (is_mdiff && g_vt.thp_layout == 0u) {
		uint8_t pol = g_vt.thp_pol_override;
		if (pol != 1u && pol != 2u) {
			pol = 1u;
			g_vt.thp_auto_pol = pol;
		}
		uint32_t max_x = g_vt.info.max_x != 0u ? g_vt.info.max_x :
		                 (g_vt.cfg.max_x != 0u ? g_vt.cfg.max_x : GT9926_DT_MAX_X);
		uint32_t max_y = g_vt.info.max_y != 0u ? g_vt.info.max_y :
		                 (g_vt.cfg.max_y != 0u ? g_vt.cfg.max_y : GT9926_DT_MAX_Y);
		uint8_t flip_mask = vt_thp_effective_flip_mask();
		bool inv_x = (flip_mask & VENICE_TOUCH_FLIP_X) != 0u;
		bool inv_y = (flip_mask & VENICE_TOUCH_FLIP_Y) != 0u;

		/* Step 1a (v37 speedup #3): surgical 2-byte re-read on +/-200..268 or +/-480..520
		 * tear-band spikes ONLY when a same-sign 8-neighbor >= 24 exists (multi-cell CCL
		 * candidate). Isolated single-cell spikes are zeroed by Step 1b spike_clamp in 0 us. */
		uint32_t rereads = 0u;
		uint32_t tear_fix_before = g_vt.v33_drops.tear_fix;
		for (uint32_t r = 0u; r < drv && rereads < THP_V33_MAX_REREADS; r++) {
			for (uint32_t c = 0u; c < sen && rereads < THP_V33_MAX_REREADS; c++) {
				uint32_t idx = r * sen + c;
				int32_t v = g_vt.thp_delta_buf[idx];
				if (!thp_v33_in_tear_band(v)) continue;
				int32_t med = thp_v33_med3x3(g_vt.thp_delta_buf, drv, sen, r, c);
				if (thp_v33_abs32(v - med) < 140) continue;
				bool has_ccl_nb = false;
				uint32_t nr0 = r > 0u ? r - 1u : 0u;
				uint32_t nr1 = (r + 1u < drv) ? r + 1u : drv - 1u;
				uint32_t nc0 = c > 0u ? c - 1u : 0u;
				uint32_t nc1 = (c + 1u < sen) ? c + 1u : sen - 1u;
				for (uint32_t rr = nr0; rr <= nr1 && !has_ccl_nb; rr++) {
					for (uint32_t cc = nc0; cc <= nc1; cc++) {
						if (rr == r && cc == c) continue;
						int32_t nb = g_vt.thp_delta_buf[rr * sen + cc];
						if ((v > 0 && nb >= 24) || (v < 0 && nb <= -24)) {
							has_ccl_nb = true;
							break;
						}
					}
				}
				if (!has_ccl_nb) {
					g_vt.v37_rereads_skipped++;
					continue;
				}
				uint8_t pair[2];
				uint32_t caddr = g_vt.ic_mutual_diff_addr + idx * 2u;
				rereads++;
				if (vt_gt9926_read_bulk_mode(&g_vt.cfg, caddr, pair, 2u, g_vt.thp_bb_mode) == VENICE_TOUCH_OK) {
					int32_t rv = (int32_t)(int16_t)gt9926_rd_le16(pair);
					int32_t av = thp_v33_abs32(v);
					int32_t arv = thp_v33_abs32(rv);
					uint8_t hi_v = (uint8_t)(((uint16_t)(int16_t)v) >> 8);
					uint8_t hi_r = (uint8_t)(((uint16_t)(int16_t)rv) >> 8);
					if ((hi_r != hi_v) || (arv * 2 < av)) {
						g_vt.thp_delta_buf[idx] = rv;
						g_vt.v33_drops.tear_fix++;
					}
				}
			}
		}

		/* Step 1b: conditional 3x3 spike clamp (deletes remaining isolated impulses cleanly) */
		uint32_t clamped = thp_v33_spike_clamp(g_vt.thp_delta_buf, drv, sen);
		if (clamped > 0u) {
			g_vt.v33_drops.spk += clamped;
			g_vt.thp_single_cell_drops += clamped;
			g_vt.v21_rejected += clamped;
		}

		/* Step 2: subtract outlier-clamped Q8 dynamic baseline + trimmed row median */
		int32_t *scratch = g_vt.v33_scratch;
		int32_t row_scratch[GT9926_THP_MAX_SEN];
		for (uint32_t r = 0u; r < drv; r++) {
			for (uint32_t c = 0u; c < sen; c++) {
				uint32_t idx = r * sen + c;
				g_vt.thp_delta_buf[idx] -= (g_vt.v33_base_q8[idx] >> 8);
			}
			int32_t rshift = thp_v33_trimmed_row_shift(&g_vt.thp_delta_buf[r * sen], sen, row_scratch);
			if (rshift != 0) {
				for (uint32_t c = 0u; c < sen; c++) {
					g_vt.thp_delta_buf[r * sen + c] -= rshift;
				}
			}
			for (uint32_t c = 0u; c < sen; c++) {
				int32_t d = g_vt.thp_delta_buf[r * sen + c];
				if (d > max_pos) { max_pos = d; pos_r = r; pos_c = c; }
				if (-d > max_neg) { max_neg = -d; neg_r = r; neg_c = c; }
			}
		}

		/* Step 3: MAD adaptive noise floor & hysteresis thresholds.
		 * v47: recalibrated higher floor/multiplier when high-speed GPI DMA (~1.09 ms)
		 * is active to suppress low-amplitude edge ringing seen in r993 auto180.
		 * Explicit venice_touch_thp_th boot-arg always overrides both profiles. */
		int32_t nf_mad = thp_v33_compute_mad_nf(g_vt.thp_delta_buf, cells, scratch);
		int32_t th_up = g_vt.gpi_dma_active ? (5 * nf_mad) : (4 * nf_mad);
		int32_t th_dn = g_vt.gpi_dma_active ? ((nf_mad * 11) / 4) : ((nf_mad * 5) / 2);
		int32_t min_th_up = g_vt.gpi_dma_active ? GT9926_THP_DMA_MIN_TH : 55;
		int32_t min_th_dn = g_vt.gpi_dma_active ? GT9926_THP_DMA_MIN_TH_DN : 30;
		if (th_up < min_th_up) th_up = min_th_up;
		if (th_dn < min_th_dn) th_dn = min_th_dn;
		if (g_vt.thp_thresh_override != 0u) {
			int32_t ov = (int32_t)g_vt.thp_thresh_override;
			if (ov < 40) ov = 40;
			if (ov > 2000) ov = 2000;
			th_up = ov;
			th_dn = (ov * 6) / 10;
			if (th_dn < 24) th_dn = 24;
		}
		g_vt.v33_mad_nf = nf_mad;
		g_vt.v33_th_up = th_up;
		g_vt.v33_th_dn = th_dn;
		g_vt.thp_noise_floor = nf_mad;

		/* Step 4 & 5: two-pass 8-connected CCL + physical contact gates */
		struct thp_v33_blob blobs[THP_V33_MAX_CONTACTS];
		bool brand_new = (g_vt.stats.active_mask == 0u);
		uint32_t burst_before = g_vt.v33_drops.burst;
		uint32_t row_before = g_vt.v33_drops.row;
		uint32_t spk_before = g_vt.v33_drops.spk;
		uint32_t ene_before = g_vt.v33_drops.ene;
		uint32_t palm_before = g_vt.v33_drops.palm;
		uint32_t edge_before = g_vt.v33_drops.edge;
		/* v55: trust hardware frame checksum only when GPI DMA U8+U16 CRC actually ran. */
		bool hw_ck_ok = (g_vt.gpi_dma_active && ck_ok);
		uint32_t n_blobs = thp_v33_extract_blobs_ex(
			g_vt.thp_delta_buf, drv, sen, pol, nf_mad, th_up, th_dn,
			brand_new, hw_ck_ok, g_vt.v33_labels, blobs, THP_V33_MAX_CONTACTS, &g_vt.v33_drops);
		/* v47: DMA-profile palm & border energy tightening (with boot-arg overrides). */
		{
			uint32_t eff_palm = g_vt.v47_palm_area_cfg ? g_vt.v47_palm_area_cfg :
			                    (g_vt.gpi_dma_active ? GT9926_THP_DMA_PALM_AREA : THP_V33_PALM_AREA);
			int32_t eff_edge_ene = g_vt.v47_edge_ene_cfg ? (int32_t)g_vt.v47_edge_ene_cfg :
			                       (g_vt.gpi_dma_active ? GT9926_THP_DMA_EDGE_ENE : THP_V33_EDGE_ENERGY);
			uint32_t kept = 0u;
			for (uint32_t i = 0u; i < n_blobs; i++) {
				if (blobs[i].area >= eff_palm) {
					g_vt.v33_drops.palm++;
					g_vt.v47_palm_drops++;
					continue;
				}
				if (blobs[i].border && blobs[i].energy < eff_edge_ene) {
					g_vt.v33_drops.edge++;
					continue;
				}
				blobs[kept++] = blobs[i];
			}
			n_blobs = kept;
		}
		if (g_vt.v33_drops.burst > burst_before) {
			g_vt.thp_torn_drops++;
			return;
		}
		uint32_t drop_delta = (g_vt.v33_drops.row - row_before) +
		                      (g_vt.v33_drops.spk - spk_before) +
		                      (g_vt.v33_drops.ene - ene_before) +
		                      (g_vt.v33_drops.palm - palm_before) +
		                      (g_vt.v33_drops.edge - edge_before);
		g_vt.thp_row_tear_drops += (g_vt.v33_drops.row - row_before);
		g_vt.thp_single_cell_drops += (g_vt.v33_drops.spk - spk_before);
		if (n_blobs == 0u && (drop_delta > 0u || g_vt.v33_drops.tear_fix > tear_fix_before)) {
			g_vt.v21_rejected += drop_delta + (g_vt.v33_drops.tear_fix - tear_fix_before);
		}

		/* Update outlier-clamped Q8 dynamic baseline on non-blob cells of actually-read rows only */
		int32_t base_clamp = (th_dn * 3) / 4;
		if (base_clamp > 40) base_clamp = 40;
		uint16_t rmask = g_vt.v39_scan_row_mask ? g_vt.v39_scan_row_mask : 0xffffu;
		for (uint32_t r = 0u; r < drv; r++) {
			if ((rmask & (uint16_t)(1u << r)) == 0u) continue;
			for (uint32_t c = 0u; c < sen; c++) {
				uint32_t i = r * sen + c;
				if (g_vt.v33_labels[i] != 0u) continue;
				int32_t d = g_vt.thp_delta_buf[i];
				if (thp_v33_abs32(d) >= base_clamp) continue;
				int32_t raw_q8 = g_vt.v33_base_q8[i] + (d * 256);
				g_vt.v33_base_q8[i] += (raw_q8 - g_vt.v33_base_q8[i]) / 32;
			}
		}

		/* v38/v55: Active-contact 1-frame lift grace (eliminates split=1 on 1-frame dips).
		 * If a contact already experienced rapid lift-off energy decay, release immediately
		 * on the first empty frame instead of adding an extra grace frame of release lag. */
		bool any_liftoff_seen = false;
		for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
			if (g_vt.contacts[id].down && g_vt.contacts[id].liftoff_seen) {
				any_liftoff_seen = true;
				break;
			}
		}
		if (n_blobs == 0u && g_vt.stats.active_mask != 0u && !g_vt.v22_hold && !any_liftoff_seen) {
			g_vt.v22_hold = true;
			g_vt.v21_run = g_vt.gpi_dma_active ? 0u : 2u;
			g_vt.v22_quiet++;
			return;
		}
		g_vt.v22_hold = false;

		/* Step 6 & 7: convert blobs -> coords, associate, debounce, Q16 1-Euro filter */
		struct gt9926_report_parsed parsed;
		vt_zero(&parsed, sizeof(parsed));
		parsed.status = GT9926_STATUS_TOUCH;

		uint32_t n_peaks = n_blobs > GT9926_THP_MAX_PEAKS ? GT9926_THP_MAX_PEAKS : n_blobs;
		uint16_t p_rx[GT9926_THP_MAX_PEAKS], p_ry[GT9926_THP_MAX_PEAKS], p_pw[GT9926_THP_MAX_PEAKS];
		uint32_t p_nx[GT9926_THP_MAX_PEAKS], p_ny[GT9926_THP_MAX_PEAKS];
		uint8_t  p_br[GT9926_THP_MAX_PEAKS], p_bc[GT9926_THP_MAX_PEAKS];
		bool     p_firm[GT9926_THP_MAX_PEAKS], p_assigned[GT9926_THP_MAX_PEAKS];
		for (uint32_t p = 0u; p < n_peaks; p++) {
			int64_t rq8 = blobs[p].cent_r_q8;
			int64_t cq8 = blobs[p].cent_c_q8;
			int64_t rx64, ry64;
			if (!g_vt.thp_swap_xy) {
				rx64 = (rq8 * (int64_t)max_x) / ((int64_t)(drv - 1u) << 8);
				ry64 = (cq8 * (int64_t)max_y) / ((int64_t)(sen - 1u) << 8);
			} else {
				rx64 = (cq8 * (int64_t)max_x) / ((int64_t)(sen - 1u) << 8);
				ry64 = (rq8 * (int64_t)max_y) / ((int64_t)(drv - 1u) << 8);
			}
			if (rx64 < 0) rx64 = 0;
			if (rx64 > (int64_t)max_x) rx64 = (int64_t)max_x;
			if (ry64 < 0) ry64 = 0;
			if (ry64 > (int64_t)max_y) ry64 = (int64_t)max_y;
			p_rx[p] = (uint16_t)rx64;
			p_ry[p] = (uint16_t)ry64;
			p_nx[p] = gt9926_normalize_coord((uint32_t)rx64, max_x, inv_x);
			p_ny[p] = gt9926_normalize_coord((uint32_t)ry64, max_y, inv_y);
			p_pw[p] = (uint16_t)(blobs[p].peak > 65535 ? 65535 : blobs[p].peak);
			p_br[p] = blobs[p].peak_r;
			p_bc[p] = blobs[p].peak_c;
			p_firm[p] = blobs[p].firm;
			p_assigned[p] = false;
		}
		if (g_vt.screen_sm_enabled && vt_lp_is_suppressed()) {
			g_vt.stats.reports++;
			g_vt.stats.last_believed_us = now_us;
			vt_lp_handle_frame(n_peaks, n_peaks > 0u ? p_nx[0] : 0u,
			                   n_peaks > 0u ? p_ny[0] : 0u, now_us);
			return;
		}

		bool slot_matched[GT9926_THP_MAX_PEAKS];
		const uint32_t prev_mask = g_vt.stats.active_mask;
		bool single = (n_peaks == 1u) && prev_mask && !(prev_mask & (prev_mask - 1u));
		const uint64_t gap = now_us >= g_vt.stats.last_believed_us ? (now_us - g_vt.stats.last_believed_us) : 0u;
		int32_t next_vx = 0, next_vy = 0;
		for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
			slot_matched[id] = false;
			g_vt.contacts[id].seen = false;
		}
		for (uint32_t p = 0u; p < n_peaks; p++) {
			int32_t best_id = -1;
			uint32_t best_dist = GT9926_THP_MATCH_RADIUS + 1u;
			for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
				if (!g_vt.contacts[id].down || slot_matched[id]) continue;
				uint32_t dist = vt_thp_manhattan(g_vt.contacts[id].x, g_vt.contacts[id].y, p_nx[p], p_ny[p]);
				if (single && dist >= best_dist &&
				    vt_swipe_continues(g_vt.swipe_vx, g_vt.swipe_vy,
				                       (int32_t)p_nx[p] - (int32_t)g_vt.contacts[id].x,
				                       (int32_t)p_ny[p] - (int32_t)g_vt.contacts[id].y, gap)) {
					best_id = (int32_t)id;
					g_vt.swipe_continued++;
					break;
				}
				if (dist < best_dist) {
					best_dist = dist;
					best_id = (int32_t)id;
				}
			}
			if (best_id >= 0) {
				uint32_t id = (uint32_t)best_id;
				slot_matched[id] = true;
				p_assigned[p] = true;
				g_vt.contacts[id].seen = true;
				uint64_t dt_us = (g_vt.v33_euro_ts[id] && now_us > g_vt.v33_euro_ts[id]) ?
				                 (now_us - g_vt.v33_euro_ts[id]) : 16000u;
				/* v55: Lift-off Centroid Freeze / Velocity Hold during rapid-decay final 1-2 frames
				 * (energy <= 55% of prior frame while prior >= 180) so thumb roll-off never kicks
				 * the centroid 15-40 px on release while preserving crisp flick inertia. */
				bool rapid_decay = (g_vt.contacts[id].last_energy >= 180) &&
				                   ((int64_t)blobs[p].energy * 100LL <=
				                    (int64_t)g_vt.contacts[id].last_energy * 55LL);
				uint32_t fx, fy;
				if (rapid_decay && g_vt.contacts[id].liftoff_freeze_cnt < 2u) {
					g_vt.contacts[id].liftoff_freeze_cnt++;
					g_vt.contacts[id].liftoff_seen = true;
					g_vt.contacts[id].last_energy = blobs[p].energy;
					int32_t psx = g_vt.contacts[id].prev_step_x;
					int32_t psy = g_vt.contacts[id].prev_step_y;
					int32_t px_spd = (int32_t)(((int64_t)thp_v33_abs32(psx) * (int64_t)max_x +
					                            (int64_t)thp_v33_abs32(psy) * (int64_t)max_y) / 65535LL);
					if (px_spd >= 6 &&
					    g_vt.contacts[id].prev_dt_us >= 3000u &&
					    g_vt.contacts[id].prev_dt_us <= 25000u &&
					    dt_us >= 3000u && dt_us <= 25000u) {
						uint64_t num = dt_us;
						uint64_t den = g_vt.contacts[id].prev_dt_us;
						if (num > den) num = den;
						if (num * 2u < den) num = den / 2u;
						int32_t hx = (int32_t)g_vt.contacts[id].x +
						             (int32_t)(((int64_t)psx * (int64_t)num) / (int64_t)den);
						int32_t hy = (int32_t)g_vt.contacts[id].y +
						             (int32_t)(((int64_t)psy * (int64_t)num) / (int64_t)den);
						if (hx < 0) hx = 0;
						if (hx > 65535) hx = 65535;
						if (hy < 0) hy = 0;
						if (hy > 65535) hy = 65535;
						fx = (uint32_t)hx;
						fy = (uint32_t)hy;
						g_vt.v33_euro_x[id].x_q16 = hx;
						g_vt.v33_euro_y[id].x_q16 = hy;
						thp_follow_begin(&g_vt.follow_x[id], hx);
						thp_follow_begin(&g_vt.follow_y[id], hy);
						g_vt.v55_liftoff_velhold_cnt++;
					} else {
						fx = g_vt.contacts[id].x;
						fy = g_vt.contacts[id].y;
						g_vt.v55_liftoff_freeze_cnt++;
					}
					g_vt.v33_euro_ts[id] = now_us;
				} else {
					if ((int64_t)blobs[p].energy * 100LL >
					    (int64_t)g_vt.contacts[id].last_energy * 80LL) {
						g_vt.contacts[id].liftoff_freeze_cnt = 0u;
						g_vt.contacts[id].liftoff_seen = false;
					}
					/* v53/v55: same contact only, after association, CCL and tear checks. */
					bool follow = !g_vt.follow_disabled && single && is_mdiff && g_vt.gpi_dma_active &&
					              max_x == GT9926_DT_MAX_X && max_y == GT9926_DT_MAX_Y &&
					              !g_vt.v33_last_seq_torn && g_vt.v33_drops.tear_fix == tear_fix_before &&
					              drop_delta == 0u;
					fx = (uint32_t)thp_follow_move(&g_vt.follow_x[id], &g_vt.v33_euro_x[id],
					                               (int32_t)p_nx[p], dt_us, max_x, follow);
					fy = (uint32_t)thp_follow_move(&g_vt.follow_y[id], &g_vt.v33_euro_y[id],
					                               (int32_t)p_ny[p], dt_us, max_y, follow);
					g_vt.v33_euro_ts[id] = now_us;
					g_vt.contacts[id].prev_step_x = (int32_t)fx - (int32_t)g_vt.contacts[id].x;
					g_vt.contacts[id].prev_step_y = (int32_t)fy - (int32_t)g_vt.contacts[id].y;
					g_vt.contacts[id].prev_dt_us = dt_us;
					g_vt.contacts[id].last_energy = blobs[p].energy;
				}
				if (single && gap > 0u && gap <= 65000u) {
					next_vx = (int32_t)p_nx[p] - (int32_t)g_vt.contacts[id].x;
					next_vy = (int32_t)p_ny[p] - (int32_t)g_vt.contacts[id].y;
				}
				uint32_t eff_jitter = g_vt.v47_jitter_set ? g_vt.v47_jitter_cfg :
				                      (g_vt.gpi_dma_active ? GT9926_THP_DMA_JITTER : 0u);
				uint32_t move_dist = vt_thp_manhattan(g_vt.contacts[id].x, g_vt.contacts[id].y, fx, fy);
				if (move_dist > 0u && move_dist >= eff_jitter) {
					vt_touch_post(VENICE_HAKIOS_TOUCH_MOVE, id, fx, fy);
					vt_log_pt_transition("MOVE", id, p_rx[p], p_ry[p], fx, fy, (uint8_t)n_peaks);
					g_vt.stats.events_move++;
					g_vt.stats.touch_posts++;
					g_vt.contacts[id].x = fx;
					g_vt.contacts[id].y = fy;
				} else if (move_dist > 0u) {
					g_vt.v47_jitter_suppressed++;
				}
				g_vt.stats.active_mask |= (1u << id);
				struct gt9926_contact *c = &parsed.contacts[parsed.count++];
				c->id = (uint8_t)id;
				c->kind = 0u;
				c->raw_x = p_rx[p];
				c->raw_y = p_ry[p];
				c->width = p_pw[p];
			}
		}
		if (single && !p_assigned[0]) {
			g_vt.swipe_split++;
			venice_touch_release_all(now_us);
		}
		g_vt.swipe_vx = next_vx;
		g_vt.swipe_vy = next_vy;

		/* v34: targeted live 16-byte SRAM confirmation on a brand-new candidate
		 * (restores v32/R847 confirm re-read while keeping v33 CCL/Q8/1-Euro). */
		uint32_t next_pending_n = 0u;
		uint8_t np_br[GT9926_THP_MAX_PEAKS], np_bc[GT9926_THP_MAX_PEAKS], np_hits[GT9926_THP_MAX_PEAKS];
		uint16_t np_rx[GT9926_THP_MAX_PEAKS], np_ry[GT9926_THP_MAX_PEAKS], np_pw[GT9926_THP_MAX_PEAKS];
		uint32_t np_nx[GT9926_THP_MAX_PEAKS], np_ny[GT9926_THP_MAX_PEAKS];
		uint64_t np_first_us[GT9926_THP_MAX_PEAKS];
		const uint64_t eff_deb_us = g_vt.v47_deb_ms_set ? ((uint64_t)g_vt.v47_deb_ms_cfg * 1000ull) :
		                            (g_vt.gpi_dma_active ? ((uint64_t)GT9926_THP_DMA_DEB_MS * 1000ull) : 0ull);
		for (uint32_t p = 0u; p < n_peaks; p++) {
			if (p_assigned[p]) continue;
			/* v38: Baseline-subtracted live 8-cell (16 B) re-read before pending OR DOWN. */
			int32_t live_peak = 0;
			{
				uint32_t pr = (uint32_t)p_br[p];
				uint32_t pc = (uint32_t)p_bc[p];
				uint32_t c0 = pc >= 3u ? pc - 3u : 0u;
				if (c0 + 8u > sen) c0 = sen > 8u ? sen - 8u : 0u;
				uint32_t rlen = (sen - c0) < 8u ? (sen - c0) : 8u;
				uint8_t rbuf[16];
				uint32_t raddr = g_vt.ic_mutual_diff_addr + 2u * (pr * sen + c0);
				g_vt.v21_checked++;
				if (vt_gt9926_read_bulk_mode(&g_vt.cfg, raddr, rbuf, rlen * 2u, g_vt.thp_bb_mode) != VENICE_TOUCH_OK) {
					g_vt.v21_rejected++;
					continue;
				}
				int32_t peak_req = (th_dn * 3) / 4;
				if (peak_req < 28) peak_req = 28;
				int32_t nb_req = (th_dn * 3) / 5;
				if (nb_req < 20) nb_req = 20;
				uint32_t live_peak_c = pc;
				bool live_nontear_nb = false;
				uint32_t live_sup_nb = 0u;
				for (uint32_t k = 0u; k < rlen; k++) {
					uint32_t cc = c0 + k;
					int32_t lv = (int32_t)(int16_t)gt9926_rd_le16(rbuf + k * 2u);
					lv -= (g_vt.v33_base_q8[pr * sen + cc] >> 8);
					int32_t leff = (pol == 2u) ? -lv : lv;
					if (cc + 2u >= pc && cc <= pc + 2u && leff > live_peak) {
						live_peak = leff;
						live_peak_c = cc;
					}
				}
				if (live_peak < peak_req) {
					g_vt.v21_rejected++;
					continue;
				}
				if (thp_v33_in_strict_tear_band(live_peak)) {
					/* Check 4-neighbors (horizontal first, then vertical), baseline-subtracted.
					 * Pass if ANY 4-neighbor is >= nb_req and non-tear, OR >= 2 4-neighbors are >= nb_req. */
					for (uint32_t k = 0u; k < rlen; k++) {
						uint32_t cc = c0 + k;
						if (cc == live_peak_c) continue;
						if (cc + 1u < live_peak_c || cc > live_peak_c + 1u) continue;
						int32_t lv = (int32_t)(int16_t)gt9926_rd_le16(rbuf + k * 2u);
						lv -= (g_vt.v33_base_q8[pr * sen + cc] >> 8);
						int32_t leff = (pol == 2u) ? -lv : lv;
						if (leff >= nb_req) {
							live_sup_nb++;
							if (!thp_v33_in_strict_tear_band(leff)) {
								live_nontear_nb = true;
							}
						}
					}
					if (!live_nontear_nb && live_sup_nb < 2u) {
						for (int32_t dr = -1; dr <= 1; dr += 2) {
							int32_t rr = (int32_t)pr + dr;
							if (rr < 0 || rr >= (int32_t)drv) continue;
							uint8_t pair[2];
							uint32_t vaddr = g_vt.ic_mutual_diff_addr + 2u * ((uint32_t)rr * sen + live_peak_c);
							if (vt_gt9926_read_bulk_mode(&g_vt.cfg, vaddr, pair, 2u, g_vt.thp_bb_mode) == VENICE_TOUCH_OK) {
								int32_t vv = (int32_t)(int16_t)gt9926_rd_le16(pair);
								vv -= (g_vt.v33_base_q8[(uint32_t)rr * sen + live_peak_c] >> 8);
								int32_t veff = (pol == 2u) ? -vv : vv;
								if (veff >= nb_req) {
									live_sup_nb++;
									if (!thp_v33_in_strict_tear_band(veff)) {
										live_nontear_nb = true;
										break;
									}
								}
							}
						}
					}
					if (!live_nontear_nb && live_sup_nb < 2u) {
						g_vt.v21_rejected++;
						continue;
					}
				}
				g_vt.v22_pass++;
			}
			bool confirmed_prev = false;
			uint8_t carry_hits = 1u;
			uint64_t carry_first_us = now_us;
			uint32_t eff_deb_n = g_vt.v47_deb_n_cfg ? g_vt.v47_deb_n_cfg :
			                     ((g_vt.gpi_dma_active && blobs[p].border && blobs[p].peak < 200) ? 3u : 2u);
			for (uint32_t j = 0u; j < g_vt.v32_pending_n; j++) {
				if (!g_vt.v32_pending[j].valid) continue;
				int32_t dr = thp_v33_abs32((int32_t)p_br[p] - (int32_t)g_vt.v32_pending[j].br);
				int32_t dc = thp_v33_abs32((int32_t)p_bc[p] - (int32_t)g_vt.v32_pending[j].bc);
				if (dr <= 3 && dc <= 3) {
					uint8_t prev_h = g_vt.v32_pending[j].hits ? g_vt.v32_pending[j].hits : 1u;
					carry_hits = (prev_h < 255u) ? (uint8_t)(prev_h + 1u) : 255u;
					carry_first_us = g_vt.v32_pending[j].first_us ? g_vt.v32_pending[j].first_us : now_us;
					uint64_t age_us = now_us >= carry_first_us ? (now_us - carry_first_us) : 0ull;
					g_vt.v32_pending[j].valid = false;
					if ((uint32_t)carry_hits >= eff_deb_n && age_us >= eff_deb_us) {
						confirmed_prev = true;
					} else if (blobs[p].border) {
						g_vt.v47_edge_deb_drops++;
					}
					break;
				}
			}
			/* v38/v47/v55: Allow 1-frame immediate DOWN for clean, high-SNR interior blobs
			 * (both 2D and localized single-row fingertip taps when hw_ck_ok==1).
			 * Under high-speed GPI DMA, require !border and tear-band clear so edge/tear
			 * spikes cannot bypass debounce. */
			uint32_t bh = (uint32_t)(blobs[p].max_r - blobs[p].min_r) + 1u;
			uint32_t bw = (uint32_t)(blobs[p].max_c - blobs[p].min_c) + 1u;
			bool fast_clean_2d = (!g_vt.v33_last_seq_torn &&
			                      !thp_v33_in_strict_tear_band(blobs[p].peak) &&
			                      !thp_v33_in_strict_tear_band(live_peak) &&
			                      bh >= 2u && bw >= 2u &&
			                      blobs[p].area >= 3u &&
			                      blobs[p].energy >= 240 &&
			                      blobs[p].second_peak >= 38);
			bool fast_clean_1r = (hw_ck_ok && !g_vt.v33_last_seq_torn &&
			                      !blobs[p].border &&
			                      !thp_v33_in_strict_tear_band(blobs[p].peak) &&
			                      !thp_v33_in_strict_tear_band(live_peak) &&
			                      !thp_v33_in_strict_tear_band(blobs[p].second_peak) &&
			                      bh == 1u && bw >= 2u && bw < 4u &&
			                      blobs[p].area >= 2u &&
			                      blobs[p].peak >= 130 &&
			                      blobs[p].second_peak >= 50 &&
			                      blobs[p].energy >= 240);
			bool fast_clean_birth = fast_clean_2d || fast_clean_1r;
			if (fast_clean_2d && !fast_clean_1r && g_vt.gpi_dma_active &&
			    (blobs[p].border || blobs[p].area < GT9926_THP_DMA_FAST_BIRTH_AREA ||
			     blobs[p].energy < GT9926_THP_DMA_FAST_BIRTH_ENE)) {
				fast_clean_birth = false;
				g_vt.v47_fast_birth_blocked++;
			}
			(void)p_firm;
			if (!confirmed_prev && !fast_clean_birth) {
				g_vt.v32_debounce_drops++;
				if (next_pending_n < GT9926_THP_MAX_PEAKS) {
					np_br[next_pending_n] = p_br[p];
					np_bc[next_pending_n] = p_bc[p];
					np_hits[next_pending_n] = carry_hits;
					np_rx[next_pending_n] = p_rx[p];
					np_ry[next_pending_n] = p_ry[p];
					np_nx[next_pending_n] = p_nx[p];
					np_ny[next_pending_n] = p_ny[p];
					np_pw[next_pending_n] = p_pw[p];
					np_first_us[next_pending_n] = carry_first_us;
					next_pending_n++;
				}
				continue;
			}
			for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
				if (!g_vt.contacts[id].down && !slot_matched[id]) {
					slot_matched[id] = true;
					g_vt.contacts[id].down = true;
					g_vt.contacts[id].seen = true;
					g_vt.v33_euro_x[id].init = false;
					g_vt.v33_euro_y[id].init = false;
					uint32_t fx = (uint32_t)thp_v33_one_euro_step(&g_vt.v33_euro_x[id], (int32_t)p_nx[p], 0u);
					uint32_t fy = (uint32_t)thp_v33_one_euro_step(&g_vt.v33_euro_y[id], (int32_t)p_ny[p], 0u);
					thp_follow_begin(&g_vt.follow_x[id], (int32_t)fx);
					thp_follow_begin(&g_vt.follow_y[id], (int32_t)fy);
					g_vt.v33_euro_ts[id] = now_us;
					g_vt.contacts[id].x = fx;
					g_vt.contacts[id].y = fy;
					g_vt.contacts[id].last_energy = blobs[p].energy;
					g_vt.contacts[id].prev_step_x = 0;
					g_vt.contacts[id].prev_step_y = 0;
					g_vt.contacts[id].prev_dt_us = 0u;
					g_vt.contacts[id].liftoff_freeze_cnt = 0u;
					g_vt.contacts[id].liftoff_seen = false;
					if (bh == 1u) {
						g_vt.v55_single_row_births++;
						if (fast_clean_1r) g_vt.v55_fast_single_row_births++;
					}
					g_vt.stats.active_mask |= (1u << id);
					vt_touch_post(VENICE_HAKIOS_TOUCH_DOWN, id, fx, fy);
					vt_log_pt_transition("DOWN", id, p_rx[p], p_ry[p], fx, fy, (uint8_t)n_peaks);
					g_vt.stats.events_down++;
					g_vt.stats.touch_posts++;
					struct gt9926_contact *c = &parsed.contacts[parsed.count++];
					c->id = (uint8_t)id;
					c->kind = 0u;
					c->raw_x = p_rx[p];
					c->raw_y = p_ry[p];
					c->width = p_pw[p];
					break;
				}
			}
		}
		vt_zero(g_vt.v32_pending, sizeof(g_vt.v32_pending));
		g_vt.v32_pending_n = next_pending_n;
		for (uint32_t j = 0u; j < next_pending_n; j++) {
			g_vt.v32_pending[j].valid = true;
			g_vt.v32_pending[j].br = np_br[j];
			g_vt.v32_pending[j].bc = np_bc[j];
			g_vt.v32_pending[j].hits = np_hits[j];
			g_vt.v32_pending[j].raw_x = np_rx[j];
			g_vt.v32_pending[j].raw_y = np_ry[j];
			g_vt.v32_pending[j].nx = np_nx[j];
			g_vt.v32_pending[j].ny = np_ny[j];
			g_vt.v32_pending[j].peak_w = np_pw[j];
			g_vt.v32_pending[j].first_us = np_first_us[j];
		}

		bool any_up = false;
		for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
			if (g_vt.contacts[id].down && !g_vt.contacts[id].seen) {
				g_vt.contacts[id].down = false;
				g_vt.contacts[id].last_energy = 0;
				g_vt.contacts[id].prev_step_x = 0;
				g_vt.contacts[id].prev_step_y = 0;
				g_vt.contacts[id].prev_dt_us = 0u;
				g_vt.contacts[id].liftoff_freeze_cnt = 0u;
				g_vt.contacts[id].liftoff_seen = false;
				g_vt.v33_euro_x[id].init = false;
				g_vt.v33_euro_y[id].init = false;
				g_vt.v33_euro_ts[id] = 0u;
				thp_follow_begin(&g_vt.follow_x[id], 0);
				thp_follow_begin(&g_vt.follow_y[id], 0);
				g_vt.stats.active_mask &= ~(1u << id);
				vt_touch_post(VENICE_HAKIOS_TOUCH_UP, id, g_vt.contacts[id].x, g_vt.contacts[id].y);
				vt_log_pt_transition("UP", id, 0u, 0u, g_vt.contacts[id].x, g_vt.contacts[id].y, (uint8_t)n_peaks);
				g_vt.stats.events_up++;
				g_vt.stats.touch_posts++;
				any_up = true;
			}
		}

		g_vt.v21_track = (!g_vt.gpi_dma_active && !g_vt.v55_full_scan &&
		                  n_peaks == 1u && g_vt.stats.active_mask != 0u);
		if (n_peaks > 0u) {
			g_vt.v21_row = p_br[0];
			g_vt.v22_col = p_bc[0];
		}
		g_vt.stats.reports++;
		g_vt.stats.raw_touch_num = n_peaks;
		if (n_peaks > g_vt.stats.max_raw_touch_num) {
			g_vt.stats.max_raw_touch_num = n_peaks;
		}
		g_vt.stats.last_believed_us = now_us;
		if (parsed.count > 0u || any_up) {
			uint8_t saved_fm = g_vt.cfg.flip_mask;
			g_vt.cfg.flip_mask = flip_mask;
			vt_emit_hid_snapshot(&parsed);
			g_vt.cfg.flip_mask = saved_fm;
		}
		int32_t peak_abs = max_pos > max_neg ? max_pos : max_neg;
		bool interesting = (parsed.count > 0u || peak_abs >= th_up) && g_vt.thp_touch_logs < 12u;
		if (interesting) g_vt.thp_touch_logs++;
		if ((g_vt.thp_cal_frames == GT9926_THP_CAL_FRAMES + 1u ||
		     (g_vt.thp_frames_ok % 200u) == 0u || interesting) &&
		    g_vt.thp_logs < 28u) {
			g_vt.thp_logs++;
			char line[256];
			snprintf(line, sizeof(line),
			         "VENICE-TOUCH-THP: f=%u seq=%u flen=%u ck=%u us=%u min=%d max=%d pos=%d neg=%d@(%u,%u) nf=%d th=%d pol=%u n=%u recal=%u sdrop=%u rdrop=%u posts=%u\n",
			         g_vt.thp_frames_ok, (unsigned int)seq, (unsigned int)flen, ck_ok ? 1u : 0u,
			         g_vt.thp_last_read_us, min_v, max_v, max_pos, max_neg,
			         (pol == 2u) ? neg_r : pos_r, (pol == 2u) ? neg_c : pos_c,
			         nf_mad, th_up, (unsigned int)pol, (unsigned int)parsed.count,
			         g_vt.thp_recal_count, g_vt.thp_single_cell_drops,
			         g_vt.thp_row_tear_drops, g_vt.stats.touch_posts);
			vt_log_str(line);
		}
		return;
	}

	/* Per-row median OLED common-mode cancellation (pure integer insertion sort).
	 * On hardware mutual_diff (is_mdiff), DSP already subtracts baseline and common-mode,
	 * so keep row_med[r] = 0 to avoid distorting positive finger blobs on narrow rows. */
	int32_t row_med[GT9926_THP_MAX_DRV];
	int32_t row_tmp[GT9926_THP_MAX_SEN];
	for (uint32_t r = 0u; r < drv; r++) {
		int32_t med = 0;
		if (!is_mdiff) {
			for (uint32_t c = 0u; c < sen; c++) {
				int32_t v = g_vt.thp_delta_buf[r * sen + c];
				uint32_t j = c;
				while (j > 0u && row_tmp[j - 1u] > v) {
					row_tmp[j] = row_tmp[j - 1u];
					j--;
				}
				row_tmp[j] = v;
			}
			med = (sen > 0u) ? row_tmp[sen / 2u] : 0;
		}
		row_med[r] = med;
		for (uint32_t c = 0u; c < sen; c++) {
			uint32_t idx = r * sen + c;
			int32_t d = g_vt.thp_delta_buf[idx] - med;
			g_vt.thp_delta_buf[idx] = d;
			if (d > max_pos) { max_pos = d; pos_r = r; pos_c = c; }
			if (-d > max_neg) { max_neg = -d; neg_r = r; neg_c = c; }
		}
	}

	int32_t th;
	if (g_vt.thp_thresh_override != 0u) {
		th = (int32_t)g_vt.thp_thresh_override;
		if (th < 40) th = 40;
		if (th > 2000) th = 2000;
	} else if (is_mdiff) {
		th = GT9926_THP_MDIFF_THRESH;
	} else {
		th = 4 * g_vt.thp_noise_floor;
		if (th < GT9926_THP_MIN_THRESH) th = GT9926_THP_MIN_THRESH;
		if (th > GT9926_THP_AUTO_MAX_THRESH) th = GT9926_THP_AUTO_MAX_THRESH;
	}
	int32_t cur_th = (g_vt.stats.active_mask != 0u) ? (th * 6) / 10 : th;

	/* Global step / stuck-baseline guard */
	uint32_t high_cells = 0u;
	for (uint32_t i = 0u; i < cells; i++) {
		int32_t ad = g_vt.thp_delta_buf[i];
		if (ad < 0) ad = -ad;
		if (ad >= th) {
			high_cells++;
		}
	}
	if (high_cells > (cells / 6u)) {
		if (is_mdiff) {
			/* Reject burst/tear frame on hardware mutual_diff instead of recalibrating */
			g_vt.thp_torn_drops++;
			return;
		}
		vt_thp_trigger_recal(now_us);
		return;
	}

	uint8_t pol = g_vt.thp_pol_override;
	if (pol != 1u && pol != 2u) {
		/* GT9926N hardware mutual_diff (src=3, 0x110dc) is POSITIVE on finger touch (pol=1);
		 * raw mutual capacitance (src=1/2) drops on finger touch (pol=2 negative). */
		pol = is_mdiff ? 1u : 2u;
		g_vt.thp_auto_pol = pol;
	}

	uint32_t max_x = g_vt.info.max_x != 0u ? g_vt.info.max_x :
	                 (g_vt.cfg.max_x != 0u ? g_vt.cfg.max_x : GT9926_DT_MAX_X);
	uint32_t max_y = g_vt.info.max_y != 0u ? g_vt.info.max_y :
	                 (g_vt.cfg.max_y != 0u ? g_vt.cfg.max_y : GT9926_DT_MAX_Y);
	uint8_t flip_mask = vt_thp_effective_flip_mask();
	bool inv_x = (flip_mask & VENICE_TOUCH_FLIP_X) != 0u;
	bool inv_y = (flip_mask & VENICE_TOUCH_FLIP_Y) != 0u;

	struct {
		uint16_t raw_x;
		uint16_t raw_y;
		uint32_t nx;
		uint32_t ny;
		int64_t  cent_r_q4;
		int64_t  cent_c_q4;
		uint16_t peak_w;
		uint8_t  br;
		uint8_t  bc;
		bool     assigned;
	} peaks[GT9926_THP_MAX_PEAKS];
	uint8_t peak_rows[GT9926_THP_MAX_PEAKS];
	uint32_t n_peaks = 0u;
	uint32_t attempts = 0u;
	uint32_t first_br = 0u;
	uint32_t first_bc = 0u;
	uint32_t checks = 0u, suspects = 0u;
	bool lost_near = false;

	while (n_peaks < GT9926_THP_MAX_PEAKS && attempts < 32u) {
		attempts++;
		int32_t best = 0;
		uint32_t br = 0u, bc = 0u;
		for (uint32_t r = 0u; r < drv; r++) {
			for (uint32_t c = 0u; c < sen; c++) {
				uint32_t idx = r * sen + c;
				if (g_vt.thp_suppressed[idx] != 0u) {
					continue;
				}
				int32_t eff = (pol == 2u) ? -g_vt.thp_delta_buf[idx] : g_vt.thp_delta_buf[idx];
				if (eff >= cur_th && eff > best) {
					best = eff;
					br = r;
					bc = c;
				}
			}
		}
		if (best <= 0) {
			break;
		}
		int64_t sum_w = 0;
		int64_t sum_r = 0;
		int64_t sum_c = 0;
		int32_t max_nb = 0;
		int32_t max_cross_row_nb = 0;
		int32_t r_lo = (int32_t)br - 1; if (r_lo < 0) r_lo = 0;
		int32_t r_hi = (int32_t)br + 1; if (r_hi >= (int32_t)drv) r_hi = (int32_t)drv - 1;
		int32_t c_lo = (int32_t)bc - 1; if (c_lo < 0) c_lo = 0;
		int32_t c_hi = (int32_t)bc + 1; if (c_hi >= (int32_t)sen) c_hi = (int32_t)sen - 1;
		for (int32_t rr = r_lo; rr <= r_hi; rr++) {
			for (int32_t cc = c_lo; cc <= c_hi; cc++) {
				uint32_t idx = (uint32_t)rr * sen + (uint32_t)cc;
				int32_t eff = (pol == 2u) ? -g_vt.thp_delta_buf[idx] : g_vt.thp_delta_buf[idx];
				if (((uint32_t)rr != br || (uint32_t)cc != bc) && eff > max_nb) {
					max_nb = eff;
				}
				if ((uint32_t)rr != br && eff > max_cross_row_nb) {
					max_cross_row_nb = eff;
				}
				if (eff > 0) {
					sum_w += eff;
					sum_r += (int64_t)eff * (int64_t)rr;
					sum_c += (int64_t)eff * (int64_t)cc;
				}
			}
		}
		if (max_nb < (cur_th / 3)) {
			g_vt.thp_single_cell_drops++;
			g_vt.thp_suppressed[br * sen + bc] = 1u;
			continue;
		}
		/* Reject single-byte high-byte tear spikes with flat neighbors (< 20). */
		if (is_mdiff && vt_is_hi_byte_tear_val(best) && max_nb < 20) {
			g_vt.thp_single_cell_drops++;
			g_vt.thp_suppressed[br * sen + bc] = 1u;
			continue;
		}
		/* 2D cross-row neighbor confirmation: reject 1-row horizontal SPI split-frame tears */
		int32_t cross_req = is_mdiff ? (cur_th / 3) : (cur_th / 4);
		if (max_cross_row_nb < cross_req) {
			g_vt.thp_row_tear_drops++;
			g_vt.thp_suppressed[br * sen + bc] = 1u;
			continue;
		}
		bool brand_new_contact = (g_vt.stats.active_mask == 0u);
		if (is_mdiff && g_vt.thp_layout == 0u && (best <= 270 || brand_new_contact)) {
			bool suspect = (best >= 224 && best <= 270) || (brand_new_contact && vt_is_hi_byte_tear_val(best));
			/* Reserve two of the six checks for lighter touches. */
			bool budget = checks == 6u || (suspect && suspects == 4u);
			if (budget) {
				g_vt.v22_budget++;
			} else {
				checks++;
				suspects += suspect ? 1u : 0u;
			}
			if (budget || !vt_confirm_peak(br, bc, drv, sen, pol, cur_th, suspect)) {
				/* Avoid spending the remaining confirmations on the same
				 * torn neighbourhood. Leave all lighter peaks eligible. */
				if (suspect && !budget && !g_vt.no_sparse) {
					for (int32_t r = r_lo; r <= r_hi; r++) {
						for (int32_t c = c_lo; c <= c_hi; c++) {
							uint32_t off = (uint32_t)r * sen + (uint32_t)c;
							int32_t v = g_vt.thp_delta_buf[off];
							if (pol == 2u) v = -v;
							if (v >= 224 && v <= 270) g_vt.thp_suppressed[off] = 1u;
						}
					}
				}
				if (!budget) g_vt.v21_rejected++;
				if (!suspect && g_vt.v21_track && g_vt.stats.active_mask &&
				    br + 2u >= g_vt.v21_row && br <= (uint32_t)g_vt.v21_row + 2u &&
				    bc + 2u >= g_vt.v22_col && bc <= (uint32_t)g_vt.v22_col + 2u)
					lost_near = true;
				g_vt.thp_suppressed[br * sen + bc] = 1u;
				continue;
			}
			g_vt.v22_pass++;
			if (best > 270) g_vt.v22_strong++;
			else if (!suspect) g_vt.v22_weak++;
		} else if (is_mdiff && best > 270) {
			g_vt.v22_strong++;
		}
		/* D3b-v20: widen NMS suppression box to +-3 so a broad thumb never splits into 2-3 fingers */
		int32_t s_r_lo = (int32_t)br - GT9926_THP_NMS_RADIUS; if (s_r_lo < 0) s_r_lo = 0;
		int32_t s_r_hi = (int32_t)br + GT9926_THP_NMS_RADIUS; if (s_r_hi >= (int32_t)drv) s_r_hi = (int32_t)drv - 1;
		int32_t s_c_lo = (int32_t)bc - GT9926_THP_NMS_RADIUS; if (s_c_lo < 0) s_c_lo = 0;
		int32_t s_c_hi = (int32_t)bc + GT9926_THP_NMS_RADIUS; if (s_c_hi >= (int32_t)sen) s_c_hi = (int32_t)sen - 1;
		for (int32_t rr = s_r_lo; rr <= s_r_hi; rr++) {
			for (int32_t cc = s_c_lo; cc <= s_c_hi; cc++) {
				g_vt.thp_suppressed[(uint32_t)rr * sen + (uint32_t)cc] = 1u;
			}
		}
		if (sum_w <= 0) {
			continue;
		}
		/* Merge candidate centroid within 3.5 sensor cells (dr^2+dc^2 <= 12.25 -> q4: (dr_q4^2+dc_q4^2) <= 196*16=3136)
		 * keeping the stronger peak (peaks are extracted strictly in descending best order). */
		int64_t cent_r_q4 = (sum_r * 16) / sum_w;
		int64_t cent_c_q4 = (sum_c * 16) / sum_w;
		bool merged = false;
		for (uint32_t k = 0u; k < n_peaks; k++) {
			int64_t dr = cent_r_q4 - peaks[k].cent_r_q4;
			int64_t dc = cent_c_q4 - peaks[k].cent_c_q4;
			if ((dr * dr + dc * dc) <= GT9926_THP_MERGE_DIST_SQ_Q4) {
				merged = true;
				break;
			}
		}
		if (merged) {
			continue;
		}
		int64_t rx64, ry64;
		if (!g_vt.thp_swap_xy) {
			rx64 = (sum_r * (int64_t)max_x) / (sum_w * (int64_t)(drv - 1u));
			ry64 = (sum_c * (int64_t)max_y) / (sum_w * (int64_t)(sen - 1u));
		} else {
			rx64 = (sum_c * (int64_t)max_x) / (sum_w * (int64_t)(sen - 1u));
			ry64 = (sum_r * (int64_t)max_y) / (sum_w * (int64_t)(drv - 1u));
		}
		if (rx64 < 0) rx64 = 0;
		if (rx64 > (int64_t)max_x) rx64 = (int64_t)max_x;
		if (ry64 < 0) ry64 = 0;
		if (ry64 > (int64_t)max_y) ry64 = (int64_t)max_y;
		peaks[n_peaks].raw_x = (uint16_t)rx64;
		peaks[n_peaks].raw_y = (uint16_t)ry64;
		peaks[n_peaks].nx = gt9926_normalize_coord((uint32_t)rx64, max_x, inv_x);
		peaks[n_peaks].ny = gt9926_normalize_coord((uint32_t)ry64, max_y, inv_y);
		peaks[n_peaks].cent_r_q4 = cent_r_q4;
		peaks[n_peaks].cent_c_q4 = cent_c_q4;
		peaks[n_peaks].peak_w = (uint16_t)(best > 65535 ? 65535 : best);
		peaks[n_peaks].br = (uint8_t)br;
		peaks[n_peaks].bc = (uint8_t)bc;
		peaks[n_peaks].assigned = false;
		peak_rows[n_peaks] = (uint8_t)br;
		if (n_peaks == 0u) {
			first_br = br;
			first_bc = bc;
		}
		n_peaks++;
	}

	/* Same-row multi-peak tear guard: reject frame if >= 3 peaks share one row */
	if (n_peaks >= 3u) {
		for (uint32_t i = 0u; i < n_peaks; i++) {
			uint32_t same_r = 0u;
			for (uint32_t j = 0u; j < n_peaks; j++) {
				if (peak_rows[j] == peak_rows[i]) {
					same_r++;
				}
			}
			if (same_r >= 3u) {
				g_vt.thp_row_tear_drops++;
				return;
			}
		}
	}

	if (n_peaks > 0u && !g_vt.thp_mdiff_touch_logged && g_vt.ic_mutual_diff_addr != 0u) {
		g_vt.thp_mdiff_touch_logged = true;
		uint32_t ci = first_br * sen + first_bc;
		uint32_t c_start = (ci >= 4u) ? (ci - 4u) : 0u;
		if (cells > 8u && c_start > cells - 8u) {
			c_start = cells - 8u;
		}
		int16_t mdiff_t[8];
		(void)vt_thp_read_samples_8(g_vt.ic_mutual_diff_addr + c_start * 2u, mdiff_t);
		char mline[224];
		snprintf(mline, sizeof(mline),
		         "VENICE-TOUCH-THP-MDIFF-TOUCH: f=%u rc=(%u,%u) c0=%u mdiff=%d,%d,%d,%d,%d,%d,%d,%d\n",
		         g_vt.thp_frames_ok, first_br, first_bc, c_start,
		         (int)mdiff_t[0], (int)mdiff_t[1], (int)mdiff_t[2], (int)mdiff_t[3],
		         (int)mdiff_t[4], (int)mdiff_t[5], (int)mdiff_t[6], (int)mdiff_t[7]);
		vt_log_str(mline);
	}

	/* Stuck >= 4 phantom finger guard */
	if (n_peaks >= 4u) {
		g_vt.thp_stuck_frames++;
		if (g_vt.thp_stuck_frames >= 15u) {
			vt_thp_trigger_recal(now_us);
			return;
		}
	} else {
		g_vt.thp_stuck_frames = 0u;
	}

	/* A genuinely empty map still goes UP immediately. Give only a tracked,
	 * non-tear candidate missed on re-read one recovery scan, always full. */
	if (n_peaks == 0u && lost_near && !g_vt.v22_hold) {
		g_vt.v22_hold = true;
		g_vt.v21_run = 2u;
		g_vt.v22_quiet++;
		return;
	}
	g_vt.v22_hold = false;
	g_vt.v21_track = is_mdiff && n_peaks == 1u;
	g_vt.v21_row = (uint8_t)first_br;
	g_vt.v22_col = (uint8_t)first_bc;
	/* Never emit ROI tracking until a contact is actually down (post-debounce). */
	if (g_vt.stats.active_mask == 0u && !g_vt.v32_pending_n) {
		g_vt.v21_track = false;
	}
	/* Nearest-neighbor ID assignment across active slots 0..GT9926_THP_MAX_PEAKS-1 */
	if (g_vt.screen_sm_enabled && vt_lp_is_suppressed()) {
		g_vt.stats.reports++;
		g_vt.stats.last_believed_us = now_us;
		vt_lp_handle_frame(n_peaks, n_peaks > 0u ? peaks[0].nx : 0u,
		                   n_peaks > 0u ? peaks[0].ny : 0u, now_us);
		return;
	}
	struct gt9926_report_parsed parsed;
	vt_zero(&parsed, sizeof(parsed));
	parsed.status = GT9926_STATUS_TOUCH;

	bool slot_matched[GT9926_THP_MAX_PEAKS];
	const uint32_t prev_mask = g_vt.stats.active_mask;
	bool single = is_mdiff && n_peaks == 1u && prev_mask && !(prev_mask & (prev_mask - 1u));
	const uint64_t gap = now_us - g_vt.stats.last_believed_us;
	int32_t next_vx = 0, next_vy = 0;
	for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
		slot_matched[id] = false;
		g_vt.contacts[id].seen = false;
	}
	for (uint32_t p = 0u; p < n_peaks; p++) {
		int32_t best_id = -1;
		uint32_t best_dist = GT9926_THP_MATCH_RADIUS + 1u;
		for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
			if (!g_vt.contacts[id].down || slot_matched[id]) {
				continue;
			}
			uint32_t dist = vt_thp_manhattan(g_vt.contacts[id].x, g_vt.contacts[id].y,
			                                 peaks[p].nx, peaks[p].ny);
			if (single && dist >= best_dist &&
			    vt_swipe_continues(g_vt.swipe_vx, g_vt.swipe_vy,
			                       (int32_t)peaks[p].nx - (int32_t)g_vt.contacts[id].x,
			                       (int32_t)peaks[p].ny - (int32_t)g_vt.contacts[id].y, gap)) {
				best_id = (int32_t)id;
				g_vt.swipe_continued++;
				break;
			}
			if (dist < best_dist) {
				best_dist = dist;
				best_id = (int32_t)id;
			}
		}
		if (best_id >= 0) {
			uint32_t id = (uint32_t)best_id;
			slot_matched[id] = true;
			peaks[p].assigned = true;
			g_vt.contacts[id].seen = true;
			if (single && gap > 0u && gap <= 65000u) {
				next_vx = (int32_t)peaks[p].nx - (int32_t)g_vt.contacts[id].x;
				next_vy = (int32_t)peaks[p].ny - (int32_t)g_vt.contacts[id].y;
			}
			if (g_vt.contacts[id].x != peaks[p].nx || g_vt.contacts[id].y != peaks[p].ny) {
				vt_touch_post(VENICE_HAKIOS_TOUCH_MOVE, id, peaks[p].nx, peaks[p].ny);
				vt_log_pt_transition("MOVE", id, peaks[p].raw_x, peaks[p].raw_y,
				                     peaks[p].nx, peaks[p].ny, (uint8_t)n_peaks);
				g_vt.stats.events_move++;
				g_vt.stats.touch_posts++;
			}
			g_vt.contacts[id].x = peaks[p].nx;
			g_vt.contacts[id].y = peaks[p].ny;
			g_vt.stats.active_mask |= (1u << id);
			struct gt9926_contact *c = &parsed.contacts[parsed.count++];
			c->id = (uint8_t)id;
			c->kind = 0u;
			c->raw_x = peaks[p].raw_x;
			c->raw_y = peaks[p].raw_y;
			c->width = peaks[p].peak_w;
		}
	}
	/* Never synthesize two fingers from one discontinuous point. Close
	 * the old touch and its HID snapshot before opening a fresh one. */
	if (single && !peaks[0].assigned) {
		g_vt.swipe_split++;
		venice_touch_release_all(now_us);
	}
	g_vt.swipe_vx = next_vx;
	g_vt.swipe_vy = next_vy;
	uint32_t next_pending_n = 0u;
	uint8_t next_pending_br[GT9926_THP_MAX_PEAKS];
	uint8_t next_pending_bc[GT9926_THP_MAX_PEAKS];
	uint16_t next_pending_rx[GT9926_THP_MAX_PEAKS];
	uint16_t next_pending_ry[GT9926_THP_MAX_PEAKS];
	uint32_t next_pending_nx[GT9926_THP_MAX_PEAKS];
	uint32_t next_pending_ny[GT9926_THP_MAX_PEAKS];
	uint16_t next_pending_pw[GT9926_THP_MAX_PEAKS];
	for (uint32_t p = 0u; p < n_peaks; p++) {
		if (peaks[p].assigned) {
			continue;
		}
		/* 2-frame consecutive temporal debounce on new DOWN (dr <= 2, dc <= 2). */
		bool confirmed_prev = false;
		for (uint32_t j = 0u; j < g_vt.v32_pending_n; j++) {
			if (!g_vt.v32_pending[j].valid) continue;
			int32_t dr = (int32_t)peaks[p].br - (int32_t)g_vt.v32_pending[j].br;
			int32_t dc = (int32_t)peaks[p].bc - (int32_t)g_vt.v32_pending[j].bc;
			if (dr < 0) dr = -dr;
			if (dc < 0) dc = -dc;
			if (dr <= 2 && dc <= 2) {
				confirmed_prev = true;
				g_vt.v32_pending[j].valid = false;
				break;
			}
		}
		if (!confirmed_prev) {
			g_vt.v32_debounce_drops++;
			if (next_pending_n < GT9926_THP_MAX_PEAKS) {
				next_pending_br[next_pending_n] = peaks[p].br;
				next_pending_bc[next_pending_n] = peaks[p].bc;
				next_pending_rx[next_pending_n] = peaks[p].raw_x;
				next_pending_ry[next_pending_n] = peaks[p].raw_y;
				next_pending_nx[next_pending_n] = peaks[p].nx;
				next_pending_ny[next_pending_n] = peaks[p].ny;
				next_pending_pw[next_pending_n] = peaks[p].peak_w;
				next_pending_n++;
			}
			continue;
		}
		for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
			if (!g_vt.contacts[id].down && !slot_matched[id]) {
				slot_matched[id] = true;
				g_vt.contacts[id].down = true;
				g_vt.contacts[id].seen = true;
				g_vt.contacts[id].x = peaks[p].nx;
				g_vt.contacts[id].y = peaks[p].ny;
				g_vt.stats.active_mask |= (1u << id);
				vt_touch_post(VENICE_HAKIOS_TOUCH_DOWN, id, peaks[p].nx, peaks[p].ny);
				vt_log_pt_transition("DOWN", id, peaks[p].raw_x, peaks[p].raw_y,
				                     peaks[p].nx, peaks[p].ny, (uint8_t)n_peaks);
				g_vt.stats.events_down++;
				g_vt.stats.touch_posts++;
				struct gt9926_contact *c = &parsed.contacts[parsed.count++];
				c->id = (uint8_t)id;
				c->kind = 0u;
				c->raw_x = peaks[p].raw_x;
				c->raw_y = peaks[p].raw_y;
				c->width = peaks[p].peak_w;
				break;
			}
		}
	}
	vt_zero(g_vt.v32_pending, sizeof(g_vt.v32_pending));
	g_vt.v32_pending_n = next_pending_n;
	for (uint32_t j = 0u; j < next_pending_n; j++) {
		g_vt.v32_pending[j].valid = true;
		g_vt.v32_pending[j].br = next_pending_br[j];
		g_vt.v32_pending[j].bc = next_pending_bc[j];
		g_vt.v32_pending[j].raw_x = next_pending_rx[j];
		g_vt.v32_pending[j].raw_y = next_pending_ry[j];
		g_vt.v32_pending[j].nx = next_pending_nx[j];
		g_vt.v32_pending[j].ny = next_pending_ny[j];
		g_vt.v32_pending[j].peak_w = next_pending_pw[j];
	}
	bool any_up = false;
	for (uint32_t id = 0u; id < GT9926_THP_MAX_PEAKS; id++) {
		if (g_vt.contacts[id].down && !g_vt.contacts[id].seen) {
			g_vt.contacts[id].down = false;
			g_vt.stats.active_mask &= ~(1u << id);
			vt_touch_post(VENICE_HAKIOS_TOUCH_UP, id,
			              g_vt.contacts[id].x, g_vt.contacts[id].y);
			vt_log_pt_transition("UP", id, 0u, 0u,
			                     g_vt.contacts[id].x, g_vt.contacts[id].y, (uint8_t)n_peaks);
			g_vt.stats.events_up++;
			g_vt.stats.touch_posts++;
			any_up = true;
		}
	}

	if (g_vt.stats.active_mask == 0u) {
		g_vt.v21_track = false;
	}
	g_vt.stats.reports++;
	g_vt.stats.raw_touch_num = n_peaks;
	if (n_peaks > g_vt.stats.max_raw_touch_num) {
		g_vt.stats.max_raw_touch_num = n_peaks;
	}
	g_vt.stats.last_believed_us = now_us;
	if (parsed.count > 0u || any_up) {
		uint8_t saved_fm = g_vt.cfg.flip_mask;
		g_vt.cfg.flip_mask = flip_mask;
		vt_emit_hid_snapshot(&parsed);
		g_vt.cfg.flip_mask = saved_fm;
	}

	/* Continuous per-cell background tracking (only for raw mutual cap; DSP mdiff has base=0 exact) */
	if (!is_mdiff) {
		for (uint32_t r = 0u; r < drv; r++) {
			for (uint32_t c = 0u; c < sen; c++) {
				uint32_t idx = r * sen + c;
				if (g_vt.thp_suppressed[idx] != 0u) {
					continue;
				}
				int32_t ad = g_vt.thp_delta_buf[idx];
				if (ad < 0) ad = -ad;
				if (ad < (th / 2)) {
					int32_t orig_val = g_vt.thp_delta_buf[idx] + row_med[r] + (g_vt.thp_base_q4[idx] / 16);
					g_vt.thp_base_q4[idx] += ((orig_val * 16) - g_vt.thp_base_q4[idx]) / 32;
				}
			}
		}
	}

	int32_t peak_abs = max_pos > max_neg ? max_pos : max_neg;
	bool interesting = (parsed.count > 0u || peak_abs >= th) && g_vt.thp_touch_logs < 12u;
	if (interesting) {
		g_vt.thp_touch_logs++;
	}
	if ((g_vt.thp_cal_frames == GT9926_THP_CAL_FRAMES + 1u ||
	     (g_vt.thp_frames_ok % 200u) == 0u || interesting) &&
	    g_vt.thp_logs < 28u) {
		g_vt.thp_logs++;
		uint32_t pr = (pol == 2u) ? neg_r : pos_r;
		uint32_t pc = (pol == 2u) ? neg_c : pos_c;
		char line[256];
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-THP: f=%u seq=%u flen=%u ck=%u us=%u min=%d max=%d pos=%d neg=%d@(%u,%u) nf=%d th=%d pol=%u n=%u recal=%u sdrop=%u rdrop=%u posts=%u\n",
		         g_vt.thp_frames_ok, (unsigned int)seq, (unsigned int)flen, ck_ok ? 1u : 0u,
		         g_vt.thp_last_read_us, min_v, max_v, max_pos, max_neg,
		         pr, pc, g_vt.thp_noise_floor, th, (unsigned int)pol,
		         (unsigned int)parsed.count,
		         g_vt.thp_recal_count, g_vt.thp_single_cell_drops,
		         g_vt.thp_row_tear_drops,
		         g_vt.stats.touch_posts);
		vt_log_str(line);
	}
}

static int
vt_thp_poll_once(uint64_t now_us, bool irq_asserted)
{
	uint32_t drv = 0u, sen = 0u, fhdr_len = 0u;
	vt_thp_get_geometry(&drv, &sen, &fhdr_len);
	uint32_t cells = drv * sen;
	uint8_t fhdr[32];
	const uint8_t zero = 0u;

	uint32_t rd_hdr_len = (g_vt.thp_loc_done && fhdr_len > 8u) ? 8u : fhdr_len;
	(void)irq_asserted;
	vt_zero(fhdr, sizeof(fhdr));
	int err = vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.info.frame_addr, fhdr, rd_hdr_len,
	                                   g_vt.thp_bb_mode);
	if (err != VENICE_TOUCH_OK) {
		g_vt.stats.spi_errors++;
		g_vt.stats.consecutive_fails++;
		if (g_vt.stats.consecutive_fails >= VENICE_TOUCH_MAX_READ_FAILS) {
			venice_touch_release_all(now_us);
		}
		return err;
	}
	g_vt.stats.consecutive_fails = 0u;

	bool ready = ((fhdr[0] & 0x80u) != 0u) ||
	             (g_vt.thp_has_seq && fhdr[1] != g_vt.thp_last_seq && !vt_bytes_all_blank(fhdr, fhdr_len));
	if (!ready) {
		g_vt.thp_stalls++;
		if (g_vt.cfg.allow_spi_writes) {
			if (g_vt.thp_stalls == 20u && g_vt.thp_kicks == 0u) {
				const uint8_t kick81 = 0x81u;
				uint8_t ack = 0u;
				if (g_vt.info.cmd_addr != 0u) {
					g_vt.raw_cmd_attempted = true;
					g_vt.raw_cmd_rc = vt_brl_send_cmd(&g_vt.cfg, g_vt.info.cmd_addr,
					                                  GT9926_CMD_HTC_TOUCH_RAW, &kick81, 1u, &ack);
					g_vt.raw_cmd_ack = ack;
				}
				(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
				                           g_vt.thp_bb_mode);
				g_vt.thp_kicks++;
			} else if (g_vt.thp_stalls == 45u && g_vt.thp_kicks == 1u) {
				const uint8_t kick01 = 0x01u;
				uint8_t ack = 0u;
				if (g_vt.info.cmd_addr != 0u) {
					g_vt.raw_cmd_attempted = true;
					g_vt.raw_cmd_rc = vt_brl_send_cmd(&g_vt.cfg, g_vt.info.cmd_addr,
					                                  GT9926_CMD_HTC_TOUCH_RAW, &kick01, 1u, &ack);
					g_vt.raw_cmd_ack = ack;
				}
				(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
				                           g_vt.thp_bb_mode);
				g_vt.thp_kicks++;
			} else if (g_vt.thp_stalls == 70u && g_vt.thp_kicks == 2u) {
				(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
				                           g_vt.thp_bb_mode);
				g_vt.thp_kicks++;
			}
		}
		if (g_vt.stats.active_mask != 0u &&
		    now_us >= g_vt.stats.last_believed_us &&
		    (now_us - g_vt.stats.last_believed_us) >= VENICE_TOUCH_SILENT_MOST_US) {
			venice_touch_release_all(now_us);
		}
		return VENICE_TOUCH_OK;
	}

	g_vt.thp_stalls = 0u;
	uint16_t flen = gt9926_rd_le16(fhdr + 3u);
	uint32_t mat_bytes = cells * 2u;
	bool hdr_ok = false;
	if (g_vt.thp_loc_done) {
		/* Post-locate: accept async-updating MCU headers as long as ready & flen matches expected_flen;
		 * 16-byte header checksum caused ~42% needless drops on R624 while matrix tears are caught downstream. */
		bool flen_ok = (g_vt.thp_expected_flen != 0u) ?
		               (flen == g_vt.thp_expected_flen) :
		               ((uint32_t)flen >= fhdr_len + mat_bytes + 4u && (uint32_t)flen <= GT9926_THP_MAX_FRAME_LEN);
		if (!flen_ok) {
			vt_udelay(300u);
			g_vt.thp_hdr_retries++;
			if (vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.info.frame_addr, fhdr, rd_hdr_len,
			                             g_vt.thp_bb_mode) == VENICE_TOUCH_OK) {
				flen = gt9926_rd_le16(fhdr + 3u);
				flen_ok = (g_vt.thp_expected_flen != 0u) ?
				          (flen == g_vt.thp_expected_flen) :
				          ((uint32_t)flen >= fhdr_len + mat_bytes + 4u && (uint32_t)flen <= GT9926_THP_MAX_FRAME_LEN);
			}
		}
		hdr_ok = flen_ok;
	} else {
		hdr_ok = gt9926_checksum_ok(fhdr, fhdr_len);
	}
	if ((uint32_t)flen < fhdr_len + mat_bytes + 4u || (uint32_t)flen > GT9926_THP_MAX_FRAME_LEN ||
	    (g_vt.thp_loc_done && !hdr_ok)) {
		g_vt.thp_frames_bad_hdr++;
		g_vt.stats.bad_reports++;
		g_vt.stats.bad_hdr_cksum++;
		g_vt.stats.drop_reason = VENICE_TOUCH_DROP_HDR_CKSUM;
		if (g_vt.cfg.allow_spi_writes) {
			(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
			                           g_vt.thp_bb_mode);
		}
		return VENICE_TOUCH_ERR_IO;
	}

	if (!g_vt.thp_loc_done) {
		uint64_t t0 = vt_now_us();
		err = vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.info.frame_addr, g_vt.thp_frame_buf,
		                               flen, g_vt.thp_bb_mode);
		uint64_t t1 = vt_now_us();
		g_vt.thp_last_read_us = t1 >= t0 ? (uint32_t)(t1 - t0) : 0u;
		if (err != VENICE_TOUCH_OK) {
			g_vt.stats.spi_errors++;
			return err;
		}
		if (g_vt.cfg.allow_spi_writes) {
			(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
			                           g_vt.thp_bb_mode);
		}
		hdr_ok = gt9926_checksum_ok(g_vt.thp_frame_buf, fhdr_len);
		g_vt.thp_last_seq = g_vt.thp_frame_buf[1];
		g_vt.thp_has_seq = true;
		vt_copy(g_vt.stats.last_hdr, g_vt.thp_frame_buf, GT9926_REPORT_HDR_LEN);
		bool ck_ok = vt_thp_u16_checksum_ok(g_vt.thp_frame_buf, flen);
		g_vt.v33_ck_hdr_tot++;
		if (hdr_ok) g_vt.v33_ck_hdr_ok++;
		g_vt.v33_ck_body_tot++;
		if (ck_ok) g_vt.v33_ck_body_ok++;
		vt_thp_log_and_select_src(flen, fhdr_len, cells, hdr_ok, ck_ok);
		if (!hdr_ok) {
			g_vt.thp_frames_bad_hdr++;
			g_vt.stats.bad_reports++;
			g_vt.stats.bad_hdr_cksum++;
			g_vt.stats.drop_reason = VENICE_TOUCH_DROP_HDR_CKSUM;
			return VENICE_TOUCH_ERR_IO;
		}
		const uint8_t *mat_ptr = g_vt.thp_frame_buf + g_vt.thp_mat_off;
		if (g_vt.thp_active_src == 2u && g_vt.info.mutual_addr != 0u) {
			if (vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.info.mutual_addr, g_vt.thp_frame_buf,
			                             mat_bytes, g_vt.thp_bb_mode) == VENICE_TOUCH_OK) {
				mat_ptr = g_vt.thp_frame_buf;
			}
		} else if (g_vt.thp_active_src == 3u && g_vt.ic_mutual_diff_addr != 0u) {
			err = vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.ic_mutual_diff_addr, g_vt.thp_frame_buf,
			                              mat_bytes, g_vt.thp_bb_mode);
			if (err != VENICE_TOUCH_OK) {
				/* Never interpret the frame header as a zero-baseline map. */
				g_vt.stats.spi_errors++;
				return err;
			}
			mat_ptr = g_vt.thp_frame_buf;
		} else if (g_vt.thp_active_src == 4u) {
			g_vt.thp_frames_ok++;
			return VENICE_TOUCH_OK;
		}
		g_vt.thp_frames_ok++;
		vt_thp_process_matrix(mat_ptr, drv, sen, g_vt.thp_last_seq, flen, ck_ok, now_us);
		return VENICE_TOUCH_OK;
	}

	if (!hdr_ok) {
		g_vt.thp_frames_bad_hdr++;
		g_vt.stats.bad_reports++;
		g_vt.stats.bad_hdr_cksum++;
		g_vt.stats.drop_reason = VENICE_TOUCH_DROP_HDR_CKSUM;
		if (g_vt.cfg.allow_spi_writes) {
			(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
			                           g_vt.thp_bb_mode);
		}
		return VENICE_TOUCH_ERR_IO;
	}

	if (g_vt.thp_active_src == 4u) {
		uint32_t sd_len = (drv + sen) * 2u;
		if (g_vt.ic_self_diff_addr != 0u && sd_len <= sizeof(g_vt.thp_frame_buf)) {
			(void)vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.ic_self_diff_addr, g_vt.thp_frame_buf,
			                               sd_len, g_vt.thp_bb_mode);
		}
		if (g_vt.cfg.allow_spi_writes) {
			(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
			                           g_vt.thp_bb_mode);
		}
		g_vt.thp_last_seq = fhdr[1];
		g_vt.thp_has_seq = true;
		vt_copy(g_vt.stats.last_hdr, fhdr, GT9926_REPORT_HDR_LEN);
		g_vt.thp_frames_ok++;
		return VENICE_TOUCH_OK;
	}

	uint32_t src_addr = g_vt.info.frame_addr + (uint32_t)g_vt.thp_mat_off;
	if (g_vt.thp_active_src == 2u && g_vt.info.mutual_addr != 0u) {
		src_addr = g_vt.info.mutual_addr;
	} else if (g_vt.thp_active_src == 3u && g_vt.ic_mutual_diff_addr != 0u) {
		src_addr = g_vt.ic_mutual_diff_addr;
	}

	/* v47 Tier 2: atomic full-frame 0x10400 read (~1,986 B) over 9.6 MHz gpi_dma4 SPI DMA
	 * with U8_LE header + U16_LE body checksum + seq verification and bounded retry BEFORE ACK. */
	if (g_vt.gpi_dma_active && g_vt.thp_loc_done &&
	    flen <= sizeof(g_vt.thp_frame_buf) &&
	    (uint32_t)flen + GT9926_SPI_READ_HDR_LEN <= VENICE_GPI_DMA_BUF_LEN) {
		uint32_t max_retries = g_vt.v47_dma_retries_cfg;
		if (max_retries > GT9926_THP_DMA_MAX_RETRIES) {
			max_retries = GT9926_THP_DMA_MAX_RETRIES;
		}
		bool d_hdr_ok = false, d_body_ok = false, seq_match = false;
		uint8_t dma_seq = fhdr[1];
		uint64_t t0d = vt_now_us();
		for (uint32_t attempt = 0u; attempt <= max_retries; attempt++) {
			if (attempt > 0u) {
				g_vt.gpi_dma_ck_retries++;
				vt_udelay(150u);
			}
			err = vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.info.frame_addr,
			                               g_vt.thp_frame_buf, flen, g_vt.thp_bb_mode);
			if (err != VENICE_TOUCH_OK) {
				if (attempt == max_retries) {
					g_vt.thp_last_read_us = (uint32_t)(vt_now_us() >= t0d ? (vt_now_us() - t0d) : 0u);
					if (g_vt.cfg.allow_spi_writes) {
						(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
						                           g_vt.thp_bb_mode);
					}
					g_vt.stats.spi_errors++;
					return err;
				}
				continue;
			}
			d_hdr_ok = thp_v33_checksum_u8_ok(g_vt.thp_frame_buf, fhdr_len);
			d_body_ok = thp_v33_checksum_u16_ok(g_vt.thp_frame_buf, flen);
			dma_seq = g_vt.thp_frame_buf[1];
			seq_match = (dma_seq == fhdr[1]);
			if (!seq_match) {
				g_vt.gpi_dma_seq_mismatch++;
			}
			if (d_hdr_ok && d_body_ok) {
				if (attempt > 0u) {
					g_vt.gpi_dma_ck_retry_ok++;
				}
				break;
			}
		}
		uint64_t t1d = vt_now_us();
		g_vt.thp_last_read_us = t1d >= t0d ? (uint32_t)(t1d - t0d) : 0u;
		g_vt.scan_bytes = (uint32_t)flen + GT9926_SPI_READ_HDR_LEN;
		g_vt.v33_ck_hdr_tot++;
		g_vt.gpi_dma_ck_hdr_tot++;
		if (d_hdr_ok) { g_vt.v33_ck_hdr_ok++; g_vt.gpi_dma_ck_hdr_ok++; }
		g_vt.v33_ck_body_tot++;
		g_vt.gpi_dma_ck_body_tot++;
		if (d_body_ok) { g_vt.v33_ck_body_ok++; g_vt.gpi_dma_ck_body_ok++; }
		if (!d_hdr_ok || !d_body_ok) {
			/* Checksum failed after retries: ACK frame now so MCU does not stall. */
			if (g_vt.cfg.allow_spi_writes) {
				(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
				                           g_vt.thp_bb_mode);
			}
			if (!d_hdr_ok && !d_body_ok) {
				g_vt.gpi_dma_ck_both_bad++;
			}
			if (g_vt.gpi_dma_bad_logs < 4u) {
				char bline[200];
				snprintf(bline, sizeof(bline),
				         "VENICE-TOUCH-DMA-BAD: seq0=%u seq1=%u flen=%u h=%u b=%u retry=%u "
				         "hdr=%02x%02x%02x%02x%02x%02x%02x%02x\n",
				         (unsigned)fhdr[1], (unsigned)dma_seq, (unsigned)flen,
				         d_hdr_ok ? 1u : 0u, d_body_ok ? 1u : 0u, max_retries,
				         g_vt.thp_frame_buf[0], g_vt.thp_frame_buf[1],
				         g_vt.thp_frame_buf[2], g_vt.thp_frame_buf[3],
				         g_vt.thp_frame_buf[4], g_vt.thp_frame_buf[5],
				         g_vt.thp_frame_buf[6], g_vt.thp_frame_buf[7]);
				vt_log_str(bline);
				g_vt.gpi_dma_bad_logs++;
			}
			g_vt.thp_frames_bad_cksum++;
			g_vt.stats.bad_reports++;
			if (!d_hdr_ok) g_vt.stats.bad_hdr_cksum++;
			else g_vt.stats.bad_body_cksum++;
			return VENICE_TOUCH_ERR_IO;
		}
		uint8_t validated_hdr[GT9926_REPORT_HDR_LEN];
		vt_copy(validated_hdr, g_vt.thp_frame_buf, GT9926_REPORT_HDR_LEN);
		const uint8_t *mat_ptr = g_vt.thp_frame_buf + g_vt.thp_mat_off;
		int mdiff_err = VENICE_TOUCH_OK;
		if (g_vt.thp_active_src == 3u && g_vt.ic_mutual_diff_addr != 0u &&
		    mat_bytes + GT9926_SPI_READ_HDR_LEN <= VENICE_GPI_DMA_BUF_LEN) {
			/* v55: read 0x110dc BEFORE ACKing 0x10400 so the MCU holds the frame
			 * buffer stable for this sequence number (eliminates post-ACK tearing). */
			mdiff_err = vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.ic_mutual_diff_addr,
			                                     g_vt.thp_frame_buf, mat_bytes, g_vt.thp_bb_mode);
			mat_ptr = g_vt.thp_frame_buf;
		}
		if (g_vt.cfg.allow_spi_writes) {
			(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
			                           g_vt.thp_bb_mode);
		}
		if (mdiff_err != VENICE_TOUCH_OK) {
			g_vt.stats.spi_errors++;
			return mdiff_err;
		}
		g_vt.thp_last_seq = dma_seq;
		g_vt.thp_has_seq = true;
		g_vt.v33_last_seq_torn = false;
		vt_copy(g_vt.stats.last_hdr, validated_hdr, GT9926_REPORT_HDR_LEN);
		g_vt.thp_frames_ok++;
		g_vt.scan_n++;
		g_vt.scan_us += g_vt.thp_last_read_us;
		g_vt.scan_bus += g_vt.scan_bytes;
		g_vt.v21_full++;
		g_vt.v21_run = 0u;
		g_vt.v55_full_scan_cnt++;
		g_vt.v21_full_us = g_vt.thp_last_read_us;
		vt_thp_process_matrix(mat_ptr, drv, sen, g_vt.thp_last_seq, flen, d_body_ok, now_us);
		/* v55: rate-limit healthy periodic GPIDMA summaries (f=32, 200, then every 2000)
		 * so cold-boot logs do not wrap the 64 KiB CDC ring; print immediately on any
		 * new error, SMMU fault, retry, checksum failure, or fallback transition. */
		bool gpi_anomaly = (g_vt.gpi_dma_errs != g_vt.v55_gpi_log_errs ||
		                    g_vt.gpi_dma_sgfsr != g_vt.v55_gpi_log_sgfsr ||
		                    g_vt.gpi_dma_cbfsr != g_vt.v55_gpi_log_cbfsr ||
		                    g_vt.gpi_dma_ck_both_bad != g_vt.v55_gpi_log_both_bad ||
		                    g_vt.gpi_dma_ck_retries != g_vt.v55_gpi_log_retries ||
		                    g_vt.gpi_dma_fallback != g_vt.v55_gpi_log_fallback);
		if (gpi_anomaly || g_vt.thp_frames_ok == 32u || g_vt.thp_frames_ok == 200u ||
		    (g_vt.thp_frames_ok % 2000u) == 0u) {
			g_vt.v55_gpi_log_errs = g_vt.gpi_dma_errs;
			g_vt.v55_gpi_log_sgfsr = g_vt.gpi_dma_sgfsr;
			g_vt.v55_gpi_log_cbfsr = g_vt.gpi_dma_cbfsr;
			g_vt.v55_gpi_log_both_bad = g_vt.gpi_dma_ck_both_bad;
			g_vt.v55_gpi_log_retries = g_vt.gpi_dma_ck_retries;
			g_vt.v55_gpi_log_fallback = g_vt.gpi_dma_fallback;
			vt_gpi_log_summary();
		}
		return VENICE_TOUCH_OK;
	}

	uint64_t t0 = vt_now_us();
	enum vt_scan_kind kind = VT_FULL;
	g_vt.scan_bytes = mat_bytes + GT9926_SPI_READ_HDR_LEN;
	uint8_t seq_used = fhdr[1];
	bool seq_torn = false;
	if (g_vt.thp_active_src == 3u && g_vt.ic_mutual_diff_addr) {
		for (uint32_t attempt = 0u; attempt < 2u; attempt++) {
			err = vt_scan_matrix(src_addr, drv, sen, &kind);
			if (err != VENICE_TOUCH_OK) {
				break;
			}
			uint8_t hdr_post[2] = { 0u, seq_used };
			int perr = vt_gt9926_read_bulk_mode(&g_vt.cfg, g_vt.info.frame_addr,
			                                    hdr_post, sizeof(hdr_post), g_vt.thp_bb_mode);
			if (perr != VENICE_TOUCH_OK) {
				err = perr;
				break;
			}
			if (hdr_post[1] == seq_used) {
				seq_torn = false;
				break;
			}
			/* MCU updated frame mid-read: always record tear.
			 * v39: retry once ONLY for fast VT_ROI (~6 ms < 8.3 ms active period).
			 * For VT_SPARSE (~21 ms) or VT_FULL (~33 ms), break immediately and let
			 * the downstream 5-layer anti-phantom stack handle the torn matrix. */
			g_vt.v32_seq_tears++;
			seq_used = hdr_post[1];
			seq_torn = true;
			if (kind != VT_ROI) {
				break;
			}
			if (attempt == 0u) {
				g_vt.v37_seq_retries++;
			}
		}
	} else {
		err = vt_gt9926_read_bulk_mode(&g_vt.cfg, src_addr, g_vt.thp_frame_buf,
		                               mat_bytes, g_vt.thp_bb_mode);
	}
	uint64_t t1 = vt_now_us();
	g_vt.thp_last_read_us = t1 >= t0 ? (uint32_t)(t1 - t0) : 0u;
	if (err != VENICE_TOUCH_OK) {
		g_vt.stats.spi_errors++;
		return err;
	}
	if (g_vt.cfg.allow_spi_writes) {
		(void)vt_gt9926_write_mode(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u,
		                           g_vt.thp_bb_mode);
	}
	g_vt.thp_last_seq = seq_used;
	g_vt.thp_has_seq = true;
	vt_copy(g_vt.stats.last_hdr, fhdr, GT9926_REPORT_HDR_LEN);
	g_vt.v33_last_seq_torn = seq_torn;
	if (seq_torn) {
		g_vt.thp_torn_drops++;
	}
	g_vt.thp_frames_ok++;
	g_vt.scan_n++;
	g_vt.scan_us += g_vt.thp_last_read_us;
	g_vt.scan_bus += g_vt.scan_bytes;
	if (kind == VT_SPARSE) {
		g_vt.sparse_n++;
		g_vt.sparse_us = g_vt.thp_last_read_us;
	} else if (kind == VT_ROI) {
		g_vt.scan_roi_n++;
		g_vt.scan_roi_us += g_vt.thp_last_read_us;
		g_vt.v21_roi++;
		g_vt.v21_roi_us = g_vt.thp_last_read_us;
	} else {
		g_vt.v21_full++;
		g_vt.v21_full_us = g_vt.thp_last_read_us;
	}
	if (g_vt.thp_frames_ok == 32u || g_vt.thp_frames_ok % 200u == 0u) {
		char line[224];
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-V21: full=%u/%uus roi=%u/%uus expand=%u confirm=%u reject=%u stale=%u down=%u move=%u up=%u mask=0x%x\n",
		         g_vt.v21_full, g_vt.v21_full_us, g_vt.v21_roi, g_vt.v21_roi_us,
		         g_vt.v21_expand, g_vt.v21_checked, g_vt.v21_rejected, g_vt.v21_stale,
		         g_vt.stats.events_down, g_vt.stats.events_move, g_vt.stats.events_up, g_vt.stats.active_mask);
		vt_log_str(line);
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-V22: checked=%u pass=%u fail=%u budget=%u weak=%u strong=%u held=%u\n",
		         g_vt.v21_checked, g_vt.v22_pass, g_vt.v21_rejected, g_vt.v22_budget,
		         g_vt.v22_weak, g_vt.v22_strong, g_vt.v22_quiet);
		vt_log_str(line);
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-V23: sparse=%u/%uus n=%u avg_us=%u avg_bytes=%u box_n=%u box_us=%u continued=%u split=%u\n",
		         g_vt.sparse_n, g_vt.sparse_us, g_vt.scan_n, g_vt.scan_us / g_vt.scan_n,
		         g_vt.scan_bus / g_vt.scan_n, g_vt.scan_roi_n,
		         g_vt.scan_roi_n ? g_vt.scan_roi_us / g_vt.scan_roi_n : 0u,
		         g_vt.swipe_continued, g_vt.swipe_split);
		vt_log_str(line);
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-V32: seq_tear=%u deb_drop=%u pend=%u\n",
		         g_vt.v32_seq_tears, g_vt.v32_debounce_drops, g_vt.v32_pending_n);
		vt_log_str(line);
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-THP-V33: seq_tear=%u tear_fix=%u ck_hdr=%u/%u ck_body=%u/%u nf=%d th_up=%d th_dn=%d ccl_drop=(row:%u,spk:%u,ene:%u,palm:%u,edge:%u) deb_drop=%u\n",
		         g_vt.v32_seq_tears, g_vt.v33_drops.tear_fix,
		         g_vt.v33_ck_hdr_ok, g_vt.v33_ck_hdr_tot,
		         g_vt.v33_ck_body_ok, g_vt.v33_ck_body_tot,
		         g_vt.v33_mad_nf, g_vt.v33_th_up, g_vt.v33_th_dn,
		         g_vt.v33_drops.row, g_vt.v33_drops.spk, g_vt.v33_drops.ene,
		         g_vt.v33_drops.palm, g_vt.v33_drops.edge, g_vt.v32_debounce_drops);
		vt_log_str(line);
		vt_gpi_log_summary();
		g_vt.scan_n = g_vt.scan_us = g_vt.scan_bus = g_vt.scan_roi_n = g_vt.scan_roi_us = 0u;
	}
	if (!g_vt.thp_mdiff_mid_logged && g_vt.thp_frames_ok == 500u) {
		g_vt.thp_mdiff_mid_logged = true;
		int16_t mdiff[8], sdiff[8];
		(void)vt_thp_read_samples_8(g_vt.ic_mutual_diff_addr, mdiff);
		(void)vt_thp_read_samples_8(g_vt.ic_self_diff_addr, sdiff);
		char mline[256];
		snprintf(mline, sizeof(mline),
		         "VENICE-TOUCH-THP-MDIFF: f=500 mdiff=%d,%d,%d,%d,%d,%d,%d,%d sdiff=%d,%d,%d,%d,%d,%d,%d,%d\n",
		         (int)mdiff[0], (int)mdiff[1], (int)mdiff[2], (int)mdiff[3],
		         (int)mdiff[4], (int)mdiff[5], (int)mdiff[6], (int)mdiff[7],
		         (int)sdiff[0], (int)sdiff[1], (int)sdiff[2], (int)sdiff[3],
		         (int)sdiff[4], (int)sdiff[5], (int)sdiff[6], (int)sdiff[7]);
		vt_log_str(mline);
	}
	vt_thp_process_matrix(g_vt.thp_frame_buf, drv, sen, g_vt.thp_last_seq, flen, !seq_torn, now_us);
	return VENICE_TOUCH_OK;
}

static int
vt_poll_once_body(uint64_t now_us)
{
	const uint32_t first_len = GT9926_REPORT_HDR_LEN + 2u * GT9926_POINT_BYTES + GT9926_CHECKSUM_LEN;
	const uint8_t zero = 0u;
	size_t total_len = first_len;
	int err;

	if (!g_vt.initialized || g_vt.leaving || !g_vt.info.chip_ready ||
	    g_vt.info.touch_addr == 0u) {
		return VENICE_TOUCH_ERR_NODEV;
	}

	bool irq_asserted = false;
	g_vt.stats.polls++;
	vt_lp_sync_and_dispatch_wake(now_us);
	if (g_vt.stats.polls == 100u ||
	    (g_vt.stats.polls >= 400u && (g_vt.stats.polls % 400u) == 0u)) {
		vt_health_audit_and_recover(now_us, true);
	}
	if (g_vt.tlmm_va != 0u && g_vt.cfg.tlmm_phys != 0u) {
		uint32_t irq_cfg_tmp = 0u;
		uint32_t irq_io_tmp = 0u;
		vt_read_tlmm_pin(&g_vt.cfg, g_vt.cfg.gpio_int, &irq_cfg_tmp, &irq_io_tmp);
		if ((irq_io_tmp & 1u) == 0u) {
			g_vt.stats.irq_cnt++;
			irq_asserted = true;
		}
	}
	if (g_vt.thp_enabled && g_vt.info.frame_addr != 0u) {
		int status = vt_thp_poll_once(now_us, irq_asserted);
		/* A run of torn matrices or failed transfers must not hold HID down. */
		if (g_vt.stats.active_mask != 0u && now_us >= g_vt.stats.last_believed_us &&
		    now_us - g_vt.stats.last_believed_us >= VENICE_TOUCH_SILENT_MOST_US) {
			g_vt.v21_stale++;
			g_vt.v21_track = false;
			venice_touch_release_all(now_us);
		}
		return status;
	}
	vt_zero(g_vt.report_buf, sizeof(g_vt.report_buf));
	err = vt_gt9926_read(&g_vt.cfg, g_vt.info.touch_addr, g_vt.report_buf, first_len);
	if (err != VENICE_TOUCH_OK) {
		g_vt.stats.spi_errors++;
		g_vt.stats.consecutive_fails++;
		if (g_vt.stats.consecutive_fails >= VENICE_TOUCH_MAX_READ_FAILS) {
			venice_touch_release_all(now_us);
		}
		return err;
	}
	g_vt.stats.consecutive_fails = 0u;

	if (g_vt.report_buf[0] == 0u) {
		g_vt.stats.consecutive_bad_irq = 0u;
		if (irq_asserted) {
			g_vt.stats.zero_irq_streak++;
			/* One-shot bounded re-assert of 0x90{0}+0x91{coord_val} if GPIO 158 IRQ is LOW while touch_addr reads 0x00 */
			if (g_vt.stats.zero_irq_streak >= GT9926_ZERO_IRQ_REASSERT_THRESH &&
			    g_vt.stats.coord_reasserts == 0u &&
			    g_vt.cfg.allow_spi_writes && g_vt.info.cmd_addr != 0u) {
				vt_enable_touch_coord_mode(&g_vt.cfg);
				g_vt.stats.coord_reasserts++;
				g_vt.info.coord_cmd_reasserts = (uint8_t)g_vt.stats.coord_reasserts;
				g_vt.stats.zero_irq_streak = 0u;
			}
		} else {
			g_vt.stats.zero_irq_streak = 0u;
		}
		if (g_vt.stats.active_mask != 0u &&
		    now_us >= g_vt.stats.last_believed_us &&
		    (now_us - g_vt.stats.last_believed_us) >= VENICE_TOUCH_SILENT_MOST_US) {
			venice_touch_release_all(now_us);
		}
		return VENICE_TOUCH_OK;
	}

	g_vt.stats.zero_irq_streak = 0u;
	vt_copy(g_vt.stats.last_hdr, g_vt.report_buf, GT9926_REPORT_HDR_LEN);

	uint8_t count = (uint8_t)(g_vt.report_buf[2] & 0x0fu);
	if ((g_vt.report_buf[0] & GT9926_STATUS_TOUCH) != 0u &&
	    count > 2u && count <= GT9926_MAX_TOUCHES) {
		size_t rest_len = (size_t)count * GT9926_POINT_BYTES + GT9926_CHECKSUM_LEN;
		err = vt_gt9926_read(&g_vt.cfg, g_vt.info.touch_addr + GT9926_REPORT_HDR_LEN,
		                     g_vt.report_buf + GT9926_REPORT_HDR_LEN, rest_len);
		if (err != VENICE_TOUCH_OK) {
			g_vt.stats.spi_errors++;
			return err;
		}
		total_len = GT9926_REPORT_HDR_LEN + rest_len;
	}

	err = venice_touch_ingest_report(g_vt.report_buf, total_len, now_us);
	if (err == VENICE_TOUCH_OK) {
		g_vt.stats.consecutive_bad_irq = 0u;
		/* goodix_core_9926.ko brl_after_event_handler: clear status for every valid non-zero frame */
		if (g_vt.cfg.allow_spi_writes) {
			(void)vt_gt9926_write(&g_vt.cfg, g_vt.info.touch_addr, &zero, 1u);
		}
	} else {
		if (irq_asserted) {
			g_vt.stats.consecutive_bad_irq++;
			/* Unwedge stuck active-low IRQ holding stale/corrupted boot bytes (e.g. 07000800...) */
			if (g_vt.stats.consecutive_bad_irq >= 2u && g_vt.cfg.allow_spi_writes) {
				(void)vt_gt9926_write(&g_vt.cfg, g_vt.info.touch_addr, &zero, 1u);
				g_vt.stats.consecutive_bad_irq = 0u;
			}
		} else {
			g_vt.stats.consecutive_bad_irq = 0u;
		}
	}
	if (err != VENICE_TOUCH_OK && g_vt.stats.active_mask != 0u &&
	    now_us >= g_vt.stats.last_believed_us &&
	    (now_us - g_vt.stats.last_believed_us) >= VENICE_TOUCH_SILENT_MOST_US) {
		venice_touch_release_all(now_us);
	}
	return err;
}

int
venice_touch_poll_once(uint64_t now_us)
{
	/* v55: If a hardware GPIO 158 IRQ arrived and vt_poll_thread did not already
	 * latch its entry timestamp, consume irq_ts_abs/irq_ts_us here so direct callers
	 * and host tests align IOHIDEvent timestamps & 1-Euro dt_us to IRQ arrival. */
	uint64_t eff_now_us = now_us;
	if (!g_vt.frame_ts_from_thread) {
		if (g_vt.irq_hw_active &&
		    __atomic_exchange_n(&g_vt.irq_pending, 0u, __ATOMIC_ACQ_REL) != 0u) {
			uint64_t ev_abs = __atomic_load_n(&g_vt.irq_ts_abs, __ATOMIC_ACQUIRE);
			uint64_t ev_us = __atomic_load_n(&g_vt.irq_ts_us, __ATOMIC_ACQUIRE);
			g_vt.frame_ts_abs = ev_abs;
			g_vt.frame_has_irq_ts = (ev_abs != 0u);
			if (ev_us != 0u) {
				eff_now_us = ev_us;
			}
		} else {
			g_vt.frame_ts_abs = 0u;
			g_vt.frame_has_irq_ts = false;
		}
	}
	int rc = vt_poll_once_body(eff_now_us);
	g_vt.frame_ts_from_thread = false;
	g_vt.frame_has_irq_ts = false;
	g_vt.frame_ts_abs = 0u;
	return rc;
}

static void
vt_log_hid_summary(const struct venice_touch_bridge_stats *st)
{
	char line[256];

	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-HID: hid_adds=%u hid_reports=%u events=%u touch_posts=%u polls=%u irq_cnt=%u bad=%u(h=%u,b=%u) non_t=%u zero_t=%u req=%u raw_n=%u(max=%u) drop=%u(r=%u) hdr=%02x%02x%02x%02x%02x%02x%02x%02x\n",
	         st->hid_adds, st->hid_reports, st->reports, st->touch_posts,
	         st->polls, st->irq_cnt, st->bad_reports, st->bad_hdr_cksum, st->bad_body_cksum,
	         st->non_touch_frames, st->zero_touch_frames, st->reset_requests,
	         st->raw_touch_num, st->max_raw_touch_num, st->dropped_contacts, st->drop_reason,
	         st->last_hdr[0], st->last_hdr[1], st->last_hdr[2], st->last_hdr[3],
	         st->last_hdr[4], st->last_hdr[5], st->last_hdr[6], st->last_hdr[7]);
	vt_log_str(line);
}

/* ========================================================================== */
/* v50: Opt-in GPIO 158 TLMM + PDC + GIC SPI/ESPI IRQ-Woken Dispatch & Audit  */
/* ========================================================================== */

static uint32_t
vt_gpio158_intr_cfg_val(uint32_t orig_icfg, uint32_t trig, bool enable)
{
	/*
	 * SM8950 ("pebble") layout verified from pinctrl-pebble.ko + pinctrl-msm.ko:
	 *   - TARGET_PROC is bits[10:8] (mask 0x700), APPS/KPSS = 3 (0x300).
	 *   - bits[7:5] are NOT TARGET_PROC on SM8950: preserve them untouched!
	 *   - POL_CTL (bit 1, 0x002) MUST be 1 for EDGE_FALLING (and RISING/BOTH/LEVEL_HIGH),
	 *     and 0 for LEVEL_LOW.
	 */
	uint32_t val = orig_icfg;
	val &= ~(VENICE_TLMM_INTR_ENABLE | VENICE_TLMM_INTR_POL_CTL |
	         VENICE_TLMM_INTR_DECT_MASK | VENICE_TLMM_INTR_RAW_STATUS_EN |
	         VENICE_TLMM_INTR_TARGET_MASK);
	val |= VENICE_TLMM_INTR_RAW_STATUS_EN;
	val |= (VENICE_TLMM_INTR_TARGET_APPS << VENICE_TLMM_INTR_TARGET_SHIFT);
	if (trig == VENICE_TOUCH_IRQ_TRIG_LEVEL_LOW) {
		val |= (VENICE_TLMM_INTR_DECT_LEVEL << VENICE_TLMM_INTR_DECT_SHIFT);
	} else {
		val |= (VENICE_TLMM_INTR_DECT_NEGEDGE << VENICE_TLMM_INTR_DECT_SHIFT);
		val |= VENICE_TLMM_INTR_POL_CTL;
	}
	if (enable) {
		val |= VENICE_TLMM_INTR_ENABLE;
	}
	return val;
}

static void
vt_irq_ensure_diag_maps(void)
{
	/* v51/v52: PDC @ 0x0b220000 is EL1-restricted on SM8950 (caused r1025/r1029 early reboot);
	 * GICD @ 0x17000000 is already owned and logged by gic-espi-v2. Only map PDC on explicit opt-in. */
	uint32_t pdc_probe = 0u;
	(void)vt_get_boot_arg_u32("venice_touch_pdc_probe", &pdc_probe);
	if (pdc_probe != 0u && g_vt.pdc_va == 0u) {
		g_vt.pdc_va = vt_map_mmio(VENICE_TOUCH_PHYS_PDC, VENICE_TOUCH_PDC_SIZE);
	}
}

/* v52: PDC v3.2+ (0x30200) safe guard: NEVER reads/writes legacy bank offsets < 0x110. */
static bool
vt_pdc_v32_supported(uint32_t *ver_out)
{
	if (g_vt.pdc_va == 0u) {
		if (ver_out != NULL) {
			*ver_out = 0u;
		}
		return false;
	}
	uint32_t ver = vt_mmio_rd32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, VENICE_PDC_VERSION_REG);
	if (ver_out != NULL) {
		*ver_out = ver;
	}
	return (ver >= VENICE_PDC_VERSION_3_2 && ver != 0xffffffffu);
}

static void
vt_irq_diag_dump(const char *tag, const struct venice_touch_config *cfg)
{
	if (cfg == NULL || cfg->tlmm_phys == 0u || g_vt.tlmm_va == 0u) {
		return;
	}
	vt_irq_ensure_diag_maps();
	uint32_t off = cfg->gpio_int * VENICE_TOUCH_TLMM_STRIDE;
	uint32_t t_cfg  = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_CFG);
	uint32_t t_io   = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INOUT);
	uint32_t t_icfg = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG);
	uint32_t t_ist  = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS);

	uint32_t pdc_pin = VENICE_TOUCH_GPIO158_PDC_PIN;
	uint32_t pdc_ver = 0u, pdc_cfg = 0u;
	if (vt_pdc_v32_supported(&pdc_ver)) {
		pdc_cfg = vt_mmio_rd32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC,
		                       VENICE_PDC_IRQ_CFG(pdc_pin));
	}

	uint32_t g_ctlr = 0u, g_typer = 0u, g_en = 0u, g_pend = 0u, g_act = 0u;
	uint32_t g_ig = 0u, g_gm = 0u, g_prio = 0u, g_ic = 0u, g_rt_lo = 0u, g_rt_hi = 0u;
	if (g_vt.gicd_va != 0u) {
		g_ctlr  = vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0000u);
		g_typer = vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0004u);
		if (g_vt.irq_intid >= 4096u && g_vt.irq_intid <= 5119u) {
			uint32_t idx = g_vt.irq_intid - 4096u;
			uint32_t w = idx / 32u, b = 1u << (idx % 32u);
			g_ig   = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x1000u + 4u * w) & b) ? 1u : 0u;
			g_en   = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x1200u + 4u * w) & b) ? 1u : 0u;
			g_pend = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x1600u + 4u * w) & b) ? 1u : 0u;
			g_act  = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x1a00u + 4u * w) & b) ? 1u : 0u;
			g_prio = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x2000u + 4u * (idx / 4u)) >> ((idx % 4u) * 8u)) & 0xffu;
			g_ic   = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x3000u + 4u * (idx / 16u)) >> ((idx % 16u) * 2u)) & 3u;
			g_gm   = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x3400u + 4u * w) & b) ? 1u : 0u;
			g_rt_lo = vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x8000u + 8u * idx);
			g_rt_hi = vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x8004u + 8u * idx);
		} else if (g_vt.irq_intid >= 32u && g_vt.irq_intid < 1020u) {
			uint32_t id = g_vt.irq_intid;
			uint32_t w = id / 32u, b = 1u << (id % 32u);
			g_ig   = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0080u + 4u * w) & b) ? 1u : 0u;
			g_en   = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0100u + 4u * w) & b) ? 1u : 0u;
			g_pend = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0200u + 4u * w) & b) ? 1u : 0u;
			g_act  = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0300u + 4u * w) & b) ? 1u : 0u;
			g_prio = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0400u + 4u * (id / 4u)) >> ((id % 4u) * 8u)) & 0xffu;
			g_ic   = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0c00u + 4u * (id / 16u)) >> ((id % 16u) * 2u)) & 3u;
			g_gm   = (vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x0d00u + 4u * w) & b) ? 1u : 0u;
			g_rt_lo = vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x6000u + 8u * id);
			g_rt_hi = vt_mmio_rd32(g_vt.gicd_va, VENICE_TOUCH_PHYS_GICD, 0x6004u + 8u * id);
		}
	}

	char line[352];
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-IRQ-DIAG[%s]: pin=%u intid=%u pdc=%u tlmm=(cfg=0x%x io=0x%x icfg=0x%x ist=0x%x) "
	         "pdc126=(ver=0x%x bit=%u cfg=0x%x) "
	         "gicd=(ctlr=0x%x typer=0x%x en=%u pend=%u act=%u ig=%u gm=%u prio=0x%x ic=%u rt=0x%x:%08x) "
	         "hw=%u spur=%u wake=%u hb=%u\n",
	         tag ? tag : "?", cfg->gpio_int, g_vt.irq_intid, g_vt.irq_use_pdc ? 1u : 0u,
	         t_cfg, t_io, t_icfg, t_ist,
	         pdc_ver, (pdc_cfg & VENICE_PDC_IRQ_ENABLE_BIT) ? 1u : 0u, pdc_cfg,
	         g_ctlr, g_typer, g_en, g_pend, g_act, g_ig, g_gm, g_prio, g_ic, g_rt_hi, g_rt_lo,
	         __atomic_load_n(&g_vt.irq_hw_cnt, __ATOMIC_RELAXED),
	         __atomic_load_n(&g_vt.irq_spurious_cnt, __ATOMIC_RELAXED),
	         g_vt.irq_wake_cnt, g_vt.irq_hb_wake_cnt);
	vt_log_str(line);
}

static void
vt_gpio158_irq_audit_ro(const struct venice_touch_config *cfg)
{
	if (g_vt.irq_ro_ran || cfg == NULL || cfg->tlmm_phys == 0u || g_vt.tlmm_va == 0u) {
		return;
	}
	uint32_t off = cfg->gpio_int * VENICE_TOUCH_TLMM_STRIDE;
	g_vt.irq_ro_cfg      = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_CFG);
	g_vt.irq_ro_inout    = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INOUT);
	g_vt.irq_ro_intr_cfg = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG);
	g_vt.irq_ro_intr_st  = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS);
	g_vt.irq_ro_ran = true;

	char line[224];
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-IRQ-RO: pin=%u intid=%u cfg=0x%x io=0x%x icfg=0x%x ist=0x%x\n",
	         cfg->gpio_int, g_vt.irq_intid,
	         g_vt.irq_ro_cfg, g_vt.irq_ro_inout,
	         g_vt.irq_ro_intr_cfg, g_vt.irq_ro_intr_st);
	vt_log_str(line);
}

static void
vt_gpio158_isr(void *ctx, uint32_t intid)
{
	(void)ctx;
	(void)intid;
	if (__atomic_load_n(&g_vt.leaving, __ATOMIC_ACQUIRE) ||
	    g_vt.tlmm_va == 0u || g_vt.cfg.tlmm_phys == 0u) {
		return;
	}
	uint32_t off = g_vt.cfg.gpio_int * VENICE_TOUCH_TLMM_STRIDE;
	uint32_t st = vt_mmio_rd32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS);
	if ((st & VENICE_TLMM_INTR_STATUS_BIT) == 0u) {
		__atomic_fetch_add(&g_vt.irq_spurious_cnt, 1u, __ATOMIC_RELAXED);
		return;
	}
	if (g_vt.irq_trig == VENICE_TOUCH_IRQ_TRIG_LEVEL_LOW) {
		/* Mask in ISR to avoid level storm; poll thread re-enables after SPI drain. */
		uint32_t icfg = vt_mmio_rd32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys,
		                             off + VENICE_TLMM_REG_INTR_CFG);
		vt_mmio_wr32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG,
		             icfg & ~VENICE_TLMM_INTR_ENABLE);
	} else {
		/* W0C clear latched falling-edge interrupt status per pinctrl-msm.c */
		vt_mmio_wr32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS,
		             st & ~VENICE_TLMM_INTR_STATUS_BIT);
	}
	/* v55: Capture hardware GPIO 158 IRQ entry timestamp BEFORE waking poll thread
	 * so IOHIDEvent timestamps and One-Euro dt_us align to IRQ arrival, not SPI end. */
	uint64_t isr_abs = vt_mach_abs_time();
	__atomic_store_n(&g_vt.irq_ts_abs, isr_abs, __ATOMIC_RELEASE);
	__atomic_store_n(&g_vt.irq_ts_us, vt_abs_to_us(isr_abs), __ATOMIC_RELEASE);
	__atomic_fetch_add(&g_vt.irq_hw_cnt, 1u, __ATOMIC_RELAXED);
	if (g_vt.screen_sm_enabled && g_vt.screen_lp_active &&
	    g_vt.irq_use_pdc && intid == VENICE_TOUCH_GPIO158_PDC_INTID) {
		__atomic_store_n(&g_vt.screen_lp_pdc_wake_pending, 1u, __ATOMIC_RELEASE);
	}
	__atomic_store_n(&g_vt.irq_pending, 1u, __ATOMIC_RELEASE);
	vt_irq_wakeup(&g_vt.irq_wait_event);
}

static bool
vt_gpio158_irq_check_latched(void)
{
	if (g_vt.tlmm_va == 0u || g_vt.cfg.tlmm_phys == 0u) {
		return false;
	}
	uint32_t off = g_vt.cfg.gpio_int * VENICE_TOUCH_TLMM_STRIDE;
	uint32_t st = vt_mmio_rd32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS);
	uint32_t io = vt_mmio_rd32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INOUT);
	bool latched = ((st & VENICE_TLMM_INTR_STATUS_BIT) != 0u);
	bool low_now = ((io & 1u) == 0u);
	if (latched && g_vt.irq_tlmm_modified) {
		vt_mmio_wr32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS,
		             st & ~VENICE_TLMM_INTR_STATUS_BIT);
	}
	return latched || low_now;
}

static void __attribute__((unused))
vt_gpio158_irq_rearm_level(void)
{
	if (!g_vt.irq_hw_active || g_vt.irq_trig != VENICE_TOUCH_IRQ_TRIG_LEVEL_LOW ||
	    !g_vt.irq_tlmm_modified || __atomic_load_n(&g_vt.leaving, __ATOMIC_ACQUIRE) ||
	    g_vt.tlmm_va == 0u || g_vt.cfg.tlmm_phys == 0u) {
		return;
	}
	uint32_t off = g_vt.cfg.gpio_int * VENICE_TOUCH_TLMM_STRIDE;
	uint32_t st = vt_mmio_rd32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS);
	vt_mmio_wr32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS,
	             st & ~VENICE_TLMM_INTR_STATUS_BIT);
	uint32_t icfg = vt_mmio_rd32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG);
	vt_mmio_wr32(g_vt.tlmm_va, g_vt.cfg.tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG,
	             icfg | VENICE_TLMM_INTR_ENABLE);
}

static int
vt_gpio158_irq_setup(const struct venice_touch_config *cfg)
{
	if (g_vt.irq_mode == VENICE_TOUCH_IRQ_MODE_OFF) {
		return 0;
	}
	if (cfg == NULL || cfg->tlmm_phys == 0u || g_vt.tlmm_va == 0u || cfg->gpio_int >= 256u) {
		return VENICE_TOUCH_ERR_NODEV;
	}
	vt_gpio158_irq_audit_ro(cfg);
	if (g_vt.irq_mode == VENICE_TOUCH_IRQ_MODE_RO) {
		vt_irq_diag_dump("ro", cfg);
		return 0;
	}

	uint32_t off = cfg->gpio_int * VENICE_TOUCH_TLMM_STRIDE;
	if (!g_vt.irq_tlmm_saved) {
		g_vt.irq_saved_cfg         = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_CFG);
		g_vt.irq_saved_intr_cfg    = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG);
		g_vt.irq_saved_intr_status = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS);
		g_vt.irq_tlmm_saved = true;
	}

	/* Program TLMM INTR_CFG with INTR_ENABLE=0 first, clear any stale status latch. */
	uint32_t icfg_dis = vt_gpio158_intr_cfg_val(g_vt.irq_saved_intr_cfg, g_vt.irq_trig, false);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG, icfg_dis);
	vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS,
	             g_vt.irq_saved_intr_status & ~VENICE_TLMM_INTR_STATUS_BIT);
	g_vt.irq_tlmm_modified = true;

	/* Optional PDC direct-SPI mode (GPIO 158 -> PDC pin 126 -> GIC SPI 382 = INTID 414).
	 * v52: Uses PDC v3.2+ (0x1000 >= 0x30200) per-pin register 0x110 + 4*pin ONLY (BIT(3) enable);
	 * NEVER accesses legacy bank offsets < 0x110. */
	bool pdc_mode = g_vt.irq_use_pdc || (g_vt.irq_intid == VENICE_TOUCH_GPIO158_PDC_INTID);
	g_vt.irq_use_pdc = pdc_mode;
	g_vt.irq_pdc_v32_ok = false;
	g_vt.irq_pdc_version = 0u;
	if (pdc_mode) {
		vt_irq_ensure_diag_maps();
		if (vt_pdc_v32_supported(&g_vt.irq_pdc_version)) {
			uint32_t pdc_pin = VENICE_TOUCH_GPIO158_PDC_PIN;
			uint32_t cfg_off = VENICE_PDC_IRQ_CFG(pdc_pin);
			if (!g_vt.irq_pdc_saved) {
				g_vt.irq_saved_pdc_cfg = vt_mmio_rd32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off);
				g_vt.irq_saved_pdc_en  = (g_vt.irq_saved_pdc_cfg & VENICE_PDC_IRQ_ENABLE_BIT) ? 1u : 0u;
				g_vt.irq_pdc_saved = true;
			}
			uint32_t pdc_type = (g_vt.irq_trig == VENICE_TOUCH_IRQ_TRIG_LEVEL_LOW)
			                    ? VENICE_PDC_TYPE_LEVEL_LOW
			                    : VENICE_PDC_TYPE_EDGE_FALLING;
			/* Prepare trigger type with BIT(3)=0 before attaching GIC handler. */
			vt_mmio_wr32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off,
			             (g_vt.irq_saved_pdc_cfg & ~(7u | VENICE_PDC_IRQ_ENABLE_BIT)) | pdc_type);
			g_vt.irq_pdc_modified = true;
			g_vt.irq_pdc_v32_ok = true;
		}
	}

	/*
	 * GIC trigger polarity:
	 *   - TLMM summary IRQ (GIC_ESPI 272 / INTID 4368): always IRQ_TYPE_LEVEL_HIGH (edge=false).
	 *   - PDC direct SPI (INTID 414): per qcom-pdc.ko gic_type table, EDGE_FALLING -> edge=true,
	 *     LEVEL_LOW -> edge=false.
	 */
	bool gic_edge = pdc_mode && (g_vt.irq_trig == VENICE_TOUCH_IRQ_TRIG_FALLING);
	int rc = vt_irq_spi_attach(g_vt.irq_intid, gic_edge, vt_gpio158_isr, NULL);
	g_vt.irq_attach_rc = rc;
	if (rc == 0) {
		g_vt.irq_gic_attached = true;
		g_vt.irq_hw_active = true;
		g_vt.irq_fallback_latch = false;
		g_vt.irq_last_set_icfg = icfg_dis | VENICE_TLMM_INTR_ENABLE;
		if (g_vt.irq_pdc_modified && g_vt.pdc_va != 0u) {
			uint32_t pdc_pin = VENICE_TOUCH_GPIO158_PDC_PIN;
			uint32_t cfg_off = VENICE_PDC_IRQ_CFG(pdc_pin);
			uint32_t cur_cfg = vt_mmio_rd32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off);
			vt_mmio_wr32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off,
			             cur_cfg | VENICE_PDC_IRQ_ENABLE_BIT);
		}
		vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG,
		             g_vt.irq_last_set_icfg);
	} else {
		/* Clean fallback: keep INTR_ENABLE=0 (never risk an unowned IRQ line), use HW latch. */
		if (g_vt.irq_pdc_modified && g_vt.irq_pdc_saved && g_vt.pdc_va != 0u) {
			uint32_t pdc_pin = VENICE_TOUCH_GPIO158_PDC_PIN;
			uint32_t cfg_off = VENICE_PDC_IRQ_CFG(pdc_pin);
			uint32_t cur_cfg = vt_mmio_rd32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off);
			vt_mmio_wr32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off,
			             cur_cfg & ~VENICE_PDC_IRQ_ENABLE_BIT);
			vt_mmio_wr32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off,
			             g_vt.irq_saved_pdc_cfg);
			g_vt.irq_pdc_modified = false;
			g_vt.irq_pdc_saved = false;
		}
		g_vt.irq_gic_attached = false;
		g_vt.irq_hw_active = false;
		g_vt.irq_fallback_latch = true;
		g_vt.irq_last_set_icfg = icfg_dis;
	}

	char line[256];
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-IRQ: mode=%u pin=%u trig=%u intid=%u pdc=%u attach_rc=%d hw=%u fallback=%s "
	         "poll_ms=%u hb_ms=%u saved_icfg=0x%x set_icfg=0x%x\n",
	         g_vt.irq_mode, cfg->gpio_int, g_vt.irq_trig, g_vt.irq_intid, pdc_mode ? 1u : 0u, rc,
	         g_vt.irq_hw_active ? 1u : 0u,
	         g_vt.irq_fallback_latch ? "tlmm_latch" : "none",
	         g_vt.irq_poll_ms, g_vt.irq_hb_ms,
	         g_vt.irq_saved_intr_cfg, g_vt.irq_last_set_icfg);
	vt_log_str(line);
	vt_irq_diag_dump("attach", cfg);
	return rc;
}

static void
vt_gpio158_irq_teardown(const struct venice_touch_config *cfg)
{
	if (!g_vt.irq_gic_attached && !g_vt.irq_tlmm_modified && !g_vt.irq_pdc_modified) {
		return;
	}
	if (g_vt.irq_gic_attached) {
		/* Disable pin IRQ first so no new edge fires while detaching GIC SPI. */
		if (cfg != NULL && cfg->tlmm_phys != 0u && g_vt.tlmm_va != 0u) {
			uint32_t off = cfg->gpio_int * VENICE_TOUCH_TLMM_STRIDE;
			uint32_t icfg = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys,
			                             off + VENICE_TLMM_REG_INTR_CFG);
			vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG,
			             icfg & ~VENICE_TLMM_INTR_ENABLE);
		}
		if (g_vt.irq_pdc_modified && g_vt.pdc_va != 0u) {
			uint32_t pdc_pin = VENICE_TOUCH_GPIO158_PDC_PIN;
			uint32_t cfg_off = VENICE_PDC_IRQ_CFG(pdc_pin);
			uint32_t cur_cfg = vt_mmio_rd32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off);
			vt_mmio_wr32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off,
			             cur_cfg & ~VENICE_PDC_IRQ_ENABLE_BIT);
		}
		vt_irq_spi_detach(g_vt.irq_intid);
		g_vt.irq_gic_attached = false;
	}
	bool pdc_ok = true;
	if (g_vt.irq_pdc_modified && g_vt.irq_pdc_saved && g_vt.pdc_va != 0u) {
		uint32_t pdc_pin = VENICE_TOUCH_GPIO158_PDC_PIN;
		uint32_t cfg_off = VENICE_PDC_IRQ_CFG(pdc_pin);
		uint32_t cur_cfg = vt_mmio_rd32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off);
		vt_mmio_wr32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off,
		             cur_cfg & ~VENICE_PDC_IRQ_ENABLE_BIT);
		vt_mmio_wr32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off, g_vt.irq_saved_pdc_cfg);
		uint32_t rb_pdc = vt_mmio_rd32(g_vt.pdc_va, VENICE_TOUCH_PHYS_PDC, cfg_off);
		pdc_ok = (rb_pdc == g_vt.irq_saved_pdc_cfg);
		g_vt.irq_pdc_modified = false;
		g_vt.irq_pdc_saved = false;
	}
	g_vt.irq_hw_active = false;
	g_vt.irq_fallback_latch = false;

	uint32_t rb_cfg = 0u, rb_st = 0u;
	bool verified = false;
	if (g_vt.irq_tlmm_modified && g_vt.irq_tlmm_saved &&
	    cfg != NULL && cfg->tlmm_phys != 0u && g_vt.tlmm_va != 0u) {
		uint32_t off = cfg->gpio_int * VENICE_TOUCH_TLMM_STRIDE;
		/*
		 * v50: Restore saved INTR_CFG FIRST (clears INTR_ENABLE and RAW_STATUS_EN),
		 * THEN W0C-clear INTR_STATUS so RAW_STATUS_EN=1 cannot re-latch bit 0 before
		 * readback verification!
		 */
		vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG,
		             g_vt.irq_saved_intr_cfg);
		uint32_t cur_st = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys,
		                               off + VENICE_TLMM_REG_INTR_STATUS);
		vt_mmio_wr32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS,
		             cur_st & ~VENICE_TLMM_INTR_STATUS_BIT);
		rb_cfg = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_CFG);
		rb_st  = vt_mmio_rd32(g_vt.tlmm_va, cfg->tlmm_phys, off + VENICE_TLMM_REG_INTR_STATUS);
		verified = (rb_cfg == g_vt.irq_saved_intr_cfg) &&
		           ((rb_st & VENICE_TLMM_INTR_STATUS_BIT) == 0u) && pdc_ok;
		g_vt.irq_tlmm_modified = false;
		g_vt.irq_tlmm_saved = false;
	}
	g_vt.irq_quiesce_verified = verified;

	char line[256];
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-IRQ-QUIESCE: verified=%u pin=%u intid=%u pdc=%u saved_icfg=0x%x rb_icfg=0x%x "
	         "rb_ist=0x%x hw_cnt=%u spur=%u wake=%u hb=%u\n",
	         verified ? 1u : 0u,
	         cfg ? cfg->gpio_int : VENICE_TOUCH_FDT_GPIO_INT,
	         g_vt.irq_intid, g_vt.irq_use_pdc ? 1u : 0u,
	         g_vt.irq_saved_intr_cfg, rb_cfg, rb_st,
	         __atomic_load_n(&g_vt.irq_hw_cnt, __ATOMIC_RELAXED),
	         __atomic_load_n(&g_vt.irq_spurious_cnt, __ATOMIC_RELAXED),
	         g_vt.irq_wake_cnt, g_vt.irq_hb_wake_cnt);
	vt_log_str(line);
}

void
venice_touch_quiesce(void)
{
	__atomic_store_n(&g_vt.leaving, true, __ATOMIC_SEQ_CST);
	vt_irq_wakeup(&g_vt.irq_wait_event);
#if defined(KERNEL)
	if (__atomic_load_n(&g_vt.poll_thread_started, __ATOMIC_SEQ_CST)) {
		uint32_t poll_ms = g_vt.cfg.poll_ms;
		uint32_t max_wait = (poll_ms > 0u && poll_ms <= 1000u ? poll_ms : 16u) + 200u;
		for (uint32_t i = 0u; i < max_wait; i++) {
			if (__atomic_load_n(&g_vt.poll_thread_exited, __ATOMIC_SEQ_CST)) {
				break;
			}
			vt_irq_wakeup(&g_vt.irq_wait_event);
			IOSleep(1u);
		}
		__atomic_store_n(&g_vt.poll_thread_started, false, __ATOMIC_SEQ_CST);
	}
#endif
	g_vt.screen_lp_active = false;
	__atomic_store_n(&g_vt.screen_lp_pdc_wake_pending, 0u, __ATOMIC_RELEASE);
	vt_lp_reset_dtap();
	vt_gpio158_irq_teardown(&g_vt.cfg);
	venice_touch_release_all(vt_now_us());
	if (g_vt.hid_registered) {
		vt_hid_post(VENICE_HAKIOS_HID_REMOVE, VENICE_TOUCH_HID_DEVICE_ID,
		            vt_mach_abs_time(), NULL, 0u);
		g_vt.hid_registered = false;
		g_vt.stats.hid_removes++;
	}
	if (g_vt.initialized && g_vt.cfg.mode == VENICE_TOUCH_MODE_ACTIVE) {
		vt_health_audit_and_recover(vt_now_us(), false);
	}
	/* v35: unconditionally quiesce GPII0 channels & restore SMMU SMR/S2CR + TLMM/GENI
	 * before returning control to ABL/Android gpi.ko + goodix_core_9926.ko. */
	vt_gpi_stream_teardown(&g_vt.cfg, false);
	vt_probe_id_restore(&g_vt.cfg);
	vt_gcc_vote_restore();
	if (g_vt.initialized || g_vt.cfg.mode == VENICE_TOUCH_MODE_ACTIVE) {
		uint32_t x = 0u, y = 0u;
		for (uint32_t i = 0; i < THP_V33_MAX_CONTACTS; ++i) {
			x += g_vt.follow_x[i].corrections;
			y += g_vt.follow_y[i].corrections;
		}
		if (x != 0u || y != 0u) {
			char summary[96];
			snprintf(summary, sizeof(summary), "VENICE-TOUCH-FOLLOW: x=%u y=%u\n", x, y);
			vt_log_str(summary);
		}
		vt_log_hid_summary(&g_vt.stats);
	}
}

void
venice_touch_get_probe_info(struct venice_touch_probe_info *out)
{
	if (out) {
		*out = g_vt.info;
	}
}

void
venice_touch_get_stats(struct venice_touch_bridge_stats *out)
{
	if (out) {
		*out = g_vt.stats;
	}
}

#ifdef VENICE_TOUCH_HOST_TEST
void
venice_touch_host_get_v14_diag(struct venice_touch_v14_diag *out)
{
	if (out) {
		out->raw_cmd_attempted = g_vt.raw_cmd_attempted;
		out->raw_cmd_rc = g_vt.raw_cmd_rc;
		out->raw_cmd_ack = g_vt.raw_cmd_ack;
		out->empty_int_attempted = g_vt.empty_int_attempted;
		out->empty_int_rc = g_vt.empty_int_rc;
		out->empty_int_ack = g_vt.empty_int_ack;
		out->recoveries = g_vt.recoveries;
		out->alive_logs = g_vt.alive_logs;
		out->pt_logs = g_vt.pt_logs;
		out->raw_logs = g_vt.raw_logs;
	}
}

void
venice_touch_host_get_v15_thp_diag(struct venice_touch_v15_thp_diag *out)
{
	if (out) {
		out->thp_enabled = g_vt.thp_enabled;
		out->drv_num = g_vt.ic_drv_num;
		out->sen_num = g_vt.ic_sen_num;
		out->frame_head_len = g_vt.ic_frame_head_len;
		out->mutual_diff_addr = g_vt.ic_mutual_diff_addr;
		out->mutual_ref_addr = g_vt.ic_mutual_ref_addr;
		out->self_raw_addr = g_vt.ic_self_raw_addr;
		out->self_diff_addr = g_vt.ic_self_diff_addr;
		out->bb_delay_us = g_vt.thp_bb_delay_us;
		out->bb_fast_ok = g_vt.thp_bb_fast_ok;
		out->auto_pol = g_vt.thp_auto_pol;
		out->cal_done = g_vt.thp_cal_done;
		out->noise_floor = g_vt.thp_noise_floor;
		out->frames_ok = g_vt.thp_frames_ok;
		out->frames_bad_hdr = g_vt.thp_frames_bad_hdr;
		out->frames_bad_cksum = g_vt.thp_frames_bad_cksum;
		out->stalls = g_vt.thp_stalls;
		out->kicks = g_vt.thp_kicks;
		out->last_read_us = g_vt.thp_last_read_us;
		out->hdr_logged = g_vt.thp_hdr_logged;
		out->thp_logs = g_vt.thp_logs;
		out->bb_mode = g_vt.thp_bb_mode;
		out->active_src = g_vt.thp_active_src;
		out->mat_off = g_vt.thp_mat_off;
		out->loc_done = g_vt.thp_loc_done;
		out->torn_drops = g_vt.thp_torn_drops;
		out->single_cell_drops = g_vt.thp_single_cell_drops;
		out->row_tear_drops = g_vt.thp_row_tear_drops;
		out->recal_count = g_vt.thp_recal_count;
		out->hdr_retries = g_vt.thp_hdr_retries;
		out->roi = g_vt.v21_roi;
		out->expand = g_vt.v21_expand;
		out->reject = g_vt.v21_rejected;
		out->stale = g_vt.v21_stale;
		out->sparse = g_vt.sparse_n;
		out->bus = g_vt.scan_bytes;
	}
}

void
venice_touch_host_get_v32_diag(uint32_t *seq_tears, uint32_t *debounce_drops, uint32_t *pending_n)
{
	if (seq_tears) *seq_tears = g_vt.v32_seq_tears;
	if (debounce_drops) *debounce_drops = g_vt.v32_debounce_drops;
	if (pending_n) *pending_n = g_vt.v32_pending_n;
}

void
venice_touch_host_get_v33_diag(struct thp_v33_drop_stats *drops, int32_t *nf,
                               int32_t *th_up, int32_t *th_dn, uint32_t *tear_fix)
{
	if (drops) *drops = g_vt.v33_drops;
	if (nf) *nf = g_vt.v33_mad_nf;
	if (th_up) *th_up = g_vt.v33_th_up;
	if (th_dn) *th_dn = g_vt.v33_th_dn;
	if (tear_fix) *tear_fix = g_vt.v33_drops.tear_fix;
}

void
venice_touch_host_get_v34_confirm_diag(uint32_t *checked, uint32_t *passed, uint32_t *rejected)
{
	if (checked) *checked = g_vt.v21_checked;
	if (passed) *passed = g_vt.v22_pass;
	if (rejected) *rejected = g_vt.v21_rejected;
}



void
venice_touch_host_get_v35_gpidma_diag(bool *active, bool *fallback, bool *restored,
                                      int32_t *smr_idx, uint32_t *s2cr, uint32_t *div,
                                      uint32_t *ev_cnt, uint32_t *ck_hdr_ok, uint32_t *ck_hdr_tot,
                                      uint32_t *ck_body_ok, uint32_t *ck_body_tot, uint32_t *errs)
{
	if (active) *active = g_vt.gpi_dma_active;
	if (fallback) *fallback = g_vt.gpi_dma_fallback;
	if (restored) *restored = g_vt.gpi_dma_smmu_restored;
	if (smr_idx) *smr_idx = g_vt.gpi_dma_smr_idx;
	if (s2cr) *s2cr = g_vt.gpi_dma_active_s2cr;
	if (div) *div = g_vt.gpi_dma_div;
	if (ev_cnt) *ev_cnt = g_vt.gpi_dma_ev_cnt;
	if (ck_hdr_ok) *ck_hdr_ok = g_vt.gpi_dma_ck_hdr_ok;
	if (ck_hdr_tot) *ck_hdr_tot = g_vt.gpi_dma_ck_hdr_tot;
	if (ck_body_ok) *ck_body_ok = g_vt.gpi_dma_ck_body_ok;
	if (ck_body_tot) *ck_body_tot = g_vt.gpi_dma_ck_body_tot;
	if (errs) *errs = g_vt.gpi_dma_errs;
}

void
venice_touch_host_get_v40_smmu_diag(int32_t *cb_idx, uint64_t *iova_base, uint32_t *sgfsr, uint32_t *cbfsr)
{
	if (cb_idx) *cb_idx = g_vt.gpi_dma_cb_idx;
	if (iova_base) *iova_base = g_vt.gpi_dma_iova_base;
	if (sgfsr) *sgfsr = g_vt.gpi_dma_sgfsr;
	if (cbfsr) *cbfsr = g_vt.gpi_dma_cbfsr;
}

/* v43 host-only hooks */
void
venice_touch_host_get_v43_gpi_diag(uint32_t *ev_code, uint32_t *rp_only, uint32_t *ev_errs,
                                   uint32_t *ev_idx, bool *ro_ran)
{
	if (ev_code) *ev_code = g_vt.gpi_dma_ev_code_last;
	if (rp_only) *rp_only = g_vt.gpi_dma_rp_only;
	if (ev_errs) *ev_errs = g_vt.gpi_dma_ev_errs;
	if (ev_idx) *ev_idx = g_vt.gpi_dma_ev_idx;
	if (ro_ran) *ro_ran = g_vt.gpi_ro_ran;
}

void
venice_touch_host_v43_build_duplex_tres(uint32_t div, uint32_t xfer_len, const uint8_t *tx,
                                        uint64_t txb_pa, uint64_t rxb_pa, uint32_t out[4][4])
{
	struct vt_gpi_tre t[4];
	vt_zero(t, sizeof(t));
	vt_gpi_build_duplex_tres(&t[0], &t[1], &t[2], &t[3], div, xfer_len, tx, txb_pa, rxb_pa);
	for (uint32_t i = 0u; i < 4u; i++) {
		for (uint32_t d = 0u; d < 4u; d++) {
			out[i][d] = t[i].dw[d];
		}
	}
}

void
venice_touch_host_v46_rw_probe(int *rd_rc, int *wr_rc, uint8_t out_id[4])
{
	uint8_t zero = 0u;
	uint8_t tmp[4] = { 0u, 0u, 0u, 0u };
	int r = vt_gt9926_read(&g_vt.cfg, GT9926_REG_CHIP_ID_PROBE, tmp, sizeof(tmp));
	int w = vt_gt9926_write(&g_vt.cfg, g_vt.info.frame_addr, &zero, 1u);
	if (rd_rc) *rd_rc = r;
	if (wr_rc) *wr_rc = w;
	if (out_id) vt_copy(out_id, tmp, 4u);
}

void
venice_touch_host_get_v47_diag(struct venice_touch_v47_diag *out)
{
	if (!out) return;
	out->ck_retries = g_vt.gpi_dma_ck_retries;
	out->ck_retry_ok = g_vt.gpi_dma_ck_retry_ok;
	out->ck_both_bad = g_vt.gpi_dma_ck_both_bad;
	out->seq_mismatch = g_vt.gpi_dma_seq_mismatch;
	out->xfer_max_us = g_vt.gpi_dma_xfer_max_us;
	out->th_up = g_vt.v33_th_up;
	out->th_dn = g_vt.v33_th_dn;
	out->jitter_suppressed = g_vt.v47_jitter_suppressed;
	out->palm_drops = g_vt.v47_palm_drops;
	out->edge_deb_drops = g_vt.v47_edge_deb_drops;
	out->fast_birth_blocked = g_vt.v47_fast_birth_blocked;
}

void
venice_touch_host_v47_set_dma_active(bool active)
{
	g_vt.gpi_dma_active = active;
}

void
venice_touch_host_v43_reset_gpi_ro_once(void)
{
	g_vt.gpi_ro_ran = false;
}

#if defined(VENICE_TOUCH_HOST_GPI_SIM)
void
venice_touch_host_set_gpi_sim(const char *gpi_ko, const char *spi_ko,
                              const char *dtb_path, const char *spi_node)
{
	vt_gpi_sim_set_paths(gpi_ko, spi_ko, dtb_path, spi_node);
}

int
venice_touch_host_gpi_sim_mode(void)
{
	return vt_gpi_sim_mode();
}

int
venice_touch_host_gpi_sim_gpii(void)
{
	return vt_gpi_sim_get_gpii();
}

const char *
venice_touch_host_gpi_sim_last_err(void)
{
	return vt_gpi_sim_last_err();
}

int
venice_touch_host_gpi_sim_query_gpii(void)
{
	int ch0 = -1, gpii = -1;
	int rc = vt_gpi_sim_gpi_dmas(vt_gpi_sim_path_node, &ch0, &gpii);
	if (rc != 0 || gpii < 0) {
		return -1;
	}
	return gpii;
}

uint32_t
venice_touch_host_gpi_sim_tre_count(void)
{
	pthread_mutex_lock(&g_vt_gpi_sim_obs.lock);
	uint32_t n = g_vt_gpi_sim_obs.n;
	pthread_mutex_unlock(&g_vt_gpi_sim_obs.lock);
	return n;
}

uint32_t
venice_touch_host_gpi_sim_tre(uint32_t idx, uint32_t dw)
{
	pthread_mutex_lock(&g_vt_gpi_sim_obs.lock);
	uint32_t v = 0u;
	if (idx < g_vt_gpi_sim_obs.n && idx < VT_GPI_SIM_OBS_SLOTS && dw < 4u) {
		v = g_vt_gpi_sim_obs.tre_dw[idx][dw];
	}
	pthread_mutex_unlock(&g_vt_gpi_sim_obs.lock);
	return v;
}
#endif /* VENICE_TOUCH_HOST_GPI_SIM */

void
venice_touch_host_get_v37_diag(uint32_t *seq_retries, uint32_t *rereads_skipped)
{
	if (seq_retries) *seq_retries = g_vt.v37_seq_retries;
	if (rereads_skipped) *rereads_skipped = g_vt.v37_rereads_skipped;
}

void
venice_touch_host_set_base_q8(uint32_t r, uint32_t c, int32_t val_q8)
{
	if (r < g_vt.ic_drv_num && c < g_vt.ic_sen_num) {
		g_vt.v33_base_q8[r * g_vt.ic_sen_num + c] = val_q8;
	}
}

uint32_t
venice_touch_host_get_swipe_split(void)
{
	return g_vt.swipe_split;
}

void
venice_touch_host_get_cfg(struct venice_touch_host_cfg *out)
{
	if (out) {
		out->mode = g_vt.cfg.mode;
		out->poll_ms = g_vt.cfg.poll_ms;
		out->enable_hid_bridge = g_vt.cfg.enable_hid_bridge;
		out->thp_enabled = g_vt.thp_enabled;
	}
}

void
venice_touch_host_get_v48_irq_diag(struct venice_touch_v48_irq_diag *out)
{
	if (!out) {
		return;
	}
	vt_zero(out, sizeof(*out));
	out->irq_mode          = g_vt.irq_mode;
	out->irq_trig          = g_vt.irq_trig;
	out->irq_intid         = g_vt.irq_intid;
	out->tlmm_saved        = g_vt.irq_tlmm_saved;
	out->tlmm_modified     = g_vt.irq_tlmm_modified;
	out->gic_attached      = g_vt.irq_gic_attached;
	out->hw_active         = g_vt.irq_hw_active;
	out->fallback_latch    = g_vt.irq_fallback_latch;
	out->quiesce_verified  = g_vt.irq_quiesce_verified;
	out->ro_ran            = g_vt.irq_ro_ran;
	out->attach_rc         = g_vt.irq_attach_rc;
	out->hw_cnt            = __atomic_load_n(&g_vt.irq_hw_cnt, __ATOMIC_RELAXED);
	out->spurious_cnt      = __atomic_load_n(&g_vt.irq_spurious_cnt, __ATOMIC_RELAXED);
	out->wake_cnt          = g_vt.irq_wake_cnt;
	out->saved_intr_cfg    = g_vt.irq_saved_intr_cfg;
	out->saved_intr_status = g_vt.irq_saved_intr_status;
	out->ro_cfg            = g_vt.irq_ro_cfg;
	out->ro_inout          = g_vt.irq_ro_inout;
	out->ro_intr_cfg       = g_vt.irq_ro_intr_cfg;
	out->ro_intr_st        = g_vt.irq_ro_intr_st;
	out->use_pdc           = g_vt.irq_use_pdc;
	out->pdc_saved         = g_vt.irq_pdc_saved;
	out->pdc_modified      = g_vt.irq_pdc_modified;
	out->saved_pdc_en      = g_vt.irq_saved_pdc_en;
	out->saved_pdc_cfg     = g_vt.irq_saved_pdc_cfg;
	out->diag_first_done   = g_vt.irq_diag_first_done;
	out->diag_timeout_done = g_vt.irq_diag_timeout_done;
	out->last_set_icfg     = g_vt.irq_last_set_icfg;
}

void
venice_touch_host_irq_fire_for_test(uint32_t intid)
{
	vt_gpio158_isr(NULL, intid);
}

int
venice_touch_host_irq_setup_for_test(void)
{
	return vt_gpio158_irq_setup(&g_vt.cfg);
}

void
venice_touch_host_irq_teardown_for_test(void)
{
	vt_gpio158_irq_teardown(&g_vt.cfg);
}

bool
venice_touch_host_irq_check_latched_for_test(void)
{
	return vt_gpio158_irq_check_latched();
}

void
venice_touch_host_get_v52_sm_diag(struct venice_touch_v52_sm_diag *out)
{
	if (!out) {
		return;
	}
	vt_zero(out, sizeof(*out));
	out->enabled          = g_vt.screen_sm_enabled;
	out->wake_on_tap      = g_vt.screen_sm_wake_on_tap;
	out->lp_active        = g_vt.screen_lp_active;
	out->enter_cnt        = g_vt.screen_lp_enter_cnt;
	out->exit_cnt         = g_vt.screen_lp_exit_cnt;
	out->suppressed_cnt   = g_vt.screen_lp_suppressed_cnt;
	out->wake_cnt         = g_vt.screen_lp_wake_cnt;
	out->pdc_wake_cnt     = g_vt.screen_lp_pdc_wake_cnt;
	out->dtap_cnt         = g_vt.screen_lp_dtap_cnt;
	out->pdc_wake_pending = __atomic_load_n(&g_vt.screen_lp_pdc_wake_pending, __ATOMIC_RELAXED);
	out->pdc_version      = g_vt.irq_pdc_version;
	out->pdc_v32_ok       = g_vt.irq_pdc_v32_ok;
}

void
venice_touch_host_get_v55_diag(struct venice_touch_v55_diag *out)
{
	if (!out) {
		return;
	}
	vt_zero(out, sizeof(*out));
	out->full_scan_cnt          = g_vt.v55_full_scan_cnt;
	out->single_row_births      = g_vt.v55_single_row_births;
	out->fast_single_row_births = g_vt.v55_fast_single_row_births;
	out->liftoff_freeze_cnt     = g_vt.v55_liftoff_freeze_cnt;
	out->liftoff_velhold_cnt    = g_vt.v55_liftoff_velhold_cnt;
	out->irq_ts_aligned_cnt     = g_vt.irq_ts_aligned_cnt;
	out->last_irq_ts_abs        = __atomic_load_n(&g_vt.irq_ts_abs, __ATOMIC_RELAXED);
	out->last_hid_ts_abs        = g_vt.last_hid_ts_abs;
	out->smmu_cb_cbar_skipped   = g_vt.v55_smmu_cb_cbar_skipped;
}
#endif

/* ========================================================================== */
/* Boot-Arg Gated Kernel Entrypoint & Selftest                                */
/* ========================================================================== */

#if defined(KERNEL)
static void
vt_poll_thread(__unused void *param, __unused wait_result_t wait)
{
	uint32_t poll_ms = g_vt.cfg.poll_ms;

	if (poll_ms == 0u) {
		poll_ms = 16u;
	} else if (poll_ms > 1000u) {
		poll_ms = 1000u;
	}
	uint64_t thread_start_us = vt_now_us();
	while (!__atomic_load_n(&g_vt.leaving, __ATOMIC_SEQ_CST)) {
		uint64_t began = vt_now_us();
		if (g_vt.gpi_dma_req && g_vt.gpi_dma_delay_s > 0u && !g_vt.gpi_dma_delayed_tried &&
		    began >= thread_start_us &&
		    (began - thread_start_us) >= (uint64_t)g_vt.gpi_dma_delay_s * UINT64_C(1000000)) {
			g_vt.gpi_dma_delayed_tried = true;
			g_vt.gpi_dma_xfer_trace = true;
			(void)vt_gpi_stream_init(&g_vt.cfg);
			g_vt.gpi_dma_xfer_trace = false;
		}
		if (g_vt.irq_hw_active) {
			uint32_t had_irq = __atomic_exchange_n(&g_vt.irq_pending, 0u, __ATOMIC_ACQ_REL);
			uint64_t poll_us = began;
			if (had_irq != 0u) {
				uint64_t ev_abs = __atomic_load_n(&g_vt.irq_ts_abs, __ATOMIC_ACQUIRE);
				uint64_t ev_us = __atomic_load_n(&g_vt.irq_ts_us, __ATOMIC_ACQUIRE);
				g_vt.frame_ts_abs = ev_abs;
				g_vt.frame_has_irq_ts = (ev_abs != 0u);
				g_vt.frame_ts_from_thread = true;
				if (ev_us != 0u) {
					poll_us = ev_us;
				}
				g_vt.irq_wake_cnt++;
				if (g_vt.irq_diag_first_done == 0u) {
					g_vt.irq_diag_first_done = 1u;
					vt_irq_diag_dump("first_irq", &g_vt.cfg);
				}
			} else {
				g_vt.frame_ts_abs = 0u;
				g_vt.frame_has_irq_ts = false;
				g_vt.frame_ts_from_thread = true;
				g_vt.irq_hb_wake_cnt++;
				if (g_vt.irq_diag_timeout_done == 0u &&
				    g_vt.irq_hb_wake_cnt >= 50u &&
				    __atomic_load_n(&g_vt.irq_hw_cnt, __ATOMIC_RELAXED) == 0u) {
					g_vt.irq_diag_timeout_done = 1u;
					vt_irq_diag_dump("timeout0", &g_vt.cfg);
				}
			}
			(void)venice_touch_poll_once(poll_us);
			vt_gpio158_irq_rearm_level();
			if (__atomic_load_n(&g_vt.leaving, __ATOMIC_SEQ_CST)) {
				break;
			}
			if (__atomic_load_n(&g_vt.irq_pending, __ATOMIC_ACQUIRE) != 0u) {
				continue;
			}
			uint32_t wait_ms = g_vt.irq_hb_ms;
			if (g_vt.thp_enabled && (g_vt.stats.active_mask != 0u || g_vt.v32_pending_n != 0u)) {
				wait_ms = poll_ms / 4u;
				if (wait_ms < 2u) {
					wait_ms = 2u;
				}
			}
			vt_irq_wait_ms(&g_vt.irq_wait_event, wait_ms);
			continue;
		}
		if (g_vt.irq_fallback_latch) {
			static uint64_t s_last_hb_us = 0u;
			bool need_poll = (g_vt.stats.active_mask != 0u || g_vt.v32_pending_n != 0u ||
			                  vt_gpio158_irq_check_latched() ||
			                  s_last_hb_us == 0u || began < s_last_hb_us ||
			                  (began - s_last_hb_us) >= (uint64_t)g_vt.irq_hb_ms * 1000ull);
			if (need_poll) {
				s_last_hb_us = began;
				g_vt.irq_wake_cnt++;
				(void)venice_touch_poll_once(began);
			}
			uint32_t step = g_vt.irq_poll_ms;
			if (step == 0u) {
				step = 2u;
			}
			if (!__atomic_load_n(&g_vt.leaving, __ATOMIC_SEQ_CST)) {
				IOSleep(step);
			}
			continue;
		}
		(void)venice_touch_poll_once(began);
		uint32_t sleep_ms = poll_ms;
		if (g_vt.thp_enabled && (g_vt.stats.active_mask != 0u || g_vt.v32_pending_n != 0u)) {
			sleep_ms = poll_ms / 4u;
			if (sleep_ms < 2u) {
				sleep_ms = 2u;
			}
		}
		if (g_vt.thp_active_src == 3u) {
			/* poll_ms is a target start-to-start interval, not additional delay. */
			uint64_t elapsed = (vt_now_us() - began) / 1000u;
			sleep_ms = elapsed < sleep_ms ? sleep_ms - (uint32_t)elapsed : 1u;
		}
		uint32_t rem = sleep_ms;
		while (rem > 0u && !__atomic_load_n(&g_vt.leaving, __ATOMIC_SEQ_CST)) {
			uint32_t step = rem > 16u ? 16u : rem;
			IOSleep(step);
			rem -= step;
		}
	}
	__atomic_store_n(&g_vt.poll_thread_exited, true, __ATOMIC_SEQ_CST);
	thread_terminate(current_thread());
}
#endif

void
venice_touch_selftest(void)
{
	char msg[160];
	uint32_t norm_mid = gt9926_normalize_coord(560u, GT9926_DT_MAX_X, false);
	uint32_t norm_max = gt9926_normalize_coord(GT9926_DT_MAX_Y, GT9926_DT_MAX_Y, false);
	uint8_t spi_tx[32];
	size_t rlen = gt9926_build_spi_read(spi_tx, sizeof(spi_tx), GT9926_REG_CHIP_ID_PROBE, 16u);

	snprintf(msg, sizeof(msg),
	         "VENICE-TOUCH-SELFTEST: rlen=%zu norm_mid=%u norm_max=%u sizeof_touch=%zu\n",
	         rlen, norm_mid, norm_max, sizeof(struct venice_hakios_touch));
	vt_log_str(msg);
}

static const char *
vt_rail_state_str(const struct venice_touch_pmic_rail *r)
{
	if (!r->found) {
		return "MISS";
	}
	if (!r->valid) {
		return "ERR";
	}
	return r->enabled ? "ON" : "OFF";
}

static void
vt_log_all_sid1_ldos(const struct venice_touch_probe_info *info)
{
	char line[384];
	uint32_t count = info->spmi_sid1_ldos;

	if (!info->spmi_probed) {
		return;
	}
	if (count > VENICE_SPMI_MAX_LDO_LIST) {
		count = VENICE_SPMI_MAX_LDO_LIST;
	}
	for (uint32_t start = 0u; start < count; start += 9u) {
		int pos = snprintf(line, sizeof(line), "VENICE-TOUCH-PMIC-ALL:");
		uint32_t end = start + 9u;

		if (end > count) {
			end = count;
		}
		for (uint32_t i = start; i < end && pos > 0 && pos < (int)sizeof(line) - 24; i++) {
			const struct venice_touch_pmic_rail *r = &info->sid1_ldo_list[i];
			pos += snprintf(line + pos, sizeof(line) - (size_t)pos,
			                " %02x:%s:%u", r->pid, vt_rail_state_str(r), r->vset_mv);
		}
		if (pos > 0 && pos < (int)sizeof(line) - 2) {
			line[pos++] = '\n';
			line[pos] = '\0';
		}
		vt_log_str(line);
	}
}

void
venice_touch_init(void)
{
	uint32_t mode_arg = 0u;
	uint32_t armed_arg = 0u;
	uint32_t vote_gcc_arg = 0u;
	uint32_t gpi_arg = 0u;
	uint32_t rpmh_arg = 0u;
	uint32_t probe_id_arg = 0u;
	uint32_t fdt_arg = 1u;
	uint32_t hid_arg = 0u;
	uint32_t se_pa_arg = 0u;
	uint32_t poll_ms_arg = 0u;
	uint32_t coord_val_arg = 1u;
	uint32_t empty_int_arg = 0u;
	uint32_t thp_arg = 0u;
	bool has_thp = false;
	bool has_hid = false;
	bool has_poll_ms = false;
	uint32_t fast_arg = 1u;
	g_vt.no_sparse = vt_get_boot_arg_u32("vt_fast", &fast_arg) && fast_arg == 0u;
	uint32_t roi_arg = 1u;
	g_vt.v21_no_roi = vt_get_boot_arg_u32("vt_roi", &roi_arg) && roi_arg == 0u;
	uint32_t thp_pol_arg = 0u;
	uint32_t thp_th_arg = 0u;
	uint32_t thp_layout_arg = 0u;
	uint32_t swap_xy_arg = 0u;
	uint32_t bb_us_arg = 0u;
	uint32_t flip_x_arg = 0u;
	uint32_t flip_y_arg = 0u;
	uint32_t thp_src_arg = 0u;
	uint32_t thp_off_arg = 0u;
	struct venice_touch_config cfg;
	struct venice_touch_probe_info info;
	char line[384];

	bool has_mode = vt_get_boot_arg_u32("venice_touch", &mode_arg);
	if (!has_mode) {
		uint32_t d = 0u;
		if (vt_get_boot_arg_u32("venice_desktop", &d) && d != 0u) {
			has_mode = true;
			mode_arg = VENICE_TOUCH_MODE_ACTIVE;
		}
	}
	if (!has_mode || mode_arg == 0u) {
		return;
	}
	g_vt.coord_val_set = false;
	g_vt.coord_val = 1u;
	g_vt.empty_int_en = 0u;
	g_vt.thp_enabled = false;
	g_vt.thp_pol_override = 0u;
	g_vt.thp_thresh_override = 0u;
	g_vt.thp_layout = 0u;
	g_vt.thp_swap_xy = false;
	g_vt.thp_bb_us_override = 0xffu;
	g_vt.thp_flip_x_set = false;
	g_vt.thp_flip_y_set = false;
	g_vt.thp_flip_x = 0u;
	g_vt.thp_flip_y = 0u;
	g_vt.thp_src_override = 0u;
	g_vt.thp_off_override = 0u;
	g_vt.thp_off_set = false;
	if (vt_get_boot_arg_u32("venice_touch_coord_val", &coord_val_arg)) {
		g_vt.coord_val_set = true;
		g_vt.coord_val = (uint8_t)(coord_val_arg & 0xffu);
	}
	if (vt_get_boot_arg_u32("venice_touch_empty_int", &empty_int_arg) && empty_int_arg != 0u) {
		g_vt.empty_int_en = 1u;
	}
	has_thp = vt_get_boot_arg_u32("venice_touch_thp", &thp_arg);
	if (has_thp && thp_arg != 0u) {
		g_vt.thp_enabled = true;
	}
	if (vt_get_boot_arg_u32("venice_touch_thp_pol", &thp_pol_arg)) {
		g_vt.thp_pol_override = (uint8_t)(thp_pol_arg <= 2u ? thp_pol_arg : 0u);
	}
	if (vt_get_boot_arg_u32("venice_touch_thp_th", &thp_th_arg)) {
		g_vt.thp_thresh_override = (uint16_t)(thp_th_arg > 65535u ? 65535u : thp_th_arg);
	}
	if (vt_get_boot_arg_u32("venice_touch_thp_layout", &thp_layout_arg)) {
		g_vt.thp_layout = thp_layout_arg != 0u ? 1u : 0u;
	}
	if (vt_get_boot_arg_u32("venice_touch_swap_xy", &swap_xy_arg)) {
		g_vt.thp_swap_xy = (swap_xy_arg != 0u);
	}
	if (vt_get_boot_arg_u32("venice_touch_bb_us", &bb_us_arg)) {
		g_vt.thp_bb_us_override = (uint8_t)(bb_us_arg > 5u ? 5u : bb_us_arg);
	}
	if (vt_get_boot_arg_u32("venice_touch_bb_mode", &bb_us_arg)) {
		g_vt.thp_bb_us_override = (uint8_t)(bb_us_arg > 5u ? 5u : bb_us_arg);
	}
	{
		uint32_t gpi_probe_arg = 0u;
		if (vt_get_boot_arg_u32("venice_touch_gpi_probe", &gpi_probe_arg)) {
			g_vt.v33_gpi_probe = (gpi_probe_arg > 2u) ? 2u : (uint8_t)gpi_probe_arg;
		} else {
			g_vt.v33_gpi_probe = 0u;
		}
		uint32_t gpi_dma_arg = 0u;
		g_vt.gpi_dma_req = (vt_get_boot_arg_u32("venice_touch_gpi_dma", &gpi_dma_arg) && gpi_dma_arg != 0u);
		/* v43: read-only GPI/SE probe, default 0. Independent of gpi_dma. */
		uint32_t gpi_ro_arg = 0u;
		g_vt.gpi_ro_req = (vt_get_boot_arg_u32("venice_touch_gpi_ro", &gpi_ro_arg) && gpi_ro_arg != 0u);
		uint32_t gpi_delay_arg = 0u;
		if (vt_get_boot_arg_u32("venice_touch_gpi_delay_s", &gpi_delay_arg)) {
			g_vt.gpi_dma_delay_s = gpi_delay_arg > 60u ? 60u : gpi_delay_arg;
		} else {
			g_vt.gpi_dma_delay_s = 0u;
		}
		uint32_t gpi_diag_arg = 0u;
		if (vt_get_boot_arg_u32("venice_touch_gpi_diag", &gpi_diag_arg)) {
			g_vt.gpi_dma_diag = gpi_diag_arg;
		} else {
			g_vt.gpi_dma_diag = 0u;
		}
		g_vt.gpi_dma_delayed_tried = false;
		g_vt.gpi_dma_xfer_trace = false;
	}
	if (vt_get_boot_arg_u32("venice_touch_flip_x", &flip_x_arg)) {
		g_vt.thp_flip_x_set = true;
		g_vt.thp_flip_x = flip_x_arg != 0u ? 1u : 0u;
	}
	if (vt_get_boot_arg_u32("venice_touch_flip_y", &flip_y_arg)) {
		g_vt.thp_flip_y_set = true;
		g_vt.thp_flip_y = flip_y_arg != 0u ? 1u : 0u;
	}
	if (vt_get_boot_arg_u32("venice_touch_thp_src", &thp_src_arg)) {
		g_vt.thp_src_override = (uint8_t)(thp_src_arg <= 4u ? thp_src_arg : 0u);
	}
	if (vt_get_boot_arg_u32("venice_touch_thp_off", &thp_off_arg)) {
		g_vt.thp_off_set = true;
		g_vt.thp_off_override = (uint16_t)(thp_off_arg < GT9926_THP_MAX_FRAME_LEN ? thp_off_arg : 0u);
	}
	{
		uint32_t v = 0u;
		g_vt.v47_dma_retries_cfg = 1u;
		if (vt_get_boot_arg_u32("venice_touch_dma_retries", &v)) {
			g_vt.v47_dma_retries_cfg = v > GT9926_THP_DMA_MAX_RETRIES ? GT9926_THP_DMA_MAX_RETRIES : v;
		}
		g_vt.v47_deb_n_cfg = 0u;
		if (vt_get_boot_arg_u32("venice_touch_thp_deb_n", &v)) {
			g_vt.v47_deb_n_cfg = v > 6u ? 6u : (v == 0u ? 1u : v);
		}
		g_vt.v47_deb_ms_set = vt_get_boot_arg_u32("venice_touch_thp_deb_ms", &v);
		g_vt.v47_deb_ms_cfg = g_vt.v47_deb_ms_set ? (v > 100u ? 100u : v) : 0u;
		g_vt.v47_jitter_set = vt_get_boot_arg_u32("venice_touch_thp_jitter", &v);
		g_vt.v47_jitter_cfg = g_vt.v47_jitter_set ? (v > 512u ? 512u : v) : 0u;
		g_vt.follow_disabled = vt_get_boot_arg_u32("venice_touch_follow", &v) && v != 1u;
		g_vt.v55_full_scan = vt_get_boot_arg_u32("venice_touch_full_scan", &v) && v != 0u;
		g_vt.v55_full_scan_cnt = 0u;
		g_vt.v55_single_row_births = 0u;
		g_vt.v55_fast_single_row_births = 0u;
		g_vt.v55_liftoff_freeze_cnt = 0u;
		g_vt.v55_liftoff_velhold_cnt = 0u;
		g_vt.v55_smmu_cb_cbar_skipped = 0u;
		g_vt.v55_gpi_log_errs = 0u;
		g_vt.v55_gpi_log_sgfsr = 0u;
		g_vt.v55_gpi_log_cbfsr = 0u;
		g_vt.v55_gpi_log_both_bad = 0u;
		g_vt.v55_gpi_log_retries = 0u;
		g_vt.v55_gpi_log_fallback = false;
		__atomic_store_n(&g_vt.irq_ts_abs, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&g_vt.irq_ts_us, 0u, __ATOMIC_RELEASE);
		g_vt.frame_ts_abs = 0u;
		g_vt.last_hid_ts_abs = 0u;
		g_vt.frame_has_irq_ts = false;
		g_vt.frame_ts_from_thread = false;
		g_vt.irq_ts_aligned_cnt = 0u;
		g_vt.v47_palm_area_cfg = 0u;
		if (vt_get_boot_arg_u32("venice_touch_thp_palm_area", &v)) {
			g_vt.v47_palm_area_cfg = v < 16u ? 16u : (v > 120u ? 120u : v);
		}
		g_vt.v47_edge_ene_cfg = 0u;
		if (vt_get_boot_arg_u32("venice_touch_thp_edge_ene", &v)) {
			g_vt.v47_edge_ene_cfg = v < 80u ? 80u : (v > 1000u ? 1000u : v);
		}
		/* v48: opt-in GPIO 158 IRQ-woken dispatch boot-args */
		g_vt.irq_tlmm_saved = false;
		g_vt.irq_tlmm_modified = false;
		g_vt.irq_gic_attached = false;
		g_vt.irq_hw_active = false;
		g_vt.irq_fallback_latch = false;
		g_vt.irq_quiesce_verified = false;
		g_vt.irq_ro_ran = false;
		g_vt.irq_attach_rc = 0;
		g_vt.irq_pending = 0u;
		g_vt.irq_hw_cnt = 0u;
		g_vt.irq_spurious_cnt = 0u;
		g_vt.irq_wake_cnt = 0u;
		g_vt.irq_hb_wake_cnt = 0u;
		g_vt.irq_use_pdc = false;
		g_vt.irq_pdc_saved = false;
		g_vt.irq_pdc_modified = false;
		g_vt.irq_saved_pdc_en = 0u;
		g_vt.irq_saved_pdc_cfg = 0u;
		g_vt.irq_last_set_icfg = 0u;
		g_vt.irq_diag_first_done = 0u;
		g_vt.irq_diag_timeout_done = 0u;
		g_vt.irq_mode = VENICE_TOUCH_IRQ_MODE_OFF;
		if (vt_get_boot_arg_u32("venice_touch_irq", &v)) {
			g_vt.irq_mode = (v > VENICE_TOUCH_IRQ_MODE_RO) ? VENICE_TOUCH_IRQ_MODE_RO : v;
		}
		g_vt.irq_trig = VENICE_TOUCH_IRQ_TRIG_FALLING;
		if (vt_get_boot_arg_u32("venice_touch_irq_trig", &v)) {
			g_vt.irq_trig = (v == 0u) ? VENICE_TOUCH_IRQ_TRIG_LEVEL_LOW : VENICE_TOUCH_IRQ_TRIG_FALLING;
		}
		g_vt.irq_intid = VENICE_TOUCH_TLMM_ESPI_INTID;
		if (vt_get_boot_arg_u32("venice_touch_irq_intid", &v) && v != 0u) {
			g_vt.irq_intid = v;
		}
		if (vt_get_boot_arg_u32("venice_touch_irq_pdc", &v) && v != 0u) {
			g_vt.irq_use_pdc = true;
			if (!vt_get_boot_arg_u32("venice_touch_irq_intid", &v) || v == 0u) {
				g_vt.irq_intid = VENICE_TOUCH_GPIO158_PDC_INTID;
			}
		}
		g_vt.irq_poll_ms = 2u;
		if (vt_get_boot_arg_u32("venice_touch_irq_poll_ms", &v)) {
			g_vt.irq_poll_ms = v < 1u ? 1u : (v > 16u ? 16u : v);
		}
		g_vt.irq_hb_ms = 16u;
		if (vt_get_boot_arg_u32("venice_touch_irq_hb_ms", &v)) {
			g_vt.irq_hb_ms = v < 4u ? 4u : (v > 100u ? 100u : v);
		}
		/* v52: opt-in venice_screen_sm=1 non-destructive LP + PDC126/double-tap wake */
		g_vt.screen_sm_enabled = false;
		if (vt_get_boot_arg_u32("venice_screen_sm", &v) && v != 0u) {
			g_vt.screen_sm_enabled = true;
		}
		g_vt.screen_sm_wake_on_tap = true;
		if (vt_get_boot_arg_u32("venice_wake_on_tap", &v)) {
			g_vt.screen_sm_wake_on_tap = (v != 0u);
		}
		g_vt.screen_lp_active = false;
		g_vt.irq_pdc_v32_ok = false;
		g_vt.irq_pdc_version = 0u;
		__atomic_store_n(&g_vt.screen_lp_pdc_wake_pending, 0u, __ATOMIC_RELEASE);
		g_vt.screen_lp_enter_cnt = 0u;
		g_vt.screen_lp_exit_cnt = 0u;
		g_vt.screen_lp_suppressed_cnt = 0u;
		g_vt.screen_lp_wake_cnt = 0u;
		g_vt.screen_lp_pdc_wake_cnt = 0u;
		g_vt.screen_lp_dtap_cnt = 0u;
		vt_lp_reset_dtap();
	}

	if (vt_get_boot_arg_u32("venice_touch_fdt", &fdt_arg) && fdt_arg == 0u) {
		venice_touch_default_config(&cfg);
	} else {
		venice_touch_fdt_config(&cfg);
	}
	if (vt_get_boot_arg_u32("venice_touch_se_pa", &se_pa_arg) && se_pa_arg != 0u) {
		cfg.se_phys = (uint64_t)se_pa_arg;
		vt_apply_se_clock_mapping(&cfg);
	}
	if (vt_get_boot_arg_u32("venice_touch_qup_probe", &armed_arg) && armed_arg != 0u) {
		cfg.qup_mmio_armed = true;
	}
	if (vt_get_boot_arg_u32("venice_touch_vote_gcc", &vote_gcc_arg) && vote_gcc_arg != 0u) {
		cfg.vote_gcc = true;
		cfg.qup_mmio_armed = true;
	}
	if (vt_get_boot_arg_u32("venice_touch_gpi_probe", &gpi_arg) && gpi_arg != 0u) {
		cfg.gpi_probe = true;
		cfg.qup_mmio_armed = true;
	}
	if (vt_get_boot_arg_u32("venice_touch_rpmh_audit", &rpmh_arg) && rpmh_arg != 0u) {
		cfg.rpmh_audit = true;
	}
	if (vt_get_boot_arg_u32("venice_touch_probe_id", &probe_id_arg) && probe_id_arg != 0u) {
		cfg.probe_id_mode = probe_id_arg;
		cfg.rpmh_audit = true;
		cfg.gpi_probe = true;
		cfg.vote_gcc = true;
		cfg.qup_mmio_armed = true;
	}
	has_hid = vt_get_boot_arg_u32("venice_touch_hid", &hid_arg);
	if (has_hid && hid_arg != 0u) {
		cfg.enable_hid_bridge = true;
	}
	has_poll_ms = vt_get_boot_arg_u32("venice_touch_poll_ms", &poll_ms_arg);
	if (has_poll_ms) {
		cfg.poll_ms = poll_ms_arg > 1000u ? 1000u : poll_ms_arg;
	}
	if (mode_arg > VENICE_TOUCH_MODE_ACTIVE) {
		mode_arg = VENICE_TOUCH_MODE_QUP_RO;
	}
	cfg.mode = mode_arg;
	if (cfg.mode == VENICE_TOUCH_MODE_ID_PROBE && cfg.vote_gcc) {
		cfg.allow_qup_config = true;
	}
	if (cfg.mode == VENICE_TOUCH_MODE_ACTIVE) {
		cfg.rpmh_audit = true;
		cfg.gpi_probe = true;
		cfg.vote_gcc = true;
		cfg.qup_mmio_armed = true;
		cfg.allow_qup_config = true;
		cfg.allow_spi_writes = true;
		if (!has_poll_ms) {
			cfg.poll_ms = 16u;
		}
		if (!has_hid) {
			cfg.enable_hid_bridge = true;
		}
		if (!has_thp) {
			g_vt.thp_enabled = true;
		}
	}

	int err = venice_touch_probe(&cfg, &info);
	if (err == VENICE_TOUCH_OK && cfg.mode == VENICE_TOUCH_MODE_ACTIVE &&
	    g_vt.gpi_dma_req && g_vt.gpi_dma_delay_s == 0u) {
		(void)vt_gpi_stream_init(&g_vt.cfg);
	}
	if (err == VENICE_TOUCH_OK && cfg.mode == VENICE_TOUCH_MODE_ACTIVE &&
	    g_vt.irq_mode != VENICE_TOUCH_IRQ_MODE_OFF) {
		(void)vt_gpio158_irq_setup(&g_vt.cfg);
	}
	struct venice_touch_bridge_stats stats;
	vt_zero(&stats, sizeof(stats));
	if (err == VENICE_TOUCH_OK && cfg.mode == VENICE_TOUCH_MODE_ACTIVE) {
		(void)venice_touch_poll_once(vt_now_us());
		venice_touch_get_probe_info(&info);
		venice_touch_get_stats(&stats);
	}
	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-TLMM: rst122=(0x%x/%u) irq158=(0x%x/%u) spi48..51=(0x%x,0x%x,0x%x,0x%x) r207=(0x%x/%u,0x%x/%u) act=%u rst=%u\n",
	         info.fdt_rst_cfg, info.fdt_rst_io, info.fdt_irq_cfg, info.fdt_irq_io,
	         info.fdt_spi_cfg[0], info.fdt_spi_cfg[1], info.fdt_spi_cfg[2], info.fdt_spi_cfg[3],
	         info.r207_int_cfg, info.r207_int_io, info.r207_rst_cfg, info.r207_rst_io,
	         info.tlmm_active_applied ? 1u : 0u, info.tlmm_restored ? 1u : 0u);
	vt_log_str(line);

	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-PMIC: spmi=0x%x ch=%u sid1_ldos=%u l10_iovdd=(pid=0x%x %s rdy=%u mv=%u en=0x%x st=0x%x) l2_avdd=(pid=0x%x %s rdy=%u mv=%u en=0x%x st=0x%x)\n",
	         info.spmi_version, info.spmi_channels, info.spmi_sid1_ldos,
	         info.pmic_l10_iovdd.pid, vt_rail_state_str(&info.pmic_l10_iovdd),
	         info.pmic_l10_iovdd.ready ? 1u : 0u, info.pmic_l10_iovdd.vset_mv,
	         info.pmic_l10_iovdd.enable_ctl, info.pmic_l10_iovdd.status1,
	         info.pmic_l2_avdd.pid, vt_rail_state_str(&info.pmic_l2_avdd),
	         info.pmic_l2_avdd.ready ? 1u : 0u, info.pmic_l2_avdd.vset_mv,
	         info.pmic_l2_avdd.enable_ctl, info.pmic_l2_avdd.status1);
	vt_log_str(line);
	vt_log_all_sid1_ldos(&info);

	if (info.rpmh_audited) {
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-RPMH: cmd_db=%u vrms=%u l10=0x%x l2=0x%x rsc_id=0x%x maj=%u tcs_st=0x%x ctl=0x%x irq=(0x%x,0x%x) voted=(%u,%u) rst=%u\n",
		         info.cmd_db_valid ? 1u : 0u, info.cmd_db_vrm_count,
		         info.cmd_db_l10_addr, info.cmd_db_l2_addr,
		         info.rsc_drv_id, info.rsc_major,
		         info.rsc_tcs_status, info.rsc_tcs_control,
		         info.rsc_irq_enable, info.rsc_irq_status,
		         info.rpmh_l10_voted ? 1u : 0u, info.rpmh_l2_voted ? 1u : 0u,
		         info.rpmh_restored ? 1u : 0u);
		vt_log_str(line);
	}

	snprintf(line, sizeof(line),
	         "VENICE-TOUCH-GCC: qup4_s0=0x%x(%s) ahb=(0x%x,0x%x) core=(0x%x,0x%x) vote=0x%x->0x%x rcg=0x%x->0x%x rst=%u\n",
	         info.gcc_qup4_s0_cbcr, vt_cbcr_is_on(info.gcc_qup4_s0_cbcr) ? "ON" : "OFF",
	         info.gcc_qup4_m_ahb_cbcr, info.gcc_qup4_s_ahb_cbcr,
	         info.gcc_qup4_core_cbcr, info.gcc_qup4_core2x_cbcr,
	         info.gcc_vote_before, info.gcc_vote_after,
	         info.gcc_cfg_rcgr_before, info.gcc_cfg_rcgr_after,
	         info.gcc_restored ? 1u : 0u);
	vt_log_str(line);

	if (info.gpi_probed || info.dma_mode_tested || info.smmu_probed || info.fifo_id_attempted) {
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-GPI: dma0_test=%u if_dis_dma0=0x%x unlock=%u rst=%u gpi_err=0x%x ch0=0x%x ch1=0x%x ev0=0x%x xfer=(%u/%u,fifo=%u/%u,bb=%u) smmu_scr0=0x%x(byp=%u) smmu_136=(%d/0x%x) smmu_123=(%d/0x%x)\n",
		         info.dma_mode_tested ? 1u : 0u, info.geni_if_disable_dma0,
		         info.fifo_unlocked_by_dma0 ? 1u : 0u, info.dma_mode_restored ? 1u : 0u,
		         info.gpi_error_log,
		         info.gpi_ch0_cntxt0, info.gpi_ch1_cntxt0, info.gpi_ev0_cntxt0,
		         info.gpi_xfer_attempted ? 1u : 0u, info.gpi_xfer_ok ? 1u : 0u,
		         info.fifo_id_attempted ? 1u : 0u, info.fifo_id_ok ? 1u : 0u,
		         info.bitbang_attempted ? 1u : 0u,
		         info.smmu_scr0, info.smmu_bypass_ready ? 1u : 0u,
		         info.smmu_136_idx, info.smmu_136_s2cr,
		         info.smmu_123_idx, info.smmu_123_s2cr);
		vt_log_str(line);
	}

	if (info.bitbang_attempted) {
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-BB: hdr=%u cfm=%u fw_ck=%u cs_lb=%u(0x%x->0x%x) miso=%u irq=%u cfg=(0x%x,0x%x,0x%x,0x%x) io=(0x%x,0x%x,0x%x,0x%x) r14_p=%02x%02x%02x%02x%02x%02x%02x%02x r10_p=%02x%02x%02x%02x%02x%02x%02x%02x r00_p=%02x%02x%02x%02x h9=%02x%02x%02x%02x\n",
		         info.bb_hdr_used, info.bb_dev_confirm_ok ? 1u : 0u,
		         info.fw_checksum_ok ? 1u : 0u,
		         info.bb_cs_loopback_ok ? 1u : 0u, info.bb_cs_hi_io, info.bb_cs_lo_io,
		         info.bb_miso_idle, info.bb_irq_post,
		         info.bb_spi_cfg_snap[0], info.bb_spi_cfg_snap[1],
		         info.bb_spi_cfg_snap[2], info.bb_spi_cfg_snap[3],
		         info.bb_spi_io_snap[0], info.bb_spi_io_snap[1],
		         info.bb_spi_io_snap[2], info.bb_spi_io_snap[3],
		         info.bb_raw_10014[8], info.bb_raw_10014[9],
		         info.bb_raw_10014[10], info.bb_raw_10014[11],
		         info.bb_raw_10014[12], info.bb_raw_10014[13],
		         info.bb_raw_10014[14], info.bb_raw_10014[15],
		         info.bb_raw_10010[8], info.bb_raw_10010[9],
		         info.bb_raw_10010[10], info.bb_raw_10010[11],
		         info.bb_raw_10010[12], info.bb_raw_10010[13],
		         info.bb_raw_10010[14], info.bb_raw_10010[15],
		         info.bb_raw_10000[8], info.bb_raw_10000[9],
		         info.bb_raw_10000[10], info.bb_raw_10000[11],
		         info.bb_rx_10014_h9[0], info.bb_rx_10014_h9[1],
		         info.bb_rx_10014_h9[2], info.bb_rx_10014_h9[3]);
		vt_log_str(line);
	}

	snprintf(line, sizeof(line),
	         "VENICE-TOUCH: mode=%u se=0x%llx err=%d stage=%u se_cbcr=0x%x(%s) qup_hw_ver=0x%x fw_rev=0x%x st=0x%x if_dis=0x%x tx_depth=%u rx_depth=%u tx_width=%u m_clk=0x%x dma=0x%x GENI_IOS=0x%x hp=(0x%x,0x%x) id=%02x%02x%02x%02x chip=%u\n",
	         info.mode, (unsigned long long)info.se_phys, err, info.fail_stage,
	         info.gcc_se_cbcr, info.clock_on ? "ON" : "OFF",
	         info.qup_hw_ver, info.geni_fw_rev, info.geni_status, info.geni_if_disable,
	         info.tx_fifo_depth, info.rx_fifo_depth, info.tx_fifo_width,
	         info.geni_m_clk_cfg, info.geni_dma_mode_en, info.geni_ios,
	         info.geni_hw_param0, info.geni_hw_param1,
	         info.chip_id_10010[0], info.chip_id_10010[1],
	         info.chip_id_10010[2], info.chip_id_10010[3],
	         info.chip_ready ? 1u : 0u);
	vt_log_str(line);

	if (cfg.mode == VENICE_TOUCH_MODE_ACTIVE || info.ic_info_len != 0u) {
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-ICINFO: ver=%u len=%u cmd=0x%x touch_addr=0x%x frame=0x%x mutual=0x%x max_x=%u max_y=%u bb=%u raw_cmd=(rc=%d,ack=0x%02x) coord_cmd=(rc=%d,ack=0x%02x) sample_hdr=%02x%02x%02x%02x%02x%02x%02x%02x irq_cnt=%u polls=%u\n",
		         info.ic_info_ver, info.ic_info_len, info.cmd_addr, info.touch_addr,
		         info.frame_addr, info.mutual_addr,
		         info.max_x, info.max_y, info.use_bitbang ? 1u : 0u,
		         g_vt.raw_cmd_rc, (unsigned int)g_vt.raw_cmd_ack,
		         info.coord_cmd_rc, (unsigned int)info.coord_cmd_ack,
		         info.sample_hdr[0], info.sample_hdr[1], info.sample_hdr[2], info.sample_hdr[3],
		         info.sample_hdr[4], info.sample_hdr[5], info.sample_hdr[6], info.sample_hdr[7],
		         stats.irq_cnt, stats.polls);
		vt_log_str(line);
		snprintf(line, sizeof(line),
		         "VENICE-TOUCH-ICINFO2: thp=%u drv=%u sen=%u fhdr_len=%u bb_mode=%u bb_us=%u(fast=%u) src=%u off=%u mdiff=0x%x mref=0x%x sraw=0x%x sdiff=0x%x\n",
		         g_vt.thp_enabled ? 1u : 0u,
		         (unsigned int)g_vt.ic_drv_num, (unsigned int)g_vt.ic_sen_num,
		         (unsigned int)g_vt.ic_frame_head_len,
		         (unsigned int)g_vt.thp_bb_mode,
		         (unsigned int)g_vt.thp_bb_delay_us, g_vt.thp_bb_fast_ok ? 1u : 0u,
		         (unsigned int)g_vt.thp_active_src, (unsigned int)g_vt.thp_mat_off,
		         g_vt.ic_mutual_diff_addr, g_vt.ic_mutual_ref_addr,
		         g_vt.ic_self_raw_addr, g_vt.ic_self_diff_addr);
		vt_log_str(line);
		vt_log_hid_summary(&stats);
	}

#if defined(KERNEL)
	if (err == VENICE_TOUCH_OK && cfg.mode == VENICE_TOUCH_MODE_ACTIVE && cfg.poll_ms > 0u) {
		thread_t th = THREAD_NULL;
		__atomic_store_n(&g_vt.poll_thread_exited, false, __ATOMIC_SEQ_CST);
		__atomic_store_n(&g_vt.poll_thread_started, true, __ATOMIC_SEQ_CST);
		if (kernel_thread_start(vt_poll_thread, NULL, &th) == KERN_SUCCESS) {
			thread_deallocate(th);
		} else {
			__atomic_store_n(&g_vt.poll_thread_started, false, __ATOMIC_SEQ_CST);
		}
	}
#endif
}
