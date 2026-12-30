/* SPDX-License-Identifier: APSL-2.0 */
/* Read-only, ordered projection of *existing* normal-shutdown readbacks.
 * No extra register access, timer read, deadline or standalone cleanup.
 * Event 5 is the original poll loop, collapsed to one sequence digit. */
#ifndef VENICE_FIG_MHI_EXIT_H
#define VENICE_FIG_MHI_EXIT_H
struct venice_mhi_exit {
	uint32_t sequence, invalid, status;
	uint8_t command[3], msi, vector, posted, last, polls, skip;
	uint8_t vec_saved_ones, vec_match;
};
static inline uint32_t
venice_mhi_exit_note(struct venice_mhi_exit *e, unsigned tag, uint32_t value)
{
	if (!e) return value;
	if (tag != 5u || !e->polls) e->sequence = (e->sequence << 4) | tag;
	if (value == 0xffffffffu) e->invalid |= 1u << tag;
	switch (tag) {
	case 1u: case 2u: case 8u:
		/* Only BME and INTx disable, no addresses or device identifiers. */
		e->command[tag == 8u ? 2u : tag-1u] =
		    (uint8_t)(((value >> 2) & 1u) | ((value >> 9) & 2u));
		break;
	case 3u: e->msi = (uint8_t)((value >> 16) & 1u); break;
	case 4u: e->posted = (value & VENICE_MHI_CTRL_RESET_BIT) != 0u; break;
	case 5u:
		e->polls++;
		e->last = (value & VENICE_MHI_CTRL_RESET_BIT) != 0u;
		break;
	case 6u:
		e->status = value & ((VENICE_MHI_STATUS_MHISTATE_MASK << VENICE_MHI_STATUS_MHISTATE_SHIFT) |
		    VENICE_MHI_STATUS_SYSERR_BIT | VENICE_MHI_STATUS_READY_BIT);
		break;
	case 7u: e->vector = value != 0u; break;
	}
	/* The original hardware word drives the original condition unchanged. */
	return value;
}
#endif
