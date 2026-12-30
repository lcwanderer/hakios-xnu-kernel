/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v176 diagnostics and extra stock COEX config (wifi_p176, default 0).
 * All runtime flags default to 0 so v175 behavior stays completely untouched
 * when wifi_p176 is omitted or 0.
 *
 * Bitmask (sanitized to 0x03; bit 2 reserved):
 *   bit 0 (0x01) VENICE_P176_RF_SNAP:    read-only live RF-front-end snapshot
 *                                        right before SCAN_START in Phase 2
 *                                        (zero writes!):
 *                                          - Surge T1 TLMM GPIOs 68, 83, 94,
 *                                            110, 118, 143 (CFG +0x0, IN_OUT +0x4)
 *                                          - Dual-bus SM8950 SPMI v8.5 observer
 *                                            readback of 9 verified RF rails:
 *                                            S3C, S4C, S7G, L2D, L4G, L3K, L6K,
 *                                            BOB1, BOB2 (TYPE, SUBTYPE, STATUS1,
 *                                            VSET_LB, VSET_UB, MODE_CTL, EN_CTL).
 *                                            S1J (pmg1110_s1, spmi1 SID 9) is
 *                                            omitted because its peripheral PID
 *                                            is not listed in on-disk DT/AOP
 *                                            tables (do not guess).
 *   bit 1 (0x02) VENICE_P176_COEX_EXTRA: send extra stock WMI_COEX_CONFIG
 *                                        (0x29003) entries from
 *                                        qca_cld3_fig_v2.ko:hdd_send_coex_config_params:
 *                                          - 0x2a (42, gBtScoAllowWlan2GScan): a0=1
 *                                          - 0x30 (48, ble_scan_coex_policy):  a0=0
 *                                        paced 15 ms apart after COEX-EXT.
 *   bit 2 (0x04) RESERVED:               type 0x2f (47) is absent from
 *                                        qca_cld3_fig_v2.ko and Data20.msc.
 *
 * Pure inline helpers only: zero MMIO, zero sleep, zero logging side effects.
 */
#ifndef VENICE_FIG_P176_H
#define VENICE_FIG_P176_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P176_RF_SNAP          (1u << 0)
#define VENICE_P176_COEX_EXTRA       (1u << 1)
#define VENICE_P176_MASK             0x03u

#define VENICE_P176_LOG_MAX_BYTES    148u
#define VENICE_P176_T1_GPIO_COUNT    6u
#define VENICE_P176_SPMI_RAIL_COUNT  9u
#define VENICE_P176_SPMI_REG_COUNT   7u
#define VENICE_P176_COEX_EXTRA_COUNT 2u
#define VENICE_P176_COEX_PACE_US     15000ULL

#define VENICE_P176_ARB_V8_CHANNELS1 0x008u
#define VENICE_P176_ARB_V8_MAX_APIDS 8192u
#define VENICE_P176_SPMI_OBS_CH_SZ   0x20u
#define VENICE_P176_PAGE_SIZE        0x4000u

/* SM8950 RF rail SPMI register offsets (read-only). */
#define VENICE_P176_REG_TYPE         0x04u
#define VENICE_P176_REG_SUBTYPE      0x05u
#define VENICE_P176_REG_STATUS1      0x08u
#define VENICE_P176_REG_VSET_LB      0x40u
#define VENICE_P176_REG_VSET_UB      0x41u
#define VENICE_P176_REG_MODE_CTL     0x45u
#define VENICE_P176_REG_EN_CTL       0x46u

/* Verified PPIDs (slave << 8 | periph) from inputs/xiaomi/dt/dtbo-0.dts
 * regulator-ocp-notifier + vendor_boot-0-merged.dts spmi0/spmi1 slave nodes.
 * S1J (pmg1110_s1, spmi1 SID 9) is absent from regulator-ocp-notifier and
 * therefore intentionally omitted. */
