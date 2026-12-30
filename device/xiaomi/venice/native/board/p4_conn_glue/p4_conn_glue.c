/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * p4_conn_glue.c -- Opt-in PE_parse_boot_argn("cellular"|"typec_nfc")
 * startup, strictly read-only UFS5 EFS + MPSS PAS/IPCC/SMP2P/GLINK/QRTR/
 * memshare probe, venice_ipa_link handoff, and quiesce glue for SM8950.
 *
 * Pure freestanding C (zero startup sections, zero FP/SIMD, zero dc zva,
 * zero PMIC mutations, zero writes to fsg/modemst1/modemst2/fsc/EFS).
 */
#include "p4_conn_glue.h"

extern int  PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);
extern void hakios_tl(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static struct hakios_p4_cellular_boot_state  g_cell_boot;
static struct hakios_p4_typec_nfc_boot_state g_typec_boot;

static struct rmtfs_server       g_rmtfs;
static struct rmtfs_ufs5_ro      g_ufs5_ro;
static struct modem_fw_ro        g_modem_fw_ro;
static struct modem_fw_probe_summary g_modem_fw_summary;
static uint8_t                   g_modem_fw_mdt_buf[MODEM_FW_MDT_BUF_DEFAULT];
static struct pd_mapper_registry g_pd_reg;
static struct cell_sm            g_cell_sm;
static struct mpss_transport     g_mpss_tx;
static struct mpss_smem_toc_info g_smem_toc;
static struct mpss_smem_p01_diag g_smem_p01_diag;
static uint8_t                   g_rmtfs_probe_buf[RMTFS_SECTOR_SIZE];
static uint8_t                   g_ufs5_gpt_work[RMTFS_UFS5_GPT_MAX_ENTRIES * RMTFS_UFS5_GPT_ENT_MIN];
static char                      g_fw_dir_root[128];
static char                      g_fw_dir_img[128];

/* Optional weak hooks into hakios_cellular_kbridge (p4-ipa-v9). */
__attribute__((weak)) int
hakios_cellular_kbridge_bind_provider(const struct hkcell_kbridge_provider *prov)
{
	(void)prov;
	return HKCELL_ERR_ENODEV;
}

__attribute__((weak)) void
hakios_cellular_kbridge_unbind_provider(void)
{
}

static int
p4_kb_read_snapshot(void *ctx, struct hkcell_kioctl_snapshot *out)
{
	(void)ctx;
	return hakios_p4_cellular_get_kabi_snapshot(out);
}

static int
p4_kb_read_ims_pdn(void *ctx, struct hkcell_kioctl_ims_pdn *out)
{
	(void)ctx;
	return hakios_p4_cellular_get_kabi_ims_pdn(out);
}

static int
p4_kb_set_data_enabled(void *ctx, bool enabled)
{
	struct hkcell_kioctl_ctrl cmd;
	(void)ctx;
	cell_memset(&cmd, 0, sizeof(cmd));
	cmd.magic = HKCELL_KABI_MAGIC;
	cmd.version = HKCELL_KABI_VERSION;
	cmd.size = (uint16_t)sizeof(cmd);
	cmd.cmd = HKCELL_CTRL_SET_DATA_ENABLED;
	cmd.value = enabled ? 1u : 0u;
	return hakios_p4_cellular_apply_kabi_ctrl(&cmd);
}

static int
p4_kb_set_airplane_mode(void *ctx, bool enabled)
{
	struct hkcell_kioctl_ctrl cmd;
	(void)ctx;
	cell_memset(&cmd, 0, sizeof(cmd));
	cmd.magic = HKCELL_KABI_MAGIC;
	cmd.version = HKCELL_KABI_VERSION;
	cmd.size = (uint16_t)sizeof(cmd);
	cmd.cmd = HKCELL_CTRL_SET_AIRPLANE_MODE;
	cmd.value = enabled ? 1u : 0u;
	return hakios_p4_cellular_apply_kabi_ctrl(&cmd);
}

static int
p4_kb_set_volte_mode(void *ctx, uint32_t voice_mode, uint32_t stream_id)
{
	struct hkcell_kioctl_volte cmd;
	(void)ctx;
	cell_memset(&cmd, 0, sizeof(cmd));
	cmd.magic = HKCELL_KABI_MAGIC;
	cmd.version = HKCELL_KABI_VERSION;
	cmd.size = (uint16_t)sizeof(cmd);
	cmd.voice_mode = voice_mode;
	cmd.adsp_voice_stream_id = stream_id;
	return hakios_p4_cellular_apply_kabi_volte(&cmd);
}

static bool
p4_kb_is_mpss_ready(void *ctx)
{
	(void)ctx;
	return g_cell_boot.enabled && g_cell_boot.live_hw_bound;
}

static const struct hkcell_kbridge_provider k_p4_kbridge_provider = {
	.abi_magic = HKCELL_KABI_MAGIC,
	.abi_version = HKCELL_KABI_VERSION,
	.struct_size = (uint16_t)sizeof(struct hkcell_kbridge_provider),
	.ctx = NULL,
	.read_snapshot = p4_kb_read_snapshot,
	.read_ims_pdn = p4_kb_read_ims_pdn,
	.set_data_enabled = p4_kb_set_data_enabled,
	.set_airplane_mode = p4_kb_set_airplane_mode,
	.set_volte_mode = p4_kb_set_volte_mode,
	.is_mpss_ready = p4_kb_is_mpss_ready,
};

/* Built-in RO UFS5 failure diagnostic state (BSS only, zero write path). */
static uint32_t g_ufs5_fail_op;   /* 0=none, 1=read_capacity, 2=read_blocks */
static uint8_t  g_ufs5_fail_lun;
static uint64_t g_ufs5_fail_lba;
static int      g_ufs5_fail_rc;

#ifdef HAKIOS_P4_HAS_UFS5_RO_EXPORT
/* Built-in strictly read-only bridge to storage/venice-data-live-v29/out/ufs5_xnu.o */
extern int ufs5_xnu_is_ready(void);
extern int ufs5_xnu_ro_lun_read_capacity(uint8_t lun, uint64_t *out_blocks,
					 uint32_t *out_block_size);
extern int ufs5_xnu_ro_lun_read_blocks(uint8_t lun, uint64_t lba,
				       uint32_t block_count, void *dst_va,
				       size_t dst_cap);

static bool
p4_builtin_ufs5_is_ready(void *ctx)
{
	(void)ctx;
	return ufs5_xnu_is_ready() != 0;
}

static int
p4_builtin_ufs5_read_cap(void *ctx, uint8_t lun, uint64_t *out_blocks,
			 uint32_t *out_block_size)
{
	int rc;
	(void)ctx;
	rc = ufs5_xnu_ro_lun_read_capacity(lun, out_blocks, out_block_size);
	if (rc != 0 && g_ufs5_fail_rc == 0) {
		g_ufs5_fail_op = 1u;
		g_ufs5_fail_lun = lun;
		g_ufs5_fail_lba = 0ULL;
		g_ufs5_fail_rc = rc;
	}
	return rc;
}

static int
p4_builtin_ufs5_read_blocks(void *ctx, uint8_t lun, uint64_t lba,
			    uint32_t block_count, uint8_t *dst, uint32_t dst_cap)
{
	int rc;
	(void)ctx;
	rc = ufs5_xnu_ro_lun_read_blocks(lun, lba, block_count, dst, (size_t)dst_cap);
	if (rc != 0 && g_ufs5_fail_rc == 0) {
		g_ufs5_fail_op = 2u;
		g_ufs5_fail_lun = lun;
		g_ufs5_fail_lba = lba;
		g_ufs5_fail_rc = rc;
	}
	return rc;
}

static const struct rmtfs_ufs5_ro_ops k_builtin_ufs5_ro_ops = {
	.ctx = NULL,
	.is_ready = p4_builtin_ufs5_is_ready,
	.read_blocks = p4_builtin_ufs5_read_blocks,
	.read_capacity = p4_builtin_ufs5_read_cap,
};
#endif

/* Hard allowlists for built-in strictly read-only MPSS probe.
 * Guarantees ZERO PAS_INIT_IMAGE / MEM_SETUP / AUTH_AND_RESET / SHUTDOWN and
 * ZERO MMIO outside always-clocked IPCC_REG_VER (0x01106008, r1367 ipcc_ver=0x1). */
bool
hakios_p4_mpss_ro_smc_allowed(uint64_t fn_id)
{
	return (fn_id == (VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_IS_SUPPORTED)) ||
	       (fn_id == (VENICE_SCM_FAST | VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_PAS_IS_SUPPORTED)) ||
	       (fn_id == (VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_IS_CALL_AVAILABLE)) ||
	       (fn_id == (VENICE_SCM_FAST | VENICE_SCM_64 | VENICE_SCM_SIP | VENICE_SCM_IS_CALL_AVAILABLE));
}

bool
hakios_p4_mpss_ro_mmio_allowed(uint64_t phys)
{
	return phys == (VENICE_IPCC_MPROC_PA + 0x08ULL);
}

#ifdef HAKIOS_P4_HAS_MPSS_RO_BUILTIN
extern uintptr_t ml_io_map_unmappable(uintptr_t phys_addr, uint64_t size, uint32_t flags);
extern void      ml_io_unmap(uintptr_t addr, uint64_t size);
extern void      delay_for_interval(uint32_t interval, uint32_t scale_factor);

#define P4_KERN_PAGE_MASK       0x3fffULL       /* 16 KiB XNU page mask (matches adsp-v75) */
#define P4_KERN_VM_WIMG_WCOMB   6u
#define P4_KERN_VM_WIMG_IO      7u
#define P4_CELL_EIO             (-5)
#define P4_SCM_INTERRUPTED      1
#define P4_SCM_BUSY             (-12)
#define P4_SCM_GAVE_UP          (-1000)
#define P4_SCM_RESUMES_MAX      (1u << 20)
#define P4_SCM_BUSY_TRIES       20u
#define P4_SCM_BUSY_WAIT_MS     30u
#define P4_NSEC_PER_MSEC        1000000u

static int
p4_builtin_mpss_smc_once(uint64_t fn_id, uint64_t arg_info,
			 uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *answer)
{
#if defined(__arm64__) || defined(__aarch64__)
	uint64_t session = 0ULL;
	for (uint32_t i = 0u; i < P4_SCM_RESUMES_MAX; i++) {
		register uint64_t x0 __asm__("x0") = (i == 0u) ? fn_id : (uint64_t)P4_SCM_INTERRUPTED;
		register uint64_t x1 __asm__("x1") = arg_info;
		register uint64_t x2 __asm__("x2") = a0;
		register uint64_t x3 __asm__("x3") = a1;
		register uint64_t x4 __asm__("x4") = a2;
		register uint64_t x5 __asm__("x5") = 0ULL;
		register uint64_t x6 __asm__("x6") = session;
		register uint64_t x7 __asm__("x7") = 0ULL;
		__asm__ volatile("smc #0"
				 : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
				   "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
				 :
				 : "x8", "x9", "x10", "x11", "x12", "x13",
				   "x14", "x15", "x16", "x17", "memory");
		session = x6;
		if ((int32_t)x0 != P4_SCM_INTERRUPTED) {
			if (answer != NULL) {
				*answer = x1;
			}
			return (int32_t)x0;
		}
	}
#else
	(void)fn_id; (void)arg_info; (void)a0; (void)a1; (void)a2; (void)answer;
#endif
	return P4_SCM_GAVE_UP;
}

static int
p4_builtin_mpss_smc_call(void *ctx, uint64_t fn_id, uint64_t arg_info,
			 uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *answer)
{
	int rc = P4_SCM_BUSY;
	(void)ctx;
	if (!hakios_p4_mpss_ro_smc_allowed(fn_id)) {
		if (answer != NULL) {
			*answer = 0ULL;
		}
		return CELL_EOPNOTSUPP;
	}
	for (uint32_t tries = 0u; tries < P4_SCM_BUSY_TRIES && rc == P4_SCM_BUSY; tries++) {
		if (tries != 0u) {
			delay_for_interval(P4_SCM_BUSY_WAIT_MS, P4_NSEC_PER_MSEC);
		}
		rc = p4_builtin_mpss_smc_once(fn_id, arg_info, a0, a1, a2, answer);
	}
	return rc;
}

static int
p4_builtin_mpss_mmio_read32(void *ctx, uint64_t phys, uint32_t *out_val)
{
	uint64_t page_off, aligned_pa, aligned_sz;
	uintptr_t map_va;
	(void)ctx;
	if (out_val == NULL) {
		return CELL_EINVAL;
	}
	*out_val = 0u;
	if (!hakios_p4_mpss_ro_mmio_allowed(phys)) {
		return CELL_EOPNOTSUPP;
	}
	page_off = phys & P4_KERN_PAGE_MASK;
	aligned_pa = phys & ~P4_KERN_PAGE_MASK;
	aligned_sz = (4ULL + page_off + P4_KERN_PAGE_MASK) & ~P4_KERN_PAGE_MASK;
	map_va = ml_io_map_unmappable((uintptr_t)aligned_pa, aligned_sz, P4_KERN_VM_WIMG_IO);
	if (map_va == 0u) {
		return P4_CELL_EIO;
	}
	*out_val = *(volatile uint32_t *)(map_va + (uintptr_t)page_off);
	ml_io_unmap(map_va, aligned_sz);
	return CELL_OK;
}

/* Strictly read-only SM8950 MPSS ops: ZERO mmio_write32, ZERO smem_write,
 * ZERO IRQ enable/disable, ZERO memshare alloc/free, ZERO PMIC callbacks. */
static const struct mpss_hw_ops k_builtin_mpss_ro_ops = {
	.ctx = NULL,
	.smc_call = p4_builtin_mpss_smc_call,
	.mmio_read32 = p4_builtin_mpss_mmio_read32,
	.mmio_write32 = NULL,
	.smem_write = NULL,
	.smem_read = NULL,
	.irq_enable = NULL,
	.irq_disable = NULL,
	.memshare_alloc = NULL,
	.memshare_free = NULL,
	.mp_assign = NULL,
	.glink_tx_frame = NULL,
};

static int
p4_builtin_smem_inspect_ro(struct mpss_smem_toc_info *out,
			   struct mpss_smem_p01_diag *diag_out)
{
	uintptr_t smem_va;
	int rc;

	if (out == NULL) {
		return CELL_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	if (diag_out != NULL) {
		cell_memset(diag_out, 0, sizeof(*diag_out));
	}
	smem_va = ml_io_map_unmappable((uintptr_t)VENICE_SMEM_PHYS_PA,
				       (uint64_t)VENICE_SMEM_SIZE,
				       P4_KERN_VM_WIMG_WCOMB);
	if (smem_va == 0u) {
		return P4_CELL_EIO;
	}
	rc = mpss_smem_parse_toc((const uint8_t *)smem_va, VENICE_SMEM_SIZE, out);
	if (rc == CELL_OK && out->valid && out->part_01_found && diag_out != NULL) {
		(void)mpss_smem_inspect_p01_diag((const uint8_t *)smem_va,
						 VENICE_SMEM_SIZE, out, diag_out);
	}
	ml_io_unmap(smem_va, (uint64_t)VENICE_SMEM_SIZE);
	return rc;
}
#endif

/* Optional board-supplied live ops (NULL by default = zero HW side effects). */
static bool                     g_ext_ufs5_set;
static struct rmtfs_ufs5_ro_ops g_ext_ufs5_ops;
static bool                     g_ext_mpss_set;
static struct mpss_hw_ops       g_ext_mpss_ops;
static bool                     g_ext_smem_set;
static const uint8_t           *g_ext_smem_base;
static uint32_t                 g_ext_smem_size;

/* Worker C-B IPA3/GSI handoff state (venice_ipa_link.h ABI v1). */
struct p4_ipa_link_state {
	bool                         registered;
	bool                         wda_raw_ip_ok;
	bool                         wda_qmap_v5_ok;
	uint32_t                     next_pkt_id;
	struct venice_ipa_link_ops   ops;
	struct venice_ipa_link_caps  caps;
	struct venice_ipa_mux_binding bindings[VENICE_IPA_MAX_MUX_BINDINGS];
	struct pdp_ifnet             devs[VENICE_IPA_MAX_MUX_BINDINGS];
	struct venice_ipa_link_stats stats;
};

static struct p4_ipa_link_state g_ipa_link;

static int
p4_rmtfs_ro_stub_read(void *ctx, enum rmtfs_part_id part, uint32_t sector,
		      uint32_t count, uint8_t *dst, uint32_t dst_cap)
{
	(void)ctx;
	(void)part;
	(void)sector;
	(void)count;
	(void)dst;
	(void)dst_cap;
	/* Read-only stub: no physical UFS access until board glue wires RO reader. */
	return CELL_ENOENT;
}

static int
p4_dummy_ipa_tx(void *ctx, const uint8_t *qmap_buf, uint32_t qmap_len)
{
	(void)ctx;
	(void)qmap_buf;
	(void)qmap_len;
	return CELL_OK;
}

static int
p4_dummy_ifnet_rx(void *ctx, const uint8_t *ip_pkt, uint32_t ip_len, uint8_t ip_ver)
{
	uint32_t *cnt = (uint32_t *)ctx;
	(void)ip_pkt;
	(void)ip_len;
	(void)ip_ver;
	if (cnt != NULL) {
		(*cnt)++;
	}
	return CELL_OK;
}

/* ---- Worker C-B `venice_ipa_link.h` callbacks & exported API ---- */

static int
p4_ipa_link_tx_cb(void *ctx, const uint8_t *qmap_buf, uint32_t qmap_len)
{
	uint32_t slot = (uint32_t)(uintptr_t)ctx;
	struct venice_ipa_tx_desc desc;
	int rc;

	if (!g_ipa_link.registered || !g_ipa_link.ops.tx_submit ||
	    slot >= VENICE_IPA_MAX_MUX_BINDINGS) {
		return VENICE_IPA_ESTATE;
	}
	cell_memset(&desc, 0, sizeof(desc));
	desc.mux_id = g_ipa_link.bindings[slot].mux_id;
	desc.flags = g_ipa_link.bindings[slot].use_v5_csum_hdr ? (1u << 1) : 0u;
	desc.qmap_buf = qmap_buf;
	desc.qmap_len = qmap_len;
	desc.pkt_id = ++g_ipa_link.next_pkt_id;
	if (g_ipa_link.next_pkt_id == 0u) {
		g_ipa_link.next_pkt_id = 1u;
	}
	rc = g_ipa_link.ops.tx_submit(g_ipa_link.ops.ctx, &desc);
	if (rc == VENICE_IPA_OK) {
		g_ipa_link.stats.tx_submitted++;
		g_ipa_link.stats.tx_bytes += qmap_len;
	} else {
		g_ipa_link.stats.tx_errors++;
	}
	return rc;
}

static int
p4_ipa_link_rx_cb(void *ctx, const uint8_t *ip_pkt, uint32_t ip_len, uint8_t ip_ver)
{
	uint32_t slot = (uint32_t)(uintptr_t)ctx;
	uint8_t mux_id;

	if (!g_ipa_link.registered || slot >= VENICE_IPA_MAX_MUX_BINDINGS) {
		return VENICE_IPA_ESTATE;
	}
	mux_id = g_ipa_link.bindings[slot].mux_id;
	if (g_ipa_link.ops.ifnet_rx_override) {
		int rc = g_ipa_link.ops.ifnet_rx_override(g_ipa_link.ops.ctx, mux_id,
							  ip_pkt, ip_len, ip_ver);
		if (rc == VENICE_IPA_OK) {
			g_ipa_link.stats.rx_frames_delivered++;
			g_ipa_link.stats.rx_bytes += ip_len;
		} else {
			g_ipa_link.stats.rx_drops++;
		}
		return rc;
	}
	/* Without an ifnet sink override, report honestly rather than faking delivery. */
	g_ipa_link.stats.rx_drops++;
	return VENICE_IPA_ENOENT;
}

int
hakios_venice_ipa_link_register(const struct venice_ipa_link_ops *ops,
				const struct venice_ipa_link_caps *caps)
{
	if (!ops || !caps || !ops->tx_submit) {
		return VENICE_IPA_EINVAL;
	}
	if (caps->abi_version != VENICE_IPA_LINK_ABI_VERSION) {
		return VENICE_IPA_EPROTO;
	}
	if (caps->max_mtu < PDP_MIN_MTU || caps->max_mtu > PDP_MAX_MTU) {
		return VENICE_IPA_EINVAL;
	}
	cell_memset(&g_ipa_link, 0, sizeof(g_ipa_link));
	g_ipa_link.ops = *ops;
	g_ipa_link.caps = *caps;
	g_ipa_link.registered = true;
	return VENICE_IPA_OK;
}

void
hakios_venice_ipa_link_unregister(void)
{
	cell_memset(&g_ipa_link, 0, sizeof(g_ipa_link));
}

int
hakios_venice_ipa_link_set_wda_ready(bool raw_ip_ok, bool qmap_v5_ok)
{
	if (!g_ipa_link.registered) {
		return VENICE_IPA_ESTATE;
	}
	g_ipa_link.wda_raw_ip_ok = raw_ip_ok;
	g_ipa_link.wda_qmap_v5_ok = qmap_v5_ok;
	if (!raw_ip_ok || !qmap_v5_ok) {
		for (uint32_t i = 0u; i < VENICE_IPA_MAX_MUX_BINDINGS; i++) {
			if (g_ipa_link.bindings[i].mux_id != 0u) {
				g_ipa_link.bindings[i].active = 0u;
				(void)pdp_ifnet_set_link(&g_ipa_link.devs[i], false, false);
			}
		}
	}
	return VENICE_IPA_OK;
}

int
hakios_venice_ipa_link_bind_mux(const struct venice_ipa_mux_binding *binding)
{
	uint32_t slot = VENICE_IPA_MAX_MUX_BINDINGS;
	bool wda_ok;
	struct pdp_ifnet_ops pops;
	int rc;

	if (!g_ipa_link.registered) {
		return VENICE_IPA_ESTATE;
	}
	if (!binding || binding->mux_id < VENICE_IPA_MUX_MIN ||
	    binding->mux_id > VENICE_IPA_MUX_MAX ||
	    binding->mtu < PDP_MIN_MTU || binding->mtu > g_ipa_link.caps.max_mtu) {
		return VENICE_IPA_EINVAL;
	}
	wda_ok = g_ipa_link.wda_raw_ip_ok && g_ipa_link.wda_qmap_v5_ok;
	if (binding->active != 0u && !wda_ok) {
		return VENICE_IPA_ESTATE;
	}

	for (uint32_t i = 0u; i < VENICE_IPA_MAX_MUX_BINDINGS; i++) {
		if (g_ipa_link.bindings[i].mux_id == binding->mux_id) {
			slot = i;
			break;
		}
		if (slot == VENICE_IPA_MAX_MUX_BINDINGS && g_ipa_link.bindings[i].mux_id == 0u) {
			slot = i;
		}
	}
	if (slot >= VENICE_IPA_MAX_MUX_BINDINGS) {
		return VENICE_IPA_ENOSPC;
	}

	pops.ctx = (void *)(uintptr_t)slot;
	pops.ipa_tx = p4_ipa_link_tx_cb;
	pops.ifnet_rx = p4_ipa_link_rx_cb;
	rc = pdp_ifnet_init(&g_ipa_link.devs[slot], &pops, binding->mux_id,
			    binding->mtu, binding->use_v5_csum_hdr != 0u);
	if (rc != CELL_OK) {
		return rc;
	}
	rc = pdp_ifnet_set_link(&g_ipa_link.devs[slot], wda_ok, binding->active != 0u);
	if (rc != CELL_OK) {
		return rc;
	}
	g_ipa_link.bindings[slot] = *binding;
	if (g_ipa_link.ops.mux_configure) {
		rc = g_ipa_link.ops.mux_configure(g_ipa_link.ops.ctx, &g_ipa_link.bindings[slot]);
		if (rc != VENICE_IPA_OK) {
			g_ipa_link.bindings[slot].active = 0u;
			(void)pdp_ifnet_set_link(&g_ipa_link.devs[slot], wda_ok, false);
			return rc;
		}
	}
	return VENICE_IPA_OK;
}

int
hakios_venice_ipa_link_tx_raw_ip(uint8_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len)
{
	if (!g_ipa_link.registered || !ip_pkt || ip_len == 0u) {
		return g_ipa_link.registered ? VENICE_IPA_EINVAL : VENICE_IPA_ESTATE;
	}
	if (!g_ipa_link.wda_raw_ip_ok || !g_ipa_link.wda_qmap_v5_ok) {
		return VENICE_IPA_ESTATE;
	}
	for (uint32_t i = 0u; i < VENICE_IPA_MAX_MUX_BINDINGS; i++) {
		if (g_ipa_link.bindings[i].mux_id == mux_id &&
		    g_ipa_link.bindings[i].active != 0u) {
			return pdp_ifnet_tx_ip(&g_ipa_link.devs[i], ip_pkt, ip_len);
		}
	}
	return VENICE_IPA_ENOENT;
}

int
hakios_venice_ipa_link_rx_batch(const struct venice_ipa_rx_batch *batch,
				uint32_t *delivered_out)
{
	struct pdp_ifnet *list[VENICE_IPA_MAX_MUX_BINDINGS];
	uint32_t count = 0u;
	uint32_t deliv = 0u;
	int rc;

	if (!g_ipa_link.registered) {
		return VENICE_IPA_ESTATE;
	}
	if (!batch || !batch->qmap_agg_buf || batch->qmap_agg_len == 0u) {
		return VENICE_IPA_EINVAL;
	}
	if (!g_ipa_link.wda_raw_ip_ok || !g_ipa_link.wda_qmap_v5_ok) {
		g_ipa_link.stats.rx_drops++;
		return VENICE_IPA_ESTATE;
	}
	g_ipa_link.stats.rx_batches++;
	for (uint32_t i = 0u; i < VENICE_IPA_MAX_MUX_BINDINGS; i++) {
		if (g_ipa_link.bindings[i].mux_id != 0u) {
			list[count++] = &g_ipa_link.devs[i];
		}
	}
	if (count == 0u) {
		g_ipa_link.stats.rx_drops++;
		return VENICE_IPA_ENOENT;
	}
	rc = pdp_ifnet_rx_ipa_multi(list, count, batch->qmap_agg_buf,
				    batch->qmap_agg_len, &deliv);
	if (delivered_out) {
		*delivered_out = deliv;
	}
	if (rc != CELL_OK) {
		g_ipa_link.stats.rx_drops++;
	}
	return rc;
}

int
hakios_venice_ipa_link_get_status(struct venice_ipa_link_status *out)
{
	uint8_t nbound = 0u;

	if (!out) {
		return VENICE_IPA_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	out->abi_version = VENICE_IPA_LINK_ABI_VERSION;
	out->registered = g_ipa_link.registered ? 1u : 0u;
	out->wda_qmap_v5_ready = (g_ipa_link.wda_raw_ip_ok && g_ipa_link.wda_qmap_v5_ok) ? 1u : 0u;
	out->hw_ready = (g_ipa_link.registered && g_ipa_link.ops.is_hw_ready)
			? (g_ipa_link.ops.is_hw_ready(g_ipa_link.ops.ctx) ? 1u : 0u) : 0u;
	out->active_flags = g_ipa_link.caps.flags;
	for (uint32_t i = 0u; i < VENICE_IPA_MAX_MUX_BINDINGS; i++) {
		out->muxes[i] = g_ipa_link.bindings[i];
		if (g_ipa_link.bindings[i].mux_id != 0u && g_ipa_link.bindings[i].active != 0u) {
			nbound++;
		}
	}
	out->bound_mux_count = nbound;
	out->stats = g_ipa_link.stats;
	return VENICE_IPA_OK;
}

/* ---- Optional board-glue HW registration ---- */

int
hakios_p4_cellular_register_ufs5_ro(const struct rmtfs_ufs5_ro_ops *ops)
{
	if (!ops || !ops->read_blocks) {
		return CELL_EINVAL;
	}
	g_ext_ufs5_ops = *ops;
	g_ext_ufs5_set = true;
	return CELL_OK;
}

int
hakios_p4_cellular_register_mpss_ops(const struct mpss_hw_ops *ops)
{
	if (!ops) {
		return CELL_EINVAL;
	}
	g_ext_mpss_ops = *ops;
	g_ext_mpss_set = true;
	return CELL_OK;
}

int
hakios_p4_cellular_register_smem_ro(const uint8_t *base, uint32_t size)
{
	if (!base || size < 4096u || size > VENICE_SMEM_SIZE) {
		return CELL_EINVAL;
	}
	g_ext_smem_base = base;
	g_ext_smem_size = size;
	g_ext_smem_set = true;
	return CELL_OK;
}

void
hakios_p4_cellular_clear_hw_ops(void)
{
	g_ext_ufs5_set = false;
	cell_memset(&g_ext_ufs5_ops, 0, sizeof(g_ext_ufs5_ops));
	g_ext_mpss_set = false;
	cell_memset(&g_ext_mpss_ops, 0, sizeof(g_ext_mpss_ops));
	g_ext_smem_set = false;
	g_ext_smem_base = NULL;
	g_ext_smem_size = 0u;
	cell_memset(&g_smem_toc, 0, sizeof(g_smem_toc));
	g_ufs5_fail_op = 0u;
	g_ufs5_fail_lun = 0u;
	g_ufs5_fail_lba = 0ULL;
	g_ufs5_fail_rc = 0;
}

int
hakios_p4_cellular_get_smem_toc(struct mpss_smem_toc_info *out)
{
	if (!out) {
		return CELL_EINVAL;
	}
	cell_memcpy(out, &g_smem_toc, sizeof(*out));
	return g_smem_toc.valid ? CELL_OK : CELL_ENOENT;
}

int
hakios_p4_cellular_get_smem_p01_diag(struct mpss_smem_p01_diag *out)
{
	if (!out) {
		return CELL_EINVAL;
	}
	cell_memcpy(out, &g_smem_p01_diag, sizeof(*out));
	return g_smem_p01_diag.valid ? CELL_OK : CELL_ENOENT;
}

static bool
p4_verify_pas_and_multi_pdp(bool *pas_ok, bool *multi_ok, bool *stop_ok)
{
	static const struct cell_pas_seg k_mpss_ok[] = {
		{ VENICE_MPSS_BASE_PA, 0x0cf00000ULL },
	};
	static const struct cell_pas_seg k_mpss_oob[] = {
		{ VENICE_MPSS_END_PA - 4096ULL, 8192ULL },
	};
	static const struct cell_pas_seg k_dtb_ok[] = {
		{ VENICE_MPSS_DTB_BASE_PA, 0x2ef70ULL },
	};
	static const struct cell_pas_seg k_ipa_ok[] = {
		{ 0ULL, 33156u },
	};
	bool p_ok = (cell_pas_validate_segments(CELL_PAS_MPSS_MAIN, k_mpss_ok, 1u) == CELL_OK) &&
		    (cell_pas_validate_segments(CELL_PAS_MPSS_MAIN, k_mpss_oob, 1u) == CELL_ENOSPC) &&
		    (cell_pas_validate_segments(CELL_PAS_MPSS_DTB, k_dtb_ok, 1u) == CELL_OK) &&
		    (cell_pas_validate_segments(CELL_PAS_IPA_GSI, k_ipa_ok, 1u) == CELL_OK);

	/* Verify dual-PDN QMAP v5 mux_id=1 (pdp_ip0) + mux_id=2 (IMS) demux in pure RAM */
	uint32_t rx_data = 0u, rx_ims = 0u;
	struct pdp_ifnet d_data, d_ims;
	struct pdp_ifnet_ops ops_data = { .ctx = &rx_data, .ipa_tx = p4_dummy_ipa_tx, .ifnet_rx = p4_dummy_ifnet_rx };
	struct pdp_ifnet_ops ops_ims = { .ctx = &rx_ims, .ipa_tx = p4_dummy_ipa_tx, .ifnet_rx = p4_dummy_ifnet_rx };
	uint8_t ip4[20];
	uint8_t agg[128];
	uint32_t l1 = 0u, l2 = 0u, total = 0u;
	bool m_ok = false;

	cell_memset(ip4, 0, sizeof(ip4));
	ip4[0] = 0x45u;
	ip4[3] = 20u;
	if (pdp_ifnet_init(&d_data, &ops_data, 1u, PDP_DEFAULT_MTU, false) == CELL_OK &&
	    pdp_ifnet_init(&d_ims, &ops_ims, 2u, PDP_DEFAULT_MTU, false) == CELL_OK &&
	    pdp_ifnet_set_link(&d_data, true, true) == CELL_OK &&
	    pdp_ifnet_set_link(&d_ims, true, true) == CELL_OK &&
	    qmap_v5_encode(1u, false, false, false, ip4, 20u, agg, (uint32_t)sizeof(agg), &l1) == CELL_OK &&
	    qmap_v5_encode(2u, false, false, false, ip4, 20u, agg + l1, (uint32_t)(sizeof(agg) - l1), &l2) == CELL_OK) {
		struct pdp_ifnet *list[2] = { &d_data, &d_ims };
		if (pdp_ifnet_rx_ipa_multi(list, 2u, agg, l1 + l2, &total) == CELL_OK &&
		    total == 2u && rx_data == 1u && rx_ims == 1u) {
			m_ok = true;
		}
	}

	uint8_t gate_buf[64];
	uint32_t gate_len = 0u;
	bool s_ok = (cell_build_wds_stop_network(&g_cell_sm, gate_buf, (uint32_t)sizeof(gate_buf), &gate_len) == CELL_ESTATE) &&
		    (cell_build_nas_set_sys_sel_pref(&g_cell_sm, 0x0001u, gate_buf, (uint32_t)sizeof(gate_buf), &gate_len) == CELL_EOPNOTSUPP);

	*pas_ok = p_ok;
	*multi_ok = m_ok;
	*stop_ok = s_ok;
	return p_ok && m_ok && s_ok;
}

static bool
p4_verify_v6_contracts(bool *kabi_ok, bool *fw_ro_ok, bool *smem_ok, bool *qmi_ok)
{
	struct hkcell_kioctl_snapshot snap;
	struct hkcell_kioctl_volte vcmd;
	struct mpss_smem_toc_info toc;
	uint8_t dummy_smem[4096];
	uint8_t qbuf[64];
	uint32_t qlen = 0u;
	uint8_t svc = 0u;
	uint16_t mid = 0u;
	struct cell_sm tmp_sm;

	/* 1. kABI exact magic/version/EROFS invariant & CS-2G3G rejection. */
	cell_memset(&snap, 0, sizeof(snap));
	cell_memset(&vcmd, 0, sizeof(vcmd));
	vcmd.magic = HKCELL_KABI_MAGIC;
	vcmd.version = HKCELL_KABI_VERSION;
	vcmd.size = (uint16_t)sizeof(vcmd);
	vcmd.voice_mode = HKCELL_VOICE_CS_2G3G;
	*kabi_ok = (HKCELL_KABI_MAGIC == 0x4c454348u) &&
		   (HKCELL_KABI_VERSION == 1u) &&
		   (HAKIOS_RMTFS_EROFS == CELL_EROFS) &&
		   (hakios_p4_cellular_apply_kabi_volte(&vcmd) == HKCELL_ERR_EOPNOTSUPP);

	/* 2. modem_a strictly RO mutating traps return CELL_EROFS (zero writes). */
	*fw_ro_ok = (modem_fw_ro_write_refused(&g_modem_fw_ro) == CELL_EROFS) &&
		    (modem_fw_ro_erase_refused(&g_modem_fw_ro) == CELL_EROFS) &&
		    (modem_fw_ro_discard_refused(&g_modem_fw_ro) == CELL_EROFS) &&
		    (g_modem_fw_ro.stats.write_ops == 0ULL) &&
		    (g_modem_fw_ro.stats.erase_ops == 0ULL) &&
		    (g_modem_fw_ro.stats.discard_ops == 0ULL);

	/* 3. SMEM TOC parser rejects empty/invalid buffers honestly. */
	cell_memset(dummy_smem, 0, sizeof(dummy_smem));
	*smem_ok = (mpss_smem_parse_toc(dummy_smem, (uint32_t)sizeof(dummy_smem), &toc) == CELL_EPROTO);

	/* 4. QMI FSM starts with UIM GET_CARD_STATUS (zero fake SIM/carrier/bars). */
	cell_sm_init(&tmp_sm, 1u, 1u, 1u);
	*qmi_ok = (!tmp_sm.sim_present && !tmp_sm.nas_registered && tmp_sm.signal_bars == 0u) &&
		  (cell_sm_build_next_step(&tmp_sm, "internet", &svc, &mid, qbuf,
					   (uint32_t)sizeof(qbuf), &qlen) == CELL_OK) &&
		  (svc == QMI_SVC_UIM && mid == QMI_UIM_GET_CARD_STATUS_REQ);

	return (*kabi_ok) && (*fw_ro_ok) && (*smem_ok) && (*qmi_ok);
}

static bool
p4_verify_v5_contracts(bool *ufs5_ok, bool *mpss_ok, bool *ms_ok, bool *ipa_abi_ok)
{
	static const uint32_t k_ms_ids[MPSS_MEMSHARE_NUM_CLIENTS] = { 0u, 1u, 2u, 5u, 6u, 7u, 8u };
	uint8_t zero_sec[8];
	struct venice_ipa_link_status ist;
	bool u_ok, t_ok, m_ok, i_ok;

	cell_memset(zero_sec, 0, sizeof(zero_sec));

	/* 1. UFS5 strictly-RO opcode & mutating-op -EROFS contract (zero HW access). */
	u_ok = (rmtfs_ufs5_ro_check_opcode(RMTFS_SCSI_READ_10) == CELL_OK) &&
	       (rmtfs_ufs5_ro_check_opcode(RMTFS_SCSI_READ_16) == CELL_OK) &&
	       (rmtfs_ufs5_ro_check_opcode(RMTFS_SCSI_WRITE_10) == CELL_EROFS) &&
	       (rmtfs_ufs5_ro_check_opcode(RMTFS_SCSI_WRITE_16) == CELL_EROFS) &&
	       (rmtfs_ufs5_ro_check_opcode(RMTFS_SCSI_UNMAP) == CELL_EROFS) &&
	       (rmtfs_ufs5_ro_check_opcode(RMTFS_SCSI_SYNC_CACHE_10) == CELL_EROFS) &&
	       (rmtfs_write_backing(&g_rmtfs, RMTFS_PART_FSG, 0u, 1u, zero_sec) == CELL_EROFS) &&
	       (rmtfs_erase_backing(&g_rmtfs, RMTFS_PART_FS1, 0u, 1u) == CELL_EROFS) &&
	       (rmtfs_discard_backing(&g_rmtfs, RMTFS_PART_FS2, 0u, 1u) == CELL_EROFS) &&
	       (g_rmtfs.stats.backing_write_ops == 0ULL);

	/* 2. MPSS transport stays 100% inert when unarmed (zero SMC/MMIO/PMIC). */
	mpss_transport_init(&g_mpss_tx);
	t_ok = (!g_mpss_tx.armed) &&
	       (mpss_pas_check_supported(&g_mpss_tx) == CELL_ESTATE) &&
	       (mpss_ipcc_enable(&g_mpss_tx) == CELL_ESTATE) &&
	       (mpss_glink_msg_len(MPSS_GLINK_CMD_INTENT, 0x20000000u, 0u) > 8ULL) &&
	       (g_mpss_tx.stats.smc_calls == 0ULL) &&
	       (g_mpss_tx.stats.mmio_writes == 0ULL) &&
	       (g_mpss_tx.stats.pmic_writes == 0ULL);

	/* 3. All 7 DTS memshare client IDs present (0,1,2,5,6,7,8), unknown IDs absent. */
	m_ok = true;
	for (uint32_t i = 0u; i < MPSS_MEMSHARE_NUM_CLIENTS; i++) {
		if (!mpss_memshare_lookup(&g_mpss_tx, k_ms_ids[i])) {
			m_ok = false;
			break;
		}
	}
	if (mpss_memshare_lookup(&g_mpss_tx, 3u) != NULL ||
	    mpss_memshare_lookup(&g_mpss_tx, 4u) != NULL) {
		m_ok = false;
	}

	/* 4. venice_ipa_link ABI v1 header/status check. */
	i_ok = (hakios_venice_ipa_link_get_status(&ist) == VENICE_IPA_OK) &&
	       (ist.abi_version == VENICE_IPA_LINK_ABI_VERSION) &&
	       (VENICE_IPA_MUX_DATA_DEFAULT == 1u) &&
	       (VENICE_IPA_MUX_IMS_VOLTE == 2u);

	*ufs5_ok = u_ok;
	*mpss_ok = t_ok;
	*ms_ok = m_ok;
	*ipa_abi_ok = i_ok;
	return u_ok && t_ok && m_ok && i_ok;
}

/* Deliberately NO write callback pointer exists in struct rmtfs_ro_backing. */
static const struct rmtfs_ro_backing k_rmtfs_ro_stub = {
	.ctx = NULL,
	.read_sectors = p4_rmtfs_ro_stub_read,
	.sector_count = { 0u, 0u, 0u, 0u },
};

static int
p4_init_and_verify_gates(uint32_t val, int *flush_rc_out)
{
	int rc, flush_rc, wds_rc, cs_rc;
	uint8_t gate_buf[64];
	uint32_t gate_len = 0u;
	bool fw_ro_ok = false;

	cell_memset(&g_cell_boot, 0, sizeof(g_cell_boot));
	cell_memset(&g_modem_fw_summary, 0, sizeof(g_modem_fw_summary));
	cell_memset(&g_modem_fw_ro, 0, sizeof(g_modem_fw_ro));
	cell_memset(&g_smem_toc, 0, sizeof(g_smem_toc));
	g_cell_boot.probed = true;
	g_cell_boot.boot_arg_val = val;
	g_cell_boot.pas4_state = -1;
	g_cell_boot.smem01_state = -1;

	pd_mapper_init_venice_v4(&g_pd_reg);
	/* A mixed-version registry would misreport the Modem root domain. */
	const struct pd_domain_entry *gps[1];
	if (g_pd_reg.count != PD_MAPPER_MAX_DOMAINS ||
	    pd_mapper_lookup(&g_pd_reg, "gps/gps_service", gps, 1u) != 1u ||
	    gps[0]->instance_id != 180u) {
		g_cell_boot.last_rc = CELL_ESTATE;
		hakios_tl("VENICE-P4-CELL: registry mismatch, disabled\n");
		return CELL_ESTATE;
	}
	cell_sm_init(&g_cell_sm, 1u, 1u, 1u);

	/* ram_cow_enabled = true: 100% of writes stay in RAM overlay, zero UFS writes. */
	rc = rmtfs_init(&g_rmtfs, &k_rmtfs_ro_stub,
			g_rmtfs_probe_buf, (uint32_t)sizeof(g_rmtfs_probe_buf),
			0ULL, true);
	if (rc != CELL_OK) {
		g_cell_boot.last_rc = rc;
		hakios_tl("VENICE-P4-CELL: init failed rc=%d\n", rc);
		return rc;
	}

	/* Verify structural safety gates strictly offline (zero MMIO/UFS/SMC side effects). */
	flush_rc = rmtfs_flush_backing(&g_rmtfs);
	wds_rc = cell_build_wds_bind_mux(&g_cell_sm, gate_buf, (uint32_t)sizeof(gate_buf), &gate_len);
	cs_rc = cell_build_imsd_set_volte(&g_cell_sm, QMI_IMSD_VOICE_MODE_CS_2G3G,
					  gate_buf, (uint32_t)sizeof(gate_buf), &gate_len);

	g_cell_boot.rmtfs_ro_verified = (flush_rc == CELL_EROFS);
	g_cell_boot.ram_cow_only = g_rmtfs.ram_cow_enabled;
	g_cell_boot.wds_gate_verified = (wds_rc == CELL_ESTATE);
	g_cell_boot.cs_voice_gate_verified = (cs_rc == CELL_EOPNOTSUPP);
	g_cell_boot.pd_domain_count = g_pd_reg.count;
	(void)p4_verify_pas_and_multi_pdp(&g_cell_boot.pas_bounds_verified,
					  &g_cell_boot.multi_pdp_demux_verified,
					  &g_cell_boot.wds_stop_verified);
	(void)p4_verify_v5_contracts(&g_cell_boot.ufs5_ro_contract_verified,
				     &g_cell_boot.mpss_transport_verified,
				     &g_cell_boot.memshare_table_verified,
				     &g_cell_boot.ipa_link_abi_verified);
	(void)p4_verify_v6_contracts(&g_cell_boot.kabi_verified,
				     &fw_ro_ok,
				     &g_cell_boot.smem_toc_verified,
				     &g_cell_boot.qmi_fsm_verified);
	if (!fw_ro_ok) {
		g_cell_boot.ufs5_ro_contract_verified = false;
	}

	if (!g_cell_boot.rmtfs_ro_verified || !g_cell_boot.ram_cow_only ||
	    !g_cell_boot.wds_gate_verified || !g_cell_boot.cs_voice_gate_verified ||
	    !g_cell_boot.pas_bounds_verified || !g_cell_boot.multi_pdp_demux_verified ||
	    !g_cell_boot.wds_stop_verified || !g_cell_boot.ufs5_ro_contract_verified ||
	    !g_cell_boot.mpss_transport_verified || !g_cell_boot.memshare_table_verified ||
	    !g_cell_boot.ipa_link_abi_verified || !g_cell_boot.kabi_verified ||
	    !g_cell_boot.smem_toc_verified || !g_cell_boot.qmi_fsm_verified) {
		g_cell_boot.enabled = false;
		g_cell_boot.last_rc = CELL_ESTATE;
		hakios_tl("VENICE-P4-CELL: safety gate failed flush=%d wds=%d cs=%d pas=%u mpdp=%u stop=%u u5=%u mpss=%u ms=%u ipa=%u\n",
			flush_rc, wds_rc, cs_rc,
			g_cell_boot.pas_bounds_verified ? 1u : 0u,
			g_cell_boot.multi_pdp_demux_verified ? 1u : 0u,
			g_cell_boot.wds_stop_verified ? 1u : 0u,
			g_cell_boot.ufs5_ro_contract_verified ? 1u : 0u,
			g_cell_boot.mpss_transport_verified ? 1u : 0u,
			g_cell_boot.memshare_table_verified ? 1u : 0u,
			g_cell_boot.ipa_link_abi_verified ? 1u : 0u);
		return CELL_ESTATE;
	}
	if (flush_rc_out) {
		*flush_rc_out = flush_rc;
	}
	return CELL_OK;
}

static int
p4_run_ufs5_ro_scan(const struct rmtfs_ufs5_ro_ops *use_ufs5_ops,
		    bool *ufs5_ready_out, int *fw_init_rc_out, int *fw_probe_rc_out)
{
	static const uint8_t k_scan_luns[6] = { 0u, 1u, 2u, 3u, 4u, 5u };
	struct rmtfs_ro_backing ro_live;
	uint32_t mask = 0u;
	int lrc = CELL_ENOENT;
	int fw_init_rc = 0;
	int fw_probe_rc = 0;
	bool ready;

	g_ufs5_fail_op = 0u;
	g_ufs5_fail_lun = 0u;
	g_ufs5_fail_lba = 0ULL;
	g_ufs5_fail_rc = 0;
	g_cell_boot.efs_parts_found_mask = 0u;
	g_cell_boot.live_gpt_efs_found = false;
	g_cell_boot.modem_a_found = false;
	g_cell_boot.modem_fw_fs_type = 0u;
	g_cell_boot.modem_mdt_ok = false;
	g_cell_boot.modem_dtb_mdt_ok = false;
	g_cell_boot.ipa_fws_mdt_ok = false;
	cell_memset(&g_modem_fw_summary, 0, sizeof(g_modem_fw_summary));
	cell_memset(&g_modem_fw_ro, 0, sizeof(g_modem_fw_ro));

	ready = (use_ufs5_ops != NULL) &&
		(!use_ufs5_ops->is_ready || use_ufs5_ops->is_ready(use_ufs5_ops->ctx));
	g_cell_boot.ufs5_ready_live = ready;
	if (ufs5_ready_out) {
		*ufs5_ready_out = ready;
	}
	if (!ready) {
		lrc = (use_ufs5_ops == NULL) ? CELL_ENOENT : CELL_ESTATE;
		goto out;
	}

	lrc = rmtfs_ufs5_ro_init(&g_ufs5_ro, use_ufs5_ops);
	if (lrc == CELL_OK) {
		lrc = rmtfs_ufs5_ro_scan_gpt(&g_ufs5_ro, k_scan_luns, 6u,
					     g_ufs5_gpt_work, (uint32_t)sizeof(g_ufs5_gpt_work));
	}
	if (lrc == CELL_OK) {
		for (uint32_t p = 0u; p < RMTFS_MAX_PARTITIONS; p++) {
			if (g_ufs5_ro.parts[p].found) {
				mask |= (1u << p);
			}
		}
		g_cell_boot.efs_parts_found_mask = mask;
		g_cell_boot.live_gpt_efs_found = (mask != 0u);
		if (mask != 0u && rmtfs_ufs5_ro_to_backing(&g_ufs5_ro, &ro_live) == CELL_OK) {
			(void)rmtfs_init(&g_rmtfs, &ro_live,
					 g_rmtfs_probe_buf, (uint32_t)sizeof(g_rmtfs_probe_buf),
					 0ULL, true);
		}
		if (g_ufs5_ro.modem_a.found) {
			g_cell_boot.modem_a_found = true;
			fw_init_rc = modem_fw_ro_init(&g_modem_fw_ro, &g_ufs5_ro, &g_ufs5_ro.modem_a);
			if (fw_init_rc == CELL_OK) {
				g_cell_boot.modem_fw_fs_type = (uint32_t)g_modem_fw_ro.fs_type;
				fw_probe_rc = modem_fw_ro_probe_all(&g_modem_fw_ro, g_modem_fw_mdt_buf,
								    (uint32_t)sizeof(g_modem_fw_mdt_buf),
								    &g_modem_fw_summary);
				g_cell_boot.modem_mdt_ok = g_modem_fw_summary.modem_mdt_ok;
				g_cell_boot.modem_dtb_mdt_ok = g_modem_fw_summary.modem_dtb_mdt_ok;
				g_cell_boot.ipa_fws_mdt_ok = g_modem_fw_summary.ipa_fws_mdt_ok;
			}
		}
	}

out:
	g_cell_boot.ufs5_scan_rc = lrc;
	g_cell_boot.modem_fw_init_rc = fw_init_rc;
	g_cell_boot.modem_fw_probe_rc = fw_probe_rc;
	if (fw_init_rc_out) {
		*fw_init_rc_out = fw_init_rc;
	}
	if (fw_probe_rc_out) {
		*fw_probe_rc_out = fw_probe_rc;
	}
	return lrc;
}

int
hakios_p4_cellular_probe_start(void)
{
	uint32_t val = 0u;
	int present = PE_parse_boot_argn("cellular", &val, (int)sizeof(val));
	int flush_rc = 0;

	if (present == 0 || val == 0u) {
		/* Default boot: 100% inert (zero MMIO, zero SMC, zero UFS, zero logs). */
		cell_memset(&g_cell_boot, 0, sizeof(g_cell_boot));
		g_cell_boot.probed = true;
		g_cell_boot.boot_arg_val = 0u;
		g_cell_boot.enabled = false;
		g_cell_boot.last_rc = CELL_OK;
		g_cell_boot.pas4_state = -1;
		g_cell_boot.smem01_state = -1;
		mpss_transport_init(&g_mpss_tx);
		return CELL_OK;
	}

	if (p4_init_and_verify_gates(val, &flush_rc) != CELL_OK) {
		return g_cell_boot.last_rc;
	}

	/* cellular=2: opt-in live-transport probe.
	 * On live boot, bsd_init() runs BEFORE bsdinit_task() calls ufs5_xnu_init();
	 * defer honestly until hakios_p4_conn_post_ufs5_probe() runs post-UFS5. */
	if (val >= 2u) {
		const struct rmtfs_ufs5_ro_ops *use_ufs5_ops = NULL;
		bool ufs5_ready = false;

		if (g_ext_ufs5_set) {
			use_ufs5_ops = &g_ext_ufs5_ops;
#ifdef HAKIOS_P4_HAS_UFS5_RO_EXPORT
		} else {
			use_ufs5_ops = &k_builtin_ufs5_ro_ops;
			g_cell_boot.ufs5_builtin_ro_bound = true;
#endif
		}

		if (use_ufs5_ops != NULL && g_ext_ufs5_set) {
			(void)p4_run_ufs5_ro_scan(use_ufs5_ops, &ufs5_ready, NULL, NULL);
		} else if (use_ufs5_ops != NULL) {
			ufs5_ready = (!use_ufs5_ops->is_ready || use_ufs5_ops->is_ready(use_ufs5_ops->ctx));
			g_cell_boot.ufs5_ready_live = ufs5_ready;
			if (ufs5_ready) {
				(void)p4_run_ufs5_ro_scan(use_ufs5_ops, &ufs5_ready, NULL, NULL);
			}
		}

		if (!g_ext_mpss_set) {
			g_cell_boot.enabled = false;
			g_cell_boot.live_hw_bound = false;
			g_cell_boot.last_rc = CELL_ENOENT;
			if (use_ufs5_ops != NULL && !ufs5_ready) {
				hakios_tl("VENICE-P4-CELL: cellular=%u early_defer ufs5=0 (post_ufs5_probe pending)\n", val);
			} else {
				hakios_tl("VENICE-P4-CELL: cellular=%u live_hw_bound=0 ufs5=%u mpss=0 efs=%#x modema=%u fail-closed rc=%d\n",
					val, (use_ufs5_ops != NULL) ? 1u : 0u,
					g_cell_boot.efs_parts_found_mask,
					g_cell_boot.modem_a_found ? 1u : 0u, CELL_ENOENT);
			}
			return CELL_ENOENT;
		}
		if (use_ufs5_ops == NULL) {
			g_cell_boot.enabled = false;
			g_cell_boot.live_hw_bound = false;
			g_cell_boot.last_rc = CELL_ENOENT;
			hakios_tl("VENICE-P4-CELL: cellular=%u live_hw_bound=0 ufs5=0 mpss=1 efs=%#x modema=%u fail-closed rc=%d\n",
				val, g_cell_boot.efs_parts_found_mask,
				g_cell_boot.modem_a_found ? 1u : 0u, CELL_ENOENT);
			return CELL_ENOENT;
		}
		g_cell_boot.live_hw_bound = true;

		/* Arm MPSS transport ops (ZERO PMIC mutations, NO unverified PAS_AUTH_AND_RESET). */
		(void)mpss_transport_attach_ops(&g_mpss_tx, &g_ext_mpss_ops, true);
		if (mpss_pas_check_supported(&g_mpss_tx) == CELL_OK) {
			g_cell_boot.live_pas_supported = true;
			g_cell_boot.pas4_state = 1;
		} else {
			g_cell_boot.pas4_state = (g_mpss_tx.last_smc_rc == 0) ? 0 : -1;
		}
		g_cell_boot.pas4_smc_rc = g_mpss_tx.last_smc_rc;
		if (mpss_ipcc_enable(&g_mpss_tx) == CELL_OK &&
		    mpss_smp2p_init_local(&g_mpss_tx) == CELL_OK) {
			g_cell_boot.live_ipcc_smp2p_ready = true;
		}
		if (!g_cell_boot.live_gpt_efs_found || !g_cell_boot.live_pas_supported ||
		    !g_cell_boot.live_ipcc_smp2p_ready) {
			mpss_transport_quiesce(&g_mpss_tx);
			g_cell_boot.enabled = false;
			g_cell_boot.last_rc = CELL_ESTATE;
			hakios_tl("VENICE-P4-CELL: cellular=%u live_probe incomplete efs_mask=%#x pas=%u ipc=%u modema=%u\n",
				val, g_cell_boot.efs_parts_found_mask,
				g_cell_boot.live_pas_supported ? 1u : 0u,
				g_cell_boot.live_ipcc_smp2p_ready ? 1u : 0u,
				g_cell_boot.modem_a_found ? 1u : 0u);
			return CELL_ESTATE;
		}
	}

	g_cell_boot.enabled = true;
	g_cell_boot.last_rc = CELL_OK;
	if (g_cell_boot.live_hw_bound) {
		g_cell_boot.kbridge_provider_bound =
			(hakios_cellular_kbridge_bind_provider(&k_p4_kbridge_provider) == 0);
	}
	hakios_tl("VENICE-P4-CELL: enabled=1 ro_ufs=1 rmtfs_cow=ram flush_rc=%d pd=%u wds_gate=1 cs_gate=1 mss_pd=180 pas=1 mpdp=1 u5ro=1 ms=7 mode=%u kb=%u\n",
		flush_rc, g_cell_boot.pd_domain_count, val,
		g_cell_boot.kbridge_provider_bound ? 1u : 0u);
	return CELL_OK;
}

int
hakios_p4_conn_post_ufs5_probe(void)
{
	uint32_t val = 0u;
	int present = PE_parse_boot_argn("cellular", &val, (int)sizeof(val));
	const struct rmtfs_ufs5_ro_ops *use_ufs5_ops = NULL;
	const struct mpss_hw_ops *use_mpss_ops = NULL;
	bool ufs5_ready = false;
	int lrc = CELL_ENOENT;
	int fw_init_rc = 0;
	int fw_probe_rc = 0;
	int pas4 = -1;
	int smem01 = -1;
	int smem_rc = CELL_ENOENT;
	int rc;

	/* Strictly inert for default boot, cellular=0, and cellular=1. */
	if (present == 0 || val < 2u) {
		return CELL_OK;
	}

	/* Idempotent if already bound cleanly. */
	if (g_cell_boot.enabled && g_cell_boot.live_hw_bound) {
		return CELL_OK;
	}

	/* Ensure offline safety gates ran even if caller invoked post_ufs5 directly. */
	if (!g_cell_boot.probed || !g_cell_boot.rmtfs_ro_verified) {
		int grc = p4_init_and_verify_gates(val, NULL);
		if (grc != CELL_OK) {
			return grc;
		}
	}
	g_cell_boot.post_ufs5_probed = true;
	g_cell_boot.boot_arg_val = val;
	g_cell_boot.live_hw_bound = false;
	g_cell_boot.live_pas_supported = false;
	g_cell_boot.pas4_state = -1;
	g_cell_boot.smem01_state = -1;
	g_cell_boot.smem_items_mask = 0u;
	g_cell_boot.smem_part01_offset = 0u;
	g_cell_boot.smem_part01_size = 0u;
	g_cell_boot.smem_part01_items = 0u;
	g_cell_boot.ipcc_ro_ok = false;
	g_cell_boot.ipcc_ver = 0u;
	g_cell_boot.kbridge_provider_bound = false;
	g_cell_boot.smem_p01_diag_valid = false;
	cell_memset(&g_smem_toc, 0, sizeof(g_smem_toc));
	cell_memset(&g_smem_p01_diag, 0, sizeof(g_smem_p01_diag));
	g_fw_dir_root[0] = '\0';
	g_fw_dir_img[0] = '\0';

	/* 1. Strictly RO UFS5 LUN 0..5 GPT + EFS + modem_a probe. */
	if (g_ext_ufs5_set) {
		use_ufs5_ops = &g_ext_ufs5_ops;
#ifdef HAKIOS_P4_HAS_UFS5_RO_EXPORT
	} else {
		use_ufs5_ops = &k_builtin_ufs5_ro_ops;
		g_cell_boot.ufs5_builtin_ro_bound = true;
#endif
	}
	lrc = p4_run_ufs5_ro_scan(use_ufs5_ops, &ufs5_ready, &fw_init_rc, &fw_probe_rc);

	/* 2. Strictly RO MPSS checks (ZERO PMIC, ZERO PAS_AUTH_AND_RESET,
	 *    ZERO IPCC writes, ZERO SMEM writes). */
	if (g_ext_mpss_set) {
		use_mpss_ops = &g_ext_mpss_ops;
		g_cell_boot.mpss_builtin_ro_bound = false;
#ifdef HAKIOS_P4_HAS_MPSS_RO_BUILTIN
	} else {
		use_mpss_ops = &k_builtin_mpss_ro_ops;
		g_cell_boot.mpss_builtin_ro_bound = true;
#endif
	}

	if (use_mpss_ops != NULL) {
		mpss_transport_init(&g_mpss_tx);
		(void)mpss_transport_attach_ops(&g_mpss_tx, use_mpss_ops, true);
		if (mpss_pas_check_supported(&g_mpss_tx) == CELL_OK) {
			pas4 = 1;
			g_cell_boot.live_pas_supported = true;
		} else if (g_mpss_tx.last_smc_rc == 0) {
			pas4 = 0;
		} else {
			pas4 = -1;
		}
		g_cell_boot.pas4_smc_rc = g_mpss_tx.last_smc_rc;

		/* Always-clocked IPCC_REG_VER (0x01106008) read-only check (r1367 ipcc_ver=0x1). */
		if (use_mpss_ops->mmio_read32 != NULL) {
			uint32_t ver = 0u;
			if (use_mpss_ops->mmio_read32(use_mpss_ops->ctx,
						      VENICE_IPCC_MPROC_PA + 0x08ULL, &ver) == CELL_OK) {
				g_cell_boot.ipcc_ro_ok = true;
				g_cell_boot.ipcc_ver = ver;
			}
		}
	}
	g_cell_boot.pas4_state = pas4;

	/* 3. Strictly RO SMEM TOC (0x82700000, 4 MiB) + partition 0-1 inspection. */
	if (g_ext_smem_set) {
		smem_rc = mpss_smem_parse_toc(g_ext_smem_base, g_ext_smem_size, &g_smem_toc);
		if (smem_rc == CELL_OK && g_smem_toc.valid && g_smem_toc.part_01_found) {
			(void)mpss_smem_inspect_p01_diag(g_ext_smem_base, g_ext_smem_size,
							 &g_smem_toc, &g_smem_p01_diag);
		}
#ifdef HAKIOS_P4_HAS_MPSS_RO_BUILTIN
	} else {
		smem_rc = p4_builtin_smem_inspect_ro(&g_smem_toc, &g_smem_p01_diag);
#endif
	}
	g_cell_boot.smem_parse_rc = smem_rc;
	if (smem_rc == CELL_OK && g_smem_toc.valid) {
		smem01 = g_smem_toc.part_01_found ? 1 : 0;
		g_cell_boot.smem_items_mask = g_smem_toc.items_mask;
		g_cell_boot.smem_part01_offset = g_smem_toc.part_01_offset;
		g_cell_boot.smem_part01_size = g_smem_toc.part_01_size;
		g_cell_boot.smem_part01_items = g_smem_toc.part_01_item_count;
		g_cell_boot.smem_p01_diag_valid = g_smem_p01_diag.valid;
	} else {
		smem01 = -1;
	}
	g_cell_boot.smem01_state = smem01;

	/* Record live_hw_bound honestly: require real UFS5 EFS + modem_a + PAS4 + SMEM 0-1. */
	if (ufs5_ready && g_cell_boot.live_gpt_efs_found && g_cell_boot.modem_a_found &&
	    pas4 == 1 && smem01 == 1) {
		g_cell_boot.live_hw_bound = true;
		g_cell_boot.enabled = true;
		g_cell_boot.kbridge_provider_bound =
			(hakios_cellular_kbridge_bind_provider(&k_p4_kbridge_provider) == 0);
		rc = CELL_OK;
	} else {
		hakios_cellular_kbridge_unbind_provider();
		mpss_transport_quiesce(&g_mpss_tx);
		g_cell_boot.live_hw_bound = false;
		g_cell_boot.enabled = false;
		g_cell_boot.kbridge_provider_bound = false;
		if (!ufs5_ready) {
			rc = CELL_ESTATE;
		} else if (lrc != CELL_OK) {
			rc = lrc;
		} else if (!g_cell_boot.live_gpt_efs_found || !g_cell_boot.modem_a_found) {
			rc = CELL_ENOENT;
		} else {
			rc = CELL_ESTATE;
		}
	}
	g_cell_boot.last_rc = rc;

	hakios_tl("VENICE-P4-CELL-LIVE: ufs5=%u efs_mask=%#x modema=%u fs=%u mdt=(m=%u,dtb=%u,ipa=%u) pas4=%d smem01=%d live_hw_bound=%u rc=%d\n",
		ufs5_ready ? 1u : 0u,
		g_cell_boot.efs_parts_found_mask,
		g_cell_boot.modem_a_found ? 1u : 0u,
		g_cell_boot.modem_fw_fs_type,
		g_cell_boot.modem_mdt_ok ? 1u : 0u,
		g_cell_boot.modem_dtb_mdt_ok ? 1u : 0u,
		g_cell_boot.ipa_fws_mdt_ok ? 1u : 0u,
		pas4, smem01,
		g_cell_boot.live_hw_bound ? 1u : 0u, rc);

	if (g_smem_p01_diag.valid || g_cell_boot.kbridge_provider_bound) {
		hakios_tl("VENICE-P4-CELL-SMEM: kb=%u n=%u i0=%u:%u i1=%u:%u i2=%u:%u i3=%u:%u gd=%u w=%x,%x,%x,%x\n",
			g_cell_boot.kbridge_provider_bound ? 1u : 0u,
			g_smem_p01_diag.item_count,
			g_smem_p01_diag.recorded > 0u ? g_smem_p01_diag.items[0].item_id : 0u,
			g_smem_p01_diag.recorded > 0u ? g_smem_p01_diag.items[0].size : 0u,
			g_smem_p01_diag.recorded > 1u ? g_smem_p01_diag.items[1].item_id : 0u,
			g_smem_p01_diag.recorded > 1u ? g_smem_p01_diag.items[1].size : 0u,
			g_smem_p01_diag.recorded > 2u ? g_smem_p01_diag.items[2].item_id : 0u,
			g_smem_p01_diag.recorded > 2u ? g_smem_p01_diag.items[2].size : 0u,
			g_smem_p01_diag.recorded > 3u ? g_smem_p01_diag.items[3].item_id : 0u,
			g_smem_p01_diag.recorded > 3u ? g_smem_p01_diag.items[3].size : 0u,
			g_smem_p01_diag.glink_desc_valid ? 1u : 0u,
			g_smem_p01_diag.glink_desc_words[0],
			g_smem_p01_diag.glink_desc_words[1],
			g_smem_p01_diag.glink_desc_words[2],
			g_smem_p01_diag.glink_desc_words[3]);
	}

	if (g_modem_fw_ro.initialized &&
	    (!g_cell_boot.modem_mdt_ok || !g_cell_boot.modem_dtb_mdt_ok)) {
		uint32_t nr = 0u, ni = 0u;
		(void)modem_fw_ro_list_dir(&g_modem_fw_ro, "", g_fw_dir_root,
					   (uint32_t)sizeof(g_fw_dir_root), &nr);
		(void)modem_fw_ro_list_dir(&g_modem_fw_ro, "image", g_fw_dir_img,
					   (uint32_t)sizeof(g_fw_dir_img), &ni);
		hakios_tl("VENICE-P4-CELL-FW: r(%u)=%s\n", nr, g_fw_dir_root);
		hakios_tl("VENICE-P4-CELL-FW: img(%u)=%s\n", ni, g_fw_dir_img);
	}

	if (rc != CELL_OK || lrc != CELL_OK || fw_init_rc != CELL_OK ||
	    fw_probe_rc != CELL_OK || !g_cell_boot.modem_mdt_ok ||
	    !g_cell_boot.modem_dtb_mdt_ok || !g_cell_boot.ipa_fws_mdt_ok ||
	    g_cell_boot.smem_items_mask != 0x7u) {
		hakios_tl("VENICE-P4-CELL-DIAG: lrc=%d scan=(%llu/%llu/%llu) bnd=%llu amb=%llu fail=(%u,%u,%llu,%d) fw=(%d,%d,%llu)\n",
			lrc,
			(unsigned long long)g_ufs5_ro.stats.gpt_luns_scanned,
			(unsigned long long)g_ufs5_ro.stats.gpt_valid_luns,
			(unsigned long long)g_ufs5_ro.stats.gpt_rejected_luns,
			(unsigned long long)g_ufs5_ro.stats.bounds_rejected,
			(unsigned long long)g_ufs5_ro.stats.ambiguous_rejected,
			g_ufs5_fail_op, (unsigned int)g_ufs5_fail_lun,
			(unsigned long long)g_ufs5_fail_lba, g_ufs5_fail_rc,
			fw_init_rc, fw_probe_rc,
			(unsigned long long)g_modem_fw_ro.stats.mdt_rejected);
		hakios_tl("VENICE-P4-CELL-DIAG2: pas=(%d,%#llx) ipcc=(%u,%#x) smem=(%d,%u,%#x/%#x,%u,%#x)\n",
			g_cell_boot.pas4_smc_rc,
			(unsigned long long)g_mpss_tx.last_smc_answer,
			g_cell_boot.ipcc_ro_ok ? 1u : 0u, g_cell_boot.ipcc_ver,
			smem_rc, g_smem_toc.num_entries,
			g_cell_boot.smem_part01_offset, g_cell_boot.smem_part01_size,
			g_cell_boot.smem_part01_items, g_cell_boot.smem_items_mask);
	}
	return rc;
}

void
hakios_p4_cellular_quiesce(void)
{
	if (!g_cell_boot.enabled && !g_mpss_tx.armed) {
		g_cell_boot.quiesced = true;
		return;
	}
	/* Strictly RAM-only quiesce: never flush RMTFS CoW slots to backing storage. */
	hakios_cellular_kbridge_unbind_provider();
	g_cell_boot.kbridge_provider_bound = false;
	hakios_venice_ipa_link_unregister();
	mpss_transport_quiesce(&g_mpss_tx);
	g_cell_sm.state = CELL_ST_IDLE;
	g_cell_sm.wds_up = false;
	g_cell_sm.nas_registered = false;
	cell_memset(g_rmtfs.handles, 0, sizeof(g_rmtfs.handles));
	cell_memset(g_rmtfs_probe_buf, 0, sizeof(g_rmtfs_probe_buf));
	g_cell_boot.enabled = false;
	g_cell_boot.quiesced = true;
	hakios_tl("VENICE-P4-CELL: quiesced=1 ro_ufs=1\n");
}

void
hakios_p4_cellular_get_boot_state(struct hakios_p4_cellular_boot_state *out)
{
	if (out == NULL) {
		return;
	}
	cell_memcpy(out, &g_cell_boot, sizeof(*out));
}

struct rmtfs_server *
hakios_p4_cellular_get_rmtfs(void)
{
	return g_cell_boot.enabled ? &g_rmtfs : NULL;
}

struct rmtfs_ufs5_ro *
hakios_p4_cellular_get_ufs5_ro(void)
{
	return (g_cell_boot.enabled && g_ufs5_ro.initialized) ? &g_ufs5_ro : NULL;
}

struct modem_fw_ro *
hakios_p4_cellular_get_modem_fw_ro(void)
{
	return (g_cell_boot.enabled && g_modem_fw_ro.initialized) ? &g_modem_fw_ro : NULL;
}

int
hakios_p4_cellular_get_modem_fw_probe(struct modem_fw_probe_summary *out)
{
	if (!out) {
		return CELL_EINVAL;
	}
	cell_memcpy(out, &g_modem_fw_summary, sizeof(*out));
	return g_modem_fw_summary.modem_a_found ? CELL_OK : CELL_ENOENT;
}

struct cell_sm *
hakios_p4_cellular_get_sm(void)
{
	return g_cell_boot.enabled ? &g_cell_sm : NULL;
}

struct mpss_transport *
hakios_p4_cellular_get_mpss_transport(void)
{
	return g_cell_boot.enabled ? &g_mpss_tx : NULL;
}

int
hakios_p4_cellular_boot_mpss(uint64_t mdt_pa, uint32_t mdt_size,
			     const struct cell_pas_seg *main_segs,
			     uint32_t main_count,
			     const struct cell_pas_seg *dtb_segs,
			     uint32_t dtb_count)
{
	if (!g_cell_boot.enabled || !g_cell_boot.live_hw_bound || !g_mpss_tx.armed) {
		return CELL_ESTATE;
	}
	return mpss_pas_boot_verified(&g_mpss_tx, mdt_pa, mdt_size,
				      main_segs, main_count, dtb_segs, dtb_count);
}

static void
p4_copy_cstr(char *dst, uint32_t cap, const char *src)
{
	size_t n = cell_strnlen(src, (size_t)(cap - 1u));
	cell_memcpy(dst, src, n);
	dst[n] = '\0';
}

int
hakios_p4_cellular_get_kabi_snapshot(struct hkcell_kioctl_snapshot *out)
{
	if (!out) {
		return HKCELL_ERR_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	out->magic = HKCELL_KABI_MAGIC;
	out->version = HKCELL_KABI_VERSION;
	out->size = (uint16_t)sizeof(*out);
	/* HARD INVARIANTS ALWAYS ENFORCED */
	out->rmtfs_ro_ufs = 1u;
	out->rmtfs_flush_rc = HAKIOS_RMTFS_EROFS;
	out->rsrp_dbm = -140;
	out->data_mux_id = VENICE_IPA_MUX_DATA_DEFAULT;
	p4_copy_cstr(out->pdp_ifname, (uint32_t)sizeof(out->pdp_ifname), "pdp_ip0");

	if (!g_cell_boot.enabled) {
		/* Fail closed honestly: zero fake SIM / carrier / signal. */
		return HKCELL_ERR_ENODEV;
	}
	out->sim_present = g_cell_sm.sim_present ? 1u : 0u;
	out->pin_locked = g_cell_sm.pin_locked ? 1u : 0u;
	out->airplane_mode = g_cell_sm.airplane_mode ? 1u : 0u;
	out->cellular_data_enabled = g_cell_sm.data_enabled ? 1u : 0u;
	out->registered = g_cell_sm.nas_registered ? 1u : 0u;
	out->roaming = g_cell_sm.roaming ? 1u : 0u;
	out->pdp_up = g_cell_sm.wds_up ? 1u : 0u;
	if (g_cell_sm.nas_registered && g_cell_sm.sim_present &&
	    !g_cell_sm.pin_locked && !g_cell_sm.airplane_mode &&
	    g_cell_sm.mcc >= 100u && g_cell_sm.mcc <= 999u && g_cell_sm.mnc <= 999u) {
		out->registered = 1u;
		out->roaming = g_cell_sm.roaming ? 1u : 0u;
		out->pdp_up = (g_cell_sm.wds_up && g_cell_sm.data_enabled) ? 1u : 0u;
		out->rat_tech = (g_cell_sm.rat == CELL_RAT_NR5G)     ? HKCELL_RAT_TECH_NR_SA :
				(g_cell_sm.rat == CELL_RAT_NR5G_NSA) ? HKCELL_RAT_TECH_NR_NSA :
				(g_cell_sm.rat == CELL_RAT_LTE)      ? HKCELL_RAT_TECH_LTE :
								       HKCELL_RAT_TECH_NONE;
		out->signal_bars = (g_cell_sm.signal_bars <= 4u) ? g_cell_sm.signal_bars : 4u;
		out->rsrp_dbm = (g_cell_sm.rsrp_dbm >= -160 && g_cell_sm.rsrp_dbm <= -20)
				? g_cell_sm.rsrp_dbm : -140;
		out->rsrq_db = g_cell_sm.rsrq_db;
		out->snr_tenth_db = g_cell_sm.snr_tenth_db;
		out->mcc = g_cell_sm.mcc;
		out->mnc = g_cell_sm.mnc;
		out->mnc_digits = (g_cell_sm.mnc_digits == 3u || g_cell_sm.mnc >= 100u) ? 3u :
				  (g_cell_sm.mnc_digits == 2u ? 2u : 0u);
		out->tac = g_cell_sm.tac;
		out->cell_id = g_cell_sm.cell_id;
		p4_copy_cstr(out->carrier_name, (uint32_t)sizeof(out->carrier_name),
			     g_cell_sm.carrier_name);
		p4_copy_cstr(out->iso_country_code, (uint32_t)sizeof(out->iso_country_code),
			     g_cell_sm.iso_country_code);
	} else {
		p4_copy_cstr(out->carrier_name, (uint32_t)sizeof(out->carrier_name),
			     g_cell_sm.airplane_mode ? "Airplane Mode" : "No Service");
	}
	if (g_cell_sm.sim_present) {
		p4_copy_cstr(out->iccid, (uint32_t)sizeof(out->iccid), g_cell_sm.iccid);
		p4_copy_cstr(out->imsi, (uint32_t)sizeof(out->imsi), g_cell_sm.imsi);
	}
	out->data_mux_id = g_cell_sm.mux_id ? g_cell_sm.mux_id : VENICE_IPA_MUX_DATA_DEFAULT;
	return 0;
}

int
hakios_p4_cellular_get_kabi_ims_pdn(struct hkcell_kioctl_ims_pdn *out)
{
	if (!out) {
		return HKCELL_ERR_EINVAL;
	}
	cell_memset(out, 0, sizeof(*out));
	out->magic = HKCELL_KABI_MAGIC;
	out->version = HKCELL_KABI_VERSION;
	out->size = (uint16_t)sizeof(*out);
	out->ims_mux_id = HKIMS_DEFAULT_MUX_ID;
	out->local_port = HKIMS_DEFAULT_SIP_PORT;
	out->pcscf_port = HKIMS_DEFAULT_SIP_PORT;
	p4_copy_cstr(out->ims_ifname, (uint32_t)sizeof(out->ims_ifname), HKIMS_DEFAULT_IFNAME);
	if (!g_cell_boot.enabled) {
		return HKCELL_ERR_ENODEV;
	}
	out->ims_pdp_up = g_cell_sm.ims_wds_up ? 1u : 0u;
	out->ims_mux_id = g_cell_sm.ims_mux_id ? g_cell_sm.ims_mux_id : HKIMS_DEFAULT_MUX_ID;
	if (g_cell_sm.ims_ip.has_v6) {
		out->local_is_v6 = 1u;
		cell_memcpy(out->local_ip, g_cell_sm.ims_ip.v6_addr, 16u);
	} else if (g_cell_sm.ims_ip.has_v4) {
		out->local_is_v6 = 0u;
		cell_wr_le32(out->local_ip, g_cell_sm.ims_ip.v4_addr);
	}
	if (g_cell_sm.ims_ip.has_pcscf_v4) {
		out->has_pcscf_v4 = 1u;
		out->pcscf_v4 = g_cell_sm.ims_ip.pcscf_v4;
	}
	if (g_cell_sm.ims_ip.has_pcscf_v6) {
		out->has_pcscf_v6 = 1u;
		cell_memcpy(out->pcscf_v6, g_cell_sm.ims_ip.pcscf_v6, 16u);
	}
	return 0;
}

int
hakios_p4_cellular_apply_kabi_ctrl(const struct hkcell_kioctl_ctrl *cmd)
{
	if (!cmd || cmd->magic != HKCELL_KABI_MAGIC ||
	    cmd->version != HKCELL_KABI_VERSION ||
	    cmd->size != (uint16_t)sizeof(*cmd) ||
	    cmd->value > 1u) {
		return HKCELL_ERR_EINVAL;
	}
	if (!g_cell_boot.enabled) {
		return HKCELL_ERR_ENODEV;
	}
	if (cmd->cmd == HKCELL_CTRL_SET_DATA_ENABLED) {
		g_cell_sm.data_enabled = (cmd->value != 0u);
		return 0;
	}
	if (cmd->cmd == HKCELL_CTRL_SET_AIRPLANE_MODE) {
		g_cell_sm.airplane_mode = (cmd->value != 0u);
		if (g_cell_sm.airplane_mode) {
			g_cell_sm.nas_registered = false;
			g_cell_sm.signal_bars = 0u;
			g_cell_sm.rsrp_dbm = -140;
			g_cell_sm.wds_up = false;
			g_cell_sm.ims_wds_up = false;
			g_cell_sm.state = CELL_ST_AIRPLANE;
		}
		return 0;
	}
	return HKCELL_ERR_EINVAL;
}

int
hakios_p4_cellular_apply_kabi_volte(const struct hkcell_kioctl_volte *cmd)
{
	if (!cmd || cmd->magic != HKCELL_KABI_MAGIC ||
	    cmd->version != HKCELL_KABI_VERSION ||
	    cmd->size != (uint16_t)sizeof(*cmd)) {
		return HKCELL_ERR_EINVAL;
	}
	/* Retired 2G/3G CS voice unconditionally rejected even when cellular disabled. */
	if (cmd->voice_mode == HKCELL_VOICE_CS_2G3G) {
		g_cell_sm.cs_voice_rejected++;
		return HKCELL_ERR_EOPNOTSUPP;
	}
	if (cmd->voice_mode != HKCELL_VOICE_NONE &&
	    cmd->voice_mode != HKCELL_VOICE_VOLTE_IMSD) {
		return HKCELL_ERR_EINVAL;
	}
	if (!g_cell_boot.enabled) {
		return HKCELL_ERR_ENODEV;
	}
	g_cell_sm.volte_enabled = (cmd->voice_mode == HKCELL_VOICE_VOLTE_IMSD);
	g_cell_sm.adsp_voice_stream_id = g_cell_sm.volte_enabled ? cmd->adsp_voice_stream_id : 0u;
	return 0;
}

int
hakios_p4_typec_nfc_probe_start(void)
{
	uint32_t val = 0u;
	int present = PE_parse_boot_argn("typec_nfc", &val, (int)sizeof(val));

	cell_memset(&g_typec_boot, 0, sizeof(g_typec_boot));
	g_typec_boot.probed = true;
	g_typec_boot.boot_arg_val = (present != 0) ? val : 0u;
	g_typec_boot.usb_cons_locked = true; /* fail-safe default */

	if (present == 0 || val == 0u) {
		g_typec_boot.enabled = false;
		g_typec_boot.last_rc = TYPEC_OK;
		return TYPEC_OK;
	}

	/* Hard Device lock by default: unlock ONLY if usb_cons=0 explicitly,
	 * usb_net is absent/0, AND typec_host_unlock=1 explicitly. */
	uint32_t usb_cons = 1u;
	uint32_t usb_net = 0u;
	uint32_t host_unlock = 0u;
	int has_usb_cons = PE_parse_boot_argn("usb_cons", &usb_cons, (int)sizeof(usb_cons));
	int has_usb_net = PE_parse_boot_argn("usb_net", &usb_net, (int)sizeof(usb_net));
	int has_unlock = PE_parse_boot_argn("typec_host_unlock", &host_unlock, (int)sizeof(host_unlock));

	bool usb_cons_locked = true;
	if (has_usb_cons != 0 && usb_cons == 0u &&
	    (has_usb_net == 0 || usb_net == 0u) &&
	    has_unlock != 0 && host_unlock == 1u) {
		usb_cons_locked = false;
	}

	hakios_typec_nfc_init(usb_cons_locked);
	if (has_usb_net != 0 && usb_net != 0u) {
		hakios_typec_set_usb_net_active(true);
	}

	struct typec_role_ctx tc;
	struct st21nfc_ctx nfc;
	struct hakios_typec_iokit_desc iok;
	hakios_typec_get_state(&tc);
	hakios_nfc_get_state(&nfc);

	g_typec_boot.usb_cons_locked = tc.usb_cons_locked;
	g_typec_boot.device_role_verified = (tc.data_role == TYPEC_ROLE_DEVICE);
	g_typec_boot.vbus_source_off_verified = !tc.last_plan.vbus_source_enable;
	g_typec_boot.nfc_state = (uint32_t)nfc.state;
	g_typec_boot.usb_net_lock_verified = (has_usb_net == 0 || usb_net == 0u) ? true :
		(tc.usb_cons_locked && !hakios_typec_is_host_allowed());
	g_typec_boot.iokit_match_verified =
		(hakios_typec_get_iokit_usb_match(true, &iok) == TYPEC_OK &&
		 iok.data_role == 1u && iok.transport_type == 3u);

	if (!g_typec_boot.device_role_verified || !g_typec_boot.vbus_source_off_verified ||
	    !g_typec_boot.usb_net_lock_verified || !g_typec_boot.iokit_match_verified) {
		hakios_typec_nfc_quiesce();
		g_typec_boot.enabled = false;
		g_typec_boot.last_rc = TYPEC_ERR_IO;
		return TYPEC_ERR_IO;
	}

	g_typec_boot.enabled = true;
	g_typec_boot.last_rc = TYPEC_OK;
	hakios_tl("VENICE-P4-TYPEC-NFC: enabled=1 usb_cons_locked=%u role=device vbus_src=0 nfc_state=%u ro_probe=1\n",
		g_typec_boot.usb_cons_locked ? 1u : 0u, g_typec_boot.nfc_state);
	return TYPEC_OK;
}

void
hakios_p4_typec_nfc_quiesce(void)
{
	hakios_typec_nfc_quiesce();
	g_typec_boot.enabled = false;
	g_typec_boot.quiesced = true;
	hakios_tl("VENICE-P4-TYPEC-NFC: quiesced=1 role=device\n");
}

void
hakios_p4_typec_nfc_get_boot_state(struct hakios_p4_typec_nfc_boot_state *out)
{
	if (out == NULL) {
		return;
	}
	cell_memcpy(out, &g_typec_boot, sizeof(*out));
}

int
hakios_p4_conn_probe_start(void)
{
	int rc1 = hakios_p4_cellular_probe_start();
	int rc2 = hakios_p4_typec_nfc_probe_start();
	return (rc1 != 0) ? rc1 : rc2;
}

void
hakios_p4_conn_quiesce(void)
{
	hakios_p4_typec_nfc_quiesce();
	hakios_p4_cellular_quiesce();
}
