/* SPDX-License-Identifier: APSL-2.0 */
/* Narrow, immutable Data20 timeline with 19.2 MHz timestamps. Never retain
 * frame bodies, firmware pointers, host addresses or unselected parameters.
 * wlan_pdev_set_param records dispatch, not a completion status. */
#ifndef VENICE_FIG_CFGTRACE_H
#define VENICE_FIG_CFGTRACE_H
#include "venice_fig_rxdco.h"
#define VENICE_CFGTRACE_CAP 96u
struct venice_cfgtrace_entry {
	uint32_t timestamp;
	uint16_t id;
	uint8_t lane, type;
	uint32_t x, y;
};
_Static_assert(sizeof(struct venice_cfgtrace_entry) == 16u, "fixed little-endian trace entry");
struct venice_cfgtrace {
	uint32_t records, kept, dropped, bad, other_param, no_base;
	struct venice_cfgtrace_entry entries[VENICE_CFGTRACE_CAP];
	struct venice_rxdco rxdco;
};

static inline uint8_t
venice_cfgtrace_small(uint32_t v)
{
	return v < 255u ? (uint8_t)v : 255u;
}

static inline void
venice_cfgtrace_record(struct venice_cfgtrace *r, uint32_t stamp,
    uint16_t id, const uint8_t *data, uint8_t length)
{
#define CV(i) venice_wmi_r32(data + 4u * (i))
#define CL(n) do { if (length != 4u * (n)) { r->bad++; return; } } while (0)
	uint32_t x = 0u, y = 0u;
	uint8_t lane = 255u, type = 255u;
	r->records++;
	venice_rxdco_collect(&r->rxdco, stamp, id, data, length);
	switch (id) {
	case 0x83a9u: /* firmware WMI_CMD_RX, actual length */
		CL(3);
		x = CV(0);
		if (x != 0x4003u && x != 0x29003u && x != 0x2900bu && x != 0x3003u && x != 0x3001u && x != 0x4020u)
			return;
		y = CV(2);
		break;
	case 0x83b4u: /* firmware WMI_EVT_SEND, deliberately exclude pEvt */
		CL(4);
		x = venice_rx_event_id(CV(0));
		if ((CV(0) >> 24) || (x != 0x3001u && x != VENICE_WMI_EVT_MGMT_RX)) return;
		y = CV(3);
		break;
	case 0x6967u: /* wlan_pdev_set_param has no pdev index in this catalog */
		CL(2);
		x = CV(0);
		if (x != 1u && x != 2u && x != 0x25u &&
		    (x < 0x48u || x > 0x4bu) && x != 0x97u && x != 0x98u && x != 0x9du && x != 0xa0u) {
			r->other_param++;
			return;
		}
		y = CV(1);
		break;
	case 0x6969u: case 0x410fu: case 0x65f8u: CL(0); break;
	case 0x65f7u: case 0x65fau:
		CL(id == 0x65f7u ? 2u : 3u);
		lane = venice_cfgtrace_small(CV(0));
		x = CV(1); /* do not export timer handle */
		break;
	case 0x65f9u: case 0x05eau: CL(2); x = CV(0); y = CV(1); break;
	case 0x5fe9u:
		CL(5);
		lane = venice_cfgtrace_small(CV(0)); type = venice_cfgtrace_small(CV(1));
		x = CV(3); y = CV(4);
		break;
	case 0x0894u:
		CL(2);
		lane = venice_cfgtrace_small(CV(0)); y = CV(1);
		break;
	case 0x09cdu: case 0x56d0u:
		CL(id == 0x09cdu ? 4u : 5u);
		lane = venice_cfgtrace_small(CV(0)); type = venice_cfgtrace_small(CV(1));
		x = id == 0x09cdu ? CV(2) : CV(3);
		y = id == 0x09cdu ? CV(3) : CV(4);
		break;
	case 0x564eu:
		CL(3);
		type = venice_cfgtrace_small(CV(0)); x = CV(1); y = CV(2);
		break;
	case 0x564fu: CL(1); y = CV(0); break;
	case 0x4174u:
		CL(3); x = CV(0); y = CV(1); type = venice_cfgtrace_small(CV(2)); break;
	default: return;
	}
	if (r->kept >= VENICE_CFGTRACE_CAP) {
		r->dropped++;
		return;
	}
	struct venice_cfgtrace_entry *e = &r->entries[r->kept++];
	e->timestamp = stamp;
	e->id = id;
	e->lane = lane;
	e->type = type;
	e->x = x;
	e->y = y;
#undef CV
#undef CL
}
#endif
