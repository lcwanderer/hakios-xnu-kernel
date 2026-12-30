// SPDX-License-Identifier: BSD-2-Clause-Patent
// Revision 12. Private RAM only. No protocols, panel access or input injection.
// The caller retains ownership of the 32 MiB grant and releases it on all paths.
#ifndef HAKIOS_VENICE_FAST_FRAME_H
#define HAKIOS_VENICE_FAST_FRAME_H
#include "../peripherals/fastmenu/venice_fastmenu.h"

#define FF12_MAGIC 0x48414b4946463132ULL
#define FF12_BYTES ((uint64_t)HM_WIDTH*HM_HEIGHT*4ULL)
#define FF12_GUARD 4096ULL
#define FF12_TOTAL (FF12_BYTES+2*FF12_GUARD)
#define FF12_HZ 19200000ULL
#define FF12_CHANGED 10608ULL
enum ff12_status {
    FF12_OK, FF12_CLOCK, FF12_SETUP, FF12_DRAW, FF12_DIGEST, FF12_LATE,
    FF12_TICK, FF12_CHOICE, FF12_CANARY, FF12_NONZERO
};
struct ff12_item {
    uint64_t seconds,start,finished,checked,fnv64,checked_bytes;
};
struct ff12_record {
    uint64_t magic,revision,status,frequency,width,height,stride,pixel_bytes;
    uint64_t physical,window,guards,cleared,selected,blockers,gop,console;
    uint64_t submitted,observed,keys,sequence,frame_count,missed,epoch,timeout;
    uint64_t choice,reason,first_fnv64,last_fnv64,last_hash_end,exit_tick,full_count,dirty_count;
    struct ff12_item frame[8];
};
_Static_assert(sizeof(struct ff12_record)==640&&sizeof(struct audit_record)<=0x3000,"FF12 receipt");
_Static_assert(FF12_TOTAL==10921472ULL&&HM_CURRENT_BLOCKERS==15&&HM_TIMEOUT_NS==8000000000ULL,
               "FF12 reference changed");
