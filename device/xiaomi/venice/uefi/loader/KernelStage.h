// SPDX-License-Identifier: BSD-2-Clause-Patent
// Temporary data-only staging. Preserve the distance between nonempty Mach-O
// segments. This does not provide XNU's physBase, bootstrap memory or entry ABI.
#include "../storage/venice_owner.h"
#include "hlos/VeniceMemory.h"
struct hv_stage {
    struct hkv_owner_record services;
    uint64_t marker, version, segments, copied, zeroed, verified, base, span;
    uint64_t entry_offset, entry_bytes, thread_count, executable_entries;
    uint64_t map_key, map_count, map_kind, grant_start, grant_bytes;
    uint64_t branch, wiped, window_shortfall;
    uint64_t pa_encoding, tcr_ips, memreserve, fixed, dynamic, wide, mmio, candidate, candidate_bytes;
    uint64_t initrd_start, initrd_end, fdt_bytes, high_reserved, high_touched;
};
_Static_assert(sizeof(struct hv_stage)==400 && sizeof(struct audit_record)<=0x3000,"staging ABI");

#ifdef VENICE_ENTRY_TRACE
#include "EntryProbe.h"
#endif
static int grant_current(struct hv_stage *r) {
    static _Alignas(8) uint8_t map[8192];
    uint64_t bytes=sizeof(map), stride=0;
    uint32_t ver=0;
    if (EFI_ERROR(BS->get_memory_map(&bytes,map,&r->map_key,&stride,&ver)) ||
        ver!=1 || stride<sizeof(efi_memory_descriptor) || stride>256 || (stride&7) ||
        !bytes || bytes>sizeof(map) || bytes%stride) return 0;
    r->map_count=bytes/stride;
    uint64_t cur=FW_START;
    unsigned n=0;
    for(uint64_t off=0;off<bytes;off+=stride) {
        const efi_memory_descriptor *d=(const void *)(map+off);
        if (d->phys_start!=cur || !d->pages || d->pages>(FW_END-cur)/4096) return 0;
        cur+=d->pages<<12;
        if(!overlaps(win_base,win_size,d->phys_start,d->pages<<12)) continue;
        if(d->type!=EfiLoaderData || d->phys_start>win_base || cur<win_base+win_size) return 0;
        r->map_kind=d->type;r->grant_start=d->phys_start;r->grant_bytes=d->pages<<12;
        n++;
    }
    return n==1 && cur==FW_END;
}

