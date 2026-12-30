/* SPDX-License-Identifier: APSL-2.0 */
/* SM8950, already enumerated PERF mailbox (dv=1) and SCMI 4.0 FastChannel + AMP/CLPC v10 (dv=2). Clock indices run backwards. */
#include "fc_reference.h"
#include "hakios_pm_ops.h"
#define VENICE_AMP_EMBEDDED 1
#include "venice_amp_clpc.h"

#ifndef HAKIOS_MMIO_TEST
#include <stddef.h>
#include <kern/thread_group.h>
#include <arm/machine_routines.h>
_Static_assert(SCHED_PERFCONTROL_CALLBACKS_VERSION_CURRENT == 10, "24C69 CLPC callbacks version mismatch");
_Static_assert(PERFCONTROL_CLASS_MAX == 10, "24C69 PERFCONTROL_CLASS_MAX mismatch");
_Static_assert(sizeof(struct sched_perfcontrol_callbacks) == 0x80, "24C69 sched_perfcontrol_callbacks size mismatch");
_Static_assert(offsetof(struct sched_perfcontrol_callbacks, oncore) == 0x18, "oncore offset mismatch");
_Static_assert(offsetof(struct sched_perfcontrol_callbacks, thread_group_init) == 0x30, "tg_init offset mismatch");
_Static_assert(offsetof(struct sched_perfcontrol_callbacks, thread_group_deinit) == 0x38, "tg_deinit offset mismatch");
_Static_assert(offsetof(struct sched_perfcontrol_callbacks, thread_group_flags_update) == 0x58, "tg_flags offset mismatch");
_Static_assert(offsetof(struct sched_perfcontrol_callbacks, work_interval_ctl) == 0x60, "wi_ctl offset mismatch");
_Static_assert(offsetof(struct sched_perfcontrol_callbacks, running_timer_expire) == 0x78, "running_timer offset mismatch");
#else
typedef uint8_t pset_id_t;
#define PSET_ID_INVALID ((pset_id_t)255u)

typedef enum perfcontrol_class {
	PERFCONTROL_CLASS_IDLE           = 1,
	PERFCONTROL_CLASS_KERNEL         = 2,
	PERFCONTROL_CLASS_REALTIME       = 3,
	PERFCONTROL_CLASS_BACKGROUND     = 4,
	PERFCONTROL_CLASS_UTILITY        = 5,
	PERFCONTROL_CLASS_NONUI          = 6,
	PERFCONTROL_CLASS_UI             = 7,
	PERFCONTROL_CLASS_ABOVEUI        = 8,
	PERFCONTROL_CLASS_USER_INITIATED = 9,
	PERFCONTROL_CLASS_MAX            = 10,
} perfcontrol_class_t;

#define THREAD_GROUP_SYSTEM                 0ULL
#define THREAD_GROUP_BACKGROUND             1ULL
#define THREAD_GROUP_VM                     3ULL
#define THREAD_GROUP_IO_STORAGE             4ULL
#define THREAD_GROUP_PERF_CONTROLLER        5ULL
#define THREAD_GROUP_CELLULAR               6ULL
#define THREAD_GROUP_INVALID                UINT64_MAX
#define THREAD_GROUP_EXCLUSIVE_FLAGS_MASK   0xffu
#define THREAD_GROUP_FLAGS_DEFAULT          0x0u
#define THREAD_GROUP_FLAGS_EFFICIENT        0x1u
#define THREAD_GROUP_FLAGS_CRITICAL         0x4u
#define THREAD_GROUP_FLAGS_BEST_EFFORT      0x8u
#define THREAD_GROUP_FLAGS_UI_APP           0x100u
#define THREAD_GROUP_FLAGS_GAME_MODE        0x800u
#define THREAD_GROUP_FLAGS_CARPLAY_MODE     0x1000u
#define THREAD_GROUP_FLAGS_ABSENT           0xffffffffu

typedef void *perfcontrol_state_t;
struct going_on_core {
	uint64_t thread_id;
	uint16_t qos_class;
	uint16_t urgency;
	uint32_t is_32_bit : 1;
	uint32_t is_kernel_thread : 1;
	uint64_t thread_group_id;
	void    *thread_group_data;
	uint64_t scheduling_latency;
	uint64_t start_time;
	uint64_t scheduling_latency_at_same_basepri;
	uint32_t energy_estimate_nj;
};
typedef struct going_on_core *going_on_core_t;

