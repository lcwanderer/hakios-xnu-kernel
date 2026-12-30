// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * HKLOG and opt-in, bounded Data writes for SM8950 (Venice / M261DB) UFSHCI 5.0 host controller
 * driver in SDB / UTRD mode (MEM_CFG=0).
 */
#include "ufs5_data.h"
#include "ufs5_log_bounds.h"
#include "ufs5_fastio.h"
#include "ufs5_mmio.h"

#ifdef KERNEL
#include <sys/errno.h>
#include <arm/machine_routines.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
extern int get_preemption_level(void);
#else
#include <errno.h>
#endif
#include <string.h>

#if defined(UFS5_HOST_TEST)
extern uint64_t ufs5_host_now_us(void);
extern void ufs5_host_block_sleep_us(uint32_t us);
extern bool ufs5_host_can_sleep(void);
#endif

#ifndef EPERM
#define EPERM   1
#endif
#ifndef ENXIO
#define ENXIO   6
#endif
#ifndef EIO
#define EIO     5
#endif
#ifndef EBUSY
#define EBUSY   16
#endif
#ifndef EINVAL
#define EINVAL  22
#endif
#ifndef EROFS
#define EROFS   30
#endif
#ifndef ENOTSUP
#define ENOTSUP 45
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 60
#endif

#define UFS5_POLL_STEP_US       10u
#define UFS5_RSR_TIMEOUT_US     50000u
#define UFS5_CMD_TIMEOUT_US     2000000u /* 2 s true wall-clock timeout */
#define UFS5_WAIT_SPIN_ITERS    256u     /* immediate yield/poll iterations */
#define UFS5_WAIT_STAGE1_US     1000u    /* < 1 ms -> 10 us delay */
#define UFS5_WAIT_SHORT_US      10u
#define UFS5_WAIT_LONG_US       200u     /* >= 1 ms -> 200 us sleep/delay */

#ifdef KERNEL
static uint8_t hc_slot_wait_evt[UFS5_HW_QUEUE_DEPTH];
#endif

static inline uint64_t
hc_now_us(void)
{
#if defined(UFS5_HOST_TEST)
	return ufs5_host_now_us();
#elif defined(KERNEL)
	uint64_t ns = 0u;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000ULL;
#else
#error "Define either UFS5_HOST_TEST or KERNEL"
#endif
}

static inline void
hc_cpu_yield(void)
{
#if defined(KERNEL) && defined(__aarch64__)
	__asm__ volatile ("yield" ::: "memory");
#endif
}

static uint32_t
hc_crc32_ieee(const void *data, size_t len)
{
	const uint8_t *buf = (const uint8_t *)data;
	uint32_t crc = 0xffffffffu;

	for (size_t i = 0u; i < len; i++) {
		crc ^= buf[i];
		for (int bit = 0; bit < 8; bit++) {
			uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
			crc = (crc >> 1) ^ (0xedb88320u & mask);
		}
	}
	return crc ^ 0xffffffffu;
}

static inline uint32_t
hc_slot_mask(const struct ufs5_hc *hc)
{
	uint32_t n = (hc != NULL && hc->max_slots > 0u) ? hc->max_slots : 1u;
	return (n >= 32u) ? 0xffffffffu : ((1u << n) - 1u);
}

static inline uint64_t
hc_slot_ucd_pa(const struct ufs5_hc *hc, uint32_t slot)
{
	if (slot < UFS5_HW_QUEUE_DEPTH && hc->slots[slot].ucd_pa != 0u) {
		return hc->slots[slot].ucd_pa;
	}
	return hc->ws_pa + ufs5_hc_slot_ucd_off(slot);
}

static inline void
hc_track_slot_active(struct ufs5_hc *hc, uint32_t slot_bit)
{
	uint32_t prev = __atomic_fetch_or(&hc->active_slot_mask, slot_bit, __ATOMIC_ACQ_REL);
	uint32_t pop = (uint32_t)__builtin_popcount(prev | slot_bit);
	uint32_t peak = __atomic_load_n(&hc->multi_slot_peak, __ATOMIC_RELAXED);

	while (pop > peak &&
	    !__atomic_compare_exchange_n(&hc->multi_slot_peak, &peak, pop,
	        false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
}

static inline void
hc_track_slot_done(struct ufs5_hc *hc, uint32_t slot_bit)
{
	(void)__atomic_fetch_and(&hc->active_slot_mask, ~slot_bit, __ATOMIC_RELEASE);
}

static inline void
ufs5_put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t
ufs5_get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] |
	    ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) |
	    ((uint32_t)p[3] << 24);
}

static inline void
ufs5_put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xffu);
	p[1] = (uint8_t)(v & 0xffu);
}

static inline uint16_t
ufs5_get_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void
ufs5_put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xffu);
	p[1] = (uint8_t)((v >> 16) & 0xffu);
	p[2] = (uint8_t)((v >> 8) & 0xffu);
	p[3] = (uint8_t)(v & 0xffu);
}

static inline uint32_t
ufs5_get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) |
	    ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) |
	    (uint32_t)p[3];
}

static inline void
ufs5_put_be64(uint8_t *p, uint64_t v)
{
	p[0] = (uint8_t)((v >> 56) & 0xffu);
	p[1] = (uint8_t)((v >> 48) & 0xffu);
	p[2] = (uint8_t)((v >> 40) & 0xffu);
	p[3] = (uint8_t)((v >> 32) & 0xffu);
	p[4] = (uint8_t)((v >> 24) & 0xffu);
	p[5] = (uint8_t)((v >> 16) & 0xffu);
	p[6] = (uint8_t)((v >> 8) & 0xffu);
	p[7] = (uint8_t)(v & 0xffu);
}

static inline uint64_t
ufs5_get_be64(const uint8_t *p)
{
	return ((uint64_t)p[0] << 56) |
	    ((uint64_t)p[1] << 48) |
	    ((uint64_t)p[2] << 40) |
	    ((uint64_t)p[3] << 32) |
	    ((uint64_t)p[4] << 24) |
	    ((uint64_t)p[5] << 16) |
	    ((uint64_t)p[6] << 8) |
	    (uint64_t)p[7];
}

static inline uint32_t
hc_rd32(const struct ufs5_hc *hc, uint32_t offset)
{
	return ufs5_mmio_rd32(hc->mmio_base, hc->phys_base, offset);
}

static inline void
hc_wr32(const struct ufs5_hc *hc, uint32_t offset, uint32_t value)
{
	ufs5_mmio_wr32(hc->mmio_base, hc->phys_base, offset, value);
}

/*
 * Non-cacheable (Device-GRE ml_io_map_wcomb) DMA memory: there is nothing to
 * clean/flush, and FlushPoC_DcacheRegion on it is pointless; just order.
 */
static inline void
hc_cache_clean(const struct ufs5_hc *hc, void *addr, size_t len)
{
	if (hc->dma_nc) {
		ufs5_barrier();
		return;
	}
	ufs5_cache_clean(addr, len);
}

static inline void
hc_cache_flush(const struct ufs5_hc *hc, void *addr, size_t len)
{
	if (hc->dma_nc) {
		ufs5_barrier();
		return;
	}
	ufs5_cache_flush(addr, len);
}

static bool
ranges_overlap(uint64_t a_start, uint64_t a_end, uint64_t b_start, uint64_t b_end)
{
	return a_start < b_end && b_start < a_end;
}

bool
ufs5_dma_addr_valid(uint64_t pa, size_t len, uint32_t align)
{
	uint64_t end;

	if (len == 0u || align == 0u || (align & (align - 1u)) != 0u) {
		return false;
	}
	if ((pa & ((uint64_t)align - 1u)) != 0u) {
		return false;
	}
	if (len > UINT64_MAX - pa) {
		return false;
	}
	end = pa + (uint64_t)len;
	if (end > UFS5_IOVA_LIMIT) {
		return false;
	}
	if (ranges_overlap(pa, end, 0u, UFS5_RESV_ZERO_END)) {
		return false;
	}
	if (ranges_overlap(pa, end, UFS5_RESV_MSI_START, UFS5_RESV_MSI_END)) {
		return false;
	}
	return true;
}

#include "data_policy.inc"

static inline bool
hc_can_block_sleep(const struct ufs5_hc *hc)
{
	if (!hc || hc->quiesced ||
	    __atomic_load_n(&data_gate.sleep_allowed, __ATOMIC_ACQUIRE) == 0u) {
		return false;
	}
#if defined(UFS5_HOST_TEST)
	return ufs5_host_can_sleep();
#elif defined(KERNEL)
	return ml_get_interrupts_enabled() && !ml_at_interrupt_context() &&
	    get_preemption_level() == 0;
#else
	return false;
#endif
}

static inline void
hc_block_sleep_long(uint32_t slot)
{
#if defined(UFS5_HOST_TEST)
	(void)slot;
	ufs5_host_block_sleep_us(UFS5_WAIT_LONG_US);
#elif defined(KERNEL)
	uint32_t s = (slot < UFS5_HW_QUEUE_DEPTH) ? slot : 0u;
	if (assert_wait_timeout((event_t)&hc_slot_wait_evt[s], THREAD_UNINT,
	    UFS5_WAIT_LONG_US, NSEC_PER_USEC) == THREAD_WAITING) {
		(void)thread_block(THREAD_CONTINUE_NULL);
	}
#else
	(void)slot;
	ufs5_udelay(UFS5_WAIT_LONG_US);
#endif
}

/*
 * Adaptive polling/backoff with true wall-clock 2 s timeout.
 * Always checks fatal IS and UTRLDBR completion BEFORE testing the deadline so
 * preemption delays after hardware completion cannot cause false -ETIMEDOUT.
 */
static int
hc_wait_slot_done(struct ufs5_hc *hc, uint32_t slot, uint32_t slot_bit,
    bool data, uint64_t abs_lba, uint32_t lba_blocks)
{
	uint64_t t0_us = hc_now_us();
	uint64_t elapsed_us = 0u;
	uint32_t si0 = data ? __atomic_load_n(&data_gate.sync_inflight, __ATOMIC_ACQUIRE) : 0u;
	uint32_t ep0 = data ? __atomic_load_n(&data_gate.sync_epoch, __ATOMIC_ACQUIRE) : 0u;
	uint32_t polls = 0u;
	uint32_t sleeps = 0u;
	uint8_t timed_out = 0u;
	uint8_t used_block_sleep = 0u;
	int rc = 0;

	for (;;) {
		uint32_t dbr = hc_rd32(hc, UFS5_REG_UTRLDBR);
		uint32_t is_val = hc_rd32(hc, UFS5_REG_IS);
		uint64_t now_us = hc_now_us();

		elapsed_us = (now_us >= t0_us) ? (now_us - t0_us) : 0u;
		if ((is_val & UFS5_IS_FATAL) != 0u) {
			rc = -EIO;
			break;
		}
		if ((dbr & slot_bit) == 0u) {
			rc = 0;
			break;
		}
		if (elapsed_us >= UFS5_CMD_TIMEOUT_US) {
			timed_out = 1u;
			if (data) {
				(void)__atomic_fetch_add(&data_gate.timeouts_total, 1u,
				    __ATOMIC_RELAXED);
			}
			rc = -ETIMEDOUT;
			break;
		}
		if (polls < UFS5_WAIT_SPIN_ITERS) {
			polls++;
			hc_cpu_yield();
			continue;
		}
		sleeps++;
		if (elapsed_us < UFS5_WAIT_STAGE1_US) {
			ufs5_udelay(UFS5_WAIT_SHORT_US);
		} else if (hc_can_block_sleep(hc)) {
			used_block_sleep = 1u;
			hc_block_sleep_long(slot);
		} else {
			ufs5_udelay(UFS5_WAIT_LONG_US);
		}
	}

	if (data && slot < UFS5_HW_QUEUE_DEPTH) {
		uint32_t si1 = __atomic_load_n(&data_gate.sync_inflight, __ATOMIC_ACQUIRE);
		uint32_t ep1 = __atomic_load_n(&data_gate.sync_epoch, __ATOMIC_ACQUIRE);
		uint32_t si = (si1 > si0) ? si1 : si0;
		struct ufs5_hc_data_stats *st = &data_gate.slot_stats[slot];

		if (si == 0u && ep1 != ep0) {
			si = 1u;
		}
		st->hw_dbr_us = elapsed_us;
		st->last_lba = abs_lba;
		st->last_blks = lba_blocks;
		st->sync_inflight = si;
		st->polls = polls;
		st->sleeps = sleeps;
		st->sync_cmds = 0u;
		st->sync_blocks = 0u;
		st->timed_out = timed_out;
		st->used_block_sleep = used_block_sleep;
	}
	return rc;
}

bool
ufs5_hc_opcode_allowed_cdb(const uint8_t *cdb, uint8_t cdb_len, uint32_t data_len)
{
	uint8_t op;

	if (cdb == NULL) {
		return false;
	}
	op = cdb[0];
	if (!UFS5_SCSI_OPCODE_ALLOWED(op)) {
		return false;
	}

	switch (op) {
	case UFS5_SCSI_TEST_UNIT_READY:
		if (cdb_len != 6u || data_len != 0u) {
			return false;
		}
		for (size_t i = 1; i < 6; i++) {
			if (cdb[i] != 0u) {
				return false;
			}
		}
		return true;

	case UFS5_SCSI_INQUIRY: {
		uint32_t alloc_len;
		if (cdb_len != 6u || data_len == 0u || data_len > 256u) {
			return false;
		}
		if ((cdb[1] & 0xfeu) != 0u || cdb[5] != 0u) {
			return false;
		}
		if ((cdb[1] & 0x01u) == 0u && cdb[2] != 0u) {
			return false;
		}
		alloc_len = ufs5_get_be16(&cdb[3]);
		return alloc_len == data_len;
	}

	case UFS5_SCSI_READ_CAPACITY_10:
		if (cdb_len != 10u || data_len < 8u || data_len > 64u) {
			return false;
		}
		for (size_t i = 1; i < 10; i++) {
			if (cdb[i] != 0u) {
				return false;
			}
		}
		return true;

	case UFS5_SCSI_READ_10: {
		uint32_t blocks;
		if (cdb_len != 10u || data_len == 0u || data_len > UFS5_MAX_XFER_BYTES) {
			return false;
		}
		/* Disallow RDPROTECT / control flags */
		if ((cdb[1] & 0xe0u) != 0u || cdb[6] != 0u || cdb[9] != 0u) {
			return false;
		}
		blocks = ufs5_get_be16(&cdb[7]);
		if (blocks == 0u || (data_len % blocks) != 0u) {
			return false;
		}
		return true;
	}

	case UFS5_SCSI_READ_16: {
		uint32_t blocks;
		if (cdb_len != 16u || data_len == 0u || data_len > UFS5_MAX_XFER_BYTES) {
			return false;
		}
		if ((cdb[1] & 0xe0u) != 0u || cdb[14] != 0u || cdb[15] != 0u) {
			return false;
		}
		blocks = ufs5_get_be32(&cdb[10]);
		if (blocks == 0u || (data_len % blocks) != 0u) {
			return false;
		}
		return true;
	}

	case UFS5_SCSI_SERVICE_ACTION_IN_16: {
		uint32_t alloc_len;
		if (cdb_len != 16u || data_len < 32u || data_len > 256u) {
			return false;
		}
		/* Strictly permit SA=0x10 (READ CAPACITY(16)) only. */
		if ((cdb[1] & 0x1fu) != UFS5_SCSI_SA_READ_CAPACITY_16 ||
		    (cdb[1] & 0xe0u) != 0u) {
			return false;
		}
		alloc_len = ufs5_get_be32(&cdb[10]);
		if (alloc_len != data_len || cdb[14] != 0u || cdb[15] != 0u) {
			return false;
		}
		return true;
	}

	default:
		return false;
	}
}

