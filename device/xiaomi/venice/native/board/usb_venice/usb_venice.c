/* SPDX-License-Identifier: APSL-2.0 */
/*
 * SM8950 ("venice", Xiaomi 18 M261DB) Phase 1 + Phase 2 USB probe & CDC-ACM console.
 *
 *   - usb_probe=0 and usb_cons=0 (or omitted): 100% no-op (0 maps, 0 reads, 0 writes, 0 logs).
 *   - usb_probe=1 (usb_cons=0): strictly read-only telemetry (TCSRCC, GCC, apps_smmu SID 0x40 + CB,
 *     spmi1 eusb2-repeater@fd00, and clock-gated dwc3@a600000).
 *   - usb_cons=1: opt-in polled DWC3 USB 2.0 HS/FS CDC-ACM console (0x01/0x81 bulk + 0x82 int)
 *     with 64 KiB log ring streamer and spin-safe hakios_usb_quiesce().
 *   - NEVER touches TZ-guarded eud@fe0000 / 0x00fe2000 or SPMI chnls writes.
 */

#include <kern/clock.h>
#include <kern/thread.h>
#ifndef HAKIOS_MMIO_TEST
#include <kern/sched_prim.h>
#endif
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <vm/memory_types.h>
#ifndef HAKIOS_MMIO_TEST
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_ether.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
#include <netinet/in.h>
#include <netinet6/in6_var.h>
#include <sys/kpi_mbuf.h>
#include <sys/kpi_socket.h>
#include <sys/sockio.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#endif

#include "venice_usb_probe_core.h"
#include "venice_usb_cdc_core.h"
#include "vusb_cmd_db.h"
#include "hakios_pm_ops.h"
#include "venice_smmu_global_map.h"
#include "hakios_usb_ecosystem_kabi.h"

/* Weak fallbacks so usb_venice.o links standalone against minimal baselines. */
__attribute__((weak)) int
hakios_pm_register_usb_ops(const struct hakios_pm_usb_ops *ops __unused)
{
	return HAKIOS_PM_ERR_ENODEV;
}

__attribute__((weak)) void
hakios_battery_notify_usb_state(bool bus_active __unused, bool configured __unused, uint32_t max_power_ma __unused)
{
}

__attribute__((weak)) int
hakios_usb_ioreg_publish(const struct hakios_usb_live_state *st __unused)
{
	return 0;
}

__attribute__((weak)) void
hakios_usb_ioreg_quiesce(void)
{
}

int hakios_usb_set_screen_off(uint32_t screen_off);
uint32_t hakios_usb_get_poll_ms(void);

#define VUSB_LOADER_LIVE_MAGIC UINT64_C(0x214556494c554e58) /* "XNULIVE!" */

struct loader_live {
	uint64_t magic;
	uint64_t heartbeat;
	const char *log;
	const uint32_t *log_len;
	const uint32_t *log_ring_at;
	const bool *log_wrapped;
	uint64_t log_head, log_ring;
	const uint64_t *recording;
	volatile uint64_t stop;
	uint64_t magic2;
	const uint64_t *sound;
	volatile uint64_t crumb;
	uint64_t magic3;
	volatile uint64_t screen;
	uint64_t magic4;
	volatile uint64_t screen_seq;
	volatile uint64_t screen_geometry;
};

extern struct loader_live loader_live;
extern void hakios_venice_usb_init(void);
extern void hakios_usb_console_write(const char *buf, size_t len);
extern uint32_t hakios_usb_console_poll(void);
extern bool hakios_usb_quiesce(void);
extern void loader_log_line(const char *line);
extern void hakios_spmi_lock(void);
extern void hakios_spmi_unlock(void);
extern void hakios_rpmh_lock(void);
extern void hakios_rpmh_unlock(void);
#ifdef HAKIOS_MMIO_TEST
extern const void *vusb_test_cmd_db(uint32_t *size_out);
#endif
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t sz);
#ifdef HAKIOS_MMIO_TEST
#ifndef NSEC_PER_USEC
#define NSEC_PER_USEC 1000ULL
#endif
typedef void *mbuf_t;
typedef void *socket_t;
extern int mbuf_copydata(mbuf_t m, size_t off, size_t len, void *out);
#ifndef PF_INET
#define PF_INET          2
#define AF_INET          2
#define PF_INET6         30
#define AF_INET6         30
#define SOCK_DGRAM       2
#define IFNAMSIZ         16
#define IFF_UP           0x1
#define IFF_RUNNING      0x40
#define SIOCGIFFLAGS     0xc0206911UL
#define SIOCSIFFLAGS     0x80206910UL
#define SIOCAIFADDR      0x8040691aUL
#define SIOCPROTOATTACH_IN6 0xc120696eUL
#define SIOCLL_START     0xc1206982UL
struct in_addr { uint32_t s_addr; };
struct sockaddr_in {
	uint8_t sin_len;
	uint8_t sin_family;
	uint16_t sin_port;
	struct in_addr sin_addr;
	char sin_zero[8];
};
struct ifreq {
	char ifr_name[IFNAMSIZ];
	union {
		short ifru_flags;
		uint8_t pad[16];
	} ifr_ifru;
};
#define ifr_flags ifr_ifru.ifru_flags
struct ifaliasreq {
	char ifra_name[IFNAMSIZ];
	struct sockaddr_in ifra_addr;
	struct sockaddr_in ifra_broadaddr;
	struct sockaddr_in ifra_mask;
};
struct in6_aliasreq {
	char ifra_name[IFNAMSIZ];
	uint8_t pad[272];
};
#endif
extern int sock_socket(int domain, int type, int protocol, void *cb, void *cookie, socket_t *so_out);
extern int sock_ioctl(socket_t so, unsigned long req, void *argp);
extern void sock_close(socket_t so);
#endif
#ifndef HAKIOS_NET_FRAME_MAX
#define HAKIOS_NET_FRAME_MAX 1514u
#define HAKIOS_NET_UNITS     2u
struct hakios_net_link {
	const char *name;
	unsigned unit;
	uint8_t address[6];
	bool wireless;
	bool up;
	bool (*transmit)(mbuf_t packet, size_t length);
	unsigned (*poll)(void);
};
extern bool hakios_net_attach(const struct hakios_net_link *link);
extern void hakios_net_input_unit(unsigned unit, const uint8_t *frame, size_t length);
extern void hakios_net_link_state_unit(unsigned unit, bool up);
#endif
#ifndef HAKIOS_MMIO_TEST
extern boolean_t ml_set_interrupts_enabled(boolean_t enable);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
extern uint64_t kvtophys(vm_offset_t va);
extern kern_return_t thread_terminate(thread_t thread);
#endif

#define VUSB_XNU_PAGE_SIZE    UINT32_C(0x00004000)
#define VUSB_XNU_PAGE_MASK    UINT32_C(0x00003fff)
#define VUSB_MAX_TRACKED_MAPS 16u

struct vusb_map_rec {
	uintptr_t va_returned;
	vm_offset_t map_base;
	vm_size_t map_size;
};

static struct vusb_map_rec vusb_maps[VUSB_MAX_TRACKED_MAPS];
static uint32_t vusb_init_once = 0u;
static uint32_t vusb_spin = 0u;
static uint32_t vusb_cons_active = 0u;
static uint32_t vusb_acm_cons_enabled = 0u;
static uint32_t vusb_poll_stop = 0u;
static uint32_t vusb_poll_running = 0u;
static uint32_t vusb_poll_active_ms = VUSB_POLL_ACTIVE_MS;
static uint32_t vusb_poll_idle_ms = VUSB_POLL_IDLE_MS;
static uint32_t vusb_poll_ms = VUSB_POLL_ACTIVE_MS;
static uint32_t vusb_poll_backoff_en = 1u;
static uint32_t vusb_screen_off = 0u;
static uint32_t vusb_poll_wait_evt = 0u;
static struct vusb_cdc_state vusb_cdc;
static struct vusb_repeater_state vusb_rep;
static uintptr_t vusb_cdc_dma_va = 0u;
static uint32_t vusb_cdc_dma_bytes = 0u;
static bool vusb_cdc_dma_is_io = false;
static uintptr_t vusb_cdc_dwc_va = 0u;
static uintptr_t vusb_cdc_qscratch_va = 0u;
static uintptr_t vusb_rep_obs_va = 0u;
static uintptr_t vusb_rep_wr_va = 0u;
static uintptr_t vusb_smmu_g_va = 0u;
static uintptr_t vusb_smmu_cb_va = 0u;
static uintptr_t vusb_smmu_cold_va = 0u;
static uint64_t vusb_last_hb_ns = 0u;

struct vusb_smmu_cold_state {
	bool owned;
	bool sim_cleared_handoff;
	uint32_t slot;
	uint32_t orig_smr;
	uint32_t orig_s2cr;
	uint32_t cb;
	uint32_t orig_cbar;
	uint32_t orig_cba2r;
	uint32_t orig_sctlr;
	uint32_t page_sz;
	uint32_t global_pgs;
	uint32_t handoff_slot;
	uint32_t handoff_orig_smr;
	uint32_t handoff_orig_s2cr;
};

static struct vusb_smmu_cold_state vusb_smmu_cold;
static uint32_t vusb_live_head_cur = 0u;
static uint32_t vusb_live_ring_cur = 0u;
static bool vusb_live_ring_synced = false;

static uint32_t vusb_did_cold_boot = 0u;
static uint32_t vusb_vbus_known = 0u;
static uint32_t vusb_vbus_present = 0u;
static int32_t  vusb_vbus_mv = -1;
static uint64_t vusb_last_rep_check_ns = 0u;
static uint32_t vusb_last_pub_sig = 0u;
static uint32_t vusb_last_bat_sig = 0u;
static int      vusb_last_ioreg_rc = -11;

#define VUSB_REP_HEALTH_INTERVAL_NS      UINT64_C(250000000) /* 250 ms */
#define VUSB_VBUS_DROP_IDLE_NS           UINT64_C(50000000)  /* 50 ms idle + VBUS=0 */
#define VUSB_NCM_RX_Q_SLOTS              128u
#define VUSB_BSD_TX_RING_SLOTS           256u
#define VUSB_BSD_TX_SLOT_BYTES           1536u
#define VUSB_BSD_TX_BACKPRESSURE_SPINS   80u
#define VUSB_BSD_TX_BACKPRESSURE_US      50u
static uint8_t vusb_ncm_rx_q[VUSB_NCM_RX_Q_SLOTS][VUSB_NCM_TX_Q_SLOT_BYTES];
static uint16_t vusb_ncm_rx_q_len[VUSB_NCM_RX_Q_SLOTS];
static uint32_t vusb_ncm_rx_head = 0u;
static uint32_t vusb_ncm_rx_tail = 0u;
static uint8_t vusb_ncm_first_hmac[6];
static bool vusb_ncm_has_hmac = false;

static bool vusb_bsd_enabled = false;
static bool vusb_bsd_cfg_enabled = false;
static bool vusb_bsd_configured = false;
static bool vusb_bsd_attached = false;
static bool vusb_bsd_attach_failed = false;
static bool vusb_bsd_link_up = false;
static unsigned vusb_bsd_unit = 0u;
static uint32_t vusb_bsd_tx_enabled = 0u;
static uint32_t vusb_bsd_tx_spin = 0u;
static uint32_t vusb_bsd_consumer;
static uint32_t vusb_bsd_generation;
static uint32_t vusb_bsd_seen;
static uint32_t vusb_bsd_tx_head = 0u;
static uint32_t vusb_bsd_tx_tail = 0u;
static uint16_t vusb_bsd_tx_len[VUSB_BSD_TX_RING_SLOTS];
static uint8_t vusb_bsd_tx_ring[VUSB_BSD_TX_RING_SLOTS][VUSB_BSD_TX_SLOT_BYTES];
static uint32_t vusb_bsd_rx_frames = 0u;
static uint32_t vusb_bsd_tx_frames = 0u;
static uint32_t vusb_bsd_tx_drops = 0u;
static struct hakios_net_link vusb_bsd_link;
#ifndef HAKIOS_MMIO_TEST
static ifnet_t vusb_ifp = NULL;
#endif

#ifdef HAKIOS_MMIO_TEST
extern uint32_t hakios_test_rd(vm_offset_t address);
extern void hakios_test_wr(vm_offset_t address, uint32_t value);
extern boolean_t ml_set_interrupts_enabled(boolean_t enable);
extern uintptr_t vusb_test_dma_alloc(uint32_t size, uint64_t *phys_out);
extern void vusb_test_dma_free(uintptr_t va, uint32_t size);
extern void vusb_test_dma_sync(uintptr_t va, uint32_t bytes, bool for_device);

void hakios_venice_usb_test_reset(void);
const struct vusb_cdc_state *hakios_venice_usb_test_state(void);
void hakios_venice_usb_test_bsd_service(void);

static uint32_t
vusb_hw_rd32(void *ctx __unused, uintptr_t va)
{
	return hakios_test_rd((vm_offset_t)va);
}

static void
vusb_hw_wr32(void *ctx __unused, uintptr_t va, uint32_t val)
{
	hakios_test_wr((vm_offset_t)va, val);
}
#else
/* Hypervisor-safe exact single ldr/str (no paired/indexed forms for SMMU emulation). */
static uint32_t __attribute__((noinline))
vusb_hw_rd32(void *ctx __unused, uintptr_t va)
{
	uint32_t value;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (va) : "memory");
	return value;
}

static void __attribute__((noinline))
vusb_hw_wr32(void *ctx __unused, uintptr_t va, uint32_t val)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (val), "r" (va) : "memory");
}
#endif

static uintptr_t
vusb_kern_map(void *ctx __unused, uint64_t phys, uint32_t size)
{
	if (size == 0u || vusb_is_forbidden_phys(phys, size)) {
		return 0u;
	}
	uint64_t page = phys & ~(uint64_t)VUSB_XNU_PAGE_MASK;
	uint64_t off = phys - page;
	uint64_t raw_end = phys + (uint64_t)size;
	if (raw_end < phys) {
		return 0u;
	}
	uint64_t end_aligned = (raw_end + (uint64_t)VUSB_XNU_PAGE_MASK) & ~(uint64_t)VUSB_XNU_PAGE_MASK;
	uint32_t map_sz = (uint32_t)(end_aligned - page);

	vm_offset_t mapped = ml_io_map_unmappable((vm_offset_t)page, (vm_size_t)map_sz, VM_WIMG_IO);
	if (mapped == 0) {
		return 0u;
	}
	uintptr_t ret_va = (uintptr_t)(mapped + (vm_offset_t)off);
	for (uint32_t i = 0u; i < VUSB_MAX_TRACKED_MAPS; i++) {
		if (vusb_maps[i].va_returned == 0u) {
			vusb_maps[i].va_returned = ret_va;
			vusb_maps[i].map_base = mapped;
			vusb_maps[i].map_size = (vm_size_t)map_sz;
			break;
		}
	}
	return ret_va;
}

static uintptr_t
vusb_kern_map_spmi_wr(uint32_t apid)
{
	if (apid >= VUSB_SPMI_MAX_APIDS) {
		return 0u;
	}
	uint64_t phys = VUSB_SPMI_CHNLS_PHYS + (uint64_t)apid * (uint64_t)VUSB_SPMI_V8_CHNLS_STRIDE;
	uint64_t page = phys & ~(uint64_t)VUSB_XNU_PAGE_MASK;
	uint64_t off = phys - page;
	vm_offset_t mapped = ml_io_map_unmappable((vm_offset_t)page, (vm_size_t)VUSB_XNU_PAGE_SIZE, VM_WIMG_IO);
	if (mapped == 0) {
		return 0u;
	}
	uintptr_t ret_va = (uintptr_t)(mapped + (vm_offset_t)off);
	for (uint32_t i = 0u; i < VUSB_MAX_TRACKED_MAPS; i++) {
		if (vusb_maps[i].va_returned == 0u) {
			vusb_maps[i].va_returned = ret_va;
			vusb_maps[i].map_base = mapped;
			vusb_maps[i].map_size = (vm_size_t)VUSB_XNU_PAGE_SIZE;
			break;
		}
	}
	return ret_va;
}

static void
vusb_kern_unmap(void *ctx __unused, uintptr_t va, uint32_t size)
{
	if (va == 0u) {
		return;
	}
	for (uint32_t i = 0u; i < VUSB_MAX_TRACKED_MAPS; i++) {
		if (vusb_maps[i].va_returned == va) {
			ml_io_unmap(vusb_maps[i].map_base, vusb_maps[i].map_size);
			vusb_maps[i].va_returned = 0u;
			vusb_maps[i].map_base = 0;
			vusb_maps[i].map_size = 0;
			return;
		}
	}
	uintptr_t base = va & ~(uintptr_t)VUSB_XNU_PAGE_MASK;
	uintptr_t end = (va + (uintptr_t)size + (uintptr_t)VUSB_XNU_PAGE_MASK) & ~(uintptr_t)VUSB_XNU_PAGE_MASK;
	if (end > base) {
		ml_io_unmap((vm_offset_t)base, (vm_size_t)(end - base));
	}
}

static void
vusb_kern_spmi_lock(void *ctx __unused)
{
	hakios_spmi_lock();
}

static void
vusb_kern_spmi_unlock(void *ctx __unused)
{
	hakios_spmi_unlock();
}

