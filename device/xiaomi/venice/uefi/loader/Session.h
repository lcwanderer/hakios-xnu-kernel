// HakiOS session 2. Compare the HLOS description against the active EFI map.
// Only geometry is reported. No high RAM is dereferenced or registered.
#include "../display/MenuDiagnostic.h"
#include "hlos/VeniceMemory.h"
#include "platform_window_efi.h"
struct hv_session {
    uint64_t marker, revision, screening, candidate, span, fixed, dynamic, wide, mmio;
    uint64_t key, descriptors, aligned_external, required, geometry, allocated;
    uint64_t keyboard, touch, block, file, high_registered, high_accessed;
    struct hv_menu_receipt menu;
};
_Static_assert(sizeof(struct hv_session)==232,"session ABI");
static _Alignas(8) uint8_t scratch[2*HV_MAP_CAP];
static int installed(const efi_guid *id){
    void *p=NULL;return !EFI_ERROR(BS->locate_protocol(id,NULL,&p))&&p!=NULL;
}
static int compare_and_time(const void *tree) {
    static const efi_guid text={0x387477c1,0x69c7,0x11d2,{0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b}};
    static const efi_guid touch={0x8d59d32b,0xc655,0x4ae9,{0x9b,0x15,0xf2,0x59,0x04,0x99,0x2a,0x43}};
    static const efi_guid block=EFI_BLOCK_IO_GUID;
    static const efi_guid fs={0x964e5b22,0x6459,0x11d2,{0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b}};
    struct hv_session *r=(void *)(uintptr_t)(STAMP+0x3000);
    memset(r,0,sizeof(*r));r->revision=2;
    VENICE_MEMORY_RESULT found={0};
    int rc=VeniceMemoryAssess(tree,fdt_totalsize(tree),(uintptr_t)tree,HLOS_START,0x8760000,NULL,0,&found);
    r->screening=rc;r->candidate=found.Candidate.Base;r->span=found.Candidate.Bytes;
    r->fixed=found.FixedRanges;r->dynamic=found.DynamicRequests;r->wide=found.WideRequests;r->mmio=found.MmioRanges;
    // All declared conventional RAM for this build is inside the carrier.
    // Reserve the full carrier plus all boot data up to the end of HLOS low RAM.
    const struct hv_block deny[]={{HLOS_START,0xd7800000ULL-HLOS_START}};
    struct hv_window_review review={0};
    if(hv_window_review_now(BS,note->min_needed,deny,1,scratch,sizeof(scratch),&review))return 0;
    r->key=review.map_key;r->descriptors=review.descriptor_count;
    r->aligned_external=review.largest_aligned_bytes;r->required=review.required_aligned_bytes;
    r->geometry=review.sufficient_geometry;r->allocated=review.allocation_verified;
    r->keyboard=installed(&text);r->touch=installed(&touch);r->block=installed(&block);r->file=installed(&fs);
    if(hv_menu_diagnostic(&r->menu,note->gop,NULL)!=0)return 0;
    r->marker=0x48414b494d454e32ULL;
    return 1;
}