int
ufs5_hc_validate_ro_cmd(const struct ufs5_ro_cmd *cmd)
{
	if (cmd == NULL) {
		return -EINVAL;
	}
	if (cmd->lun >= 8u && (cmd->lun & UFS5_LUN_WELL_KNOWN) == 0u) {
		return -EINVAL;
	}
	if (cmd->cdb[0] != cmd->opcode) {
		return -EPERM;
	}
	if (!ufs5_hc_opcode_allowed_cdb(cmd->cdb, cmd->cdb_len, cmd->data_len)) {
		return -EPERM;
	}
	return 0;
}

static int
wait_reg_mask(const struct ufs5_hc *hc, uint32_t reg, uint32_t mask, uint32_t expect,
    uint32_t timeout_us, uint32_t *out_last)
{
	uint32_t waited = 0u;
	for (;;) {
		uint32_t v = hc_rd32(hc, reg);
		if ((v & mask) == expect) {
			if (out_last != NULL) {
				*out_last = v;
			}
			return 0;
		}
		if (waited >= timeout_us) {
			if (out_last != NULL) {
				*out_last = v;
			}
			return -ETIMEDOUT;
		}
		ufs5_udelay(UFS5_POLL_STEP_US);
		waited += UFS5_POLL_STEP_US;
	}
}

int
ufs5_hc_probe(struct ufs5_hc *hc, uintptr_t mmio_base, struct ufs5_hc_probe_info *out_info)
{
	struct ufs5_hc_probe_info info;
	uint32_t ba_lo, ba_hi;

	if (hc == NULL || mmio_base == 0u) {
		return -EINVAL;
	}

	memset(&info, 0, sizeof(info));
	hc->mmio_base = mmio_base;
	hc->phys_base = UFS5_UFSHC_PHYS;
	hc->mmio_size = UFS5_UFSHC_MMIO_SIZE;

	/* Never touch 0x38..0x48 (UECPA..UECDME): they are clear-on-read! */
	info.cap = hc_rd32(hc, UFS5_REG_CAP);
	info.mcqcap = hc_rd32(hc, UFS5_REG_MCQCAP);
	info.ver = hc_rd32(hc, UFS5_REG_VER);
	info.hcddid = hc_rd32(hc, UFS5_REG_HCDDID);
	info.hcpmid = hc_rd32(hc, UFS5_REG_HCPMID);
	info.is = hc_rd32(hc, UFS5_REG_IS);
	info.ie = hc_rd32(hc, UFS5_REG_IE);
	info.hcs = hc_rd32(hc, UFS5_REG_HCS);
	info.hce = hc_rd32(hc, UFS5_REG_HCE);

	ba_lo = hc_rd32(hc, UFS5_REG_UTRLBA);
	ba_hi = hc_rd32(hc, UFS5_REG_UTRLBAU);
	info.utrlba = ((uint64_t)ba_hi << 32) | ba_lo;
	info.utrldbr = hc_rd32(hc, UFS5_REG_UTRLDBR);
	info.utrlrsr = hc_rd32(hc, UFS5_REG_UTRLRSR);
	info.utrlcnr = hc_rd32(hc, UFS5_REG_UTRLCNR);

	ba_lo = hc_rd32(hc, UFS5_REG_UTMRLBA);
	ba_hi = hc_rd32(hc, UFS5_REG_UTMRLBAU);
	info.utmrlba = ((uint64_t)ba_hi << 32) | ba_lo;
	info.utmrldbr = hc_rd32(hc, UFS5_REG_UTMRLDBR);
	info.utmrlrsr = hc_rd32(hc, UFS5_REG_UTMRLRSR);
	info.mem_cfg = hc_rd32(hc, UFS5_REG_MEM_CFG);

	info.nutrs = UFS5_CAP_NUTRS(info.cap);
	info.nutmrs = UFS5_CAP_NUTMRS(info.cap);
	info.handoff_ready =
	    (info.ver >= 0x300u) &&
	    ((info.cap & UFS5_CAP_64AS) != 0u) &&
	    ((info.cap & UFS5_CAP_SDB_DIS) == 0u) &&
	    ((info.hce & UFS5_HCE_ENABLE) != 0u) &&
	    ((info.hcs & (UFS5_HCS_DP | UFS5_HCS_UTRLRDY | UFS5_HCS_UCRDY)) ==
	        (UFS5_HCS_DP | UFS5_HCS_UTRLRDY | UFS5_HCS_UCRDY)) &&
	    ((info.mem_cfg & UFS5_MEM_CFG_MCQ) == 0u) &&
	    (info.utrldbr == 0u) &&
	    (info.utmrldbr == 0u);

	hc->probe = info;
	hc->probed = true;
	hc->saved_utrlba = info.utrlba;
	hc->saved_utrlrsr = info.utrlrsr;
	hc->saved_utrlcnr = info.utrlcnr;
	hc->saved_ie = info.ie;

	if (out_info != NULL) {
		*out_info = info;
	}
	return 0;
}

static void
hc_capture_diag_slot(struct ufs5_hc *hc, uint32_t slot, uint32_t stage)
{
	if (hc == NULL) {
		return;
	}
	if (slot < UFS5_HW_QUEUE_DEPTH) {
		hc->slots[slot].last_stage = stage;
		hc->slots[slot].last_ocs = 0xffu;
	}
	__atomic_store_n(&hc->last_stage, stage, __ATOMIC_RELEASE);
	hc->last_is = hc_rd32(hc, UFS5_REG_IS);
	hc->last_hcs = hc_rd32(hc, UFS5_REG_HCS);
	hc->last_dbr = hc_rd32(hc, UFS5_REG_UTRLDBR);
	hc->last_rsr = hc_rd32(hc, UFS5_REG_UTRLRSR);
	hc->last_cnr = hc_rd32(hc, UFS5_REG_UTRLCNR);
	hc->last_ahit = hc_rd32(hc, UFS5_REG_AHIT);
	hc->last_ocs = 0xffu;
	hc->last_rsp0 = 0u;
	hc->last_rsp1 = 0u;
	hc->last_rsp2 = 0u;
	hc->last_rsp3 = 0u;
	hc->last_rsp6 = 0u;
	hc->last_rsp7 = 0u;
	hc->last_sense_key = 0u;
	hc->last_asc = 0u;
	hc->last_ascq = 0u;
	hc->last_residual = 0u;
	hc->last_dseg_len = 0u;
	for (size_t i = 0; i < sizeof(hc->last_rsp_raw); i++) {
		hc->last_rsp_raw[i] = 0u;
	}
	if (hc->ws_va != NULL && hc->ws_size >= UFS5_DMA_WS_MIN_BYTES) {
		size_t ucd_off = ufs5_hc_slot_ucd_off(slot);
		if (slot == 0u || ucd_off + UFS5_UCD_BYTES <= hc->ws_size) {
			uint8_t *utrd = hc->ws_va + UFS5_DMA_WS_UTRL_OFF + slot * UFS5_UTRD_BYTES;
			uint8_t *rsp_dma = hc->ws_va + ucd_off + UFS5_UCD_RESPONSE_OFF;
			uint8_t dw2[4];
			uint8_t rsp_tmp[64];
			uint16_t dseg_len;

			hc_cache_flush(hc, utrd, UFS5_UTRD_BYTES);
			hc_cache_flush(hc, rsp_dma, sizeof(rsp_tmp));
			ufs5_dma_copy_from(dw2, &utrd[8], sizeof(dw2));
			ufs5_dma_copy_from(rsp_tmp, rsp_dma, sizeof(rsp_tmp));
			for (size_t i = 0; i < sizeof(hc->last_rsp_raw); i++) {
				hc->last_rsp_raw[i] = rsp_tmp[i];
			}
			hc->last_ocs = ufs5_get_le32(dw2) & 0xffu;
			if (slot < UFS5_HW_QUEUE_DEPTH) {
				hc->slots[slot].last_ocs = hc->last_ocs;
			}
			hc->last_rsp0 = rsp_tmp[0];
			hc->last_rsp1 = rsp_tmp[1];
			hc->last_rsp2 = rsp_tmp[2];
			hc->last_rsp3 = rsp_tmp[3];
			hc->last_rsp6 = rsp_tmp[6];
			hc->last_rsp7 = rsp_tmp[7];
			hc->last_residual = ufs5_get_be32(&rsp_tmp[12]);
			dseg_len = ufs5_get_be16(&rsp_tmp[10]);
			hc->last_dseg_len = dseg_len;
			if (dseg_len >= 16u && (32u + 16u) <= sizeof(rsp_tmp)) {
				hc->last_sense_key = rsp_tmp[34u + 2u] & 0x0fu;
				hc->last_asc = rsp_tmp[34u + 12u];
				hc->last_ascq = rsp_tmp[34u + 13u];
			}
		}
	}
	hc->last_sgfsr = 0u;
	hc->last_sgfsynr1 = 0u;
	hc->last_cb_fsr = 0u;
	hc->last_cb_far = 0u;
	if (hc->smmu != NULL && hc->smmu->probed) {
		ufs5_smmu_read_diag(hc->smmu, &hc->last_sgfsr, &hc->last_sgfsynr1,
		    &hc->last_cb_fsr, &hc->last_cb_far);
	}
}

static void
hc_capture_diag(struct ufs5_hc *hc, uint32_t stage)
{
	hc_capture_diag_slot(hc, UFS5_SLOT_PROOF, stage);
}

/*
 * DME_HIBERNATE_EXIT (UIC 0x18) when ABL left the link in manual Hibern8
 * (UICCMD low byte 0x17 = DME_HIBERNATE_ENTER).  Diagnostics are recorded in
 * hc->h8_*; a failure here is NOT fatal by itself (the TUR proof then fails
 * and captures the rest of the state).
 */
static void
hc_hibern8_exit_if_needed(struct ufs5_hc *hc)
{
	uint32_t uic = hc_rd32(hc, UFS5_REG_UICCMD);
	uint32_t v = 0u;
	uint32_t arg2;
	int rc = 0;

	hc->h8_uic_before = uic;
	hc->h8_exit_attempted = 0u;
	hc->h8_exit_rc = 0;
	if ((uic & 0xffu) != UFS5_UIC_DME_HIBERNATE_ENTER) {
		return;
	}
	hc->h8_exit_attempted = 1u;

	rc = wait_reg_mask(hc, UFS5_REG_HCS, UFS5_HCS_UCRDY, UFS5_HCS_UCRDY, 50000u, &v);
	if (rc != 0) {
		hc->h8_hcs = v;
		hc->h8_is = hc_rd32(hc, UFS5_REG_IS);
		hc->h8_exit_rc = rc;
		return;
	}
	hc_wr32(hc, UFS5_REG_IS, UFS5_IS_UCCS | UFS5_IS_UHXS);
	hc_wr32(hc, UFS5_REG_UICCMDARG1, 0u);
	hc_wr32(hc, UFS5_REG_UICCMDARG2, 0u);
	hc_wr32(hc, UFS5_REG_UICCMDARG3, 0u);
	hc_wr32(hc, UFS5_REG_UICCMD, UFS5_UIC_DME_HIBERNATE_EXIT);

	rc = wait_reg_mask(hc, UFS5_REG_IS, UFS5_IS_UCCS, UFS5_IS_UCCS, 500000u, &v);
	arg2 = hc_rd32(hc, UFS5_REG_UICCMDARG2) & 0xffu;
	hc->h8_arg2 = arg2;
	if (rc != 0) {
		hc->h8_is = v;
		hc->h8_hcs = hc_rd32(hc, UFS5_REG_HCS);
		hc->h8_exit_rc = -ETIMEDOUT;
		return;
	}
	hc_wr32(hc, UFS5_REG_IS, UFS5_IS_UCCS);
	if (arg2 != 0u) {
		hc->h8_is = hc_rd32(hc, UFS5_REG_IS);
		hc->h8_hcs = hc_rd32(hc, UFS5_REG_HCS);
		hc->h8_exit_rc = -EIO;
		return;
	}
	rc = wait_reg_mask(hc, UFS5_REG_IS, UFS5_IS_UHXS, UFS5_IS_UHXS, 500000u, &v);
	hc->h8_is = v;
	hc->h8_hcs = hc_rd32(hc, UFS5_REG_HCS);
	if (rc == 0) {
		hc_wr32(hc, UFS5_REG_IS, UFS5_IS_UHXS);
	}
	if (rc != 0) {
		hc->h8_exit_rc = -ETIMEDOUT;
	} else if (((hc->h8_hcs & UFS5_HCS_UPMCRS_MASK) >> UFS5_HCS_UPMCRS_SHIFT) !=
	    UFS5_UPMCRS_PWR_LOCAL) {
		hc->h8_exit_rc = -EIO;
	} else {
		hc->h8_exit_rc = 0;
	}
}

/*
 * Dedicated, readback-audited non-media wakeup for UFS Device W-LUN (0xD0):
 * transitions the UFS chip from ABL's PowerDown (START STOP UNIT CDB[4]=0x30)
 * back to Active power condition (CDB[4]=0x10). Never touches LUN 0 media and
 * never goes through ufs5_hc_exec_ro_cmd() (which still refuses 0x1B with -EPERM).
 */
