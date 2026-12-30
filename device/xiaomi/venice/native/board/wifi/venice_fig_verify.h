/* SPDX-License-Identifier: APSL-2.0 */
/* Read REGDB, board data and AUX on the current read-only APFS root. The reference
 * identity is hash-only. No archived TARGET_CAP reply is compiled in. */
#ifndef VENICE_FIG_VERIFY_H
#define VENICE_FIG_VERIFY_H
#include <sys/mount.h>
#include "fig_wlan_guard.h"
#include "venice_fig_policy.h"
#include "venice_fig_identity.h"
#include "venice_fig_p175_regdb_delta.h"
#define VENICE_FIG_ROOT "/dev/ufs5_rw"
#define VENICE_FIG_DEVICE "/dev/ufs_unixnu_rw"

enum { VENICE_FIG_AUX_BYTES=70056u };
static const uint8_t venice_fig_ucode_sha[2][32] = {
	{0xfa,0x07,0x93,0x72,0x72,0x42,0x43,0xe5,0xdd,0x32,0x42,0x40,0x89,0x87,0x98,0x4d,0x62,0xf4,0xc0,0x34,0x77,0xfe,0x0c,0x94,0x86,0x23,0x56,0x84,0x81,0x7e,0x49,0x89},
	{0xd7,0x2b,0x24,0x37,0xda,0x13,0x7c,0xc7,0xaa,0x67,0x75,0x66,0x8c,0x7f,0xcd,0x4d,0xa5,0x2b,0x89,0x7e,0xeb,0x3f,0xd9,0x47,0xa5,0x33,0xa4,0x29,0x82,0x3a,0xd5,0xd0}
};
struct venice_fig_snapshot {
	uint8_t aux_image[VENICE_FIG_AUX_BYTES];
	struct venice_fig_work work;
	struct venice_fig_summary digest;
	uint8_t reg[VENICE_FIG_REG_BYTES];
	uint8_t elf[VENICE_FIG_ELF_BYTES];
	uint8_t cap_raw[1024];
	uint16_t cap_raw_len;
};

static const uint8_t venice_fig_aggregate_sha[32] = {
	0x52,0x9f,0xbc,0x21,0x2d,0x60,0xbd,0x21,0xfa,0xd1,0xb5,0x17,0xad,0x2e,0x46,0x51,
	0x32,0xdd,0x46,0xda,0x45,0x57,0x63,0x17,0x30,0x65,0x1c,0x47,0x28,0x47,0xb5,0x7c,
};

static bool
venice_fig_mount(vnode_t vp, mount_t mp)
{
	if (!vp || !mp || vnode_mount(vp) != mp || !vnode_vfsisrdonly(vp)) return false;
	const struct vfsstatfs *s = vfs_statfs(mp);
	return s && !strcmp(s->f_fstypename, "apfs") &&
	    !strcmp(s->f_mntonname, VENICE_FIG_ROOT) && !strcmp(s->f_mntfromname, VENICE_FIG_DEVICE);
}

/* The referenced APFS volume root pins the expected filesystem throughout
 * both reads. Reject symlinks anywhere and do not traverse another mount. */
static const char *
venice_fig_read(vfs_context_t ctx, vnode_t root, mount_t mp,
    const char *path, uint8_t *dst, int bytes)
{
	if (venice_wifi_defer_should_stop()) return "cancelled";
	vnode_t file = NULLVP;
	int flags = VNODE_LOOKUP_NOFOLLOW_ANY | VNODE_LOOKUP_NOCROSSMOUNT;
	int err = vnode_lookupat(path, flags, &file, ctx, root);
	if (err || !file) return "lookup";
	const char *issue = "file_type";
	off_t length = -1;
	int resid = bytes;
	char extra = 0;
	const int io = IO_NOCACHE | IO_NOCACHE_SYSSPACE;
	if (!vnode_isreg(file) || !venice_fig_mount(file, mp)) goto out;
	issue = "length";
	if (vnode_size(file, &length, ctx) || length != bytes) goto out;
	issue = "cancelled";
	if (venice_wifi_defer_should_stop()) goto out;
	issue = "read";
	if (vn_rdwr(UIO_READ, file, (char *)dst, bytes, 0, UIO_SYSSPACE, io,
	    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx)) || resid) goto out;
	issue = "cancelled";
	if (venice_wifi_defer_should_stop()) goto out;
	issue = "eof";
	resid = 1;
	if (vn_rdwr(UIO_READ, file, &extra, 1, bytes, UIO_SYSSPACE, io,
	    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx)) || resid != 1) goto out;
	issue = "changed";
	if (!venice_fig_mount(file, mp) || vnode_size(file, &length, ctx) || length != bytes) goto out;
	issue = NULL;
