/* SPDX-License-Identifier: APSL-2.0 */
/* Fig v2 (WCN8841) BDF/CTL/FEM/XLNA/TLMM audit helper & opt-in fix header.
 *
 * Strictly offline audit findings for Xiaomi 18 M261DB (venice, SM8950, CN):
 *   1. QMI BDF selection (board=0xff / hwid752_dt628):
 *      Exact match to stock cnss2.ko (0x310e4..0x325dc): absent TLV 0x11 in
 *      TARGET_CAP (0x24) resolves to file_id=0xff; no qcom,board-id-src or
 *      bdf-names in vendor_boot-0..3-merged.dts wlan_fig; project_is_2 &&
 *      region_is_not_1 selects regdb_xiaomi.bin (type 4, 24278 B) and
 *      bd_venice.elf (type 1, 147164 B), both with xor16==0xffff.
 *      ResetPhyInputCommon (0x5fe2) bid=0x0 reflects pay+0x0010==0 across all
 *      9 Xiaomi OEM bd_*.elf payloads (vs 0x5634127f in generic bdwlan.*),
 *      NOT a missing QMI file_id. Never substitute GL/other-project/generic
 *      BDFs on CN M261DB hardware.
 *   2. P188-CTL (nr=704 rm=0x1f cal=11/11 dco=13 nf=-97 pm=0x4 bid=0x0):
 *      - 0x8234 CTL_ENGINE Rule NOT FOUND fires 704x in r1344 (656x in r1345)
 *        with rm=0x1f -> regDmn bits {0, 1, 2, 3, 4} (not just 0/1/2/4).
 *      - r1243 (stock regdb, CN pair 0x0074 -> 2G=0x46, 5G=0x0d) increased
 *        0x8234 from 704 -> 960; regdb_xiaomi.bin (0x008e -> 0x61, 0x0f) is
 *        a strict superset.
 *      - wifi.c:11616 hardcoded FCC CTL (ctl_2g=0x10, ctl_5g=0x10) when
 *        wifi_p188 bit 2 forces WMI_PDEV_SET_REGDOMAIN_CMDID (0x4001).
 *        Opt-in wifi_bdf bit 1 (0x02) substitutes the verified CN regDmn
 *        pair (0x61/0x0f for regdb_xiaomi.bin, 0x46/0x0d when p175-patched).
 *   3. Read-only FEM/XLNA/TLMM audit (ZERO PMIC voltage rail mutations):
 *      - GPIO 155/156 (sw_ctrl_data_0/1) read cfg=0x204 (func=1, oe=1) in
 *        r1254/r1255/r1344/r1345 vs DTS function="gpio" (func=0); GPIO 156
 *        toggles 1->0 at WMI_INIT+113 ms via hardware alt-func1.
 *      - SYSPM (0x66b6/0x66b9) shifted 0x2040000/0xeb60 (r1320/r1329) ->
 *        0x2000000/0xef60 (r1344/r1345): SOC_CTRL bit 18 cleared, TLMM bit 10 set.
 *      - All 9 mapped SPMI RF rails (S3C/S4C/S7G/L2D/L4G/L3K/L6K/BOB1/BOB2)
 *        match DTS bounds in r1251; S1J PPID remains unmapped (skip honestly).
 *        vrm.wcal=0 in r1344/r1345 is non-blocking (r1108 wcal=1 stayed 100%).
 *
 * Opt-in boot-arg wifi_bdf (default 0, sanitized to 0x03):
 *   bit 0 (0x01) VENICE_BDF_FIX_OBS:
 *       Passive numeric FWLOG v2 observer for 21 additional Data20.msc
 *       (0x100784cb) IDs (CTL_ENGINE, ResetPhy, FEM/XFEM/XLNA, UWB bdf_flag,
 *       SYSPM). Also auto-enabled whenever p188_obs_en is true (0 extra B).
 *   bit 1 (0x02) VENICE_BDF_FIX_REGD_CN_CTL:
 *       When VENICE_P188_REGD_FORCE sends 0x4001, pass CN's verified 2G/5G
 *       regDmn bytes (0x61/0x0f for Xiaomi regdb, 0x46/0x0d if p175-patched)
 *       instead of hardcoded FCC 0x10/0x10.
 *
 * Pure inline helpers only (<stdbool.h> and <stdint.h>): zero MMIO, zero
 * sleep, zero memcpy/memset, zero logging side effects, zero PMIC writes.
 */
#ifndef VENICE_FIG_BDF_FIX_H
#define VENICE_FIG_BDF_FIX_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_BDF_FIX_OBS              (1u << 0) /* 0x01 */
#define VENICE_BDF_FIX_REGD_CN_CTL      (1u << 1) /* 0x02 */
#define VENICE_BDF_FIX_MASK             0x03u

