// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only input and an owned scratch allocation. This function NEVER fixes
// up pointers, changes execution state, or invokes any part of the payload.
#include "Arm64eDataSet.h"
typedef uint64_t alias_word __attribute__((may_alias));
struct v14_record {
    uint64_t marker,version,started,finished,cleared,subtype,commands,count;
    uint64_t source,zero,verified,rd_bytes,rd_offset,metadata_bytes,metadata_equal,wiped;
    uint64_t kernel_call,root_mount,fixups_applied,storage_io;
};
_Static_assert(sizeof(struct v14_record)==160 && sizeof(struct audit_record)<=0x3000,"receipt");
_Static_assert(PAYLOAD_BYTES==18736576 && PAYLOAD_MAX_SIZE>=PAYLOAD_BYTES,"exact source");
static uint64_t v14_tick(void){
    __asm__ volatile("dsb sy\n\tisb":::"memory");
    return REG(CNTVCT_EL0);
}
static int v14_measure(const struct payload_info *pi){
#ifdef VENICE_PUBLIC_SESSION
    struct v14_record *r=(void *)(uintptr_t)(STAMP+0x2800);
#else
    struct v14_record *r=(void *)(uintptr_t)(STAMP+0x3000);
#endif
    memset(r,0,sizeof *r);
#ifdef VENICE_PUBLIC_SESSION
    r->version=15;
    if(!rw->nonce||rw->held_map||rw->pages!=24576||rw->kind!=EfiLoaderData)return 0;
#else
    r->version=14;
#endif
    if(!pi->ramdisk||pi->ramdisk_size!=32768||pi->kernel_size!=18697168||
       ((uintptr_t)pi->kernel&7)||((uintptr_t)pi->ramdisk&7)||
#ifdef VENICE_PUBLIC_SESSION
       !note->held||!note->claim||win_size!=RUNTIME_WINDOW||win_base!=RUNTIME_BASE||
#else
       !note->held||!note->claim||win_size!=(32ULL<<20)||win_base!=RUNTIME_BASE||
#endif
       note->high!=0xfffffff00867c000ULL||note->entry!=0xfffffff007554488ULL||
       note->low!=0xfffffff007004000ULL
#ifndef VENICE_PUBLIC_SESSION
       ||!resident_map()
#endif
       )return 0;
    const struct mach_header_64 *mh=(const void *)pi->kernel;
    if(mh->cputype!=0x100000c||mh->cpusubtype!=0xc0000002||mh->filetype!=2||
       mh->ncmds!=27||mh->sizeofcmds!=5968)return 0;
    r->subtype=mh->cpusubtype;
    r->commands=mh->ncmds;
    uint64_t at=sizeof *mh,next=note->low,off=0;
    uint32_t fix=0,threads=0;
    // kernel_layout and parse_payload have already bounded every item.
    for(uint32_t i=0;i<mh->ncmds;i++){
        const struct load_command *lc=(const void *)(pi->kernel+at);
        at+=lc->cmdsize;
        if(lc->cmd==LC_UNIXTHREAD)threads++;
        if(lc->cmd==LC_DYLD_CHAINED_FIXUPS){
            const struct linkedit_data_command *cmd=(const void *)lc;
            if(lc->cmdsize!=16||cmd->dataoff!=15941632||cmd->datasize!=1392||
               cmd->dataoff>pi->kernel_size-cmd->datasize)return 0;
            fix++;r->metadata_bytes=cmd->datasize;
        }
        if(lc->cmd!=LC_SEGMENT_64)continue;
        const struct segment_command_64 *s=(const void *)lc;
        if(!s->vmsize)continue;
        if(r->count>=10||s->vmaddr!=next||s->fileoff!=off||s->filesize>s->vmsize||
           s->vmsize>note->high-next||s->filesize>pi->kernel_size-off||
           s->filesize%8||s->vmsize%16384||s->maxprot!=s->initprot)return 0;
        const struct v14_piece *p=&v14_expected[r->count];
        if(p->at!=s->vmaddr-note->low||p->size!=s->vmsize||p->off!=off||
           p->length!=s->filesize||p->prot!=s->initprot)return 0;
        next+=s->vmsize;off+=s->filesize;r->count++;
    }
    if(r->count!=10||threads!=1||fix!=1||off!=pi->kernel_size||next!=note->high||at!=6000)return 0;
    r->rd_offset=16384+(note->high-note->low);
    r->rd_bytes=pi->ramdisk_size;
    if(r->rd_offset>win_size-r->rd_bytes)return 0;
#ifdef VENICE_PUBLIC_SESSION
    uint64_t bytes=note->high-note->low+r->rd_bytes;
    if(!public_args(r->rd_offset,r->rd_bytes)||bytes+V15_EXTRA>win_size-16384)return 0;
    bytes+=V15_EXTRA;
#else
    const uint64_t bytes=note->high-note->low+r->rd_bytes;
#endif
    volatile alias_word *dst=(volatile void *)(uintptr_t)(win_base+16384);
    r->started=v14_tick();
    for(unsigned i=0;i<11;i++){
        int disk=i==10;
        const struct v14_piece *p=&v14_expected[disk?9:i];
        const alias_word *src=(const void *)(disk?pi->ramdisk:pi->kernel+p->off);
        volatile alias_word *target=dst+(disk?(r->rd_offset-16384):p->at)/8;
        uint64_t words=(disk?r->rd_bytes:p->length)/8,total=(disk?r->rd_bytes:p->size)/8;
        for(uint64_t j=0;j<words;j++)target[j]=src[j];
        for(uint64_t j=words;j<total;j++)target[j]=0;
        if(!disk){r->source+=8*words;r->zero+=8*(total-words);}
    }
    __asm__ volatile("dsb sy":::"memory");
    int ok=1;
    for(unsigned i=0;i<11;i++){
        int disk=i==10;
        const struct v14_piece *p=&v14_expected[disk?9:i];
        const alias_word *src=(const void *)(disk?pi->ramdisk:pi->kernel+p->off);
        volatile alias_word *target=dst+(disk?(r->rd_offset-16384):p->at)/8;
        uint64_t words=(disk?r->rd_bytes:p->length)/8,total=(disk?r->rd_bytes:p->size)/8;
        for(uint64_t j=0;j<words;j++)if(target[j]!=src[j])ok=0;
        for(uint64_t j=words;j<total;j++)if(target[j])ok=0;
        r->verified+=8*total;
    }
    const struct v14_piece *last=&v14_expected[9];
    const alias_word *meta=(const void *)(pi->kernel+15941632);
    volatile alias_word *copy=dst+last->at/8;
    r->metadata_equal=1;
    for(unsigned i=0;i<1392/8;i++)if(copy[i]!=meta[i])r->metadata_equal=0;
#ifdef VENICE_PUBLIC_SESSION
    if(!public_compare((volatile uint8_t *)dst+bytes-V15_EXTRA))ok=0;
    else r->verified+=V15_EXTRA;
    *(volatile uint64_t *)(uintptr_t)(STAMP+0x28a0)=0x48414b495055424cULL;
#endif
    r->finished=v14_tick();
    for(uint64_t i=0;i<bytes/8;i++)dst[i]=0;
    __asm__ volatile("dsb sy":::"memory");
    uint64_t rest=0;
    for(uint64_t i=0;i<bytes/8;i++)rest|=dst[i];
    r->cleared=v14_tick();
    if(!rest)r->wiped=bytes;
    if(!ok||rest||!r->metadata_equal||!r->started||r->started>=r->finished||r->finished>=r->cleared||
#ifdef VENICE_PUBLIC_SESSION
       r->verified!=bytes||r->source+r->zero+r->rd_bytes!=23592960)return 0;
    *(volatile uint64_t *)(uintptr_t)(STAMP+0x28f8)=1;
    r->marker=0x48414b4941453135ULL;
#else
       r->verified!=bytes||r->source+r->zero+r->rd_bytes!=bytes)return 0;
    r->marker=0x48414b4941453134ULL;
#endif
    return 1;
}