out:
	if (vnode_put(file) && !issue) issue = "file_put";
	return issue;
}

/* Exists only on the one synchronous owner of the deferred probe. No
 * callback retaining it is registered with QRTR, MHI, or the board. */
#include "venice_fig_order.h"
#include "fig_cfg_bridge.h"
struct venice_fig_session {
	char rows[VFC_LABELS+1], rails[VFC_RAILS+1];
	struct hakios_smem area;
	struct venice_fig_snapshot *buf;
	const char *issue;
	struct fig_progress progress;
	struct fig_eval_report evaluation;
	uint64_t gen;
	uint16_t missing, runtime_review;
	uint8_t guard_count, groups, fields;
	enum fig_wlan_state guard;
	enum vfc_status policy;
	bool ucode_checked, accepted, finished;
	bool close_verified;
	bool download_started, hold_files, files_complete;
	bool m3_ok, aux_ok, init_done_ok, ini_ok, cfg_ok, mission_ok, fw_ready_ok;
	bool cfg_direct_link, cfg_direct_refill, cfg_has_name;
	uint16_t cfg_txn, cfg_bytes;
	uint64_t init_sku;
	uint32_t submitted_files, board_boot, board_generation;
	bool board, files, matched, cal_zero, features, aux, refill, encoded, no_provider;
	bool p175_regdb_patched;
	const char *post_state;
	char hex[65];
};

#include "venice_fig_download.h"

static bool
venice_fig_fail(struct venice_fig_session *s, const char *why, int error)
{
	if (!s->issue) {
		s->issue = why;
		if (s->gen && !s->progress.first_error)
			(void)fig_progress_fail(&s->progress,VFC_RAILS,VFC_FIELDS,error);
	}
	return false;
}

static bool
venice_fig_stop(struct venice_fig_session *s, const char *why)
{
	/* A valid optional-item absence is unrelated to a rejected CAP field. */
	return venice_fig_fail(s, why, -EINVAL);
}

static bool
venice_fig_guard(struct venice_fig_session *s)
{
	if (!s || s->issue) return false;
	if (venice_wifi_defer_should_stop()) return venice_fig_fail(s, "cancelled", -ECANCELED);
	/* Original cnss2 distinguishes a complete -ENOENT lookup of this
	 * optional item from a hardware prohibition and from a read error.
	 * Keep both the explicit and the optional cases distinct on every
	 * check. Never carry the result over from another service session. */
	enum fig_wlan_state previous=s->guard;
	if (s->guard_count>=255u) return venice_fig_stop(s,"check_limit");
	s->guard_count++;
	s->guard=fig_wlan_check(&s->area);
	if (s->guard==FIG_WLAN_DISABLED) return venice_fig_fail(s,"disabled",-ENXIO);
	if (s->guard!=FIG_WLAN_ALLOWED && s->guard!=FIG_WLAN_ABSENT)
		return venice_fig_fail(s,"unknown",-ENXIO);
	if (s->guard_count>1u && previous!=s->guard) return venice_fig_fail(s,"changed_state",-ENXIO);
	if (s->guard==FIG_WLAN_ABSENT) {
		/* A valid but unpopulated partition during startup is inconclusive.
		 * Reconfirm the full directory before treating the item as optional. */
		struct fig_wlan_layout layout;
		if (!fig_wlan_layout_read(&s->area,&layout) || layout.field ||
		    (layout.bottom==sizeof(struct smem_partition) && layout.top==layout.bytes))
			return venice_fig_fail(s,"incomplete",-ENXIO);
	}
	return true;
}