static uint64_t
vusb_kern_now_ns(void *ctx __unused)
{
	uint64_t ns = 0u;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

static void
vusb_kern_log(void *ctx __unused, const char *line)
{
	if (!line) {
		return;
	}
	loader_log_line(line);
	if (ml_get_interrupts_enabled()) {
		printf("%s", line);
	}
}

static void
vusb_kern_spin_us(void *ctx __unused, uint32_t us)
{
	uint64_t start = vusb_kern_now_ns(NULL);
	uint64_t target = (uint64_t)us * 1000ULL;

	for (uint32_t it = 0u; it < 200000u; it++) {
		uint64_t cur = vusb_kern_now_ns(NULL);
		if (cur >= start && (cur - start) >= target) {
			break;
		}
	}
}

static void
vusb_kern_sync_dma(void *ctx __unused, uintptr_t va, uint32_t bytes, bool for_device)
{
	__asm__ volatile ("dmb sy" ::: "memory");
#ifdef HAKIOS_MMIO_TEST
	vusb_test_dma_sync(va, bytes, for_device);
#else
	(void)for_device;
	if (va != 0u && bytes != 0u) {
		FlushPoC_DcacheRegion((vm_offset_t)va, (size_t)bytes);
	}
#endif
}

static bool
vusb_lock_acquire(boolean_t *irq_saved, bool bounded_force)
{
	*irq_saved = ml_set_interrupts_enabled(false);
	for (uint32_t i = 0u; i < 100000u; i++) {
		if (__atomic_exchange_n(&vusb_spin, 1u, __ATOMIC_ACQUIRE) == 0u) {
			return true;
		}
	}
	if (bounded_force) {
		return false;
	}
	ml_set_interrupts_enabled(*irq_saved);
	return false;
}

static void
vusb_lock_release(boolean_t lock_owned, boolean_t irq_saved)
{
	if (lock_owned) {
		__atomic_store_n(&vusb_spin, 0u, __ATOMIC_RELEASE);
	}
	ml_set_interrupts_enabled(irq_saved);
}

static void
vusb_kern_on_stop(void *ctx __unused)
{
	if (loader_live.magic == VUSB_LOADER_LIVE_MAGIC) {
		__atomic_store_n(&loader_live.stop, 1ULL, __ATOMIC_RELEASE);
	}
}

/* ---- Cold-boot self-bringup helpers (SM8950 RPMh VRM, TCSR/GCC USB30, apps_smmu bypass CB) ---- */

#define VUSB_TCS_IRQ_ENABLE          UINT32_C(0x00)
#define VUSB_TCS_IRQ_STATUS          UINT32_C(0x04)
#define VUSB_TCS_IRQ_CLEAR           UINT32_C(0x08)
#define VUSB_TCS_CONTROL_ENABLE      (UINT32_C(1) << 16)
#define VUSB_TCS_CONTROL_TRIGGER     (UINT32_C(1) << 24)
#define VUSB_TCS_MSGID_WRITE4_RESP   UINT32_C(0x10108)
#define VUSB_RPMH_MAX_CMDS           16u
#define VUSB_RPMH_TRIES              2000u

static bool
vusb_rpmh_send_shared(uintptr_t rsc_va, uint32_t tcs_off,
    const uint32_t *addrs, const uint32_t *vals, unsigned count, bool leaving)
{
	if (rsc_va == 0u || addrs == NULL || vals == NULL ||
	    count == 0u || count > VUSB_RPMH_MAX_CMDS) {
		return false;
	}
	if (!leaving) {
		hakios_rpmh_lock();
	}
	uint32_t drv_id = vusb_hw_rd32(NULL, rsc_va);
	bool v3 = (((drv_id >> 16) & 0xffu) >= 3u);
	uint32_t off_wait   = v3 ? 0x20u : 0x10u;
	uint32_t off_ctrl   = v3 ? 0x24u : 0x14u;
	uint32_t off_status = v3 ? 0x28u : 0x18u;
	uint32_t off_cmd_en = v3 ? 0x2cu : 0x1cu;
	uint32_t off_msgid  = v3 ? 0x34u : 0x30u;
	uint32_t stride     = v3 ? 24u : 20u;
	uintptr_t tcs = rsc_va + (uintptr_t)tcs_off;
	bool ok = false;

	uint32_t irq_en = vusb_hw_rd32(NULL, tcs + VUSB_TCS_IRQ_ENABLE);
	bool idle = false;
	for (uint32_t i = 0u; i <= VUSB_RPMH_TRIES; i++) {
		if (vusb_hw_rd32(NULL, tcs + off_status) != 0u) {
			idle = true;
			break;
		}
		vusb_kern_spin_us(NULL, 100u);
	}
	if (idle) {
		uint32_t c = vusb_hw_rd32(NULL, tcs + off_ctrl);
		vusb_hw_wr32(NULL, tcs + off_ctrl, c & ~VUSB_TCS_CONTROL_TRIGGER);
		vusb_hw_wr32(NULL, tcs + off_ctrl, c & ~(VUSB_TCS_CONTROL_TRIGGER | VUSB_TCS_CONTROL_ENABLE));
		vusb_hw_wr32(NULL, tcs + VUSB_TCS_IRQ_CLEAR, 1u);
		for (unsigned i = 0u; i < count; i++) {
			uintptr_t base = tcs + (uintptr_t)(off_msgid + stride * i);
			vusb_hw_wr32(NULL, base, VUSB_TCS_MSGID_WRITE4_RESP);
			vusb_hw_wr32(NULL, base + 4u, addrs[i]);
			vusb_hw_wr32(NULL, base + 8u, vals[i]);
		}
		uint32_t mask = (uint32_t)((1ull << count) - 1ull);
		vusb_hw_wr32(NULL, tcs + off_wait, mask);
		vusb_hw_wr32(NULL, tcs + off_cmd_en, mask);
		vusb_hw_wr32(NULL, tcs + VUSB_TCS_IRQ_ENABLE, irq_en | 1u);
		vusb_hw_wr32(NULL, tcs + off_ctrl, VUSB_TCS_CONTROL_ENABLE);
		vusb_hw_wr32(NULL, tcs + off_ctrl, VUSB_TCS_CONTROL_ENABLE | VUSB_TCS_CONTROL_TRIGGER);
		for (uint32_t i = 0u; i < VUSB_RPMH_TRIES; i++) {
			if ((vusb_hw_rd32(NULL, tcs + VUSB_TCS_IRQ_STATUS) & 1u) != 0u) {
				ok = true;
				break;
			}
			vusb_kern_spin_us(NULL, 100u);
		}
		c = vusb_hw_rd32(NULL, tcs + off_ctrl);
		vusb_hw_wr32(NULL, tcs + off_ctrl, c & ~VUSB_TCS_CONTROL_TRIGGER);
		vusb_hw_wr32(NULL, tcs + off_ctrl, c & ~(VUSB_TCS_CONTROL_TRIGGER | VUSB_TCS_CONTROL_ENABLE));
		vusb_hw_wr32(NULL, tcs + off_cmd_en, 0u);
		vusb_hw_wr32(NULL, tcs + off_wait, 0u);
		vusb_hw_wr32(NULL, tcs + VUSB_TCS_IRQ_CLEAR, 1u);
		vusb_hw_wr32(NULL, tcs + VUSB_TCS_IRQ_ENABLE, irq_en);
	}
	if (!leaving) {
		hakios_rpmh_unlock();
	}
	return ok;
}

static bool
vusb_cold_power_rpmh(void)
{
	static const struct {
		const char *name;
		uint16_t mv;
	} k_usb_rails[5] = {
		{ "L1I_E0",   880u }, /* phy@fe3000 vdd-supply (pmh0110_i_l1) */
		{ "L3G_E0",  1200u }, /* phy@fe3000 vdda12-supply (pmh0110_g_l3) */
		{ "L3I_E0",   880u }, /* phy@fe3000 vdd_refgen-supply (pmh0110_i_l3) */
		{ "L15B_E0", 1800u }, /* eusb2-repeater@fd00 vdd18-supply (pmh0101_l15) */
		{ "L5B_E0",  3104u }, /* eusb2-repeater@fd00 vdd3-supply (pmh0101_l5, 0x2f5d00 uV) */
	};
	uint32_t cdb_sz = VUSB_CMD_DB_SIZE;
	const struct cmd_db_header *cdb = NULL;
	bool unmap_cdb = false;
#ifdef HAKIOS_MMIO_TEST
	cdb = (const struct cmd_db_header *)vusb_test_cmd_db(&cdb_sz);
#else
	vm_offset_t cdb_va = ml_io_map_unmappable((vm_offset_t)VUSB_CMD_DB_PHYS,
	    (vm_size_t)VUSB_CMD_DB_SIZE, VM_WIMG_WCOMB);
	if (cdb_va != 0) {
		cdb = (const struct cmd_db_header *)cdb_va;
		unmap_cdb = true;
	}
#endif
	if (cdb == NULL || !hakios_cmd_db_valid(cdb)) {
		if (unmap_cdb) {
			ml_io_unmap((vm_offset_t)cdb, (vm_size_t)VUSB_CMD_DB_SIZE);
		}
		vusb_kern_log(NULL, "VENICE-USB: cold_rpmh voted=0/5 err=-19(no_cmd_db)\n");
		return false;
	}
	/*
	 * SM8950 APPS DRV2 votes are shared across drivers with no refcounting
	 * (vendor_boot-0-merged.dts: L3G_E0 = ufsphy_mem vdda-pll, L3I_E0 =
	 * ufsphy_mem vdda-qref, L15B_E0 = wcd939x/wcd_usbss). Map RSC locally,
	 * vote the 5 USB LDOs ON once, and unmap immediately — NEVER zero them
	 * during USB init cleanup or step=usb quiesce (precedes step=ufs5 and
	 * ab_switch_b).
	 */
	uintptr_t rsc_va = vusb_kern_map(NULL, VUSB_RPMH_RSC_PHYS, VUSB_RPMH_RSC_SIZE);
	if (rsc_va == 0u) {
		if (unmap_cdb) {
			ml_io_unmap((vm_offset_t)cdb, (vm_size_t)VUSB_CMD_DB_SIZE);
		}
		vusb_kern_log(NULL, "VENICE-USB: cold_rpmh voted=0/5 err=-12(no_rsc)\n");
		return false;
	}

	uint32_t voted = 0u;
	uint32_t found = 0u;
	int err = 0;
	for (unsigned i = 0u; i < 5u; i++) {
		uint32_t addr = hakios_cmd_db_address(cdb, cdb_sz, k_usb_rails[i].name);
		if (addr == 0u || ((addr >> 16) & 0xfu) != CMD_DB_VRM) {
			continue;
		}
		found++;
		uint32_t addrs[3] = { addr, addr + 4u, addr + 8u };
		uint32_t vals[3] = { (uint32_t)k_usb_rails[i].mv, 1u, 7u };
		if (!vusb_rpmh_send_shared(rsc_va, VUSB_RPMH_TCS_OFF, addrs, vals, 3u, false)) {
			err = -5;
			break;
		}
		voted++;
	}
	vusb_kern_unmap(NULL, rsc_va, VUSB_RPMH_RSC_SIZE);
	if (unmap_cdb) {
		ml_io_unmap((vm_offset_t)cdb, (vm_size_t)VUSB_CMD_DB_SIZE);
	}
	if (voted > 0u) {
		vusb_kern_spin_us(NULL, 5000u);
	}
	char msg[128];
	snprintf(msg, sizeof(msg), "VENICE-USB: cold_rpmh voted=%u/%u found=%u err=%d\n",
	    voted, 5u, found, err);
	vusb_kern_log(NULL, msg);
	return (err == 0 && voted == 5u);
}

static bool
vusb_cold_enable_tcsr_gcc(void)
{
	uintptr_t tcsr_va = vusb_kern_map(NULL, VUSB_TCSRCC_BASE_PHYS, VUSB_TCSRCC_SIZE);
	if (tcsr_va != 0u) {
		uintptr_t ref_va = tcsr_va + (uintptr_t)(VUSB_TCSR_USB2_CLKREF_PHYS - VUSB_TCSRCC_BASE_PHYS);
		uint32_t v = vusb_hw_rd32(NULL, ref_va);
		if ((v & 1u) == 0u) {
			vusb_hw_wr32(NULL, ref_va, v | 1u);
		}
		vusb_kern_unmap(NULL, tcsr_va, VUSB_TCSRCC_SIZE);
	}

	uintptr_t gcc_va = vusb_kern_map(NULL, VUSB_GCC_USB_BASE_PHYS, VUSB_GCC_USB_SIZE);
	if (gcc_va == 0u) {
		vusb_kern_log(NULL, "VENICE-USB: cold_gcc map_fail=1 ok=0\n");
		return false;
	}
	/* 1. Release USB30_PRIM BCR if asserted */
	uint32_t bcr = vusb_hw_rd32(NULL, gcc_va + (uintptr_t)(VUSB_GCC_USB30_PRIM_BCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
	if ((bcr & 1u) != 0u) {
		vusb_hw_wr32(NULL, gcc_va + (uintptr_t)(VUSB_GCC_USB30_PRIM_BCR_PHYS - VUSB_GCC_USB_BASE_PHYS), 0u);
		vusb_kern_spin_us(NULL, 100u);
	}
	/* 2. Disable GDSC SW_COLLAPSE and poll PWR_ON */
	uintptr_t gdsc_va = gcc_va + (uintptr_t)(VUSB_GCC_USB30_PRIM_GDSC_PHYS - VUSB_GCC_USB_BASE_PHYS);
	uint32_t gdsc = vusb_hw_rd32(NULL, gdsc_va);
	if ((gdsc & VUSB_GCC_GDSC_SW_COLLAPSE) != 0u) {
		vusb_hw_wr32(NULL, gdsc_va, gdsc & ~VUSB_GCC_GDSC_SW_COLLAPSE);
	}
	for (uint32_t i = 0u; i < 2000u; i++) {
		gdsc = vusb_hw_rd32(NULL, gdsc_va);
		if ((gdsc & VUSB_GCC_PWR_ON_BIT) != 0u) {
			break;
		}
		vusb_kern_spin_us(NULL, 5u);
	}
	/* 3. Ensure master_clk_src is off parked XO (200 MHz GPLL0_OUT_MAIN, cfg=0x105) */
	uintptr_t mcfg_va = gcc_va + (uintptr_t)(VUSB_GCC_MASTER_CFG_RCGR_PHYS - VUSB_GCC_USB_BASE_PHYS);
	uintptr_t mcmd_va = gcc_va + (uintptr_t)(VUSB_GCC_MASTER_CMD_RCGR_PHYS - VUSB_GCC_USB_BASE_PHYS);
	uint32_t rcg = vusb_hw_rd32(NULL, mcfg_va);
	if ((rcg & 0x71fu) == 0u) {
		vusb_hw_wr32(NULL, mcfg_va, VUSB_GCC_MASTER_CFG_200MHZ);
		uint32_t cmd = vusb_hw_rd32(NULL, mcmd_va);
		vusb_hw_wr32(NULL, mcmd_va, cmd | VUSB_GCC_RCGR_UPDATE);
		for (uint32_t i = 0u; i < 200u; i++) {
			if ((vusb_hw_rd32(NULL, mcmd_va) & VUSB_GCC_RCGR_UPDATE) == 0u) {
				break;
			}
			vusb_kern_spin_us(NULL, 5u);
		}
		rcg = vusb_hw_rd32(NULL, mcfg_va);
	}
	/* 4. Enable 7 core CBCRs in dependency order; PIPE best-effort for HS-only */
	static const uint64_t k_core_cbcrs[7] = {
		VUSB_GCC_CFG_NOC_CBCR_PHYS,
		VUSB_GCC_AGGR_AXI_CBCR_PHYS,
		VUSB_GCC_MASTER_CBCR_PHYS,
		VUSB_GCC_SLEEP_CBCR_PHYS,
		VUSB_GCC_UTMI_CBCR_PHYS,
		VUSB_GCC_AUX_CBCR_PHYS,
		VUSB_GCC_COM_AUX_CBCR_PHYS,
	};
	bool ok = ((gdsc & VUSB_GCC_PWR_ON_BIT) != 0u);
	for (unsigned c = 0u; c < 7u; c++) {
		uintptr_t cva = gcc_va + (uintptr_t)(k_core_cbcrs[c] - VUSB_GCC_USB_BASE_PHYS);
		uint32_t cv = vusb_hw_rd32(NULL, cva);
		if ((cv & VUSB_GCC_CBCR_CLK_ENABLE) == 0u) {
			vusb_hw_wr32(NULL, cva, cv | VUSB_GCC_CBCR_CLK_ENABLE);
		}
		bool unhalted = false;
		for (uint32_t i = 0u; i < 1000u; i++) {
			cv = vusb_hw_rd32(NULL, cva);
			if ((cv & VUSB_GCC_CLK_OFF_BIT) == 0u) {
				unhalted = true;
				break;
			}
			vusb_kern_spin_us(NULL, 5u);
		}
		if (!unhalted) {
			ok = false;
		}
	}
	uintptr_t pva = gcc_va + (uintptr_t)(VUSB_GCC_PIPE_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS);
	uint32_t pv = vusb_hw_rd32(NULL, pva);
	if ((pv & VUSB_GCC_CBCR_CLK_ENABLE) == 0u) {
		vusb_hw_wr32(NULL, pva, pv | VUSB_GCC_CBCR_CLK_ENABLE);
	}
	uint32_t master = vusb_hw_rd32(NULL, gcc_va + (uintptr_t)(VUSB_GCC_MASTER_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
	uint32_t cfg = vusb_hw_rd32(NULL, gcc_va + (uintptr_t)(VUSB_GCC_CFG_NOC_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
	uint32_t aggr = vusb_hw_rd32(NULL, gcc_va + (uintptr_t)(VUSB_GCC_AGGR_AXI_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS));
	vusb_kern_unmap(NULL, gcc_va, VUSB_GCC_USB_SIZE);

	char msg[192];
	snprintf(msg, sizeof(msg),
	    "VENICE-USB: cold_gcc gdsc=0x%08x(pwr=%u) rcg=0x%08x master=0x%08x cfg=0x%08x aggr=0x%08x ok=%u\n",
	    gdsc, (gdsc & VUSB_GCC_PWR_ON_BIT) != 0u ? 1u : 0u, rcg, master, cfg, aggr, ok ? 1u : 0u);
	vusb_kern_log(NULL, msg);
	return ok;
}

static bool
vusb_cold_setup_smmu(void)
{
	uintptr_t smmu_va = (vusb_smmu_cold_va != 0u)
	    ? vusb_smmu_cold_va
	    : vusb_kern_map(NULL, VUSB_SMMU_BASE_PHYS, VUSB_SMMU_MAX_SIZE);
	if (smmu_va == 0u) {
		vusb_kern_log(NULL, "VENICE-USB: cold_smmu map_fail=1 ok=0\n");
		return false;
	}
	vusb_smmu_cold_va = smmu_va;
	uint32_t idr0 = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_IDR0);
	uint32_t idr1 = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_IDR1);
	uint32_t nsmrg = idr0 & 0xffu;
	if (nsmrg > VUSB_SMMU_MAX_SMRS) {
		nsmrg = VUSB_SMMU_MAX_SMRS;
	}
	uint32_t num_cbs = idr1 & 0xffu;
	if (num_cbs > 256u) {
		num_cbs = 256u;
	}
	uint32_t page_sz = ((idr1 >> 31) != 0u) ? 0x10000u : 0x1000u;
	uint32_t global_pgs = 2u << ((idr1 >> 28) & 7u);
	uint8_t cb_used[256];
	vusb_zero_mem(cb_used, (uint32_t)sizeof(cb_used));

	struct venice_smmu_inst_state *gst =
	    &g_venice_smmu_global_state.inst[VENICE_SMMU_INST_APPS];
	vsmmu_spin_lock(&gst->spinlock);
	venice_smmu_init_inst_locked(gst, VENICE_SMMU_INST_APPS);
	for (uint32_t c = 0u; c < num_cbs && c < VSMMU_MAX_CBS; c++) {
		if (vsmmu_bmap_test(gst->cb_active_bmap, c)) {
			cb_used[c] = 1u;
		}
	}

	int32_t slot = -1;
	for (uint32_t n = 0u; n < nsmrg && VUSB_SMMU_SMR(n) < 0xc00u; n++) {
		uint32_t smr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_SMR(n));
		if ((smr & VUSB_SMMU_SMR_VALID) == 0u) {
			continue;
		}
		uint32_t sid = smr & 0x7fffu;
		uint32_t mask = (smr >> 16) & 0x7fffu;
		if (venice_smmu_ternary_overlap((uint16_t)VUSB_USB_SID, 0u,
		        (uint16_t)sid, (uint16_t)mask)) {
			gst->multi_match_prevented_cnt++;
			vsmmu_spin_unlock(&gst->spinlock);
			vusb_kern_log(NULL, "VENICE-USB: cold_smmu err=sid_already_mapped ok=0\n");
			return false;
		}
		uint32_t s2cr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_S2CR(n));
		if (((s2cr >> 16) & 3u) == 0u) {
			uint32_t cb = s2cr & 0xffu;
			if (cb < num_cbs) {
				cb_used[cb] = 1u;
			}
		}
	}
	/* Strictly use USB cold-boot dedicated SMR[16], fallback only dynamic SMR[48..135]
	 * (disjoint from Touch SMR[17..19] and XBL/ADSP/FastRPC/Wi-Fi SMR[0..15]!) */
	for (uint32_t pass = 0u; pass < 2u && slot < 0; pass++) {
		uint32_t s_start = (pass == 0u) ?
		    VSMMU_APPS_USB_COLD_SMR_BASE : VSMMU_APPS_DYN_SMR_BASE;
		uint32_t s_end = (pass == 0u) ?
		    (VSMMU_APPS_USB_COLD_SMR_BASE + VSMMU_APPS_USB_COLD_SMR_CNT) :
		    VSMMU_APPS_DYN_SMR_LIMIT;
		if (s_end > nsmrg) {
			s_end = nsmrg;
		}
		for (uint32_t n = s_start; n < s_end && VUSB_SMMU_SMR(n) < 0xc00u; n++) {
			if (vsmmu_bmap_test(gst->smr_active_bmap, n)) {
				continue;
			}
			uint32_t smr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_SMR(n));
			if ((smr & VUSB_SMMU_SMR_VALID) == 0u) {
				slot = (int32_t)n;
				break;
			}
		}
	}
	if (slot < 0) {
		vsmmu_spin_unlock(&gst->spinlock);
		if (!vusb_smmu_cold.sim_cleared_handoff) {
			vusb_kern_unmap(NULL, smmu_va, VUSB_SMMU_MAX_SIZE);
			vusb_smmu_cold_va = 0u;
		}
		vusb_kern_log(NULL, "VENICE-USB: cold_smmu err=no_free_smr ok=0\n");
		return false;
	}

	uintptr_t g1_va = smmu_va + (uintptr_t)page_sz;
	int32_t cb_sel = -1;
	uint32_t orig_cbar = 0u, orig_cba2r = 0u;
	uint32_t rb_cbar = 0u, rb_cba2r = 0u;
	/* Strictly use USB cold-boot dedicated CB[16], fallback only dynamic CB[36..83]
	 * (disjoint from Touch CB[17..19] and TZ/HYP CB[84..86]!) */
	for (uint32_t pass = 0u; pass < 2u && cb_sel < 0; pass++) {
		uint32_t start = (pass == 0u) ?
		    VSMMU_APPS_USB_COLD_CB_BASE : VSMMU_APPS_DYN_CB_BASE;
		uint32_t end = (pass == 0u) ?
		    (VSMMU_APPS_USB_COLD_CB_BASE + VSMMU_APPS_USB_COLD_CB_CNT) :
		    VSMMU_APPS_DYN_CB_LIMIT;
		if (end > num_cbs) {
			end = num_cbs;
		}
		for (uint32_t cb = start; cb < end; cb++) {
			if (cb_used[cb] != 0u) {
				continue;
			}
			uint64_t cb_off = (uint64_t)(global_pgs + cb) * (uint64_t)page_sz;
			if (cb_off + page_sz > VUSB_SMMU_MAX_SIZE) {
				continue;
			}
			uintptr_t cb_va = smmu_va + (uintptr_t)cb_off;
			uint32_t csctlr = vusb_hw_rd32(NULL, cb_va + VUSB_SMMU_CB_SCTLR);
			if ((csctlr & 1u) != 0u) {
				continue;
			}
			uint32_t ocbar = vusb_hw_rd32(NULL, g1_va + VUSB_SMMU_CBAR(cb));
			uint32_t ocba2r = vusb_hw_rd32(NULL, g1_va + VUSB_SMMU_CBA2R(cb));
			/* Strictly skip non-reset Stage-2 / S1+S2 / EL2-owned CBs BEFORE any write! */
			if (ocbar == 0xffffffffu ||
			    (ocbar != 0u && (ocbar & 0x30000u) != 0x10000u) ||
			    (ocba2r != 0u && (ocba2r & ~1u) != 0u)) {
				continue;
			}
			vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_SCTLR, 0u);
			vusb_hw_wr32(NULL, g1_va + VUSB_SMMU_CBA2R(cb), VUSB_SMMU_CBA2R_VA64);
			vusb_hw_wr32(NULL, g1_va + VUSB_SMMU_CBAR(cb), VUSB_SMMU_CBAR_BYPASS_S1);
			uint32_t tcba2r = vusb_hw_rd32(NULL, g1_va + VUSB_SMMU_CBA2R(cb));
			uint32_t tcbar = vusb_hw_rd32(NULL, g1_va + VUSB_SMMU_CBAR(cb));
			if ((tcba2r & 1u) == 0u || (tcbar & 0x30000u) != 0x10000u) {
				vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_SCTLR, 0u);
				continue;
			}
			cb_sel = (int32_t)cb;
			orig_cbar = ocbar;
			orig_cba2r = ocba2r;
			rb_cbar = tcbar;
			rb_cba2r = tcba2r;
			break;
		}
	}
	if (cb_sel < 0) {
		vsmmu_spin_unlock(&gst->spinlock);
		if (!vusb_smmu_cold.sim_cleared_handoff) {
			vusb_kern_unmap(NULL, smmu_va, VUSB_SMMU_MAX_SIZE);
			vusb_smmu_cold_va = 0u;
		}
		vusb_kern_log(NULL, "VENICE-USB: cold_smmu err=no_free_cb ok=0\n");
		return false;
	}

	uint32_t cb_idx = (uint32_t)cb_sel;
	uint32_t s_idx = (uint32_t)slot;
	uintptr_t cb_va = smmu_va + (uintptr_t)((uint64_t)(global_pgs + cb_idx) * (uint64_t)page_sz);
	vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_TCR2, 0x60u);
	vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_TCR, 0u);
	vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_TTBR0_LO, 0u);
	vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_TTBR0_HI, 0u);
	vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_TTBR1_LO, 0u);
	vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_TTBR1_HI, 0u);
	vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_FSR, 0xffffffffu);
	vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_SCTLR, VUSB_SMMU_CB_SCTLR_BYPASS);

	uint32_t orig_smr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_SMR(s_idx));
	if ((orig_smr & VUSB_SMMU_SMR_VALID) != 0u) {
		vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_SCTLR, 0u);
		vsmmu_spin_unlock(&gst->spinlock);
		if (!vusb_smmu_cold.sim_cleared_handoff) {
			vusb_kern_unmap(NULL, smmu_va, VUSB_SMMU_MAX_SIZE);
			vusb_smmu_cold_va = 0u;
		}
		vusb_kern_log(NULL, "VENICE-USB: cold_smmu err=smr_raced ok=0\n");
		return false;
	}
	orig_smr = 0u;
	uint32_t want_smr = VUSB_SMMU_SMR_VALID | VUSB_USB_SID;
	uint32_t want_s2cr = cb_idx;
	vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_S2CR(s_idx), want_s2cr);
	__asm__ volatile ("dsb sy" ::: "memory");
	vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_SMR(s_idx), want_smr);
	__asm__ volatile ("dsb sy" ::: "memory");
	uint32_t got_smr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_SMR(s_idx));
	uint32_t got_s2cr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_S2CR(s_idx));
	uint32_t got_sctlr = vusb_hw_rd32(NULL, cb_va + VUSB_SMMU_CB_SCTLR);
	bool ok = (got_smr == want_smr && (got_s2cr & 0x300ffu) == want_s2cr && (got_sctlr & 1u) == 0u);
	if (ok) {
		vusb_smmu_cold.owned = true;
		vusb_smmu_cold.slot = s_idx;
		vusb_smmu_cold.orig_smr = 0u;
		vusb_smmu_cold.orig_s2cr = 0u;
		vusb_smmu_cold.cb = cb_idx;
		vusb_smmu_cold.orig_cbar = orig_cbar;
		vusb_smmu_cold.orig_cba2r = orig_cba2r;
		vusb_smmu_cold.orig_sctlr = 0u;
		vusb_smmu_cold.page_sz = page_sz;
		vusb_smmu_cold.global_pgs = global_pgs;
		if (s_idx < VSMMU_MAX_SMRS) {
			vsmmu_bmap_set(gst->smr_active_bmap, s_idx);
			gst->smr_owner[s_idx] = (uint8_t)VENICE_SMMU_CLIENT_USB_COLD;
		}
		if (cb_idx < VSMMU_MAX_CBS) {
			vsmmu_bmap_set(gst->cb_active_bmap, cb_idx);
			gst->cb_owner[cb_idx] = (uint8_t)VENICE_SMMU_CLIENT_USB_COLD;
		}
	} else {
		vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_SMR(s_idx), 0u);
		vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_S2CR(s_idx), 0u);
		vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_SCTLR, 0u);
		if (!vusb_smmu_cold.sim_cleared_handoff) {
			vusb_kern_unmap(NULL, smmu_va, VUSB_SMMU_MAX_SIZE);
			vusb_smmu_cold_va = 0u;
		}
	}
	vsmmu_spin_unlock(&gst->spinlock);

	char msg[224];
	snprintf(msg, sizeof(msg),
	    "VENICE-USB: cold_smmu slot=%u cb=%u smr=0x%08x s2cr=0x%08x cbar=0x%08x cba2r=0x%08x sctlr=0x%08x ok=%u ocbar=0x%08x ocba2r=0x%08x\n",
	    s_idx, cb_idx, got_smr, got_s2cr, rb_cbar, rb_cba2r, got_sctlr, ok ? 1u : 0u,
	    orig_cbar, orig_cba2r);
	vusb_kern_log(NULL, msg);
	return ok;
}

