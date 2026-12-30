// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "identity.h"

_Static_assert(VENICE_DATA_FIRST_LBA == VENICE_UNIXNU_FIRST + VDR_FIRST &&
    VENICE_DATA_FIRST_LBA == VENICE_DATA_FIRST_LBA_ABS &&
    VENICE_DATA_END_LBA == VENICE_UNIXNU_FIRST + VDR_END &&
    VENICE_DATA_BLOCKS == UINT64_C(44023808) && VDR_BS == UFS5_BLOCK_BYTES &&
    VENICE_DATA_END_LBA + 16384u == VENICE_UNIXNU_FIRST + VENICE_UNIXNU_BLOCKS &&
    VENICE_FW_FIRST + UFS5_RW_NUM_BLOCKS <= VENICE_DATA_FIRST_LBA &&
    VENICE_HKLOG_END <= VENICE_DATA_FIRST_LBA, "Data and reserved ranges changed");

/* One soldered-in controller. Preserve the old controller object size and all
 * old entry points. Only this sidecar can grant the separate Data entry points.
 *
 * Concurrency model for multi-process /private/var I/O:
 *   - `state` is a single atomic word encoding lifecycle flags + active refcount:
 *       bit 31 (DATA_ARMED_BIT) : Data write/sync grant is armed
 *       bit 30 (DATA_DRAIN_BIT) : Atomic revocation in progress (no new entries)
 *       bit 29 (DATA_SETUP_BIT) : Registration in progress (exclusive)
 *       bits 28..0              : Count of concurrent in-flight data_enter() holders
 *   - Multiple threads holding distinct HC slots may read, write, and sync Data
 *     concurrently while armed without false -EBUSY failures.
 *   - Per-bucket wait-free generation counters (`dirty_gen` / `synced_gen`) track
 *     every 8,192-block (32 MiB) bucket so concurrent writes and coalesced
 *     SYNCHRONIZE CACHE(10) never lose a dirty bucket and never deadlock during
 *     panic/quiesce.
 */
enum {
	DATA_COUNT_MASK = 0x1fffffffu,
	DATA_COUNT_MAX  = 0x0fffffffu,
	DATA_SETUP_BIT  = 0x20000000u,
	DATA_DRAIN_BIT  = 0x40000000u,
	DATA_ARMED_BIT  = 0x80000000u,
};
#define DATA_SYNC_BLOCKS               VENICE_DATA_SYNC_BLOCKS
#define DATA_SYNC_COALESCE_MAX_BUCKETS VENICE_DATA_SYNC_COALESCE_MAX_BUCKETS
#define DATA_SYNC_BUCKETS ((VENICE_DATA_BLOCKS + DATA_SYNC_BLOCKS - 1u) / DATA_SYNC_BLOCKS)
_Static_assert(DATA_SYNC_BLOCKS == 8192u, "DATA_SYNC_BLOCKS tightened to 32 MiB");
_Static_assert(DATA_SYNC_BUCKETS == 5374u, "Exact 32 MiB bucket count for 167.9375 GiB Data");
_Static_assert((uint64_t)DATA_SYNC_COALESCE_MAX_BUCKETS * DATA_SYNC_BLOCKS <= 65535u,
    "Coalesced SYNCHRONIZE CACHE(10) must fit 16-bit CDB block count");
static struct {
	uint32_t  state;
	uint32_t  sync_inflight;
	uint32_t  sync_epoch;
	uint32_t  coh_optin;
	uint32_t  sleep_allowed;
	uintptr_t owner, ws_va;
	uint64_t  ws_pa;
	uint64_t  sync_cmds_total;
	uint64_t  sync_blocks_total;
	uint64_t  sync_coalesced_buckets;
	uint64_t  timeouts_total;
	uint64_t  coh_data_skip_total;
	uint64_t  slot_t0_us[UFS5_HW_QUEUE_DEPTH];
	uint64_t  slot_post0_us[UFS5_HW_QUEUE_DEPTH];
	struct ufs5_hc_data_stats slot_stats[UFS5_HW_QUEUE_DEPTH];
	uint64_t  dirty_gen[DATA_SYNC_BUCKETS];
	uint64_t  synced_gen[DATA_SYNC_BUCKETS];
} data_gate;

void
ufs5_hc_data_last_slot_stats(uint32_t slot, struct ufs5_hc_data_stats *out)
{
	if (!out) return;
	if (slot >= UFS5_HW_QUEUE_DEPTH) {
		memset(out, 0, sizeof(*out));
		return;
	}
	*out = data_gate.slot_stats[slot];
}

void
ufs5_hc_data_set_coh_optin(bool enabled)
{
	__atomic_store_n(&data_gate.coh_optin, enabled ? 1u : 0u, __ATOMIC_RELEASE);
}