/* Gate only after the original per-boot CX claim. Same FDT range and
 * mapping kind as ufs5_d0_probe_smem. Do not map the legacy board's zero
 * ipc.smem or follow a WPSS-private item. Use one boot-lifetime mapping. */
static bool
venice_fig_start(struct venice_fig_session *s, const struct hakios_board *board)
{
	s->board = board && board->name && board->soc && board->description &&
	    !strcmp(board->name,"venice") && !strcmp(board->soc,"sm8950") &&
	    !strcmp(board->description,"Xiaomi 18 M261DB") &&
	    (!board->ipc.smem || board->ipc.smem == FIG_WLAN_SMEM_PHYS) &&
	    (!board->ipc.smem_size || board->ipc.smem_size == FIG_WLAN_SMEM_BYTES);
	if (!s->board || s->area.at || venice_wifi_defer_should_stop())
		return venice_fig_stop(s, "identity");
	s->area.at = (const volatile uint8_t *)ml_io_map_wcomb(FIG_WLAN_SMEM_PHYS, FIG_WLAN_SMEM_BYTES);
	s->area.size = FIG_WLAN_SMEM_BYTES;
	if (!s->area.at) return venice_fig_stop(s, "map");
	return venice_fig_guard(s);
}

/* Resolve outside all MHI locks, before the first WLAN hardware action.
 * There is no read or alternate fallback once the CAP session is running. */
static bool
venice_fig_stage(struct venice_fig_session *s)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t root = NULLVP;
	if (!ctx || !rootvnode || s->buf || venice_wifi_defer_should_stop() ||
	    vnode_lookup(VENICE_FIG_ROOT, VNODE_LOOKUP_NOFOLLOW_ANY, &root, ctx) || !root)
		return venice_fig_stop(s, "root");
	mount_t mp = vnode_mount(root);
	const char *why = "source";
	if (vnode_isdir(root) && vnode_isvroot(root) && venice_fig_mount(root,mp)) {
		s->buf = venice_wifi_alloc_zero_wrap(sizeof(*s->buf));
		why = "alloc";
		if (s->buf) {
			why = venice_fig_read(ctx, root, mp, "fw/fig/regdb_xiaomi.bin",
			    s->buf->reg, sizeof(s->buf->reg));
			if (!why && (venice_opt_wifi_p175 & VENICE_P175_REGDB_PATCH) != 0u) {
				uint8_t p175_hash[32] = {0};
				bool in_ok = venice_fig_sha(s->buf->reg, sizeof(s->buf->reg),
				    p175_hash, venice_p175_regdb_in_sha);
				bool applied = false, out_ok = false;
				if (in_ok) {
					applied = venice_p175_apply_regdb_delta(s->buf->reg,
					    sizeof(s->buf->reg));
					if (applied) {
						out_ok = venice_fig_sha(s->buf->reg,
						    sizeof(s->buf->reg), p175_hash,
						    venice_p175_regdb_out_sha);
						if (!out_ok) {
							(void)venice_p175_apply_regdb_delta(
							    s->buf->reg, sizeof(s->buf->reg));
						}
					}
				}
				s->p175_regdb_patched = in_ok && applied && out_ok;
				tell(VENICE_P175_REGDB_LOG_FMT,
				    s->p175_regdb_patched ? 1u : 0u,
				    (unsigned)sizeof(s->buf->reg),
				    s->p175_regdb_patched ? 1u : 0u);
				if (!s->p175_regdb_patched) why = "p175_regdb";
			}
			if (!why) why = venice_fig_read(ctx, root, mp, "fw/fig/bd_venice.elf",
			    s->buf->elf, sizeof(s->buf->elf));
			if (!why) why = venice_fig_read(ctx, root, mp, "fw/fig/aux_ucode20.elf",
			    s->buf->aux_image, sizeof(s->buf->aux_image));
			if (!why && !venice_fig_mount(root,mp)) why = "changed";
		}
	}
	if (vnode_put(root) && !why) why = "root_put";
	if (why) return venice_fig_stop(s, why);
	uint8_t hash[32] = {0};
	if (!venice_fig_sha(s->buf->reg, sizeof(s->buf->reg), hash,
	    s->p175_regdb_patched ? venice_p175_regdb_out_sha : venice_fig_files_sha[0]) ||
	    !venice_fig_sha(s->buf->elf, sizeof(s->buf->elf), hash, venice_fig_files_sha[1]) ||
	    !venice_fig_sha(s->buf->aux_image,sizeof(s->buf->aux_image),hash,venice_fig_ucode_sha[1]))
		return venice_fig_stop(s, "digest");
	s->files = true;
	return true;
}