static int
hc_wake_active_power_mode(struct ufs5_hc *hc)
{
	uint8_t *utrd;
	uint8_t *ucd;
	uint8_t *rsp_dma;
	uint8_t *utrd_s;
	uint8_t *ucd_s;
	const uint8_t *rsp;
	uint64_t ucd_pa;
	uint32_t dw0, ocs;
	uint16_t dseg_len;

	if (hc == NULL || !hc->switched_in || hc->quiesced || hc->ws_va == NULL) {
		return -ENXIO;
	}

	utrd = hc->ws_va + UFS5_DMA_WS_UTRL_OFF + UFS5_SLOT_PROOF * UFS5_UTRD_BYTES;
	ucd = hc->ws_va + UFS5_DMA_WS_UCD_OFF;
	rsp_dma = ucd + UFS5_UCD_RESPONSE_OFF;
	utrd_s = hc->utrd_stage;
	ucd_s = hc->ucd_stage;
	rsp = hc->rsp_stage;
	ucd_pa = hc->ws_pa + UFS5_DMA_WS_UCD_OFF;

	for (int attempt = 0; attempt < 2; attempt++) {
		uint8_t utrd_rb[UFS5_UTRD_BYTES];
		uint8_t ucd_rb[32];
		uint32_t waited = 0u;
		uint32_t rb_dw0, rb_dw2, rb_dw6, rb_dw7;

		if ((hc_rd32(hc, UFS5_REG_UTRLDBR) & (1u << UFS5_SLOT_PROOF)) != 0u) {
			return -EBUSY;
		}
		if ((hc_rd32(hc, UFS5_REG_UTRLRSR) & 1u) == 0u) {
			return -ENXIO;
		}

		for (size_t i = 0u; i < UFS5_UTRD_BYTES; i++) {
			utrd_s[i] = 0u;
		}
		for (size_t i = 0u; i < UFS5_UCD_BYTES; i++) {
			ucd_s[i] = 0u;
		}
		for (size_t i = 0u; i < UFS5_UCD_RESPONSE_LEN; i++) {
			hc->rsp_stage[i] = 0u;
		}

		dw0 = UFS5_UTRD_CT_UFS | UFS5_UTRD_DD_NONE | UFS5_UTRD_INT;
		ufs5_put_le32(&utrd_s[0], dw0);
		ufs5_put_le32(&utrd_s[8], UFS5_OCS_INVALID);
		ufs5_put_le32(&utrd_s[16], (uint32_t)(ucd_pa & 0xffffffffu));
		ufs5_put_le32(&utrd_s[20], (uint32_t)(ucd_pa >> 32));
		ufs5_put_le32(&utrd_s[24],
		    ((UFS5_UCD_RESPONSE_OFF / 4u) << 16) | (UFS5_UCD_RESPONSE_LEN / 4u));
		ufs5_put_le32(&utrd_s[28], ((UFS5_UCD_PRDT_OFF / 4u) << 16));

		ucd_s[0] = UFS5_UPIU_COMMAND;
		ucd_s[1] = 0u;
		ucd_s[2] = UFS5_WLUN_UFS_DEVICE;
		ucd_s[3] = (uint8_t)UFS5_SLOT_PROOF;
		ucd_s[4] = UFS5_SCSI_CMD_SET;
		ucd_s[16] = UFS5_SSU_OPCODE_WAKE_ONLY;
		ucd_s[20] = UFS5_SSU_PC_ACTIVE;

		ufs5_dma_copy_to(ucd, ucd_s, UFS5_UCD_BYTES);
		ufs5_dma_copy_to(utrd, utrd_s, UFS5_UTRD_BYTES);

		ufs5_dma_copy_from(utrd_rb, utrd, sizeof(utrd_rb));
		ufs5_dma_copy_from(ucd_rb, ucd, sizeof(ucd_rb));
		rb_dw0 = ufs5_get_le32(&utrd_rb[0]);
		rb_dw2 = ufs5_get_le32(&utrd_rb[8]);
		rb_dw6 = ufs5_get_le32(&utrd_rb[24]);
		rb_dw7 = ufs5_get_le32(&utrd_rb[28]);
		if (rb_dw0 != dw0 || (rb_dw2 & 0xffu) != UFS5_OCS_INVALID ||
		    rb_dw6 != (((UFS5_UCD_RESPONSE_OFF / 4u) << 16) | (UFS5_UCD_RESPONSE_LEN / 4u)) ||
		    rb_dw7 != ((UFS5_UCD_PRDT_OFF / 4u) << 16) ||
		    ucd_rb[0] != UFS5_UPIU_COMMAND || ucd_rb[1] != 0u ||
		    ucd_rb[2] != UFS5_WLUN_UFS_DEVICE || ucd_rb[3] != UFS5_SLOT_PROOF ||
		    ucd_rb[4] != UFS5_SCSI_CMD_SET || ufs5_get_be32(&ucd_rb[12]) != 0u ||
		    ucd_rb[16] != UFS5_SSU_OPCODE_WAKE_ONLY || ucd_rb[20] != UFS5_SSU_PC_ACTIVE) {
			return -EPERM;
		}
		for (size_t i = 17u; i < 32u; i++) {
			if (i != 20u && ucd_rb[i] != 0u) {
				return -EPERM;
			}
		}

		hc_cache_clean(hc, utrd, UFS5_UTRD_BYTES);
		hc_cache_clean(hc, ucd, UFS5_UCD_BYTES);

		if ((hc_rd32(hc, UFS5_REG_UTRLCNR) & (1u << UFS5_SLOT_PROOF)) != 0u) {
			hc_wr32(hc, UFS5_REG_UTRLCNR, (1u << UFS5_SLOT_PROOF));
		}

		ufs5_barrier();
		hc_wr32(hc, UFS5_REG_UTRLDBR, (1u << UFS5_SLOT_PROOF));

		for (;;) {
			uint32_t dbr = hc_rd32(hc, UFS5_REG_UTRLDBR);
			uint32_t is_val = hc_rd32(hc, UFS5_REG_IS);
			if ((is_val & UFS5_IS_FATAL) != 0u) {
				hc_capture_diag(hc, 11u);
				return -EIO;
			}
			if ((dbr & (1u << UFS5_SLOT_PROOF)) == 0u) {
				break;
			}
			if (waited >= UFS5_CMD_TIMEOUT_US) {
				hc_capture_diag(hc, 11u);
				return -ETIMEDOUT;
			}
			ufs5_udelay(UFS5_POLL_STEP_US);
			waited += UFS5_POLL_STEP_US;
		}

		if ((hc_rd32(hc, UFS5_REG_UTRLCNR) & (1u << UFS5_SLOT_PROOF)) != 0u) {
			hc_wr32(hc, UFS5_REG_UTRLCNR, (1u << UFS5_SLOT_PROOF));
		}

		if (hc->smmu != NULL) {
			uint32_t sgfsr = 0, sgfsynr1 = 0, cb_fsr = 0;
			int smmu_rc = ufs5_smmu_check_faults(hc->smmu, &sgfsr, &sgfsynr1, &cb_fsr);
			if (smmu_rc != 0) {
				hc_capture_diag(hc, 11u);
				return smmu_rc;
			}
		}

		hc_cache_flush(hc, utrd, UFS5_UTRD_BYTES);
		hc_cache_flush(hc, rsp_dma, UFS5_UCD_RESPONSE_LEN);
		ufs5_dma_copy_from(utrd_s, utrd, UFS5_UTRD_BYTES);
		ufs5_dma_copy_from(hc->rsp_stage, rsp_dma, UFS5_UCD_RESPONSE_LEN);

		ocs = ufs5_get_le32(&utrd_s[8]) & 0xffu;
		dseg_len = ufs5_get_be16(&rsp[10]);
		hc->pwr_wake_ocs = (uint8_t)ocs;
		hc->pwr_wake_rsp0 = rsp[0];
		hc->pwr_wake_rsp6 = rsp[6];
		hc->pwr_wake_rsp7 = rsp[7];
		hc->pwr_wake_dseg_len = dseg_len;
		for (size_t i = 0u; i < sizeof(hc->pwr_wake_rsp_raw); i++) {
			hc->pwr_wake_rsp_raw[i] = rsp[i];
		}

		if (ocs == UFS5_OCS_SUCCESS &&
		    (rsp[0] & 0x3fu) == UFS5_UPIU_RESPONSE &&
		    rsp[3] == UFS5_SLOT_PROOF) {
			if (rsp[6] == 0u && rsp[7] == 0u) {
				hc->last_stage = 0u;
				return 0;
			}
			if (rsp[7] == 0x02u && dseg_len >= 5u &&
			    (rsp[36] & 0x0fu) == 0x06u && attempt == 0) {
				ufs5_udelay(5000u);
				continue;
			}
		}
		hc_capture_diag(hc, 11u);
		return -EIO;
	}
	return -EIO;
}

int
ufs5_hc_switch_in(struct ufs5_hc *hc, uintptr_t mmio_base,
    struct ufs5_smmu_ctx *smmu, void *ws_va, uint64_t ws_pa, size_t ws_size,
    bool run_tur_proof)
{
	struct ufs5_hc_probe_info info;
	uint32_t saved_utrlcnr;
	uint32_t saved_utrlrsr;
	uint32_t saved_ie;
	uint64_t saved_utrlba;
	uint32_t rb_lo, rb_hi;
	bool dma_nc;
	bool fast_mode;
	bool dma_coherent;
	uint32_t max_slots;
	uint32_t init_slot_mask;
	int rc;

	if (hc == NULL || mmio_base == 0u || ws_va == NULL || ws_size < UFS5_DMA_WS_MIN_BYTES) {
		return -EINVAL;
	}
	if (!ufs5_dma_addr_valid(ws_pa, UFS5_DMA_WS_MIN_BYTES, UFS5_DMA_WS_MIN_BYTES)) {
		return -EINVAL;
	}

	if (ufs5_hc_data_revoke(hc) != 0) return -EBUSY;
	dma_nc = hc->dma_nc; /* caller selects non-cacheable DMA before switch_in */
	fast_mode = hc->fast_mode; /* caller may select ufs5_fast before switch_in */
	dma_coherent = hc->dma_coherent;
	memset(hc, 0, sizeof(*hc));
	hc->dma_nc = dma_nc;
	hc->fast_mode = fast_mode;
	hc->dma_coherent = dma_coherent;
	hc->smmu = smmu;
	hc->ws_va = (uint8_t *)ws_va;
	hc->ws_pa = ws_pa;
	hc->ws_size = ws_size;
	hc->next_tag = 1u;

	rc = ufs5_hc_probe(hc, mmio_base, &info);
	if (rc != 0) {
		return rc;
	}
	if (!info.handoff_ready) {
		return (info.utrldbr != 0u || info.utmrldbr != 0u) ? -EBUSY : -ENXIO;
	}

	if (ws_size >= UFS5_DMA_WS_QD8_MIN_BYTES) {
		max_slots = (info.nutrs < UFS5_HW_QUEUE_DEPTH) ?
		    info.nutrs : UFS5_HW_QUEUE_DEPTH;
		if (max_slots == 0u) {
			max_slots = 1u;
		}
	} else {
		max_slots = 1u;
	}
	hc->max_slots = max_slots;
	for (uint32_t s = 0u; s < max_slots; s++) {
		size_t off = ufs5_hc_slot_ucd_off(s);
		if (off + UFS5_UCD_BYTES <= ws_size &&
		    ws_pa + off + UFS5_UCD_BYTES <= UFS5_IOVA_LIMIT) {
			hc->slots[s].ucd_pa = ws_pa + off;
		} else {
			hc->slots[s].ucd_pa = 0u;
		}
	}
	init_slot_mask = hc_slot_mask(hc);

	/* Verify SMMU state before programming DMA list or ringing any doorbell. */
	if (smmu != NULL) {
		if (!smmu->probed || !smmu->bypass_ready) {
			return -EACCES;
		}
		if (smmu->info.state == UFS5_SMMU_STATE_FAULT_UNMATCHED ||
		    smmu->info.state == UFS5_SMMU_STATE_FAULT_S2CR ||
		    smmu->info.state == UFS5_SMMU_STATE_CONFLICT ||
		    smmu->info.state == UFS5_SMMU_STATE_ERROR) {
			return -EACCES;
		}
	}

	saved_utrlba = hc->saved_utrlba;
	saved_utrlrsr = hc->saved_utrlrsr;
	saved_utrlcnr = hc->saved_utrlcnr;
	saved_ie = hc->saved_ie;

	/* Mask interrupts while polling if bootloader left any enabled. */
	if (saved_ie != 0u) {
		hc_wr32(hc, UFS5_REG_IE, 0u);
	}

	/* Stop ABL's UTRL before reprogramming UTRLBA/UTRLBAU (never dereference ABL PA). */
	if ((saved_utrlrsr & 1u) != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLRSR, 0u);
		rc = wait_reg_mask(hc, UFS5_REG_UTRLRSR, 1u, 0u, UFS5_RSR_TIMEOUT_US, NULL);
		if (rc != 0) {
			hc_capture_diag(hc, 1u);
			goto fail_restore;
		}
	}

	/* Clear completion bits for our slots only if left set. */
	if ((saved_utrlcnr & init_slot_mask) != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLCNR, (saved_utrlcnr & init_slot_mask));
	}

	ufs5_dma_zero(hc->ws_va, UFS5_DMA_WS_MIN_BYTES);
	hc_cache_clean(hc, hc->ws_va, UFS5_DMA_WS_MIN_BYTES);
	for (uint32_t s = 1u; s < max_slots; s++) {
		size_t off = ufs5_hc_slot_ucd_off(s);
		if (off + UFS5_UCD_BYTES <= ws_size) {
			ufs5_dma_zero(hc->ws_va + off, UFS5_UCD_BYTES);
			hc_cache_clean(hc, hc->ws_va + off, UFS5_UCD_BYTES);
		}
	}

	hc_wr32(hc, UFS5_REG_UTRLBA, (uint32_t)(ws_pa & 0xffffffffu));
	hc_wr32(hc, UFS5_REG_UTRLBAU, (uint32_t)(ws_pa >> 32));
	ufs5_barrier();

	rb_lo = hc_rd32(hc, UFS5_REG_UTRLBA);
	rb_hi = hc_rd32(hc, UFS5_REG_UTRLBAU);
	if ((((uint64_t)rb_hi << 32) | rb_lo) != ws_pa) {
		hc_capture_diag(hc, 2u);
		rc = -EIO;
		goto fail_restore;
	}

	hc_wr32(hc, UFS5_REG_UTRLRSR, 1u);
	rc = wait_reg_mask(hc, UFS5_REG_UTRLRSR, 1u, 1u, UFS5_RSR_TIMEOUT_US, NULL);
	if (rc != 0) {
		hc_capture_diag(hc, 3u);
		goto fail_restore;
	}

	hc->switched_in = true;
	hc->quiesced = false;

	/* ABL leaves the UniPro link in manual Hibern8 (UICCMD=0x17) and device in PowerDown (0xD0 SSU 0x30). */
	hc_hibern8_exit_if_needed(hc);
	{
		uint32_t hcs_now = hc_rd32(hc, UFS5_REG_HCS);

		if ((hcs_now & (UFS5_HCS_DP | UFS5_HCS_UTRLRDY)) !=
		    (UFS5_HCS_DP | UFS5_HCS_UTRLRDY)) {
			hc_capture_diag(hc, 10u);
			(void)ufs5_hc_quiesce(hc);
			return -EIO;
		}
	}

	if (hc->h8_exit_attempted != 0u) {
		hc->pwr_wake_attempted = 1u;
		hc->pwr_wake_rc = hc_wake_active_power_mode(hc);
		if (hc->pwr_wake_rc == -ETIMEDOUT) {
			(void)ufs5_hc_quiesce(hc);
			return hc->pwr_wake_rc;
		}
	}

	if (run_tur_proof) {
		int attempt;

		for (attempt = 0; attempt < 5; attempt++) {
			rc = ufs5_hc_test_unit_ready(hc, 0u);
			if (rc == 0 || rc != -EAGAIN) {
				break;
			}
			if (hc->last_sense_key == 0x02u && hc->pwr_wake_attempted == 0u) {
				hc->pwr_wake_attempted = 1u;
				hc->pwr_wake_rc = hc_wake_active_power_mode(hc);
				if (hc->pwr_wake_rc == -ETIMEDOUT) {
					(void)ufs5_hc_quiesce(hc);
					return hc->pwr_wake_rc;
				}
			}
			if (attempt + 1 < 5) {
				ufs5_udelay(10000u);
			}
		}
		if (rc != 0 && hc->last_ocs == UFS5_OCS_SUCCESS &&
		    (hc->last_rsp0 & 0x3fu) == UFS5_UPIU_RESPONSE &&
		    hc->last_rsp7 == 0x02u) {
			uint8_t inq[96];
			uint64_t cap_blocks = 0u;
			uint32_t cap_bsz = 0u;

			for (size_t i = 0; i < sizeof(inq); i++) {
				inq[i] = 0u;
			}
			hc->tur_fallback_used = 1u;
			hc->tur_last_rc = rc;
			hc->tur_dseg_len = hc->last_dseg_len;
			for (size_t i = 0; i < sizeof(hc->tur_rsp_raw); i++) {
				hc->tur_rsp_raw[i] = hc->last_rsp_raw[i];
			}
			(void)ufs5_hc_inquiry(hc, 0u, inq, sizeof(inq));
			rc = ufs5_hc_read_capacity16(hc, 0u, &cap_blocks, &cap_bsz);
		}
		if (rc != 0) {
			if (hc->last_stage == 0u) {
				hc_capture_diag(hc, 4u);
			}
			(void)ufs5_hc_quiesce(hc);
			return rc;
		}
	}

	if (smmu != NULL) {
		uint32_t sgfsr = 0, sgfsynr1 = 0, cb_fsr = 0;
		rc = ufs5_smmu_check_faults(smmu, &sgfsr, &sgfsynr1, &cb_fsr);
		if (rc != 0) {
			hc_capture_diag(hc, 5u);
			(void)ufs5_hc_quiesce(hc);
			return rc;
		}
	}

	hc->last_stage = 0u;
	return 0;