/* Exact Xiaomi M261DB (venice) CN identity & ELF/BDF constants. */
#define VENICE_BDF_PCI_VENDOR           0x17cbu
#define VENICE_BDF_PCI_DEVICE           0x1111u
#define VENICE_BDF_CHIP_ID              2u
#define VENICE_BDF_SOC_ID               0x402b0200u
#define VENICE_BDF_DEFAULT_FILE_ID      0xffu
#define VENICE_BDF_TYPE_ELF             1u
#define VENICE_BDF_TYPE_REGDB           4u
#define VENICE_BDF_ELF_CN_BYTES         147164u
#define VENICE_BDF_ELF_PHOFF_EXPECTED   0x400u
#define VENICE_BDF_PAY_OEM_BYTES        145476u
#define VENICE_BDF_PAY_GEN_SMALL_BYTES  137512u
#define VENICE_BDF_PAY_MAGIC_W0         0x03e80001u
#define VENICE_BDF_PAY_GEN_W3           0x03000000u /* LE bytes 00 00 00 03 */
#define VENICE_BDF_PAY_GEN_W4_MAGIC     0x5634127fu
#define VENICE_BDF_PAY_OEM_W5_MAGIC     0x0000809cu
#define VENICE_BDF_PAY_REV_VENICE_CN    0x010d0000u
#define VENICE_BDF_PAY_REV_VENICE_GL    0x01050000u
#define VENICE_BDF_PAY_CN_BE_TAG        0x0301u /* LE bytes 01 03 at pay+0x5824 */
#define VENICE_BDF_PAY_NON_CN_TAG       0x0004u /* LE bytes 04 00 at pay+0x5824 */

/* Verified CN regulatory DB entries (24278 B regdb). */
#define VENICE_BDF_REGDB_BYTES          24278u
#define VENICE_BDF_REGDB_CN_OFF         0x02d2u
#define VENICE_BDF_REGDB_CC_CN          0x009cu /* 156 */
#define VENICE_BDF_REGDB_PAIR_XM        0x008eu /* 142 @ 0x1daa -> (0x61, 0x0f) */
#define VENICE_BDF_REGDB_PAIR_XM_OFF    0x1daau
#define VENICE_BDF_REGDB_CTL2_XM        0x61u
#define VENICE_BDF_REGDB_CTL5_XM        0x0fu
#define VENICE_BDF_REGDB_PAIR_AOSP      0x0074u /* 116 @ 0x1cee -> (0x46, 0x0d) */
#define VENICE_BDF_REGDB_PAIR_AOSP_OFF  0x1ceeu
#define VENICE_BDF_REGDB_CTL2_AOSP      0x46u
#define VENICE_BDF_REGDB_CTL5_AOSP      0x0du
#define VENICE_BDF_REGDB_DFS_CN         4u
#define VENICE_BDF_REGDB_CTL_FCC_LEGACY 0x10u

/* Additional exact Data20.msc (0x100784cb) msg IDs (verified argc * 4 B). */
#define VENICE_BDF_MSG_RFAT_BDF         0x06dbu /* argc=4 (16 B) */
#define VENICE_BDF_MSG_PHY_EXTLNA       0x074eu /* argc=1 (4 B) */
#define VENICE_BDF_MSG_PHY_EXTPA        0x074fu /* argc=1 (4 B) */
#define VENICE_BDF_MSG_ADT_XLNA2        0x0797u /* argc=2 (8 B) */
#define VENICE_BDF_MSG_ADT_XLNA4        0x0798u /* argc=4 (16 B) */
#define VENICE_BDF_MSG_COEX_LAA_CFG     0x4002u /* argc=1 (4 B) */
#define VENICE_BDF_MSG_COEX_LAA_CUR     0x4004u /* argc=2 (8 B) */
#define VENICE_BDF_MSG_UWB_BAD_BDF      0x411du /* argc=1 (4 B) */
#define VENICE_BDF_MSG_FEM_INIT         0x52e9u /* argc=3 (12 B) */
#define VENICE_BDF_MSG_XFEM_EN          0x52eau /* argc=5 (20 B) */
#define VENICE_BDF_MSG_XFEM_MASK        0x532au /* argc=4 (16 B) */
#define VENICE_BDF_MSG_RESET_PHY0       0x5fe0u /* argc=5 (20 B) */
#define VENICE_BDF_MSG_RESET_PHY1       0x5fe1u /* argc=9 (36 B) */
#define VENICE_BDF_MSG_RESET_PHY2       0x5fe2u /* argc=9 (36 B) */
#define VENICE_BDF_MSG_SYSPM_SOC1       0x66b6u /* argc=1 (4 B) */
#define VENICE_BDF_MSG_SYSPM_DBG_SEL    0x66b7u /* argc=1 (4 B) */
#define VENICE_BDF_MSG_SYSPM_SOC2       0x66b8u /* argc=1 (4 B) */
#define VENICE_BDF_MSG_SYSPM_TLMM       0x66b9u /* argc=1 (4 B) */
#define VENICE_BDF_MSG_POP_SCAN_CTL     0x822eu /* argc=7 (28 B) */
#define VENICE_BDF_MSG_CTL_GROUP        0x8231u /* argc=3 (12 B) */
#define VENICE_BDF_MSG_CTL_QUERY        0x8232u /* argc=7 (28 B) */
#define VENICE_BDF_MSG_CTL_RULES        0x8233u /* argc=3 (12 B) */
#define VENICE_BDF_MSG_CTL_NOTFOUND     0x8234u /* argc=2 (8 B) */
#define VENICE_BDF_MSG_CTL_SUPP         0x823fu /* argc=3 (12 B) */

