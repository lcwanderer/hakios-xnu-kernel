/* SPDX-License-Identifier: APSL-2.0 */
/*
 * apfs, read-write: a volume written in place of the memory filesystem that held the data volume of iOS.
 *
 * The format is apfs_fsw.c's (a volume's files) over apfs_bt.c (its trees) over apfs_w.c (the container's
 * transaction); this file is the vnode layer over them, its shape the memory filesystem's (bsd/miscfs/ramfs), whose
 * operations iOS has been living on: names, links, renames and swaps, clones, extended attributes, document IDs and
 * write generations, protection classes, sockets, mappings.
 *
 * Metadata. One transaction at a time, in memory (apfs_w): every operation changes the trees there, under the
 * mount's one lock (rm_lock), and reads go through the same trees, so what has been done is what is seen. A commit
 * writes the transaction and makes it live with one block (the container superblock); a crash, a panic or the
 * power going takes the volume back to the last commit, whole. Commits come from a thread of the mount's once
 * the transaction has had changes for APFS_RW_COMMIT_AGE_MS, from fsync(2), F_FULLFSYNC and F_BARRIERFSYNC
 * (sqlite's and cfprefsd's way of saying "keep this", after every change they make), from sync(2), from the end of
 * a run (loader_return, apfs_rw_sync_all) and at unmount; and sooner when the transaction grows past what the free
 * queues or memory should hold. The flash's write cache is flushed before the superblock is written and after.
 *
 * The age is apfs.kext's (iOS 27.2, apfs_transaction_flusher): for a container on media that can go at any moment
 * (its IOMedia Removable or Ejectable) it wakes every second and flushes a transaction open longer than one; on an
 * iPhone's own flash it waits up to ten seconds for a reason. A run here can end as suddenly as a card pulled out
 * (a panic, the watchdog): the first rule, so that what was done a second ago is on the flash.
 *
 * File contents. Through the page cache: read(2) and write(2) are cluster_read and cluster_write, page-ins and
 * page-outs cluster_pagein and cluster_pageout, and all of them ask VNOP_BLOCKMAP where a file's bytes are. Blocks
 * are allocated there, for a write, as they are first written (a file grown by ftruncate is a hole until then);
 * VNOP_STRATEGY sends the I/O to the device. Data is written where it lies (it is not copied on write); the extents
 * that say where it lies are metadata, and committed as such.
 *
 * Names gone while open. A file whose last name goes while it has a vnode is an orphan (apfs_fsw.h): its data stays
 * until the vnode goes (vnop_inactive with nothing open, or vnop_reclaim), and then it is purged. A crash leaves the
 * orphans in the private directory; the next mount purges them.
 *
 * What goes wrong in the middle of an operation -- the device failing, memory or space running out where the
 * operation could not have known -- may leave the transaction half changed. Nothing of such a transaction is ever
 * committed: the mount says so in the log and refuses every change from then on (rm_broken); the volume stays as
 * the last commit had it. Errors an operation finds before it changes anything (no such name, not empty, exists)
 * are only returned.
 *
 * Locking: rm_lock is never held while user memory is touched (a fault there can come back to this filesystem as a
 * page-in) -- data moves through bounce buffers -- nor across a call into the page cache or the vnode layer that can
 * call back into it. The page-out path (VNOP_PAGEOUT, VNOP_BLOCKMAP under it) takes it; the pageout daemon only
 * tries, and leaves the pages dirty for another round when it is held, as ramfs does.
 */

#include <kern/assert.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <os/atomic_private.h>
#include <mach/vm_param.h>
#include <sys/attr.h>
#include <sys/buf.h>
#include <sys/content_protection.h>
#include <sys/dirent.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/fsctl.h>
#include <sys/kauth.h>
#include <sys/mman.h>
#include <sys/mount_internal.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/time.h>
#include <sys/ubc.h>
#include <sys/uio.h>
#include <sys/unistd.h>
#include <sys/vnode_internal.h>
#include <sys/xattr.h>
#include <vfs/vfs_support.h>
#include <pexpert/pexpert.h>
#include <miscfs/apfs/apfs_fsw.h>
#include <miscfs/apfs/apfs_rw.h>
#include "apfs_sync_status.h"
#include "venice_data_live.h"
#include "identity.h"
#include "apfs_cow.inc"
static uint32_t g_apfs_data_quiesced;
static uint64_t g_apfs_last_committed_xid;
static struct apfs_rwmount *g_apfs_resmon_rm;
static uint32_t g_apfs_resmon_readers;
_Static_assert(sizeof(struct venice_apfs_resmon) == 152, "venice_apfs_resmon size");

/*
 * [v7-3] The kernel log channel the VENICE-DATA-LIVE lines take (ufs5_xnu.c's ufs5_log_fmt): only what goes
 * through it reaches HKLOG/disk_klog and the CDC stream; printf alone stays in the message buffer (why v6's
 * VENICE-APFS-STATS was never seen). Defined by loader_return.c:463-484, external in v116 and v249.
 */
extern void loader_log_line(const char *line);
/*
 * [v7-4] IOKit's disk0 (upstream drivers/iokit/BoardMedia.cpp): MobileGestalt's TotalDiskCapacity is its "Size".
 * board/ufs.c:2012-2014 publishes it only with ufs_shared_pa (ufs=2), which a venice boot does not have.
 */
extern int hakios_media_publish(const char *bsd_name, uint64_t bytes, uint32_t block_size, int major, int minor);
static uint32_t g_apfs_disk0_published;

/*
 * venice-data-live-v6's own apfs_w (unchanged in v7): built from src/apfs_w.c next to this file (the writer's
 * own, not the xnu tree's). See [v6-1..4] in it. Declared here, as apfs_w.h is the shared one.
 * v7's changes are this file's [v7-1..4].
 */
uint64_t apfs_w_io_distinct(const struct apfs_wiolist *l);
bool apfs_w_checkpoint_stable(const struct apfs_w *w);

/* (the link substitutes v6's apfs_w.o: these must resolve, and the old apfs_w_io_write must not be called) */
_Static_assert(1, "venice-data-live-v6: built with v6 apfs_w");

#define APFS_RW_HASH             4096u          /* chains of the node table, a power of two */
/*
 * [v7-1] 5 s, not 1 s: every age commit pushed every dirty page of the volume (rw_commit(push)), and with the
 * fsync window (500 ms) taken as the age the committer ran ~1.7 times a second (r978: xid 47785 -> 48390 in 360 s).
 * apfs.kext waits up to 10 s on an iPhone's own flash (see the head of this file); the end of a run
 * (apfs_rw_sync_all_checked), sync(2) and unmount still commit at once.
 */
#define APFS_RW_COMMIT_AGE_MS    5000           /* a transaction with changes is committed once this old */
#define APFS_RW_FSYNC_MS_DEFAULT 2000u          /* [v7-2] group-commit window for fsync/F_FULLFSYNC (0=immediate) */
#define APFS_RW_FSYNC_MS_MAX     10000u         /* upper clamp for apfs_fsync_ms boot-arg */
#define APFS_RW_BG_FSYNC_COALESCE_MS 250u       /* [v21] bounded async coalesce window for bg-daemon plain fsync(2) */
#define APFS_RW_OFFLOAD_WAIT_MS  50u            /* [v21] bounded fallback timeout before inline commit */
#define APFS_RW_ASYNC_KICK_BLKS  256u           /* [v23] 1 MiB dirty threshold for async writeback pacing */
#define APFS_RW_IDLE_SECS       10              /* the committer's sleep with nothing to commit */
#define APFS_RW_KEEP_BLOCKS     16384           /* metadata blocks kept in memory between transactions (64 MB) */
#define APFS_RW_DIRTY_MAX       4096            /* blocks a transaction may have changed before it is committed */
#define APFS_RW_RESERVE         512             /* blocks an operation must find free (its metadata's worst case) */
#define APFS_RW_MAX_XATTR       (16u << 20)
#define APFS_RW_IO_MAX          (1u << 20)      /* one device request */

static LCK_GRP_DECLARE(apfs_rw_grp, "apfs-rw");

struct apfs_rwnode;

struct apfs_rwmount {
	mount_t              rm_mp;
	vnode_t              rm_devvp;
	uint32_t             rm_devblock;       /* the device's block size: what buffers are counted in */
	/*
	 * The lock: shared by what only reads the trees (a name looked up, an inode's attributes, a directory listed,
	 * where a file's blocks are), exclusive for what changes them. A commit takes it exclusive to close the
	 * transaction and again to say its writes are out, not while they go out.
	 */
	lck_rw_t             rm_lock;
	lck_mtx_t            rm_nlock;          /* the node table (rm_hash), and a node's n_vp, n_vid, n_state */
	lck_mtx_t            rm_cmtx;           /* [v11] commit state & group-commit condvar (NEVER held across I/O) */
	bool                 rm_commit_busy;    /* [v11] true while one leader executes commit Phase A/B/C */
	uint32_t             rm_commit_waiters; /* [v11] waiters sleeping on rm_commit_done_seq */
	uint64_t             rm_dirty_seq;      /* [v11] bumped on every rw_mark_dirty under rm_lock */
	uint64_t             rm_snap_dirty_seq; /* [v11] rm_dirty_seq captured at Phase A snapshot */
	uint64_t             rm_durable_dirty_seq; /* [v11] highest rm_dirty_seq confirmed durable on disk */
	uint64_t             rm_commit_snap_seq;/* [v11] monotonic commit attempt counter (Phase A) */
	uint64_t             rm_commit_done_seq;/* [v11] monotonic commit completion counter (Phase C) */
	uint64_t             rm_group_counted_seq; /* [v11] last done_seq counted in rm_group_commits */
	int                  rm_commit_last_err;/* [v11] result of most recent completed commit cycle */
	uint64_t             rm_mmap_write_seq; /* [v11] bumped on B_PAGEIO writes for n_mmap_w vnodes */
	uint64_t             rm_dev_flush_seq;  /* [v11] highest rm_mmap_write_seq covered by DKIOCSYNCHRONIZE */
	lck_mtx_t            rm_clock;          /* the writer's table of blocks (apfs_w's cache_lock) */
	lck_mtx_t            rm_wake;           /* the committer's sleep */
	lck_spin_t           rm_map_spin;       /* the nodes' n_map */
	struct apfs_dev      rm_dev;
	struct apfs_w        rm_w;
	struct apfs_wvol     rm_v;
	int                  rm_volume;
	bool                 rm_dirty;          /* the transaction has changes */
	uint64_t             rm_dirty_at;       /* since (mach_absolute_time): the first of them */
	bool                 rm_commit_now;     /* it has grown too big to wait for its age */
	bool                 rm_broken;         /* half of an operation is in it: never committed */
	const char          *rm_broken_why;
	int                  rm_push_error;     /* last failed volume-wide data push, under rm_lock */
	uint64_t             rm_push_epoch;     /* a stale concurrent pass cannot clear a later failure */
	bool                 rm_stopping;
	bool                 rm_committer_on;
	struct apfs_rwnode **rm_hash;
	uint32_t             rm_mount_time, rm_last_mtime;
	uint32_t             rm_fsync_ms;       /* group-commit window (0 = immediate commit on every fsync) */
	uint64_t             rm_last_commit_at; /* mach_absolute_time() of last durable commit */
	uint64_t             rm_commits, rm_commit_us, rm_commit_us_max, rm_ops, rm_fsyncs, rm_fsync_coalesced, rm_purged;
	uint64_t             rm_c_fsync, rm_c_age, rm_c_dirty, rm_c_qfull, rm_c_space, rm_c_vfssync, rm_c_syncall;
	uint64_t             rm_last_blocks;    /* distinct blocks the last commit wrote */
	uint64_t             rm_last_bytes;     /* and their total */
	uint64_t             rm_commit_blocks, rm_commit_bytes; /* the same, over all commits */
	/* [v7-3] where the device's blocks (4 KiB) come from: VENICE-APFS-STATS */
	uint64_t             rm_b_data;         /* file data, VNOP_STRATEGY writes (cluster I/O, page-outs, pushes) */
	uint64_t             rm_b_dev;          /* rw_dev_write: commits' metadata, and apfs_fsw's own data writes */
	uint64_t             rm_n_pushall;      /* commits that pushed every file's dirty pages first */
	/* [v8-1..2] dirty-generation tracking & coalesced fsync data-push telemetry (scalars only) */
	uint64_t             rm_data_gen;       /* bumped whenever any file data dirtied */
	uint64_t             rm_data_flushed_gen; /* last rm_data_gen covered by full push */
	uint64_t             rm_b_write_in;     /* 4 KiB blocks written via apfs_rw_write */
	uint64_t             rm_b_pageout;      /* 4 KiB blocks via apfs_rw_pageout */
	uint64_t             rm_n_fsync_push;   /* per-vnode rw_push_sync on fsync */
	uint64_t             rm_n_fsync_skip;   /* coalesced/skipped fsync pushes */
	uint64_t             rm_n_push_vnodes;  /* vnodes pushed in rw_push_cb */
	uint64_t             rm_n_push_skip;    /* clean vnodes skipped in rw_push_cb */
	uint64_t             rm_n_force_all;    /* [v9] full-volume pushes including mmap-w vnodes */
	/* [v10] fine-grained write-amplification attribution (scalars only) */
	uint64_t             rm_b_write_push;   /* 4 KiB blocks in VNOP_STRATEGY with !B_PAGEIO */
	uint64_t             rm_b_pageout_mmap; /* 4 KiB blocks in apfs_rw_pageout with n_mmap_w != 0 */
	uint64_t             rm_b_pageout_reg;  /* 4 KiB blocks in apfs_rw_pageout with n_mmap_w == 0 */
	uint64_t             rm_n_fsync_mmap;   /* fsync per-vnode pushes with n_mmap_w != 0 */
	uint64_t             rm_n_fsync_reg;    /* fsync per-vnode pushes with n_mmap_w == 0 */
	uint64_t             rm_b_quiesce_push; /* 4 KiB blocks in VNOP_STRATEGY during force_all push */
	uint64_t             rm_b_pageout_msync;/* 4 KiB blocks in apfs_rw_pageout with UPL_MSYNC */
	uint64_t             rm_b_pageout_vm;   /* 4 KiB blocks in apfs_rw_pageout without UPL_MSYNC */
	uint32_t             rm_in_force_all;   /* active force_all vnode_iterate pushes */
	/* [v11] lock-decoupling, group-commit & quiesce breakdown telemetry (scalars only) */
	uint64_t             rm_fsync_wait_max_us;
	uint64_t             rm_fsync_wait_tot_us;
	uint64_t             rm_group_commits;
	uint64_t             rm_group_coalesced;
	uint64_t             rm_commit_lock_wait_us;
	uint64_t             rm_q_mmap_v;
	uint64_t             rm_q_reg_v;
	uint64_t             rm_q_mmap_blk;
	uint64_t             rm_q_reg_blk;
	uint64_t             rm_n_orphan_skip;
	uint64_t             rm_n_mmap_flush;
	/* [v13] True CoW data overwrites + shared-extent clonefile state (private to apfs_rwmount) */
	struct apfs_cow_ctx  rm_cow;
	uint64_t             rm_cow_push_epoch; /* snapshot of rm_cow.cow_remaps_since_push */
	/* [v14] CoW in-flight strategy/pageout I/O drain & targeted cow_only push tracking */
	uint32_t             rm_cow_inflight_io;
	uint32_t             rm_cow_io_waiters;
	uint64_t             rm_n_cow_push;     /* targeted cow_only vnode_iterate passes */
	/* [v15] per-phase fsync latency telemetry, slow-fsync attribution & mmap unmap clearing */
	uint64_t             rm_fsync_push_max_us;
	uint64_t             rm_fsync_push_tot_us;
	uint64_t             rm_fsync_cow_drain_max_us;
	uint64_t             rm_fsync_cow_drain_tot_us;
	uint64_t             rm_fsync_commit_io_max_us;
	uint64_t             rm_fsync_commit_io_tot_us;
	uint64_t             rm_fsync_dev_flush_max_us;
	uint64_t             rm_fsync_dev_flush_tot_us;
	uint64_t             rm_slow_fsync_ino; /* protected by rm_map_spin as a tuple */
	uint64_t             rm_slow_fsync_us;
	char                 rm_slow_fsync_by[16];
	uint64_t             rm_n_mmap_unmap_clr;
	thread_t             rm_commit_leader_tid; /* Phase B leader thread for flush attribution */
	uint64_t             rm_commit_flush_us;
	/* [v18] Phase B write-coalescing & single-write latency diagnostics (no resmon ABI change) */
	uint64_t             rm_commit_io_calls;
	uint64_t             rm_commit_io_blks;
	uint64_t             rm_commit_io_single_max_us;
	uint64_t             rm_fsync_io_calls_tot;
	uint64_t             rm_fsync_io_calls_max;
	uint64_t             rm_fsync_io_blks_max;
	uint64_t             rm_fsync_io_single_max_us;
	uint64_t             rm_slow_io_calls;
	uint64_t             rm_slow_io_blks;
	uint64_t             rm_slow_io_single_max_us;
	/* [v21] Kernel-thread commit offload, bg-daemon async fsync & Phase A/C lock telemetry */
	bool                 rm_bg_async_fsync;     /* boot-arg apfs_bg_async_fsync (default 1) */
	bool                 rm_commit_offload;     /* boot-arg apfs_commit_offload (default 1) */
	bool                 rm_committer_active;   /* true while rw_committer runs Phase 0/A/B/C (rm_cmtx) */
	bool                 rm_sync_commit_req;    /* immediate offload wake request (rm_wake) */
	bool                 rm_bg_commit_req;      /* bounded async bg fsync request (rm_wake) */
	uint64_t             rm_bg_commit_at;       /* mach_absolute_time() of oldest pending bg req (rm_wake) */
	thread_t             rm_committer_tid;      /* rw_committer thread identity */
	uint64_t             rm_sync_push_req_gen;  /* bumped by offloaded push+commit waiters (rm_cmtx) */
	uint64_t             rm_sync_push_done_gen; /* advanced after push+commit succeeds (rm_cmtx) */
	uint64_t             rm_bg_async_fsyncs;
	uint64_t             rm_offload_commits;
	uint64_t             rm_offload_push_reqs;
	uint64_t             rm_offload_fallbacks;
	uint64_t             rm_offload_io_max_us;
	uint64_t             rm_offload_flush_max_us;
	uint64_t             rm_phase_a_lock_max_us;
	uint64_t             rm_phase_a_lock_tot_us;
	uint64_t             rm_phase_c_lock_max_us;
	/* [v22] Split wait-time & Phase 0 / rw_lock acquire telemetry (scalars only) */
	uint64_t             rm_offload_wait_tot_us;
	uint64_t             rm_offload_wait_max_us;
	uint64_t             rm_gcommit_wait_tot_us;
	uint64_t             rm_gcommit_wait_max_us;
	uint64_t             rm_p0_push_tot_us;
	uint64_t             rm_p0_push_max_us;
	uint64_t             rm_pa_lock_wait_tot_us;
	uint64_t             rm_pa_lock_wait_max_us;
	/* [v23] Phase 0 attribution & async writeback kick telemetry (scalars only) */
	uint64_t             rm_p0_max_ino;      /* protected by rm_map_spin as tuple with rm_p0_max_blk */
	uint64_t             rm_p0_max_blk;
	uint64_t             rm_p0_bg_us;
	uint64_t             rm_p0_age_us;
	uint64_t             rm_p0_cow_us;
	uint64_t             rm_async_kicks;
#define RW_COW_SYNC_SLOTS 32u
	struct {
		thread_t            tid;
		struct apfs_rwnode *node;
		uint32_t            remapped;
		uint32_t            _pad;
	}                    rm_cow_sync[RW_COW_SYNC_SLOTS];
	/*
	 * The STATS/STATFS/TOP lines' buffer, under rm_cmtx (mount and quiesce only): not on the stack, where
	 * -ftrivial-auto-var-init=zero clears it with q-register stores (build.py's FP/SIMD bound).
	 */
	char                 rm_line[384];
#define RW_TOP 6
	uint64_t             rm_top_id[RW_TOP], rm_top_blk[RW_TOP];    /* [v7-3] rw_top_add_locked, under rm_map_spin */
	char                 rm_top_name[RW_TOP][17];
#define RW_COMM_SLOTS 32u
	struct {
		uint64_t blk_write;     /* VNOP_STRATEGY !B_PAGEIO 4 KiB blocks */
		uint64_t blk_pageout;   /* VNOP_STRATEGY B_PAGEIO 4 KiB blocks */
		char     comm[16];      /* NUL-terminated proc_selfname (empty = unused) */
	}                    rm_comm[RW_COMM_SLOTS]; /* [v16] exact cumulative per-comm table, under rm_map_spin */
	uint64_t             rm_comm_other_write;
	uint64_t             rm_comm_other_pageout;
	char                 rm_comm_line[512];      /* [v16] VENICE-APFS-COMM line buffer, under rm_cmtx */
	/* where the time goes (microseconds, counts): kern.apfs_rw */
	uint64_t             rm_t_dread, rm_n_dread, rm_t_dwrite, rm_n_dwrite, rm_t_flush, rm_n_flush;
	uint64_t             rm_t_make, rm_n_make, rm_t_vcreate, rm_n_vcreate, rm_t_remove, rm_n_remove;
	uint64_t             rm_t_map, rm_n_map, rm_t_wmeta, rm_n_wmeta, rm_t_cwrite, rm_t_push, rm_n_push, rm_t_purge;
	uint64_t             rm_t_lock, rm_n_lock, rm_t_strategy, rm_n_strategy, rm_t_slock, rm_n_slock;
	/* how long the lock is held, by where it was taken (under the lock) */
#define HOLD_SITES 24
	struct {
		const char *name;
		uint64_t    n, us, max;
	}                    rm_hold[HOLD_SITES];
	const char          *rm_hold_site;
	uint64_t             rm_hold_t0;
	struct apfs_rwmount *rm_next;
};

struct apfs_rwnode {
	struct apfs_rwnode  *n_next;            /* the hash chain */
	struct apfs_rwmount *n_mount;
	uint64_t             n_id;
	enum vtype           n_type;
	vnode_t              n_vp;
	uint32_t             n_vid;
	uint32_t             n_state;
	bool                 n_orphan;          /* its last name gone while it had this vnode: purged when that goes */
	bool                 n_gone;            /* no inode any more */
	uint64_t             n_write_gen;       /* [v8-1] bumped on write/truncate/writable-mmap */
	uint64_t             n_flushed_gen;     /* [v8-1] last n_write_gen pushed to device */
	uint64_t             n_cow_gen;         /* [v14] bumped on out-of-strategy CoW blockmap remap */
	uint64_t             n_cow_pushed_gen;  /* [v14] last n_cow_gen confirmed written/pushed */
	uint64_t             n_dirty_blk;       /* [v23] accumulated dirty blocks since last async kick/push */
	uint64_t             n_push_blk;        /* [v23] cumulative VNOP_STRATEGY write blocks for Phase 0 max */
	uint32_t             n_mmap_w;          /* [v8-1] 1 while mapped PROT_WRITE or unpushed after unmap */
	uint32_t             n_force_msync;     /* [v10] 1 after rw_push_sync error: fallback to ubc_msync */
	uint64_t             n_mmap_gen;        /* [v15] bumped in apfs_rw_mmap(PROT_WRITE) under rm_map_spin */
	uint64_t             n_mmap_unmap_gen;  /* [v15] set to n_mmap_gen in apfs_rw_mnomap under rm_map_spin */
	char                 n_last_writer[16]; /* [v15/v16] last non-kernel write/mmap(PROT_WRITE) comm, under rm_map_spin */
	/*
	 * Where its blocks are, the last few runs VNOP_BLOCKMAP found (pblk 0: a hole), under rm_map_spin: the page
	 * cache's I/O finds them without the mount's lock. Dropped whenever the extents change other than by a
	 * blockmap's own allocation (truncation, purging).
	 */
#define N_MAPS 8
	struct {
		uint64_t lblk, pblk, len;
	}                    n_map[N_MAPS];
	uint32_t             n_nmap, n_map_next;
};
#define N_CREATING      0x1
#define N_WANTED        0x2

#define RM(mp)  ((struct apfs_rwmount *)vfs_fsprivate(mp))
#define NODE(vp) ((struct apfs_rwnode *)vnode_fsnode(vp))
#define VSBW(rm) ((struct apfs_superblock *)(void *)(rm)->rm_v.vsb)

int(**apfs_rw_vnodeop_p)(void *);

static LCK_MTX_DECLARE(apfs_rw_list_lock, &apfs_rw_grp);
static struct apfs_rwmount *apfs_rw_mounts;

extern bool hakios_vm_privileged(void);

/*
 * [v7-3/v16] The files whose data the device takes most of (VNOP_STRATEGY writes, 4 KiB blocks), for
 * VENICE-APFS-TOP at quiesce: the inode number (st_ino, offline resolvable on the image), the blocks
 * (exact per-incarnation counts: on eviction rm_top_blk[slot] is zeroed before adding blocks, so evicted
 * and re-entered inodes lose prior history rather than inheriting another inode's count), and the last
 * process that write(2) or mmap(PROT_WRITE) to it. Called with rm_map_spin held; no LCK_*_DECLARE.
 */
static void
rw_top_add_locked(struct apfs_rwmount *rm, uint64_t id, uint64_t blocks, const char *writer)
{
	int slot = -1, least = 0;

	for (int i = 0; i < RW_TOP; i++) {
		if (rm->rm_top_id[i] == id) {
			slot = i;
			break;
		}
		if (rm->rm_top_blk[i] < rm->rm_top_blk[least]) {
			least = i;
		}
	}
	if (slot < 0) {
		slot = least;
		rm->rm_top_id[slot] = id;
		rm->rm_top_blk[slot] = 0u;
		rm->rm_top_name[slot][0] = '\0';
	}
	rm->rm_top_blk[slot] += blocks;
	if (writer != NULL && writer[0] != '\0') {
		strlcpy(rm->rm_top_name[slot], writer, sizeof(rm->rm_top_name[slot]));
	}
}

/*
 * [v16] Exact 32-slot per-comm cumulative accounting (never evicts or transfers counts).
 * Overflow past 32 distinct comms accumulates into rm_comm_other_{write,pageout}.
 * Called with rm_map_spin held. Exact conservation invariant:
 *   sum_i(rm_comm[i].blk_write + rm_comm[i].blk_pageout)
 *     + rm_comm_other_write + rm_comm_other_pageout == rm_b_data.
 */
static void
rw_comm_add_locked(struct apfs_rwmount *rm, const char *comm, uint64_t blocks, bool is_pageio)
{
	int slot = -1, free_slot = -1;

	for (int i = 0; i < (int)RW_COMM_SLOTS; i++) {
		if (rm->rm_comm[i].comm[0] == '\0') {
			if (free_slot < 0) {
				free_slot = i;
			}
			continue;
		}
		if (strncmp(rm->rm_comm[i].comm, comm, sizeof(rm->rm_comm[i].comm)) == 0) {
			slot = i;
			break;
		}
	}
	if (slot < 0 && free_slot >= 0) {
		slot = free_slot;
		strlcpy(rm->rm_comm[slot].comm, comm, sizeof(rm->rm_comm[slot].comm));
	}
	if (slot >= 0) {
		if (is_pageio) {
			rm->rm_comm[slot].blk_pageout += blocks;
		} else {
			rm->rm_comm[slot].blk_write += blocks;
		}
	} else {
		if (is_pageio) {
			rm->rm_comm_other_pageout += blocks;
		} else {
			rm->rm_comm_other_write += blocks;
		}
	}
}

static size_t
rw_u64_digits(uint64_t v)
{
	size_t d = 1u;

	while (v >= 10u) {
		v /= 10u;
		d++;
	}
	return d;
}

