// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HAKIOS_VENICE_OWNER_H
#define HAKIOS_VENICE_OWNER_H
#include "efi.h"
#define HKV_OWNER_MAGIC UINT64_C(0x484b565546533031)
#define HKV_OWNER_COUNT 8u
// Order: BlockIo, BlockIo2, PartitionInfo, ExtSCSI, EDKII UFS HC,
// EDKII UFS platform, EDKII IOMMU, stock HALIOMMU dependency candidate.
// Last identifier is an observed firmware dependency, not a known ABI.
struct hkv_owner_record {
    uint64_t magic;
    uint32_t version,queried;
    uint64_t status[HKV_OWNER_COUNT];
    uint32_t count[HKV_OWNER_COUNT];
    uint32_t nonempty,released,errors,authorized;
};
_Static_assert(sizeof(struct hkv_owner_record)==128,"EFI inventory ABI");
// Call after same-session board validation, before ExitBootServices.
// The only service calls are LocateHandleBuffer and FreePool. This code does
// not open, connect, retain, invoke, read, switch or reset a storage handle.
static inline int hkv_efi_inventory(efi_boot_services *bs,struct hkv_owner_record *out)
{
    static const efi_guid ids[HKV_OWNER_COUNT]={
        EFI_BLOCK_IO_GUID,EFI_BLOCK_IO2_GUID,EFI_PARTITION_INFO_GUID,
        {0x143b7632,0xb81b,0x4cb7,{0xab,0xd3,0xb6,0x25,0xa5,0xb9,0xbf,0xfe}},
        {0xebc01af5,0x07a9,0x489e,{0xb7,0xce,0xdc,0x08,0x9e,0x45,0x9b,0x2f}},
        {0x3d18ba13,0xd9b1,0x4dd4,{0xb9,0x16,0xd3,0x07,0x96,0x53,0x9e,0xd8}},
        {0x4e939de9,0xd948,0x4b0f,{0x88,0xed,0xe6,0xe1,0xce,0x51,0x7c,0x1e}},
        {0x54b6d3b4,0x5d33,0x4f91,{0x86,0x00,0x6c,0x41,0xd5,0xde,0xb1,0x9a}}
    };
    if(!out || ((uintptr_t)out&7) || (uintptr_t)out>UINTPTR_MAX-sizeof(*out) ||
       (bs && ((uintptr_t)bs>UINTPTR_MAX-sizeof(*bs) ||
        ((uintptr_t)out<(uintptr_t)bs+sizeof(*bs) && (uintptr_t)bs<(uintptr_t)out+sizeof(*out)))))return 1;
    for(size_t i=0;i<sizeof(*out);i++)((volatile uint8_t *)out)[i]=0;
    out->version=1;
    for(unsigned i=0;i<HKV_OWNER_COUNT;i++)out->status[i]=EFI_ERROR_BIT|19;
    if(!bs || ((uintptr_t)bs&7) || bs->hdr.signature!=UINT64_C(0x56524553544f4f42) ||
       bs->hdr.header_size<offsetof(efi_boot_services,locate_handle_buffer)+sizeof(bs->locate_handle_buffer) ||
       !bs->locate_handle_buffer || !bs->free_pool)return 2;
    for(unsigned i=0;i<HKV_OWNER_COUNT;i++){
        efi_handle *list=NULL;
        uint64_t n=0;
        efi_status rc=bs->locate_handle_buffer(ByProtocol,&ids[i],NULL,&n,&list);
        out->status[i]=rc;
        ++out->queried;
        if(rc==0) {
            if(!list || !n || n>UINT32_MAX)out->errors|=1u<<i;
            else { out->count[i]=(uint32_t)n;out->nonempty|=1u<<i; }
            if(list) {
                if(bs->free_pool(list)!=0) {out->errors|=1u<<i;return 3;}
                ++out->released;
            }
        } else if(rc!=(EFI_ERROR_BIT|14) || n || list)out->errors|=1u<<i;
    }
    if(out->errors)return 4;
    out->magic=HKV_OWNER_MAGIC;
    return 0;
}
#endif
