// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Adapted from the v23 in-memory writeback fixture. Synthetic workload
 * classes replace process names. All tests use anonymous records. */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(e) do { \
	if (!(e)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #e); \
		exit(1); \
	} \
} while (0)

#define V23_ASYNC_KICK_BLKS 256u
#define V23_MAX_VNODES 8

struct v23_vnode {
	uint64_t ino;
	uint64_t dirty_blks_pending;
	uint64_t n_write_gen;
	uint64_t n_flushed_gen;
	uint64_t n_cow_gen;
	uint64_t n_cow_pushed_gen;
	uint64_t n_dirty_blk;
	uint64_t n_push_blk;
	uint32_t n_mmap_w;
	uint32_t n_force_msync;
	uint64_t pushes;
	int      inject_push_err;
};

struct v23_mount {
	struct v23_vnode vnodes[V23_MAX_VNODES];
	int      nvnodes;
	bool     cow_enabled;
	bool     stopping;
	bool     quiesced;
	bool     broken;
	bool     bg_async_fsync;
	bool     commit_offload;
	bool     dirty;
	bool     sync_commit_req;
	bool     bg_commit_req;
	uint32_t bg_yields;
	uint64_t dirty_seq;
	uint64_t durable_dirty_seq;
	uint64_t data_gen;
	uint64_t data_flushed_gen;
	uint64_t cow_remaps_since_push;
	uint64_t cow_push_epoch;
	uint64_t sync_push_req_gen;
	uint64_t sync_push_done_gen;
	uint64_t offload_push_reqs;
	uint64_t bg_async_fsyncs;
	uint64_t n_pushall;
	uint64_t n_cow_push;
	uint64_t n_commits;
	uint64_t p0_max_ino;
	uint64_t p0_max_blk;
	uint64_t p0_bg_us;
	uint64_t p0_age_us;
	uint64_t p0_cow_us;
	uint64_t async_kicks;
	int      push_error;
	int      inject_commit_err;
	int      sync_req_inject_after_vnode; /* -1 = disabled */
	bool     last_cycle_was_sync;
};

#define V23_P0_OTHER 0u
#define V23_P0_BG    1u
#define V23_P0_AGE   2u

