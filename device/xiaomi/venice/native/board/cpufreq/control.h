/* SPDX-License-Identifier: APSL-2.0 */
/* One worker owns all runtime LEVEL_SETs. IRQ and UI producers only publish timestamps. */
#include "venice_amp_clpc.c"
extern int venice_ddr_cooperate(unsigned phase);
#ifdef VENICE_DVFS_GPU
extern int venice_gpu_cooperate(unsigned phase);
#else
static int venice_gpu_cooperate(unsigned phase){(void)phase;return -45;}
#endif
static bool dv_stopped(void){return __atomic_load_n(&dv.stop,__ATOMIC_ACQUIRE)!=0;}
static int dv_heat(uint64_t now)
{
    uint64_t h=__atomic_load_n(&dv.heat,__ATOMIC_ACQUIRE), at=h>>24;
    int temp=(int)(h&4095),trip=(int)((h>>12)&4095);
    if(!at || now/1000<at || now/1000-at>2100)return -1;
    return temp>=trip ? 3 : temp>=trip-80 ? 2 : temp>=trip-120 ? 1 : 0;
}
/* Direct t_dc thermal classification for dv=2:
 *   stale/missing -> -1 (clamps strictly down to dv_cool)
 *   < 72.0 C (720) -> 0 (working curve; <=400ms burst gated strictly on < 70.0 C)
 *   >= 72.0 C      -> 1 (moderate sustained dv2_heat1_cap, no burst)
 *   >= 78.0 C      -> 2 (clamp dv_cool + VENICE_AMP_EDGE_THERMAL)
 *   >= 84.0 C      -> 3 (hard dv_cool + VENICE_AMP_EDGE_THERMAL)
 */
static int dv_heat_v2(uint64_t now, int *t_dc_out)
{
    uint64_t h=__atomic_load_n(&dv.heat,__ATOMIC_ACQUIRE), at=h>>24;
    int temp=(int)(h&4095);
    if(!at || now/1000<at || now/1000-at>2100){
        if(t_dc_out)*t_dc_out=-1;
        return -1;
    }
    if(t_dc_out)*t_dc_out=temp;
    return temp>=dv2_heat3_dc ? 3 : temp>=dv2_heat2_dc ? 2 : temp>=dv2_heat1_dc ? 1 : 0;
}
static bool dv_limits(unsigned d)
{
    uint32_t lim[2]={0};unsigned words=0;
    dv.limits_checks++;
    return !scmi_xfer(SCMI_PERF_LIMITS_GET,&d,1,lim,2,&words) && words==2 &&
        lim[0]==scmi_lim_orig0[d] && lim[1]==scmi_lim_orig1[d];
}
/* Dynamic FW limit tracker for dv=2: narrows [eff_min, eff_max] inside [scmi_min, scmi_max].
 * Never latches venice_dvfs_stop() when Qualcomm LMH/thermal FW tightens SCMI_PERF_LIMITS. */
static bool dv_read_limits(unsigned d, uint32_t *eff_min_out, uint32_t *eff_max_out, bool *changed_out)
{
    uint32_t lim[2]={0}, lmin=0, lmax=0;
    unsigned words=0;
    dv.limits_checks++;
    int rc=scmi_xfer(SCMI_PERF_LIMITS_GET,&d,1,lim,2,&words);
    if(rc!=0 || words!=2){
        dv.lim_errs++;
        if(eff_min_out)*eff_min_out=dv.eff_min[d];
        if(eff_max_out)*eff_max_out=dv.eff_max[d];
        if(changed_out)*changed_out=false;
        return false;
    }
    venice_scmi_normalize_limits(lim[0],lim[1],&lmin,&lmax);
    if(lmin<scmi_min[d])lmin=scmi_min[d];
    if(lmax>scmi_max[d])lmax=scmi_max[d];
    if(lmin>lmax){
        dv.lim_errs++;
        if(eff_min_out)*eff_min_out=dv.eff_min[d];
        if(eff_max_out)*eff_max_out=dv.eff_max[d];
        if(changed_out)*changed_out=false;
        return false;
    }
    bool changed=(lim[0]!=scmi_lim_orig0[d] || lim[1]!=scmi_lim_orig1[d]);
    bool moved=(lmin!=dv.eff_min[d] || lmax!=dv.eff_max[d]);
    dv.eff_min[d]=lmin;
    dv.eff_max[d]=lmax;
    if(changed && moved){
        dv.lim_clamps++;
        if(dv.lim_log_cnt<24u){
            tell("VENICE-DV2-LIM: d=%u orig=%u..%u live=%u..%u raw=%u,%u\n",
                d,scmi_min[d],scmi_max[d],lmin,lmax,lim[0],lim[1]);
            dv.lim_log_cnt++;
        }
    }
    if(eff_min_out)*eff_min_out=lmin;
    if(eff_max_out)*eff_max_out=lmax;
    if(changed_out)*changed_out=changed;
    return true;
}
static inline unsigned dv_clamp_u(unsigned val, unsigned lo, unsigned hi)
{
    if(lo>hi)return val;
    if(val<lo)return lo;
    if(val>hi)return hi;
    return val;
}
static bool dv_level(unsigned d,unsigned idx,unsigned phase,bool restore)
{
    unsigned words=0, before=UINT32_MAX, after=UINT32_MAX;
    uint32_t req[2]={d,idx};int rc=-1;
    uint32_t smode=__atomic_load_n(&dv.sleep_mode,__ATOMIC_ACQUIRE);
    unsigned max_allowed=(smode==(uint32_t)HAKIOS_PM_CPU_DEEP_IDLE)?dv_deep_idle[d]:dv_cool[d];
    if(!scmi_can_set[d] || idx<scmi_min[d] || idx>scmi_max[d] ||
       (!restore && (idx<dv_fast[d] || idx>max_allowed)))return false;
    if(!dv_limits(d) || !scmi_get_level(d,&before))return false;
    if(!restore && before!=scmi_now[d])return false;
    if(!restore && idx<before){
        int heat=dv_heat(now_us());
        if(heat<0 || heat>=2 || (heat && idx<dv_sustain[d]))return true;
    }
    if(!restore && dv_stopped())return false;
    if(before!=idx){
        dv.dirty|=1u<<d;
        rc=scmi_xfer(SCMI_PERF_LEVEL_SET,req,2,NULL,0,&words);
        dv.sets++;dv.changes[d]++;
        if(!rc && scmi_get_level(d,&after) && after!=idx && (restore || !dv_stopped())){
            /* One delayed GET for documented d1 settling. Never repeat SET. */
            if(restore)spin_us(100);else sleep_ms(1);
            if(!scmi_get_level(d,&after))after=UINT32_MAX;
        }
    }else{after=idx;rc=0;}
    dv.checks++;
    if(!rc && after==idx){
        scmi_now[d]=idx;
        if(idx==scmi_found[d])dv.dirty&=~(1u<<d);
    }
    if(restore || rc || after!=idx || dv.printed<18 || (phase==2 && dv.printed<48)){
        tell("VENICE-DV-LEVEL: t=%llu p=%u d=%u prev=%u req=%u got=%u rc=%d khz=%u restore=%u\n",
            now_us(),phase,d,before,idx,after,rc,fc_khz[d][idx],restore);
        dv.printed++;
    }
    return !rc && after==idx;
}