static const uint64_t ff12_expected[8]={
    0xf63dd3df8ddbdecbULL,0x36a79ade9ea02522ULL,0x47767f6f6fb55977ULL,0x4fba5d08633a04adULL,
    0xf1a28864f048de88ULL,0x8eda2bebfd762ff2ULL,0xa2d5bfa91df905cfULL,0xd1f682c605e068abULL
};
static void ff12_barrier(void){
#if defined(__aarch64__) && !__STDC_HOSTED__
    __asm__ volatile("dsb sy\n\tisb":::"memory");
#else
    __asm__ volatile("":::"memory");
#endif
}
static uint64_t ff12_now(void){
    ff12_barrier();
    return REG(CNTVCT_EL0);
}
static uint64_t ff12_hash(const volatile uint64_t *p,uint64_t words,uint64_t seed){
    for(uint64_t i=0;i<words;i++)seed=(seed^p[i])*1099511628211ULL;
    return seed;
}
static uint64_t ff12_damage(const volatile uint64_t *p,unsigned seconds){
    uint64_t h=14695981039346656037ULL;
    for(unsigned y=1873;y<1902;y++)h=ff12_hash(p+y*560+500,24,h);
    unsigned x=72+122*seconds-4;
    for(unsigned y=1948;y<1958;y++)h=ff12_hash(p+y*560+x/2,63,h);
    return h;
}
// A stuck or decreasing counter must not turn fallback into an infinite wait.
static int ff12_wait(uint64_t *tick,uint64_t target){
    unsigned unchanged=0;
    while(*tick<target){
        uint64_t sample=REG(CNTVCT_EL0);
        if(sample<*tick)return 0;
        if(sample==*tick){
            if(++unchanged>=1000000u)return 0;
        }else unchanged=0;
        *tick=sample;
    }
    return 1;
}
static int ff12_late(struct ff12_record *f,uint64_t tick,unsigned slot){
    uint64_t target=f->epoch+slot*f->frequency;
    if(tick<target+f->frequency)return 0;
    f->missed=(tick-target)/f->frequency;
    return 1;
}
static unsigned ff12_draw(struct ff12_record *f,uint8_t *image){
    struct hm_menu menu;
    struct hm_surface fb={image,FF12_BYTES,HM_WIDTH*4,HM_RGBA8888};
    const volatile uint64_t *p=(const volatile void *)image;
    struct ff12_item *first=f->frame;
    first->seconds=8;
    first->start=ff12_now();
    if(!first->start)return FF12_CLOCK;
    if(hm_init(&menu,0,HM_CURRENT_BLOCKERS)!=HM_REDRAW)return FF12_SETUP;
    f->selected=menu.selected;f->blockers=menu.blockers;
    if(menu.selected!=HM_ROW_HYPEROS||menu.seconds!=8||menu.blockers!=15)return FF12_SETUP;
    int rc=hfm_render(&menu,&fb);
    first->finished=ff12_now();
    if(rc)return FF12_DRAW;
    if(first->finished<=first->start)return FF12_CLOCK;
    first->fnv64=ff12_hash(p,FF12_BYTES/8,14695981039346656037ULL);
    first->checked_bytes=FF12_BYTES;f->first_fnv64=first->fnv64;f->full_count=1;
    first->checked=ff12_now();
    if(first->checked<=first->finished||first->checked>UINT64_MAX-9*f->frequency)return FF12_CLOCK;
    if(first->fnv64!=ff12_expected[0])return FF12_DIGEST;
    // The countdown begins only when the first private image is ready and verified.
    f->frame_count=1;f->sequence=8;f->epoch=first->checked;
    uint64_t sample=f->epoch;
    for(unsigned i=1;i<=8;i++){
        uint64_t target=f->epoch+i*f->frequency;
        if(!ff12_wait(&sample,target))return FF12_CLOCK;
        if(ff12_late(f,sample,i))return FF12_LATE;
        // Checked elapsed time is below nine seconds at exactly 19.2 MHz.
        uint64_t ns=(sample-f->epoch)*1000000000ULL/f->frequency;
        struct hm_menu previous=menu;
        int step=hm_step(&menu,ns,NULL);
        if(i==8){
            f->timeout=sample;f->choice=step;f->reason=menu.reason;
            if(step!=HM_HYPEROS||menu.result!=HM_HYPEROS||menu.reason!=HM_TIMEOUT||
               menu.seconds||menu.selected!=HM_ROW_HYPEROS)return FF12_CHOICE;
            break;
        }
        struct ff12_item *it=&f->frame[i];
        if(step!=HM_REDRAW||menu.seconds!=8-(int)i||menu.selected||
           menu.page!=HM_HOME||menu.blockers!=15||menu.result)return FF12_TICK;
        it->seconds=menu.seconds;it->start=ff12_now();
        if(it->start<sample)return FF12_CLOCK;
        if(ff12_late(f,it->start,i))return FF12_LATE;
        rc=hfm_countdown(&previous,&menu,&fb);
        it->finished=ff12_now();
        if(rc)return FF12_DRAW;
        if(it->finished<=it->start)return FF12_CLOCK;
        if(ff12_late(f,it->finished,i))return FF12_LATE;
        it->fnv64=ff12_damage(p,(unsigned)it->seconds);
        it->checked_bytes=FF12_CHANGED;f->dirty_count++;
        it->checked=ff12_now();
        if(it->checked<=it->finished)return FF12_CLOCK;
        if(it->fnv64!=ff12_expected[i])return FF12_DIGEST;
        f->frame_count++;f->sequence=(f->sequence<<4)|it->seconds;
        sample=it->checked;
    }
    // Timeout changes the menu state but leaves the last one-second frame intact.
    f->last_fnv64=ff12_hash(p,FF12_BYTES/8,14695981039346656037ULL);
    f->last_hash_end=ff12_now();f->full_count++;
    if(f->last_hash_end<=f->timeout)return FF12_CLOCK;
    if(f->last_fnv64!=0x6c1e180d1fe0b9b8ULL)return FF12_DIGEST;
    return FF12_OK;
}
static int ff12_run(struct ff12_record *f,uint8_t *base){
    volatile uint64_t *all=(volatile void *)base;
    for(unsigned i=0;i<FF12_GUARD/8;i++){
        all[i]=0x5a5a5a5a5a5a5a5aULL;
        all[(FF12_BYTES+FF12_GUARD)/8+i]=0xa5a5a5a5a5a5a5a5ULL;
    }
    f->revision=12;f->frequency=FF12_HZ;f->width=HM_WIDTH;f->height=HM_HEIGHT;
    f->stride=HM_WIDTH*4;f->pixel_bytes=FF12_BYTES;
    f->status=ff12_draw(f,base+FF12_GUARD);
    int intact=1;
    for(unsigned i=0;i<FF12_GUARD/8;i++){
        if(all[i]!=0x5a5a5a5a5a5a5a5aULL||
           all[(FF12_BYTES+FF12_GUARD)/8+i]!=0xa5a5a5a5a5a5a5a5ULL)intact=0;
    }
    if(intact)f->guards=2*FF12_GUARD;else f->status=FF12_CANARY;
    for(unsigned i=0;i<FF12_TOTAL/8;i++)all[i]=0;
    ff12_barrier();
    uint64_t remaining=0;
    for(unsigned i=0;i<FF12_TOTAL/8;i++)remaining|=all[i];
    if(!remaining)f->cleared=FF12_TOTAL;else f->status=FF12_NONZERO;
    f->exit_tick=ff12_now();
    if(f->status==FF12_OK&&f->exit_tick<=f->last_hash_end)f->status=FF12_CLOCK;
    f->magic=FF12_MAGIC;
    ff12_barrier();
    return f->status==FF12_OK;
}
static int stage_fast_frame(void){
    if(win_base!=0xca000000ULL||win_size!=(32ULL<<20)||win_size!=BASE_ALIGN||
       FF12_TOTAL>win_size||note->frequency!=FF12_HZ||note->physical!=win_base||
       note->window!=win_size||note->claim!=1||note->held!=1||note->released)return 0;
    struct ff12_record *f=(void *)(uintptr_t)(STAMP+0x3000);
    memset(f,0,sizeof(*f));
    f->physical=win_base;f->window=win_size;
    f->gop=note->gop;f->console=ST->con_in!=NULL;
    return ff12_run(f,(uint8_t *)(uintptr_t)win_base);
}
#endif
