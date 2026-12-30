// SPDX-License-Identifier: BSD-2-Clause-Patent
// HakiOS resident UEFI port. The first target only parses, allocates, records
// and releases. It has no block, DSU, logdump, watchdog, SIP or CPU start path.
#include "efi.h"
#include "identity.h"
#include "VeniceBuild.h"
#include "src/conventions.h"
#include "src/xnu.h"
#include "src/base.c"
#include "src/platform.h"
#include "venice_loader.h"
#include <libfdt.h>
#include <string.h>
#define REG(n) ({uint64_t value; __asm__ volatile("mrs %0, " #n : "=r"(value));value;})
#define STAMP 0xc7814000ULL
#define HLOS_START 0xc7800000ULL
#define FW_START 0xc7a00000ULL
#ifdef VENICE_RESIDENT_WINDOW
#define FW_END 0xcff00000ULL
#define DT_LO 0xd2960000ULL
#define IMAGE_END 0xd2960000ULL
#define RUNTIME_BASE 0xc8000000ULL
#define RUNTIME_WINDOW 0x6000000ULL
#else
#define FW_END 0xcd600000ULL
#define DT_LO 0xd0000000ULL
#define IMAGE_END 0xcff60000ULL
#define RUNTIME_BASE 0xca000000ULL
#define RUNTIME_WINDOW BASE_ALIGN
#endif
#define DT_HI 0xd7800000ULL
#define FAILURE (EFI_ERROR_BIT|1ULL)
#ifdef VENICE_RESIDENT_WINDOW
_Static_assert(PAYLOAD_BASE==0xce000000ULL && PAYLOAD_MAX_SIZE==0x01500000ULL,"resident source");
_Static_assert(PAYLOAD_BASE+PAYLOAD_MAX_SIZE==0xcf500000ULL,"source limit");
#else
_Static_assert(PAYLOAD_BASE==0xc7e00000ULL && PAYLOAD_MAX_SIZE==0x01900000ULL,"bad reservation");
_Static_assert(PAYLOAD_BASE+PAYLOAD_MAX_SIZE==0xc9700000ULL,"bad packing contract");
#endif
_Static_assert(PAYLOAD_BYTES<=PAYLOAD_MAX_SIZE,"payload too large");
struct audit_record {
    uint64_t magic, revision, step, result, cpu, el, frequency, board, gicd, gicr,
      gicr_size, cores, shift, small, psci_hvc, bytes, kernel, identity, screen_w, screen_h,
      low, high, entry, physical, window, min_needed, reserved_count, memdesc, claim, released,
      gop, adt_length, held, scratch, excluded_default, eligible;
    char board_name[24], soc[24], apple[24], build[24];
    char log[1024];
    uint8_t adt[8192];
};
_Static_assert(sizeof(struct audit_record)<=0x4000,"receipt too big");
static struct audit_record *const note=(void *)(uintptr_t)STAMP;
static uint32_t written;
static const struct platform *volatile selected=&platform_venice;
static void put_letter(char ch,void *ctx) {
    (void)ctx;
    if (written<sizeof(note->log)-1) note->log[written++]=ch;
}
static void print(const char *fmt,...) {
    __builtin_va_list ap;
    __builtin_va_start(ap,fmt);format_with(put_letter,NULL,fmt,ap);__builtin_va_end(ap);
}
#include "src/devicetree.c"
#include "src/identity_given.c"
#include "src/payload.c"
#include "src/window.c"
static uint64_t be(const uint8_t *p) {
    uint64_t v=0;for (int i=0;i<8;i++) v=(v<<8)|p[i];return v;
}
static int region_ok(uint64_t pa,uint64_t bytes) {
    return pa>=FW_START && pa<FW_END && bytes>0 && bytes<=FW_END-pa;
}
static int overlaps(uint64_t a,uint64_t n,uint64_t b,uint64_t m) {
    if(!n || !m) return 0;
    return a>UINT64_MAX-n || b>UINT64_MAX-m || (a<b+m && b<a+n);
}
static int matched(const void *fdt) {
    uintptr_t ptr=(uintptr_t)fdt;
    if (ptr<DT_LO || ptr>DT_HI-40 || (ptr&7))return 0;
    uint32_t bytes=fdt_totalsize(fdt);
    if (bytes<56 || bytes>0x200000 || bytes>DT_HI-ptr || fdt_check_header(fdt))return 0;
    int n=0,node;
    const char *model=fdt_getprop(fdt,0,"model",&n);
    static const char want[]="Qualcomm Technologies, Inc. Venice based on SM8950";
    if (!model || n!=sizeof(want) || memcmp(model,want,n))return 0;
    const uint8_t *p=fdt_getprop(fdt,0,"qcom,board-id",&n);
    if (!p || n!=8 || be(p)!=0x1000800000000ULL)return 0;
    p=fdt_getprop(fdt,0,"qcom,msm-id",&n);
    int soc=0;
    if (!p || n<8 || n%8)return 0;
    for(int i=0;i<n;i+=8)if(be(p+i)==((735ULL<<32)|65536))soc++;
    if (soc!=1)return 0;
    node=fdt_path_offset(fdt,"/soc/interrupt-controller@17000000");
    p=fdt_getprop(fdt,node,"reg",&n);
    if (!p || n!=32 || be(p)!=platform_venice.gic_dist || be(p+8)!=65536 ||
        be(p+16)!=platform_venice.gic_redist || be(p+24)!=platform_venice.gic_redist_size)return 0;
    node=fdt_path_offset(fdt,"/soc/psci");
    const char *method=fdt_getprop(fdt,node,"method",&n);
    if(!method || n!=4 || memcmp(method,"smc",4))return 0;
    node=fdt_path_offset(fdt,"/memory");
    p=fdt_getprop(fdt,node,"reg",&n);
    if(!p || n<16 || n%16)return 0;
    int ram=0;
    for(int i=0;i<n;i+=16){
        uint64_t a=be(p+i),size=be(p+i+8);
        if(a<=HLOS_START && size<=UINT64_MAX-a && a+size>=IMAGE_END) ++ram;
    }
    if(ram!=1)return 0;
    int res=fdt_path_offset(fdt,"/reserved-memory");
    if (res<0 || fdt_num_mem_rsv(fdt)!=0)return 0;
    fdt_for_each_subnode(node,fdt,res) {
        p=fdt_getprop(fdt,node,"reg",&n);
        if(!p)continue;
        if(n<16 || n%16)return 0;
        for(int i=0;i<n;i+=16){
            uint64_t a=be(p+i),size=be(p+i+8);
            if(overlaps(a,size,HLOS_START,IMAGE_END-HLOS_START))return 0;
            if(a==0xf0000000ULL && size==0x4000000ULL)note->excluded_default=1;
            note->reserved_count++;
        }
    }
    return node==-FDT_ERR_NOTFOUND && note->reserved_count>=58 && note->excluded_default;
}
static int resident_map(void) {
    static _Alignas(8) uint8_t buffer[8192];
    uint64_t n=sizeof(buffer),key,stride; uint32_t version;
    if (EFI_ERROR(BS->get_memory_map(&n,buffer,&key,&stride,&version)) || version!=1 ||
        stride<sizeof(efi_memory_descriptor)||stride>256||(stride&7)||n>sizeof(buffer)||!n||n%stride)return 0;
    int reserved=0;
    for(uint64_t i=0;i<n;i+=stride) {
        efi_memory_descriptor *d=(void *)(buffer+i);
        if(!d->pages || d->pages>((FW_END-FW_START)>>12) || !region_ok(d->phys_start,d->pages<<12))return 0;
        if(overlaps(PAYLOAD_BASE,PAYLOAD_MAX_SIZE,d->phys_start,d->pages<<12)){
            if(d->type!=EfiLoaderData || d->phys_start!=PAYLOAD_BASE || (d->pages<<12)!=PAYLOAD_MAX_SIZE)return 0;
            reserved++;
        }
    }
    note->memdesc=n/stride;
    return reserved==1;
}
#ifdef VENICE_PRIVATE_TREE
#include "PrivateTree.h"
#endif
static void describe(struct identity_view *iv) {
    struct dt_writer w={.base=note->adt,.cur=note->adt,.end=note->adt+sizeof(note->adt)};
    dt_begin(&w,"device-tree");
    dt_prop_str(&w,"compatible","xiaomi,venice");
#ifdef VENICE_TABLE_TRACE
    dt_prop_u32(&w,"#address-cells",2);dt_prop_u32(&w,"#size-cells",2);
    dt_prop_str(&w,"platform-name",iv->platform);
#endif
#ifdef VENICE_PRIVATE_TREE
    chosen_at=w.cur-w.base;
#endif
    dt_begin(&w,"chosen");
    dt_prop_str(&w,"darwin-board",platform_venice.name);
    dt_prop_str(&w,"venice-build",VENICE_BUILD);
#ifdef VENICE_RESIDENT_STAGE
#define VENICE_STAGE_COMMAND VENICE_ARGS " rd=md0 launchdsuffix=release cpus=1"
    dt_prop_str(&w,"boot-args",VENICE_STAGE_COMMAND);
#else
    dt_prop_str(&w,"boot-args",VENICE_ARGS);
#endif
    dt_prop_u64(&w,"boot-mpidr",note->cpu);
#ifdef VENICE_TABLE_TRACE
    if(!note->claim || win_base!=RUNTIME_BASE || win_size!=RUNTIME_WINDOW ||
       note->high<=note->low || note->high-note->low>win_size-0x20000)return;
    dt_prop_u64(&w,"dram-base",win_base);
    dt_prop_u64(&w,"dram-size",win_size);
    uint64_t disk[]={win_base+0x4000+(note->high-note->low),0x8000};
#ifdef VENICE_PRIVATE_TREE
    seed_at=w.cur-w.base;
#endif
    dt_begin(&w,"memory-map");
    dt_prop(&w,"RAMDisk",disk,sizeof(disk));dt_end(&w);
#endif
    dt_end(&w);
#if defined(VENICE_PRIVATE_TREE) || defined(VENICE_RESIDENT_WINDOW)
    dt_begin(&w,"defaults");dt_end(&w);
#endif
    dt_begin(&w,"cpus");dt_begin(&w,"cpu0");
    dt_prop_u32(&w,"reg",(uint32_t)note->cpu&0xffffff);
    dt_prop_u32(&w,"cpu-id",0);
#ifdef VENICE_TABLE_TRACE
    dt_prop_str(&w,"device_type","cpu");
    dt_prop_u64(&w,"fixed-frequency",note->frequency);
    // CPU0 nominal maximum from the M261DB policy0 report. The bus field is
    // the HakiOS compatibility value from run.c, not a measured bus clock.
    dt_prop_u64(&w,"clock-frequency",3744000000ULL);
    dt_prop_u64(&w,"bus-frequency",100000000ULL);
    uint32_t sm=(platform_venice.small_cores>>((note->cpu>>platform_venice.core_shift)&31))&1;
    if(sm)dt_prop_u32(&w,"small-core",1);
    dt_prop_u32(&w,"cluster-type",sm?'E':'P');
#endif
    dt_prop_u32(&w,"timebase-frequency",(uint32_t)note->frequency);
    dt_prop_str(&w,"state","running");dt_end(&w);dt_end(&w);
    dt_begin(&w,"arm-io");
#ifdef VENICE_TABLE_TRACE
    // pe_arm_get_soc_base_phys copies device_type before reading ranges.
    dt_prop_str(&w,"device_type",platform_venice.name);
    dt_prop_u32(&w,"#address-cells",2);
    dt_prop_u32(&w,"#size-cells",2);
#endif
    dt_prop_str(&w,"compatible",iv->platform);
    uint64_t ranges[]={0,platform_venice.io_base,platform_venice.io_size};
    dt_prop(&w,"ranges",ranges,sizeof(ranges));
    dt_begin(&w,"gic");
    dt_prop_str(&w,"device_type","interrupt-controller");
    dt_prop_str(&w,"compatible","arm,gic-v3");
    uint64_t gic[]={note->gicd-ranges[1],0x10000,note->gicr-ranges[1],note->gicr_size};
    dt_prop(&w,"reg",gic,sizeof(gic));dt_end(&w);dt_end(&w);
    dt_end(&w);
    note->adt_length=w.overflow||w.depth ? 0 : (uint64_t)(w.cur-w.base);
}
#ifdef VENICE_MENU_OBSERVE
#include "Session.h"
#elif defined(VENICE_APFS_READ)
#include "Volumes.h"
#elif defined(VENICE_BOOT_FILES)
#include "BootFiles.h"
#elif defined(VENICE_TIMER_SOURCE)
#include "TimebaseSample.h"
#elif defined(VENICE_ARM64E_DATA)
#ifdef VENICE_PUBLIC_SESSION
#include "ResidentWindow.h"
#include "PublicArgs.h"
#endif
#include "Arm64eData.h"
#elif defined(VENICE_KERNEL_STAGE)
#include "KernelStage.h"
#elif defined(VENICE_EL1_PROBE)
#include "El1Session.h"
#elif defined(VENICE_HANDOFF_OBSERVE)
#include "HandoffObserve.h"
#elif defined(VENICE_MENU_FRAME)
#include "MenuBuffer.h"
#elif defined(VENICE_FAST_FRAME)
#include "FastFrame.h"
#elif defined(VENICE_RESIDENT_WINDOW)
#include "ResidentWindow.h"
#ifdef VENICE_RESIDENT_STAGE
#include "ResidentStage.h"
#endif
#endif
efi_status EFIAPI efi_main(efi_handle image,efi_system_table *st) {
    static const efi_guid dt_id={0xb1b621d5,0xf19c,0x41a5,{0x83,0xb,0xd9,0x15,0x2c,0x69,0xaa,0xe0}};
    static const efi_guid gop_id=EFI_GOP_GUID;
    if(!image||!st||st->hdr.signature!=0x5453595320494249ULL||!st->bs||st->nr_tables>128||!st->tables)return FAILURE;
    ST=st; BS=st->bs; IMAGE=image;
    if(!BS->get_memory_map||!BS->allocate_pages||!BS->free_pages||!BS->locate_protocol)return FAILURE;
    // This build is exclusively a child of the measured temporary firmware.
    if(!region_ok((uintptr_t)efi_main,4)||!region_ok((uintptr_t)st,st->hdr.header_size))return FAILURE;
    memset(note,0,sizeof(*note));written=0;
    note->magic=0x48414b4956454e31ULL;note->revision=1;note->result=FAILURE;
    note->step=1;
    void *fdt=NULL;
    for(uint64_t i=0;i<st->nr_tables;i++)if(!memcmp(&dt_id,&st->tables[i].guid,sizeof(dt_id))){
        if(fdt)return FAILURE;fdt=st->tables[i].table;
    }
    if(!matched(fdt))return FAILURE;
    note->step=2;note->el=REG(CurrentEL)>>2;note->frequency=REG(CNTFRQ_EL0);note->cpu=REG(MPIDR_EL1);
    const struct platform *plat=selected;
    if(plat!=&platform_venice || !venice_cpu_ok(note->el,note->cpu,note->frequency,plat))return FAILURE;
    note->board=735;note->gicd=plat->gic_dist;note->gicr=plat->gic_redist;note->gicr_size=plat->gic_redist_size;
    note->cores=plat->cores;note->shift=plat->core_shift;note->small=plat->small_cores;note->psci_hvc=plat->psci_hvc;
    memcpy(note->board_name,plat->name,7);memcpy(note->soc,"sm8950",7);memcpy(note->build,VENICE_BUILD,sizeof(VENICE_BUILD));
    print("HakiOS platform %s, EL%u\n",plat->name,(unsigned)note->el);
    note->gop=!EFI_ERROR(BS->locate_protocol(&gop_id,NULL,(void **)&GOP)) && GOP!=NULL;
    note->step=3;
    if(plat->own.last_lba || plat->fb_base || !resident_map())return FAILURE;
    note->held=1;
    if (*(volatile const uint64_t *)(uintptr_t)0xc7810080ULL != PAYLOAD_BYTES)return FAILURE;
    struct payload_info pi;
    note->step=4;
    if(!parse_payload(&pi,1) || !pi.kernel || !pi.identity || pi.usb_mode || pi.forced_base ||
       pi.resident_rd || pi.resident || pi.logo || pi.checkpoint ||
#if defined(VENICE_ENTRY_TRACE) || defined(VENICE_RESIDENT_WINDOW) || defined(VENICE_ARM64E_DATA) || defined(VENICE_TIMER_SOURCE)
       !pi.ramdisk || pi.ramdisk_size!=32768 ||
#else
       pi.ramdisk ||
#endif
       !str_eq(pi.cmdline,VENICE_ARGS) ||
#if defined(VENICE_ARM64E_DATA) || defined(VENICE_TIMER_SOURCE) || defined(VENICE_KER00_TRACE)
       venice_single_cpu_args(pi.cmdline,sizeof(VENICE_ARGS))!=1)return FAILURE;
#else
       venice_single_cpu_args(pi.cmdline,sizeof(VENICE_ARGS))!=0)return FAILURE;
