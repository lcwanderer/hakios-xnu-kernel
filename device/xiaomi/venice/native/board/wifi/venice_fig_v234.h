/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v234 TX descriptor + BAR0 shadow doorbell fixes:
 *   1. htt_tcl_metadata (dw13) = 1 | (vdev_id << 2) | (target_pdev_id << 10)
 *      (verified against dp_tx_vdev_attach @ 0x442e24..0x442e78: 0x0401 for
 *      vdev=0, pdev=1 instead of 0x0000 which selects TYPE=PEER_ID).
 *   2. Normal STA EAPOL to_fw framing (dp_tx_send_msdu_single @ 0x437a1c..0x437b40):
 *      NO 40 B ext2 prefix (pkt_offset=0), data_length=eth_len only, to_fw=1,
 *      bank_id=0 (NO_CIPHER), dw2[14:7]=vdev_id, dw4=(7<<16)|(1<<20),
 *      dw6=vdev_id|(1<<24), dw15=0.
 *   3. BAR0 shadow doorbells (fig_tbl_shadow_0_1 / 1_1):
 *      TCL_DATA0 HP     = slot 10 (BAR0 + 0x0924 -> 0x00a46000)
 *      SW2WBM_REL HP    = slot 18 (BAR0 + 0x0944 -> 0x00a37010)
 *      WBM2SW_REL0 TP   = slot 20 (BAR0 + 0x094c -> 0x00a3f07c)
 *
 * Pure inline header: freestanding (<stdbool.h>, <stddef.h>, <stdint.h> +
 * pure headers venice_fig_p197.h / venice_fig_p201.h), zero MMIO, zero sleep,
 * zero libc, zero float/SIMD, zero secrets.
 */
#ifndef VENICE_FIG_V234_H
#define VENICE_FIG_V234_H

#include "venice_fig_p197.h"
#include "venice_fig_p201.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_V234_TCL0_HP_SHADOW_OFF    0x0924u /* slot 10 -> 0x00a46000 */
#define VENICE_V234_SW2WBM_HP_SHADOW_OFF  0x0944u /* slot 18 -> 0x00a37010 */
#define VENICE_V234_WBM0_TP_SHADOW_OFF    0x094cu /* slot 20 -> 0x00a3f07c */

#define VENICE_V234_J234_FMT \
	"VENICE-WIFI6-J234-TX: tx=%u/%u hp=%u tp=%u wh=%u wt=%u co=%u/%u rs=%u ts=%u rb=%u m2=%u m4=%u\n"

struct venice_jdiag234_tx {
	uint32_t tx_ok;
	uint32_t tx_err;
	uint32_t tcl_hp;
	uint32_t tcl_tp;
	uint32_t wbm_hp;
	uint32_t wbm_tp;
	uint32_t comp_ok;
	uint32_t comp_err;
	uint32_t last_rel_src;
	uint32_t last_tx_st;
	uint32_t tcl_rb;
	uint32_t last_eapol_len;
	uint32_t m4_cnt;
	bool     armed;
    uint32_t control_slots;
    uint32_t own_ok,own_drop,own_other,bad_match;
    uint32_t ordinary, critical, eligible, m4_critical, tid6, m4_tid6;
    uint64_t first_ctl_us, final_ctl_us;
    uint32_t wmi_after_first, wmi_after_final;
};

static inline uint32_t
venice_v234_clamp(uint32_t v, uint32_t hi)
{
	return v < hi ? v : hi;
}

static inline void
venice_jdiag234_reset_for_vdev(struct venice_jdiag234_tx *st)
{
	if (!st) return;
	venice_p201_zero(st, (uint32_t)sizeof(*st));
}

static inline void
venice_jdiag234_arm(struct venice_jdiag234_tx *st)
{
	if (!st) return;
	venice_jdiag234_reset_for_vdev(st);
	st->armed = true;
}

static inline uint16_t
venice_v234_htt_tcl_metadata_vdev(uint8_t vdev_id, uint8_t target_pdev_id)
{
	return (uint16_t)(1u |
	    (((uint32_t)vdev_id & 0xffu) << 2) |
	    (((uint32_t)target_pdev_id & 0x3u) << 10));
}