/*
 * [v16] Format VENICE-APFS-COMM: top-8 comms sorted descending by blk_write + blk_pageout
 * into rm->rm_comm_line using scalar selection sort and a uint32_t bitmask (no stack arrays).
 * Ranks 9..32 roll into other= so printed entries + other always equal total.
 * Called with rm->rm_cmtx held.
 */
static void
rw_format_comm_line(struct apfs_rwmount *rm)
{
	char *line = rm->rm_comm_line;
	size_t used = (size_t)snprintf(line, sizeof(rm->rm_comm_line), "VENICE-APFS-COMM:");
	uint64_t rem_w, rem_p, tot;
	uint32_t used_mask = 0u;

	if (used >= sizeof(rm->rm_comm_line)) {
		used = sizeof(rm->rm_comm_line) - 1u;
	}
	lck_spin_lock(&rm->rm_map_spin);
	rem_w = rm->rm_comm_other_write;
	rem_p = rm->rm_comm_other_pageout;
	for (int i = 0; i < (int)RW_COMM_SLOTS; i++) {
		if (rm->rm_comm[i].comm[0] != '\0') {
			rem_w += rm->rm_comm[i].blk_write;
			rem_p += rm->rm_comm[i].blk_pageout;
		}
	}
	tot = rem_w + rem_p;
	for (int k = 0; k < 8; k++) {
		int best = -1;
		uint64_t best_sum = 0u, bw, bp, next_w, next_p;
		size_t entry_need, tail_need;
		int n;

		for (int i = 0; i < (int)RW_COMM_SLOTS; i++) {
			uint64_t s;

			if ((used_mask & (1u << (uint32_t)i)) != 0u || rm->rm_comm[i].comm[0] == '\0') {
				continue;
			}
			s = rm->rm_comm[i].blk_write + rm->rm_comm[i].blk_pageout;
			if (s != 0u && (best < 0 || s > best_sum)) {
				best = i;
				best_sum = s;
			}
		}
		if (best < 0) {
			break;
		}
		bw = rm->rm_comm[best].blk_write;
		bp = rm->rm_comm[best].blk_pageout;
		next_w = rem_w - bw;
		next_p = rem_p - bp;
		entry_need = 3u + strnlen(rm->rm_comm[best].comm, sizeof(rm->rm_comm[best].comm) - 1u) +
		    rw_u64_digits(bw) + rw_u64_digits(bp);
		tail_need = 16u + rw_u64_digits(next_w) + rw_u64_digits(next_p) + rw_u64_digits(tot);
		if (used + entry_need + tail_need >= sizeof(rm->rm_comm_line)) {
			break;
		}
		n = snprintf(line + used, sizeof(rm->rm_comm_line) - used, " %s=%llu/%llu",
		    rm->rm_comm[best].comm, (unsigned long long)bw, (unsigned long long)bp);
		if (n <= 0 || (size_t)n >= sizeof(rm->rm_comm_line) - used) {
			break;
		}
		used += (size_t)n;
		used_mask |= (1u << (uint32_t)best);
		rem_w = next_w;
		rem_p = next_p;
	}
	lck_spin_unlock(&rm->rm_map_spin);
	if (used < sizeof(rm->rm_comm_line)) {
		(void)snprintf(line + used, sizeof(rm->rm_comm_line) - used,
		    " other=%llu/%llu total=%llu\n",
		    (unsigned long long)rem_w, (unsigned long long)rem_p, (unsigned long long)tot);
	}
	line[sizeof(rm->rm_comm_line) - 1u] = '\0';
}

static void
rw_node_record_writer(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	char name[sizeof(node->n_last_writer)];

	if (proc_selfpid() == 0) {
		return;
	}
	name[0] = '\0';
	proc_selfname(name, (int)sizeof(name));
	if (name[0] == '\0') {
		return;
	}
	name[sizeof(name) - 1u] = '\0';
	lck_spin_lock(&rm->rm_map_spin);
	strlcpy(node->n_last_writer, name, sizeof(node->n_last_writer));
	for (int i = 0; i < RW_TOP; i++) {
		if (rm->rm_top_id[i] == node->n_id) {
			strlcpy(rm->rm_top_name[i], name, sizeof(rm->rm_top_name[i]));
			break;
		}
	}
	lck_spin_unlock(&rm->rm_map_spin);
}

static __attribute__((noinline)) uint64_t
rw_us(uint64_t t0)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	return ns / 1000;
}

static __attribute__((noinline)) void
rw_gen_advance(uint64_t *slot, uint64_t target)
{
	uint64_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);

	while (cur < target) {
		if (__atomic_compare_exchange_n(slot, &cur, target, false,
		    __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
			break;
		}
	}
}

/* ---- the device ---- */

static int
rw_dev_io(struct apfs_rwmount *rm, bool write, uint64_t off, void *buf, size_t len)
{
	uint8_t *p = buf;
	const uint64_t max_bytes = VDR_BLOCKS * (uint64_t)VDR_BS;

	if (rm->rm_devblock == 0u || off % rm->rm_devblock != 0 || len % rm->rm_devblock != 0) {
		return EINVAL;
	}
	if (len > UINT64_MAX - off) {
		return EINVAL;
	}
	if (rm->rm_w.block_count != 0u && rm->rm_w.bs != 0u &&
	    rm->rm_w.block_count <= UINT64_MAX / rm->rm_w.bs) {
		uint64_t vol_bytes = rm->rm_w.block_count * (uint64_t)rm->rm_w.bs;

		if (vol_bytes > max_bytes) {
			return EINVAL;
		}
		if (off >= vol_bytes || len > vol_bytes - off) {
			return EINVAL;
		}
	} else if (off >= max_bytes || len > max_bytes - off) {
		return EINVAL;
	}
	while (len > 0) {
		size_t n = len < APFS_RW_IO_MAX ? len : APFS_RW_IO_MAX;
		buf_t bp = buf_alloc(rm->rm_devvp);
		int error;

		if (bp == NULL) {
			return ENOMEM;
		}
		buf_reset(bp, write ? B_WRITE : B_READ);
		buf_setblkno(bp, (daddr64_t)(off / rm->rm_devblock));
		buf_setlblkno(bp, (daddr64_t)(off / rm->rm_devblock));
		buf_setcount(bp, (uint32_t)n);
		buf_setdataptr(bp, (uintptr_t)p);
		if (write) {
			vnode_startwrite(rm->rm_devvp);     /* (what buf_biodone's vnode_writedone takes off) */
		}
		error = VNOP_STRATEGY(bp);
		if (error == 0) {
			error = (int)buf_biowait(bp);
		}
		if (error == 0 && (buf_resid(bp) != 0 || buf_count(bp) != n)) {
			error = EIO;
		}
		buf_free(bp);
		if (error) {
			printf("apfs-rw: the device %s %llu bytes at %llu: %d\n", write ? "wrote" : "read", (unsigned long long)n,
			    (unsigned long long)off, error);
			return error;
		}
		p += n;
		off += n;
		len -= n;
	}
	return 0;
}

static int
rw_dev_read(void *ctx, uint64_t off, void *buf, size_t len)
{
	struct apfs_rwmount *rm = ctx;
	uint64_t t0 = mach_absolute_time();
	int error = rw_dev_io(ctx, false, off, buf, len);

	rm->rm_t_dread += rw_us(t0);
	rm->rm_n_dread++;
	return error;
}

static int
rw_dev_write(void *ctx, uint64_t off, const void *buf, size_t len)
{
	struct apfs_rwmount *rm = ctx;
	uint64_t t0 = mach_absolute_time();
	int error = rw_dev_io(ctx, true, off, __DECONST(void *, buf), len);
	uint64_t us = rw_us(t0);
	uint64_t blks = (uint64_t)(len / 4096u);

	rm->rm_t_dwrite += us;
	os_atomic_add(&rm->rm_b_dev, blks, relaxed);
	rm->rm_n_dwrite++;
	if (current_thread() == __atomic_load_n(&rm->rm_commit_leader_tid, __ATOMIC_RELAXED)) {
		uint64_t calls = rm->rm_commit_io_calls + 1u;
		__asm__ volatile("" : "+r"(calls));
		rm->rm_commit_io_calls = calls;
		if (us > rm->rm_commit_io_single_max_us) {
			rm->rm_commit_io_single_max_us = us;
		}
		__asm__ volatile("" ::: "memory");
		rm->rm_commit_io_blks += blks;
	}
	return error;
}

static int
rw_dev_flush(void *ctx)
{
	struct apfs_rwmount *rm = ctx;
	uint64_t fseq = __atomic_load_n(&rm->rm_mmap_write_seq, __ATOMIC_ACQUIRE);
	uint64_t t0 = mach_absolute_time();
	dk_synchronize_t request = { 0 };
	int error = VNOP_IOCTL(rm->rm_devvp, DKIOCSYNCHRONIZE, (caddr_t)&request, FWRITE, vfs_context_kernel());
	uint64_t us = rw_us(t0);

	os_atomic_add(&rm->rm_t_flush, us, relaxed);
	os_atomic_inc(&rm->rm_n_flush, relaxed);
	if (current_thread() == __atomic_load_n(&rm->rm_commit_leader_tid, __ATOMIC_RELAXED)) {
		rm->rm_commit_flush_us += us;
	}
	if (error == 0) {
		rw_gen_advance(&rm->rm_dev_flush_seq, fseq);
	}
	return error;
}

/* ---- the lock, and the transaction ---- */

/* The lock taken: where, and since when (for kern.apfs_rw's table of holders) */
static void
rw_hold_begin(struct apfs_rwmount *rm, const char *site)
{
	rm->rm_hold_site = site;
	rm->rm_hold_t0 = mach_absolute_time();
}

/* ...and about to be let go of: the time it was held, to its taker's line */
static void
rw_hold_end(struct apfs_rwmount *rm)
{
	uint64_t us = rw_us(rm->rm_hold_t0);
	int i;

	for (i = 0; i < HOLD_SITES && rm->rm_hold[i].name != NULL && rm->rm_hold[i].name != rm->rm_hold_site; i++) {
	}
	if (i < HOLD_SITES) {
		rm->rm_hold[i].name = rm->rm_hold_site;
		rm->rm_hold[i].n++;
		rm->rm_hold[i].us += us;
		if (us > rm->rm_hold[i].max) {
			rm->rm_hold[i].max = us;
		}
	}
}

static void
rw_lock_at(struct apfs_rwmount *rm, const char *site)
{
	uint64_t t0 = mach_absolute_time();

	lck_rw_lock_exclusive(&rm->rm_lock);
	rm->rm_t_lock += rw_us(t0);
	rm->rm_n_lock++;
	rw_hold_begin(rm, site);
}
#define rw_lock(rm) rw_lock_at((rm), __func__)

static void
rw_unlock(struct apfs_rwmount *rm)
{
	rw_hold_end(rm);
	lck_rw_unlock_exclusive(&rm->rm_lock);
}

/* (what only reads; several at once; none while the trees change) */
static void
rw_lock_shared(struct apfs_rwmount *rm)
{
	uint64_t t0 = mach_absolute_time();

	lck_rw_lock_shared(&rm->rm_lock);
	os_atomic_add(&rm->rm_t_slock, rw_us(t0), relaxed);
	os_atomic_inc(&rm->rm_n_slock, relaxed);
}

static void
rw_unlock_shared(struct apfs_rwmount *rm)
{
	lck_rw_unlock_shared(&rm->rm_lock);
}

static void
rw_cache_lock(void *ctx)
{
	lck_mtx_lock((lck_mtx_t *)ctx);
}

static void
rw_cache_unlock(void *ctx)
{
	lck_mtx_unlock((lck_mtx_t *)ctx);
}

/*
 * An operation begins: the clock for the times it writes (the lock is held). The volume's
 * mtime (rm_last_mtime) is advanced only where a change actually marks the transaction dirty
 * (rw_changed, and a purge's mark): v4 advanced it for read-only touches too, which rewrote the
 * volume superblock -- and its whole omap path -- on every commit even when nothing else changed.
 */
static void
rw_begin(struct apfs_rwmount *rm)
{
	struct timespec now;

	nanotime(&now);
	rm->rm_v.now = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

/* Whether an error says the operation stopped before it changed anything */
static bool
rw_clean_error(int error)
{
	switch (error) {
	case 0:
	case ENOENT:
	case EEXIST:
	case ENOTEMPTY:
	case ENOTDIR:
	case EISDIR:
	case ENAMETOOLONG:
	case EINVAL:
	case ENOATTR:
	case EPERM:
	case ERANGE:
	case EROFS:
		return true;
	default:
		return false;
	}
}

/* A changing operation's end (the lock held): the transaction has changes, or is broken */
/* The transaction has changes (the lock held): the committer told when it is the first, to count the age from it */
static void
rw_mark_dirty(struct apfs_rwmount *rm)
{
	(void)__atomic_fetch_add(&rm->rm_dirty_seq, 1u, __ATOMIC_RELEASE);
	if (!rm->rm_dirty) {
		lck_mtx_lock(&rm->rm_wake);
		rm->rm_dirty_at = mach_absolute_time();
		rm->rm_dirty = true;
		wakeup(&rm->rm_dirty);
		lck_mtx_unlock(&rm->rm_wake);
	}
}

/*
 * Replacement for upstream apfs_w_queues_full(), which over-reserves
 * (w->chunk_count + w->cib_count + 8) for the internal pool queue (1363 > 4*142=568
 * on our 168 GiB Data volume), causing 100% of metadata operations to force a
 * synchronous full CoW commit even when fq[0].count == 0.
 * Here we count actually dirtied chunk bitmaps + cib_count + margin (16).
 * Called with rm_lock held exclusive.
 */
static bool
rw_queues_full(const struct apfs_w *w)
{
	const uint64_t per = (w->bs - 56u - 40u) / 28u;
	const struct apfs_spaceman_phys *sm = (const void *)w->sm;

	if (sm == NULL || per == 0u) {
		return false;
	}
	for (int q = 0; q < 2; q++) {
		uint64_t limit = sm->sm_fq[q].sfq_tree_node_limit;
		uint64_t extra;
		uint64_t need;

		if (limit == 0u) {
			continue;
		}
		if (q == APFS_SFQ_IP) {
			uint64_t dirty_bm = 0u;
			for (uint64_t c = 0u; c < w->chunk_count; c++) {
				if (w->chunk_bm != NULL && w->chunk_bm[c] != NULL && w->chunk_bm[c]->dirty) {
					dirty_bm++;
				}
			}
			extra = dirty_bm + w->cib_count + 16u;
		} else {
			extra = 512u;
		}
		need = (w->fq[q].count + extra + per - 1u) / per;
		if (need > (q == APFS_SFQ_IP ? limit : (limit + 1u) / 2u)) {
			return true;
		}
	}
	return false;
}

static int
rw_changed(struct apfs_rwmount *rm, int error, const char *what)
{
	if (error == 0) {
		struct timespec now;

		nanotime(&now);
		rm->rm_last_mtime = (uint32_t)now.tv_sec;   /* (the volume changed: what mtime tracks) */
		rw_mark_dirty(rm);
		rm->rm_ops++;
	} else if (!rw_clean_error(error) && !rm->rm_broken) {
		rm->rm_broken = true;
		rm->rm_broken_why = what;
		printf("apfs-rw: %s failed half-way (%d, %s): nothing more is written to this volume; it stays as the last "
		    "commit left it\n", what, error, rm->rm_w.why != NULL ? rm->rm_w.why : "");
	}
	if (error == 0 && (rm->rm_w.ndirty > APFS_RW_DIRTY_MAX || rw_queues_full(&rm->rm_w))) {
		lck_mtx_lock(&rm->rm_wake);
		rm->rm_commit_now = true;
		wakeup(&rm->rm_dirty);          /* (the committer: now, whatever the age) */
		lck_mtx_unlock(&rm->rm_wake);
	}
	return error;
}

static int rw_commit_ex(struct apfs_rwmount *rm, bool push, bool force_all);
static int rw_push_cb(vnode_t vp, void *arg);

/*
 * May an operation change the volume now, with BLOCKS of data besides? Called with the lock held exclusive, returns
 * with it so; when the transaction must be committed first (to give back what it freed, or because it has grown),
 * the lock is let go of meanwhile.
 */
static int
rw_may_change(struct apfs_rwmount *rm, uint64_t blocks)
{
	if (rm->rm_broken || __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) != 0u) {
		return EROFS;
	}
	bool low_space = apfs_w_space(&rm->rm_w) < APFS_RW_RESERVE + blocks;
	bool qfull = !low_space && rw_queues_full(&rm->rm_w);
	bool big_dirty = !low_space && !qfull && (rm->rm_w.ndirty > 2 * APFS_RW_DIRTY_MAX);
	if (low_space || qfull || big_dirty) {
		const char *site = rm->rm_hold_site;
		int error;

		if (low_space) {
			(void)__atomic_fetch_add(&rm->rm_c_space, 1u, __ATOMIC_RELAXED);
		} else if (qfull) {
			(void)__atomic_fetch_add(&rm->rm_c_qfull, 1u, __ATOMIC_RELAXED);
		} else {
			(void)__atomic_fetch_add(&rm->rm_c_dirty, 1u, __ATOMIC_RELAXED);
		}
		rw_unlock(rm);
		error = rw_commit_ex(rm, false, false);
		rw_lock_at(rm, site);
		if (error != 0) {
			return error;
		}
		if (rm->rm_broken) {
			return EROFS;
		}
		if (apfs_w_space(&rm->rm_w) < APFS_RW_RESERVE + blocks) {
			return ENOSPC;
		}
	}
	return 0;
}

/*
 * The transaction committed and made live, no lock held. In two steps: under the lock (exclusive) the transaction is
 * closed and its writes gathered (apfs_w deferred), and the next one begins; then, the lock let go of, the writes go
 * out -- the flash's cache flushed, the superblock, flushed again -- so that what iOS does meanwhile waits for none of
 * it; and the lock taken again to say they are out. One commit at a time, its writes included (rm_cmtx); the blocks a
 * transaction freed are used again only after its writes are out (apfs_w's DURABLE). PUSH: every file's dirty pages
 * to the device first, for the extents committed to say what is there.
 */
static inline uint64_t
rw_node_mark_data_dirty(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	uint64_t wgen = __atomic_fetch_add(&node->n_write_gen, 1u, __ATOMIC_RELEASE) + 1u;

	(void)__atomic_fetch_add(&rm->rm_data_gen, 1u, __ATOMIC_RELEASE);
	return wgen;
}

/*
 * [v14] Race-free in-flight CoW I/O drain and synchronous-path scoping.
 *  - rw_cow_io_enter/leave track active apfs_rw_strategy writes and apfs_rw_pageout
 *    calls while apfs_cow=1; rw_commit_target drains rm_cow_inflight_io to 0 (with
 *    neither rm_lock nor rm_cmtx held) before flushing metadata.
 *  - rw_cow_sync_enter/mark_if_active/leave scope CoW remaps made inside synchronous
 *    strategy/pageout/push calls so they do not bump cow_remaps_since_push or trigger
 *    a redundant second vnode_iterate pass unless the call returns an error.
 */
static inline void
rw_cow_io_enter(struct apfs_rwmount *rm)
{
	(void)__atomic_fetch_add(&rm->rm_cow_inflight_io, 1u, __ATOMIC_SEQ_CST);
}

static inline void
rw_cow_io_leave(struct apfs_rwmount *rm)
{
	if (__atomic_fetch_sub(&rm->rm_cow_inflight_io, 1u, __ATOMIC_SEQ_CST) == 1u &&
	    __atomic_load_n(&rm->rm_cow_io_waiters, __ATOMIC_SEQ_CST) != 0u) {
		lck_mtx_lock(&rm->rm_cmtx);
		wakeup(&rm->rm_cow_inflight_io);
		lck_mtx_unlock(&rm->rm_cmtx);
	}
}

static void
rw_cow_drain_io(struct apfs_rwmount *rm)
{
	if (!rm->rm_cow.enabled ||
	    __atomic_load_n(&rm->rm_cow_inflight_io, __ATOMIC_SEQ_CST) == 0u) {
		return;
	}
	lck_mtx_lock(&rm->rm_cmtx);
	(void)__atomic_fetch_add(&rm->rm_cow_io_waiters, 1u, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&rm->rm_cow_inflight_io, __ATOMIC_SEQ_CST) != 0u) {
		(void)msleep(&rm->rm_cow_inflight_io, &rm->rm_cmtx, PRIBIO, "apfs-rw-cowio", NULL);
	}
	(void)__atomic_fetch_sub(&rm->rm_cow_io_waiters, 1u, __ATOMIC_SEQ_CST);
	lck_mtx_unlock(&rm->rm_cmtx);
}

