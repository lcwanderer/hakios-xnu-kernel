/* SPDX-License-Identifier: APSL-2.0 */
/*
 * apfs_cow.inc — True Allocate-on-Write (CoW) data overwrites, physical extent
 * reference counting (extref), and shared-extent clonefile(2) for APFS RW.
 *
 * Shared verbatim between kernel apfs_rw.c and the host fsck_apfs -n harness.
 * ABI-safe: does not modify struct apfs_w, struct apfs_wvol, or upstream headers.
 *
 * Crash-consistency invariants (per Apple APFS Reference & linux-apfs-rw lessons):
 *  1. Data blocks belonging to any committed checkpoint (not allocated in the
 *     current uncommitted xid) or shared by multiple references (extref refcnt > 1)
 *     are NEVER overwritten in place.
 *  2. Fresh physical blocks are allocated via apfs_w_alloc_run() and (for direct
 *     writes or partial-block remaps) written to the device BEFORE any file extent
 *     record or extref entry is updated in the new transaction.
 *  3. Replaced or unreferenced old blocks have their extref refcnt decremented;
 *     only when refcnt drops strictly to 0 is apfs_w_free() invoked, which queues
 *     (w->xid, addr, count) into APFS_SFQ_MAIN so the blocks are NOT returned to
 *     the space manager free bitmap until AFTER transaction w->xid is durably
 *     committed (superblock flush completes).
 *  4. Physical extent records in v->extref stay strictly non-overlapping; partial
 *     overwrites or partial truncates split affected extref entries at exact block
 *     boundaries while preserving owning_obj_id and kind.
 *  5. apfs_fs_alloc_count tracks the exact net allocated block delta (metadata
 *     plus unique data extents) via w->account.
 */
#ifndef _VENICE_APFS_COW_INC_
#define _VENICE_APFS_COW_INC_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifndef INT32_MAX
#define INT32_MAX 0x7fffffff
#endif
#ifndef UINT64_MAX
#define UINT64_MAX (~0ULL)
#endif

#include "apfs_fsw.h"

#define APFS_COW_FRESH_MAX     4096u
#define APFS_COW_KIND_NEW      1ULL   /* matches apfs_fsw.c ref_put (APFS_KIND_NEW) */
#define APFS_COW_REFCNT_MAX    (INT32_MAX - 1)
#define APFS_COW_XF_MAX        16
#define APFS_COW_S_TYPE(m)     ((m) & 0170000)
#define APFS_COW_S_DIR         0040000
#define APFS_COW_S_REG         0100000
#define APFS_COW_UF_COMPRESSED 0000040u

struct apfs_cow_range {
	uint64_t start;
	uint64_t count;
};

struct apfs_cow_ctx {
	bool                    enabled;       /* boot-arg apfs_cow (default 1) */
	bool                    always_cow;    /* force fresh alloc even for same-txn blocks */
	uint32_t                fresh_head;
	uint32_t                fresh_count;
	struct apfs_cow_range  *fresh;         /* heap-allocated ring [APFS_COW_FRESH_MAX] */
	uint64_t                cow_ops;       /* CoW remap operations */
	uint64_t                cow_blocks;    /* data blocks allocated by CoW overwrite */
	uint64_t                cow_reused;    /* same-txn fresh unshared blocks reused */
	uint64_t                cow_defer_free;/* blocks queued for deferred post-commit free */
	uint64_t                cow_remaps_since_push; /* remaps needing data push before commit */
	uint64_t                extref_splits; /* extref range split events */
	uint64_t                clones_shared; /* clonefile calls sharing physical extents */
	uint64_t                clones_fallback;/* clonefile calls falling back to deep copy */
	uint64_t                clones_blocks_shared; /* logical data blocks shared via clonefile */
};

static inline uint64_t
cow_jkey(uint64_t id, uint8_t type)
{
	return (id & APFS_OBJ_ID_MASK) | ((uint64_t)type << APFS_OBJ_TYPE_SHIFT);
}