#endif
    note->bytes=PAYLOAD_BYTES;note->kernel=pi.kernel_size;note->identity=pi.identity_size;
    note->step=5;
    struct identity_view id;
    if(!identity_from_blob(pi.identity,pi.identity_size,&id)||!id.given||!str_eq(id.platform,"t8030")||
       id.width!=828 || id.height!=1792 || id.scale!=2)return FAILURE;
    memcpy(note->apple,id.platform,6);note->screen_w=id.width;note->screen_h=id.height;
    note->step=6;
    if(!kernel_layout(pi.kernel,pi.kernel_size,&note->low,&note->high,&note->entry))return FAILURE;
    if(note->low<KERNEL_VIRT_BASE+KERNEL_LINK_OFFSET || note->high<note->low ||
       note->high-KERNEL_VIRT_BASE>0x10000000 || !note->entry)return FAILURE;
    note->min_needed=((note->high-KERNEL_VIRT_BASE+0x3fff)&~0x3fffULL)+0x10000+0x4000+0x4000000;
#if defined(VENICE_ENTRY_TRACE) || defined(VENICE_RESIDENT_WINDOW) || defined(VENICE_ARM64E_DATA) || defined(VENICE_TIMER_SOURCE)
    note->min_needed+=pi.ramdisk_size;
