/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v179 stock WMI_COEX_CONFIG defaults, post-COEX stats probe, and
 * BMH FIFO reset failure counter (wifi_p179, default 0).
 *
 * When wifi_p179 is omitted or 0 (or only reserved bits are set), wifi-v179
 * performs zero extra WMI commands, zero extra waits, zero extra MMIO, and
 * emits zero extra log lines — behaviorally identical to wifi-v178.
 *
 * Bitmask (sanitized to 0x07; bits 3..31 reserved):
 *   bit 0 (0x01) VENICE_P179_STOCK_COEX8:
 *       Suppresses legacy zeroed/FDD COEX-EXT (and conflicting v135_coex_cfg /
 *       p176_coex_extra if also set) and sends the exact 8-entry stock
 *       qca_cld3_fig_v2.ko hdd_send_coex_config_params defaults via
 *       WMI_COEX_CONFIG_CMDID (0x29003, TLV 0x20a, 6x uint32_t args), paced
 *       15 ms apart before fwol_params / SCAN_START:
 *         0: 0x0c = { 0x0a0au, 0, 0, 0, 0, 0 }        (gSetMaxTxPowerForBTC)
 *         1: 0x13 = { (uint32_t)-80, 0, 0, 0, 0, 0 }  (gSetWlanLowRssiThreshold)
 *         2: 0x18 = { 0u [TDD], 0, 0, 0, 0, 0 }       (gSetBTCMode)
 *         3: 0x19 = { 25u, 0, 0, 0, 0, 0 }            (gSetAntennaIsolation)
 *         4: 0x1a = { (uint32_t)-65, 0, 0, 0, 0, 0 }  (gSetBtLowRssiThreshold)
 *         5: 0x1b = { -25, -21, -20, -16, -15, -11 }  (gSetBtInterference*)
 *         6: 0x2a = { 1u, 0, 0, 0, 0, 0 }             (gBtScoAllowWlan2GScan)
 *         7: 0x30 = { 0u, 0, 0, 0, 0, 0 }             (ble_scan_coex_policy)
 *
 *   bit 1 (0x02) VENICE_P179_POST_COEX_STATS:
 *       Issues one extra WMI_REQUEST_STATS_CMDID (0x16001, pdev=1) 15 ms after
 *       the COEX block settles and before fwol_params / SCAN_START (gated on
 *       available WMI credit, bounded 50 ms wait), logged with
 *       STATS-TX: at=post_coex / STATS: tag=post_coex / STATS-HEX: at=post_coex
 *       so wmi_ready -> pre -> post_coex -> post is isolated.
 *
 *   bit 2 (0x04) VENICE_P179_COEX_EARLY_CHK:
 *       Diagnostic only (zero WMI changes). Logs
 *       VENICE-WIFI6-COEX179: type=0x%x a0=0x%x rc=%d for each COEX send and
 *       counts occurrences of FWLOG record 0b:090f (WAL_COEX_BMH_RESET: BMH FIFO
 *       reset failed) in the existing FWLOG pass, logging
 *       VENICE-WIFI6-BMH: fail=%u once post-scan.
 *
 * Pure inline helpers only: <stdbool.h> and <stdint.h> only, zero MMIO, zero
 * sleep, zero logging side effects.
 */
#ifndef VENICE_FIG_P179_H
#define VENICE_FIG_P179_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P179_STOCK_COEX8       (1u << 0) /* 0x01 */
#define VENICE_P179_POST_COEX_STATS   (1u << 1) /* 0x02 */
#define VENICE_P179_COEX_EARLY_CHK    (1u << 2) /* 0x04 */
#define VENICE_P179_MASK              0x07u

#define VENICE_P179_COEX8_COUNT       8u
#define VENICE_P179_COEX_PACE_US      15000ULL
#define VENICE_P179_STATS_WAIT_US     50000ULL