fail_restore:
	hc_wr32(hc, UFS5_REG_UTRLRSR, 0u);
	(void)wait_reg_mask(hc, UFS5_REG_UTRLRSR, 1u, 0u, UFS5_RSR_TIMEOUT_US, NULL);
	hc_wr32(hc, UFS5_REG_UTRLBA, (uint32_t)(saved_utrlba & 0xffffffffu));
	hc_wr32(hc, UFS5_REG_UTRLBAU, (uint32_t)(saved_utrlba >> 32));
	if ((saved_utrlrsr & 1u) != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLRSR, 1u);
		(void)wait_reg_mask(hc, UFS5_REG_UTRLRSR, 1u, 1u, UFS5_RSR_TIMEOUT_US, NULL);
	}
	if (saved_ie != 0u) {
		hc_wr32(hc, UFS5_REG_IE, saved_ie);
	}
	return rc;
}

int
ufs5_hc_set_slot_ucd_pa(struct ufs5_hc *hc, uint32_t slot, uint64_t ucd_pa)
{
	if (hc == NULL || slot >= hc->max_slots || slot >= UFS5_HW_QUEUE_DEPTH) {
		return -EINVAL;
	}
	if (!ufs5_dma_addr_valid(ucd_pa, UFS5_UCD_BYTES, 128u)) {
		return -EINVAL;
	}
	hc->slots[slot].ucd_pa = ucd_pa;
	return 0;
}

int
ufs5_hc_quiesce(struct ufs5_hc *hc)
{
	uint32_t dbr = 0u;
	uint32_t slot_mask;
	uint32_t cnr;
	uint32_t clear_cnr;
	uint32_t rb_lo, rb_hi, rb_rsr;
	int rc = 0;
	int smmu_rc = 0;

	if (hc == NULL) {
		return -EINVAL;
	}
	if (ufs5_hc_data_revoke(hc) != 0) return -EBUSY;
	if (!hc->switched_in || hc->quiesced) {
		return 0;
	}

	slot_mask = hc_slot_mask(hc);
	rc = wait_reg_mask(hc, UFS5_REG_UTRLDBR, slot_mask, 0u,
	    UFS5_RSR_TIMEOUT_US, &dbr);
	if ((dbr & slot_mask) != 0u) {
		/* JESD223 UTRLCLR is active-low: clear only still-active slots we own. */
		hc_wr32(hc, UFS5_REG_UTRLCLR, ~(dbr & slot_mask));
		rc = wait_reg_mask(hc, UFS5_REG_UTRLDBR, slot_mask, 0u,
		    500000u, &dbr);
		if (rc != 0 || dbr != 0u) {
			rc = (rc != 0) ? rc : -EBUSY;
		}
	} else if (rc == 0 && dbr != 0u) {
		rc = -EBUSY;
	}

	/* Clear only completion bits set while our workspace was active. */
	cnr = hc_rd32(hc, UFS5_REG_UTRLCNR);
	clear_cnr = cnr & ~hc->saved_utrlcnr;
	if (clear_cnr != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLCNR, clear_cnr);
	}

	hc_wr32(hc, UFS5_REG_UTRLRSR, 0u);
	if (wait_reg_mask(hc, UFS5_REG_UTRLRSR, 1u, 0u, UFS5_RSR_TIMEOUT_US, NULL) != 0 &&
	    rc == 0) {
		rc = -ETIMEDOUT;
	}

	hc_wr32(hc, UFS5_REG_UTRLBA, (uint32_t)(hc->saved_utrlba & 0xffffffffu));
	hc_wr32(hc, UFS5_REG_UTRLBAU, (uint32_t)(hc->saved_utrlba >> 32));
	ufs5_barrier();

	if ((hc->saved_utrlrsr & 1u) != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLRSR, 1u);
		if (wait_reg_mask(hc, UFS5_REG_UTRLRSR, 1u, 1u, UFS5_RSR_TIMEOUT_US, NULL) != 0 &&
		    rc == 0) {
			rc = -ETIMEDOUT;
		}
	}

	rb_lo = hc_rd32(hc, UFS5_REG_UTRLBA);
	rb_hi = hc_rd32(hc, UFS5_REG_UTRLBAU);
	rb_rsr = hc_rd32(hc, UFS5_REG_UTRLRSR);
	if ((((uint64_t)rb_hi << 32) | rb_lo) != hc->saved_utrlba ||
	    (rb_rsr & 1u) != (hc->saved_utrlrsr & 1u)) {
		if (rc == 0) {
			rc = -EIO;
		}
	}

	hc_wr32(hc, UFS5_REG_IE, hc->saved_ie);

	if (hc->smmu != NULL) {
		smmu_rc = ufs5_smmu_restore(hc->smmu);
		if (rc == 0 && smmu_rc != 0) {
			rc = smmu_rc;
		}
	}

	__atomic_store_n(&hc->active_slot_mask, 0u, __ATOMIC_RELEASE);
	/* No A/B state is armed. */
	hc->switched_in = false;
	hc->quiesced = true;
	hc->dma_coherent = false;
	hc->write_window_enabled = false;
	return rc;
}

int
ufs5_hc_verify_dma_slot_ro_readback(const volatile uint8_t *utrd_v,
    const volatile uint8_t *ucd_v, uint8_t expected_len_cdb,
    uint32_t expected_data_len, uint32_t expected_nsegs)
{
	uint8_t utrd[UFS5_UTRD_BYTES];
	uint8_t upiu[32];
	uint32_t dw0, dw2, dw6, dw7;
	uint32_t expected_dd;

	for (size_t i = 0; i < sizeof(utrd); i++) {
		utrd[i] = utrd_v[i];
	}
	for (size_t i = 0; i < sizeof(upiu); i++) {
		upiu[i] = ucd_v[i];
	}

	dw0 = ufs5_get_le32(&utrd[0]);
	dw2 = ufs5_get_le32(&utrd[8]);
	dw6 = ufs5_get_le32(&utrd[24]);
	dw7 = ufs5_get_le32(&utrd[28]);

	expected_dd = (expected_data_len > 0u) ? UFS5_UTRD_DD_IN : UFS5_UTRD_DD_NONE;
	if ((dw0 & UFS5_UTRD_CT_MASK) != UFS5_UTRD_CT_UFS) {
		return -EPERM;
	}
	if ((dw0 & UFS5_UTRD_DD_MASK) != expected_dd ||
	    (dw0 & UFS5_UTRD_DD_MASK) == UFS5_UTRD_DD_OUT ||
	    (dw0 & UFS5_UTRD_RESERVED_MASK) != 0u) {
		return -EPERM;
	}
	if ((dw2 & 0xffu) != UFS5_OCS_INVALID) {
		return -EIO;
	}
	if ((dw6 & 0xffffu) != (UFS5_UCD_RESPONSE_LEN / 4u) ||
	    ((dw6 >> 16) & 0xffffu) != (UFS5_UCD_RESPONSE_OFF / 4u)) {
		return -EINVAL;
	}
	if ((dw7 & 0xffffu) != expected_nsegs ||
	    ((dw7 >> 16) & 0xffffu) != (UFS5_UCD_PRDT_OFF / 4u)) {
		return -EINVAL;
	}

	if (upiu[0] != UFS5_UPIU_COMMAND || upiu[4] != UFS5_SCSI_CMD_SET) {
		return -EPERM;
	}
	if ((upiu[1] & UFS5_UPIU_FLAG_WRITE) != 0u) {
		return -EPERM;
	}
	if (expected_data_len > 0u && upiu[1] != UFS5_UPIU_FLAG_READ) {
		return -EPERM;
	}
	if (expected_data_len == 0u && upiu[1] != 0u) {
		return -EPERM;
	}
	if (ufs5_get_be32(&upiu[12]) != expected_data_len) {
		return -EINVAL;
	}
	if (!ufs5_hc_opcode_allowed_cdb(&upiu[16], expected_len_cdb, expected_data_len)) {
		return -EPERM;
	}
	return 0;
}

static int
hc_finish_exec_error_slot(struct ufs5_hc *hc, uint32_t slot, uint32_t stage, int err_rc,
    const volatile uint8_t *utrd, const volatile uint8_t *ucd,
    uint8_t cdb_len, uint32_t data_len, uint32_t nsegs,
    bool ro_verified, bool smmu_checked)
{
	__atomic_store_n(&hc->fast_recheck, true, __ATOMIC_RELEASE);
	hc_capture_diag_slot(hc, slot, stage);
	if (!ro_verified) {
		int vrc = ufs5_hc_verify_dma_slot_ro_readback(utrd, ucd,
		    cdb_len, data_len, nsegs);
		(void)__atomic_fetch_add(&hc->ro_verify_count, 1u, __ATOMIC_RELAXED);
		if (vrc == -EPERM) {
			err_rc = -EPERM;
		}
	}
	if (!smmu_checked && hc->smmu != NULL) {
		uint32_t sgfsr = 0u, sgfsynr1 = 0u, cb_fsr = 0u;
		int smmu_rc = ufs5_smmu_check_faults(hc->smmu,
		    &sgfsr, &sgfsynr1, &cb_fsr);
		(void)__atomic_fetch_add(&hc->smmu_check_count, 1u, __ATOMIC_RELAXED);
		if (smmu_rc != 0) {
			hc->last_sgfsr = sgfsr;
			hc->last_sgfsynr1 = sgfsynr1;
			hc->last_cb_fsr = cb_fsr;
		}
	}
	return err_rc;
}

static int
hc_exec_ro_cmd_slot(struct ufs5_hc *hc, uint32_t slot,
    struct ufs5_ro_cmd *cmd, const struct ufs5_dma_seg *segs, size_t nsegs, bool data)
{
	uint8_t *utrd;      /* DMA memory (possibly Device-GRE): ufs5_dma_* only */
	uint8_t *ucd;       /* DMA memory */
	uint8_t *rsp_dma;   /* DMA memory */
	uint8_t *utrd_s;    /* normal-RAM per-slot staging */
	uint8_t *ucd_s;
	const uint8_t *rsp;
	size_t ucd_off;
	uint64_t ucd_pa;
	uint64_t seg_total = 0u;
	uint32_t slot_bit;
	uint8_t tag;
	uint32_t dw0;
	uint32_t ocs;
	uint16_t dseg_len;
	int rc;
	bool is_read_cmd;
	bool fast_steady;
	bool ro_verified = false;
	bool smmu_checked = false;
	bool coh_data;
	uint64_t rd_lba = 0u;
	uint32_t rd_blks = 0u;

	if (hc == NULL || cmd == NULL) {
		return -EINVAL;
	}