struct thread_group_data {
	uint64_t thread_group_id;
	void    *thread_group_data;
	uint32_t thread_group_size;
	uint32_t thread_group_flags;
};
typedef struct thread_group_data *thread_group_data_t;

typedef enum {
	WORK_INTERVAL_START = 0,
	WORK_INTERVAL_UPDATE = 1,
	WORK_INTERVAL_FINISH = 2,
	WORK_INTERVAL_CREATE = 3,
	WORK_INTERVAL_DEALLOCATE = 4,
} work_interval_ctl_t;

struct perfcontrol_work_interval_instance {
	work_interval_ctl_t ctl;
	uint32_t            create_flags;
	uint64_t            complexity;
	uint64_t            thread_id;
	uint64_t            work_interval_id;
	uint64_t            instance_id;
	uint64_t            start;
	uint64_t            finish;
	uint64_t            deadline;
	uint64_t            thread_group_id;
	void               *thread_group_data;
};
typedef struct perfcontrol_work_interval_instance *perfcontrol_work_interval_instance_t;

#define SCHED_PERFCONTROL_CALLBACKS_VERSION_CURRENT 10UL
struct sched_perfcontrol_callbacks {
	unsigned long version;
	void *offcore;
	void *context_switch;
	void (*oncore)(perfcontrol_state_t, going_on_core_t);
	void *max_runnable_latency;
	void *work_interval_notify;
	void (*thread_group_init)(thread_group_data_t);
	void (*thread_group_deinit)(thread_group_data_t);
	void *deadline_passed;
	void *csw;
	void *state_update;
	void (*thread_group_flags_update)(thread_group_data_t);
	void (*work_interval_ctl)(perfcontrol_state_t, perfcontrol_work_interval_instance_t);
	void *thread_group_blocked;
	void *thread_group_unblocked;
	void *running_timer_expire;
};
typedef struct sched_perfcontrol_callbacks *sched_perfcontrol_callbacks_t;

typedef uint64_t sched_perfcontrol_preferred_pset_options_t;
#define SCHED_PERFCONTROL_PREFERRED_PSET_OVERRIDE_NONE      PSET_ID_INVALID
#define SCHED_PERFCONTROL_PREFERRED_PSET_MIGRATE_RUNNING    0x1ULL
#define SCHED_PERFCONTROL_PREFERRED_PSET_MIGRATE_RUNNABLE   0x2ULL

extern void sched_perfcontrol_register_callbacks(sched_perfcontrol_callbacks_t callbacks, unsigned long size_of_state);
extern void sched_perfcontrol_thread_group_preferred_psets_set(void *machine_data, pset_id_t tg_preferred_pset,
    pset_id_t overrides[PERFCONTROL_CLASS_MAX], sched_perfcontrol_preferred_pset_options_t options);
#endif /* HAKIOS_MMIO_TEST */

static const unsigned dv_size[3]={37,30,34};
static const unsigned dv_entry[3]={21,14,16};
/* Intersection of the two stock WALT policy snapshots, d0/d1/d2 (dv=1 verbatim). */
static const unsigned dv_fast[3]={24,11,14},dv_sustain[3]={25,14,16},dv_idle[3]={28,17,19};
static const unsigned dv_cool[3]={32,21,23};
/* Lowest verified OPP per domain in fc_reference.h (288 MHz across d0/d1/d2). */
static const unsigned dv_deep_idle[3]={36,29,33};

/* Verified SM8950 dv=2 Oryon cool/balanced OPP ladder (fc_reference.h backwards indices):
 *   d0 (2 Prime, 5.01 GHz): peak=0 (5011.2 MHz) / 3 (4704.0 MHz) [<=400ms burst, >=3000ms cd, t_dc<700]
 *                           sust=12 (4032.0 MHz), heat1=15 (3321.6 MHz), idle=28 (1363.2 MHz)
 *   d1 (3 Perf,  3.74 GHz): peak=0 (3744.0 MHz) [<=400ms burst], sust=7 (2841.6 MHz), heat1=11 (2380.8 MHz), idle=17 (1670.4 MHz)
 *   d2 (3 Perf,  4.03 GHz): peak=0 (4032.0 MHz) [<=400ms burst], sust=8 (3052.8 MHz), heat1=13 (2457.6 MHz), idle=19 (1824.0 MHz)
 */
