// SPDX-License-Identifier: BSD-2-Clause-Patent
/* M261DB current, approved LUN 0 GPT layout. No other geometry grants
 * any write. All interval ends except GPT's last_lba are exclusive. */
#ifndef HAKIOS_UFS5_LOG_BOUNDS_H
#define HAKIOS_UFS5_LOG_BOUNDS_H

#include "ufs5_rwlog.h"

#define VENICE_LUN0_BLOCKS        UINT64_C(126539776)
#define VENICE_UNIXNU_FIRST       UINT64_C(74110720)
#define VENICE_UNIXNU_BLOCKS      UINT64_C(52428800) /* 200 GiB / 4096 */
#define VENICE_DATA_FIRST_LBA_REL UINT64_C(8388608)  /* 32 GiB / 4096 */
#define VENICE_DATA_FIRST_LBA_ABS (VENICE_UNIXNU_FIRST + VENICE_DATA_FIRST_LBA_REL)
#define VENICE_HKLOG_FIRST        (VENICE_UNIXNU_FIRST + UFS5_LOG_OFFSET_BLOCKS)
#define VENICE_HKLOG_END          (VENICE_HKLOG_FIRST + UFS5_LOG_NUM_BLOCKS)
#define VENICE_FW_FIRST           (VENICE_UNIXNU_FIRST + UFS5_RW_OFFSET_BLOCKS)

_Static_assert(UFS5_BLOCK_BYTES == 4096 && VENICE_HKLOG_FIRST == 78042880 &&
    VENICE_HKLOG_END == 78059264, "Unexpected HKLOG window");
_Static_assert(VENICE_HKLOG_END <= VENICE_FW_FIRST &&
    UFS5_RW_OFFSET_BLOCKS + UFS5_RW_NUM_BLOCKS <= VENICE_DATA_FIRST_LBA_REL &&
    UFS5_LOG_OFFSET_BLOCKS + UFS5_LOG_NUM_BLOCKS <= VENICE_DATA_FIRST_LBA_REL &&
    VENICE_DATA_FIRST_LBA_REL < VENICE_UNIXNU_BLOCKS &&
    VENICE_UNIXNU_FIRST + VENICE_UNIXNU_BLOCKS <= VENICE_LUN0_BLOCKS,
    "Unexpected overlap in unixnu layout");

static inline bool
ufs5_hklog_rw_offsets_valid(uint64_t hklog_rel, uint64_t rw_rel)
{
	/* Keep both windows inside [15 GiB, 32 GiB) relative to sda37 and strictly
	 * within sda37 [0, 200 GiB), non-overlapping with each other and Data. */
	if (hklog_rel < UFS5_LOG_OFFSET_BLOCKS || rw_rel < UFS5_LOG_OFFSET_BLOCKS) {
		return false;
	}
	if (hklog_rel >= VENICE_UNIXNU_BLOCKS ||
	    UFS5_LOG_NUM_BLOCKS > VENICE_UNIXNU_BLOCKS - hklog_rel) {
		return false;
	}
	if (rw_rel >= VENICE_UNIXNU_BLOCKS ||
	    UFS5_RW_NUM_BLOCKS > VENICE_UNIXNU_BLOCKS - rw_rel) {
		return false;
	}
	uint64_t hklog_end = hklog_rel + UFS5_LOG_NUM_BLOCKS;
	uint64_t rw_end = rw_rel + UFS5_RW_NUM_BLOCKS;
	if (hklog_end > VENICE_DATA_FIRST_LBA_REL || rw_end > VENICE_DATA_FIRST_LBA_REL) {
		return false;
	}
	return hklog_end <= rw_rel || rw_end <= hklog_rel;
}

static inline bool
ufs5_hklog_geometry(const struct ufs5_hc *hc, uint8_t lun, uint64_t first, uint64_t end)
{
	return hc && hc->switched_in && !hc->quiesced && hc->capacity_valid &&
	    hc->block_size == UFS5_BLOCK_BYTES && hc->total_blocks == VENICE_LUN0_BLOCKS &&
	    lun == 0u &&
	    first >= VENICE_HKLOG_FIRST && first < VENICE_DATA_FIRST_LBA_ABS &&
	    end > first && end <= VENICE_DATA_FIRST_LBA_ABS &&
	    (end - first) == UFS5_LOG_NUM_BLOCKS;
}