#endif
#ifndef VENICE_TABLE_TRACE
    describe(&id);if(!note->adt_length)return FAILURE;
#endif
    note->step=7;
#ifdef VENICE_RESIDENT_WINDOW
    if(!rw_regions(fdt,&pi))return FAILURE;
#endif
    if(!choose_window(&pi))return FAILURE;
    note->claim=1;note->physical=win_base;note->window=win_size;
    if(!region_ok(win_base,win_size) || overlaps(win_base,win_size,PAYLOAD_BASE,PAYLOAD_MAX_SIZE) || low_dma)return FAILURE;
#ifdef VENICE_KERNEL_STAGE
    note->step=12;
#ifdef VENICE_TABLE_TRACE
    describe(&id);
    int staged=note->adt_length && stage_development(&pi,fdt);
#else
    int staged=stage_development(&pi,fdt);
#endif
#endif
#ifdef VENICE_HANDOFF_OBSERVE
    note->step=14;
    int collected=ho_collect(fdt);
#endif
#ifdef VENICE_MENU_FRAME
    note->step=15;
    int drawn=stage_frame();
#elif defined(VENICE_FAST_FRAME)
    note->step=17;
    int drawn=stage_fast_frame();
#endif
#ifdef VENICE_RESIDENT_WINDOW
    note->step=16;
    int approved=rw_check_held();
    if(approved)describe(&id);