static bool
vusb_cold_restore_smmu(void)
{
	if ((!vusb_smmu_cold.owned && !vusb_smmu_cold.sim_cleared_handoff) ||
	    vusb_smmu_cold_va == 0u) {
		return true;
	}
	bool ok = true;
	uintptr_t smmu_va = vusb_smmu_cold_va;
	struct venice_smmu_inst_state *gst =
	    &g_venice_smmu_global_state.inst[VENICE_SMMU_INST_APPS];
	vsmmu_spin_lock(&gst->spinlock);
	venice_smmu_init_inst_locked(gst, VENICE_SMMU_INST_APPS);
	if (vusb_smmu_cold.owned) {
		uint32_t expect_smr = VUSB_SMMU_SMR_VALID | VUSB_USB_SID;
		uint32_t cur_smr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_SMR(vusb_smmu_cold.slot));
		if ((cur_smr & VUSB_SMMU_SMR_VALID) == 0u || cur_smr == expect_smr) {
			uintptr_t cb_va = smmu_va + (uintptr_t)((uint64_t)(vusb_smmu_cold.global_pgs + vusb_smmu_cold.cb) * (uint64_t)vusb_smmu_cold.page_sz);
			vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_SMR(vusb_smmu_cold.slot), 0u);
			vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_S2CR(vusb_smmu_cold.slot), 0u);
			__asm__ volatile ("dsb sy" ::: "memory");
			vusb_hw_wr32(NULL, cb_va + VUSB_SMMU_CB_SCTLR, 0u);
			__asm__ volatile ("dsb sy" ::: "memory");
			uint32_t got_smr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_SMR(vusb_smmu_cold.slot));
			uint32_t got_s2cr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_S2CR(vusb_smmu_cold.slot));
			uint32_t got_sctlr = vusb_hw_rd32(NULL, cb_va + VUSB_SMMU_CB_SCTLR);
			ok = ok && (got_smr == 0u && got_s2cr == 0u && got_sctlr == 0u);
			if (vusb_smmu_cold.slot < VSMMU_MAX_SMRS) {
				gst->smr_owner[vusb_smmu_cold.slot] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
				vsmmu_bmap_clear(gst->smr_active_bmap, vusb_smmu_cold.slot);
			}
			if (vusb_smmu_cold.cb < VSMMU_MAX_CBS) {
				gst->cb_owner[vusb_smmu_cold.cb] = (uint8_t)VENICE_SMMU_CLIENT_NONE;
				vsmmu_bmap_clear(gst->cb_active_bmap, vusb_smmu_cold.cb);
			}
		} else {
			gst->foreign_teardown_prevented_cnt++;
			ok = false;
		}
		vusb_smmu_cold.owned = false;
	}
	vsmmu_spin_unlock(&gst->spinlock);
	if (vusb_smmu_cold.sim_cleared_handoff) {
		vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_S2CR(vusb_smmu_cold.handoff_slot), vusb_smmu_cold.handoff_orig_s2cr);
		__asm__ volatile ("dsb sy" ::: "memory");
		vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_SMR(vusb_smmu_cold.handoff_slot), vusb_smmu_cold.handoff_orig_smr);
		__asm__ volatile ("dsb sy" ::: "memory");
		uint32_t got_smr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_SMR(vusb_smmu_cold.handoff_slot));
		uint32_t got_s2cr = vusb_hw_rd32(NULL, smmu_va + VUSB_SMMU_S2CR(vusb_smmu_cold.handoff_slot));
		ok = ok && (got_smr == vusb_smmu_cold.handoff_orig_smr &&
		    got_s2cr == vusb_smmu_cold.handoff_orig_s2cr);
		vusb_smmu_cold.sim_cleared_handoff = false;
	}
	return ok;
}

static void
vusb_cold_cleanup_init(void)
{
	/* Restore only USB-exclusive SMMU SID 0x40 state; never release shared RPMh rails. */
	(void)vusb_cold_restore_smmu();
	if (vusb_smmu_cold_va != 0u) {
		vusb_kern_unmap(NULL, vusb_smmu_cold_va, VUSB_SMMU_MAX_SIZE);
		vusb_smmu_cold_va = 0u;
	}
}

