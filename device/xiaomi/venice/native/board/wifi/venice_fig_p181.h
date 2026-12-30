/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v181 compact bitmask boot-arg (wifi_p181, default 0).
 *
 * Designed to fit inside the same <= 12 B boot-arg slot as wifi_p180=2 so
 * total bootargs stay <= 695 B with wifi_trace_ms=50, wifi_rc_watch=1,
 * wifi_fig_audits=1, adsp_tone=0, and haptic_boot_click=0 all intact.
 *
 * When wifi_p181 is omitted or 0 (or only reserved bits 5..31 are set),
 * wifi-v181 preserves exact v180 behavior (zero extra WMI commands, zero
 * extra SPMI reads/writes, zero extra INITHEX dumps, zero extra log lines).
 *
 * Bitmask (sanitized to 0x1f; bits 5..31 reserved):
 *   bit 0 (0x01) VENICE_P181_KEEP_BMH:
 *       Enables p180 keep+bmh diagnostics (equivalent to wifi_p180=2:
 *       keep=1, bten=0, bmh=1, step=0).
 *   bit 1 (0x02) VENICE_P181_FEAT_144:
 *       Sets HOST_CAP feature_list = 0x144 (equivalent to
 *       wifi_fig_features=324).
 *   bit 2 (0x04) VENICE_P181_CFG2_OVRD:
 *       Overrides WMI_INIT cfg2 = 0x7bd1cacfu (ELNA_BYPASS=0 bit 11 +
 *       FWOL_ILP_HW_ASSIST bit 23 + PRE_ENABLE_PARAMS bit 24 + 0x7a51c2cf).
 *   bit 3 (0x08) VENICE_P181_RO_PROBE:
 *       Strictly READ-ONLY probe (zero writes; BT_EN is never driven low):
 *         - PMH0104 0x28d (BT_EN) and 0x28e (WLAN_EN) regs {0x04, 0x05, 0x10}
 *         - S1J (pmg1110_s1, bus 1 SID 9) read-only scan of spmi1 channel-map
 *           entries (no guessed PPID; up to 6 entries read via observer)
 *         - INITHEX f=8..13 dump (max 6 frames, zero collision with p174/p175)
 *   bit 4 (0x10) VENICE_P181_P146_DL_DBS:
 *       ORs p146 direct_link (bit 9 = 0x200) + dualmac_dbs (bit 8 = 0x100)
 *       on top of the active wifi_p146 value (p146 |= 0x300u).
 *
 * When wifi_p181 != 0 (after sanitizing), logs one line:
 *   VENICE-WIFI6-P181: mask=0x%x feat=0x%x cfg2=0x%08x p146=0x%x\n
 *
 * Pure inline helpers only: <stdbool.h> and <stdint.h> only, zero MMIO, zero
 * sleep, zero logging side effects.
 */
#ifndef VENICE_FIG_P181_H
#define VENICE_FIG_P181_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P181_KEEP_BMH            (1u << 0) /* 0x01 */
#define VENICE_P181_FEAT_144            (1u << 1) /* 0x02 */
#define VENICE_P181_CFG2_OVRD           (1u << 2) /* 0x04 */
#define VENICE_P181_RO_PROBE            (1u << 3) /* 0x08 */
#define VENICE_P181_P146_DL_DBS         (1u << 4) /* 0x10 */
#define VENICE_P181_MASK                0x1fu

#define VENICE_P181_P180_KEEP_BIT       0x02u     /* VENICE_P180_KEEP_BT */
#define VENICE_P181_FEAT_VAL            0x144u
#define VENICE_P181_CFG2_VAL            0x7bd1cacfu
#define VENICE_P181_P146_OR_MASK        0x300u    /* DUALMAC_DBS (0x100) | DIRECT_LINK (0x200) */

#define VENICE_P181_GPIO_REG_COUNT      3u
#define VENICE_P181_REG_TYPE            0x04u
#define VENICE_P181_REG_SUBTYPE         0x05u
#define VENICE_P181_REG_INT_RT_STS      0x10u

#define VENICE_P181_ARB_V8_MAX_APIDS    8192u
#define VENICE_P181_S1J_SID             0x9u      /* pmg1110 on spmi bus 1, SID 9 */
#define VENICE_P181_S1J_MAX_ENTRIES     6u