static bool dv_level_v2(unsigned d,unsigned idx,unsigned phase,bool restore)
{
    unsigned words=0, before=scmi_now[d], after=UINT32_MAX, orig_req=idx;
    uint32_t eff_min=dv.eff_min[d], eff_max=dv.eff_max[d];
    bool lim_changed=false;
    int rc=-1;
    bool used_fc=false;
    uint32_t smode=__atomic_load_n(&dv.sleep_mode,__ATOMIC_ACQUIRE);
    unsigned max_allowed=(smode==(uint32_t)HAKIOS_PM_CPU_DEEP_IDLE)?dv_deep_idle[d]:dv_cool[d];
    if(!scmi_can_set[d])return false;

    /* Clamp dynamically into live FW limits (never abort restore on limit mismatch/error). */
    bool need_limits=restore || !dv.fc_set_ok[d] || idx<dv2_sust[d];
    if(need_limits){
        bool lim_ok=dv_read_limits(d,&eff_min,&eff_max,&lim_changed);
        if(!lim_ok && !restore){
            /* On transient LIMITS_GET error while running, refuse boosting into burst OPPs. */
            if(idx<dv2_sust[d])idx=dv2_sust[d];
        }
    }
    if(eff_min<scmi_min[d] || eff_max>scmi_max[d] || eff_min>eff_max){
        eff_min=scmi_min[d];
        eff_max=scmi_max[d];
    }
    idx=dv_clamp_u(idx,eff_min,eff_max);
    if(!restore && idx>max_allowed)idx=max_allowed;
    if(idx<scmi_min[d] || idx>scmi_max[d])return false;

    /* Re-verify live thermal ceiling before ANY speedup (lower index = faster clock). */
    if(!restore && idx<scmi_now[d]){
        int live_dc=-1;
        int heat=dv_heat_v2(now_us(),&live_dc);
        if(heat<0 || heat>=2){
            if(idx<dv_cool[d])return true;
        }else if(heat==1 && idx<dv2_heat1_cap[d]){
            return true;
        }else if(idx<dv2_sust[d] && (live_dc<0 || live_dc>=dv2_turbo_max_dc || !dv.turbo_active)){
            return true;
        }
    }
    if(!restore && dv_stopped())return false;

    uint32_t req[2]={d,idx};
    if(before!=idx){
        dv.dirty|=1u<<d;
        if(dv.fc_set_ok[d] && scmi_fc_set_va[d]!=0){
            used_fc=scmi_fc_write_level(d,idx);
            if(used_fc){
                scmi_fc_used[d]=true;
                rc=0;
                dv.fc_sets++;
            }
        }
        if(!used_fc){
            if(!restore){
                if(!scmi_get_level(d,&before))return false;
                if(before!=scmi_now[d])scmi_now[d]=before;
            }
            rc=scmi_xfer(SCMI_PERF_LEVEL_SET,req,2,NULL,0,&words);
            dv.mbox_sets++;
        }
        dv.sets++;dv.changes[d]++;
        if(!rc){
            if(used_fc && dv.fc_get_ok[d] && scmi_fc_get_va[d]!=0){
                for(unsigned s=0;s<128u;s++){
                    after=rd(scmi_fc_get_va[d]);
                    if(after==idx){dv.fc_gets++;break;}
                    spin_us(1);
                }
            }
            if(after!=idx){
                if(scmi_get_level(d,&after) && after!=idx && (restore || !dv_stopped())){
                    if(restore)spin_us(100);else sleep_ms(1);
                    if(!scmi_get_level(d,&after))after=UINT32_MAX;
                }
            }
            if(used_fc && after!=idx){
                /* Safe fallback: disable FC for this domain after mailbox verify, then retry once. */
                dv.fc_set_ok[d]=false;
                dv.fc_fallbacks++;
                tell("VENICE-DV2-FC-FALLBACK: d=%u req=%u got=%u prev=%u restore=%u\n",
                    d,idx,after,before,restore);
                if((restore || after==before) && (restore || !dv_stopped())){
                    rc=scmi_xfer(SCMI_PERF_LEVEL_SET,req,2,NULL,0,&words);
                    dv.mbox_sets++;
                    if(!rc && scmi_get_level(d,&after) && after!=idx && (restore || !dv_stopped())){
                        if(restore)spin_us(100);else sleep_ms(1);
                        if(!scmi_get_level(d,&after))after=UINT32_MAX;
                    }
                }
            }
        }
    }else{after=idx;rc=0;}
    dv.checks++;
    if(!rc && after==idx){
        scmi_now[d]=idx;
        if(idx==scmi_found[d] || restore){
            if(restore && idx!=orig_req)dv.restore_clamped++;
            dv.dirty&=~(1u<<d);
            scmi_fc_used[d]=false;
        }
    }
    if(restore || rc || after!=idx || dv.printed<18 || (phase==2 && dv.printed<48)){
        tell("VENICE-DV-LEVEL: t=%llu p=%u d=%u prev=%u req=%u got=%u rc=%d khz=%u restore=%u fc=%u\n",
            now_us(),phase,d,before,idx,after,rc,fc_khz[d][idx],restore,used_fc?1u:0u);
        dv.printed++;
    }
    return !rc && after==idx;
}