#define VENICE_P176_PPID_S3C         0x2a1u /* pmh0104_c_s3, bus 0 SID 2 */
#define VENICE_P176_PPID_S4C         0x2a4u /* pmh0104_c_s4, bus 0 SID 2 */
#define VENICE_P176_PPID_S7G         0x6adu /* pmh0110_g_s7, bus 0 SID 6 */
#define VENICE_P176_PPID_L2D         0x3c2u /* pmh0110_d_l2, bus 0 SID 3 */
#define VENICE_P176_PPID_L4G         0x6c4u /* pmh0110_g_l4, bus 0 SID 6 */
#define VENICE_P176_PPID_L3K         0xac3u /* pmr735d_l3,   bus 1 SID a */
#define VENICE_P176_PPID_L6K         0xac6u /* pmr735d_l6,   bus 1 SID a */
#define VENICE_P176_PPID_BOB1        0x1e4u /* pmh0101_bob1, bus 0 SID 1 */
#define VENICE_P176_PPID_BOB2        0x1e6u /* pmh0101_bob2, bus 0 SID 1 */

/* Verified stock WMI_COEX_CONFIG (0x29003) extra types from
 * qca_cld3_fig_v2.ko:hdd_send_coex_config_params (0x222fa4..0x223200) and
 * cfg_parse (0x133c..0x1340: [x26+0xff8] = 0x00010001 -> cfg+0xfdc=1, cfg+0xfdd=0). */
#define VENICE_P176_COEX_TYPE_SCO_2G_SCAN   0x2au /* 42: gBtScoAllowWlan2GScan, def=1 */
#define VENICE_P176_COEX_TYPE_BLE_SCAN_POL  0x30u /* 48: ble_scan_coex_policy,  def=0 */

#define VENICE_P176_LOG_FMT \
	"VENICE-WIFI6-P176: flags=0x%x rf=%u coex=%u\n"
#define VENICE_P176_T1GPIO1_FMT \
	"VENICE-WIFI6-T1GPIO1: g68=%x/%x g83=%x/%x g94=%x/%x\n"
#define VENICE_P176_T1GPIO2_FMT \
	"VENICE-WIFI6-T1GPIO2: g110=%x/%x g118=%x/%x g143=%x/%x\n"
#define VENICE_P176_SPMI_UNAV_FMT \
	"VENICE-WIFI6-SPMI-RF1: unavailable ver=0x%x n0=%u n1=%u\n"
#define VENICE_P176_SPMI_LINE_FMT \
	"VENICE-WIFI6-SPMI-RF%u: %s\n"
#define VENICE_P176_COEX_FMT \
	"VENICE-WIFI6-COEX-P176: type=0x%x a0=%u rc=%d\n"

struct venice_p176_spmi_rail_desc {
	const char *name;
	uint16_t    ppid;
};

struct venice_p176_spmi_rail_snap {
	bool     found;
	uint8_t  bus;
	uint8_t  err_mask;
	uint8_t  type;
	uint8_t  subtype;
	uint8_t  status1;
	uint8_t  vset_lb;
	uint8_t  vset_ub;
	uint8_t  mode_ctl;
	uint8_t  en_ctl;
	uint32_t apid;
};

static const unsigned venice_p176_t1_gpios[VENICE_P176_T1_GPIO_COUNT] = {
	68u, 83u, 94u, 110u, 118u, 143u,
};

static const struct venice_p176_spmi_rail_desc venice_p176_spmi_rails[VENICE_P176_SPMI_RAIL_COUNT] = {
	{ "S3C",  VENICE_P176_PPID_S3C  },
	{ "S4C",  VENICE_P176_PPID_S4C  },
	{ "S7G",  VENICE_P176_PPID_S7G  },
	{ "L2D",  VENICE_P176_PPID_L2D  },
	{ "L4G",  VENICE_P176_PPID_L4G  },
	{ "L3K",  VENICE_P176_PPID_L3K  },
	{ "L6K",  VENICE_P176_PPID_L6K  },
	{ "BOB1", VENICE_P176_PPID_BOB1 },
	{ "BOB2", VENICE_P176_PPID_BOB2 },
};

static const uint8_t venice_p176_spmi_regs[VENICE_P176_SPMI_REG_COUNT] = {
	VENICE_P176_REG_TYPE,
	VENICE_P176_REG_SUBTYPE,
	VENICE_P176_REG_STATUS1,
	VENICE_P176_REG_VSET_LB,
	VENICE_P176_REG_VSET_UB,
	VENICE_P176_REG_MODE_CTL,
	VENICE_P176_REG_EN_CTL,
};

static inline uint32_t
venice_p176_sanitize(uint32_t raw)
{
	return raw & VENICE_P176_MASK;
}

