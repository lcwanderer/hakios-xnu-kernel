// SPDX-License-Identifier: BSD-2-Clause-Patent
// A synchronous child and its own parent share a single typed status record.
// No pointers or strings in the record copied to the normal return receipt.
#ifndef VENICE_BOOT_MAILBOX_H
#define VENICE_BOOT_MAILBOX_H
#define VPM_GUID {0x6de1cc1f,0x627e,0x4a18,{0x88,0x12,0x45,0xd1,0x8b,0x46,0x45,0xa5}}
#define VPM_TAG 0x31425056u
#ifdef VPM_EDK
typedef UINT32 vpm_u32;
#else
typedef uint32_t vpm_u32;
#endif
struct vpm_summary {
    vpm_u32 magic, bytes, phase, decoder_status, mask, steps, lines, reserved;
};
struct vpm_exchange {
    void *child;
    struct vpm_summary summary;
};
#ifndef VPM_EDK
#include "inner.h"
static struct vpm_summary *vpm_current;
static int vpm_bind(const efi_system_table *st,efi_handle image) {
    static const efi_guid id=VPM_GUID;
    struct vpm_exchange *link=NULL;
    unsigned found=0;
    if(!image||!st||!st->tables||st->nr_tables>128||vpm_current)return 0;
    for(uint64_t i=0;i<st->nr_tables;i++){
        if(!memcmp(&st->tables[i].guid,&id,sizeof(id))){
            ++found;link=st->tables[i].table;
        }
    }
    if(found!=1||!link||((uintptr_t)link&7)||link->child!=image)return 0;
    struct vpm_summary *v=&link->summary;
    if(v->magic!=VPM_TAG||v->bytes!=sizeof(*v)||v->phase||v->decoder_status||
       v->mask||v->steps||v->lines||v->reserved)return 0;
    vpm_current=v;v->phase=1;
    return 1;
}
static void vpm_accept(const char *data,uint64_t bytes) {
    if(!vpm_current||vpm_current->phase!=2||!data||!bytes)return;
    struct hbo_result bits={0};
    const int rc=hbo_returned(data,bytes,&bits);
    vpm_current->decoder_status=(uint32_t)rc;
    if(rc==HBO_OK){
        vpm_current->mask=bits.mask;
        vpm_current->steps=bits.steps;
        vpm_current->lines=bits.observed_lines;
    }
    vpm_current->phase=3;
}
#endif
#endif