static const unsigned dv2_peak[3]={0,0,0};
static const unsigned dv2_burst_alt0=3u;      /* d0 4704.0 MHz for 90..94% busy bursts */
static const unsigned dv2_sust[3]={12,7,8};   /* sustained working ceilings: 4032 / 2841.6 / 3052.8 MHz */
static const unsigned dv2_heat1_cap[3]={15,11,13}; /* >=72C cap: 3321.6 / 2380.8 / 2457.6 MHz */
static const int dv2_turbo_max_dc=700;        /* 70.0 C strict ceiling for brief burst */
static const int dv2_heat1_dc=720;            /* 72.0 C */
static const int dv2_heat2_dc=780;            /* 78.0 C -> dv_cool + THERMAL edge */
static const int dv2_heat3_dc=840;            /* 84.0 C -> hard dv_cool + THERMAL edge */
static const int dv2_rec_park_dc=880;         /* 88.0 C -> de-recommend Prime pset (0xaf) */
static const int dv2_rec_unpark_dc=820;       /* < 82.0 C -> restore recommended_cores (0xffffffff) */
static const uint64_t dv2_turbo_budget_us=400000u;     /* <= 400 ms burst */
static const uint64_t dv2_turbo_cooldown_us=3000000u;  /* >= 3000 ms cooldown */
static const uint64_t dv2_relax_us=60000u;             /* 60 ms prompt idle drop */
static const uint64_t dv2_limits_period_us=1000000u;
static const uint64_t dv2_irq_rebal_period_us=5000000u;
static const uint64_t dv2_clpc_rate_ticks_def=153600ULL; /* ~8 ms @ 19.2 MHz */
static const uint64_t dv2_clpc_lat_ticks_def=4800ULL;    /* ~250 us @ 19.2 MHz */

static struct {
    unsigned mode,match,seen,again,attrs,armed,stop,busy,dirty,error;
    uint64_t heat,input[2];
    unsigned core_domain[8];
    uint64_t now,last_idle[8],last_event,burst,relax[3],last_report,last_work,last_prime;
    unsigned phase,sets,checks,bad,edges[2],ticks,invalid,transitions,printed,changes[3];
    uint32_t sleep_mode,sleep_seq;
    /* dv=2 FastChannel + Cool/Balanced + Dynamic FW Limits + AMP/CLPC state */
    bool fc_set_ok[3],fc_get_ok[3],turbo_active,failsafe_active;
    uint32_t eff_min[3],eff_max[3];
    unsigned fc_sets,fc_gets,fc_fallbacks,mbox_sets,limits_checks,lim_clamps,lim_errs,restore_clamped;
    unsigned lim_log_cnt;
    uint64_t turbo_start,turbo_cool_until,turbo_total_us,last_limits_check,last_irq_rebal;
    unsigned amp_edge_en,amp_irq_en,amp_clpc_en;
    /* CLPC v10 scheduler-steering state (lock-free, zero allocs/I/O on hot path). */
    pset_id_t pset_e,pset_p;
    bool rec_parked_thermal;
    unsigned clpc_active,clpc_resyncing,clpc_registered;
    uint64_t clpc_rate_ticks,clpc_lat_ticks,clpc_last_hint_ticks,clpc_boost_us;
    unsigned clpc_hint_src,clpc_tg_updates,clpc_ui_p,clpc_bg_e,clpc_oncore_hints,clpc_wi_hints;
    struct venice_amp_state amp;
} dv;

/* Weak fallback so cpufreq.o links standalone against baselines without power_sleep_v5. */
__attribute__((weak)) int
hakios_pm_register_cpu_ops(const struct hakios_pm_cpu_ops *ops)
{
    (void)ops;
    return HAKIOS_PM_ERR_ENODEV;
}
void venice_dvfs_input(unsigned source);
void venice_dvfs_stop(void);
void venice_dvfs_thermal(int t_dc,unsigned silent,int trip_dc,unsigned available);
int hakios_cpufreq_set_sleep_mode(uint32_t mode);
uint32_t hakios_cpufreq_get_sleep_mode(void);
static int cpu_pm_set_mode_cb(void *ctx, uint32_t mode)
{
    (void)ctx;
    return hakios_cpufreq_set_sleep_mode(mode);
}
static const struct hakios_pm_cpu_ops g_cpu_pm_ops = {
    .version = HAKIOS_PM_OPS_VERSION,
    .ctx = NULL,
    .set_mode = cpu_pm_set_mode_cb,
};
int hakios_cpufreq_set_sleep_mode(uint32_t mode)
{
    if (mode > (uint32_t)HAKIOS_PM_CPU_DEEP_IDLE) return HAKIOS_PM_ERR_EINVAL;
    __atomic_store_n(&dv.sleep_mode, mode, __ATOMIC_RELEASE);
    __atomic_fetch_add(&dv.sleep_seq, 1u, __ATOMIC_RELEASE);
#ifndef HAKIOS_MMIO_TEST
    thread_wakeup((event_t)&dv.sleep_mode);
#endif
    return HAKIOS_PM_ERR_OK;
}
uint32_t hakios_cpufreq_get_sleep_mode(void)
{
    return __atomic_load_n(&dv.sleep_mode, __ATOMIC_ACQUIRE);
}

