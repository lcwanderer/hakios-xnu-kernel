/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * p4_conn_glue.h -- Opt-in startup/read-only probe & quiesce glue for
 * SM8950 ("venice") P4 cellular (UFS5-RO EFS, RMTFS-RAM-CoW, MPSS PAS SMC,
 * IPCC, SMP2P 435/428, GLINK/QRTR, memshare, SM/PDP, venice_ipa_link ABI)
 * and Type-C/UCSI/FSA4480 + ST21NFC modules.
 *
 * Hardware safety invariants:
 *   - Default boot (`cellular` absent or `=0`): 100% inert (zero MMIO, zero SMC,
 *     zero UFS, zero logs).
 *   - `cellular=1`: pure offline safety-gate verification (zero MMIO/SMC/UFS).
 *   - `cellular=2`: opt-in live-transport probe (fails closed with CELL_ENOENT
 *     if board glue has not attached live UFS5-RO / MPSS ops; zero PMIC writes;
 *     zero unverified PAS_AUTH_AND_RESET).
 *   - RMTFS: STRICTLY zero UFS writes (write/erase/discard/flush all return
 *     CELL_EROFS; backing_write_ops == 0).
 *   - Zero startup/constructor sections (init_delta = 0 vs v438_32a).
 *   - Type-C: usb_cons_locked = true hard Device lock by default.
 */
#ifndef HAKIOS_P4_CONN_GLUE_H
#define HAKIOS_P4_CONN_GLUE_H

#include <stdbool.h>
#include <stdint.h>

#include "cellular_pdp_ifnet.h"
#include "cellular_sm.h"
#include "hakios_cellular_kabi.h"
#include "rmtfs_cow.h"
#include "typec_nfc_venice.h"
#include "venice_ipa_link.h"

struct hakios_p4_cellular_boot_state {
	bool     probed;
	bool     enabled;
	bool     rmtfs_ro_verified;
	bool     ram_cow_only;
	bool     wds_gate_verified;
	bool     cs_voice_gate_verified;
	bool     quiesced;
	uint32_t boot_arg_val;
	uint32_t pd_domain_count;
	int      last_rc;
	bool     pas_bounds_verified;
	bool     multi_pdp_demux_verified;
	bool     wds_stop_verified;
	/* v5 additions */
	bool     ufs5_ro_contract_verified;
	bool     mpss_transport_verified;
	bool     memshare_table_verified;
	bool     ipa_link_abi_verified;
	bool     live_hw_bound;
	bool     live_gpt_efs_found;
	bool     live_pas_supported;
	bool     live_ipcc_smp2p_ready;
	uint32_t efs_parts_found_mask;
	/* v6 (CW2-A) additions */
	bool     ufs5_builtin_ro_bound;
	bool     modem_a_found;
	bool     modem_mdt_ok;
	bool     modem_dtb_mdt_ok;
	bool     ipa_fws_mdt_ok;
	uint32_t modem_fw_fs_type;
	bool     smem_toc_verified;
	bool     qmi_fsm_verified;
	bool     kabi_verified;
	/* v7 post-UFS5 live RO probe additions */
	bool     post_ufs5_probed;
	bool     ufs5_ready_live;
	bool     mpss_builtin_ro_bound;
	bool     ipcc_ro_ok;
	uint32_t ipcc_ver;
	int      pas4_state;         /* -1=failed/unavail, 0=unsupported, 1=supported */
	int      smem01_state;       /* -1=toc invalid/unmapped, 0=toc ok no 0-1, 1=0-1 valid */
	uint32_t smem_items_mask;    /* bit0=428, bit1=435, bit2=478 */
	uint32_t smem_part01_offset;
	uint32_t smem_part01_size;
	uint32_t smem_part01_items;
	int      ufs5_scan_rc;
	int      modem_fw_init_rc;
	int      modem_fw_probe_rc;
	int      pas4_smc_rc;
	int      smem_parse_rc;
	/* v9 live kbridge binding & SMEM p01 diagnostic additions */
	bool     kbridge_provider_bound;
	bool     smem_p01_diag_valid;
};

struct hakios_p4_typec_nfc_boot_state {
	bool     probed;
	bool     enabled;
	bool     usb_cons_locked;
	bool     device_role_verified;
	bool     vbus_source_off_verified;
	bool     quiesced;
	uint32_t boot_arg_val;
	uint32_t nfc_state;
	int      last_rc;
	bool     usb_net_lock_verified;
	bool     iokit_match_verified;
};

/* Board-level read-only / gated transport registration (default NULL = inert). */
extern int  hakios_p4_cellular_register_ufs5_ro(const struct rmtfs_ufs5_ro_ops *ops);
extern int  hakios_p4_cellular_register_mpss_ops(const struct mpss_hw_ops *ops);
extern int  hakios_p4_cellular_register_smem_ro(const uint8_t *base, uint32_t size);
extern void hakios_p4_cellular_clear_hw_ops(void);
extern int  hakios_p4_cellular_get_smem_toc(struct mpss_smem_toc_info *out);
extern int  hakios_p4_cellular_get_smem_p01_diag(struct mpss_smem_p01_diag *out);
extern bool hakios_p4_mpss_ro_smc_allowed(uint64_t fn_id);
extern bool hakios_p4_mpss_ro_mmio_allowed(uint64_t phys);

extern int  hakios_p4_cellular_probe_start(void);
extern int  hakios_p4_conn_post_ufs5_probe(void);
extern void hakios_p4_cellular_quiesce(void);
extern void hakios_p4_cellular_get_boot_state(struct hakios_p4_cellular_boot_state *out);
extern struct rmtfs_server *hakios_p4_cellular_get_rmtfs(void);
extern struct rmtfs_ufs5_ro *hakios_p4_cellular_get_ufs5_ro(void);
extern struct modem_fw_ro *hakios_p4_cellular_get_modem_fw_ro(void);
extern int  hakios_p4_cellular_get_modem_fw_probe(struct modem_fw_probe_summary *out);
extern struct cell_sm *hakios_p4_cellular_get_sm(void);
extern struct mpss_transport *hakios_p4_cellular_get_mpss_transport(void);

/* Explicit verified-MDT MPSS boot (NEVER called implicitly by probe_start). */
extern int  hakios_p4_cellular_boot_mpss(uint64_t mdt_pa, uint32_t mdt_size,
					 const struct cell_pas_seg *main_segs,
					 uint32_t main_count,
					 const struct cell_pas_seg *dtb_segs,
					 uint32_t dtb_count);

/* Exact userspace kABI handlers matching hakios_cellular.h & hakios_ims_volte.h. */
extern int  hakios_p4_cellular_get_kabi_snapshot(struct hkcell_kioctl_snapshot *out);
extern int  hakios_p4_cellular_get_kabi_ims_pdn(struct hkcell_kioctl_ims_pdn *out);
extern int  hakios_p4_cellular_apply_kabi_ctrl(const struct hkcell_kioctl_ctrl *cmd);
extern int  hakios_p4_cellular_apply_kabi_volte(const struct hkcell_kioctl_volte *cmd);

extern int  hakios_p4_typec_nfc_probe_start(void);
extern void hakios_p4_typec_nfc_quiesce(void);
extern void hakios_p4_typec_nfc_get_boot_state(struct hakios_p4_typec_nfc_boot_state *out);

extern int  hakios_p4_conn_probe_start(void);
extern void hakios_p4_conn_quiesce(void);

#endif /* HAKIOS_P4_CONN_GLUE_H */
