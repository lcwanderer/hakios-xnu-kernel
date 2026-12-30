/* SPDX-License-Identifier: APSL-2.0 */
/* Pre-scan Data20 DIAG prefixes only. No DMA references leave the consumer.
 * Copy before recycling the original frame, print only after radio cleanup. */
#ifndef VENICE_FIG_P183_H
#define VENICE_FIG_P183_H

struct venice_p183_prefix {
	uint32_t dt_ms;
	uint16_t wlen;
	uint8_t bytes[VENICE_WMI_P148_INITHEX_DUMP_BYTES];
};

struct venice_p183_capture {
	struct venice_p183_prefix f[VENICE_P181_INITHEX_MAX_FRAMES];
	uint32_t mask, kept, bad, dup, bytes;
	bool explicit_profile;
};

static inline bool
venice_p183_profile(uint32_t raw180, uint32_t raw181)
{
	return raw180 == VENICE_P180_KEEP_BT && raw181 == 0u;
}

/* available is the accessible memory, declared is original WMI length.
 * Historical disk replays have only the bounded prefix for large frames.
 * The live path always has the full WMI frame. */
static void __attribute__((noinline))
venice_p183_store(struct venice_p183_capture *c, bool retained, uint32_t pass,
    uint32_t fidx, bool dt_ok, uint32_t dt_ms, const uint8_t *wmi,
    uint16_t available, uint16_t declared, uint16_t rec_off, uint32_t nrec, uint32_t trunc)
{
	if (!c || !c->explicit_profile || !retained || pass != 2u) return;
	int slot = venice_p181_inithex_slot(fidx);
	if (slot < 0) return;
	uint32_t bit = 1u << (unsigned)slot;
	if (c->mask & bit) {
		c->dup++;
		return;
	}
	uint16_t cap = declared < VENICE_WMI_P148_INITHEX_DUMP_BYTES ?
	    declared : VENICE_WMI_P148_INITHEX_DUMP_BYTES;
	if (!dt_ok || !wmi || !nrec || trunc || rec_off != 52u ||
	    declared < 64u || declared > VENICE_FIG_CE2_MAX_BUF ||
	    available < cap || available > declared ||
	    venice_wmi_r32(wmi) != VENICE_WMI_EVT_DIAG_EVENT ||
	    venice_wmi_r16(wmi + 4u) != declared - 8u ||
	    venice_wmi_r16(wmi + 6u) != VENICE_WMI_TLV_ARRAY_BYTE ||
	    venice_wmi_r32(wmi + 16u) != 4u ||
	    venice_wmi_r32(wmi + 20u) != 0x100784cbu ||
	    venice_wmi_r32(wmi + 52u) != VENICE_FWLOG_V2_REC_MAGIC) {
		c->bad++;
		return;
	}
	struct venice_p183_prefix *f = &c->f[slot];
	f->dt_ms = dt_ms;
	f->wlen = declared;
	memcpy(f->bytes, wmi, cap);
	c->mask |= bit;
	c->kept++;
	c->bytes += cap;
}

static inline void
venice_p183_emit(const struct venice_p183_capture *c, bool (*stopping)(void),
    void (*emit)(uint32_t, uint32_t, const uint8_t *, uint16_t))
{
	if (!c || !stopping || !emit) return;
	for (unsigned i = 0u; i < VENICE_P181_INITHEX_MAX_FRAMES; i++) {
		if (!(c->mask & (1u << i))) continue;
		if (stopping()) return;
		const struct venice_p183_prefix *f = &c->f[i];
		/* As in the original INITHEX writer the length is metadata. */
		emit(VENICE_P181_INITHEX_MIN_F + i, f->dt_ms, f->bytes, f->wlen);
	}
}
#endif