	/* First-line strict opcode & CDB check BEFORE checking controller state. */
	rc = ufs5_hc_validate_ro_cmd(cmd);
	if (rc != 0) {
		(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
		return rc;
	}
	if (!hc->switched_in || hc->quiesced || hc->ws_va == NULL) {
		return -ENXIO;
	}
	if (slot >= hc->max_slots || slot >= UFS5_HW_QUEUE_DEPTH) {
		return -EINVAL;
	}
	ucd_off = ufs5_hc_slot_ucd_off(slot);
	if (ucd_off + UFS5_UCD_BYTES > hc->ws_size) {
		return -EINVAL;
	}

	slot_bit = 1u << slot;
	is_read_cmd = (cmd->opcode == UFS5_SCSI_READ_10 ||
	    cmd->opcode == UFS5_SCSI_READ_16);
	fast_steady = !data && hc->fast_mode && !__atomic_load_n(&hc->fast_recheck, __ATOMIC_ACQUIRE) &&
	    (__atomic_load_n(&hc->ro_commands_ok, __ATOMIC_RELAXED) >= UFS5_FAST_WARMUP_CMDS) &&
	    is_read_cmd;
	coh_data = (!data || __atomic_load_n(&data_gate.coh_optin, __ATOMIC_ACQUIRE) != 0u) &&
	    __atomic_load_n(&hc->dma_coherent, __ATOMIC_ACQUIRE) && !hc->dma_nc;
	if (data && is_read_cmd) {
		if (cmd->opcode == UFS5_SCSI_READ_10 && cmd->cdb_len == 10u) {
			rd_lba = (uint64_t)ufs5_get_be32(&cmd->cdb[2]);
			rd_blks = (uint32_t)ufs5_get_be16(&cmd->cdb[7]);
		} else if (cmd->opcode == UFS5_SCSI_READ_16 && cmd->cdb_len == 16u) {
			rd_lba = ufs5_get_be64(&cmd->cdb[2]);
			rd_blks = ufs5_get_be32(&cmd->cdb[10]);
		}
	}
	if (cmd->data_len == 0u) {
		if (nsegs != 0u) {
			return -EINVAL;
		}
	} else {
		if (segs == NULL || nsegs == 0u || nsegs > UFS5_PRDT_MAX_ENTRIES) {
			return -EINVAL;
		}
		for (size_t i = 0; i < nsegs; i++) {
			if (segs[i].len == 0u || segs[i].len > UFS5_PRD_MAX_BYTES ||
			    (segs[i].len & 3u) != 0u) {
				return -EINVAL;
			}
			if (!ufs5_dma_addr_valid(segs[i].pa, segs[i].len, 4u)) {
				return -EINVAL;
			}
			seg_total += segs[i].len;
		}
		if (seg_total != cmd->data_len) {
			return -EINVAL;
		}
	}

	/* Require assigned slot idle before staging UTRD/UCD. */
	if ((hc_rd32(hc, UFS5_REG_UTRLDBR) & slot_bit) != 0u) {
		return -EBUSY;
	}
	if ((hc_rd32(hc, UFS5_REG_UTRLRSR) & 1u) == 0u) {
		return -ENXIO;
	}

	hc->slots[slot].last_stage = 0u;
	utrd = hc->ws_va + UFS5_DMA_WS_UTRL_OFF + slot * UFS5_UTRD_BYTES;
	ucd = hc->ws_va + ucd_off;
	rsp_dma = ucd + UFS5_UCD_RESPONSE_OFF;
	utrd_s = hc->slots[slot].utrd_stage;
	ucd_s = hc->slots[slot].ucd_stage;
	rsp = hc->slots[slot].rsp_stage;
	ucd_pa = hc_slot_ucd_pa(hc, slot);
	if (!ufs5_dma_addr_valid(ucd_pa, UFS5_UCD_BYTES, 128u)) {
		return -EINVAL;
	}

	/* Build everything in per-slot normal RAM first; DMA memory only sees bulk aligned copies. */
	memset(utrd_s, 0, UFS5_UTRD_BYTES);
	memset(ucd_s, 0, UFS5_UCD_BYTES);
	memset(hc->slots[slot].rsp_stage, 0, sizeof(hc->slots[slot].rsp_stage));

	dw0 = UFS5_UTRD_CT_UFS |
	    ((cmd->data_len > 0u) ? UFS5_UTRD_DD_IN : UFS5_UTRD_DD_NONE) |
	    UFS5_UTRD_INT;
	ufs5_put_le32(&utrd_s[0], dw0);
	ufs5_put_le32(&utrd_s[8], UFS5_OCS_INVALID);
	ufs5_put_le32(&utrd_s[16], (uint32_t)(ucd_pa & 0xffffffffu));
	ufs5_put_le32(&utrd_s[20], (uint32_t)(ucd_pa >> 32));
	/* JESD223E UTRD DW6 = (RuO << 16) | RuL, DW7 = (PrdtO << 16) | PrdtL */
	ufs5_put_le32(&utrd_s[24],
	    ((UFS5_UCD_RESPONSE_OFF / 4u) << 16) | (UFS5_UCD_RESPONSE_LEN / 4u));
	ufs5_put_le32(&utrd_s[28],
	    ((UFS5_UCD_PRDT_OFF / 4u) << 16) | (uint32_t)nsegs);

	/* JESD223E SDB mode uses slot index as UPIU Task Tag. */
	tag = (uint8_t)slot;
	if (slot == 0u) {
		hc->next_tag = tag;
	}

	ucd_s[0] = UFS5_UPIU_COMMAND;
	ucd_s[1] = (cmd->data_len > 0u) ? UFS5_UPIU_FLAG_READ : 0u;
	ucd_s[2] = cmd->lun;
	ucd_s[3] = tag;
	ucd_s[4] = UFS5_SCSI_CMD_SET;
	ufs5_put_be32(&ucd_s[12], cmd->data_len);
	memcpy(&ucd_s[16], cmd->cdb, cmd->cdb_len);

	for (size_t i = 0; i < nsegs; i++) {
		uint8_t *prd = ucd_s + UFS5_UCD_PRDT_OFF + i * UFS5_PRD_BYTES;
		ufs5_put_le32(&prd[0], (uint32_t)(segs[i].pa & 0xffffffffu));
		ufs5_put_le32(&prd[4], (uint32_t)(segs[i].pa >> 32));
		ufs5_put_le32(&prd[8], 0u);
		ufs5_put_le32(&prd[12], segs[i].len - 1u);
	}

	/* Push the staged UTRD/UCD into DMA memory, then verify what the HC will really see. */
	ufs5_dma_copy_to(ucd, ucd_s, UFS5_UCD_BYTES);
	ufs5_dma_copy_to(utrd, utrd_s, UFS5_UTRD_BYTES);

	if (!fast_steady) {
		rc = ufs5_hc_verify_dma_slot_ro_readback(utrd, ucd, cmd->cdb_len,
		    cmd->data_len, (uint32_t)nsegs);
		(void)__atomic_fetch_add(&hc->ro_verify_count, 1u, __ATOMIC_RELAXED);
		ro_verified = true;
		if (rc != 0) {
			(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
			return rc;
		}
	}

	/* Control descriptors ALWAYS receive explicit D-cache clean. */
	uint64_t cc_us = 0u;
	uint64_t t_cc0 = data ? hc_now_us() : 0u;
	hc_cache_clean(hc, utrd, UFS5_UTRD_BYTES);
	hc_cache_clean(hc, ucd, UFS5_UCD_BYTES);
	for (size_t i = 0; i < nsegs; i++) {
		if (segs[i].va != NULL) {
			if (coh_data) {
				(void)__atomic_fetch_add(&hc->coh_data_skip_count, 1u,
				    __ATOMIC_RELAXED);
				if (data) {
					(void)__atomic_fetch_add(&data_gate.coh_data_skip_total, 1u,
					    __ATOMIC_RELAXED);
				}
			} else {
				hc_cache_flush(hc, segs[i].va, segs[i].len);
			}
		}
	}
	if (data) {
		uint64_t t_cc1 = hc_now_us();
		cc_us = (t_cc1 >= t_cc0) ? (t_cc1 - t_cc0) : 0u;
	}

	/* Skip redundant UTRLCNR MMIO read/write in fast steady state (cleared in quiesce). */
	if (!fast_steady && (hc_rd32(hc, UFS5_REG_UTRLCNR) & slot_bit) != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLCNR, slot_bit);
	}

	if (data && !data_descriptors_ok(hc, slot, utrd, ucd, cmd->cdb, cmd->cdb_len, cmd->data_len, segs, nsegs)) {
		(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
		return -EPERM;
	}
	hc_track_slot_active(hc, slot_bit);
	ufs5_barrier();
	if (data && slot < UFS5_HW_QUEUE_DEPTH) {
		uint64_t t_dbr0 = hc_now_us();
		uint64_t t0 = data_gate.slot_t0_us[slot];
		data_gate.slot_stats[slot].pre_us = (t0 != 0u && t_dbr0 >= t0) ? (t_dbr0 - t0) : 0u;
		data_gate.slot_stats[slot].cc_us = cc_us;
	}
	hc_wr32(hc, UFS5_REG_UTRLDBR, slot_bit);

	rc = hc_wait_slot_done(hc, slot, slot_bit, data, rd_lba, rd_blks);
	if (data && slot < UFS5_HW_QUEUE_DEPTH) {
		data_gate.slot_post0_us[slot] = hc_now_us();
	}
	hc_track_slot_done(hc, slot_bit);
	if (rc != 0) {
		uint32_t err_stage = (rc == -ETIMEDOUT) ? 7u : 6u;
		return hc_finish_exec_error_slot(hc, slot, err_stage, rc, utrd, ucd,
		    cmd->cdb_len, cmd->data_len, (uint32_t)nsegs,
		    ro_verified, smmu_checked);
	}

	/* Acknowledge slot completion only outside fast steady state. */
	if (!fast_steady && (hc_rd32(hc, UFS5_REG_UTRLCNR) & slot_bit) != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLCNR, slot_bit);
	}

	if (!fast_steady && hc->smmu != NULL) {
		uint32_t sgfsr = 0, sgfsynr1 = 0, cb_fsr = 0;
		rc = ufs5_smmu_check_faults(hc->smmu, &sgfsr, &sgfsynr1, &cb_fsr);
		(void)__atomic_fetch_add(&hc->smmu_check_count, 1u, __ATOMIC_RELAXED);
		smmu_checked = true;
		if (rc != 0) {
			return hc_finish_exec_error_slot(hc, slot, 8u, rc, utrd, ucd,
			    cmd->cdb_len, cmd->data_len, (uint32_t)nsegs,
			    ro_verified, smmu_checked);
		}
	}

	hc_cache_flush(hc, utrd, UFS5_UTRD_BYTES);
	hc_cache_flush(hc, rsp_dma, UFS5_UCD_RESPONSE_LEN);
	for (size_t i = 0; i < nsegs; i++) {
		if (segs[i].va != NULL) {
			if (coh_data) {
				(void)__atomic_fetch_add(&hc->coh_data_skip_count, 1u,
				    __ATOMIC_RELAXED);
			} else {
				hc_cache_flush(hc, segs[i].va, segs[i].len);
			}
		}
	}

	/* Parse only from normal-RAM copies. */
	ufs5_dma_copy_from(utrd_s, utrd, UFS5_UTRD_BYTES);
	ufs5_dma_copy_from(hc->slots[slot].rsp_stage, rsp_dma, UFS5_UCD_RESPONSE_LEN);

	ocs = ufs5_get_le32(&utrd_s[8]) & 0xffu;
	cmd->ocs = (uint8_t)ocs;
	if (ocs != UFS5_OCS_SUCCESS) {
		return hc_finish_exec_error_slot(hc, slot, 9u, -EIO, utrd, ucd,
		    cmd->cdb_len, cmd->data_len, (uint32_t)nsegs,
		    ro_verified, smmu_checked);
	}
	if ((rsp[0] & 0x3fu) != UFS5_UPIU_RESPONSE || rsp[3] != tag) {
		return hc_finish_exec_error_slot(hc, slot, 9u, -EIO, utrd, ucd,
		    cmd->cdb_len, cmd->data_len, (uint32_t)nsegs,
		    ro_verified, smmu_checked);
	}

	cmd->response_code = rsp[6];
	cmd->scsi_status = rsp[7];
	cmd->residual = ufs5_get_be32(&rsp[12]);

	dseg_len = ufs5_get_be16(&rsp[10]);
	if (dseg_len >= 2u && (32u + dseg_len) <= UFS5_UCD_RESPONSE_LEN) {
		uint16_t slen = ufs5_get_be16(&rsp[32]);
		if (slen > sizeof(cmd->sense)) {
			slen = (uint16_t)sizeof(cmd->sense);
		}
		if ((uint32_t)slen + 2u <= dseg_len) {
			cmd->sense_len = (uint8_t)slen;
			memcpy(cmd->sense, &rsp[34], slen);
		}
	}

	/*
	 * Under JESD220 UFS, CHECK CONDITION (0x02) frequently sets Target Failure
	 * (response_code == 0x01) alongside the sense buffer; inspect SCSI status
	 * BEFORE rejecting non-zero response_code.
	 */
	if (cmd->scsi_status == 0x02u &&
	    (cmd->response_code == 0u || cmd->response_code == 1u)) {
		int cc_rc = (cmd->sense_len >= 3u &&
		    ((cmd->sense[2] & 0x0fu) == 0x06u ||
		     (cmd->opcode == UFS5_SCSI_TEST_UNIT_READY &&
		      (cmd->sense[2] & 0x0fu) == 0x02u))) ? -EAGAIN : -EIO;
		return hc_finish_exec_error_slot(hc, slot, 9u, cc_rc, utrd, ucd,
		    cmd->cdb_len, cmd->data_len, (uint32_t)nsegs,
		    ro_verified, smmu_checked);
	}
	if (cmd->response_code != 0u) {
		return hc_finish_exec_error_slot(hc, slot, 9u, -EIO, utrd, ucd,
		    cmd->cdb_len, cmd->data_len, (uint32_t)nsegs,
		    ro_verified, smmu_checked);
	}
	if (cmd->scsi_status != 0u) {
		return hc_finish_exec_error_slot(hc, slot, 9u, -EIO, utrd, ucd,
		    cmd->cdb_len, cmd->data_len, (uint32_t)nsegs,
		    ro_verified, smmu_checked);
	}
	if ((rsp[1] & (UFS5_UPIU_RSP_OVERFLOW | UFS5_UPIU_RSP_UNDERFLOW)) != 0u &&
	    cmd->opcode != UFS5_SCSI_INQUIRY) {
		if (cmd->residual != 0u) {
			return hc_finish_exec_error_slot(hc, slot, 9u, -EIO, utrd, ucd,
			    cmd->cdb_len, cmd->data_len, (uint32_t)nsegs,
			    ro_verified, smmu_checked);
		}
	}

	hc->slots[slot].last_stage = 0u;
	if (slot == 0u) {
		__atomic_store_n(&hc->last_stage, 0u, __ATOMIC_RELEASE);
	}
	__atomic_store_n(&hc->fast_recheck, false, __ATOMIC_RELEASE);
	(void)__atomic_fetch_add(&hc->ro_commands_ok, 1u, __ATOMIC_RELAXED);
	return 0;
}

int
ufs5_hc_exec_ro_cmd_slot(struct ufs5_hc *hc, uint32_t slot,
    struct ufs5_ro_cmd *cmd, const struct ufs5_dma_seg *segs, size_t nsegs)
{
	return hc_exec_ro_cmd_slot(hc, slot, cmd, segs, nsegs, false);
}

int
ufs5_hc_exec_ro_cmd(struct ufs5_hc *hc, struct ufs5_ro_cmd *cmd,
    const struct ufs5_dma_seg *segs, size_t nsegs)
{
	return ufs5_hc_exec_ro_cmd_slot(hc, UFS5_SLOT_PROOF, cmd, segs, nsegs);
}

int
ufs5_hc_test_unit_ready(struct ufs5_hc *hc, uint8_t lun)
{
	struct ufs5_ro_cmd cmd;

	UFS5_CMD_INIT_STATIC(&cmd, lun, UFS5_SCSI_TEST_UNIT_READY, 0u, 6u, 0u);
	return ufs5_hc_exec_ro_cmd(hc, &cmd, NULL, 0u);
}

static void
trim_ascii_field(char *dst, const uint8_t *src, size_t len)
{
	memcpy(dst, src, len);
	dst[len] = '\0';
	while (len > 0u && (dst[len - 1u] == ' ' || dst[len - 1u] == '\0')) {
		dst[--len] = '\0';
	}
}

int
ufs5_hc_inquiry(struct ufs5_hc *hc, uint8_t lun, uint8_t *out_buf, size_t out_len)
{
	struct ufs5_ro_cmd cmd;
	struct ufs5_dma_seg seg;
	uint8_t *scratch;
	uint32_t xfer_len;
	int rc;

	if (hc == NULL || !hc->switched_in || out_buf == NULL || out_len < 36u) {
		return -EINVAL;
	}
	xfer_len = (out_len > 96u) ? 96u : (uint32_t)(out_len & ~3u);
	if (xfer_len < 36u) {
		xfer_len = 36u;
	}

	scratch = hc->ws_va + UFS5_DMA_WS_SCRATCH_OFF;
	ufs5_dma_zero(scratch, xfer_len);

	UFS5_CMD_INIT_STATIC(&cmd, lun, UFS5_SCSI_INQUIRY, 0u, 6u, xfer_len);
	ufs5_put_be16(&cmd.cdb[3], (uint16_t)xfer_len);

	seg.va = scratch;
	seg.pa = hc->ws_pa + UFS5_DMA_WS_SCRATCH_OFF;
	seg.len = xfer_len;

	rc = ufs5_hc_exec_ro_cmd(hc, &cmd, &seg, 1u);
	if (rc != 0) {
		return rc;
	}

	ufs5_dma_copy_from(out_buf, scratch, xfer_len);
	if (lun == 0u && xfer_len >= 36u) {
		trim_ascii_field(hc->vendor, &out_buf[8], 8u);
		trim_ascii_field(hc->product, &out_buf[16], 16u);
		trim_ascii_field(hc->rev, &out_buf[32], 4u);
	}
	return 0;
}

int
ufs5_hc_read_capacity10(struct ufs5_hc *hc, uint8_t lun, uint64_t *out_blocks,
    uint32_t *out_block_size)
{
	struct ufs5_ro_cmd cmd;
	struct ufs5_dma_seg seg;
	uint8_t *scratch;
	uint8_t cap[8];
	uint32_t last_lba, bsz;
	int rc;

	if (hc == NULL || !hc->switched_in) {
		return -EINVAL;
	}

	scratch = hc->ws_va + UFS5_DMA_WS_SCRATCH_OFF;
	ufs5_dma_zero(scratch, 8u);

	UFS5_CMD_INIT_STATIC(&cmd, lun, UFS5_SCSI_READ_CAPACITY_10, 0u, 10u, 8u);
	seg.va = scratch;
	seg.pa = hc->ws_pa + UFS5_DMA_WS_SCRATCH_OFF;
	seg.len = 8u;

	rc = ufs5_hc_exec_ro_cmd(hc, &cmd, &seg, 1u);
	if (rc != 0) {
		return rc;
	}

	ufs5_dma_copy_from(cap, scratch, sizeof(cap));
	last_lba = ufs5_get_be32(&cap[0]);
	bsz = ufs5_get_be32(&cap[4]);
	if (bsz == 0u) {
		return -EIO;
	}

	if (last_lba == 0xffffffffu) {
		return ufs5_hc_read_capacity16(hc, lun, out_blocks, out_block_size);
	}

	if (lun == 0u) {
		hc->capacity_valid = true;
		hc->block_size = bsz;
		hc->total_blocks = (uint64_t)last_lba + 1u;
	}
	if (out_blocks != NULL) {
		*out_blocks = (uint64_t)last_lba + 1u;
	}
	if (out_block_size != NULL) {
		*out_block_size = bsz;
	}
	return 0;
}

int
ufs5_hc_read_capacity16(struct ufs5_hc *hc, uint8_t lun, uint64_t *out_blocks,
    uint32_t *out_block_size)
{
	struct ufs5_ro_cmd cmd;
	struct ufs5_dma_seg seg;
	uint8_t *scratch;
	uint8_t cap[32];
	uint64_t last_lba, total;
	uint32_t bsz;
	int rc;

	if (hc == NULL || !hc->switched_in) {
		return -EINVAL;
	}

	scratch = hc->ws_va + UFS5_DMA_WS_SCRATCH_OFF;
	ufs5_dma_zero(scratch, 32u);

	UFS5_CMD_INIT_STATIC(&cmd, lun, UFS5_SCSI_SERVICE_ACTION_IN_16,
	    UFS5_SCSI_SA_READ_CAPACITY_16, 16u, 32u);
	ufs5_put_be32(&cmd.cdb[10], 32u);

	seg.va = scratch;
	seg.pa = hc->ws_pa + UFS5_DMA_WS_SCRATCH_OFF;
	seg.len = 32u;

	rc = ufs5_hc_exec_ro_cmd(hc, &cmd, &seg, 1u);
	if (rc != 0) {
		return rc;
	}

	ufs5_dma_copy_from(cap, scratch, sizeof(cap));
	last_lba = ufs5_get_be64(&cap[0]);
	bsz = ufs5_get_be32(&cap[8]);
	if (bsz == 0u || last_lba == UINT64_MAX) {
		return -EIO;
	}
	total = last_lba + 1u;

	if (lun == 0u) {
		hc->capacity_valid = true;
		hc->block_size = bsz;
		hc->total_blocks = total;
	}
	if (out_blocks != NULL) {
		*out_blocks = total;
	}
	if (out_block_size != NULL) {
		*out_block_size = bsz;
	}
	return 0;
}

static int
submit_read_chunk_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t blocks, uint32_t bytes,
    const struct ufs5_dma_seg *segs, size_t nsegs, bool force_read16, bool data)
{
	struct ufs5_ro_cmd cmd;

	if (!force_read16 && lba <= 0xffffffffULL && (lba + blocks - 1u) <= 0xffffffffULL &&
	    blocks <= 0xffffu) {
		UFS5_CMD_INIT_STATIC(&cmd, lun, UFS5_SCSI_READ_10, 0u, 10u, bytes);
		ufs5_put_be32(&cmd.cdb[2], (uint32_t)lba);
		ufs5_put_be16(&cmd.cdb[7], (uint16_t)blocks);
	} else {
		UFS5_CMD_INIT_STATIC(&cmd, lun, UFS5_SCSI_READ_16, 0u, 16u, bytes);
		ufs5_put_be64(&cmd.cdb[2], lba);
		ufs5_put_be32(&cmd.cdb[10], blocks);
	}

	return hc_exec_ro_cmd_slot(hc, slot, &cmd, segs, nsegs, data);
}