void venice_dvfs_input(unsigned source)
{
    if (source>=1 && source<=2 && __atomic_load_n(&dv.armed,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&dv.stop,__ATOMIC_ACQUIRE))
        __atomic_store_n(&dv.input[source-1],now_us(),__ATOMIC_RELEASE);
}
void venice_dvfs_stop(void)
{
    __atomic_store_n(&dv.stop,1u,__ATOMIC_RELEASE);
}
void venice_dvfs_thermal(int t_dc,unsigned silent,int trip_dc,unsigned available)
{
    uint64_t sample=0;
    if(!available && !trip_dc)venice_dvfs_stop();
    if (available==1 && !silent && t_dc>0 && t_dc<1300 && trip_dc>=100 && trip_dc<=700)
        sample=(now_us()/1000u<<24) | ((uint64_t)trip_dc<<12) | (unsigned)t_dc;
    __atomic_store_n(&dv.heat,sample,__ATOMIC_RELEASE);
}

static inline unsigned
dv2_load_idx(unsigned d,unsigned busy,bool pulse,bool finger,bool prime,unsigned frames)
{
    if(d==0u){
        if(!prime && busy<4u)return dv_idle[0];
        if(pulse || busy>=75u)return dv2_sust[0]; /* 4032.0 MHz sustained; 4704/5011 gated by <=400ms burst */
        if(busy>=55u)return 13u;                  /* 3782.4 MHz */
        if(busy>=35u)return 15u;                  /* 3321.6 MHz */
        if(busy>=18u)return 18u;                  /* 2880.0 MHz */
        if(busy>=4u)return 21u;                   /* 2265.6 MHz */
        return dv_idle[0];                        /* 1363.2 MHz */
    }
    if(d==1u){
        if(pulse || busy>=75u)return dv2_sust[1]; /* 2841.6 MHz sustained; 3744 gated by <=400ms burst */
        if(busy>=55u)return 9u;                   /* 2611.2 MHz */
        if(busy>=35u)return 10u;                  /* 2553.6 MHz */
        if(busy>=18u)return 14u;                  /* 2073.6 MHz */
        if(busy>=4u || finger || frames>=2u)return 16u; /* 1804.8 MHz */
        return dv_idle[1];                        /* 1670.4 MHz */
    }
    if(pulse || busy>=75u)return dv2_sust[2];     /* 3052.8 MHz sustained; 4032 gated by <=400ms burst */
    if(busy>=55u)return 10u;                      /* 2822.4 MHz */
    if(busy>=35u)return 12u;                      /* 2611.2 MHz */
    if(busy>=18u)return 16u;                      /* 2169.6 MHz */
    if(busy>=4u || finger || frames>=2u)return 18u; /* 1939.2 MHz */
    return dv_idle[2];                            /* 1824.0 MHz */
}