static inline void
gen_adv(uint64_t *slot, uint64_t target)
{
	uint64_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
	while (cur < target) {
		if (__atomic_compare_exchange_n(slot, &cur, target, false,
		    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			break;
		}
	}
}

static bool
v23_need_push_now(bool has_data, bool do_bg, uint64_t snap_pg, uint64_t done_pg,
    bool sync_req, bool stopping, bool quiesced)
{
	bool force_push_now = stopping || quiesced;

	if (do_bg || (snap_pg > done_pg) || force_push_now) {
		return true;
	}
	if (sync_req) {
		return false;
	}
	return has_data;
}

static int
sim_push_vnode(struct v23_mount *m, struct v23_vnode *vn, bool is_phase0)
{
	if (vn->inject_push_err != 0) {
		vn->n_force_msync = 1u;
		return vn->inject_push_err;
	}
	uint64_t pb0 = vn->n_push_blk;
	uint64_t pushed = vn->dirty_blks_pending;
	vn->n_push_blk += pushed;
	vn->dirty_blks_pending = 0u;
	vn->pushes++;
	if (is_phase0) {
		uint64_t dblk = vn->n_push_blk - pb0;
		if (dblk > m->p0_max_blk) {
			m->p0_max_blk = dblk;
			m->p0_max_ino = vn->ino;
		}
	}
	__atomic_store_n(&vn->n_dirty_blk, 0u, __ATOMIC_RELEASE);
	gen_adv(&vn->n_flushed_gen, vn->n_write_gen);
	gen_adv(&vn->n_cow_pushed_gen, vn->n_cow_gen);
	return 0;
}

static int
sim_commit_target(struct v23_mount *m, bool push, uint32_t p0_kind, bool yield_on_sync, bool *yielded_out)
{
	uint64_t dgen = __atomic_load_n(&m->data_gen, __ATOMIC_ACQUIRE);
	uint64_t cow_remaps = __atomic_load_n(&m->cow_remaps_since_push, __ATOMIC_ACQUIRE);
	bool cow_need = m->cow_enabled && (cow_remaps != m->cow_push_epoch);
	bool eff_force = push && (m->stopping || m->quiesced);
	bool cow_only = cow_need && !push && !eff_force;
	bool need_push = push || eff_force || cow_need;

	if (yielded_out != NULL) {
		*yielded_out = false;
	}
	if (need_push) {
		int seen = 0;
		bool can_yield = yield_on_sync && !eff_force && !cow_only;
		uint64_t fake_us = 100u;

		if (cow_only) {
			m->n_cow_push++;
		} else {
			m->n_pushall++;
		}
		for (int i = 0; i < m->nvnodes; i++) {
			struct v23_vnode *vn = &m->vnodes[i];
			bool cow_dirty = (vn->n_cow_gen != vn->n_cow_pushed_gen);
			bool wdirty = (vn->n_write_gen != vn->n_flushed_gen);

			if (can_yield && __atomic_load_n(&m->sync_commit_req, __ATOMIC_ACQUIRE)) {
				if (cow_only) {
					m->p0_cow_us += fake_us;
				} else if (p0_kind == V23_P0_BG) {
					m->p0_bg_us += fake_us;
				} else if (p0_kind == V23_P0_AGE) {
					m->p0_age_us += fake_us;
				}
				if (yielded_out != NULL) {
					*yielded_out = true;
				}
				return 0;
			}
			if (cow_only ? !cow_dirty : (!cow_dirty && !wdirty)) {
				continue;
			}
			int pe = sim_push_vnode(m, vn, true);
			fake_us += 50u;
			if (pe != 0) {
				m->push_error = pe;
				return pe;
			}
			if (m->sync_req_inject_after_vnode == seen) {
				m->sync_req_inject_after_vnode = -1;
				__atomic_store_n(&m->sync_commit_req, true, __ATOMIC_RELEASE);
			}
			seen++;
		}
		if (cow_only) {
			m->p0_cow_us += fake_us;
		} else if (p0_kind == V23_P0_BG) {
			m->p0_bg_us += fake_us;
		} else if (p0_kind == V23_P0_AGE) {
			m->p0_age_us += fake_us;
		}
		if (!cow_only) {
			gen_adv(&m->data_flushed_gen, dgen);
		}
		gen_adv(&m->cow_push_epoch, cow_remaps);
		if (!cow_only) {
			m->push_error = 0;
		}
	}
	if (m->push_error != 0) {
		return m->push_error;
	}
	if (m->inject_commit_err != 0) {
		m->broken = true;
		return m->inject_commit_err;
	}
	if (m->dirty) {
		m->dirty = false;
		m->n_commits++;
	}
	gen_adv(&m->durable_dirty_seq, m->dirty_seq);
	return 0;
}

static int
sim_committer_step(struct v23_mount *m, bool bg_due, bool age_due)
{
	bool has_data = m->data_gen != m->data_flushed_gen;
	bool sync_req = __atomic_load_n(&m->sync_commit_req, __ATOMIC_ACQUIRE);
	bool do_now = sync_req;
	bool do_bg = !do_now && m->bg_commit_req && bg_due && !m->broken;
	bool do_age = !do_now && !do_bg && (m->dirty || has_data) && age_due && !m->broken;

	if (!do_now && !do_bg && !do_age) {
		return 0;
	}
	bool force_push_now = m->stopping || m->quiesced;
	bool clear_bg = (do_bg || force_push_now || (do_age && has_data));
	if (sync_req) {
		__atomic_store_n(&m->sync_commit_req, false, __ATOMIC_RELEASE);
	}
	if (clear_bg) {
		m->bg_commit_req = false;
	}
	bool need_push_now = v23_need_push_now(has_data, do_bg, m->sync_push_req_gen,
	    m->sync_push_done_gen, sync_req, m->stopping, m->quiesced);
	uint32_t p0_kind = do_bg ? V23_P0_BG : (do_age ? V23_P0_AGE : V23_P0_OTHER);
	bool yield_on_sync = (do_bg || do_age) && !sync_req && !force_push_now &&
	    (m->sync_push_req_gen <= m->sync_push_done_gen) && (m->bg_yields < 2u);
	bool yielded = false;
	int err = sim_commit_target(m, need_push_now, p0_kind, yield_on_sync, &yielded);
	if (yielded && err == 0) {
		m->bg_yields++;
		if (clear_bg) {
			m->bg_commit_req = true;
		}
		m->last_cycle_was_sync = false;
		return 0;
	}
	if (do_bg || do_age) {
		m->bg_yields = 0u;
	}
	m->last_cycle_was_sync = sync_req;
	if (err == 0 && need_push_now && m->sync_push_req_gen > m->sync_push_done_gen) {
		m->sync_push_done_gen = m->sync_push_req_gen;
	}
	return err;
}

static int
sim_fsync_vnode_and_commit(struct v23_mount *m, int vidx, bool background, bool is_fullfsync)
{
	struct v23_vnode *vn = &m->vnodes[vidx];
	bool vdirty = (vn->n_write_gen != vn->n_flushed_gen ||
	    vn->n_cow_gen != vn->n_cow_pushed_gen || vn->n_mmap_w != 0u || vn->n_force_msync != 0u);
	if (!m->dirty && !vdirty) {
		return 0;
	}
	bool bg_daemon = !m->quiesced && !m->stopping && !m->broken &&
	    vn->n_mmap_w == 0u && vn->n_force_msync == 0u && background;
	if (bg_daemon && !is_fullfsync && m->bg_async_fsync) {
		m->bg_commit_req = true;
		m->bg_async_fsyncs++;
		return 0;
	}
	/* [v23] Push caller's own vnode,
	 * then offload metadata+cow_only commit to rw_committer (need_push_now=false). */
	if (vdirty) {
		int pe = sim_push_vnode(m, vn, false);
		if (pe != 0) {
			return pe;
		}
	}
	__atomic_store_n(&m->sync_commit_req, true, __ATOMIC_RELEASE);
	return sim_committer_step(m, false, false);
}

static bool
sim_write_async_kick(struct v23_mount *m, struct v23_vnode *vn, uint64_t wr_blk, bool io_sync)
{
	__atomic_fetch_add(&vn->dirty_blks_pending, wr_blk, __ATOMIC_RELAXED);
	__atomic_fetch_add(&vn->n_write_gen, 1u, __ATOMIC_RELEASE);
	__atomic_fetch_add(&m->data_gen, 1u, __ATOMIC_RELEASE);
	if (io_sync) {
		(void)sim_push_vnode(m, vn, false);
		return false;
	}
	if (__atomic_load_n(&vn->n_mmap_w, __ATOMIC_ACQUIRE) == 0u &&
	    __atomic_load_n(&vn->n_force_msync, __ATOMIC_ACQUIRE) == 0u &&
	    !m->stopping && !m->broken && !m->quiesced) {
		uint64_t acc = __atomic_fetch_add(&vn->n_dirty_blk, wr_blk, __ATOMIC_RELAXED) + wr_blk;
		if (acc >= V23_ASYNC_KICK_BLKS &&
		    __atomic_exchange_n(&vn->n_dirty_blk, 0u, __ATOMIC_ACQ_REL) >= V23_ASYNC_KICK_BLKS) {
			__atomic_fetch_add(&m->async_kicks, 1u, __ATOMIC_RELAXED);
			/* Intentionally do NOT advance n_flushed_gen or n_cow_pushed_gen! */
			return true;
		}
	}
	return false;
}

struct race_ctx {
	struct v23_mount *m;
	struct v23_vnode *vn;
	volatile int      arrived;
	volatile int      go;
	uint64_t          kicks;
};

static void *
race_writer(void *arg)
{
	struct race_ctx *rc = arg;
	struct v23_vnode *vn = rc->vn;

	__atomic_fetch_add(&rc->arrived, 1, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&rc->go, __ATOMIC_ACQUIRE)) {
		sched_yield();
	}
	/* All 4 threads add 256 first, then race simultaneously on the exchange(0) gate. */
	uint64_t acc = __atomic_fetch_add(&vn->n_dirty_blk, 256u, __ATOMIC_RELAXED) + 256u;
	__atomic_fetch_add(&rc->arrived, 1, __ATOMIC_RELEASE);
	while (__atomic_load_n(&rc->arrived, __ATOMIC_ACQUIRE) < 8) {
		sched_yield();
	}
	if (acc >= V23_ASYNC_KICK_BLKS &&
	    __atomic_exchange_n(&vn->n_dirty_blk, 0u, __ATOMIC_ACQ_REL) >= V23_ASYNC_KICK_BLKS) {
		__atomic_fetch_add(&rc->m->async_kicks, 1u, __ATOMIC_RELAXED);
		__atomic_fetch_add(&rc->kicks, 1u, __ATOMIC_RELAXED);
	}
	return NULL;
}

