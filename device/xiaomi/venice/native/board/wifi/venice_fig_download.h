/* SPDX-License-Identifier: APSL-2.0 */
/* The only platform binding in this build is the fixed, unbound backend.
 * No command-line option issues a lease. Worker and callbacks share a
 * single static owner, which outlives handle release and any late stop. */
#ifndef VENICE_FIG_DOWNLOAD_BRIDGE
#define VENICE_FIG_DOWNLOAD_BRIDGE
#include "fig_download.inc"
#include "venice_fig_result.h"
static struct fig_download venice_fig_job;

static void
venice_fig_download_cancel(int error)
{
	/* May run in a no-sleep stop path. Never cancel or wait on the QMI
	 * transaction here. Only its owner is allowed to consume it. */
	if (__atomic_load_n(&venice_fig_job.started, __ATOMIC_ACQUIRE))
		fig_download_stop(&venice_fig_job, error);
}

/* One-shot only. Verify the packet route and the current service generation
 * independently of the absent board reservation. The epoch is a software
 * counter, never a substitute for the board's boot or lease generation. */
static int __attribute__((noinline))
venice_fig_download_begin(struct venice_fig_session *s, const struct venice_wlfw_cap_wire *w,
    const struct venice_fig_profile *profile)
{
	lck_mtx_lock(&venice_wlfw_lock);
	lck_mtx_lock(&venice_mhi_io_lock);
	bool ok = w->ingress > w->floor && w->ingress <= venice_fig_channel.sequence &&
	    w->ingress < UINT64_MAX && w->epoch && w->epoch != UINT64_MAX &&
	    w->epoch == venice_fig_channel.epoch && !venice_fig_channel.slot.active &&
	    !__atomic_load_n(&venice_fig_job.started, __ATOMIC_ACQUIRE) &&
	    venice_wlfw.handle_open && !venice_wlfw.cap_aborted &&
	    __atomic_load_n(&venice_wlfw.server_arrived, __ATOMIC_ACQUIRE) &&
	    venice_wlfw.server_service == VENICE_WLFW_SERVICE_ID &&
	    venice_wlfw.server_version == VENICE_WLFW_SERVICE_VER &&
	    venice_wlfw.server_instance != UINT32_MAX &&
	    venice_wlfw.server_node == w->peer && venice_wlfw.server_port == w->service &&
	    !__atomic_load_n(&venice_mhi_qrtr.stopping, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_mhi_qrtr.syserr, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_wlfw.stopping, __ATOMIC_ACQUIRE) &&
	    !venice_wifi_defer_should_stop();
	if (ok) {
		venice_fig_channel.route = (struct fig_dl_session){
			.handle=&venice_wlfw.handle, .service=venice_wlfw.server_service,
			.version=venice_wlfw.server_version, .instance=venice_wlfw.server_instance,
			.peer_node=w->peer, .peer_port=w->service, .local_node=QRTR_US,
			.local_port=w->local, .cap_txn=w->txn, .cap_sequence=w->ingress,
			.boot=s->board_boot,.generation=s->board_generation
		};
		s->download_started = true;
	}
	lck_mtx_unlock(&venice_mhi_io_lock);
	lck_mtx_unlock(&venice_wlfw_lock);
	if (!ok) return venice_wifi_defer_should_stop() ? -ECANCELED : -ESTALE;
	/* The same live session is passed through unchanged. The loader must
	 * independently reject missing leases or an incomplete policy outcome.
	 * Clamp per-frame BDF timeout to fig_download's 10s bound while letting
	 * wifi_wlfw_ms exceed 10s for post-AUX cold-boot calibration waits. */
	uint32_t dl_ms = venice_opt_wlfw_ms > 10000u ? 10000u : venice_opt_wlfw_ms;
	return fig_download_run(&venice_fig_job,&venice_fig_channel.slot,&fig_download_platform,
	    &venice_fig_channel.route,s,profile,dl_ms);
}

/* Called only by the probe owner after the real QRTR stop and hardware
 * cleanup. The terminal word, started latch and generation history survive
 * a repeated stop. Never reclaim an active worker's bytes. */
static bool
venice_fig_download_retire(struct venice_fig_session *s)
{
	struct fig_download *d = &venice_fig_job;
	if (!s->download_started) return true;
	bool joined = !venice_link_saved.qrtr_timeout &&
	    !__atomic_load_n(&venice_mhi_qrtr.running,__ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&venice_mhi_qrtr.thread_is,__ATOMIC_ACQUIRE);
	bool unbound = !fig_download_platform.acquire || !vfb_service.read;
	bool detached = !venice_fig_channel.slot.active && !d->files && !d->lease;
	bool retired = joined && detached && !venice_wlfw.handle_open && !d->report.unresolved &&
	    !d->report.release_error &&
	    __atomic_load_n(&d->terminal,__ATOMIC_ACQUIRE) != 0;
	if (retired) {
		bzero(&venice_fig_channel.route,sizeof(venice_fig_channel.route));
		bzero(&d->route,sizeof(d->route));
		bzero(&d->txn,sizeof(d->txn));
		bzero(&d->resp,sizeof(d->resp));
		d->slot = NULL;
		d->ops = NULL;
		d->step = FDL_RETIRED;
	}
	if (!detached || d->report.release_error) s->hold_files = true;
	tell("VENICE-WIFI-DL: state=%s route=%u lease=%u attempts=%u submitted=%u ack=%u bytes=%u unresolved=%u first=%d retired=%u\n",
	    unbound ? "unbound" : s->files_complete ? "complete" : "stopped", s->download_started, d->lease != NULL,
	    d->report.attempts,d->report.submitted,d->report.acknowledged,d->report.bytes,
	    d->report.unresolved,d->report.first_error,retired);
	if (!unbound) return retired && (s->files_complete || d->report.first_error<0);
	return retired && d->report.first_error == -ENXIO &&
	    !d->report.attempts && !d->report.submitted && !d->report.acknowledged && !d->report.bytes;
}
#endif