#ifdef VENICE_RESIDENT_STAGE
    if(approved)approved=data_stage(&pi);
#endif
#endif
#ifdef VENICE_ARM64E_DATA
    note->step=19;
#ifdef VENICE_PUBLIC_SESSION
    int compared=approved&&note->adt_length&&v14_measure(&pi);
#else
    int compared=v14_measure(&pi);
#endif
#endif
    note->step=8;
#ifdef VENICE_ENTRY_TRACE
    if(!release_execution())return FAILURE;
#elif defined(VENICE_EL1_PROBE)
    note->step=13;
    if(!run_el1(fdt))return FAILURE;
#else
    if(EFI_ERROR(BS->free_pages(win_base,win_size>>12)))return FAILURE;
#endif
    note->released=1;note->eligible=0;
#ifdef VENICE_KERNEL_STAGE
    if(!staged)return FAILURE;
#ifdef VENICE_ENTRY_TRACE
#ifdef VENICE_TABLE_TRACE
#ifdef VENICE_PRIVATE_TREE
    note->revision=7;
#else
    note->revision=6;
#endif
    print("Cold bootstrap tables checked without enabling translation.\n");
#else
#ifdef VENICE_KER00_TRACE
    note->revision=17;
#else
    note->revision=5;
#endif
#endif
    print("DEVELOPMENT first CPU trace returned before MMU. No root mount.\n");
