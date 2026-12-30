/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) Pass-2 WAKE#/detect recovery retry and step-isolated
 * rx_clear telemetry + clean A/B RF/ANI controls.
 *
 * Compact optional boot-arg wifi_p187 (default 0, sanitized to 0x1f, <= 12 B):
 *   bit 0 (0x01) VENICE_P187_STEP_STATS:
 *       Forces step-isolated WMI_REQUEST_STATS (0x16001, pdev=1) snapshots at
 *       pre_ani (before PDEV 0/1/2 param 0x25=1) and post_ani (after 0x25 +
 *       ANTMODE, before ELNA/HDD/0x2900b) and implies wifi_p179 |= 0x02
 *       (post_coex). Also enabled automatically whenever wifi_p186 bit 4
 *       (VENICE_P186_POST_COEX_STATS) is set so existing 696 B T2/T3/T4
 *       bootargs stay strictly < 700 B with zero extra tokens.
 *   bit 1 (0x02) VENICE_P187_NO_P2_RETRY:
 *       Explicit A/B opt-out of the single bounded Pass-2 WL_EN + PERST#
 *       recovery retry when WAKE# stays HIGH (0x1fb) at tries==40 on a
 *       retained-rail (p180_rearm_wlen && cbc_rearmed) Pass 2.
 *   bit 2 (0x04) VENICE_P187_SKIP_ANI:
 *       Skips PDEV 0/1/2 param 0x25=1 (ANI_ENABLE) for clean A/B isolation
 *       without modifying wifi_wmi_cfg2.
 *   bit 3 (0x08) VENICE_P187_ELNA_BYPASS0:
 *       Sends WMI_PDEV_SET_ELNA_BYPASS_CMDID (0x1d01b, vdev=0, bypass=0)
 *       without modifying wifi_wmi_cfg2.
 *   bit 4 (0x10) VENICE_P187_PRE_ENABLE:
 *       Enables v137 pre-enable params (MWS_COEX_A4/A5/C1/C2=0,
 *       TX_CHAINMASK_1SS=3, MGMT_MAX_RETRY=15, MGMT_6GHZ_RATE=0) without
 *       modifying wifi_wmi_cfg2.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero logging side effects.
 */
#ifndef VENICE_FIG_P187_H
#define VENICE_FIG_P187_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P187_STEP_STATS          (1u << 0) /* 0x01 */
#define VENICE_P187_NO_P2_RETRY         (1u << 1) /* 0x02 */
#define VENICE_P187_SKIP_ANI            (1u << 2) /* 0x04 */
#define VENICE_P187_ELNA_BYPASS0        (1u << 3) /* 0x08 */
#define VENICE_P187_PRE_ENABLE          (1u << 4) /* 0x10 */
#define VENICE_P187_MASK                0x1fu

#define VENICE_P187_P179_STATS_BIT      0x02u     /* VENICE_P179_POST_COEX_STATS */
#define VENICE_P187_P186_PSTATS_BIT     0x10u     /* VENICE_P186_POST_COEX_STATS */

#define VENICE_P187_STATS_WAIT_US       50000ULL
#define VENICE_P187_WLEN_RETRY_LOW_US   150000u   /* 3 x 50 ms chunks */
#define VENICE_P187_WLEN_RETRY_CHUNK_US 50000u
#define VENICE_P187_WLEN_RETRY_HIGH_US  57000u    /* 3 x 19 ms chunks (~57 ms C_hi_rf+C_rf_rl) */
#define VENICE_P187_WLEN_RETRY_HCHUNK_US 19000u
#define VENICE_P187_PERST_LOW_US        5000u

#define VENICE_P187_LOG_FMT \
	"VENICE-WIFI6-P187: mask=0x%x sstats=%u noretry=%u noani=%u elna=%u pre=%u\n"
#define VENICE_P187_RETRY_FMT \
	"VENICE-WIFI6-P187-RETRY: p=2 ran=1 wk0=%u wk1=%u wsw=%u/%u boot=%u tries=%u up=%u elbi=0x%x lctl=0x%x err=%u\n"
#define VENICE_P187_RXCLR_FMT \
	"VENICE-WIFI6-P187-RXCLR: w=%u/%u p=%u/%u a=%u/%u o=%u/%u c=%u/%u\n" /* wr pre pre_ani post_ani post_coex */

struct venice_p187_rxclr_snap {
	bool     enabled;
	bool     emitted;
	uint32_t rx_clr[5]; /* 0=wmi_ready 1=pre 2=pre_ani 3=post_ani 4=post_coex */
	uint32_t cycle[5];
};

static inline uint32_t
venice_p187_sanitize(uint32_t raw)
{
	return raw & VENICE_P187_MASK;
}

static inline bool
venice_p187_no_p2_retry(uint32_t raw_p187)
{
	return (venice_p187_sanitize(raw_p187) & VENICE_P187_NO_P2_RETRY) != 0u;
}

static inline bool
venice_p187_skip_ani(uint32_t raw_p187)
{
	return (venice_p187_sanitize(raw_p187) & VENICE_P187_SKIP_ANI) != 0u;
}

static inline bool
venice_p187_elna_bypass0(uint32_t raw_p187)
{
	return (venice_p187_sanitize(raw_p187) & VENICE_P187_ELNA_BYPASS0) != 0u;
}

static inline bool
venice_p187_pre_enable(uint32_t raw_p187)
{
	return (venice_p187_sanitize(raw_p187) & VENICE_P187_PRE_ENABLE) != 0u;
}

static inline bool
venice_p187_step_stats_enabled(uint32_t raw_p187, uint32_t raw_p186)
{
	return ((venice_p187_sanitize(raw_p187) & VENICE_P187_STEP_STATS) != 0u) ||
	       ((raw_p186 & VENICE_P187_P186_PSTATS_BIT) != 0u);
}

static inline uint32_t
venice_p187_eff_p179(uint32_t raw_p179, uint32_t raw_p187)
{
	if ((venice_p187_sanitize(raw_p187) & VENICE_P187_STEP_STATS) != 0u) {
		return raw_p179 | VENICE_P187_P179_STATS_BIT;
	}
	return raw_p179;
}

static inline bool
venice_p187_should_retry_wlen_perst(uint32_t raw_p187, bool ordered,
    bool cbc_rearmed, bool p180_rearm_wlen, bool perst_saved,
    bool wlan_wr_ready, bool stock, bool wlan_err, bool qmp_fail,
    bool p171_retried, bool already_retried, bool link_ok,
    bool wake_high, bool stopped)
{
	return !venice_p187_no_p2_retry(raw_p187) &&
	    ordered && cbc_rearmed && p180_rearm_wlen && perst_saved &&
	    wlan_wr_ready && stock && !wlan_err && !qmp_fail &&
	    !p171_retried && !already_retried && !link_ok &&
	    wake_high && !stopped;
}

static inline bool
venice_p187_step_stats_ready(bool enabled, bool gate_ok, bool sent,
    bool scan_sent, uint8_t wmi_ep, uint8_t credits)
{
	return enabled && gate_ok && !sent && !scan_sent &&
	       wmi_ep != 0u && credits > 0u;
}

static inline bool
venice_p187_step_stats_done(bool enabled, bool gate_ok, bool sent,
    bool pending, uint64_t now_us, uint64_t t0_us)
{
	if (!enabled || !gate_ok) {
		return true;
	}
	if (sent && !pending) {
		return true;
	}
	if (t0_us != 0ULL && now_us >= t0_us &&
	    (now_us - t0_us) >= VENICE_P187_STATS_WAIT_US) {
		return true;
	}
	return false;
}

#endif /* VENICE_FIG_P187_H */