static const struct vusb_cdc_ops vusb_cdc_ops_tbl;

static void
vusb_cold_sim_teardown(const struct vusb_probe_result *res)
{
	bool gdsc_off = false;
	bool smr_cleared = false;
	if (res->gdsc_pwr_on && res->clocks_unhalted && res->dwc3_probed) {
		uintptr_t dwc_va = vusb_kern_map(NULL, VUSB_DWC3_BASE_PHYS, VUSB_DWC3_SIZE);
		if (dwc_va != 0u) {
			uint32_t dctl = vusb_hw_rd32(NULL, dwc_va + VUSB_DWC3_DCTL);
			vusb_hw_wr32(NULL, dwc_va + VUSB_DWC3_DCTL, dctl & ~VUSB_DWC3_DCTL_RUN_STOP);
			for (uint32_t i = 0u; i < 2000u; i++) {
				if ((vusb_hw_rd32(NULL, dwc_va + VUSB_DWC3_DSTS) & VUSB_DWC3_DSTS_DEVCTRLHLT) != 0u) {
					break;
				}
				vusb_kern_spin_us(NULL, 5u);
			}
			/* Flip PRTCAPDIR to Host (1) to also exercise cold-boot mode switch. */
			uint32_t gctl = vusb_hw_rd32(NULL, dwc_va + VUSB_DWC3_GCTL);
			vusb_hw_wr32(NULL, dwc_va + VUSB_DWC3_GCTL,
			    (gctl & ~VUSB_DWC3_GCTL_PRTCAPDIR_MASK) | (1u << 12));
			vusb_kern_unmap(NULL, dwc_va, VUSB_DWC3_SIZE);
		}
	}
	uintptr_t gcc_va = vusb_kern_map(NULL, VUSB_GCC_USB_BASE_PHYS, VUSB_GCC_USB_SIZE);
	if (gcc_va != 0u) {
		uintptr_t pipe_va = gcc_va + (uintptr_t)(VUSB_GCC_PIPE_CBCR_PHYS - VUSB_GCC_USB_BASE_PHYS);
		vusb_hw_wr32(NULL, pipe_va, vusb_hw_rd32(NULL, pipe_va) & ~VUSB_GCC_CBCR_CLK_ENABLE);
		static const uint64_t k_core_cbcrs[7] = {
			VUSB_GCC_COM_AUX_CBCR_PHYS,
			VUSB_GCC_AUX_CBCR_PHYS,
			VUSB_GCC_UTMI_CBCR_PHYS,
			VUSB_GCC_SLEEP_CBCR_PHYS,
			VUSB_GCC_MASTER_CBCR_PHYS,
			VUSB_GCC_AGGR_AXI_CBCR_PHYS,
			VUSB_GCC_CFG_NOC_CBCR_PHYS,
		};
		for (unsigned c = 0u; c < 7u; c++) {
			uintptr_t cva = gcc_va + (uintptr_t)(k_core_cbcrs[c] - VUSB_GCC_USB_BASE_PHYS);
			vusb_hw_wr32(NULL, cva, vusb_hw_rd32(NULL, cva) & ~VUSB_GCC_CBCR_CLK_ENABLE);
		}
		uintptr_t gdsc_va = gcc_va + (uintptr_t)(VUSB_GCC_USB30_PRIM_GDSC_PHYS - VUSB_GCC_USB_BASE_PHYS);
		vusb_hw_wr32(NULL, gdsc_va, vusb_hw_rd32(NULL, gdsc_va) | VUSB_GCC_GDSC_SW_COLLAPSE);
		for (uint32_t i = 0u; i < 2000u; i++) {
			if ((vusb_hw_rd32(NULL, gdsc_va) & VUSB_GCC_PWR_ON_BIT) == 0u) {
				gdsc_off = true;
				break;
			}
			vusb_kern_spin_us(NULL, 5u);
		}
		vusb_kern_unmap(NULL, gcc_va, VUSB_GCC_USB_SIZE);
	}
	uintptr_t tcsr_va = vusb_kern_map(NULL, VUSB_TCSRCC_BASE_PHYS, VUSB_TCSRCC_SIZE);
	if (tcsr_va != 0u) {
		uintptr_t ref_va = tcsr_va + (uintptr_t)(VUSB_TCSR_USB2_CLKREF_PHYS - VUSB_TCSRCC_BASE_PHYS);
		vusb_hw_wr32(NULL, ref_va, vusb_hw_rd32(NULL, ref_va) & ~1u);
		vusb_kern_unmap(NULL, tcsr_va, VUSB_TCSRCC_SIZE);
	}
	if (res->sid40_mapped) {
		uintptr_t smmu_va = (vusb_smmu_cold_va != 0u)
		    ? vusb_smmu_cold_va
		    : vusb_kern_map(NULL, VUSB_SMMU_BASE_PHYS, VUSB_SMMU_MAX_SIZE);
		if (smmu_va != 0u) {
			vusb_smmu_cold_va = smmu_va;
			vusb_smmu_cold.sim_cleared_handoff = true;
			vusb_smmu_cold.handoff_slot = res->sid40_slot;
			vusb_smmu_cold.handoff_orig_smr = res->sid40_smr;
			vusb_smmu_cold.handoff_orig_s2cr = res->sid40_s2cr;
			vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_SMR(res->sid40_slot), 0u);
			__asm__ volatile ("dsb sy" ::: "memory");
			vusb_hw_wr32(NULL, smmu_va + VUSB_SMMU_S2CR(res->sid40_slot), 0u);
			__asm__ volatile ("dsb sy" ::: "memory");
			smr_cleared = true;
		}
	}
	if (res->repeater_apid >= 0 && res->repeater_owner == VUSB_REPEATER_EE) {
		uintptr_t wr_va = vusb_kern_map_spmi_wr((uint32_t)res->repeater_apid);
		if (wr_va != 0u) {
			(void)vusb_spmi_chnl_wr8(&vusb_cdc_ops_tbl, wr_va, 0x46u, 0x00u);
			vusb_kern_unmap(NULL, wr_va, VUSB_SPMI_V8_CHNLS_STRIDE);
		}
	}
	char msg[128];
	snprintf(msg, sizeof(msg), "VENICE-USB: cold_sim=1 gdsc_off=%u smr_cleared=%u\n",
	    gdsc_off ? 1u : 0u, smr_cleared ? 1u : 0u);
	vusb_kern_log(NULL, msg);
}

static void
vusb_kern_on_ncm_rx(void *ctx __unused, const uint8_t *frame, uint32_t len)
{
	if (frame == NULL || len < VNCM_ETH_MIN_LEN || len > VNCM_ETH_MAX_LEN) {
		return;
	}
	if (!vusb_ncm_has_hmac) {
		for (uint32_t i = 0u; i < 6u; i++) {
			vusb_ncm_first_hmac[i] = frame[6u + i];
		}
		vusb_ncm_has_hmac = true;
	}
	uint32_t next = (vusb_ncm_rx_head + 1u) & (VUSB_NCM_RX_Q_SLOTS - 1u);
	if (next == vusb_ncm_rx_tail) {
		vusb_cdc.ncm_rx_drops++;
		return;
	}
	vusb_copy_mem(vusb_ncm_rx_q[vusb_ncm_rx_head], frame, len);
	vusb_ncm_rx_q_len[vusb_ncm_rx_head] = (uint16_t)len;
	vusb_ncm_rx_head = next;
}

static bool
vusb_bsd_tx_lock(void)
{
	for (uint32_t i = 0u; i < 100000u; i++) {
		if (__atomic_exchange_n(&vusb_bsd_tx_spin, 1u, __ATOMIC_ACQUIRE) == 0u) {
			return true;
		}
	}
	return false;
}

static void
vusb_bsd_tx_unlock(void)
{
	__atomic_store_n(&vusb_bsd_tx_spin, 0u, __ATOMIC_RELEASE);
}

/* Runs on USB reset, disconnect or deconfiguration. The RX queue is
 * controller-serialized. Do not nest its lock with the BSD producer lock. */
static void
vusb_kern_on_ncm_close(void *ctx __unused)
{
	__atomic_store_n(&vusb_bsd_tx_enabled, 0u, __ATOMIC_RELEASE);
	vusb_ncm_rx_tail = vusb_ncm_rx_head;
	__atomic_add_fetch(&vusb_bsd_generation, 1u, __ATOMIC_RELEASE);
}

static bool
vusb_bsd_flush_tx_ring(void)
{
	if (!vusb_bsd_tx_lock()) {
		return false;
	}
	__atomic_store_n(&vusb_bsd_tx_tail,
	    __atomic_load_n(&vusb_bsd_tx_head, __ATOMIC_RELAXED), __ATOMIC_RELEASE);
	vusb_bsd_tx_unlock();
	return true;
}

static inline bool
vusb_bsd_pending(void)
{
	return __atomic_load_n(&vusb_bsd_tx_head, __ATOMIC_ACQUIRE) !=
	       __atomic_load_n(&vusb_bsd_tx_tail, __ATOMIC_ACQUIRE);
}

static inline bool
vusb_bsd_live(uint32_t generation)
{
	return __atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) != 0u &&
	       __atomic_load_n(&vusb_poll_stop, __ATOMIC_ACQUIRE) == 0u &&
	       __atomic_load_n(&vusb_bsd_generation, __ATOMIC_ACQUIRE) == generation;
}

static bool
vusb_bsd_try_enqueue_tx(const uint8_t *tmp, uint32_t length, uint32_t generation)
{
	if (!vusb_bsd_tx_lock()) {
		return false;
	}
	bool queued = false;
	if (__atomic_load_n(&vusb_bsd_tx_enabled, __ATOMIC_ACQUIRE) != 0u &&
	    vusb_bsd_live(generation) &&
	    generation == __atomic_load_n(&vusb_bsd_seen, __ATOMIC_ACQUIRE)) {
		uint32_t head = __atomic_load_n(&vusb_bsd_tx_head, __ATOMIC_RELAXED);
		uint32_t used = head - __atomic_load_n(&vusb_bsd_tx_tail, __ATOMIC_ACQUIRE);
		if (used < VUSB_BSD_TX_RING_SLOTS) {
			uint32_t slot = head & (VUSB_BSD_TX_RING_SLOTS - 1u);
			vusb_copy_mem(vusb_bsd_tx_ring[slot], tmp, length);
			vusb_bsd_tx_len[slot] = (uint16_t)length;
			__atomic_store_n(&vusb_bsd_tx_head, head + 1u, __ATOMIC_RELEASE);
			__atomic_fetch_add(&vusb_bsd_tx_frames, 1u, __ATOMIC_RELAXED);
			queued = true;
		}
	}
	vusb_bsd_tx_unlock();
	return queued;
}

/*
 * hakios_net_link.transmit callback (called in thread context under net.c tx_lock).
 * NEVER touches DWC3 MMIO or vusb_spin: copies frame into static 256-slot BSS ring,
 * and if full while background polling is active (IRQs ON), yields in bounded 50 us
 * intervals so multi-megabyte TCP bursts pace cleanly to USB 2.0 HS wire speed with 0 drops.
 */
static bool
venice_usb_bsd_tx(mbuf_t packet, size_t length)
{
	uint32_t generation = __atomic_load_n(&vusb_bsd_generation, __ATOMIC_ACQUIRE);
	if (packet == NULL || length < VNCM_ETH_MIN_LEN || length > HAKIOS_NET_FRAME_MAX ||
	    __atomic_load_n(&vusb_bsd_tx_enabled, __ATOMIC_ACQUIRE) == 0u) {
		__atomic_fetch_add(&vusb_bsd_tx_drops, 1u, __ATOMIC_RELAXED);
		return false;
	}
	uint8_t tmp[HAKIOS_NET_FRAME_MAX];
	if (mbuf_copydata(packet, 0, length, tmp) != 0) {
		__atomic_fetch_add(&vusb_bsd_tx_drops, 1u, __ATOMIC_RELAXED);
		return false;
	}
	bool queued = vusb_bsd_try_enqueue_tx(tmp, (uint32_t)length, generation);
	if (!queued &&
	    __atomic_load_n(&vusb_poll_running, __ATOMIC_ACQUIRE) != 0u &&
	    ml_get_interrupts_enabled()) {
		for (uint32_t spin = 0u; spin < VUSB_BSD_TX_BACKPRESSURE_SPINS && !queued; spin++) {
			if (__atomic_load_n(&vusb_bsd_tx_enabled, __ATOMIC_ACQUIRE) == 0u ||
			    !vusb_bsd_live(generation)) {
				break;
			}
			thread_wakeup(&vusb_poll_wait_evt);
			delay_for_interval(VUSB_BSD_TX_BACKPRESSURE_US, NSEC_PER_USEC);
			queued = vusb_bsd_try_enqueue_tx(tmp, (uint32_t)length, generation);
		}
	}
	if (!queued) {
		__atomic_fetch_add(&vusb_bsd_tx_drops, 1u, __ATOMIC_RELAXED);
	} else {
		__atomic_store_n(&vusb_cdc.last_activity_ns, vusb_kern_now_ns(NULL), __ATOMIC_RELEASE);
		thread_wakeup(&vusb_poll_wait_evt);
	}
	return queued;
}

static const struct vusb_cdc_ops vusb_cdc_ops_tbl;

static void
vusb_bsd_fill_sin(struct sockaddr_in *sin, uint32_t ip_be)
{
	vusb_zero_mem(sin, (uint32_t)sizeof(*sin));
	sin->sin_len = (uint8_t)sizeof(*sin);
	sin->sin_family = AF_INET;
	uint8_t b[4] = {
		(uint8_t)((ip_be >> 24) & 0xffu),
		(uint8_t)((ip_be >> 16) & 0xffu),
		(uint8_t)((ip_be >> 8) & 0xffu),
		(uint8_t)(ip_be & 0xffu),
	};
	vusb_copy_mem(&sin->sin_addr.s_addr, b, 4u);
}

/*
 * Configure en<unit> via kernel socket KPI (IRQs ON, outside vusb_spin):
 *   1. PF_INET DGRAM: SIOCGIFFLAGS -> IFF_UP|IFF_RUNNING -> SIOCSIFFLAGS,
 *      then SIOCAIFADDR <ip_be>/255.255.255.0 bcast <(ip_be & ~0xff)|0xff>.
 *   2. PF_INET6 DGRAM: SIOCPROTOATTACH_IN6 + SIOCLL_START (fe80::56:45ff:fe4e:4901).
 */
static void
vusb_bsd_configure_if(unsigned unit, uint32_t ip_be)
{
	char ifname[IFNAMSIZ];
	vusb_zero_mem(ifname, (uint32_t)sizeof(ifname));
	snprintf(ifname, sizeof(ifname), "en%u", unit);

	int flags_rc = -1;
	int addr_rc = -1;
	int v6_att_rc = -1;
	int v6_ll_rc = -1;

	socket_t so4 = NULL;
	int rc4 = sock_socket(PF_INET, SOCK_DGRAM, 0, NULL, NULL, &so4);
	if (rc4 == 0 && so4 != NULL) {
		struct ifreq ifr;
		vusb_zero_mem(&ifr, (uint32_t)sizeof(ifr));
		vusb_copy_mem(ifr.ifr_name, ifname, (uint32_t)strlen(ifname));
		flags_rc = sock_ioctl(so4, SIOCGIFFLAGS, &ifr);
		if (flags_rc == 0) {
			ifr.ifr_flags = (short)(ifr.ifr_flags | IFF_UP | IFF_RUNNING);
			flags_rc = sock_ioctl(so4, SIOCSIFFLAGS, &ifr);
		}

		struct ifaliasreq ifra;
		vusb_zero_mem(&ifra, (uint32_t)sizeof(ifra));
		vusb_copy_mem(ifra.ifra_name, ifname, (uint32_t)strlen(ifname));
		struct sockaddr_in s_addr, s_mask, s_bcast;
		vusb_bsd_fill_sin(&s_addr, ip_be);
		vusb_bsd_fill_sin(&s_mask, VNCM_DEFAULT_SUBNET_BE);
		vusb_bsd_fill_sin(&s_bcast, (ip_be & VNCM_DEFAULT_SUBNET_BE) | 0xffu);
		vusb_copy_mem(&ifra.ifra_addr, &s_addr, (uint32_t)sizeof(s_addr));
		vusb_copy_mem(&ifra.ifra_mask, &s_mask, (uint32_t)sizeof(s_mask));
		vusb_copy_mem(&ifra.ifra_broadaddr, &s_bcast, (uint32_t)sizeof(s_bcast));
		addr_rc = sock_ioctl(so4, SIOCAIFADDR, &ifra);

		sock_close(so4);
	} else {
		flags_rc = rc4;
		addr_rc = rc4;
	}

	socket_t so6 = NULL;
	int rc6 = sock_socket(PF_INET6, SOCK_DGRAM, 0, NULL, NULL, &so6);
	if (rc6 == 0 && so6 != NULL) {
		struct in6_aliasreq in6ra;
		vusb_zero_mem(&in6ra, (uint32_t)sizeof(in6ra));
		vusb_copy_mem(in6ra.ifra_name, ifname, (uint32_t)strlen(ifname));
		v6_att_rc = sock_ioctl(so6, SIOCPROTOATTACH_IN6, &in6ra);
		vusb_zero_mem(&in6ra, (uint32_t)sizeof(in6ra));
		vusb_copy_mem(in6ra.ifra_name, ifname, (uint32_t)strlen(ifname));
		v6_ll_rc = sock_ioctl(so6, SIOCLL_START, &in6ra);
		sock_close(so6);
	} else {
		v6_att_rc = rc6;
		v6_ll_rc = rc6;
	}

	vusb_bsd_configured = (flags_rc == 0 && addr_rc == 0);
	char cmsg[160];
	snprintf(cmsg, sizeof(cmsg),
	    "VENICE-USB-BSD-CFG: if=en%u flags_rc=%d addr_rc=%d v6_att_rc=%d v6_ll_rc=%d\n",
	    unit, flags_rc, addr_rc, v6_att_rc, v6_ll_rc);
	vusb_kern_log(NULL, cmsg);
}

