/* SPDX-License-Identifier: APSL-2.0 */
/* Passive SW2WBM inspection inside the last existing JWB0 window.
 * Caller owns resident_lock. No new window or producer/consumer write. */
#ifndef VENICE_FIG_RELEASE_CHECK_H
#define VENICE_FIG_RELEASE_CHECK_H
struct fig_rel_sample {
    uint32_t hp, tp, local, shadow;
    bool physical, synced;
    uint32_t idle_head,idle_tail;
    bool idle_valid;
    struct fig255_sw_diag sw255;
};
_Static_assert(VENICE_P209_SW2WBM_REG1==0x00a37010u &&
    VENICE_P197_SRNG_HP==0u && VENICE_P197_SRNG_TP==4u &&
    VENICE_P209_SW2WBM_WORDS==2048u && VENICE_P209_SW2WBM_ESZ_DW==4u,
    "Fig SW2WBM release only");
_Static_assert(VENICE_P209_OFF_TP_SW2WBM%64u==0u &&
    VENICE_P209_OFF_TP_SW2WBM+64u<=VENICE_P209_TX_DMA_BYTES,"dedicated writeback line");

static inline bool
fig_rel_owned(struct venice_wifi_link_saved *s)
{
    return s && s==venice_fig_resident.saved && venice_fig_resident_is_active() &&
        !venice_wifi_defer_should_stop() && venice_fig_res_hw_alive_locked() &&
        !s->ipcr_bar_lost && !s->ipcr_ep_lost && s->mhi_bar_va && s->mhi_win_va &&
        venice_fig_dptx_is_ready() && venice_fig_dptx.st.ready &&
        venice_fig_dptx.sw2wbm_ready && venice_fig_dptx.dma_va &&
        venice_fig_dptx.dma_alloc_sz>=VENICE_P209_TX_DMA_BYTES &&
        !__atomic_load_n(&venice_fig_resident.rddm_captured,__ATOMIC_ACQUIRE);
}
/* Called only for a successful read of JWB0's last whitelisted register.
 * Keep results private until the outer P199 restore and JWB0 checks pass. */