/* Bounded <= 148 B log format strings. */
#define VENICE_BDF_LOG_MAX_BYTES        148u
#define VENICE_BDF_LOG_FMT \
	"VENICE-WIFI6-BDF: mask=0x%x obs=%u cn_ctl=%u\n"
#define VENICE_BDF_REGD_LOG_FMT \
	"VENICE-WIFI6-REGD-BDF: pair=0x%x ctl2=0x%x ctl5=0x%x dfs=%u\n"
#define VENICE_BDF_CTL_LOG_FMT \
	"VENICE-WIFI6-BDF-CTL: q=%u ok=%u nr=%u rm=0x%x wm=%u r=%x f=%u d=%u\n"
#define VENICE_BDF_FEM_LOG_FMT \
	"VENICE-WIFI6-BDF-FEM: r=%u x=%u/%u m=%x/%x l=%u/%u u=%u/%u\n"
#define VENICE_BDF_EXT_LOG_FMT \
	"VENICE-WIFI6-BDF-EXT: cm=%x/%x ini=%x c=%x/%x s=%x/%x t=%x\n"

enum venice_bdf_kind {
	VENICE_BDF_KIND_INVALID          = 0,
	VENICE_BDF_KIND_XIAOMI_CN_VENICE = 1,
	VENICE_BDF_KIND_XIAOMI_GL_VENICE = 2,
	VENICE_BDF_KIND_XIAOMI_OTHER_OEM = 3,
	VENICE_BDF_KIND_QCOM_GENERIC     = 4,
};

struct venice_bdf_sel_input {
	uint16_t vendor;
	uint16_t device;
	uint32_t chip_id;
	uint32_t soc_id;
	uint32_t board_id_src;
	bool     board_field_valid;
	bool     board_present;
	uint32_t board_id;
	bool     project_is_2;
	bool     region_is_not_1;
	bool     has_name_override;
	bool     fault;
};

struct venice_bdf_hdr_info {
	enum venice_bdf_kind kind;
	bool     elf_ok;
	bool     xor16_ok;
	uint32_t elf_bytes;
	uint32_t pay_offset;
	uint32_t pay_bytes;
	uint32_t w0_ver;
	uint32_t w3_flags;
	uint32_t w4_board_id;
	uint32_t w5_oem_tag;
	uint32_t w6_rev;
	uint16_t band_edge_tag;
	uint16_t xor16_accum;
};

struct venice_bdf_regdb_cn {
	bool     valid;
	uint16_t cc_num;
	uint16_t pair_id;
	uint8_t  ctl_2g;
	uint8_t  ctl_5g;
	uint8_t  dfs_domain;
	bool     is_xiaomi_superset;
};

struct venice_bdf_ctl_rm_info {
	uint32_t raw_mask;
	uint8_t  count;
	bool     has_dmn[5];
	bool     has_high_bits;
};

struct venice_bdf_tlmm_expect {
	uint16_t gpio;
	uint8_t  dts_func;
	uint8_t  dts_pull;
	uint8_t  dts_oe;
	bool     is_t1;
};

struct venice_bdf_tlmm_audit {
	uint16_t gpio;
	uint8_t  live_func;
	uint8_t  live_pull;
	uint8_t  live_oe;
	uint8_t  live_in;
	uint8_t  live_out;
	bool     func_mismatch;
	bool     oe_mismatch;
};

struct venice_bdf_rf_rail_expect {
	uint16_t ppid;
	uint16_t min_mv;
	uint16_t max_mv;
	uint8_t  req_en;
	uint8_t  req_mode; /* 0 = any enabled mode */
};

struct venice_bdf_syspm_delta {
	uint32_t soc1_xor;
	uint32_t tlmm_xor;
	bool     soc1_bit18_cleared;
	bool     tlmm_bit10_set;
};

