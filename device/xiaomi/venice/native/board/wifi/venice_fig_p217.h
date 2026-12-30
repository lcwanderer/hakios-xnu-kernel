/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 STA. The names in the historical generic VDEV table at 0x12/0x13
 * are incorrect for this target. wma_vdev_create_set_param 0x3931ac and
 * wma_roam_scan_bmiss_cnt 0x3bca14 use first/final missed-beacon counts. */
#ifndef VENICE_FIG_P217_H
#define VENICE_FIG_P217_H
#define P217_BMISS_FIRST_ID 0x12u
#define P217_BMISS_FINAL_ID 0x13u
#define P217_FIRST 10u
#define P217_FINAL 20u
_Static_assert(P217_FIRST>=5u && P217_FIRST<P217_FINAL && P217_FINAL<=100u,
               "Fig STA beacon miss bounds");
#endif
