/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) station Coex 0x2900b unlock, early Surge T1 RF front-end
 * GPIO routing, and stock qca_cld3_fig_v2.ko:hdd_set_fw_params (0x219dc0) +
 * wlan_mlme_configure_chain_mask (0x17522c) station startup parameters.
 *
 * Compact boot-arg wifi_p186 (default 0, sanitized to 0x7f, <= 12 B token so
 * wifi_p186=NN can drop-in replace wifi_p180=2 inside the 700 B boot-arg cap):
 *   bit 0 (0x01) VENICE_P186_KEEP_BT:
 *       Implies wifi_p180 |= VENICE_P180_KEEP_BT (0x02): retains BT rails
 *       across CBC Pass 1 -> Pass 2 with p182 ordering, p183 DIAG capture,
 *       and p184 MCIT chronology.
 *   bits [2:1] (0x06) VENICE_P186_T1_MASK (shift 1):
 *       Applies Xiaomi Surge T1 RF front-end switch GPIOs (68, 83, 94, 110,
 *       118, 143) EARLY before WMI_INIT (wal_coex_init + boot RF calibration)
 *       with 200 us settle, restored automatically at teardown:
 *         0: disabled (defers to wifi_p178 if set)
 *         1: Profile A ("000011", GPIO 118=1, 143=1) [stock Android _b live]
 *         2: Profile B ("010111", GPIO 83=1, 110=1, 118=1, 143=1) [modem.xml]
 *         3: Profile C ("010100", GPIO 83=1, 110=1) [modem.xml WIFI2G]
 *   bit 3 (0x08) VENICE_P186_HDD_FW_PARAMS:
 *       Sends the verified stock qca_cld3_fig_v2.ko:hdd_set_fw_params
 *       (0x219e84..0x21a110) + wlan_mlme_configure_chain_mask (0x175450..4d0)
 *       WMI_PDEV_SET_PARAM (0x4003) station table immediately before
 *       WMI_COEX_MULTI_CONFIG_CMDID (0x2900b):
 *         0: pdev=1 param=0x98 (ANTENNA_DIVERSITY)   val=1    (0x219e84)
 *         1: pdev=1 param=0x9d (DTIM_SEL_DIVERSITY)  val=5    (0x219ea0/0x17a624)
 *         2: pdev=1 param=0xa0 (ENABLE_SEC_RATE)     val=0x17 (0x219f10/0x6159fc)
 *         3: pdev=1 param=0x48 (TX_CHAIN_MASK_2G)    val=3    (0x175460)
 *         4: pdev=1 param=0x49 (RX_CHAIN_MASK_2G)    val=3    (0x175480)
 *         5: pdev=2 param=0x4a (TX_CHAIN_MASK_5G)    val=3    (0x1754a0; 1 if 1-MAC)
 *         6: pdev=2 param=0x4b (RX_CHAIN_MASK_5G)    val=3    (0x1754c0; 1 if 1-MAC)
 *         7: pdev=1 param=0x97 (CCK_TX_FIR_OVERRIDE) val=0    (0x3624d0)
 *   bit 4 (0x10) VENICE_P186_POST_COEX_STATS:
 *       Implies wifi_p179 |= VENICE_P179_POST_COEX_STATS (0x02): sends one
 *       WMI_REQUEST_STATS (0x16001, pdev=1, at=post_coex) 15 ms after 0x2900b
 *       settles and before SCAN_START to isolate pre-scan rx_clear unlock.
 *   bit 5 (0x20) VENICE_P186_ACTIVE_PROBE:
 *       Forces active broadcast probe scan (wifi_scan_active=1,
 *       wifi_scan_bcast=1, SCAN_FLAGS=0x3e, n_probes=2, dwell_active=40 ms).
 *   bit 6 (0x40) VENICE_P186_LEGACY_COEX:
 *       Opt-out of WMI_COEX_MULTI_CONFIG_CMDID (0x2900b); falls back to the
 *       legacy 0x29003 COEX-EXT sequence for controlled A/B comparison.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero logging side effects.
 */
