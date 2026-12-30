// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stage data in an owned allocation. The only output is a bounded measurement.
// Neither the body of the Mach-O nor init is ever used as a function pointer.
#include "../platform/normal/plan.h"
struct stage_proof {
    uint64_t marker,version,segments,copied,zeroed,checked,image_start,image_end;
    uint64_t disk,disk_bytes,tree,tree_public,tree_work,args,args_bytes,top;
    uint64_t entry,va,extent,table_count,page_size,flags,command_bytes;
    uint64_t acquired,compared,seed_size,boot_args_equal,md0_equal,branch,mount,erased_bytes,cleared;
};
_Static_assert(sizeof(struct stage_proof)==256 && sizeof(struct audit_record)<=0x2800,"stage record layout");
static volatile struct stage_proof *const proof=(volatile void *)(uintptr_t)(STAMP+0x2800);
static int data_stage(const struct payload_info *pi){
    memset((void *)proof,0,sizeof(*proof));proof->version=1;
    if(!rw->nonce || rw->geom || rw->binding || rw->held_map || win_base!=HRM_WINDOW ||
       win_size!=HRM_CAPACITY || !note->claim || !pi->ramdisk || pi->ramdisk_size!=32768 ||
       !note->adt_length || note->adt_length>8192 || (uintptr_t)pi->kernel%8 ||
       (uintptr_t)pi->ramdisk%8)return 0;
    const struct hkn_request q={win_base,win_size,note->low,note->high,note->entry,
        0xfffffff0071de000ULL,0xfffffff0071e6000ULL,pi->ramdisk_size,(uint32_t)note->adt_length+292,HKN_COMPACT};
    struct hkn_plan p;
    if(hkn_layout(&q,&p) || p.va!=0xfffffff007000000ULL || p.image_pa!=0xc8004000ULL ||
       p.rd_pa!=0xc9820000ULL || p.image_end_pa!=p.rd_pa || p.dt_pa!=0xc9828000ULL ||
       p.args_pa!=0xc9838000ULL || p.top_pa!=0xc983c000ULL || p.required_table_pages!=4 ||
       p.mapped_end_pa<p.top_pa+(64ULL<<20) || p.top_pa>=win_base+win_size-PANIC_LOG_RESERVE)return 0;
    const struct mach_header_64 *mh=(const void *)pi->kernel;
    if(mh->filetype!=2 || mh->cputype!=0x100000c || mh->cpusubtype || !(mh->flags&1) ||
       mh->ncmds>128 || pi->kernel_size!=20422640)return 0;
    const struct segment_command_64 *parts[16];
    uint64_t at=sizeof(*mh),next=q.image_low,disk=0;
    unsigned n=0,entry=0,threads=0;
    // kernel_layout has already checked all file offsets and command bounds.
    for(unsigned i=0;i<mh->ncmds;i++){
        const struct load_command *lc=(const void *)(pi->kernel+at);
        at+=lc->cmdsize;
        if(lc->cmd==LC_DYLD_CHAINED_FIXUPS)return 0;
        if(lc->cmd==LC_UNIXTHREAD) {
            const uint32_t *t=(const void *)lc;
            if(lc->cmdsize!=288 || t[2]!=6 || t[3]!=68)return 0;
            ++threads;
        }
        if(lc->cmd!=LC_SEGMENT_64)continue;
        const struct segment_command_64 *s=(const void *)lc;
        if(!s->vmsize)continue;
        if(n>=16 || s->vmaddr!=next || (s->vmaddr&0x3fff) || (s->vmsize&0x3fff) ||
           s->fileoff!=disk || (s->filesize&7) || (s->initprot&6)==6 || (s->maxprot&6)==6 ||
           (s->initprot&~s->maxprot) || s->vmsize>q.image_high-next)return 0;
        if(s->vmaddr<=q.entry && q.entry-s->vmaddr<s->filesize && s->initprot==5)++entry;
        disk+=s->filesize;next+=s->vmsize;parts[n++]=s;
    }
    if(n!=10 || threads!=1 || entry!=1 || disk!=pi->kernel_size || next!=q.image_high ||
       at!=sizeof(*mh)+mh->sizeofcmds)return 0;
    struct boot_args expected;
    if(hkn_args(&q,VENICE_STAGE_COMMAND,sizeof(VENICE_STAGE_COMMAND),&expected))return 0;
    proof->segments=n;proof->copied=disk;proof->zeroed=next-q.image_low-disk;
    proof->image_start=p.image_pa;proof->image_end=p.image_end_pa;proof->disk=p.rd_pa;
    proof->disk_bytes=q.rd_bytes;proof->tree=p.dt_pa;proof->tree_public=note->adt_length;
    proof->tree_work=q.tree_bytes;proof->args=p.args_pa;proof->args_bytes=sizeof(expected);
    proof->top=p.top_pa;proof->entry=p.entry_pa;proof->va=p.va;proof->extent=p.extent;
    proof->table_count=p.required_table_pages;proof->page_size=p.software_page;
    proof->flags=expected.bootFlags;proof->command_bytes=sizeof(VENICE_STAGE_COMMAND);proof->acquired=REG(CNTVCT_EL0);
    for(unsigned i=0;i<n;i++){
        const struct segment_command_64 *s=parts[i];
        volatile uint64_t *dst=(volatile void *)(uintptr_t)(win_base+(s->vmaddr-p.va));
        const uint64_t *src=(const void *)(pi->kernel+s->fileoff);
        for(uint64_t j=0;j<s->filesize/8;j++)dst[j]=src[j];
        for(uint64_t j=s->filesize/8;j<s->vmsize/8;j++)dst[j]=0;
    }
    volatile uint64_t *tail=(volatile void *)(uintptr_t)p.rd_pa;
    for(uint64_t j=0;j<(p.top_pa-p.rd_pa)/8;j++)tail[j]=0;
    memcpy((void *)(uintptr_t)p.rd_pa,pi->ramdisk,q.rd_bytes);
    uint8_t *tree=(void *)(uintptr_t)p.dt_pa;
    memcpy(tree,note->adt,note->adt_length);
    struct boot_args *ba=(void *)(uintptr_t)p.args_pa;
    memcpy(ba,&expected,sizeof(expected));
    int ok=fill_private_tree(tree,ba);
    __asm__ volatile("dsb sy":::"memory");
    for(unsigned i=0;i<n;i++){
        const struct segment_command_64 *s=parts[i];
        const volatile uint64_t *dst=(const volatile void *)(uintptr_t)(win_base+(s->vmaddr-p.va));
        const uint64_t *src=(const void *)(pi->kernel+s->fileoff);
        for(uint64_t j=0;j<s->filesize/8;j++)if(dst[j]!=src[j])ok=0;
        for(uint64_t j=s->filesize/8;j<s->vmsize/8;j++)if(dst[j])ok=0;
        proof->checked+=s->vmsize;
    }
    proof->md0_equal=!memcmp((const void *)(uintptr_t)p.rd_pa,pi->ramdisk,q.rd_bytes);
    proof->boot_args_equal=!memcmp(ba,&expected,sizeof(expected));
    proof->seed_size=secret_status->generated;proof->compared=REG(CNTVCT_EL0);
    if(!proof->md0_equal || !proof->boot_args_equal || proof->seed_size!=256 ||
       proof->checked!=next-q.image_low || proof->compared<=proof->acquired)ok=0;
    if(ok)proof->marker=0x48414b4953544731ULL;
    volatile uint64_t *all=(volatile void *)(uintptr_t)p.image_pa;
    uint64_t words=(p.top_pa-p.image_pa)/8;
    for(uint64_t j=0;j<words;j++)all[j]=0;
    __asm__ volatile("dsb sy":::"memory");
    for(uint64_t j=0;j<words;j++)if(all[j])ok=0;
    if(!ok)return 0;
    secret_status->cleared=secret_status->private_bytes;
    secret_status->tag=0x56454e5052563031ULL;
    proof->erased_bytes=words*8;proof->cleared=1;
    return 1;
}
