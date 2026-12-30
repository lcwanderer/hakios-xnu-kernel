// SPDX-License-Identifier: BSD-2-Clause-Patent
// One reviewed, position-fixed boot diagnostic per invocation. The kernel
// payload is parsed for sizing only. No DT flag can select executable bytes.
#include "El1Program.h"
#include "../display/BootReason.h"
#define LAB_CODE 0xcbe00000ULL
#define LAB_DATA (LAB_CODE+4096)
#define LAB_LIMIT (LAB_DATA+16384)
#define LAB_RECORD (STAMP+0x3000)
_Static_assert(sizeof(struct audit_record)<=0x3000 && sizeof(el1_program)==4096,"EL1 page layout");
struct lab_receipt {
    uint64_t tag, revision, code, data, nonce, result, map_mask, restore_mask;
    uint64_t el, spsel, daif, sctlr_flags, pa, fgt, tgran4, tcrx;
    uint64_t s1pie, gcs, tcr_ips, epd1, clear_bytes, release_mask, words, reserved;
    int64_t reason_rc;
    struct hv_boot_reason reason;
    uint64_t reserved2[3], reply[16];
};
_Static_assert(sizeof(struct lab_receipt)==384 && offsetof(struct lab_receipt,reply)==256,"cold record ABI");
static struct lab_receipt *const lab=(void *)(uintptr_t)LAB_RECORD;
struct reg_set { uint64_t ctl,tcr,base0,base1,mair,vbar,daif,spsel; };
static inline void sample_set(struct reg_set *r) {
    r->ctl=REG(SCTLR_EL1);r->tcr=REG(TCR_EL1);
    r->base0=REG(TTBR0_EL1);r->base1=REG(TTBR1_EL1);
    r->mair=REG(MAIR_EL1);r->vbar=REG(VBAR_EL1);
    r->daif=REG(DAIF);r->spsel=REG(SPSel);
}
static int lab_layout(void) {
    static _Alignas(8) uint8_t map[8192];
    uint64_t n=sizeof(map),key=0,stride=0;
    uint32_t ver=0;
    if(EFI_ERROR(BS->get_memory_map(&n,map,&key,&stride,&ver)) || ver!=1 ||
       stride<sizeof(efi_memory_descriptor)||stride>256||(stride&7)||!n||n>sizeof(map)||n%stride)return 0;
    uint64_t cur=FW_START;
    for(uint64_t pos=0;pos<n;pos+=stride){
        const efi_memory_descriptor *d=(const void *)(map+pos);
        if(d->phys_start!=cur || !d->pages || d->pages>(FW_END-cur)/4096)return 0;
        cur+=d->pages<<12;
        if(!overlaps(win_base,win_size,d->phys_start,d->pages<<12))continue;
        if(d->phys_start<=win_base && cur==LAB_CODE && d->type==EfiLoaderData)lab->map_mask|=1;
        else if(d->phys_start==LAB_CODE && cur==LAB_DATA && d->type==1)lab->map_mask|=2;
        else if(d->phys_start==LAB_DATA && cur>=win_base+win_size && d->type==EfiLoaderData)lab->map_mask|=4;
        else return 0;
    }
    return cur==FW_END && lab->map_mask==7;
}
static int lab_reclaim(unsigned state){
    if(!state)return !EFI_ERROR(BS->free_pages(win_base,win_size>>12));
    if(state==2 && !EFI_ERROR(BS->free_pages(LAB_CODE,1)))lab->release_mask|=2;
    if(!EFI_ERROR(BS->free_pages(win_base,(LAB_CODE-win_base)>>12)))lab->release_mask|=1;
    if(!EFI_ERROR(BS->free_pages(LAB_DATA,(win_base+win_size-LAB_DATA)>>12)))lab->release_mask|=4;
    return lab->release_mask==7;
}
static int run_el1(const void *tree) {
    memset(lab,0,sizeof(*lab));lab->revision=LAB_REVISION;
    lab->reason_rc=hv_boot_reason_fdt(tree,fdt_totalsize(tree),&lab->reason);
    if(win_base!=0xca000000ULL||win_size!=BASE_ALIGN || LAB_LIMIT>win_base+win_size ||
       (REG(SCTLR_EL1)&0x2001005) || REG(SPSel)!=1 || REG(DAIF)!=0x3c0 || REG(CurrentEL)!=4){
        lab_reclaim(0);return 0;
    }
    if(EFI_ERROR(BS->free_pages(LAB_CODE,1))){lab_reclaim(0);return 0;}
    uint64_t a=LAB_CODE;
    if(EFI_ERROR(BS->allocate_pages(AllocateAddress,1,1,&a))){lab_reclaim(1);return 0;}
    if(a!=LAB_CODE){BS->free_pages(a,1);lab_reclaim(1);return 0;}
    if(!lab_layout()){lab_reclaim(2);return 0;}
    lab->code=LAB_CODE;lab->data=LAB_DATA;
    uint64_t mmfr=REG(ID_AA64MMFR0_EL1),ext=REG(S3_0_C0_C7_3);
    lab->pa=mmfr&15;lab->fgt=(mmfr>>56)&15;lab->tgran4=(mmfr>>28)&15;
    lab->tcrx=ext&15;lab->s1pie=(ext>>8)&15;lab->gcs=(REG(ID_AA64PFR1_EL1)>>44)&15;
    struct reg_set before,after;
    sample_set(&before);
    lab->el=REG(CurrentEL)>>2;lab->spsel=before.spsel;lab->daif=before.daif;
    lab->sctlr_flags=before.ctl&0x2001005;lab->tcr_ips=(before.tcr>>32)&7;lab->epd1=(before.tcr>>23)&1;
    volatile uint64_t *mem=(volatile void *)(uintptr_t)LAB_CODE;
    for(size_t i=0;i<(LAB_LIMIT-LAB_CODE)/8;i++)mem[i]=0;
    for(size_t i=0;i<512;i++)mem[i]=el1_program[i];
    __asm__ volatile("dsb sy":::"memory");
    int ok=1;
    for(size_t i=0;i<512;i++)if(mem[i]!=el1_program[i])ok=0;
    for(size_t i=512;i<(LAB_LIMIT-LAB_CODE)/8;i++)if(mem[i])ok=0;
    lab->nonce=REG(CNTVCT_EL0);
    if(ok && lab->nonce) {
        for(uintptr_t i=LAB_CODE;i<LAB_DATA;i+=16)__asm__ volatile("ic ivau, %0"::"r"(i):"memory");
        __asm__ volatile("dsb sy\n isb":::"memory");
        typedef uint64_t (*lab_fn)(void *,uint64_t);
        lab->result=((lab_fn)(uintptr_t)LAB_CODE)((void *)(uintptr_t)LAB_DATA,lab->nonce);
        __asm__ volatile("dsb sy\n isb":::"memory");
        sample_set(&after);
#define CMP_REG(field,b) if(before.field==after.field)lab->restore_mask|=(1ULL<<(b))
        CMP_REG(ctl,0); CMP_REG(tcr,1); CMP_REG(base0,2); CMP_REG(base1,3);
        CMP_REG(mair,4); CMP_REG(vbar,5); CMP_REG(daif,6); CMP_REG(spsel,7);
#undef CMP_REG
        for(unsigned i=0;i<16;i++)lab->reply[i]=mem[512+i];
        for(size_t i=0;i<512;i++)if(mem[i]!=el1_program[i])ok=0;
        lab->words=16;
        if(lab->restore_mask!=255)ok=0;
    }else ok=0;
    for(size_t i=0;i<(LAB_LIMIT-LAB_CODE)/8;i++)mem[i]=0;
    __asm__ volatile("dsb sy":::"memory");
    for(size_t i=0;i<(LAB_LIMIT-LAB_CODE)/8;i++)if(mem[i])ok=0;
    if(ok)lab->clear_bytes=LAB_LIMIT-LAB_CODE;
    if(!lab_reclaim(2) || !ok)return 0;
    lab->tag=0x56454e454c313031ULL;
    return 1;
}