#define VENICE_P181_INITHEX_MIN_F       8u
#define VENICE_P181_INITHEX_MAX_F       13u
#define VENICE_P181_INITHEX_MAX_FRAMES  6u

#define VENICE_P181_LOG_MAX_BYTES       148u
#define VENICE_P181_LOG_FMT \
	"VENICE-WIFI6-P181: mask=0x%x feat=0x%x cfg2=0x%08x p146=0x%x\n"
#define VENICE_P181_RO_UNAV_FMT \
	"VENICE-WIFI6-P181-RO: unavailable ver=0x%x n0=%u n1=%u\n"
#define VENICE_P181_GPIO_FMT \
	"VENICE-WIFI6-P181-GPIO: %s\n"
#define VENICE_P181_S1J_FMT \
	"VENICE-WIFI6-P181-S1J%u: %s\n"
#define VENICE_P181_S1J_NONE_FMT \
	"VENICE-WIFI6-P181-S1J: cnt=0 (not in spmi1 sid9)\n"
#define VENICE_P181_S1J_TRUNC_FMT \
	"VENICE-WIFI6-P181-S1J: shown=%u total=%u\n"

struct venice_p181_gpio_snap {
	bool     found;
	uint8_t  bus;
	uint8_t  err_mask;
	uint8_t  r04;
	uint8_t  r05;
	uint8_t  r10;
	uint32_t apid;
};

