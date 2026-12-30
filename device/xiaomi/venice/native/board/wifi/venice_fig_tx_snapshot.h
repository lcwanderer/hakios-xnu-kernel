/* SPDX-License-Identifier: APSL-2.0 */
/* Include once in wifi.c just before venice_fig_res_wait_m4_comp().
 * Caller holds resident_lock over take, prints once after unlocking.
 * Default has no writes. Explicit P199 mode permits the driver's usual
 * window select + restore around register reads. No writes to any ring. */
#ifndef VENICE_FIG_TX_USE_P199_READ
#define VENICE_FIG_TX_USE_P199_READ 0
#endif
#include "venice_fig_release_check.h"
struct venice_fig_tx_snapshot {
    uint32_t gate, flags, th, tt, wh, wt, match;
    uint32_t wbm_all_hp[7], wbm_en_mask;
    bool wbm_all_valid;
};

/* Invalid/absent data never becomes a successful zero reading.
 * The optional tap reads only the configured SW2WBM HP/TP in this same window. */
static void __attribute__((noinline, minsize))
venice_fig_tx_snapshot_locked(struct venice_fig_tx_snapshot *out,struct fig_rel_sample *tap)
{
    struct venice_wifi_link_saved *s=venice_fig_resident.saved;
    *out=(struct venice_fig_tx_snapshot){0};
    if (!venice_fig_resident_is_active() || !s || !s->bhi_va ||
        !venice_fig_res_hw_alive_locked() || !venice_fig_dptx_is_ready() ||
        !venice_fig_dptx.st.ready || !venice_fig_dptx.dma_va ||
        venice_fig_dptx.dma_alloc_sz<VENICE_P197_TX_DMA_BYTES ||
        !venice_fig_dptx.dma_iova ||
        venice_fig_dptx.dma_iova>UINT64_MAX-VENICE_P197_TX_OFF_HP_WBM ||
        __atomic_load_n(&venice_fig_resident.rddm_captured,__ATOMIC_ACQUIRE)) return;
    out->gate=1u;
    uint32_t ep=venice_fig_resident.wmi_ep;
    if (ep>=9u) return;
    out->flags=venice_fig_resident.ep_credits[ep]?1u:0u;
    uint32_t m=rd(s->mhi_bar_va+VENICE_MHI_STATUS);
    if (m==UINT32_MAX) return;
    out->flags|=2u;
    uint32_t state=(m>>VENICE_MHI_STATUS_MHISTATE_SHIFT)&VENICE_MHI_STATUS_MHISTATE_MASK;
    if ((m&VENICE_P206_MHI_STATUS_SYSERR) || state==VENICE_MHI_STATE_SYS_ERR) {
        out->flags|=4u; out->gate=2u; return;
    }
    if (state!=VENICE_MHI_STATE_M0) { out->flags|=1024u; out->gate=2u; return; }
    uint32_t e=rd(s->bhi_va+VENICE_BHI_EXECENV);
    if (e==UINT32_MAX) return;
    if (e!=VENICE_P206_BHI_EXECENV_MISSION) { out->gate=2u; return; }
    out->flags|=8u;
    uint32_t d=rd(s->bhi_va+VENICE_BHI_ERRDBG2);
    if (d==UINT32_MAX) return;
    if (!venice_p207_bhi_fw_alive(e,m,d)) { out->flags|=16u; out->gate=2u; return; }
    out->gate=3u;
    const uint32_t orig=rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG);
    const uint32_t regs[]={
        VENICE_P197_TCL_DATA0_REG1+VENICE_P197_SRNG_HP,
        VENICE_P197_TCL_DATA0_REG1+VENICE_P197_SRNG_TP,
        VENICE_P197_WBM_REL0_REG1+VENICE_P197_SRNG_HP,
        VENICE_P197_WBM_REL0_REG1+VENICE_P197_SRNG_TP,
        VENICE_P197_TCL_DATA0_REG0+VENICE_P197_SRNG_MISC,
        VENICE_P197_WBM_REL0_REG0+VENICE_P197_SRNG_MISC,
        VENICE_P197_WBM_REL0_REG0+VENICE_P197_SRNG_DST_HP_ADDR_LSB,
        VENICE_P197_WBM_REL0_REG0+VENICE_P197_SRNG_DST_HP_ADDR_MSB,
    };
    uint32_t v[8]={0};
    for (unsigned i=0u;i<8u;i++) {
        uint32_t win=0u,off=0u;
        if (!venice_p199_bar_win_xlate(regs[i],s->mhi_win_sz,&win,&off)) return;
        if (orig!=win) {
#if VENICE_FIG_TX_USE_P199_READ
            if (orig!=VENICE_FIG_CE_WIN_VAL) return;
            out->flags|=32u;
            if (i==7u && tap && fig_rel_owned(s)) {
                /* Same final P199 transaction. The tap runs only in the already
                 * selected UMAC aperture, before P199 restores the original CE. */
                struct fig_rel_tap ctx={s,(uintptr_t)s->mhi_win_va+off,tap};
                if (!venice_p199_umac_rd32((uintptr_t)s->mhi_bar_va,(uintptr_t)s->mhi_win_va,
                    s->mhi_win_sz,regs[i],&v[i],fig_rel_read,venice_fig_p199_wr32_cb,&ctx)) {
                    out->gate=4u; return;
                }
            } else if (!venice_fig_umac_rd32_locked(s,regs[i],&v[i])) { out->gate=4u; return; }
#else
            return;
#endif
        } else {
            v[i]=rd(s->mhi_win_va+off);
            if (i==7u && tap && v[i]!=UINT32_MAX) fig_rel_selected(s,tap);
        }
        if (v[i]==UINT32_MAX || rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=orig) {
            out->gate=4u;
            return;
        }
    }
    if (v[0]>=VENICE_P197_TCL_RING_WORDS || v[1]>=VENICE_P197_TCL_RING_WORDS ||
        v[2]>=VENICE_P197_WBM_RING_WORDS || v[3]>=VENICE_P197_WBM_RING_WORDS ||
        v[0]%VENICE_P197_TCL_DATA_ESZ_DW || v[1]%VENICE_P197_TCL_DATA_ESZ_DW ||
        v[2]%VENICE_P197_WBM_REL_ESZ_DW || v[3]%VENICE_P197_WBM_REL_ESZ_DW) {
        out->gate=5u;
        return;
    }
    out->gate=6u;
    out->th=v[0]; out->tt=v[1]; out->wh=v[2]; out->wt=v[3];
    if (v[4]&VENICE_P197_SRNG_MISC_ENABLE) out->flags|=64u;
    if (v[4]&VENICE_P197_SRNG_MISC_INIT_DONE) out->flags|=128u;
    if (v[5]&VENICE_P197_SRNG_MISC_ENABLE) out->flags|=256u;
    if (v[5]&VENICE_P197_SRNG_MISC_INIT_DONE) out->flags|=512u;
    if (v[0]==venice_fig_dptx.st.tcl_hp_dw) out->match|=1u;
    if (v[1]==venice_fig_dptx.st.tcl_tp_dw) out->match|=2u;
    if (v[2]==venice_fig_resident.j234.wbm_hp) out->match|=4u;
    if (v[3]==venice_fig_dptx.st.wbm_tp_dw) out->match|=8u;
    if ((((uint64_t)v[7]<<32)|v[6])==
        venice_fig_dptx.dma_iova+VENICE_P197_TX_OFF_HP_WBM) out->match|=16u;
    /* Pure read-only all-7 WBM2SW_RELEASE[0..6] HW HP & enable mask snapshot. */
    bool wbm_ok=true;
    uint32_t en_mask=0u;
    for (unsigned k=0u;k<7u && wbm_ok;k++) {
        uint32_t r_hp=VENICE_P197_WBM_REL0_REG1+VENICE_P197_SRNG_HP+k*8u;
        uint32_t r_mc=VENICE_P197_WBM_REL0_REG0+VENICE_P197_SRNG_MISC+k*0x78u;
        uint32_t hv=0u,mv=0u,win=0u,off=0u;
        if (!venice_p199_bar_win_xlate(r_hp,s->mhi_win_sz,&win,&off)) { wbm_ok=false; break; }
        if (orig!=win) {
#if VENICE_FIG_TX_USE_P199_READ
            if (orig!=VENICE_FIG_CE_WIN_VAL || !venice_fig_umac_rd32_locked(s,r_hp,&hv)) { wbm_ok=false; break; }
#else
            wbm_ok=false; break;
#endif
        } else {
            hv=rd(s->mhi_win_va+off);
        }
        if (hv==UINT32_MAX || rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=orig) { wbm_ok=false; break; }
        if (!venice_p199_bar_win_xlate(r_mc,s->mhi_win_sz,&win,&off)) { wbm_ok=false; break; }
        if (orig!=win) {
#if VENICE_FIG_TX_USE_P199_READ
            if (orig!=VENICE_FIG_CE_WIN_VAL || !venice_fig_umac_rd32_locked(s,r_mc,&mv)) { wbm_ok=false; break; }
#else
            wbm_ok=false; break;
#endif
        } else {
            mv=rd(s->mhi_win_va+off);
        }
        if (mv==UINT32_MAX || rd(s->mhi_bar_va+VENICE_P199_BAR_WIN_REG)!=orig) { wbm_ok=false; break; }
        out->wbm_all_hp[k]=hv;
        if (mv&VENICE_P197_SRNG_MISC_ENABLE) en_mask|=(1u<<k);
    }
    out->wbm_en_mask=en_mask;
    out->wbm_all_valid=wbm_ok;
}
static inline void
venice_fig_tx_snapshot_emit(const struct venice_fig_tx_snapshot *p)
{
    if (p->gate!=6u) {
        tell("VENICE-WIFI6-JWB0: g=%u f=%u\n",p->gate,p->flags);
        return;
    }
    tell("VENICE-WIFI6-JWB0: g=%u f=%u th=%u tt=%u wh=%u wt=%u eq=%u\n",
        p->gate,p->flags,p->th,p->tt,p->wh,p->wt,p->match);
    if (p->wbm_all_valid) {
        tell("VENICE-WIFI6-WBM251: hp=%u,%u,%u,%u,%u,%u,%u en=0x%x\n",
            p->wbm_all_hp[0],p->wbm_all_hp[1],p->wbm_all_hp[2],p->wbm_all_hp[3],
            p->wbm_all_hp[4],p->wbm_all_hp[5],p->wbm_all_hp[6],p->wbm_en_mask);
    }
}
