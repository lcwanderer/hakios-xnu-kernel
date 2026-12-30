// SPDX-License-Identifier: BSD-2-Clause-Patent
// An instrumented XNU entry that returns before changing CPU state. Only the
// two reviewed basic-block ranges from the pinned DEVELOPMENT build may run.
#include "EntryWords.h"
#ifdef VENICE_KER00_TRACE
#include "IrqFixture.h"
#define VEXEC_LO 0xca550000ULL
#define VEXEC_END 0xca553000ULL
#define VSTART 0xca550488ULL
#define VFIRST 0xca55205cULL
#define VMAGIC 0x48414b49454e3031ULL
_Static_assert(sizeof(irq_extent)==VEXEC_END-VEXEC_LO&&sizeof(entry_words)==232,"fixed entry test");
#elif defined(VENICE_TABLE_TRACE)
#define VEXEC_LO 0xca533000ULL
#define VEXEC_END 0xca536000ULL
#define VSTART 0xca533488ULL
#define VFIRST 0xca53505cULL
#define VMAGIC 0x48414b49454e3032ULL
#else
#define VEXEC_LO 0xca52f000ULL
#define VEXEC_END 0xca532000ULL
#define VSTART 0xca52f488ULL
#define VFIRST 0xca53105cULL
#define VMAGIC 0x48414b49454e3031ULL
#endif
#define VEXEC_PAGES ((VEXEC_END-VEXEC_LO)/4096)
#define VCODE 1U /* EFI_LOADER_CODE */
struct hv_entry_tx {
    uint64_t code_start, code_size, kind, exec_pc, first_pc, nonce, args, status;
    uint64_t rd, rd_bytes, rd_verified, adt, top, cleaned, returning, magic;
};
_Static_assert(sizeof(struct hv_entry_tx)==128 && sizeof(struct boot_args)<=0x4000,"entry structures");
_Static_assert(offsetof(struct boot_args,virtBase)==8 && offsetof(struct boot_args,physBase)==16 &&
               offsetof(struct boot_args,memSize)==24,"XNU prefix ABI");