#else
    note->revision=4;
    print("Development kernel data staged, compared, erased and released. No branch.\n");
#endif
#else
#ifdef VENICE_EL1_PROBE
    note->revision=LAB_REVISION;
    print("EL1 session returned to resident firmware. No XNU branch.\n");
#else
    print("Window released. Format probe only, no kernel branch.\n");
#endif
#endif
#ifdef VENICE_MENU_OBSERVE
    note->step=10;
    if (!compare_and_time(fdt))return FAILURE;
    note->revision=2;
#elif defined(VENICE_APFS_READ)
    note->step=11;
    if(!check_apfs_ro())return FAILURE;
    note->revision=3;
#elif defined(VENICE_BOOT_FILES)
    note->step=18;
    if(!check_boot_files())return FAILURE;
    note->revision=13;
#elif defined(VENICE_TIMER_SOURCE)
    note->step=20;
    if(!timer16_collect(fdt))return FAILURE;
    note->revision=16;
    print("Timebase callbacks exercised in EFI only. No kernel or timer interrupt.\n");
#elif defined(VENICE_ARM64E_DATA)
    if(!compared)return FAILURE;
#ifdef VENICE_PUBLIC_SESSION
    note->revision=15;
#else
    note->revision=14;
#endif
    print("Read back ten KER00 data segments and init v2. Metadata opaque, no relocation or branch.\n");
#endif
#ifdef VENICE_HANDOFF_OBSERVE
    if(!collected)return FAILURE;
    note->revision=8;
#endif
#ifdef VENICE_MENU_FRAME
    if(!drawn)return FAILURE;
    note->revision=9;
#elif defined(VENICE_FAST_FRAME)
    if(!drawn)return FAILURE;
    note->revision=12;
#endif
#ifdef VENICE_RESIDENT_WINDOW
    if(!approved||!note->adt_length||!rw_check_released())return FAILURE;
#ifdef VENICE_PUBLIC_SESSION
    print("Public arm64e arguments and RAMDisk verified in the current grant. No XNU execution.\n");
#elif defined(VENICE_RESIDENT_STAGE)
    note->revision=11;
    print("Compact data load checked and cleared. No XNU branch.\n");
#else
    note->revision=10;
    print("96 MiB returned. Geometry verified only. No normal kernel entry.\n");
#endif
#endif
    note->step=9;note->result=0;
    return 0;
}