static int stage_development(const struct payload_info *pi,const void *fdt) {
    struct hv_stage *r=(void *)(uintptr_t)(STAMP+0x3000);
    memset(r,0,sizeof(*r));r->version=1;
    VENICE_MEMORY_RESULT geom={0};
    r->fdt_bytes=fdt_totalsize(fdt);
    if(VeniceMemoryAssess(fdt,r->fdt_bytes,(uintptr_t)fdt,HLOS_START,0x8760000,NULL,0,&geom))return 0;
    r->pa_encoding=REG(ID_AA64MMFR0_EL1)&15;r->tcr_ips=(REG(TCR_EL1)>>32)&7;
    r->memreserve=fdt_num_mem_rsv(fdt);r->fixed=geom.FixedRanges;r->dynamic=geom.DynamicRequests;
    r->wide=geom.WideRequests;r->mmio=geom.MmioRanges;r->candidate=geom.Candidate.Base;r->candidate_bytes=geom.Candidate.Bytes;
    int node=fdt_path_offset(fdt,"/chosen"),n=0;
    const uint8_t *p=fdt_getprop(fdt,node,"linux,initrd-start",&n);
    if (!p || n!=8)return 0;
    r->initrd_start=be(p);
    p=fdt_getprop(fdt,node,"linux,initrd-end",&n);
    if (!p || n!=8)return 0;
    r->initrd_end=be(p);
    // These fields are observations only. No mapping or high DRAM access.
    if(hkv_efi_inventory(BS,&r->services) || !grant_current(r))return 0;
    const struct mach_header_64 *mh=(const void *)pi->kernel;
    if(((uintptr_t)pi->kernel&7) || mh->filetype!=2 || mh->cputype!=0x100000c ||
#ifdef VENICE_KER00_TRACE
       mh->cpusubtype!=0xc0000002 || pi->kernel_size!=18697256 || mh->ncmds!=27 ||
       note->low!=0xfffffff007004000ULL || note->high!=0xfffffff00867c000ULL ||
       note->entry!=0xfffffff007554488ULL || memcmp(pi->kernel,irq_header,sizeof irq_header) ||
       memcmp(pi->kernel+15941632,irq_info,sizeof irq_info) ||
#else
       mh->cpusubtype ||
#endif
       !(mh->flags&1) || mh->ncmds>128 || note->entry&7 ||
       note->high<=note->low || note->high-note->low>win_size ||
       win_size>=note->min_needed || win_base!=0xca000000 || win_size!=BASE_ALIGN)return 0;
    // kernel_layout has verified the complete command list and per-command bounds.
    const struct segment_command_64 *segs[32];
    uint64_t at=sizeof(*mh),next=note->low,offset=0;
    for (uint32_t i=0;i<mh->ncmds;i++) {
        const struct load_command *lc=(const void *)(pi->kernel+at);
        at+=lc->cmdsize;
#ifdef VENICE_KER00_TRACE
        // This specific metadata is bound to the build and describes data
        // sections only. The two test code ranges have no fixup entries.
        if(lc->cmd==LC_DYLD_CHAINED_FIXUPS) {
            const struct linkedit_data_command *cmd=(const void *)lc;
            if(lc->cmdsize!=16 || cmd->dataoff!=15941632 || cmd->datasize!=1392 ||
               ((const uint32_t *)(const void *)(pi->kernel+cmd->dataoff))[11]!=0)return 0;
        }
#else
        if(lc->cmd==LC_DYLD_CHAINED_FIXUPS)return 0;
#endif
        if(lc->cmd==LC_UNIXTHREAD) {
            const uint32_t *t=(const void *)lc;
            if(lc->cmdsize!=288 || t[2]!=6 || t[3]!=68)return 0;
            r->thread_count++;
        }
        if(lc->cmd!=LC_SEGMENT_64)continue;
        const struct segment_command_64 *s=(const void *)lc;
        if(!s->vmsize)continue;
        if(r->segments>=32 || s->vmaddr!=next || (s->vmaddr&0x3fff) || (s->vmsize&0x3fff) ||
           s->fileoff!=offset || (s->filesize&7) || (s->initprot&6)==6 ||
           (s->initprot&~s->maxprot) || (s->maxprot&6)==6)return 0;
        next+=s->vmsize;offset+=s->filesize;
        if(note->entry>=s->vmaddr && note->entry-s->vmaddr<s->filesize &&
           s->filesize-(note->entry-s->vmaddr)>=8 && s->initprot==5)r->executable_entries++;
        segs[r->segments++]=s;
    }
    if(next!=note->high || offset!=pi->kernel_size || at!=sizeof(*mh)+mh->sizeofcmds ||
       r->thread_count!=1 || r->executable_entries!=1 || !r->segments)return 0;
    r->base=win_base;
#ifdef VENICE_TABLE_TRACE
    if(note->low!=0xfffffff007004000ULL || next-note->low>win_size-0x4000)return 0;
    r->base+=0x4000; // keep the 16 KiB Mach-O header offset in the compact view
#endif
    r->span=next-note->low;r->entry_offset=note->entry-note->low;
    r->window_shortfall=((note->min_needed+BASE_ALIGN-1)&~(BASE_ALIGN-1))-win_size;
#ifdef VENICE_ENTRY_TRACE
    if(!reserve_execution())return 0;
#endif
    for(uint64_t i=0;i<r->segments;i++){
        const struct segment_command_64 *s=segs[i];
        volatile uint64_t *to=(volatile void *)(uintptr_t)(r->base+(s->vmaddr-note->low));
        const uint64_t *from=(const void *)(pi->kernel+s->fileoff);
        const uint64_t words=s->filesize/8,total=s->vmsize/8;
        for(uint64_t j=0;j<words;j++)to[j]=from[j];
        for(uint64_t j=words;j<total;j++)to[j]=0;
        r->copied+=s->filesize;r->zeroed+=s->vmsize-s->filesize;
    }
    __asm__ volatile("dsb sy":::"memory");
    int ok=1;
    for(uint64_t i=0;i<r->segments;i++){
        const struct segment_command_64 *s=segs[i];
        const volatile uint64_t *to=(const volatile void *)(uintptr_t)(r->base+(s->vmaddr-note->low));
        const uint64_t *from=(const void *)(pi->kernel+s->fileoff);
        const uint64_t words=s->filesize/8,total=s->vmsize/8;
        for(uint64_t j=0;j<words;j++)if(to[j]!=from[j])ok=0;
        for(uint64_t j=words;j<total;j++)if(to[j])ok=0;
        r->verified+=s->vmsize;
    }
    r->entry_bytes=*(const volatile uint64_t *)(uintptr_t)(r->base+r->entry_offset);
#ifdef VENICE_ENTRY_TRACE
    if(ok)ok=call_entry(pi,r);
#endif
    volatile uint64_t *data=(volatile void *)(uintptr_t)r->base;
    for(uint64_t i=0;i<r->span/8;i++)data[i]=0;
    __asm__ volatile("dsb sy":::"memory");
    for(uint64_t i=0;i<r->span/8;i++)if(data[i])ok=0;
    if(!ok || r->verified!=r->span || r->copied+r->zeroed!=r->span)return 0;
    r->wiped=r->span;r->marker=0x484b565354473034ULL;
    return 1;
}