static void
mount_reset(struct v23_mount *m)
{
	memset(m, 0, sizeof(*m));
	m->cow_enabled = true;
	m->bg_async_fsync = true;
	m->commit_offload = true;
	m->sync_req_inject_after_vnode = -1;
}

int
main(void)
{
	struct v23_mount m;


	/* cow_only fires (not bypassed by cow_remap_pending) */
	CHECK(!v23_need_push_now(true,  false, 5, 5, true,  false, false));
	CHECK( v23_need_push_now(false, true,  5, 5, true,  false, false));
	CHECK( v23_need_push_now(false, false, 6, 5, true,  false, false));
	CHECK( v23_need_push_now(false, false, 5, 5, true,  true,  false));
	CHECK( v23_need_push_now(false, false, 5, 5, true,  false, true));
	CHECK( v23_need_push_now(true,  false, 5, 5, false, false, false));

	mount_reset(&m);
	m.nvnodes = 2;
	m.vnodes[0] = (struct v23_vnode){ .ino = 1, .dirty_blks_pending = 4096, .n_write_gen = 1 };
	m.vnodes[1] = (struct v23_vnode){ .ino = 3, .dirty_blks_pending = 8, .n_write_gen = 1, .n_cow_gen = 1 };
	m.data_gen = 2;
	m.cow_remaps_since_push = 1;
	m.dirty = true;
	m.dirty_seq = 1;
	__atomic_store_n(&m.sync_commit_req, true, __ATOMIC_RELEASE);
	CHECK(sim_committer_step(&m, false, false) == 0);
	CHECK(m.n_cow_push == 1u && m.n_pushall == 0u);
	CHECK(m.vnodes[0].pushes == 0u && m.vnodes[0].n_flushed_gen == 0u); /* unrelated work skipped */
	CHECK(m.vnodes[1].pushes == 1u && m.vnodes[1].n_cow_pushed_gen == 1u);
	CHECK(m.data_flushed_gen == 0u && m.cow_push_epoch == 1u);
	CHECK(m.p0_cow_us > 0u && m.p0_bg_us == 0u && m.p0_age_us == 0u);
	CHECK(m.p0_max_ino == 3u && m.p0_max_blk == 8u);
	CHECK(m.durable_dirty_seq == 1u);

	/* background work F_FULLFSYNC pushes ONLY its own vnode, zero full-volume pushall */
	mount_reset(&m);
	m.nvnodes = 3;
	m.vnodes[0] = (struct v23_vnode){ .ino = 1, .dirty_blks_pending = 4096, .n_write_gen = 1 };
	m.vnodes[1] = (struct v23_vnode){ .ino = 2, .dirty_blks_pending = 2048, .n_write_gen = 1 };
	m.vnodes[2] = (struct v23_vnode){ .ino = 3, .dirty_blks_pending = 12, .n_write_gen = 1 };
	m.data_gen = 3;
	m.dirty = true;
	m.dirty_seq = 2;
	CHECK(sim_fsync_vnode_and_commit(&m, 2, true, true) == 0);
	CHECK(m.n_pushall == 0u && m.offload_push_reqs == 0u && m.bg_async_fsyncs == 0u);
	CHECK(m.vnodes[0].pushes == 0u && m.vnodes[1].pushes == 0u);
	CHECK(m.vnodes[2].pushes == 1u && m.vnodes[2].n_flushed_gen == 1u);
	CHECK(m.durable_dirty_seq == 2u);

	/* Error propagation on bg_daemon F_FULLFSYNC (error propagation) */
	mount_reset(&m);
	m.nvnodes = 1;
	m.vnodes[0] = (struct v23_vnode){ .ino = 3, .dirty_blks_pending = 12, .n_write_gen = 1, .inject_push_err = EIO };
	m.dirty = true;
	m.dirty_seq = 1;
	CHECK(sim_fsync_vnode_and_commit(&m, 0, true, true) == EIO);
	CHECK(m.durable_dirty_seq == 0u && m.vnodes[0].n_flushed_gen == 0u && m.vnodes[0].n_force_msync == 1u);

	mount_reset(&m);
	m.nvnodes = 1;
	m.vnodes[0] = (struct v23_vnode){ .ino = 3, .dirty_blks_pending = 12, .n_write_gen = 1 };
	m.dirty = true;
	m.dirty_seq = 1;
	m.inject_commit_err = EIO;
	CHECK(sim_fsync_vnode_and_commit(&m, 0, true, true) == EIO);
	CHECK(m.broken && m.durable_dirty_seq == 0u);

	/* Plain fsync(2) from bg_daemon still uses bounded async coalescing */
	mount_reset(&m);
	m.nvnodes = 1;
	m.vnodes[0] = (struct v23_vnode){ .ino = 3, .dirty_blks_pending = 4, .n_write_gen = 1 };
	m.dirty = true;
	m.dirty_seq = 1;
	CHECK(sim_fsync_vnode_and_commit(&m, 0, true, false) == 0);
	CHECK(m.bg_async_fsyncs == 1u && m.bg_commit_req);

	/* sync_req priority over do_bg/do_age & rm_bg_commit_req preserved */
	mount_reset(&m);
	m.nvnodes = 1;
	m.vnodes[0] = (struct v23_vnode){ .ino = 1, .dirty_blks_pending = 100, .n_write_gen = 1 };
	m.data_gen = 1;
	m.dirty = true;
	m.dirty_seq = 1;
	m.bg_commit_req = true;
	__atomic_store_n(&m.sync_commit_req, true, __ATOMIC_RELEASE);
	CHECK(sim_committer_step(&m, true, true) == 0);
	CHECK(m.last_cycle_was_sync && m.n_pushall == 0u && m.durable_dirty_seq == 1u);
	CHECK(m.bg_commit_req && m.data_flushed_gen == 0u); /* preserved for next cycle! */
	CHECK(sim_committer_step(&m, true, true) == 0);
	CHECK(!m.last_cycle_was_sync && m.n_pushall == 1u && m.data_flushed_gen == 1u);
	CHECK(!m.bg_commit_req && m.p0_bg_us > 0u);

	/* mid-Phase-0 do_bg yields to arriving sync_req, then resumes cleanly */
	mount_reset(&m);
	m.nvnodes = 2;
	m.vnodes[0] = (struct v23_vnode){ .ino = 1, .dirty_blks_pending = 64, .n_write_gen = 1 };
	m.vnodes[1] = (struct v23_vnode){ .ino = 2, .dirty_blks_pending = 64, .n_write_gen = 1 };
	m.data_gen = 2;
	m.dirty = true;
	m.dirty_seq = 1;
	m.bg_commit_req = true;
	m.sync_req_inject_after_vnode = 0; /* sync_req arrives right after vnode 0 */
	CHECK(sim_committer_step(&m, true, false) == 0);
	CHECK(m.bg_yields == 1u && m.bg_commit_req && m.sync_commit_req);
	CHECK(m.vnodes[0].pushes == 1u && m.vnodes[1].pushes == 0u && m.data_flushed_gen == 0u);
	CHECK(sim_committer_step(&m, true, false) == 0); /* sync_req preempts! */
	CHECK(m.last_cycle_was_sync && m.durable_dirty_seq == 1u && m.vnodes[1].pushes == 0u);
	CHECK(sim_committer_step(&m, true, false) == 0); /* do_bg resumes vnode 1 only */
	CHECK(!m.last_cycle_was_sync && m.vnodes[0].pushes == 1u && m.vnodes[1].pushes == 1u);
	CHECK(m.data_flushed_gen == 2u && m.bg_yields == 0u);

	/* async writeback kick threshold (256 blk) & accounting */
	mount_reset(&m);
	m.nvnodes = 1;
	m.vnodes[0] = (struct v23_vnode){ .ino = 1 };
	CHECK(!sim_write_async_kick(&m, &m.vnodes[0], 255u, false));
	CHECK(m.async_kicks == 0u && m.vnodes[0].n_dirty_blk == 255u);
	CHECK(sim_write_async_kick(&m, &m.vnodes[0], 1u, false));
	CHECK(m.async_kicks == 1u && m.vnodes[0].n_dirty_blk == 0u);
	CHECK(m.vnodes[0].n_flushed_gen == 0u && m.vnodes[0].n_cow_pushed_gen == 0u);

	/* Skip conditions: mmap_w, force_msync, IO_SYNC, stopping, quiesced, broken */
	m.vnodes[0].n_mmap_w = 1u;
	CHECK(!sim_write_async_kick(&m, &m.vnodes[0], 512u, false));
	m.vnodes[0].n_mmap_w = 0u;
	m.vnodes[0].n_force_msync = 1u;
	CHECK(!sim_write_async_kick(&m, &m.vnodes[0], 512u, false));
	m.vnodes[0].n_force_msync = 0u;
	CHECK(!sim_write_async_kick(&m, &m.vnodes[0], 512u, true));
	CHECK(m.vnodes[0].n_dirty_blk == 0u); /* IO_SYNC cleared n_dirty_blk */
	m.quiesced = true;
	CHECK(!sim_write_async_kick(&m, &m.vnodes[0], 512u, false));
	m.quiesced = false;
	m.stopping = true;
	CHECK(!sim_write_async_kick(&m, &m.vnodes[0], 512u, false));
	m.stopping = false;
	m.broken = true;
	CHECK(!sim_write_async_kick(&m, &m.vnodes[0], 512u, false));
	CHECK(m.async_kicks == 1u);

	/* Concurrent threshold crossing fires exactly 1 kick */
	mount_reset(&m);
	m.nvnodes = 1;
	m.vnodes[0] = (struct v23_vnode){ .ino = 1 };
	struct race_ctx rc = { .m = &m, .vn = &m.vnodes[0], .arrived = 0, .go = 0, .kicks = 0 };
	pthread_t th[4];
	for (int i = 0; i < 4; i++) {
		CHECK(pthread_create(&th[i], NULL, race_writer, &rc) == 0);
	}
	while (__atomic_load_n(&rc.arrived, __ATOMIC_ACQUIRE) < 4) {
		sched_yield();
	}
	__atomic_store_n(&rc.go, 1, __ATOMIC_RELEASE);
	for (int i = 0; i < 4; i++) {
		pthread_join(th[i], NULL);
	}
	CHECK(rc.kicks == 1u && m.async_kicks == 1u && m.vnodes[0].n_dirty_blk == 0u);
	CHECK(m.vnodes[0].n_flushed_gen == 0u);

	puts("commit scheduling and generation tests passed");
	return 0;
}
