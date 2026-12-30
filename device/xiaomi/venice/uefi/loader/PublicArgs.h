// SPDX-License-Identifier: BSD-2-Clause-Patent
// Public boot data only. No privileged state, entropy, physical device access,
// page-table installation, pointer fixups, or call to an embedded program.
#define V15_EXTRA (65536u+16384u)
#define V15_TOP 0x1698000ULL
#define V15_ARG_RECORD (STAMP+0x2900)
_Static_assert(sizeof(struct boot_args)==1152 && sizeof(struct audit_record)<=0x2800,"published ABI");
_Static_assert(sizeof(VENICE_ARGS)==235 && sizeof(VENICE_ARGS)<=BOOT_LINE_LENGTH,"command extent");
static int public_args(uint64_t disk_offset, uint64_t disk_bytes){
    if(!rw->nonce||rw->geom||rw->binding||rw->held_map||win_base!=HRM_WINDOW||
       win_size!=HRM_CAPACITY||rw->top!=V15_TOP||rw->rd_bytes!=disk_bytes||
       disk_offset!=0x167c000||disk_bytes!=32768||disk_offset+disk_bytes+V15_EXTRA!=rw->top||
       rw->compact_min!=V15_TOP+(64ULL<<20)||rw->compact_min>win_size-PANIC_LOG_RESERVE||
       note->adt_length!=1964||note->adt_length>sizeof(note->adt))return 0;
    struct boot_args *args=(void *)(uintptr_t)V15_ARG_RECORD;
    memset(args,0,sizeof *args);
    args->revision=2;args->version=2;
    args->virtBase=0xfffffff007000000ULL;
    args->physBase=win_base;
    args->memSize=args->memSizeActual=win_size-PANIC_LOG_RESERVE;
    args->topOfKernelData=win_base+rw->top;
    args->deviceTreeP=args->virtBase+disk_offset+disk_bytes;
    args->deviceTreeLength=(uint32_t)note->adt_length;
    memcpy(args->commandLine,VENICE_ARGS,sizeof(VENICE_ARGS));
    return 1;
}
static int public_compare(volatile uint8_t *dst){
    const uint8_t *args=(const void *)(uintptr_t)V15_ARG_RECORD;
    for(unsigned i=0;i<V15_EXTRA;i++)dst[i]=0;
    for(unsigned i=0;i<note->adt_length;i++)dst[i]=note->adt[i];
    for(unsigned i=0;i<sizeof(struct boot_args);i++)dst[65536+i]=args[i];
    __asm__ volatile("dsb sy":::"memory");
    for(unsigned i=0;i<V15_EXTRA;i++){
        uint8_t expected=i<note->adt_length ? note->adt[i] :
            ((i>=65536&&i<65536+sizeof(struct boot_args))?args[i-65536]:0);
        if(dst[i]!=expected)return 0;
    }
    return 1;
}
