// SPDX-License-Identifier: BSD-2-Clause-Patent
// This observation has no CPU state writes, hardware calls or kernel entry.
// Only feature fields and booleans are exported, never the contents of TTBR or VBAR.
#include "../display/BootReason.h"
#include "../storage/venice_stream.h"
struct ho_snapshot {
    uint64_t tag,revision,nonce,el,spsel,daif,ctl,shim_vectors,vectors_aligned;
    uint64_t pa,fgt,tgran4,hafdbs,tcrx,s1pie,s1poe,d128,gcs,ips,epd1;
    uint64_t input_handle,input_protocol,chosen_framebuffer,original_efi;
    int64_t reason_status;
    struct hv_boot_reason reason;
    int64_t stream_status;
    struct hkv_stream_info stream;
    uint64_t untouched,done;
};
_Static_assert(sizeof(struct ho_snapshot)==320 && sizeof(struct audit_record)<=0x3000,"observation ABI");
static int ho_collect(const void *tree) {
    struct ho_snapshot *s=(void *)(uintptr_t)(STAMP+0x3000);
    memset(s,0,sizeof(*s));
    if(win_base!=0xca000000ULL||win_size!=BASE_ALIGN)return 0;
    s->revision=8;
    s->nonce=REG(CNTVCT_EL0);
    s->el=REG(CurrentEL)>>2;s->spsel=REG(SPSel);s->daif=REG(DAIF);
    uint64_t vectors=REG(VBAR_EL1),ctl=REG(SCTLR_EL1),tcr=REG(TCR_EL1);
    uint64_t mmfr0=REG(ID_AA64MMFR0_EL1),mmfr1=REG(ID_AA64MMFR1_EL1);
    uint64_t mmfr3=REG(S3_0_C0_C7_3),pfr1=REG(ID_AA64PFR1_EL1);
    s->ctl=ctl&0x2001005;
    s->shim_vectors=vectors==HLOS_START+0x800;
    s->vectors_aligned=!(vectors&2047);
    s->pa=mmfr0&15;s->fgt=(mmfr0>>56)&15;s->tgran4=(mmfr0>>28)&15;
    s->hafdbs=mmfr1&15;s->tcrx=mmfr3&15;s->s1pie=(mmfr3>>8)&15;
    s->s1poe=(mmfr3>>16)&15;s->d128=(mmfr3>>32)&15;s->gcs=(pfr1>>44)&15;
    s->ips=(tcr>>32)&7;s->epd1=(tcr>>23)&1;
    s->input_handle=ST->con_in_handle!=NULL;s->input_protocol=ST->con_in!=NULL;
    int chosen=fdt_path_offset(tree,"/chosen"),len=0;
    if(chosen<0)return 0;
    s->original_efi=fdt_getprop(tree,chosen,"linux,uefi-system-table",&len)!=NULL;
    s->chosen_framebuffer=fdt_node_offset_by_compatible(tree,-1,"simple-framebuffer")>=0;
    s->reason_status=hv_boot_reason_fdt(tree,fdt_totalsize(tree),&s->reason);
    s->stream_status=hkv_stream_inspect(tree,fdt_totalsize(tree),&s->stream);
    s->untouched=REG(VBAR_EL1)==vectors && REG(SCTLR_EL1)==ctl && REG(TCR_EL1)==tcr &&
                 REG(DAIF)==s->daif && REG(SPSel)==s->spsel;
    s->done=REG(CNTVCT_EL0);
    s->tag=0x48414b494f425331ULL;
    return s->untouched && s->nonce && s->done>=s->nonce;
}