static void __attribute__((noinline,minsize))
fig_rel_selected(struct venice_wifi_link_saved *s,struct fig_rel_sample *r)
{
    uint32_t win=0u, wh=0u, wt=0u, last=0u, h=0u, t=0u;
    if (!r || !fig_rel_owned(s) ||
        !venice_p199_bar_win_xlate(VENICE_P197_WBM_REL0_REG0+VENICE_P197_SRNG_DST_HP_ADDR_MSB,
            s->mhi_win_sz,&win,&last) ||
        !venice_p199_bar_win_xlate(VENICE_P209_SW2WBM_REG1+VENICE_P197_SRNG_HP,
            s->mhi_win_sz,&wh,&h) ||
        !venice_p199_bar_win_xlate(VENICE_P209_SW2WBM_REG1+VENICE_P197_SRNG_TP,
            s->mhi_win_sz,&wt,&t) || win!=wh || win!=wt ||
        rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=win) return;
    const uint32_t hp=rd(s->mhi_win_va+h);
    if (hp>=VENICE_P209_SW2WBM_WORDS || hp%VENICE_P209_SW2WBM_ESZ_DW ||
        !fig_rel_owned(s) || rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=win) return;
    const uint32_t tp=rd(s->mhi_win_va+t);
    if (tp>=VENICE_P209_SW2WBM_WORDS || tp%VENICE_P209_SW2WBM_ESZ_DW ||
        !fig_rel_owned(s) || rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=win) return;
    r->hp=hp; r->tp=tp; r->physical=true;
    /* The same HP and TP locations used at host-owned initialization.
     * No idle TP writeback registers or unused shadow memory are touched. */
    if (!venice_fig_dptx.idle_host_ready || !fig_rel_owned(s) ||
        !venice_p199_bar_win_xlate(VENICE_P209_WBM_IDLE_REG1+VENICE_P197_SRNG_HP,
            s->mhi_win_sz,&wh,&h) ||
        !venice_p199_bar_win_xlate(VENICE_P209_WBM_IDLE_REG1+VENICE_P197_SRNG_TP,
            s->mhi_win_sz,&wt,&t) || win!=wh || win!=wt ||
        rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=win) return;
    uint32_t ih=rd(s->mhi_win_va+h);
    if (ih>=VENICE_P209_WBM_IDLE_WORDS || (ih&1u) || !fig_rel_owned(s) ||
        rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=win) return;
    uint32_t it=rd(s->mhi_win_va+t);
    if (it>=VENICE_P209_WBM_IDLE_WORDS || (it&1u) || !fig_rel_owned(s) ||
        rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=win) return;
    r->idle_head=ih;r->idle_tail=it;r->idle_valid=true;
    uint32_t sw_offs[5]={
        VENICE_P197_SRNG_BASE_LSB,
        VENICE_P197_SRNG_BASE_MSB_SIZE,
        V253_SRNG_DST_AVAIL_WORDS,
        VENICE_P197_SRNG_MISC,
        VENICE_P197_SRNG_SRC_TP_ADDR_LSB,
    };
    uint32_t sw_vals[5]={0u};
    for (unsigned k=0u;k<5u;k++) {
        uint32_t w=0u, o=0u;
        if (!fig_rel_owned(s) ||
            !venice_p199_bar_win_xlate(VENICE_P209_SW2WBM_REG0+sw_offs[k],
                s->mhi_win_sz,&w,&o) ||
            w!=win || rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=win) return;
        sw_vals[k]=rd(s->mhi_win_va+o);
        if (rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=win) return;
    }
    uint64_t sr_iova=venice_fig_dptx.dma_iova+VENICE_P209_OFF_SW2WBM_RING;
    uint64_t stp_iova=venice_fig_dptx.dma_iova+VENICE_P209_OFF_TP_SW2WBM;
    uint32_t want_msb_sz=(uint32_t)((sr_iova>>32)&0xffULL)|(VENICE_P209_SW2WBM_WORDS<<8);
    r->sw255=fig255_sw_classify(sw_vals[0],sw_vals[1],sw_vals[2],sw_vals[3],sw_vals[4],
        (uint32_t)(sr_iova&0xffffffffULL),want_msb_sz,(uint32_t)(stp_iova&0xffffffffULL));
}
#if VENICE_FIG_TX_USE_P199_READ
struct fig_rel_tap {
    struct venice_wifi_link_saved *s;
    uintptr_t last;
    struct fig_rel_sample *sample;
};
static uint32_t
fig_rel_read(void *arg,uintptr_t va)
{
    struct fig_rel_tap *t=(struct fig_rel_tap *)arg;
    uint32_t v=venice_fig_p199_rd32_cb(NULL,va);
    if (va==t->last && v!=UINT32_MAX)
        fig_rel_selected(t->s,t->sample);
    return v;
}
#endif
static inline void
fig_rel_emit(const struct fig_rel_sample *r,uint32_t gate)
{
    if (gate!=6u || !r->physical || !r->synced) return;
    tell("VENICE-WIFI6-SWREG: hp=%u tp=%u host=%u dma=%u d=%u\n",
        r->hp,r->tp,r->local,r->shadow,fig244_pending(r->hp,r->tp));
    if (r->idle_valid) {
        tell("VENICE-WIFI6-IDLE250: hp=%u tp=%u free=%u\n",r->idle_head,r->idle_tail,
            ((r->idle_head-r->idle_tail)&(VENICE_P209_WBM_IDLE_WORDS-1u))/VENICE_P209_WBM_IDLE_ESZ_DW);
    }
    if (r->sw255.valid) {
        tell("VENICE-WIFI6-SW255: en=%u init=%u base=%u sz=%u tp=%u mlo=0x%x av=%u\n",
            r->sw255.en?1u:0u,r->sw255.init?1u:0u,r->sw255.base_ok?1u:0u,
            r->sw255.sz_ok?1u:0u,r->sw255.tp_ok?1u:0u,
            (unsigned)r->sw255.misc_lo,(unsigned)r->sw255.avail);
    }
}
#endif