void
ufs5_hc_data_set_sleep_allowed(bool enabled)
{
	__atomic_store_n(&data_gate.sleep_allowed, enabled ? 1u : 0u, __ATOMIC_RELEASE);
}

void
ufs5_hc_data_get_counters(struct ufs5_hc_data_counters *out)
{
	if (!out) return;
	out->sync_cmds_total = __atomic_load_n(&data_gate.sync_cmds_total, __ATOMIC_RELAXED);
	out->sync_blocks_total = __atomic_load_n(&data_gate.sync_blocks_total, __ATOMIC_RELAXED);
	out->sync_coalesced_buckets = __atomic_load_n(&data_gate.sync_coalesced_buckets, __ATOMIC_RELAXED);
	out->timeouts_total = __atomic_load_n(&data_gate.timeouts_total, __ATOMIC_RELAXED);
	out->coh_data_skip_total = __atomic_load_n(&data_gate.coh_data_skip_total, __ATOMIC_RELAXED);
	out->coh_optin = __atomic_load_n(&data_gate.coh_optin, __ATOMIC_ACQUIRE);
	out->sleep_allowed = __atomic_load_n(&data_gate.sleep_allowed, __ATOMIC_ACQUIRE);
}

static inline uint32_t data_state(void)
{
	return __atomic_load_n(&data_gate.state, __ATOMIC_ACQUIRE);
}