static int
hc_check_write_window(const struct ufs5_hc *hc, uint8_t lun, uint64_t abs_lba,
    uint32_t blocks, bool data)
{
	if (data) return data_permit(hc, lun, abs_lba, blocks) ? 0 : -EROFS;
	return ufs5_hklog_armed(hc, lun) &&
	    ufs5_hklog_contains_range(hc->write_first_lba, hc->write_end_lba, abs_lba, blocks)
	    ? 0 : -EROFS;
}

int
ufs5_hc_set_write_window(struct ufs5_hc *hc, uint8_t lun,
    uint64_t abs_first_lba, uint64_t abs_end_lba)
{
	if (!hc) return -EINVAL;
	if (ufs5_hc_data_revoke(hc) != 0) return -EBUSY;
	/* Configure during setup only. A rejected configuration cannot leave
	 * a previously authorized range active. Window must stay inside [15 GiB, 32 GiB). */
	hc->write_window_enabled = false;
	if (!ufs5_hklog_geometry(hc, lun, abs_first_lba, abs_end_lba)) return -EINVAL;
	hc->write_window_lun = 0u;
	hc->write_first_lba = abs_first_lba;
	hc->write_end_lba = abs_end_lba;
	hc->write_window_enabled = true;
	return 0;
}

static int
hc_verify_dma_slot_rw_readback(const struct ufs5_hc *hc,
    const volatile uint8_t *utrd_v, const volatile uint8_t *ucd_v,
    uint8_t expected_len_cdb, uint32_t expected_data_len,
    uint32_t expected_nsegs, bool is_write, bool data)
{
	uint8_t utrd[UFS5_UTRD_BYTES];
	uint8_t upiu[32];
	uint32_t dw0, dw2, dw6, dw7;
	uint32_t expected_dd;

	for (size_t i = 0; i < sizeof(utrd); i++) {
		utrd[i] = utrd_v[i];
	}
	for (size_t i = 0; i < sizeof(upiu); i++) {
		upiu[i] = ucd_v[i];
	}

	dw0 = ufs5_get_le32(&utrd[0]);
	dw2 = ufs5_get_le32(&utrd[8]);
	dw6 = ufs5_get_le32(&utrd[24]);
	dw7 = ufs5_get_le32(&utrd[28]);

	expected_dd = is_write ? UFS5_UTRD_DD_OUT : UFS5_UTRD_DD_NONE;
	if ((dw0 & UFS5_UTRD_CT_MASK) != UFS5_UTRD_CT_UFS ||
	    (dw0 & UFS5_UTRD_DD_MASK) != expected_dd ||
	    (dw0 & UFS5_UTRD_RESERVED_MASK) != 0u) {
		return -EPERM;
	}
	if ((dw2 & 0xffu) != UFS5_OCS_INVALID) {
		return -EIO;
	}
	if ((dw6 & 0xffffu) != (UFS5_UCD_RESPONSE_LEN / 4u) ||
	    ((dw6 >> 16) & 0xffffu) != (UFS5_UCD_RESPONSE_OFF / 4u) ||
	    (dw7 & 0xffffu) != expected_nsegs ||
	    ((dw7 >> 16) & 0xffffu) != (UFS5_UCD_PRDT_OFF / 4u)) {
		return -EINVAL;
	}
	if (upiu[0] != UFS5_UPIU_COMMAND || upiu[2] != 0u ||
	    upiu[4] != UFS5_SCSI_CMD_SET ||
	    ufs5_get_be32(&upiu[12]) != expected_data_len) {
		return -EPERM;
	}
	if (is_write) {
		uint8_t op = upiu[16];
		uint64_t lba;
		uint32_t blocks;

		if (upiu[1] != UFS5_UPIU_FLAG_WRITE || expected_data_len == 0u) {
			return -EPERM;
		}
		if (op == UFS5_SCSI_WRITE_10 && expected_len_cdb == 10u) {
			lba = (uint64_t)ufs5_get_be32(&upiu[18]);
			blocks = (uint32_t)ufs5_get_be16(&upiu[23]);
		} else if (op == UFS5_SCSI_WRITE_16 && expected_len_cdb == 16u) {
			lba = ufs5_get_be64(&upiu[18]);
			blocks = ufs5_get_be32(&upiu[26]);
		} else {
			return -EPERM;
		}
		if ((uint64_t)blocks * UFS5_BLOCK_BYTES != expected_data_len ||
		    hc_check_write_window(hc, upiu[2], lba, blocks, data) != 0) {
			return -EROFS;
		}
	} else {
		if (upiu[1] != 0u || expected_data_len != 0u ||
		    expected_len_cdb != 10u || upiu[16] != UFS5_SCSI_SYNC_CACHE_10 ||
		    !data_sync_valid(hc, upiu[2], &upiu[16], data)) {
			return -EROFS;
		}
	}
	return 0;
}