static inline int
rw_cow_sync_enter(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	thread_t self = current_thread();

	for (uint32_t i = 0; i < RW_COW_SYNC_SLOTS; i++) {
		thread_t expect = NULL;
		if (__atomic_compare_exchange_n(&rm->rm_cow_sync[i].tid, &expect, self,
		    false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			__atomic_store_n(&rm->rm_cow_sync[i].node, node, __ATOMIC_RELEASE);
			__atomic_store_n(&rm->rm_cow_sync[i].remapped, 0u, __ATOMIC_RELEASE);
			return (int)i;
		}
	}
	return -1;
}

static inline bool
rw_cow_sync_mark_if_active(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	thread_t self = current_thread();
	bool matched = false;

	for (uint32_t i = 0; i < RW_COW_SYNC_SLOTS; i++) {
		if (__atomic_load_n(&rm->rm_cow_sync[i].tid, __ATOMIC_ACQUIRE) == self &&
		    __atomic_load_n(&rm->rm_cow_sync[i].node, __ATOMIC_ACQUIRE) == node) {
			__atomic_store_n(&rm->rm_cow_sync[i].remapped, 1u, __ATOMIC_RELEASE);
			matched = true;
		}
	}
	return matched;
}

static inline void
rw_cow_sync_leave(struct apfs_rwmount *rm, int slot, struct apfs_rwnode *node, int error)
{
	uint32_t remapped;

	if (slot < 0) {
		return;
	}
	remapped = __atomic_load_n(&rm->rm_cow_sync[slot].remapped, __ATOMIC_ACQUIRE);
	__atomic_store_n(&rm->rm_cow_sync[slot].node, NULL, __ATOMIC_RELEASE);
	__atomic_store_n(&rm->rm_cow_sync[slot].remapped, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&rm->rm_cow_sync[slot].tid, NULL, __ATOMIC_RELEASE);
	if (error != 0 && remapped != 0u) {
		(void)__atomic_fetch_add(&node->n_cow_gen, 1u, __ATOMIC_RELEASE);
		(void)__atomic_fetch_add(&rm->rm_cow.cow_remaps_since_push, 1u, __ATOMIC_RELEASE);
	}
}

static inline void
rw_node_mark_cow_unwritten(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	(void)__atomic_fetch_add(&node->n_cow_gen, 1u, __ATOMIC_RELEASE);
	(void)__atomic_fetch_add(&rm->rm_cow.cow_remaps_since_push, 1u, __ATOMIC_RELEASE);
}

#define RW_P0_OTHER 0u
#define RW_P0_BG    1u
#define RW_P0_AGE   2u

struct rw_push_arg {
	struct apfs_rwmount *rm;
	int                  error;
	bool                 force_all;
	bool                 quiesce_skip_orphan;
	bool                 cow_only;
	bool                 yield_on_sync;
	bool                 yielded;
};

struct rw_commit_timing {
	uint64_t cow_drain_us;
	uint64_t commit_io_us;
	uint64_t dev_flush_us;
	uint64_t io_calls;
	uint64_t io_blks;
	uint64_t io_single_max_us;
	uint32_t p0_kind;
	bool     yield_on_sync;
	bool     yielded;
};

static inline void
rw_cow_drain_io_timed(struct apfs_rwmount *rm, struct rw_commit_timing *ct)
{
	if (ct != NULL) {
		uint64_t d_t0 = mach_absolute_time();
		rw_cow_drain_io(rm);
		ct->cow_drain_us += rw_us(d_t0);
	} else {
		rw_cow_drain_io(rm);
	}
}

static int
rw_commit_target(struct apfs_rwmount *rm, bool push, bool force_all, uint64_t target_dirty,
    struct rw_commit_timing *ct)
{
	struct apfs_wiolist *l;
	uint64_t t0, ns, wait_t0, enter_done, min_snap, snap_dirty, pw_us = 0;
	bool have_pw = false;
	int error = 0, push_err = 0;
	uint64_t epoch = 0;
	uint64_t dgen = __atomic_load_n(&rm->rm_data_gen, __ATOMIC_ACQUIRE);
	uint64_t cow_remaps = __atomic_load_n(&rm->rm_cow.cow_remaps_since_push, __ATOMIC_ACQUIRE);
	bool cow_need_push = rm->rm_cow.enabled && (cow_remaps != __atomic_load_n(&rm->rm_cow_push_epoch, __ATOMIC_ACQUIRE));
	bool quiesced = __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) != 0u;
	bool eff_force = force_all || (push && (rm->rm_stopping || quiesced));
	bool cow_only = cow_need_push && !push && !eff_force;
	bool need_push = push || eff_force || cow_need_push;
	bool waited = false, need_fresh;

	/* Phase 0: data push runs with neither rm_cmtx nor rm_lock held. */
	if (need_push) {
		struct rw_push_arg parg;

		parg.rm = rm;
		parg.error = 0;
		parg.force_all = eff_force;
		parg.quiesce_skip_orphan = eff_force && quiesced;
		parg.cow_only = cow_only;
		parg.yield_on_sync = (ct != NULL && ct->yield_on_sync && !eff_force && !cow_only);
		parg.yielded = false;
		if (eff_force) {
			os_atomic_inc(&rm->rm_n_force_all, relaxed);
			os_atomic_inc(&rm->rm_in_force_all, relaxed);
		}
		rw_lock_shared(rm);
		epoch = rm->rm_push_epoch;
		rw_unlock_shared(rm);
		if (cow_only) {
			os_atomic_inc(&rm->rm_n_cow_push, relaxed);
		} else {
			os_atomic_inc(&rm->rm_n_pushall, relaxed);
		}
		/* The iterator may enter pageout. Hold neither mount nor commit
		 * locks while it calls back. Its return code is not the callback's. */
		{
			uint64_t p0_t0 = mach_absolute_time(), p0_us;

			push_err = vnode_iterate(rm->rm_mp, 0, rw_push_cb, &parg);
			p0_us = rw_us(p0_t0);
			os_atomic_add(&rm->rm_p0_push_tot_us, p0_us, relaxed);
			rw_gen_advance(&rm->rm_p0_push_max_us, p0_us);
			if (cow_only) {
				os_atomic_add(&rm->rm_p0_cow_us, p0_us, relaxed);
			} else if (ct != NULL && ct->p0_kind == RW_P0_BG) {
				os_atomic_add(&rm->rm_p0_bg_us, p0_us, relaxed);
			} else if (ct != NULL && ct->p0_kind == RW_P0_AGE) {
				os_atomic_add(&rm->rm_p0_age_us, p0_us, relaxed);
			}
		}
		if (eff_force) {
			os_atomic_dec(&rm->rm_in_force_all, relaxed);
		}
		if (parg.error) {
			push_err = parg.error;
		} else if (parg.yielded) {
			/* [v23] Preempted cleanly by a foreground sync_req between vnodes.
			 * Do NOT advance rm_data_flushed_gen/rm_cow_push_epoch or touch rm_push_error;
			 * rw_committer will run sync_req first and resume the remaining push after. */
			if (ct != NULL) {
				ct->yielded = true;
			}
			return 0;
		}
		if (push_err == 0) {
			if (!cow_only) {
				rw_gen_advance(&rm->rm_data_flushed_gen, dgen);
			}
			rw_gen_advance(&rm->rm_cow_push_epoch, cow_remaps);
		}
		rw_lock(rm);
		if (push_err) {
			if (rm->rm_push_error != push_err) {
				printf("apfs-rw: volume data push failed (%d), deferring commit\n", push_err);
			}
			rm->rm_push_error = push_err;
			rm->rm_push_epoch++;
		} else if (!cow_only && epoch == rm->rm_push_epoch) {
			rm->rm_push_error = 0;
		}
		rw_unlock(rm);
		if (push_err) {
			return push_err;
		}
	}

	/* [v14] Ensure all in-flight CoW strategy/pageout I/Os complete before commit. */
	rw_cow_drain_io_timed(rm, ct);

	/*
	 * [v11] Phase 1: Group-commit rendezvous under rm_cmtx. rm_cmtx is NEVER held
	 * across rw_lock, vnode_iterate, or apfs_w_io_write; only one leader at a time
	 * owns the apfs_w checkpoint ring (rm_commit_busy), while concurrent callers
	 * whose target_dirty is captured in the leader's snapshot coalesce onto it.
	 */
	lck_mtx_lock(&rm->rm_cmtx);
	wait_t0 = mach_absolute_time();
	enter_done = rm->rm_commit_done_seq;
	need_fresh = need_push || (target_dirty == 0u);
	min_snap = need_fresh ? (rm->rm_commit_snap_seq + 1u) : 0u;
	for (;;) {
		uint64_t durable_seq = __atomic_load_n(&rm->rm_durable_dirty_seq, __ATOMIC_ACQUIRE);

		if (rm->rm_broken) {
			if (waited) {
				os_atomic_add(&rm->rm_commit_lock_wait_us, rw_us(wait_t0), relaxed);
			}
			lck_mtx_unlock(&rm->rm_cmtx);
			return EIO;
		}
		if (!need_fresh && durable_seq >= target_dirty) {
			int pe = __atomic_load_n(&rm->rm_push_error, __ATOMIC_ACQUIRE);
			if (pe != 0) {
				if (waited) {
					os_atomic_add(&rm->rm_commit_lock_wait_us, rw_us(wait_t0), relaxed);
				}
				lck_mtx_unlock(&rm->rm_cmtx);
				return pe;
			}
			if (waited) {
				os_atomic_add(&rm->rm_commit_lock_wait_us, rw_us(wait_t0), relaxed);
				if (rm->rm_group_counted_seq != rm->rm_commit_done_seq) {
					rm->rm_group_counted_seq = rm->rm_commit_done_seq;
					os_atomic_inc(&rm->rm_group_commits, relaxed);
				}
				os_atomic_inc(&rm->rm_group_coalesced, relaxed);
			}
			lck_mtx_unlock(&rm->rm_cmtx);
			return 0;
		}
		if (need_fresh && rm->rm_commit_done_seq >= min_snap) {
			error = rm->rm_commit_last_err;
			if (waited) {
				os_atomic_add(&rm->rm_commit_lock_wait_us, rw_us(wait_t0), relaxed);
				if (error == 0 && rm->rm_group_counted_seq != rm->rm_commit_done_seq) {
					rm->rm_group_counted_seq = rm->rm_commit_done_seq;
					os_atomic_inc(&rm->rm_group_commits, relaxed);
				}
				if (error == 0) {
					os_atomic_inc(&rm->rm_group_coalesced, relaxed);
				}
			}
			lck_mtx_unlock(&rm->rm_cmtx);
			return error;
		}
		if (waited && rm->rm_commit_done_seq > enter_done && rm->rm_commit_last_err != 0) {
			error = rm->rm_commit_last_err;
			os_atomic_add(&rm->rm_commit_lock_wait_us, rw_us(wait_t0), relaxed);
			lck_mtx_unlock(&rm->rm_cmtx);
			return error;
		}
		if (!rm->rm_commit_busy) {
			/* [v21] Offload Phase A/B/C execution to the dedicated kernel rw_committer thread
			 * (BASEPRI_KERNEL) instead of stalling rm_lock/rm_commit_busy on a throttled daemon.
			 * Strict durability is unchanged: waiters still block until durable_dirty_seq >= target. */
			if (rm->rm_commit_offload && !eff_force && !quiesced &&
			    !rm->rm_stopping && rm->rm_committer_on &&
			    current_thread() != __atomic_load_n(&rm->rm_committer_tid, __ATOMIC_ACQUIRE)) {
				struct timespec ts = { 0, (long)APFS_RW_OFFLOAD_WAIT_MS * NSEC_PER_MSEC };
				int mr;

				lck_mtx_lock(&rm->rm_wake);
				if (!rm->rm_stopping && rm->rm_committer_on) {
					__atomic_store_n(&rm->rm_sync_commit_req, true, __ATOMIC_RELEASE);
					wakeup(&rm->rm_dirty);
					lck_mtx_unlock(&rm->rm_wake);
					waited = true;
					rm->rm_commit_waiters++;
					{
						uint64_t ow_t0 = mach_absolute_time(), ow_us;

						mr = msleep(&rm->rm_commit_done_seq, &rm->rm_cmtx, PRIBIO, "apfs-rw-offload", &ts);
						ow_us = rw_us(ow_t0);
						os_atomic_add(&rm->rm_offload_wait_tot_us, ow_us, relaxed);
						rw_gen_advance(&rm->rm_offload_wait_max_us, ow_us);
					}
					rm->rm_commit_waiters--;
					if (mr == EWOULDBLOCK && !rm->rm_commit_busy &&
					    !rm->rm_committer_active && rm->rm_commit_done_seq == enter_done) {
						os_atomic_inc(&rm->rm_offload_fallbacks, relaxed);
						os_atomic_add(&rm->rm_commit_lock_wait_us, rw_us(wait_t0), relaxed);
						rm->rm_commit_busy = true;
						rm->rm_commit_snap_seq++;
						break;
					}
					continue;
				}
				lck_mtx_unlock(&rm->rm_wake);
			}
			if (waited) {
				os_atomic_add(&rm->rm_commit_lock_wait_us, rw_us(wait_t0), relaxed);
			}
			rm->rm_commit_busy = true;
			rm->rm_commit_snap_seq++;
			break;
		}
		waited = true;
		rm->rm_commit_waiters++;
		{
			uint64_t gw_t0 = mach_absolute_time(), gw_us;

			(void)msleep(&rm->rm_commit_done_seq, &rm->rm_cmtx, PRIBIO, "apfs-rw-gcommit", NULL);
			gw_us = rw_us(gw_t0);
			os_atomic_add(&rm->rm_gcommit_wait_tot_us, gw_us, relaxed);
			rw_gen_advance(&rm->rm_gcommit_wait_max_us, gw_us);
		}
		rm->rm_commit_waiters--;
	}
	lck_mtx_unlock(&rm->rm_cmtx);

	/* Leader executes Phase A (under rm_lock), Phase B (disk I/O, no lock), Phase C (done). */
	uint64_t pa_t0, pa_us, pc_t0, pc_us, pw_t0;
	pw_t0 = mach_absolute_time();
	rw_lock(rm);
	pw_us = rw_us(pw_t0);
	have_pw = true;
	pa_t0 = mach_absolute_time();
	snap_dirty = __atomic_load_n(&rm->rm_dirty_seq, __ATOMIC_ACQUIRE);
	rm->rm_snap_dirty_seq = snap_dirty;
	/* A metadata-only commit must not publish the extents after a failed
	 * push. A later successful full pass can retry without breaking the mount. */
	if (rm->rm_push_error || rm->rm_broken || !rm->rm_dirty) {
		error = rm->rm_push_error ? rm->rm_push_error : (rm->rm_broken ? EIO : 0);
		goto unlock_a_done;
	}
	/* [v14] Refuse to commit uncommitted CoW extent remaps or while CoW I/O is in flight. */
	while (rm->rm_cow.enabled) {
		if (__atomic_load_n(&rm->rm_cow.cow_remaps_since_push, __ATOMIC_ACQUIRE) !=
		    __atomic_load_n(&rm->rm_cow_push_epoch, __ATOMIC_ACQUIRE)) {
			struct rw_push_arg parg2 = {
				.rm = rm, .error = 0, .force_all = false,
				.quiesce_skip_orphan = false, .cow_only = true,
				.yield_on_sync = false, .yielded = false,
			};
			uint64_t rsnap = __atomic_load_n(&rm->rm_cow.cow_remaps_since_push, __ATOMIC_ACQUIRE);
			int pe2;

			rw_unlock(rm);
			os_atomic_inc(&rm->rm_n_cow_push, relaxed);
			{
				uint64_t p0_t0 = mach_absolute_time(), p0_us;

				pe2 = vnode_iterate(rm->rm_mp, 0, rw_push_cb, &parg2);
				p0_us = rw_us(p0_t0);
				os_atomic_add(&rm->rm_p0_push_tot_us, p0_us, relaxed);
				os_atomic_add(&rm->rm_p0_cow_us, p0_us, relaxed);
				rw_gen_advance(&rm->rm_p0_push_max_us, p0_us);
			}
			if (parg2.error != 0) {
				pe2 = parg2.error;
			}
			if (pe2 != 0) {
				error = pe2;
				goto done;
			}
			rw_cow_drain_io_timed(rm, ct);
			rw_lock(rm);
			rw_gen_advance(&rm->rm_cow_push_epoch, rsnap);
			if (rm->rm_push_error || rm->rm_broken || !rm->rm_dirty) {
				error = rm->rm_push_error ? rm->rm_push_error : (rm->rm_broken ? EIO : 0);
				rw_unlock(rm);
				goto done;
			}
			continue;
		}
		if (__atomic_load_n(&rm->rm_cow_inflight_io, __ATOMIC_SEQ_CST) != 0u) {
			rw_unlock(rm);
			rw_cow_drain_io_timed(rm, ct);
			rw_lock(rm);
			if (rm->rm_push_error || rm->rm_broken || !rm->rm_dirty) {
				error = rm->rm_push_error ? rm->rm_push_error : (rm->rm_broken ? EIO : 0);
				rw_unlock(rm);
				goto done;
			}
			continue;
		}
		break;
	}
	t0 = mach_absolute_time();
	rw_begin(rm);
	error = apfs_wvol_flush(&rm->rm_v);
	if (error == 0) {
		error = apfs_w_commit(&rm->rm_w);
		if (error == 1) {
			/*
			 * [v6-1] Nothing on disk was asked to change (the push's pages and the
			 * superblock's mtime rewrite were the whole of it): the transaction stays
			 * committed to nothing. The clock a new file would carry is taken again at
			 * its own operation (rm_v.now, rw_begin's); the live volume just goes on.
			 */
			error = 0;
			rm->rm_dirty = false;
			__atomic_store_n(&rm->rm_last_commit_at, mach_absolute_time(), __ATOMIC_RELEASE);
			rw_unlock(rm);
			goto done;
		}
	}
	if (error == 0) {
		rm->rm_dirty = false;
		cow_reset_fresh(&rm->rm_cow);
		apfs_wvol_close(&rm->rm_v);
		if ((error = apfs_wvol_open(&rm->rm_w, (uint32_t)rm->rm_volume, &rm->rm_v)) != 0) {
			printf("apfs-rw: the volume does not open after a commit (%d)\n", error);
		}
	} else {
		printf("apfs-rw: the commit failed (%d, %s): nothing more is written to this volume\n", error,
		    rm->rm_w.why != NULL ? rm->rm_w.why : "");
	}
	if (error != 0) {
		rm->rm_broken = true;
		rm->rm_broken_why = "a commit";
		goto unlock_a_done;
	}
	l = apfs_w_take_io(&rm->rm_w);
	pa_us = rw_us(pa_t0);
	rw_unlock(rm);
	os_atomic_add(&rm->rm_phase_a_lock_tot_us, pa_us, relaxed);
	rw_gen_advance(&rm->rm_phase_a_lock_max_us, pa_us);
	/* the writes, without rm_lock or rm_cmtx; rm_commit_busy keeps the checkpoint ring single-writer */
	{
		uint64_t io_t0 = mach_absolute_time(), io_tot, fl_us;

		rm->rm_commit_flush_us = 0u;
		__asm__ volatile("" ::: "memory");
		rm->rm_commit_io_calls = 0u;
		__asm__ volatile("" ::: "memory");
		rm->rm_commit_io_blks = 0u;
		__asm__ volatile("" ::: "memory");
		rm->rm_commit_io_single_max_us = 0u;
		__atomic_store_n(&rm->rm_commit_leader_tid, current_thread(), __ATOMIC_RELEASE);
		error = l != NULL ? apfs_w_io_write(&rm->rm_dev, rm->rm_w.bs, l) : 0;
		__atomic_store_n(&rm->rm_commit_leader_tid, NULL, __ATOMIC_RELEASE);
		io_tot = rw_us(io_t0);
		fl_us = rm->rm_commit_flush_us;
		if (ct != NULL) {
			ct->dev_flush_us += fl_us;
			ct->commit_io_us += (io_tot >= fl_us) ? (io_tot - fl_us) : 0u;
			ct->io_calls += rm->rm_commit_io_calls;
			__asm__ volatile("" ::: "memory");
			ct->io_blks += rm->rm_commit_io_blks;
			if (rm->rm_commit_io_single_max_us > ct->io_single_max_us) {
				ct->io_single_max_us = rm->rm_commit_io_single_max_us;
			}
		}
	}
	rm->rm_last_blocks = l != NULL ? apfs_w_io_distinct(l) : 0;
	rm->rm_last_bytes = l != NULL ? (uint64_t)l->n * rm->rm_w.bs : 0;
	rm->rm_commit_blocks += rm->rm_last_blocks;
	rm->rm_commit_bytes += rm->rm_last_bytes;
	rw_lock_at(rm, "rw_commit (after the writes)");
	pc_t0 = mach_absolute_time();
	apfs_w_io_done(&rm->rm_w, l, error);
	if (error != 0) {
		rm->rm_broken = true;
		rm->rm_broken_why = "a commit's writes";
		printf("apfs-rw: a commit's writes failed (%d): nothing more is written to this volume; it stays as the last "
		    "commit whose writes went out\n", error);
	} else {
		if (rm->rm_w.durable >= 2u)
			__atomic_store_n(&g_apfs_last_committed_xid, rm->rm_w.durable, __ATOMIC_RELEASE);
		__atomic_store_n(&rm->rm_last_commit_at, mach_absolute_time(), __ATOMIC_RELEASE);
		apfs_w_trim(&rm->rm_w, APFS_RW_KEEP_BLOCKS);
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		(void)__atomic_fetch_add(&rm->rm_commits, 1u, __ATOMIC_RELAXED);
		rm->rm_commit_us += ns / 1000;
		if (ns / 1000 > rm->rm_commit_us_max) {
			rm->rm_commit_us_max = ns / 1000;
		}
	}
	pc_us = rw_us(pc_t0);
	rw_unlock(rm);
	rw_gen_advance(&rm->rm_phase_c_lock_max_us, pc_us);

done:
	if (have_pw) {
		os_atomic_add(&rm->rm_pa_lock_wait_tot_us, pw_us, relaxed);
		rw_gen_advance(&rm->rm_pa_lock_wait_max_us, pw_us);
	}
	lck_mtx_lock(&rm->rm_cmtx);
	rm->rm_commit_last_err = error;
	if (error == 0) {
		rw_gen_advance(&rm->rm_durable_dirty_seq, snap_dirty);
	}
	rm->rm_commit_done_seq++;
	rm->rm_commit_busy = false;
	wakeup(&rm->rm_commit_done_seq);
	lck_mtx_unlock(&rm->rm_cmtx);
	return error;
unlock_a_done:
	pa_us = rw_us(pa_t0);
	rw_unlock(rm);
	os_atomic_add(&rm->rm_phase_a_lock_tot_us, pa_us, relaxed);
	rw_gen_advance(&rm->rm_phase_a_lock_max_us, pa_us);
	goto done;
}

static int
rw_commit_ex(struct apfs_rwmount *rm, bool push, bool force_all)
{
	uint64_t target_dirty = __atomic_load_n(&rm->rm_dirty_seq, __ATOMIC_ACQUIRE);

	return rw_commit_target(rm, push, force_all, target_dirty, NULL);
}

/* ubc_msync returns errno, unlike cluster_push. Read the size once.
 * [v15] When a file was mapped PROT_WRITE and its last mapping has since been torn down
 * (VNOP_MNOMAP set n_mmap_unmap_gen == n_mmap_gen and ubc_is_mapped_writable is FALSE),
 * clear n_mmap_w atomically under rm_map_spin after a successful push so subsequent fsyncs
 * no longer pay repeated full-file synchronous ubc_msync scans. Active writable mappings
 * always retain n_mmap_w == 1 and full POSIX fsync durability. */
static int
rw_push_data(vnode_t vp)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	off_t end = ubc_getsize(vp);
	uint64_t snap_mgen, snap_unmap;
	int slot, error = 0;

	lck_spin_lock(&rm->rm_map_spin);
	snap_mgen = node->n_mmap_gen;
	snap_unmap = node->n_mmap_unmap_gen;
	lck_spin_unlock(&rm->rm_map_spin);
	if (end != 0) {
		slot = rw_cow_sync_enter(rm, node);
		error = ubc_msync(vp, 0, end, NULL, UBC_PUSHDIRTY | UBC_SYNC);
		rw_cow_sync_leave(rm, slot, node, error);
	}
	if (error == 0 && snap_mgen != 0u && snap_unmap == snap_mgen && !ubc_is_mapped_writable(vp)) {
		lck_spin_lock(&rm->rm_map_spin);
		if (node->n_mmap_w != 0u && node->n_mmap_gen == snap_mgen) {
			__atomic_store_n(&node->n_mmap_w, 0u, __ATOMIC_RELEASE);
			os_atomic_inc(&rm->rm_n_mmap_unmap_clr, relaxed);
		}
		lck_spin_unlock(&rm->rm_map_spin);
	}
	return error;
}

static int rw_push_sync(vnode_t vp);

static int
rw_push_cb(vnode_t vp, void *arg)
{
	struct rw_push_arg *pa = arg;
	struct apfs_rwnode *node;
	uint64_t wgen, fgen, cgen, cpgen, pb0;
	uint32_t mw, fm;
	bool cow_dirty;
	int e;

	if (pa->yield_on_sync &&
	    __atomic_load_n(&pa->rm->rm_sync_commit_req, __ATOMIC_ACQUIRE)) {
		pa->yielded = true;
		return VNODE_RETURNED_DONE;
	}
	if (!vnode_isreg(vp)) {
		return VNODE_RETURNED;
	}
	node = NODE(vp);
	if (node->n_gone) {
		return VNODE_RETURNED;
	}
	/* [v11] At end-of-run quiesce, orphan files are unconditionally purged by
	 * apfs_fs_orphans on next mount; skip pushing their dead dirty pages. */
	if (pa->quiesce_skip_orphan && node->n_orphan) {
		os_atomic_inc(&pa->rm->rm_n_orphan_skip, relaxed);
		return VNODE_RETURNED;
	}
	wgen = __atomic_load_n(&node->n_write_gen, __ATOMIC_ACQUIRE);
	fgen = __atomic_load_n(&node->n_flushed_gen, __ATOMIC_ACQUIRE);
	cgen = __atomic_load_n(&node->n_cow_gen, __ATOMIC_ACQUIRE);
	cpgen = __atomic_load_n(&node->n_cow_pushed_gen, __ATOMIC_ACQUIRE);
	cow_dirty = (cgen != cpgen);
	mw = __atomic_load_n(&node->n_mmap_w, __ATOMIC_ACQUIRE);
	fm = __atomic_load_n(&node->n_force_msync, __ATOMIC_ACQUIRE);
	/* [v14] On cow_only pushes triggered solely by cow_remaps_since_push, ONLY push
	 * vnodes that have an unpushed CoW blockmap remap; NEVER push unrelated n_mmap_w vnodes. */
	if (pa->cow_only) {
		if (!cow_dirty) {
			os_atomic_inc(&pa->rm->rm_n_push_skip, relaxed);
			return VNODE_RETURNED;
		}
	} else if (!cow_dirty && wgen == fgen && (!pa->force_all || (mw == 0u && fm == 0u))) {
		/* [v10] Even under force_all, clean non-mmap vnodes have no dirty pages:
		 * XNU passes max_protection to VNOP_MMAP, so mprotect(PROT_WRITE) sets n_mmap_w. */
		os_atomic_inc(&pa->rm->rm_n_push_skip, relaxed);
		return VNODE_RETURNED;
	}
	os_atomic_inc(&pa->rm->rm_n_push_vnodes, relaxed);
	if (pa->force_all) {
		if (mw != 0u) {
			os_atomic_inc(&pa->rm->rm_q_mmap_v, relaxed);
		} else {
			os_atomic_inc(&pa->rm->rm_q_reg_v, relaxed);
		}
	}
	pb0 = __atomic_load_n(&node->n_push_blk, __ATOMIC_RELAXED);
	if (mw != 0u || fm != 0u) {
		e = rw_push_data(vp);
	} else {
		e = rw_push_sync(vp);
		if (e != 0) {
			__atomic_store_n(&node->n_force_msync, 1u, __ATOMIC_RELEASE);
		}
	}
	{
		uint64_t pb1 = __atomic_load_n(&node->n_push_blk, __ATOMIC_RELAXED);
		uint64_t dblk = (pb1 >= pb0) ? (pb1 - pb0) : 0u;

		if (dblk > __atomic_load_n(&pa->rm->rm_p0_max_blk, __ATOMIC_RELAXED)) {
			lck_spin_lock(&pa->rm->rm_map_spin);
			if (dblk > pa->rm->rm_p0_max_blk) {
				pa->rm->rm_p0_max_blk = dblk;
				pa->rm->rm_p0_max_ino = node->n_id;
			}
			lck_spin_unlock(&pa->rm->rm_map_spin);
		}
	}
	if (e != 0) {
		pa->error = e;
		return VNODE_RETURNED_DONE;
	}
	__atomic_store_n(&node->n_dirty_blk, 0u, __ATOMIC_RELEASE);
	if (wgen > fgen) {
		rw_gen_advance(&node->n_flushed_gen, wgen);
	}
	if (cgen > cpgen) {
		rw_gen_advance(&node->n_cow_pushed_gen, cgen);
	}
	return VNODE_RETURNED;
}

static __attribute__((noinline)) void
rw_ct_zero(struct rw_commit_timing *ct)
{
	bzero(ct, sizeof(*ct));
}

static __attribute__((noinline)) void
rw_record_commit_timing(struct apfs_rwmount *rm, const struct rw_commit_timing *ct)
{
	if (ct->cow_drain_us != 0u) {
		os_atomic_add(&rm->rm_fsync_cow_drain_tot_us, ct->cow_drain_us, relaxed);
		rw_gen_advance(&rm->rm_fsync_cow_drain_max_us, ct->cow_drain_us);
	}
	if (ct->commit_io_us != 0u) {
		os_atomic_add(&rm->rm_fsync_commit_io_tot_us, ct->commit_io_us, relaxed);
		if (ct->commit_io_us > __atomic_load_n(&rm->rm_fsync_commit_io_max_us, __ATOMIC_RELAXED)) {
			lck_spin_lock(&rm->rm_map_spin);
			if (ct->commit_io_us > rm->rm_fsync_commit_io_max_us) {
				rm->rm_fsync_commit_io_max_us = ct->commit_io_us;
				rm->rm_slow_io_calls = ct->io_calls;
				__asm__ volatile("" ::: "memory");
				rm->rm_slow_io_blks = ct->io_blks;
				__asm__ volatile("" ::: "memory");
				rm->rm_slow_io_single_max_us = ct->io_single_max_us;
			}
			lck_spin_unlock(&rm->rm_map_spin);
		}
	}
	if (ct->io_calls != 0u) {
		os_atomic_add(&rm->rm_fsync_io_calls_tot, ct->io_calls, relaxed);
		rw_gen_advance(&rm->rm_fsync_io_calls_max, ct->io_calls);
		rw_gen_advance(&rm->rm_fsync_io_blks_max, ct->io_blks);
		rw_gen_advance(&rm->rm_fsync_io_single_max_us, ct->io_single_max_us);
	}
	if (ct->dev_flush_us != 0u) {
		os_atomic_add(&rm->rm_fsync_dev_flush_tot_us, ct->dev_flush_us, relaxed);
		rw_gen_advance(&rm->rm_fsync_dev_flush_max_us, ct->dev_flush_us);
	}
}