/* Guarantee CPUs are NEVER stranded at high clocks if dv=2 stops on any fatal error. */
static void dv_failsafe_downscale(unsigned reason)
{
    if(dv.failsafe_active)return;
    dv.failsafe_active=true;
    dv.turbo_active=false;
    venice_amp_clpc_set_edge_mode(&dv.amp,VENICE_AMP_EDGE_THERMAL);
    tell("VENICE-DV2-FAILSAFE: reason=%u downscaling all domains to cool\n",reason);
    for(unsigned d=0;d<3;d++){
        if(!scmi_can_set[d])continue;
        unsigned cool=dv_clamp_u(dv_cool[d],scmi_min[d],scmi_max[d]);
        if(scmi_now[d]<cool){
            (void)dv_level_v2(d,cool,0u,true);
        }
    }
}

/* Opt-in, worker-owned DDR-only classifier. Never a CPU/GPU/voltage target.
 * A frame OR touch notification increments dv_frame_count. A 120 Hz stream
 * can repeatedly generate one hint per 8/16 ms poll. Qualify three distinct
 * polls within one 50 ms DCVS period of one another. Use the existing LOAD
 * profile only. A single hint after a gap cannot extend a previous run.
 */
#define DV_FG_GAP_US UINT64_C(50000)
#define DV_FG_HOLD_US UINT64_C(256000) /* exceeds ddr_v3 250 ms down dwell */
struct dv_frame_gate {
    uint64_t last, qualified, promoted;
    unsigned count, extensions, load_calls, idle_calls, rechecks, errors;
    bool enabled, active;
};
static struct dv_frame_gate dv_fg;

static void
dv_fg_reset_window(struct dv_frame_gate *g)
{
    g->last = g->qualified = 0;
    g->count = 0;
}

/* CPU phase, turbo, clock limits and GPU cooperation are entirely untouched.
 * When thermal loss cancels an early LOAD, offer one bounded re-check after
 * the existing DDR driver's downvote hysteresis, even if CPU phase is flat. */
static bool
dv_fg_request(struct dv_frame_gate *g, uint64_t t, unsigned frames, unsigned phase,
              bool phase_changed, bool cool, unsigned *ddr_phase)
{
    *ddr_phase = phase;
    if (!g->enabled) return phase_changed;
    if (!cool || !t || t < g->last || t < g->qualified || t < g->promoted) {
        dv_fg_reset_window(g);
        if (t < g->promoted) g->promoted = 0;
    } else if (frames) {
        if (!g->last || t - g->last > DV_FG_GAP_US) g->count = 1;
        else if (t != g->last && g->count < 3u) ++g->count;
        g->last = t;
        if (g->count == 3u) g->qualified = t;
    }
    bool lift = phase == 0u && cool && g->qualified && t >= g->qualified &&
                t - g->qualified < DV_FG_HOLD_US;
    bool changed = lift != g->active;
    bool recheck = false;
    if (lift) {
        *ddr_phase = 1u;
        ++g->extensions;
        if (!g->active) g->promoted = t;
    } else if (phase == 2u) {
        g->promoted = 0;
    } else if (!phase && g->promoted && t >= g->promoted && t - g->promoted >= DV_FG_HOLD_US) {
        recheck = !changed && !phase_changed;
        g->promoted = 0;
    }
    if (recheck) ++g->rechecks;
    if (lift && (phase_changed || changed)) ++g->load_calls;
    if (!phase && !lift && (changed || recheck)) ++g->idle_calls;
    g->active = lift;
    return phase_changed || changed || recheck;
}