/* Match the already registered QRTR peer and the transaction the worker
 * actually posted. Never query the endpoint to establish this predicate. */
static bool
venice_fig_same_session(const struct venice_wifi_link_saved *saved,
    const struct venice_wlfw_cap_wire *w)
{
	lck_mtx_lock(&venice_wlfw_lock);
	bool ok = venice_wlfw.handle_open && !venice_wlfw.cap_aborted &&
	    __atomic_load_n(&venice_wlfw.server_arrived, __ATOMIC_ACQUIRE) &&
	    venice_wlfw.server_node == w->peer && venice_wlfw.server_port == w->service &&
	    !__atomic_load_n(&venice_wlfw.stopping,__ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_wlfw.init_done_arrived,__ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_wlfw.fw_ready_arrived,__ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_mhi_qrtr.stopping,__ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_mhi_qrtr.syserr,__ATOMIC_ACQUIRE);
	lck_mtx_lock(&venice_mhi_io_lock);
	const struct venice_wlfw_cap_wire *now = &saved->cap_watch.wire;
	ok = ok && now->armed && now->seen && !now->issue && now->txn == w->txn &&
	    now->peer == w->peer && now->local == w->local && now->service == w->service &&
	    saved->active && !saved->did_teardown && saved->s1_active && saved->smmu_active &&
	    saved->mhi6_active && saved->mhi_probe_active && !saved->ipcr_ep_lost &&
	    !saved->ipcr_bar_lost && !saved->ipcr_fault && saved->qmp_audit.managed &&
	    !saved->qmp_audit.failure && !saved->qmp_audit.outstanding &&
	    saved->qmp_audit.cleared == 15u && !venice_wifi_defer_should_stop();
	lck_mtx_unlock(&venice_mhi_io_lock);
	lck_mtx_unlock(&venice_wlfw_lock);
	return ok;
}

/* 0x24 is the only CAP evidence allowed here. The board selection rule
 * is pinned to this build's stock DT and verified project/region pair.
 * A missing board field in a valid reply stays absent, not a returned ff. */