struct venice_p181_s1j_snap {
	bool     found;
	uint16_t ppid;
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

static const uint8_t venice_p181_gpio_regs[VENICE_P181_GPIO_REG_COUNT] = {
	VENICE_P181_REG_TYPE,
	VENICE_P181_REG_SUBTYPE,
	VENICE_P181_REG_INT_RT_STS,
};

static inline uint32_t
venice_p181_sanitize(uint32_t raw)
{
	return raw & VENICE_P181_MASK;
}

static inline bool
venice_p181_keep_bmh_enabled(uint32_t raw)
{
	return (venice_p181_sanitize(raw) & VENICE_P181_KEEP_BMH) != 0u;
}

static inline bool
venice_p181_feat144_enabled(uint32_t raw)
{
	return (venice_p181_sanitize(raw) & VENICE_P181_FEAT_144) != 0u;
}

static inline bool
venice_p181_cfg2_enabled(uint32_t raw)
{
	return (venice_p181_sanitize(raw) & VENICE_P181_CFG2_OVRD) != 0u;
}

static inline bool
venice_p181_ro_probe_enabled(uint32_t raw)
{
	return (venice_p181_sanitize(raw) & VENICE_P181_RO_PROBE) != 0u;
}

static inline bool
venice_p181_p146_dl_dbs_enabled(uint32_t raw)
{
	return (venice_p181_sanitize(raw) & VENICE_P181_P146_DL_DBS) != 0u;
}

static inline uint32_t
venice_p181_eff_p180(uint32_t raw_p180, uint32_t raw_p181)
{
	if (venice_p181_keep_bmh_enabled(raw_p181)) {
		return raw_p180 | VENICE_P181_P180_KEEP_BIT;
	}
	return raw_p180;
}

static inline uint32_t
venice_p181_eff_features(uint32_t raw_feat, uint32_t raw_p181)
{
	if (venice_p181_feat144_enabled(raw_p181)) {
		return VENICE_P181_FEAT_VAL;
	}
	return raw_feat;
}

static inline uint32_t
venice_p181_eff_cfg2(uint32_t raw_cfg2, uint32_t raw_p181)
{
	if (venice_p181_cfg2_enabled(raw_p181)) {
		return VENICE_P181_CFG2_VAL;
	}
	return raw_cfg2;
}

static inline uint32_t
venice_p181_eff_p146(uint32_t raw_p146, uint32_t raw_p181)
{
	if (venice_p181_p146_dl_dbs_enabled(raw_p181)) {
		return raw_p146 | VENICE_P181_P146_OR_MASK;
	}
	return raw_p146;
}

static inline int
venice_p181_inithex_slot(uint32_t fidx)
{
	if (fidx >= VENICE_P181_INITHEX_MIN_F && fidx <= VENICE_P181_INITHEX_MAX_F) {
		return (int)(fidx - VENICE_P181_INITHEX_MIN_F); /* 0..5 */
	}
	return -1;
}

static inline bool
venice_p181_want_inithex_8_13(uint32_t raw_p181, bool dt_ok, uint32_t fidx,
    uint32_t *cnt, uint8_t *seen_mask)
{
	if (!venice_p181_ro_probe_enabled(raw_p181)) {
		return false;
	}
	if (!dt_ok || cnt == 0 || *cnt >= VENICE_P181_INITHEX_MAX_FRAMES) {
		return false;
	}
	int slot = venice_p181_inithex_slot(fidx);
	if (slot < 0) {
		return false;
	}
	uint8_t bit = (uint8_t)(1u << (unsigned)slot);
	if (seen_mask != 0) {
		if ((*seen_mask & bit) != 0u) {
			return false;
		}
		*seen_mask = (uint8_t)(*seen_mask | bit);
	}
	(*cnt)++;
	return true;
}

static inline uint32_t
venice_p181_spmi_find_sid_bus1(uint32_t (*rd_cmap)(const void *ctx, uint32_t apid),
    const void *ctx, uint32_t n0, uint32_t n1, uint8_t sid,
    uint16_t *ppids_out, uint32_t *apids_out, uint32_t max_out)
{
	uint32_t start = n0 & 0x1fffu;
	uint32_t cnt1 = n1 & 0x1fffu;
	uint32_t found_cnt = 0u;

	if (rd_cmap == 0 || start == 0u || cnt1 == 0u ||
	    start > VENICE_P181_ARB_V8_MAX_APIDS ||
	    cnt1 > VENICE_P181_ARB_V8_MAX_APIDS - start) {
		return 0u;
	}
	uint32_t end = start + cnt1;
	for (uint32_t apid = start; apid < end; apid++) {
		uint32_t entry = rd_cmap(ctx, apid);
		if (entry == 0u) {
			continue;
		}
		uint16_t ppid = (uint16_t)(entry & 0x1fffu);
		if ((uint32_t)(ppid >> 8) != (uint32_t)sid) {
			continue;
		}
		if (found_cnt < max_out) {
			if (ppids_out != 0) ppids_out[found_cnt] = ppid;
			if (apids_out != 0) apids_out[found_cnt] = apid;
		}
		found_cnt++;
	}
	return found_cnt;
}

static inline char
venice_p181_hex_ch(uint32_t n)
{
	return (char)((n < 10u) ? ('0' + n) : ('a' + (n - 10u)));
}

static inline void
venice_p181_put_ch(char *out, uint32_t cap, uint32_t *pos, char c)
{
	if (cap > 0u && *pos + 1u < cap) {
		out[(*pos)++] = c;
	}
}

static inline void
venice_p181_put_str(char *out, uint32_t cap, uint32_t *pos, const char *s)
{
	if (s == 0) return;
	for (uint32_t i = 0u; s[i] != '\0'; i++) {
		venice_p181_put_ch(out, cap, pos, s[i]);
	}
}

static inline void
venice_p181_put_hex8(char *out, uint32_t cap, uint32_t *pos, uint8_t v)
{
	venice_p181_put_ch(out, cap, pos, venice_p181_hex_ch((uint32_t)(v >> 4)));
	venice_p181_put_ch(out, cap, pos, venice_p181_hex_ch((uint32_t)(v & 0xfu)));
}

static inline void
venice_p181_put_hex_u16(char *out, uint32_t cap, uint32_t *pos, uint16_t v)
{
	bool started = false;

	for (int shift = 12; shift >= 0; shift -= 4) {
		uint32_t nib = ((uint32_t)v >> (uint32_t)shift) & 0xfu;
		if (nib != 0u || started || shift == 0) {
			started = true;
			venice_p181_put_ch(out, cap, pos, venice_p181_hex_ch(nib));
		}
	}
}

static inline uint32_t
venice_p181_fmt_gpio_one(char *out, uint32_t cap, const char *tag,
    uint16_t ppid, const struct venice_p181_gpio_snap *s)
{
	uint32_t pos = 0u;

	if (out == 0 || cap == 0u) return 0u;
	venice_p181_put_str(out, cap, &pos, tag != 0 ? tag : "?");
	if (s == 0 || !s->found) {
		venice_p181_put_ch(out, cap, &pos, '(');
		venice_p181_put_hex_u16(out, cap, &pos, ppid);
		venice_p181_put_str(out, cap, &pos, "):nf");
		out[pos] = '\0';
		return pos;
	}
	venice_p181_put_str(out, cap, &pos, "(b");
	venice_p181_put_ch(out, cap, &pos, (s->bus == 0u) ? '0' : '1');
	venice_p181_put_ch(out, cap, &pos, '/');
	venice_p181_put_hex_u16(out, cap, &pos, ppid);
	venice_p181_put_str(out, cap, &pos, "):");
	if (s->err_mask != 0u) {
		venice_p181_put_str(out, cap, &pos, "err=");
		venice_p181_put_hex8(out, cap, &pos, s->err_mask);
		out[pos] = '\0';
		return pos;
	}
	venice_p181_put_str(out, cap, &pos, "04=");
	venice_p181_put_hex8(out, cap, &pos, s->r04);
	venice_p181_put_str(out, cap, &pos, " 05=");
	venice_p181_put_hex8(out, cap, &pos, s->r05);
	venice_p181_put_str(out, cap, &pos, " 10=");
	venice_p181_put_hex8(out, cap, &pos, s->r10);
	out[pos] = '\0';
	return pos;
}

static inline uint32_t
venice_p181_fmt_gpio_pair(char *out, uint32_t cap,
    const struct venice_p181_gpio_snap *bt_28d,
    const struct venice_p181_gpio_snap *wl_28e)
{
	uint32_t pos = 0u;

	if (out == 0 || cap == 0u) return 0u;
	pos = venice_p181_fmt_gpio_one(out, cap, "b28d", 0x28du, bt_28d);
	venice_p181_put_ch(out, cap, &pos, ' ');
	if (pos < cap) {
		pos += venice_p181_fmt_gpio_one(out + pos, cap - pos, "e28e", 0x28eu, wl_28e);
	}
	if (pos < cap) out[pos] = '\0';
	return pos;
}

static inline uint32_t
venice_p181_fmt_s1j_one(char *out, uint32_t cap,
    const struct venice_p181_s1j_snap *s)
{
	uint32_t pos = 0u;

	if (out == 0 || cap == 0u) return 0u;
	if (s == 0 || !s->found) {
		venice_p181_put_str(out, cap, &pos, "p?:nf");
		out[pos] = '\0';
		return pos;
	}
	venice_p181_put_ch(out, cap, &pos, 'p');
	venice_p181_put_hex_u16(out, cap, &pos, s->ppid);
	venice_p181_put_str(out, cap, &pos, "(b1):");
	if (s->err_mask != 0u) {
		venice_p181_put_str(out, cap, &pos, "err=");
		venice_p181_put_hex8(out, cap, &pos, s->err_mask);
		out[pos] = '\0';
		return pos;
	}
	venice_p181_put_str(out, cap, &pos, "t=");
	venice_p181_put_hex8(out, cap, &pos, s->type);
	venice_p181_put_ch(out, cap, &pos, '/');
	venice_p181_put_hex8(out, cap, &pos, s->subtype);
	venice_p181_put_str(out, cap, &pos, " s=");
	venice_p181_put_hex8(out, cap, &pos, s->status1);
	venice_p181_put_str(out, cap, &pos, " v=");
	venice_p181_put_hex8(out, cap, &pos, s->vset_ub);
	venice_p181_put_hex8(out, cap, &pos, s->vset_lb);
	venice_p181_put_str(out, cap, &pos, " m=");
	venice_p181_put_hex8(out, cap, &pos, s->mode_ctl);
	venice_p181_put_str(out, cap, &pos, " e=");
	venice_p181_put_hex8(out, cap, &pos, s->en_ctl);
	out[pos] = '\0';
	return pos;
}

static inline uint32_t
venice_p181_fmt_s1j_pair(char *out, uint32_t cap, uint32_t start_idx,
    uint32_t count, const struct venice_p181_s1j_snap *snaps)
{
	uint32_t pos = 0u;

	if (out == 0 || cap == 0u) return 0u;
	out[0] = '\0';
	for (uint32_t k = 0u; k < 2u; k++) {
		uint32_t idx = start_idx + k;
		if (idx >= count) break;
		if (pos > 0u) venice_p181_put_ch(out, cap, &pos, ' ');
		uint32_t rem = (pos < cap) ? (cap - pos) : 0u;
		pos += venice_p181_fmt_s1j_one(out + pos, rem,
		    snaps != 0 ? &snaps[idx] : 0);
	}
	if (pos < cap) out[pos] = '\0';
	return pos;
}

#endif /* VENICE_FIG_P181_H */