static int
hc_exec_rw_cmd_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    const uint8_t *cdb, uint8_t cdb_len, uint32_t data_len, bool is_write,
    uint64_t abs_lba, uint32_t lba_blocks, const struct ufs5_dma_seg *segs,
    size_t nsegs, bool data)
{
	uint8_t *utrd;
	uint8_t *ucd;
	uint8_t *rsp_dma;
	uint8_t *utrd_s;
	uint8_t *ucd_s;
	const uint8_t *rsp;
	size_t ucd_off;
	uint64_t ucd_pa;
	uint64_t seg_total = 0u;
	uint32_t slot_bit;
	uint8_t tag;
	uint32_t dw0;
	uint32_t ocs;
	uint16_t dseg_len;
	int rc;
	bool fast_steady;
	bool smmu_checked = false;
	bool coh_data;

	if (hc == NULL || cdb == NULL) {
		return -EINVAL;
	}

	/* Hardware write-window fence BEFORE touching any controller state or DMA. */
	if (!ufs5_hklog_armed(hc, lun)) {
		(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
		(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
		return -EROFS;
	}
	if (is_write) {
		uint64_t cdb_lba;
		uint32_t cdb_blocks;

		if (cdb[0] == UFS5_SCSI_WRITE_10 && cdb_len == 10u) {
			if ((cdb[1] & 0xe0u) != 0u || cdb[6] != 0u || cdb[9] != 0u) {
				(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
				(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
				return -EPERM;
			}
			cdb_lba = (uint64_t)ufs5_get_be32(&cdb[2]);
			cdb_blocks = (uint32_t)ufs5_get_be16(&cdb[7]);
		} else if (cdb[0] == UFS5_SCSI_WRITE_16 && cdb_len == 16u) {
			if ((cdb[1] & 0xe0u) != 0u || cdb[14] != 0u || cdb[15] != 0u) {
				(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
				(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
				return -EPERM;
			}
			cdb_lba = ufs5_get_be64(&cdb[2]);
			cdb_blocks = ufs5_get_be32(&cdb[10]);
		} else {
			(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
			(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
			return -EPERM;
		}
		if (cdb_lba != abs_lba || cdb_blocks != lba_blocks ||
		    data_len == 0u || data_len > UFS5_MAX_XFER_BYTES ||
		    cdb_blocks == 0u || (uint64_t)cdb_blocks * UFS5_BLOCK_BYTES != data_len ||
		    hc_check_write_window(hc, lun, cdb_lba, cdb_blocks, data) != 0) {
			(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
			(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
			return -EROFS;
		}
	} else {
		if (cdb[0] != UFS5_SCSI_SYNC_CACHE_10 || cdb_len != 10u ||
		    data_len != 0u || nsegs != 0u || !data_sync_valid(hc, lun, cdb, data) ||
		    (data && (ufs5_get_be32(&cdb[2]) != abs_lba || ufs5_get_be16(&cdb[7]) != lba_blocks))) {
			(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
			(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
			return -EPERM;
		}
	}

	if (!hc->switched_in || hc->quiesced || hc->ws_va == NULL) {
		return -ENXIO;
	}
	if (slot >= hc->max_slots || slot >= UFS5_HW_QUEUE_DEPTH) {
		return -EINVAL;
	}
	ucd_off = ufs5_hc_slot_ucd_off(slot);
	if (ucd_off + UFS5_UCD_BYTES > hc->ws_size) {
		return -EINVAL;
	}

	slot_bit = 1u << slot;
	fast_steady = !data && hc->fast_mode && !__atomic_load_n(&hc->fast_recheck, __ATOMIC_ACQUIRE) &&
	    (__atomic_load_n(&hc->ro_commands_ok, __ATOMIC_RELAXED) >= UFS5_FAST_WARMUP_CMDS) &&
	    is_write;
	coh_data = (!data || __atomic_load_n(&data_gate.coh_optin, __ATOMIC_ACQUIRE) != 0u) &&
	    __atomic_load_n(&hc->dma_coherent, __ATOMIC_ACQUIRE) && !hc->dma_nc;

	if (data_len == 0u) {
		if (nsegs != 0u) {
			return -EINVAL;
		}
	} else {
		if (segs == NULL || nsegs == 0u || nsegs > UFS5_PRDT_MAX_ENTRIES) {
			return -EINVAL;
		}
		for (size_t i = 0; i < nsegs; i++) {
			if (segs[i].len == 0u || segs[i].len > UFS5_PRD_MAX_BYTES ||
			    (segs[i].len & 3u) != 0u) {
				return -EINVAL;
			}
			if (!ufs5_dma_addr_valid(segs[i].pa, segs[i].len, 4u)) {
				return -EINVAL;
			}
			seg_total += segs[i].len;
		}
		if (seg_total != data_len) {
			return -EINVAL;
		}
	}

	if ((hc_rd32(hc, UFS5_REG_UTRLDBR) & slot_bit) != 0u) {
		return -EBUSY;
	}
	if ((hc_rd32(hc, UFS5_REG_UTRLRSR) & 1u) == 0u) {
		return -ENXIO;
	}

	hc->slots[slot].last_stage = 0u;
	utrd = hc->ws_va + UFS5_DMA_WS_UTRL_OFF + slot * UFS5_UTRD_BYTES;
	ucd = hc->ws_va + ucd_off;
	rsp_dma = ucd + UFS5_UCD_RESPONSE_OFF;
	utrd_s = hc->slots[slot].utrd_stage;
	ucd_s = hc->slots[slot].ucd_stage;
	rsp = hc->slots[slot].rsp_stage;
	ucd_pa = hc_slot_ucd_pa(hc, slot);
	if (!ufs5_dma_addr_valid(ucd_pa, UFS5_UCD_BYTES, 128u)) {
		return -EINVAL;
	}

	memset(utrd_s, 0, UFS5_UTRD_BYTES);
	memset(ucd_s, 0, UFS5_UCD_BYTES);
	memset(hc->slots[slot].rsp_stage, 0, sizeof(hc->slots[slot].rsp_stage));

	dw0 = UFS5_UTRD_CT_UFS |
	    (is_write ? UFS5_UTRD_DD_OUT : UFS5_UTRD_DD_NONE) |
	    UFS5_UTRD_INT;
	ufs5_put_le32(&utrd_s[0], dw0);
	ufs5_put_le32(&utrd_s[8], UFS5_OCS_INVALID);
	ufs5_put_le32(&utrd_s[16], (uint32_t)(ucd_pa & 0xffffffffu));
	ufs5_put_le32(&utrd_s[20], (uint32_t)(ucd_pa >> 32));
	ufs5_put_le32(&utrd_s[24],
	    ((UFS5_UCD_RESPONSE_OFF / 4u) << 16) | (UFS5_UCD_RESPONSE_LEN / 4u));
	ufs5_put_le32(&utrd_s[28],
	    ((UFS5_UCD_PRDT_OFF / 4u) << 16) | (uint32_t)nsegs);

	tag = (uint8_t)slot;
	if (slot == 0u) {
		hc->next_tag = tag;
	}

	ucd_s[0] = UFS5_UPIU_COMMAND;
	ucd_s[1] = is_write ? UFS5_UPIU_FLAG_WRITE : 0u;
	ucd_s[2] = lun;
	ucd_s[3] = tag;
	ucd_s[4] = UFS5_SCSI_CMD_SET;
	ufs5_put_be32(&ucd_s[12], data_len);
	memcpy(&ucd_s[16], cdb, cdb_len);

	for (size_t i = 0; i < nsegs; i++) {
		uint8_t *prd = ucd_s + UFS5_UCD_PRDT_OFF + i * UFS5_PRD_BYTES;
		ufs5_put_le32(&prd[0], (uint32_t)(segs[i].pa & 0xffffffffu));
		ufs5_put_le32(&prd[4], (uint32_t)(segs[i].pa >> 32));
		ufs5_put_le32(&prd[8], 0u);
		ufs5_put_le32(&prd[12], segs[i].len - 1u);
	}

	ufs5_dma_copy_to(ucd, ucd_s, UFS5_UCD_BYTES);
	ufs5_dma_copy_to(utrd, utrd_s, UFS5_UTRD_BYTES);

	/* Re-verify DMA slot geometry & LBA write fence directly from DMA readback. */
	rc = hc_verify_dma_slot_rw_readback(hc, utrd, ucd, cdb_len, data_len,
	    (uint32_t)nsegs, is_write, data);
	if (rc != 0) {
		(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
		(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
		return rc;
	}

	/* Control descriptors ALWAYS receive explicit D-cache clean. */
	uint64_t cc_us = 0u;
	uint64_t t_cc0 = data ? hc_now_us() : 0u;
	hc_cache_clean(hc, utrd, UFS5_UTRD_BYTES);
	hc_cache_clean(hc, ucd, UFS5_UCD_BYTES);
	if (is_write) {
		for (size_t i = 0; i < nsegs; i++) {
			if (segs[i].va != NULL) {
				if (coh_data) {
					(void)__atomic_fetch_add(&hc->coh_data_skip_count, 1u,
					    __ATOMIC_RELAXED);
					if (data) {
						(void)__atomic_fetch_add(&data_gate.coh_data_skip_total, 1u,
						    __ATOMIC_RELAXED);
					}
				} else {
					hc_cache_clean(hc, segs[i].va, segs[i].len);
				}
			}
		}
	}
	if (data) {
		uint64_t t_cc1 = hc_now_us();
		cc_us = (t_cc1 >= t_cc0) ? (t_cc1 - t_cc0) : 0u;
	}

	if (!fast_steady && (hc_rd32(hc, UFS5_REG_UTRLCNR) & slot_bit) != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLCNR, slot_bit);
	}

	if (data && !data_descriptors_ok(hc, slot, utrd, ucd, cdb, cdb_len, data_len, segs, nsegs)) {
		(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
		return -EPERM;
	}
	hc_track_slot_active(hc, slot_bit);
	ufs5_barrier();
	if (data && slot < UFS5_HW_QUEUE_DEPTH) {
		uint64_t t_dbr0 = hc_now_us();
		uint64_t t0 = data_gate.slot_t0_us[slot];
		data_gate.slot_stats[slot].pre_us = (t0 != 0u && t_dbr0 >= t0) ? (t_dbr0 - t0) : 0u;
		data_gate.slot_stats[slot].cc_us = cc_us;
	}
	hc_wr32(hc, UFS5_REG_UTRLDBR, slot_bit);

	rc = hc_wait_slot_done(hc, slot, slot_bit, data, abs_lba, lba_blocks);
	if (data && slot < UFS5_HW_QUEUE_DEPTH) {
		data_gate.slot_post0_us[slot] = hc_now_us();
	}
	hc_track_slot_done(hc, slot_bit);
	if (rc != 0) {
		uint32_t err_stage = (rc == -ETIMEDOUT) ? 7u : 6u;
		return hc_finish_exec_error_slot(hc, slot, err_stage, rc, utrd, ucd,
		    cdb_len, data_len, (uint32_t)nsegs, true, smmu_checked);
	}

	if (!fast_steady && (hc_rd32(hc, UFS5_REG_UTRLCNR) & slot_bit) != 0u) {
		hc_wr32(hc, UFS5_REG_UTRLCNR, slot_bit);
	}

	if (!fast_steady && hc->smmu != NULL) {
		uint32_t sgfsr = 0, sgfsynr1 = 0, cb_fsr = 0;
		rc = ufs5_smmu_check_faults(hc->smmu, &sgfsr, &sgfsynr1, &cb_fsr);
		(void)__atomic_fetch_add(&hc->smmu_check_count, 1u, __ATOMIC_RELAXED);
		smmu_checked = true;
		if (rc != 0) {
			return hc_finish_exec_error_slot(hc, slot, 8u, rc, utrd, ucd,
			    cdb_len, data_len, (uint32_t)nsegs, true, smmu_checked);
		}
	}

	hc_cache_flush(hc, utrd, UFS5_UTRD_BYTES);
	hc_cache_flush(hc, rsp_dma, UFS5_UCD_RESPONSE_LEN);

	ufs5_dma_copy_from(utrd_s, utrd, UFS5_UTRD_BYTES);
	ufs5_dma_copy_from(hc->slots[slot].rsp_stage, rsp_dma, UFS5_UCD_RESPONSE_LEN);

	ocs = ufs5_get_le32(&utrd_s[8]) & 0xffu;
	if (ocs != UFS5_OCS_SUCCESS ||
	    (rsp[0] & 0x3fu) != UFS5_UPIU_RESPONSE || rsp[3] != tag) {
		return hc_finish_exec_error_slot(hc, slot, 9u, -EIO, utrd, ucd,
		    cdb_len, data_len, (uint32_t)nsegs, true, smmu_checked);
	}

	dseg_len = ufs5_get_be16(&rsp[10]);
	if (rsp[6] != 0u || rsp[7] != 0u) {
		(void)dseg_len;
		return hc_finish_exec_error_slot(hc, slot, 9u, -EIO, utrd, ucd,
		    cdb_len, data_len, (uint32_t)nsegs, true, smmu_checked);
	}
	if ((rsp[1] & (UFS5_UPIU_RSP_OVERFLOW | UFS5_UPIU_RSP_UNDERFLOW)) != 0u &&
	    ufs5_get_be32(&rsp[12]) != 0u) {
		return hc_finish_exec_error_slot(hc, slot, 9u, -EIO, utrd, ucd,
		    cdb_len, data_len, (uint32_t)nsegs, true, smmu_checked);
	}

	hc->slots[slot].last_stage = 0u;
	__atomic_store_n(&hc->fast_recheck, false, __ATOMIC_RELEASE);
	(void)__atomic_fetch_add(&hc->rw_commands_ok, 1u, __ATOMIC_RELAXED);
	return 0;
}

static int
submit_write_chunk_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t blocks, uint32_t bytes,
    const struct ufs5_dma_seg *segs, size_t nsegs, bool force_write16, bool data)
{
	uint8_t cdb[16];
	uint8_t cdb_len;

	memset(cdb, 0, sizeof(cdb));
	if (!force_write16 && lba <= 0xffffffffULL && (lba + blocks - 1u) <= 0xffffffffULL &&
	    blocks <= 0xffffu) {
		cdb_len = 10u;
		cdb[0] = UFS5_SCSI_WRITE_10;
		ufs5_put_be32(&cdb[2], (uint32_t)lba);
		ufs5_put_be16(&cdb[7], (uint16_t)blocks);
	} else {
		cdb_len = 16u;
		cdb[0] = UFS5_SCSI_WRITE_16;
		ufs5_put_be64(&cdb[2], lba);
		ufs5_put_be32(&cdb[10], blocks);
	}

	return hc_exec_rw_cmd_slot(hc, slot, lun, cdb, cdb_len, bytes, true, lba,
	    blocks, segs, nsegs, data);
}

static int
hc_xfer_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t block_count, const struct ufs5_dma_seg *segs,
    size_t nsegs, bool force_16, bool is_write)
{
	uint32_t blk_sz;
	uint64_t expected_bytes;
	uint64_t total_seg_bytes = 0u;
	size_t idx = 0u;
	uint32_t seg_off = 0u;
	uint64_t cur_lba = lba;
	uint32_t rem_blocks = block_count;

	if (is_write && hc_check_write_window(hc, lun, lba, block_count, false) != 0) {
		if (hc != NULL) {
			(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
			(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
		}
		return -EROFS;
	}
	if (hc == NULL || segs == NULL || nsegs == 0u || block_count == 0u) {
		return -EINVAL;
	}
	if (slot >= hc->max_slots || slot >= UFS5_HW_QUEUE_DEPTH) {
		return -EINVAL;
	}
	blk_sz = hc->capacity_valid ? hc->block_size : UFS5_BLOCK_BYTES;
	if (blk_sz == 0u || (blk_sz & 3u) != 0u) {
		return -EINVAL;
	}
	if (hc->capacity_valid && lun == 0u) {
		if (lba >= hc->total_blocks || block_count > hc->total_blocks - lba) {
			return -EINVAL;
		}
	}
	if ((uint64_t)block_count > UINT64_MAX / blk_sz) {
		return -EINVAL;
	}
	expected_bytes = (uint64_t)block_count * blk_sz;

	for (size_t i = 0; i < nsegs; i++) {
		if (segs[i].len == 0u || (segs[i].len & 3u) != 0u) {
			return -EINVAL;
		}
		if (!ufs5_dma_addr_valid(segs[i].pa, segs[i].len, 4u)) {
			return -EINVAL;
		}
		if (segs[i].len > UINT64_MAX - total_seg_bytes) {
			return -EINVAL;
		}
		total_seg_bytes += segs[i].len;
	}
	if (total_seg_bytes != expected_bytes) {
		return -EINVAL;
	}

	while (rem_blocks > 0u) {
		struct ufs5_dma_seg *chunk_segs = hc->slots[slot].chunk_segs_stage;
		size_t chunk_nsegs = 0u;
		uint32_t chunk_bytes = 0u;
		uint32_t max_chunk_bytes = UFS5_MAX_XFER_BYTES;
		uint32_t tail_rem;

		if (!force_16 && cur_lba <= 0xffffffffULL && max_chunk_bytes / blk_sz > 0xffffu) {
			max_chunk_bytes = 0xffffu * blk_sz;
		}

		while (idx < nsegs && chunk_nsegs < UFS5_PRDT_MAX_ENTRIES &&
		    chunk_bytes < max_chunk_bytes) {
			uint32_t avail = segs[idx].len - seg_off;
			uint32_t room = max_chunk_bytes - chunk_bytes;
			uint32_t take = avail;

			if (take > UFS5_PRD_MAX_BYTES) {
				take = UFS5_PRD_MAX_BYTES;
			}
			if (take > room) {
				take = room;
			}

			chunk_segs[chunk_nsegs].va = (segs[idx].va != NULL) ?
			    ((uint8_t *)segs[idx].va + seg_off) : NULL;
			chunk_segs[chunk_nsegs].pa = segs[idx].pa + seg_off;
			chunk_segs[chunk_nsegs].len = take;
			chunk_nsegs++;
			chunk_bytes += take;
			seg_off += take;

			if (seg_off == segs[idx].len) {
				idx++;
				seg_off = 0u;
			}
		}

		/* Ensure each SCSI READ/WRITE chunk spans an exact whole number of blocks. */
		tail_rem = chunk_bytes % blk_sz;
		if (tail_rem != 0u) {
			uint32_t trim = tail_rem;
			while (trim > 0u && chunk_nsegs > 0u) {
				struct ufs5_dma_seg *last = &chunk_segs[chunk_nsegs - 1u];
				if (last->len > trim) {
					last->len -= trim;
					if (seg_off == 0u) {
						idx--;
						seg_off = segs[idx].len - trim;
					} else {
						seg_off -= trim;
					}
					chunk_bytes -= trim;
					trim = 0u;
				} else {
					uint32_t back = last->len;
					trim -= back;
					chunk_bytes -= back;
					if (seg_off == 0u) {
						idx--;
						seg_off = segs[idx].len - back;
					} else {
						seg_off -= back;
					}
					chunk_nsegs--;
				}
			}
			if (chunk_bytes == 0u || chunk_nsegs == 0u) {
				return -EINVAL;
			}
		}

		uint32_t chunk_blocks = chunk_bytes / blk_sz;
		int rc = is_write
		    ? submit_write_chunk_slot(hc, slot, lun, cur_lba, chunk_blocks,
		        chunk_bytes, chunk_segs, chunk_nsegs, force_16, false)
		    : submit_read_chunk_slot(hc, slot, lun, cur_lba, chunk_blocks,
		        chunk_bytes, chunk_segs, chunk_nsegs, force_16, false);
		if (rc != 0) {
			return rc;
		}
		cur_lba += chunk_blocks;
		rem_blocks -= chunk_blocks;
	}

	return 0;
}

int
ufs5_hc_read_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t block_count, const struct ufs5_dma_seg *segs,
    size_t nsegs, bool force_read16)
{
	return hc_xfer_blocks_sg_slot(hc, slot, lun, lba, block_count, segs, nsegs,
	    force_read16, false);
}

int
ufs5_hc_read_blocks_sg(struct ufs5_hc *hc, uint8_t lun, uint64_t lba,
    uint32_t block_count, const struct ufs5_dma_seg *segs, size_t nsegs,
    bool force_read16)
{
	return ufs5_hc_read_blocks_sg_slot(hc, UFS5_SLOT_PROOF, lun, lba,
	    block_count, segs, nsegs, force_read16);
}

int
ufs5_hc_read_blocks_contig(struct ufs5_hc *hc, uint8_t lun, uint64_t lba,
    uint32_t block_count, void *buf_va, uint64_t buf_pa, bool force_read16)
{
	struct ufs5_dma_seg seg;
	uint32_t blk_sz;
	uint64_t bytes;

	if (hc == NULL || block_count == 0u) {
		return -EINVAL;
	}
	blk_sz = hc->capacity_valid ? hc->block_size : UFS5_BLOCK_BYTES;
	if ((uint64_t)block_count > UINT32_MAX / blk_sz) {
		return -EINVAL;
	}
	bytes = (uint64_t)block_count * blk_sz;
	seg.va = buf_va;
	seg.pa = buf_pa;
	seg.len = (uint32_t)bytes;
	return ufs5_hc_read_blocks_sg(hc, lun, lba, block_count, &seg, 1u, force_read16);
}

int
ufs5_hc_write_blocks_sg_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun,
    uint64_t lba, uint32_t block_count, const struct ufs5_dma_seg *segs,
    size_t nsegs, bool force_write16)
{
	return hc_xfer_blocks_sg_slot(hc, slot, lun, lba, block_count, segs, nsegs,
	    force_write16, true);
}

int
ufs5_hc_write_blocks_sg(struct ufs5_hc *hc, uint8_t lun, uint64_t lba,
    uint32_t block_count, const struct ufs5_dma_seg *segs, size_t nsegs,
    bool force_write16)
{
	return ufs5_hc_write_blocks_sg_slot(hc, UFS5_SLOT_PROOF, lun, lba,
	    block_count, segs, nsegs, force_write16);
}

int
ufs5_hc_write_blocks_contig(struct ufs5_hc *hc, uint8_t lun, uint64_t lba,
    uint32_t block_count, const void *buf_va, uint64_t buf_pa, bool force_write16)
{
	struct ufs5_dma_seg seg;
	uint32_t blk_sz;
	uint64_t bytes;

	if (hc == NULL || block_count == 0u) {
		return -EINVAL;
	}
	if (hc_check_write_window(hc, lun, lba, block_count, false) != 0) {
		(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
		(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
		return -EROFS;
	}
	blk_sz = hc->capacity_valid ? hc->block_size : UFS5_BLOCK_BYTES;
	if ((uint64_t)block_count > UINT32_MAX / blk_sz) {
		return -EINVAL;
	}
	bytes = (uint64_t)block_count * blk_sz;
	seg.va = (void *)(uintptr_t)buf_va;
	seg.pa = buf_pa;
	seg.len = (uint32_t)bytes;
	return ufs5_hc_write_blocks_sg(hc, lun, lba, block_count, &seg, 1u, force_write16);
}

int
ufs5_hc_sync_cache10_slot(struct ufs5_hc *hc, uint32_t slot, uint8_t lun)
{
	uint8_t cdb[10];

	if (hc == NULL) {
		return -EINVAL;
	}
	if (!ufs5_hklog_armed(hc, lun)) {
		(void)__atomic_fetch_add(&hc->refused_commands, 1u, __ATOMIC_RELAXED);
		(void)__atomic_fetch_add(&hc->rw_refused_commands, 1u, __ATOMIC_RELAXED);
		return -EROFS;
	}
	memset(cdb, 0, sizeof(cdb));
	cdb[0] = UFS5_SCSI_SYNC_CACHE_10;
	return hc_exec_rw_cmd_slot(hc, slot, lun, cdb, 10u, 0u, false, 0u, 0u,
	    NULL, 0u, false);
}

int
ufs5_hc_sync_cache10(struct ufs5_hc *hc, uint8_t lun)
{
	return ufs5_hc_sync_cache10_slot(hc, UFS5_SLOT_PROOF, lun);
}

static int
hc_uic_cmd(struct ufs5_hc *hc, uint32_t cmd_op, uint32_t arg1, uint32_t arg3,
    bool wait_upms, uint32_t *out_arg3)
{
	uint32_t v = 0u;
	uint32_t arg2;
	uint32_t clr_is = UFS5_IS_UCCS | (wait_upms ? UFS5_IS_UPMS : 0u);
	int rc;

	if (hc == NULL || hc->mmio_base == 0u) {
		return -EINVAL;
	}
	rc = wait_reg_mask(hc, UFS5_REG_HCS, UFS5_HCS_UCRDY, UFS5_HCS_UCRDY,
	    50000u, &v);
	if (rc != 0) {
		return rc;
	}
	hc_wr32(hc, UFS5_REG_IS, clr_is);
	hc_wr32(hc, UFS5_REG_UICCMDARG1, arg1);
	hc_wr32(hc, UFS5_REG_UICCMDARG2, 0u);
	hc_wr32(hc, UFS5_REG_UICCMDARG3, arg3);
	hc_wr32(hc, UFS5_REG_UICCMD, cmd_op);

	rc = wait_reg_mask(hc, UFS5_REG_IS, UFS5_IS_UCCS, UFS5_IS_UCCS,
	    500000u, &v);
	arg2 = hc_rd32(hc, UFS5_REG_UICCMDARG2) & 0xffu;
	if (rc != 0) {
		return -ETIMEDOUT;
	}
	hc_wr32(hc, UFS5_REG_IS, UFS5_IS_UCCS);
	if (arg2 != 0u) {
		return -EIO;
	}
	if (out_arg3 != NULL) {
		*out_arg3 = hc_rd32(hc, UFS5_REG_UICCMDARG3);
	}
	if (wait_upms) {
		uint32_t hcs_now;

		rc = wait_reg_mask(hc, UFS5_REG_IS, UFS5_IS_UPMS, UFS5_IS_UPMS,
		    500000u, &v);
		hcs_now = hc_rd32(hc, UFS5_REG_HCS);
		if (rc == 0) {
			hc_wr32(hc, UFS5_REG_IS, UFS5_IS_UPMS);
		}
		if (rc != 0) {
			return -ETIMEDOUT;
		}
		if (((hcs_now & UFS5_HCS_UPMCRS_MASK) >> UFS5_HCS_UPMCRS_SHIFT) !=
		    UFS5_UPMCRS_PWR_LOCAL) {
			return -EIO;
		}
	}
	return 0;
}

int
ufs5_hc_dme_get(struct ufs5_hc *hc, uint16_t mib_attr, uint16_t gen_sel,
    uint32_t *out_val)
{
	if (out_val == NULL) {
		return -EINVAL;
	}
	return hc_uic_cmd(hc, UFS5_UIC_DME_GET,
	    ((uint32_t)mib_attr << 16) | (uint32_t)gen_sel, 0u, false, out_val);
}

int
ufs5_hc_dme_peer_get(struct ufs5_hc *hc, uint16_t mib_attr, uint16_t gen_sel,
    uint32_t *out_val)
{
	if (out_val == NULL) {
		return -EINVAL;
	}
	return hc_uic_cmd(hc, UFS5_UIC_DME_PEER_GET,
	    ((uint32_t)mib_attr << 16) | (uint32_t)gen_sel, 0u, false, out_val);
}

int
ufs5_hc_dme_set(struct ufs5_hc *hc, uint16_t mib_attr, uint16_t gen_sel,
    uint32_t val)
{
	bool wait_upms = (mib_attr == UFS5_PA_PWR_MODE);
	return hc_uic_cmd(hc, UFS5_UIC_DME_SET,
	    ((uint32_t)mib_attr << 16) | (uint32_t)gen_sel, val, wait_upms, NULL);
}

int
ufs5_hc_link_probe(struct ufs5_hc *hc, struct ufs5_link_info *out)
{
	struct ufs5_link_info li;
	uint32_t err_mask = 0u;

	if (hc == NULL || hc->mmio_base == 0u || out == NULL) {
		return -EINVAL;
	}
	memset(&li, 0, sizeof(li));

	if (ufs5_hc_dme_get(hc, UFS5_PA_TX_GEAR, 0u, &li.tx_gear) != 0) {
		err_mask |= (1u << 0);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_RX_GEAR, 0u, &li.rx_gear) != 0) {
		err_mask |= (1u << 1);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_HS_SERIES, 0u, &li.hs_series) != 0) {
		err_mask |= (1u << 2);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_ACTIVE_TX_DATA_LANES, 0u, &li.active_tx_lanes) != 0) {
		err_mask |= (1u << 3);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_ACTIVE_RX_DATA_LANES, 0u, &li.active_rx_lanes) != 0) {
		err_mask |= (1u << 4);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_MAX_RX_HS_GEAR, 0u, &li.local_max_hs_gear) != 0) {
		err_mask |= (1u << 5);
	}
	if (ufs5_hc_dme_peer_get(hc, UFS5_PA_MAX_RX_HS_GEAR, 0u, &li.peer_max_hs_gear) != 0) {
		err_mask |= (1u << 6);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_CONNECTED_TX_DATA_LANES, 0u, &li.conn_tx_lanes) != 0) {
		err_mask |= (1u << 7);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_CONNECTED_RX_DATA_LANES, 0u, &li.conn_rx_lanes) != 0) {
		err_mask |= (1u << 8);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_PWR_MODE, 0u, &li.pwr_mode) != 0) {
		err_mask |= (1u << 9);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_TX_TERMINATION, 0u, &li.tx_term) != 0) {
		err_mask |= (1u << 10);
	}
	if (ufs5_hc_dme_get(hc, UFS5_PA_RX_TERMINATION, 0u, &li.rx_term) != 0) {
		err_mask |= (1u << 11);
	}
	li.hclkdiv = hc_rd32(hc, UFS5_REG_HCLKDIV);
	li.sys1clk_1us = hc_rd32(hc, UFS5_REG_SYS1CLK_1US);
	li.err_mask = err_mask;

	hc->link_info = li;
	*out = li;
	return (err_mask == 0u) ? 0 : -EIO;
}

int
ufs5_hc_gear_upgrade_max(struct ufs5_hc *hc,
    const struct ufs5_link_info *before, struct ufs5_link_info *after,
    struct ufs5_gear_result *res)
{
	struct ufs5_link_info cur;
	struct ufs5_gear_result gr;
	uint32_t max_gear, tx_lanes, rx_lanes;
	struct {
		uint16_t attr;
		uint32_t val;
		uint32_t orig;
	} steps[8];
	int rc = 0;

	if (hc == NULL || res == NULL) {
		return -EINVAL;
	}
	memset(&gr, 0, sizeof(gr));
	if (before != NULL) {
		cur = *before;
	} else {
		(void)ufs5_hc_link_probe(hc, &cur);
	}

	max_gear = (cur.local_max_hs_gear < cur.peer_max_hs_gear) ?
	    cur.local_max_hs_gear : cur.peer_max_hs_gear;
	if (max_gear > UFS5_PA_MAX_SAFE_HS_GEAR) {
		max_gear = UFS5_PA_MAX_SAFE_HS_GEAR;
	}
	tx_lanes = (cur.conn_tx_lanes > 0u) ? cur.conn_tx_lanes : cur.active_tx_lanes;
	rx_lanes = (cur.conn_rx_lanes > 0u) ? cur.conn_rx_lanes : cur.active_rx_lanes;
	if (tx_lanes > UFS5_PA_MAX_SAFE_LANES) {
		tx_lanes = UFS5_PA_MAX_SAFE_LANES;
	}
	if (rx_lanes > UFS5_PA_MAX_SAFE_LANES) {
		rx_lanes = UFS5_PA_MAX_SAFE_LANES;
	}

	gr.target_gear = max_gear;
	gr.target_series = UFS5_PA_HS_SERIES_B;
	gr.target_tx_lanes = tx_lanes;
	gr.target_rx_lanes = rx_lanes;

	if (max_gear == 0u || tx_lanes == 0u || rx_lanes == 0u) {
		gr.rc = -ENOTSUP;
		hc->gear_res = gr;
		*res = gr;
		if (after != NULL) {
			*after = cur;
		}
		return gr.rc;
	}

	if (cur.tx_gear >= max_gear && cur.rx_gear >= max_gear &&
	    cur.active_tx_lanes >= tx_lanes && cur.active_rx_lanes >= rx_lanes &&
	    cur.hs_series == UFS5_PA_HS_SERIES_B &&
	    cur.pwr_mode == UFS5_PA_PWR_MODE_FAST_BOTH) {
		gr.already_max = true;
		gr.rc = 0;
		hc->gear_res = gr;
		*res = gr;
		if (after != NULL) {
			*after = cur;
		}
		return 0;
	}

	steps[0].attr = UFS5_PA_TX_TERMINATION;
	steps[0].val = 1u;
	steps[0].orig = cur.tx_term;
	steps[1].attr = UFS5_PA_RX_TERMINATION;
	steps[1].val = 1u;
	steps[1].orig = cur.rx_term;
	steps[2].attr = UFS5_PA_HS_SERIES;
	steps[2].val = UFS5_PA_HS_SERIES_B;
	steps[2].orig = cur.hs_series;
	steps[3].attr = UFS5_PA_ACTIVE_TX_DATA_LANES;
	steps[3].val = tx_lanes;
	steps[3].orig = cur.active_tx_lanes;
	steps[4].attr = UFS5_PA_ACTIVE_RX_DATA_LANES;
	steps[4].val = rx_lanes;
	steps[4].orig = cur.active_rx_lanes;
	steps[5].attr = UFS5_PA_TX_GEAR;
	steps[5].val = max_gear;
	steps[5].orig = cur.tx_gear;
	steps[6].attr = UFS5_PA_RX_GEAR;
	steps[6].val = max_gear;
	steps[6].orig = cur.rx_gear;
	steps[7].attr = UFS5_PA_PWR_MODE;
	steps[7].val = UFS5_PA_PWR_MODE_FAST_BOTH;
	steps[7].orig = cur.pwr_mode;

	gr.attempted = true;
	for (uint32_t i = 0u; i < 8u; i++) {
		rc = ufs5_hc_dme_set(hc, steps[i].attr, 0u, steps[i].val);
		if (rc != 0) {
			int rb_rc = 0;

			gr.failed_step = i + 1u;
			gr.rc = rc;
			for (uint32_t j = i; j > 0u; j--) {
				uint32_t idx = j - 1u;
				int r1 = ufs5_hc_dme_set(hc, steps[idx].attr, 0u, steps[idx].orig);
				if (r1 != 0 && rb_rc == 0) {
					rb_rc = r1;
				}
			}
			gr.rollback_rc = rb_rc;
			hc->gear_res = gr;
			*res = gr;
			if (after != NULL) {
				(void)ufs5_hc_link_probe(hc, after);
			}
			return rc;
		}
	}

	gr.upgraded = true;
	gr.rc = 0;
	hc->gear_res = gr;
	*res = gr;
	if (after != NULL) {
		(void)ufs5_hc_link_probe(hc, after);
	}
	return 0;
}

int
ufs5_hc_coherent_selftest(struct ufs5_hc *hc, uint8_t lun, uint64_t abs_lba,
    uint32_t blocks, void *test_va, const struct ufs5_dma_seg *test_segs,
    size_t test_nsegs, void *ref_va, uint32_t *out_ref_crc,
    uint32_t *out_got_crc)
{
	uint32_t blk_sz;
	size_t total_bytes;
	uint32_t ref_crc = 0u;
	uint32_t got_crc = 0u;
	uint8_t *tb = (uint8_t *)test_va;
	int rc;

	if (hc == NULL || test_va == NULL || test_segs == NULL ||
	    test_nsegs == 0u || ref_va == NULL || blocks == 0u) {
		return -EINVAL;
	}
	if (hc->dma_nc) {
		__atomic_store_n(&hc->dma_coherent, false, __ATOMIC_RELEASE);
		return -ENOTSUP;
	}

	blk_sz = hc->capacity_valid ? hc->block_size : UFS5_BLOCK_BYTES;
	total_bytes = (size_t)blocks * blk_sz;

	/* Pass A: cache-maintained reference read. */
	__atomic_store_n(&hc->dma_coherent, false, __ATOMIC_RELEASE);
	rc = ufs5_hc_read_blocks_sg_slot(hc, UFS5_SLOT_PROOF, lun, abs_lba,
	    blocks, test_segs, test_nsegs, false);
	if (rc != 0) {
		return rc;
	}
	memcpy(ref_va, test_va, total_bytes);
	ref_crc = hc_crc32_ieee(ref_va, total_bytes);

	/* Passes B & C: poison CPU cache lines, read with dma_coherent=true (no data FlushPoC). */
	for (uint32_t pass = 0u; pass < 2u; pass++) {
		uint8_t seed = (pass == 0u) ? 0xa5u : 0x5au;
		uint8_t mul = (pass == 0u) ? 31u : 17u;

		for (size_t i = 0u; i < total_bytes; i++) {
			tb[i] = (uint8_t)(seed ^ (uint8_t)(i * mul));
		}
		__atomic_store_n(&hc->dma_coherent, true, __ATOMIC_RELEASE);
		rc = ufs5_hc_read_blocks_sg_slot(hc, UFS5_SLOT_PROOF, lun, abs_lba,
		    blocks, test_segs, test_nsegs, false);
		if (rc != 0) {
			__atomic_store_n(&hc->dma_coherent, false, __ATOMIC_RELEASE);
			if (out_ref_crc != NULL) {
				*out_ref_crc = ref_crc;
			}
			if (out_got_crc != NULL) {
				*out_got_crc = 0u;
			}
			return rc;
		}
		got_crc = hc_crc32_ieee(test_va, total_bytes);
		if (got_crc != ref_crc || memcmp(test_va, ref_va, total_bytes) != 0) {
			__atomic_store_n(&hc->dma_coherent, false, __ATOMIC_RELEASE);
			if (out_ref_crc != NULL) {
				*out_ref_crc = ref_crc;
			}
			if (out_got_crc != NULL) {
				*out_got_crc = got_crc;
			}
			return -EIO;
		}
	}

	if (out_ref_crc != NULL) {
		*out_ref_crc = ref_crc;
	}
	if (out_got_crc != NULL) {
		*out_got_crc = got_crc;
	}
	return 0;
}

#include "data_io.inc"
/* No GPT or boot LUN switching in this build. */
