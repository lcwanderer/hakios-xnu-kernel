// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Private to one WLFW driver translation unit. Include after the WLFW
 * constants and before venice_mhi_rx_node. No provider registration API. */
#ifndef VENICE_FIG_DOWNLOAD_H
#define VENICE_FIG_DOWNLOAD_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
struct qmi_handle;
struct venice_fig_profile;
struct venice_fig_session;
struct venice_fig_snapshot;
struct fig_download;
struct fig_dl_lease; /* opaque; only the platform service may issue one */

/* Never recycle a boot/generation pair, even when a port or CAP id repeats. */
struct fig_dl_session {
    struct qmi_handle *handle;
    uint32_t boot, generation, service, version, instance;
    uint32_t peer_node, peer_port, local_node, local_port;
    uint16_t cap_txn;
    uint64_t cap_sequence;
};
struct fig_dl_stamp {
    struct fig_dl_session session;
    uint64_t sequence, received_us;
    uint16_t posted_txn;
};
struct fig_dl_path { uint32_t from_node, from_port, to_node, to_port; };
struct fig_dl_slot {
    struct fig_download *active;
    uint32_t boot, last_generation;
};

/* The owner's IO mutex serializes publication, commit and RX. No provider
 * calls that sleep under it. check_locked verifies a live reservation and
 * route, plus cancellation and link health. acquire must exclusively pin
 * both the handle lifetime and the platform service through release. */
struct fig_dl_binding {
    void *context;
    void (*lock)(void *);
    void (*unlock)(void *);
    uint64_t (*clock_us)(void *);
    int (*acquire)(void *,const struct fig_dl_session *,const struct venice_fig_session *,
                   const struct fig_dl_lease **);
    int (*check_locked)(void *,const struct fig_dl_lease *,const struct fig_dl_session *);
    int (*release)(void *,const struct fig_dl_lease *,int);
};

struct fig_dl_lease {
    uint32_t boot, generation;
    struct qmi_handle *handle;
    uint32_t peer_node, peer_port, local_port;
    uint16_t cap_txn;
    uint64_t cap_sequence, transport_epoch;
    bool active;
};

struct fig_board_owner;
static void venice_fig_dl_lock(void *);
static void venice_fig_dl_unlock(void *);
static uint64_t venice_fig_dl_clock_us(void *);
static int venice_fig_dl_acquire(void *, const struct fig_dl_session *,
    const struct venice_fig_session *, const struct fig_dl_lease **);
static int venice_fig_dl_check_locked(void *, const struct fig_dl_lease *,
    const struct fig_dl_session *);
static int venice_fig_dl_release(void *, const struct fig_dl_lease *, int);
static struct fig_board_owner venice_fig_board_owner;

/* Bound Fig (WCN8841 / SM8950) platform lease provider. */
static const struct fig_dl_binding fig_download_platform = {
    .context = &venice_fig_board_owner,
    .lock = venice_fig_dl_lock,
    .unlock = venice_fig_dl_unlock,
    .clock_us = venice_fig_dl_clock_us,
    .acquire = venice_fig_dl_acquire,
    .check_locked = venice_fig_dl_check_locked,
    .release = venice_fig_dl_release,
};

enum fig_dl_step {
    FDL_NEW, FDL_CHECKING, FDL_PREPARED, FDL_COMMITTING, FDL_POSTED,
    FDL_OBSERVED, FDL_RETIRED
};
struct fig_dl_report {
    uint32_t attempts, submitted, acknowledged, bytes, cancelled, waits;
    uint16_t last_txn, indication, reply_class;
    uint64_t regdb_sequence, bdf_sequence;
    int first_error, release_error;
    bool regdb, bdf, unresolved, hw_xpa, radio_off, trim, caldb;
};

/* Worker only. Keep the zeroed state until worker, callback and any
 * concurrent handle release have joined. The run is strictly one-shot. */
static int fig_download_run(struct fig_download *,struct fig_dl_slot *,const struct fig_dl_binding *,
    const struct fig_dl_session *,const struct venice_fig_session *,
    const struct venice_fig_profile *,uint32_t);
static void fig_download_stop(struct fig_download *,int);
/* The following hooks run under the owner's IO lock. The TX hooks bracket
 * exactly one real attempt. Stamp at ingress, not when draining the queue.
 * A nonzero reply error must not reach the generic QMI decoder. */
static int fig_download_prepare_locked(struct fig_dl_slot *,const struct fig_dl_session *,
    struct fig_dl_path,const uint8_t *,size_t);
static int fig_download_post_locked(struct fig_dl_slot *,const struct fig_dl_session *,bool);
static int fig_download_stamp_locked(struct fig_dl_slot *,const struct fig_dl_session *,
    uint64_t,struct fig_dl_stamp *);
static int fig_download_rx_locked(struct fig_dl_slot *,const struct fig_dl_stamp *,
    struct fig_dl_path,const uint8_t *,size_t);
#endif