struct venice_bdf_ext_obs {
	uint32_t ctl_query_cnt;
	uint32_t ctl_rules_found_cnt;
	uint32_t ctl_notfound_cnt;
	uint32_t ctl_regdmn_mask;
	uint32_t ctl_world_mode;
	uint32_t ctl_regions_mask;
	uint32_t ctl_last_freq;
	uint32_t ctl_last_dmn;
	uint32_t ctl_last_grp;
	uint32_t ctl_sup_region;
	uint32_t ctl_sup_max_bw;
	uint32_t ctl_sup_tx_chain;
	uint32_t phy_tx_cm;
	uint32_t phy_rx_cm;
	uint32_t phy_load_ini_mask;
	int32_t  phy_nf;
	uint32_t phy_pwr_mask;
	uint32_t phy_board_id;
	uint32_t fem_init_cnt;
	uint32_t xfem_enable;
	uint32_t xfem_band_code;
	uint32_t xfem_mask_2g;
	uint32_t xfem_mask_5g;
	uint32_t ext_lna;
	uint32_t ext_pa;
	uint32_t rfat_bdf_flag;
	uint32_t xlna_bypass;
	uint32_t xlna_in_use;
	uint32_t uwb_bad_bdf_cnt;
	uint32_t uwb_bad_bdf_last;
	uint32_t coex_laa_cfg;
	uint32_t coex_laa_cur;
	uint32_t syspm_soc1;
	uint32_t syspm_dbg_sel;
	uint32_t syspm_soc2;
	uint32_t syspm_tlmm;
	uint32_t bad_len;
};

/* Verified read-only CNSS control GPIO expectations (vendor_boot-0-merged.dts). */
static const struct venice_bdf_tlmm_expect venice_bdf_cnss_gpio_expect[5] = {
	{ 18u,  1u, 0u, 0u, false }, /* qcom,sw-ctrl-gpio: wcn_sw_ctrl */
	{ 19u,  1u, 0u, 0u, false }, /* qcom,wlan-sw-ctrl-gpio: wcn_sw */
	{ 155u, 0u, 0u, 0u, false }, /* qcom,sw-ctrl-data-0-gpio: DTS func=gpio (live 0x204=f1/oe1!) */
	{ 156u, 0u, 0u, 0u, false }, /* qcom,sw-ctrl-data-1-gpio: DTS func=gpio (live 0x204=f1/oe1!) */
	{ 204u, 0u, 1u, 0u, false }, /* cnss-direct-cx-host-sol-init-gpio: gpio, pd (mission oe=1) */
};

/* Verified read-only Surge T1 GPIO expectations (dtbo-0.dts fragment@423 t1_gpio_ctl). */
static const struct venice_bdf_tlmm_expect venice_bdf_t1_gpio_expect[6] = {
	{ 68u,  0u, 0u, 1u, true },
	{ 83u,  0u, 0u, 1u, true },
	{ 94u,  0u, 0u, 1u, true },
	{ 110u, 0u, 0u, 1u, true },
	{ 118u, 0u, 0u, 1u, true },
	{ 143u, 0u, 0u, 1u, true },
};

/* Verified read-only SPMI RF rail bounds from vendor_boot-0-merged.dts.
 * S1J (pmg1110_s1, bus 1 SID 9) has no PPID in DT regulator-ocp-notifier
 * and is intentionally omitted (never guessed). ZERO writes performed. */
static const struct venice_bdf_rf_rail_expect venice_bdf_rf_rail_expect[9] = {
	{ 0x2a1u, 865u,  2100u, 0x80u, 7u }, /* S3C: vdd-wlan-cx (upval/init) */
	{ 0x2a4u, 1824u, 2040u, 0x80u, 7u }, /* S4C: vdd-wlan-rfa1 (1824..1876 mV) */
	{ 0x6adu, 1248u, 1372u, 0x80u, 7u }, /* S7G: vdd-wlan-rfa2 (1248..1328 mV) */
	{ 0x3c2u, 1800u, 2000u, 0x80u, 7u }, /* L2D: vdd-wlan-aon */
	{ 0x6c4u, 1200u, 1980u, 0x80u, 7u }, /* L4G: vdd-wlan-io12 */
	{ 0xac3u, 1200u, 2000u, 0x80u, 7u }, /* L3K: vdd-wlan-ant-share (init 1200, live 1256 mV) */
	{ 0xac6u, 1800u, 2000u, 0x80u, 7u }, /* L6K: bt_fig shared ant LDO */
	{ 0x1e4u, 3000u, 3600u, 0x80u, 0u }, /* BOB1: live 3400 mV, mode=2 */
	{ 0x1e6u, 2600u, 3000u, 0x80u, 0u }, /* BOB2: live 2720 mV, mode=6 */
};

static inline uint32_t
venice_bdf_sanitize(uint32_t raw)
{
	return raw & VENICE_BDF_FIX_MASK;
}

