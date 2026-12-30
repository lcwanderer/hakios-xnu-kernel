// SPDX-License-Identifier: BSD-2-Clause-Patent
// A subset of authenticated APFS pages from the target restore set. The
// snapshot is consumed before control returns to the FDT-copying shim.
#include "../storage/snapshot.h"
struct session_fs {
    struct hkv_snapshot_report apfs;
    uint64_t workspace_bytes, released;
};
static int check_apfs_ro(void) {
    struct session_fs *const result=(void *)(uintptr_t)(STAMP+0x3000);
    memset(result,0,sizeof(*result));
    uint64_t address=0, bytes=HKV_SNAPSHOT_WORKSPACE;
    if(bytes%4096 || bytes>12ULL*1024*1024 || !bytes)return 0;
    if(EFI_ERROR(BS->allocate_pages(AllocateAnyPages,EfiLoaderData,bytes/4096,&address)))return 0;
    int ok=0;
    if(region_ok(address,bytes) && !(address&4095) && address>=PAYLOAD_BASE+PAYLOAD_MAX_SIZE) {
        result->workspace_bytes=bytes;
        ok=hkv_snapshot_verify((const void *)(uintptr_t)0xc7900000,0xbd000,
                 (void *)(uintptr_t)address,bytes,&result->apfs)==0;
    }
    if(EFI_ERROR(BS->free_pages(address,bytes/4096)))return 0;
    result->released=1;
    return ok && result->apfs.magic==HKV_SNAPSHOT_MAGIC && result->apfs.status==0 &&
           result->apfs.volumes==2 && result->apfs.stage==3;
}