void
hakios_usb_get_live_state(struct hakios_usb_live_state *out)
{
	if (out == NULL) {
		return;
	}
	vusb_zero_mem(out, (uint32_t)sizeof(*out));
	out->version = HAKIOS_USB_LIVE_STATE_VERSION;
	bool active = (__atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) != 0u) &&
	    vusb_cdc.active && !vusb_cdc.quiesced;
	bool conn = active && vusb_cdc.usb_connected;
	bool cfg = conn && vusb_cdc.configured;
	bool vbus_known = (__atomic_load_n(&vusb_vbus_known, __ATOMIC_ACQUIRE) != 0u);
	bool vbus = vbus_known
	    ? (__atomic_load_n(&vusb_vbus_present, __ATOMIC_ACQUIRE) != 0u)
	    : conn;
	int32_t mv = __atomic_load_n(&vusb_vbus_mv, __ATOMIC_ACQUIRE);
	if (mv <= 0) {
		mv = (vbus || conn) ? 5000 : -1;
	}
	out->active = active ? 1u : 0u;
	out->usb_connected = conn ? 1u : 0u;
	out->usb_suspended = (conn && vusb_cdc.usb_suspended) ? 1u : 0u;
	out->configured = cfg ? 1u : 0u;
	out->high_speed = vusb_cdc.high_speed ? 1u : 0u;
	out->ncm_enabled = vusb_cdc.net_enabled ? 1u : 0u;
	out->ncm_alt = cfg ? vusb_cdc.ncm_alt : 0u;
	out->bsd_link_up = vusb_bsd_link_up ? 1u : 0u;
	out->dtr_active = (cfg && vusb_cdc.dtr_active) ? 1u : 0u;
	out->vbus_present = (vbus || conn) ? 1u : 0u;
	out->usb_cons_locked = active ? 1u : 0u;
	out->cold_boot_self = __atomic_load_n(&vusb_did_cold_boot, __ATOMIC_ACQUIRE) ? 1u : 0u;
	out->vid = VUSB_CDC_VID;
	out->pid = vusb_cdc.net_enabled ? VUSB_CDC_PID_COMP : VUSB_CDC_PID;
	out->max_power_ma = cfg ? 500u : (conn ? 100u : 0u);
	out->vbus_mv = mv;
	out->bsd_unit = (uint32_t)vusb_bsd_unit;
	out->usb_resets = vusb_cdc.usb_resets;
	out->usb_disconnects = vusb_cdc.usb_disconnects;
	out->rep_reinit_count = vusb_cdc.rep_reinit_count;
	out->ncm_rx_frames = vusb_cdc.ncm_rx_frames;
	out->ncm_tx_frames = vusb_cdc.ncm_tx_frames;
	out->ncm_tx_ntbs = vusb_cdc.ncm_tx_ntbs;
	out->bsd_tx_frames = __atomic_load_n(&vusb_bsd_tx_frames, __ATOMIC_RELAXED);
	out->bsd_tx_drops = __atomic_load_n(&vusb_bsd_tx_drops, __ATOMIC_RELAXED);
}

static void
vusb_sync_ecosystem_outside_lock(bool force)
{
	if (!ml_get_interrupts_enabled()) {
		return;
	}
	struct hakios_usb_live_state snap;
	hakios_usb_get_live_state(&snap);

	uint32_t bat_sig = 0x80000000u |
	    ((uint32_t)snap.usb_connected << 20) |
	    ((uint32_t)snap.usb_suspended << 19) |
	    ((uint32_t)snap.configured << 18) |
	    (snap.max_power_ma & 0x3ffffu);
	if (force || bat_sig != __atomic_load_n(&vusb_last_bat_sig, __ATOMIC_ACQUIRE)) {
		__atomic_store_n(&vusb_last_bat_sig, bat_sig, __ATOMIC_RELEASE);
		hakios_battery_notify_usb_state(snap.usb_connected != 0u,
		    snap.configured != 0u, snap.max_power_ma);
	}

	uint32_t pub_sig = 0x80000000u |
	    ((uint32_t)snap.active << 24) |
	    ((uint32_t)snap.usb_connected << 23) |
	    ((uint32_t)snap.usb_suspended << 22) |
	    ((uint32_t)snap.configured << 21) |
	    (((uint32_t)snap.ncm_alt & 3u) << 19) |
	    ((uint32_t)snap.bsd_link_up << 18) |
	    ((uint32_t)snap.dtr_active << 17) |
	    ((uint32_t)snap.vbus_present << 16) |
	    ((snap.usb_resets & 0xffu) << 8) |
	    (snap.usb_disconnects & 0xffu);
	if (force || pub_sig != __atomic_load_n(&vusb_last_pub_sig, __ATOMIC_ACQUIRE) ||
	    vusb_last_ioreg_rc == -11) {
		int rc = hakios_usb_ioreg_publish(&snap);
		vusb_last_ioreg_rc = rc;
		if (rc == 0) {
			__atomic_store_n(&vusb_last_pub_sig, pub_sig, __ATOMIC_RELEASE);
		}
	}
}

/*
 * Check physical VBUS drop (corroborated by SC8585 VBUS=0 + DWC3 U3/idle) and
 * heal PMIH010X eusb2-repeater@fd00 if Type-C detach/late-plug cleared EN_CTL1 (0x46).
 */
static void
vusb_check_repeater_and_vbus(bool vbus_rising)
{
	if (__atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) == 0u) {
		return;
	}
	boolean_t irq_saved = false;
	if (!vusb_lock_acquire(&irq_saved, false)) {
		return;
	}
	bool flush_bsd = false;
	if (__atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) != 0u &&
	    vusb_cdc.active && !vusb_cdc.quiesced) {
		uint64_t now_ns = vusb_kern_now_ns(NULL);
		bool vbus_known = (__atomic_load_n(&vusb_vbus_known, __ATOMIC_ACQUIRE) != 0u);
		bool vbus_on = (__atomic_load_n(&vusb_vbus_present, __ATOMIC_ACQUIRE) != 0u);

		if (vbus_known && !vbus_on && vusb_cdc.usb_connected) {
			bool bus_idle = vusb_cdc.usb_suspended ||
			    (now_ns >= vusb_cdc.last_activity_ns &&
			     (now_ns - vusb_cdc.last_activity_ns) >= VUSB_VBUS_DROP_IDLE_NS);
			if (bus_idle) {
				vusb_cdc.usb_disconnects++;
				vusb_cdc.usb_connected = false;
				vusb_cdc.usb_suspended = false;
				vusb_cdc_reset_session_locked(&vusb_cdc_ops_tbl, &vusb_cdc, true);
				flush_bsd = true;
				vusb_kern_log(NULL, "VENICE-USB: vbus=drop_disconnect(session_reset=1)\n");
			}
		}

		bool due_rep_check = vbus_rising ||
		    (!vusb_cdc.usb_connected &&
		     (vusb_last_rep_check_ns == 0u ||
		      (now_ns >= vusb_last_rep_check_ns &&
		       (now_ns - vusb_last_rep_check_ns) >= VUSB_REP_HEALTH_INTERVAL_NS)));
		if (due_rep_check && vusb_rep_obs_va != 0u && vusb_rep_wr_va != 0u && vusb_rep.apid >= 0) {
			vusb_last_rep_check_ns = now_ns;
			uint8_t r46 = 0x80u;
			if (vusb_spmi_obs_rd8(&vusb_cdc_ops_tbl, vusb_rep_obs_va, 0x46u, &r46) &&
			    (r46 & 0x80u) == 0u) {
				if (vusb_repeater_reinit(&vusb_cdc_ops_tbl, &vusb_rep, vusb_rep_obs_va, vusb_rep_wr_va)) {
					vusb_cdc.rep_reinit_count++;
					if (!vusb_cdc.usb_connected && vusb_cdc.dwc_va != 0u) {
						uint32_t dctl = vusb_hw_rd32(NULL, vusb_cdc.dwc_va + VUSB_DWC3_DCTL);
						vusb_hw_wr32(NULL, vusb_cdc.dwc_va + VUSB_DWC3_DCTL,
						    dctl & ~VUSB_DWC3_DCTL_RUN_STOP);
						vusb_kern_spin_us(NULL, 2000u);
						vusb_hw_wr32(NULL, vusb_cdc.dwc_va + VUSB_DWC3_DCTL,
						    dctl | VUSB_DWC3_DCTL_RUN_STOP);
					}
					char rmsg[128];
					snprintf(rmsg, sizeof(rmsg),
					    "VENICE-USB: eusb2_rep=reinit_ok(cnt=%u r46=0x%02x)\n",
					    vusb_cdc.rep_reinit_count, (unsigned)vusb_rep.last_r46);
					vusb_kern_log(NULL, rmsg);
				}
			} else if (vbus_rising && !vusb_cdc.usb_connected && vusb_cdc.dwc_va != 0u) {
				uint32_t dctl = vusb_hw_rd32(NULL, vusb_cdc.dwc_va + VUSB_DWC3_DCTL);
				if ((dctl & VUSB_DWC3_DCTL_RUN_STOP) == 0u) {
					vusb_hw_wr32(NULL, vusb_cdc.dwc_va + VUSB_DWC3_DCTL,
					    dctl | VUSB_DWC3_DCTL_RUN_STOP);
				}
			}
		}
	}
	vusb_lock_release(true, irq_saved);
	if (flush_bsd) {
		vusb_bsd_flush_tx_ring();
	}
}

static unsigned venice_usb_bsd_poll(void);

static uint32_t
vusb_bsd_service_owned(void)
{
	uint32_t moved = 0u;
	boolean_t saved = false;
	if (!vusb_lock_acquire(&saved, false)) {
		return 0u;
	}
	uint32_t generation = __atomic_load_n(&vusb_bsd_generation, __ATOMIC_ACQUIRE);
	bool alt_up = vusb_cdc.usb_connected && vusb_cdc.configured && vusb_cdc.ncm_alt == 1u;
	vusb_lock_release(true, saved);
	if (!vusb_bsd_live(generation)) {
		return 0u;
	}
	if (generation != __atomic_load_n(&vusb_bsd_seen, __ATOMIC_ACQUIRE)) {
		/* Reset and re-enumeration may both happen between service calls. */
		__atomic_store_n(&vusb_bsd_tx_enabled, 0u, __ATOMIC_RELEASE);
		if (!vusb_bsd_flush_tx_ring()) {
			return 0u;
		}
		__atomic_store_n(&vusb_bsd_seen, generation, __ATOMIC_RELEASE);
		if (vusb_bsd_attached && vusb_bsd_link_up) {
			vusb_bsd_link_up = false;
			hakios_net_link_state_unit(vusb_bsd_unit, false);
			moved++;
		}
	}

	if (alt_up && !vusb_bsd_attached && !vusb_bsd_attach_failed) {
		vusb_bsd_link.name = "usb-ncm";
		vusb_bsd_link.unit = vusb_bsd_unit;
		for (uint32_t i = 0u; i < 6u; i++) {
			vusb_bsd_link.address[i] = vusb_cdc.ncm_mac[i];
		}
		vusb_bsd_link.wireless = false;
		vusb_bsd_link.up = false;
		vusb_bsd_link.transmit = venice_usb_bsd_tx;
		vusb_bsd_link.poll = venice_usb_bsd_poll;
		if (hakios_net_attach(&vusb_bsd_link)) {
			vusb_bsd_attached = true;
			char amsg[128];
			snprintf(amsg, sizeof(amsg),
			    "VENICE-USB-NCM: bsd en%u attached (usb-ncm, mac=%02x:%02x:%02x:%02x:%02x:%02x)\n",
			    vusb_bsd_unit,
			    (unsigned)vusb_bsd_link.address[0], (unsigned)vusb_bsd_link.address[1],
			    (unsigned)vusb_bsd_link.address[2], (unsigned)vusb_bsd_link.address[3],
			    (unsigned)vusb_bsd_link.address[4], (unsigned)vusb_bsd_link.address[5]);
			vusb_kern_log(NULL, amsg);
			if (vusb_bsd_cfg_enabled) {
				vusb_bsd_configure_if(vusb_bsd_unit, vusb_cdc.ncm_ip_be);
			}
		} else {
			vusb_bsd_attach_failed = true;
			vusb_kern_log(NULL, "VENICE-USB-NCM: bsd attach failed\n");
		}
	}

	if (!vusb_bsd_live(generation)) {
		return moved;
	}
	/* 2. Sync link state transitions (up on Alt 1, down on Alt 0 / reset / disconnect) */
	if (vusb_bsd_attached && alt_up && !vusb_bsd_link_up) {
		__atomic_store_n(&vusb_bsd_tx_enabled, 1u, __ATOMIC_RELEASE);
		vusb_bsd_link_up = true;
		hakios_net_link_state_unit(vusb_bsd_unit, true);
		moved++;
	} else if (vusb_bsd_attached && !alt_up && vusb_bsd_link_up) {
		__atomic_store_n(&vusb_bsd_tx_enabled, 0u, __ATOMIC_RELEASE);
		vusb_bsd_link_up = false;
		vusb_bsd_flush_tx_ring();
		hakios_net_link_state_unit(vusb_bsd_unit, false);
		moved++;
	}

	/* 3. Non-destructive drain BSD TX ring -> DWC3 NCM Bulk IN (multi-datagram NTB-16).
	 *    Never pops vusb_bsd_tx_tail unless vusb_ncm_enqueue_tx() accepted the frame! */
	for (uint32_t i = 0u; i < VUSB_BSD_TX_RING_SLOTS && alt_up; i++) {
		uint8_t frame[HAKIOS_NET_FRAME_MAX];
		uint32_t flen = 0u;
		bool had_entry = false;
		if (!vusb_bsd_tx_lock()) {
			break;
		}
		uint32_t ticket = __atomic_load_n(&vusb_bsd_tx_tail, __ATOMIC_ACQUIRE);
		while (ticket != __atomic_load_n(&vusb_bsd_tx_head, __ATOMIC_ACQUIRE)) {
			uint32_t slot = ticket & (VUSB_BSD_TX_RING_SLOTS - 1u);
			flen = vusb_bsd_tx_len[slot];
			if (flen >= VNCM_ETH_MIN_LEN && flen <= HAKIOS_NET_FRAME_MAX) {
				vusb_copy_mem(frame, vusb_bsd_tx_ring[slot], flen);
				had_entry = true;
				break;
			}
			/* Malformed slot length: discard invalid slot and check next */
			ticket++;
			__atomic_store_n(&vusb_bsd_tx_tail, ticket, __ATOMIC_RELEASE);
		}
		vusb_bsd_tx_unlock();
		if (!had_entry) {
			break;
		}
		boolean_t irq_saved = false;
		if (!vusb_lock_acquire(&irq_saved, false)) {
			break;
		}
		bool enqueued = false;
		bool link_gone = true;
		if (vusb_bsd_live(generation) &&
		    vusb_cdc.usb_connected && vusb_cdc.configured &&
		    vusb_cdc.net_enabled && vusb_cdc.ncm_alt == 1u) {
			link_gone = false;
			enqueued = vusb_ncm_enqueue_tx(&vusb_cdc, frame, flen);
			vusb_ncm_try_tx(&vusb_cdc_ops_tbl, &vusb_cdc);
		}
		vusb_lock_release(true, irq_saved);
		if (enqueued) {
			/* No second try-lock after successful handoff. The unique
			 * consumer can retire its ticket unless a flush superseded it. */
			uint32_t next = ticket + 1u;
			if (!__atomic_compare_exchange_n(&vusb_bsd_tx_tail, &ticket, next, false,
			    __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
				break;
			}
			moved++;
		} else if (link_gone) {
			vusb_bsd_flush_tx_ring();
			break;
		} else {
			/* NCM TX queue full while EP4_IN is transmitting: hold in BSD TX ring (0 drops!) */
			break;
		}
	}

	/* Ensure queued multi-datagram batch starts immediately on EP4_IN */
	if (moved > 0u && alt_up) {
		boolean_t irq_saved = false;
		if (vusb_lock_acquire(&irq_saved, false)) {
			if (vusb_bsd_live(generation) &&
			    vusb_cdc.net_enabled && vusb_cdc.ncm_alt == 1u) {
				vusb_ncm_try_tx(&vusb_cdc_ops_tbl, &vusb_cdc);
			}
			vusb_lock_release(true, irq_saved);
		}
	}

	/* 4. Drain NCM Bulk OUT RX queue -> hakios_net_input_unit() (IRQs ON, outside spinlock) */
	for (uint32_t i = 0u; i < VUSB_NCM_RX_Q_SLOTS; i++) {
		uint8_t frame[VNCM_ETH_MAX_LEN];
		uint32_t flen = 0u;
		boolean_t irq_saved = false;
		if (!vusb_lock_acquire(&irq_saved, false)) {
			break;
		}
		if (alt_up && vusb_bsd_live(generation) && vusb_ncm_rx_tail != vusb_ncm_rx_head) {
			flen = vusb_ncm_rx_q_len[vusb_ncm_rx_tail];
			if (flen >= VNCM_ETH_MIN_LEN && flen <= VNCM_ETH_MAX_LEN) {
				vusb_copy_mem(frame, vusb_ncm_rx_q[vusb_ncm_rx_tail], flen);
			} else {
				flen = 0u;
			}
			vusb_ncm_rx_tail = (vusb_ncm_rx_tail + 1u) & (VUSB_NCM_RX_Q_SLOTS - 1u);
		}
		vusb_lock_release(true, irq_saved);
		if (flen == 0u) {
			break;
		}
		if (vusb_bsd_attached && vusb_bsd_link_up && vusb_bsd_live(generation)) {
			hakios_net_input_unit(vusb_bsd_unit, frame, (size_t)flen);
			vusb_bsd_rx_frames++;
			moved++;
		}
	}
	return moved;
}

/* net_thread, USB poller and VBUS callbacks share one consumer. Never
 * spin or wait: another owner may be calling back into the network stack. */
static uint32_t
vusb_bsd_service_step(void)
{
	uint32_t idle = 0u;
	if (!vusb_bsd_enabled || !__atomic_compare_exchange_n(&vusb_bsd_consumer,
	    &idle, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
		return 0u;
	}
	uint32_t moved = vusb_bsd_service_owned();
	__atomic_store_n(&vusb_bsd_consumer, 0u, __ATOMIC_RELEASE);
	return moved;
}

static void
vusb_bsd_service(void)
{
	(void)vusb_bsd_service_step();
	vusb_sync_ecosystem_outside_lock(false);
}

/*
 * Fast 200 us active-traffic poller wired into net.c's net_thread (backs off automatically
 * to 2 ms -> 10 ms in net.c when returning 0).
 */
static unsigned
venice_usb_bsd_poll(void)
{
	if (__atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) == 0u ||
	    __atomic_load_n(&vusb_poll_stop, __ATOMIC_ACQUIRE) != 0u) {
		return 0u;
	}
	uint32_t evts = hakios_usb_console_poll();
	uint32_t moved = vusb_bsd_service_step();
	vusb_sync_ecosystem_outside_lock(false);
	bool pending = vusb_bsd_pending() ||
	    (vusb_cdc.ncm_tx_head != vusb_cdc.ncm_tx_tail) ||
	    vusb_cdc.ncm_tx_busy;
	return (unsigned)(evts + moved + (pending ? 1u : 0u));
}

void
hakios_usb_notify_vbus(bool vbus_present, int32_t vbus_mv)
{
	uint32_t prev_known = __atomic_load_n(&vusb_vbus_known, __ATOMIC_ACQUIRE);
	uint32_t prev_pres = __atomic_load_n(&vusb_vbus_present, __ATOMIC_ACQUIRE);
	uint32_t next_pres = vbus_present ? 1u : 0u;

	__atomic_store_n(&vusb_vbus_mv, vbus_mv, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_vbus_present, next_pres, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_vbus_known, 1u, __ATOMIC_RELEASE);

	if (prev_known == 0u || prev_pres != next_pres) {
		bool rising = vbus_present && (prev_known == 0u || prev_pres == 0u);
		vusb_check_repeater_and_vbus(rising);
		if (vusb_bsd_enabled && ml_get_interrupts_enabled()) {
			(void)vusb_bsd_service_step();
		}
		vusb_sync_ecosystem_outside_lock(false);
		thread_wakeup(&vusb_poll_wait_evt);
	}
}

static const struct vusb_cdc_ops vusb_cdc_ops_tbl = {
	.ctx = NULL,
	.rd32 = vusb_hw_rd32,
	.wr32 = vusb_hw_wr32,
	.spin_us = vusb_kern_spin_us,
	.sync_dma = vusb_kern_sync_dma,
	.log = vusb_kern_log,
	.on_stop = vusb_kern_on_stop,
	.spmi_lock = vusb_kern_spmi_lock,
	.spmi_unlock = vusb_kern_spmi_unlock,
	.now_ns = vusb_kern_now_ns,
	.on_ncm_rx = vusb_kern_on_ncm_rx,
	.on_ncm_close = vusb_kern_on_ncm_close,
};

#ifndef HAKIOS_MMIO_TEST
static errno_t
vusb_if_output(ifnet_t ifp __unused, mbuf_t m)
{
	if (m == NULL) {
		return 0;
	}
	size_t len = mbuf_pkthdr_len(m);
	if (len >= VNCM_ETH_MIN_LEN && len <= VNCM_ETH_MAX_LEN &&
	    __atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) != 0u) {
		uint8_t frame[VNCM_ETH_MAX_LEN];
		if (mbuf_copydata(m, 0, len, frame) == 0) {
			boolean_t irq_saved = false;
			if (vusb_lock_acquire(&irq_saved, false)) {
				if (__atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) != 0u &&
				    vusb_cdc.net_enabled) {
					(void)vusb_ncm_enqueue_tx(&vusb_cdc, frame, (uint32_t)len);
					vusb_ncm_try_tx(&vusb_cdc_ops_tbl, &vusb_cdc);
				}
				vusb_lock_release(true, irq_saved);
			}
		}
	}
	mbuf_freem(m);
	return 0;
}

