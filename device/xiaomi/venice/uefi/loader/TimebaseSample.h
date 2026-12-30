// SPDX-License-Identifier: BSD-2-Clause-Patent
// Public arithmetic only. No timer registration with firmware, interrupts,
// boot control, device registers, mode changes, key reads or kernel calls.
#include "TimebaseSources.h"
#include "../platform/timer-platform/timer_description.h"
struct timer16 {
    uint64_t tag,version,hz,virtual_ppi,interrupt_id,flags;
    uint64_t numer,denom,sec_div,usec_div,redelivered,unregistered;
    uint64_t tick0,last_old,last_fixed,one_second,one_remainder,tick1,converted;
    uint64_t con_in_handle,con_in,con_out_handle,con_out,create,set,wait,check;
    uint64_t status[4],present[4],kernel_started,event_programmed,irq_observed;
};
_Static_assert(sizeof(struct timer16)==38*8 && sizeof(struct audit_record)<=0x3000,"receipt size");
static int timer16_collect(const void *fdt){
    static const efi_guid svc[4]={
        {0x26baccb1,0x6f42,0x11d4,{0xbc,0xe7,0,0x80,0xc7,0x3c,0x88,0x81}},
        {0x26baccb2,0x6f42,0x11d4,{0xbc,0xe7,0,0x80,0xc7,0x3c,0x88,0x81}},
        {0x26baccb3,0x6f42,0x11d4,{0xbc,0xe7,0,0x80,0xc7,0x3c,0x88,0x81}},
        {0x2890b3ea,0x053d,0x1643,{0xad,0x0c,0xd6,0x48,0x08,0xda,0x3f,0xf1}}
    };
    struct timer16 *r=(void *)(uintptr_t)(STAMP+0x3000);
    memset(r,0,sizeof *r);
    r->version=16;
    int node=fdt_path_offset(fdt,"/soc/timer"),soc=fdt_path_offset(fdt,"/soc");
    int controller=fdt_path_offset(fdt,"/soc/interrupt-controller@17000000");
    if(node<0||soc<0||controller<0)return 0;
    int nf,nc,ni,n1,n2,compat;
    const uint8_t *freq=fdt_getprop(fdt,node,"clock-frequency",&nf);
    const uint8_t *cells=fdt_getprop(fdt,controller,"#interrupt-cells",&nc);
    const uint8_t *ints=fdt_getprop(fdt,node,"interrupts",&ni);
    const uint8_t *id=fdt_getprop(fdt,controller,"phandle",&n1);
    const uint8_t *parent=fdt_getprop(fdt,soc,"interrupt-parent",&n2);
    const char *kind=fdt_getprop(fdt,node,"compatible",&compat);
    struct htp_timer timer;
    if(!id||!parent||n1!=4||n2!=4||memcmp(id,parent,4)||!kind||
       compat!=sizeof("arm,armv8-timer")||memcmp(kind,"arm,armv8-timer",compat)||
       htp_decode(freq,nf,cells,nc,ints,ni,&timer)!=HTP_OK||
       htp_match_venice(&timer,note->frequency,27)!=HTP_OK)return 0;
    r->tick0=REG(CNTVCT_EL0);
    r->hz=timer.frequency_hz;
    r->virtual_ppi=timer.slot[HTP_EL1_VIRTUAL].index;
    r->interrupt_id=timer.slot[HTP_EL1_VIRTUAL].interrupt_id;
    r->flags=timer.slot[HTP_EL1_VIRTUAL].raw_flags;
    if(gTimebaseCallback||frequency_rejected||rtclock_sec_divisor)return 0;
    gPEClockFrequencyInfo.timebase_frequency_hz=timer.frequency_hz;
    PE_register_timebase_callback(timebase_callback);
    if(frequency_rejected||rtclock_sec_divisor!=timer.frequency_hz||!rtclock_usec_divisor)return 0;
    r->numer=rtclock_timebase_const.numer;r->denom=rtclock_timebase_const.denom;
    r->sec_div=rtclock_sec_divisor;r->usec_div=rtclock_usec_divisor;
    rtclock_timebase_const.numer=0;
    PE_call_timebase_callback();
    r->redelivered=rtclock_timebase_const.numer==r->numer;
    PE_register_timebase_callback(NULL);
    r->unregistered=gTimebaseCallback==NULL;
    if(frequency_rejected||!r->redelivered||!r->unregistered||r->numer!=625||r->denom!=12)return 0;
    clock_sec_t sec=0;
    clock_usec_t us=0;
    original_to_microtime(r->hz-1,&sec,&us);r->last_old=us;
    absolutetime_to_microtime(r->hz-1,&sec,&us);r->last_fixed=us;
    absolutetime_to_microtime(r->hz,&sec,&us);r->one_second=sec;r->one_remainder=us;
    r->con_in_handle=ST->con_in_handle!=NULL;r->con_in=ST->con_in!=NULL;
    r->con_out_handle=ST->con_out_handle!=NULL;r->con_out=ST->con_out!=NULL;
    r->create=BS->create_event!=NULL;r->set=BS->set_timer!=NULL;
    r->wait=BS->wait_for_event!=NULL;r->check=BS->check_event!=NULL;
    for(unsigned i=0;i<4;i++){
        void *p=NULL;
        r->status[i]=BS->locate_protocol(&svc[i],NULL,&p);
        r->present[i]=r->status[i]==0 && p!=NULL;
    }
    r->tick1=REG(CNTVCT_EL0);
    if(!r->tick0||r->tick1<=r->tick0||r->tick1-r->tick0>=10*r->hz)return 0;
    absolutetime_to_microtime(r->tick1-r->tick0,&sec,&us);
    r->converted=(uint64_t)sec*1000000+us;
    if(r->last_old!=1010526||r->last_fixed!=999999||r->one_second!=1||r->one_remainder||
       r->converted!=(r->tick1-r->tick0)*5/96)return 0;
    r->tag=0x48414b49544d3136ULL;
    return 1;
}