#ifndef VENICE_FIG_P186_H
#define VENICE_FIG_P186_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P186_KEEP_BT             (1u << 0) /* 0x01 */
#define VENICE_P186_T1_SHIFT            1u
#define VENICE_P186_T1_MASK             0x06u     /* bits [2:1]: 1=000011, 2=010111, 3=010100 */
#define VENICE_P186_HDD_FW_PARAMS       (1u << 3) /* 0x08 */
#define VENICE_P186_POST_COEX_STATS     (1u << 4) /* 0x10 */
#define VENICE_P186_ACTIVE_PROBE        (1u << 5) /* 0x20 */
#define VENICE_P186_LEGACY_COEX         (1u << 6) /* 0x40 */
#define VENICE_P186_MASK                0x7fu

#define VENICE_P186_P180_KEEP_BIT       0x02u     /* VENICE_P180_KEEP_BT */
#define VENICE_P186_P179_STATS_BIT      0x02u     /* VENICE_P179_POST_COEX_STATS */

#define VENICE_P186_T1_SETTLE_US        200u
#define VENICE_P186_HDD_PARAM_COUNT     8u
#define VENICE_P186_HDD_PACE_US         10000ULL

#define VENICE_P186_LOG_FMT \
	"VENICE-WIFI6-P186: mask=0x%x keep=%u t1=%u(%s) hdd=%u pstats=%u act=%u leg=%u\n"
#define VENICE_P186_SVC_FMT \
	"VENICE-WIFI6-P186-SVC: s185=%u wire=397 multi=%u\n"
#define VENICE_P186_HDD_FMT \
	"VENICE-WIFI6-P186-HDD: n=%u ok=%u cred=%u\n"
#define VENICE_P186_T1_EARLY_FMT \
	"VENICE-WIFI6-P186-T1: at=pre_wmi_init prof=%u bits=%s settle_us=%u\n"

struct venice_p186_hdd_entry {
	uint8_t  band_5g;
	uint16_t param_id;
	uint32_t param_val;
};

static const struct venice_p186_hdd_entry venice_p186_hdd_table[VENICE_P186_HDD_PARAM_COUNT] = {
	{ 0u, 0x98u, 1u },    /* WMI_PDEV_PARAM_ANTENNA_DIVERSITY (hdd_set_fw_params @ 0x219e84) */
	{ 0u, 0x9du, 5u },    /* WMI_PDEV_PARAM_DTIM_SEL_DIVERSITY (hdd_set_fw_params @ 0x219ea0) */
	{ 0u, 0xa0u, 0x17u }, /* WMI_PDEV_PARAM_ENABLE_SEC_RATE (hdd_set_fw_params @ 0x219f10) */
	{ 0u, 0x48u, 3u },    /* WMI_PDEV_PARAM_TX_CHAIN_MASK_2G (wlan_mlme_configure_chain_mask @ 0x175460) */
	{ 0u, 0x49u, 3u },    /* WMI_PDEV_PARAM_RX_CHAIN_MASK_2G (wlan_mlme_configure_chain_mask @ 0x175480) */
	{ 1u, 0x4au, 3u },    /* WMI_PDEV_PARAM_TX_CHAIN_MASK_5G (wlan_mlme_configure_chain_mask @ 0x1754a0) */
	{ 1u, 0x4bu, 3u },    /* WMI_PDEV_PARAM_RX_CHAIN_MASK_5G (wlan_mlme_configure_chain_mask @ 0x1754c0) */
	{ 0u, 0x97u, 0u },    /* WMI_PDEV_PARAM_CCK_TX_FIR_OVERRIDE (sme_set_cck_tx_fir_override @ 0x3624d0) */
};

static inline uint32_t
venice_p186_sanitize(uint32_t raw)
{
	return raw & VENICE_P186_MASK;
}

static inline bool
venice_p186_keep_bt(uint32_t raw)
{
	return (venice_p186_sanitize(raw) & VENICE_P186_KEEP_BT) != 0u;
}