static __attribute__((noinline)) void
venice_fig_cap(struct venice_fig_session *s, const struct venice_wifi_link_saved *saved,
    const struct venice_wifi_link_report *r, const struct venice_wlfw_cap_resp *cap)
{
	const struct venice_wlfw_cap_wire *w = &r->cap_watch.wire;
	if (s->issue || !s->files || !s->buf || s->gen || !s->cal_zero || !r->wlfw_tcap_ok ||
	    !r->wlfw_srv_ok || !r->wlfw_ind_ok || !r->wlfw_hcap_ok || !r->wlfw_mem_ok ||
	    !r->wlfw_m3_advertised || (!r->wlfw_mlo_advertised && !venice_opt_fig_hcap_no_mlo) ||
	    !r->wlfw_ddr_valid ||
	    !w->armed || !w->summarize || !w->seen || w->issue || !w->result_present ||
	    !w->txn || !w->local || w->peer != 7u || w->service != 1u ||
	    r->wlfw_node != w->peer || r->wlfw_port != w->service ||
	    !cap->result_valid || cap->resp.result || cap->resp.error) {
		(void)venice_fig_stop(s,"transaction"); return;
	}
	/* The worker already checked address, transaction, result and CX.
	 * Losing the session later must not erase the accepted reply or let
	 * that reply advance a cancelled session. */
	s->accepted = true;
	s->policy = VFC_ARGUMENT;
	s->gen = ((uint64_t)w->local << 16) | w->txn;
	if (!venice_fig_same_session(saved,w)) {
		(void)venice_fig_fail(s,"transaction",venice_wifi_defer_should_stop() ? -ECANCELED : -EIO);
		return;
	}
	s->matched = true;
	if (!w->cx_present || !w->features_present || !w->cpr_present || !cap->cx_status_valid ||
	    cap->cx_status != w->cx || !cap->features_valid || !cap->features ||
	    !cap->soc_info_valid || !cap->chip_info_valid || cap->chip_info.chip_id != 2u ||
	    cap->soc_info.soc_id != r->wcn_soc_ver ||
	    !!cap->board_info_valid != !!(w->types & 2u)) {
		(void)venice_fig_stop(s,"identity"); return;
	}
	s->features = true;
	s->aux = (cap->features & VENICE_WLFW_AUX_BIT) != 0;
	s->refill = (cap->features & (1ULL<<7)) != 0;
	struct vfc_input input = {
		.pci_id=r->ep_id,.soc_id=cap->soc_info.soc_id,.types=w->types,.widths=w->widths,
		.repeats=w->repeats,.unknown=w->unknown,.labels=w->labels,.active_labels=w->active_labels,
		.repeated_labels=w->repeated_labels,.cpr_bytes=w->lengths[0x2a-0x10],
		.venice_sm8950=s->board,.matched_success=s->matched,.cx_request=r->wlfw_cx_requested,
		.cx_reply=w->cx,.aux_support=s->aux,.cpr_count=w->cpr_count,.active_rows=w->active_rows,
		.duplicate_names=w->duplicate_names,.unknown_labels=w->unknown_labels,.invalid_labels=w->invalid_labels
	};
	memcpy(input.nonzero,w->nonzero,sizeof(input.nonzero));
	struct vfc_report policy;
	s->policy = venice_fig_cpr_classify(&input,&policy);
	if (s->policy!=VFC_CLASSIFIED ||
	    fig_progress_begin(&s->progress,s->gen,&input) != FIG_COLLECTING) {
		(void)venice_fig_stop(s,"classification"); return;
	}
	if (!venice_fig_order(w->active_order,s->rows,s->rails)) {
		(void)venice_fig_stop(s,"order"); return;
	}
	s->missing = policy.missing_policy;
	s->runtime_review = policy.runtime_review;
	for (unsigned g=0; g<VFC_RAILS; ++g) {
		if (policy.group[g].service_fields) ++s->groups;
		for (unsigned j=0; j<VFC_FIELDS; ++j)
			if (s->progress.expected & (1u << (g*VFC_FIELDS+j))) ++s->fields;
	}
	if (s->groups != 4u || s->fields != 8u || !venice_fig_guard(s)) {
		(void)venice_fig_stop(s,"coverage"); return;
	}
	const struct venice_fig_profile profile = {
		.chip=cap->chip_info.chip_id,.soc=cap->soc_info.soc_id,
		.board=cap->board_info_valid ? cap->board_info.board_id : 0u,
		.vendor=(uint16_t)r->ep_id,.device=(uint16_t)(r->ep_id >> 16),
		.project_is_2=FIG_REFERENCE_PROJECT_IS_2,.region_is_not_1=FIG_REFERENCE_REGION_IS_NOT_1,
		.verified_cap=s->matched,.chip_present=cap->chip_info_valid,.soc_present=cap->soc_info_valid,
		.direct_cx_2=w->cx==2u,.dt_verified=s->board && FIG_REFERENCE_DT_VERIFIED,
		.board_source_fw=FIG_REFERENCE_BOARD_SOURCE_FW,.no_name_override=FIG_REFERENCE_NO_NAME_OVERRIDE,
		.board_field_valid=!w->repeats && w->widths==w->types,.board_present=cap->board_info_valid,
		.inputs_ready=s->files
	};
	struct venice_fig_snapshot *b = s->buf;
	if (venice_fig_summarize_pins(&profile,b->reg,sizeof(b->reg),b->elf,sizeof(b->elf),
	    &b->work,&b->digest,
	    s->p175_regdb_patched ? venice_p175_regdb_out_sha : NULL,
	    s->p175_regdb_patched ? venice_p175_regdb_frames_sha : NULL) != VENICE_FIG_OK) {
		(void)venice_fig_stop(s,"encode"); return;
	}
	uint8_t sha[32] = {0};
	if (!venice_fig_sha((const uint8_t *)b->digest.frames,sizeof(b->digest.frames),sha,
	    s->p175_regdb_patched ? venice_p175_aggregate_sha : venice_fig_aggregate_sha)) {
		(void)venice_fig_stop(s,"changed"); return;
	}
	if (!venice_fig_same_session(saved,w)) {
		(void)venice_fig_fail(s,"changed",venice_wifi_defer_should_stop() ? -ECANCELED : -EIO);
		return;
	}
	static const char digits[] = "0123456789abcdef";
	for (size_t i=0;i<sizeof(sha);++i) {
		s->hex[i*2] = digits[sha[i] >> 4];
		s->hex[i*2+1] = digits[sha[i] & 15u];
	}
	s->encoded = true;
	s->evaluation=w->evaluation;
	/* The classified field mask is not a service completion. Only the
	 * static platform can own the boot/generation used in the real route.
	 * No I/O lock may be held during its callback. */
	if (!fig_download_platform.acquire || !vfb_service.read) {
		s->policy=VFC_NO_PROVIDER;
	} else {
		struct vfb_receipt receipt={0};
		int err=vfb_service.read(&fig_download_platform,w,&policy,&receipt);
		if (!err) err=vfb_check(&receipt,w,&policy,&s->progress);
		if (err) {
			(void)venice_fig_fail(s,"board_service",err<0?err:-EPROTO);
			return;
		}
		s->board_boot=receipt.boot;
		s->board_generation=receipt.generation;
		s->progress=receipt.completion;
		s->missing=policy.requires_policy & ~receipt.fulfilled;
		if (!fig_power_result_ok(s) || !venice_fig_same_session(saved,w) || !venice_fig_guard(s)) {
			(void)venice_fig_fail(s,"incomplete_policy",-EPROTO);
			return;
		}
	}
	int dl_rc = venice_fig_download_begin(s,w,&profile);
	const struct fig_dl_report *report=&venice_fig_job.report;
	if (s->download_started) s->submitted_files=report->submitted;
	if (dl_rc==-ENXIO && s->policy==VFC_NO_PROVIDER && (!fig_download_platform.acquire || !vfb_service.read) &&
	    s->download_started && !report->attempts && !report->submitted &&
	    !report->acknowledged && !s->progress.issued && !s->progress.completed) {
		s->no_provider=true;
		(void)venice_fig_fail(s,"no_provider",dl_rc);
		return;
	}
	int accepted=fig_files_result(dl_rc,report,
	    __atomic_load_n(&venice_fig_job.terminal,__ATOMIC_ACQUIRE),w->ingress,w->txn);
	if (accepted || !s->download_started || !fig_power_result_ok(s) ||
	    !venice_fig_same_session(saved,w) || !venice_fig_guard(s)) {
		(void)venice_fig_fail(s,"download",accepted ? accepted : -ESTALE);
		return;
	}
	s->files_complete=true;
}