static inline bool
venice_bdf_obs_enabled(uint32_t raw_bdf, bool p188_obs_en)
{
	return ((venice_bdf_sanitize(raw_bdf) & VENICE_BDF_FIX_OBS) != 0u) || p188_obs_en;
}

static inline bool
venice_bdf_regd_cn_ctl_enabled(uint32_t raw_bdf)
{
	return (venice_bdf_sanitize(raw_bdf) & VENICE_BDF_FIX_REGD_CN_CTL) != 0u;
}

static inline uint16_t
venice_bdf_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_bdf_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Exact stock cnss2.ko (0x310e4..0x325dc) selection predicate for M261DB CN. */
static inline bool
venice_bdf_select_venice_cn(const struct venice_bdf_sel_input *in,
    uint32_t *out_file_id, uint32_t *out_regdb_type, uint32_t *out_bdf_type)
{
	if (!in || !out_file_id || !out_regdb_type || !out_bdf_type) {
		return false;
	}
	if (in->fault || in->vendor != VENICE_BDF_PCI_VENDOR ||
	    in->device != VENICE_BDF_PCI_DEVICE || in->chip_id != VENICE_BDF_CHIP_ID ||
	    in->soc_id != VENICE_BDF_SOC_ID || in->board_id_src != 0u ||
	    in->has_name_override || !in->project_is_2 || !in->region_is_not_1 ||
	    !in->board_field_valid) {
		return false;
	}
	if (in->board_present) {
		if (in->board_id != VENICE_BDF_DEFAULT_FILE_ID) {
			return false;
		}
	} else {
		if (in->board_id != 0u) {
			return false;
		}
	}
	*out_file_id = VENICE_BDF_DEFAULT_FILE_ID;
	*out_regdb_type = VENICE_BDF_TYPE_REGDB;
	*out_bdf_type = VENICE_BDF_TYPE_ELF;
	return true;
}

/* Parse ELF32 BDF wrapper, verify 16-bit XOR checksum == 0xffff, classify variant. */
static inline bool
venice_bdf_inspect_blob(const uint8_t *buf, uint32_t len, struct venice_bdf_hdr_info *out)
{
	if (!out) {
		return false;
	}
	out->kind = VENICE_BDF_KIND_INVALID;
	out->elf_ok = false;
	out->xor16_ok = false;
	out->elf_bytes = len;
	out->pay_offset = 0u;
	out->pay_bytes = 0u;
	out->w0_ver = 0u;
	out->w3_flags = 0u;
	out->w4_board_id = 0u;
	out->w5_oem_tag = 0u;
	out->w6_rev = 0u;
	out->band_edge_tag = 0u;
	out->xor16_accum = 0u;
	if (!buf || len < 52u) {
		return false;
	}
	/* ELF32 LE ARM (e_machine=40) with single PT_LOAD segment at p_offset=0x400. */
	if (buf[0] != 0x7fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F' ||
	    buf[4] != 1u || buf[5] != 1u) {
		return false;
	}
	uint16_t e_machine = venice_bdf_r16_le(buf + 18u);
	uint32_t e_phoff = venice_bdf_r32_le(buf + 28u);
	uint16_t e_phentsize = venice_bdf_r16_le(buf + 42u);
	uint16_t e_phnum = venice_bdf_r16_le(buf + 44u);
	if (e_machine != 40u || e_phnum < 1u || e_phentsize < 32u ||
	    e_phoff > len || (uint32_t)e_phentsize > len - e_phoff) {
		return false;
	}
	uint32_t p_off = venice_bdf_r32_le(buf + e_phoff + 4u);
	uint32_t p_fsz = venice_bdf_r32_le(buf + e_phoff + 16u);
	if (p_off != VENICE_BDF_ELF_PHOFF_EXPECTED || p_fsz < 0x5828u ||
	    (p_fsz & 1u) != 0u || p_off > len || p_fsz > len - p_off) {
		return false;
	}
	const uint8_t *pay = buf + p_off;
	uint16_t xsum = 0u;
	for (uint32_t i = 0u; i < p_fsz; i += 2u) {
		xsum = (uint16_t)(xsum ^ venice_bdf_r16_le(pay + i));
	}
	out->elf_ok = true;
	out->xor16_accum = xsum;
	out->xor16_ok = (xsum == 0xffffu);
	out->pay_offset = p_off;
	out->pay_bytes = p_fsz;
	out->w0_ver = venice_bdf_r32_le(pay + 0x00u);
	out->w3_flags = venice_bdf_r32_le(pay + 0x0cu);
	out->w4_board_id = venice_bdf_r32_le(pay + 0x10u);
	out->w5_oem_tag = venice_bdf_r32_le(pay + 0x14u);
	out->w6_rev = venice_bdf_r32_le(pay + 0x18u);
	out->band_edge_tag = venice_bdf_r16_le(pay + 0x5824u);
	if (!out->xor16_ok || out->w0_ver != VENICE_BDF_PAY_MAGIC_W0) {
		return false;
	}
	if (out->w3_flags == VENICE_BDF_PAY_GEN_W3 &&
	    out->w4_board_id == VENICE_BDF_PAY_GEN_W4_MAGIC &&
	    out->w5_oem_tag == 0u) {
		out->kind = VENICE_BDF_KIND_QCOM_GENERIC;
	} else if (out->w3_flags == 0u && out->w4_board_id == 0u &&
	    out->w5_oem_tag == VENICE_BDF_PAY_OEM_W5_MAGIC &&
	    p_fsz == VENICE_BDF_PAY_OEM_BYTES) {
		if (len == VENICE_BDF_ELF_CN_BYTES &&
		    out->w6_rev == VENICE_BDF_PAY_REV_VENICE_CN &&
		    out->band_edge_tag == VENICE_BDF_PAY_CN_BE_TAG) {
			out->kind = VENICE_BDF_KIND_XIAOMI_CN_VENICE;
		} else if (len == VENICE_BDF_ELF_CN_BYTES &&
		    out->w6_rev == VENICE_BDF_PAY_REV_VENICE_GL &&
		    out->band_edge_tag == VENICE_BDF_PAY_NON_CN_TAG) {
			out->kind = VENICE_BDF_KIND_XIAOMI_GL_VENICE;
		} else {
			out->kind = VENICE_BDF_KIND_XIAOMI_OTHER_OEM;
		}
	}
	return out->kind != VENICE_BDF_KIND_INVALID;
}

