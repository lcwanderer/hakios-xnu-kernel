// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef VENICE_FASTMENU_H
#define VENICE_FASTMENU_H
#include "../menu/venice_menu.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Same contract as hm_render. For aligned little-endian RGBA home frames
 * this renders from lossless spans. Other states use the original renderer. */
int hfm_render(const struct hm_menu *menu,const struct hm_surface *surface);
/* Only for the same exclusively owned buffer containing the previous full
 * frame, after a tick that changed no state other than elapsed time. Both
 * states must be active, and the page/selection/blockers must agree.
 * On error the buffer is untouched. Use hfm_render for a full refresh. */
int hfm_countdown(const struct hm_menu *previous,const struct hm_menu *menu,
                  const struct hm_surface *surface);
#ifdef __cplusplus
}
#endif
#endif
