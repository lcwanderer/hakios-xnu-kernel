// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XNU BSD integration for SM8950. HKLOGV01 plus opt-in bounded /dev/ufs_unixnu_data (var_apfs=1).
 * UFSHCI 5.0 + LUN-0 GPT "unixnu" partition (/dev/ufs_unixnu).
 *
 * Uses runtime lck_grp_alloc_init / lck_mtx_alloc_init instead of startup
 * linker sets so std-pac kernel startup_initializers counts stay invariant.
 */
#include "ufs5_xnu.h"

#ifdef KERNEL

#include "ufs5_gpt.h"
#include "ufs5_hc.h"
#include "ufs5_fastio.h"
#include "ufs5_mmio.h"
#include "ufs5_regs.h"
#include "ufs5_rwlog.h"
#include "ufs5_log_bounds.h"
#include "ufs5_smmu.h"
#include "smpfix_core.h"

#include <IOKit/IOLib.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <miscfs/devfs/devfs.h>
#include <arm/machine_routines.h>
#include <mach/vm_types.h>
#include <pexpert/pexpert.h>
#include "ufs5_core_defaults.h"
#include "venice_desktop_defaults.h"
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/ioctl.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/vnode.h>

extern uint64_t kvtophys(vm_offset_t va);
extern boolean_t pmap_valid_address(uint64_t addr);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_wcomb(vm_offset_t phys_addr, vm_size_t size);
extern void loader_log_line(const char *line);
extern void hakios_tl(const char *format, ...) __printflike(1, 2);
/* __private_extern__ in vfs_syscalls.c, but the symbol is linked into the kernel. */
extern int kernel_mount(const char *fstype, vnode_t pvp, vnode_t vp, const char *path,
    void *data, size_t datalen, int syscall_flags, uint32_t kern_flags, vfs_context_t ctx);
extern void hakios_input_init(void);
extern void hakios_hid_init(void);
extern void hakios_board_init(void);
extern void hakios_buttons_init(void);
extern void IOSleep(unsigned int milliseconds);
extern struct ufs5_loader_live loader_live;

#define UFS5_HW_PAGE_BYTES       4096u
#define UFS5_GPT_WORK_BYTES      (UFS5_BLOCK_BYTES + 2u * UFS5_GPT_MAX_TABLE_BYTES)
#define UFS5_KERNEL_MOUNT_NOAUTH 0x01u
#define UFS5_APFS_MNT_DIR        "/dev/ufs5_mnt"
#define UFS5_APFS_PLIST          UFS5_APFS_MNT_DIR "/System/Library/CoreServices/SystemVersion.plist"
#define UFS5_APFS_RW_MNT_DIR     "/dev/ufs5_rw"
#define UFS5_LOG_STAGE_BYTES     (64u * 1024u)
#define UFS5_LOG_BATCH_BLOCKS    16u
#define UFS5_GCC_WINDOW_PHYS     UINT64_C(0x00170000)
#define UFS5_GCC_WINDOW_SIZE     0x30000u
#define UFS5_GCC_WINDOW_OFF_BASE 0x70000u
#define UFS5_COH_TEST_MAX_BYTES  (64u * 1024u)
#define UFS5_BENCH_SEQ_BYTES     (16u * 1024u * 1024u)
#define UFS5_BENCH_RAND_OPS      512u

struct ufs5_slot_bounce {
	void *va;
	uint64_t pa;
	uint32_t bytes;
	uint32_t blocks;
	struct ufs5_dma_seg segs[UFS5_PRDT_MAX_ENTRIES];
	size_t nsegs;
};

struct ufs5_xnu_state {
	boolean_t initialized;
	boolean_t ready;
	boolean_t quiesced;

	lck_grp_t *lck_grp;
	lck_mtx_t *mtx;         /* slot_mtx: protects slot_inuse_mask/slot_waiters briefly */

	vm_offset_t hc_va;
	vm_offset_t smmu_va;
	vm_offset_t low_va;
	uint64_t low_pa;
	boolean_t using_low_dma;
	boolean_t fast_mode;
	boolean_t sg_enabled;
	boolean_t coh_requested;
	boolean_t coh_active;
	boolean_t gear_max_requested;
	boolean_t bench_requested;
	vm_offset_t gcc_va;
	vm_offset_t abl_utrd_va;
	uint64_t abl_utrd_page_pa;

	void *ws_va;
	uint64_t ws_pa;
	uint32_t ws_alloc_bytes;
	uint32_t active_qd;
	uint32_t slot_inuse_mask;
	uint32_t slot_waiters;
	void *gpt_work_va;      /* ALWAYS normal RAM (IOMallocAligned) */
	uint64_t gpt_work_pa;   /* informational only */
	void *char_ram_va;      /* ALWAYS normal RAM, 4 KiB: char_read + init scratch */
	void *bounce_va;        /* Alias to slot_bounce[0].va */
	uint64_t bounce_pa;
	uint32_t bounce_bytes;
	uint32_t bounce_blocks;
	struct ufs5_dma_seg bounce_segs[UFS5_PRDT_MAX_ENTRIES];
	size_t bounce_nsegs;
	struct ufs5_slot_bounce slot_bounce[UFS5_HW_QUEUE_DEPTH];
	struct ufs5_dma_seg slot_sg_segs[UFS5_HW_QUEUE_DEPTH][UFS5_PRDT_MAX_ENTRIES];
	lck_mtx_t *char_mtx;    /* serializes char_read/write users of char_ram_va */

	struct ufs5_smmu_ctx smmu;
	struct ufs5_hc hc;
	struct ufs5_gpt_disk *disk;
	struct ufs5_gpt_part unixnu;
	struct ufs5_gpt_part unixnu_os;
	boolean_t os_valid;

	/* The legacy rw name refers to firmware. Always mounted read-only. */
	boolean_t rw_enabled;
	boolean_t log_enabled;
	struct ufs5_gpt_part unixnu_rw;
	boolean_t rw_valid;
	struct ufs5_gpt_part unixnu_log;
	boolean_t log_valid;

	int bmajor;
	int cmajor;
	dev_t bdev;
	dev_t cdev;
	void *bnode;
	void *cnode;
	void *bnode_os;
	void *cnode_os;
	void *bnode_rw;
	void *cnode_rw;
	void *cnode_log;
	void *rw_anchor;
	boolean_t apfs_rw_attempted;

	struct ufs5_hklog_state hklog;
	uint8_t *log_stage_va;
	uint8_t *log_batch_va;
	uint8_t *log_sb_va;
	thread_t log_thread;
	volatile uint32_t log_thread_running;
	volatile uint32_t log_stop;
	volatile uint32_t log_thread_exited;
};

static struct ufs5_xnu_state g_ufs5;

static int ufs5_open(dev_t dev, int flags, int devtype, struct proc *p);
static int ufs5_close(dev_t dev, int flags, int devtype, struct proc *p);
static void ufs5_strategy(struct buf *bp);
static int ufs5_ioctl(dev_t dev, u_long cmd, caddr_t __sized_by(IOCPARM_LEN(cmd)) data,
    int fflag, struct proc *p);
static int ufs5_psize(dev_t dev);
static int ufs5_char_read(dev_t dev, struct uio *uio, int ioflag);
static int ufs5_char_write(dev_t dev, struct uio *uio, int ioflag);

static const struct bdevsw g_ufs5_bdevsw = {
	.d_open = ufs5_open,
	.d_close = ufs5_close,
	.d_strategy = ufs5_strategy,
	.d_ioctl = ufs5_ioctl,
	.d_dump = eno_dump,
	.d_psize = ufs5_psize,
	.d_type = D_DISK,
};

static const struct cdevsw g_ufs5_cdevsw = {
	.d_open = ufs5_open,
	.d_close = ufs5_close,
	.d_read = ufs5_char_read,
	.d_write = ufs5_char_write,
	.d_ioctl = ufs5_ioctl,
	.d_stop = eno_stop,
	.d_reset = eno_reset,
	.d_ttys = 0,
	.d_select = eno_select,
	.d_mmap = eno_mmap,
	.d_strategy = ufs5_strategy,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type = D_DISK,
};

static void
ufs5_log_fmt(const char *msg)
{
	loader_log_line(msg);
	printf("%s", msg);
}

static const struct ufs5_gpt_part *
ufs5_part_for_dev(dev_t dev)
{
	int m = minor(dev);

	if (m == 0) {
		return &g_ufs5.unixnu;
	}
	if (m == 1 && g_ufs5.os_valid) {
		return &g_ufs5.unixnu_os;
	}
	if (m == 2 && g_ufs5.rw_enabled && g_ufs5.rw_valid) {
		return &g_ufs5.unixnu_rw;
	}
	if (m == 3 && g_ufs5.rw_enabled && g_ufs5.log_valid) {
		return &g_ufs5.unixnu_log;
	}
	return NULL;
}

static boolean_t
ufs5_dev_writable(dev_t dev)
{
	return minor(dev) == 3 && g_ufs5.rw_enabled && g_ufs5.log_valid &&
	    g_ufs5.log_enabled && ufs5_hklog_armed(&g_ufs5.hc, 0u);
}

static boolean_t
ufs5_build_segs_from_va(void *va, size_t total_bytes, uint32_t min_align,
    struct ufs5_dma_seg *segs, size_t seg_cap, size_t *out_nsegs)
{
	size_t nsegs = 0u;
	size_t off = 0u;

	if (va == NULL || total_bytes == 0u || min_align == 0u ||
	    (min_align & (min_align - 1u)) != 0u ||
	    (((uintptr_t)va) & (min_align - 1u)) != 0u ||
	    segs == NULL || seg_cap == 0u || out_nsegs == NULL) {
		return FALSE;
	}
	while (off < total_bytes) {
		uintptr_t cur_va = (uintptr_t)va + off;
		size_t page_off = cur_va & (UFS5_HW_PAGE_BYTES - 1u);
		size_t chunk = UFS5_HW_PAGE_BYTES - page_off;
		uint64_t pa;

		if (chunk > total_bytes - off) {
			chunk = total_bytes - off;
		}
		if ((chunk & (min_align - 1u)) != 0u) {
			return FALSE;
		}
		pa = (uint64_t)kvtophys((vm_offset_t)cur_va);
		if (pa == 0u || !ufs5_dma_addr_valid(pa, chunk, 4u)) {
			return FALSE;
		}
		if (nsegs > 0u &&
		    segs[nsegs - 1u].pa + segs[nsegs - 1u].len == pa &&
		    segs[nsegs - 1u].len + chunk <= UFS5_PRD_MAX_BYTES) {
			segs[nsegs - 1u].len += (uint32_t)chunk;
		} else {
			if (nsegs >= seg_cap) {
				return FALSE;
			}
			segs[nsegs].va = (void *)cur_va;
			segs[nsegs].pa = pa;
			segs[nsegs].len = (uint32_t)chunk;
			nsegs++;
		}
		off += chunk;
	}
	*out_nsegs = nsegs;
	return (off == total_bytes && nsegs > 0u) ? TRUE : FALSE;
}

static int
ufs5_slot_acquire(bool prefer_large, uint32_t *out_slot)
{
	uint32_t qd = (g_ufs5.active_qd > 0u) ? g_ufs5.active_qd : 1u;
	uint32_t avail_mask = (qd >= 32u) ? 0xffffffffu : ((1u << qd) - 1u);

	lck_mtx_lock(g_ufs5.mtx);
	for (;;) {
		uint32_t free_mask;

		if (!g_ufs5.ready || g_ufs5.quiesced) {
			lck_mtx_unlock(g_ufs5.mtx);
			return ENXIO;
		}
		free_mask = avail_mask & ~g_ufs5.slot_inuse_mask;
		if (free_mask != 0u) {
			uint32_t s;

			if (prefer_large && (free_mask & 1u) != 0u) {
				s = 0u;
			} else {
				uint32_t pick = (!prefer_large && (free_mask & ~1u) != 0u)
				    ? (free_mask & ~1u) : free_mask;
				s = (uint32_t)__builtin_ctz(pick);
			}
			g_ufs5.slot_inuse_mask |= (1u << s);
			lck_mtx_unlock(g_ufs5.mtx);
			*out_slot = s;
			return 0;
		}
		g_ufs5.slot_waiters++;
		(void)lck_mtx_sleep(g_ufs5.mtx, LCK_SLEEP_DEFAULT,
		    (event_t)&g_ufs5.slot_inuse_mask, THREAD_UNINT);
		if (g_ufs5.slot_waiters > 0u) {
			g_ufs5.slot_waiters--;
		}
	}
}

static void
ufs5_slot_release(uint32_t slot)
{
	lck_mtx_lock(g_ufs5.mtx);
	g_ufs5.slot_inuse_mask &= ~(1u << slot);
	if (g_ufs5.slot_waiters > 0u) {
		thread_wakeup((event_t)&g_ufs5.slot_inuse_mask);
	}
	lck_mtx_unlock(g_ufs5.mtx);
}

/*
 * dst_va is ALWAYS normal kernel RAM.  When using cached High-RAM (dma low=0),
 * private per-slot bounce buffers + cached memcpy() keep FlushPoC_DcacheRegion()
 * off live XNU VM/UPL pages. Direct SG (ufs5_sg=1) is enabled ONLY after
 * ufs5_coherent=1 passes its boot-time CRC32 coherency self-test (no dc civac
 * on live buf_map()/UPL pages under cpus=8!).
 * Called WITHOUT g_ufs5.mtx held so up to QD=8 hardware commands run concurrently.
 */
static int
ufs5_read_part_slot(uint32_t slot, const struct ufs5_gpt_part *part,
    uint64_t part_lba, uint32_t block_count, void *dst_va)
{
	uint8_t *out = (uint8_t *)dst_va;
	struct ufs5_slot_bounce *sb = &g_ufs5.slot_bounce[slot];
	struct ufs5_dma_seg *sg_segs = g_ufs5.slot_sg_segs[slot];
	size_t nsegs = 0u;
	size_t total_bytes;
	boolean_t can_sg = (!g_ufs5.using_low_dma && g_ufs5.sg_enabled &&
	    g_ufs5.coh_active) ? TRUE : FALSE;

	if (!g_ufs5.ready || g_ufs5.quiesced || part == NULL || !part->valid ||
	    sb->va == NULL || sb->blocks == 0u) {
		return EIO;
	}
	if (block_count == 0u || part_lba >= part->num_blocks ||
	    block_count > part->num_blocks - part_lba) {
		return EINVAL;
	}
	if (block_count > UFS5_MAX_XFER_BYTES / UFS5_BLOCK_BYTES) {
		can_sg = FALSE;
	}

	total_bytes = (size_t)block_count * UFS5_BLOCK_BYTES;
	if (can_sg &&
	    ufs5_build_segs_from_va(out, total_bytes, 64u, sg_segs,
	        UFS5_PRDT_MAX_ENTRIES, &nsegs)) {
		int rc = ufs5_hc_read_blocks_sg_slot(&g_ufs5.hc, slot, 0u,
		    part->first_lba + part_lba, block_count, sg_segs, nsegs, false);
		return (rc == 0) ? 0 : EIO;
	}

	/* Bounce path: Device-GRE volatile copy when low, or cached High-RAM memcpy(). */
	for (uint32_t done = 0u; done < block_count;) {
		uint32_t n = block_count - done;
		size_t chunk_bytes;
		int rc;

		if (n > sb->blocks) {
			n = sb->blocks;
		}
		chunk_bytes = (size_t)n * UFS5_BLOCK_BYTES;
		if (!g_ufs5.using_low_dma && sb->nsegs > 0u) {
			size_t use_nsegs = 0u;

			rc = ufs5_fastio_slice_segs(sb->segs, sb->nsegs,
			    chunk_bytes, sg_segs, UFS5_PRDT_MAX_ENTRIES, &use_nsegs);
			if (rc != 0) {
				return EIO;
			}
			rc = ufs5_hc_read_blocks_sg_slot(&g_ufs5.hc, slot, 0u,
			    part->first_lba + part_lba + done, n, sg_segs, use_nsegs, false);
		} else {
			struct ufs5_dma_seg seg;
			seg.va = sb->va;
			seg.pa = sb->pa;
			seg.len = (uint32_t)chunk_bytes;
			rc = ufs5_hc_read_blocks_sg_slot(&g_ufs5.hc, slot, 0u,
			    part->first_lba + part_lba + done, n, &seg, 1u, false);
		}
		if (rc != 0) {
			return EIO;
		}
		if (g_ufs5.using_low_dma) {
			ufs5_dma_copy_from(out + (size_t)done * UFS5_BLOCK_BYTES, sb->va,
			    chunk_bytes);
		} else {
			memcpy(out + (size_t)done * UFS5_BLOCK_BYTES, sb->va,
			    chunk_bytes);
		}
		done += n;
	}
	return 0;
}

static int
ufs5_read_part_io(const struct ufs5_gpt_part *part, uint64_t part_lba,
    uint32_t block_count, void *dst_va)
{
	uint32_t slot = 0u;
	bool prefer_large = (block_count > (UFS5_SLOT_BOUNCE_BYTES / UFS5_BLOCK_BYTES));
	int err;

	err = ufs5_slot_acquire(prefer_large, &slot);
	if (err != 0) {
		return err;
	}
	err = ufs5_read_part_slot(slot, part, part_lba, block_count, dst_va);
	ufs5_slot_release(slot);
	return err;
}

