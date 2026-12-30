// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "plan.h"
#include "xnu.h"
#include "conventions.h"

#define HKN_MIB UINT64_C(1048576)
#define HKN_BLOCK (2 * HKN_MIB)
#define HKN_GIB (1024 * HKN_MIB)
#define HKN_LIMIT (UINT64_C(1) << 38)
#define HKN_HEADER UINT64_C(0xfffffff007004000)
#define HKN_HIGH UINT64_C(0xfffffff008820000)
#define HKN_PC UINT64_C(0xfffffff007533488)
#define HKN_POOL UINT64_C(0xfffffff0071de000)
#define HKN_SLOT UINT64_C(0x4000)
#define HKN_TREE UINT64_C(0x10000)
#define HKN_MIN_SPARE (64 * HKN_MIB)
_Static_assert(sizeof(struct boot_args)==1152 && BOOT_LINE_LENGTH==1024,"boot args size");
_Static_assert(offsetof(struct boot_args,virtBase)==8 && offsetof(struct boot_args,physBase)==16 &&
               offsetof(struct boot_args,memSize)==24 && offsetof(struct boot_args,topOfKernelData)==32 &&
               offsetof(struct boot_args,deviceTreeP)==96 && offsetof(struct boot_args,deviceTreeLength)==104 &&
               offsetof(struct boot_args,commandLine)==108 && offsetof(struct boot_args,bootFlags)==1136 &&
               offsetof(struct boot_args,memSizeActual)==1144,"XNU ABI");
_Static_assert(BASE_ALIGN==32*HKN_MIB && PANIC_LOG_RESERVE==HKN_MIB && PAGE_SIZE_MAX==HKN_SLOT,
               "unreviewed HakiOS allocation contract");
_Static_assert(KERNEL_VIRT_BASE+KERNEL_LINK_OFFSET==HKN_HEADER-HKN_SLOT,"unexpected virtual anchor");

static uint64_t l2_pages(uint64_t first, uint64_t bytes)
{
    return (first + (bytes - 1)) / HKN_GIB - first / HKN_GIB + 1;
}

int hkn_layout(const struct hkn_request *q, struct hkn_plan *result)
{
    if (!q || !result || q->mode < HKN_DIAGNOSTIC || q->mode > HKN_UPSTREAM ||
        !q->pa || !q->bytes || !q->tree_bytes || (q->tree_bytes & 3u) ||
        q->tree_bytes > HKN_TREE || !q->rd_bytes || q->rd_bytes > HKN_LIMIT) return HKN_BAD_INPUT;
    if (q->image_low != HKN_HEADER || q->image_high != HKN_HIGH || q->entry != HKN_PC ||
        q->pool != HKN_POOL || q->pool_end != HKN_POOL+32768) return HKN_LAYOUT;
    uint64_t alignment = q->mode == HKN_UPSTREAM ? BASE_ALIGN : HKN_BLOCK;
    if ((q->pa | q->bytes) & (alignment-1)) return HKN_LAYOUT;
    if (q->pa >= HKN_LIMIT || q->bytes > HKN_LIMIT-q->pa) return HKN_RANGE;
    struct hkn_plan r={0};
    r.va=q->mode==HKN_UPSTREAM ? KERNEL_VIRT_BASE : HKN_HEADER-HKN_SLOT;
    if (q->bytes > UINT64_MAX-r.va) return HKN_RANGE;
    const uint64_t header=q->image_low-r.va;
    const uint64_t end=q->image_high-r.va;
    const uint64_t rd=(q->rd_bytes+HKN_SLOT-1) & ~(HKN_SLOT-1);
    const uint64_t top=end+rd+HKN_TREE+HKN_SLOT;
    r.normal_minimum=top+HKN_MIN_SPARE;
    if (q->bytes<=PANIC_LOG_RESERVE || top>q->bytes-PANIC_LOG_RESERVE || header>=q->bytes-PANIC_LOG_RESERVE ||
        (q->mode!=HKN_DIAGNOSTIC && q->bytes<r.normal_minimum)) return HKN_NO_SPACE;
    r.extent=q->bytes-PANIC_LOG_RESERVE;
    const uint64_t first=header & ~(HKN_BLOCK-1);
    r.l2_count=(r.extent-header)/HKN_BLOCK;
    if (!r.l2_count || first+r.l2_count*HKN_BLOCK<top) return HKN_NO_SPACE;
    r.mapped_first_pa=q->pa+first;
    r.mapped_end_pa=r.mapped_first_pa+r.l2_count*HKN_BLOCK;
    if (r.mapped_end_pa>q->pa+r.extent) return HKN_RANGE;
    r.required_table_pages=2+l2_pages(r.mapped_first_pa,r.l2_count*HKN_BLOCK)
                           +l2_pages(r.va+first,r.l2_count*HKN_BLOCK);
    if (r.required_table_pages>(q->pool_end-q->pool)/4096) return HKN_TABLE_SIZE;
    // The pinned startup invalidates only the first four 4 KiB pages.
    // This pure planner cannot attest any runtime zeroing of the extra pages.
    if (r.required_table_pages>4) return HKN_UNCLEARED_TABLES;
    r.image_pa=q->pa+header;
    r.image_end_pa=q->pa+end;
    r.entry_pa=q->pa+(q->entry-r.va);
    r.pool_pa=q->pa+(q->pool-r.va);
    r.rd_pa=r.image_end_pa;
    r.dt_pa=r.rd_pa+rd;
    r.dt_va=r.va+(r.dt_pa-q->pa);
    r.args_pa=r.dt_pa+HKN_TREE;
    r.args_va=r.va+(r.args_pa-q->pa);
    r.top_pa=q->pa+top;
    r.software_page=r.extent>HKN_GIB ? 16384 : 4096;
    *result=r;
    return HKN_OK;
}