static errno_t
vusb_if_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
	return ether_ioctl(ifp, (uint32_t)cmd, data);
}

static void
vusb_if_attach_ncm(const uint8_t mac[6])
{
	static const uint8_t bcast[6] = { 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu };
	static const char uniq[] = "venice-usb-ncm0";
	struct ifnet_init_params p;
	bzero(&p, sizeof(p));
	p.uniqueid = uniq;
	p.uniqueid_len = (uint32_t)(sizeof(uniq) - 1u);
	p.name = "en";
	p.unit = 0;
	p.family = IFNET_FAMILY_ETHERNET;
	p.type = IFT_ETHER;
	p.output = vusb_if_output;
	p.demux = ether_demux;
	p.add_proto = ether_add_proto;
	p.del_proto = ether_del_proto;
	p.check_multi = ether_check_multi;
	p.framer = ether_frameout;
	p.ioctl = vusb_if_ioctl;
	p.broadcast_addr = bcast;
	p.broadcast_len = sizeof(bcast);

	ifnet_t ifp = NULL;
	if (ifnet_allocate(&p, &ifp) != 0 || ifp == NULL) {
		vusb_kern_log(NULL, "VENICE-USB-NCM: ifnet_allocate failed\n");
		return;
	}
	(void)ifnet_set_flags(ifp,
	    IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST | IFF_UP | IFF_RUNNING,
	    0xffffu);
	(void)ifnet_set_mtu(ifp, 1500u);
	(void)ifnet_set_baudrate(ifp, 480000000u);
	(void)ifnet_set_addrlen(ifp, 6u);
	(void)ifnet_set_hdrlen(ifp, 14u);

	struct sockaddr_dl sdl;
	bzero(&sdl, sizeof(sdl));
	sdl.sdl_len = (uint8_t)sizeof(sdl);
	sdl.sdl_family = AF_LINK;
	sdl.sdl_type = IFT_ETHER;
	sdl.sdl_alen = 6u;
	vusb_copy_mem(LLADDR(&sdl), mac, 6u);

	if (ifnet_attach(ifp, &sdl) != 0) {
		(void)ifnet_release(ifp);
		vusb_kern_log(NULL, "VENICE-USB-NCM: ifnet_attach failed\n");
		return;
	}
	vusb_ifp = ifp;
	vusb_kern_log(NULL, "VENICE-USB-NCM: ifnet attached (en, 480Mbps, mac=[link-layer address])\n");
}

static void
vusb_if_drain_rx_to_bsd(void)
{
	ifnet_t ifp = vusb_ifp;
	if (ifp == NULL) {
		return;
	}
	for (uint32_t i = 0u; i < VUSB_NCM_RX_Q_SLOTS; i++) {
		uint8_t frame[VNCM_ETH_MAX_LEN];
		uint32_t flen = 0u;
		boolean_t irq_saved = false;
		if (!vusb_lock_acquire(&irq_saved, false)) {
			break;
		}
		if (vusb_ncm_rx_tail != vusb_ncm_rx_head) {
			flen = vusb_ncm_rx_q_len[vusb_ncm_rx_tail];
			if (flen >= VNCM_ETH_MIN_LEN && flen <= VNCM_ETH_MAX_LEN) {
				vusb_copy_mem(frame, vusb_ncm_rx_q[vusb_ncm_rx_tail], flen);
			} else {
				flen = 0u;
			}
			vusb_ncm_rx_tail = (vusb_ncm_rx_tail + 1u) & (VUSB_NCM_RX_Q_SLOTS - 1u);
		}
		vusb_lock_release(true, irq_saved);
		if (flen == 0u) {
			break;
		}
		mbuf_t m = NULL;
		if (mbuf_gethdr(MBUF_DONTWAIT, MBUF_TYPE_DATA, &m) == 0 && m != NULL) {
			if (mbuf_copyback(m, 0, (size_t)flen, frame, MBUF_DONTWAIT) == 0) {
				(void)mbuf_pkthdr_setlen(m, (size_t)flen);
				(void)ifnet_input(ifp, m, NULL);
			} else {
				mbuf_freem(m);
			}
		}
	}
}
#endif

static bool
vusb_alloc_dma_page(uint64_t req_low_pa, uint32_t dma_wimg_mode, uintptr_t *va_out, uint64_t *phys_out,
    uint32_t *size_out, bool *is_io_out)
{
	*is_io_out = false;
#ifdef HAKIOS_MMIO_TEST
	(void)req_low_pa;
	(void)dma_wimg_mode;
	uint64_t pa = 0u;
	uint32_t sz = (uint32_t)sizeof(struct vusb_cdc_dma_page);
	uintptr_t va = vusb_test_dma_alloc(sz, &pa);
	if (va == 0u || !vusb_dma_iova_valid(pa)) {
		if (va != 0u) {
			vusb_test_dma_free(va, sz);
		}
		return false;
	}
	*va_out = va;
	*phys_out = pa;
	*size_out = sz;
	return true;
#else
	vm_size_t sz = round_page(sizeof(struct vusb_cdc_dma_page));
	if (req_low_pa != 0ULL) {
		if (req_low_pa >= VUSB_LOW_PA_LIMIT || (req_low_pa & (uint64_t)VUSB_XNU_PAGE_MASK) != 0ULL) {
			return false;
		}
		unsigned int wimg = VM_WIMG_DEFAULT;
		if (dma_wimg_mode == 1u) {
			wimg = VM_WIMG_WCOMB;
		} else if (dma_wimg_mode == 2u) {
			wimg = VM_WIMG_IO;
		}
		vm_offset_t mapped = ml_io_map_unmappable((vm_offset_t)req_low_pa, sz, wimg);
		if (mapped == 0) {
			return false;
		}
		vusb_zero_mem((void *)mapped, (uint32_t)sz);
		FlushPoC_DcacheRegion(mapped, (size_t)sz);
		*va_out = (uintptr_t)mapped;
		*phys_out = req_low_pa;
		*size_out = (uint32_t)sz;
		*is_io_out = true;
		return true;
	}

	vm_offset_t addr = 0;
	if (kmem_alloc_contig(kernel_map, &addr, sz, 0, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS || addr == 0) {
		return false;
	}
	uint64_t pa = (uint64_t)kvtophys(addr);
	if (!vusb_dma_pa_valid(pa)) {
		kmem_free(kernel_map, addr, sz);
		return false;
	}
	FlushPoC_DcacheRegion(addr, (size_t)sz);
	*va_out = (uintptr_t)addr;
	*phys_out = pa;
	*size_out = (uint32_t)sz;
	return true;
#endif
}

static void
vusb_free_dma_page(uintptr_t va, uint32_t sz, bool is_io)
{
	if (va == 0u || sz == 0u) {
		return;
	}
#ifdef HAKIOS_MMIO_TEST
	(void)is_io;
	vusb_test_dma_free(va, sz);
#else
	if (is_io) {
		ml_io_unmap((vm_offset_t)va, (vm_size_t)sz);
	} else {
		kmem_free(kernel_map, (vm_offset_t)va, (vm_size_t)sz);
	}
#endif
}

void
hakios_usb_console_write(const char *buf, size_t len)
{
	if (buf == NULL || len == 0u ||
	    __atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) == 0u ||
	    __atomic_load_n(&vusb_acm_cons_enabled, __ATOMIC_ACQUIRE) == 0u) {
		return;
	}
	boolean_t irq_saved = false;
	if (!vusb_lock_acquire(&irq_saved, false)) {
		return;
	}
	if (__atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) != 0u &&
	    __atomic_load_n(&vusb_acm_cons_enabled, __ATOMIC_ACQUIRE) != 0u) {
		vusb_cdc_ring_write(&vusb_cdc, buf, len);
		if (vusb_cdc.usb_connected && !vusb_cdc.usb_suspended) {
			__atomic_store_n(&vusb_cdc.last_activity_ns, vusb_kern_now_ns(NULL), __ATOMIC_RELEASE);
			thread_wakeup(&vusb_poll_wait_evt);
		}
		(void)vusb_cdc_poll(&vusb_cdc_ops_tbl, &vusb_cdc);
	}
	vusb_lock_release(true, irq_saved);
}

static void
vusb_tail_loader_live_locked(void)
{
	if (__atomic_load_n(&vusb_acm_cons_enabled, __ATOMIC_ACQUIRE) == 0u) {
		return;
	}
	if (loader_live.magic != VUSB_LOADER_LIVE_MAGIC ||
	    loader_live.log == NULL || loader_live.log_len == NULL ||
	    loader_live.log_ring_at == NULL || loader_live.log_wrapped == NULL) {
		return;
	}
	uint32_t head_cap = (uint32_t)loader_live.log_head;
	uint32_t ring_cap = (uint32_t)loader_live.log_ring;
	uint32_t cur_len = *loader_live.log_len;
	if (cur_len > head_cap) {
		cur_len = head_cap;
	}

	uint32_t budget = 2048u;
	/* 1. Drain head region [vusb_live_head_cur .. cur_len) */
	if (vusb_live_head_cur < cur_len) {
		uint32_t n = cur_len - vusb_live_head_cur;
		if (n > budget) {
			n = budget;
		}
		vusb_cdc_ring_write(&vusb_cdc, loader_live.log + vusb_live_head_cur, (size_t)n);
		vusb_live_head_cur += n;
		budget -= n;
	}

	/* 2. Drain ring region [head_cap .. head_cap + ring_cap) */
	if (budget == 0u || ring_cap == 0u) {
		return;
	}
	uint32_t ring_at = *loader_live.log_ring_at;
	bool wrapped = *loader_live.log_wrapped;
	if (ring_at >= ring_cap) {
		ring_at %= ring_cap;
	}
	if (!vusb_live_ring_synced) {
		vusb_live_ring_cur = wrapped ? ring_at : 0u;
		vusb_live_ring_synced = true;
	}
	if (vusb_live_ring_cur != ring_at) {
		const char *ring_base = loader_live.log + head_cap;
		while (budget > 0u && vusb_live_ring_cur != ring_at) {
			uint32_t end = (ring_at > vusb_live_ring_cur) ? ring_at : ring_cap;
			uint32_t n = end - vusb_live_ring_cur;
			if (n > budget) {
				n = budget;
			}
			vusb_cdc_ring_write(&vusb_cdc, ring_base + vusb_live_ring_cur, (size_t)n);
			vusb_live_ring_cur += n;
			if (vusb_live_ring_cur >= ring_cap) {
				vusb_live_ring_cur = 0u;
			}
			budget -= n;
		}
	}
}

uint32_t
hakios_usb_console_poll(void)
{
	if (__atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) == 0u) {
		return 0u;
	}
	boolean_t irq_saved = false;
	if (!vusb_lock_acquire(&irq_saved, false)) {
		return 0u;
	}
	uint32_t evts = 0u;
	if (__atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) != 0u) {
		vusb_tail_loader_live_locked();
		evts = vusb_cdc_poll(&vusb_cdc_ops_tbl, &vusb_cdc);
	}
	vusb_lock_release(true, irq_saved);
	return evts;
}

static uint32_t
vusb_compute_poll_ms(uint64_t now_ns)
{
	bool pending_tx = (vusb_cdc.ring_head != vusb_cdc.ring_tail) ||
	    vusb_cdc.tx_busy || vusb_cdc.ncm_tx_busy ||
	    (vusb_cdc.ncm_tx_head != vusb_cdc.ncm_tx_tail) ||
	    vusb_bsd_pending();
	return vusb_select_poll_ms(
	    __atomic_load_n(&vusb_poll_active_ms, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&vusb_poll_idle_ms, __ATOMIC_ACQUIRE),
	    vusb_cdc.usb_connected,
	    vusb_cdc.usb_suspended,
	    __atomic_load_n(&vusb_screen_off, __ATOMIC_ACQUIRE) != 0u,
	    pending_tx,
	    now_ns,
	    __atomic_load_n(&vusb_cdc.last_activity_ns, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&vusb_poll_backoff_en, __ATOMIC_ACQUIRE) != 0u);
}