/* Sample only after the controller teardown has returned. A timeout
 * quarantines the backing until reboot. Never walk a live queue, decode a
 * retained packet or take a lock that a delayed worker might still own. */
static bool __attribute__((noinline))
venice_fig_drain_report(const struct venice_fig_session *s, const struct venice_wifi_link_report *r)
{
	const struct venice_wifi_link_saved *l = &venice_link_saved;
	bool joined = !l->qrtr_timeout &&
	    __atomic_load_n(&venice_mhi_qrtr.stopping, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_mhi_qrtr.wanted, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_mhi_qrtr.running, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_mhi_qrtr.thread_is, __ATOMIC_ACQUIRE);
	int pending = -1, callbacks = -1, dropped = -1;
	if (joined) {
		pending = venice_mhi_qrtr.rx_head != NULL || venice_mhi_qrtr.rx_tail != NULL;
		callbacks = venice_wlfw.handle_open + venice_mhi_qrtr.transport_registered;
		for (unsigned i = 0u; i < VENICE_MHI_QRTR_PORTS; ++i) {
			const struct venice_mhi_qrtr_port *p = &venice_mhi_qrtr.ports[i];
			if (p->number || p->context || p->receive || p->server) ++callbacks;
		}
		dropped = (int)__atomic_load_n(&venice_mhi_qrtr.shutdown_drops, __ATOMIC_ACQUIRE);
	}
	unsigned dma = (l->mhi_dma_buf != NULL) + (l->ipcr_dma_buf != NULL) +
	    (l->sbl_buf != NULL) + (l->amss_buf != NULL) + (l->vec_page != NULL);
	unsigned pt = 0u;
	for (unsigned i=0u; i<VENICE_WCN_MAX_WLFW_SEGS; ++i) dma += l->wlfw_seg_bufs[i] != NULL;
	for (unsigned i=0u; i<VENICE_WCN_MAX_PT_PAGES; ++i) pt += l->pt_pages[i] != NULL;
	int first = s->progress.first_error ? s->progress.first_error : r->wlfw_last_err;
	const char *source = s->issue ? s->issue : r->wlfw_state ? r->wlfw_state : "none";
	tell("VENICE-WIFI-DRAIN: joined=%u pending=%d callbacks=%d dropped=%d dma=%u pt=%u first=%d source=%s\n",
	    joined, pending, callbacks, dropped, dma, pt, first, source);
	return joined && !pending && !callbacks && !dropped && !dma && !pt;
}