/* Stock WMI_COEX_CONFIG (0x29003) config_type values in send order. */
#define VENICE_P179_COEX_TX_POWER     0x0cu /* gSetMaxTxPowerForBTC */
#define VENICE_P179_COEX_WLAN_RSSI    0x13u /* gSetWlanLowRssiThreshold */
#define VENICE_P179_COEX_BTC_MODE     0x18u /* gSetBTCMode (0=TDD, 1=FDD) */
#define VENICE_P179_COEX_ANT_ISO      0x19u /* gSetAntennaIsolation */
#define VENICE_P179_COEX_BT_RSSI      0x1au /* gSetBtLowRssiThreshold */
#define VENICE_P179_COEX_BT_INTERF    0x1bu /* gSetBtInterference* (6 args) */
#define VENICE_P179_COEX_SCO_2G_SCAN  0x2au /* gBtScoAllowWlan2GScan */
#define VENICE_P179_COEX_BLE_SCAN_POL 0x30u /* ble_scan_coex_policy */

/* FWLOG v2 record identifier for WAL_COEX_BMH_RESET: BMH FIFO reset failed. */
#define VENICE_P179_BMH_MOD_ID        0x0bu
#define VENICE_P179_BMH_RESET_MSG_ID  0x090fu

#define VENICE_P179_LOG_MAX_BYTES     148u
#define VENICE_P179_LOG_FMT \
	"VENICE-WIFI6-P179: flags=0x%x coex8=%u post_stats=%u chk=%u\n"
#define VENICE_P179_COEX8_SUM_FMT \
	"VENICE-WIFI6-P179-COEX8: n=%u ok=%u\n"
#define VENICE_P179_COEX_FMT \
	"VENICE-WIFI6-COEX179: type=0x%x a0=0x%x rc=%d\n"
#define VENICE_P179_BMH_FMT \
	"VENICE-WIFI6-BMH: fail=%u\n"

struct venice_p179_coex_entry {
	uint32_t type;
	uint32_t args[6];
};

static const struct venice_p179_coex_entry venice_p179_coex8_table[VENICE_P179_COEX8_COUNT] = {
	{ VENICE_P179_COEX_TX_POWER,     { 0x0a0au, 0u, 0u, 0u, 0u, 0u } },
	{ VENICE_P179_COEX_WLAN_RSSI,    { (uint32_t)(int32_t)-80, 0u, 0u, 0u, 0u, 0u } },
	{ VENICE_P179_COEX_BTC_MODE,     { 0u, 0u, 0u, 0u, 0u, 0u } },
	{ VENICE_P179_COEX_ANT_ISO,      { 25u, 0u, 0u, 0u, 0u, 0u } },
	{ VENICE_P179_COEX_BT_RSSI,      { (uint32_t)(int32_t)-65, 0u, 0u, 0u, 0u, 0u } },
	{ VENICE_P179_COEX_BT_INTERF,    { (uint32_t)(int32_t)-25, (uint32_t)(int32_t)-21,
	                                   (uint32_t)(int32_t)-20, (uint32_t)(int32_t)-16,
	                                   (uint32_t)(int32_t)-15, (uint32_t)(int32_t)-11 } },
	{ VENICE_P179_COEX_SCO_2G_SCAN,  { 1u, 0u, 0u, 0u, 0u, 0u } },
	{ VENICE_P179_COEX_BLE_SCAN_POL, { 0u, 0u, 0u, 0u, 0u, 0u } },
};

static inline uint32_t
venice_p179_sanitize(uint32_t raw)
{
	return raw & VENICE_P179_MASK;
}

static inline bool
venice_p179_coex8_enabled(uint32_t raw)
{
	return (venice_p179_sanitize(raw) & VENICE_P179_STOCK_COEX8) != 0u;
}

static inline bool
venice_p179_post_stats_enabled(uint32_t raw)
{
	return (venice_p179_sanitize(raw) & VENICE_P179_POST_COEX_STATS) != 0u;
}