static int
ufs5_write_part_slot(uint32_t slot, const struct ufs5_gpt_part *part,
    uint64_t part_lba, uint32_t block_count, const void *src_va)
{
	const uint8_t *in = (const uint8_t *)src_va;
	struct ufs5_slot_bounce *sb = &g_ufs5.slot_bounce[slot];
	struct ufs5_dma_seg *sg_segs = g_ufs5.slot_sg_segs[slot];
	size_t nsegs = 0u;
	size_t total_bytes;
	boolean_t can_sg = (!g_ufs5.using_low_dma && g_ufs5.sg_enabled &&
	    g_ufs5.coh_active) ? TRUE : FALSE;

	if (!g_ufs5.ready || g_ufs5.quiesced || !g_ufs5.rw_enabled ||
	    !g_ufs5.log_enabled || !g_ufs5.log_valid || part != &g_ufs5.unixnu_log ||
	    !ufs5_hklog_armed(&g_ufs5.hc, 0u) || src_va == NULL ||
	    sb->va == NULL || sb->blocks == 0u) {
		return EROFS;
	}
	/* Reject the whole request before SG or bounce splitting. */
	if (!ufs5_log_request_at(part, g_ufs5.unixnu_log.first_lba, part_lba, block_count)) {
		return EINVAL;
	}
	if (block_count > UFS5_MAX_XFER_BYTES / UFS5_BLOCK_BYTES) {
		can_sg = FALSE;
	}

	total_bytes = (size_t)block_count * UFS5_BLOCK_BYTES;
	if (can_sg &&
	    ufs5_build_segs_from_va((void *)(uintptr_t)in, total_bytes, 64u,
	        sg_segs, UFS5_PRDT_MAX_ENTRIES, &nsegs)) {
		int rc = ufs5_hc_write_blocks_sg_slot(&g_ufs5.hc, slot, 0u,
		    part->first_lba + part_lba, block_count, sg_segs, nsegs, false);
		return (rc == 0) ? 0 : ((rc == -EROFS) ? EROFS : EIO);
	}

	for (uint32_t done = 0u; done < block_count;) {
		uint32_t n = block_count - done;
		size_t chunk_bytes;
		int rc;

		if (n > sb->blocks) {
			n = sb->blocks;
		}
		chunk_bytes = (size_t)n * UFS5_BLOCK_BYTES;
		if (g_ufs5.using_low_dma) {
			ufs5_dma_copy_to(sb->va,
			    in + (size_t)done * UFS5_BLOCK_BYTES, chunk_bytes);
		} else {
			memcpy(sb->va,
			    in + (size_t)done * UFS5_BLOCK_BYTES, chunk_bytes);
		}
		if (!g_ufs5.using_low_dma && sb->nsegs > 0u) {
			size_t use_nsegs = 0u;

			rc = ufs5_fastio_slice_segs(sb->segs, sb->nsegs,
			    chunk_bytes, sg_segs, UFS5_PRDT_MAX_ENTRIES, &use_nsegs);
			if (rc != 0) {
				return EIO;
			}
			rc = ufs5_hc_write_blocks_sg_slot(&g_ufs5.hc, slot, 0u,
			    part->first_lba + part_lba + done, n, sg_segs, use_nsegs, false);
		} else {
			struct ufs5_dma_seg seg;
			seg.va = sb->va;
			seg.pa = sb->pa;
			seg.len = (uint32_t)chunk_bytes;
			rc = ufs5_hc_write_blocks_sg_slot(&g_ufs5.hc, slot, 0u,
			    part->first_lba + part_lba + done, n, &seg, 1u, false);
		}
		if (rc != 0) {
			return (rc == -EROFS) ? EROFS : EIO;
		}
		done += n;
	}
	return 0;
}

static int
ufs5_write_part_io(const struct ufs5_gpt_part *part, uint64_t part_lba,
    uint32_t block_count, const void *src_va)
{
	uint32_t slot = 0u;
	bool prefer_large = (block_count > (UFS5_SLOT_BOUNCE_BYTES / UFS5_BLOCK_BYTES));
	int err;

	err = ufs5_slot_acquire(prefer_large, &slot);
	if (err != 0) {
		return err;
	}
	err = ufs5_write_part_slot(slot, part, part_lba, block_count, src_va);
	ufs5_slot_release(slot);
	return err;
}

static int
ufs5_sync_cache_io(void)
{
	uint32_t slot = 0u;
	int err, hrc;

	err = ufs5_slot_acquire(false, &slot);
	if (err != 0) {
		return -err;
	}
	hrc = ufs5_hc_sync_cache10_slot(&g_ufs5.hc, slot, 0u);
	ufs5_slot_release(slot);
	return hrc;
}

static int
ufs5_open(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)devtype;
	(void)p;

	if (!g_ufs5.ready || g_ufs5.quiesced || ufs5_part_for_dev(dev) == NULL) {
		return ENXIO;
	}
	if ((flags & FWRITE) != 0 && !ufs5_dev_writable(dev)) {
		return EROFS;
	}
	return 0;
}

static int
ufs5_close(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;
	return 0;
}

static void
ufs5_strategy(struct buf *bp)
{
	caddr_t addr = NULL;
	int32_t bflags;
	daddr64_t blkno;
	uint32_t count;
	uint32_t nblocks;
	boolean_t mapped = FALSE;
	const struct ufs5_gpt_part *part = ufs5_part_for_dev(buf_device(bp));
	int err = 0;

	if (part == NULL) {
		buf_seterror(bp, ENXIO);
		buf_biodone(bp);
		return;
	}

	bflags = buf_flags(bp);
	boolean_t is_read = ((bflags & B_READ) != 0) ? TRUE : FALSE;
	if (!is_read && !ufs5_dev_writable(buf_device(bp))) {
		buf_seterror(bp, EROFS);
		buf_biodone(bp);
		return;
	}

	blkno = buf_blkno(bp);
	count = buf_count(bp);
	if (blkno < 0 || count == 0u || (count % UFS5_BLOCK_BYTES) != 0u) {
		buf_seterror(bp, EINVAL);
		buf_biodone(bp);
		return;
	}

	nblocks = count / UFS5_BLOCK_BYTES;
	err = buf_map(bp, &addr);
	if (err != 0 || addr == NULL) {
		buf_seterror(bp, (err != 0) ? err : ENOMEM);
		buf_biodone(bp);
		return;
	}
	mapped = TRUE;

	/* ZERO mutex held across hardware DMA: slot allocator claims/releases briefly. */
	if (is_read) {
		err = ufs5_read_part_io(part, (uint64_t)blkno, nblocks, addr);
	} else {
		err = ufs5_write_part_io(part, (uint64_t)blkno, nblocks, addr);
	}

	if (mapped) {
		(void)buf_unmap(bp);
	}
	if (err != 0) {
		buf_seterror(bp, err);
	} else {
		buf_setresid(bp, 0u);
	}
	buf_biodone(bp);
}

static int
ufs5_char_read(dev_t dev, struct uio *uio, int ioflag)
{
	const struct ufs5_gpt_part *part = ufs5_part_for_dev(dev);
	user_ssize_t resid;
	off_t off;
	uint64_t part_bytes;
	int ret = 0;

	(void)ioflag;
	if (part == NULL || !g_ufs5.ready || g_ufs5.quiesced || g_ufs5.char_ram_va == NULL ||
	    g_ufs5.char_mtx == NULL) {
		return ENXIO;
	}

	/* char_mtx protects char_ram_va; it is NOT held while the hardware lock is. */
	lck_mtx_lock(g_ufs5.char_mtx);
	part_bytes = part->num_blocks * (uint64_t)UFS5_BLOCK_BYTES;
	while ((resid = uio_resid(uio)) > 0) {
		off = uio_offset(uio);
		if (off < 0) {
			ret = EINVAL;
			break;
		}
		if ((uint64_t)off >= part_bytes) {
			break;
		}

		uint64_t lba = (uint64_t)off / UFS5_BLOCK_BYTES;
		size_t blk_off = (size_t)((uint64_t)off % UFS5_BLOCK_BYTES);
		size_t avail = UFS5_BLOCK_BYTES - blk_off;
		size_t take = ((uint64_t)resid < avail) ? (size_t)resid : avail;
		uint64_t rem_part = part_bytes - (uint64_t)off;
		int err;

		if ((uint64_t)take > rem_part) {
			take = (size_t)rem_part;
		}

		err = ufs5_read_part_io(part, lba, 1u, g_ufs5.char_ram_va);
		if (err != 0) {
			ret = err;
			break;
		}

		/* uiomove (may fault on user memory) runs outside the hardware mutex. */
		err = uiomove((const char *)g_ufs5.char_ram_va + blk_off, (int)take, uio);
		if (err != 0) {
			ret = err;
			break;
		}
	}
	lck_mtx_unlock(g_ufs5.char_mtx);
	return ret;
}

static int
ufs5_char_write(dev_t dev, struct uio *uio, int ioflag)
{
	const struct ufs5_gpt_part *part = ufs5_part_for_dev(dev);
	user_ssize_t resid;
	off_t off;
	uint64_t part_bytes;
	int ret = 0;

	(void)ioflag;
	if (part == NULL || !g_ufs5.ready || g_ufs5.quiesced || g_ufs5.char_ram_va == NULL ||
	    g_ufs5.char_mtx == NULL) {
		return ENXIO;
	}
	if (!ufs5_dev_writable(dev)) {
		return EROFS;
	}

	/* A block-at-a-time transfer must not commit an in-range prefix. */
	resid = uio_resid(uio);
	off = uio_offset(uio);
	if (resid == 0) return 0;
	if (resid < 0 || off < 0) return EINVAL;
	if (!ufs5_log_bytes((uint64_t)off, (uint64_t)resid)) return ENOSPC;

	lck_mtx_lock(g_ufs5.char_mtx);
	part_bytes = part->num_blocks * (uint64_t)UFS5_BLOCK_BYTES;
	while ((resid = uio_resid(uio)) > 0) {
		off = uio_offset(uio);
		if (off < 0) {
			ret = EINVAL;
			break;
		}
		if ((uint64_t)off >= part_bytes) {
			ret = ENOSPC;
			break;
		}

		uint64_t lba = (uint64_t)off / UFS5_BLOCK_BYTES;
		size_t blk_off = (size_t)((uint64_t)off % UFS5_BLOCK_BYTES);
		size_t avail = UFS5_BLOCK_BYTES - blk_off;
		size_t take = ((uint64_t)resid < avail) ? (size_t)resid : avail;
		uint64_t rem_part = part_bytes - (uint64_t)off;
		int err;

		if ((uint64_t)take > rem_part) {
			take = (size_t)rem_part;
		}

		if (blk_off != 0u || take < UFS5_BLOCK_BYTES) {
			err = ufs5_read_part_io(part, lba, 1u, g_ufs5.char_ram_va);
			if (err != 0) {
				ret = err;
				break;
			}
		}

		err = uiomove((char *)g_ufs5.char_ram_va + blk_off, (int)take, uio);
		if (err != 0) {
			ret = err;
			break;
		}

		err = ufs5_write_part_io(part, lba, 1u, g_ufs5.char_ram_va);
		if (err != 0) {
			ret = err;
			break;
		}
	}
	lck_mtx_unlock(g_ufs5.char_mtx);
	return ret;
}

static int
ufs5_ioctl(dev_t dev, u_long cmd, caddr_t __sized_by(IOCPARM_LEN(cmd)) data,
    int fflag, struct proc *p)
{
	(void)fflag;
	(void)p;

	const struct ufs5_gpt_part *part = ufs5_part_for_dev(dev);

	if (part == NULL || !g_ufs5.ready || g_ufs5.quiesced) {
		return ENXIO;
	}

	switch (cmd) {
	case DKIOCGETBLOCKSIZE:
	case DKIOCGETPHYSICALBLOCKSIZE: {
		uint32_t v = UFS5_BLOCK_BYTES;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCGETBLOCKCOUNT: {
		uint64_t v = part->num_blocks;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCISFORMATTED: {
		uint32_t v = 1u;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCISWRITABLE: {
		uint32_t v = ufs5_dev_writable(dev) ? 1u : 0u;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCGETFEATURES: {
		uint32_t v = 0u;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCGETMAXBLOCKCOUNTREAD: {
		uint64_t v = UFS5_MAX_XFER_BYTES / UFS5_BLOCK_BYTES;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCGETMAXBYTECOUNTREAD: {
		uint64_t v = UFS5_MAX_XFER_BYTES;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCGETMAXSEGMENTCOUNTREAD: {
		uint64_t v = UFS5_PRDT_MAX_ENTRIES;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCGETMAXSEGMENTBYTECOUNTREAD: {
		uint64_t v = UFS5_PRD_MAX_BYTES;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCGETMINSEGMENTALIGNMENTBYTECOUNT: {
		uint64_t v = 4u;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCGETMAXSEGMENTADDRESSABLEBITCOUNT: {
		uint64_t v = UFS5_IOVA_MAX_BITS;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCISSOLIDSTATE:
	case DKIOCGETCOMMANDPOOLSIZE: {
		uint32_t v = (cmd == DKIOCISSOLIDSTATE) ? 1u :
		    ((g_ufs5.active_qd > 0u) ? g_ufs5.active_qd : 1u);
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(data, &v, sizeof(v));
		return 0;
	}
	case DKIOCSETBLOCKSIZE: {
		uint32_t v = 0u;
		if (data == NULL || IOCPARM_LEN(cmd) != sizeof(v)) {
			return EINVAL;
		}
		memcpy(&v, data, sizeof(v));
		return (v == UFS5_BLOCK_BYTES) ? 0 : EINVAL;
	}
	case DKIOCSYNCHRONIZE:
	case DKIOCSYNCHRONIZECACHE: {
		int hrc;
		if (!ufs5_dev_writable(dev)) {
			return EROFS;
		}
		hrc = ufs5_sync_cache_io();
		return (hrc == 0) ? 0 : ((hrc == -ENXIO) ? ENXIO : ((hrc == -EROFS) ? EROFS : EIO));
	}
	case DKIOCUNMAP:
	case DKIOCFORMAT:
		return EROFS;
	default:
		return ENOTTY;
	}
}

static int
ufs5_psize(dev_t dev)
{
	const struct ufs5_gpt_part *part = ufs5_part_for_dev(dev);

	if (part == NULL || !g_ufs5.ready) {
		return -1;
	}
	return (part->num_blocks > (uint64_t)INT_MAX) ?
	    INT_MAX : (int)part->num_blocks;
}

static void
ufs5_release_resources(void)
{
	/* ml_io_map()/ml_io_map_wcomb() create KMA_PERMANENT mappings; keep them mapped and never free. */
	if (g_ufs5.using_low_dma) {
		g_ufs5.ws_va = NULL;
		g_ufs5.ws_alloc_bytes = 0u;
		g_ufs5.bounce_va = NULL;
		memset(g_ufs5.slot_bounce, 0, sizeof(g_ufs5.slot_bounce));
		g_ufs5.active_qd = 0u;
		g_ufs5.using_low_dma = FALSE;
	} else {
		if (g_ufs5.ws_va != NULL) {
			uint32_t wsz = g_ufs5.ws_alloc_bytes ? g_ufs5.ws_alloc_bytes : UFS5_DMA_WS_MIN_BYTES;
			IOFreeAligned(g_ufs5.ws_va, wsz);
			g_ufs5.ws_va = NULL;
			g_ufs5.ws_alloc_bytes = 0u;
		}
		for (uint32_t s = 0u; s < UFS5_HW_QUEUE_DEPTH; s++) {
			if (g_ufs5.slot_bounce[s].va != NULL) {
				uint32_t bsz = g_ufs5.slot_bounce[s].bytes
				    ? g_ufs5.slot_bounce[s].bytes : UFS5_NOLOW_BOUNCE_BYTES;
				IOFreeAligned(g_ufs5.slot_bounce[s].va, bsz);
			}
		}
		memset(g_ufs5.slot_bounce, 0, sizeof(g_ufs5.slot_bounce));
		g_ufs5.bounce_va = NULL;
		g_ufs5.bounce_bytes = 0u;
		g_ufs5.bounce_blocks = 0u;
		g_ufs5.bounce_nsegs = 0u;
		g_ufs5.active_qd = 0u;
	}
	/* Normal-RAM buffers are allocated in BOTH modes. */
	if (g_ufs5.gpt_work_va != NULL) {
		IOFreeAligned(g_ufs5.gpt_work_va, UFS5_GPT_WORK_BYTES);
		g_ufs5.gpt_work_va = NULL;
	}
	if (g_ufs5.char_ram_va != NULL) {
		IOFreeAligned(g_ufs5.char_ram_va, UFS5_HW_PAGE_BYTES);
		g_ufs5.char_ram_va = NULL;
	}
	if (g_ufs5.disk != NULL) {
		IOFreeAligned(g_ufs5.disk, sizeof(*g_ufs5.disk));
		g_ufs5.disk = NULL;
	}
	if (g_ufs5.log_stage_va != NULL) {
		IOFreeAligned(g_ufs5.log_stage_va, UFS5_LOG_STAGE_BYTES);
		g_ufs5.log_stage_va = NULL;
	}
	if (g_ufs5.log_batch_va != NULL) {
		IOFreeAligned(g_ufs5.log_batch_va, UFS5_LOG_BATCH_BLOCKS * UFS5_BLOCK_BYTES);
		g_ufs5.log_batch_va = NULL;
	}
	if (g_ufs5.log_sb_va != NULL) {
		IOFreeAligned(g_ufs5.log_sb_va, UFS5_BLOCK_BYTES);
		g_ufs5.log_sb_va = NULL;
	}
}

static void
ufs5_init_fail_reset(void)
{
	/*
	 * Clear g_ufs5.initialized and partial transient state on any ufs5_xnu_init()
	 * failure so callers (such as bsd_init_v4's bounded retry loop) can retry
	 * cleanly instead of hitting a latched initialized=TRUE early return.
	 * Permanent KMA mappings (smmu_va, hc_va, low_va) and allocated locks
	 * (lck_grp, mtx, char_mtx) are preserved and reused across retries.
	 */
	ufs5_release_resources();
	g_ufs5.ready = FALSE;
	g_ufs5.quiesced = FALSE;
	g_ufs5.coh_active = FALSE;
	g_ufs5.ws_pa = 0u;
	g_ufs5.gpt_work_pa = 0u;
	g_ufs5.bounce_pa = 0u;
	g_ufs5.bounce_bytes = 0u;
	g_ufs5.bounce_blocks = 0u;
	g_ufs5.bounce_nsegs = 0u;
	g_ufs5.slot_inuse_mask = 0u;
	g_ufs5.slot_waiters = 0u;
	g_ufs5.bmajor = -1;
	g_ufs5.cmajor = -1;
	g_ufs5.bdev = NODEV;
	g_ufs5.cdev = NODEV;
	g_ufs5.bnode = NULL;
	g_ufs5.cnode = NULL;
	g_ufs5.unixnu.valid = false;
	g_ufs5.unixnu_os.valid = false;
	g_ufs5.os_valid = FALSE;
	g_ufs5.rw_valid = FALSE;
	g_ufs5.rw_enabled = FALSE;
	g_ufs5.log_valid = FALSE;
	g_ufs5.initialized = FALSE;
}

static void
ufs5_hex_encode(char *dst, const uint8_t *src, size_t n)
{
	static const char hex[] = "0123456789abcdef";

	for (size_t i = 0u; i < n; i++) {
		dst[i * 2u] = hex[(src[i] >> 4) & 0x0fu];
		dst[i * 2u + 1u] = hex[src[i] & 0x0fu];
	}
	dst[n * 2u] = '\0';
}

static void
ufs5_log_rsp_hex(const char *prefix, uint16_t dseg_len, const uint8_t raw[52])
{
	char line[256];
	char h0[53];
	char h1[53];

	ufs5_hex_encode(h0, raw, 26u);
	ufs5_hex_encode(h1, raw + 26u, 26u);
	snprintf(line, sizeof(line), "%s dseg=0x%04x h0=%s\n", prefix, dseg_len, h0);
	ufs5_log_fmt(line);
	snprintf(line, sizeof(line), "%s h1=%s\n", prefix, h1);
	ufs5_log_fmt(line);
}

static bool
ufs5_pa_in_xnu_managed_ram(uint64_t pa, uint64_t len)
{
	if (len == 0ULL) {
		return pmap_valid_address(pa) != FALSE;
	}
	uint64_t off = 0ULL;
	while (off < len) {
		if (pmap_valid_address(pa + off) != FALSE) {
			return true;
		}
		if (len - off <= UFS5_HW_PAGE_BYTES) {
			break;
		}
		off += UFS5_HW_PAGE_BYTES;
	}
	return pmap_valid_address(pa + len - 1ULL) != FALSE;
}

/*
 * Emit strictly read-only hardware diagnostics for controller config, ABL UTRD
 * slot 0, and the 11 proven-safe GCC clock/GDSC status registers (never reads
 * UFSHCI 0x38..0x48 clear-on-read UEC registers and never writes to UTRLBA/GCC).
 */
static void
ufs5_log_ro_diag(const struct ufs5_hc_probe_info *hc_info)
{
	static const uint32_t gcc_offs[11] = {
		0x9e004u, 0x77008u, 0x77018u, 0x7707cu, 0x7706cu, 0x770f0u,
		0x77028u, 0x770bcu, 0x7702cu, 0x77030u, 0x770d8u,
	};
	char line[256];
	uint32_t v27[5] = { 0u, 0u, 0u, 0u, 0u };
	uint32_t ahit = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, UFS5_REG_AHIT);
	uint32_t iacr = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, UFS5_REG_UTRIACR);
	uint32_t uic0 = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x90u);
	uint32_t uic1 = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x94u);
	uint32_t uic2 = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x98u);
	uint32_t uic3 = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x9cu);
	uint32_t clkdiv = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0xdcu);
	uint32_t e0 = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0xe0u);

#if UFS5_UFSHC_MMIO_SIZE >= 0x3000u
	v27[0] = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x2700u);
	v27[1] = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x2704u);
	v27[2] = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x2708u);
	v27[3] = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x270cu);
	v27[4] = ufs5_mmio_rd32(g_ufs5.hc_va, UFS5_UFSHC_PHYS, 0x2710u);
