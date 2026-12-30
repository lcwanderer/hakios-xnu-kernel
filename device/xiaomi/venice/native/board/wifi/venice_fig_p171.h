/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v171 Phase 2 PCIe stabilization, L3K post-unvote mode, and
 * vendor NSS-chain INI decode helpers. All runtime flags default to 0 so
 * existing v170/R1203 behavior and stock checks remain byte-for-byte intact
 * when wifi_p171 is omitted or 0. */
#ifndef VENICE_FIG_P171_H
#define VENICE_FIG_P171_H

#include <stdbool.h>
#include <stdint.h>

/* Bit 0 (0x01): Phase 2 match pci-msm-drv.ko:0xb92c..0xbb38 pre-PERST order
 *   (settle wait before DBI+0x008, PARF+0x2c4 before DBI+0x714 |= 0x20). */
#define VENICE_P171_PCIE_PRE_PERST_ORDER  (1u << 0)
/* Bit 1 (0x02): Phase 2 wait 10 ms (instead of 1 ms) after PERST# release
 *   before post-PERST DBI reads and LTSSM_EN. */
#define VENICE_P171_POST_PERST_10MS       (1u << 1)
/* Bit 2 (0x04): Phase 2 add 45 ms to pre-PERST settle wait (~102 ms total
 *   WLAN_EN high-to-PERST# release instead of ~57 ms). */
#define VENICE_P171_WLEN_HIGH_100MS       (1u << 2)
/* Bit 3 (0x08): Keep L3K_E1 (pmr735d_l3, vdd-wlan-ant-share) mode=7 (NPM/normal)
 *   during post-init unvote instead of clearing addr+8=0 (Android _b opmode=normal). */
#define VENICE_P171_L3K_KEEP_NPM          (1u << 3)
/* Bit 4 (0x10): Phase 2 strictly at most 1 bounded PERST# re-pulse (10 ms low)
 *   if the initial 40x LTSSM poll finishes with link down and no stop request. */
#define VENICE_P171_PHASE2_PERST_RETRY    (1u << 4)

#define VENICE_P171_MASK                  0x1fu
#define VENICE_P171_POST_PERST_DEFAULT_US 1000u
#define VENICE_P171_POST_PERST_LONG_US    10000u
#define VENICE_P171_WLEN_EXTRA_US         45000u
#define VENICE_P171_PRE_PERST_MAX_US      65000u
#define VENICE_P171_PERST_RETRY_LOW_US    10000u
#define VENICE_P171_L3K_MODE_NPM          7u

/* Android _b WCNSS_qcom_cfg.ini values (read-only capture, Fig WLAN UP). */
#define VENICE_P171_INI_CHAINS_LEGACY     0x04922924u
#define VENICE_P171_INI_CHAINS_XPAN       0x02492494u

static inline uint32_t
venice_p171_sanitize(uint32_t raw)
{
	return raw & VENICE_P171_MASK;
}

static inline uint32_t
venice_p171_pre_perst_wait_us(uint32_t flags, uint32_t base_us)
{
	uint32_t f = venice_p171_sanitize(flags);
	if ((f & VENICE_P171_WLEN_HIGH_100MS) == 0u) {
		return base_us;
	}
	uint32_t wait_us = base_us + VENICE_P171_WLEN_EXTRA_US;
	return wait_us <= VENICE_P171_PRE_PERST_MAX_US ? wait_us : VENICE_P171_PRE_PERST_MAX_US;
}

static inline uint32_t
venice_p171_post_perst_wait_us(uint32_t flags)
{
	uint32_t f = venice_p171_sanitize(flags);
	return (f & VENICE_P171_POST_PERST_10MS) != 0u ?
	    VENICE_P171_POST_PERST_LONG_US : VENICE_P171_POST_PERST_DEFAULT_US;
}

static inline uint32_t
venice_p171_l3k_post_unvote_mode(uint32_t flags)
{
	uint32_t f = venice_p171_sanitize(flags);
	return (f & VENICE_P171_L3K_KEEP_NPM) != 0u ? VENICE_P171_L3K_MODE_NPM : 0u;
}

static inline bool
venice_p171_should_retry_perst(uint32_t flags, bool ordered, bool perst_saved,
    bool link_ok, bool stopped, bool already_retried)
{
	uint32_t f = venice_p171_sanitize(flags);
	return (f & VENICE_P171_PHASE2_PERST_RETRY) != 0u &&
	    ordered && perst_saved && !link_ok && !stopped && !already_retried;
}

/* Exact qca_cld3_fig_v2.ko:mlme_get_nss_chain_shift (0x165504, .rodata+0x22a050)
 * and mlme_fetch_psoc_nss_chain_params_for_mode (0x165530) 3-bit extraction.
 * Packed INI words (e.g. 0x02492494) MUST be decoded per vdev mode rather than
 * sent raw in WMI_VDEV_SET_NSS_CHAIN_PARAMS (0x5021). */
static inline uint8_t
venice_p171_nss_chain_shift(uint32_t mode)
{
	static const uint8_t tbl[16] = {
		3u, 9u, 6u, 0u, 15u, 0u, 18u, 21u,
		0u, 0u, 24u, 0u, 0u, 0u, 12u, 24u,
	};
	if (mode < 1u || mode > 16u) {
		return 0u;
	}
	return tbl[mode - 1u];
}

static inline uint32_t
venice_p171_decode_chain_for_mode(uint32_t packed_ini, uint32_t mode)
{
	return (packed_ini >> venice_p171_nss_chain_shift(mode)) & 0x7u;
}

#endif
