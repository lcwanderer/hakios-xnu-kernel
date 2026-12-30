// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only the initial screen contains a full render. No read-back of scanout memory.
#include "geometry.h"

enum vm_dirty { VM_STATIC=1, VM_MARKS=2, VM_HINT=4, VM_CLOCK=8 };
struct vm_scene {
    enum lm_view view;
    unsigned seconds;
    int valid;
};

static void vm_copy(uint32_t *src,volatile uint32_t *dest,
                    unsigned x,unsigned y,unsigned w,unsigned h){
    for(unsigned j=0;j<h;j++){
        size_t base=(y+j)*HM_WIDTH+x;
        for(unsigned i=0;i<w;i++)dest[base+i]=src[base+i];
    }
}

static void vm_clear(uint32_t *pixels,unsigned y,unsigned h){
    for(unsigned i=HM_WIDTH*y;i<HM_WIDTH*(y+h);i++)pixels[i]=0xff000000u|DARK;
}

static void vm_static_art(const screen *s){
    banner(s);
    text(s,LEFT,832,"Choose a system",79,960,0,TEXT);
    text(s,LEFT,935,"Choose with the side buttons.",37,946,0,SUB);
    for(int i=0;i<2;i++){
        const int top=1056+i*296;
        rect(s,LEFT,top,RIGHT-LEFT,260,44,EDGE);
        rect(s,LEFT+2,top+2,RIGHT-LEFT-4,256,42,CARD);
        symbol(s,i,180,top+130);
        text(s,288,top+91,i?"iOS":"HyperOS",58,550,0,TEXT);
        text(s,289,top+169,i?"Volume down to highlight":"Default system",32,556,0,SUB);
    }
    rect(s,LEFT,2110,RIGHT-LEFT,2,0,EDGE);
    text(s,LEFT,2210,"Volume up returns to HyperOS.",36,962,0,SUB);
}

static void vm_indicator(const screen *s,int top,int selected){
    // A uniform card fill makes replacing just the 128x128 indicator exact.
    rect(s,858,top-64,128,128,0,CARD);
    dot(s,922,top,52,selected?MINT:EDGE);
    if(!selected)dot(s,922,top,45,CARD);
    else{
        line(s,898,top,916,top+17,8,TEAL);
        line(s,916,top+17,949,top-17,8,TEAL);
    }
}

static unsigned vm_paint(uint32_t *canvas,const struct vm_scene *old,enum lm_view view,
                         unsigned seconds){
    screen scene={canvas};
    const screen *s=&scene;
    unsigned dirty=0;
    if(!old->valid){vm_static_art(s);dirty|=VM_STATIC;}
    if(!old->valid || (old->view==LM_HYPEROS)!=(view==LM_HYPEROS)){
        vm_indicator(s,1186,view==LM_HYPEROS);
        vm_indicator(s,1482,view!=LM_HYPEROS);
        dirty|=VM_MARKS;
    }
    if(!old->valid || old->view!=view || (!old->seconds)!=(!seconds)){
        vm_clear(canvas,1680,144);
        const char *hint=!seconds?(view==LM_IOS?"iOS selected":"HyperOS selected"):
                         view==LM_HYPEROS?"Power selects HyperOS.":
                         view==LM_IOS?"Press Power to review iOS.":
                         view==LM_CONFIRM?"Power confirms. Volume cancels.":"Release Power to confirm.";
        text(s,LEFT,1750,hint,48,960,0,MINT);
        dirty|=VM_HINT;
    }
    if(!old->valid || old->seconds!=seconds){
        vm_clear(canvas,1880,156);
        if(seconds){
            char label[]="8 s";label[0]=(char)('0'+seconds);
            text(s,LEFT,1920,"Return to HyperOS in",36,770,0,SUB);
            text(s,RIGHT,1920,label,40,170,2,TEXT);
            rect(s,LEFT,1990,RIGHT-LEFT,12,6,EDGE);
            rect(s,LEFT,1990,(int)(RIGHT-LEFT)*(int)seconds/8,12,6,MINT);
        }
        dirty|=VM_CLOCK;
    }
    return dirty;
}

static void vm_flush(uint32_t *canvas,volatile uint32_t *dest,unsigned dirty){
    if(dirty&VM_STATIC)vm_copy(canvas,dest,0,0,HM_WIDTH,HM_HEIGHT);
    else{
        if(dirty&VM_MARKS){
            vm_copy(canvas,dest,858,1122,128,128);
            vm_copy(canvas,dest,858,1418,128,128);
        }
        if(dirty&VM_HINT)vm_copy(canvas,dest,60,1680,1000,144);
        if(dirty&VM_CLOCK)vm_copy(canvas,dest,60,1880,1000,156);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