static inline bool data_state_cas(uint32_t old, uint32_t next)
{
	return __atomic_compare_exchange_n(&data_gate.state, &old, next, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static bool data_geometry(const struct ufs5_hc *hc, uint8_t lun, uint32_t slot)
{
	return ufs5_hklog_armed(hc, lun) &&
	    hc->write_end_lba <= VENICE_DATA_FIRST_LBA &&
	    hc->ws_va && hc->ws_size >= UFS5_DMA_WS_MIN_BYTES &&
	    (uintptr_t)hc->ws_va <= UINTPTR_MAX - hc->ws_size &&
	    ufs5_dma_addr_valid(hc->ws_pa, UFS5_DMA_WS_MIN_BYTES, UFS5_DMA_WS_MIN_BYTES) &&
	    hc->max_slots <= UFS5_HW_QUEUE_DEPTH && slot < hc->max_slots &&
	    ufs5_hc_slot_ucd_off(slot) + UFS5_UCD_BYTES <= hc->ws_size &&
	    ufs5_dma_addr_valid(hc_slot_ucd_pa(hc, slot), UFS5_UCD_BYTES, 128u);
}

static bool data_range(uint64_t first, uint32_t count)
{
	return count && first >= VENICE_DATA_FIRST_LBA && first < VENICE_DATA_END_LBA &&
	    count <= VENICE_DATA_END_LBA - first;
}

int
ufs5_hc_data_register(struct ufs5_hc *hc, uint8_t lun, uint64_t first, uint64_t end,
    const uint8_t *nx_uuid, const uint8_t *volume_uuid, uint64_t xid)
{
	const uintptr_t owner = (uintptr_t)hc;
	if (!owner || (owner & 3u) || !nx_uuid || !volume_uuid ||
	    first != VENICE_DATA_FIRST_LBA || end != VENICE_DATA_END_LBA ||
	    xid < 2u || xid == UINT64_MAX ||
	    !data_geometry(hc, lun, 0) || !ufs5_hklog_armed(hc, lun)) return -EROFS;
	for (size_t i = 0; i < 16; i++) {
		if (nx_uuid[i] != (uint8_t)VDR_NX_BYTES[i] ||
		    volume_uuid[i] != (uint8_t)VDR_VOLUME_BYTES[i]) return -EROFS;
	}
	if (!data_state_cas(0u, DATA_SETUP_BIT)) return -EBUSY;
	__atomic_store_n(&data_gate.owner, owner, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.ws_va, (uintptr_t)hc->ws_va, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.ws_pa, hc->ws_pa, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.sync_inflight, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.sync_epoch, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.sync_cmds_total, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.sync_blocks_total, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.sync_coalesced_buckets, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.timeouts_total, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&data_gate.coh_data_skip_total, 0u, __ATOMIC_RELAXED);
	memset(data_gate.slot_t0_us, 0, sizeof(data_gate.slot_t0_us));
	memset(data_gate.slot_post0_us, 0, sizeof(data_gate.slot_post0_us));
	memset(data_gate.slot_stats, 0, sizeof(data_gate.slot_stats));
	memset(data_gate.dirty_gen, 0, sizeof(data_gate.dirty_gen));
	memset(data_gate.synced_gen, 0, sizeof(data_gate.synced_gen));
	__atomic_store_n(&data_gate.state, DATA_ARMED_BIT, __ATOMIC_RELEASE);
	return 0;
}

int
ufs5_hc_data_revoke(struct ufs5_hc *hc)
{
	const uintptr_t owner = (uintptr_t)hc;
	if (!owner || (owner & 3u)) return -EINVAL;
	for (;;) {
		uint32_t s = data_state();
		if (s == 0u) return 0;
		if (__atomic_load_n(&data_gate.owner, __ATOMIC_ACQUIRE) != owner) return -EPERM;
		if (s == DATA_ARMED_BIT || s == (DATA_ARMED_BIT | DATA_DRAIN_BIT)) {
			if (data_state_cas(s, 0u)) return 0;
		} else if ((s & DATA_ARMED_BIT) != 0u && (s & DATA_COUNT_MASK) != 0u) {
			if ((s & DATA_DRAIN_BIT) != 0u) return -EBUSY;
			if (data_state_cas(s, s | DATA_DRAIN_BIT)) return -EBUSY;
		} else {
			return -EBUSY;
		}
	}
}

bool
ufs5_hc_data_armed(const struct ufs5_hc *hc)
{
	uint32_t s = data_state();
	return hc &&
	    (s & (DATA_ARMED_BIT | DATA_DRAIN_BIT | DATA_SETUP_BIT)) == DATA_ARMED_BIT &&
	    __atomic_load_n(&data_gate.owner, __ATOMIC_ACQUIRE) == (uintptr_t)hc &&
	    ufs5_hklog_armed(hc, 0) && data_geometry(hc, 0, 0) &&
	    __atomic_load_n(&data_gate.ws_va, __ATOMIC_RELAXED) == (uintptr_t)hc->ws_va &&
	    __atomic_load_n(&data_gate.ws_pa, __ATOMIC_RELAXED) == hc->ws_pa;
}

static bool data_permit(const struct ufs5_hc *hc, uint8_t lun, uint64_t lba, uint32_t count)
{
	uint32_t s = data_state();
	return !lun && data_range(lba, count) && ufs5_hc_data_armed(hc) &&
	    (s & DATA_COUNT_MASK) != 0u;
}

static int data_enter(struct ufs5_hc *hc, uint8_t lun, uint32_t slot)
{
	if (!data_geometry(hc, lun, slot) || !ufs5_hc_data_armed(hc)) return -EROFS;
	for (;;) {
		uint32_t s = data_state();
		if ((s & (DATA_ARMED_BIT | DATA_DRAIN_BIT | DATA_SETUP_BIT)) != DATA_ARMED_BIT ||
		    __atomic_load_n(&data_gate.owner, __ATOMIC_ACQUIRE) != (uintptr_t)hc) {
			return -EROFS;
		}
		if ((s & DATA_COUNT_MASK) >= DATA_COUNT_MAX) return -EAGAIN;
		if (data_state_cas(s, s + 1u)) return 0;
	}
}

static int data_leave(struct ufs5_hc *hc, int rc)
{
	(void)hc;
	uint32_t old = __atomic_fetch_sub(&data_gate.state, 1u, __ATOMIC_ACQ_REL);
	if ((old & (DATA_ARMED_BIT | DATA_DRAIN_BIT)) == (DATA_ARMED_BIT | DATA_DRAIN_BIT)) {
		if ((old & DATA_COUNT_MASK) == 1u) {
			/* Revocation won the race and we are the last user. Never restore grant. */
			(void)data_state_cas(DATA_ARMED_BIT | DATA_DRAIN_BIT, 0u);
		}
		if (!rc) return -EROFS;
	}
	return rc;
}

static bool data_sg_valid(const struct ufs5_hc *hc, uint32_t bytes,
    const struct ufs5_dma_seg *segs, size_t n)
{
	if (!bytes || bytes > UFS5_MAX_XFER_BYTES || !segs || !n ||
	    n > UFS5_PRDT_MAX_ENTRIES) return false;
	for (size_t i = 0; i < n; i++) {
		uint64_t p = segs[i].pa;
		uintptr_t v = (uintptr_t)segs[i].va;
		uint32_t len = segs[i].len;
		if (!v || (v & 3u) || v > UINTPTR_MAX - len ||
		    !len || len > bytes || len > UFS5_PRD_MAX_BYTES || len % UFS5_BLOCK_BYTES ||
		    !ufs5_dma_addr_valid(p, len, UFS5_BLOCK_BYTES) ||
		    ranges_overlap(v, v + len, (uintptr_t)hc->ws_va, (uintptr_t)hc->ws_va + hc->ws_size) ||
		    ranges_overlap(v, v + len, (uintptr_t)hc, (uintptr_t)hc + sizeof(*hc)) ||
		    ranges_overlap(p, p + len, hc->ws_pa, hc->ws_pa + UFS5_DMA_WS_MIN_BYTES)) return false;
		for (uint32_t j = 0; j < hc->max_slots; j++) {
			uint64_t desc = hc_slot_ucd_pa(hc, j);
			if (!ufs5_dma_addr_valid(desc, UFS5_UCD_BYTES, 128u) ||
			    ranges_overlap(p, p + len, desc, desc + UFS5_UCD_BYTES)) return false;
		}
		for (size_t j = 0; j < i; j++) {
			uintptr_t va = (uintptr_t)segs[j].va;
			if (ranges_overlap(p, p + len, segs[j].pa, segs[j].pa + segs[j].len) ||
			    ranges_overlap(v, v + len, va, va + segs[j].len)) return false;
		}
		bytes -= len;
	}
	return bytes == 0;
}

static bool data_sync_valid(const struct ufs5_hc *hc, uint8_t lun, const uint8_t *cdb, bool data)
{
	if (cdb[0] != UFS5_SCSI_SYNC_CACHE_10 || cdb[1] || cdb[6] || cdb[9]) return false;
	uint32_t lba = ufs5_get_be32(cdb + 2), blocks = ufs5_get_be16(cdb + 7);
	if (!data) return ufs5_hklog_armed(hc, lun) && !lba && !blocks;
	return data_permit(hc, lun, lba, blocks);
}

static bool data_matches(const volatile uint8_t *actual, const uint8_t *expected, size_t n)
{
	/* Device-GRE memory must be read with explicit byte loads. */
	for (size_t i = 0; i < n; i++) if (actual[i] != expected[i]) return false;
	return true;
}

/* Always check the exact DMA image after the last cache operation. No steady
 * state shortcut. Include address, flags, all reserved bytes and every PRD. */
static bool data_descriptors_ok(const struct ufs5_hc *hc, uint32_t slot,
    const volatile uint8_t *utrd, const volatile uint8_t *ucd,
    const uint8_t *cdb, uint8_t width, uint32_t bytes,
    const struct ufs5_dma_seg *segs, size_t n)
{
	if (!data_geometry(hc, 0, slot) || n > UFS5_PRDT_MAX_ENTRIES ||
	    (width != 10 && width != 16)) return false;
	const struct ufs5_hc_slot *s = &hc->slots[slot];
	const uint8_t *u = s->ucd_stage;
	if (!data_matches(utrd, s->utrd_stage, UFS5_UTRD_BYTES) ||
	    !data_matches(ucd, u, 32) || !data_matches(ucd + 16, cdb, width) ||
	    u[2] || u[3] != slot || ufs5_get_be32(u + 12) != bytes ||
	    !data_matches(ucd + UFS5_UCD_PRDT_OFF, u + UFS5_UCD_PRDT_OFF, n * UFS5_PRD_BYTES))
		return false;
	if (cdb[0] == UFS5_SCSI_SYNC_CACHE_10)
		return !bytes && !n && !u[1] && width == 10 && data_sync_valid(hc, u[2], cdb, true);
	if (!data_sg_valid(hc, bytes, segs, n)) return false;
	for (size_t i = 0; i < n; i++) {
		const uint8_t *prd = u + UFS5_UCD_PRDT_OFF + i * UFS5_PRD_BYTES;
		if (ufs5_get_le32(prd) != (uint32_t)segs[i].pa ||
		    ufs5_get_le32(prd + 4) != (uint32_t)(segs[i].pa >> 32) ||
		    ufs5_get_le32(prd + 8) || ufs5_get_le32(prd + 12) != segs[i].len - 1u)
			return false;
	}
	bool wide = width == 16;
	uint64_t lba = wide ? ufs5_get_be64(cdb + 2) : ufs5_get_be32(cdb + 2);
	uint32_t count = wide ? ufs5_get_be32(cdb + 10) : ufs5_get_be16(cdb + 7);
	if (cdb[1] || (wide ? (cdb[14] || cdb[15]) : (cdb[6] || cdb[9])) ||
	    !data_range(lba, count) || (uint64_t)count * UFS5_BLOCK_BYTES != bytes) return false;
	if (u[1] == UFS5_UPIU_FLAG_READ)
		return cdb[0] == (wide ? UFS5_SCSI_READ_16 : UFS5_SCSI_READ_10);
	return u[1] == UFS5_UPIU_FLAG_WRITE &&
	    cdb[0] == (wide ? UFS5_SCSI_WRITE_16 : UFS5_SCSI_WRITE_10) &&
	    data_permit(hc, 0, lba, count);
}
