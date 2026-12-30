// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "menu.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#define N(t) ((uint64_t)(t)*VMC_MS)
static struct vmc_session s;
static struct vmc_frame f;
static unsigned checks;
#define TEST(x) do {x; checks++;} while(0)

static void edge(unsigned ms,unsigned keys){
    uint8_t pon=0x10u|((keys&VMC_DOWN)?0x40u:0u)|((keys&VMC_POWER)?0x80u:0u);
    uint8_t gpio=(keys&VMC_UP)?0u:1u;
    assert(vmc_observe(&s,s.epoch,N(ms),VMC_BOTH,pon,gpio));
}
static enum vmc_action tick(unsigned ms){return vmc_step(&s,N(ms),false,&f);}
static enum vmc_action ack(unsigned ms){return vmc_ack(&s,N(ms),false,f.epoch,f.serial,true);}
static void start(unsigned initial){
    assert(vmc_open(&s,17,0));
    edge(0,initial);
    assert(tick(0)==VMC_DRAW && f.page==VMC_HYPEROS && f.seconds==8);
    assert(ack(10)==VMC_WAIT);
}
static void draw(unsigned ms,enum vmc_page expected){
    assert(tick(ms)==VMC_DRAW && f.page==expected);
    assert(ack(ms+1)==VMC_WAIT);
}
static void key(unsigned t,unsigned k){edge(t,k);edge(t+60,0);}
static void ios(void){
    start(0);key(100,VMC_DOWN);draw(160,VMC_IOS);
}
static void review(void){
    ios();key(300,VMC_POWER);draw(360,VMC_REVIEW);
}
static void before_final(void){
    review();edge(500,VMC_POWER);draw(500,VMC_RELEASE);
    edge(560,0);assert(tick(560)==VMC_DRAW && f.page==VMC_FINAL_IOS && f.seconds==0);
}
static void timeout(void){
    start(0);
    for(unsigned k=1;k<8;k++){
        unsigned at=10+1000*k;
        assert(tick(at-1)==VMC_WAIT);
        assert(tick(at)==VMC_DRAW && f.seconds==8-k);
        assert(ack(at)==VMC_WAIT);
    }
    assert(tick(8010)==VMC_REQUEST_RETURN && s.reason==VMC_TIMEOUT);
}
static void history(unsigned down,unsigned power1,unsigned power2,unsigned last){
    start(0);key(down,VMC_DOWN);draw(down+60,VMC_IOS);
    key(power1,VMC_POWER);draw(power1+60,VMC_REVIEW);
    edge(power2,VMC_POWER);draw(power2,VMC_RELEASE);
    edge(last,0);
    assert(tick(last)==VMC_DRAW && f.page==VMC_FINAL_IOS);
    assert(ack(last+4)==VMC_IOS_CHOICE && s.reason==VMC_CONFIRMED);
}
static void irq_groups(void){
    start(0);
    assert(vmc_observe(&s,17,N(100),VMC_PON,0x50,0)); /* GPIO byte is absent */
    assert(vmc_observe(&s,17,N(150),VMC_PON,0x10,0));
    draw(150,VMC_IOS);
    assert(vmc_observe(&s,17,N(200),VMC_GPIO,0xff,0));
    assert(vmc_observe(&s,17,N(250),VMC_GPIO,0xff,1));
    assert(tick(250)==VMC_REQUEST_RETURN && s.reason==VMC_CANCEL);
}
static void delay(void){
    /* A countdown refresh pauses the consumer for 365 ms. Both IRQ edges survive. */
    start(0);assert(tick(1010)==VMC_DRAW);
    key(1100,VMC_DOWN);
    assert(tick(1220)==VMC_WAIT);
    assert(ack(1375)==VMC_WAIT);
    draw(1375,VMC_IOS);
    assert(s.queue.head==s.queue.tail);
}
static void preconfirmation(void){
    ios();key(300,VMC_POWER);
    assert(tick(360)==VMC_DRAW && f.page==VMC_REVIEW);
    key(480,VMC_POWER); /* too early, confirmation frame is still outstanding */
    assert(ack(725)==VMC_WAIT && tick(726)==VMC_WAIT);
    assert(s.page==VMC_REVIEW && !s.held);
    assert(tick(8360)==VMC_REQUEST_RETURN);
}
static void held(void){
    start(VMC_POWER);edge(200,0);
    assert(tick(200)==VMC_WAIT && !s.held);
    edge(300,VMC_POWER);edge(339,0);
    assert(tick(339)==VMC_WAIT);
    edge(390,VMC_POWER);edge(430,0);
    assert(tick(430)==VMC_REQUEST_RETURN && s.reason==VMC_DEFAULT);
}
static void bounce(void){
    review();edge(500,VMC_POWER);draw(500,VMC_RELEASE);
    edge(539,0);draw(539,VMC_REVIEW);
    edge(600,VMC_POWER);draw(600,VMC_RELEASE);
    assert(tick(8360)==VMC_REQUEST_RETURN && s.reason==VMC_TIMEOUT);
}
static void hard_limit(void){
    start(0);
    for(unsigned t=3000;t<24000;t+=3000){
        key(t,VMC_DOWN);
        enum vmc_action a=tick(t+60);
        if(a==VMC_DRAW)assert(ack(t+61)==VMC_WAIT);else assert(a==VMC_WAIT);
    }
    assert(tick(23500)==VMC_DRAW && f.seconds==1);
    assert(ack(23501)==VMC_WAIT && tick(23999)==VMC_WAIT);
    assert(tick(24000)==VMC_REQUEST_RETURN && s.reason==VMC_HARD_STOP);
}
static void stale_session(void){
    start(0);
    assert(!vmc_observe(&s,16,N(50),VMC_BOTH,0xff,0));
    vmc_lost(&s,16);
    assert(tick(80)==VMC_WAIT);
    assert(vmc_ack(&s,N(81),false,16,1,true)==VMC_REQUEST_RETURN && s.reason==VMC_BAD_DISPLAY);
}
static void overflow(void){
    start(0);
    for(unsigned i=0;i<VMC_CAP;i++)edge(20+i,i%2?0:VMC_DOWN);
    assert(!vmc_observe(&s,17,N(100),VMC_BOTH,0x90,1));
    assert(tick(101)==VMC_REQUEST_RETURN && s.reason==VMC_OVERFLOW);
}
static void rollover(void){
    start(0);
    s.queue.head=s.queue.tail=UINT32_MAX;
    key(150,VMC_DOWN);draw(210,VMC_IOS);
    assert(s.queue.head==s.queue.tail && s.queue.head==1);
}
static void lost(void){
    before_final();vmc_lost(&s,17);
    assert(ack(561)==VMC_REQUEST_RETURN && s.reason==VMC_INPUT_LOST);
}
static void late_press(void){
    before_final();edge(565,VMC_UP);
    assert(ack(575)==VMC_REQUEST_RETURN && s.reason==VMC_INPUT_LOST);
}
static void fault_on_frame(unsigned index){
    start(0);
    for(unsigned i=1;i<=index;i++){
        unsigned at=i*200;
        if(i==1)key(at-60,VMC_DOWN);
        if(i==2)key(at-60,VMC_POWER);
        if(i==3)edge(at,VMC_POWER);
        if(i==4)edge(at,0);
        assert(tick(at)==VMC_DRAW);
        if(i<index)assert(ack(at+1)==VMC_WAIT);
        else assert(vmc_ack(&s,N(at+1),false,17,f.serial,false)==VMC_REQUEST_RETURN);
    }
    assert(s.reason==VMC_BAD_DISPLAY);
}
static void invalid(void){
    assert(!vmc_open(&s,0,0));
    assert(!vmc_open(&s,1,UINT64_MAX-10));
    assert(vmc_open(&s,1,0) && !vmc_observe(&s,1,0,VMC_GPIO,0,1));
    assert(tick(0)==VMC_REQUEST_RETURN && s.reason==VMC_BAD_INPUT);
    assert(vmc_open(&s,1,0) && tick(0)==VMC_DRAW && ack(5)==VMC_WAIT);
    assert(tick(500)==VMC_REQUEST_RETURN && s.reason==VMC_NO_SAMPLE);
    start(0);assert(tick(9)==VMC_REQUEST_RETURN && s.reason==VMC_CLOCK);
    start(0);edge(110,VMC_DOWN);
    assert(!vmc_observe(&s,17,N(109),VMC_BOTH,0,1));
    assert(tick(110)==VMC_REQUEST_RETURN && s.reason==VMC_CLOCK);
    start(0);edge(100,VMC_DOWN|VMC_UP);
    assert(tick(100)==VMC_REQUEST_RETURN && s.reason==VMC_CHORD);
    start(0);edge(100,VMC_DOWN);edge(160,VMC_POWER);
    assert(tick(160)==VMC_REQUEST_RETURN && s.reason==VMC_CHORD);
    before_final();
    assert(vmc_ack(&s,N(561),false,17,f.serial-1,true)==VMC_REQUEST_RETURN && s.reason==VMC_BAD_DISPLAY);
    before_final();
    assert(vmc_ack(&s,N(561),true,17,f.serial,true)==VMC_REQUEST_RETURN && s.reason==VMC_EXTERNAL_STOP);
    before_final();
    assert(ack(1060)==VMC_REQUEST_RETURN && s.reason==VMC_FRAME_TIMEOUT);
    before_final();
    assert(ack(1059)==VMC_IOS_CHOICE && ack(1061)==VMC_IOS_CHOICE);
}
static void other_exits(void){
    review();key(500,VMC_DOWN);
    assert(tick(560)==VMC_REQUEST_RETURN && s.reason==VMC_CANCEL);
    start(0);key(100,VMC_UP);
    assert(tick(160)==VMC_REQUEST_RETURN && s.reason==VMC_CANCEL);
    start(0);assert(vmc_step(&s,N(80),true,&f)==VMC_REQUEST_RETURN);
    assert(tick(81)==VMC_REQUEST_RETURN && s.reason==VMC_EXTERNAL_STOP);
    start(0);key(7950,VMC_DOWN);
    assert(tick(8010)==VMC_REQUEST_RETURN && s.reason==VMC_TIMEOUT);
    start(0);assert(tick(1010)==VMC_DRAW && tick(1510)==VMC_REQUEST_RETURN);
    assert(s.reason==VMC_FRAME_TIMEOUT);
}
static void *producer(void *unused){
    (void)unused;
    for(unsigned i=1;i<=30000;i++){
        while((uint32_t)(__atomic_load_n(&s.queue.head,__ATOMIC_ACQUIRE)-
                         __atomic_load_n(&s.queue.tail,__ATOMIC_ACQUIRE))>=VMC_CAP)
            sched_yield();
        /* All down pulses shorter than debounce. */
        assert(vmc_observe(&s,17,N(10)+1000u*i,VMC_PON,i%2?0x50:0x10,1));
    }
    return NULL;
}
static void concurrent(void){
    start(0);
    pthread_t th;
    assert(!pthread_create(&th,NULL,producer,NULL));
    while(__atomic_load_n(&s.queue.tail,__ATOMIC_ACQUIRE)<30001u)
        assert(tick(100)==VMC_WAIT);
    assert(!pthread_join(th,NULL));
    assert(s.queue.head==s.queue.tail && !s.held && s.page==VMC_HYPEROS && !s.reason);
}
#define WORDS (VMC_BYTES/4u)
static uint32_t a[WORDS+2],b[WORDS+2],c[WORDS+2],d[WORDS+2];
static size_t copy_max;
static void raster(void){
    struct vmc_raster cache={0};
    const struct vmc_frame scenes[]={
        {2,1,VMC_HYPEROS,8},{2,2,VMC_HYPEROS,7},{2,3,VMC_IOS,8},
        {2,4,VMC_REVIEW,8},{2,5,VMC_RELEASE,7},{2,6,VMC_REVIEW,7},
        {2,7,VMC_RELEASE,6},{2,8,VMC_FINAL_IOS,0}
    };
    size_t n=0;
    for(unsigned i=0;i<sizeof(scenes)/sizeof(scenes[0]);i++){
        struct vmc_raster fresh={0};
        size_t full=0;
        assert(vmc_render(&cache,&scenes[i],a+1,VMC_BYTES,b+1,VMC_BYTES,1120,2436,4480,&n));
        assert(vmc_render(&fresh,&scenes[i],c+1,VMC_BYTES,d+1,VMC_BYTES,1120,2436,4480,&full));
        assert(full==VMC_BYTES && !memcmp(b,d,sizeof(b)) && !memcmp(a,b,sizeof(a)));
        assert(!a[0]&&!b[0]&&!a[WORDS+1]&&!b[WORDS+1]);
        if(i){
            assert(n>0 && n<=1331072u);
            if(n>copy_max)copy_max=n;
        }else assert(n==VMC_BYTES);
    }
    struct vmc_frame bad={2,9,VMC_REVIEW,3};
    assert(!vmc_render(&cache,&bad,a+1,VMC_BYTES,b+1,VMC_BYTES,1206,2622,4864,&n));
    assert(!vmc_render(&cache,&bad,a+1,VMC_BYTES,b+1,VMC_BYTES-1,1120,2436,4480,&n));
    assert(!vmc_render(&cache,&bad,a+1,VMC_BYTES,a+2,VMC_BYTES,1120,2436,4480,&n));
    assert(!vmc_render(&cache,&scenes[0],a+1,VMC_BYTES,b+1,VMC_BYTES,1120,2436,4480,&n));
    bad.seconds=0;
    assert(!vmc_render(&cache,&bad,a+1,VMC_BYTES,b+1,VMC_BYTES,1120,2436,4480,&n));
}
int main(void){
    TEST(timeout());TEST(history(200,450,740,840));TEST(irq_groups());
    TEST(delay());TEST(preconfirmation());TEST(held());TEST(bounce());TEST(hard_limit());
    TEST(stale_session());TEST(overflow());TEST(rollover());TEST(lost());TEST(late_press());
    for(unsigned i=1;i<=4;i++)TEST(fault_on_frame(i));
    TEST(invalid());TEST(other_exits());TEST(concurrent());TEST(raster());
    printf("passed=%u events=30000 raster_states=8 max_delta_bytes=%zu full_bytes=%u\n",
           checks,copy_max,VMC_BYTES);
    return 0;
}
