/* SPDX-License-Identifier: APSL-2.0 */
#ifndef VENICE_LIMIT_METER_H
#define VENICE_LIMIT_METER_H

/* Aggregate both channels of one drained run, before tail fade or padding.
 * Inputs/outputs are signed 16 bit after the pre-existing volume step.
 * Never retain PCM here. A full uint32_t run fits in uint64_t with the
 * existing sign-preserving limiter (|output-input| <= 32768). */
struct venice_limit_meter {
	uint64_t input_energy, error_energy;
	uint32_t frames, changed, largest, tail, high;
};

static inline void
venice_limit_meter_add(struct venice_limit_meter *m, int32_t l, int32_t r, int32_t a, int32_t b)
{
	if (m->frames == UINT32_MAX) return;
	++m->frames;
	m->input_energy += (uint64_t)(l*l) + (uint64_t)(r*r);
	if (l >= 32000 || l <= -32000 || r >= 32000 || r <= -32000) ++m->high;
	m->tail = (a || b) ? 0u : m->tail+1u;
	if (l == a && r == b) return;
	++m->changed;
	uint32_t dl = l > a ? (uint32_t)(l-a) : (uint32_t)(a-l);
	uint32_t dr = r > b ? (uint32_t)(r-b) : (uint32_t)(b-r);
	if (dl > m->largest) m->largest = dl;
	if (dr > m->largest) m->largest = dr;
	m->error_energy += (uint64_t)dl*dl + (uint64_t)dr*dr;
}
#endif
