// SPDX-License-Identifier: BSD-2-Clause-Patent
/* File-stage evidence. Never authorizes the transport, schedules a
 * download or accepts a board lease. The stop reason is distinct from
 * whether resources were retired. */
#ifndef VENICE_FIG_RESULT_H
#define VENICE_FIG_RESULT_H

static bool
fig_power_result_ok(const struct venice_fig_session *s)
{
    return s && s->matched && s->accepted && !s->issue && s->gen && s->files &&
        s->ucode_checked && s->encoded && s->groups==VFC_RAILS && s->fields==8 &&
        s->policy==VFC_CLASSIFIED && !s->missing && s->progress.expected &&
        s->evaluation.state==FIG_EVAL_CHECKED && s->evaluation.inputs==8 &&
        !(s->evaluation.overflow || s->evaluation.underflow ||
          s->evaluation.cx_truncated || s->evaluation.format_error) &&
        fig_progress_check(&s->progress,s->gen)==FIG_DRAINED_ALL;
}

/* Only a pristine, terminal receipt with two independently committed
 * sequence numbers can advance to the end of the file phase. A returned
 * zero alone never suffices. This is not FW_INIT_DONE or calibration. */
static int
fig_files_result(int rc, const struct fig_dl_report *r, int terminal,
                 uint64_t cap_sequence, uint16_t cap_txn)
{
    if (rc) return rc<0 ? rc : -EPROTO;
    if (!r) return -EINVAL;
    if (r->first_error) return r->first_error<0 ? r->first_error : -EPROTO;
    if (r->release_error) return r->release_error<0 ? r->release_error : -EPROTO;
    if (terminal<0) return terminal;
    if (terminal!=1 || !cap_sequence || !cap_txn || !r->regdb || !r->bdf ||
        r->attempts!=VENICE_FIG_FRAMES || r->submitted!=VENICE_FIG_FRAMES ||
        r->acknowledged!=VENICE_FIG_FRAMES || r->waits!=VENICE_FIG_FRAMES ||
        r->bytes!=VENICE_FIG_REG_BYTES+VENICE_FIG_ELF_BYTES || r->unresolved ||
        r->cancelled || (r->reply_class!=(r->hw_xpa ? VENICE_FIG_HW_XPA : VENICE_FIG_OK)) ||
        r->radio_off || r->trim || r->caldb || r->indication ||
        r->regdb_sequence<=cap_sequence || r->regdb_sequence-cap_sequence<4u ||
        r->bdf_sequence<=r->regdb_sequence || r->bdf_sequence-r->regdb_sequence<24u ||
        r->last_txn<=cap_txn || (unsigned)(r->last_txn-cap_txn)<VENICE_FIG_FRAMES)
        return -EPROTO;
    return 0;
}

/* The board service must independently hold the endpoint and have completed
 * the required probe and CAP operations. This handoff is an observation of
 * the service's prior work. It cannot construct or supply a power request.
 * A successful observation is revalidated at download lease acquisition. */
struct vfb_receipt {
    uint32_t boot, generation, initial_confirmed;
    uint16_t fulfilled;
    uint64_t cap_ingress, transport_epoch;
    struct fig_progress completion;
};
struct vfb_reader {
    int (*read)(const struct fig_dl_binding *, const struct venice_wlfw_cap_wire *,
                const struct vfc_report *,struct vfb_receipt *);
};
static int venice_fig_board_read(const struct fig_dl_binding *,
    const struct venice_wlfw_cap_wire *, const struct vfc_report *,
    struct vfb_receipt *);

/* Bound to the same linked Fig board owner as fig_download_platform. */
static const struct vfb_reader vfb_service = {
    .read = venice_fig_board_read,
};

static int
vfb_check(const struct vfb_receipt *r,const struct venice_wlfw_cap_wire *w,
          const struct vfc_report *policy,const struct fig_progress *session)
{
    if (!r || !w || !policy || !session || !session->generation || !session->expected ||
        session->first_error || session->issued || session->completed) return -EINVAL;
    if (!r->boot || r->boot==UINT32_MAX || !r->generation || r->generation==UINT32_MAX ||
        !w->epoch || !w->ingress || w->epoch!=r->transport_epoch || w->ingress!=r->cap_ingress ||
        r->completion.generation!=session->generation) return -ESTALE;
    if (r->completion.first_error) return r->completion.first_error<0 ? r->completion.first_error : -EPROTO;
    if (r->initial_confirmed!=15u || !policy->requires_policy ||
        r->fulfilled!=policy->requires_policy || session->expected!=r->completion.expected ||
        fig_progress_check(&r->completion,session->generation)!=FIG_DRAINED_ALL) return -EPROTO;
    return 0;
}

#endif