static inline bool
venice_v234_tx_prepare_slot(uint8_t *slot_va, uint64_t slot_iova,
    uint8_t desc64[VENICE_P201_TCL_DATA_DESC_BYTES],
    const uint8_t *eth, uint32_t eth_len, uint32_t cookie,
    uint8_t vdev_id, uint8_t target_pdev_id, bool ptk_installed,
    uint16_t cmd_seq, uint32_t *out_flush_len)
{
	if (out_flush_len) *out_flush_len = 0u;
	if (!slot_va || !desc64 || !eth || eth_len < VENICE_P201_ETH_MIN ||
	    eth_len > VENICE_P201_ETH_MAX || (cookie >> 20) != 0u) {
		return false;
	}
	uint16_t et = venice_p201_r16_be(eth + 12u);
	bool is_eapol = (et == VENICE_P201_ETH_EAPOL);
	if (!is_eapol && et != VENICE_P201_ETH_IPV4 && et != VENICE_P201_ETH_ARP &&
	    et != VENICE_P201_ETH_IPV6) {
		return false;
	}

	venice_p201_copy(slot_va, eth, eth_len);
	venice_p201_zero(desc64, VENICE_P201_TCL_DATA_DESC_BYTES);

	uint8_t bank_id = (is_eapol || !ptk_installed)
	    ? VENICE_P201_TCL_BANK_OPEN_EAPOL
	    : VENICE_P201_TCL_BANK_WPA2_CCMP;

	uint32_t dw0 = (uint32_t)(slot_iova & 0xffffffffULL);
	uint32_t dw1 = (uint32_t)((slot_iova >> 32) & 0xffULL) |
	    ((uint32_t)VENICE_P201_WBM_RBM_SW0_TX0 << 8) |
	    ((cookie & 0xfffffu) << 12);
	uint32_t dw2 = ((uint32_t)(bank_id & 0x3fu) << 1) |
	    (((uint32_t)vdev_id & 0xffu) << 7) |
	    ((eth_len & 0x3fffu) << 15) |
	    (is_eapol ? (1u << 29) : 0u);
	uint32_t dw3 = 0u;
	uint32_t dw4 = is_eapol ? ((7u << 16) | (1u << 20)) : 0u;
	uint32_t dw5 = ((uint32_t)cmd_seq << 16);
	uint32_t dw6 = ((uint32_t)vdev_id & 0xffu) | (1u << 24);
	uint32_t dw13 = (uint32_t)venice_v234_htt_tcl_metadata_vdev(vdev_id, target_pdev_id);
	uint32_t dw15 = 0u;

	venice_p201_w32_le(desc64 + 0x00u, dw0);
	venice_p201_w32_le(desc64 + 0x04u, dw1);
	venice_p201_w32_le(desc64 + 0x08u, dw2);
	venice_p201_w32_le(desc64 + 0x0cu, dw3);
	venice_p201_w32_le(desc64 + 0x10u, dw4);
	venice_p201_w32_le(desc64 + 0x14u, dw5);
	venice_p201_w32_le(desc64 + 0x18u, dw6);
	venice_p201_w32_le(desc64 + 0x34u, dw13);
	venice_p201_w32_le(desc64 + 0x3cu, dw15);

	if (out_flush_len) *out_flush_len = eth_len;
	return true;
}

/* Only count completions matched to a locally submitted station control
 * frame, before reuse of its slot. Never emit a descriptor or identifier. */
static inline void
v236_track(struct venice_jdiag234_tx *st,uint32_t slot,bool control)
{
    if (slot>=VENICE_P197_TX_BUF_COUNT) return;
    uint32_t bit=1u<<slot;
    st->control_slots=(st->control_slots&~bit)|(control?bit:0u);
}
static inline void
v236_collect(struct venice_jdiag234_tx *st,const struct venice_p201_wbm_rel_info *r,
             uint64_t base,uint32_t active)
{
    if(!r->valid || r->sw_va_mode || r->rbm_id!=VENICE_P201_WBM_RBM_SW0_TX0 ||
        !r->sw_cookie || r->sw_cookie>VENICE_P197_TX_BUF_COUNT) {
        st->bad_match++;
        return;
    }
    uint32_t slot=r->sw_cookie-1u;
    uint32_t off=VENICE_P197_TX_OFF_BUFS+slot*VENICE_P197_TX_BUF_SIZE;
    uint32_t bit=1u<<slot;
    if (!(active&bit) || !base || base>UINT64_MAX-off || base+off!=r->buf_iova) {
        st->bad_match++;
        return;
    }
    if (!(st->control_slots&bit)) return;
    st->control_slots&=~bit;
    if (r->rel_src==VENICE_P201_WBM_SRC_FW && r->tx_status==1u) st->own_drop++;
    else if ((r->rel_src==VENICE_P201_WBM_SRC_TQM || r->rel_src==VENICE_P201_WBM_SRC_FW)
        && r->tx_status==VENICE_P201_WBM_STATUS_OK) st->own_ok++;
    else st->own_other++;
}
#endif /* VENICE_FIG_V234_H */