static inline uint64_t
cow_min64(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

static inline struct apfs_superblock *
cow_vsb(struct apfs_wvol *v)
{
	return (struct apfs_superblock *)(void *)v->vsb;
}

static int
cow_init(struct apfs_cow_ctx *ctx, bool enabled)
{
	memset(ctx, 0, sizeof(*ctx));
	ctx->enabled = enabled;
	ctx->fresh = apfs_alloc(APFS_COW_FRESH_MAX * sizeof(*ctx->fresh));
	if (ctx->fresh == NULL) {
		return ENOMEM;
	}
	memset(ctx->fresh, 0, APFS_COW_FRESH_MAX * sizeof(*ctx->fresh));
	return 0;
}

static void
cow_destroy(struct apfs_cow_ctx *ctx)
{
	if (ctx->fresh != NULL) {
		apfs_free(ctx->fresh, APFS_COW_FRESH_MAX * sizeof(*ctx->fresh));
		ctx->fresh = NULL;
	}
	ctx->fresh_head = 0;
	ctx->fresh_count = 0;
}

static void
cow_reset_fresh(struct apfs_cow_ctx *ctx)
{
	ctx->fresh_head = 0;
	ctx->fresh_count = 0;
}

static void
cow_fresh_add(struct apfs_cow_ctx *ctx, uint64_t start, uint64_t count)
{
	if (ctx->fresh == NULL || count == 0) {
		return;
	}
	/* Merge with most recent entry if contiguous to keep the ring compact. */
	if (ctx->fresh_count > 0) {
		uint32_t last = (ctx->fresh_head + APFS_COW_FRESH_MAX - 1u) % APFS_COW_FRESH_MAX;
		if (ctx->fresh[last].count > 0 &&
		    ctx->fresh[last].start + ctx->fresh[last].count == start) {
			ctx->fresh[last].count += count;
			return;
		}
	}
	ctx->fresh[ctx->fresh_head].start = start;
	ctx->fresh[ctx->fresh_head].count = count;
	ctx->fresh_head = (ctx->fresh_head + 1u) % APFS_COW_FRESH_MAX;
	if (ctx->fresh_count < APFS_COW_FRESH_MAX) {
		ctx->fresh_count++;
	}
}

/* Remove [start, start+count) from fresh set (e.g., when cloned/shared). */
static void
cow_fresh_invalidate(struct apfs_cow_ctx *ctx, uint64_t start, uint64_t count)
{
	uint64_t end;

	if (ctx->fresh == NULL || ctx->fresh_count == 0 || count == 0) {
		return;
	}
	end = start + count;
	for (uint32_t k = 0; k < ctx->fresh_count; k++) {
		uint32_t idx = (ctx->fresh_head + APFS_COW_FRESH_MAX - 1u - k) % APFS_COW_FRESH_MAX;
		struct apfs_cow_range *r = &ctx->fresh[idx];
		uint64_t rend;

		if (r->count == 0) {
			continue;
		}
		rend = r->start + r->count;
		if (end <= r->start || start >= rend) {
			continue;
		}
		if (start <= r->start && end >= rend) {
			r->count = 0;
		} else if (start <= r->start) {
			r->start = end;
			r->count = rend - end;
		} else if (end >= rend) {
			r->count = start - r->start;
		} else {
			/* Split: keep left in place, add right as a new entry (FIFO drop if full). */
			uint64_t right_start = end;
			uint64_t right_count = rend - end;
			r->count = start - r->start;
			cow_fresh_add(ctx, right_start, right_count);
		}
	}
}

/* True iff every block in [start, start+count) is in the current txn's fresh ring. */
static bool
cow_fresh_contains(const struct apfs_cow_ctx *ctx, uint64_t start, uint64_t count)
{
	uint64_t cur, end;

	if (ctx->fresh == NULL || ctx->fresh_count == 0 || count == 0) {
		return false;
	}
	if (start > UINT64_MAX - count) {
		return false;
	}
	cur = start;
	end = start + count;
	while (cur < end) {
		bool found = false;
		for (uint32_t k = 0; k < ctx->fresh_count; k++) {
			uint32_t idx = (ctx->fresh_head + APFS_COW_FRESH_MAX - 1u - k) % APFS_COW_FRESH_MAX;
			const struct apfs_cow_range *r = &ctx->fresh[idx];

			if (r->count > 0 && cur >= r->start && cur - r->start < r->count) {
				cur = r->start + r->count;
				found = true;
				break;
			}
		}
		if (!found) {
			return false;
		}
	}
	return true;
}

/* ---- Volume accounting guard (mirrors apfs_fsw.c op_begin/op_end) ---- */

struct cow_acct_guard {
	int64_t *prev;
	int64_t  delta;
};

static inline void
cow_acct_begin(struct apfs_wvol *v, struct cow_acct_guard *g)
{
	g->prev = v->w->account;
	g->delta = 0;
	if (g->prev == NULL) {
		v->w->account = &g->delta;
	}
}

static inline void
cow_acct_end(struct apfs_wvol *v, struct cow_acct_guard *g)
{
	if (g->prev == NULL) {
		v->w->account = NULL;
		cow_vsb(v)->apfs_fs_alloc_count += (uint64_t)g->delta;
		g->delta = 0;
	}
}

/* ---- Minimal inode representation (matches apfs_fsw.c layout byte-for-byte) ---- */

struct cow_xfield {
	uint8_t        type;
	uint8_t        flags;
	uint16_t       size;
	const uint8_t *data;
};

struct cow_ino {
	uint64_t              id;
	uint8_t              *val;
	uint32_t              len;
	struct cow_xfield     other[APFS_COW_XF_MAX];
	int                   nother;
	bool                  has_ds;
	struct apfs_j_dstream ds;
	uint64_t              sparse;
	uint32_t              docid;
	bool                  has_rdev;
	uint32_t              rdev;
	bool                  has_name;
	char                  name[256];
};

static inline struct apfs_j_inode_val *
cow_iv(struct cow_ino *i)
{
	return (struct apfs_j_inode_val *)(void *)i->val;
}

static void
cow_ino_free(struct apfs_wvol *v, struct cow_ino *i)
{
	if (i->val != NULL) {
		apfs_free(i->val, v->w->bs);
		i->val = NULL;
	}
}

static int
cow_ino_parse(struct cow_ino *i)
{
	const uint32_t fixed = (uint32_t)sizeof(struct apfs_j_inode_val);
	uint16_t num, used;
	uint32_t data;

	i->nother = 0;
	i->has_ds = false;
	i->has_rdev = false;
	i->has_name = false;
	i->sparse = 0;
	i->docid = 0;
	memset(&i->ds, 0, sizeof(i->ds));
	if (i->len < fixed) {
		return EIO;
	}
	if (i->len == fixed) {
		return 0;
	}
	if (i->len < fixed + 4u) {
		return EIO;
	}
	memcpy(&num, i->val + fixed, 2);
	memcpy(&used, i->val + fixed + 2, 2);
	data = fixed + 4u + 4u * num;
	if (num > APFS_COW_XF_MAX || data + used > i->len) {
		return EIO;
	}
	for (uint16_t k = 0; k < num; k++) {
		const uint8_t *h = i->val + fixed + 4u + 4u * k;
		struct cow_xfield x;

		x.type = h[0];
		x.flags = h[1];
		memcpy(&x.size, h + 2, 2);
		x.data = i->val + data;
		if (data + x.size > i->len) {
			return EIO;
		}
		data += (x.size + 7u) & ~7u;
		switch (x.type) {
		case APFS_INO_EXT_TYPE_DSTREAM:
			if (x.size < sizeof(i->ds)) {
				return EIO;
			}
			memcpy(&i->ds, x.data, sizeof(i->ds));
			i->has_ds = true;
			break;
		case APFS_INO_EXT_TYPE_SPARSE_BYTES:
			if (x.size >= 8u) {
				memcpy(&i->sparse, x.data, 8);
			}
			break;
		case APFS_INO_EXT_TYPE_DOCUMENT_ID:
			if (x.size >= 4u) {
				memcpy(&i->docid, x.data, 4);
			}
			break;
		case APFS_INO_EXT_TYPE_RDEV:
			if (x.size >= 4u) {
				memcpy(&i->rdev, x.data, 4);
				i->has_rdev = true;
			}
			break;
		case APFS_INO_EXT_TYPE_NAME:
			if (x.size == 0 || x.size > sizeof(i->name) || x.data[x.size - 1] != 0) {
				return EIO;
			}
			memcpy(i->name, x.data, x.size);
			i->has_name = true;
			break;
		default:
			i->other[i->nother++] = x;
			break;
		}
	}
	return 0;
}

static int
cow_ino_load(struct apfs_wvol *v, uint64_t id, struct cow_ino *i)
{
	uint64_t key = cow_jkey(id, APFS_TYPE_INODE);
	int err;

	memset(i, 0, sizeof(*i));
	i->id = id;
	i->val = apfs_alloc(v->w->bs);
	if (i->val == NULL) {
		return ENOMEM;
	}
	err = apfs_bt_get(&v->fs, &key, 8, i->val, v->w->bs, &i->len);
	if (err != 0 || i->len > v->w->bs || (err = cow_ino_parse(i)) != 0) {
		cow_ino_free(v, i);
		return err == 0 ? EIO : err;
	}
	return 0;
}

static void
cow_xf_add(struct cow_xfield *xs, int *n, uint8_t type, uint8_t flags, const void *data, uint16_t size)
{
	xs[*n].type = type;
	xs[*n].flags = flags;
	xs[*n].size = size;
	xs[*n].data = (const uint8_t *)data;
	(*n)++;
}

static int
cow_ino_store(struct apfs_wvol *v, struct cow_ino *i)
{
	const uint32_t fixed = (uint32_t)sizeof(struct apfs_j_inode_val);
	const uint32_t bs = v->w->bs;
	struct cow_xfield xs[APFS_COW_XF_MAX + 8];
	uint8_t *out;
	uint64_t key = cow_jkey(i->id, APFS_TYPE_INODE);
	uint32_t at, used = 0;
	uint16_t u16;
	int n = 0, err;

	for (int k = 0; k < i->nother; k++) {
		xs[n++] = i->other[k];
	}
	if (i->docid != 0) {
		cow_xf_add(xs, &n, APFS_INO_EXT_TYPE_DOCUMENT_ID, APFS_XF_DO_NOT_COPY, &i->docid, 4);
	}
	if (i->has_name) {
		cow_xf_add(xs, &n, APFS_INO_EXT_TYPE_NAME, APFS_XF_DO_NOT_COPY, i->name, (uint16_t)(strlen(i->name) + 1));
	}
	if (i->has_ds) {
		cow_xf_add(xs, &n, APFS_INO_EXT_TYPE_DSTREAM, APFS_XF_SYSTEM_FIELD, &i->ds, (uint16_t)sizeof(i->ds));
	}
	if (i->sparse != 0) {
		cow_xf_add(xs, &n, APFS_INO_EXT_TYPE_SPARSE_BYTES, APFS_XF_SYSTEM_FIELD | APFS_XF_CHILDREN_INHERIT,
		    &i->sparse, 8);
		cow_iv(i)->internal_flags |= APFS_INODE_IS_SPARSE;
	} else {
		cow_iv(i)->internal_flags &= ~(uint64_t)APFS_INODE_IS_SPARSE;
	}
	if (i->has_rdev) {
		cow_xf_add(xs, &n, APFS_INO_EXT_TYPE_RDEV, 0, &i->rdev, 4);
	}
	/* Insertion sort by x_type (required by fsck_apfs). */
	for (int a = 1; a < n; a++) {
		for (int b = a; b > 0 && xs[b - 1].type > xs[b].type; b--) {
			struct cow_xfield t = xs[b];
			xs[b] = xs[b - 1];
			xs[b - 1] = t;
		}
	}
	for (int k = 0; k < n; k++) {
		used += (xs[k].size + 7u) & ~7u;
	}
	if (fixed + (n ? 4u + 4u * (uint32_t)n + used : 0u) > bs) {
		return EIO;
	}
	out = apfs_alloc(bs);
	if (out == NULL) {
		return ENOMEM;
	}
	memset(out, 0, bs);
	memcpy(out, i->val, fixed);
	at = fixed;
	if (n != 0) {
		u16 = (uint16_t)n;
		memcpy(out + fixed, &u16, 2);
		u16 = (uint16_t)used;
		memcpy(out + fixed + 2, &u16, 2);
		at = fixed + 4u + 4u * (uint32_t)n;
		for (int k = 0; k < n; k++) {
			uint8_t *h = out + fixed + 4u + 4u * (uint32_t)k;
			h[0] = xs[k].type;
			h[1] = xs[k].flags;
			memcpy(h + 2, &xs[k].size, 2);
			memcpy(out + at, xs[k].data, xs[k].size);
			at += (xs[k].size + 7u) & ~7u;
		}
	}
	err = apfs_bt_put(&v->fs, &key, 8, out, at);
	if (err == 0) {
		memcpy(i->val, out, at);
		memset(i->val + at, 0, bs - at);
		i->len = at;
		err = cow_ino_parse(i);
	}
	apfs_free(out, bs);
	return err;
}

static void
cow_ino_touch(struct apfs_wvol *v, struct cow_ino *i, bool modified)
{
	cow_iv(i)->change_time = v->now;
	if (modified) {
		cow_iv(i)->mod_time = v->now;
		if (++cow_iv(i)->write_generation_counter == 0) {
			cow_iv(i)->write_generation_counter = 1;
		}
	}
}

/* ---- File-extent helpers ---- */

struct cow_ext {
	uint64_t logical;   /* bytes */
	uint64_t length;    /* bytes */
	uint64_t phys;      /* block address; 0 = hole */
	uint64_t flags;     /* high 8 bits of len_and_flags */
	uint64_t crypto_id;
};

struct cow_exts {
	struct cow_ext *e;
	uint32_t        n;
	uint32_t        room;
	uint64_t        stream;
};

static int
cow_exts_cb(void *ctx, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct cow_exts *xs = ctx;
	uint64_t hdr, logical, lf, phys, crypto;

	if (klen < 16 || vlen < 24) {
		return EIO;
	}
	memcpy(&hdr, key, 8);
	if ((hdr & APFS_OBJ_ID_MASK) != xs->stream ||
	    (uint8_t)(hdr >> APFS_OBJ_TYPE_SHIFT) != APFS_TYPE_FILE_EXTENT) {
		return -1;
	}
	memcpy(&logical, key + 8, 8);
	memcpy(&lf, val, 8);
	memcpy(&phys, val + 8, 8);
	memcpy(&crypto, val + 16, 8);
	if (xs->n == xs->room) {
		uint32_t room = xs->room ? xs->room * 2u : 16u;
		struct cow_ext *ne = apfs_alloc(room * sizeof(*ne));

		if (ne == NULL) {
			return ENOMEM;
		}
		if (xs->e != NULL) {
			memcpy(ne, xs->e, xs->n * sizeof(*ne));
			apfs_free(xs->e, xs->room * sizeof(*xs->e));
		}
		xs->e = ne;
		xs->room = room;
	}
	xs->e[xs->n].logical = logical;
	xs->e[xs->n].length = lf & APFS_J_FILE_EXTENT_LEN_MASK;
	xs->e[xs->n].flags = lf & APFS_J_FILE_EXTENT_FLAG_MASK;
	xs->e[xs->n].phys = phys;
	xs->e[xs->n].crypto_id = crypto;
	xs->n++;
	return 0;
}

static void
cow_exts_free(struct cow_exts *xs)
{
	if (xs->e != NULL) {
		apfs_free(xs->e, xs->room * sizeof(*xs->e));
		xs->e = NULL;
	}
	xs->n = 0;
	xs->room = 0;
}

static int
cow_exts_read(struct apfs_wvol *v, uint64_t stream, struct cow_exts *xs)
{
	uint8_t lo[16];
	uint64_t h = cow_jkey(stream, APFS_TYPE_FILE_EXTENT);
	uint64_t z = 0;
	uint64_t hi = cow_jkey(stream, APFS_TYPE_FILE_EXTENT + 1);
	int err;

	memset(xs, 0, sizeof(*xs));
	xs->stream = stream;
	memcpy(lo, &h, 8);
	memcpy(lo + 8, &z, 8);
	err = apfs_bt_walk(&v->fs, lo, 16, &hi, 8, cow_exts_cb, xs);
	if (err != 0 && err != -1) {
		cow_exts_free(xs);
		return err;
	}
	return 0;
}

static int
cow_ext_at(struct apfs_wvol *v, uint64_t stream, uint64_t at, struct cow_ext *e)
{
	uint8_t key[16], kout[16], val[24];
	uint64_t h = cow_jkey(stream, APFS_TYPE_FILE_EXTENT), hdr, lf;
	uint32_t kl, vl;
	int err;

	memcpy(key, &h, 8);
	memcpy(key + 8, &at, 8);
	err = apfs_bt_floor(&v->fs, key, 16, kout, sizeof(kout), &kl, val, sizeof(val), &vl);
	if (err != 0) {
		return err;
	}
	memcpy(&hdr, kout, 8);
	if (hdr != h || kl < 16 || vl < 24) {
		return ENOENT;
	}
	memcpy(&e->logical, kout + 8, 8);
	memcpy(&lf, val, 8);
	memcpy(&e->phys, val + 8, 8);
	memcpy(&e->crypto_id, val + 16, 8);
	e->length = lf & APFS_J_FILE_EXTENT_LEN_MASK;
	e->flags = lf & APFS_J_FILE_EXTENT_FLAG_MASK;
	return (at >= e->logical && at - e->logical < e->length) ? 0 : ENOENT;
}

static int
cow_ext_put(struct apfs_wvol *v, uint64_t stream, uint64_t logical, uint64_t length, uint64_t phys, uint64_t crypto_id)
{
	uint8_t key[16];
	uint64_t h = cow_jkey(stream, APFS_TYPE_FILE_EXTENT);
	struct apfs_j_file_extent_val fe;

	if (length == 0) {
		return 0;
	}
	fe.len_and_flags = length & APFS_J_FILE_EXTENT_LEN_MASK;
	fe.phys_block_num = phys;
	fe.crypto_id = crypto_id;
	memcpy(key, &h, 8);
	memcpy(key + 8, &logical, 8);
	return apfs_bt_put(&v->fs, key, 16, &fe, (uint32_t)sizeof(fe));
}

static int
cow_ext_del(struct apfs_wvol *v, uint64_t stream, uint64_t logical)
{
	uint8_t key[16];
	uint64_t h = cow_jkey(stream, APFS_TYPE_FILE_EXTENT);

	memcpy(key, &h, 8);
	memcpy(key + 8, &logical, 8);
	return apfs_bt_del(&v->fs, key, 16);
}

static int
cow_dsid_put(struct apfs_wvol *v, uint64_t stream, bool on)
{
	uint64_t k = cow_jkey(stream, APFS_TYPE_DSTREAM_ID);
	struct apfs_j_dstream_id_val dv;

	dv.refcnt = 1;
	return on ? apfs_bt_put(&v->fs, &k, 8, &dv, (uint32_t)sizeof(dv)) : apfs_bt_del(&v->fs, &k, 8);
}

/* ---- Physical extent reference tree (extref) helpers ---- */

struct cow_pext {
	uint64_t start;
	uint64_t len;      /* blocks */
	uint64_t kind;     /* top 4 bits shifted down */
	uint64_t owner;
	int32_t  refcnt;
};

static int
cow_extref_put_raw(struct apfs_wvol *v, const struct cow_pext *pe)
{
	uint64_t key = cow_jkey(pe->start, APFS_TYPE_EXTENT);
	struct apfs_j_phys_ext_val val;

	if (pe->len == 0 || pe->refcnt <= 0) {
		return EINVAL;
	}
	memset(&val, 0, sizeof(val));
	val.len_and_kind = (pe->len & APFS_PEXT_LEN_MASK) | ((pe->kind & 0xfULL) << APFS_PEXT_KIND_SHIFT);
	val.owning_obj_id = pe->owner;
	val.refcnt = pe->refcnt;
	return apfs_bt_put(&v->extref, &key, 8, &val, (uint32_t)sizeof(val));
}

static int
cow_extref_del_raw(struct apfs_wvol *v, uint64_t start)
{
	uint64_t key = cow_jkey(start, APFS_TYPE_EXTENT);

	return apfs_bt_del(&v->extref, &key, 8);
}

static int
cow_extref_floor(struct apfs_wvol *v, uint64_t pblk, struct cow_pext *pe)
{
	uint64_t key = cow_jkey(pblk, APFS_TYPE_EXTENT);
	uint64_t kout = 0;
	struct apfs_j_phys_ext_val val;
	uint32_t kl = 0, vl = 0;
	int err;

	memset(&val, 0, sizeof(val));
	err = apfs_bt_floor(&v->extref, &key, 8, &kout, sizeof(kout), &kl, &val, sizeof(val), &vl);
	if (err != 0) {
		return err;
	}
	if (kl < 8 || vl < sizeof(val) || (uint8_t)(kout >> APFS_OBJ_TYPE_SHIFT) != APFS_TYPE_EXTENT) {
		return ENOENT;
	}
	pe->start = kout & APFS_OBJ_ID_MASK;
	pe->len = val.len_and_kind & APFS_PEXT_LEN_MASK;
	pe->kind = (val.len_and_kind & APFS_PEXT_KIND_MASK) >> APFS_PEXT_KIND_SHIFT;
	pe->owner = val.owning_obj_id;
	pe->refcnt = val.refcnt;
	if (pe->len == 0 || pe->start > pblk || pblk - pe->start >= pe->len) {
		return ENOENT;
	}
	if (pe->refcnt <= 0) {
		return EIO;
	}
	return 0;
}

static int
cow_extref_add_new(struct apfs_wvol *v, uint64_t start, uint64_t blocks, uint64_t owner)
{
	struct cow_pext pe;

	pe.start = start;
	pe.len = blocks;
	pe.kind = APFS_COW_KIND_NEW;
	pe.owner = owner;
	pe.refcnt = 1;
	return cow_extref_put_raw(v, &pe);
}

/* Check that every physical block in [start, start+blocks) has extref refcnt == 1. */
static bool
cow_extref_all_refcnt_one(struct apfs_wvol *v, uint64_t start, uint64_t blocks)
{
	uint64_t cur = start;
	uint64_t end = start + blocks;

	while (cur < end) {
		struct cow_pext pe;

		if (cow_extref_floor(v, cur, &pe) != 0 || pe.refcnt != 1) {
			return false;
		}
		cur = pe.start + pe.len;
	}
	return true;
}

/* Pre-validate that every block in [start, start+blocks) has extref and can absorb +1. */
static int
cow_extref_can_share(struct apfs_wvol *v, uint64_t start, uint64_t blocks)
{
	uint64_t cur = start;
	uint64_t end;

	if (blocks == 0 || start > UINT64_MAX - blocks) {
		return EINVAL;
	}
	end = start + blocks;
	while (cur < end) {
		struct cow_pext pe;
		int err = cow_extref_floor(v, cur, &pe);

		if (err != 0) {
			return err == ENOENT ? EIO : err;
		}
		if (pe.refcnt >= APFS_COW_REFCNT_MAX) {
			return EOVERFLOW;
		}
		cur = pe.start + pe.len;
	}
	return 0;
}

/*
 * Apply delta (+1 or -1) to the physical extent reference count across [pblk, pblk+blocks).
 * Splits partially-covered extref entries cleanly at exact block boundaries.
 * When delta == -1 and a sub-range's refcnt hits 0, its extref record is deleted and
 * apfs_w_free() queues the physical blocks into the transaction's free queue (deferred
 * until AFTER transaction commit succeeds).
 */
static int
cow_extref_delta(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t pblk, uint64_t blocks,
    int delta, uint64_t *freed_blocks_out)
{
	uint64_t cur = pblk;
	uint64_t end;
	uint64_t freed = 0;

	if (delta != 1 && delta != -1) {
		return EINVAL;
	}
	if (blocks == 0 || pblk == 0 || pblk > v->w->block_count || blocks > v->w->block_count - pblk) {
		return EINVAL;
	}
	end = pblk + blocks;
	while (cur < end) {
		struct cow_pext pe;
		uint64_t pe_end, sub_start, sub_end, sub_len;
		int32_t new_ref;
		int err;

		if ((err = cow_extref_floor(v, cur, &pe)) != 0) {
			return err == ENOENT ? EIO : err;
		}
		pe_end = pe.start + pe.len;
		sub_start = cur;
		sub_end = cow_min64(end, pe_end);
		sub_len = sub_end - sub_start;
		if (delta > 0 && pe.refcnt >= APFS_COW_REFCNT_MAX) {
			return EOVERFLOW;
		}
		new_ref = pe.refcnt + delta;
		if (new_ref < 0) {
			return EIO;
		}

		/* Exact match: update in place (or delete + defer-free if refcnt hit 0). */
		if (sub_start == pe.start && sub_end == pe_end) {
			if (new_ref == 0) {
				if ((err = cow_extref_del_raw(v, pe.start)) != 0) {
					return err;
				}
				if ((err = apfs_w_free(v->w, pe.start, pe.len)) != 0) {
					return err;
				}
				if (ctx != NULL) {
					cow_fresh_invalidate(ctx, pe.start, pe.len);
					ctx->cow_defer_free += pe.len;
				}
				freed += pe.len;
			} else {
				pe.refcnt = new_ref;
				if ((err = cow_extref_put_raw(v, &pe)) != 0) {
					return err;
				}
			}
		} else {
			/* Partial overlap: split extref into [left][middle][right]. */
			uint64_t left_len = sub_start - pe.start;
			uint64_t right_len = pe_end - sub_end;
			struct cow_pext left = pe, mid = pe, right = pe;

			if ((err = cow_extref_del_raw(v, pe.start)) != 0) {
				return err;
			}
			if (ctx != NULL) {
				ctx->extref_splits++;
			}
			if (left_len > 0) {
				left.start = pe.start;
				left.len = left_len;
				if ((err = cow_extref_put_raw(v, &left)) != 0) {
					return err;
				}
			}
			if (new_ref == 0) {
				if ((err = apfs_w_free(v->w, sub_start, sub_len)) != 0) {
					return err;
				}
				if (ctx != NULL) {
					cow_fresh_invalidate(ctx, sub_start, sub_len);
					ctx->cow_defer_free += sub_len;
				}
				freed += sub_len;
			} else {
				mid.start = sub_start;
				mid.len = sub_len;
				mid.refcnt = new_ref;
				if ((err = cow_extref_put_raw(v, &mid)) != 0) {
					return err;
				}
			}
			if (right_len > 0) {
				right.start = sub_end;
				right.len = right_len;
				if ((err = cow_extref_put_raw(v, &right)) != 0) {
					return err;
				}
			}
		}
		cur = sub_end;
	}
	if (freed_blocks_out != NULL) {
		*freed_blocks_out += freed;
	}
	return 0;
}

/* ---- Stream operations (CoW-safe & refcnt-safe) ---- */

static int
cow_stream_extend(struct apfs_wvol *v, struct cow_ino *i, uint64_t end_blocks)
{
	uint32_t bs = v->w->bs;
	uint64_t stream = cow_iv(i)->private_id;
	uint64_t have = i->has_ds ? (i->ds.alloced_size / bs) : 0;
	struct cow_ext last;
	int err;

	if (end_blocks <= have) {
		return 0;
	}
	if (have != 0 && cow_ext_at(v, stream, have * bs - 1u, &last) == 0 && last.phys == 0) {
		err = cow_ext_put(v, stream, last.logical, last.length + (end_blocks - have) * bs, 0, 0);
	} else {
		if (have == 0 && (err = cow_dsid_put(v, stream, true)) != 0) {
			return err;
		}
		err = cow_ext_put(v, stream, have * bs, (end_blocks - have) * bs, 0, 0);
	}
	if (err == 0) {
		i->sparse += (end_blocks - have) * bs;
		i->ds.alloced_size = end_blocks * bs;
		i->has_ds = true;
	}
	return err;
}

static int
cow_stream_shrink(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, struct cow_ino *i, uint64_t keep_blocks)
{
	uint32_t bs = v->w->bs;
	uint64_t stream = cow_iv(i)->private_id;
	struct cow_exts ex;
	int err;

	if (!i->has_ds || keep_blocks * bs >= i->ds.alloced_size) {
		return 0;
	}
	if ((err = cow_exts_read(v, stream, &ex)) != 0) {
		return err;
	}
	for (uint32_t k = 0; k < ex.n && err == 0; k++) {
		struct cow_ext *e = &ex.e[k];
		uint64_t first = e->logical / bs;
		uint64_t blocks = e->length / bs;

		if (first + blocks <= keep_blocks) {
			continue;
		}
		if (first >= keep_blocks) {
			err = cow_ext_del(v, stream, e->logical);
			if (err == 0 && e->phys != 0) {
				err = cow_extref_delta(v, ctx, e->phys, blocks, -1, NULL);
			} else if (err == 0 && e->phys == 0) {
				i->sparse = i->sparse >= e->length ? i->sparse - e->length : 0;
			}
		} else {
			uint64_t kb = keep_blocks - first;
			uint64_t drop = blocks - kb;

			err = cow_ext_put(v, stream, e->logical, kb * bs, e->phys, e->crypto_id);
			if (err == 0 && e->phys != 0) {
				err = cow_extref_delta(v, ctx, e->phys + kb, drop, -1, NULL);
			} else if (err == 0 && e->phys == 0) {
				uint64_t db = drop * bs;
				i->sparse = i->sparse >= db ? i->sparse - db : 0;
			}
		}
	}
	cow_exts_free(&ex);
	if (err == 0) {
		i->ds.alloced_size = keep_blocks * bs;
		if (keep_blocks == 0) {
			i->sparse = 0;
			err = cow_dsid_put(v, stream, false);
		}
	}
	return err;
}

/* Copy blocks [old_p, old_p+n) to [new_p, new_p+n) using a heap bounce buffer (no stack arrays). */
static int
cow_copy_phys_blocks(struct apfs_wvol *v, uint64_t old_p, uint64_t new_p, uint64_t n)
{
	uint32_t bs = v->w->bs;
	uint8_t *blk;
	int err = 0;

	if (old_p >= v->w->block_count || n > v->w->block_count - old_p ||
	    new_p >= v->w->block_count || n > v->w->block_count - new_p) {
		return EIO;
	}
	blk = apfs_alloc(bs);
	if (blk == NULL) {
		return ENOMEM;
	}
	for (uint64_t k = 0; k < n && err == 0; k++) {
		err = v->w->dev.read(v->w->dev.ctx, (old_p + k) * bs, blk, bs);
		if (err == 0) {
			err = v->w->dev.write(v->w->dev.ctx, (new_p + k) * bs, blk, bs);
		}
	}
	apfs_free(blk, bs);
	return err;
}

/*
 * Allocate-on-Write mapping for [lblk, lblk + want) of regular file ID.
 *
 * If the extent is a hole: allocates fresh block(s), updates extent + extref(refcnt=1).
 * If the extent is committed or shared (refcnt > 1) or always_cow is set:
 *   - allocates fresh block(s) via apfs_w_alloc_run()
 *   - if copy_existing is true (e.g. partial-block write), copies old data to new blocks FIRST
 *   - replaces/splits FILE_EXTENT to point to new blocks
 *   - adds extref(new_p, n, refcnt=1)
 *   - decrements old extref refcnt (deferred post-commit free ONLY when refcnt drops to 0)
 * If the extent is fresh in the current uncommitted txn AND extref refcnt == 1 (and !always_cow):
 *   - reuses the fresh block safely without inflating the free queue.
 */
static int
apfs_cow_map_write_ex(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t id,
    uint64_t lblk, uint64_t want, bool copy_existing, bool track_push, bool *did_remap_out,
    uint64_t *pblk_out, uint64_t *run_out)
{
	struct cow_acct_guard guard;
	struct cow_ino ino;
	struct cow_ext e;
	uint32_t bs = v->w->bs;
	uint64_t stream, hs, he, n, p = 0;
	int err;

	if (did_remap_out != NULL) {
		*did_remap_out = false;
	}
	if (want == 0) {
		want = 1;
	}
	if (lblk > UINT64_MAX / bs || want > (UINT64_MAX / bs) - lblk) {
		return EINVAL;
	}
	cow_acct_begin(v, &guard);
	if ((err = cow_ino_load(v, id, &ino)) != 0) {
		cow_acct_end(v, &guard);
		return err;
	}
	if (APFS_COW_S_TYPE(cow_iv(&ino)->mode) != APFS_COW_S_REG) {
		err = APFS_COW_S_TYPE(cow_iv(&ino)->mode) == APFS_COW_S_DIR ? EISDIR : EINVAL;
		goto out;
	}
	stream = cow_iv(&ino)->private_id;
	if ((err = cow_stream_extend(v, &ino, lblk + want)) != 0) {
		goto out;
	}
	if ((err = cow_ext_at(v, stream, lblk * bs, &e)) != 0) {
		err = (err == ENOENT) ? EIO : err;
		goto out;
	}
	if (e.crypto_id != 0) {
		err = ENOTSUP;
		goto out;
	}
	hs = e.logical / bs;
	he = (e.logical + e.length) / bs;
	n = cow_min64(want, he - lblk);

	if (e.phys == 0) {
		/* Hole fill: allocate fresh blocks, insert extent + extref(refcnt=1). */
		while ((err = apfs_w_alloc_run(v->w, n, &p)) == ENOSPC && n > 1) {
			n = (n + 1) / 2;
		}
		if (err != 0) {
			goto out;
		}
		if (p == 0 || p >= v->w->block_count || n > v->w->block_count - p) {
			(void)apfs_w_free(v->w, p, n);
			err = EIO;
			goto out;
		}
		if ((err = cow_ext_del(v, stream, e.logical)) != 0 ||
		    (lblk > hs && (err = cow_ext_put(v, stream, hs * bs, (lblk - hs) * bs, 0, 0)) != 0) ||
		    (err = cow_ext_put(v, stream, lblk * bs, n * bs, p, 0)) != 0 ||
		    (err = cow_extref_add_new(v, p, n, stream)) != 0 ||
		    (lblk + n < he && (err = cow_ext_put(v, stream, (lblk + n) * bs, (he - lblk - n) * bs, 0, 0)) != 0)) {
			goto out;
		}
		ino.sparse = ino.sparse >= n * bs ? ino.sparse - n * bs : 0;
		ino.has_ds = true;
		cow_fresh_add(ctx, p, n);
		if (track_push) {
			ctx->cow_remaps_since_push++;
		}
		if (did_remap_out != NULL) {
			*did_remap_out = true;
		}
		err = cow_ino_store(v, &ino);
		if (err == 0) {
			*pblk_out = p;
			*run_out = n;
		}
		goto out;
	}

	/* Existing allocated extent: check if fresh+unshared in this uncommitted txn. */
	uint64_t old_p = e.phys + (lblk - hs);

	if (old_p >= v->w->block_count || n > v->w->block_count - old_p) {
		err = EIO;
		goto out;
	}
	if (!ctx->always_cow && cow_fresh_contains(ctx, old_p, n) && cow_extref_all_refcnt_one(v, old_p, n)) {
		ctx->cow_reused += n;
		*pblk_out = old_p;
		*run_out = n;
		goto out;
	}

	/* True Allocate-on-Write: allocate fresh blocks BEFORE updating extent metadata. */
	while ((err = apfs_w_alloc_run(v->w, n, &p)) == ENOSPC && n > 1) {
		n = (n + 1) / 2;
	}
	if (err != 0) {
		goto out;
	}
	if (p == 0 || p >= v->w->block_count || n > v->w->block_count - p) {
		(void)apfs_w_free(v->w, p, n);
		err = EIO;
		goto out;
	}
	if (copy_existing) {
		if ((err = cow_copy_phys_blocks(v, old_p, p, n)) != 0) {
			(void)apfs_w_free(v->w, p, n);
			goto out;
		}
	}

	/* Replace/split FILE_EXTENT to point at new_p, register new extref, decrement old extref. */
	if ((err = cow_ext_del(v, stream, e.logical)) != 0 ||
	    (lblk > hs && (err = cow_ext_put(v, stream, hs * bs, (lblk - hs) * bs, e.phys, e.crypto_id)) != 0) ||
	    (err = cow_ext_put(v, stream, lblk * bs, n * bs, p, 0)) != 0 ||
	    (err = cow_extref_add_new(v, p, n, stream)) != 0 ||
	    (lblk + n < he && (err = cow_ext_put(v, stream, (lblk + n) * bs, (he - lblk - n) * bs,
	        e.phys + (lblk + n - hs), e.crypto_id)) != 0) ||
	    (err = cow_extref_delta(v, ctx, old_p, n, -1, NULL)) != 0) {
		goto out;
	}
	cow_fresh_add(ctx, p, n);
	ctx->cow_ops++;
	ctx->cow_blocks += n;
	if (track_push) {
		ctx->cow_remaps_since_push++;
	}
	if (did_remap_out != NULL) {
		*did_remap_out = true;
	}
	*pblk_out = p;
	*run_out = n;

out:
	cow_ino_free(v, &ino);
	cow_acct_end(v, &guard);
	return err;
}

static inline int
apfs_cow_map_write(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t id,
    uint64_t lblk, uint64_t want, bool copy_existing, uint64_t *pblk_out, uint64_t *run_out)
{
	return apfs_cow_map_write_ex(v, ctx, id, lblk, want, copy_existing, true, NULL, pblk_out, run_out);
}

#ifdef APFS_COW_ENABLE_DIRECT_WRITE
/*
 * Direct strict-ordering Allocate-on-Write file write (used by host fsck_apfs -n harness
 * and available for direct metadata/data writes):
 *   1. Allocates fresh physical block(s) for each overwritten/hole segment.
 *   2. Copies partial head/tail bytes from old block (or zeroes for holes), overlays buf.
 *   3. Writes ALL new data blocks to device BEFORE updating any FILE_EXTENT or extref.
 *   4. Updates FILE_EXTENT + new extref(refcnt=1) + decrements old extref (deferred free).
 *   5. Updates inode size, total_bytes_written, mtime/ctime/gencount.
 */
static int
apfs_cow_write(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t id,
    uint64_t off, const void *buf, uint64_t len)
{
	struct cow_acct_guard guard;
	struct cow_ino ino;
	uint32_t bs = v->w->bs;
	uint64_t stream, cur_off, rem, end_off;
	const uint8_t *src = (const uint8_t *)buf;
	uint8_t *blk = NULL;
	int err = 0;

	if (len == 0) {
		return 0;
	}
	if (off > UINT64_MAX - len) {
		return EINVAL;
	}
	end_off = off + len;
	cow_acct_begin(v, &guard);
	if ((err = cow_ino_load(v, id, &ino)) != 0) {
		cow_acct_end(v, &guard);
		return err;
	}
	if (APFS_COW_S_TYPE(cow_iv(&ino)->mode) != APFS_COW_S_REG) {
		err = APFS_COW_S_TYPE(cow_iv(&ino)->mode) == APFS_COW_S_DIR ? EISDIR : EINVAL;
		goto out;
	}
	blk = apfs_alloc(bs);
	if (blk == NULL) {
		err = ENOMEM;
		goto out;
	}
	stream = cow_iv(&ino)->private_id;
	if ((err = cow_stream_extend(v, &ino, (end_off + bs - 1u) / bs)) != 0) {
		goto out;
	}
	cur_off = off;
	rem = len;
	while (rem > 0) {
		uint64_t lblk = cur_off / bs;
		uint64_t in_blk = cur_off % bs;
		uint64_t want = (in_blk + rem + bs - 1u) / bs;
		struct cow_ext e;
		uint64_t hs, he, n, old_p, new_p = 0;

		if ((err = cow_ext_at(v, stream, lblk * bs, &e)) != 0) {
			err = (err == ENOENT) ? EIO : err;
			goto out;
		}
		if (e.crypto_id != 0) {
			err = ENOTSUP;
			goto out;
		}
		hs = e.logical / bs;
		he = (e.logical + e.length) / bs;
		n = cow_min64(want, he - lblk);
		old_p = e.phys == 0 ? 0 : (e.phys + (lblk - hs));

		/* Allocate fresh blocks BEFORE touching any on-disk block or extent record. */
		while ((err = apfs_w_alloc_run(v->w, n, &new_p)) == ENOSPC && n > 1) {
			n = (n + 1) / 2;
		}
		if (err != 0) {
			goto out;
		}
		if (new_p == 0 || new_p >= v->w->block_count || n > v->w->block_count - new_p) {
			(void)apfs_w_free(v->w, new_p, n);
			err = EIO;
			goto out;
		}

		/* Write ALL new data blocks to device FIRST (strict write-before-extent-update). */
		uint64_t seg_written = 0;
		for (uint64_t k = 0; k < n; k++) {
			uint64_t boff = (k == 0) ? in_blk : 0;
			uint64_t take = cow_min64(rem - seg_written, (uint64_t)bs - boff);

			if (take == bs && boff == 0) {
				err = v->w->dev.write(v->w->dev.ctx, (new_p + k) * bs, src + seg_written, bs);
			} else {
				if (old_p != 0) {
					err = v->w->dev.read(v->w->dev.ctx, (old_p + k) * bs, blk, bs);
				} else {
					memset(blk, 0, bs);
				}
				if (err == 0) {
					memcpy(blk + boff, src + seg_written, take);
					err = v->w->dev.write(v->w->dev.ctx, (new_p + k) * bs, blk, bs);
				}
			}
			if (err != 0) {
				(void)apfs_w_free(v->w, new_p, n);
				goto out;
			}
			seg_written += take;
		}

		/* Data is now on the fresh blocks: update FILE_EXTENT & extref inside the transaction. */
		if ((err = cow_ext_del(v, stream, e.logical)) != 0 ||
		    (lblk > hs && (err = cow_ext_put(v, stream, hs * bs, (lblk - hs) * bs, e.phys, e.crypto_id)) != 0) ||
		    (err = cow_ext_put(v, stream, lblk * bs, n * bs, new_p, 0)) != 0 ||
		    (err = cow_extref_add_new(v, new_p, n, stream)) != 0 ||
		    (lblk + n < he && (err = cow_ext_put(v, stream, (lblk + n) * bs, (he - lblk - n) * bs,
		        e.phys == 0 ? 0 : (e.phys + (lblk + n - hs)), e.crypto_id)) != 0)) {
			goto out;
		}
		if (old_p == 0) {
			ino.sparse = ino.sparse >= n * bs ? ino.sparse - n * bs : 0;
		} else if ((err = cow_extref_delta(v, ctx, old_p, n, -1, NULL)) != 0) {
			goto out;
		}
		cow_fresh_add(ctx, new_p, n);
		ctx->cow_ops++;
		ctx->cow_blocks += n;
		cur_off += seg_written;
		src += seg_written;
		rem -= seg_written;
	}
	if (end_off > ino.ds.size) {
		ino.ds.size = end_off;
	}
	ino.ds.total_bytes_written += len;
	ino.has_ds = true;
	cow_ino_touch(v, &ino, true);
	err = cow_ino_store(v, &ino);

out:
	if (blk != NULL) {
		apfs_free(blk, bs);
	}
	cow_ino_free(v, &ino);
	cow_acct_end(v, &guard);
	return err;
}
#endif /* APFS_COW_ENABLE_DIRECT_WRITE */

/*
 * Shared-extent clonefile(2) data sharing with extref reference-count tracking.
 *
 * Returns 0 on success (zero data blocks copied; physical extents shared with refcnt++).
 * Returns ENOTSUP before making ANY mutation if an unsupported edge case is encountered
 * (encrypted volume/extent, compressed file, snapshot present, non-block-aligned extent,
 * or extref refcnt near INT32_MAX) so caller can fall back cleanly to apfs_fs_copy_data().
 */
static int
apfs_cow_clone_data(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t src_id, uint64_t dst_id)
{
	struct apfs_superblock *vsb = cow_vsb(v);
	struct cow_acct_guard guard;
	struct cow_ino sino, dino;
	struct cow_exts ex;
	uint32_t bs = v->w->bs;
	uint64_t shared_blocks = 0;
	uint32_t xlen = 0;
	int err;

	if (!ctx->enabled) {
		ctx->clones_fallback++;
		return ENOTSUP;
	}
	/* Unsupported edge cases: encrypted, snapshots, sealed -> clean fallback before mutating. */
	if ((vsb->apfs_fs_flags & APFS_FS_UNENCRYPTED) == 0 ||
	    vsb->apfs_num_snapshots != 0 ||
	    (vsb->apfs_incompatible_features & APFS_INCOMPAT_SEALED_VOLUME) != 0) {
		ctx->clones_fallback++;
		return ENOTSUP;
	}
	if (apfs_fs_getxattr(v, src_id, APFS_DECMPFS_XATTR_NAME, NULL, 0, &xlen) == 0) {
		ctx->clones_fallback++;
		return ENOTSUP;
	}

	memset(&sino, 0, sizeof(sino));
	memset(&dino, 0, sizeof(dino));
	memset(&ex, 0, sizeof(ex));
	cow_acct_begin(v, &guard);

	if ((err = cow_ino_load(v, src_id, &sino)) != 0 || (err = cow_ino_load(v, dst_id, &dino)) != 0) {
		goto out;
	}
	if (APFS_COW_S_TYPE(cow_iv(&sino)->mode) != APFS_COW_S_REG ||
	    APFS_COW_S_TYPE(cow_iv(&dino)->mode) != APFS_COW_S_REG) {
		err = EINVAL;
		goto out;
	}
	if ((cow_iv(&sino)->bsd_flags & APFS_COW_UF_COMPRESSED) != 0 ||
	    (sino.has_ds && sino.ds.default_crypto_id != 0)) {
		ctx->clones_fallback++;
		err = ENOTSUP;
		goto out;
	}
	if (!sino.has_ds || (sino.ds.size == 0 && sino.ds.alloced_size == 0)) {
		/* Empty file: nothing to share. */
		err = 0;
		goto out;
	}
	if ((err = cow_exts_read(v, cow_iv(&sino)->private_id, &ex)) != 0) {
		goto out;
	}

	/* Pre-validate every extent BEFORE mutating either inode or extref tree. */
	for (uint32_t k = 0; k < ex.n; k++) {
		struct cow_ext *e = &ex.e[k];
		if ((e->logical % bs) != 0 || (e->length % bs) != 0 || e->crypto_id != 0) {
			ctx->clones_fallback++;
			err = ENOTSUP;
			goto out;
		}
		if (e->phys != 0) {
			uint64_t nblk = e->length / bs;
			if ((err = cow_extref_can_share(v, e->phys, nblk)) != 0) {
				if (err == EOVERFLOW) {
					ctx->clones_fallback++;
					err = ENOTSUP;
				}
				goto out;
			}
			shared_blocks += nblk;
		}
	}

	/* Perform zero-copy extent sharing + extref refcnt increments. */
	if (sino.ds.alloced_size > 0 && (err = cow_dsid_put(v, cow_iv(&dino)->private_id, true)) != 0) {
		goto out;
	}
	for (uint32_t k = 0; k < ex.n && err == 0; k++) {
		struct cow_ext *e = &ex.e[k];

		err = cow_ext_put(v, cow_iv(&dino)->private_id, e->logical, e->length, e->phys, 0);
		if (err == 0 && e->phys != 0) {
			err = cow_extref_delta(v, ctx, e->phys, e->length / bs, +1, NULL);
			if (err == 0) {
				cow_fresh_invalidate(ctx, e->phys, e->length / bs);
			}
		}
	}
	if (err != 0) {
		goto out;
	}

	/* Update both inodes with WAS_CLONED | WAS_EVER_CLONED and dst dstream metadata. */
	cow_iv(&sino)->internal_flags |= APFS_INODE_WAS_CLONED | APFS_INODE_WAS_EVER_CLONED;
	cow_iv(&dino)->internal_flags |= APFS_INODE_WAS_CLONED | APFS_INODE_WAS_EVER_CLONED;
	dino.has_ds = true;
	dino.ds.size = sino.ds.size;
	dino.ds.alloced_size = sino.ds.alloced_size;
	dino.ds.default_crypto_id = 0;
	dino.ds.total_bytes_written = 0;
	dino.ds.total_bytes_read = 0;
	dino.sparse = sino.sparse;
	if ((err = cow_ino_store(v, &sino)) == 0) {
		err = cow_ino_store(v, &dino);
	}
	if (err == 0) {
		ctx->clones_shared++;
		ctx->clones_blocks_shared += shared_blocks;
	}

out:
	cow_exts_free(&ex);
	cow_ino_free(v, &sino);
	cow_ino_free(v, &dino);
	cow_acct_end(v, &guard);
	return err;
}

/* ---- Refcnt-safe & CoW-safe truncate, remove, rename, purge ---- */

static int
apfs_cow_truncate(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t id, uint64_t new_size)
{
	struct cow_acct_guard guard;
	struct cow_ino ino;
	uint32_t bs = v->w->bs;
	int err;

	cow_acct_begin(v, &guard);
	if ((err = cow_ino_load(v, id, &ino)) != 0) {
		cow_acct_end(v, &guard);
		return err;
	}
	if (APFS_COW_S_TYPE(cow_iv(&ino)->mode) != APFS_COW_S_REG) {
		err = APFS_COW_S_TYPE(cow_iv(&ino)->mode) == APFS_COW_S_DIR ? EISDIR : EINVAL;
		goto out;
	}
	if (new_size > ino.ds.size) {
		err = cow_stream_extend(v, &ino, (new_size + bs - 1u) / bs);
	} else if (new_size < ino.ds.size) {
		uint64_t keep = (new_size + bs - 1u) / bs;

		err = cow_stream_shrink(v, ctx, &ino, keep);
		/* Zero tail of partial last block using CoW (never corrupt a shared or committed block). */
		if (err == 0 && (new_size % bs) != 0) {
			uint64_t stream = cow_iv(&ino)->private_id;
			struct cow_ext e;

			if (cow_ext_at(v, stream, new_size, &e) == 0 && e.phys != 0) {
				uint64_t lblk = new_size / bs;
				uint64_t hs = e.logical / bs;
				uint64_t he = (e.logical + e.length) / bs;
				uint64_t old_p = e.phys + (lblk - hs);
				uint64_t new_p = 0;
				uint8_t *blk = apfs_alloc(bs);

				if (blk == NULL) {
					err = ENOMEM;
				} else {
					err = apfs_w_alloc_run(v->w, 1, &new_p);
					if (err == 0) {
						err = v->w->dev.read(v->w->dev.ctx, old_p * bs, blk, bs);
						if (err == 0) {
							memset(blk + (new_size % bs), 0, bs - (new_size % bs));
							err = v->w->dev.write(v->w->dev.ctx, new_p * bs, blk, bs);
						}
						if (err == 0) {
							if ((err = cow_ext_del(v, stream, e.logical)) == 0 &&
							    (lblk > hs ? (err = cow_ext_put(v, stream, hs * bs, (lblk - hs) * bs, e.phys, e.crypto_id)) == 0 : true) &&
							    (err = cow_ext_put(v, stream, lblk * bs, bs, new_p, 0)) == 0 &&
							    (err = cow_extref_add_new(v, new_p, 1, stream)) == 0 &&
							    (lblk + 1 < he ? (err = cow_ext_put(v, stream, (lblk + 1) * bs, (he - lblk - 1) * bs,
							        e.phys + (lblk + 1 - hs), e.crypto_id)) == 0 : true)) {
								err = cow_extref_delta(v, ctx, old_p, 1, -1, NULL);
							}
							if (err == 0) {
								cow_fresh_add(ctx, new_p, 1);
								ctx->cow_ops++;
								ctx->cow_blocks++;
							}
						} else {
							(void)apfs_w_free(v->w, new_p, 1);
						}
					}
					apfs_free(blk, bs);
				}
			}
		}
	} else {
		goto out;
	}
	if (err == 0) {
		ino.ds.size = new_size;
		ino.has_ds = (ino.ds.size != 0 || ino.ds.alloced_size != 0);
		cow_ino_touch(v, &ino, true);
		err = cow_ino_store(v, &ino);
	}

out:
	cow_ino_free(v, &ino);
	cow_acct_end(v, &guard);
	return err;
}

/* Release a regular file's data stream safely (refcnt-aware) before apfs_fsw deletes the inode. */
static int
cow_release_dstream(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t id)
{
	struct cow_acct_guard guard;
	struct cow_ino ino;
	int err;

	cow_acct_begin(v, &guard);
	if ((err = cow_ino_load(v, id, &ino)) != 0) {
		cow_acct_end(v, &guard);
		return err;
	}
	if (APFS_COW_S_TYPE(cow_iv(&ino)->mode) == APFS_COW_S_REG && ino.has_ds) {
		err = cow_stream_shrink(v, ctx, &ino, 0);
		if (err == 0) {
			ino.ds.size = 0;
			ino.ds.alloced_size = 0;
			ino.sparse = 0;
			ino.has_ds = false;
			err = cow_ino_store(v, &ino);
		}
	}
	cow_ino_free(v, &ino);
	cow_acct_end(v, &guard);
	return err;
}

static int
apfs_cow_remove(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t parent, const char *name,
    size_t len, bool keep, bool *orphaned)
{
	uint64_t id = 0;
	uint8_t dtype = 0;
	struct apfs_fs_inode st;
	int err;

	if (!keep && apfs_fs_lookup(v, parent, name, len, &id, &dtype) == 0 &&
	    apfs_fs_stat(v, id, &st) == 0 &&
	    APFS_COW_S_TYPE(st.mode) == APFS_COW_S_REG && st.nlink <= 1) {
		if ((err = cow_release_dstream(v, ctx, id)) != 0) {
			return err;
		}
	}
	return apfs_fs_remove(v, parent, name, len, keep, orphaned);
}

static int
apfs_cow_purge(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t id)
{
	struct apfs_fs_inode st;
	int err;

	if (apfs_fs_stat(v, id, &st) == 0 && APFS_COW_S_TYPE(st.mode) == APFS_COW_S_REG && st.nlink == 0) {
		if ((err = cow_release_dstream(v, ctx, id)) != 0) {
			return err;
		}
	}
	return apfs_fs_purge(v, id);
}

static int
apfs_cow_rename(struct apfs_wvol *v, struct apfs_cow_ctx *ctx, uint64_t sparent, const char *sname, size_t slen,
    uint64_t dparent, const char *dname, size_t dlen, uint32_t flags, bool keep_target, uint64_t *orphaned)
{
	if (!(flags & APFS_RENAME_SWAP) && !keep_target) {
		uint64_t sid = 0, did = 0;
		uint8_t sdt = 0, ddt = 0;
		struct apfs_fs_inode sst, dst;

		if (apfs_fs_lookup(v, sparent, sname, slen, &sid, &sdt) == 0 &&
		    apfs_fs_lookup(v, dparent, dname, dlen, &did, &ddt) == 0 &&
		    sid != did &&
		    apfs_fs_stat(v, sid, &sst) == 0 &&
		    apfs_fs_stat(v, did, &dst) == 0 &&
		    APFS_COW_S_TYPE(sst.mode) != APFS_COW_S_DIR &&
		    APFS_COW_S_TYPE(dst.mode) == APFS_COW_S_REG &&
		    dst.nlink <= 1) {
			int err = cow_release_dstream(v, ctx, did);
			if (err != 0) {
				return err;
			}
		}
	}
	return apfs_fs_rename(v, sparent, sname, slen, dparent, dname, dlen, flags, keep_target, orphaned);
}

#endif /* _VENICE_APFS_COW_INC_ */