static void
rw_committer(void *arg, __unused wait_result_t wr)
{
	struct apfs_rwmount *rm = arg;
	uint64_t data_since = 0;
	uint32_t bg_yields = 0;

	__atomic_store_n(&rm->rm_committer_tid, current_thread(), __ATOMIC_RELEASE);
	lck_mtx_lock(&rm->rm_wake);
	while (!rm->rm_stopping) {
		struct timespec ts = { APFS_RW_IDLE_SECS, 0 };
		bool dirty = __atomic_load_n(&rm->rm_dirty, __ATOMIC_ACQUIRE);
		bool has_data = __atomic_load_n(&rm->rm_data_gen, __ATOMIC_ACQUIRE) !=
		    __atomic_load_n(&rm->rm_data_flushed_gen, __ATOMIC_ACQUIRE);
		bool sync_req = __atomic_load_n(&rm->rm_sync_commit_req, __ATOMIC_ACQUIRE);
		bool bg_req = rm->rm_bg_commit_req;
		bool do_now = sync_req || rm->rm_commit_now;
		bool do_bg = false;
		bool do_age = false;
		uint64_t wait_ns = (uint64_t)APFS_RW_IDLE_SECS * NSEC_PER_SEC;

		if (!do_now && bg_req && !rm->rm_broken) {
			uint64_t bg_ns = 0u;
			uint64_t bg_win = (uint64_t)APFS_RW_BG_FSYNC_COALESCE_MS * NSEC_PER_MSEC;
			uint64_t now = mach_absolute_time();

			if (now >= rm->rm_bg_commit_at) {
				absolutetime_to_nanoseconds(now - rm->rm_bg_commit_at, &bg_ns);
			}
			if (bg_ns >= bg_win || __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) != 0u) {
				do_bg = true;
			} else {
				uint64_t rem = bg_win - bg_ns;
				if (rem < wait_ns) {
					wait_ns = rem;
				}
			}
		}
		if (!do_now && !do_bg && (dirty || has_data) && !rm->rm_broken) {
			uint64_t age_ns, left_ns, since;
			/* [v7-1] the age is the age: v6 took the fsync window (500 ms) for it when that was shorter */
			const uint32_t age_ms = APFS_RW_COMMIT_AGE_MS;

			if (dirty) {
				since = rm->rm_dirty_at;
				data_since = 0;
			} else {
				if (data_since == 0) {
					data_since = mach_absolute_time();
				}
				since = data_since;
			}
			absolutetime_to_nanoseconds(mach_absolute_time() - since, &age_ns);
			if (age_ns >= (uint64_t)age_ms * NSEC_PER_MSEC) {
				do_age = true;
			} else {
				left_ns = (uint64_t)age_ms * NSEC_PER_MSEC - age_ns;
				if (left_ns < wait_ns) {
					wait_ns = left_ns;
				}
			}
		} else if (!do_now && !do_bg && !bg_req) {
			data_since = 0;
		}
		if (do_now || do_bg || do_age) {
			bool was_now = rm->rm_commit_now;
			bool quiesced_now = __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) != 0u;
			bool force_push_now = rm->rm_stopping || quiesced_now;
			bool clear_bg = (do_bg || force_push_now || (do_age && has_data));
			uint64_t snap_push_gen, done_push_gen, target;
			bool need_push_now;
			struct rw_commit_timing kct;
			int error;

			rm->rm_commit_now = false;
			if (sync_req) {
				__atomic_store_n(&rm->rm_sync_commit_req, false, __ATOMIC_RELEASE);
			}
			if (clear_bg) {
				rm->rm_bg_commit_req = false;
			}
			lck_mtx_unlock(&rm->rm_wake);

			lck_mtx_lock(&rm->rm_cmtx);
			rm->rm_committer_active = true;
			snap_push_gen = rm->rm_sync_push_req_gen;
			done_push_gen = rm->rm_sync_push_done_gen;
			lck_mtx_unlock(&rm->rm_cmtx);

			/* [v23] Bug A+C fix:
			 *  - Remove cow_remap_pending from need_push_now so foreground sync_req
			 *    passes need_push_now = false and rw_commit_target() runs targeted
			 *    cow_only push (only cgen != cpgen vnodes) instead of full pushall.
			 *  - Always prioritize pending sync_req over do_bg/do_age, and leave
			 *    rm_bg_commit_req set when sync_req runs a non-pushing commit so the
			 *    bounded 250 ms bg flush still runs right after. */
			if (do_bg || (snap_push_gen > done_push_gen) || force_push_now) {
				need_push_now = true;
			} else if (sync_req) {
				need_push_now = false;
			} else {
				need_push_now = has_data;
			}
			rw_ct_zero(&kct);
			if (do_bg) {
				kct.p0_kind = RW_P0_BG;
			} else if (do_age) {
				kct.p0_kind = RW_P0_AGE;
			}
			kct.yield_on_sync = (do_bg || do_age) && !sync_req && !force_push_now &&
			    (snap_push_gen <= done_push_gen) && (bg_yields < 2u);
			target = __atomic_load_n(&rm->rm_dirty_seq, __ATOMIC_ACQUIRE);
			error = rw_commit_target(rm, need_push_now, false, target, &kct);
			if (kct.yielded && error == 0) {
				bg_yields++;
				lck_mtx_lock(&rm->rm_cmtx);
				rm->rm_committer_active = false;
				wakeup(&rm->rm_commit_done_seq);
				lck_mtx_unlock(&rm->rm_cmtx);
				lck_mtx_lock(&rm->rm_wake);
				if (clear_bg) {
					rm->rm_bg_commit_req = true;
				}
				continue;
			}
			if (do_bg || do_age) {
				bg_yields = 0u;
			}
			if (sync_req) {
				os_atomic_inc(&rm->rm_offload_commits, relaxed);
			} else if (was_now) {
				(void)__atomic_fetch_add(&rm->rm_c_dirty, 1u, __ATOMIC_RELAXED);
			} else if (do_bg) {
				(void)__atomic_fetch_add(&rm->rm_c_fsync, 1u, __ATOMIC_RELAXED);
			} else {
				(void)__atomic_fetch_add(&rm->rm_c_age, 1u, __ATOMIC_RELAXED);
			}
			if (error == 0 && need_push_now) {
				data_since = 0;
			}
			if (kct.commit_io_us != 0u) {
				rw_gen_advance(&rm->rm_offload_io_max_us, kct.commit_io_us);
			}
			if (kct.dev_flush_us != 0u) {
				rw_gen_advance(&rm->rm_offload_flush_max_us, kct.dev_flush_us);
			}
			if (sync_req || do_bg) {
				rw_record_commit_timing(rm, &kct);
			}
			lck_mtx_lock(&rm->rm_cmtx);
			if (error == 0 && need_push_now && snap_push_gen > rm->rm_sync_push_done_gen) {
				rm->rm_sync_push_done_gen = snap_push_gen;
			}
			if (error != 0 && (sync_req || snap_push_gen > done_push_gen)) {
				rm->rm_commit_last_err = error;
				rm->rm_commit_done_seq++;
			}
			rm->rm_committer_active = false;
			wakeup(&rm->rm_commit_done_seq);
			lck_mtx_unlock(&rm->rm_cmtx);

			lck_mtx_lock(&rm->rm_wake);
			if (error && !rm->rm_broken && !rm->rm_stopping) {
				/* An aged dirty transaction is still aged after failure. */
				struct timespec delay = { 1, 0 };
				(void)msleep(&rm->rm_dirty, &rm->rm_wake, PRIBIO, "apfs-rw-retry", &delay);
			}
			continue;
		}
		if (wait_ns == 0u) {
			wait_ns = NSEC_PER_MSEC;
		}
		ts.tv_sec = (long)(wait_ns / NSEC_PER_SEC);
		ts.tv_nsec = (long)(wait_ns % NSEC_PER_SEC);     /* (never 0 and 0: that would be no time limit) */
		(void)msleep(&rm->rm_dirty, &rm->rm_wake, PRIBIO, "apfs-rw-commit", &ts);
	}
	rm->rm_committer_on = false;
	__atomic_store_n(&rm->rm_committer_tid, NULL, __ATOMIC_RELEASE);
	wakeup(&rm->rm_committer_on);
	lck_mtx_unlock(&rm->rm_wake);
	lck_mtx_lock(&rm->rm_cmtx);
	wakeup(&rm->rm_commit_done_seq);
	lck_mtx_unlock(&rm->rm_cmtx);
}

/* ---- nodes ---- */

static struct apfs_rwnode *
node_find(struct apfs_rwmount *rm, uint64_t id)
{
	struct apfs_rwnode *n = rm->rm_hash[id & (APFS_RW_HASH - 1)];

	while (n != NULL && n->n_id != id) {
		n = n->n_next;
	}
	return n;
}

static void
node_unhash(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	struct apfs_rwnode **link = &rm->rm_hash[node->n_id & (APFS_RW_HASH - 1)];

	while (*link != NULL && *link != node) {
		link = &(*link)->n_next;
	}
	if (*link == node) {
		*link = node->n_next;
	}
}

/* NODE's run holding LBLK, from its cache: 1 and *PBLK (0: a hole), *LEFT blocks from LBLK on; 0 if not known */
static int
map_find(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t lblk, uint64_t *pblk, uint64_t *left)
{
	int found = 0;

	lck_spin_lock(&rm->rm_map_spin);
	for (uint32_t i = 0; i < node->n_nmap; i++) {
		if (lblk >= node->n_map[i].lblk && lblk < node->n_map[i].lblk + node->n_map[i].len) {
			*pblk = node->n_map[i].pblk == 0 ? 0 : node->n_map[i].pblk + (lblk - node->n_map[i].lblk);
			*left = node->n_map[i].lblk + node->n_map[i].len - lblk;
			found = 1;
			break;
		}
	}
	lck_spin_unlock(&rm->rm_map_spin);
	return found;
}

static void
map_put(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t lblk, uint64_t pblk, uint64_t len)
{
	lck_spin_lock(&rm->rm_map_spin);
	/* (a run that overlaps one known goes: a hole filled is a hole no longer) */
	for (uint32_t i = 0; i < node->n_nmap;) {
		if (lblk < node->n_map[i].lblk + node->n_map[i].len && node->n_map[i].lblk < lblk + len) {
			node->n_map[i] = node->n_map[--node->n_nmap];
		} else {
			i++;
		}
	}
	if (node->n_nmap < N_MAPS) {
		node->n_map[node->n_nmap++] = (typeof(node->n_map[0])){ lblk, pblk, len };
	} else {
		node->n_map[node->n_map_next++ % N_MAPS] = (typeof(node->n_map[0])){ lblk, pblk, len };
	}
	lck_spin_unlock(&rm->rm_map_spin);
}

static void
map_drop(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	lck_spin_lock(&rm->rm_map_spin);
	node->n_nmap = 0;
	lck_spin_unlock(&rm->rm_map_spin);
}

static enum vtype
vtype_of(uint16_t mode)
{
	return IFTOVT((mode_t)mode);
}

/*
 * The vnode of inode ID: the one it has, or a new one (ENOENT: no such inode). No lock held: the node table has its
 * own (rm_nlock), and the inode is looked at under the lock, shared.
 */
static int
rw_vget(struct apfs_rwmount *rm, uint64_t id, vnode_t dvp, struct componentname *cnp, vnode_t *vpp)
{
	struct vnode_fsparam param;
	struct apfs_fs_inode st;
	struct apfs_rwnode *node, *fresh = NULL;
	vnode_t vp;
	int error;

	for (;;) {
		lck_mtx_lock(&rm->rm_nlock);
		node = node_find(rm, id);
		if (node != NULL && (node->n_state & N_CREATING)) {
			node->n_state |= N_WANTED;
			msleep(node, &rm->rm_nlock, PINOD | PDROP, "apfs-rw-vget", NULL);
			continue;
		}
		if (node != NULL && node->n_vp != NULLVP) {
			uint32_t vid = node->n_vid;

			vp = node->n_vp;
			lck_mtx_unlock(&rm->rm_nlock);
			if (vnode_getwithvid(vp, vid) == 0) {
				if (fresh != NULL) {
					kfree_type(struct apfs_rwnode, fresh);
				}
				*vpp = vp;
				return 0;
			}
			tsleep(rm, PINOD, "apfs-rw-reclaim", 1);        /* (on its way out: a moment) */
			continue;
		}
		lck_mtx_unlock(&rm->rm_nlock);
		/* a vnode to make: what the inode is (and the node, allocated with no lock held) */
		rw_lock_shared(rm);
		error = apfs_fs_stat(&rm->rm_v, id, &st);
		rw_unlock_shared(rm);
		if (error != 0) {
			if (fresh != NULL) {
				kfree_type(struct apfs_rwnode, fresh);
			}
			return error;
		}
		if (fresh == NULL) {
			fresh = kalloc_type(struct apfs_rwnode, Z_WAITOK | Z_ZERO | Z_NOFAIL);
		}
		lck_mtx_lock(&rm->rm_nlock);
		if (node_find(rm, id) != NULL) {
			lck_mtx_unlock(&rm->rm_nlock);  /* (another thread got there first) */
			continue;
		}
		node = fresh;
		fresh = NULL;
		node->n_mount = rm;
		node->n_id = id;
		node->n_type = vtype_of(st.mode);
		node->n_state = N_CREATING;
		node->n_next = rm->rm_hash[id & (APFS_RW_HASH - 1)];
		rm->rm_hash[id & (APFS_RW_HASH - 1)] = node;
		lck_mtx_unlock(&rm->rm_nlock);
		break;
	}

	bzero(&param, sizeof(param));
	param.vnfs_mp = rm->rm_mp;
	param.vnfs_vtype = node->n_type;
	param.vnfs_str = "apfs";
	param.vnfs_dvp = dvp;
	param.vnfs_fsnode = node;
	param.vnfs_vops = apfs_rw_vnodeop_p;
	param.vnfs_markroot = (id == APFS_ROOT_DIR_INO_NUM);
	param.vnfs_filesize = node->n_type == VREG ? (off_t)st.size : 0;
	param.vnfs_cnp = cnp;
	param.vnfs_flags = VNFS_NOCACHE | VNFS_CANTCACHE;
	{
		uint64_t t0 = mach_absolute_time();

		error = vnode_create(VNCREATE_FLAVOR, VCREATESIZE, &param, &vp);
		rm->rm_t_vcreate += rw_us(t0);
		rm->rm_n_vcreate++;
	}

	lck_mtx_lock(&rm->rm_nlock);
	if (!error) {
		node->n_vp = vp;
		node->n_vid = vnode_vid(vp);
	}
	if (node->n_state & N_WANTED) {
		wakeup(node);
	}
	node->n_state &= ~(uint32_t)(N_CREATING | N_WANTED);
	if (error) {
		node_unhash(rm, node);
	}
	lck_mtx_unlock(&rm->rm_nlock);
	if (error) {
		kfree_type(struct apfs_rwnode, node);
	} else {
		*vpp = vp;
	}
	return error;
}

/* ---- name lookup ---- */

static int
apfs_rw_lookup(struct vnop_lookup_args *ap)
{
	vnode_t dvp = ap->a_dvp;
	struct componentname *cnp = ap->a_cnp;
	struct apfs_rwnode *dir = NODE(dvp);
	struct apfs_rwmount *rm = dir->n_mount;
	uint64_t id;
	uint8_t dtype;
	int error;

	*ap->a_vpp = NULLVP;
	if (dir->n_type != VDIR) {
		return ENOTDIR;
	}
	if (cnp->cn_namelen == 1 && cnp->cn_nameptr[0] == '.') {
		error = vnode_get(dvp);
		if (!error) {
			*ap->a_vpp = dvp;
		}
		return error;
	}
	if (cnp->cn_flags & ISDOTDOT) {
		struct apfs_fs_inode st;

		rw_lock_shared(rm);
		error = dir->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, dir->n_id, &st);
		rw_unlock_shared(rm);
		if (error) {
			return error;
		}
		id = dir->n_id == APFS_ROOT_DIR_INO_NUM ? APFS_ROOT_DIR_INO_NUM : st.parent;
		return rw_vget(rm, id, NULLVP, NULL, ap->a_vpp);
	}
	rw_lock_shared(rm);
	error = dir->n_gone ? ENOENT : apfs_fs_lookup(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen,
	    &id, &dtype);
	rw_unlock_shared(rm);
	if (error == ENOENT) {
		if (!dir->n_gone && (cnp->cn_flags & ISLASTCN) && (cnp->cn_nameiop == CREATE || cnp->cn_nameiop == RENAME)) {
			return EJUSTRETURN;
		}
		return ENOENT;
	}
	if (error) {
		return error;
	}
	return rw_vget(rm, id, dvp, cnp, ap->a_vpp);
}

/* ---- making ---- */

/* What VAP asks of a new inode, into A and the mask (the parent's class when it asks for none) */
static uint32_t
rw_attr_from(struct vnode_attr *vap, enum vtype type, uint32_t dir_pclass, struct apfs_fs_attr *a)
{
	uint32_t mask = APFS_SET_PCLASS;

	bzero(a, sizeof(*a));
	a->mode = (uint16_t)(VTTOIF(type) | (type == VDIR || type == VLNK ? 0755 : 0644));
	a->pclass = dir_pclass != 0 ? dir_pclass : PROTECTION_CLASS_C;
	if (vap == NULL) {
		return mask;
	}
	if (VATTR_IS_ACTIVE(vap, va_mode)) {
		a->mode = (uint16_t)(VTTOIF(type) | (vap->va_mode & ALLPERMS));
		VATTR_SET_SUPPORTED(vap, va_mode);
	}
	if (VATTR_IS_ACTIVE(vap, va_uid)) {
		a->owner = vap->va_uid;
		mask |= APFS_SET_OWNER;
		VATTR_SET_SUPPORTED(vap, va_uid);
	}
	if (VATTR_IS_ACTIVE(vap, va_gid)) {
		a->group = vap->va_gid;
		mask |= APFS_SET_GROUP;
		VATTR_SET_SUPPORTED(vap, va_gid);
	}
	if (VATTR_IS_ACTIVE(vap, va_flags)) {
		a->bsd_flags = vap->va_flags & ~(uint32_t)UF_COMPRESSED;
		mask |= APFS_SET_FLAGS;
		VATTR_SET_SUPPORTED(vap, va_flags);
	}
	if (VATTR_IS_ACTIVE(vap, va_create_time)) {
		a->btime = (uint64_t)vap->va_create_time.tv_sec * 1000000000ull + (uint64_t)vap->va_create_time.tv_nsec;
		mask |= APFS_SET_BTIME;
		VATTR_SET_SUPPORTED(vap, va_create_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_modify_time)) {
		a->mtime = (uint64_t)vap->va_modify_time.tv_sec * 1000000000ull + (uint64_t)vap->va_modify_time.tv_nsec;
		mask |= APFS_SET_MTIME;
		VATTR_SET_SUPPORTED(vap, va_modify_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_access_time)) {
		a->atime = (uint64_t)vap->va_access_time.tv_sec * 1000000000ull + (uint64_t)vap->va_access_time.tv_nsec;
		mask |= APFS_SET_ATIME;
		VATTR_SET_SUPPORTED(vap, va_access_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_change_time)) {
		a->ctime = (uint64_t)vap->va_change_time.tv_sec * 1000000000ull + (uint64_t)vap->va_change_time.tv_nsec;
		mask |= APFS_SET_CTIME;
		VATTR_SET_SUPPORTED(vap, va_change_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_dataprotect_class)) {
		if (vap->va_dataprotect_class != 0) {
			a->pclass = vap->va_dataprotect_class;
		}
		VATTR_SET_SUPPORTED(vap, va_dataprotect_class);
	}
	VATTR_SET_SUPPORTED(vap, va_type);
	return mask;
}

static uint32_t
rw_new_docid(struct apfs_rwmount *rm)
{
	struct apfs_superblock *vsb = VSBW(rm);

	if (vsb->apfs_next_doc_id < 3) {
		vsb->apfs_next_doc_id = 3;
	}
	return vsb->apfs_next_doc_id++;
}

static int
rw_make(vnode_t dvp, vnode_t *vpp, struct componentname *cnp, struct vnode_attr *vap, enum vtype type, const char *target)
{
	struct apfs_rwnode *dir = NODE(dvp);
	struct apfs_rwmount *rm = dir->n_mount;
	struct apfs_fs_inode pst;
	struct apfs_fs_attr a;
	uint32_t mask;
	uint64_t id = 0;
	int error;

	if (cnp->cn_namelen > 255) {
		return ENAMETOOLONG;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) != 0 || (error = (dir->n_gone ? ENOENT : 0)) != 0 ||
	    (error = apfs_fs_stat(&rm->rm_v, dir->n_id, &pst)) != 0) {
		rw_unlock(rm);
		return error;
	}
	rw_begin(rm);
	mask = rw_attr_from(vap, type, pst.pclass, &a);
	if ((mask & APFS_SET_FLAGS) && (a.bsd_flags & UF_TRACKED)) {
		a.docid = rw_new_docid(rm);
		mask |= APFS_SET_DOCID;
	}
	{
		uint64_t t0 = mach_absolute_time();

		error = apfs_fs_make(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen, mask, &a, target, 0, &id);
		rm->rm_t_make += rw_us(t0);
		rm->rm_n_make++;
	}
	error = rw_changed(rm, error, "making a file");
	rw_unlock(rm);
	if (error) {
		return error;
	}
	return rw_vget(rm, id, dvp, cnp, vpp);
}

static int
apfs_rw_create(struct vnop_create_args *ap)
{
	return rw_make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, VREG, NULL);
}

static int
apfs_rw_mkdir(struct vnop_mkdir_args *ap)
{
	return rw_make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, VDIR, NULL);
}

static int
apfs_rw_symlink(struct vnop_symlink_args *ap)
{
	if (strlen(ap->a_target) >= MAXPATHLEN) {
		return ENAMETOOLONG;
	}
	return rw_make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, VLNK, ap->a_target);
}

/* Only a socket's name (bind): devices live in devfs, and a FIFO would want fifofs's operations */
static int
apfs_rw_mknod(struct vnop_mknod_args *ap)
{
	if (ap->a_vap->va_type != VSOCK) {
		return ENOTSUP;
	}
	return rw_make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, ap->a_vap->va_type, NULL);
}

/* ---- removing, linking, renaming ---- */

static int
apfs_rw_remove(struct vnop_remove_args *ap)
{
	struct apfs_rwnode *dir = NODE(ap->a_dvp), *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = dir->n_mount;
	bool orphaned = false;
	int error;

	if (node->n_type == VDIR) {
		return EPERM;
	}
	if ((ap->a_flags & VNODE_REMOVE_NODELETEBUSY) && vnode_isinuse(ap->a_vp, 0)) {
		return EBUSY;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) == 0) {
		rw_begin(rm);
		/* (the last name of a file: an orphan while its vnode lives -- see apfs_rw_inactive) */
		uint64_t t0 = mach_absolute_time();

		error = rm->rm_cow.enabled ?
		    apfs_cow_remove(&rm->rm_v, &rm->rm_cow, dir->n_id, ap->a_cnp->cn_nameptr, (size_t)ap->a_cnp->cn_namelen, true,
		        &orphaned) :
		    apfs_fs_remove(&rm->rm_v, dir->n_id, ap->a_cnp->cn_nameptr, (size_t)ap->a_cnp->cn_namelen, true,
		        &orphaned);
		rm->rm_t_remove += rw_us(t0);
		rm->rm_n_remove++;
		error = rw_changed(rm, error, "removing a name");
		if (error == 0 && orphaned) {
			node->n_orphan = true;
		}
	}
	rw_unlock(rm);
	return error;
}

static int
apfs_rw_rmdir(struct vnop_rmdir_args *ap)
{
	struct apfs_rwnode *dir = NODE(ap->a_dvp), *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = dir->n_mount;
	bool orphaned = false;
	int error;

	if (node->n_type != VDIR) {
		return ENOTDIR;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) == 0) {
		rw_begin(rm);
		error = apfs_fs_remove(&rm->rm_v, dir->n_id, ap->a_cnp->cn_nameptr, (size_t)ap->a_cnp->cn_namelen, false,
		    &orphaned);
		error = rw_changed(rm, error, "removing a directory");
		if (error == 0) {
			node->n_gone = true;
		}
	}
	rw_unlock(rm);
	return error;
}

static int
apfs_rw_link(struct vnop_link_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp), *dir = NODE(ap->a_tdvp);
	struct apfs_rwmount *rm = dir->n_mount;
	int error;

	if (node->n_type == VDIR) {
		return EPERM;
	}
	if (ap->a_cnp->cn_namelen > 255) {
		return ENAMETOOLONG;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) == 0) {
		rw_begin(rm);
		error = (node->n_orphan || node->n_gone || dir->n_gone) ? ENOENT :
		    apfs_fs_link(&rm->rm_v, node->n_id, dir->n_id, ap->a_cnp->cn_nameptr, (size_t)ap->a_cnp->cn_namelen);
		error = rw_changed(rm, error, "linking");
	}
	rw_unlock(rm);
	return error;
}

static int
rw_rename(vnode_t fdvp, vnode_t fvp, struct componentname *fcnp, vnode_t tdvp, vnode_t tvp, struct componentname *tcnp,
    uint32_t flags)
{
	struct apfs_rwnode *fdir = NODE(fdvp), *tdir = NODE(tdvp), *node = NODE(fvp);
	struct apfs_rwmount *rm = node->n_mount;
	uint64_t orphan = 0;
	int error;

	if (tcnp->cn_namelen > 255) {
		return ENAMETOOLONG;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) == 0) {
		rw_begin(rm);
		error = (fdir->n_gone || tdir->n_gone) ? ENOENT :
		    (rm->rm_cow.enabled ?
		        apfs_cow_rename(&rm->rm_v, &rm->rm_cow, fdir->n_id, fcnp->cn_nameptr, (size_t)fcnp->cn_namelen, tdir->n_id,
		            tcnp->cn_nameptr, (size_t)tcnp->cn_namelen, flags, tvp != NULLVP, &orphan) :
		        apfs_fs_rename(&rm->rm_v, fdir->n_id, fcnp->cn_nameptr, (size_t)fcnp->cn_namelen, tdir->n_id,
		            tcnp->cn_nameptr, (size_t)tcnp->cn_namelen, flags, tvp != NULLVP, &orphan));
		error = rw_changed(rm, error, "renaming");
		if (error == 0 && tvp != NULLVP && !(flags & APFS_RENAME_SWAP) && NODE(tvp) != node) {
			struct apfs_rwnode *t = NODE(tvp);

			if (orphan != 0 && orphan == t->n_id) {
				t->n_orphan = true;
			} else if (t->n_type == VDIR) {
				t->n_gone = true;
			}
		}
	}
	rw_unlock(rm);
	if (!error) {
		vnode_update_identity(fvp, tdvp, tcnp->cn_nameptr, tcnp->cn_namelen, tcnp->cn_hash,
		    VNODE_UPDATE_PARENT | VNODE_UPDATE_NAME);
		if ((flags & APFS_RENAME_SWAP) && tvp != NULLVP) {
			vnode_update_identity(tvp, fdvp, fcnp->cn_nameptr, fcnp->cn_namelen, fcnp->cn_hash,
			    VNODE_UPDATE_PARENT | VNODE_UPDATE_NAME);
		}
	}
	return error;
}

static int
apfs_rw_rename(struct vnop_rename_args *ap)
{
	return rw_rename(ap->a_fdvp, ap->a_fvp, ap->a_fcnp, ap->a_tdvp, ap->a_tvp, ap->a_tcnp, 0);
}

/*
 * renamex_np(2): RENAME_SWAP exchanges two names (iOS saves files "atomically" so -- usermanagerd's sessions among
 * them), RENAME_EXCL refuses an existing target.
 */
static int
apfs_rw_renamex(struct vnop_renamex_args *ap)
{
	if (ap->a_flags & ~(VFS_RENAME_SWAP | VFS_RENAME_EXCL)) {
		return ENOTSUP;
	}
	if (ap->a_flags == VFS_RENAME_EXCL) {
		if (ap->a_tvp != NULLVP) {
			return EEXIST;
		}
		return rw_rename(ap->a_fdvp, ap->a_fvp, ap->a_fcnp, ap->a_tdvp, NULLVP, ap->a_tcnp, 0);
	}
	if (ap->a_flags != VFS_RENAME_SWAP) {
		return EINVAL;
	}
	if (ap->a_tvp == NULLVP) {
		return ENOENT;
	}
	if (NODE(ap->a_fvp) == NODE(ap->a_tvp)) {
		return 0;
	}
	return rw_rename(ap->a_fdvp, ap->a_fvp, ap->a_fcnp, ap->a_tdvp, ap->a_tvp, ap->a_tcnp, APFS_RENAME_SWAP);
}

/* ---- clonefile(2): a copy of a file, a link or a tree, at once (blocks of its own here, not shared) ---- */

static int rw_clone_tree(struct apfs_rwmount *rm, vnode_t svp, vnode_t dvp, uint32_t flags, uid_t uid, gid_t gid);

static int
rw_clone_node(vnode_t svp, vnode_t dvp, struct componentname *cnp, struct vnode_attr *vap, uint32_t flags, bool with_acl,
    vnode_t *vpp)
{
	struct apfs_rwnode *src = NODE(svp), *dir = NODE(dvp);
	struct apfs_rwmount *rm = src->n_mount;
	struct apfs_fs_inode st;
	struct apfs_fs_attr a;
	char *target = NULL;
	uint32_t mask, tlen = 0;
	uint64_t id = 0;
	int error;

	if (cnp->cn_namelen > 255) {
		return ENAMETOOLONG;
	}
	if (src->n_type == VREG && (error = rw_push_data(svp)) != 0) {
		/* Do not clone stale on-disk data after a failed source push. */
		return error;
	}
	if (src->n_type == VLNK) {
		target = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL);
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) != 0 || (error = apfs_fs_stat(&rm->rm_v, src->n_id, &st)) != 0) {
		goto out;
	}
	if (src->n_type == VREG && !rm->rm_cow.enabled &&
	    (error = rw_may_change(rm, (st.alloced - st.sparse) / 4096)) != 0) {
		goto out;
	}
	if (target != NULL && (error = apfs_fs_readlink(&rm->rm_v, src->n_id, target, MAXPATHLEN - 1, &tlen)) != 0) {
		goto out;
	}
	if (target != NULL) {
		target[tlen] = 0;
	}
	rw_begin(rm);
	mask = rw_attr_from(vap, src->n_type, st.pclass, &a);
	/* the source's class and times; a clone is a new document: no document ID, not tracked */
	a.pclass = st.pclass;
	a.btime = st.btime;
	a.mtime = st.mtime;
	a.atime = st.atime;
	mask |= APFS_SET_PCLASS | APFS_SET_BTIME | APFS_SET_MTIME | APFS_SET_ATIME;
	a.bsd_flags &= ~(uint32_t)UF_TRACKED;
	if ((flags & VNODE_CLONEFILE_NOOWNERCOPY) && src->n_type == VREG) {
		a.mode &= (uint16_t)~(S_ISUID | S_ISGID);
	}
	error = apfs_fs_make(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen, mask, &a, target, 0, &id);
	if (error == 0 && src->n_type == VREG) {
		if (rm->rm_cow.enabled) {
			error = apfs_cow_clone_data(&rm->rm_v, &rm->rm_cow, src->n_id, id);
			if (error == 0) {
				map_drop(rm, src);
			} else if (error == ENOTSUP) {
				/* Clean fallback for unsupported edge cases (encrypted/compressed/overflow). */
				if ((error = rw_may_change(rm, (st.alloced - st.sparse) / 4096)) == 0) {
					error = apfs_fs_copy_data(&rm->rm_v, src->n_id, id);
				}
			}
		} else {
			error = apfs_fs_copy_data(&rm->rm_v, src->n_id, id);
		}
	}
	if (error == 0) {
		error = apfs_fs_copy_xattrs(&rm->rm_v, src->n_id, id, with_acl);
	}
	error = rw_changed(rm, error, "cloning");
	if (error == 0) {
		rw_unlock(rm);
		if (target != NULL) {
			kfree_data(target, MAXPATHLEN);
		}
		return rw_vget(rm, id, dvp, cnp, vpp);
	}