/* Fail-closed guard: only verified Xiaomi CN venice BDF is permitted on M261DB CN. */
static inline bool
venice_bdf_allow_for_venice_cn(const struct venice_bdf_hdr_info *info)
{
	return info && info->elf_ok && info->xor16_ok &&
	    info->kind == VENICE_BDF_KIND_XIAOMI_CN_VENICE;
}

/* Parse CN record @ 0x02d2 and resolve its (2G, 5G) regDmn pair in a 24278 B regdb. */
static inline bool
venice_bdf_parse_regdb_cn(const uint8_t *regdb, uint32_t len, struct venice_bdf_regdb_cn *out)
{
	if (!out) {
		return false;
	}
	out->valid = false;
	out->cc_num = 0u;
	out->pair_id = 0u;
	out->ctl_2g = 0u;
	out->ctl_5g = 0u;
	out->dfs_domain = VENICE_BDF_REGDB_DFS_CN;
	out->is_xiaomi_superset = false;
	if (!regdb || len != VENICE_BDF_REGDB_BYTES) {
		return false;
	}
	const uint8_t *cn = regdb + VENICE_BDF_REGDB_CN_OFF;
	uint16_t cc = venice_bdf_r16_le(cn);
	uint16_t pair = venice_bdf_r16_le(cn + 2u);
	if (cc != VENICE_BDF_REGDB_CC_CN || cn[5] != 'C' || cn[6] != 'N' || cn[7] != 0u) {
		return false;
	}
	uint32_t pair_off = 0u;
	if (pair == VENICE_BDF_REGDB_PAIR_XM) {
		pair_off = VENICE_BDF_REGDB_PAIR_XM_OFF;
	} else if (pair == VENICE_BDF_REGDB_PAIR_AOSP) {
		pair_off = VENICE_BDF_REGDB_PAIR_AOSP_OFF;
	} else {
		/* Linear scan fallback over verified regDmnPair table [0x1b00, 0x1dea). */
		for (uint32_t off = 0x1b02u; off + 4u <= 0x1deau; off += 4u) {
			if (venice_bdf_r16_le(regdb + off) == pair) {
				pair_off = off;
				break;
			}
		}
		if (pair_off == 0u) {
			return false;
		}
	}
	if (venice_bdf_r16_le(regdb + pair_off) != pair) {
		return false;
	}
	out->valid = true;
	out->cc_num = cc;
	out->pair_id = pair;
	out->ctl_2g = regdb[pair_off + 2u];
	out->ctl_5g = regdb[pair_off + 3u];
	out->dfs_domain = VENICE_BDF_REGDB_DFS_CN;
	out->is_xiaomi_superset = (pair == VENICE_BDF_REGDB_PAIR_XM);
	return true;
}

/* Resolve ctl_2g/ctl_5g for WMI_PDEV_SET_REGDOMAIN_CMDID (0x4001).
 * When wifi_bdf bit 1 is 0, preserves legacy v188 behavior (0x10/0x10). */