static struct hv_entry_tx *const tx=(void *)(uintptr_t)(STAMP+0x3200);
static volatile uint64_t *const rx=(void *)(uintptr_t)(STAMP+0x3400);
static int split_state;
static int reserve_execution(void){
    memset(tx,0,sizeof(*tx));
    for(unsigned i=0;i<32;i++)rx[i]=~0ULL;
    if(win_base!=0xca000000 || win_size!=BASE_ALIGN ||
       EFI_ERROR(BS->free_pages(VEXEC_LO,VEXEC_PAGES)))return 0;
    split_state=1;
    uint64_t addr=VEXEC_LO;
    if(EFI_ERROR(BS->allocate_pages(AllocateAddress,VCODE,VEXEC_PAGES,&addr)))return 0;
    if(addr!=VEXEC_LO){BS->free_pages(addr,VEXEC_PAGES);return 0;}
    split_state=2;
    static _Alignas(8) uint8_t map[8192];
    uint64_t bytes=sizeof(map),key=0,stride=0;
    uint32_t ver=0;
    if(EFI_ERROR(BS->get_memory_map(&bytes,map,&key,&stride,&ver)) || ver!=1 ||
       stride<sizeof(efi_memory_descriptor) || stride>256 || (stride&7) ||
       !bytes || bytes>sizeof(map) || bytes%stride)return 0;
    uint64_t cur=FW_START;
    unsigned seen=0;
    for(uint64_t i=0;i<bytes;i+=stride) {
        const efi_memory_descriptor *d=(const void *)(map+i);
        if(d->phys_start!=cur || !d->pages || d->pages>(FW_END-cur)/4096)return 0;
        cur+=d->pages<<12;
        if(!overlaps(win_base,win_size,d->phys_start,d->pages<<12))continue;
        if(d->phys_start==VEXEC_LO && cur==VEXEC_END && d->type==VCODE)seen|=2;
        else if(d->phys_start<=win_base && cur==VEXEC_LO && d->type==EfiLoaderData)seen|=1;
        else if(d->phys_start==VEXEC_END && cur>=win_base+win_size && d->type==EfiLoaderData)seen|=4;
        else return 0;
    }
    if(cur!=FW_END || seen!=7)return 0;
    tx->code_start=VEXEC_LO;tx->code_size=VEXEC_END-VEXEC_LO;tx->kind=VCODE;
    return 1;
}
static int release_execution(void) {
    if(!split_state)return !EFI_ERROR(BS->free_pages(win_base,win_size>>12));
    int ok=1;
    if(split_state==2 && EFI_ERROR(BS->free_pages(VEXEC_LO,VEXEC_PAGES)))ok=0;
    if(EFI_ERROR(BS->free_pages(win_base,(VEXEC_LO-win_base)>>12)))ok=0;
    if(EFI_ERROR(BS->free_pages(VEXEC_END,(win_base+win_size-VEXEC_END)>>12)))ok=0;
    split_state=0;return ok;
}
typedef uint64_t (*entry_fn)(const struct boot_args *,volatile uint64_t *,uint64_t,uint64_t,uint64_t,uint64_t);
#ifdef VENICE_TABLE_TRACE
// This is a detached table pool. TTBR and SCTLR are never written.
#define PT_POOL 0xca1de000ULL
static int verify_bootstrap_tables(void) {
    static const uint64_t expect[]={PT_POOL,16384,PT_POOL+0x2003,PT_POOL+0x3003,
        0x00400000ca000601ULL,0x00400000cbc00601ULL,15,2048};
    for(unsigned i=0;i<8;i++)if(rx[9+i]!=expect[i])return 0;
    for(unsigned i=17;i<32;i++)if(rx[i])return 0;
    const volatile uint64_t *pool=(const volatile void *)(uintptr_t)PT_POOL;
    // Check both L1 roots and every L2 entry, including all 2016 empty slots.
    uint64_t verified=0;
    for(unsigned i=0;i<2048;i++){
        uint64_t wanted=0;
        if(i==3)wanted=expect[2];
        if(i==512+192)wanted=expect[3];
        if(i>=1024+80 && i<1024+95)wanted=expect[4]+((uint64_t)(i-1024-80)<<21);
        if(i>=1536+56 && i<1536+71)wanted=expect[4]+((uint64_t)(i-1536-56)<<21);
        if(pool[i]!=wanted)return 0;
        verified++;
    }
    volatile uint64_t *stamp=(volatile void *)(uintptr_t)(STAMP+0x3300);
    stamp[0]=verified;stamp[1]=REG(SCTLR_EL1)&5;
    return verified==2048 && !stamp[1];
}
#endif
static int call_entry(const struct payload_info *pi,struct hv_stage *r) {
    if(r->base+r->entry_offset!=VSTART || VEXEC_END>r->base+r->span ||
       r->span>win_size-0x1c000 || (r->span&0x3fff) || split_state!=2 ||
       !pi->ramdisk || pi->ramdisk_size!=0x8000 || (REG(SCTLR_EL1)&5) ||
       (REG(DAIF)&0x3c0)!=0x3c0 || *(volatile const uint32_t *)(uintptr_t)VSTART!=0x140006f5)return 0;
    for(size_t i=0;i<sizeof(entry_words)/sizeof(*entry_words);i++)
        if(((volatile const uint32_t *)(uintptr_t)VFIRST)[i]!=entry_words[i])return 0;
#ifdef VENICE_KER00_TRACE
    if(r->base!=win_base||r->span!=23560192||r->entry_offset!=0x550488||
       memcmp((const void *)(uintptr_t)VEXEC_LO,irq_extent,sizeof irq_extent))return 0;
#endif
    // This is the compact 32 MiB staging view. It deliberately cannot satisfy
    // the normal kernel's bootstrap size. No high RAM is described as owned.
    tx->rd=r->base+r->span;tx->rd_bytes=pi->ramdisk_size;
    tx->adt=tx->rd+tx->rd_bytes;tx->args=tx->adt+0x10000;tx->top=tx->args+0x4000;
    if(tx->top>win_base+win_size-PANIC_LOG_RESERVE)return 0;
    void *ram=(void *)(uintptr_t)tx->rd;
    memset(ram,0,tx->top-tx->rd);memcpy(ram,pi->ramdisk,tx->rd_bytes);
    void *dt=(void *)(uintptr_t)tx->adt;
    memcpy(dt,note->adt,note->adt_length);
    struct boot_args *ba=(void *)(uintptr_t)tx->args;
    ba->revision=2;ba->version=2;ba->virtBase=note->low-(r->base-win_base);ba->physBase=win_base;
    ba->memSize=ba->memSizeActual=win_size-PANIC_LOG_RESERVE;
    ba->topOfKernelData=tx->top;
    ba->deviceTreeP=ba->virtBase+(tx->adt-win_base);ba->deviceTreeLength=note->adt_length;
    memcpy(ba->commandLine,VENICE_ARGS,sizeof(VENICE_ARGS));
    tx->exec_pc=VSTART;tx->first_pc=VFIRST;tx->nonce=REG(CNTVCT_EL0);
    int ok=tx->nonce && !memcmp(ram,pi->ramdisk,tx->rd_bytes) && !memcmp(dt,note->adt,note->adt_length);
#ifdef VENICE_TABLE_TRACE
#ifdef VENICE_PRIVATE_TREE
    if(!ok || !fill_private_tree(dt,ba))ok=0;
#endif
    if(ba->virtBase!=0xfffffff007000000ULL || tx->args!=0xcb838000 ||
       tx->top!=0xcb83c000 || PT_POOL<r->base || PT_POOL+0x4000>VEXEC_LO)ok=0;
    for(unsigned j=0;j<2048;j++)if(((const volatile uint64_t *)(uintptr_t)PT_POOL)[j])ok=0;
#endif
    if(ok) {
        tx->rd_verified=tx->rd_bytes;
        // Entry requires MMU and D-cache off, as established by the boot shim.
        __asm__ volatile("dsb sy":::"memory");
        for(uintptr_t ptr=VEXEC_LO;ptr<VEXEC_END;ptr+=16)
            __asm__ volatile("ic ivau, %0"::"r"(ptr):"memory");
        __asm__ volatile("dsb sy\n isb":::"memory");
        r->branch=1;
        tx->status=((entry_fn)(uintptr_t)VSTART)(ba,rx,256,0,tx->nonce,VMAGIC);
        __asm__ volatile("dsb sy\n isb":::"memory");
        ok=!tx->status && rx[0]==VMAGIC && !rx[1] && rx[2]==VFIRST && rx[3]==tx->nonce &&
           rx[4]==2 && rx[5]==2 && rx[6]==ba->virtBase && rx[7]==win_base && rx[8]==ba->memSize;
#ifdef VENICE_TABLE_TRACE
        if(!verify_bootstrap_tables())ok=0;
#else
        for(unsigned i=9;i<32;i++)if(rx[i])ok=0;
#endif
        if(ok)tx->returning=1;
    }
    volatile uint64_t *p=(volatile void *)(uintptr_t)tx->rd;
    for(uint64_t i=0;i<(tx->top-tx->rd)/8;i++)p[i]=0;
    for(uint64_t i=0;i<(tx->top-tx->rd)/8;i++)if(p[i])ok=0;
#ifdef VENICE_PRIVATE_TREE
    if(ok) {
        secret_status->cleared=secret_status->private_bytes;
        secret_status->tag=0x56454e5052563031ULL;
    }
#endif
    if(ok){tx->cleaned=tx->top-tx->rd;tx->magic=VMAGIC;}
    return ok;
}