out:
	rw_unlock(rm);
	if (target != NULL) {
		kfree_data(target, MAXPATHLEN);
	}
	return error;
}

struct clone_names {
	char   *buf;
	size_t  used, room;
	bool    more;
};

static int
clone_names_cb(void *ctx, const char *name, size_t len, __unused uint64_t id, __unused uint8_t dtype, __unused uint64_t next)
{
	struct clone_names *cn = ctx;

	if (cn->used + len + 1 > cn->room) {
		cn->more = true;
		return 1;
	}
	memcpy(cn->buf + cn->used, name, len);
	cn->buf[cn->used + len] = 0;
	cn->used += len + 1;
	return 0;
}

struct clone_dir {
	struct clone_dir *next;
	vnode_t           src, dst;     /* a directory and its clone, an iocount on each */
};

/* What is in SVP cloned into its new clone DVP, and so on down, a directory at a time (no recursion) */
static int
rw_clone_tree(struct apfs_rwmount *rm, vnode_t svp, vnode_t dvp, uint32_t flags, uid_t uid, gid_t gid)
{
	struct clone_dir *list, *work;
	int error = 0;

	list = kalloc_type(struct clone_dir, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	list->src = svp;
	list->dst = dvp;
	vnode_get(svp);
	vnode_get(dvp);
	while ((work = list) != NULL) {
		struct clone_names cn = { .room = 1u << 20 };

		list = work->next;
		cn.buf = kalloc_data(cn.room, Z_WAITOK | Z_NOFAIL);
		if (error == 0) {
			rw_lock_shared(rm);
			error = apfs_fs_readdir(&rm->rm_v, NODE(work->src)->n_id, APFS_COOKIE_FIRST, clone_names_cb, &cn);
			rw_unlock_shared(rm);
			if (error == 1) {
				error = cn.more ? E2BIG : 0;
			}
		}
		for (size_t at = 0; error == 0 && at < cn.used; at += strlen(cn.buf + at) + 1) {
			char *name = cn.buf + at;
			struct componentname c;
			struct vnode_attr va;
			struct apfs_fs_inode st;
			vnode_t cvp = NULLVP, nvp = NULLVP;
			uint64_t cid;
			uint8_t dtype;

			bzero(&c, sizeof(c));
			c.cn_nameiop = CREATE;
			c.cn_flags = ISLASTCN;
			c.cn_pnbuf = name;
			c.cn_pnlen = (int)strlen(name) + 1;
			c.cn_nameptr = name;
			c.cn_namelen = (int)strlen(name);
			rw_lock_shared(rm);
			error = apfs_fs_lookup(&rm->rm_v, NODE(work->src)->n_id, name, strlen(name), &cid, &dtype);
			if (error == 0) {
				error = apfs_fs_stat(&rm->rm_v, cid, &st);
			}
			rw_unlock_shared(rm);
			if (error) {
				if (error == ENOENT) {
					error = 0;      /* gone meanwhile */
					continue;
				}
				break;
			}
			error = rw_vget(rm, cid, work->src, &c, &cvp);
			if (error) {
				break;
			}
			VATTR_INIT(&va);
			VATTR_SET(&va, va_mode, st.mode & ALLPERMS);
			VATTR_SET(&va, va_flags, st.bsd_flags & ~(uint32_t)(UF_DATAVAULT | SF_RESTRICTED));
			VATTR_SET(&va, va_uid, (flags & VNODE_CLONEFILE_NOOWNERCOPY) ? uid : st.owner);
			VATTR_SET(&va, va_gid, (flags & VNODE_CLONEFILE_NOOWNERCOPY) ? gid : st.group);
			if (vnode_vtype(cvp) == VREG || vnode_vtype(cvp) == VLNK || vnode_vtype(cvp) == VDIR) {
				error = rw_clone_node(cvp, work->dst, &c, &va, flags, true, &nvp);
			} else {
				error = rw_make(work->dst, &nvp, &c, &va, vnode_vtype(cvp), NULL);
			}
			if (error == 0 && vnode_vtype(cvp) == VDIR) {
				struct clone_dir *sub = kalloc_type(struct clone_dir, Z_WAITOK | Z_ZERO | Z_NOFAIL);

				sub->src = cvp;
				sub->dst = nvp;
				sub->next = list;
				list = sub;
			} else {
				vnode_put(cvp);
				if (nvp != NULLVP) {
					vnode_put(nvp);
				}
			}
		}
		kfree_data(cn.buf, cn.room);
		vnode_put(work->src);
		vnode_put(work->dst);
		kfree_type(struct clone_dir, work);
	}
	return error;
}

static int
apfs_rw_clonefile(struct vnop_clonefile_args *ap)
{
	vnode_t fvp = ap->a_fvp, dvp = ap->a_dvp;
	struct apfs_rwnode *src = NODE(fvp);
	struct apfs_rwmount *rm = src->n_mount;
	int error;

	if (ap->a_flags & ~VNODE_CLONEFILE_NOOWNERCOPY) {
		return ENOTSUP;
	}
	if (src->n_type != VREG && src->n_type != VLNK && src->n_type != VDIR) {
		return ENOTSUP;
	}
	if (src->n_type == VDIR) {
		/* not into itself or below itself */
		uint64_t up = NODE(dvp)->n_id;

		rw_lock_shared(rm);
		for (int guard = 0; guard < 1024 && up != APFS_ROOT_DIR_INO_NUM; guard++) {
			struct apfs_fs_inode st;

			if (up == src->n_id) {
				rw_unlock_shared(rm);
				return EINVAL;
			}
			if (apfs_fs_stat(&rm->rm_v, up, &st) != 0) {
				break;
			}
			up = st.parent;
		}
		rw_unlock_shared(rm);
	}
	error = rw_clone_node(fvp, dvp, ap->a_cnp, ap->a_vap, ap->a_flags, false, ap->a_vpp);
	if (error || src->n_type != VDIR) {
		return error;
	}
	{
		struct apfs_fs_inode st;

		rw_lock_shared(rm);
		error = apfs_fs_stat(&rm->rm_v, NODE(*ap->a_vpp)->n_id, &st);
		rw_unlock_shared(rm);
		if (error == 0) {
			error = rw_clone_tree(rm, fvp, *ap->a_vpp, ap->a_flags, st.owner, st.group);
		}
	}
	if (error) {
		vnode_put(*ap->a_vpp);
		*ap->a_vpp = NULLVP;
	}
	return error;
}

/* ---- attributes ---- */

static int
apfs_rw_open(__unused struct vnop_open_args *ap)
{
	return 0;
}

static int
apfs_rw_close(__unused struct vnop_close_args *ap)
{
	/* [v8-1] Dirty data is flushed by rw_committer, non-coalesced fsync, sync, unmount, or quiesce. */
	return 0;
}

static struct timespec
ts_of(uint64_t ns)
{
	struct timespec ts = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };

	return ts;
}

static int
apfs_rw_getattr(struct vnop_getattr_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct vnode_attr *vap = ap->a_vap;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct apfs_fs_inode st;
	uint64_t size, alloc;
	uint32_t nlink_safe;
	int error;

	rw_lock_shared(rm);
	error = node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st);
	rw_unlock_shared(rm);
	if (error) {
		return error;
	}
	nlink_safe = (st.nlink > 0) ? (uint32_t)st.nlink : 0u;
	if (node->n_type == VDIR) {
		size = ((uint64_t)nlink_safe + 2u) * 32u;
		alloc = 4096u;
	} else if (node->n_type == VREG) {
		/* (the page cache's size: ahead of the inode's for the length of a write) */
		size = MAX(st.size, (uint64_t)ubc_getsize(vp));
		alloc = (st.alloced > st.sparse) ? (st.alloced - st.sparse) : 0u;
	} else {
		size = st.size;
		alloc = st.alloced;
	}
	if (node->n_type == VLNK) {
		char *t = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL);
		uint32_t len = 0;

		rw_lock_shared(rm);
		if (apfs_fs_readlink(&rm->rm_v, node->n_id, t, MAXPATHLEN, &len) == 0) {
			size = len;
		}
		rw_unlock_shared(rm);
		kfree_data(t, MAXPATHLEN);
	}
	VATTR_RETURN(vap, va_rdev, st.rdev);
	VATTR_RETURN(vap, va_nlink, node->n_type == VDIR ? ((uint64_t)nlink_safe + 2u) : (uint64_t)nlink_safe);
	if (node->n_type == VDIR) {
		VATTR_RETURN(vap, va_nchildren, nlink_safe);
	}
	VATTR_RETURN(vap, va_total_size, size);
	VATTR_RETURN(vap, va_total_alloc, alloc);
	VATTR_RETURN(vap, va_data_size, size);
	VATTR_RETURN(vap, va_data_alloc, alloc);
	VATTR_RETURN(vap, va_iosize, 131072);
	VATTR_RETURN(vap, va_uid, st.owner);
	VATTR_RETURN(vap, va_gid, st.group);
	VATTR_RETURN(vap, va_mode, st.mode & ALLPERMS);
	VATTR_RETURN(vap, va_flags, st.bsd_flags);
	VATTR_RETURN(vap, va_create_time, ts_of(st.btime));
	VATTR_RETURN(vap, va_access_time, ts_of(st.atime));
	VATTR_RETURN(vap, va_modify_time, ts_of(st.mtime));
	VATTR_RETURN(vap, va_change_time, ts_of(st.ctime));
	VATTR_RETURN(vap, va_fileid, node->n_id);
	VATTR_RETURN(vap, va_linkid, node->n_id);
	VATTR_RETURN(vap, va_fsid, vfs_statfs(vnode_mount(vp))->f_fsid.val[0]);
	VATTR_RETURN(vap, va_filerev, 0);
	VATTR_RETURN(vap, va_gen, 0);
	VATTR_RETURN(vap, va_dataprotect_class, st.pclass);
	VATTR_RETURN(vap, va_document_id, st.docid);
	VATTR_RETURN(vap, va_write_gencount, st.gencount != 0 ? st.gencount : 1);
	VATTR_RETURN(vap, va_parentid, node->n_id == APFS_ROOT_DIR_INO_NUM ? APFS_ROOT_DIR_INO_NUM : st.parent);
	if (VATTR_IS_ACTIVE(vap, va_name) && vap->va_name != NULL && node->n_id != APFS_ROOT_DIR_INO_NUM && st.name[0] != 0) {
		/* (the primary link's: what fsgetpath() of a vnode vfs_vget made needs) */
		strlcpy(vap->va_name, st.name, MAXPATHLEN);
		VATTR_SET_SUPPORTED(vap, va_name);
	}
	return 0;
}

static uint64_t
ns_of(struct timespec ts)
{
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int
apfs_rw_setattr(struct vnop_setattr_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct vnode_attr *vap = ap->a_vap;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct apfs_fs_attr a;
	uint32_t mask = 0;
	int error = 0;

	bzero(&a, sizeof(a));
	if (VATTR_IS_ACTIVE(vap, va_data_size)) {
		uint64_t size = (uint64_t)vap->va_data_size, old;

		if (node->n_type == VDIR) {
			return EISDIR;
		}
		if (node->n_type != VREG) {
			return EINVAL;
		}
		old = (uint64_t)ubc_getsize(vp);
		if (size < old) {
			/* the pages past the new end go first (their blocks are given back below) */
			(void)ubc_setsize(vp, (off_t)size);
		}
		rw_lock(rm);
		if ((error = rw_may_change(rm, 0)) == 0) {
			rw_begin(rm);
			error = rw_changed(rm,
			    rm->rm_cow.enabled ?
			        apfs_cow_truncate(&rm->rm_v, &rm->rm_cow, node->n_id, size) :
			        apfs_fs_truncate(&rm->rm_v, node->n_id, size),
			    "truncating");
			map_drop(rm, node);
		}
		rw_unlock(rm);
		if (error) {
			return error;
		}
		if (size > old) {
			(void)ubc_setsize(vp, (off_t)size);
		}
		rw_node_mark_data_dirty(rm, node);
		VATTR_SET_SUPPORTED(vap, va_data_size);
	}
	if (VATTR_IS_ACTIVE(vap, va_mode)) {
		a.mode = (uint16_t)(vap->va_mode & ALLPERMS);
		mask |= APFS_SET_MODE;
		VATTR_SET_SUPPORTED(vap, va_mode);
	}
	if (VATTR_IS_ACTIVE(vap, va_uid)) {
		a.owner = vap->va_uid;
		mask |= APFS_SET_OWNER;
		VATTR_SET_SUPPORTED(vap, va_uid);
	}
	if (VATTR_IS_ACTIVE(vap, va_gid)) {
		a.group = vap->va_gid;
		mask |= APFS_SET_GROUP;
		VATTR_SET_SUPPORTED(vap, va_gid);
	}
	if (VATTR_IS_ACTIVE(vap, va_flags)) {
		/* (UF_COMPRESSED is not kept: a file here is never compressed, and the flag would make it read as empty) */
		a.bsd_flags = vap->va_flags & ~(uint32_t)UF_COMPRESSED;
		mask |= APFS_SET_FLAGS;
		VATTR_SET_SUPPORTED(vap, va_flags);
	}
	if (VATTR_IS_ACTIVE(vap, va_dataprotect_class)) {
		a.pclass = vap->va_dataprotect_class;
		mask |= APFS_SET_PCLASS;
		VATTR_SET_SUPPORTED(vap, va_dataprotect_class);
	}
	if (VATTR_IS_ACTIVE(vap, va_create_time)) {
		a.btime = ns_of(vap->va_create_time);
		mask |= APFS_SET_BTIME;
		VATTR_SET_SUPPORTED(vap, va_create_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_access_time)) {
		a.atime = ns_of(vap->va_access_time);
		mask |= APFS_SET_ATIME;
		VATTR_SET_SUPPORTED(vap, va_access_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_modify_time)) {
		a.mtime = ns_of(vap->va_modify_time);
		mask |= APFS_SET_MTIME;
		VATTR_SET_SUPPORTED(vap, va_modify_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_change_time)) {
		a.ctime = ns_of(vap->va_change_time);
		mask |= APFS_SET_CTIME;
		VATTR_SET_SUPPORTED(vap, va_change_time);
	}
	if (mask == 0) {
		return 0;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) == 0 && (error = (node->n_gone ? ENOENT : 0)) == 0) {
		rw_begin(rm);
		if ((mask & APFS_SET_FLAGS) && (a.bsd_flags & UF_TRACKED)) {
			struct apfs_fs_inode st;

			/* tracked: a document ID for good, if it has none yet */
			if (apfs_fs_stat(&rm->rm_v, node->n_id, &st) == 0 && st.docid == 0) {
				a.docid = rw_new_docid(rm);
				mask |= APFS_SET_DOCID;
			}
		}
		error = rw_changed(rm, apfs_fs_setattr(&rm->rm_v, node->n_id, mask, &a), "changing attributes");
	}
	rw_unlock(rm);
	return error;
}

/* ---- contents ---- */

static int
apfs_rw_read(struct vnop_read_args *ap)
{
	vnode_t vp = ap->a_vp;

	if (vnode_isdir(vp)) {
		return EISDIR;
	}
	if (!vnode_isreg(vp) || uio_offset(ap->a_uio) < 0) {
		return EINVAL;
	}
	return cluster_read(vp, ap->a_uio, ubc_getsize(vp), ap->a_ioflag);
}

/* cluster_push_err returns a cluster count; only its last argument
 * carries the writeback errno. Called without the mount lock. */
static int
rw_push_sync(vnode_t vp)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	int slot, error = 0;

	slot = rw_cow_sync_enter(rm, node);
	(void)cluster_push_err(vp, IO_SYNC, NULL, NULL, &error);
	rw_cow_sync_leave(rm, slot, node, error);
	return error;
}

static int
apfs_rw_write(struct vnop_write_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	off_t size, off, end;
	int lflag, error;

	if (vnode_isdir(vp)) {
		return EISDIR;
	}
	if (!vnode_isreg(vp) || uio_offset(uio) < 0) {
		return EINVAL;
	}
	if (uio_resid(uio) == 0) {
		return 0;
	}
	rw_lock(rm);
	error = rm->rm_broken ? EROFS : (node->n_gone ? ENOENT : 0);
	if (error == 0 && apfs_w_space(&rm->rm_w) < APFS_RW_RESERVE + (uint64_t)uio_resid(uio) / 4096 + 1) {
		error = rw_may_change(rm, (uint64_t)uio_resid(uio) / 4096 + 1);
	}
	rw_unlock(rm);
	if (error) {
		return error;
	}
	size = ubc_getsize(vp);
	if (ap->a_ioflag & IO_APPEND) {
		uio_setoffset(uio, size);
	}
	off = uio_offset(uio);
	end = off + uio_resid(uio);
	lflag = ap->a_ioflag & ~(IO_TAILZEROFILL | IO_HEADZEROFILL | IO_NOZEROVALID | IO_NOZERODIRTY);
	if (off > size) {
		lflag |= IO_HEADZEROFILL;       /* (from the old end to where the write begins: zeroes) */
	}
	{
		uint64_t t0 = mach_absolute_time();

		error = cluster_write(vp, uio, size, MAX(size, end), size, (off_t)0, lflag);
		rm->rm_t_cwrite += rw_us(t0);
	}
	end = uio_offset(uio);
	if (end > size) {
		(void)ubc_setsize(vp, end);
	}
	if (uio_offset(uio) > off) {
		int e;
		uint64_t t0, wgen;
		uint64_t wr_blk = (uint64_t)((uio_offset(uio) - off + 4095) / 4096);
		bool kick_async = false;

		os_atomic_add(&rm->rm_b_write_in, wr_blk, relaxed);
		wgen = rw_node_mark_data_dirty(rm, node);
		rw_lock(rm);
		t0 = mach_absolute_time();
		rw_begin(rm);
		e = rw_changed(rm, apfs_fs_written(&rm->rm_v, node->n_id, (uint64_t)MAX(size, end)), "a write's length and time");
		rm->rm_t_wmeta += rw_us(t0);
		rm->rm_n_wmeta++;
		rw_unlock(rm);
		if (error == 0) {
			error = e;
		}
		if (error == 0 && (ap->a_ioflag & IO_SYNC)) {
			uint64_t cgen = __atomic_load_n(&node->n_cow_gen, __ATOMIC_ACQUIRE);

			error = rw_push_sync(vp);
			if (error == 0) {
				rw_gen_advance(&node->n_flushed_gen, wgen);
				rw_gen_advance(&node->n_cow_pushed_gen, cgen);
				__atomic_store_n(&node->n_dirty_blk, 0u, __ATOMIC_RELEASE);
			} else {
				__atomic_store_n(&node->n_force_msync, 1u, __ATOMIC_RELEASE);
			}
		} else if (error == 0 &&
		    __atomic_load_n(&node->n_mmap_w, __ATOMIC_ACQUIRE) == 0u &&
		    __atomic_load_n(&node->n_force_msync, __ATOMIC_ACQUIRE) == 0u &&
		    !rm->rm_stopping && !rm->rm_broken &&
		    __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) == 0u) {
			uint64_t acc = __atomic_fetch_add(&node->n_dirty_blk, wr_blk, __ATOMIC_RELAXED) + wr_blk;

			if (acc >= APFS_RW_ASYNC_KICK_BLKS &&
			    __atomic_exchange_n(&node->n_dirty_blk, 0u, __ATOMIC_ACQ_REL) >= APFS_RW_ASYNC_KICK_BLKS) {
				kick_async = true;
			}
		}
		rw_node_record_writer(rm, node);
		if (kick_async) {
			int kerr = 0;

			/* [v23] Pace large non-mmap writers outside rm_lock/rm_cmtx with async
			 * writeback (XNU CL_ASYNC|CL_PASSIVE; no IO_SYNC, no vnode_waitforwrites).
			 * Never advance n_flushed_gen/n_cow_pushed_gen on an async kick so fsync
			 * and commit still enforce full durability and report any real I/O error. */
			os_atomic_inc(&rm->rm_async_kicks, relaxed);
			(void)cluster_push_err(vp, IO_PASSIVE, NULL, NULL, &kerr);
		}
	} else if (error != 0) {
		/* Conservative: cluster_write may have dirtied a page before failing. */
		(void)rw_node_mark_data_dirty(rm, node);
		rw_node_record_writer(rm, node);
	}
	return error;
}

/*
 * Where the bytes at A_FOFFSET are: from the node's cache when it knows (no lock), else from the tree, under the
 * mount's lock -- a write's blocks allocated there, as they are first written.
 */
static int
rw_map_ex(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t lblk, uint64_t want, bool write,
    bool copy_existing, uint64_t *p, uint64_t *run)
{
	uint64_t t0;
	int error;

	/* [v13] Under true CoW, writes must never reuse a stale n_map entry (could be committed or shared). */
	if ((!write || !rm->rm_cow.enabled) && map_find(rm, node, lblk, p, run) && (*p != 0 || !write)) {
		*run = MIN(*run, want);
		return 0;
	}
	if (write) {
		rw_lock(rm);
		t0 = mach_absolute_time();
		error = rm->rm_broken ? EROFS : 0;
		if (error == 0) {
			rw_begin(rm);
			if (rm->rm_cow.enabled) {
				bool did_remap = false;

				error = rw_changed(rm,
				    apfs_cow_map_write_ex(&rm->rm_v, &rm->rm_cow, node->n_id, lblk, want, copy_existing,
				        false, &did_remap, p, run),
				    "allocating CoW blocks");
				if (error == 0) {
					map_drop(rm, node);
					/* [v14] Never call rw_node_mark_data_dirty() during blockmap/pageout.
					 * Out-of-strategy remaps mark only this node for targeted cow_only push. */
					if (did_remap && !rw_cow_sync_mark_if_active(rm, node)) {
						rw_node_mark_cow_unwritten(rm, node);
					}
				}
			} else {
				error = rw_changed(rm, apfs_fs_map(&rm->rm_v, node->n_id, lblk, want, true, p, run),
				    "allocating blocks");
			}
		}
	} else {
		rw_lock_shared(rm);
		t0 = mach_absolute_time();
		error = apfs_fs_map(&rm->rm_v, node->n_id, lblk, want, false, p, run);
	}
	if (error == 0) {
		if (*p >= rm->rm_w.block_count || (*p != 0 && *run > rm->rm_w.block_count - *p)) {
			error = EIO;
		} else {
			map_put(rm, node, lblk, *p, *run);
		}
	}
	os_atomic_add(&rm->rm_t_map, rw_us(t0), relaxed);
	os_atomic_inc(&rm->rm_n_map, relaxed);
	if (write) {
		rw_unlock(rm);
	} else {
		rw_unlock_shared(rm);
	}
	return error;
}

static int
apfs_rw_blockmap(struct vnop_blockmap_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	const uint32_t bs = 4096;
	uint64_t lblk = (uint64_t)ap->a_foffset / bs, in = (uint64_t)ap->a_foffset % bs, want, p = 0, run = 0;
	int error;

	if (ap->a_poff != NULL) {
		*(int *)ap->a_poff = 0;
	}
	if (ap->a_foffset < 0) {
		return EINVAL;
	}
	want = (in + ap->a_size + bs - 1) / bs;
	if (want == 0) {
		want = 1;
	}
	bool is_write = (ap->a_flags & VNODE_WRITE) != 0;
	bool partial = is_write && (in != 0 || (ap->a_size % bs) != 0);
	if ((error = rw_map_ex(rm, node, lblk, want, is_write, partial, &p, &run)) != 0) {
		return error;
	}
	if (p != 0 && p >= rm->rm_w.block_count) {
		return EIO;
	}
	*ap->a_bpn = p == 0 ? (daddr64_t)-1 : (daddr64_t)(p * (bs / rm->rm_devblock) + in / rm->rm_devblock);
	if (ap->a_run != NULL) {
		*ap->a_run = (size_t)MIN((uint64_t)ap->a_size, run * bs - in);
	}
	return 0;
}

static int
apfs_rw_strategy(struct vnop_strategy_args *ap)
{
	struct apfs_rwnode *node = NODE(buf_vnode(ap->a_bp));
	struct apfs_rwmount *rm = node->n_mount;

	/* (buf_strategy takes the arguments, not the buffer: it maps the logical block with VNOP_BLOCKMAP if need be) */
	uint64_t t0 = mach_absolute_time();
	int bflags = buf_flags(ap->a_bp);
	uint32_t wbytes = (bflags & B_READ) ? 0u : buf_count(ap->a_bp);    /* (before: it may complete inside) */
	uint64_t id = node->n_id;
	bool track_cow_io = (wbytes != 0u) && rm->rm_cow.enabled;
	int strat_slot = -1;
	int error;

	if (track_cow_io) {
		rw_cow_io_enter(rm);
		strat_slot = rw_cow_sync_enter(rm, node);
	}
	if (wbytes != 0u) {
		uint64_t wblk = ((uint64_t)wbytes + 4095u) / 4096u;
		bool is_pageio = (bflags & B_PAGEIO) != 0;
		char w[16];

		w[0] = '\0';
		lck_spin_lock(&rm->rm_map_spin);
		strlcpy(w, node->n_last_writer, sizeof(w));
		rw_top_add_locked(rm, id, wblk, w);
		rw_comm_add_locked(rm, w[0] != '\0' ? w : "<unknown>", wblk, is_pageio);
		lck_spin_unlock(&rm->rm_map_spin);
		os_atomic_add(&rm->rm_b_data, wblk, relaxed);
		__atomic_fetch_add(&node->n_push_blk, wblk, __ATOMIC_RELAXED);
	}
	error = buf_strategy(rm->rm_devvp, ap);
	if (track_cow_io) {
		rw_cow_sync_leave(rm, strat_slot, node, error);
		rw_cow_io_leave(rm);
	}

	if (wbytes != 0u) {
		uint64_t wblk = ((uint64_t)wbytes + 4095u) / 4096u;
		uint32_t mw = __atomic_load_n(&node->n_mmap_w, __ATOMIC_RELAXED);

		if ((bflags & B_PAGEIO) == 0) {
			os_atomic_add(&rm->rm_b_write_push, wblk, relaxed);
		} else if (mw != 0u) {
			os_atomic_inc(&rm->rm_mmap_write_seq, relaxed);
		}
		if (__atomic_load_n(&rm->rm_in_force_all, __ATOMIC_RELAXED) != 0u) {
			os_atomic_add(&rm->rm_b_quiesce_push, wblk, relaxed);
			if (mw != 0u) {
				os_atomic_add(&rm->rm_q_mmap_blk, wblk, relaxed);
			} else {
				os_atomic_add(&rm->rm_q_reg_blk, wblk, relaxed);
			}
		}
	}
	rm->rm_t_strategy += rw_us(t0);
	rm->rm_n_strategy++;
	return error;
}

static int
apfs_rw_pagein(struct vnop_pagein_args *ap)
{
	vnode_t vp = ap->a_vp;

	if (!vnode_isreg(vp)) {
		if (!(ap->a_flags & UPL_NOCOMMIT) && ap->a_pl != NULL) {
			ubc_upl_abort_range(ap->a_pl, ap->a_pl_offset, (upl_size_t)ap->a_size, UPL_ABORT_ERROR | UPL_ABORT_FREE_ON_EMPTY);
		}
		return EINVAL;
	}
	return cluster_pagein(vp, ap->a_pl, ap->a_pl_offset, ap->a_f_offset, (int)ap->a_size, ubc_getsize(vp), ap->a_flags);
}