static void
venice_fig_finish(struct venice_fig_session *s, const struct venice_wifi_link_report *r)
{
	if (s->finished) return;
	s->finished = true;
	bool retired = venice_fig_download_retire(s);
	uint32_t frames = s->encoded ? s->buf->digest.count : 0u;
	if (s->buf && !s->hold_files) {
		bzero(s->buf,sizeof(*s->buf));
		venice_wifi_free_mem_wrap(s->buf,sizeof(*s->buf));
		s->buf = NULL;
	}
	bool closed = retired && r && r->teardown_status && !strcmp(r->teardown_status,"restored") &&
	    !r->mhi6_kept && !r->ipcr_fault && r->wlfw_regdb_ok==s->files_complete && r->wlfw_bdf_ok==s->files_complete &&
	    r->wlfw_m3_ok==s->m3_ok && r->wlfw_aux_ok==s->aux_ok && r->wlfw_mission_ok==s->mission_ok;
	if (r && r->wlfw_ran && !venice_fig_drain_report(s, r)) closed = false;
	s->close_verified = closed;
	if (s->ucode_checked) tell("VENICE-WIFI-FIGFW: m3_bytes=%u aux_bytes=%u both_sha=1 published=0\n",
	    VENICE_FIG_PHY_BYTES, VENICE_FIG_AUX_BYTES);
	if (s->encoded) {
		const struct fig_eval_report *e=&s->evaluation;
		tell("VENICE-WIFI-FIGEVAL: state=%u inputs=%u overflow=%u underflow=%u trunc=%u format=%u ties=%u applied=0\n",
		    e->state,e->inputs,e->overflow,e->underflow,e->cx_truncated,e->format_error,e->ties);
	}
	if (s->encoded) tell("VENICE-WIFI-FIGORDER: rows=%s groups=%s applied=0\n",s->rows,s->rails);
	if (s->encoded) tell("VENICE-WIFI-FIGSUM: sha256=%s\n",s->hex);
	if (s->files_complete && s->post_state) {
		tell("VENICE-WIFI-FIGPOST: state=%s m3=%u aux=%u init=%u ini=%u cfg=%u cfg_bytes=%u mis=%u fw_ready=%u dl=%u refill=%u name=%u sku=%llx\n",
		    s->post_state, s->m3_ok ? 1u : 0u, s->aux_ok ? 1u : 0u,
		    s->init_done_ok ? 1u : 0u, s->ini_ok ? 1u : 0u, s->cfg_ok ? 1u : 0u,
		    (unsigned)s->cfg_bytes, s->mission_ok ? 1u : 0u, s->fw_ready_ok ? 1u : 0u,
		    s->cfg_direct_link ? 1u : 0u, s->cfg_direct_refill ? 1u : 0u,
		    s->cfg_has_name ? 1u : 0u, (unsigned long long)s->init_sku);
	}
	tell("VENICE-WIFI-SESSION: state=%s guard=%u checks=%u files=%u matched=%u frames=%u file_tx=%u files_complete=%u regdb_ok=%u bdf_ok=%u started=%u restored=%u\n",
	    s->issue ? s->issue : s->mission_ok ? "mission_ok" : s->cfg_ok ? "stop_cfg" : s->files_complete ? "files_complete" : "before_cap",
	    s->guard,s->guard_count,s->files,s->matched,frames,s->submitted_files,
	    s->files_complete ? 1u : 0u,
	    (r && r->wlfw_regdb_ok) ? 1u : 0u,
	    (r && r->wlfw_bdf_ok) ? 1u : 0u,
	    r!=NULL,closed);
	if (r && r->qmp_ok) {
		const struct venice_qmp_audit *qa = &venice_link_saved.qmp_audit;
		if (qa->fig_board) {
			tell("VENICE-WIFI-CXQMP: init_ok=%u init_mask=%x cpr_sent=%u cpr_ok=%u dyn_pub=%u dyn_clr=%u dyn_max_us=%u outstanding=%u\n",
			    qa->dyn_init_done ? 1u : 0u, qa->dyn_init_mask, qa->dyn_cpr_count,
			    qa->dyn_cpr_done ? 1u : 0u, qa->dyn_published, qa->dyn_cleared,
			    qa->dyn_max_us, qa->outstanding ? 1u : 0u);
		}
	}
	if (s->accepted && !s->no_provider && !s->files_complete)
		tell("VENICE-WIFI-RECOVERY: accepted=1 matched=%u first=%d\n",
		    s->matched, s->progress.first_error);
	if (!s->matched) return;
	tell("VENICE-WIFI-FIGCAP: host_cal_zero=%u target_aux=%d refill=%d init_sku=unknown direct_link=unknown cal=unknown file_ref=hwid752_dt628\n",
	    s->cal_zero,s->features ? (int)s->aux : -1,s->features ? (int)s->refill : -1);
	tell("VENICE-WIFI-FIGCPR: reason=%u groups=%u fields=%u missing=%x runtime=%x issued=%u completed=%u issued_mask=%x completed_mask=%x first=%d allow=%u\n",
	    s->policy,s->groups,s->fields,s->missing,s->runtime_review,
	    (unsigned)__builtin_popcount(s->progress.issued),
	    (unsigned)__builtin_popcount(s->progress.completed),
	    s->progress.issued,s->progress.completed,s->progress.first_error,s->files_complete);
}
#endif
