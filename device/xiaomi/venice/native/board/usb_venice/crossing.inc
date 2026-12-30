/* SPDX-License-Identifier: APSL-2.0 */
#include "periph_quiesce_core.h"
static unsigned q_seq,q_step,q_case,q_wait,q_ufs,q_drain;
static uint32_t *q_done;
static void (*q_run)(void);
static bool q_sync_ok,q_usb_ok;
static void dummy(void){assert(q_seq==0u);q_step++;}
static bool irqs(void){return true;}
static void sync_worker(void){assert(q_seq==1);q_seq=2;}
static int defer_sync(void (*fn)(void),uint32_t *done){q_run=fn;q_done=done;return 0;}
static void advance(unsigned ms){
    q_wait+=ms;
    if(q_wait<50u)(void)g_hw.bsd_link->poll();
    if(q_wait>=46u && q_case!=1u){
        q_run();__atomic_store_n(q_done,1u,__ATOMIC_RELEASE);
    }
}
static void record(const char *s){
    if(strstr(s,"stage=pre_usb")){
        assert(q_seq==3 && strstr(s,"claimed=0x07fff done=0x07fff"));q_seq=4;
    }
    if(strstr(s,"stage=pre_ufs")){
        assert(q_seq==5 && strstr(s,"claimed=0x0ffff done=0x0ffff"));q_seq=6;
    }
}
static void sync_cb(void){
    assert(q_step==14 && q_seq==0 && probe_state->active && g_hw.bsd_last_up);
    q_seq=1;
    periph_apfs_sync_ops_t ops={.irqs_enabled=irqs,.spawn_sync=defer_sync,.sleep_ms=advance,.log_line=record};
    periph_apfs_sync_state_t state={0};
    q_sync_ok=periph_apfs_rw_sync_bounded(&state,sync_worker,&ops,VENICE_APFS_SYNC_TIMEOUT_MS);
    if(q_case==1u){
        assert(!q_sync_ok && state.in_flight && !state.done && q_wait==VENICE_APFS_SYNC_TIMEOUT_MS);
        assert(!periph_apfs_rw_sync_bounded(&state,sync_worker,&ops,VENICE_APFS_SYNC_TIMEOUT_MS));
    }else{
        assert(q_sync_ok && !state.in_flight && state.done && q_seq==2 && q_wait==46u);
    }
    q_seq=3;
}
static bool usb_cb(void){
    assert(q_seq==4 && probe_state->active);q_seq=5;
    q_usb_ok=hakios_usb_quiesce() && q_case!=2u;
    return q_usb_ok;
}
static void ufs_cb(void){
    assert(q_seq==6 && !probe_state->active && probe_state->quiesced && g_hw.active_maps==0);
    assert(!g_hw.bsd_last_up && !g_hw.forbidden_hit && !g_hw.bad_writes);
    q_ufs++;q_seq=7;
}
static void late_drain(uint32_t us){
    assert(q_seq==7 && us==VENICE_PERIPH_DRAIN_US);q_drain++;q_seq=8;
}
static void crossing(void){
    periph_quiesce_ops_t ops={
        .backlight_quiesce=dummy,.disp_live_quiesce=dummy,.touch_quiesce=dummy,.thermal_quiesce=dummy,
        .cpufreq_quiesce=dummy,.scmi_perf_quiesce=dummy,.ddr_quiesce=dummy,.haptic_quiesce=dummy,
        .imu_quiesce=dummy,.adreno_quiesce=dummy,.adsp_quiesce=dummy,.wifi_quiesce=dummy,
        .bt_uart_quiesce=dummy,.display_quiesce=dummy,.apfs_rw_sync=sync_cb,.usb_quiesce=usb_cb,
        .ufs5_quiesce=ufs_cb,.drain_us=late_drain,.log_line=record};
    for(q_case=0;q_case<3;++q_case){
        begin(true);
        uint32_t once=0,claim=0,done=0;
        q_seq=q_step=q_wait=q_ufs=q_drain=0;
        q_sync_ok=q_usb_ok=false;
        for(unsigned i=0;i<192;i++)tx(i);
        service();
        assert(periph_quiesce_run_once_tracked(&once,&claim,&done,&ops));
        assert(q_seq==8 && claim==0x3ffff && done==claim);
        assert(!periph_quiesce_run_once_tracked(&once,&claim,&done,&ops));
        assert(q_ufs==1 && q_drain==1 && (q_usb_ok && q_sync_ok)==(q_case==0u));
        assert(g_hw.bsd_link->poll()==0u && hakios_usb_quiesce());
    }
}
