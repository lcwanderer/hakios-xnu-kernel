// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "menu.h"

#define IDLE (8000 * VMC_MS)
#define HARD (24000 * VMC_MS)
#define FRAME (500 * VMC_MS)
#define DEBOUNCE (40 * VMC_MS)
#define SECOND (1000 * VMC_MS)
_Static_assert((VMC_CAP & (VMC_CAP-1u))==0, "power-of-two history");
_Static_assert(__atomic_always_lock_free(sizeof(uint32_t),0), "32-bit atomics required");

static uint32_t acquire(const uint32_t *p) {return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
static void release(uint32_t *p,uint32_t n) {__atomic_store_n(p,n,__ATOMIC_RELEASE);}

bool vmc_open(struct vmc_session *s,uint64_t epoch,uint64_t ns){
    if(!s)return false;
    /* Setup is outside the polling/IRQ path. Clear the bounded caller-owned
     * state without importing a runtime bzero into the freestanding object. */
    volatile uint8_t *p=(volatile uint8_t *)s;
    for(size_t i=0;i<sizeof(*s);i++)p[i]=0;
    s->epoch=epoch;
    s->origin=s->now=s->idle_from=ns;
    if(!epoch || ns>UINT64_MAX-HARD){
        s->reason=VMC_BAD_INPUT;
        return false;
    }
    return true;
}

void vmc_lost(struct vmc_session *s,uint64_t epoch){
    if(s && s->epoch==epoch && epoch && !acquire(&s->queue.lost))
        release(&s->queue.lost,VMC_INPUT_LOST);
}

bool vmc_observe(struct vmc_session *s,uint64_t epoch,uint64_t ns,
                 unsigned present,uint8_t pon_rt,uint8_t gpio_rt){
    if(!s || !epoch || epoch!=s->epoch)return false;
    struct vmc_queue *q=&s->queue;
    if(acquire(&q->lost))return false;
    if(!present || present>VMC_BOTH || (!q->primed && present!=VMC_BOTH)){
        release(&q->lost,VMC_BAD_INPUT);
        return false;
    }
    if(ns<s->origin || ns<q->last){
        release(&q->lost,VMC_CLOCK);
        return false;
    }
    unsigned keys=q->levels;
    if(present&VMC_PON)
        keys=(keys&VMC_UP)|((pon_rt&0x80u)?VMC_POWER:0u)|((pon_rt&0x40u)?VMC_DOWN:0u);
    if(present&VMC_GPIO)
        keys=(keys&~VMC_UP)|((gpio_rt&1u)?0u:VMC_UP);
    q->last=ns;
    if(q->primed && keys==q->levels)return true;
    uint32_t head=acquire(&q->head);
    if((uint32_t)(head-acquire(&q->tail))>=VMC_CAP){
        release(&q->lost,VMC_OVERFLOW);
        return false;
    }
    q->events[head&(VMC_CAP-1u)]=(struct vmc_event){ns,keys};
    q->levels=keys;
    q->primed=true;
    release(&q->head,head+1u);
    return true;
}

static enum vmc_action finish(struct vmc_session *s,enum vmc_reason why){
    s->reason=why;
    s->in_flight=false;
    return why==VMC_CONFIRMED?VMC_IOS_CHOICE:VMC_REQUEST_RETURN;
}

static enum vmc_action check_time(struct vmc_session *s,uint64_t ns,bool stop){
    if(!s || !s->epoch)return VMC_REQUEST_RETURN;
    if(s->reason)return finish(s,s->reason);
    if(stop)return finish(s,VMC_EXTERNAL_STOP);
    if(ns<s->now)return finish(s,VMC_CLOCK);
    s->now=ns;
    if(ns-s->origin>=HARD)return finish(s,VMC_HARD_STOP);
    if(ns-s->idle_from>=IDLE)return finish(s,VMC_TIMEOUT);
    uint32_t lost=acquire(&s->queue.lost);
    if(lost)return finish(s,(enum vmc_reason)lost);
    if(s->in_flight && ns-s->submitted>=FRAME)return finish(s,VMC_FRAME_TIMEOUT);
    return VMC_WAIT;
}

static void page(struct vmc_session *s,enum vmc_page next){
    s->page=next;
    s->visible=false;
}

static void sample(struct vmc_session *s,struct vmc_event e){
    if(e.keys&(e.keys-1u)){finish(s,VMC_CHORD);return;}
    if(!s->initialized){
        s->initialized=true;
        s->held=e.keys;
        s->neutral_at=e.at;
        return; /* Never count an initially held key. */
    }
    if(e.keys){
        if(s->held){finish(s,VMC_CHORD);return;}
        s->held=e.keys;
        s->pressed_at=e.at;
        /* A press started before its selection frame was acknowledged cannot
         * confirm the next page. A countdown refresh does not change pages. */
        s->eligible=s->visible && e.at>=s->visible_at && e.at-s->neutral_at>=DEBOUNCE;
        if(s->eligible && s->page==VMC_REVIEW && e.keys==VMC_POWER)
            page(s,VMC_RELEASE);
        return;
    }
    unsigned key=s->held;
    bool accepted=s->eligible && key && e.at-s->pressed_at>=DEBOUNCE;
    s->held=0;
    s->eligible=false;
    s->neutral_at=e.at;
    if(!accepted){
        if(s->page==VMC_RELEASE)page(s,VMC_REVIEW);
        return;
    }
    s->idle_from=e.at;
    if(key==VMC_UP || (key==VMC_DOWN && s->page>=VMC_REVIEW)){
        finish(s,VMC_CANCEL);
    }else if(key==VMC_DOWN){
        if(s->page!=VMC_IOS)page(s,VMC_IOS);
    }else if(s->page==VMC_HYPEROS){
        finish(s,VMC_DEFAULT);
    }else if(s->page==VMC_IOS){
        page(s,VMC_REVIEW);
    }else if(s->page==VMC_RELEASE){
        page(s,VMC_FINAL_IOS);
    }
}

enum vmc_action vmc_step(struct vmc_session *s,uint64_t ns,bool stop,struct vmc_frame *out){
    enum vmc_action a=check_time(s,ns,stop);
    if(a!=VMC_WAIT || s->in_flight)return a;
    if(!out)return finish(s,VMC_BAD_DISPLAY);
    struct vmc_queue *q=&s->queue;
    for(unsigned i=0;i<VMC_CAP;i++){
        uint32_t tail=acquire(&q->tail);
        if(tail==acquire(&q->head))break;
        struct vmc_event e=q->events[tail&(VMC_CAP-1u)];
        if(e.at>ns)break; /* producer raced with the sampled consumer clock */
        release(&q->tail,tail+1u);
        enum vmc_page old=s->page;
        sample(s,e);
        if(s->reason)return finish(s,s->reason);
        if(old!=s->page)break; /* one page at a time, each with its own completion */
    }
    if(!s->initialized && ns-s->origin>=FRAME)return finish(s,VMC_NO_SAMPLE);
    uint64_t idle=IDLE-(ns-s->idle_from),hard=HARD-(ns-s->origin);
    unsigned seconds=(unsigned)(((idle<hard?idle:hard)+SECOND-1)/SECOND);
    if(s->page==VMC_FINAL_IOS)seconds=0;
    if(s->visible && seconds==s->frame.seconds)return VMC_WAIT;
    s->submitted=ns;
    s->in_flight=true;
    s->frame=(struct vmc_frame){s->epoch,s->frame.serial+1u,s->page,seconds};
    *out=s->frame;
    return VMC_DRAW;
}

enum vmc_action vmc_ack(struct vmc_session *s,uint64_t ns,bool stop,
                        uint64_t epoch,uint32_t serial,bool ok){
    enum vmc_action a=check_time(s,ns,stop);
    if(a!=VMC_WAIT)return a;
    if(!ok || !s->in_flight || epoch!=s->epoch || serial!=s->frame.serial)
        return finish(s,VMC_BAD_DISPLAY);
    s->in_flight=false;
    if(!s->visible){
        s->visible_at=ns;
        s->visible=true;
        if(serial==1)s->idle_from=ns;
    }
    if(s->page==VMC_FINAL_IOS){
        if(s->held || acquire(&s->queue.tail)!=acquire(&s->queue.head))
            return finish(s,VMC_INPUT_LOST);
        return finish(s,VMC_CONFIRMED);
    }
    return VMC_WAIT;
}
