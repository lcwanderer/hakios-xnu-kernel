/* SPDX-License-Identifier: APSL-2.0 */
/* Passive inspection of existing WCN8841 Data20 v2 RXDCO messages.
 * All records pass catalog and payload-bound validation before entry.
 * Store decisions and status only, never coefficient tables or pointers.
 * FCS here means fast channel switching. It is not a frame checksum. */
#ifndef VENICE_FIG_RXDCO_H
#define VENICE_FIG_RXDCO_H
#define VENICE_RXDCO_LIMIT 128u
struct venice_rxdco_event {
	uint32_t ticks;
	uint16_t id;
	uint8_t lane, detail;
	uint32_t value;
};
_Static_assert(sizeof(struct venice_rxdco_event) == 12u, "RXDCO record size");
struct venice_rxdco {
	uint32_t records, kept, dropped, invalid;
	struct venice_rxdco_event events[VENICE_RXDCO_LIMIT];
};

static inline void
venice_rxdco_collect(struct venice_rxdco *s, uint32_t stamp, uint16_t id,
    const uint8_t *data, uint8_t length)
{
#define DCO_ARG(i) venice_wmi_r32(data + 4u * (i))
#define DCO_LEN(n) do { if (length != 4u*(n)) { s->invalid++; return; } } while (0)
	uint32_t v = 0u, lane = 255u, detail = 255u;
	s->records++;
	switch (id) {
	case 0x064fu: /* pCalDb pointer elided */
		DCO_LEN(5); lane=DCO_ARG(1); detail=DCO_ARG(3); v=DCO_ARG(2); break;
	case 0x065bu: case 0x6627u:
		DCO_LEN(7); lane=DCO_ARG(0); detail=DCO_ARG(1); v=DCO_ARG(6); break;
	case 0x065du: case 0x6188u: case 0x662au:
		DCO_LEN(id == 0x662au ? 6u : 4u);
		lane=DCO_ARG(0); detail=DCO_ARG(2); v=DCO_ARG(3); break;
	case 0x0697u:
		DCO_LEN(5); lane=DCO_ARG(0); detail=DCO_ARG(1); v=DCO_ARG(3); break;
	case 0x663bu:
		DCO_LEN(4); lane=DCO_ARG(2); v=DCO_ARG(3); break;
	case 0x077au: case 0x804fu:
		DCO_LEN(2); detail=DCO_ARG(0); v=DCO_ARG(1); break;
	case 0x4975u:
		DCO_LEN(2); detail=DCO_ARG(0); v=DCO_ARG(1); break;
	case 0x49dcu:
		DCO_LEN(3); lane=DCO_ARG(0); detail=DCO_ARG(2); v=DCO_ARG(1); break;
	case 0x49ddu:
		DCO_LEN(4); lane=DCO_ARG(0); v=DCO_ARG(1); break;
	case 0x0774u: case 0x0778u: case 0x4968u: case 0x4969u:
	case 0x4970u: case 0x617cu: case 0x835cu: case 0x8365u:
		DCO_LEN(1); v=DCO_ARG(0); break;
	case 0x0777u: case 0x077du: case 0x0782u: case 0x0786u:
	case 0x4964u: case 0x4967u: case 0x496au: case 0x496du: case 0x496fu:
	case 0x8043u: case 0x8048u: case 0x804cu:
	case 0x8362u: case 0x8363u: case 0x8364u:
		DCO_LEN(0); break;
	default: return;
	}
	if (s->kept >= VENICE_RXDCO_LIMIT) {
		s->dropped++;
		return;
	}
	struct venice_rxdco_event *e = &s->events[s->kept++];
	e->ticks = stamp;
	e->id = id;
	e->lane = (uint8_t)(lane < 255u ? lane : 255u);
	e->detail = (uint8_t)(detail < 255u ? detail : 255u);
	e->value = v;
#undef DCO_ARG
#undef DCO_LEN
}
#endif
