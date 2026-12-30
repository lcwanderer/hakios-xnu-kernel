// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "menu.h"
enum lm_view { LM_HYPEROS, LM_IOS, LM_CONFIRM, LM_RELEASE };
#include "paint.inc"
_Static_assert(HM_WIDTH==VMC_W && HM_HEIGHT==VMC_H, "physical panel mismatch");

static enum lm_view view(enum vmc_page page){
    switch(page){
    case VMC_IOS:case VMC_FINAL_IOS:return LM_IOS;
    case VMC_REVIEW:return LM_CONFIRM;
    case VMC_RELEASE:return LM_RELEASE;
    default:return LM_HYPEROS;
    }
}

bool vmc_render(struct vmc_raster *cache,const struct vmc_frame *frame,
                uint32_t *work,size_t work_bytes,uint32_t *output,size_t output_bytes,
                unsigned width,unsigned height,unsigned stride,size_t *bytes_copied){
    uintptr_t a=(uintptr_t)work,b=(uintptr_t)output;
    if(!cache || !frame || !work || !output || !bytes_copied || !frame->epoch ||
       !frame->serial || (unsigned)frame->page>VMC_FINAL_IOS || frame->seconds>8 ||
       (frame->seconds==0)!=(frame->page==VMC_FINAL_IOS) ||
       width!=VMC_W || height!=VMC_H || stride!=VMC_STRIDE ||
       ((a|b)&3u) || work_bytes<VMC_BYTES || output_bytes<VMC_BYTES ||
       a>UINTPTR_MAX-VMC_BYTES || b>UINTPTR_MAX-VMC_BYTES ||
       (a<b+VMC_BYTES && b<a+VMC_BYTES))return false;
    bool valid=cache->previous.serial!=0;
    if(valid && (frame->epoch!=cache->previous.epoch ||
                 frame->serial<=cache->previous.serial ||
                 cache->work_address!=a || cache->output_address!=b))return false;
    struct vm_scene old={view(cache->previous.page),cache->previous.seconds,valid};
    unsigned dirty=vm_paint(work,&old,view(frame->page),frame->seconds);
    vm_flush(work,output,dirty);
    *bytes_copied=(dirty&VM_STATIC)?VMC_BYTES:4u*(
        ((dirty&VM_MARKS)?2u*128u*128u:0u)+((dirty&VM_HINT)?1000u*144u:0u)+
        ((dirty&VM_CLOCK)?1000u*156u:0u));
    cache->previous=*frame;
    cache->work_address=a;
    cache->output_address=b;
    return true;
}