static void dv_tick_v2(void)
{
    uint64_t t=now_us(), idle[8], now=mach_absolute_time(), dt=now-dv.now;
    unsigned busy[3]={0},peak=0,src=0;
    bool valid=dv.now && now>dv.now && dt<UINT64_C(1000000000);
    for(unsigned i=0;i<8;i++){
        idle[i]=0;
        if(!ml_cpu_idle_time((int)i,&idle[i]) || idle[i]<dv.last_idle[i])valid=false;
        uint64_t delta=idle[i]-dv.last_idle[i];
        if(valid && delta>dt+dt/8)valid=false;
        if(valid){
            unsigned b=(unsigned)((dt-MIN(delta,dt))*100/dt);
            unsigned d=dv.core_domain[i];
            if(b>busy[d])busy[d]=b;
            if(b>peak)peak=b;
        }
        dv.last_idle[i]=idle[i];
    }
    dv.now=now;dv.ticks++;
    int t_dc=-1;
    int heat=dv_heat_v2(t,&t_dc);
    uint64_t touch=__atomic_load_n(&dv.input[0],__ATOMIC_ACQUIRE);
    uint64_t net=__atomic_load_n(&dv.input[1],__ATOMIC_ACQUIRE);
    uint64_t event=MAX(touch,net);
    if(event>dv.last_event && t>=event){
        src=touch>=net?1u:2u;
        if(!dv.last_event || event-dv.last_event>120000){
            dv.burst=event;dv.edges[src-1]++;
        }
        dv.last_event=event;
    }
    unsigned clpc_src=__atomic_exchange_n(&dv.clpc_hint_src,0u,__ATOMIC_ACQ_REL);
    if(clpc_src!=0u){
        dv.clpc_boost_us=t;
        if(!dv.burst || t>=dv.burst+120000u){
            dv.burst=t;
            if(src==0u)src=3u;
        }
    }
    bool clpc_pulse=dv.clpc_boost_us && t>=dv.clpc_boost_us && t-dv.clpc_boost_us<96000u;
    bool pulse=(dv.burst && t>=dv.burst && t-dv.burst<96000u) || clpc_pulse;
    bool finger=(dv.last_event && t>=dv.last_event && t-dv.last_event<240000u) || clpc_pulse;
    unsigned frames=__atomic_exchange_n(&dv_frame_count,0u,__ATOMIC_RELAXED);
    uint32_t smode=__atomic_load_n(&dv.sleep_mode,__ATOMIC_ACQUIRE);
    if(smode==(uint32_t)HAKIOS_PM_CPU_ACTIVE && dv.amp.topo.valid){
        if(t_dc>=dv2_rec_park_dc){
            dv.rec_parked_thermal=true;
            venice_amp_clpc_set_recommended(&dv.amp,true);
        }else if(t_dc>=0 && t_dc<dv2_rec_unpark_dc){
            dv.rec_parked_thermal=false;
            venice_amp_clpc_set_recommended(&dv.amp,false);
        }else if(!dv.rec_parked_thermal && t_dc>=0 && t_dc<dv2_heat3_dc){
            venice_amp_clpc_set_recommended(&dv.amp,false);
        }
    }
    if(!dv.last_report && !frames && smode==(uint32_t)HAKIOS_PM_CPU_ACTIVE)return;
    if(smode!=(uint32_t)HAKIOS_PM_CPU_ACTIVE){
        if(dv_stopped())return;
        dv.turbo_active=false;
        dv_fg_reset_window(&dv_fg);
        dv_fg.active=false;
        dv_fg.promoted=0;
        venice_amp_clpc_set_recommended(&dv.amp,true);
        unsigned sleep_phase=(smode==(uint32_t)HAKIOS_PM_CPU_DEEP_IDLE)?4u:5u;
        for(unsigned d=0;d<3;d++){
            unsigned floor_idx=(smode==(uint32_t)HAKIOS_PM_CPU_DEEP_IDLE)?dv_deep_idle[d]:dv_cool[d];
            if(floor_idx>scmi_max[d])floor_idx=scmi_max[d];
            if(floor_idx<scmi_min[d])floor_idx=scmi_min[d];
            if(floor_idx!=scmi_now[d]){
                if(dv_stopped())return;
                if(!dv_level_v2(d,floor_idx,sleep_phase,false)){
                    if(!dv_stopped()){dv.error=1u+d;dv.bad++;dv_failsafe_downscale(dv.error);venice_dvfs_stop();}
                    break;
                }
                dv.relax[d]=t;
            }
        }
        dv.phase=sleep_phase;
        return;
    }
    /* Track dynamic FW limits on first active tick and periodically every ~1s (never fail-stop!). */
    if(!dv.last_report || t<dv.last_limits_check || t-dv.last_limits_check>=dv2_limits_period_us){
        dv.last_limits_check=t;
        for(unsigned d=0;d<3;d++){
            uint32_t lmin=0,lmax=0;bool changed=false;
            (void)dv_read_limits(d,&lmin,&lmax,&changed);
        }
    }
    if(!dv.last_irq_rebal || t<dv.last_irq_rebal || t-dv.last_irq_rebal>=dv2_irq_rebal_period_us){
        dv.last_irq_rebal=t;
        venice_amp_clpc_rebalance_irqs(&dv.amp);
    }
    if(!valid || heat<0){
        dv.invalid++;
        dv.turbo_active=false;
        if(!dv.dirty){
            dv_fg_reset_window(&dv_fg);
            if(dv_fg.enabled && (dv_fg.active || dv_fg.promoted) && !dv_stopped()){
                unsigned release;
                if(dv_fg_request(&dv_fg,t,0u,0u,false,false,&release) &&
                   venice_ddr_cooperate(release)!=0)dv_fg.errors++;
            }
            return;
        }
        heat=3; /* lost/stale heat or input counters clamp strictly down to dv_cool */
    }
    if(dv_stopped())return;
    if(finger || frames>=2 || peak>=60)dv.last_work=t;
    if(busy[0]>=4 || pulse || clpc_pulse)dv.last_prime=t;
    bool working=dv.last_work && t>=dv.last_work && t-dv.last_work<160000u;
    bool prime=dv.last_prime && t>=dv.last_prime && t-dv.last_prime<96000u;

    /* Enforce <=400ms burst budget with >=3000ms cooldown, strictly when heat==0 and t_dc < 70.0 C. */
    bool burst_demand=pulse || (working && (busy[0]>=90u || busy[1]>=90u || busy[2]>=90u));
    bool want_turbo=(heat==0) && (t_dc>=0 && t_dc<dv2_turbo_max_dc) && burst_demand && t>=dv.turbo_cool_until;
    if(want_turbo){
        if(!dv.turbo_active){
            dv.turbo_active=true;
            dv.turbo_start=t;
        }else if(t>=dv.turbo_start && t-dv.turbo_start>=dv2_turbo_budget_us){
            dv.turbo_total_us+=t-dv.turbo_start;
            dv.turbo_active=false;
            dv.turbo_cool_until=t+dv2_turbo_cooldown_us;
        }
    }else if(dv.turbo_active){
        if(t>=dv.turbo_start)dv.turbo_total_us+=t-dv.turbo_start;
        dv.turbo_active=false;
        dv.turbo_cool_until=t+dv2_turbo_cooldown_us;
    }

    unsigned phase=heat>=2?0u:(pulse && heat==0)?2u:working?1u:0u;
    bool changed=!dv.last_report || phase!=dv.phase;
    int gr=-1,dr=-1;
    venice_amp_clpc_set_edge_mode(&dv.amp,heat>=2?VENICE_AMP_EDGE_THERMAL:VENICE_AMP_EDGE_TURBO);
    if(changed)dv.transitions++;
    unsigned ddr_phase;
    bool ddr_cool=valid && heat==0 && t_dc>=0 && t_dc<dv2_turbo_max_dc;
    if(dv_fg_request(&dv_fg,t,frames,phase,changed,ddr_cool,&ddr_phase)){
        if(dv_stopped())return;
        dr=venice_ddr_cooperate(ddr_phase);
        if(dr && dv_fg.enabled)dv_fg.errors++;
        if(dv_stopped())return;
    }
    if(changed)gr=venice_gpu_cooperate(phase);
    for(unsigned d=0;d<3;d++){
        unsigned want;
        if(heat>=2){
            /* Both heat==2 (>=78C) and heat==3 (>=84C or stale) clamp down to dv_cool. */
            want=dv_cool[d];
        }else{
            want=dv2_load_idx(d,busy[d],pulse,finger,prime,frames);
            if(dv.turbo_active && heat==0 && t_dc>=0 && t_dc<dv2_turbo_max_dc){
                if(d==0u && (pulse || busy[0]>=90u)){
                    want=(pulse || busy[0]>=95u)?dv2_peak[0]:dv2_burst_alt0;
                }else if(d!=0u && (pulse || busy[d]>=90u)){
                    want=dv2_peak[d];
                }
            }
            if(heat==1 && want<dv2_heat1_cap[d])want=dv2_heat1_cap[d];
        }
        want=dv_clamp_u(want,dv.eff_min[d],dv.eff_max[d]);
        if(want<=scmi_now[d] || heat>=2)dv.relax[d]=t;
        if(want==dv_idle[d] && want>scmi_now[d] && heat<2 && t-dv.relax[d]<dv2_relax_us)continue;
        if(want!=scmi_now[d]){
            if(dv_stopped())return;
            if(!dv_level_v2(d,want,phase,false)){
                if(!dv_stopped()){dv.error=1u+d;dv.bad++;dv_failsafe_downscale(dv.error);venice_dvfs_stop();}
                break;
            }
            dv.relax[d]=t;
        }
    }
    uint32_t khz[3]={fc_khz[0][scmi_now[0]<dv_size[0]?scmi_now[0]:dv_deep_idle[0]],
                     fc_khz[1][scmi_now[1]<dv_size[1]?scmi_now[1]:dv_deep_idle[1]],
                     fc_khz[2][scmi_now[2]<dv_size[2]?scmi_now[2]:dv_deep_idle[2]]};
    uint32_t dom_busy[3]={busy[0],busy[1],busy[2]};
    uint32_t turbo_ms=(uint32_t)((dv.turbo_total_us+(dv.turbo_active && t>=dv.turbo_start?t-dv.turbo_start:0u))/1000u);
    venice_amp_clpc_publish_metrics(&dv.amp,dom_busy,khz,dv.fc_sets,dv.fc_gets,dv.fc_fallbacks,dv.mbox_sets,turbo_ms);

    if(phase==2 && changed && (src==1 ? dv.edges[0]<=24 : src==2 ? dv.edges[1]<=24 : false)){
        uint64_t end=now_us();
        tell("VENICE-DV-INPUT: src=%u start=%llu late=%u elapsed=%u idx=%u,%u,%u err=%u\n",
            src,dv.burst,(unsigned)(t-dv.burst),(unsigned)(end-dv.burst),scmi_now[0],scmi_now[1],scmi_now[2],dv.error);
    }
    if(!dv.last_report || (changed && dv.transitions<24) || t-dv.last_report>=5000000 || dv.error){
        tell("VENICE-DV2: t=%llu p=%u src=%u lag=%u b=%u,%u,%u f=%u idx=%u,%u,%u khz=%u,%u,%u h=%d t_dc=%d lim=%u,%u,%u..%u,%u,%u turbo=%u fc=%u/%u/%u mb=%u lc=%u err=%u gpu=%d ddr=%d\n",
             t,phase,src,src?(unsigned)(t-event):0u,busy[0],busy[1],busy[2],frames,
             scmi_now[0],scmi_now[1],scmi_now[2],khz[0],khz[1],khz[2],heat,t_dc,
             dv.eff_min[0],dv.eff_min[1],dv.eff_min[2],dv.eff_max[0],dv.eff_max[1],dv.eff_max[2],
             dv.turbo_active?1u:0u,dv.fc_sets,dv.fc_gets,dv.fc_fallbacks,dv.mbox_sets,dv.lim_clamps,dv.error,gr,dr);
        tell("VENICE-AMP: edge=%u mode=%u p0b=%u p1b=%u rec=0x%x irq=%u/%u/%u/%u turbo_ms=%u\n",
             dv.amp.metrics.edge_enabled,dv.amp.metrics.edge_mode,
             dv.amp.metrics.pset0_busy_pct,dv.amp.metrics.pset1_busy_pct,
             dv.amp.metrics.rec_mask,dv.amp.metrics.irq_moved,
             dv.amp.metrics.irq_skipped,dv.amp.metrics.irq_ro,dv.amp.metrics.irq_mismatch,turbo_ms);
        dv.last_report=t;
    }
    dv.phase=phase;
}