int hkn_args(const struct hkn_request *q, const char *command, size_t n, struct boot_args *result)
{
    struct hkn_plan r;
    if (!q || !result || !command) return HKN_BAD_INPUT;
    if (q->mode==HKN_DIAGNOSTIC) return HKN_NO_SPACE;
    int status=hkn_layout(q,&r);
    if (status!=HKN_OK) return status;
    if (!n || n>BOOT_LINE_LENGTH || command[n-1]!=0) return HKN_COMMAND;
    for (size_t i=0;i+1<n;i++) {
        unsigned char ch=(unsigned char)command[i];
        if (ch<0x20u || ch>0x7eu) return HKN_COMMAND;
    }
    // A single-core fixture must not tell the loader to migrate to a second CPU.
    unsigned explicit_one=0;
    for (size_t i=0;i+1<n;) {
        if (command[i]==' ') { ++i; continue; }
        size_t first=i;
        while (i+1<n && command[i]!=' ') ++i;
        size_t len=i-first;
        const char *token=command+first;
        if (len>=5 && token[0]=='c' && token[1]=='p' && token[2]=='u' && token[3]=='s' && token[4]=='=') {
            if (len!=6 || token[5]!='1' || explicit_one++) return HKN_COMMAND;
        }
        if ((len>=8 && token[0]=='c' && token[1]=='p' && token[2]=='u' && token[3]=='m' &&
             token[4]=='a' && token[5]=='s' && token[6]=='k' && token[7]=='=') ||
            (len>=8 && token[0]=='b' && token[1]=='o' && token[2]=='o' && token[3]=='t' &&
             token[4]=='c' && token[5]=='p' && token[6]=='u' && token[7]=='=')) return HKN_COMMAND;
    }
    if (explicit_one!=1) return HKN_COMMAND;
    // Byte-level zeroing includes ABI padding. No SDK defaults or device secrets.
    struct boot_args fresh;
    unsigned char *storage=(unsigned char *)&fresh;
    for (size_t i=0;i<sizeof(fresh);++i) storage[i]=0;
    fresh.revision=2;fresh.version=2;
    fresh.virtBase=r.va;fresh.physBase=q->pa;
    fresh.memSize=r.extent;fresh.memSizeActual=r.extent;
    fresh.topOfKernelData=r.top_pa;
    fresh.deviceTreeP=r.dt_va;fresh.deviceTreeLength=q->tree_bytes;
    for (size_t i=0;i<n;i++) fresh.commandLine[i]=command[i];
    for (size_t i=0;i<sizeof(fresh);++i) ((unsigned char *)result)[i]=storage[i];
    return HKN_OK;
}