static int
apfs_rw_pageout(struct vnop_pageout_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	off_t filesize = ubc_getsize(vp);

	if (!vnode_isreg(vp) || ap->a_pl == NULL) {
		if (!(ap->a_flags & UPL_NOCOMMIT) && ap->a_pl != NULL) {
			ubc_upl_abort_range(ap->a_pl, ap->a_pl_offset, (upl_size_t)ap->a_size, UPL_ABORT_FREE_ON_EMPTY);
		}
		return EINVAL;
	}
	/*
	 * The pageout daemon does not wait for the mount's lock: its holder may be waiting for memory. It takes it if it
	 * is free, gives the pages their blocks (into the node's cache, where VNOP_BLOCKMAP under cluster_pageout finds
	 * them), and lets it go before the I/O; if the lock is held the pages stay dirty for another round. Anybody
	 * else just goes on: VNOP_BLOCKMAP takes the lock as it needs it -- never across the I/O.
	 */
	bool track_cow = rm->rm_cow.enabled;
	int po_slot = -1;
	int po_error;

	if (track_cow) {
		rw_cow_io_enter(rm);
		po_slot = rw_cow_sync_enter(rm, node);
	}
	if (hakios_vm_privileged()) {
		const uint64_t bs = 4096;
		uint64_t first = (uint64_t)ap->a_f_offset / bs, end;
		int error = 0;

		end = (uint64_t)MIN((off_t)(ap->a_f_offset + ap->a_size), filesize);
		end = (end + bs - 1) / bs;
		if (!lck_rw_try_lock(&rm->rm_lock, LCK_RW_TYPE_EXCLUSIVE)) {
			if (track_cow) {
				rw_cow_sync_leave(rm, po_slot, node, EAGAIN);
				rw_cow_io_leave(rm);
			}
			if (!(ap->a_flags & UPL_NOCOMMIT)) {
				ubc_upl_abort_range(ap->a_pl, ap->a_pl_offset, (upl_size_t)ap->a_size, UPL_ABORT_FREE_ON_EMPTY);
			}
			return EAGAIN;
		}
		rw_hold_begin(rm, "apfs_rw_pageout");
		for (uint64_t b = first; b < end && error == 0;) {
			uint64_t p, run;
			bool did_remap = false;

			rw_begin(rm);
			error = rm->rm_broken ? EROFS :
			    rw_changed(rm,
			        rm->rm_cow.enabled ?
			            apfs_cow_map_write_ex(&rm->rm_v, &rm->rm_cow, node->n_id, b, end - b, false,
			                false, &did_remap, &p, &run) :
			            apfs_fs_map(&rm->rm_v, node->n_id, b, end - b, true, &p, &run),
			        rm->rm_cow.enabled ? "allocating CoW blocks" : "allocating blocks");
			if (error == 0) {
				if (rm->rm_cow.enabled) {
					map_drop(rm, node);
					/* [v14] Do NOT re-dirty n_write_gen/rm_data_gen inside pageout:
					 * that creates a self-feeding ubc_msync loop on n_mmap_w vnodes. */
					if (did_remap && !rw_cow_sync_mark_if_active(rm, node)) {
						rw_node_mark_cow_unwritten(rm, node);
					}
				}
				map_put(rm, node, b, p, run);
				b += run;
			}
		}
		rw_unlock(rm);
		if (error != 0) {
			if (track_cow) {
				rw_cow_sync_leave(rm, po_slot, node, error);
				rw_cow_io_leave(rm);
			}
			if (!(ap->a_flags & UPL_NOCOMMIT)) {
				ubc_upl_abort_range(ap->a_pl, ap->a_pl_offset, (upl_size_t)ap->a_size, UPL_ABORT_FREE_ON_EMPTY);
			}
			return error;
		}
	}
	{
		uint64_t pblk = (uint64_t)((ap->a_size + 4095) / 4096);

		os_atomic_add(&rm->rm_b_pageout, pblk, relaxed);
		if (__atomic_load_n(&node->n_mmap_w, __ATOMIC_RELAXED) != 0u) {
			os_atomic_add(&rm->rm_b_pageout_mmap, pblk, relaxed);
		} else {
			os_atomic_add(&rm->rm_b_pageout_reg, pblk, relaxed);
		}
		if (ap->a_flags & UPL_MSYNC) {
			os_atomic_add(&rm->rm_b_pageout_msync, pblk, relaxed);
		} else {
			os_atomic_add(&rm->rm_b_pageout_vm, pblk, relaxed);
		}
	}
	/* [v10] Do not call rw_top_name here: pageout runs under kernel_task and
	 * overwrites the real write(2)/mmap(PROT_WRITE) caller name. */
	po_error = cluster_pageout(vp, ap->a_pl, ap->a_pl_offset, ap->a_f_offset, (int)ap->a_size, filesize, ap->a_flags);
	if (track_cow) {
		rw_cow_sync_leave(rm, po_slot, node, po_error);
		rw_cow_io_leave(rm);
	}
	return po_error;
}

static bool
rw_fsync_in_window(struct apfs_rwmount *rm)
{
	if (rm->rm_fsync_ms > 0u && !rm->rm_commit_now && !rm->rm_stopping &&
	    __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) == 0u) {
		uint64_t now = mach_absolute_time();
		uint64_t last = __atomic_load_n(&rm->rm_last_commit_at, __ATOMIC_ACQUIRE);
		uint64_t elapsed_ns = 0u;

		if (now >= last) {
			absolutetime_to_nanoseconds(now - last, &elapsed_ns);
		}
		if (elapsed_ns < (uint64_t)rm->rm_fsync_ms * NSEC_PER_MSEC) {
			return true;
		}
	}
	return false;
}

static int
rw_fsync_push_node(vnode_t vp, struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t wgen, uint64_t fgen,
    uint64_t cgen, uint64_t cpgen, uint32_t mw, uint32_t fm)
{
	int error;

	os_atomic_inc(&rm->rm_n_fsync_push, relaxed);
	if (mw != 0u) {
		os_atomic_inc(&rm->rm_n_fsync_mmap, relaxed);
	} else {
		os_atomic_inc(&rm->rm_n_fsync_reg, relaxed);
	}
	if (mw != 0u || fm != 0u) {
		error = rw_push_data(vp);
	} else {
		error = rw_push_sync(vp);
		if (error != 0) {
			__atomic_store_n(&node->n_force_msync, 1u, __ATOMIC_RELEASE);
		}
	}
	if (error == 0) {
		__atomic_store_n(&node->n_dirty_blk, 0u, __ATOMIC_RELEASE);
		if (wgen > fgen) {
			rw_gen_advance(&node->n_flushed_gen, wgen);
		}
		if (cgen > cpgen) {
			rw_gen_advance(&node->n_cow_pushed_gen, cgen);
		}
	}
	return error;
}

static void
rw_record_slow_fsync(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t wait_us)
{
	char by[16];

	if (wait_us <= __atomic_load_n(&rm->rm_slow_fsync_us, __ATOMIC_RELAXED)) {
		return;
	}
	by[0] = '\0';
	if (proc_selfpid() != 0) {
		proc_selfname(by, (int)sizeof(by));
		by[sizeof(by) - 1u] = '\0';
	}
	lck_spin_lock(&rm->rm_map_spin);
	if (wait_us > rm->rm_slow_fsync_us) {
		rm->rm_slow_fsync_us = wait_us;
		rm->rm_slow_fsync_ino = node->n_id;
		if (by[0] != '\0') {
			strlcpy(rm->rm_slow_fsync_by, by, sizeof(rm->rm_slow_fsync_by));
		} else {
			strlcpy(rm->rm_slow_fsync_by, node->n_last_writer, sizeof(rm->rm_slow_fsync_by));
		}
	}
	lck_spin_unlock(&rm->rm_map_spin);
}

static __attribute__((noinline)) bool
rw_is_bg_daemon(void)
{
	static const char *const bg_names[] = {
		"analyticsd", "wifianalyticsd", "logd", "logd_helper", "diagnosticd",
	};
	char comm[16];

	if (proc_selfpid() == 0) {
		return false;
	}
	comm[0] = '\0';
	proc_selfname(comm, (int)sizeof(comm));
	comm[sizeof(comm) - 1u] = '\0';
	for (size_t i = 0; i < sizeof(bg_names) / sizeof(bg_names[0]); i++) {
		if (strcmp(comm, bg_names[i]) == 0) {
			return true;
		}
	}
	return false;
}

static int
rw_fsync_vnode_and_commit(vnode_t vp, struct apfs_rwmount *rm, bool is_fullfsync)
{
	struct apfs_rwnode *node = NODE(vp);
	bool is_reg = vnode_isreg(vp);
	bool quiesced = __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) != 0u;
	uint64_t wgen = 0, fgen = 0, cgen = 0, cpgen = 0, target_dirty, mseq = 0, wait_us, fs_t0;
	uint64_t push_us = 0, dev_flush_us = 0;
	struct rw_commit_timing ct;
	rw_ct_zero(&ct);
	uint32_t mw = 0, fm = 0;
	bool vdirty = false;
	bool mdirty, bg_daemon = false;
	int error = 0;

	(void)__atomic_fetch_add(&rm->rm_fsyncs, 1u, __ATOMIC_RELAXED);
	if (is_reg) {
		wgen = __atomic_load_n(&node->n_write_gen, __ATOMIC_ACQUIRE);
		fgen = __atomic_load_n(&node->n_flushed_gen, __ATOMIC_ACQUIRE);
		cgen = __atomic_load_n(&node->n_cow_gen, __ATOMIC_ACQUIRE);
		cpgen = __atomic_load_n(&node->n_cow_pushed_gen, __ATOMIC_ACQUIRE);
		mw = __atomic_load_n(&node->n_mmap_w, __ATOMIC_ACQUIRE);
		fm = __atomic_load_n(&node->n_force_msync, __ATOMIC_ACQUIRE);
		vdirty = (wgen != fgen || cgen != cpgen || mw != 0u || fm != 0u);
	}
	mdirty = __atomic_load_n(&rm->rm_dirty, __ATOMIC_ACQUIRE);
	if (!mdirty && !vdirty) {
		return 0;
	}
	fs_t0 = mach_absolute_time();
	if (rw_fsync_in_window(rm)) {
		(void)__atomic_fetch_add(&rm->rm_fsync_coalesced, 1u, __ATOMIC_RELAXED);
		os_atomic_inc(&rm->rm_n_fsync_skip, relaxed);
		lck_mtx_lock(&rm->rm_wake);
		wakeup(&rm->rm_dirty);
		lck_mtx_unlock(&rm->rm_wake);
		goto out_time;
	}
	if (!quiesced && !rm->rm_stopping && !rm->rm_broken && rm->rm_committer_on &&
	    mw == 0u && fm == 0u) {
		bg_daemon = rw_is_bg_daemon();
	}
	/* [v21] Plain fsync(2) (NEVER F_FULLFSYNC/F_BARRIERFSYNC) from allowlisted non-critical
	 * telemetry/logging daemons hands off to a bounded 250 ms async atomic group commit on
	 * rw_committer. Container crash consistency & two-phase barriers stay 100% intact. */
	if (bg_daemon && !is_fullfsync && rm->rm_bg_async_fsync) {
		bool queued = false;

		lck_mtx_lock(&rm->rm_wake);
		if (!rm->rm_stopping && rm->rm_committer_on) {
			if (!rm->rm_bg_commit_req) {
				rm->rm_bg_commit_req = true;
				rm->rm_bg_commit_at = fs_t0;
			}
			wakeup(&rm->rm_dirty);
			queued = true;
		}
		lck_mtx_unlock(&rm->rm_wake);
		if (queued) {
			os_atomic_inc(&rm->rm_bg_async_fsyncs, relaxed);
			(void)__atomic_fetch_add(&rm->rm_fsync_coalesced, 1u, __ATOMIC_RELAXED);
			os_atomic_inc(&rm->rm_n_fsync_skip, relaxed);
			goto out_time;
		}
	}
	/* [v23] Bug B fix: Do NOT call full-volume rw_offload_push_and_wait() for
	 * non-mmap bg-daemon F_FULLFSYNC/F_BARRIERFSYNC (analyticsd ino=465 hit 691 ms
	 * in R1241 waiting on unrelated dirty files). Push ONLY the caller's own vnode
	 * inline below (outside rm_lock/rm_cmtx), then rw_commit_target(rm, false, ...)
	 * offloads the metadata+cow_only commit to rw_committer and waits strictly until
	 * durable_dirty_seq >= target_dirty (zero fake 0). */
	if (is_reg) {
		if (vdirty) {
			uint64_t p_t0 = mach_absolute_time();
			/* Runs outside rm_lock and rm_cmtx: concurrent fsyncs push in parallel. */
			error = rw_fsync_push_node(vp, rm, node, wgen, fgen, cgen, cpgen, mw, fm);
			push_us = rw_us(p_t0);
			if (error) {
				goto out_time;
			}
			if (mw != 0u) {
				mseq = __atomic_load_n(&rm->rm_mmap_write_seq, __ATOMIC_ACQUIRE);
			}
		} else {
			os_atomic_inc(&rm->rm_n_fsync_skip, relaxed);
		}
	}
	target_dirty = __atomic_load_n(&rm->rm_dirty_seq, __ATOMIC_ACQUIRE);
	(void)__atomic_fetch_add(&rm->rm_c_fsync, 1u, __ATOMIC_RELAXED);
	error = rw_commit_target(rm, false, false, target_dirty, &ct);
	dev_flush_us = ct.dev_flush_us;
	/* Guarantee DKIOCSYNCHRONIZE durability for in-place mmap overwrites with clean metadata. */
	if (error == 0 && is_reg && vdirty && mw != 0u &&
	    __atomic_load_n(&rm->rm_dev_flush_seq, __ATOMIC_ACQUIRE) < mseq) {
		uint64_t df_t0 = mach_absolute_time();
		os_atomic_inc(&rm->rm_n_mmap_flush, relaxed);
		error = rw_dev_flush(rm);
		dev_flush_us += rw_us(df_t0);
	}
out_time:
	wait_us = rw_us(fs_t0);
	os_atomic_add(&rm->rm_fsync_wait_tot_us, wait_us, relaxed);
	rw_gen_advance(&rm->rm_fsync_wait_max_us, wait_us);
	if (push_us != 0u) {
		os_atomic_add(&rm->rm_fsync_push_tot_us, push_us, relaxed);
		rw_gen_advance(&rm->rm_fsync_push_max_us, push_us);
	}
	ct.dev_flush_us = dev_flush_us;
	rw_record_commit_timing(rm, &ct);
	rw_record_slow_fsync(rm, node, wait_us);
	return error;
}

static int
apfs_rw_fsync(struct vnop_fsync_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;

	if (node->n_gone) {
		return 0;
	}
	if (vnode_isrecycled(vp)) {
		if (vnode_isreg(vp)) {
			uint64_t wgen = __atomic_load_n(&node->n_write_gen, __ATOMIC_ACQUIRE);
			uint64_t fgen = __atomic_load_n(&node->n_flushed_gen, __ATOMIC_ACQUIRE);
			uint64_t cgen = __atomic_load_n(&node->n_cow_gen, __ATOMIC_ACQUIRE);
			uint64_t cpgen = __atomic_load_n(&node->n_cow_pushed_gen, __ATOMIC_ACQUIRE);
			uint32_t mw = __atomic_load_n(&node->n_mmap_w, __ATOMIC_ACQUIRE);
			uint32_t fm = __atomic_load_n(&node->n_force_msync, __ATOMIC_ACQUIRE);

			if (wgen != fgen || cgen != cpgen || mw != 0u || fm != 0u) {
				return rw_fsync_push_node(vp, rm, node, wgen, fgen, cgen, cpgen, mw, fm);
			}
		}
		return 0;
	}
	if (ap->a_waitfor != MNT_WAIT) {
		return 0;
	}
	return rw_fsync_vnode_and_commit(vp, rm, false);
}

static int
apfs_rw_mmap(struct vnop_mmap_args *ap)
{
	if (vnode_isreg(ap->a_vp) && (ap->a_fflags & PROT_WRITE)) {
		struct apfs_rwnode *node = NODE(ap->a_vp);
		struct apfs_rwmount *rm = node->n_mount;

		lck_spin_lock(&rm->rm_map_spin);
		node->n_mmap_gen++;
		__atomic_store_n(&node->n_mmap_w, 1u, __ATOMIC_RELEASE);
		lck_spin_unlock(&rm->rm_map_spin);
		rw_node_record_writer(rm, node);
	}
	return 0;
}

static int
apfs_rw_mnomap(struct vnop_mnomap_args *ap)
{
	if (vnode_isreg(ap->a_vp)) {
		struct apfs_rwnode *node = NODE(ap->a_vp);
		struct apfs_rwmount *rm = node->n_mount;

		lck_spin_lock(&rm->rm_map_spin);
		if (node->n_mmap_w != 0u) {
			node->n_mmap_unmap_gen = node->n_mmap_gen;
		}
		lck_spin_unlock(&rm->rm_map_spin);
	}
	return 0;
}

/* ---- directories, links ---- */

struct rd_out {
	char    *buf;
	size_t   used, room;
	uint64_t next;          /* the cookie after the last entry given */
	int      count;
	bool     full;
};

#define RW_DIRSIZ(namlen)    ((sizeof(struct dirent) - (MAXNAMLEN + 1)) + (((namlen) + 1 + 3) & ~3))

static int
rd_put(struct rd_out *ro, uint64_t ino, uint8_t type, const char *name, size_t len)
{
	struct dirent d;

	bzero(&d, sizeof(d));
	d.d_fileno = (ino_t)ino;
	d.d_type = type;
	d.d_namlen = (uint8_t)len;
	d.d_reclen = (uint16_t)RW_DIRSIZ(len);
	if (ro->used + d.d_reclen > ro->room) {
		ro->full = true;
		return 1;
	}
	memcpy(d.d_name, name, len);
	memcpy(ro->buf + ro->used, &d, d.d_reclen);
	ro->used += d.d_reclen;
	ro->count++;
	return 0;
}

static int
rd_entry(void *ctx, const char *name, size_t len, uint64_t id, uint8_t dtype, uint64_t next)
{
	struct rd_out *ro = ctx;

	if (len > MAXNAMLEN || rd_put(ro, id, dtype, name, len) != 0) {
		return 1;
	}
	ro->next = next;
	return 0;
}

/* Classic directory entries; the offset is a cookie: 0 ".", 1 "..", then where in the tree the next entry is */
static int
apfs_rw_readdir(struct vnop_readdir_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	struct apfs_rwnode *dir = NODE(vp);
	struct apfs_rwmount *rm = dir->n_mount;
	struct rd_out ro = { .room = (size_t)MIN((user_ssize_t)PAGE_SIZE, uio_resid(uio)) };
	uint64_t cookie = (uint64_t)uio_offset(uio);
	struct apfs_fs_inode st;
	bool eof = false;
	int error = 0;

	if (ap->a_flags & (VNODE_READDIR_EXTENDED | VNODE_READDIR_REQSEEKOFF)) {
		return EINVAL;
	}
	if (dir->n_type != VDIR) {
		return ENOTDIR;
	}
	if (uio_offset(uio) < 0) {
		return EINVAL;
	}
	ro.buf = kalloc_data(PAGE_SIZE, Z_WAITOK | Z_NOFAIL);
	rw_lock_shared(rm);
	error = dir->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, dir->n_id, &st);
	if (error == 0 && cookie == 0) {
		if (rd_put(&ro, dir->n_id, DT_DIR, ".", 1) == 0) {
			cookie = 1;
		}
	}
	if (error == 0 && cookie == 1 && !ro.full) {
		if (rd_put(&ro, dir->n_id == APFS_ROOT_DIR_INO_NUM ? dir->n_id : st.parent, DT_DIR, "..", 2) == 0) {
			cookie = APFS_COOKIE_FIRST;
		}
	}
	ro.next = cookie;
	if (error == 0 && !ro.full) {
		error = apfs_fs_readdir(&rm->rm_v, dir->n_id, cookie, rd_entry, &ro);
		if (error == 1) {
			error = 0;
		} else if (error == 0) {
			eof = true;
			ro.next = APFS_COOKIE_END;
		}
	}
	rw_unlock_shared(rm);
	if (error == 0 && ro.used) {
		error = uiomove(ro.buf, (int)ro.used, uio);
	}
	kfree_data(ro.buf, PAGE_SIZE);
	if (!error) {
		uio_setoffset(uio, (off_t)ro.next);
		if (ap->a_eofflag) {
			*ap->a_eofflag = eof;
		}
		if (ap->a_numdirent) {
			*ap->a_numdirent = ro.count;
		}
	}
	return error;
}

static int
apfs_rw_readlink(struct vnop_readlink_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	char *t;
	uint32_t len = 0;
	int error;

	if (node->n_type != VLNK) {
		return EINVAL;
	}
	t = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL);
	rw_lock_shared(rm);
	error = apfs_fs_readlink(&rm->rm_v, node->n_id, t, MAXPATHLEN, &len);
	rw_unlock_shared(rm);
	if (error == 0) {
		error = uiomove(t, (int)len, ap->a_uio);
	}
	kfree_data(t, MAXPATHLEN);
	return error;
}

/* ---- ioctls ---- */

/*
 * APFS's "mark purgeable" (PosterBoard asks it of its whole store and fails without it): taken, nothing done.
 * SPOTLIGHT_IOC_GET_MOUNT_TIME / _GET_LAST_MTIME: fseventsd's. RAMFSIOC_GET/SET_DOCID and _GENCOUNT: a file's
 * document ID and write generation, read and put back by var_store (the memory filesystem's numbers, kept: what
 * moves the data volume from its archive into this volume uses them). F_FULLFSYNC and F_BARRIERFSYNC: a commit.
 */
#define RW_APFSIOC_MARK_PURGEABLE       _IOWR('J', 68, uint64_t)
#define RAMFSIOC_GET_DOCID              _IOR('r', 1, uint32_t)
#define RAMFSIOC_SET_DOCID              _IOW('r', 2, uint32_t)
#define RAMFSIOC_GET_GENCOUNT           _IOR('r', 3, uint32_t)
#define RAMFSIOC_SET_GENCOUNT           _IOW('r', 4, uint32_t)

static int
apfs_rw_ioctl(struct vnop_ioctl_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	uint32_t *value = (uint32_t *)(void *)ap->a_data;
	struct apfs_fs_inode st;
	struct apfs_fs_attr a;
	int error;

	switch (ap->a_command) {
	case RW_APFSIOC_MARK_PURGEABLE:
		return 0;
	case SPOTLIGHT_IOC_GET_MOUNT_TIME:
		*value = rm->rm_mount_time;
		return 0;
	case SPOTLIGHT_IOC_GET_LAST_MTIME:
		*value = rm->rm_last_mtime;
		return 0;
	case F_FULLFSYNC:
	case F_BARRIERFSYNC:
		if (node->n_gone) {
			return 0;
		}
		return rw_fsync_vnode_and_commit(ap->a_vp, rm, true);
	case RAMFSIOC_GET_DOCID:
	case RAMFSIOC_GET_GENCOUNT:
		rw_lock_shared(rm);
		error = apfs_fs_stat(&rm->rm_v, node->n_id, &st);
		rw_unlock_shared(rm);
		if (error == 0) {
			*value = ap->a_command == RAMFSIOC_GET_DOCID ? st.docid : st.gencount;
		}
		return error;
	case RAMFSIOC_SET_DOCID:
	case RAMFSIOC_SET_GENCOUNT:
		if (!vfs_context_issuser(ap->a_context)) {
			return EPERM;
		}
		if (ap->a_command == RAMFSIOC_SET_GENCOUNT && *value == 0) {
			return EINVAL;
		}
		bzero(&a, sizeof(a));
		a.docid = *value;
		a.gencount = *value;
		rw_lock(rm);
		if ((error = rw_may_change(rm, 0)) == 0) {
			rw_begin(rm);
			error = rw_changed(rm, apfs_fs_setattr(&rm->rm_v, node->n_id,
			    ap->a_command == RAMFSIOC_SET_DOCID ? APFS_SET_DOCID : APFS_SET_GENCOUNT, &a), "setting a number");
		}
		rw_unlock(rm);
		return error;
	}
	return ENOTTY;
}

/* ---- the end of a vnode ---- */

/* An orphan purged: its pages gone first (the lock not held) */
static void
rw_purge(vnode_t vp, struct apfs_rwnode *node)
{
	struct apfs_rwmount *rm = node->n_mount;

	if (vnode_isreg(vp)) {
		(void)ubc_setsize(vp, 0);
	}
	rw_lock(rm);
	if (node->n_orphan && !rm->rm_broken) {
		uint64_t t0 = mach_absolute_time();

		rw_begin(rm);
		if (rw_changed(rm,
		    rm->rm_cow.enabled ? apfs_cow_purge(&rm->rm_v, &rm->rm_cow, node->n_id) : apfs_fs_purge(&rm->rm_v, node->n_id),
		    "purging an orphan") == 0) {
			rm->rm_purged++;
		}
		rm->rm_t_purge += rw_us(t0);
	}
	node->n_orphan = false;
	node->n_gone = true;
	map_drop(rm, node);
	rw_unlock(rm);
}

static int
apfs_rw_inactive(struct vnop_inactive_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct apfs_rwnode *node = NODE(vp);

	if (node->n_orphan && !vnode_isinuse(vp, 0)) {
		rw_purge(vp, node);
	}
	if (node->n_gone) {
		vnode_recycle(vp);
	}
	return 0;
}

static int
apfs_rw_reclaim(struct vnop_reclaim_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;

	if (node->n_orphan) {
		rw_purge(vp, node);
	}
	lck_mtx_lock(&rm->rm_nlock);
	node->n_vp = NULLVP;
	node->n_vid = 0;
	node_unhash(rm, node);
	lck_mtx_unlock(&rm->rm_nlock);
	kfree_type(struct apfs_rwnode, node);
	vnode_clearfsnode(vp);
	return 0;
}

static int
apfs_rw_pathconf(struct vnop_pathconf_args *ap)
{
	struct apfs_rwmount *rm = NODE(ap->a_vp)->n_mount;

	switch (ap->a_name) {
	case _PC_LINK_MAX:
		*ap->a_retval = 65535;
		return 0;
	case _PC_NAME_MAX:
		*ap->a_retval = 255;
		return 0;
	case _PC_PATH_MAX:
		*ap->a_retval = MAXPATHLEN;
		return 0;
	case _PC_PIPE_BUF:
		*ap->a_retval = PIPE_BUF;
		return 0;
	case _PC_CHOWN_RESTRICTED:
	case _PC_NO_TRUNC:
		*ap->a_retval = 200112;
		return 0;
	case _PC_CASE_SENSITIVE:
		*ap->a_retval = rm->rm_v.case_fold ? 0 : 1;
		return 0;
	case _PC_CASE_PRESERVING:
		*ap->a_retval = 1;
		return 0;
	case _PC_FILESIZEBITS:
		*ap->a_retval = 64;
		return 0;
	case _PC_XATTR_SIZE_BITS:
		*ap->a_retval = 25;
		return 0;
	default:
		return EINVAL;
	}
}

/* ---- extended attributes ---- */

static int
apfs_rw_getxattr(struct vnop_getxattr_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	uint32_t len = 0, room;
	void *copy = NULL;
	int error;

	if (strcmp(ap->a_name, APFS_SYMLINK_EA_NAME) == 0) {
		return ENOATTR;
	}
	rw_lock_shared(rm);
	error = apfs_fs_getxattr(&rm->rm_v, node->n_id, ap->a_name, NULL, 0, &len);
	rw_unlock_shared(rm);
	if (error || ap->a_uio == NULL) {
		if (error == 0) {
			*ap->a_size = len;
		}
		return error;
	}
	if ((size_t)uio_resid(ap->a_uio) < len) {
		return ERANGE;
	}
	if (len == 0) {
		return 0;
	}
	room = len;
	if (len > APFS_RW_MAX_XATTR || (copy = kalloc_data(room, Z_WAITOK)) == NULL) {
		return ENOMEM;
	}
	rw_lock_shared(rm);
	error = apfs_fs_getxattr(&rm->rm_v, node->n_id, ap->a_name, copy, room, &len);
	rw_unlock_shared(rm);
	if (error == 0) {
		error = uiomove(copy, (int)MIN(len, room), ap->a_uio);
	}
	kfree_data(copy, room);
	return error;
}

