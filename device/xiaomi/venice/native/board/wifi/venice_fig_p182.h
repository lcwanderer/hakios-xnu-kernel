/* SPDX-License-Identifier: APSL-2.0 */
/* The p180 path owns its own p173 retained votes. It never claims an
 * ordinary Bluetooth handoff. Only rejoin the established training policy
 * after a complete, clean first pass and a full seven-resource receipt. */
#ifndef VENICE_FIG_P182_H
#define VENICE_FIG_P182_H
static inline bool
venice_p182_complete_hold(const struct venice_p173_held *h)
{
	if (!h || !h->ran || !h->active || !h->rsc_va || !h->tcs_offset ||
	    h->keep_mask != VENICE_P173_MASK || h->held_mask != VENICE_P173_MASK ||
	    h->dropped_mask || h->vrm_mask != venice_p173_vrm_bits(VENICE_P173_MASK) ||
	    !h->rf_clk_addr || !h->vrm_l6k_addr || h->rf_clk_addr == h->vrm_l6k_addr)
		return false;
	/* The six VRM entries include WLAN-only L3K, already released.
	 * It must not name one of the resources still retained. */
	for (unsigned i=1u; i<=6u; i++) {
		uint32_t address=h->vrm_addrs[i];
		if (!address || address == h->rf_clk_addr || address == h->vrm_l6k_addr) return false;
		for (unsigned j=1u; j<i; j++) if (address==h->vrm_addrs[j]) return false;
	}
	return true;
}

static inline bool
venice_p182_restore_order(struct venice_wifi_bhi_ops *o, const struct venice_cbc_clock *first,
    bool clean, bool bt_owned, bool default_trace, uint32_t flags, uint32_t p172, uint32_t p173)
{
	if (!o || !first || !clean || bt_owned || !default_trace || flags!=VENICE_P180_KEEP_BT ||
	    p172 || p173 || !o->fig || !o->stock_cx || !o->fig_guard || !o->should_stop ||
	    !o->train || !o->cbc_clock || o->cbc_clock==first || o->p180_pass!=2u ||
	    o->p171_flags || o->p172_flags || o->p180_keep_bt || o->p180_bten_allow ||
	    o->p175_bten_allow || !o->p180_rearm_wlen || !venice_p182_complete_hold(o->p173_held) ||
	    (o->vrm_cfg!=25u && o->vrm_cfg!=31u) || !(o->bhi_flags & VENICE_WIFI_OPT_KEEP_WLEN) ||
	    o->cbc_wlan_edge || o->cbc_pre_perst_wait || o->cbc_board_perst ||
	    first->handed || !first->cal || first->cal>first->off_req || first->off_req>first->off_end ||
	    first->off_end>first->down_rst || first->down_rst>first->down_cx ||
	    first->down_cx>first->down_sol || first->down_sol>first->down_ref ||
	    first->down_ref>first->begin[8] || first->begin[8]>first->end[8] ||
	    first->end[8]>first->exit || first->exit>first->gap_start || first->gap_start>first->gap_end ||
	    first->observed!=0x100u || first->ok!=0x100u || first->full_ok!=0x100u)
		return false;
	/* No p171/p172 experiments, HCI traffic, resets, retries or votes here.
	 * Never change the owner. The existing pin, readiness and cancellation
	 * predicates must still pass on fresh reads from the second probe. */
	o->p182_retained_order = true;
	o->cbc_wlan_edge = true;
	o->cbc_pre_perst_wait = true;
	o->cbc_board_perst = true;
	return true;
}

static inline bool
venice_p182_vrm_for_bias(const struct venice_wifi_link_saved *s,
    const struct venice_wifi_bhi_ops *o)
{
	return s->vrm_cfg == 31u || (s->vrm_cfg == 25u && o->vrm_cfg == 25u &&
	    o->p182_retained_order && o->p180_rearm_wlen && o->p180_pass==2u &&
	    s->p180_rearm_wlen && s->p180_pass==2u && s->p173_held==o->p173_held &&
	    venice_p182_complete_hold(o->p173_held));
}
#endif