static bool dv_start_match(const struct hakios_board *b,unsigned proto,unsigned n)
{
    uint32_t enable=0,other=0;
    dv.mode=0u;
    if (!PE_parse_boot_argn("dv",&enable,sizeof(enable)) || (enable!=1u && enable!=2u) ||
        !venice_desktop_enabled() || venice_desktop_u32("thermal",1u)!=1 ||
        scmi_lim_mode || scmi_reboost_ms ||
        (PE_parse_boot_argn("thermal_throttle",&other,sizeof(other)) && other) ||
        (PE_parse_boot_argn("scmi_perf",&other,sizeof(other)) && other)) return false;
    if (enable==1u && scmi_fc_mode!=0u) return false;
    if (enable==2u && scmi_fc_mode!=0u && scmi_fc_mode!=2u) return false;
    bool ok = b && b->name && b->soc && b->description && !strcmp(b->name,"venice") &&
        !strcmp(b->soc,"sm8950") && !strcmp(b->description,"Xiaomi 18 M261DB") &&
        proto==VENICE_SCMI_EXPECTED_PROTO && n==3 && b->scmi_perf.shmem==VENICE_SCMI_SHMEM_PA &&
        b->scmi_perf.mailbox==VENICE_SCMI_MAILBOX_PA && b->scmi_perf.doorbell==VENICE_SCMI_DOORBELL_OFF;
    if (ok) dv.mode=enable;
    return ok;
}
static void
dv_clpc_apply_tg(thread_group_data_t data, bool migrate)
{
    pset_id_t overrides[PERFCONTROL_CLASS_MAX];
    bool steered_prime = false;

    if (data == NULL || data->thread_group_data == NULL ||
        data->thread_group_id == THREAD_GROUP_INVALID ||
        !__atomic_load_n(&dv.clpc_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&dv.stop, __ATOMIC_ACQUIRE)) {
        return;
    }
    pset_id_t pe = dv.pset_e;
    pset_id_t pp = dv.pset_p;
    if (pe == PSET_ID_INVALID || pp == PSET_ID_INVALID || pe == pp) {
        return;
    }
    for (unsigned c = 0; c < (unsigned)PERFCONTROL_CLASS_MAX; c++) {
        overrides[c] = SCHED_PERFCONTROL_PREFERRED_PSET_OVERRIDE_NONE;
    }
    uint64_t tg_id = data->thread_group_id;
    uint32_t flags = data->thread_group_flags;
    uint32_t excl = (flags == THREAD_GROUP_FLAGS_ABSENT) ? 0u : (flags & THREAD_GROUP_EXCLUSIVE_FLAGS_MASK);
    bool is_bg_tg = (tg_id == THREAD_GROUP_BACKGROUND ||
        tg_id == THREAD_GROUP_VM ||
        tg_id == THREAD_GROUP_IO_STORAGE ||
        tg_id == THREAD_GROUP_PERF_CONTROLLER ||
        tg_id == THREAD_GROUP_CELLULAR ||
        excl == THREAD_GROUP_FLAGS_EFFICIENT ||
        excl == THREAD_GROUP_FLAGS_BEST_EFFORT);

    if (!is_bg_tg) {
        if (tg_id == THREAD_GROUP_SYSTEM) {
            /* SYSTEM (0): FIXPRI/NONUI/UTILITY/BACKGROUND -> pset_e; UI/USER_INITIATED -> pset_p. */
            overrides[PERFCONTROL_CLASS_UI] = pp;
            overrides[PERFCONTROL_CLASS_USER_INITIATED] = pp;
            steered_prime = true;
        } else {
            /* Userland Apps / UI_APP / CRITICAL / GAME_MODE / interactive daemons:
             * ABOVEUI/UI/USER_INITIATED (+ NONUI for UI_APP/CRITICAL/GAME_MODE/CARPLAY_MODE) -> pset_p;
             * UTILITY/BACKGROUND remain on pset_e. */
            overrides[PERFCONTROL_CLASS_ABOVEUI] = pp;
            overrides[PERFCONTROL_CLASS_UI] = pp;
            overrides[PERFCONTROL_CLASS_USER_INITIATED] = pp;
            if ((flags != THREAD_GROUP_FLAGS_ABSENT &&
                (flags & (THREAD_GROUP_FLAGS_UI_APP | THREAD_GROUP_FLAGS_GAME_MODE |
                THREAD_GROUP_FLAGS_CARPLAY_MODE))) || excl == THREAD_GROUP_FLAGS_CRITICAL) {
                overrides[PERFCONTROL_CLASS_NONUI] = pp;
            }
            steered_prime = true;
        }
    }
    sched_perfcontrol_preferred_pset_options_t opts = migrate ?
        (SCHED_PERFCONTROL_PREFERRED_PSET_MIGRATE_RUNNING | SCHED_PERFCONTROL_PREFERRED_PSET_MIGRATE_RUNNABLE) : 0ULL;
    sched_perfcontrol_thread_group_preferred_psets_set(data->thread_group_data, pe, overrides, opts);
    __atomic_fetch_add(&dv.clpc_tg_updates, 1u, __ATOMIC_RELAXED);
    if (steered_prime) {
        __atomic_fetch_add(&dv.clpc_ui_p, 1u, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&dv.clpc_bg_e, 1u, __ATOMIC_RELAXED);
    }
}