static inline void
venice_bdf_regd_0x4001_ctl(uint32_t raw_bdf, bool p175_regdb_patched,
    uint32_t *out_pair, uint32_t *out_ctl_2g, uint32_t *out_ctl_5g, uint32_t *out_dfs)
{
	if (venice_bdf_regd_cn_ctl_enabled(raw_bdf)) {
		if (p175_regdb_patched) {
			if (out_pair)   *out_pair   = VENICE_BDF_REGDB_PAIR_AOSP;
			if (out_ctl_2g) *out_ctl_2g = VENICE_BDF_REGDB_CTL2_AOSP;
			if (out_ctl_5g) *out_ctl_5g = VENICE_BDF_REGDB_CTL5_AOSP;
		} else {
			if (out_pair)   *out_pair   = VENICE_BDF_REGDB_PAIR_XM;
			if (out_ctl_2g) *out_ctl_2g = VENICE_BDF_REGDB_CTL2_XM;
			if (out_ctl_5g) *out_ctl_5g = VENICE_BDF_REGDB_CTL5_XM;
		}
	} else {
		if (out_pair)   *out_pair   = 0u;
		if (out_ctl_2g) *out_ctl_2g = VENICE_BDF_REGDB_CTL_FCC_LEGACY;
		if (out_ctl_5g) *out_ctl_5g = VENICE_BDF_REGDB_CTL_FCC_LEGACY;
	}
	if (out_dfs) *out_dfs = VENICE_BDF_REGDB_DFS_CN;
}

static inline void
venice_bdf_decode_ctl_rm(uint32_t rm, struct venice_bdf_ctl_rm_info *out)
{
	if (!out) {
		return;
	}
	out->raw_mask = rm;
	out->count = 0u;
	for (uint32_t i = 0u; i < 5u; i++) {
		out->has_dmn[i] = ((rm & (1u << i)) != 0u);
		if (out->has_dmn[i]) out->count++;
	}
	out->has_high_bits = ((rm & ~0x1fu) != 0u);
}

static inline void
venice_bdf_audit_tlmm_pin(const struct venice_bdf_tlmm_expect *exp,
    uint32_t cfg, uint32_t io, struct venice_bdf_tlmm_audit *out)
{
	if (!exp || !out) {
		return;
	}
	out->gpio = exp->gpio;
	out->live_pull = (uint8_t)(cfg & 0x3u);
	out->live_func = (uint8_t)((cfg >> 2) & 0xfu);
	out->live_oe = (uint8_t)((cfg >> 9) & 0x1u);
	out->live_in = (uint8_t)(io & 0x1u);
	out->live_out = (uint8_t)((io >> 1) & 0x1u);
	out->func_mismatch = (out->live_func != exp->dts_func);
	out->oe_mismatch = (out->live_oe != exp->dts_oe);
}

static inline bool
venice_bdf_audit_rf_rail(const struct venice_bdf_rf_rail_expect *exp,
    uint8_t en_ctl, uint8_t mode_ctl, uint16_t mv)
{
	if (!exp) {
		return false;
	}
	if ((en_ctl & exp->req_en) != exp->req_en) {
		return false;
	}
	if (exp->req_mode != 0u && mode_ctl != exp->req_mode) {
		return false;
	}
	return mv >= exp->min_mv && mv <= exp->max_mv;
}

static inline void
venice_bdf_decode_syspm_delta(uint32_t old_soc1, uint32_t new_soc1,
    uint32_t old_tlmm, uint32_t new_tlmm, struct venice_bdf_syspm_delta *out)
{
	if (!out) {
		return;
	}
	out->soc1_xor = old_soc1 ^ new_soc1;
	out->tlmm_xor = old_tlmm ^ new_tlmm;
	out->soc1_bit18_cleared = ((old_soc1 & (1u << 18)) != 0u) && ((new_soc1 & (1u << 18)) == 0u);
	out->tlmm_bit10_set = ((old_tlmm & (1u << 10)) == 0u) && ((new_tlmm & (1u << 10)) != 0u);
}