static inline bool
venice_p179_early_chk_enabled(uint32_t raw)
{
	return (venice_p179_sanitize(raw) & VENICE_P179_COEX_EARLY_CHK) != 0u;
}

static inline uint32_t
venice_p179_coex8_type(uint8_t step)
{
	if (step >= VENICE_P179_COEX8_COUNT) {
		return 0u;
	}
	return venice_p179_coex8_table[step].type;
}

static inline void
venice_p179_coex8_args(uint8_t step, uint32_t args[6])
{
	if (args == 0) {
		return;
	}
	for (uint32_t i = 0u; i < 6u; i++) {
		args[i] = (step < VENICE_P179_COEX8_COUNT)
		    ? venice_p179_coex8_table[step].args[i]
		    : 0u;
	}
}

static inline bool
venice_p179_coex8_ready(uint32_t raw_flags, bool prev_ok, uint8_t step,
    uint64_t now_us, uint64_t last_t0_us, uint8_t wmi_ep, uint8_t credits)
{
	if (!venice_p179_coex8_enabled(raw_flags)) {
		return false;
	}
	if (!prev_ok || step >= VENICE_P179_COEX8_COUNT) {
		return false;
	}
	if (wmi_ep == 0u || credits == 0u) {
		return false;
	}
	if (step > 0u &&
	    (now_us < last_t0_us || (now_us - last_t0_us) < VENICE_P179_COEX_PACE_US)) {
		return false;
	}
	return true;
}

static inline bool
venice_p179_post_coex_stats_ready(uint32_t raw_flags, bool coex_settled,
    bool sent, bool scan_sent, uint8_t wmi_ep, uint8_t credits)
{
	if (!venice_p179_post_stats_enabled(raw_flags)) {
		return false;
	}
	if (!coex_settled || sent || scan_sent) {
		return false;
	}
	if (wmi_ep == 0u || credits == 0u) {
		return false;
	}
	return true;
}

static inline bool
venice_p179_post_coex_stats_done(uint32_t raw_flags, bool coex_settled,
    bool sent, bool pending, uint64_t now_us, uint64_t ref_t0_us)
{
	if (!venice_p179_post_stats_enabled(raw_flags) || !coex_settled) {
		return true;
	}
	if (sent) {
		return !pending ||
		       (now_us >= ref_t0_us && (now_us - ref_t0_us) >= VENICE_P179_STATS_WAIT_US);
	}
	return ref_t0_us != 0ULL && now_us >= ref_t0_us &&
	       (now_us - ref_t0_us) >= VENICE_P179_STATS_WAIT_US;
}

static inline uint16_t
venice_p179_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p179_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static inline uint32_t
venice_p179_count_bmh_fail(const uint8_t *wmi, uint16_t wmi_len,
    uint16_t start_off, uint32_t rec_magic, uint32_t max_iters,
    uint32_t *fail_count)
{
	if (wmi == 0 || wmi_len < 8u || start_off >= wmi_len) {
		return 0u;
	}
	uint16_t tlv_len = venice_p179_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail)
	    ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	uint32_t found = 0u;

	for (uint32_t iter = 0u;
	     iter < max_iters && off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_p179_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint8_t mod_id = wmi[off + 9u];
			uint16_t msg_id = venice_p179_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) {
				break;
			}
			if (mod_id == VENICE_P179_BMH_MOD_ID &&
			    msg_id == VENICE_P179_BMH_RESET_MSG_ID) {
				found++;
				if (fail_count != 0 && *fail_count < UINT32_MAX) {
					(*fail_count)++;
				}
			}
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_p179_r32_le(wmi + off) != rec_magic &&
			    venice_p179_r32_le(wmi + off + pad) == rec_magic) {
				off += pad;
			}
		} else {
			uint32_t adv = (off & 3u) != 0u ? (4u - (off & 3u)) : 4u;
			if (adv > pay_end - off) {
				break;
			}
			off += adv;
		}
	}
	return found;
}

#endif /* VENICE_FIG_P179_H */