static inline uint32_t
venice_p176_spmi_dual_total(uint32_t n0_raw, uint32_t n1_raw,
    uint32_t *n0_out, uint32_t *n1_out)
{
	uint32_t n0 = n0_raw & 0x1fffu;
	uint32_t n1 = n1_raw & 0x1fffu;

	if (n0_out != 0) *n0_out = n0;
	if (n1_out != 0) *n1_out = n1;
	if (n0 == 0u || n0 > VENICE_P176_ARB_V8_MAX_APIDS ||
	    n1 > VENICE_P176_ARB_V8_MAX_APIDS - n0) {
		return 0u;
	}
	return n0 + n1;
}

static inline uint32_t
venice_p176_spmi_obs_map_size(uint32_t total_apids)
{
	if (total_apids == 0u || total_apids > VENICE_P176_ARB_V8_MAX_APIDS) {
		return 0u;
	}
	uint32_t raw = total_apids * VENICE_P176_SPMI_OBS_CH_SZ;
	return (raw + (VENICE_P176_PAGE_SIZE - 1u)) & ~(VENICE_P176_PAGE_SIZE - 1u);
}

static inline bool
venice_p176_spmi_find_dual(uint32_t (*rd_cmap)(const void *ctx, uint32_t apid),
    const void *ctx, uint32_t n0, uint32_t n1, uint16_t ppid,
    uint8_t *bus_out, uint32_t *apid_out)
{
	uint32_t total_n = venice_p176_spmi_dual_total(n0, n1, 0, 0);

	if (rd_cmap == 0 || total_n == 0u) {
		return false;
	}
	for (uint32_t apid = 0u; apid < total_n; apid++) {
		uint32_t entry = rd_cmap(ctx, apid);

		if (entry != 0u && (entry & 0x1fffu) == (uint32_t)ppid) {
			if (bus_out != 0) *bus_out = (apid < (n0 & 0x1fffu)) ? 0u : 1u;
			if (apid_out != 0) *apid_out = apid;
			return true;
		}
	}
	return false;
}

static inline uint32_t
venice_p176_coex_extra_type(uint8_t step)
{
	if (step == 0u) return VENICE_P176_COEX_TYPE_SCO_2G_SCAN;
	if (step == 1u) return VENICE_P176_COEX_TYPE_BLE_SCAN_POL;
	return 0u;
}

static inline void
venice_p176_coex_extra_args(uint8_t step, uint32_t args[6])
{
	if (args == 0) return;
	for (uint32_t i = 0u; i < 6u; i++) {
		args[i] = 0u;
	}
	if (step == 0u) {
		args[0] = 1u; /* gBtScoAllowWlan2GScan default = 1 */
	} else if (step == 1u) {
		args[0] = 0u; /* ble_scan_coex_policy default = 0 */
	}
}

static inline bool
venice_p176_coex_extra_ready(uint32_t raw_flags, bool prev_ok, uint8_t step,
    uint64_t now_us, uint64_t last_t0_us, uint8_t wmi_ep, uint8_t credits)
{
	if ((venice_p176_sanitize(raw_flags) & VENICE_P176_COEX_EXTRA) == 0u) {
		return false;
	}
	if (!prev_ok || step >= VENICE_P176_COEX_EXTRA_COUNT) {
		return false;
	}
	if (wmi_ep == 0u || credits == 0u) {
		return false;
	}
	if (step > 0u && (now_us < last_t0_us || (now_us - last_t0_us) < VENICE_P176_COEX_PACE_US)) {
		return false;
	}
	return true;
}

static inline char
venice_p176_hex_ch(uint32_t n)
{
	return (char)((n < 10u) ? ('0' + n) : ('a' + (n - 10u)));
}

static inline void
venice_p176_put_ch(char *out, uint32_t cap, uint32_t *pos, char c)
{
	if (cap > 0u && *pos + 1u < cap) {
		out[(*pos)++] = c;
	}
}

static inline void
venice_p176_put_str(char *out, uint32_t cap, uint32_t *pos, const char *s)
{
	if (s == 0) return;
	for (uint32_t i = 0u; s[i] != '\0'; i++) {
		venice_p176_put_ch(out, cap, pos, s[i]);
	}
}

