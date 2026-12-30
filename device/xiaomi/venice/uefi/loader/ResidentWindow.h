// SPDX-License-Identifier: BSD-2-Clause-Patent
// Physical ranges originate from the incoming Image, stock Image and this
// invocation's FDT. No high RAM, forced base, kernel branch or external I/O.
#include "../platform/resident/resident.h"
#define RWIN_LIMIT 40U
struct rw_record {
    uint64_t magic,nonce,outer_bytes,gki_bytes,dtb,dtb_size,initrd,initrd_size;
    uint64_t payload,capacity,used,rd_bytes,top,compact_min,common_min;
    uint64_t claimed,pages,kind,status,geom,binding,held_map,returned_map;
    uint64_t n[3],key[3],complete,branch,mmu;
    struct hrm_desc maps[3][RWIN_LIMIT];
};
_Static_assert(sizeof(struct audit_record)<=0x2800 && sizeof(struct rw_record)==4096,"grant receipt");
static struct rw_record *const rw=(void *)(uintptr_t)(STAMP+0x3000);
static struct hrm_layout rw_layout;
static struct hrm_span banks[128],excluded[192];
static int rw_capture(unsigned index) {
    static _Alignas(8) uint8_t buffer[8192];
    uint64_t n=sizeof(buffer),stride;uint32_t version;
    if(index>=3||EFI_ERROR(BS->get_memory_map(&n,buffer,&rw->key[index],&stride,&version))||
       version!=1 || stride<sizeof(efi_memory_descriptor)||stride>256||(stride&7)||
       n>sizeof(buffer)||!n||n%stride||n/stride>RWIN_LIMIT)return 0;
    rw->n[index]=n/stride;
    for(uint64_t i=0;i<rw->n[index];i++) {
        const efi_memory_descriptor *m=(const void *)(buffer+i*stride);
        if(!m->pages||m->pages>0x8500||!region_ok(m->phys_start,m->pages<<12))return 0;
        rw->maps[index][i]=(struct hrm_desc){{m->phys_start,m->pages<<12},m->type,m->attribute};
    }
    return 1;
}
static int rw_regions(const void *tree,const struct payload_info *pi) {
    memset(rw,0,sizeof(*rw));rw->nonce=REG(CNTVCT_EL0);
    int mem=fdt_path_offset(tree,"/memory"),reserved=fdt_path_offset(tree,"/reserved-memory");
    int chosen=fdt_path_offset(tree,"/chosen"),n,node;
    if(mem<0||reserved<0||chosen<0||fdt_num_mem_rsv(tree)!=0)return 0;
    size_t nb=0,ne=0;
    const uint8_t *p=fdt_getprop(tree,mem,"reg",&n);
    if(!p||n<16||n%16||n>128*16)return 0;
    for(int i=0;i<n;i+=16)if(be(p+i+8))banks[nb++]=(struct hrm_span){be(p+i),be(p+i+8)};
    fdt_for_each_subnode(node,tree,reserved) {
        p=fdt_getprop(tree,node,"reg",&n);
        if(!p){if(n!=-FDT_ERR_NOTFOUND)return 0;continue;}
        if(n<16||n%16)return 0;
        for(int i=0;i<n;i+=16) {
            if(ne>=192)return 0;
            excluded[ne++]=(struct hrm_span){be(p+i),be(p+i+8)};
        }
    }
    if(node!=-FDT_ERR_NOTFOUND||ne!=note->reserved_count)return 0;
    p=fdt_getprop(tree,chosen,"linux,initrd-start",&n);if(!p||n!=8)return 0;
    rw->initrd=be(p);
    p=fdt_getprop(tree,chosen,"linux,initrd-end",&n);
    if(!p||n!=8||be(p)<=rw->initrd)return 0;
    rw->initrd_size=be(p)-rw->initrd;
    rw->dtb=(uintptr_t)tree;rw->dtb_size=fdt_totalsize(tree);
    // Header fields only, inside the carrier whose presence was validated by SEC.
    const volatile uint64_t *image=(const volatile void *)(uintptr_t)HLOS_START;
    const volatile uint64_t *stock=(const volatile void *)(uintptr_t)HRM_GKI;
    if((uint32_t)image[7]!=0x644d5241 ||(uint32_t)stock[7]!=0x644d5241 ||
       image[1] || stock[1] ||image[3]!=10||stock[3]!=10)return 0;
    rw->outer_bytes=image[2];rw->gki_bytes=stock[2];
    rw->payload=PAYLOAD_BASE;rw->capacity=PAYLOAD_MAX_SIZE;rw->used=PAYLOAD_BYTES;
    rw->rd_bytes=pi->ramdisk_size;
#ifdef VENICE_PUBLIC_SESSION
    if(note->low!=0xfffffff007004000ULL||note->high!=0xfffffff00867c000ULL||
       note->entry!=0xfffffff007554488ULL||pi->kernel_size!=18697168||rw->rd_bytes!=32768)return 0;
#else
    if(note->low!=0xfffffff007004000ULL||note->high!=0xfffffff008820000ULL||
       note->entry!=0xfffffff007533488ULL||pi->kernel_size!=20422640||rw->rd_bytes!=32768)return 0;
#endif
    rw->top=note->high-0xfffffff007000000ULL+rw->rd_bytes+0x14000;
    rw->compact_min=rw->top+0x4000000;rw->common_min=note->min_needed;
    rw_layout=(struct hrm_layout){
        {HLOS_START,0xb160000},{HRM_GKI,HRM_GKI_BYTES},{rw->dtb,rw->dtb_size},
        {rw->initrd,rw->initrd_size},{HRM_WINDOW,HRM_CAPACITY},{PAYLOAD_BASE,PAYLOAD_MAX_SIZE},
        {0xcfec0000,0x40000},0xb160000,HRM_GKI_FILE,PAYLOAD_BYTES,rw->top};
    const struct hrm_handoff observed={{HLOS_START,rw->outer_bytes},{HRM_GKI,rw->gki_bytes},
        {rw->dtb,rw->dtb_size},{rw->initrd,rw->initrd_size}};
    rw->geom=hrm_geometry(&rw_layout,banks,nb,excluded,ne);
    rw->binding=hrm_compare_handoff(&rw_layout,&observed);
    return rw->nonce && !rw->geom && !rw->binding && rw_capture(0);
}
static int rw_check_held(void) {
    rw->claimed=win_base;rw->pages=win_size>>12;rw->kind=EfiLoaderData;
    if(win_base!=HRM_WINDOW || win_size!=HRM_CAPACITY || !rw_capture(1))return 0;
    const struct hrm_claim claim={win_base,win_size>>12,EfiLoaderData,0};
    rw->held_map=hrm_compare_maps(&rw_layout,rw->maps[0],rw->n[0],&claim,rw->maps[1],rw->n[1]);
    return !rw->held_map;
}
static int rw_check_released(void) {
    if(!rw_capture(2))return 0;
    const struct hrm_claim claim={rw->claimed,rw->pages,rw->kind,0};
    rw->returned_map=hrm_compare_maps(&rw_layout,rw->maps[2],rw->n[2],&claim,rw->maps[1],rw->n[1]);
    if(rw->returned_map || rw->key[0]==rw->key[1] || rw->key[1]==rw->key[2])return 0;
    rw->complete=1;rw->magic=0x48414b4952573031ULL;
    return 1;
}
