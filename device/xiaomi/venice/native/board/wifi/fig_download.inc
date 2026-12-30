// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Include after venice_fig_verify.h. This is an unbound frontend for REGDB
 * and board ELF only. No channel, provider, credential or fallback here. */
#include "fig_download.h"

struct fig_download {
    struct fig_dl_session route;
    struct fig_dl_report report;
    struct fig_dl_slot *slot;
    const struct fig_dl_binding *ops;
    const struct fig_dl_lease *lease;
    struct venice_fig_snapshot *files;
    struct qmi_txn txn;
    struct venice_wlfw_bdf_dl_resp resp;
    enum fig_dl_step step;
    uint32_t started, frame, expected_bytes;
    int terminal; /* 0 active, negative first failure, 1 worker completed */
    uint16_t expected_txn;
    uint64_t captured, post_floor, observed, opened_us, deadline;
    size_t rx_len;
    bool p175_regdb_patched;
};
static inline int
fdl_error(const struct fig_download *d)
{
    int v=__atomic_load_n(&d->terminal,__ATOMIC_ACQUIRE);
    return v>0 ? -EALREADY : v;
}
static inline int
fdl_fail(struct fig_download *d,int rc)
{
    int old=0;
    if (rc>=0) rc=-EIO;
    (void)__atomic_compare_exchange_n(&d->terminal,&old,rc,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    return fdl_error(d);
}
static __attribute__((used)) void
fig_download_stop(struct fig_download *d,int rc)
{
    if (d) (void)fdl_fail(d,rc<0?rc:-ECANCELED);
}
static inline bool
fdl_same(const struct fig_dl_session *a,const struct fig_dl_session *b)
{
    return b && a->boot==b->boot && a->generation==b->generation && a->handle==b->handle &&
        a->service==b->service && a->version==b->version && a->instance==b->instance &&
        a->peer_node==b->peer_node && a->peer_port==b->peer_port &&
        a->local_node==b->local_node && a->local_port==b->local_port &&
        a->cap_txn==b->cap_txn && a->cap_sequence==b->cap_sequence;
}
static inline int
fdl_check_locked(struct fig_download *d)
{
    if (fdl_error(d)) return fdl_error(d);
    if (d->ops!=&fig_download_platform || !d->ops->check_locked || !d->lease || !d->slot || d->slot->active!=d) return fdl_fail(d,-ENXIO);
    int rc=d->ops->check_locked(d->ops->context,d->lease,&d->route);
    if (rc) return fdl_fail(d,rc);
    uint64_t now=d->ops->clock_us(d->ops->context);
    if (d->deadline && (now<d->opened_us || now>=d->deadline)) return fdl_fail(d,-ETIMEDOUT);
    return fdl_error(d);
}
static __attribute__((used)) int
fig_download_prepare_locked(struct fig_dl_slot *slot,const struct fig_dl_session *route,
                            struct fig_dl_path p,const uint8_t *wire,size_t bytes)
{
    struct fig_download *d=slot?slot->active:NULL;
    if (!d || d->step==FDL_RETIRED) return -ENXIO;
    if (!fdl_same(&d->route,route) || p.from_node!=route->local_node ||
        p.from_port!=route->local_port || p.to_node!=route->peer_node ||
        p.to_port!=route->peer_port) return fdl_fail(d,-ESTALE);
    if (fdl_check_locked(d)) return fdl_error(d);
    if (d->step!=FDL_PREPARED || !d->files || !wire || bytes!=d->expected_bytes ||
        bytes>VENICE_FIG_WIRE_MAX || bytes<45u || wire[0]!=QMI_REQUEST ||
        venice_fig_read16(wire+1)!=d->expected_txn || venice_fig_read16(wire+3)!=0x25u ||
        memcmp(wire,d->files->work.wire,bytes)) return fdl_fail(d,-EPROTO);
    if (fdl_check_locked(d)) return fdl_error(d);
    d->report.unresolved=true;
    d->step=FDL_COMMITTING;
    ++d->report.attempts;
    return 0;
}
static __attribute__((used)) int
fig_download_post_locked(struct fig_dl_slot *slot,const struct fig_dl_session *route,bool submitted)
{
    struct fig_download *d=slot?slot->active:NULL;
    if (!d || d->step==FDL_RETIRED) return -ENXIO;
    if (d->step!=FDL_COMMITTING || !fdl_same(&d->route,route)) return fdl_fail(d,-EPROTO);
    /* Even a failed attempt can leave device ownership uncertain. Do not
     * retry this transaction or reclaim any DMA buffers in this frontend. */
    if (!submitted) return fdl_fail(d,-EIO);
    ++d->report.submitted;
    d->post_floor=d->captured;
    d->step=FDL_POSTED;
    return fdl_check_locked(d);
}

static __attribute__((used)) int
fig_download_stamp_locked(struct fig_dl_slot *slot,const struct fig_dl_session *route,
                          uint64_t sequence,struct fig_dl_stamp *stamp)
{
    struct fig_download *d=slot?slot->active:NULL;
    if (stamp) bzero(stamp,sizeof(*stamp));
    if (!d || d->step==FDL_RETIRED) return -ENXIO;
    if (!stamp || !fdl_same(&d->route,route) || sequence<=d->captured ||
        sequence==UINT64_MAX) return fdl_fail(d,-ESTALE);
    if (fdl_check_locked(d)) return fdl_error(d);
    d->captured=sequence;
    stamp->session=d->route;
    stamp->sequence=sequence;
    stamp->received_us=d->ops->clock_us(d->ops->context);
    if (d->step==FDL_POSTED) stamp->posted_txn=d->expected_txn;
    return 0;
}

/* A valid indication is still not a reply to 0x25. Init and calibration
 * cannot be consumed in this phase. Report only the id, never the payload. */
static int
fdl_indication_locked(struct fig_download *d,const uint8_t *p,size_t n)
{
    uint16_t id=venice_fig_read16(p+3);
    d->report.indication=id;
    unsigned seen=0;
    for (size_t off=QMI_HEADER_SIZE;off<n;) {
        if (n-off<3) return fdl_fail(d,-EPROTO);
        unsigned tag=p[off];
        size_t len=venice_fig_read16(p+off+1);
        off+=3;
        if (len>n-off || tag<16u || tag>18u || (seen & (1u<<tag))) return fdl_fail(d,-EPROTO);
        seen|=1u<<tag;
        if (id==VENICE_WLFW_MSG_PIN_RES) {
            if (len!=4u) return fdl_fail(d,-EPROTO);
        } else if (id==VENICE_WLFW_MSG_INIT_DONE) {
            if (len!=(tag==16u?4u:tag==17u?2u:8u)) return fdl_fail(d,-EPROTO);
        } else if (id==VENICE_WLFW_MSG_CAL_DONE) {
            if (tag!=16u || len!=8u) return fdl_fail(d,-EPROTO);
        } else return fdl_fail(d,-EPROTO);
        off+=len;
    }
    return fdl_fail(d,-ECANCELED);
}

/* The OEM checks hardware config only after consuming the final segment.
 * config == 1 skips the PA call and Radio OFF, records CalDB=false, and
 * absent XO skips trim. It describes this file result only. It neither
 * authorizes hardware operations nor advances a firmware stage.
 * Call under the IO lock, after normal ownership and peer validation. */
static bool
fdl_last_bdf_locked(const struct fig_download *d)
{
    enum { last=VENICE_FIG_FRAMES-1u, segment=last-4u,
           remaining=VENICE_FIG_ELF_BYTES-segment*VENICE_WLFW_BDF_CHUNK_MAX };
    _Static_assert(last==27 && segment==23 && remaining==5852,"recheck Fig ELF layout");
    if (!d->files || !d->lease || d->frame!=last || !d->report.unresolved ||
        d->report.attempts!=last+1u || d->report.submitted!=last+1u ||
        d->report.acknowledged!=last || !d->report.regdb || d->report.bdf ||
        d->report.regdb_sequence<=d->route.cap_sequence ||
        d->report.regdb_sequence>=d->observed || d->report.bdf_sequence ||
        d->report.bytes!=VENICE_FIG_REG_BYTES+VENICE_FIG_ELF_BYTES-remaining ||
        d->expected_bytes!=remaining+45u) return false;
    const struct venice_wlfw_bdf_dl_req *r=&d->files->work.req;
    return r->bdf_type_valid==1 && r->bdf_type==VENICE_WLFW_BDF_TYPE_ELF &&
           r->seg_id_valid==1 && r->seg_id==segment && r->end_valid==1 && r->end==1 &&
           r->total_size_valid==1 && r->total_size==remaining &&
           r->data_valid==1 && r->data_len==remaining;
}

static __attribute__((used)) int
fig_download_rx_locked(struct fig_dl_slot *slot,const struct fig_dl_stamp *stamp,
                       struct fig_dl_path p,const uint8_t *wire,size_t n)
{
    struct fig_download *d=slot?slot->active:NULL;
    if (!d || d->step==FDL_RETIRED) return -ENXIO;
    if (fdl_error(d)) return fdl_error(d);
    if (!stamp || !fdl_same(&d->route,&stamp->session) ||
        p.from_node!=d->route.peer_node || p.from_port!=d->route.peer_port ||
        p.to_node!=d->route.local_node || p.to_port!=d->route.local_port ||
        stamp->sequence<=d->observed || stamp->sequence>d->captured) return fdl_fail(d,-ESTALE);
    if (!wire || n<7u || venice_fig_read16(wire+5)!=n-7u) return fdl_fail(d,-EPROTO);
    if (wire[0]==QMI_INDICATION) return fdl_indication_locked(d,wire,n);
    if (d->step!=FDL_POSTED || stamp->posted_txn!=d->expected_txn ||
        stamp->sequence<=d->post_floor || stamp->received_us<d->opened_us ||
        stamp->received_us>=d->deadline) return fdl_fail(d,-ESTALE);
    if (fdl_check_locked(d)) return fdl_error(d);
    struct venice_fig_envelope meta={.from_node=p.from_node,.from_port=p.from_port,
        .to_node=p.to_node,.to_port=p.to_port,.expected_local=d->route.local_port,
        .expected_txn=d->expected_txn,.pending=true,.in_time=true,.healthy=true};
    enum venice_fig_result kind=venice_fig_check_reply(&meta,wire,n);
    d->report.reply_class=(uint16_t)kind;
    d->report.hw_xpa=kind==VENICE_FIG_HW_XPA;
    d->report.radio_off=kind==VENICE_FIG_RADIO_OFF;
    d->report.trim=kind==VENICE_FIG_TRIM;
    d->report.caldb=kind==VENICE_FIG_CALDB;
    /* The strict wire classifier requires a unique result TLV, no trim
     * and the entire 64-bit config equal to 1. Recheck the decoded
     * transaction independently in the worker before committing progress. */
    if (kind!=VENICE_FIG_OK &&
        !(kind==VENICE_FIG_HW_XPA && n==25u && fdl_last_bdf_locked(d)))
        return fdl_fail(d,kind==VENICE_FIG_REJECTED?-EIO:-EPROTO);
    d->observed=stamp->sequence;
    d->rx_len=n;
    d->step=FDL_OBSERVED;
    return fdl_error(d);
}

/* Build the request using v72's EI. First verify the normalized reference
 * label used by its SHA-256 list. The actual on-wire id comes exclusively
 * from qmi_txn_init. prepare_locked compares the transport copy in full. */
static int
fdl_frame(struct fig_download *d,uint32_t file_id,uint32_t index)
{
    if (index>=VENICE_FIG_FRAMES || file_id!=255u) return -EINVAL;
    bool reg=index<4u;
    uint32_t seg=reg?index:index-4u;
    uint32_t image_bytes=reg?VENICE_FIG_REG_BYTES:VENICE_FIG_ELF_BYTES;
    uint32_t offset=seg*VENICE_WLFW_BDF_CHUNK_MAX;
    const uint8_t *data=reg?d->files->reg:d->files->elf;
    uint8_t digest[32]={0};
    const uint8_t *file_pin=reg
        ?(d->p175_regdb_patched?venice_p175_regdb_out_sha:venice_fig_files_sha[0])
        :venice_fig_files_sha[1];
    if (offset>=image_bytes || !venice_fig_sha(data,image_bytes,digest,file_pin))
        return -EIO;
    uint32_t rem=image_bytes-offset;
    uint32_t chunk=rem>VENICE_WLFW_BDF_CHUNK_MAX?VENICE_WLFW_BDF_CHUNK_MAX:rem;
    struct venice_fig_work *w=&d->files->work;
    bzero(w,sizeof(*w));
    struct venice_wlfw_bdf_dl_req *r=&w->req;
    r->valid=r->file_id_type_valid=r->total_size_valid=r->seg_id_valid=1;
    r->data_valid=r->end_valid=r->bdf_type_valid=1;
    r->file_id_type=(int32_t)file_id;
    r->total_size=rem;
    r->seg_id=seg;
    r->data_len=chunk;
    memcpy(r->data,data+offset,chunk);
    r->end=chunk==rem;
    r->bdf_type=reg?VENICE_WLFW_BDF_TYPE_REGDB:VENICE_WLFW_BDF_TYPE_ELF;
    int n=hakios_qmi_encode(QMI_REQUEST,VENICE_WLFW_MSG_BDF_DL,(uint16_t)(index+1u),
        venice_wlfw_bdf_dl_req_ei,r,w->wire,sizeof(w->wire));
    const uint8_t *frame_pin=(reg && d->p175_regdb_patched)
        ?venice_p175_regdb_frames_sha[index]:venice_fig_frames_sha[index];
    if (n!=(int)(45u+chunk) || !venice_fig_sha(w->wire,(size_t)n,digest,
        frame_pin)) return -EIO;
    return n;
}
static void
fdl_cancel(struct fig_download *d)
{
    qmi_txn_cancel(&d->txn);
    ++d->report.cancelled;
}

/* One allocation by QMI, one send attempt, one terminal consumer. The RX
 * observer can finish before send returns. Only the worker commits progress. */
static int
fdl_exchange(struct fig_download *d,uint32_t file_id,uint32_t index,uint32_t ms)
{
    const struct fig_dl_binding *ops=d->ops;
    void *context=ops->context;
    struct qmi_handle *qmi=d->route.handle;
    int n=fdl_frame(d,file_id,index);
    if (n<0) return fdl_fail(d,n);
    if (fdl_error(d)) return fdl_error(d);
    bzero(&d->resp,sizeof(d->resp));
    int rc=qmi_txn_init(qmi,&d->txn,venice_wlfw_bdf_dl_resp_ei,&d->resp);
    if (rc<0) return fdl_fail(d,rc);
    struct venice_fig_work *w=&d->files->work;
    ops->lock(context);
    uint64_t now=ops->clock_us(context);
    if (d->step!=FDL_CHECKING || !d->txn.id || d->txn.id<=d->report.last_txn ||
        d->txn.id==UINT16_MAX || now>UINT64_MAX-(uint64_t)ms*1000u ||
        d->report.acknowledged!=index) (void)fdl_fail(d,-ESTALE);
    if (!fdl_check_locked(d)) {
        d->opened_us=now;
        d->deadline=now+(uint64_t)ms*1000u;
        d->expected_txn=d->report.last_txn=d->txn.id;
        d->expected_bytes=(uint32_t)n;
        d->frame=index;
        d->rx_len=0;
        w->wire[1]=(uint8_t)d->txn.id;
        w->wire[2]=(uint8_t)(d->txn.id>>8);
        d->step=FDL_PREPARED;
    }
    ops->unlock(context);
    if (fdl_error(d)) { fdl_cancel(d); return fdl_error(d); }
    /* Use the connected service. The TX guard separately checks the
     * selected peer and the sender's current local port. */
    rc=qmi_send_request(qmi,NULL,&d->txn,VENICE_WLFW_MSG_BDF_DL,0x1826u,
        venice_wlfw_bdf_dl_req_ei,&w->req);
    ops->lock(context);
    if (rc) (void)fdl_fail(d,rc);
    if ((d->step!=FDL_POSTED && d->step!=FDL_OBSERVED) ||
        !d->txn.sent || d->txn.message!=VENICE_WLFW_MSG_BDF_DL ||
        d->txn.node!=d->route.peer_node || d->txn.port!=d->route.peer_port ||
        d->report.submitted!=index+1u) (void)fdl_fail(d,-EPROTO);
    if (d->step==FDL_COMMITTING || (!rc && d->step==FDL_PREPARED)) d->report.unresolved=true;
    (void)fdl_check_locked(d);
    now=ops->clock_us(context);
    if (now<d->opened_us || now>=d->deadline) (void)fdl_fail(d,-ETIMEDOUT);
    uint64_t left=fdl_error(d)?0:d->deadline-now;
    ops->unlock(context);
    if (!left || fdl_error(d)) { fdl_cancel(d); return fdl_error(d); }
    ++d->report.waits;
    int received=hakios_qmi_txn_wait_ms(&d->txn,(left+999u)/1000u);
    /* wait always consumes; never follow with cancel or a second wait. */
    ops->lock(context);
    if (received<0) (void)fdl_fail(d,received);
    bool common=d->report.reply_class==VENICE_FIG_OK && !d->resp.config_valid;
    bool xpa=d->report.reply_class==VENICE_FIG_HW_XPA && d->report.hw_xpa &&
        d->rx_len==25u && d->resp.config_valid==1 && d->resp.config==1u &&
        fdl_last_bdf_locked(d);
    if (d->step!=FDL_OBSERVED || d->frame!=index || !d->rx_len ||
        received!=(int)d->rx_len || d->resp.resp.result || d->resp.resp.error ||
        d->resp.trim_valid || (!common && !xpa))
        (void)fdl_fail(d,-EPROTO);
    if (!fdl_check_locked(d)) {
        d->report.unresolved=false;
        ++d->report.acknowledged;
        d->report.bytes+=d->expected_bytes-45u;
        if (index==3u) {
            d->report.regdb=true;
            d->report.regdb_sequence=d->observed;
        } else if (index==27u) {
            d->report.bdf=true;
            d->report.bdf_sequence=d->observed;
        }
        d->deadline=0;
        d->step=FDL_CHECKING;
    }
    ops->unlock(context);
    return fdl_error(d);
}

static bool
fdl_route_valid(const struct fig_dl_session *s)
{
    return s && s->handle && s->boot && s->boot!=UINT32_MAX && s->generation &&
        s->generation!=UINT32_MAX && s->service==0x45u && s->version==1u &&
        s->instance!=UINT32_MAX && s->peer_node==7u && s->peer_port==1u &&
        s->local_node==1u && s->local_port && s->local_port<0xfffffffeu &&
        s->cap_txn && s->cap_txn<UINT16_MAX-VENICE_FIG_FRAMES &&
        s->cap_sequence && s->cap_sequence<UINT64_MAX-VENICE_FIG_FRAMES;
}
static int
fdl_worker(struct fig_download *d,struct fig_dl_slot *slot,const struct fig_dl_binding *ops,
    const struct fig_dl_session *route,const struct venice_fig_session *s,
    struct venice_fig_snapshot *files,const struct venice_fig_profile *profile,uint32_t ms)
{
    uint32_t id=0;
    if (!slot || ops!=&fig_download_platform || !ops->context || !ops->acquire || !ops->release || !ops->clock_us ||
        !ops->check_locked || !ops->lock || !ops->unlock) return fdl_fail(d,-ENXIO);
    if (!fdl_route_valid(route) || !files || !venice_fig_resolve(profile,&id) ||
        !ms || ms>10000u) return fdl_fail(d,-EINVAL);
    d->route=*route;
    d->p175_regdb_patched=s->p175_regdb_patched;
    d->report.last_txn=route->cap_txn;
    d->captured=d->observed=route->cap_sequence;
    d->slot=slot;
    d->ops=ops;
    /* The same slot must persist across connection attempts. A failed
     * session is consumed too, even if no transfer was attempted. */
    ops->lock(ops->context);
    if (slot->active || (slot->boot && slot->boot!=route->boot) ||
        route->generation<=slot->last_generation) (void)fdl_fail(d,-ESTALE);
    bool claimed=false;
    if (!fdl_error(d)) {
        claimed=true;
        slot->boot=route->boot;
        slot->last_generation=route->generation;
        d->step=FDL_CHECKING;
        d->files=files;
        slot->active=d;
    }
    ops->unlock(ops->context);
    if (!claimed) return fdl_error(d);
    const struct fig_dl_lease *lease=NULL;
    int rc=fdl_error(d);
    if (!rc) rc=ops->acquire(ops->context,&d->route,s,&lease);
    ops->lock(ops->context);
    d->lease=lease;
    if (rc || !lease) (void)fdl_fail(d,rc?rc:-ENXIO);
    (void)fdl_check_locked(d);
    ops->unlock(ops->context);
    if (!fdl_error(d)) {
        struct venice_fig_summary *sum=&files->digest;
        if (venice_fig_summarize_pins(profile,files->reg,sizeof(files->reg),files->elf,
                sizeof(files->elf),&files->work,sum,
                d->p175_regdb_patched?venice_p175_regdb_out_sha:NULL,
                d->p175_regdb_patched?venice_p175_regdb_frames_sha:NULL)!=VENICE_FIG_OK ||
            sum->count!=VENICE_FIG_FRAMES) (void)fdl_fail(d,-EIO);
    }
    for (uint32_t i=0;i<VENICE_FIG_FRAMES && !fdl_error(d);++i)
        if (fdl_exchange(d,id,i,ms)) break;
    ops->lock(ops->context);
    if (slot->active!=d || d->step!=FDL_CHECKING || !d->report.regdb || !d->report.bdf ||
        d->report.acknowledged!=VENICE_FIG_FRAMES || d->report.unresolved ||
        d->report.bytes!=VENICE_FIG_REG_BYTES+VENICE_FIG_ELF_BYTES)
        (void)fdl_fail(d,-EPROTO);
    (void)fdl_check_locked(d);
    /* Disable callbacks before dropping the file reference or lease.
     * Keep the slot occupied through release, so a new owner cannot overlap. */
    d->step=FDL_RETIRED;
    d->lease=NULL;
    ops->unlock(ops->context);
    bzero(&files->work,sizeof(files->work));
    if (lease) {
        d->report.release_error=ops->release(ops->context,lease,fdl_error(d));
        if (d->report.release_error) (void)fdl_fail(d,d->report.release_error);
    }
    ops->lock(ops->context);
    if (slot->active==d) slot->active=NULL;
    d->files=NULL;
    int old=0;
    (void)__atomic_compare_exchange_n(&d->terminal,&old,1,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    d->report.first_error=old;
    ops->unlock(ops->context);
    return old;
}

static __attribute__((used)) int
fig_download_run(struct fig_download *d,struct fig_dl_slot *slot,const struct fig_dl_binding *ops,
    const struct fig_dl_session *route,const struct venice_fig_session *session,
    const struct venice_fig_profile *profile,uint32_t ms)
{
    if (!d) return -EINVAL;
    if (__atomic_exchange_n(&d->started,1u,__ATOMIC_ACQ_REL)) return -EALREADY;
    bzero(&d->report,sizeof(d->report));
    /* Current v72 ends with VFC_NO_PROVIDER and remains blocked. Evidence
     * of drained work alone never substitutes for a provider-held lease. */
    int rc;
    if (ops!=&fig_download_platform || !ops->acquire || !session || !session->buf || !fdl_route_valid(route) || session->issue ||
        session->no_provider || session->missing || session->policy!=VFC_CLASSIFIED ||
        !session->cal_zero || !session->board || !session->matched || !session->files ||
        session->groups!=VFC_RAILS || session->fields!=8u ||
        !session->features || !session->aux || !session->encoded || !session->ucode_checked ||
        (session->guard!=FIG_WLAN_ALLOWED && session->guard!=FIG_WLAN_ABSENT) ||
        session->gen!=(((uint64_t)route->local_port<<16)|route->cap_txn) ||
        fig_progress_check(&session->progress,session->gen)!=FIG_DRAINED_ALL)
        rc=fdl_fail(d,-ENXIO);
    else rc=fdl_worker(d,slot,ops,route,session,session->buf,profile,ms);
    d->report.first_error=rc;
    return rc;
}