static void
dv_clpc_tg_init(thread_group_data_t data)
{
    bool resync = __atomic_load_n(&dv.clpc_resyncing, __ATOMIC_ACQUIRE) != 0u;
    dv_clpc_apply_tg(data, resync);
}

static void
dv_clpc_tg_flags_update(thread_group_data_t data)
{
    dv_clpc_apply_tg(data, true);
}

static void
dv_clpc_publish_burst_ticks(uint64_t ts, unsigned src_bit)
{
    if (ts == 0ULL ||
        !__atomic_load_n(&dv.clpc_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&dv.stop, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&dv.sleep_mode, __ATOMIC_ACQUIRE) != (uint32_t)HAKIOS_PM_CPU_ACTIVE) {
        return;
    }
    uint64_t rate = dv.clpc_rate_ticks ? dv.clpc_rate_ticks : dv2_clpc_rate_ticks_def;
    uint64_t prev = __atomic_load_n(&dv.clpc_last_hint_ticks, __ATOMIC_ACQUIRE);
    for (;;) {
        if (prev != 0ULL && (ts < prev || (ts - prev) < rate)) {
            return;
        }
        if (__atomic_compare_exchange_n(&dv.clpc_last_hint_ticks, &prev, ts,
            false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
    __atomic_fetch_or(&dv.clpc_hint_src, src_bit, __ATOMIC_RELEASE);
    if (src_bit == 1u) {
        __atomic_fetch_add(&dv.clpc_oncore_hints, 1u, __ATOMIC_RELAXED);
    } else if (src_bit == 2u) {
        __atomic_fetch_add(&dv.clpc_wi_hints, 1u, __ATOMIC_RELAXED);
    }
}

static void
dv_clpc_oncore(perfcontrol_state_t state, going_on_core_t on)
{
    (void)state;
    if (on == NULL || on->is_kernel_thread ||
        !__atomic_load_n(&dv.clpc_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&dv.stop, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint64_t lat_min = dv.clpc_lat_ticks ? dv.clpc_lat_ticks : dv2_clpc_lat_ticks_def;
    /* THREAD_QOS_USER_INTERACTIVE == 6 or THREAD_URGENCY_REAL_TIME >= 3 with wait >= 250 us */
    if ((on->qos_class == 6u || on->urgency >= 3u) && on->scheduling_latency >= lat_min) {
        dv_clpc_publish_burst_ticks(on->start_time, 1u);
    }
}

static void
dv_clpc_work_interval_ctl(perfcontrol_state_t state, perfcontrol_work_interval_instance_t wi)
{
    (void)state;
    if (wi == NULL ||
        !__atomic_load_n(&dv.clpc_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&dv.stop, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (wi->ctl == WORK_INTERVAL_START) {
        dv_clpc_publish_burst_ticks(wi->start, 2u);
    }
}

static struct sched_perfcontrol_callbacks dv_clpc_callbacks = {
    .version                   = SCHED_PERFCONTROL_CALLBACKS_VERSION_CURRENT,
    .oncore                    = dv_clpc_oncore,
    .thread_group_init         = dv_clpc_tg_init,
    .thread_group_flags_update = dv_clpc_tg_flags_update,
    .work_interval_ctl         = dv_clpc_work_interval_ctl,
};

static bool dv_topology(void)
{
    const ml_topology_info_t *top=ml_get_topology_info();
    unsigned mask=0;
    if (!top || top->num_cpus!=8) return false;
    for(unsigned i=0;i<8;i++){
        unsigned mp=(unsigned)(top->cpus[i].phys_id & 0xffffffu);
        if((mp & 0xffu) || mp>0x700) return false;
        unsigned id=mp>>8;
        if(mask & (1u<<id))return false;
        mask|=1u<<id;
        dv.core_domain[i]=id<2?0:(id&1)?1:2;
    }
    return mask==255;
}
static void dv_opp(unsigned domain,unsigned n,unsigned val,unsigned idx,unsigned khz,bool valid)
{
    if(!valid || domain>=3 || n>=dv_size[domain] || idx!=dv_size[domain]-1-n ||
       val!=khz || khz!=fc_khz[domain][idx])dv.match=0;
}