static void dv_tick(void)
{
    if(dv.mode==2u){dv_tick_v2();return;}
    uint64_t t=now_us(), idle[8], now=mach_absolute_time(), dt=now-dv.now;
    unsigned busy[3]={0},peak=0,src=0;
    bool valid=dv.now && now>dv.now && dt<UINT64_C(1000000000);
    for(unsigned i=0;i<8;i++){
        idle[i]=0;
        if(!ml_cpu_idle_time((int)i,&idle[i]) || idle[i]<dv.last_idle[i])valid=false;
        uint64_t delta=idle[i]-dv.last_idle[i];
        if(valid && delta>dt+dt/8)valid=false;
        if(valid){
            unsigned b=(unsigned)((dt-MIN(delta,dt))*100/dt);
            unsigned d=dv.core_domain[i];
            if(b>busy[d])busy[d]=b;
            if(b>peak)peak=b;
        }
        dv.last_idle[i]=idle[i];
    }
    dv.now=now;dv.ticks++;
    int heat=dv_heat(t);
    uint64_t touch=__atomic_load_n(&dv.input[0],__ATOMIC_ACQUIRE);
    uint64_t net=__atomic_load_n(&dv.input[1],__ATOMIC_ACQUIRE);
    uint64_t event=MAX(touch,net);
    if(event>dv.last_event && t>=event){
        src=touch>=net?1u:2u;
        if(!dv.last_event || event-dv.last_event>120000){
            dv.burst=event;dv.edges[src-1]++;
        }
        dv.last_event=event;
    }
    bool pulse=dv.burst && t>=dv.burst && t-dv.burst<96000;
    bool finger=dv.last_event && t>=dv.last_event && t-dv.last_event<240000;
    unsigned frames=__atomic_exchange_n(&dv_frame_count,0u,__ATOMIC_RELAXED);
    uint32_t smode=__atomic_load_n(&dv.sleep_mode,__ATOMIC_ACQUIRE);
    /* Wait until real framebuffer work has started (unless explicitly placed in screen-off floor). */
    if(!dv.last_report && !frames && smode==(uint32_t)HAKIOS_PM_CPU_ACTIVE)return;
    if(smode!=(uint32_t)HAKIOS_PM_CPU_ACTIVE){
        if(dv_stopped())return;
        unsigned sleep_phase=(smode==(uint32_t)HAKIOS_PM_CPU_DEEP_IDLE)?4u:5u;
        for(unsigned d=0;d<3;d++){
            unsigned floor_idx=(smode==(uint32_t)HAKIOS_PM_CPU_DEEP_IDLE)?dv_deep_idle[d]:dv_cool[d];
            if(floor_idx>scmi_max[d])floor_idx=scmi_max[d];
            if(floor_idx<scmi_min[d])floor_idx=scmi_min[d];
            if(floor_idx!=scmi_now[d]){
                if(dv_stopped())return;
                if(!dv_level(d,floor_idx,sleep_phase,false)){
                    if(!dv_stopped()){dv.error=1u+d;dv.bad++;venice_dvfs_stop();}
                    break;
                }
                dv.relax[d]=t;
            }
        }
        dv.phase=sleep_phase;
        return;
    }
    if(!valid || heat<0){
        dv.invalid++;
        if(!dv.dirty)return;
        heat=3; /* lost/stale heat or input counters can only lower the request */
    }
    if(dv_stopped())return;
    /* R1296 showed that the two prime CPUs can remain scheduler-idle for an
     * entire UI session. An input notification alone is not prime-cluster work.
     * Retain the ordinary load phase across short gaps between scanouts. */
    if (finger || frames>=2 || peak>=60)dv.last_work=t;
    if (busy[0]>=4)dv.last_prime=t;
    bool working=dv.last_work && t>=dv.last_work && t-dv.last_work<160000u;
    bool prime=dv.last_prime && t>=dv.last_prime && t-dv.last_prime<96000u;
    unsigned phase=heat>=2?0u:pulse && heat==0?2u:working?1u:0u;
    bool changed=!dv.last_report || phase!=dv.phase;
    int gr=-1,dr=-1;
    if(changed){
        dv.transitions++;
        dr=venice_ddr_cooperate(phase);
        if(dv_stopped())return;
        gr=venice_gpu_cooperate(phase);
    }
    for(unsigned d=0;d<3;d++){
        unsigned want=dv_idle[d];
        if(heat>=3)want=dv_cool[d];
        else if(heat==2)want=MAX(scmi_now[d],dv_idle[d]);
        else if(d==0 && !prime)want=dv_idle[0];
        else if(phase==2)want=dv_fast[d];
        else if(finger || busy[d]>=48 || (d!=0 && frames>=2))want=dv_sustain[d];
        if(want<=scmi_now[d] || heat>=2)dv.relax[d]=t;
        if(want==dv_idle[d] && want>scmi_now[d] && heat<2 && t-dv.relax[d]<240000)continue;
        if(want!=scmi_now[d]){
            if(dv_stopped())return;
            if(!dv_level(d,want,phase,false)){
                if(!dv_stopped()){dv.error=1u+d;dv.bad++;venice_dvfs_stop();}
                break;
            }
            dv.relax[d]=t;
        }
    }
    if(phase==2 && changed && (src==1 ? dv.edges[0]<=24 : src==2 ? dv.edges[1]<=24 : false)){
        uint64_t end=now_us();
        tell("VENICE-DV-INPUT: src=%u start=%llu late=%u elapsed=%u idx=%u,%u,%u err=%u\n",
            src,dv.burst,(unsigned)(t-dv.burst),(unsigned)(end-dv.burst),scmi_now[0],scmi_now[1],scmi_now[2],dv.error);
    }
    if(!dv.last_report || (changed && dv.transitions<24) || t-dv.last_report>=5000000 || dv.error){
        tell("VENICE-DV: t=%llu p=%u src=%u lag=%u b=%u,%u,%u f=%u idx=%u,%u,%u h=%d cpuerr=%u gpu=%d ddr=%d\n",
             t,phase,src,src?(unsigned)(t-event):0u,busy[0],busy[1],busy[2],frames,
             scmi_now[0],scmi_now[1],scmi_now[2],heat,dv.error,gr,dr);
        dv.last_report=t;
    }
    dv.phase=phase;
}
static void dv_run_once(void)
{
    if(__atomic_exchange_n(&dv.busy,1u,__ATOMIC_ACQUIRE))return;
    if(!dv_stopped() && __atomic_load_n(&dv.armed,__ATOMIC_ACQUIRE))dv_tick();
    __atomic_store_n(&dv.busy,0u,__ATOMIC_RELEASE);
}
#ifndef HAKIOS_MMIO_TEST
static void dv_thread(void *a __unused,wait_result_t w __unused)
{
    uint32_t seen_seq=__atomic_load_n(&dv.sleep_seq,__ATOMIC_ACQUIRE);
    while(!dv_stopped()){
        uint32_t smode=__atomic_load_n(&dv.sleep_mode,__ATOMIC_ACQUIRE);
        uint32_t wait_ms=(smode!=(uint32_t)HAKIOS_PM_CPU_ACTIVE)?100u:
            (dv.mode==2u && dv.last_work && now_us()>=dv.last_work && now_us()-dv.last_work<160000u)?8u:16u;
        assert_wait_timeout((event_t)&dv.sleep_mode,THREAD_UNINT,wait_ms,NSEC_PER_MSEC);
        if(dv_stopped() || __atomic_load_n(&dv.sleep_seq,__ATOMIC_ACQUIRE)!=seen_seq){
            clear_wait(current_thread(),THREAD_AWAKENED);
        }else{
            (void)thread_block(THREAD_CONTINUE_NULL);
        }
        seen_seq=__atomic_load_n(&dv.sleep_seq,__ATOMIC_ACQUIRE);
        dv_run_once();
    }
}
#else
void dv_test_step(void);
void dv_test_step(void){dv_run_once();}
#endif
static void dv_enable(void)
{
    bool ok=dv.match && dv.seen==7 && dv.again==7 && dv.attrs==7 && dv_topology() && !dv_stopped();
    tell("VENICE-DV-ARM: board=%u table=%u reread=%u attr=%u mode=%u ready=%u\n",
        dv.match,dv.seen,dv.again,dv.attrs,dv.mode,ok);
    if(!ok)return;
    if(dv.mode==2u){
        uint32_t arg=1u;
        uint32_t ddr_frames=0;
        dv_fg=(struct dv_frame_gate){0};
        dv_fg.enabled=PE_parse_boot_argn("ddr_frames",&ddr_frames,sizeof(ddr_frames)) && ddr_frames==1u;
        dv.amp_edge_en=PE_parse_boot_argn("amp_edge",&arg,sizeof(arg))?(arg!=0u?1u:0u):1u;
        arg=1u;
        dv.amp_irq_en=PE_parse_boot_argn("amp_irq_bal",&arg,sizeof(arg))?(arg!=0u?1u:0u):1u;
        arg=1u;
        dv.amp_clpc_en=PE_parse_boot_argn("amp_clpc",&arg,sizeof(arg))?(arg!=0u?1u:0u):1u;
        dv.pset_e=PSET_ID_INVALID;
        dv.pset_p=PSET_ID_INVALID;
        dv.clpc_rate_ticks=dv2_clpc_rate_ticks_def;
        dv.clpc_lat_ticks=dv2_clpc_lat_ticks_def;
#ifndef HAKIOS_MMIO_TEST
        uint64_t t_8ms=0ULL, t_250us=0ULL;
        nanoseconds_to_absolutetime(8000000ULL,&t_8ms);
        nanoseconds_to_absolutetime(250000ULL,&t_250us);
        if(t_8ms!=0ULL)dv.clpc_rate_ticks=t_8ms;
        if(t_250us!=0ULL)dv.clpc_lat_ticks=t_250us;
#endif
        for(unsigned d=0;d<3;d++){
            dv.eff_min[d]=scmi_min[d];
            dv.eff_max[d]=scmi_max[d];
            dv.fc_set_ok[d]=(scmi_fc_set_va[d]!=0);
            dv.fc_get_ok[d]=(scmi_fc_get_va[d]!=0 && rd(scmi_fc_get_va[d])==scmi_found[d]);
        }
        dv.last_limits_check=now_us();
        dv.last_irq_rebal=dv.last_limits_check;
        (void)venice_amp_clpc_init(&dv.amp,dv.amp_edge_en!=0u,dv.amp_irq_en!=0u,
            VENICE_SM8950_GICD_PA,VENICE_SM8950_GICD_SIZE);
        if(dv.amp_clpc_en && dv.amp.topo.valid &&
           dv.amp.topo.pset_e<2u && dv.amp.topo.pset_p<2u && dv.amp.topo.pset_e!=dv.amp.topo.pset_p){
            dv.pset_e=(pset_id_t)dv.amp.topo.pset_e;
            dv.pset_p=(pset_id_t)dv.amp.topo.pset_p;
            __atomic_store_n(&dv.clpc_active,1u,__ATOMIC_RELEASE);
            __atomic_store_n(&dv.clpc_resyncing,1u,__ATOMIC_RELEASE);
            sched_perfcontrol_register_callbacks(&dv_clpc_callbacks,0UL);
            __atomic_store_n(&dv.clpc_resyncing,0u,__ATOMIC_RELEASE);
            dv.clpc_registered=1u;
        }
        tell("VENICE-DV2-ARM: fc_set=%u,%u,%u fc_get=%u,%u,%u amp_edge=%u amp_irq=%u clpc=%u pe=%u pp=%u p0=0x%x p1=0x%x moved=%u ro=%u mm=%u\n",
            dv.fc_set_ok[0]?1u:0u,dv.fc_set_ok[1]?1u:0u,dv.fc_set_ok[2]?1u:0u,
            dv.fc_get_ok[0]?1u:0u,dv.fc_get_ok[1]?1u:0u,dv.fc_get_ok[2]?1u:0u,
            dv.amp.metrics.edge_enabled,dv.amp.metrics.irq_bal_enabled,
            dv.clpc_registered,dv.pset_e,dv.pset_p,
            dv.amp.topo.pset0_mask,dv.amp.topo.pset1_mask,
            dv.amp.irq_moved,dv.amp.irq_ro,dv.amp.irq_mismatch);
    }
    __atomic_store_n(&dv.armed,1u,__ATOMIC_RELEASE);
    (void)hakios_pm_register_cpu_ops(&g_cpu_pm_ops);
#ifndef HAKIOS_MMIO_TEST
    thread_t thread;
    if(kernel_thread_start(dv_thread,NULL,&thread)==KERN_SUCCESS)thread_deallocate(thread);
    else{
        (void)hakios_pm_register_cpu_ops(NULL);
        __atomic_store_n(&dv.clpc_active,0u,__ATOMIC_RELEASE);
        if(dv.mode==2u)venice_amp_clpc_quiesce(&dv.amp);
        venice_dvfs_stop();
        tell("VENICE-DV: no worker\n");
    }
#endif
}
static void dv_finish(void)
{
    (void)hakios_pm_register_cpu_ops(NULL);
    __atomic_store_n(&dv.clpc_active,0u,__ATOMIC_RELEASE);
    __atomic_store_n(&dv.sleep_mode,(uint32_t)HAKIOS_PM_CPU_ACTIVE,__ATOMIC_RELEASE);
    venice_dvfs_stop();
#ifndef HAKIOS_MMIO_TEST
    thread_wakeup((event_t)&dv.sleep_mode);
#endif
    if(!__atomic_exchange_n(&dv.armed,0u,__ATOMIC_ACQ_REL))return;
    /* Stop producers first. No second owner may enter an in-flight transfer. */
    for(unsigned i=0;i<6500 && __atomic_load_n(&dv.busy,__ATOMIC_ACQUIRE);i++)spin_us(10);
    if(__atomic_load_n(&dv.busy,__ATOMIC_ACQUIRE)){tell("VENICE-DV-END: busy=1\n");return;}
    if(dv.mode==2u){
        venice_amp_clpc_quiesce(&dv.amp);
    }
    (void)venice_gpu_cooperate(3);
    (void)venice_ddr_cooperate(3);
    for(unsigned d=0;d<3;d++){
        if((dv.dirty&(1u<<d))){
            bool ok=(dv.mode==2u)?dv_level_v2(d,scmi_found[d],3,true):dv_level(d,scmi_found[d],3,true);
            if(!ok)dv.bad++;
        }
    }
    if(dv.mode==2u){
        if(dv_fg.enabled)
            tell("VENICE-DDR-FRAMES: ticks=%u up=%u down=%u recheck=%u err=%u\n",
                dv_fg.extensions,dv_fg.load_calls,dv_fg.idle_calls,dv_fg.rechecks,dv_fg.errors);
        tell("VENICE-CLPC-END: reg=%u tg_set=%u ui_p=%u bg_e=%u oncore=%u wi=%u rec=%u\n",
            dv.clpc_registered,
            __atomic_load_n(&dv.clpc_tg_updates,__ATOMIC_RELAXED),
            __atomic_load_n(&dv.clpc_ui_p,__ATOMIC_RELAXED),
            __atomic_load_n(&dv.clpc_bg_e,__ATOMIC_RELAXED),
            __atomic_load_n(&dv.clpc_oncore_hints,__ATOMIC_RELAXED),
            __atomic_load_n(&dv.clpc_wi_hints,__ATOMIC_RELAXED),
            dv.amp.rec_updates);
        tell("VENICE-AMP-END: edge_updates=%u rec_updates=%u irq_moved=%u irq_restored=%u irq_ro=%u irq_mismatch=%u fc_sets=%u fc_gets=%u fc_fb=%u mbox_sets=%u lim_clamps=%u lim_errs=%u rst_clamp=%u turbo_ms=%u\n",
            dv.amp.edge_updates,dv.amp.rec_updates,dv.amp.irq_moved,dv.amp.irq_restored,
            dv.amp.irq_ro,dv.amp.irq_mismatch,dv.fc_sets,dv.fc_gets,dv.fc_fallbacks,dv.mbox_sets,
            dv.lim_clamps,dv.lim_errs,dv.restore_clamped,(unsigned)(dv.turbo_total_us/1000u));
    }
    tell("VENICE-DV-END: busy=0 dirty=%u bad=%u ticks=%u invalid=%u sets=%u gets=%u transitions=%u touch=%u net=%u domain=%u,%u,%u\n",
        dv.dirty,dv.bad,dv.ticks,dv.invalid,dv.sets,dv.checks,dv.transitions,dv.edges[0],dv.edges[1],dv.changes[0],dv.changes[1],dv.changes[2]);
}