static int
apfs_rw_setxattr(struct vnop_setxattr_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	size_t size = (size_t)uio_resid(ap->a_uio);
	void *data = NULL;
	int error, xflags = 0;

	if (size > APFS_RW_MAX_XATTR || strlen(ap->a_name) > XATTR_MAXNAMELEN) {
		return E2BIG;
	}
	if (strcmp(ap->a_name, APFS_SYMLINK_EA_NAME) == 0) {
		return EPERM;
	}
	if (size != 0) {
		if ((data = kalloc_data(size, Z_WAITOK)) == NULL) {
			return ENOMEM;
		}
		if ((error = uiomove(data, (int)size, ap->a_uio)) != 0) {
			kfree_data(data, size);
			return error;
		}
	}
	if (ap->a_options & XATTR_CREATE) {
		xflags |= APFS_XATTR_CREATE;
	}
	if (ap->a_options & XATTR_REPLACE) {
		xflags |= APFS_XATTR_REPLACE;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, size / 4096 + 1)) == 0) {
		rw_begin(rm);
		error = rw_changed(rm, apfs_fs_setxattr(&rm->rm_v, node->n_id, ap->a_name, data, (uint32_t)size, xflags),
		    "setting an attribute");
	}
	rw_unlock(rm);
	if (data != NULL) {
		kfree_data(data, size);
	}
	return error;
}

static int
apfs_rw_removexattr(struct vnop_removexattr_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	int error;

	if (strcmp(ap->a_name, APFS_SYMLINK_EA_NAME) == 0) {
		return ENOATTR;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) == 0) {
		rw_begin(rm);
		error = rw_changed(rm, apfs_fs_removexattr(&rm->rm_v, node->n_id, ap->a_name), "removing an attribute");
	}
	rw_unlock(rm);
	return error;
}

struct lx_ctx {
	char   *buf;
	size_t  used, room;
};

static int
lx_cb(void *ctx, const char *name, size_t len)
{
	struct lx_ctx *lx = ctx;

	if (lx->buf != NULL && lx->used + len + 1 <= lx->room) {
		memcpy(lx->buf + lx->used, name, len);
		lx->buf[lx->used + len] = 0;
	}
	lx->used += len + 1;
	return 0;
}

static int
apfs_rw_listxattr(struct vnop_listxattr_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct lx_ctx lx = { NULL, 0, 0 };
	int error;

	for (int tries = 0; tries < 4; tries++) {
		lx.used = 0;
		rw_lock_shared(rm);
		error = apfs_fs_listxattr(&rm->rm_v, node->n_id, lx_cb, &lx);
		rw_unlock_shared(rm);
		if (error || lx.buf != NULL || ap->a_uio == NULL || lx.used == 0) {
			if (error || lx.used <= lx.room || ap->a_uio == NULL || lx.used == 0) {
				break;
			}
			kfree_data(lx.buf, lx.room);
			lx.buf = NULL;
		}
		lx.room = lx.used + 256;
		lx.buf = kalloc_data(lx.room, Z_WAITOK | Z_NOFAIL);
	}
	if (error == 0) {
		if (ap->a_uio == NULL) {
			*ap->a_size = lx.used;
		} else if (lx.used != 0) {
			error = (size_t)uio_resid(ap->a_uio) < lx.used ? ERANGE : uiomove(lx.buf, (int)lx.used, ap->a_uio);
		}
	}
	if (lx.buf != NULL) {
		kfree_data(lx.buf, lx.room);
	}
	return error;
}

static int
apfs_rw_blktooff(struct vnop_blktooff_args *ap)
{
	*ap->a_offset = (off_t)ap->a_lblkno * 4096;
	return 0;
}

static int
apfs_rw_offtoblk(struct vnop_offtoblk_args *ap)
{
	*ap->a_lblkno = (daddr64_t)(ap->a_offset / 4096);
	return 0;
}

#define VOPFUNC int (*)(void *)

static int
apfs_rw_default(__unused void *arg)
{
	return vn_default_error();
}

static const struct vnodeopv_entry_desc apfs_rw_vnodeop_entries[] = {
	{ .opve_op = &vnop_default_desc, .opve_impl = apfs_rw_default },
	{ .opve_op = &vnop_lookup_desc, .opve_impl = (VOPFUNC)apfs_rw_lookup },
	{ .opve_op = &vnop_create_desc, .opve_impl = (VOPFUNC)apfs_rw_create },
	{ .opve_op = &vnop_mknod_desc, .opve_impl = (VOPFUNC)apfs_rw_mknod },
	{ .opve_op = &vnop_open_desc, .opve_impl = (VOPFUNC)apfs_rw_open },
	{ .opve_op = &vnop_close_desc, .opve_impl = (VOPFUNC)apfs_rw_close },
	{ .opve_op = &vnop_getattr_desc, .opve_impl = (VOPFUNC)apfs_rw_getattr },
	{ .opve_op = &vnop_setattr_desc, .opve_impl = (VOPFUNC)apfs_rw_setattr },
	{ .opve_op = &vnop_read_desc, .opve_impl = (VOPFUNC)apfs_rw_read },
	{ .opve_op = &vnop_write_desc, .opve_impl = (VOPFUNC)apfs_rw_write },
	{ .opve_op = &vnop_ioctl_desc, .opve_impl = (VOPFUNC)apfs_rw_ioctl },
	{ .opve_op = &vnop_fsync_desc, .opve_impl = (VOPFUNC)apfs_rw_fsync },
	{ .opve_op = &vnop_remove_desc, .opve_impl = (VOPFUNC)apfs_rw_remove },
	{ .opve_op = &vnop_link_desc, .opve_impl = (VOPFUNC)apfs_rw_link },
	{ .opve_op = &vnop_rename_desc, .opve_impl = (VOPFUNC)apfs_rw_rename },
	{ .opve_op = &vnop_renamex_desc, .opve_impl = (VOPFUNC)apfs_rw_renamex },
	{ .opve_op = &vnop_clonefile_desc, .opve_impl = (VOPFUNC)apfs_rw_clonefile },
	{ .opve_op = &vnop_mkdir_desc, .opve_impl = (VOPFUNC)apfs_rw_mkdir },
	{ .opve_op = &vnop_rmdir_desc, .opve_impl = (VOPFUNC)apfs_rw_rmdir },
	{ .opve_op = &vnop_symlink_desc, .opve_impl = (VOPFUNC)apfs_rw_symlink },
	{ .opve_op = &vnop_readdir_desc, .opve_impl = (VOPFUNC)apfs_rw_readdir },
	{ .opve_op = &vnop_readlink_desc, .opve_impl = (VOPFUNC)apfs_rw_readlink },
	{ .opve_op = &vnop_inactive_desc, .opve_impl = (VOPFUNC)apfs_rw_inactive },
	{ .opve_op = &vnop_reclaim_desc, .opve_impl = (VOPFUNC)apfs_rw_reclaim },
	{ .opve_op = &vnop_pathconf_desc, .opve_impl = (VOPFUNC)apfs_rw_pathconf },
	{ .opve_op = &vnop_mmap_desc, .opve_impl = (VOPFUNC)apfs_rw_mmap },
	{ .opve_op = &vnop_mnomap_desc, .opve_impl = (VOPFUNC)apfs_rw_mnomap },
	{ .opve_op = &vnop_pagein_desc, .opve_impl = (VOPFUNC)apfs_rw_pagein },
	{ .opve_op = &vnop_pageout_desc, .opve_impl = (VOPFUNC)apfs_rw_pageout },
	{ .opve_op = &vnop_blockmap_desc, .opve_impl = (VOPFUNC)apfs_rw_blockmap },
	{ .opve_op = &vnop_strategy_desc, .opve_impl = (VOPFUNC)apfs_rw_strategy },
	{ .opve_op = &vnop_getxattr_desc, .opve_impl = (VOPFUNC)apfs_rw_getxattr },
	{ .opve_op = &vnop_setxattr_desc, .opve_impl = (VOPFUNC)apfs_rw_setxattr },
	{ .opve_op = &vnop_removexattr_desc, .opve_impl = (VOPFUNC)apfs_rw_removexattr },
	{ .opve_op = &vnop_listxattr_desc, .opve_impl = (VOPFUNC)apfs_rw_listxattr },
	{ .opve_op = &vnop_blktooff_desc, .opve_impl = (VOPFUNC)apfs_rw_blktooff },
	{ .opve_op = &vnop_offtoblk_desc, .opve_impl = (VOPFUNC)apfs_rw_offtoblk },
	{ .opve_op = (struct vnodeop_desc *)NULL, .opve_impl = (VOPFUNC)NULL }
};

const struct vnodeopv_desc apfs_rw_vnodeop_opv_desc = {
	.opv_desc_vector_p = &apfs_rw_vnodeop_p,
	.opv_desc_ops = apfs_rw_vnodeop_entries
};

/* ---- the mount ---- */

bool
apfs_rw_owns(mount_t mp)
{
	bool owns = false;

	lck_mtx_lock(&apfs_rw_list_lock);
	for (struct apfs_rwmount *rm = apfs_rw_mounts; rm != NULL; rm = rm->rm_next) {
		if (rm->rm_mp == mp) {
			owns = true;
			break;
		}
	}
	lck_mtx_unlock(&apfs_rw_list_lock);
	return owns;
}

static int
rw_purge_cb(void *ctx, uint64_t id)
{
	struct apfs_rwmount *rm = ctx;
	int error = rm->rm_cow.enabled ? apfs_cow_purge(&rm->rm_v, &rm->rm_cow, id) : apfs_fs_purge(&rm->rm_v, id);

	if (error == 0) {
		struct timespec now;

		nanotime(&now);
		rm->rm_last_mtime = (uint32_t)now.tv_sec;
		rw_mark_dirty(rm);
		rm->rm_purged++;
	}
	return error;
}

static void
rw_free(struct apfs_rwmount *rm)
{
	cow_destroy(&rm->rm_cow);
	apfs_wvol_close(&rm->rm_v);
	apfs_w_close(&rm->rm_w);
	if (rm->rm_hash != NULL) {
		kfree_type(struct apfs_rwnode *, APFS_RW_HASH, rm->rm_hash);
	}
	lck_rw_destroy(&rm->rm_lock, &apfs_rw_grp);
	lck_mtx_destroy(&rm->rm_nlock, &apfs_rw_grp);
	lck_mtx_destroy(&rm->rm_cmtx, &apfs_rw_grp);
	lck_mtx_destroy(&rm->rm_clock, &apfs_rw_grp);
	lck_mtx_destroy(&rm->rm_wake, &apfs_rw_grp);
	lck_spin_destroy(&rm->rm_map_spin, &apfs_rw_grp);
	kfree_type(struct apfs_rwmount, rm);
}


/* [v7-4] What statfs(2)/getattrlist say of the volume, in the kernel log channel (bsize 4096, blocks of it) */
static void
rw_log_statfs(struct apfs_rwmount *rm, const char *when)
{
	char *line = rm->rm_line;
	uint64_t free;

	rw_lock_shared(rm);
	free = apfs_w_space(&rm->rm_w);
	rw_unlock_shared(rm);
	lck_mtx_lock(&rm->rm_cmtx);
	(void)snprintf(line, sizeof(rm->rm_line),
	    "VENICE-APFS-STATFS: at=%s on=%s bsize=4096 blocks=%llu bfree=%llu bavail=%llu total_mib=%llu free_mib=%llu"
	    " disk0=%u\n", when, vfs_statfs(rm->rm_mp)->f_mntonname, (unsigned long long)rm->rm_w.block_count,
	    (unsigned long long)free, (unsigned long long)free, (unsigned long long)(rm->rm_w.block_count >> 8),
	    (unsigned long long)(free >> 8), __atomic_load_n(&g_apfs_disk0_published, __ATOMIC_ACQUIRE));
	loader_log_line(line);
	printf("%s", line);
	lck_mtx_unlock(&rm->rm_cmtx);
}

/*
 * [v7-4] disk0 for MobileGestalt (BoardMedia.cpp:1-12): its "Size" is TotalDiskCapacity, Settings' capacity.
 * board/ufs.c publishes the darwin partition as disk0 only when the loader shares its UFS page (ufs_shared_pa,
 * ufs.c:2012-2014, 2062-2068); a venice boot has none, so nothing did, and Settings had no total. Here: the Data
 * container this mount verified (VDR_BLOCKS x VDR_BS, identity.h; the checks in apfs_rw_mount), once, and only
 * when ufs.c could not have. Boot-arg apfs_disk0=0 turns it off. 1 published, 2 refused, 3 not ours to publish.
 */