#endif
	snprintf(line, sizeof(line),
	    "UFS5-STATE: ahit=0x%x iacr=0x%x uic=0x%x,0x%x,0x%x,0x%x clkdiv=0x%x e0=0x%x "
	    "v27=0x%x,0x%x,0x%x,0x%x,0x%x\n",
	    ahit, iacr, uic0, uic1, uic2, uic3, clkdiv, e0,
	    v27[0], v27[1], v27[2], v27[3], v27[4]);
	ufs5_log_fmt(line);

	if (hc_info->utrlba != 0ULL && (hc_info->utrlba & 0x3ffULL) == 0ULL &&
	    hc_info->utrlba < UINT64_C(0x100000000)) {
		uint64_t page_pa = hc_info->utrlba & ~UINT64_C(0xfff);
		if (ufs5_pa_in_xnu_managed_ram(page_pa, UFS5_HW_PAGE_BYTES)) {
			snprintf(line, sizeof(line),
			    "UFS5-ABL-UTRD: pa=0x%llx managed_ram=1 (wcomb_skip)\n",
			    (unsigned long long)hc_info->utrlba);
			ufs5_log_fmt(line);
		} else {
			if (g_ufs5.abl_utrd_va == 0u || g_ufs5.abl_utrd_page_pa != page_pa) {
				g_ufs5.abl_utrd_va = ml_io_map_wcomb((vm_offset_t)page_pa, UFS5_HW_PAGE_BYTES);
				g_ufs5.abl_utrd_page_pa = page_pa;
			}
			if (g_ufs5.abl_utrd_va != 0u) {
				uint32_t page_off = (uint32_t)(hc_info->utrlba & 0xfffULL);
				const volatile uint32_t *dw =
				    (const volatile uint32_t *)(uintptr_t)(g_ufs5.abl_utrd_va + page_off);
				uint32_t d[8];
				for (uint32_t i = 0u; i < 8u; i++) {
					d[i] = dw[i];
				}
				snprintf(line, sizeof(line),
				    "UFS5-ABL-UTRD: pa=0x%llx dw=0x%x,0x%x,0x%x,0x%x,0x%x,0x%x,0x%x,0x%x\n",
				    (unsigned long long)hc_info->utrlba,
				    d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
				ufs5_log_fmt(line);
				if (d[5] == 0u && (uint64_t)d[4] >= page_pa &&
				    (uint64_t)d[4] + 64u <= page_pa + UFS5_HW_PAGE_BYTES) {
					uint8_t abl_ucd[64];
					char cmd_hex[65];
					char rsp_hex[65];
					uint32_t ucd_off = (uint32_t)((uint64_t)d[4] - page_pa);

					ufs5_dma_copy_from(abl_ucd,
					    (const uint8_t *)(uintptr_t)(g_ufs5.abl_utrd_va + ucd_off),
					    sizeof(abl_ucd));
					ufs5_hex_encode(cmd_hex, abl_ucd, 32u);
					ufs5_hex_encode(rsp_hex, abl_ucd + 32u, 32u);
					snprintf(line, sizeof(line), "UFS5-ABL-UCD: cmd=%s\n", cmd_hex);
					ufs5_log_fmt(line);
					snprintf(line, sizeof(line), "UFS5-ABL-UCD: rsp=%s\n", rsp_hex);
					ufs5_log_fmt(line);
				}
			}
		}
	}

	if (g_ufs5.gcc_va == 0u) {
		g_ufs5.gcc_va = ml_io_map((vm_offset_t)UFS5_GCC_WINDOW_PHYS, UFS5_GCC_WINDOW_SIZE);
	}
	if (g_ufs5.gcc_va != 0u) {
		uint32_t g[11];
		for (uint32_t i = 0u; i < 11u; i++) {
			g[i] = ufs5_mmio_rd32(g_ufs5.gcc_va, UFS5_GCC_WINDOW_PHYS,
			    gcc_offs[i] - UFS5_GCC_WINDOW_OFF_BASE);
		}
		snprintf(line, sizeof(line),
		    "UFS5-GCC: gdsc=0x%x,0x%x br=0x%x,0x%x,0x%x,0x%x,0x%x,0x%x,0x%x,0x%x,0x%x\n",
		    g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10]);
		ufs5_log_fmt(line);
	}
}

static uint16_t
ufs5_rd_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t
ufs5_rd_le32(const uint8_t *p)
{
	return (uint32_t)ufs5_rd_le16(p) | ((uint32_t)ufs5_rd_le16(p + 2) << 16);
}

static uint64_t
ufs5_rd_le64(const uint8_t *p)
{
	return (uint64_t)ufs5_rd_le32(p) | ((uint64_t)ufs5_rd_le32(p + 4) << 32);
}

/* Read one block of `part` into normal-RAM `dst` via the slot allocator. */
static int
ufs5_read_blk_ram(const struct ufs5_gpt_part *part, uint64_t lba, void *dst)
{
	return ufs5_read_part_io(part, lba, 1u, dst);
}

/*
 * unixnu block 0: copy into RAM, crc32 + log; if it is an SHNGROOT v2 header
 * (le64(+8) == 0x400000002) locate volume entry 0 (entry i at +24 + 128*i,
 * start at +32, length at +40, both bytes, partition-relative) and expose the
 * enclosed APFS container as minor 1 after verifying its NXSB.
 */
static void
ufs5_unixnu_blk0_and_shngroot(void)
{
	uint8_t *blk = (uint8_t *)g_ufs5.char_ram_va;
	char line[256];
	int blk_rc;

	lck_mtx_lock(g_ufs5.char_mtx);
	blk_rc = ufs5_read_blk_ram(&g_ufs5.unixnu, 0u, blk);
	if (blk_rc != 0) {
		snprintf(line, sizeof(line),
		    "UFS5-RO: unixnu blk0 rc=%d crc32=0x00000000 w=0x0,0x0,0x0,0x0 magic32=0x0\n",
		    blk_rc);
		ufs5_log_fmt(line);
		lck_mtx_unlock(g_ufs5.char_mtx);
		return;
	}
	snprintf(line, sizeof(line),
	    "UFS5-RO: unixnu blk0 rc=%d crc32=0x%08x w=0x%08x,0x%08x,0x%08x,0x%08x magic32=0x%08x\n",
	    blk_rc, ufs5_crc32_ieee(blk, UFS5_BLOCK_BYTES), ufs5_rd_le32(blk),
	    ufs5_rd_le32(blk + 4), ufs5_rd_le32(blk + 8), ufs5_rd_le32(blk + 12),
	    ufs5_rd_le32(blk + 32));
	ufs5_log_fmt(line);

	if (memcmp(blk, "SHNGROOT", 8) == 0 && ufs5_rd_le64(blk + 8) == UINT64_C(0x400000002)) {
		const uint8_t *e = blk + 24;
		uint64_t os_start = ufs5_rd_le64(e + 32);
		uint64_t os_len = ufs5_rd_le64(e + 40);
		uint64_t part_bytes = g_ufs5.unixnu.num_blocks * (uint64_t)UFS5_BLOCK_BYTES;

		if ((os_start % UFS5_BLOCK_BYTES) != 0u || (os_len % UFS5_BLOCK_BYTES) != 0u ||
		    os_len == 0u || os_start >= part_bytes || os_len > part_bytes - os_start) {
			snprintf(line, sizeof(line),
			    "UFS5-SHNGROOT: bad entry0 start=0x%llx len=0x%llx\n",
			    (unsigned long long)os_start, (unsigned long long)os_len);
			ufs5_log_fmt(line);
		} else {
			uint32_t nxsb = 0u;
			uint32_t nx_bs = 0u;
			uint64_t nx_bc = 0u;

			g_ufs5.unixnu_os = g_ufs5.unixnu;
			g_ufs5.unixnu_os.first_lba += os_start / UFS5_BLOCK_BYTES;
			g_ufs5.unixnu_os.num_blocks = os_len / UFS5_BLOCK_BYTES;
			g_ufs5.unixnu_os.last_lba = g_ufs5.unixnu_os.first_lba +
			    g_ufs5.unixnu_os.num_blocks - 1u;
			g_ufs5.unixnu_os.valid = true;
			if (ufs5_read_blk_ram(&g_ufs5.unixnu_os, 0u, blk) == 0 &&
			    memcmp(blk + 32, "NXSB", 4) == 0) {
				nxsb = 1u;
				nx_bs = ufs5_rd_le32(blk + 36);
				nx_bc = ufs5_rd_le64(blk + 40);
			}
			snprintf(line, sizeof(line),
			    "UFS5-SHNGROOT: os first_lba=%llu blocks=%llu nxsb=%u nx_bs=%u nx_bc=%llu\n",
			    (unsigned long long)g_ufs5.unixnu_os.first_lba,
			    (unsigned long long)g_ufs5.unixnu_os.num_blocks, nxsb, nx_bs,
			    (unsigned long long)nx_bc);
			ufs5_log_fmt(line);
			g_ufs5.os_valid = (nxsb == 1u) ? TRUE : FALSE;
			if (!g_ufs5.os_valid) {
				g_ufs5.unixnu_os.valid = false;
			}
		}
	}
	lck_mtx_unlock(g_ufs5.char_mtx);
}

static void
ufs5_register_os_nodes(void)
{
	g_ufs5.bnode_os = devfs_make_node(makedev((uint32_t)g_ufs5.bmajor, 1u), DEVFS_BLOCK,
	    UID_ROOT, GID_WHEEL, 0440, "ufs_unixnu_os");
	g_ufs5.cnode_os = devfs_make_node(makedev((uint32_t)g_ufs5.cmajor, 1u), DEVFS_CHAR,
	    UID_ROOT, GID_WHEEL, 0440, "rufs_unixnu_os");
	if (g_ufs5.bnode_os == NULL || g_ufs5.cnode_os == NULL) {
		ufs5_log_fmt("UFS5-SHNGROOT: devfs nodes for unixnu_os failed\n");
		if (g_ufs5.bnode_os != NULL) {
			devfs_remove(g_ufs5.bnode_os);
			g_ufs5.bnode_os = NULL;
		}
		if (g_ufs5.cnode_os != NULL) {
			devfs_remove(g_ufs5.cnode_os);
			g_ufs5.cnode_os = NULL;
		}
		g_ufs5.os_valid = FALSE;
	}
}

/* Freestanding strstr (the kernel has none). */
static const char *
ufs5_find(const char *hay, const char *needle)
{
	size_t nl = strlen(needle);

	for (; *hay != '\0'; hay++) {
		if (strncmp(hay, needle, nl) == 0) {
			return hay;
		}
	}
	return NULL;
}

/* Copy the string value following <key>NAME</key> into out (printable ASCII only). */
static void
ufs5_plist_string(const char *buf, const char *key, char *out, size_t out_sz)
{
	const char *p = ufs5_find(buf, key);
	size_t n = 0u;

	out[0] = '\0';
	if (p == NULL) {
		return;
	}
	p = ufs5_find(p, "<string>");
	if (p == NULL) {
		return;
	}
	p += 8;
	while (*p != '\0' && *p != '<' && n + 1u < out_sz) {
		out[n++] = (*p >= 0x20 && *p < 0x7f) ? *p : '?';
		p++;
	}
	out[n] = '\0';
}

/*
 * ufs5_apfs=1: strictly read-only live APFS mount of /dev/ufs_unixnu_os on a
 * devfs directory (the mockfs root has no /mnt), read SystemVersion.plist,
 * prove FWRITE opens fail with EROFS, then unmount again so the controller
 * can be quiesced afterwards.  Never fatal.
 */
