/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v196 resident mission-mode lifecycle & live STA helpers.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero libc/memcpy/memset, zero float, zero logging side effects. Zero
 * PMIC/VRM voltage rail mutations. Zero fake AP spoofing. Zero fake keys.
 *
 * Architecture:
 *   - On desktop (or explicit wifi_resident=1; opt-out wifi_resident=0 keeps
 *     wifi-v195 teardown verbatim), Pass 1 (caldb) completes CBC-D normally
 *     and Pass 2 keeps WLFW/QMI/MHI/PCIe/SMMU/CE/DP/vdev0 resident after the
 *     initial 13-channel scan instead of tearing down in CBC-D.
 *   - A bounded, lock-ordered background poll thread (wifi-fig-poll) services
 *     CE2 (credits, SCAN_EV, WMI_MGMT_RX Beacon/ProbeResp/Auth/AssocResp/Deauth)
 *     and DPRX (cookie-safe p194 3-ring decoder).
 *   - Single-owner idempotent teardown (venice_p196_res_sm) runs from
 *     hakios_wifi_stop() (can_sleep=true) or VENICE-QUIESCE: step=wifi
 *     (hakios_wifi_quiesce(), can_sleep=false, zero locks/sleeps).
 *   - Honest capability boundaries:
 *       * Live scan (0x3003/0x3001), vdev_start (0x5003), vdev_up (0x5005),
 *         vdev_stop/down (0x5006/0x5007), peer_create/assoc (0x6001/0x6005),
 *         and mgmt_tx (0x7008) use qca_cld3_fig_v2.ko-verified wire codecs.
 *       * WMI_VDEV_INSTALL_KEY_CMDID and HW TCL/WBM TX SRNG layout are not yet
 *         verified from qca_cld3_fig_v2.ko (no erofs tool on host to extract
 *         vendor_dlkm.img offline); live install_key/tx_eth return EOPNOTSUPP
 *         honestly until those wire layouts are verified.
 */
#ifndef VENICE_FIG_P196_H
#define VENICE_FIG_P196_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P196_LOG_MAX_BYTES 148u
#define VENICE_P196_RES_LIVE_FMT \
	"VENICE-WIFI6-RESIDENT: state=live vdev=%u ep=%u ap=%u net=%u u=%u\n"
#define VENICE_P196_RES_STOP_FMT \
	"VENICE-WIFI6-RESIDENT: stop=%s slp=%u ap=%u mg=%u dp=%u/%u\n"
#define VENICE_P196_RES_SCAN_FMT \
	"VENICE-WIFI6-RESIDENT: scan sid=0x%x p=%u rc=%d ap=%u\n"
#define VENICE_P196_RES_JOIN_FMT \
	"VENICE-WIFI6-RESIDENT: join sec=%d op=%s rc=%d\n"

#define VENICE_P196_RES_OFF      0u
#define VENICE_P196_RES_ACTIVE   1u
#define VENICE_P196_RES_STOPPING 2u
#define VENICE_P196_RES_STOPPED  3u

#define VENICE_P196_SEC_OPEN     0
#define VENICE_P196_SEC_WPA2_PSK 1

struct venice_p196_res_sm {
	uint32_t phase;
	bool     vdev_live;
	bool     peer_live;
	bool     scan_pending;
	bool     port_open;
	bool     teardown_can_sleep;
	uint32_t teardown_count;
	uint32_t ap_rx;
	uint32_t mgmt_rx;
	uint32_t dprx_ok;
	uint32_t dprx_err;
};

static inline bool
venice_p196_resident_enabled(uint32_t desk_mode, bool has_res, uint32_t res_val)
{
	if (has_res) {
		return res_val != 0u;
	}
	return desk_mode != 0u;
}

static inline bool
venice_p196_should_keep_resident(bool res_en, uint32_t cbc_mode, uint32_t cbc_pass,
    bool wmi_ready, bool vdev_sent, bool ce_active, bool defer_stopping,
    bool bar_lost, bool ep_lost)
{
	if (!res_en) return false;
	if (cbc_mode != 0u && cbc_pass != 2u) return false;
	return wmi_ready && vdev_sent && ce_active &&
	    !defer_stopping && !bar_lost && !ep_lost;
}

/* Honest join capability check: never claim WPA2-PSK support without install_key. */
static inline bool
venice_p196_can_join_security(int security, bool has_vdev_start,
    bool has_tx_mgmt, bool has_install_key)
{
	if (!has_vdev_start || !has_tx_mgmt) return false;
	if (security == VENICE_P196_SEC_OPEN) return true;
	if (security == VENICE_P196_SEC_WPA2_PSK) return has_install_key;
	return false;
}

/* Adaptive bounded polling interval for background wifi-fig-poll thread. */
static inline uint32_t
venice_p196_poll_sleep_us(uint32_t rx_events, uint32_t idle_streak)
{
	if (rx_events != 0u) return 2000u;
	if (idle_streak < 50u) return 4000u;
	return 10000u;
}

/* Resolve BSD net unit cleanly (0 default; 1 only if explicitly requested). */
static inline uint32_t
venice_p196_resolve_net_unit(bool has_unit, uint32_t unit_val)
{
	if (has_unit && unit_val <= 1u) return unit_val;
	return 0u;
}

static inline void
venice_p196_res_sm_reset(struct venice_p196_res_sm *sm)
{
	if (!sm) return;
	sm->phase = VENICE_P196_RES_OFF;
	sm->vdev_live = false;
	sm->peer_live = false;
	sm->scan_pending = false;
	sm->port_open = false;
	sm->teardown_can_sleep = false;
	sm->teardown_count = 0u;
	sm->ap_rx = 0u;
	sm->mgmt_rx = 0u;
	sm->dprx_ok = 0u;
	sm->dprx_err = 0u;
}

static inline bool
venice_p196_res_sm_activate(struct venice_p196_res_sm *sm, bool vdev_live)
{
	if (!sm || sm->phase == VENICE_P196_RES_ACTIVE ||
	    sm->phase == VENICE_P196_RES_STOPPING) {
		return false;
	}
	sm->phase = VENICE_P196_RES_ACTIVE;
	sm->vdev_live = vdev_live;
	sm->peer_live = false;
	sm->scan_pending = false;
	sm->port_open = false;
	return true;
}

/* Idempotent single-owner teardown claim: returns true exactly once. */
static inline bool
venice_p196_res_sm_begin_teardown(struct venice_p196_res_sm *sm, bool can_sleep)
{
	if (!sm || sm->phase != VENICE_P196_RES_ACTIVE) return false;
	sm->phase = VENICE_P196_RES_STOPPING;
	sm->scan_pending = false;
	sm->port_open = false;
	sm->teardown_can_sleep = can_sleep;
	sm->teardown_count++;
	return true;
}

static inline void
venice_p196_res_sm_finish_teardown(struct venice_p196_res_sm *sm)
{
	if (!sm) return;
	sm->vdev_live = false;
	sm->peer_live = false;
	sm->scan_pending = false;
	sm->port_open = false;
	sm->phase = VENICE_P196_RES_STOPPED;
}

#endif /* VENICE_FIG_P196_H */
