// SPDX-License-Identifier: BSD-2-Clause-Patent
// Render into caller-owned pages only. A completed frame here never proves scanout.
#include "../peripherals/menu/venice_menu.h"
#define MENU_BYTES (HM_WIDTH*HM_HEIGHT*4ULL)
#define CANARY_BYTES 4096ULL
struct hv_frame_evidence {
    uint64_t magic,rev,width,height,stride,bytes,nonce,finished,checksum,guards,cleared;
    uint64_t selected,seconds,blockers,gop,console,submitted,observed,keys;
};
_Static_assert(sizeof(struct hv_frame_evidence)==152 && sizeof(struct audit_record)<=0x3000,"frame record");
static int stage_frame(void) {
    if(win_base!=0xca000000 || win_size!=BASE_ALIGN || MENU_BYTES+2*CANARY_BYTES>win_size)return 0;
    struct hv_frame_evidence *f=(void *)(uintptr_t)(STAMP+0x3000);
    memset(f,0,sizeof(*f));
    uint8_t *base=(void *)(uintptr_t)win_base;
    uint8_t *image=base+CANARY_BYTES;
    struct hm_menu menu;
    struct hm_surface fb={image,MENU_BYTES,HM_WIDTH*4,HM_RGBA8888};
    for(unsigned i=0;i<CANARY_BYTES;i++){base[i]=0x5a;image[MENU_BYTES+i]=0xa5;}
    f->rev=9;f->width=HM_WIDTH;f->height=HM_HEIGHT;f->stride=fb.stride_bytes;f->bytes=fb.bytes;
    f->nonce=REG(CNTVCT_EL0);
    if(hm_init(&menu,0,HM_CURRENT_BLOCKERS)!=HM_REDRAW)return 0;
    int rc=hm_render(&menu,&fb);
    __asm__ volatile("dsb sy":::"memory");
    f->finished=REG(CNTVCT_EL0);
    f->selected=menu.selected;f->seconds=menu.seconds;f->blockers=menu.blockers;
    f->gop=note->gop;f->console=ST->con_in!=NULL;
    volatile uint64_t *mem=(volatile void *)image;
    uint64_t hash=14695981039346656037ULL;
    for(unsigned i=0;i<MENU_BYTES/8;i++)hash=(hash^mem[i])*1099511628211ULL;
    f->checksum=hash;
    int ok=!rc && f->finished>f->nonce && f->nonce && !f->selected && f->seconds==8 && f->blockers==15;
    for(unsigned i=0;i<CANARY_BYTES;i++)if(base[i]!=0x5a || image[MENU_BYTES+i]!=0xa5)ok=0;
    if(ok)f->guards=CANARY_BYTES*2;
    volatile uint64_t *all=(volatile void *)base;
    for(unsigned i=0;i<(MENU_BYTES+2*CANARY_BYTES)/8;i++)all[i]=0;
    __asm__ volatile("dsb sy":::"memory");
    for(unsigned i=0;i<(MENU_BYTES+2*CANARY_BYTES)/8;i++)if(all[i])ok=0;
    if(ok){f->cleared=MENU_BYTES+2*CANARY_BYTES;f->magic=0x48414b4946524d31ULL;}
    return ok;
}
