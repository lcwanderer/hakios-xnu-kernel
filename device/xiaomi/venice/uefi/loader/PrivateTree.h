// SPDX-License-Identifier: BSD-2-Clause-Patent
// The public diagnostic tree and the private working tree have disjoint storage.
// Fresh RNDR output is only ever stored in the private chosen property. No
// timestamp, static seed, previous boot variable or Android seed fallback.
static size_t chosen_at,seed_at;
struct hv_private_report {
    uint64_t tag,feature,attempts,generated,public_bytes,private_bytes,cleared;
};
#ifdef VENICE_RESIDENT_STAGE
#define PRIVATE_REPORT_OFFSET 0x2900
#define PRIVATE_DT 0xc9828000ULL
#define PRIVATE_BA 0xc9838000ULL
#else
#define PRIVATE_REPORT_OFFSET 0x3500
#define PRIVATE_DT 0xcb828000ULL
#define PRIVATE_BA 0xcb838000ULL
#endif
static struct hv_private_report *const secret_status=(void *)(uintptr_t)(STAMP+PRIVATE_REPORT_OFFSET);

static int fill_private_tree(uint8_t *dst,struct boot_args *ba) {
    struct hv_private_report *s=secret_status;
    memset(s,0,sizeof(*s));
    size_t n=note->adt_length;
    if((uintptr_t)dst!=PRIVATE_DT || n>8192 || (chosen_at|seed_at|n)&3 ||
       chosen_at<8 || chosen_at>=n || seed_at<chosen_at+48 || seed_at>=n ||
       n+292>65536 || !ba || (uintptr_t)ba!=PRIVATE_BA)return 0;
    s->feature=REG(ID_AA64ISAR0_EL1)>>60;
    if(s->feature!=1)return 0;
    // Insert one property before the first child. 4-byte values are sufficient
    // even when the property data is not naturally aligned to eight bytes.
    uint32_t *count=(uint32_t *)(void *)(dst+chosen_at);
    if(!*count || *count>=32)return 0;
    memmove(dst+seed_at+292,dst+seed_at,n-seed_at);
    memset(dst+seed_at,0,292);
    memcpy(dst+seed_at,"random-seed",sizeof("random-seed"));
    *(uint32_t *)(void *)(dst+seed_at+32)=256;
    ++*count;
    for(unsigned word=0;word<32;word++){
        unsigned success=0;
        uint8_t *out=dst+seed_at+36+8*word;
        for(unsigned retry=0;retry<16 && !success;retry++) {
            s->attempts++;
            __asm__ volatile(
                "mrs x9, S3_3_C2_C4_0\n"
                "cset %w0, ne\n"
                "b.eq 1f\n"
                "str w9, [%1]\n"
                "lsr x9, x9, #32\n"
                "str w9, [%1, #4]\n"
                "1: mov x9, xzr\n"
                : "=&r"(success) : "r"(out) : "x9","cc","memory");
        }
        if(!success)return 0;
        s->generated+=8;
    }
    s->public_bytes=n;s->private_bytes=n+292;
    ba->deviceTreeLength=(uint32_t)s->private_bytes;
    return 1;
}