static inline uint32_t
venice_p186_t1_profile(uint32_t raw)
{
	return (venice_p186_sanitize(raw) & VENICE_P186_T1_MASK) >> VENICE_P186_T1_SHIFT;
}

static inline bool
venice_p186_hdd_params_enabled(uint32_t raw)
{
	return (venice_p186_sanitize(raw) & VENICE_P186_HDD_FW_PARAMS) != 0u;
}

static inline bool
venice_p186_post_coex_stats(uint32_t raw)
{
	return (venice_p186_sanitize(raw) & VENICE_P186_POST_COEX_STATS) != 0u;
}

static inline bool
venice_p186_active_probe(uint32_t raw)
{
	return (venice_p186_sanitize(raw) & VENICE_P186_ACTIVE_PROBE) != 0u;
}

static inline bool
venice_p186_legacy_coex(uint32_t raw)
{
	return (venice_p186_sanitize(raw) & VENICE_P186_LEGACY_COEX) != 0u;
}

static inline uint32_t
venice_p186_eff_p180(uint32_t raw_p180, uint32_t raw_p186)
{
	if (venice_p186_keep_bt(raw_p186)) {
		return raw_p180 | VENICE_P186_P180_KEEP_BIT;
	}
	return raw_p180;
}

static inline uint32_t
venice_p186_eff_p179(uint32_t raw_p179, uint32_t raw_p186)
{
	if (venice_p186_post_coex_stats(raw_p186)) {
		return raw_p179 | VENICE_P186_P179_STATS_BIT;
	}
	return raw_p179;
}

static inline uint32_t
venice_p186_eff_scan_active(uint32_t raw_scan_active, uint32_t raw_p186)
{
	if (venice_p186_active_probe(raw_p186)) {
		return 1u;
	}
	return raw_scan_active;
}

static inline uint32_t
venice_p186_eff_scan_bcast(uint32_t raw_scan_bcast, uint32_t raw_p186)
{
	if (venice_p186_active_probe(raw_p186)) {
		return 1u;
	}
	return raw_scan_bcast;
}

static inline bool
venice_p186_coex_multi_allowed(uint32_t cbc_on, uint32_t cbc_pass,
    uint32_t raw_p179, uint32_t raw_coex_cfg, uint32_t raw_p186)
{
	if (cbc_on != 0u && cbc_pass != 2u) {
		return false;
	}
	if ((raw_p179 & 0x01u) != 0u || raw_coex_cfg != 0u ||
	    venice_p186_legacy_coex(raw_p186)) {
		return false;
	}
	return true;
}

static inline bool
venice_p186_hdd_param_ready(uint32_t raw_p186, bool prev_ok, uint8_t step,
    uint64_t now_us, uint64_t last_t0_us, uint8_t wmi_ep, uint8_t credits)
{
	if (!venice_p186_hdd_params_enabled(raw_p186)) {
		return false;
	}
	if (!prev_ok || step >= VENICE_P186_HDD_PARAM_COUNT) {
		return false;
	}
	if (wmi_ep == 0u || credits == 0u) {
		return false;
	}
	if (step > 0u &&
	    (now_us < last_t0_us || (now_us - last_t0_us) < VENICE_P186_HDD_PACE_US)) {
		return false;
	}
	return true;
}

static inline bool
venice_p186_hdd_param_get(uint8_t step, bool dual_pdev_mask, uint32_t target_pdev_id,
    uint32_t *out_pdev, uint32_t *out_param, uint32_t *out_val)
{
	if (step >= VENICE_P186_HDD_PARAM_COUNT || !out_pdev || !out_param || !out_val) {
		return false;
	}
	const struct venice_p186_hdd_entry *e = &venice_p186_hdd_table[step];
	uint32_t p1 = (target_pdev_id != 0u) ? target_pdev_id : 1u;
	*out_pdev = (e->band_5g != 0u && dual_pdev_mask) ? 2u : p1;
	*out_param = (uint32_t)e->param_id;
	*out_val = e->param_val;
	return true;
}

#endif /* VENICE_FIG_P186_H */
