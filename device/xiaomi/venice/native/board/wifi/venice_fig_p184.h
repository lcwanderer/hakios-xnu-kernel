/* SPDX-License-Identifier: APSL-2.0 */
/* Data20 0x100784cb, filtered numeric event receipts only. No packet,
 * address, device identity, raw GPM payload or transport pointer retained. */
#ifndef VENICE_FIG_P184_H
#define VENICE_FIG_P184_H
#define VENICE_P184_CAP 96u
struct venice_p184_item {
	uint32_t stamp;
	uint16_t id;
	uint8_t mod, phase;
	uint8_t state, stimulus, reason, flags;
};
struct venice_p184 {
	uint32_t frames[3], records[3], kept, missed, bad, overflow;
	struct venice_p184_item events[VENICE_P184_CAP];
};

static inline bool
venice_p184_frame(struct venice_p184 *s, uint8_t phase, const uint8_t *w,
    uint16_t len, uint32_t off, uint32_t base)
{
	uint32_t read_base;
	if (!s) return false;
	/* Called only for full, length-checked Data20 frames. Reject other
	 * envelopes even when the ordinary legacy parser can salvage them. */
	if (phase > 2u || off != 52u || !w || len < 64u ||
	    venice_wmi_r16(w + 6u) != VENICE_WMI_TLV_ARRAY_BYTE ||
	    !venice_wmi_extract_diag_base_ts(w, len, &read_base, NULL) ||
	    read_base != base) {
		s->missed++;
		return false;
	}
	s->frames[phase]++;
	return true;
}

static void __attribute__((noinline,unused))
venice_p184_record(struct venice_p184 *s, uint8_t phase, uint32_t stamp, uint8_t mod,
    uint16_t id, const uint8_t *p, uint8_t len)
{
	if (!s || phase > 2u) return;
	s->records[phase]++;
	uint8_t expected;
	switch (id) {
	case 0x08e4u: case 0x090fu: case 0x091eu: case 0x0921u: expected = 0u; break;
	case 0x0905u: case 0x400bu: case 0x40dcu: case 0x4147u: expected = 4u; break;
	case 0x08e3u: case 0x095du: expected = 12u; break;
	case 0x0959u: expected = 20u; break;
	case 0x0958u: expected = 28u; break;
	case 0x0906u: case 0x400cu: case 0x417au: expected = 32u; break;
	case 0x4148u: case 0x4149u: case 0x414au: case 0x414bu:
	case 0x414cu: case 0x414du: case 0x414eu: case 0x414fu: {
		static const uint8_t sizes[8] = { 32,20,32,28,16,20,20,24 };
		expected = sizes[id - 0x4148u];
		break;
	}
	default: return;
	}
	if (expected != len || (expected && !p) || mod < 11u || mod > 13u ||
	    ((id == 0x090fu || id == 0x417au) && mod != 11u)) {
		s->bad++;
		return;
	}
	if (s->kept >= VENICE_P184_CAP) {
		s->overflow++;
		return;
	}
	struct venice_p184_item e = {.stamp=stamp, .id=id, .mod=mod, .phase=phase};
	/* Generic error: bits 0/1/2 = interface timeout/TX GPM/powerdown error.
	 * MCI state: bit i means nonzero field i in the Data20 signature.
	 * In particular 1=bus paused, 4=busy, 5=init complete, 6=sync error. */
	if (id == 0x08e3u || id == 0x0906u || id == 0x400cu) {
		for (unsigned i=0; i < (unsigned)len / 4u; ++i)
			if (venice_wmi_r32(p + 4u*i)) e.flags |= (uint8_t)(1u << i);
	} else if (id == 0x417au) {
		uint32_t stimulus=venice_wmi_r32(p + 8u), reason=venice_wmi_r32(p + 12u);
		uint32_t state=venice_wmi_r32(p + 16u);
		e.flags = venice_wmi_r32(p) ? 1u : 0u;
		/* If the enum exceeds one byte retain only the error indication.
		 * Bit 1 marks unknown values, never read as a transition to zero. */
		if ((stimulus | reason | state) > 255u) e.flags |= 2u;
		else {
			e.state=(uint8_t)state;
			e.stimulus=(uint8_t)stimulus;
			e.reason=(uint8_t)reason;
		}
	} else if (id == 0x095du) {
		uint32_t state=venice_wmi_r32(p + 8u);
		if (state > 1u) e.flags=2u;
		else e.state=(uint8_t)state;
	}
	s->events[s->kept++] = e;
}
#endif