static inline void
venice_bdf_ext_obs_record(struct venice_bdf_ext_obs *o, uint16_t id,
    const uint8_t *args, uint8_t len)
{
	if (!o) {
		return;
	}
#define BDF_LEN(n) do { if (len != (uint8_t)((n) * 4u) || ((n) > 0u && !args)) { o->bad_len++; return; } } while (0)
#define BDF_ARG(i) venice_bdf_r32_le(args + (uint32_t)(i) * 4u)
	switch (id) {
	case VENICE_BDF_MSG_RFAT_BDF:
		BDF_LEN(4);
		o->xlna_bypass = BDF_ARG(1);
		o->rfat_bdf_flag = BDF_ARG(3);
		break;
	case VENICE_BDF_MSG_PHY_EXTLNA:
		BDF_LEN(1);
		o->ext_lna = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_PHY_EXTPA:
		BDF_LEN(1);
		o->ext_pa = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_ADT_XLNA2:
		BDF_LEN(2);
		o->xlna_bypass = BDF_ARG(1);
		break;
	case VENICE_BDF_MSG_ADT_XLNA4:
		BDF_LEN(4);
		o->xlna_in_use = BDF_ARG(2);
		o->xlna_bypass = BDF_ARG(3);
		break;
	case VENICE_BDF_MSG_COEX_LAA_CFG:
		BDF_LEN(1);
		o->coex_laa_cfg = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_COEX_LAA_CUR:
		BDF_LEN(2);
		o->coex_laa_cfg = BDF_ARG(0);
		o->coex_laa_cur = BDF_ARG(1);
		break;
	case VENICE_BDF_MSG_UWB_BAD_BDF:
		BDF_LEN(1);
		o->uwb_bad_bdf_cnt++;
		o->uwb_bad_bdf_last = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_FEM_INIT:
		BDF_LEN(3);
		o->fem_init_cnt++;
		break;
	case VENICE_BDF_MSG_XFEM_EN:
		BDF_LEN(5);
		o->xfem_enable = BDF_ARG(0);
		o->xfem_band_code = BDF_ARG(1);
		break;
	case VENICE_BDF_MSG_XFEM_MASK:
		BDF_LEN(4);
		o->xfem_mask_2g = BDF_ARG(0);
		o->xfem_mask_5g = BDF_ARG(1);
		o->xfem_enable = BDF_ARG(2);
		o->xfem_band_code = BDF_ARG(3);
		break;
	case VENICE_BDF_MSG_RESET_PHY0:
		BDF_LEN(5);
		break;
	case VENICE_BDF_MSG_RESET_PHY1:
		BDF_LEN(9);
		o->phy_tx_cm = BDF_ARG(6);
		o->phy_rx_cm = BDF_ARG(7);
		o->phy_load_ini_mask = BDF_ARG(8);
		break;
	case VENICE_BDF_MSG_RESET_PHY2:
		BDF_LEN(9);
		o->phy_nf = (int32_t)BDF_ARG(2);
		o->phy_pwr_mask = BDF_ARG(3);
		o->phy_board_id = BDF_ARG(5);
		break;
	case VENICE_BDF_MSG_SYSPM_SOC1:
		BDF_LEN(1);
		o->syspm_soc1 = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_SYSPM_DBG_SEL:
		BDF_LEN(1);
		o->syspm_dbg_sel = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_SYSPM_SOC2:
		BDF_LEN(1);
		o->syspm_soc2 = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_SYSPM_TLMM:
		BDF_LEN(1);
		o->syspm_tlmm = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_POP_SCAN_CTL:
		BDF_LEN(7);
		o->ctl_world_mode = BDF_ARG(0);
		o->ctl_regions_mask = BDF_ARG(5);
		break;
	case VENICE_BDF_MSG_CTL_GROUP:
		BDF_LEN(3);
		o->ctl_last_grp = BDF_ARG(0);
		break;
	case VENICE_BDF_MSG_CTL_QUERY:
		BDF_LEN(7);
		o->ctl_query_cnt++;
		o->ctl_last_freq = BDF_ARG(0);
		o->ctl_last_dmn = BDF_ARG(2);
		break;
	case VENICE_BDF_MSG_CTL_RULES:
		BDF_LEN(3);
		o->ctl_rules_found_cnt++;
		break;
	case VENICE_BDF_MSG_CTL_NOTFOUND:
		BDF_LEN(2);
		o->ctl_notfound_cnt++;
		{
			uint32_t dmn = BDF_ARG(1);
			if (dmn < 32u) o->ctl_regdmn_mask |= (1u << dmn);
		}
		break;
	case VENICE_BDF_MSG_CTL_SUPP:
		BDF_LEN(3);
		o->ctl_sup_region = BDF_ARG(0);
		o->ctl_sup_max_bw = BDF_ARG(1);
		o->ctl_sup_tx_chain = BDF_ARG(2);
		break;
	default:
		break;
	}
#undef BDF_ARG
#undef BDF_LEN
}

static inline uint32_t
venice_bdf_ext_obs_parse_frame(struct venice_bdf_ext_obs *o, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t rec_magic, uint32_t max_iters)
{
	if (!o || !wmi || wmi_len < 8u || start_off >= wmi_len) {
		return 0u;
	}
	uint16_t tlv_len = venice_bdf_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail)
	    ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_bdf_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_bdf_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) {
				break;
			}
			venice_bdf_ext_obs_record(o, msg_id, wmi + off + 12u, plen);
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_bdf_r32_le(wmi + off) != rec_magic &&
			    venice_bdf_r32_le(wmi + off + pad) == rec_magic) {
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
	return seen;
}

#endif /* VENICE_FIG_BDF_FIX_H */
