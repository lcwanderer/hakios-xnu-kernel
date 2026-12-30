/* SPDX-License-Identifier: APSL-2.0 */
/* Read-only, bounded host-side PCIe training evidence. Only already mapped
 * GPIO inputs and the powered root-complex PARF and PHY status are sampled.
 * No commands, no polling of the endpoint, no console calls on this path. */
#ifndef VENICE_FIG_TRAIN_H
#define VENICE_FIG_TRAIN_H

struct venice_fig_train {
	uint32_t pre, post, first, last, changed, invalid, n, first_edge;
	uint32_t elbi_first, elbi_last, lctl_first, lctl_last;
	uint32_t lt_first, lt_last, phy_first, phy_last, cesta_first, cesta_last;
	uint32_t rc_samples, rc_invalid;
	bool ordered;
	uint32_t lt_ack, waits, dll_reads, dll_confirm, dll_disagree;
};

static inline uint32_t
venice_train_pin(vm_offset_t va, uint32_t mask, uint32_t *invalid)
{
	uint32_t io = va ? rd(va + 4u) : UINT32_MAX;
	if (io == UINT32_MAX) {
		*invalid |= mask;
		return 0u;
	}
	return (io & 1u) ? mask : 0u;
}

/* bit 0/1 PERST input/output, 2 CLKREQ, 3 SW_CTRL, 4 WSW, 5 WAKE,
 * 6 SOL, 7/8 SW data 0/1. The level is literal, including active-low lines. */
static inline uint32_t
venice_train_gpio(struct venice_fig_train *v, const struct venice_wifi_link_saved *s)
{
	uint32_t perst = s->perst_va ? rd(s->perst_va + 4u) : UINT32_MAX;
	if (perst == UINT32_MAX) {
		v->invalid |= 3u;
		perst = 0u;
	}
	uint32_t pins = perst & 3u;
	pins |= venice_train_pin(s->clkreq_va, 4u, &v->invalid);
	pins |= venice_train_pin(s->sw_va, 8u, &v->invalid);
	pins |= venice_train_pin(s->wsw_va, 16u, &v->invalid);
	pins |= venice_train_pin(s->wake_va, 32u, &v->invalid);
	pins |= venice_train_pin(s->sol_va, 64u, &v->invalid);
	pins |= venice_train_pin(s->d0_va, 128u, &v->invalid);
	pins |= venice_train_pin(s->d1_va, 256u, &v->invalid);
	return pins;
}

static inline void
venice_train_poll(struct venice_fig_train *v, const struct venice_wifi_link_saved *s,
    uint32_t elbi, uint32_t lctl, bool link_confirmed)
{
	if (!v || v->n >= 40u) return;
	uint32_t pins = venice_train_gpio(v, s);
	if (!v->n) {
		v->first = pins;
		v->elbi_first = elbi;
		v->lctl_first = lctl;
	} else if (v->last != pins) {
		if (!v->first_edge) v->first_edge = v->n + 1u;
		v->changed |= v->last ^ pins;
	}
	v->last = pins;
	v->elbi_last = elbi;
	v->lctl_last = lctl;
	v->n++;
	if (v->n != 1u && v->n != 40u && !link_confirmed) return;
	if (!s->power.active || !s->parf_active || !s->phy_active || !s->parf_va || !s->phy_va) {
		v->rc_invalid++;
		return;
	}
	uint32_t lt = rd(s->parf_va + VENICE_PARF_LTSSM);
	uint32_t phy = rd(s->phy_va + VENICE_PHY_STATUS_OFF);
	uint32_t cesta = rd(s->parf_va + VENICE_PARF_CLKREQ_CESTA);
	if (lt == UINT32_MAX || phy == UINT32_MAX || cesta == UINT32_MAX ||
	    elbi == UINT32_MAX || (lctl == UINT32_MAX &&
	    (!v->ordered || (elbi & VENICE_ELBI_XMLH_LINK_UP) != 0u))) v->rc_invalid++;
	if (v->n == 1u) {
		v->lt_first = lt;
		v->phy_first = phy;
		v->cesta_first = cesta;
	}
	v->lt_last = lt;
	v->phy_last = phy;
	v->cesta_last = cesta;
	v->rc_samples++;
}
#endif
