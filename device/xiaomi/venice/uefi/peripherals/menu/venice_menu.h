// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HAKIOS_VENICE_HOST_MENU_H
#define HAKIOS_VENICE_HOST_MENU_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

#define HM_WIDTH 1120u
#define HM_HEIGHT 2436u
#define HM_TIMEOUT_NS UINT64_C(8000000000)
#define HM_DEBOUNCE_NS UINT64_C(32000000)
enum hm_format { HM_BGRA8888=0, HM_RGBA8888=1, HM_BGRX8888=2, HM_RGBX8888=3 };
enum hm_keys { HM_POWER=1, HM_VOLUME_UP=2, HM_VOLUME_DOWN=4 };
enum hm_blocker {
    HM_DISPLAY_UNVERIFIED=1, HM_MEMORY_SHORT=2, HM_SYSTEM_UNVERIFIED=4, HM_LOADER_UNVERIFIED=8,
    HM_UNKNOWN=16, HM_CURRENT_BLOCKERS=15
};
enum hm_page { HM_HOME=0, HM_UNAVAILABLE, HM_DIAGNOSTIC_PAGE, HM_CONFIRM, HM_RETURNED };
enum hm_route { HM_ROW_HYPEROS=0, HM_ROW_IOS=1, HM_ROW_DIAGNOSTICS=2 };
enum hm_result {
    HM_BAD_ARGUMENT=-1, HM_BAD_TIME=-2, HM_BAD_SURFACE=-3, HM_BAD_SUBMISSION=-4,
    HM_IDLE=0, HM_REDRAW=1, HM_HYPEROS=2, HM_DIAGNOSTICS=3, HM_IOS_REQUEST=4
};
enum hm_reason { HM_PENDING=0, HM_EXPLICIT, HM_TIMEOUT, HM_CANCEL, HM_FAILED, HM_CONFIRMED };
struct hm_surface { void *pixels; size_t bytes,stride_bytes; enum hm_format format; };
struct hm_frame { uint64_t submission_id,content_id,ns; };
struct hm_input { uint32_t keys,touch_active,x,y,cancel; };
struct hm_menu {
    uint64_t content_id,started_ns,now_ns,last_submission_id,last_submission_ns;
    uint64_t transition_ns;
    uint32_t blockers;
    int page,selected,seconds,result,reason;
    uint32_t previous,stable,armed,contact,neutral;
    int touch_row;
};
// All clocks use caller-supplied monotonic nanoseconds. The menu has no clock,
// display, device or system-launch functions. A zero blocker mask is an
// explicit hypothetical ready state; the shipped host fixture uses 15.
int hm_init(struct hm_menu *menu,uint64_t now_ns,uint32_t blockers);
int hm_step(struct hm_menu *menu,uint64_t now_ns,const struct hm_input *input);
int hm_fallback(struct hm_menu *menu,uint64_t now_ns);
int hm_hit_test(uint32_t x,uint32_t y);
int hm_render(const struct hm_menu *menu,const struct hm_surface *surface);
// Bookkeeping only. A repeat presentation can reuse a previously drawn image.
int hm_note_submit(struct hm_menu *menu,uint64_t submission_id,uint64_t now_ns,struct hm_frame *out);
#ifdef __cplusplus
}
#endif
#endif
