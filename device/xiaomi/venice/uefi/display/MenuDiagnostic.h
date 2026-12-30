// SPDX-License-Identifier: MIT
// Include once in the HakiOS EFI loader. No graphics, input-device, storage,
// watchdog, runtime variable, boot-service or operating-system calls.
#ifndef HAKIOS_VENICE_MENU_DIAGNOSTIC_H
#define HAKIOS_VENICE_MENU_DIAGNOSTIC_H
#include "efi.h"

#define HV_MENU_GOP        (1ULL << 0)
#define HV_MENU_AUTHORIZED (1ULL << 1)
#define HV_MENU_KEYS       (1ULL << 2)
#define HV_MENU_TIMEOUT    (1ULL << 3)
#define HV_MENU_CANCELLED  (1ULL << 4)
#define HV_MENU_REJECTED   (1ULL << 5)
#define HV_MENU_HZ 19200000ULL
#define HV_MENU_PERIOD (HV_MENU_HZ / 50ULL)
#define HV_MENU_OWNER_V1 0x48564d4e00000001ULL
#define HV_MENU_SCREEN_GRANT 1U
#define HV_MENU_INPUT_GRANT  2U
enum hv_menu_choice { HV_MENU_HYPEROS=0, HV_MENU_DIAGNOSTIC=1 };
enum hv_menu_action { HV_MENU_IDLE=0, HV_MENU_RETURN=1, HV_MENU_INSPECT=2, HV_MENU_CANCEL=3 };
struct hv_menu_receipt {
    uint64_t sequence, elapsed_ticks, elapsed_us, frequency, choice, steps, flags, status;
};
_Static_assert(sizeof(struct hv_menu_receipt)==64,"HakiOS menu receipt layout");
// Optional, in-process callbacks of the real, currently active UI owner.
// authorize() must confirm current screen and key ownership on every poll.
// read_action() consumes only a fresh, intentional, already debounced owner
// selection. Polling never takes control of an input device or draws a frame.
// Never accept function pointers from an image, DT, user data or load options.
struct hv_menu_owner {
    uint64_t revision;
    void *context;
    uint32_t (EFIAPI *authorize)(void *);
    efi_status (EFIAPI *read_action)(void *,uint32_t *);
};
static inline uint64_t hv_menu_frequency(void) {
    uint64_t hz;
    __asm__ volatile("isb\n\tmrs %0, cntfrq_el0":"=r"(hz)::"memory");
    return hz;
}
static inline uint64_t hv_menu_counter(void) {
    uint64_t tick;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0":"=r"(tick)::"memory");
    return tick;
}
static inline efi_status hv_menu_done(struct hv_menu_receipt *r,uint64_t elapsed,efi_status code) {
    r->elapsed_ticks=elapsed;
    // 19.2 MHz = 96 ticks / 5 us. Split the quotient to avoid overflow.
    r->elapsed_us=(elapsed/96ULL)*5ULL+((elapsed%96ULL)*5ULL)/96ULL;
    r->status=code;
    return code;
}
static inline efi_status hv_menu_diagnostic(struct hv_menu_receipt *r,uint64_t gop_present,
                                           const struct hv_menu_owner *owner) {
    if(!r)return EFI_ERROR_BIT|2ULL;
    r->sequence=0;r->elapsed_ticks=0;r->elapsed_us=0;r->frequency=hv_menu_frequency();
    r->choice=HV_MENU_HYPEROS;r->steps=0;r->flags=gop_present==1?HV_MENU_GOP:0;
    r->status=EFI_ERROR_BIT|6ULL;
    if(r->frequency!=HV_MENU_HZ)return hv_menu_done(r,0,EFI_ERROR_BIT|3ULL);
    // Without GOP the owner is not examined (even if the caller passed one).
    int interactive=gop_present==1&&owner&&owner->revision==HV_MENU_OWNER_V1&&
                    owner->authorize&&owner->read_action;
    uint64_t start=hv_menu_counter(),last=start,next=HV_MENU_PERIOD;
    uint32_t repeats=0;
    r->sequence=8;r->steps=1;
    for(;;){
        uint64_t now=hv_menu_counter();
        if(now<last)return hv_menu_done(r,last-start,EFI_ERROR_BIT|7ULL);
        if(now==last) {
            if(++repeats>1048576U)return hv_menu_done(r,last-start,EFI_ERROR_BIT|18ULL);
            continue;
        }
        repeats=0;last=now;
        uint64_t elapsed=now-start;
        if(elapsed>=8ULL*HV_MENU_HZ){
            r->flags|=HV_MENU_TIMEOUT;
            // Never synthesize a skipped second after a delayed counter read.
            return hv_menu_done(r,elapsed,r->steps==8?0:(EFI_ERROR_BIT|18ULL));
        }
        if(elapsed>=r->steps*HV_MENU_HZ){
            if(elapsed>=(r->steps+1ULL)*HV_MENU_HZ)
                return hv_menu_done(r,elapsed,EFI_ERROR_BIT|18ULL);
            r->sequence=(r->sequence<<4)|(8ULL-r->steps);
            r->steps++;
        }
        if(!interactive||elapsed<next)continue;
        next=elapsed+HV_MENU_PERIOD;
        uint32_t rights=owner->authorize(owner->context);
        if(!(rights&HV_MENU_SCREEN_GRANT)){interactive=0;continue;}
        r->flags|=HV_MENU_AUTHORIZED;
        if(rights!=(HV_MENU_SCREEN_GRANT|HV_MENU_INPUT_GRANT)){interactive=0;continue;}
        r->flags|=HV_MENU_KEYS;
        uint32_t event=HV_MENU_IDLE;
        efi_status status=owner->read_action(owner->context,&event);
        if(status==(EFI_ERROR_BIT|6ULL))continue;
        if(status||event>HV_MENU_CANCEL){
            r->flags|=HV_MENU_REJECTED;interactive=0;continue;
        }
        if(event==HV_MENU_IDLE)continue;
        // Revalidate the grant and the deadline before accepting a choice.
        if(owner->authorize(owner->context)!=(HV_MENU_SCREEN_GRANT|HV_MENU_INPUT_GRANT)){
            r->flags|=HV_MENU_REJECTED;interactive=0;continue;
        }
        now=hv_menu_counter();
        if(now<last)return hv_menu_done(r,last-start,EFI_ERROR_BIT|7ULL);
        elapsed=now-start;
        if(elapsed>=8ULL*HV_MENU_HZ){
            r->flags|=HV_MENU_TIMEOUT;
            return hv_menu_done(r,elapsed,r->steps==8?0:(EFI_ERROR_BIT|18ULL));
        }
        if(event==HV_MENU_CANCEL)r->flags|=HV_MENU_CANCELLED;
        if(event==HV_MENU_INSPECT)r->choice=HV_MENU_DIAGNOSTIC;
        return hv_menu_done(r,elapsed,0);
    }
}
#endif
