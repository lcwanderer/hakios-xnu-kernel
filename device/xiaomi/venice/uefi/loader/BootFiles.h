// SPDX-License-Identifier: BSD-2-Clause-Patent
// All sources are inside the already reserved 25 MiB read-only input.
// Nothing here submits block commands, mounts a drive or runs any file.
#include "../storage/bootfiles/files.h"
#define BOOT_DATA_OFFSET (20ULL<<20)
#define BOOT_DATA_BYTES (583ULL*4096)
_Static_assert(PAYLOAD_BYTES<=BOOT_DATA_OFFSET&&
               BOOT_DATA_OFFSET+BOOT_DATA_BYTES<=PAYLOAD_MAX_SIZE,"separate APFS input");
struct boot_file_reply {
    struct hkf_report files;
    uint64_t start,finished,scratch,cleared,returned;
};
_Static_assert(sizeof(struct boot_file_reply)==376,"reader ABI");
static uint64_t boot_file_tick(void){
    __asm__ volatile("dsb sy\n\tisb":::"memory");
    return REG(CNTVCT_EL0);
}
static int check_boot_files(void){
    struct boot_file_reply *r=(void *)(uintptr_t)(STAMP+0x3000);
    memset(r,0,sizeof *r);
    uint64_t pa=0;
    if(EFI_ERROR(BS->allocate_pages(AllocateAnyPages,EfiLoaderData,HKF_POOL/4096,&pa)))return 0;
    int ok=0;
    if(region_ok(pa,HKF_POOL)&&!(pa&4095)&&pa>=PAYLOAD_BASE+PAYLOAD_MAX_SIZE){
        r->scratch=HKF_POOL;
        r->start=boot_file_tick();
        ok=hkf_replay((const void *)(uintptr_t)(PAYLOAD_BASE+BOOT_DATA_OFFSET),BOOT_DATA_BYTES,
                      (void *)(uintptr_t)pa,HKF_POOL,&r->files)==0;
        r->finished=boot_file_tick();
        volatile uint64_t *p=(volatile uint64_t *)(uintptr_t)pa;
        for(size_t i=0;i<HKF_POOL/8;i++)p[i]=0;
        uint64_t rest=0;
        for(size_t i=0;i<HKF_POOL/8;i++)rest|=p[i];
        if(!rest)r->cleared=HKF_POOL;
    }
    if(EFI_ERROR(BS->free_pages(pa,HKF_POOL/4096)))return 0;
    r->returned=1;
    return ok&&r->finished>r->start&&r->cleared==HKF_POOL;
}
