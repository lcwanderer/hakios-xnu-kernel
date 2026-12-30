// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_PROVIDER_PATH_H
#define VENICE_PROVIDER_PATH_H
#include <stdint.h>
#include <stddef.h>

// Exact public libfdt signatures. The caller supplies an immutable, original
// Linux FDT in ordinary memory, not an Apple DT or a writable hardware map.
struct vpr_fdt {
    int (*check_full)(const void *,size_t);
    int (*path_offset)(const void *,const char *);
    const void *(*getprop)(const void *,int,const char *,int *);
    int (*node_offset_by_phandle)(const void *,uint32_t);
};
struct vpr_spec {
    uint32_t provider,id; // FDT phandle and specifier. No register pointer.
};
struct vpr_resources {
    uint32_t host,phy;
    struct vpr_spec clocks[2][9]; // controller then PHY, in DT name order
    struct vpr_spec domains[2],host_reset,phy_reset,device_reset_gpio,paths[4],stream,msi;
    uint32_t rails[8]; // 5 host properties and 3 PHY properties
    uint32_t level[2],hz[2][9]; // complete OPP rows, zero cells retained
    uint32_t intid;
};
enum vpr_result { VPR_MATCH=0,VPR_INPUT=-1,VPR_BOARD=-2,VPR_DEPENDENCY=-3,
                  VPR_CLOCK=-4,VPR_POWER=-5,VPR_PATH=-6,VPR_OPP=-7 };
// Success means matched descriptors only. No power, readiness, permission,
// active queues, DMA mappings or media identities are produced.
int vpr_match(const struct vpr_fdt *,const void *fdt,size_t bytes,struct vpr_resources *);
#endif