static void
rw_publish_disk0(struct apfs_rwmount *rm)
{
	uint64_t pa = 0;
	uint32_t on = 1, none = 0u;
	dev_t dev = vnode_specrdev(rm->rm_devvp);
	int rc;

	if ((PE_parse_boot_argn("ufs_shared_pa", &pa, sizeof(pa)) && pa != 0) ||
	    (PE_parse_boot_argn("apfs_disk0", &on, sizeof(on)) && on == 0)) {
		__atomic_store_n(&g_apfs_disk0_published, 3u, __ATOMIC_RELEASE);
		return;
	}
	if (!__atomic_compare_exchange_n(&g_apfs_disk0_published, &none, 4u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return;
	}
	rc = hakios_media_publish("disk0", (uint64_t)rm->rm_w.block_count * rm->rm_w.bs, rm->rm_w.bs, major(dev), minor(dev));
	__atomic_store_n(&g_apfs_disk0_published, rc == 0 ? 1u : 2u, __ATOMIC_RELEASE);
}

/*
 * DEVVP (opened here, its iocount ours from now on: dropped at unmount, or on a failure) mounted read-write: the
 * container's live checkpoint read, VOLUME (the first if -1) opened, the orphans a crash left purged.
 */
int
apfs_rw_mount(mount_t mp, vnode_t devvp, const char *path, int volume, vfs_context_t ctx)
{
	struct apfs_rwmount *rm;
	struct vfsstatfs *sp;
	struct timespec now;
	uint32_t devblock = 0;
	int error;

	dev_t verified = ufs5_data_verified_dev();
	if (verified == NODEV || vnode_specrdev(devvp) != verified || volume > 0 ||
	    __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) != 0u) {
		vnode_put(devvp);
		return EROFS;
	}
	if ((error = VNOP_OPEN(devvp, FREAD | FWRITE, ctx)) != 0) {
		vnode_put(devvp);
		return error;
	}
	if (VNOP_IOCTL(devvp, DKIOCGETBLOCKSIZE, (caddr_t)&devblock, 0, ctx) != 0 || devblock == 0 || devblock > 4096 ||
	    4096 % devblock != 0) {
		(void)VNOP_CLOSE(devvp, FREAD | FWRITE, ctx);
		vnode_put(devvp);
		return ENXIO;
	}
	rm = kalloc_type(struct apfs_rwmount, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	lck_rw_init(&rm->rm_lock, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_mtx_init(&rm->rm_nlock, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_mtx_init(&rm->rm_cmtx, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_mtx_init(&rm->rm_clock, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_mtx_init(&rm->rm_wake, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_spin_init(&rm->rm_map_spin, &apfs_rw_grp, LCK_ATTR_NULL);
	rm->rm_mp = mp;
	rm->rm_devvp = devvp;
	rm->rm_devblock = devblock;
	rm->rm_volume = volume < 0 ? 0 : volume;
	rm->rm_hash = kalloc_type(struct apfs_rwnode *, APFS_RW_HASH, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	rm->rm_dev.ctx = rm;
	rm->rm_dev.read = rw_dev_read;
	rm->rm_dev.read_data = rw_dev_read;
	rm->rm_dev.write = rw_dev_write;
	rm->rm_dev.flush = rw_dev_flush;
	nanotime(&now);
	rm->rm_mount_time = rm->rm_last_mtime = (uint32_t)now.tv_sec;
	{
		uint32_t fsync_ms = APFS_RW_FSYNC_MS_DEFAULT;
		if (PE_parse_boot_argn("apfs_fsync_ms", &fsync_ms, sizeof(fsync_ms))) {
			if (fsync_ms > APFS_RW_FSYNC_MS_MAX) {
				fsync_ms = APFS_RW_FSYNC_MS_MAX;
			}
		}
		rm->rm_fsync_ms = fsync_ms;
		{
			uint32_t bg_async = 1u, offload = 1u;
			(void)PE_parse_boot_argn("apfs_bg_async_fsync", &bg_async, sizeof(bg_async));
			(void)PE_parse_boot_argn("apfs_commit_offload", &offload, sizeof(offload));
			rm->rm_bg_async_fsync = (bg_async != 0u);
			rm->rm_commit_offload = (offload != 0u);
		}
		__atomic_store_n(&rm->rm_last_commit_at, mach_absolute_time(), __ATOMIC_RELEASE);
	}
	{
		uint32_t cow_on = 1u;
		(void)PE_parse_boot_argn("apfs_cow", &cow_on, sizeof(cow_on));
		error = cow_init(&rm->rm_cow, cow_on != 0u);
		if (error != 0) {
			rw_free(rm);
			(void)VNOP_CLOSE(devvp, FREAD | FWRITE, ctx);
			vnode_put(devvp);
			return error;
		}
	}

	rw_lock(rm);
	error = apfs_w_open(&rm->rm_w, &rm->rm_dev);
	apfs_w_set_deferred(&rm->rm_w, true);
	rm->rm_w.cache_lock = rw_cache_lock;
	rm->rm_w.cache_unlock = rw_cache_unlock;
	rm->rm_w.cache_ctx = &rm->rm_clock;
	if (error == 0) {
		error = apfs_wvol_open(&rm->rm_w, (uint32_t)rm->rm_volume, &rm->rm_v);
	}
	if (error == 0) {
		const struct apfs_nx_superblock *nxsb = (const void *)rm->rm_w.nxsb;
		const struct apfs_superblock *vsb = (const void *)rm->rm_v.vsb;
		uint64_t live_xid = rm->rm_w.durable;
		uint64_t vxid = vsb ? vsb->apfs_o.o_xid : 0;
		if (!nxsb || !vsb || rm->rm_w.bs != VDR_BS || rm->rm_w.block_count != VDR_BLOCKS ||
		    live_xid < 2u || live_xid == UINT64_MAX || rm->rm_w.xid != live_xid + 1u ||
		    memcmp(nxsb->nx_uuid, VDR_NX_BYTES, 16) != 0 ||
		    vsb->apfs_magic != APFS_MAGIC_VOL || vsb->apfs_fs_index != 0 ||
		    vxid < 2u || vxid > live_xid ||
		    vsb->apfs_role != APFS_VOL_ROLE_DATA ||
		    memcmp(vsb->apfs_volname, "Data", 5) != 0 ||
		    memcmp(vsb->apfs_vol_uuid, VDR_VOLUME_BYTES, 16) != 0 ||
		    vsb->apfs_fs_flags != APFS_FS_UNENCRYPTED ||
		    (vsb->apfs_incompatible_features & APFS_INCOMPAT_SEALED_VOLUME) != 0) {
			error = EROFS;
		} else {
			rm->rm_dev.size = rm->rm_w.block_count * (uint64_t)rm->rm_w.bs;
			__atomic_store_n(&g_apfs_last_committed_xid, live_xid, __ATOMIC_RELEASE);
		}
	}
	if (error == 0) {
		rw_begin(rm);
		error = apfs_fs_orphans(&rm->rm_v, rw_purge_cb, rm);
	}
	rw_unlock(rm);
	if (error == 0) {
		error = rw_commit_ex(rm, false, false);
	}
	if (error != 0) {
		printf("apfs-rw: %s: not mounted read-write (%d, %s)\n", path, error, rm->rm_w.why != NULL ? rm->rm_w.why : "");
		rw_free(rm);
		(void)VNOP_CLOSE(devvp, FREAD | FWRITE, ctx);
		vnode_put(devvp);
		return error;
	}

	vfs_setfsprivate(mp, rm);
	/* Generic VFS mount arguments leave the default DEV_BSIZE in this mount.
	 * Match cluster I/O to the block size returned by our actual device. */
	struct vfsioattr io;
	vfs_ioattr(mp, &io);
	io.io_devblocksize = devblock;
	vfs_setioattr(mp, &io);
	vfs_setlocklocal(mp);
	vfs_setextendedsecurity(mp);
	vfs_getnewfsid(mp);
	/*
	 * A local, writable volume, mounted by the kernel: MNT_LOCAL keeps it off mnt_Remote; the caller's flags
	 * (MNT_DONTBROWSE included, as for a kernel_mount) stay. Without MNT_LOCAL or with MNT_RDONLY statfs(2)
	 * hides capacity and apps refuse the volume ("我的 iPhone" in Files needs both, and its storage total).
	 */
	vfs_setflags(mp, MNT_LOCAL | MNT_DEFWRITE);
	vfs_clearflags(mp, MNT_RDONLY | MNT_NODEV);
	sp = vfs_statfs(mp);
	sp->f_bsize = 4096;
	sp->f_iosize = 131072;
	sp->f_blocks = rm->rm_w.block_count;
	sp->f_bfree = sp->f_bavail = apfs_w_space(&rm->rm_w);
	sp->f_bused = sp->f_blocks - sp->f_bfree;
	sp->f_files = sp->f_blocks;
	sp->f_ffree = sp->f_bfree;
	sp->f_fsid.val[0] = (int32_t)vnode_specrdev(devvp);
	sp->f_fsid.val[1] = (int32_t)vfs_typenum(mp);
	snprintf(sp->f_mntfromname, MAXPATHLEN, "%s,rw", path);

	lck_mtx_lock(&apfs_rw_list_lock);
	rm->rm_next = apfs_rw_mounts;
	apfs_rw_mounts = rm;
	__atomic_store_n(&g_apfs_resmon_rm, rm, __ATOMIC_SEQ_CST);
	lck_mtx_unlock(&apfs_rw_list_lock);
	{
		thread_t th;

		rm->rm_committer_on = true;
		if (kernel_thread_start(rw_committer, rm, &th) == KERN_SUCCESS) {
			thread_deallocate(th);
		} else {
			rm->rm_committer_on = false;
		}
	}
	printf("apfs-rw: %s mounted read-write: volume %d \"%s\", %llu blocks, %llu free, transaction %llu; %llu orphans "
	    "purged\n", path, rm->rm_volume, apfs_wvol_name(&rm->rm_v), (unsigned long long)rm->rm_w.block_count,
	    (unsigned long long)apfs_w_space(&rm->rm_w), (unsigned long long)rm->rm_w.xid, (unsigned long long)rm->rm_purged);
	rw_publish_disk0(rm);
	rw_log_statfs(rm, "mount");
	return 0;
}

int
apfs_rw_unmount(mount_t mp, int mntflags, vfs_context_t ctx)
{
	struct apfs_rwmount *rm = RM(mp);
	int error = vflush(mp, NULLVP, (mntflags & MNT_FORCE) ? FORCECLOSE : 0);

	if (error) {
		return error;
	}
	lck_mtx_lock(&rm->rm_wake);
	rm->rm_stopping = true;
	wakeup(&rm->rm_dirty);
	while (rm->rm_committer_on) {
		msleep(&rm->rm_committer_on, &rm->rm_wake, PRIBIO, "apfs-rw-stop", NULL);
	}
	lck_mtx_unlock(&rm->rm_wake);
	error = rw_commit_ex(rm, true, true);
	/* dounmount keeps the mount alive if normal VFS_UNMOUNT fails. */
	if (error && !(mntflags & MNT_FORCE)) {
		return error;
	}
	printf("apfs-rw: unmounted: %llu commits (%llu ms in them, the longest %llu ms), %llu operations, %llu fsyncs%s\n",
	    (unsigned long long)rm->rm_commits, (unsigned long long)rm->rm_commit_us / 1000,
	    (unsigned long long)rm->rm_commit_us_max / 1000, (unsigned long long)rm->rm_ops, (unsigned long long)rm->rm_fsyncs,
	    rm->rm_broken ? "; BROKEN, the last changes not written" : "");
	lck_mtx_lock(&apfs_rw_list_lock);
	for (struct apfs_rwmount **pp = &apfs_rw_mounts; *pp != NULL; pp = &(*pp)->rm_next) {
		if (*pp == rm) {
			*pp = rm->rm_next;
			break;
		}
	}
	{
		struct apfs_rwmount *rm_cmp = rm;
		(void)__atomic_compare_exchange_n(&g_apfs_resmon_rm, &rm_cmp, NULL, false,
		    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	}
	lck_mtx_unlock(&apfs_rw_list_lock);
	while (__atomic_load_n(&g_apfs_resmon_readers, __ATOMIC_SEQ_CST) != 0u) {
		/* wait for any concurrent lock-free apfs_rw_resmon_sample() reader */
	}
	(void)VNOP_CLOSE(rm->rm_devvp, FREAD | FWRITE, ctx);
	vnode_put(rm->rm_devvp);
	vfs_setfsprivate(mp, NULL);
	rw_free(rm);
	return error;
}

int
apfs_rw_root(mount_t mp, vnode_t *vpp, __unused vfs_context_t ctx)
{
	return rw_vget(RM(mp), APFS_ROOT_DIR_INO_NUM, NULLVP, NULL, vpp);
}

int
apfs_rw_vget(mount_t mp, ino64_t ino, vnode_t *vpp, __unused vfs_context_t ctx)
{
	if (ino < APFS_ROOT_DIR_INO_NUM || ino == APFS_PRIV_DIR_INO_NUM) {
		return ENOENT;
	}
	return rw_vget(RM(mp), (uint64_t)ino, NULLVP, NULL, vpp);
}

int
apfs_rw_sync(mount_t mp, int waitfor, __unused vfs_context_t ctx)
{
	struct apfs_rwmount *rm = RM(mp);
	bool has_data = __atomic_load_n(&rm->rm_data_gen, __ATOMIC_ACQUIRE) !=
	    __atomic_load_n(&rm->rm_data_flushed_gen, __ATOMIC_ACQUIRE);

	if (waitfor == MNT_NOWAIT) {
		if (!__atomic_load_n(&rm->rm_dirty, __ATOMIC_ACQUIRE) && !has_data) {
			return 0;
		}
		/* [v10] Defer periodic VFS MNT_NOWAIT syncs to rw_committer (5 s age)
		 * so sub-16 KiB random writes coalesce before push. MNT_WAIT/unmount/quiesce
		 * still push immediately. */
		if (rm->rm_committer_on && !rm->rm_stopping &&
		    __atomic_load_n(&g_apfs_data_quiesced, __ATOMIC_ACQUIRE) == 0u) {
			lck_mtx_lock(&rm->rm_wake);
			wakeup(&rm->rm_dirty);
			lck_mtx_unlock(&rm->rm_wake);
			return 0;
		}
		(void)__atomic_fetch_add(&rm->rm_c_vfssync, 1u, __ATOMIC_RELAXED);
		return rw_commit_ex(rm, has_data, false);
	}
	(void)__atomic_fetch_add(&rm->rm_c_vfssync, 1u, __ATOMIC_RELAXED);
	return rw_commit_ex(rm, true, true);
}

/* The VFS iterator holds a mount iteration reference across each call.
 * No APFS list lock is held over UBC, device writes or a commit wait. */
static int
rw_sync_mount_cb(mount_t mp, void *arg)
{
	int *first = arg;

	if (apfs_rw_owns(mp)) {
		struct apfs_rwmount *rm = RM(mp);
		char *line = rm->rm_line;
		(void)__atomic_fetch_add(&rm->rm_c_syncall, 1u, __ATOMIC_RELAXED);
		int error = rw_commit_ex(rm, true, true);
		/*
		 * [v7-3] Once per mount from the quiesce path (checked_sync.inc: apfs_rw_quiesce_data, then this), through
		 * loader_log_line as the VENICE-DATA-LIVE lines are. Blocks are 4 KiB, the unit of the quiesce line's blk_w
		 * (data_live.inc vdl_io/vdl_strategy): data= file data by VNOP_STRATEGY, dev= rw_dev_write (commit
		 * metadata, of which blk= the commits' part, and apfs_fsw's own writes: clones' copies, zeroed partial blocks).
		 */
		lck_mtx_lock(&rm->rm_cmtx);
		(void)snprintf(line, sizeof(rm->rm_line),
		    "VENICE-APFS-STATS: commits=%llu fsyncs=%llu coalesced=%llu ops=%llu"
		    " blk=%llu/%lluKiB last=%llu/%lluKiB data=%llu dev=%llu pushall=%llu closepush=%llu"
		    " (fsync=%llu age=%llu dirty=%llu qfull=%llu space=%llu vfssync=%llu syncall=%llu) rc=%d\n",
		    (unsigned long long)rm->rm_commits,
		    (unsigned long long)__atomic_load_n(&rm->rm_fsyncs, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&rm->rm_fsync_coalesced, __ATOMIC_RELAXED),
		    (unsigned long long)rm->rm_ops,
		    (unsigned long long)rm->rm_commit_blocks,
		    (unsigned long long)(rm->rm_commit_bytes >> 10),
		    (unsigned long long)rm->rm_last_blocks,
		    (unsigned long long)(rm->rm_last_bytes >> 10),
		    (unsigned long long)os_atomic_load(&rm->rm_b_data, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_b_dev, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_pushall, relaxed),
		    (unsigned long long)rm->rm_n_push,
		    (unsigned long long)__atomic_load_n(&rm->rm_c_fsync, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&rm->rm_c_age, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&rm->rm_c_dirty, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&rm->rm_c_qfull, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&rm->rm_c_space, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&rm->rm_c_vfssync, __ATOMIC_RELAXED),
		    (unsigned long long)__atomic_load_n(&rm->rm_c_syncall, __ATOMIC_RELAXED), error);
		loader_log_line(line);
		printf("%s", line);
		{
			size_t used = (size_t)snprintf(line, sizeof(rm->rm_line), "VENICE-APFS-TOP:");

			lck_spin_lock(&rm->rm_map_spin);
			/* (an entry is at most 66 bytes: 6 of them and the head fit 384 with room for the newline) */
			for (int i = 0; i < RW_TOP && used < sizeof(rm->rm_line) - 80u; i++) {
				if (rm->rm_top_blk[i] != 0u) {
					used += (size_t)snprintf(line + used, sizeof(rm->rm_line) - used, " ino=%llu blk=%llu by=%s;",
					    (unsigned long long)rm->rm_top_id[i], (unsigned long long)rm->rm_top_blk[i], rm->rm_top_name[i]);
				}
			}
			lck_spin_unlock(&rm->rm_map_spin);
			used = MIN(used, sizeof(rm->rm_line) - 2u);
			(void)snprintf(line + used, sizeof(rm->rm_line) - used, "\n");
		}
		loader_log_line(line);
		printf("%s", line);
		rw_format_comm_line(rm);
		loader_log_line(rm->rm_comm_line);
		printf("%s", rm->rm_comm_line);
		(void)snprintf(line, sizeof(rm->rm_line),
		    "VENICE-APFS-V9: write_in=%llu pageout=%llu fsync_push=%llu fsync_skip=%llu vpush=%llu vskip=%llu force_all=%llu\n",
		    (unsigned long long)os_atomic_load(&rm->rm_b_write_in, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_b_pageout, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_fsync_push, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_fsync_skip, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_push_vnodes, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_push_skip, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_force_all, relaxed));
		loader_log_line(line);
		printf("%s", line);
		(void)snprintf(line, sizeof(rm->rm_line),
		    "VENICE-APFS-V10: write_push_blk=%llu pageout_mmap_blk=%llu pageout_reg_blk=%llu"
		    " fsync_mmap_push=%llu fsync_reg_push=%llu quiesce_push_blk=%llu po_msync=%llu po_vm=%llu\n",
		    (unsigned long long)os_atomic_load(&rm->rm_b_write_push, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_b_pageout_mmap, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_b_pageout_reg, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_fsync_mmap, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_fsync_reg, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_b_quiesce_push, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_b_pageout_msync, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_b_pageout_vm, relaxed));
		loader_log_line(line);
		printf("%s", line);
		(void)snprintf(line, sizeof(rm->rm_line),
		    "VENICE-APFS-V11: fsync_wait_max_ms=%llu fsync_wait_tot_ms=%llu group_commits=%llu"
		    " group_coalesced=%llu commit_lock_wait_ms=%llu q_mmap_v=%llu q_reg_v=%llu"
		    " q_mmap_blk=%llu q_reg_blk=%llu q_orphan_skip=%llu mmap_flush=%llu\n",
		    (unsigned long long)(os_atomic_load(&rm->rm_fsync_wait_max_us, relaxed) / 1000u),
		    (unsigned long long)(os_atomic_load(&rm->rm_fsync_wait_tot_us, relaxed) / 1000u),
		    (unsigned long long)os_atomic_load(&rm->rm_group_commits, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_group_coalesced, relaxed),
		    (unsigned long long)(os_atomic_load(&rm->rm_commit_lock_wait_us, relaxed) / 1000u),
		    (unsigned long long)os_atomic_load(&rm->rm_q_mmap_v, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_q_reg_v, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_q_mmap_blk, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_q_reg_blk, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_orphan_skip, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_n_mmap_flush, relaxed));
		loader_log_line(line);
		printf("%s", line);
		(void)snprintf(line, sizeof(rm->rm_line),
		    "VENICE-APFS-COW: en=%u ops=%llu blk=%llu reused=%llu defer_free=%llu splits=%llu"
		    " clone_shared=%llu clone_fallback=%llu clone_blk=%llu cow_push=%llu\n",
		    rm->rm_cow.enabled ? 1u : 0u,
		    (unsigned long long)rm->rm_cow.cow_ops,
		    (unsigned long long)rm->rm_cow.cow_blocks,
		    (unsigned long long)rm->rm_cow.cow_reused,
		    (unsigned long long)rm->rm_cow.cow_defer_free,
		    (unsigned long long)rm->rm_cow.extref_splits,
		    (unsigned long long)rm->rm_cow.clones_shared,
		    (unsigned long long)rm->rm_cow.clones_fallback,
		    (unsigned long long)rm->rm_cow.clones_blocks_shared,
		    (unsigned long long)os_atomic_load(&rm->rm_n_cow_push, relaxed));
		loader_log_line(line);
		printf("%s", line);
		{
			uint64_t slow_ino, slow_us;
			char slow_by[16];

			slow_by[0] = '\0';
			lck_spin_lock(&rm->rm_map_spin);
			slow_ino = rm->rm_slow_fsync_ino;
			slow_us = rm->rm_slow_fsync_us;
			strlcpy(slow_by, rm->rm_slow_fsync_by, sizeof(slow_by));
			lck_spin_unlock(&rm->rm_map_spin);
			(void)snprintf(line, sizeof(rm->rm_line),
			    "VENICE-APFS-V15: push_max_us=%llu push_tot_us=%llu"
			    " cow_drain_max_us=%llu cow_drain_tot_us=%llu"
			    " commit_io_max_us=%llu commit_io_tot_us=%llu"
			    " dev_flush_max_us=%llu dev_flush_tot_us=%llu"
			    " slow_ino=%llu slow_us=%llu slow_by=%s mmap_unmap_clr=%llu\n",
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_push_max_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_push_tot_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_cow_drain_max_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_cow_drain_tot_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_commit_io_max_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_commit_io_tot_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_dev_flush_max_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_dev_flush_tot_us, relaxed),
			    (unsigned long long)slow_ino,
			    (unsigned long long)slow_us,
			    slow_by,
			    (unsigned long long)os_atomic_load(&rm->rm_n_mmap_unmap_clr, relaxed));
		}
		loader_log_line(line);
		printf("%s", line);
		{
			uint64_t s_calls, s_blks, s_single;

			lck_spin_lock(&rm->rm_map_spin);
			s_calls = rm->rm_slow_io_calls;
			__asm__ volatile("" ::: "memory");
			s_blks = rm->rm_slow_io_blks;
			__asm__ volatile("" ::: "memory");
			s_single = rm->rm_slow_io_single_max_us;
			lck_spin_unlock(&rm->rm_map_spin);
			(void)snprintf(line, sizeof(rm->rm_line),
			    "VENICE-APFS-V18: io_calls_tot=%llu io_calls_max=%llu io_blks_max=%llu"
			    " io_single_max_us=%llu slow_io_calls=%llu slow_io_blks=%llu"
			    " slow_io_single_us=%llu\n",
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_io_calls_tot, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_io_calls_max, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_io_blks_max, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_fsync_io_single_max_us, relaxed),
			    (unsigned long long)s_calls,
			    (unsigned long long)s_blks,
			    (unsigned long long)s_single);
		}
		loader_log_line(line);
		printf("%s", line);
		(void)snprintf(line, sizeof(rm->rm_line),
		    "VENICE-APFS-V21: bg_async=%u offload=%u bg_fsyncs=%llu offload_c=%llu"
		    " offload_p=%llu fallbacks=%llu off_io_max_us=%llu off_fl_max_us=%llu"
		    " pa_max_us=%llu pa_tot_us=%llu pc_max_us=%llu\n",
		    rm->rm_bg_async_fsync ? 1u : 0u,
		    rm->rm_commit_offload ? 1u : 0u,
		    (unsigned long long)os_atomic_load(&rm->rm_bg_async_fsyncs, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_offload_commits, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_offload_push_reqs, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_offload_fallbacks, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_offload_io_max_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_offload_flush_max_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_phase_a_lock_max_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_phase_a_lock_tot_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_phase_c_lock_max_us, relaxed));
		loader_log_line(line);
		printf("%s", line);
		(void)snprintf(line, sizeof(rm->rm_line),
		    "VENICE-APFS-V22: offload_wait=%llu/%llu gcommit_wait=%llu/%llu"
		    " p0_push=%llu/%llu pa_lock_wait=%llu/%llu\n",
		    (unsigned long long)os_atomic_load(&rm->rm_offload_wait_tot_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_offload_wait_max_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_gcommit_wait_tot_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_gcommit_wait_max_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_p0_push_tot_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_p0_push_max_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_pa_lock_wait_tot_us, relaxed),
		    (unsigned long long)os_atomic_load(&rm->rm_pa_lock_wait_max_us, relaxed));
		loader_log_line(line);
		printf("%s", line);
		{
			uint64_t p0_ino, p0_blk;

			lck_spin_lock(&rm->rm_map_spin);
			p0_ino = rm->rm_p0_max_ino;
			p0_blk = rm->rm_p0_max_blk;
			lck_spin_unlock(&rm->rm_map_spin);
			(void)snprintf(line, sizeof(rm->rm_line),
			    "VENICE-APFS-V23: p0_max_ino=%llu p0_max_blk=%llu"
			    " p0_bg_us=%llu p0_age_us=%llu p0_cow_us=%llu async_kicks=%llu\n",
			    (unsigned long long)p0_ino,
			    (unsigned long long)p0_blk,
			    (unsigned long long)os_atomic_load(&rm->rm_p0_bg_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_p0_age_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_p0_cow_us, relaxed),
			    (unsigned long long)os_atomic_load(&rm->rm_async_kicks, relaxed));
			loader_log_line(line);
			printf("%s", line);
		}
		lck_mtx_unlock(&rm->rm_cmtx);
		rw_log_statfs(rm, "quiesce");
		if (error && !*first) {
			*first = error;
		}
	}
	return VFS_RETURNED;
}

int
apfs_rw_sync_all_checked(void)
{
	int first = 0, error;
	bool empty;

	lck_mtx_lock(&apfs_rw_list_lock);
	empty = apfs_rw_mounts == NULL;
	lck_mtx_unlock(&apfs_rw_list_lock);
	if (empty) {
		return 0;
	}
	error = vfs_iterate(0, rw_sync_mount_cb, &first);
	return first ? first : error;
}

void
apfs_rw_quiesce_data(void)
{
	__atomic_store_n(&g_apfs_data_quiesced, 1u, __ATOMIC_RELEASE);
}

uint64_t
apfs_rw_last_committed_xid(void)
{
	return __atomic_load_n(&g_apfs_last_committed_xid, __ATOMIC_ACQUIRE);
}

int
apfs_rw_resmon_sample(struct venice_apfs_resmon *out)
{
	struct apfs_rwmount *rm;
	int used[RW_TOP];

	if (out == NULL) {
		return 0;
	}
	bzero(out, sizeof(*out));
	(void)__atomic_fetch_add(&g_apfs_resmon_readers, 1u, __ATOMIC_SEQ_CST);
	rm = __atomic_load_n(&g_apfs_resmon_rm, __ATOMIC_SEQ_CST);
	if (rm == NULL) {
		(void)__atomic_fetch_sub(&g_apfs_resmon_readers, 1u, __ATOMIC_SEQ_CST);
		return 0;
	}
	out->data_blk = __atomic_load_n(&rm->rm_b_data, __ATOMIC_RELAXED);
	out->meta_blk = __atomic_load_n(&rm->rm_b_dev, __ATOMIC_RELAXED);
	out->fsyncs = __atomic_load_n(&rm->rm_fsyncs, __ATOMIC_RELAXED);
	out->commits = __atomic_load_n(&rm->rm_commits, __ATOMIC_RELAXED);
	out->fsync_wait_max_us = __atomic_load_n(&rm->rm_fsync_wait_max_us, __ATOMIC_RELAXED);
	out->fsync_wait_tot_us = __atomic_load_n(&rm->rm_fsync_wait_tot_us, __ATOMIC_RELAXED);
	out->mounted = 1u;

	for (int i = 0; i < RW_TOP; i++) {
		used[i] = 0;
	}
	lck_spin_lock(&rm->rm_map_spin);
	for (int k = 0; k < 3; k++) {
		int best = -1;

		for (int i = 0; i < RW_TOP; i++) {
			if (used[i] || rm->rm_top_blk[i] == 0u) {
				continue;
			}
			if (best < 0 || rm->rm_top_blk[i] > rm->rm_top_blk[best]) {
				best = i;
			}
		}
		if (best < 0) {
			break;
		}
		used[best] = 1;
		out->top_ino[k] = rm->rm_top_id[best];
		out->top_blk[k] = rm->rm_top_blk[best];
		strlcpy(out->top_by[k], rm->rm_top_name[best], sizeof(out->top_by[k]));
	}
	lck_spin_unlock(&rm->rm_map_spin);
	(void)__atomic_fetch_sub(&g_apfs_resmon_readers, 1u, __ATOMIC_SEQ_CST);
	return 1;
}

void
apfs_rw_sync_all(void)
{
	int error = apfs_rw_sync_all_checked();

	if (error) {
		printf("apfs-rw: sync all failed (%d)\n", error);
	}
}

int
apfs_rw_vfs_getattr(mount_t mp, struct vfs_attr *fsap, __unused vfs_context_t ctx)
{
	struct apfs_rwmount *rm = RM(mp);
	struct apfs_superblock *vsb;
	uint64_t free, files, dirs;
	uuid_t uuid;
	char name[256];

	rw_lock_shared(rm);
	vsb = VSBW(rm);
	free = apfs_w_space(&rm->rm_w);
	files = vsb->apfs_num_files + vsb->apfs_num_symlinks + vsb->apfs_num_other_fsobjects;
	dirs = vsb->apfs_num_directories;
	memcpy(uuid, vsb->apfs_vol_uuid, sizeof(uuid));
	strlcpy(name, apfs_wvol_name(&rm->rm_v), sizeof(name));
	rw_unlock_shared(rm);

	VFSATTR_RETURN(fsap, f_objcount, files + dirs);
	VFSATTR_RETURN(fsap, f_filecount, files);
	VFSATTR_RETURN(fsap, f_dircount, dirs);
	VFSATTR_RETURN(fsap, f_maxobjcount, rm->rm_w.block_count);
	VFSATTR_RETURN(fsap, f_bsize, 4096);
	VFSATTR_RETURN(fsap, f_iosize, 131072);
	VFSATTR_RETURN(fsap, f_blocks, rm->rm_w.block_count);
	VFSATTR_RETURN(fsap, f_bfree, free);
	VFSATTR_RETURN(fsap, f_bavail, free);
	VFSATTR_RETURN(fsap, f_bused, rm->rm_w.block_count - MIN(free, rm->rm_w.block_count));
	VFSATTR_RETURN(fsap, f_files, rm->rm_w.block_count);
	VFSATTR_RETURN(fsap, f_ffree, free);
	if (VFSATTR_IS_ACTIVE(fsap, f_capabilities)) {
		vol_capabilities_attr_t *cap = &fsap->f_capabilities;

		bzero(cap, sizeof(*cap));
		cap->capabilities[VOL_CAPABILITIES_FORMAT] =
		    VOL_CAP_FMT_PERSISTENTOBJECTIDS | VOL_CAP_FMT_SYMBOLICLINKS | VOL_CAP_FMT_HARDLINKS | VOL_CAP_FMT_JOURNAL |
		    VOL_CAP_FMT_JOURNAL_ACTIVE | VOL_CAP_FMT_SPARSE_FILES | VOL_CAP_FMT_ZERO_RUNS |
		    (rm->rm_v.case_fold ? 0 : VOL_CAP_FMT_CASE_SENSITIVE) | VOL_CAP_FMT_CASE_PRESERVING | VOL_CAP_FMT_FAST_STATFS |
		    VOL_CAP_FMT_2TB_FILESIZE | VOL_CAP_FMT_HIDDEN_FILES | VOL_CAP_FMT_PATH_FROM_ID | VOL_CAP_FMT_DOCUMENT_ID |
		    VOL_CAP_FMT_WRITE_GENERATION_COUNT;
		cap->capabilities[VOL_CAPABILITIES_INTERFACES] =
		    VOL_CAP_INT_ATTRLIST | VOL_CAP_INT_ADVLOCK | VOL_CAP_INT_FLOCK | VOL_CAP_INT_EXTENDED_SECURITY |
		    VOL_CAP_INT_EXTENDED_ATTR | VOL_CAP_INT_RENAME_SWAP | VOL_CAP_INT_RENAME_EXCL | VOL_CAP_INT_CLONE;
		cap->valid[VOL_CAPABILITIES_FORMAT] =
		    VOL_CAP_FMT_PERSISTENTOBJECTIDS | VOL_CAP_FMT_SYMBOLICLINKS | VOL_CAP_FMT_HARDLINKS | VOL_CAP_FMT_JOURNAL |
		    VOL_CAP_FMT_JOURNAL_ACTIVE | VOL_CAP_FMT_NO_ROOT_TIMES | VOL_CAP_FMT_SPARSE_FILES | VOL_CAP_FMT_ZERO_RUNS |
		    VOL_CAP_FMT_CASE_SENSITIVE | VOL_CAP_FMT_CASE_PRESERVING | VOL_CAP_FMT_FAST_STATFS | VOL_CAP_FMT_2TB_FILESIZE |
		    VOL_CAP_FMT_OPENDENYMODES | VOL_CAP_FMT_HIDDEN_FILES | VOL_CAP_FMT_PATH_FROM_ID | VOL_CAP_FMT_DOCUMENT_ID |
		    VOL_CAP_FMT_WRITE_GENERATION_COUNT;
		cap->valid[VOL_CAPABILITIES_INTERFACES] =
		    VOL_CAP_INT_SEARCHFS | VOL_CAP_INT_ATTRLIST | VOL_CAP_INT_NFSEXPORT | VOL_CAP_INT_READDIRATTR |
		    VOL_CAP_INT_EXCHANGEDATA | VOL_CAP_INT_COPYFILE | VOL_CAP_INT_ALLOCATE | VOL_CAP_INT_VOL_RENAME |
		    VOL_CAP_INT_ADVLOCK | VOL_CAP_INT_FLOCK | VOL_CAP_INT_EXTENDED_SECURITY | VOL_CAP_INT_USERACCESS |
		    VOL_CAP_INT_MANLOCK | VOL_CAP_INT_EXTENDED_ATTR | VOL_CAP_INT_NAMEDSTREAMS | VOL_CAP_INT_RENAME_SWAP |
		    VOL_CAP_INT_RENAME_EXCL | VOL_CAP_INT_CLONE;
		VFSATTR_SET_SUPPORTED(fsap, f_capabilities);
	}
	VFSATTR_RETURN(fsap, f_owner, 0);
	VFSATTR_RETURN(fsap, f_fssubtype, 0);
	VFSATTR_RETURN(fsap, f_signature, 0x4244);
	VFSATTR_RETURN(fsap, f_carbon_fsid, 0);
	VFSATTR_RETURN(fsap, f_quota, 0);
	VFSATTR_RETURN(fsap, f_reserved, 0);
	if (VFSATTR_IS_ACTIVE(fsap, f_fsid)) {
		fsap->f_fsid = vfs_statfs(mp)->f_fsid;
		VFSATTR_SET_SUPPORTED(fsap, f_fsid);
	}
	if (VFSATTR_IS_ACTIVE(fsap, f_create_time) || VFSATTR_IS_ACTIVE(fsap, f_modify_time) ||
	    VFSATTR_IS_ACTIVE(fsap, f_access_time) || VFSATTR_IS_ACTIVE(fsap, f_backup_time)) {
		struct timespec t = { (time_t)rm->rm_mount_time, 0 }, z = { 0, 0 };

		VFSATTR_RETURN(fsap, f_create_time, t);
		VFSATTR_RETURN(fsap, f_modify_time, t);
		VFSATTR_RETURN(fsap, f_access_time, t);
		VFSATTR_RETURN(fsap, f_backup_time, z);
	}
	if (VFSATTR_IS_ACTIVE(fsap, f_uuid)) {
		memcpy(fsap->f_uuid, uuid, sizeof(uuid_t));
		VFSATTR_SET_SUPPORTED(fsap, f_uuid);
	}
	if (VFSATTR_IS_ACTIVE(fsap, f_attributes)) {
		vol_attributes_attr_t *attr = &fsap->f_attributes;

		attr->validattr.commonattr = ATTR_CMN_VALIDMASK;
		attr->validattr.volattr = ATTR_VOL_VALIDMASK;
		attr->validattr.dirattr = ATTR_DIR_VALIDMASK;
		attr->validattr.fileattr = ATTR_FILE_VALIDMASK;
		attr->validattr.forkattr = ATTR_CMNEXT_PRIVATESIZE | ATTR_CMNEXT_LINKID |
		    ATTR_CMNEXT_NOFIRMLINKPATH | ATTR_CMNEXT_REALDEVID |
		    ATTR_CMNEXT_REALFSID | ATTR_CMNEXT_CLONEID | ATTR_CMNEXT_EXT_FLAGS;
		attr->nativeattr = attr->validattr;
		VFSATTR_SET_SUPPORTED(fsap, f_attributes);
	}
	if (VFSATTR_IS_ACTIVE(fsap, f_vol_name)) {
		strlcpy(fsap->f_vol_name, name, MAXPATHLEN);
		VFSATTR_SET_SUPPORTED(fsap, f_vol_name);
	}
	return 0;
}

/* ---- what it has done: sysctl kern.apfs_rw ---- */

static int
apfs_rw_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	char *buf = kalloc_data(8192, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	size_t used = 0;
	int error;

	lck_mtx_lock(&apfs_rw_list_lock);
	for (struct apfs_rwmount *rm = apfs_rw_mounts; rm != NULL && used < 4000; rm = rm->rm_next) {
		used += (size_t)snprintf(buf + used, 8192 - used,
		    "%s: xid %llu, %llu free of %llu, %llu commits (%llu ms, longest %llu ms), %llu ops, %llu fsyncs, %llu purged, "
		    "%llu blocks held (%llu dirty)%s%s%s\n", vfs_statfs(rm->rm_mp)->f_mntonname, (unsigned long long)rm->rm_w.xid,
		    (unsigned long long)apfs_w_space(&rm->rm_w), (unsigned long long)rm->rm_w.block_count,
		    (unsigned long long)rm->rm_commits, (unsigned long long)rm->rm_commit_us / 1000,
		    (unsigned long long)rm->rm_commit_us_max / 1000, (unsigned long long)rm->rm_ops,
		    (unsigned long long)rm->rm_fsyncs, (unsigned long long)rm->rm_purged, (unsigned long long)rm->rm_w.nblocks,
		    (unsigned long long)rm->rm_w.ndirty, rm->rm_broken ? ", BROKEN at " : "",
		    rm->rm_broken ? rm->rm_broken_why : "", rm->rm_dirty ? ", changes not committed yet" : "");
		used += (size_t)snprintf(buf + used, 8192 - used,
		    "  us/count: device reads %llu/%llu, writes %llu/%llu, flushes %llu/%llu; make %llu/%llu, vnode_create %llu/%llu, "
		    "remove %llu/%llu, purge %llu, blockmap %llu/%llu, a write's metadata %llu/%llu, cluster_write %llu, "
		    "push at close %llu/%llu, the lock waited %llu/%llu (shared %llu/%llu), strategy %llu/%llu\n",
		    rm->rm_t_dread, rm->rm_n_dread, rm->rm_t_dwrite, rm->rm_n_dwrite, rm->rm_t_flush, rm->rm_n_flush, rm->rm_t_make,
		    rm->rm_n_make, rm->rm_t_vcreate, rm->rm_n_vcreate, rm->rm_t_remove, rm->rm_n_remove, rm->rm_t_purge, rm->rm_t_map,
		    rm->rm_n_map, rm->rm_t_wmeta, rm->rm_n_wmeta, rm->rm_t_cwrite, rm->rm_t_push, rm->rm_n_push, rm->rm_t_lock,
		    rm->rm_n_lock, rm->rm_t_slock, rm->rm_n_slock, rm->rm_t_strategy, rm->rm_n_strategy);
		used += (size_t)snprintf(buf + used, 8192 - used,
		    "  cow: en=%u ops=%llu blk=%llu reused=%llu defer_free=%llu splits=%llu"
		    " clone_shared=%llu clone_fallback=%llu clone_blk=%llu cow_push=%llu\n",
		    rm->rm_cow.enabled ? 1u : 0u,
		    (unsigned long long)rm->rm_cow.cow_ops,
		    (unsigned long long)rm->rm_cow.cow_blocks,
		    (unsigned long long)rm->rm_cow.cow_reused,
		    (unsigned long long)rm->rm_cow.cow_defer_free,
		    (unsigned long long)rm->rm_cow.extref_splits,
		    (unsigned long long)rm->rm_cow.clones_shared,
		    (unsigned long long)rm->rm_cow.clones_fallback,
		    (unsigned long long)rm->rm_cow.clones_blocks_shared,
		    (unsigned long long)os_atomic_load(&rm->rm_n_cow_push, relaxed));
		used += (size_t)snprintf(buf + used, 8192 - used, "  the lock held (us: count, all, longest):");
		for (int i = 0; i < HOLD_SITES && rm->rm_hold[i].name != NULL && used < 7800; i++) {
			used += (size_t)snprintf(buf + used, 8192 - used, " %s %llu/%llu/%llu;", rm->rm_hold[i].name,
			    rm->rm_hold[i].n, rm->rm_hold[i].us, rm->rm_hold[i].max);
		}
		used += (size_t)snprintf(buf + used, 8192 - used, "\n");
	}
	lck_mtx_unlock(&apfs_rw_list_lock);
	error = SYSCTL_OUT(req, buf, used + 1);
	kfree_data(buf, 8192);
	return error;
}

SYSCTL_PROC(_kern, OID_AUTO, apfs_rw, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, apfs_rw_sysctl, "A",
    "the read-write APFS volumes: transactions, commits, space");