static inline bool
ufs5_hklog_armed(const struct ufs5_hc *hc, uint8_t lun)
{
	return hc && hc->write_window_enabled && lun == hc->write_window_lun &&
	    ufs5_hklog_geometry(hc, lun, hc->write_first_lba, hc->write_end_lba);
}

static inline bool
ufs5_hklog_contains_range(uint64_t win_first, uint64_t win_end, uint64_t first, uint64_t count)
{
	return win_first >= VENICE_HKLOG_FIRST && win_end <= VENICE_DATA_FIRST_LBA_ABS &&
	    win_end > win_first && (win_end - win_first) == UFS5_LOG_NUM_BLOCKS &&
	    count && first >= win_first && first < win_end &&
	    count <= win_end - first;
}

static inline bool
ufs5_hklog_contains(uint64_t first, uint64_t count)
{
	return ufs5_hklog_contains_range(VENICE_HKLOG_FIRST, VENICE_HKLOG_END, first, count);
}

static inline bool
ufs5_unixnu_layout(const struct ufs5_gpt_disk *disk, const struct ufs5_gpt_part *part)
{
	return disk && disk->valid && disk->block_size == UFS5_BLOCK_BYTES &&
	    disk->disk_blocks == VENICE_LUN0_BLOCKS &&
	    part && part->valid && part->first_lba == VENICE_UNIXNU_FIRST &&
	    part->num_blocks == VENICE_UNIXNU_BLOCKS &&
	    part->last_lba == VENICE_UNIXNU_FIRST + VENICE_UNIXNU_BLOCKS - 1u;
}

static inline bool
ufs5_hklog_os_separate_at(const struct ufs5_gpt_part *os, uint64_t hklog_abs_first)
{
	return os && os->valid && os->first_lba > VENICE_UNIXNU_FIRST &&
	    hklog_abs_first >= VENICE_HKLOG_FIRST &&
	    hklog_abs_first <= VENICE_DATA_FIRST_LBA_ABS - UFS5_LOG_NUM_BLOCKS &&
	    os->first_lba < hklog_abs_first && os->num_blocks &&
	    os->num_blocks <= hklog_abs_first - os->first_lba &&
	    os->last_lba == os->first_lba + os->num_blocks - 1u;
}

static inline bool
ufs5_hklog_os_separate(const struct ufs5_gpt_part *os)
{
	return ufs5_hklog_os_separate_at(os, VENICE_HKLOG_FIRST);
}

static inline bool
ufs5_log_request_at(const struct ufs5_gpt_part *part, uint64_t expected_abs_first,
    uint64_t rel, uint64_t count)
{
	return expected_abs_first >= VENICE_HKLOG_FIRST &&
	    expected_abs_first <= VENICE_DATA_FIRST_LBA_ABS - UFS5_LOG_NUM_BLOCKS &&
	    part && part->valid && part->first_lba == expected_abs_first &&
	    part->num_blocks == UFS5_LOG_NUM_BLOCKS &&
	    part->last_lba == expected_abs_first + UFS5_LOG_NUM_BLOCKS - 1u &&
	    count && rel < UFS5_LOG_NUM_BLOCKS && count <= UFS5_LOG_NUM_BLOCKS - rel;
}

static inline bool
ufs5_log_request(const struct ufs5_gpt_part *part, uint64_t rel, uint64_t count)
{
	return part && ufs5_log_request_at(part, part->first_lba, rel, count);
}

static inline bool
ufs5_log_bytes(uint64_t offset, uint64_t size)
{
	const uint64_t capacity = UFS5_LOG_NUM_BLOCKS * UFS5_BLOCK_BYTES;
	return size != 0u && offset < capacity && size <= capacity - offset;
}

#endif