static int
vusb_pm_set_screen_off_cb(void *ctx __unused, uint32_t screen_off)
{
	return hakios_usb_set_screen_off(screen_off);
}

static const struct hakios_pm_usb_ops g_vusb_pm_ops = {
	.version = HAKIOS_PM_OPS_VERSION,
	.ctx = NULL,
	.set_screen_off = vusb_pm_set_screen_off_cb,
};

int
hakios_usb_set_screen_off(uint32_t screen_off)
{
	uint64_t now = vusb_kern_now_ns(NULL);
	__atomic_store_n(&vusb_screen_off, screen_off ? 1u : 0u, __ATOMIC_RELEASE);
	if (!screen_off) {
		__atomic_store_n(&vusb_cdc.last_activity_ns, now, __ATOMIC_RELEASE);
	}
	uint32_t next_ms = screen_off ? vusb_compute_poll_ms(now) :
	    __atomic_load_n(&vusb_poll_active_ms, __ATOMIC_ACQUIRE);
	__atomic_store_n(&vusb_poll_ms, next_ms, __ATOMIC_RELEASE);
	thread_wakeup(&vusb_poll_wait_evt);
	return HAKIOS_PM_ERR_OK;
}

uint32_t
hakios_usb_get_poll_ms(void)
{
	return __atomic_load_n(&vusb_poll_ms, __ATOMIC_ACQUIRE);
}