static void
ufs5_apfs_selftest(void)
{
	static const char devname[] = "/dev/ufs_unixnu_os";
	vfs_context_t ctx = vfs_context_kernel();
	void *anchor;
	vnode_t vp = NULLVP;
	char *buf;
	char line[256];
	char ver[40];
	char bld[40];
	int mrc, orc, rrc = -1, wrc;
	int resid = 0;
	uint32_t bytes = 0u;
	uint32_t crc = 0u;

	buf = (char *)IOMallocAligned(UFS5_HW_PAGE_BYTES, UFS5_HW_PAGE_BYTES);
	if (buf == NULL) {
		ufs5_log_fmt("UFS5-APFS: alloc failed\n");
		return;
	}
	memset(buf, 0, UFS5_HW_PAGE_BYTES);

	anchor = devfs_make_node(g_ufs5.cdev, DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0440,
	    "ufs5_mnt/anchor");
	mrc = kernel_mount("apfs", NULLVP, NULLVP, UFS5_APFS_MNT_DIR, (void *)(uintptr_t)devname,
	    0, MNT_RDONLY | MNT_DONTBROWSE, UFS5_KERNEL_MOUNT_NOAUTH, ctx);
	if (mrc != 0) {
		snprintf(line, sizeof(line), "UFS5-APFS: mount=%d dev=%s\n", mrc, devname);
		ufs5_log_fmt(line);
		goto out;
	}

	orc = vnode_open(UFS5_APFS_PLIST, FREAD, 0, 0, &vp, ctx);
	if (orc == 0) {
		rrc = vn_rdwr(UIO_READ, vp, (caddr_t)buf, 1023, 0, UIO_SYSSPACE, IO_NOCACHE,
		    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
		if (rrc == 0 && resid >= 0 && resid <= 1023) {
			bytes = (uint32_t)(1023 - resid);
			crc = ufs5_crc32_ieee(buf, bytes);
		}
		(void)vnode_close(vp, FREAD, ctx);
	}
	snprintf(line, sizeof(line),
	    "UFS5-APFS: mount=%d dev=%s open=%d rd=%d bytes=%u crc32=0x%08x\n",
	    mrc, devname, orc, rrc, bytes, crc);
	ufs5_log_fmt(line);
	if (bytes != 0u) {
		buf[bytes] = '\0';
		ufs5_plist_string(buf, "ProductBuildVersion", bld, sizeof(bld));
		ufs5_plist_string(buf, "ProductVersion", ver, sizeof(ver));
		snprintf(line, sizeof(line), "UFS5-APFS: ProductBuildVersion=%s ProductVersion=%s\n",
		    bld, ver);
		ufs5_log_fmt(line);
	}

	vp = NULLVP;
	wrc = vnode_open(UFS5_APFS_PLIST, FWRITE, 0, 0, &vp, ctx);
	if (wrc == 0 && vp != NULLVP) {
		(void)vnode_close(vp, FWRITE, ctx);
	}
	snprintf(line, sizeof(line), "UFS5-APFS: ro_write_check=%d\n", wrc);
	ufs5_log_fmt(line);

	vp = NULLVP;
	{
		int urc = vnode_lookup(UFS5_APFS_MNT_DIR, 0, &vp, ctx);

		if (urc == 0) {
			fsid_t fsid = vfs_statfs(vnode_mount(vp))->f_fsid;

			vnode_put(vp);
			urc = vfs_unmountbyfsid(&fsid, MNT_FORCE, ctx);
		}
		snprintf(line, sizeof(line), "UFS5-APFS: unmount=%d\n", urc);
		ufs5_log_fmt(line);
		if (urc == 0 && anchor != NULL) {
			devfs_remove(anchor);
		}
	}
out:
	IOFreeAligned(buf, UFS5_HW_PAGE_BYTES);
}

static boolean_t
ufs5_d0_name_eq8(const uint8_t entry_id[8], const char *name)
{
	size_t i = 0u;

	for (; i < 8u && name[i] != '\0'; i++) {
		if ((char)entry_id[i] != name[i]) {
			return FALSE;
		}
	}
	if (name[i] != '\0') {
		return FALSE;
	}
	for (; i < 8u; i++) {
		if (entry_id[i] != 0u) {
			return FALSE;
		}
	}
	return TRUE;
}

static void
ufs5_d0_copy_tag8(char out[9], const uint8_t id[8])
{
	for (size_t i = 0u; i < 8u; i++) {
		uint8_t c = id[i];

		out[i] = (c >= 0x20u && c < 0x7fu) ? (char)c : ((c == 0u) ? '\0' : '?');
		if (c == 0u) {
			for (size_t j = i + 1u; j < 9u; j++) {
				out[j] = '\0';
			}
			return;
		}
	}
	out[8] = '\0';
}

static void
ufs5_d0_probe_smmu_disp(void)
{
	static const uint16_t targets[6] = { 0x400u, 0x401u, 0x402u, 0x15a3u, 0x15a4u, 0x123u };
	char line[256];
	uint32_t scr0 = g_ufs5.smmu.info.scr0;
	uint32_t num_smrs = g_ufs5.smmu.info.num_smrs;
	uint32_t num_cbs = g_ufs5.smmu.info.num_cbs;
	uint32_t page_sz = g_ufs5.smmu.info.page_size;
	uint32_t global_pgs = g_ufs5.smmu.info.global_pages;
	uint32_t s_mask = (scr0 & UFS5_SMMU_SCR0_EXIDENABLE) ? 0xffffu : 0x7fffu;
	uint32_t valid_cnt = 0u;
	uint32_t matched_cnt = 0u;

	if (g_ufs5.smmu_va == 0u) {
		return;
	}
	for (uint32_t n = 0u; n < num_smrs && UFS5_SMMU_SMR(n) < 0xc00u; n++) {
		uint32_t smr = ufs5_mmio_rd32(g_ufs5.smmu_va, UFS5_SMMU_PHYS, UFS5_SMMU_SMR(n));
		uint32_t stream, mask, s2cr;

		if ((smr & UFS5_SMMU_SMR_VALID) == 0u) {
			continue;
		}
		valid_cnt++;
		stream = smr & s_mask;
		mask = (smr >> 16) & s_mask;
		for (uint32_t t = 0u; t < 6u; t++) {
			uint32_t sid = targets[t];
			uint32_t s2cr_type, cb = 0u, cb_sctlr = 0u, cb_fsr = 0u;
			uint64_t cb_ttbr0 = 0ULL;

			if (((stream ^ sid) & ~mask) != 0u) {
				continue;
			}
			matched_cnt++;
			s2cr = ufs5_mmio_rd32(g_ufs5.smmu_va, UFS5_SMMU_PHYS, UFS5_SMMU_S2CR(n));
			s2cr_type = (s2cr & UFS5_SMMU_S2CR_TYPE_MASK) >> UFS5_SMMU_S2CR_TYPE_SHIFT;
			if (s2cr_type == UFS5_SMMU_S2CR_TYPE_TRANS) {
				cb = s2cr & 0xffu;
				if (cb < num_cbs && page_sz != 0u) {
					uint32_t cb_off = (global_pgs + cb) * page_sz;
					uint32_t lo, hi;

					cb_sctlr = ufs5_mmio_rd32(g_ufs5.smmu_va, UFS5_SMMU_PHYS,
					    cb_off + UFS5_SMMU_CB_SCTLR);
					cb_fsr = ufs5_mmio_rd32(g_ufs5.smmu_va, UFS5_SMMU_PHYS,
					    cb_off + UFS5_SMMU_CB_FSR);
					lo = ufs5_mmio_rd32(g_ufs5.smmu_va, UFS5_SMMU_PHYS,
					    cb_off + UFS5_SMMU_CB_TTBR0_LO);
					hi = ufs5_mmio_rd32(g_ufs5.smmu_va, UFS5_SMMU_PHYS,
					    cb_off + UFS5_SMMU_CB_TTBR0_HI);
					cb_ttbr0 = ((uint64_t)hi << 32) | lo;
				}
			}
			snprintf(line, sizeof(line),
			    "DISP-D0-SMMU: sid=0x%x idx=%u smr=0x%x s2cr=0x%x cb=%u sctlr=0x%x ttbr0=0x%llx fsr=0x%x\n",
			    sid, n, smr, s2cr, cb, cb_sctlr, (unsigned long long)cb_ttbr0, cb_fsr);
			ufs5_log_fmt(line);
			break;
		}
	}
	snprintf(line, sizeof(line), "DISP-D0-SMMU: total_valid=%u matched=%u\n", valid_cnt, matched_cnt);
	ufs5_log_fmt(line);
}

static void
ufs5_d0_probe_splash(void)
{
	static const uint32_t hdr_offs[3] = { 0x0u, 0x34000u, 0x800000u };
	const uint64_t splash_pa = UINT64_C(0xf8c60000);
	const uint32_t splash_sz = 0x2b00000u;
	const uint64_t dd_pa = UINT64_C(0x82488000);
	vm_offset_t splash_va = ml_io_map_wcomb((vm_offset_t)splash_pa, splash_sz);
	vm_offset_t dd_va = ml_io_map_wcomb((vm_offset_t)dd_pa, 0x1000u);
	uint8_t wbuf[64];
	uint32_t p8_w[4];
	uint32_t nz = 0u, p8_nz = 0u;
	uint64_t first_pa = 0ULL, last_pa = 0ULL, p8_first = 0ULL, p8_last = 0ULL;
	char line[256];

	for (uint32_t i = 0u; i < 4u; i++) {
		p8_w[i] = 0u;
	}
	if (splash_va != 0u) {
		for (uint32_t h = 0u; h < 3u; h++) {
			uint32_t w[8];

			ufs5_dma_copy_from(wbuf,
			    (const uint8_t *)(uintptr_t)(splash_va + hdr_offs[h]), 32u);
			for (uint32_t i = 0u; i < 8u; i++) {
				w[i] = ufs5_rd_le32(wbuf + i * 4u);
			}
			snprintf(line, sizeof(line),
			    "DISP-D0-SPLASH-HDR: pa=0x%llx w=0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x\n",
			    (unsigned long long)(splash_pa + hdr_offs[h]),
			    w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
			ufs5_log_fmt(line);
		}
		{
			uint32_t tbl[32];

			for (uint32_t row = 0u; row < 4u; row++) {
				uint32_t base_off = row * 32u;

				ufs5_dma_copy_from(wbuf,
				    (const uint8_t *)(uintptr_t)(splash_va + base_off), 32u);
				for (uint32_t i = 0u; i < 8u; i++) {
					tbl[row * 8u + i] = ufs5_rd_le32(wbuf + i * 4u);
				}
				snprintf(line, sizeof(line),
				    "DISP-D0-HFI-TBL: off=0x%02x w=0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x\n",
				    base_off, tbl[row * 8u + 0u], tbl[row * 8u + 1u],
				    tbl[row * 8u + 2u], tbl[row * 8u + 3u],
				    tbl[row * 8u + 4u], tbl[row * 8u + 5u],
				    tbl[row * 8u + 6u], tbl[row * 8u + 7u]);
				ufs5_log_fmt(line);
			}
			/* res_entry_hdr at +0x14 (uint32 words 5..10): ver, type, id, addr_hi, addr_lo, size */
			if (tbl[8] == 0u && tbl[9] >= 0x88c60000u && tbl[9] < 0x89460000u) {
				uint32_t vq_delta = tbl[9] - 0x88c60000u;

				if (vq_delta + 64u <= 0x800000u) {
					uint32_t vw[16];

					ufs5_dma_copy_from(wbuf,
					    (const uint8_t *)(uintptr_t)(splash_va + vq_delta), 64u);
					for (uint32_t i = 0u; i < 16u; i++) {
						vw[i] = ufs5_rd_le32(wbuf + i * 4u);
					}
					snprintf(line, sizeof(line),
					    "DISP-D0-HFI-VQ: iova=0x%x pa=0x%llx w0=0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x\n",
					    tbl[9], (unsigned long long)(splash_pa + vq_delta),
					    vw[0], vw[1], vw[2], vw[3], vw[4], vw[5], vw[6], vw[7]);
					ufs5_log_fmt(line);
					snprintf(line, sizeof(line),
					    "DISP-D0-HFI-VQ: iova=0x%x w8=0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x\n",
					    tbl[9], vw[8], vw[9], vw[10], vw[11], vw[12], vw[13], vw[14], vw[15]);
					ufs5_log_fmt(line);
				}
			}
		}
		for (uint32_t off = 0u; off < splash_sz; off += 0x40000u) {
			uint32_t any = 0u;

			ufs5_dma_copy_from(wbuf,
			    (const uint8_t *)(uintptr_t)(splash_va + off), 64u);
			for (uint32_t i = 0u; i < 16u; i++) {
				if (ufs5_rd_le32(wbuf + i * 4u) != 0u) {
					any = 1u;
					break;
				}
			}
			if (any != 0u) {
				uint64_t pa = splash_pa + off;

				if (nz == 0u) {
					first_pa = pa;
				}
				last_pa = pa;
				nz++;
				if (off >= 0x800000u) {
					if (p8_nz == 0u) {
						p8_first = pa;
						for (uint32_t i = 0u; i < 4u; i++) {
							p8_w[i] = ufs5_rd_le32(wbuf + i * 4u);
						}
					}
					p8_last = pa;
					p8_nz++;
				}
			}
		}
		snprintf(line, sizeof(line),
		    "DISP-D0-SPLASH: nz=%u first=0x%llx last=0x%llx post8m_nz=%u p8_first=0x%llx p8_last=0x%llx w=0x%08x,0x%08x,0x%08x,0x%08x\n",
		    nz, (unsigned long long)first_pa, (unsigned long long)last_pa,
		    p8_nz, (unsigned long long)p8_first, (unsigned long long)p8_last,
		    p8_w[0], p8_w[1], p8_w[2], p8_w[3]);
		ufs5_log_fmt(line);
	}
	if (dd_va != 0u) {
		uint32_t w[8];

		ufs5_dma_copy_from(wbuf, (const uint8_t *)(uintptr_t)dd_va, 32u);
		for (uint32_t i = 0u; i < 8u; i++) {
			w[i] = ufs5_rd_le32(wbuf + i * 4u);
		}
		snprintf(line, sizeof(line),
		    "DISP-D0-SPLASH-HDR: pa=0x%llx w=0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x\n",
		    (unsigned long long)dd_pa, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
		ufs5_log_fmt(line);
	}
}

static void
ufs5_d0_scan_smem_part(vm_offset_t smem_va, uint32_t p_off, uint32_t p_sz,
    uint16_t host0, uint16_t host1, uint32_t cacheline)
{
	uint8_t hdr[32];
	uint8_t ent[16];
	uint8_t item_buf[64];
	uint32_t free_uncached, free_cached, at;
	char line[256];

	ufs5_dma_copy_from(hdr, (const uint8_t *)(uintptr_t)(smem_va + p_off), sizeof(hdr));
	if (hdr[0] != '$' || hdr[1] != 'P' || hdr[2] != 'R' || hdr[3] != 'T') {
		return;
	}
	if (ufs5_rd_le32(hdr + 8u) != p_sz) {
		return;
	}
	free_uncached = ufs5_rd_le32(hdr + 12u);
	free_cached = ufs5_rd_le32(hdr + 16u);
	if (free_uncached > p_sz || free_cached > p_sz) {
		return;
	}
	snprintf(line, sizeof(line),
	    "DISP-D0-SMEM-PRT: host=(0x%x,0x%x) off=0x%x sz=0x%x uncached=0x%x cached=0x%x cl=%u\n",
	    host0, host1, p_off, p_sz, free_uncached, free_cached, cacheline);
	ufs5_log_fmt(line);

	/* Bottom uncached entries */
	at = 32u;
	for (uint32_t step = 0u; step < 512u && at + 16u <= free_uncached; step++) {
		uint16_t canary, item, pad_data, pad_hdr;
		uint32_t isz;

		ufs5_dma_copy_from(ent, (const uint8_t *)(uintptr_t)(smem_va + p_off + at), 16u);
		canary = ufs5_rd_le16(ent + 0u);
		item = ufs5_rd_le16(ent + 2u);
		isz = ufs5_rd_le32(ent + 4u);
		pad_data = ufs5_rd_le16(ent + 8u);
		pad_hdr = ufs5_rd_le16(ent + 10u);
		if (canary != 0xa5a5u || isz > p_sz || pad_data > isz ||
		    (uint64_t)at + 16u + pad_hdr + isz > free_uncached) {
			break;
		}
		if (item == 0x268u || item == 0x269u) {
			uint32_t dsz = isz - pad_data;
			uint32_t ioff = p_off + at + 16u + pad_hdr;
			uint32_t w[16];

			for (uint32_t k = 0u; k < 64u; k++) {
				item_buf[k] = 0u;
			}
			ufs5_dma_copy_from(item_buf, (const uint8_t *)(uintptr_t)(smem_va + ioff),
			    (dsz > 64u) ? 64u : dsz);
			for (uint32_t k = 0u; k < 16u; k++) {
				w[k] = ufs5_rd_le32(item_buf + k * 4u);
			}
			snprintf(line, sizeof(line),
			    "DISP-D0-SMP2P: part=(0x%x,0x%x) dir=u item=0x%x off=0x%x sz=%u w=0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x\n",
			    host0, host1, item, ioff, dsz, w[0], w[1], w[2], w[3], w[4], w[5]);
			ufs5_log_fmt(line);
			if (item == 0x269u) {
				snprintf(line, sizeof(line),
				    "DISP-D0-SMP2P-EXT: item=0x269 w6=0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x\n",
				    w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15]);
				ufs5_log_fmt(line);
			}
		}
		at += 16u + pad_hdr + isz;
	}

	/* Top cached entries */
	if (cacheline == 0u || (cacheline & (cacheline - 1u)) != 0u) {
		return;
	}
	uint32_t step_back = (16u + cacheline - 1u) & ~(cacheline - 1u);

	if (step_back > p_sz) {
		return;
	}
	at = p_sz - step_back;
	for (uint32_t step = 0u; step < 512u && at > free_cached && at < p_sz; step++) {
		uint16_t canary, item, pad_data;
		uint32_t isz;

		ufs5_dma_copy_from(ent, (const uint8_t *)(uintptr_t)(smem_va + p_off + at), 16u);
		canary = ufs5_rd_le16(ent + 0u);
		item = ufs5_rd_le16(ent + 2u);
		isz = ufs5_rd_le32(ent + 4u);
		pad_data = ufs5_rd_le16(ent + 8u);
		if (canary != 0xa5a5u || isz > at || pad_data > isz || at - isz < free_cached) {
			break;
		}
		if (item == 0x268u || item == 0x269u) {
			uint32_t dsz = isz - pad_data;
			uint32_t ioff = p_off + at - isz;
			uint32_t w[6];

			for (uint32_t k = 0u; k < 24u; k++) {
				item_buf[k] = 0u;
			}
			ufs5_dma_copy_from(item_buf, (const uint8_t *)(uintptr_t)(smem_va + ioff),
			    (dsz > 24u) ? 24u : dsz);
			for (uint32_t k = 0u; k < 6u; k++) {
				w[k] = ufs5_rd_le32(item_buf + k * 4u);
			}
			snprintf(line, sizeof(line),
			    "DISP-D0-SMP2P: part=(0x%x,0x%x) dir=c item=0x%x off=0x%x sz=%u w=0x%08x,0x%08x,0x%08x,0x%08x,0x%08x,0x%08x\n",
			    host0, host1, item, ioff, dsz, w[0], w[1], w[2], w[3], w[4], w[5]);
			ufs5_log_fmt(line);
		}
		if (isz + step_back > at) {
			break;
		}
		at -= isz + step_back;
	}
}

static void
ufs5_d0_probe_smem(void)
{
	const uint64_t smem_pa = UINT64_C(0x82700000);
	const uint32_t smem_sz = 0x400000u;
	vm_offset_t smem_va = ml_io_map_wcomb((vm_offset_t)smem_pa, smem_sz);
	uint8_t *toc;
	uint32_t ver, cnt;
	char line[256];

	if (smem_va == 0u) {
		return;
	}
	toc = (uint8_t *)IOMallocAligned(UFS5_HW_PAGE_BYTES, UFS5_HW_PAGE_BYTES);
	if (toc == NULL) {
		return;
	}
	ufs5_dma_copy_from(toc, (const uint8_t *)(uintptr_t)(smem_va + (smem_sz - 0x1000u)),
	    UFS5_HW_PAGE_BYTES);
	ver = ufs5_rd_le32(toc + 4u);
	cnt = ufs5_rd_le32(toc + 8u);
	snprintf(line, sizeof(line), "DISP-D0-SMEM: magic=%02x%02x%02x%02x ver=%u count=%u\n",
	    toc[0], toc[1], toc[2], toc[3], ver, cnt);
	ufs5_log_fmt(line);

	if (toc[0] == '$' && toc[1] == 'T' && toc[2] == 'O' && toc[3] == 'C' &&
	    ver == 1u && cnt <= 64u) {
		for (uint32_t i = 0u; i < cnt; i++) {
			const uint8_t *e = toc + 32u + i * 48u;
			uint32_t p_off = ufs5_rd_le32(e + 0u);
			uint32_t p_sz = ufs5_rd_le32(e + 4u);
			uint16_t h0 = ufs5_rd_le16(e + 12u);
			uint16_t h1 = ufs5_rd_le16(e + 14u);
			uint32_t cl = ufs5_rd_le32(e + 16u);

			if (p_off == 0u || p_sz < 32u || (uint64_t)p_off + p_sz > smem_sz - 0x1000u) {
				continue;
			}
			if ((h0 == 0u && h1 == 0x16u) || (h0 == 0x16u && h1 == 0u) ||
			    (h0 == 0xfffeu && h1 == 0xfffeu)) {
				ufs5_d0_scan_smem_part(smem_va, p_off, p_sz, h0, h1, cl);
			}
		}
	}
	IOFreeAligned(toc, UFS5_HW_PAGE_BYTES);
}

static void
ufs5_d0_probe_cmddb(void)
{
	static const char *const names[9] = {
		"ldob10", "ldob2", "ldob12", "ldob13",
		"mx.lvl", "cx.lvl", "mxc.lvl", "dcx.lvl", "disp0"
	};
	const uint64_t cdb_pa = UINT64_C(0x81c60000);
	const uint32_t cdb_sz = 0x20000u;
	vm_offset_t cdb_va = ml_io_map_wcomb((vm_offset_t)cdb_pa, cdb_sz);
	uint8_t *ram;
	uint32_t ver;
	boolean_t valid, found_ldo = FALSE;
	uint32_t vrm_printed = 0u;
	char line[256];

	if (cdb_va == 0u) {
		return;
	}
	ram = (uint8_t *)IOMallocAligned(cdb_sz, UFS5_HW_PAGE_BYTES);
	if (ram == NULL) {
		return;
	}
	ufs5_dma_copy_from(ram, (const uint8_t *)(uintptr_t)cdb_va, cdb_sz);
	ver = ufs5_rd_le32(ram + 0u);
	valid = (ram[4] == 0xdbu && ram[5] == 0x30u && ram[6] == 0x03u && ram[7] == 0x0cu) ? TRUE : FALSE;
	snprintf(line, sizeof(line),
	    "DISP-D0-CMDDB: ver=0x%x valid=%u magic=%02x%02x%02x%02x s0=%u:%u s1=%u:%u s2=%u:%u s3=%u:%u\n",
	    ver, valid ? 1u : 0u, ram[4], ram[5], ram[6], ram[7],
	    ufs5_rd_le16(ram + 8u), ufs5_rd_le16(ram + 14u),
	    ufs5_rd_le16(ram + 24u), ufs5_rd_le16(ram + 30u),
	    ufs5_rd_le16(ram + 40u), ufs5_rd_le16(ram + 46u),
	    ufs5_rd_le16(ram + 56u), ufs5_rd_le16(ram + 62u));
	ufs5_log_fmt(line);

	if (valid) {
		const uint32_t hdr_bytes = 144u;
		const uint8_t *data = ram + hdr_bytes;
		const uint32_t data_max = cdb_sz - hdr_bytes;

		for (uint32_t q = 0u; q < 9u; q++) {
			uint32_t addr = 0u, found_len = 0u;
			uint16_t sid = 0u;

			for (uint32_t s = 0u; s < 8u; s++) {
				const uint8_t *sp = ram + 8u + s * 16u;
				uint16_t id = ufs5_rd_le16(sp + 0u);
				uint16_t hoff = ufs5_rd_le16(sp + 2u);
				uint16_t cnt = ufs5_rd_le16(sp + 6u);

				if (id == 0u || cnt > 512u ||
				    (uint64_t)hoff + (uint64_t)cnt * 24u > data_max) {
					continue;
				}
				for (uint32_t i = 0u; i < cnt; i++) {
					const uint8_t *ep = data + hoff + i * 24u;

					if (ufs5_d0_name_eq8(ep, names[q])) {
						addr = ufs5_rd_le32(ep + 16u);
						found_len = ufs5_rd_le16(ep + 20u);
						sid = id;
						if (q < 4u) {
							found_ldo = TRUE;
						}
						break;
					}
				}
				if (addr != 0u) {
					break;
				}
			}
			snprintf(line, sizeof(line), "DISP-D0-CMDDB-RES: name=%s kind=%u addr=0x%x len=%u\n",
			    names[q], sid, addr, found_len);
			ufs5_log_fmt(line);
		}
		if (!found_ldo) {
			char tags[4][9];
			uint32_t addrs[4];
			uint32_t grp = 0u;

			for (uint32_t s = 0u; s < 8u && vrm_printed < 24u; s++) {
				const uint8_t *sp = ram + 8u + s * 16u;
				uint16_t id = ufs5_rd_le16(sp + 0u);
				uint16_t hoff = ufs5_rd_le16(sp + 2u);
				uint16_t cnt = ufs5_rd_le16(sp + 6u);

				if (id != 4u || cnt > 512u ||
				    (uint64_t)hoff + (uint64_t)cnt * 24u > data_max) {
					continue;
				}
				for (uint32_t i = 0u; i < cnt && vrm_printed < 24u; i++) {
					const uint8_t *ep = data + hoff + i * 24u;

					ufs5_d0_copy_tag8(tags[grp], ep);
					addrs[grp] = ufs5_rd_le32(ep + 16u);
					grp++;
					vrm_printed++;
					if (grp == 4u) {
						snprintf(line, sizeof(line),
						    "DISP-D0-CMDDB-VRM: %s=0x%x %s=0x%x %s=0x%x %s=0x%x\n",
						    tags[0], addrs[0], tags[1], addrs[1],
						    tags[2], addrs[2], tags[3], addrs[3]);
						ufs5_log_fmt(line);
						grp = 0u;
					}
				}
			}
			if (grp > 0u) {
				for (uint32_t k = grp; k < 4u; k++) {
					tags[k][0] = '-';
					tags[k][1] = '\0';
					addrs[k] = 0u;
				}
				snprintf(line, sizeof(line),
				    "DISP-D0-CMDDB-VRM: %s=0x%x %s=0x%x %s=0x%x %s=0x%x\n",
				    tags[0], addrs[0], tags[1], addrs[1],
				    tags[2], addrs[2], tags[3], addrs[3]);
				ufs5_log_fmt(line);
			}
		}
	}
	IOFreeAligned(ram, cdb_sz);
}

static void
ufs5_d0_probe_mmio(uint32_t mask)
{
	static const uint32_t gpios[9] = { 48u, 49u, 50u, 51u, 86u, 121u, 122u, 158u, 210u };
	vm_offset_t g86_va = 0u;
	uint32_t g86_cfg = 0u;
	char line[256];

	if ((mask & 0x01u) != 0u) {
		for (uint32_t i = 0u; i < 9u; i++) {
			uint64_t pa = UINT64_C(0x0f100000) + (uint64_t)gpios[i] * 0x1000ULL;
			vm_offset_t va;
			uint32_t cfg, inout;

			snprintf(line, sizeof(line), "DISP-D0-MMIO: probing tlmm_gpio%u pa=0x%llx\n",
			    gpios[i], (unsigned long long)pa);
			ufs5_log_fmt(line);
			va = ml_io_map((vm_offset_t)pa, 0x1000u);
			if (va == 0u) {
				ufs5_log_fmt("DISP-D0-MMIO: tlmm map failed\n");
				continue;
			}
			cfg = ufs5_mmio_rd32(va, pa, 0x0u);
			inout = ufs5_mmio_rd32(va, pa, 0x4u);
			snprintf(line, sizeof(line), "DISP-D0-MMIO: tlmm_gpio%u cfg=0x%x inout=0x%x\n",
			    gpios[i], cfg, inout);
			ufs5_log_fmt(line);
			if (gpios[i] == 86u) {
				g86_va = va;
				g86_cfg = cfg;
			}
		}
		if (g86_va != 0u) {
			uint32_t edges = 0u, hi = 0u, lo = 0u;
			uint32_t prev = ufs5_mmio_rd32(g86_va, UINT64_C(0x0f156000), 0x4u) & 1u;

			for (uint32_t s = 0u; s < 200u; s++) {
				uint32_t cur = ufs5_mmio_rd32(g86_va, UINT64_C(0x0f156000), 0x4u) & 1u;

				if (cur != 0u) {
					hi++;
				} else {
					lo++;
				}
				if (prev == 0u && cur == 1u) {
					edges++;
				}
				prev = cur;
				ufs5_udelay(100u);
			}
			snprintf(line, sizeof(line), "DISP-D0-TLMM-TE: gpio86 edges=%u hi=%u lo=%u cfg=0x%x\n",
			    edges, hi, lo, g86_cfg);
			ufs5_log_fmt(line);
		}
	}

	/* Binary-verified SoC MMIO read-only probe gated by bits 1..4 */
	{
		struct {
			const char *name;
			uint64_t pa;
			uint32_t sz;
			uint32_t off[4];
			uint32_t n;
		} const targets[4] = {
			{ "ipcc", UINT64_C(0x01106000), 0x1000u, { 0x08u, 0x10u, 0x0u, 0x0u }, 2u },
			{ "swi_dev0", UINT64_C(0x09c61000), 0x1000u, { 0x08u, 0x0cu, 0x10u, 0x14u }, 4u },
			{ "swi_collapse", UINT64_C(0x09c61000), 0x1000u, { 0x18u, 0x0u, 0x0u, 0x0u }, 1u },
			{ "spmi_v8", UINT64_C(0x0c400000), 0x1000u, { 0x00u, 0x04u, 0x0u, 0x0u }, 2u },
		};
		for (uint32_t t = 0u; t < 4u; t++) {
			vm_offset_t va;
			uint32_t v[4];

			if ((mask & (1u << (t + 1u))) == 0u) {
				continue;
			}
			snprintf(line, sizeof(line), "DISP-D0-MMIO: probing %s pa=0x%llx\n",
			    targets[t].name, (unsigned long long)targets[t].pa);
			ufs5_log_fmt(line);
			va = ml_io_map((vm_offset_t)targets[t].pa, targets[t].sz);
			if (va == 0u) {
				snprintf(line, sizeof(line), "DISP-D0-MMIO: %s map failed\n",
				    targets[t].name);
				ufs5_log_fmt(line);
				continue;
			}
			for (uint32_t j = 0u; j < 4u; j++) {
				v[j] = (j < targets[t].n) ?
				    ufs5_mmio_rd32(va, targets[t].pa, targets[t].off[j]) : 0u;
			}
			snprintf(line, sizeof(line),
			    "DISP-D0-MMIO: %s n=%u val=0x%x,0x%x,0x%x,0x%x\n",
			    targets[t].name, targets[t].n, v[0], v[1], v[2], v[3]);
			ufs5_log_fmt(line);
		}
	}
}

static void
ufs5_d3a_buttons_run(void)
{
	uint32_t btn_arg = 0u;
	uint32_t wait_ms = 500u;
	char line[96];

	(void)PE_parse_boot_argn("venice_buttons_probe", &btn_arg, sizeof(btn_arg));
	if (btn_arg == 0u) {
		return;
	}
	if (PE_parse_boot_argn("buttons_wait_ms", &wait_ms, sizeof(wait_ms)) && wait_ms > 2000u) {
		wait_ms = 2000u;
	}
	ufs5_log_fmt("DISP-D3A-BTN: starting input+hid+board+buttons\n");
	hakios_input_init();
	hakios_hid_init();
	hakios_board_init();
	hakios_buttons_init();
	ufs5_log_fmt("DISP-D3A-BTN: init done\n");
	if (wait_ms > 0u) {
		IOSleep(wait_ms);
	}
	snprintf(line, sizeof(line), "DISP-D3A-BTN: wait done ms=%u\n", wait_ms);
	ufs5_log_fmt(line);
}

static void
ufs5_disp_d0_run(void)
{
	uint32_t disp_arg = 0u;
	uint32_t mmio_mask = 0u;
	uint32_t btn_arg = 0u;

	(void)PE_parse_boot_argn("disp_probe", &disp_arg, sizeof(disp_arg));
	(void)PE_parse_boot_argn("disp_mmio_mask", &mmio_mask, sizeof(mmio_mask));
	(void)PE_parse_boot_argn("venice_buttons_probe", &btn_arg, sizeof(btn_arg));
	if (disp_arg == 0u && mmio_mask == 0u && btn_arg == 0u) {
		return;
	}
	if (disp_arg != 0u) {
		PE_Video vinfo;
		char vline[192];
		int vrc;

		vinfo.v_baseAddr = 0ul;
		vinfo.v_rowBytes = 0ul;
		vinfo.v_width = 0ul;
		vinfo.v_height = 0ul;
		vinfo.v_depth = 0ul;
		vinfo.v_display = 0ul;
		vinfo.v_pixelFormat[0] = '\0';
		vinfo.v_offset = 0ul;
		vinfo.v_length = 0ul;
		vinfo.v_rotate = 0u;
		vinfo.v_scale = 0u;
		vinfo.reserved1[0] = 0;
		vinfo.reserved1[1] = 0;
		vinfo.reserved2 = 0l;
		vrc = PE_current_console(&vinfo);
		snprintf(vline, sizeof(vline),
		    "DISP-D0-VIDEO: rc=%d base=0x%lx w=%lu h=%lu rb=%lu depth=%lu disp=%lu\n",
		    vrc, vinfo.v_baseAddr, vinfo.v_width, vinfo.v_height,
		    vinfo.v_rowBytes, vinfo.v_depth, vinfo.v_display);
		ufs5_log_fmt(vline);
		ufs5_d0_probe_smmu_disp();
		ufs5_d0_probe_splash();
		ufs5_d0_probe_smem();
		ufs5_d0_probe_cmddb();
	}
	if (mmio_mask != 0u) {
		ufs5_d0_probe_mmio(mmio_mask);
	}
	if (btn_arg != 0u) {
		ufs5_d3a_buttons_run();
	}
}

static int
ufs5_log_write_cb(void *ctx, uint64_t part_lba, const void *buf, uint32_t block_count)
{
	const struct ufs5_gpt_part *part = (const struct ufs5_gpt_part *)ctx;
	int err = ufs5_write_part_io(part, part_lba, block_count, buf);
	return (err == 0) ? 0 : -err;
}

static int
ufs5_log_sync_cb(void *ctx)
{
	(void)ctx;
	return ufs5_sync_cache_io();
}

static int
ufs5_log_write_quiesce_cb(void *ctx, uint64_t part_lba, const void *buf, uint32_t block_count)
{
	const struct ufs5_gpt_part *part = (const struct ufs5_gpt_part *)ctx;
	const uint8_t *in = (const uint8_t *)buf;
	struct ufs5_dma_seg *sg_segs = g_ufs5.slot_sg_segs[0];
	size_t nsegs = 0u;
	size_t total_bytes;

	if (!g_ufs5.log_enabled || !g_ufs5.rw_enabled || !g_ufs5.log_valid ||
	    !g_ufs5.hc.switched_in || g_ufs5.hc.quiesced ||
	    part != &g_ufs5.unixnu_log || !ufs5_hklog_armed(&g_ufs5.hc, 0u) ||
	    buf == NULL || !ufs5_log_request_at(part, g_ufs5.unixnu_log.first_lba,
	        part_lba, block_count)) {
		return -EROFS;
	}
	total_bytes = (size_t)block_count * UFS5_BLOCK_BYTES;
	if (!g_ufs5.using_low_dma &&
	    block_count <= UFS5_MAX_XFER_BYTES / UFS5_BLOCK_BYTES &&
	    ufs5_build_segs_from_va((void *)(uintptr_t)in, total_bytes, 64u,
	        sg_segs, UFS5_PRDT_MAX_ENTRIES, &nsegs)) {
		return ufs5_hc_write_blocks_sg_slot(&g_ufs5.hc, 0u, 0u,
		    part->first_lba + part_lba, block_count, sg_segs, nsegs, false);
	}
	struct ufs5_slot_bounce *sb = &g_ufs5.slot_bounce[0];
	if (sb->va == NULL || sb->blocks == 0u) {
		return -EIO;
	}
	for (uint32_t done = 0u; done < block_count;) {
		uint32_t n = block_count - done;
		size_t chunk_bytes;
		int rc;

		if (n > sb->blocks) {
			n = sb->blocks;
		}
		chunk_bytes = (size_t)n * UFS5_BLOCK_BYTES;
		if (g_ufs5.using_low_dma) {
			ufs5_dma_copy_to(sb->va,
			    in + (size_t)done * UFS5_BLOCK_BYTES, chunk_bytes);
		} else {
			memcpy(sb->va,
			    in + (size_t)done * UFS5_BLOCK_BYTES, chunk_bytes);
		}
		if (!g_ufs5.using_low_dma && sb->nsegs > 0u) {
			size_t use_nsegs = 0u;

			rc = ufs5_fastio_slice_segs(sb->segs, sb->nsegs,
			    chunk_bytes, sg_segs, UFS5_PRDT_MAX_ENTRIES, &use_nsegs);
			if (rc != 0) {
				return -EIO;
			}
			rc = ufs5_hc_write_blocks_sg_slot(&g_ufs5.hc, 0u, 0u,
			    part->first_lba + part_lba + done, n, sg_segs, use_nsegs, false);
		} else {
			struct ufs5_dma_seg seg;
			seg.va = sb->va;
			seg.pa = sb->pa;
			seg.len = (uint32_t)chunk_bytes;
			rc = ufs5_hc_write_blocks_sg_slot(&g_ufs5.hc, 0u, 0u,
			    part->first_lba + part_lba + done, n, &seg, 1u, false);
		}
		if (rc != 0) {
			return rc;
		}
		done += n;
	}
	return 0;
}

static int
ufs5_log_sync_quiesce_cb(void *ctx)
{
	(void)ctx;
	return ufs5_hc_sync_cache10_slot(&g_ufs5.hc, 0u, 0u);
}

static void
ufs5_flush_live_log_quiesce_slot0(void)
{
	if (!g_ufs5.log_enabled || !g_ufs5.rw_enabled || !g_ufs5.log_valid ||
	    !g_ufs5.hc.switched_in || g_ufs5.hc.quiesced ||
	    !ufs5_hklog_armed(&g_ufs5.hc, 0u) ||
	    g_ufs5.log_stage_va == NULL || g_ufs5.log_sb_va == NULL ||
	    g_ufs5.log_batch_va == NULL) {
		return;
	}
	for (uint32_t iter = 0u; iter < 4u; iter++) {
		size_t got = ufs5_hklog_pull_live(&g_ufs5.hklog, &loader_live,
		    g_ufs5.log_stage_va, UFS5_LOG_STAGE_BYTES);
		if (got == 0u && iter > 0u) {
			break;
		}
		if (ufs5_hklog_flush_bytes(&g_ufs5.hklog, g_ufs5.log_stage_va, got,
		        ufs5_log_write_quiesce_cb, ufs5_log_sync_quiesce_cb,
		        &g_ufs5.unixnu_log, g_ufs5.log_sb_va, g_ufs5.log_batch_va,
		        UFS5_LOG_BATCH_BLOCKS) != 0) {
			break;
		}
		if (got < UFS5_LOG_STAGE_BYTES) {
			break;
		}
	}
}

static void
ufs5_flush_live_log(boolean_t force_sb)
{
	if (!g_ufs5.log_enabled || !g_ufs5.rw_enabled || !g_ufs5.log_valid || !g_ufs5.ready || g_ufs5.quiesced ||
	    g_ufs5.log_stage_va == NULL || g_ufs5.log_sb_va == NULL ||
	    g_ufs5.log_batch_va == NULL) {
		return;
	}
	for (uint32_t iter = 0u; iter < 32u; iter++) {
		size_t got = ufs5_hklog_pull_live(&g_ufs5.hklog, &loader_live,
		    g_ufs5.log_stage_va, UFS5_LOG_STAGE_BYTES);
		if (got == 0u && !(force_sb && iter == 0u)) {
			break;
		}
		if (ufs5_hklog_flush_bytes(&g_ufs5.hklog, g_ufs5.log_stage_va, got,
		        ufs5_log_write_cb, ufs5_log_sync_cb, &g_ufs5.unixnu_log,
		        g_ufs5.log_sb_va, g_ufs5.log_batch_va, UFS5_LOG_BATCH_BLOCKS) != 0) {
			break;
		}
		if (got < UFS5_LOG_STAGE_BYTES) {
			break;
		}
	}
}

#include "read_test.inc"
#include "data_live.inc"

static void
ufs5_apfs_rw_try_mount(void)
{
	static const char rw_devname[] = "/dev/ufs_unixnu_rw";
	vfs_context_t ctx = vfs_context_kernel();
	char line[160];
	int mrc;

	if (g_ufs5.apfs_rw_attempted || !g_ufs5.rw_enabled || !g_ufs5.rw_valid ||
	    !g_ufs5.ready || g_ufs5.quiesced) {
		return;
	}
	g_ufs5.apfs_rw_attempted = TRUE;
	if (g_ufs5.rw_anchor == NULL) {
		g_ufs5.rw_anchor = devfs_make_node(g_ufs5.cdev, DEVFS_CHAR,
		    UID_ROOT, GID_WHEEL, 0440, "ufs5_rw/anchor");
	}
	mrc = kernel_mount("apfs", NULLVP, NULLVP, UFS5_APFS_RW_MNT_DIR,
	    (void *)(uintptr_t)rw_devname, 0, MNT_RDONLY | MNT_DONTBROWSE,
	    UFS5_KERNEL_MOUNT_NOAUTH, ctx);
	snprintf(line, sizeof(line), "VENICE-UFS5-RW: apfs_rw_mount rc=%d\n", mrc);
	ufs5_log_fmt(line);
	venice_apfs_read_test(ctx, mrc);

}

static void
ufs5_log_thread_entry(void *param, wait_result_t wr)
{
	uint32_t elapsed_ms = 0u;

	(void)param;
	(void)wr;

	while (__atomic_load_n(&g_ufs5.log_stop, __ATOMIC_ACQUIRE) == 0u &&
	    !__atomic_load_n(&g_ufs5.quiesced, __ATOMIC_ACQUIRE)) {
		for (uint32_t s = 0u; s < 20u; s++) {
			if (__atomic_load_n(&g_ufs5.log_stop, __ATOMIC_ACQUIRE) != 0u ||
			    __atomic_load_n(&g_ufs5.quiesced, __ATOMIC_ACQUIRE)) {
				break;
			}
			IOSleep(100u);
			elapsed_ms += 100u;
		}
		if (__atomic_load_n(&g_ufs5.log_stop, __ATOMIC_ACQUIRE) != 0u ||
		    __atomic_load_n(&g_ufs5.quiesced, __ATOMIC_ACQUIRE)) {
			break;
		}

		ufs5_flush_live_log(FALSE);

		if (elapsed_ms >= 5000u && !g_ufs5.apfs_rw_attempted) {
			ufs5_apfs_rw_try_mount();
			if (!g_ufs5.log_enabled) break;
		}
	}

	__atomic_store_n(&g_ufs5.log_thread_exited, 1u, __ATOMIC_RELEASE);
	(void)thread_terminate(current_thread());
}

#include "ufs5_ab_order.h"

static void
ufs5_setup_rw_and_log(void)
{
	uint32_t rw_arg = 0u;
	uint32_t log_arg = 0u;
	uint32_t hklog_off_arg = (uint32_t)UFS5_LOG_OFFSET_BLOCKS;
	uint32_t rw_off_arg = (uint32_t)UFS5_RW_OFFSET_BLOCKS;
	uint64_t rw_first, win_first, win_end;
	char line[256];
	int rc;

	rw_arg = ufs5_boot_arg_u32_def("ufs5_rw", UFS5_DEFAULT_RW);
	log_arg = ufs5_boot_arg_u32_def("ufs5_log", UFS5_DEFAULT_LOG);
	(void)PE_parse_boot_argn("ufs5_hklog_off", &hklog_off_arg, sizeof(hklog_off_arg));
	(void)PE_parse_boot_argn("ufs5_rw_off", &rw_off_arg, sizeof(rw_off_arg));
	if (rw_arg == 0u || !g_ufs5.unixnu.valid) {
		return;
	}
	if (!ufs5_unixnu_layout(g_ufs5.disk, &g_ufs5.unixnu)) {
		ufs5_log_fmt("VENICE-UFS5-RW: unsupported GPT layout, writes disabled\n");
		return;
	}
	if (!ufs5_hklog_rw_offsets_valid((uint64_t)hklog_off_arg, (uint64_t)rw_off_arg)) {
		snprintf(line, sizeof(line),
		    "VENICE-UFS5-RW: invalid sda37 offsets hklog_off=%u rw_off=%u, writes disabled\n",
		    hklog_off_arg, rw_off_arg);
		ufs5_log_fmt(line);
		return;
	}
	rw_first = VENICE_UNIXNU_FIRST + (uint64_t)rw_off_arg;
	win_first = VENICE_UNIXNU_FIRST + (uint64_t)hklog_off_arg;
	win_end = win_first + UFS5_LOG_NUM_BLOCKS;

	/* Keep the historical device paths for the firmware loader. */
	g_ufs5.unixnu_rw = g_ufs5.unixnu;
	g_ufs5.unixnu_rw.first_lba = rw_first;
	g_ufs5.unixnu_rw.num_blocks = UFS5_RW_NUM_BLOCKS;
	g_ufs5.unixnu_rw.last_lba = rw_first + UFS5_RW_NUM_BLOCKS - 1u;
	g_ufs5.rw_valid = TRUE;
	g_ufs5.rw_enabled = TRUE;
	g_ufs5.bnode_rw = devfs_make_node(makedev((uint32_t)g_ufs5.bmajor, 2u),
	    DEVFS_BLOCK, UID_ROOT, GID_WHEEL, 0440, "ufs_unixnu_rw");
	g_ufs5.cnode_rw = devfs_make_node(makedev((uint32_t)g_ufs5.cmajor, 2u),
	    DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0440, "rufs_unixnu_rw");
	if (g_ufs5.bnode_rw == NULL || g_ufs5.cnode_rw == NULL) {
		ufs5_log_fmt("VENICE-UFS5-RW: firmware devfs node creation failed\n");
	}

	g_ufs5.unixnu_log = g_ufs5.unixnu;
	g_ufs5.unixnu_log.first_lba = win_first;
	g_ufs5.unixnu_log.num_blocks = UFS5_LOG_NUM_BLOCKS;
	g_ufs5.unixnu_log.last_lba = win_end - 1u;
	g_ufs5.log_valid = TRUE;
	if (log_arg == 0u || !g_ufs5.os_valid ||
	    !ufs5_hklog_os_separate_at(&g_ufs5.unixnu_os, win_first) ||
	    !ufs5_hklog_os_separate_at(&g_ufs5.unixnu_os, rw_first)) {
		ufs5_log_fmt("VENICE-UFS5-RW: HKLOG writes disabled, firmware read-only\n");
		goto mount_firmware;
	}
	g_ufs5.log_stage_va = (uint8_t *)IOMallocAligned(UFS5_LOG_STAGE_BYTES, UFS5_HW_PAGE_BYTES);
	g_ufs5.log_batch_va = (uint8_t *)IOMallocAligned(
	    UFS5_LOG_BATCH_BLOCKS * UFS5_BLOCK_BYTES, UFS5_HW_PAGE_BYTES);
	g_ufs5.log_sb_va = (uint8_t *)IOMallocAligned(UFS5_BLOCK_BYTES, UFS5_BLOCK_BYTES);
	if (g_ufs5.log_stage_va == NULL || g_ufs5.log_batch_va == NULL ||
	    g_ufs5.log_sb_va == NULL) {
		ufs5_log_fmt("VENICE-UFS5-RW: log buffer alloc failed\n");
		goto mount_firmware;
	}
	rc = ufs5_hc_set_write_window(&g_ufs5.hc, 0u, win_first, win_end);
	if (rc != 0) {
		ufs5_log_fmt("VENICE-UFS5-RW: log window refused\n");
		goto mount_firmware;
	}
	g_ufs5.log_enabled = TRUE;

	/* 1-block (4 KiB) write + sync + readback CRC32 selftest on minor 3 blk 0. */
	for (uint32_t coh_try = 0u; coh_try < 2u; coh_try++) {
		uint8_t *wbuf = g_ufs5.log_sb_va;
		uint8_t *rbuf = (uint8_t *)g_ufs5.char_ram_va;
		uint32_t expected_crc, actual_crc;
		int werr, serr, rerr;

		memset(wbuf, 0, UFS5_BLOCK_BYTES);
		memcpy(wbuf, "HKSELFTEST-V1", 13u);
		ufs5_hklog_wr_le64(wbuf + 16u, mach_absolute_time());
		for (size_t i = 32u; i < UFS5_BLOCK_BYTES; i++) {
			wbuf[i] = (uint8_t)((i * 73u + 19u) & 0xffu);
		}
		expected_crc = ufs5_crc32_ieee(wbuf, UFS5_BLOCK_BYTES);

		lck_mtx_lock(g_ufs5.char_mtx);
		memset(rbuf, 0, UFS5_BLOCK_BYTES);
		werr = ufs5_write_part_io(&g_ufs5.unixnu_log, 0u, 1u, wbuf);
		serr = (werr == 0) ? ufs5_sync_cache_io() : werr;
		rerr = (serr == 0) ? ufs5_read_part_io(&g_ufs5.unixnu_log, 0u, 1u, rbuf) : serr;
		actual_crc = (rerr == 0) ? ufs5_crc32_ieee(rbuf, UFS5_BLOCK_BYTES) : 0u;
		rc = (werr == 0 && serr == 0 && rerr == 0 &&
		    actual_crc == expected_crc &&
		    memcmp(wbuf, rbuf, UFS5_BLOCK_BYTES) == 0) ? 0 : -1;
		lck_mtx_unlock(g_ufs5.char_mtx);

		if (rc == 0) {
			break;
		}
		if (coh_try == 0u && g_ufs5.coh_active) {
			g_ufs5.coh_active = FALSE;
			__atomic_store_n(&g_ufs5.hc.dma_coherent, false, __ATOMIC_RELEASE);
			ufs5_hc_data_set_coh_optin(false);
			ufs5_log_fmt("UFS5-COH: write selftest failed, fallback coh=0\n");
			continue;
		}
		snprintf(line, sizeof(line),
		    "VENICE-UFS5-RW: selftest=FAIL w=%d s=%d r=%d crc=(0x%08x,0x%08x)\n",
		    werr, serr, rerr, expected_crc, actual_crc);
		ufs5_log_fmt(line);
		goto disarm;
	}

	ufs5_hklog_state_init(&g_ufs5.hklog, mach_absolute_time());
	if (ufs5_hklog_flush_bytes(&g_ufs5.hklog, NULL, 0u, ufs5_log_write_cb,
	        ufs5_log_sync_cb, &g_ufs5.unixnu_log, g_ufs5.log_sb_va,
	        g_ufs5.log_batch_va, UFS5_LOG_BATCH_BLOCKS) != 0) {
		ufs5_log_fmt("VENICE-UFS5-RW: HKLOGV01 init write failed\n");
		goto disarm;
	}

	snprintf(line, sizeof(line),
	    "VENICE-UFS5-RW: selftest=PASS win=[%llu,%llu) rw_blocks=%llu log_blocks=%llu\n",
	    (unsigned long long)win_first, (unsigned long long)win_end,
	    (unsigned long long)UFS5_RW_NUM_BLOCKS,
	    (unsigned long long)UFS5_LOG_NUM_BLOCKS);
	ufs5_log_fmt(line);

	venice_data_live_init();
	goto mount_firmware;

disarm:
	g_ufs5.hc.write_window_enabled = false;
	g_ufs5.log_enabled = FALSE;
mount_firmware:
	g_ufs5.cnode_log = devfs_make_node(makedev((uint32_t)g_ufs5.cmajor, 3u),
	    DEVFS_CHAR, UID_ROOT, GID_WHEEL, g_ufs5.log_enabled ? 0660 : 0440, "rufs_unixnu_log");
	if (g_ufs5.cnode_log == NULL) ufs5_log_fmt("VENICE-UFS5-RW: no log node\n");
	__atomic_store_n(&g_ufs5.log_stop, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&g_ufs5.log_thread_exited, 0u, __ATOMIC_RELEASE);
	if (kernel_thread_start(ufs5_log_thread_entry, NULL, &g_ufs5.log_thread) == KERN_SUCCESS) {
		__atomic_store_n(&g_ufs5.log_thread_running, 1u, __ATOMIC_RELEASE);
		thread_deallocate(g_ufs5.log_thread);
	} else {
		ufs5_log_fmt("VENICE-UFS5-RW: kernel_thread_start failed\n");
	}
}

static uint64_t
ufs5_xorshift64(uint64_t *state)
{
	uint64_t x = *state;

	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return x;
}

static void
ufs5_log_link_and_gear(struct ufs5_link_info *li_out)
{
	struct ufs5_link_info li;
	uint32_t br[4] = { 0u, 0u, 0u, 0u };
	char line[256];

	(void)ufs5_hc_link_probe(&g_ufs5.hc, &li);
	if (g_ufs5.gcc_va == 0u) {
		g_ufs5.gcc_va = ml_io_map((vm_offset_t)UFS5_GCC_WINDOW_PHYS, UFS5_GCC_WINDOW_SIZE);
	}
	if (g_ufs5.gcc_va != 0u) {
		static const uint32_t br_offs[4] = { 0x77018u, 0x7707cu, 0x7706cu, 0x770f0u };
		for (uint32_t i = 0u; i < 4u; i++) {
			br[i] = ufs5_mmio_rd32(g_ufs5.gcc_va, UFS5_GCC_WINDOW_PHYS,
			    br_offs[i] - UFS5_GCC_WINDOW_OFF_BASE);
		}
	}
	snprintf(line, sizeof(line),
	    "UFS5-LINK: tx=G%u rx=G%u ser=%u lanes=%u/%u conn=%u/%u max=%u/%u "
	    "pwr=0x%02x hclkdiv=0x%x sys1clk=%u err=0x%x opp=450/403/403MHz "
	    "gcc_br=0x%x,0x%x,0x%x,0x%x\n",
	    li.tx_gear, li.rx_gear, li.hs_series,
	    li.active_tx_lanes, li.active_rx_lanes,
	    li.conn_tx_lanes, li.conn_rx_lanes,
	    li.local_max_hs_gear, li.peer_max_hs_gear,
	    li.pwr_mode, li.hclkdiv, li.sys1clk_1us, li.err_mask,
	    br[0], br[1], br[2], br[3]);
	ufs5_log_fmt(line);

	if (g_ufs5.gear_max_requested) {
		struct ufs5_link_info after;
		struct ufs5_gear_result gr;
		int grc = ufs5_hc_gear_upgrade_max(&g_ufs5.hc, &li, &after, &gr);

		snprintf(line, sizeof(line),
		    "UFS5-GEAR: before=G%u/G%u/s%u/l%u,%u/p0x%02x "
		    "after=G%u/G%u/s%u/l%u,%u/p0x%02x "
		    "target=G%u/s%u/l%u,%u rc=%d step=%u rb=%d\n",
		    li.tx_gear, li.rx_gear, li.hs_series,
		    li.active_tx_lanes, li.active_rx_lanes, li.pwr_mode,
		    after.tx_gear, after.rx_gear, after.hs_series,
		    after.active_tx_lanes, after.active_rx_lanes, after.pwr_mode,
		    gr.target_gear, gr.target_series,
		    gr.target_tx_lanes, gr.target_rx_lanes,
		    grc, gr.failed_step, gr.rollback_rc);
		ufs5_log_fmt(line);
		if (grc == 0) {
			li = after;
		}
	}
	if (li_out != NULL) {
		*li_out = li;
	}
}

static void
ufs5_run_coherent_selftest(void)
{
	struct ufs5_slot_bounce *sb = &g_ufs5.slot_bounce[0];
	uint32_t test_bytes;
	uint32_t test_blocks;
	size_t use_nsegs = 0u;
	void *ref_va;
	uint32_t ref_crc = 0u, got_crc = 0u;
	char line[192];
	int rc;

	if (!g_ufs5.coh_requested || g_ufs5.using_low_dma || !g_ufs5.unixnu.valid ||
	    sb->va == NULL || sb->nsegs == 0u) {
		return;
	}
	test_bytes = (sb->bytes < UFS5_COH_TEST_MAX_BYTES) ? sb->bytes : UFS5_COH_TEST_MAX_BYTES;
	test_blocks = test_bytes / UFS5_BLOCK_BYTES;
	if (test_blocks == 0u) {
		return;
	}
	if ((uint64_t)test_blocks > g_ufs5.unixnu.num_blocks) {
		test_blocks = (uint32_t)g_ufs5.unixnu.num_blocks;
	}
	test_bytes = test_blocks * UFS5_BLOCK_BYTES;

	if (ufs5_fastio_slice_segs(sb->segs, sb->nsegs, test_bytes,
	        g_ufs5.slot_sg_segs[0], UFS5_PRDT_MAX_ENTRIES, &use_nsegs) != 0) {
		ufs5_log_fmt("UFS5-COH: req=1 active=0 bytes=0 ref=0x0 got=0x0 rc=-22\n");
		return;
	}
	ref_va = IOMallocAligned(test_bytes, UFS5_HW_PAGE_BYTES);
	if (ref_va == NULL) {
		ufs5_log_fmt("UFS5-COH: req=1 active=0 bytes=0 ref=0x0 got=0x0 rc=-12\n");
		return;
	}
	rc = ufs5_hc_coherent_selftest(&g_ufs5.hc, 0u, g_ufs5.unixnu.first_lba,
	    test_blocks, sb->va, g_ufs5.slot_sg_segs[0], use_nsegs, ref_va,
	    &ref_crc, &got_crc);
	IOFreeAligned(ref_va, test_bytes);

	g_ufs5.coh_active = (rc == 0) ? TRUE : FALSE;
	snprintf(line, sizeof(line),
	    "UFS5-COH: req=1 active=%u bytes=%u ref=0x%08x got=0x%08x rc=%d\n",
	    g_ufs5.coh_active ? 1u : 0u, test_bytes, ref_crc, got_crc, rc);
	ufs5_log_fmt(line);
}

static void
ufs5_run_bench(const struct ufs5_link_info *li)
{
	const struct ufs5_gpt_part *part = g_ufs5.os_valid ? &g_ufs5.unixnu_os : &g_ufs5.unixnu;
	uint32_t buf_bytes = UFS5_HIGH_BOUNCE_FAST_BYTES;
	uint32_t chunk_blocks;
	uint32_t seq_target_blocks = UFS5_BENCH_SEQ_BYTES / UFS5_BLOCK_BYTES;
	uint32_t seq_done = 0u;
	uint64_t t0, t1, seq_ns = 0u, rand_ns = 0u;
	uint64_t seq_us, rand_us;
	uint64_t seq_mbs_x10 = 0u;
	uint32_t rand_iops = 0u;
	uint64_t rng = UINT64_C(0x9e3779b97f4a7c15);
	void *buf_va;
	char line[256];
	int seq_rc = 0, rand_rc = 0;

	if (!g_ufs5.bench_requested || !g_ufs5.ready || !part->valid || part->num_blocks == 0u) {
		return;
	}
	buf_va = IOMallocAligned(buf_bytes, UFS5_HW_PAGE_BYTES);
	if (buf_va == NULL) {
		buf_bytes = UFS5_SLOT_BOUNCE_BYTES;
		buf_va = IOMallocAligned(buf_bytes, UFS5_HW_PAGE_BYTES);
	}
	if (buf_va == NULL) {
		ufs5_log_fmt("UFS5-BENCH: alloc failed\n");
		return;
	}
	chunk_blocks = buf_bytes / UFS5_BLOCK_BYTES;
	if ((uint64_t)chunk_blocks > part->num_blocks) {
		chunk_blocks = (uint32_t)part->num_blocks;
	}

	/* Phase 1: 16 MiB sequential read */
	t0 = mach_absolute_time();
	while (seq_done < seq_target_blocks) {
		uint32_t n = seq_target_blocks - seq_done;
		uint64_t off_lba = (uint64_t)seq_done % part->num_blocks;

		if (n > chunk_blocks) {
			n = chunk_blocks;
		}
		if (off_lba + n > part->num_blocks) {
			n = (uint32_t)(part->num_blocks - off_lba);
		}
		seq_rc = ufs5_read_part_io(part, off_lba, n, buf_va);
		if (seq_rc != 0) {
			break;
		}
		seq_done += n;
	}
	t1 = mach_absolute_time();
	absolutetime_to_nanoseconds(t1 - t0, &seq_ns);
	seq_us = seq_ns / 1000ULL;
	if (seq_us == 0u) {
		seq_us = 1u;
	}
	if (seq_rc == 0 && seq_done > 0u) {
		uint64_t seq_bytes = (uint64_t)seq_done * UFS5_BLOCK_BYTES;
		seq_mbs_x10 = ((seq_bytes / 1024ULL) * 10000000ULL) / (1024ULL * seq_us);
	}

	/* Phase 2: 512 x 4 KiB deterministic random-offset reads */
	t0 = mach_absolute_time();
	for (uint32_t i = 0u; i < UFS5_BENCH_RAND_OPS; i++) {
		uint64_t off_lba = ufs5_xorshift64(&rng) % part->num_blocks;
		rand_rc = ufs5_read_part_io(part, off_lba, 1u, buf_va);
		if (rand_rc != 0) {
			break;
		}
	}
	t1 = mach_absolute_time();
	absolutetime_to_nanoseconds(t1 - t0, &rand_ns);
	rand_us = rand_ns / 1000ULL;
	if (rand_us == 0u) {
		rand_us = 1u;
	}
	if (rand_rc == 0) {
		rand_iops = (uint32_t)(((uint64_t)UFS5_BENCH_RAND_OPS * 1000000ULL) / rand_us);
	}

	IOFreeAligned(buf_va, buf_bytes);

	if (seq_rc != 0 || rand_rc != 0) {
		snprintf(line, sizeof(line), "UFS5-BENCH: err seq=%d rand=%d\n", seq_rc, rand_rc);
		ufs5_log_fmt(line);
	}
	snprintf(line, sizeof(line),
	    "UFS5-BENCH: seq_mbs=%llu.%llu rand4k_iops=%u gear=G%u/G%u "
	    "lanes=%u/%u ser=%u qd=%u low=%u coh=%u\n",
	    (unsigned long long)(seq_mbs_x10 / 10ULL),
	    (unsigned long long)(seq_mbs_x10 % 10ULL),
	    rand_iops,
	    li->tx_gear, li->rx_gear,
	    li->active_tx_lanes, li->active_rx_lanes,
	    li->hs_series,
	    g_ufs5.active_qd,
	    g_ufs5.using_low_dma ? 1u : 0u,
	    g_ufs5.coh_active ? 1u : 0u);
	ufs5_log_fmt(line);
}

int
ufs5_xnu_init(void)
{
	uint32_t probe_arg = 0u;
	uint32_t ro_arg = 0u;
	uint32_t fast_arg = 0u;
	uint32_t sg_arg = 0u;
	uint32_t coh_arg = 0u;
	uint32_t gear_arg = 0u;
	uint32_t bench_arg = 0u;
	struct ufs5_hc_probe_info hc_info;
	struct ufs5_link_info link_info;
	uint32_t bounce_slots_ready = 0u;
	char line[256];
	int rc;

	if (g_ufs5.initialized) {
		return 0;
	}
	g_ufs5.initialized = TRUE;

	(void)PE_parse_boot_argn("ufs5_probe", &probe_arg, sizeof(probe_arg));
	ro_arg = ufs5_boot_arg_u32_def("ufs5_ro", UFS5_DEFAULT_RO);
	fast_arg = ufs5_boot_arg_u32_def("ufs5_fast", UFS5_DEFAULT_FAST);
	sg_arg = ufs5_boot_arg_u32_def("ufs5_sg", UFS5_DEFAULT_SG);
	coh_arg = ufs5_boot_arg_u32_def("ufs5_coherent", UFS5_DEFAULT_COHERENT);
	(void)PE_parse_boot_argn("ufs5_gear_max", &gear_arg, sizeof(gear_arg));
	(void)PE_parse_boot_argn("ufs5_bench", &bench_arg, sizeof(bench_arg));
	g_ufs5.fast_mode = (fast_arg != 0u) ? TRUE : FALSE;
	g_ufs5.sg_enabled = (sg_arg != 0u) ? TRUE : FALSE;
	g_ufs5.coh_requested = (coh_arg != 0u) ? TRUE : FALSE;
	g_ufs5.gear_max_requested = (gear_arg != 0u) ? TRUE : FALSE;
	g_ufs5.bench_requested = (bench_arg != 0u) ? TRUE : FALSE;
	if (probe_arg == 0u && ro_arg == 0u) {
		return 0;
	}

	if (g_ufs5.smmu_va == 0u) {
		g_ufs5.smmu_va = ml_io_map(UFS5_SMMU_PHYS, UFS5_SMMU_MMIO_SIZE);
	}
	if (g_ufs5.hc_va == 0u) {
		g_ufs5.hc_va = ml_io_map(UFS5_UFSHC_PHYS, UFS5_UFSHC_MMIO_SIZE);
	}
	if (g_ufs5.smmu_va == 0u || g_ufs5.hc_va == 0u) {
		ufs5_log_fmt("UFS5-PROBE: ml_io_map failed\n");
		ufs5_init_fail_reset();
		return ENXIO;
	}

	rc = ufs5_smmu_probe(&g_ufs5.smmu, (uintptr_t)g_ufs5.smmu_va);
	if (rc != 0) {
		snprintf(line, sizeof(line), "UFS5-PROBE: smmu probe err=%d\n", rc);
		ufs5_log_fmt(line);
		ufs5_init_fail_reset();
		return EIO;
	}

	rc = ufs5_hc_probe(&g_ufs5.hc, (uintptr_t)g_ufs5.hc_va, &hc_info);
	if (rc != 0) {
		snprintf(line, sizeof(line), "UFS5-PROBE: hc probe err=%d\n", rc);
		ufs5_log_fmt(line);
		ufs5_init_fail_reset();
		return EIO;
	}
	if (hc_info.utrlba != 0ULL &&
	    ufs5_pa_in_xnu_managed_ram(hc_info.utrlba & ~UINT64_C(0xfff), UFS5_HW_PAGE_BYTES)) {
		/*
		 * Cold-boot boot_a ABL UTRLBA (outside warm 0xb3a48000..0xb3a4c000 carveout)
		 * or venice_12g_utrd_guard=0: ABL's UTRLBA page is XNU-managed Write-Back DRAM.
		 * Keep UTRLRSR=0 on quiesce instead of re-arming UFSHCI DMA onto XNU RAM.
		 */
		g_ufs5.hc.saved_utrlba = 0ULL;
		g_ufs5.hc.saved_utrlrsr = 0u;
	}

	snprintf(line, sizeof(line),
	    "UFS5-PROBE: ver=0x%x cap=0x%x hcs=0x%x hce=%u mem_cfg=0x%x utrlba=0x%llx dbr=0x%x "
	    "smmu=%s idx=%u s2cr=0x%x handoff=%u ready=%u\n",
	    hc_info.ver, hc_info.cap, hc_info.hcs, hc_info.hce, hc_info.mem_cfg,
	    (unsigned long long)hc_info.utrlba, hc_info.utrldbr,
	    ufs5_smmu_state_name(g_ufs5.smmu.info.state),
	    g_ufs5.smmu.info.matched_idx, g_ufs5.smmu.info.matched_s2cr,
	    g_ufs5.smmu.info.handoff_smr_count, hc_info.handoff_ready ? 1u : 0u);
	ufs5_log_fmt(line);
	snprintf(line, sizeof(line),
	    "UFS5-SMMU-CB: scr0=0x%x idr0=0x%x idr1=0x%x idr2=0x%x smrs=%u cbs=%u free=%u "
	    "smr=0x%x cb=%u cbar=0x%x cba2r=0x%x sctlr=0x%x tcr=0x%x ttbr0=0x%llx fsr=0x%x\n",
	    g_ufs5.smmu.info.scr0, g_ufs5.smmu.info.idr0, g_ufs5.smmu.info.idr1,
	    g_ufs5.smmu.info.idr2, g_ufs5.smmu.info.num_smrs, g_ufs5.smmu.info.num_cbs,
	    g_ufs5.smmu.info.free_smr_idx, g_ufs5.smmu.info.matched_smr,
	    g_ufs5.smmu.info.cb_idx, g_ufs5.smmu.info.cb_cbar, g_ufs5.smmu.info.cb_cba2r,
	    g_ufs5.smmu.info.cb_sctlr, g_ufs5.smmu.info.cb_tcr,
	    (unsigned long long)g_ufs5.smmu.info.cb_ttbr0, g_ufs5.smmu.info.cb_fsr);
	ufs5_log_fmt(line);
	ufs5_log_ro_diag(&hc_info);

	if (ro_arg == 0u) {
		ufs5_disp_d0_run();
		/* Non-destructive probe only: leave ABL/HyperOS registers untouched. */
		ufs5_release_resources();
		return 0;
	}

	if (g_ufs5.lck_grp == NULL) {
		g_ufs5.lck_grp = lck_grp_alloc_init("ufs5_ro", LCK_GRP_ATTR_NULL);
	}
	if (g_ufs5.lck_grp != NULL) {
		if (g_ufs5.mtx == NULL) {
			g_ufs5.mtx = lck_mtx_alloc_init(g_ufs5.lck_grp, LCK_ATTR_NULL);
		}
		if (g_ufs5.char_mtx == NULL) {
			g_ufs5.char_mtx = lck_mtx_alloc_init(g_ufs5.lck_grp, LCK_ATTR_NULL);
		}
	}
	{
		uint64_t low_pa = 0ULL;
		(void)PE_parse_boot_argn("ufs5_low_pa", &low_pa, sizeof(low_pa));
		if (low_pa != 0ULL && (low_pa & 0xfffULL) == 0ULL &&
		    low_pa < UINT64_C(0x100000000)) {
			if (g_ufs5.low_va == 0u || g_ufs5.low_pa != low_pa) {
				g_ufs5.low_va = ml_io_map_wcomb((vm_offset_t)low_pa, UFS5_LOW_DMA_BYTES);
				g_ufs5.low_pa = low_pa;
			}
			if (g_ufs5.low_va != 0u) {
				/* Device-GRE window: dc zva faults, so zero with aligned volatile stores. */
				ufs5_dma_zero((void *)(uintptr_t)g_ufs5.low_va, UFS5_LOW_DMA_BYTES);
				ufs5_barrier();
				g_ufs5.ws_va = (void *)(uintptr_t)(g_ufs5.low_va + UFS5_LOW_WS_OFF);
				g_ufs5.ws_pa = low_pa + UFS5_LOW_WS_OFF;
				g_ufs5.ws_alloc_bytes = UFS5_LOW_WS_BYTES;
				g_ufs5.slot_bounce[0].va = (void *)(uintptr_t)(g_ufs5.low_va + UFS5_LOW_BOUNCE_OFF);
				g_ufs5.slot_bounce[0].pa = low_pa + UFS5_LOW_BOUNCE_OFF;
				g_ufs5.slot_bounce[0].blocks = ufs5_fastio_bounce_blocks(true,
				    g_ufs5.fast_mode ? true : false);
				g_ufs5.slot_bounce[0].bytes = g_ufs5.slot_bounce[0].blocks * UFS5_BLOCK_BYTES;
				g_ufs5.slot_bounce[0].nsegs = 0u;
				bounce_slots_ready = 1u;
				g_ufs5.using_low_dma = TRUE;
			}
		} else {
			uint32_t target_bytes = ufs5_fastio_bounce_bytes(false,
			    g_ufs5.fast_mode ? true : false);
			struct ufs5_slot_bounce *sb0 = &g_ufs5.slot_bounce[0];

			g_ufs5.using_low_dma = FALSE;
			g_ufs5.ws_va = IOMallocAligned(UFS5_DMA_WS_QD8_BYTES, UFS5_HW_PAGE_BYTES);
			if (g_ufs5.ws_va != NULL) {
				g_ufs5.ws_alloc_bytes = UFS5_DMA_WS_QD8_BYTES;
			} else {
				g_ufs5.ws_va = IOMallocAligned(UFS5_DMA_WS_MIN_BYTES, UFS5_DMA_WS_MIN_BYTES);
				g_ufs5.ws_alloc_bytes = (g_ufs5.ws_va != NULL) ? UFS5_DMA_WS_MIN_BYTES : 0u;
			}

			/* Slot 0: 512 KiB (fast=1) or 64 KiB (fast=0); fallback 128 KiB -> 4 KiB. */
			sb0->va = IOMallocAligned(target_bytes, UFS5_HW_PAGE_BYTES);
			sb0->nsegs = 0u;
			if (sb0->va != NULL &&
			    ufs5_build_segs_from_va(sb0->va, target_bytes, 64u,
			        sb0->segs, UFS5_PRDT_MAX_ENTRIES, &sb0->nsegs)) {
				sb0->bytes = target_bytes;
				sb0->blocks = target_bytes / UFS5_BLOCK_BYTES;
			} else {
				if (sb0->va != NULL) {
					IOFreeAligned(sb0->va, target_bytes);
					sb0->va = NULL;
				}
				sb0->va = IOMallocAligned(UFS5_SLOT_BOUNCE_BYTES, UFS5_HW_PAGE_BYTES);
				sb0->nsegs = 0u;
				if (sb0->va != NULL &&
				    ufs5_build_segs_from_va(sb0->va, UFS5_SLOT_BOUNCE_BYTES, 64u,
				        sb0->segs, UFS5_PRDT_MAX_ENTRIES, &sb0->nsegs)) {
					sb0->bytes = UFS5_SLOT_BOUNCE_BYTES;
					sb0->blocks = UFS5_SLOT_BOUNCE_BYTES / UFS5_BLOCK_BYTES;
				} else {
					if (sb0->va != NULL) {
						IOFreeAligned(sb0->va, UFS5_SLOT_BOUNCE_BYTES);
						sb0->va = NULL;
					}
					sb0->va = IOMallocAligned(UFS5_NOLOW_BOUNCE_BYTES, UFS5_BLOCK_BYTES);
					sb0->bytes = UFS5_NOLOW_BOUNCE_BYTES;
					sb0->blocks = 1u;
					if (sb0->va != NULL) {
						(void)ufs5_build_segs_from_va(sb0->va,
						    UFS5_NOLOW_BOUNCE_BYTES, 64u, sb0->segs,
						    UFS5_PRDT_MAX_ENTRIES, &sb0->nsegs);
					}
				}
			}
			if (sb0->va != NULL && sb0->blocks > 0u) {
				bounce_slots_ready = 1u;
			}

			/* Slots 1..7: private 128 KiB cached High-RAM bounce per slot (when ws >= QD8). */
			if (bounce_slots_ready == 1u && g_ufs5.ws_alloc_bytes >= UFS5_DMA_WS_QD8_MIN_BYTES) {
				for (uint32_t s = 1u; s < UFS5_HW_QUEUE_DEPTH; s++) {
					struct ufs5_slot_bounce *sb = &g_ufs5.slot_bounce[s];
					sb->va = IOMallocAligned(UFS5_SLOT_BOUNCE_BYTES, UFS5_HW_PAGE_BYTES);
					sb->nsegs = 0u;
					if (sb->va != NULL &&
					    ufs5_build_segs_from_va(sb->va, UFS5_SLOT_BOUNCE_BYTES, 64u,
					        sb->segs, UFS5_PRDT_MAX_ENTRIES, &sb->nsegs)) {
						sb->bytes = UFS5_SLOT_BOUNCE_BYTES;
						sb->blocks = UFS5_SLOT_BOUNCE_BYTES / UFS5_BLOCK_BYTES;
						sb->pa = sb->segs[0].pa;
						bounce_slots_ready = s + 1u;
					} else {
						if (sb->va != NULL) {
							IOFreeAligned(sb->va, UFS5_SLOT_BOUNCE_BYTES);
							sb->va = NULL;
						}
						break;
					}
				}
			}
		}
		/* Alias slot 0 bounce fields for init/GPT/logging helpers. */
		g_ufs5.bounce_va = g_ufs5.slot_bounce[0].va;
		g_ufs5.bounce_pa = g_ufs5.slot_bounce[0].pa;
		g_ufs5.bounce_bytes = g_ufs5.slot_bounce[0].bytes;
		g_ufs5.bounce_blocks = g_ufs5.slot_bounce[0].blocks;
		g_ufs5.bounce_nsegs = g_ufs5.slot_bounce[0].nsegs;
		if (g_ufs5.bounce_nsegs > 0u) {
			memcpy(g_ufs5.bounce_segs, g_ufs5.slot_bounce[0].segs,
			    g_ufs5.bounce_nsegs * sizeof(g_ufs5.bounce_segs[0]));
		}
		/* Parse/CRC/work buffers are normal RAM in BOTH modes (never the wcomb window). */
		g_ufs5.gpt_work_va = IOMallocAligned(UFS5_GPT_WORK_BYTES, UFS5_BLOCK_BYTES);
		g_ufs5.char_ram_va = IOMallocAligned(UFS5_HW_PAGE_BYTES, UFS5_HW_PAGE_BYTES);
	}
	g_ufs5.disk = IOMallocAligned(sizeof(*g_ufs5.disk), UFS5_BLOCK_BYTES);

	if (g_ufs5.mtx == NULL || g_ufs5.char_mtx == NULL || g_ufs5.ws_va == NULL ||
	    g_ufs5.gpt_work_va == NULL || g_ufs5.char_ram_va == NULL ||
	    g_ufs5.bounce_va == NULL || g_ufs5.disk == NULL) {
		ufs5_log_fmt("UFS5-RO: alloc failed\n");
		ufs5_init_fail_reset();
		return ENOMEM;
	}

	if (!g_ufs5.using_low_dma) {
		g_ufs5.ws_pa = (uint64_t)kvtophys((vm_offset_t)g_ufs5.ws_va);
		g_ufs5.slot_bounce[0].pa = (g_ufs5.slot_bounce[0].nsegs > 0u)
		    ? g_ufs5.slot_bounce[0].segs[0].pa
		    : (uint64_t)kvtophys((vm_offset_t)g_ufs5.slot_bounce[0].va);
		g_ufs5.bounce_pa = g_ufs5.slot_bounce[0].pa;
	}
	g_ufs5.active_qd = (bounce_slots_ready > 0u) ? bounce_slots_ready : 1u;
	g_ufs5.gpt_work_pa = (uint64_t)kvtophys((vm_offset_t)g_ufs5.gpt_work_va);
	snprintf(line, sizeof(line),
	    "UFS5-RO: dma low=%u ws_pa=0x%llx gpt_pa=0x%llx bounce_pa=0x%llx "
	    "fast=%u bounce_blk=%u sg=%u bseg=%u qd=%u coh_req=%u\n",
	    g_ufs5.using_low_dma ? 1u : 0u,
	    (unsigned long long)g_ufs5.ws_pa,
	    (unsigned long long)g_ufs5.gpt_work_pa,
	    (unsigned long long)g_ufs5.bounce_pa,
	    g_ufs5.fast_mode ? 1u : 0u,
	    (unsigned)g_ufs5.bounce_blocks,
	    g_ufs5.sg_enabled ? 1u : 0u,
	    (unsigned)g_ufs5.bounce_nsegs,
	    g_ufs5.active_qd,
	    g_ufs5.coh_requested ? 1u : 0u);
	ufs5_log_fmt(line);

	rc = ufs5_smmu_prepare_bypass(&g_ufs5.smmu, (uintptr_t)g_ufs5.smmu_va);
	if (rc != 0) {
		snprintf(line, sizeof(line), "UFS5-RO: smmu bypass err=%d state=%s\n",
		    rc, ufs5_smmu_state_name(g_ufs5.smmu.info.state));
		ufs5_log_fmt(line);
		ufs5_init_fail_reset();
		return EIO;
	}

	/* Device-GRE (wcomb) DMA window => no cache maintenance, aligned volatile accessors only. */
	g_ufs5.hc.dma_nc = g_ufs5.using_low_dma ? true : false;
	g_ufs5.hc.dma_coherent = false;
	ufs5_hc_set_fast_mode(&g_ufs5.hc, g_ufs5.fast_mode ? true : false);
	rc = ufs5_hc_switch_in(&g_ufs5.hc, (uintptr_t)g_ufs5.hc_va, &g_ufs5.smmu,
	    g_ufs5.ws_va, g_ufs5.ws_pa, g_ufs5.ws_alloc_bytes, true);
	if (rc == 0) {
		/* Resolve per-slot UCD PAs explicitly in case kmem_alloc ws_va spans discontiguous pages. */
		uint32_t max_q = (g_ufs5.hc.max_slots < g_ufs5.active_qd)
		    ? g_ufs5.hc.max_slots : g_ufs5.active_qd;
		for (uint32_t s = 0u; s < max_q; s++) {
			size_t off = ufs5_hc_slot_ucd_off(s);
			uint64_t upa = g_ufs5.using_low_dma
			    ? (g_ufs5.ws_pa + off)
			    : (uint64_t)kvtophys((vm_offset_t)((uint8_t *)g_ufs5.ws_va + off));
			if (ufs5_hc_set_slot_ucd_pa(&g_ufs5.hc, s, upa) != 0) {
				max_q = (s > 0u) ? s : 1u;
				break;
			}
		}
		g_ufs5.active_qd = (max_q > 0u) ? max_q : 1u;
	}
	snprintf(line, sizeof(line),
	    "UFS5-RO: h8 attempted=%u uic0=0x%x rc=%d arg2=0x%x is=0x%x hcs=0x%x\n",
	    g_ufs5.hc.h8_exit_attempted, g_ufs5.hc.h8_uic_before, g_ufs5.hc.h8_exit_rc,
	    g_ufs5.hc.h8_arg2, g_ufs5.hc.h8_is, g_ufs5.hc.h8_hcs);
	ufs5_log_fmt(line);
	snprintf(line, sizeof(line),
	    "UFS5-PWR: attempted=%u rc=%d ocs=0x%x r0=0x%02x rc6=0x%02x st7=0x%02x\n",
	    g_ufs5.hc.pwr_wake_attempted, g_ufs5.hc.pwr_wake_rc,
	    g_ufs5.hc.pwr_wake_ocs, g_ufs5.hc.pwr_wake_rsp0,
	    g_ufs5.hc.pwr_wake_rsp6, g_ufs5.hc.pwr_wake_rsp7);
	ufs5_log_fmt(line);
	if (g_ufs5.hc.pwr_wake_attempted != 0u && g_ufs5.hc.pwr_wake_rc != 0) {
		ufs5_log_rsp_hex("UFS5-RSP-HEX: pwr", g_ufs5.hc.pwr_wake_dseg_len,
		    g_ufs5.hc.pwr_wake_rsp_raw);
	}
	if (g_ufs5.hc.vendor[0] != '\0' || g_ufs5.hc.product[0] != '\0') {
		snprintf(line, sizeof(line),
		    "UFS5-INQ: vendor=%s product=%s rev=%s blocks=%llu bsz=%u\n",
		    g_ufs5.hc.vendor, g_ufs5.hc.product, g_ufs5.hc.rev,
		    (unsigned long long)g_ufs5.hc.total_blocks, g_ufs5.hc.block_size);
		ufs5_log_fmt(line);
	}
	if (g_ufs5.hc.tur_fallback_used != 0u) {
		ufs5_log_rsp_hex("UFS5-RSP-HEX: tur", g_ufs5.hc.tur_dseg_len,
		    g_ufs5.hc.tur_rsp_raw);
	}
	if (rc != 0) {
		snprintf(line, sizeof(line),
		    "UFS5-RO: hc switch_in err=%d stage=%u is=0x%x hcs=0x%x dbr=0x%x rsr=0x%x "
		    "cnr=0x%x ahit=0x%x ocs=0x%x sgfsr=0x%x synr1=0x%x cb_fsr=0x%x cb_far=0x%llx\n",
		    rc, g_ufs5.hc.last_stage, g_ufs5.hc.last_is, g_ufs5.hc.last_hcs,
		    g_ufs5.hc.last_dbr, g_ufs5.hc.last_rsr, g_ufs5.hc.last_cnr,
		    g_ufs5.hc.last_ahit, g_ufs5.hc.last_ocs, g_ufs5.hc.last_sgfsr,
		    g_ufs5.hc.last_sgfsynr1, g_ufs5.hc.last_cb_fsr,
		    (unsigned long long)g_ufs5.hc.last_cb_far);
		ufs5_log_fmt(line);
		snprintf(line, sizeof(line),
		    "UFS5-RSP: r0=0x%02x r1=0x%02x r2=0x%02x r3=0x%02x rc=0x%02x st=0x%02x "
		    "res=0x%x sk=0x%x asc=0x%02x/%02x\n",
		    g_ufs5.hc.last_rsp0, g_ufs5.hc.last_rsp1, g_ufs5.hc.last_rsp2,
		    g_ufs5.hc.last_rsp3, g_ufs5.hc.last_rsp6, g_ufs5.hc.last_rsp7,
		    g_ufs5.hc.last_residual, g_ufs5.hc.last_sense_key,
		    g_ufs5.hc.last_asc, g_ufs5.hc.last_ascq);
		ufs5_log_fmt(line);
		ufs5_log_rsp_hex("UFS5-RSP-HEX: err", g_ufs5.hc.last_dseg_len,
		    g_ufs5.hc.last_rsp_raw);
		(void)ufs5_smmu_restore(&g_ufs5.smmu);
		ufs5_init_fail_reset();
		return EIO;
	}

	/* ALWAYS audit live UniPro link gear/lanes/clocks after Hibern8 exit; upgrade if ufs5_gear_max=1. */
	memset(&link_info, 0, sizeof(link_info));
	ufs5_log_link_and_gear(&link_info);

	rc = ufs5_gpt_probe_unixnu_split(&g_ufs5.hc, g_ufs5.bounce_va, g_ufs5.bounce_pa,
	    g_ufs5.gpt_work_va, UFS5_GPT_WORK_BYTES, g_ufs5.disk, &g_ufs5.unixnu);
	if (rc != 0) {
		snprintf(line, sizeof(line),
		    "UFS5-RO: gpt unixnu probe err=%d stage=%u is=0x%x hcs=0x%x dbr=0x%x "
		    "ocs=0x%x sgfsr=0x%x cb_fsr=0x%x\n",
		    rc, g_ufs5.hc.last_stage, g_ufs5.hc.last_is, g_ufs5.hc.last_hcs,
		    g_ufs5.hc.last_dbr, g_ufs5.hc.last_ocs, g_ufs5.hc.last_sgfsr,
		    g_ufs5.hc.last_cb_fsr);
		ufs5_log_fmt(line);
		snprintf(line, sizeof(line),
		    "UFS5-RSP: r0=0x%02x r1=0x%02x r2=0x%02x r3=0x%02x rc=0x%02x st=0x%02x "
		    "res=0x%x sk=0x%x asc=0x%02x/%02x\n",
		    g_ufs5.hc.last_rsp0, g_ufs5.hc.last_rsp1, g_ufs5.hc.last_rsp2,
		    g_ufs5.hc.last_rsp3, g_ufs5.hc.last_rsp6, g_ufs5.hc.last_rsp7,
		    g_ufs5.hc.last_residual, g_ufs5.hc.last_sense_key,
		    g_ufs5.hc.last_asc, g_ufs5.hc.last_ascq);
		ufs5_log_fmt(line);
		ufs5_log_rsp_hex("UFS5-RSP-HEX: err", g_ufs5.hc.last_dseg_len,
		    g_ufs5.hc.last_rsp_raw);
		(void)ufs5_hc_quiesce(&g_ufs5.hc);
		ufs5_init_fail_reset();
		return ENXIO;
	}

	g_ufs5.bmajor = bdevsw_add(-1, &g_ufs5_bdevsw);
	if (g_ufs5.bmajor < 0) {
		(void)ufs5_hc_quiesce(&g_ufs5.hc);
		ufs5_init_fail_reset();
		return ENXIO;
	}
	g_ufs5.cmajor = cdevsw_add_with_bdev(-1, &g_ufs5_cdevsw, g_ufs5.bmajor);
	if (g_ufs5.cmajor < 0) {
		(void)bdevsw_remove(g_ufs5.bmajor, &g_ufs5_bdevsw);
		(void)ufs5_hc_quiesce(&g_ufs5.hc);
		ufs5_init_fail_reset();
		return ENXIO;
	}

	g_ufs5.bdev = makedev((uint32_t)g_ufs5.bmajor, 0u);
	g_ufs5.cdev = makedev((uint32_t)g_ufs5.cmajor, 0u);
	g_ufs5.bnode = devfs_make_node(g_ufs5.bdev, DEVFS_BLOCK, UID_ROOT, GID_WHEEL,
	    0440, "ufs_unixnu");
	g_ufs5.cnode = devfs_make_node(g_ufs5.cdev, DEVFS_CHAR, UID_ROOT, GID_WHEEL,
	    0440, "rufs_unixnu");
	if (g_ufs5.bnode == NULL || g_ufs5.cnode == NULL) {
		if (g_ufs5.bnode != NULL) {
			devfs_remove(g_ufs5.bnode);
		}
		if (g_ufs5.cnode != NULL) {
			devfs_remove(g_ufs5.cnode);
		}
		(void)cdevsw_remove(g_ufs5.cmajor, &g_ufs5_cdevsw);
		(void)bdevsw_remove(g_ufs5.bmajor, &g_ufs5_bdevsw);
		(void)ufs5_hc_quiesce(&g_ufs5.hc);
		ufs5_init_fail_reset();
		return ENOMEM;
	}

	g_ufs5.ready = TRUE;
	snprintf(line, sizeof(line),
	    "UFS5-RO: unixnu ready first_lba=%llu blocks=%llu bsz=%u dev=0x%x\n",
	    (unsigned long long)g_ufs5.unixnu.first_lba,
	    (unsigned long long)g_ufs5.unixnu.num_blocks,
	    g_ufs5.disk->block_size, (unsigned)g_ufs5.bdev);
	ufs5_log_fmt(line);

	ufs5_run_coherent_selftest();
	ufs5_unixnu_blk0_and_shngroot();
	if (g_ufs5.os_valid) {
		ufs5_register_os_nodes();
	}
	/* Run A/B probe/arm BEFORE spawning g_ufs5.log_thread so slot 0 cannot race. */
	/* No slot management in the public RAM profile. */
	ufs5_setup_rw_and_log();
	ufs5_run_bench(&link_info);
	if (g_ufs5.os_valid) {
		uint32_t apfs_arg = 0u;

		(void)PE_parse_boot_argn("ufs5_apfs", &apfs_arg, sizeof(apfs_arg));
		if (apfs_arg != 0u) {
			ufs5_apfs_selftest();
		}
	}
	ufs5_disp_d0_run();
	return 0;
}

static uint32_t g_ufs5_quiesce_once;

static bool
ufs5_trylock_mtx_adapter(void *ctx)
{
	return lck_mtx_try_lock((lck_mtx_t *)ctx) != FALSE;
}

static void
ufs5_delay_us_adapter(uint32_t us, __unused void *ctx)
{
	ufs5_udelay(us);
}

int
ufs5_xnu_quiesce(void)
{
	int rc = 0;

	if (!smpfix_acquire_once(&g_ufs5_quiesce_once) ||
	    !g_ufs5.initialized || g_ufs5.quiesced) {
		return 0;
	}

	ufs5_hc_data_set_sleep_allowed(false);
	if (__atomic_load_n(&g_ufs5.log_thread_running, __ATOMIC_ACQUIRE) != 0u) {
		__atomic_store_n(&g_ufs5.log_stop, 1u, __ATOMIC_RELEASE);
		for (uint32_t w = 0u; w < 300u; w++) {
			if (__atomic_load_n(&g_ufs5.log_thread_exited, __ATOMIC_ACQUIRE) != 0u) {
				break;
			}
			ufs5_udelay(1000u);
		}
		if (__atomic_load_n(&g_ufs5.log_thread_exited, __ATOMIC_ACQUIRE) != 0u) {
			ufs5_flush_live_log(TRUE);
		}
	}

	int data_q_rc = ufs5_data_quiesce();
	/*
	 * Acquire char_mtx before mtx (matching ufs5_char_read lock order) with
	 * bounded trylock so we drain in-flight SMP I/O across ALL slots (0..7)
	 * without deadlocking if called after psci_smp_stop_others() halted a CPU.
	 */
	bool char_locked = (g_ufs5.char_mtx != NULL)
	    ? smpfix_bounded_trylock(ufs5_trylock_mtx_adapter, g_ufs5.char_mtx,
	        ufs5_delay_us_adapter, NULL, 200u, 100u)
	    : false;
	bool mtx_locked = (g_ufs5.mtx != NULL)
	    ? smpfix_bounded_trylock(ufs5_trylock_mtx_adapter, g_ufs5.mtx,
	        ufs5_delay_us_adapter, NULL, 200u, 100u)
	    : false;

	__atomic_store_n(&g_ufs5.quiesced, TRUE, __ATOMIC_RELEASE);
	__atomic_store_n(&g_ufs5.ready, FALSE, __ATOMIC_RELEASE);
	if (mtx_locked) {
		if (g_ufs5.slot_waiters > 0u) {
			thread_wakeup((event_t)&g_ufs5.slot_inuse_mask);
		}
		lck_mtx_unlock(g_ufs5.mtx);
		mtx_locked = false;
	}
	for (uint32_t w = 0u; w < 200u; w++) {
		if (__atomic_load_n(&g_ufs5.slot_inuse_mask, __ATOMIC_ACQUIRE) == 0u) {
			break;
		}
		ufs5_udelay(1000u);
	}
	mtx_locked = (g_ufs5.mtx != NULL)
	    ? smpfix_bounded_trylock(ufs5_trylock_mtx_adapter, g_ufs5.mtx,
	        ufs5_delay_us_adapter, NULL, 200u, 100u)
	    : false;

	if (g_ufs5.hc.switched_in) {
		uint32_t inuse_now = __atomic_load_n(&g_ufs5.slot_inuse_mask, __ATOMIC_ACQUIRE);
		if (ufs5_ab_quiesce_slot0_safe(true, mtx_locked, inuse_now)) {
			/* No slot management in the public RAM profile. */
			ufs5_flush_live_log_quiesce_slot0();
		}
		rc = ufs5_hc_quiesce(&g_ufs5.hc);
	} else if (g_ufs5.smmu.modified) {
		rc = ufs5_smmu_restore(&g_ufs5.smmu);
	}

	if (mtx_locked) {
		lck_mtx_unlock(g_ufs5.mtx);
	}
	if (char_locked) {
		lck_mtx_unlock(g_ufs5.char_mtx);
	}
	return rc ? rc : data_q_rc;
}

boolean_t
ufs5_xnu_is_ready(void)
{
	return g_ufs5.ready && !g_ufs5.quiesced;
}

dev_t
ufs5_xnu_unixnu_dev(void)
{
	return g_ufs5.ready ? g_ufs5.bdev : NODEV;
}

const char *
ufs5_xnu_unixnu_path(void)
{
	return "/dev/ufs_unixnu";
}

/* No slot management in the public RAM profile. */
#include "ufs5_ro_lun.inc"

#endif /* KERNEL */
