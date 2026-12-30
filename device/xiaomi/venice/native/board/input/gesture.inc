/* SPDX-License-Identifier: APSL-2.0 */
/* v415 physical-input exit. No direct GPU stop, device sync, emergency
 * return or reset here. The existing loader poller owns the clean path. */
#define EXIT_FINGERS 5u
#define EXIT_HOLD_MS 1500u
#define EXIT_CONTACTS 10u
#define EXIT_LIVE_MAGIC UINT64_C(0x214556494c554e58)
static thread_call_t exit_call;
static uint32_t fingers_down, exit_token, exit_members;
static uint64_t exit_started, exit_due;
static bool exit_requested, exit_clean_ready;

static bool
exit_driver_context(void)
{
    return kernel_task != NULL && current_task() == kernel_task;
}

static void
exit_hold_elapsed(__unused thread_call_param_t p0, thread_call_param_t p1)
{
    uint64_t held_ns=0;
    uint32_t token=(uint32_t)(uintptr_t)p1;
    bool posted=false;
    /* Delayed worker context. UP, re-arm and expiry linearize under the
     * same small queue lock. Never cancel_wait, sleep or log under it. */
    lck_mtx_lock(&touch_lock);
    uint64_t now=mach_absolute_time();
    if (token && token==exit_token && !exit_requested && exit_due &&
        now>=exit_due && now>=exit_started && exit_members &&
        (fingers_down&exit_members)==exit_members &&
        (unsigned)__builtin_popcount(fingers_down)>=EXIT_FINGERS &&
        exit_clean_ready && loader_live.magic==EXIT_LIVE_MAGIC) {
        absolutetime_to_nanoseconds(now-exit_started,&held_ns);
        if (held_ns>=(uint64_t)EXIT_HOLD_MS*NSEC_PER_MSEC) {
            uint64_t open=0;
            exit_requested=true;
            exit_due=0;
            posted=__atomic_compare_exchange_n(&loader_live.stop,&open,1u,false,
                                                __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
        }
    }
    lck_mtx_unlock(&touch_lock);
    if(posted){
        char line[112];
        (void)snprintf(line,sizeof(line),
            "VENICE-EXIT: src=driver5 gen=%u held_ms=%llu stop=1\n",
            token,(unsigned long long)(held_ns/NSEC_PER_MSEC));
        loader_log_line(line);
    }
}

/* Runs only for the kernel's input producer with touch_lock held. */
static void
count_fingers(uint32_t type,uint32_t finger)
{
    if(!exit_call || !exit_clean_ready || exit_requested ||
       (type!=HAKIOS_TOUCH_DOWN && type!=HAKIOS_TOUCH_UP && type!=HAKIOS_TOUCH_MOVE))return;
    if(finger>=EXIT_CONTACTS){
        /* Lost track of this contact. Require a fresh set of DOWN edges. */
        fingers_down=exit_members=0;
        if(exit_due){
            exit_due=0;
            (void)thread_call_cancel(exit_call);
        }
        return;
    }
    if(type==HAKIOS_TOUCH_MOVE)return;
    uint32_t bit=1u<<finger;
    if(type==HAKIOS_TOUCH_DOWN)fingers_down|=bit;
    else fingers_down&=~bit;
    unsigned after=(unsigned)__builtin_popcount(fingers_down);
    if(exit_due && (fingers_down&exit_members)!=exit_members){
        exit_due=0;
        exit_members=0;
        (void)thread_call_cancel(exit_call);
    }
    if(!exit_due && after>=EXIT_FINGERS){
        /* Any replacement must earn the full duration again. Extra contacts
         * do not change a qualifying set until one of its members lifts. */
        exit_members=fingers_down;
        while(after>EXIT_FINGERS){exit_members&=exit_members-1u;--after;}
        exit_started=mach_absolute_time();
        clock_interval_to_deadline(EXIT_HOLD_MS,NSEC_PER_MSEC,&exit_due);
        if(exit_due<=exit_started){exit_due=0;return;}
        if(++exit_token==0u)++exit_token;
        (void)thread_call_enter1_delayed(exit_call,(thread_call_param_t)(uintptr_t)exit_token,exit_due);
    }
}
