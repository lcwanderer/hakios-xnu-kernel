// SPDX-License-Identifier: BSD-2-Clause-Patent
// Normal loader board choice only. No framebuffer address, register access,
// RAM grant, storage access or kernel transfer. The firmware owns the tables.
#ifndef VENICE_PUBLIC_BOARD_H
#define VENICE_PUBLIC_BOARD_H
#include <libfdt.h>
#include <string.h>

static uint64_t vpb_be(const uint8_t *p) {
    uint64_t n=0;
    for (unsigned i=0;i<8;i++)n=(n<<8)|p[i];
    return n;
}
static int vpb_model(const void *fdt,size_t bytes,const struct platform *board) {
    static const char match[]="Qualcomm Technologies, Inc. Venice based on SM8950";
    if(!fdt || !board || !board->name || bytes<sizeof(struct fdt_header) ||
       bytes>2u*1024u*1024u || ((uintptr_t)fdt&7u) || fdt_check_full(fdt,bytes) ||
       fdt_totalsize(fdt)!=bytes || !str_eq(board->name,"venice") || board->fb_base ||
       board->own.last_lba || board->own.write_first || board->psci_hvc)return 0;
    int n=0;
    const void *model=fdt_getprop(fdt,0,"model",&n);
    if(!model || n!=sizeof(match) || memcmp(model,match,sizeof(match)))return 0;
    const uint8_t *p=fdt_getprop(fdt,0,"qcom,board-id",&n);
    if(!p || n!=8 || vpb_be(p)!=UINT64_C(0x1000800000000))return 0;
    p=fdt_getprop(fdt,0,"qcom,msm-id",&n);
    if(!p || n<8 || (n%8))return 0;
    unsigned ids=0;
    for(int i=0;i<n;i+=8)if(vpb_be(p+i)==((UINT64_C(735)<<32)|65536))ids++;
    if(ids!=1)return 0;
    int gic=fdt_path_offset(fdt,"/soc/interrupt-controller@17000000");
    int boot=fdt_path_offset(fdt,"/cpus/cpu@300");
    int psci=fdt_path_offset(fdt,"/soc/psci");
    int timer=fdt_path_offset(fdt,"/soc/timer");
    if(gic<0 || boot<0 || psci<0 || timer<0 ||
       fdt_node_check_compatible(fdt,gic,"arm,gic-v3") ||
       fdt_node_check_compatible(fdt,timer,"arm,armv8-timer"))return 0;
    p=fdt_getprop(fdt,gic,"reg",&n);
    if(!p || n!=32 || vpb_be(p)!=board->gic_dist || vpb_be(p+8)!=65536 ||
       vpb_be(p+16)!=board->gic_redist || vpb_be(p+24)!=board->gic_redist_size)return 0;
    p=fdt_getprop(fdt,boot,"reg",&n);
    if(!p || n!=8 || vpb_be(p)!=0x300)return 0;
    p=fdt_getprop(fdt,psci,"method",&n);
    if(!p || n!=4 || memcmp(p,"smc",4))return 0;
    p=fdt_getprop(fdt,timer,"clock-frequency",&n);
    return p && n==4 && fdt32_ld((const fdt32_t *)p)==19200000u;
}
// Require one live entry. A copy of the public tree can establish board data
// only, never Boot Services lifetime. A missing or ambiguous tree is terminal.
static const struct platform *vpb_select(const efi_system_table *st) {
    static const efi_guid guid={0xb1b621d5,0xf19c,0x41a5,{0x83,0x0b,0xd9,0x15,0x2c,0x69,0xaa,0xe0}};
    if(!st || st->hdr.signature!=UINT64_C(0x5453595320494249) ||
       st->hdr.header_size<sizeof(*st) || !st->bs || st->bs->hdr.signature!=UINT64_C(0x56524553544f4f42) ||
       !st->tables || !st->nr_tables || st->nr_tables>128)return NULL;
    const void *tree=NULL;
    unsigned count=0;
    for(uint64_t i=0;i<st->nr_tables;i++){
        if(!memcmp(&st->tables[i].guid,&guid,sizeof(guid))){
            ++count;tree=st->tables[i].table;
        }
    }
    if(count!=1 || !tree || ((uintptr_t)tree&7) || fdt_check_header(tree))return NULL;
    return vpb_model(tree,fdt_totalsize(tree),&platform_venice)?&platform_venice:NULL;
}
#endif
