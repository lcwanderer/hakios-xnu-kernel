/* SPDX-License-Identifier: APSL-2.0 */
/* Same device, single normal CBC worker. cnss2.ko 0x11b5c..0x11ba8
 * waits 100 ms after bus shutdown. The conditional BT_EN delay at
 * 0x2c0b8 is a separate path for 0x1102/0x1103, unrelated to this gap.
 * Never alter the validated GPIO7 edge or the clock/reset ordering. */
#ifndef VENICE_FIG_GAP_H
#define VENICE_FIG_GAP_H
static inline unsigned
venice_cbc_gap_ms(const struct venice_wifi_link_saved *s, const struct venice_cbc_clock *c,
    bool closed, bool owned, bool cancelled)
{
	if (!s || !c || !closed || !owned || cancelled || s->cbc_clock != c ||
	    !s->cbc_held || !s->did_teardown || s->active || s->cbc_rearmed || s->qrtr_timeout ||
	    !__atomic_load_n(&s->endpoint_retired, __ATOMIC_ACQUIRE) ||
	    s->bhi5_teardown_mismatch || !s->keep_wlen || !s->wlan_en_kept ||
	    s->wlan_en_modified || !s->cbc_rsc_match || !s->qmp_ok ||
	    s->vrm_voted_mask || s->bcm_voted_mask || s->vrm_l6k_voted || s->rf_clk_voted)
		return 150u;
	const struct venice_qmp_audit *q = &s->qmp_audit;
	if (!q->stock || !q->fig_board || !q->managed || q->failure || q->retained ||
	    !q->perst_low || !q->sol_low || !q->collapse_done || q->outstanding ||
	    q->unvote_error || q->wlan_error || q->wlan_release_error ||
	    q->published != 16u || q->cleared != 16u || !q->dyn_init_done || !q->dyn_cpr_done ||
	    !c->bt_ready || c->keep_trace_wait || c->observed != 0x100u ||
	    c->ok != 0x100u || c->full_ok != 0x100u ||
	    !c->cal || c->cal > c->off_req || c->off_req > c->off_end ||
	    c->off_end > c->down_rst || c->down_rst > c->down_cx || c->down_cx > c->down_sol ||
	    c->down_sol > c->down_ref || c->down_ref > c->handed || c->handed > c->exit)
		return 150u;
	return 100u;
}
#endif