static inline void
venice_p176_put_hex8(char *out, uint32_t cap, uint32_t *pos, uint8_t v)
{
	venice_p176_put_ch(out, cap, pos, venice_p176_hex_ch((uint32_t)(v >> 4)));
	venice_p176_put_ch(out, cap, pos, venice_p176_hex_ch((uint32_t)(v & 0xfu)));
}

static inline void
venice_p176_put_hex_u16(char *out, uint32_t cap, uint32_t *pos, uint16_t v)
{
	bool started = false;

	for (int shift = 12; shift >= 0; shift -= 4) {
		uint32_t nib = ((uint32_t)v >> (uint32_t)shift) & 0xfu;
		if (nib != 0u || started || shift == 0) {
			started = true;
			venice_p176_put_ch(out, cap, pos, venice_p176_hex_ch(nib));
		}
	}
}

static inline uint32_t
venice_p176_fmt_spmi_rail(char *out, uint32_t cap, const char *name,
    uint16_t ppid, const struct venice_p176_spmi_rail_snap *s)
{
	uint32_t pos = 0u;

	if (out == 0 || cap == 0u) return 0u;
	venice_p176_put_str(out, cap, &pos, name != 0 ? name : "?");
	if (s == 0 || !s->found) {
		venice_p176_put_ch(out, cap, &pos, '(');
		venice_p176_put_hex_u16(out, cap, &pos, ppid);
		venice_p176_put_str(out, cap, &pos, "):nf");
		out[pos] = '\0';
		return pos;
	}
	venice_p176_put_str(out, cap, &pos, "(b");
	venice_p176_put_ch(out, cap, &pos, (s->bus == 0u) ? '0' : '1');
	venice_p176_put_ch(out, cap, &pos, '/');
	venice_p176_put_hex_u16(out, cap, &pos, ppid);
	venice_p176_put_str(out, cap, &pos, "):");
	if (s->err_mask != 0u) {
		venice_p176_put_str(out, cap, &pos, "err=");
		venice_p176_put_hex8(out, cap, &pos, s->err_mask);
		out[pos] = '\0';
		return pos;
	}
	venice_p176_put_str(out, cap, &pos, "t=");
	venice_p176_put_hex8(out, cap, &pos, s->type);
	venice_p176_put_ch(out, cap, &pos, '/');
	venice_p176_put_hex8(out, cap, &pos, s->subtype);
	venice_p176_put_str(out, cap, &pos, " s=");
	venice_p176_put_hex8(out, cap, &pos, s->status1);
	venice_p176_put_str(out, cap, &pos, " v=");
	venice_p176_put_hex8(out, cap, &pos, s->vset_ub);
	venice_p176_put_hex8(out, cap, &pos, s->vset_lb);
	venice_p176_put_str(out, cap, &pos, " m=");
	venice_p176_put_hex8(out, cap, &pos, s->mode_ctl);
	venice_p176_put_str(out, cap, &pos, " e=");
	venice_p176_put_hex8(out, cap, &pos, s->en_ctl);
	out[pos] = '\0';
	return pos;
}

static inline uint32_t
venice_p176_fmt_spmi_pair(char *out, uint32_t cap, uint32_t start_idx,
    const struct venice_p176_spmi_rail_snap snaps[VENICE_P176_SPMI_RAIL_COUNT],
    bool append_s1j_skip)
{
	uint32_t pos = 0u;

	if (out == 0 || cap == 0u) return 0u;
	out[0] = '\0';
	for (uint32_t k = 0u; k < 2u; k++) {
		uint32_t idx = start_idx + k;
		if (idx >= VENICE_P176_SPMI_RAIL_COUNT) break;
		if (pos > 0u) venice_p176_put_ch(out, cap, &pos, ' ');
		uint32_t rem = (pos < cap) ? (cap - pos) : 0u;
		uint32_t n = venice_p176_fmt_spmi_rail(out + pos, rem,
		    venice_p176_spmi_rails[idx].name,
		    venice_p176_spmi_rails[idx].ppid,
		    snaps != 0 ? &snaps[idx] : 0);
		pos += n;
	}
	if (append_s1j_skip) {
		venice_p176_put_str(out, cap, &pos, " S1J=skip");
	}
	if (pos < cap) out[pos] = '\0';
	return pos;
}

#endif /* VENICE_FIG_P176_H */