static void
vusb_poll_thread(void *parameter __unused, wait_result_t result __unused)
{
	while (__atomic_load_n(&vusb_poll_stop, __ATOMIC_ACQUIRE) == 0u &&
	    __atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) != 0u) {
		vusb_check_repeater_and_vbus(false);
		(void)hakios_usb_console_poll();
		if (vusb_bsd_enabled) {
			vusb_bsd_service();
		}
#ifndef HAKIOS_MMIO_TEST
		else if (vusb_cdc.net_enabled) {
			vusb_if_drain_rx_to_bsd();
			vusb_sync_ecosystem_outside_lock(false);
		} else {
			vusb_sync_ecosystem_outside_lock(false);
		}
#else
		else {
			vusb_sync_ecosystem_outside_lock(false);
		}
#endif
		uint64_t now = vusb_kern_now_ns(NULL);
		if (vusb_last_hb_ns == 0u) {
			vusb_last_hb_ns = now;
		} else if (now >= vusb_last_hb_ns && (now - vusb_last_hb_ns) >= VUSB_CDC_HB_INTERVAL_NS) {
			vusb_last_hb_ns = now;
			uint8_t rep46 = 0u;
			if (vusb_rep_obs_va != 0u) {
				(void)vusb_spmi_obs_rd8(&vusb_cdc_ops_tbl, vusb_rep_obs_va, 0x46u, &rep46);
			}
			uint32_t smmu_sgfsr = (vusb_smmu_g_va != 0u) ? vusb_hw_rd32(NULL, vusb_smmu_g_va + 0x0048u) : 0u;
			uint32_t smmu_cbfsr = (vusb_smmu_cb_va != 0u) ? vusb_hw_rd32(NULL, vusb_smmu_cb_va + VUSB_SMMU_CB_FSR) : 0u;
			vusb_cdc_log_heartbeat_ex(&vusb_cdc_ops_tbl, &vusb_cdc, rep46, smmu_sgfsr, smmu_cbfsr);
			if (vusb_cdc.net_enabled) {
				char nmsg[256];
				snprintf(nmsg, sizeof(nmsg),
				    "VENICE-USB-NCM: alt=%u rx=%u tx=%u(ntb=%u) diag=(arp=%u,i4=%u,dh=%u,nd=%u,i6=%u) et=(arp=%u,v4=%u,v6=%u,oth=%u) bsd=(att=%u,cfg=%u,up=%u,rx=%u,tx=%u,drop=%u) drop=%u str4=%u hmac=%02x:%02x:%02x:%02x:%02x:%02x\n",
				    (unsigned)vusb_cdc.ncm_alt, vusb_cdc.ncm_rx_frames,
				    vusb_cdc.ncm_tx_frames, vusb_cdc.ncm_tx_ntbs, vusb_cdc.ncm_diag_arp,
				    vusb_cdc.ncm_diag_icmp4, vusb_cdc.ncm_diag_dhcp,
				    vusb_cdc.ncm_diag_ndp, vusb_cdc.ncm_diag_icmp6,
				    vusb_cdc.ncm_et_arp, vusb_cdc.ncm_et_ipv4,
				    vusb_cdc.ncm_et_ipv6, vusb_cdc.ncm_et_other,
				    vusb_bsd_attached ? 1u : 0u, vusb_bsd_configured ? 1u : 0u,
				    vusb_bsd_link_up ? 1u : 0u,
				    vusb_bsd_rx_frames, vusb_bsd_tx_frames,
				    __atomic_load_n(&vusb_bsd_tx_drops, __ATOMIC_RELAXED),
				    vusb_cdc.ncm_rx_drops, vusb_cdc.str4_req,
				    (unsigned)vusb_ncm_first_hmac[0], (unsigned)vusb_ncm_first_hmac[1],
				    (unsigned)vusb_ncm_first_hmac[2], (unsigned)vusb_ncm_first_hmac[3],
				    (unsigned)vusb_ncm_first_hmac[4], (unsigned)vusb_ncm_first_hmac[5]);
				vusb_kern_log(NULL, nmsg);
			}
			if (!vusb_cdc.ep0_hist_logged && vusb_cdc.ep0_hist_cnt > 0u) {
				vusb_cdc.ep0_hist_logged = true;
				uint32_t cnt = (uint32_t)vusb_cdc.ep0_hist_cnt;
				for (uint32_t base = 0u; base < cnt; base += 12u) {
					char hmsg[160];
					int pos = snprintf(hmsg, sizeof(hmsg), "VENICE-USB-EP0[%u..]:", base);
					for (uint32_t j = base; j < cnt && j < base + 12u && pos > 0 && (size_t)pos + 12u < sizeof(hmsg); j++) {
						int w = snprintf(hmsg + pos, sizeof(hmsg) - (size_t)pos, " %08x", vusb_cdc.ep0_hist[j]);
						if (w > 0) pos += w;
					}
					if (pos > 0 && (size_t)pos + 2u <= sizeof(hmsg)) {
						hmsg[pos++] = '\n';
						hmsg[pos] = '\0';
					}
					vusb_kern_log(NULL, hmsg);
				}
			}
		}
		uint32_t interval_ms = vusb_compute_poll_ms(now);
		if (interval_ms == 0u) {
			interval_ms = VUSB_POLL_ACTIVE_MS;
		}
		__atomic_store_n(&vusb_poll_ms, interval_ms, __ATOMIC_RELEASE);
		assert_wait_timeout(&vusb_poll_wait_evt, THREAD_UNINT, interval_ms, NSEC_PER_MSEC);
		if (__atomic_load_n(&vusb_poll_stop, __ATOMIC_ACQUIRE) != 0u ||
		    __atomic_load_n(&vusb_cons_active, __ATOMIC_ACQUIRE) == 0u) {
			clear_wait(current_thread(), THREAD_AWAKENED);
			break;
		}
		(void)thread_block(THREAD_CONTINUE_NULL);
	}
	__atomic_store_n(&vusb_poll_running, 0u, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

static void
vusb_start_poll_thread(void)
{
	thread_t th = NULL;
	__atomic_store_n(&vusb_poll_stop, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_running, 1u, __ATOMIC_RELEASE);
	if (kernel_thread_start(vusb_poll_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	} else {
		__atomic_store_n(&vusb_poll_running, 0u, __ATOMIC_RELEASE);
	}
}

bool
hakios_usb_quiesce(void)
{
	(void)hakios_pm_register_usb_ops(NULL);
	__atomic_store_n(&vusb_screen_off, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_bsd_tx_enabled, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_stop, 1u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_acm_cons_enabled, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_cons_active, 0u, __ATOMIC_RELEASE);
	thread_wakeup(&vusb_poll_wait_evt);
	if (ml_get_interrupts_enabled()) {
		for (uint32_t w = 0u; w < 200u && __atomic_load_n(&vusb_poll_running, __ATOMIC_ACQUIRE) != 0u; w++) {
			delay_for_interval(1u, NSEC_PER_MSEC);
		}
		if (vusb_bsd_attached && vusb_bsd_link_up) {
			vusb_bsd_link_up = false;
			vusb_bsd_flush_tx_ring();
			hakios_net_link_state_unit(vusb_bsd_unit, false);
		}
		hakios_battery_notify_usb_state(false, false, 0u);
		hakios_usb_ioreg_quiesce();
	}
	if (!vusb_cdc.active && vusb_cdc_dwc_va == 0u && vusb_cdc_dma_va == 0u) {
		return true;
	}

	boolean_t irq_saved = false;
	boolean_t owned = vusb_lock_acquire(&irq_saved, true);
	bool halted = vusb_cdc_quiesce(&vusb_cdc_ops_tbl, &vusb_cdc);
	uintptr_t dwc_va = 0u;
	uintptr_t qscratch_va = 0u;
	uintptr_t rep_obs_va = 0u;
	uintptr_t rep_wr_va = 0u;
	uintptr_t smmu_g_va = 0u;
	uintptr_t smmu_cb_va = 0u;
	uintptr_t dma_va = 0u;
	uint32_t dma_sz = 0u;
	bool dma_is_io = false;
	if (vusb_rep.saved && vusb_rep_wr_va != 0u) {
		vusb_repeater_restore(&vusb_cdc_ops_tbl, &vusb_rep, vusb_rep_wr_va);
	}
	/* Restore USB-exclusive SMMU SID 0x40; shared RPMh rails (L3G/L3I/L15B) stay ON for UFS5. */
	bool smmu_restored = vusb_cold_restore_smmu();
#ifdef HAKIOS_MMIO_TEST
	uintptr_t smmu_cold_va = 0u;
#endif
	if (irq_saved) {
#ifdef HAKIOS_MMIO_TEST
		smmu_cold_va = vusb_smmu_cold_va;
		vusb_smmu_cold_va = 0u;
#endif
		dwc_va = vusb_cdc_dwc_va;
		vusb_cdc_dwc_va = 0u;
		qscratch_va = vusb_cdc_qscratch_va;
		vusb_cdc_qscratch_va = 0u;
		rep_obs_va = vusb_rep_obs_va;
		vusb_rep_obs_va = 0u;
		rep_wr_va = vusb_rep_wr_va;
		vusb_rep_wr_va = 0u;
		smmu_g_va = vusb_smmu_g_va;
		vusb_smmu_g_va = 0u;
		smmu_cb_va = vusb_smmu_cb_va;
		vusb_smmu_cb_va = 0u;
		dma_va = vusb_cdc_dma_va;
		dma_sz = vusb_cdc_dma_bytes;
		dma_is_io = vusb_cdc_dma_is_io;
		vusb_cdc_dma_va = 0u;
		vusb_cdc_dma_bytes = 0u;
		vusb_cdc_dma_is_io = false;
	}
	vusb_lock_release(owned, irq_saved);

#ifdef HAKIOS_MMIO_TEST
	if (irq_saved && smmu_cold_va != 0u) {
		vusb_kern_unmap(NULL, smmu_cold_va, VUSB_SMMU_MAX_SIZE);
	}
#endif
	if (irq_saved && smmu_cb_va != 0u) {
		vusb_kern_unmap(NULL, smmu_cb_va, VUSB_SMMU_GLOBAL_SIZE);
	}
	if (irq_saved && smmu_g_va != 0u) {
		vusb_kern_unmap(NULL, smmu_g_va, VUSB_SMMU_GLOBAL_SIZE);
	}

	if (irq_saved && rep_wr_va != 0u) {
		vusb_kern_unmap(NULL, rep_wr_va, VUSB_SPMI_V8_CHNLS_STRIDE);
	}
	if (irq_saved && rep_obs_va != 0u) {
		vusb_kern_unmap(NULL, rep_obs_va, VUSB_SPMI_V8_OBSRVR_STRIDE);
	}
	if (irq_saved && dwc_va != 0u) {
		vusb_kern_unmap(NULL, dwc_va, VUSB_DWC3_SIZE);
	}
	if (irq_saved && qscratch_va != 0u) {
		vusb_kern_unmap(NULL, qscratch_va, VUSB_QSCRATCH_SIZE);
	}
	if (irq_saved && dma_va != 0u) {
		vusb_free_dma_page(dma_va, dma_sz, dma_is_io);
	}
#ifndef HAKIOS_MMIO_TEST
	if (irq_saved && vusb_ifp != NULL) {
		ifnet_t ifp = vusb_ifp;
		vusb_ifp = NULL;
		(void)ifnet_detach(ifp);
		(void)ifnet_release(ifp);
	}
#endif
	if (irq_saved) {
		char qmsg[96];
		snprintf(qmsg, sizeof(qmsg), "VENICE-USB-QUIESCE: halted=%u smmu_restored=%u\n",
		    halted ? 1u : 0u, smmu_restored ? 1u : 0u);
		vusb_kern_log(NULL, qmsg);
	}
	return halted;
}

void
hakios_venice_usb_init(void)
{
	uint32_t probe = 0u, cons = 1u, net = 0u, net_bsd = 1u, net_unit = 0u;
	bool has_probe = PE_parse_boot_argn("usb_probe", &probe, sizeof(probe)) && probe != 0u;
	(void)PE_parse_boot_argn("usb_net_bsd", &net_bsd, sizeof(net_bsd));
	bool has_net_bsd = (net_bsd != 0u);
	bool has_net = (PE_parse_boot_argn("usb_net", &net, sizeof(net)) && net != 0u) || has_net_bsd;
	(void)PE_parse_boot_argn("usb_cons", &cons, sizeof(cons));
	bool has_cons = (cons != 0u) || has_net;
	if (PE_parse_boot_argn("usb_net_unit", &net_unit, sizeof(net_unit)) && net_unit < HAKIOS_NET_UNITS) {
		vusb_bsd_unit = (unsigned)net_unit;
	} else {
		vusb_bsd_unit = 0u;
	}

	if (!has_probe && !has_cons) {
		return;
	}
	uint32_t expected = 0u;
	if (!__atomic_compare_exchange_n(&vusb_init_once, &expected, 1u,
	    false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return;
	}

	const struct vusb_probe_ops ops = {
		.ctx = NULL,
		.map = vusb_kern_map,
		.unmap = vusb_kern_unmap,
		.rd32 = vusb_hw_rd32,
		.wr32 = vusb_hw_wr32,
		.spmi_lock = vusb_kern_spmi_lock,
		.spmi_unlock = vusb_kern_spmi_unlock,
		.now_ns = vusb_kern_now_ns,
		.log = vusb_kern_log,
	};
	struct vusb_probe_result res;
	vusb_run_phase1_probe(&ops, &res);

	if (!has_cons) {
		return;
	}
	uint32_t force = 0u;
	bool force_smmu = PE_parse_boot_argn("usb_cons_force", &force, sizeof(force)) && force != 0u;
	uint32_t cold_sim = 0u;
	if (PE_parse_boot_argn("usb_cold", &cold_sim, sizeof(cold_sim)) && cold_sim != 0u) {
		vusb_cold_sim_teardown(&res);
		vusb_run_phase1_probe(&ops, &res);
	}
	bool need_cold_power = (!res.gdsc_pwr_on || !res.all_core_clocks_on ||
	    (res.rep_ok_mask & 0x04u) == 0u || res.rep_46 == 0x00u ||
	    (res.tcsr_usb2_ref & 1u) == 0u);
	bool did_cold = false;
	if (need_cold_power) {
		(void)vusb_cold_power_rpmh();
		did_cold = true;
	}
	if (!res.gdsc_pwr_on || !res.all_core_clocks_on || (res.tcsr_usb2_ref & 1u) == 0u) {
		(void)vusb_cold_enable_tcsr_gcc();
		did_cold = true;
	}
	if (!force_smmu && (!res.sid40_mapped || !res.cb_bypass)) {
		(void)vusb_cold_setup_smmu();
		did_cold = true;
	}
	__atomic_store_n(&vusb_did_cold_boot, did_cold ? 1u : 0u, __ATOMIC_RELEASE);
	if (did_cold) {
		vusb_run_phase1_probe(&ops, &res);
	}
	if (!res.gdsc_pwr_on || !res.all_core_clocks_on || !res.dwc3_probed) {
		vusb_cold_cleanup_init();
		vusb_kern_log(NULL, "VENICE-USB: cons=skipped(clk_off)\n");
		return;
	}
	if (!res.cb_bypass && !force_smmu) {
		char msg[160];
		snprintf(msg, sizeof(msg),
		    "VENICE-USB: cons=blocked(smmu_translate cb=%u sctlr=0x%08x)\n",
		    res.cb_idx, res.cb_sctlr);
		vusb_cold_cleanup_init();
		vusb_kern_log(NULL, msg);
		return;
	}

	uint64_t low_pa_arg = 0ULL;
	bool has_low_pa = PE_parse_boot_argn("usb_low_pa", &low_pa_arg, sizeof(low_pa_arg));
	uint64_t req_low_pa = vusb_select_low_pa(has_low_pa, low_pa_arg);
	uint32_t dma_wimg_mode = 0u;
	(void)PE_parse_boot_argn("usb_dma_wimg", &dma_wimg_mode, sizeof(dma_wimg_mode));
	uint32_t csftrst_en = 1u;
	(void)PE_parse_boot_argn("usb_csftrst", &csftrst_en, sizeof(csftrst_en));
	uint32_t tx_wait_dtr = 1u; /* Phase 1b default: usb_tx_wait_dtr=1 (explicit =0 disables) */
	(void)PE_parse_boot_argn("usb_tx_wait_dtr", &tx_wait_dtr, sizeof(tx_wait_dtr));
	uint32_t tx_dtr_wait_ms = VUSB_CDC_DEFAULT_DTR_WAIT_MS;
	if (PE_parse_boot_argn("usb_tx_dtr_wait_ms", &tx_dtr_wait_ms, sizeof(tx_dtr_wait_ms))) {
		if (tx_dtr_wait_ms > 30000u) {
			tx_dtr_wait_ms = 30000u;
		}
	}
	uint32_t net_ping = (has_net && !has_net_bsd) ? 1u : 0u;
	(void)PE_parse_boot_argn("usb_net_ping", &net_ping, sizeof(net_ping));
	uint32_t net_bsd_cfg = has_net_bsd ? 1u : 0u;
	(void)PE_parse_boot_argn("usb_net_bsd_cfg", &net_bsd_cfg, sizeof(net_bsd_cfg));
	uint32_t net_bsd_dhcp = has_net_bsd ? 1u : 0u;
	(void)PE_parse_boot_argn("usb_net_bsd_dhcp", &net_bsd_dhcp, sizeof(net_bsd_dhcp));
	uint32_t net_ip_be = VNCM_DEFAULT_IP_BE;
	(void)PE_parse_boot_argn("usb_net_ip", &net_ip_be, sizeof(net_ip_be));

	uintptr_t dma_va = 0u;
	uint64_t dma_pa = 0u;
	uint32_t dma_sz = 0u;
	bool dma_is_io = false;
	if (!vusb_alloc_dma_page(req_low_pa, dma_wimg_mode, &dma_va, &dma_pa, &dma_sz, &dma_is_io)) {
		vusb_cold_cleanup_init();
		vusb_kern_log(NULL, "VENICE-USB: cons=alloc_fail\n");
		return;
	}
	uintptr_t dwc_va = vusb_kern_map(NULL, VUSB_DWC3_BASE_PHYS, VUSB_DWC3_SIZE);
	if (dwc_va == 0u) {
		vusb_free_dma_page(dma_va, dma_sz, dma_is_io);
		vusb_cold_cleanup_init();
		vusb_kern_log(NULL, "VENICE-USB: cons=map_fail\n");
		return;
	}
	uintptr_t qscratch_va = vusb_kern_map(NULL, VUSB_QSCRATCH_BASE_PHYS, VUSB_QSCRATCH_SIZE);

	/* Opt-in PMIH010X eusb2-repeater@fd00 init (default 1 when usb_cons=1, overridable via usb_rep_init=0) */
	uint32_t rep_init_en = 1u;
	(void)PE_parse_boot_argn("usb_rep_init", &rep_init_en, sizeof(rep_init_en));
	uintptr_t rep_obs_va = 0u;
	uintptr_t rep_wr_va = 0u;
	if (res.repeater_apid >= 0) {
		uint64_t obs_phys = VUSB_SPMI_OBSRVR_PHYS +
		    (uint64_t)(uint32_t)res.repeater_apid * (uint64_t)VUSB_SPMI_V8_OBSRVR_STRIDE;
		rep_obs_va = vusb_kern_map(NULL, obs_phys, VUSB_SPMI_V8_OBSRVR_STRIDE);
		if (rep_init_en != 0u && res.repeater_owner == VUSB_REPEATER_EE) {
			rep_wr_va = vusb_kern_map_spmi_wr((uint32_t)res.repeater_apid);
		}
	}

	/* Opt-in M31 eUSB2 PHY init (default 1 when usb_cons=1, overridable via usb_phy_init=0) */
	uint32_t phy_init_en = 1u;
	(void)PE_parse_boot_argn("usb_phy_init", &phy_init_en, sizeof(phy_init_en));
	uintptr_t phy_va = 0u;
	uintptr_t bcr_va = 0u;
	uintptr_t phy_page_va = 0u;
	if (phy_init_en != 0u) {
		phy_va = vusb_kern_map(NULL, VUSB_M31_PHY_PHYS, VUSB_M31_PHY_SIZE);
		bcr_va = vusb_kern_map(NULL, VUSB_GCC_QUSB2PHY_BCR_PHYS, VUSB_GCC_QUSB2PHY_BCR_SIZE);
		if (phy_va != 0u) {
			/* phy_va is page_base + 0x3000; pass page_base so vusb_phy_rd32/wr32 enforces [0x3000, 0x329c) */
			phy_page_va = phy_va - (uintptr_t)VUSB_M31_PHY_MIN_OFF;
		}
	}

	boolean_t irq_saved = false;
	if (!vusb_lock_acquire(&irq_saved, false)) {
		if (rep_wr_va != 0u) {
			vusb_kern_unmap(NULL, rep_wr_va, VUSB_SPMI_V8_CHNLS_STRIDE);
		}
		if (rep_obs_va != 0u) {
			vusb_kern_unmap(NULL, rep_obs_va, VUSB_SPMI_V8_OBSRVR_STRIDE);
		}
		if (bcr_va != 0u) {
			vusb_kern_unmap(NULL, bcr_va, VUSB_GCC_QUSB2PHY_BCR_SIZE);
		}
		if (phy_va != 0u) {
			vusb_kern_unmap(NULL, phy_va, VUSB_M31_PHY_SIZE);
		}
		if (qscratch_va != 0u) {
			vusb_kern_unmap(NULL, qscratch_va, VUSB_QSCRATCH_SIZE);
		}
		vusb_kern_unmap(NULL, dwc_va, VUSB_DWC3_SIZE);
		vusb_free_dma_page(dma_va, dma_sz, dma_is_io);
		vusb_cold_cleanup_init();
		return;
	}
	vusb_live_head_cur = 0u;
	vusb_live_ring_cur = 0u;
	vusb_live_ring_synced = false;
	vusb_last_hb_ns = 0u;
	/* Initialize eusb2-repeater@fd00 unconditionally on cold boot (do NOT require pre_gctl == DEVICE). */
	uint32_t pre_dctl = vusb_hw_rd32(NULL, dwc_va + VUSB_DWC3_DCTL);
	if (rep_wr_va != 0u && rep_obs_va != 0u &&
	    (pre_dctl & VUSB_DWC3_DCTL_CSFTRST) == 0u) {
		(void)vusb_repeater_init(&vusb_cdc_ops_tbl, &vusb_rep, res.repeater_apid, rep_obs_va, rep_wr_va);
	}
	bool started = vusb_cdc_start_v9(&vusb_cdc_ops_tbl, &vusb_cdc, dwc_va, qscratch_va,
	    phy_page_va, bcr_va, (struct vusb_cdc_dma_page *)dma_va, dma_pa,
	    csftrst_en != 0u, req_low_pa == 0ULL);
	if (started) {
		vusb_cdc.acm_cons_enabled = (cons != 0u);
		vusb_cdc.tx_wait_dtr = (tx_wait_dtr != 0u);
		vusb_cdc.tx_dtr_wait_ns = (uint64_t)tx_dtr_wait_ms * 1000000ULL;
		vusb_cdc.net_enabled = has_net;
		vusb_cdc.net_ping_enabled = has_net && (net_ping != 0u);
		vusb_cdc.net_bsd_dhcp_enabled = has_net_bsd && (net_bsd_dhcp != 0u);
		vusb_cdc.ncm_ip_be = net_ip_be;
		vusb_bsd_enabled = has_net_bsd;
		vusb_bsd_cfg_enabled = has_net_bsd && (net_bsd_cfg != 0u);
		vusb_bsd_configured = false;
		vusb_bsd_attached = false;
		vusb_bsd_attach_failed = false;
		vusb_bsd_link_up = false;
		__atomic_store_n(&vusb_bsd_tx_enabled, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&vusb_bsd_generation, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&vusb_bsd_seen, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&vusb_bsd_consumer, 0u, __ATOMIC_RELEASE);
		vusb_bsd_tx_head = 0u;
		vusb_bsd_tx_tail = 0u;
		vusb_bsd_rx_frames = 0u;
		vusb_bsd_tx_frames = 0u;
		__atomic_store_n(&vusb_bsd_tx_drops, 0u, __ATOMIC_RELAXED);
		vusb_ncm_has_hmac = false;
		for (uint32_t i = 0u; i < 6u; i++) vusb_ncm_first_hmac[i] = 0u;
		vusb_ncm_rx_head = 0u;
		vusb_ncm_rx_tail = 0u;
		vusb_cdc_dma_va = dma_va;
		vusb_cdc_dma_bytes = dma_sz;
		vusb_cdc_dma_is_io = dma_is_io;
		vusb_cdc_dwc_va = dwc_va;
		vusb_cdc_qscratch_va = qscratch_va;
		vusb_rep_obs_va = rep_obs_va;
		vusb_rep_wr_va = rep_wr_va;
		__atomic_store_n(&vusb_acm_cons_enabled, (cons != 0u) ? 1u : 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&vusb_cons_active, 1u, __ATOMIC_RELEASE);
	} else if (vusb_rep.saved && rep_wr_va != 0u) {
		vusb_repeater_restore(&vusb_cdc_ops_tbl, &vusb_rep, rep_wr_va);
	}
	vusb_lock_release(true, irq_saved);

	if (started && res.smmu_mapped && res.sid40_mapped && res.cb_probed) {
		uint32_t page_sz = ((res.smmu_idr1 >> 31) != 0u) ? 0x10000u : 0x1000u;
		uint32_t global_pgs = 2u << ((res.smmu_idr1 >> 28) & 7u);
		uint64_t cb_phys = VUSB_SMMU_BASE_PHYS +
		    (uint64_t)(global_pgs + res.cb_idx) * (uint64_t)page_sz;
		vusb_smmu_g_va = vusb_kern_map(NULL, VUSB_SMMU_BASE_PHYS, VUSB_SMMU_GLOBAL_SIZE);
		vusb_smmu_cb_va = vusb_kern_map(NULL, cb_phys, VUSB_SMMU_GLOBAL_SIZE);
	}

	/* Temporary M31 PHY & GCC BCR mappings are no longer needed after start */
	if (bcr_va != 0u) {
		vusb_kern_unmap(NULL, bcr_va, VUSB_GCC_QUSB2PHY_BCR_SIZE);
	}
	if (phy_va != 0u) {
		vusb_kern_unmap(NULL, phy_va, VUSB_M31_PHY_SIZE);
	}

	if (!started) {
		(void)vusb_cdc_quiesce(&vusb_cdc_ops_tbl, &vusb_cdc);
		if (rep_wr_va != 0u) {
			vusb_kern_unmap(NULL, rep_wr_va, VUSB_SPMI_V8_CHNLS_STRIDE);
		}
		if (rep_obs_va != 0u) {
			vusb_kern_unmap(NULL, rep_obs_va, VUSB_SPMI_V8_OBSRVR_STRIDE);
		}
		if (qscratch_va != 0u) {
			vusb_kern_unmap(NULL, qscratch_va, VUSB_QSCRATCH_SIZE);
		}
		vusb_kern_unmap(NULL, dwc_va, VUSB_DWC3_SIZE);
		vusb_free_dma_page(dma_va, dma_sz, dma_is_io);
		vusb_cold_cleanup_init();
		vusb_kern_log(NULL, "VENICE-USB: cons=start_fail\n");
		return;
	}

	uint32_t req_poll_ms = VUSB_POLL_ACTIVE_MS;
	if (PE_parse_boot_argn("usb_poll_ms", &req_poll_ms, sizeof(req_poll_ms))) {
		if (req_poll_ms > 100u) {
			req_poll_ms = 100u;
		}
	}
	uint32_t req_idle_ms = VUSB_POLL_IDLE_MS;
	if (PE_parse_boot_argn("usb_poll_idle_ms", &req_idle_ms, sizeof(req_idle_ms))) {
		if (req_idle_ms < req_poll_ms) {
			req_idle_ms = req_poll_ms;
		}
		if (req_idle_ms > 1000u) {
			req_idle_ms = 1000u;
		}
	}
	uint32_t req_backoff = 1u;
	(void)PE_parse_boot_argn("usb_poll_backoff", &req_backoff, sizeof(req_backoff));
	__atomic_store_n(&vusb_poll_active_ms, req_poll_ms, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_idle_ms, req_idle_ms, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_backoff_en, req_backoff ? 1u : 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_screen_off, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_ms, req_poll_ms, __ATOMIC_RELEASE);
	(void)hakios_pm_register_usb_ops(&g_vusb_pm_ops);

	uint16_t active_pid = has_net ? VUSB_CDC_PID_COMP : VUSB_CDC_PID;
	char msg[160];
	snprintf(msg, sizeof(msg),
	    "VENICE-USB: cons=ready(vid=0x%04x pid=0x%04x iova=0x%08llx poll_ms=%u)\n",
	    VUSB_CDC_VID, (unsigned)active_pid, (unsigned long long)dma_pa, (unsigned)vusb_poll_ms);
	vusb_kern_log(NULL, msg);
	hakios_usb_console_write(msg, strlen(msg));
#ifndef HAKIOS_MMIO_TEST
	if (has_net && !has_net_bsd) {
		vusb_if_attach_ncm(vusb_cdc.ncm_mac);
	}
#endif
	vusb_sync_ecosystem_outside_lock(true);
	if (vusb_poll_ms > 0u) {
		vusb_start_poll_thread();
	}
}

#ifdef HAKIOS_MMIO_TEST
void
hakios_venice_usb_test_reset(void)
{
	__atomic_store_n(&vusb_poll_stop, 1u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_acm_cons_enabled, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_cons_active, 0u, __ATOMIC_RELEASE);
	for (uint32_t w = 0u; w < 200u && __atomic_load_n(&vusb_poll_running, __ATOMIC_ACQUIRE) != 0u; w++) {
		delay_for_interval(1u, NSEC_PER_MSEC);
	}
	__atomic_store_n(&vusb_poll_stop, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_running, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_active_ms, VUSB_POLL_ACTIVE_MS, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_idle_ms, VUSB_POLL_IDLE_MS, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_backoff_en, 1u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_screen_off, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_poll_ms, VUSB_POLL_ACTIVE_MS, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_spin, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_init_once, 0u, __ATOMIC_RELEASE);
	vusb_zero_mem(&vusb_cdc, (uint32_t)sizeof(vusb_cdc));
	vusb_zero_mem(&vusb_rep, (uint32_t)sizeof(vusb_rep));
	vusb_cdc_dma_va = 0u;
	vusb_cdc_dma_bytes = 0u;
	vusb_cdc_dma_is_io = false;
	vusb_cdc_dwc_va = 0u;
	vusb_cdc_qscratch_va = 0u;
	vusb_rep_obs_va = 0u;
	vusb_rep_wr_va = 0u;
	vusb_smmu_g_va = 0u;
	vusb_smmu_cb_va = 0u;
	vusb_smmu_cold_va = 0u;
	memset(&vusb_smmu_cold, 0, sizeof(vusb_smmu_cold));
	vusb_last_hb_ns = 0u;
	vusb_last_rep_check_ns = 0u;
	__atomic_store_n(&vusb_did_cold_boot, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_vbus_known, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_vbus_present, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_vbus_mv, -1, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_last_pub_sig, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_last_bat_sig, 0u, __ATOMIC_RELEASE);
	vusb_last_ioreg_rc = -11;
	vusb_live_head_cur = 0u;
	vusb_live_ring_cur = 0u;
	vusb_live_ring_synced = false;
	vusb_ncm_rx_head = 0u;
	vusb_ncm_rx_tail = 0u;
	vusb_ncm_has_hmac = false;
	memset(vusb_ncm_first_hmac, 0, sizeof(vusb_ncm_first_hmac));
	vusb_bsd_enabled = false;
	vusb_bsd_cfg_enabled = false;
	vusb_bsd_configured = false;
	vusb_bsd_attached = false;
	vusb_bsd_attach_failed = false;
	vusb_bsd_link_up = false;
	vusb_bsd_unit = 0u;
	__atomic_store_n(&vusb_bsd_tx_enabled, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_bsd_tx_spin, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_bsd_generation, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_bsd_seen, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vusb_bsd_consumer, 0u, __ATOMIC_RELEASE);
	vusb_bsd_tx_head = 0u;
	vusb_bsd_tx_tail = 0u;
	vusb_bsd_rx_frames = 0u;
	vusb_bsd_tx_frames = 0u;
	__atomic_store_n(&vusb_bsd_tx_drops, 0u, __ATOMIC_RELAXED);
	memset(&vusb_bsd_link, 0, sizeof(vusb_bsd_link));
	memset(vusb_maps, 0, sizeof(vusb_maps));
}

const struct vusb_cdc_state *
hakios_venice_usb_test_state(void)
{
	return &vusb_cdc;
}

void
hakios_venice_usb_test_bsd_service(void)
{
	vusb_bsd_service();
}
#endif
