// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Fig (WCN8841 / SM8950) board power policy helper.
 *
 * Verified against:
 *   - out/r628-v24c69-d93ap-v18-wifi6-probe/device/android.fdt
 *     node /soc/qcom,cnss-fig@b0000000:
 *       qcom,vreg_pdc_map = "S3C0", "bb", "S1J1", "rf", "S7G0", "rf", "S4C0", "rf"
 *       qcom,pmu_vreg_map = VDDD_AON_0P9->S1J1, VDDA_RFA_0P9->S1J1,
 *         VDDA_RFA_1P9->S4C0, VDDA_RFA_1P3->S7G0, VDDD_WLMX_0P9->S1J1,
 *         VDDD_WLCX_0P9->S3C0, VDDD_BTCX_0P9->S1J1, VDDD_BTCMX_0P9->S1J1,
 *         VDDA_PCIE_0P9->S7G0, VDDA_PCIE_1P2->S7G0
 *       cx-mode = 2, cx-reg-name = "S3C0"
 *       qcom,pmic-auto-headroom = 24
 *       qcom,wake-voltage-drop-adjustment = 0
 *       qcom,sleep-voltage-drop-adjustment = 0
 *   - cnss2.ko:cnss_cx_voltage_corners_init (0x9300..0x9360)
 *   - cnss2.ko:cnss_set_cx_voltage_corner (0x8c5c..0x9068)
 *   - cnss2.ko:cnss_aop_set_vreg_param (0x2de5c..0x2df5c, default ss="rf")
 *   - cnss2.ko:cnss_ol_cpr_cfg_ext_setup (0x2e100..0x2e76c)
 *
 * Pure formatting, compensation, and merge logic; no globals or MMIO.
 */
#ifndef VENICE_FIG_BOARD_POWER_H
#define VENICE_FIG_BOARD_POWER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/errno.h>

enum {
	FIG_BP_LABELS = 10,
	FIG_BP_FIELDS = 5,
	FIG_BP_RAILS = 4,
	FIG_BP_CX_INIT_COUNT = 4,
	FIG_BP_CPR_EXPECTED = 8,
	FIG_BP_QMP_TEXT_MAX = 100, /* matches VENICE_FIG_QMP_BYTES */
	FIG_BP_PLAN_MSGS_MAX = 16,
};

/* FDT logical label ordinals (must match VFC_LABELS). */
enum fig_bp_label {
	FIG_BP_AON = 0,
	FIG_BP_RFA09 = 1,
	FIG_BP_RFA19 = 2,
	FIG_BP_RFA13 = 3,
	FIG_BP_WLMX = 4,
	FIG_BP_WLCX = 5,
	FIG_BP_BTCX = 6,
	FIG_BP_BTCMX = 7,
	FIG_BP_PCIE09 = 8,
	FIG_BP_PCIE12 = 9,
};

/* FDT physical rail ordinals (must match VFC_RAILS). */
enum fig_bp_rail {
	FIG_BP_S3C0 = 0,
	FIG_BP_S1J1 = 1,
	FIG_BP_S7G0 = 2,
	FIG_BP_S4C0 = 3,
};

/* Verified stock compensation constants (cnss_ol_cpr_cfg_ext_setup + FDT). */
enum {
	FIG_BP_Q = 4u,
	FIG_BP_H = 24u,
	FIG_BP_W = 0u,
	FIG_BP_S = 0u,
	FIG_BP_G = 30u,
	FIG_BP_G_OTHER = 10u,
	FIG_BP_M = 800u,
};

struct fig_bp_cx_corner {
	uint32_t upval;
	uint32_t vlvl;
};

/* Exact sequence from cnss2.ko:cnss_cx_voltage_corners_init (0x9300..0x9360). */
static const struct fig_bp_cx_corner fig_bp_initial_cx[FIG_BP_CX_INIT_COUNT] = {
	{ .upval = 892u, .vlvl = 256u }, /* NOM */
	{ .upval = 412u, .vlvl = 16u  }, /* RET */
	{ .upval = 692u, .vlvl = 128u }, /* SVS */
	{ .upval = 792u, .vlvl = 192u }, /* SVSL1 */
};

/* Short-lived value-only snapshot of verified CAP TLV 0x2a rows.
 * Never retains RX buffer pointers. Zeroed immediately after use/error/cancel. */
struct fig_cpr_raw {
	bool valid;
	uint8_t count;
	uint8_t label[FIG_BP_LABELS];
	uint32_t col[FIG_BP_LABELS][FIG_BP_FIELDS];
};

struct fig_bp_msg {
	uint8_t rail;
	uint8_t col;
	char text[FIG_BP_QMP_TEXT_MAX];
	size_t len;
};

struct fig_bp_plan {
	uint32_t count;
	uint8_t first_seen_count;
	uint8_t first_seen[FIG_BP_RAILS];
	uint32_t merged[FIG_BP_RAILS][FIG_BP_FIELDS];
	struct fig_bp_msg msgs[FIG_BP_PLAN_MSGS_MAX];
};

static inline void
fig_bp_zero_bytes(void *ptr, size_t n)
{
	volatile uint8_t *p = (volatile uint8_t *)ptr;
	for (size_t i = 0u; i < n; i++) {
		p[i] = 0u;
	}
}

static inline void
fig_bp_zero_raw(struct fig_cpr_raw *raw)
{
	if (raw != NULL) {
		fig_bp_zero_bytes(raw, sizeof(*raw));
	}
}

/* qcom,vreg_pdc_map lookup; default "rf" per cnss_aop_set_vreg_param (0x2de5c). */
static inline const char *
fig_bp_rail_ss(unsigned rail)
{
	if (rail == FIG_BP_S3C0) {
		return "bb";
	}
	return "rf";
}

static inline const char *
fig_bp_rail_name(unsigned rail)
{
	static const char *const names[FIG_BP_RAILS] = {
		"S3C0", "S1J1", "S7G0", "S4C0"
	};
	return rail < FIG_BP_RAILS ? names[rail] : NULL;
}

/* qcom,pmu_vreg_map lookup from FDT logical label ordinal to physical rail ordinal. */
static inline int
fig_bp_label_rail(unsigned label)
{
	static const uint8_t map[FIG_BP_LABELS] = {
		[FIG_BP_AON]    = FIG_BP_S1J1,
		[FIG_BP_RFA09]  = FIG_BP_S1J1,
		[FIG_BP_RFA19]  = FIG_BP_S4C0,
		[FIG_BP_RFA13]  = FIG_BP_S7G0,
		[FIG_BP_WLMX]   = FIG_BP_S1J1,
		[FIG_BP_WLCX]   = FIG_BP_S3C0,
		[FIG_BP_BTCX]   = FIG_BP_S1J1,
		[FIG_BP_BTCMX]  = FIG_BP_S1J1,
		[FIG_BP_PCIE09] = FIG_BP_S7G0,
		[FIG_BP_PCIE12] = FIG_BP_S7G0,
	};
	return label < FIG_BP_LABELS ? (int)map[label] : -EINVAL;
}

static inline uint32_t
fig_bp_cx_vlvl(unsigned col)
{
	switch (col) {
	case 0u: return 256u; /* NOM */
	case 1u: return 16u;  /* RET */
	case 2u: return 128u; /* SVS */
	case 4u: return 192u; /* SVSL1 */
	default: return 0u;
	}
}

static inline int
fig_bp_format_cx(uint32_t upval, uint32_t vlvl,
    char out[FIG_BP_QMP_TEXT_MAX], size_t *out_len)
{
	if (!out || !out_len || !vlvl) {
		return -EINVAL;
	}
	int n = snprintf(out, FIG_BP_QMP_TEXT_MAX,
	    "{class: wlan_pdc, ss: bb, res: S3C0.v, upval: %u, vlvl: %u}",
	    (unsigned)(upval & 0xffffu), (unsigned)vlvl);
	if (n <= 0 || (size_t)n >= FIG_BP_QMP_TEXT_MAX) {
		return -EOVERFLOW;
	}
	*out_len = (size_t)n;
	return 0;
}

static inline int
fig_bp_format_cx_init(unsigned idx, char out[FIG_BP_QMP_TEXT_MAX], size_t *out_len)
{
	if (idx >= FIG_BP_CX_INIT_COUNT) {
		return -EINVAL;
	}
	return fig_bp_format_cx(fig_bp_initial_cx[idx].upval,
	    fig_bp_initial_cx[idx].vlvl, out, out_len);
}

static inline int
fig_bp_format_vreg(unsigned rail, bool is_down, uint32_t val,
    char out[FIG_BP_QMP_TEXT_MAX], size_t *out_len)
{
	const char *res = fig_bp_rail_name(rail);
	const char *ss = fig_bp_rail_ss(rail);
	if (!res || !ss || !out || !out_len) {
		return -EINVAL;
	}
	int n = snprintf(out, FIG_BP_QMP_TEXT_MAX,
	    is_down ? "{class: wlan_pdc, ss: %s, res: %s.v, dwnval: %u}"
	            : "{class: wlan_pdc, ss: %s, res: %s.v, upval: %u}",
	    ss, res, (unsigned)val);
	if (n <= 0 || (size_t)n >= FIG_BP_QMP_TEXT_MAX) {
		return -EOVERFLOW;
	}
	*out_len = (size_t)n;
	return 0;
}

/* Exact cnss_ol_cpr_cfg_ext_setup rounding + compensation for one cell.
 * Zero stays zero (skips rounding and compensation).
 * Overflow/underflow returns negative errno instead of wrapping. */
static inline int
fig_bp_compensate_col(unsigned label, unsigned col, uint32_t raw, uint32_t *out)
{
	if (!out || label >= FIG_BP_LABELS || (col != 0u && col != 1u && col != 2u && col != 4u)) {
		return -EINVAL;
	}
	if (raw == 0u) {
		*out = 0u;
		return 0;
	}
	if (raw > UINT32_MAX - (FIG_BP_Q - 1u)) {
		return -EOVERFLOW;
	}
	uint32_t rx = (raw + (FIG_BP_Q - 1u)) & ~(FIG_BP_Q - 1u);
	if (label == FIG_BP_WLCX) {
		uint32_t adj = (col == 1u) ? FIG_BP_S : FIG_BP_W;
		if (rx > UINT32_MAX - adj) {
			return -EOVERFLOW;
		}
		*out = rx + adj;
		return 0;
	}
	if (rx < FIG_BP_H) {
		return -ERANGE;
	}
	uint32_t sub = rx - FIG_BP_H;
	uint32_t adj = (col == 1u) ? FIG_BP_G_OTHER : FIG_BP_G;
	if (sub > UINT32_MAX - adj) {
		return -EOVERFLOW;
	}
	*out = sub + adj;
	return 0;
}

/* Build the ordered list of post-CAP dynamic CPR QMP frames.
 * Preserves first-seen physical rail order from the CAP response. */
static inline int
fig_bp_build_cpr_plan(const struct fig_cpr_raw *raw, struct fig_bp_plan *plan)
{
	if (!plan) {
		return -EINVAL;
	}
	memset(plan, 0, sizeof(*plan));
	if (!raw || !raw->valid || raw->count == 0u || raw->count > FIG_BP_LABELS) {
		return -EINVAL;
	}
	uint32_t seen_labels = 0u;
	uint32_t seen_rails = 0u;
	const int wlcx_rail = fig_bp_label_rail(FIG_BP_WLCX);
	const int wlmx_rail = fig_bp_label_rail(FIG_BP_WLMX);

	for (unsigned r = 0u; r < raw->count; r++) {
		unsigned label = raw->label[r];
		if (label >= FIG_BP_LABELS || (seen_labels & (1u << label))) {
			return -EINVAL;
		}
		seen_labels |= 1u << label;
		bool active = false;
		for (unsigned c = 0u; c < FIG_BP_FIELDS; c++) {
			if (raw->col[r][c] != 0u) {
				active = true;
				break;
			}
		}
		if (!active) {
			continue;
		}
		int rail = fig_bp_label_rail(label);
		if (rail < 0 || rail >= FIG_BP_RAILS) {
			return -EINVAL;
		}
		if (!(seen_rails & (1u << (unsigned)rail))) {
			seen_rails |= 1u << (unsigned)rail;
			plan->first_seen[plan->first_seen_count++] = (uint8_t)rail;
		}
		static const uint8_t cols[4] = { 0u, 1u, 2u, 4u };
		for (unsigned k = 0u; k < 4u; k++) {
			unsigned c = cols[k];
			uint32_t comp = 0u;
			int rc = fig_bp_compensate_col(label, c, raw->col[r][c], &comp);
			if (rc) {
				return rc;
			}
			if (comp > plan->merged[rail][c]) {
				plan->merged[rail][c] = comp;
			}
		}
	}

	for (unsigned idx = 0u; idx < plan->first_seen_count; idx++) {
		unsigned rail = plan->first_seen[idx];
		if ((int)rail == wlcx_rail) {
			static const uint8_t cx_cols[4] = { 0u, 1u, 2u, 4u };
			for (unsigned k = 0u; k < 4u; k++) {
				unsigned c = cx_cols[k];
				uint32_t val = plan->merged[rail][c];
				if (val == 0u) {
					continue;
				}
				if (val > 0xffffu) {
					return -ERANGE;
				}
				if (plan->count >= FIG_BP_PLAN_MSGS_MAX) {
					return -EOVERFLOW;
				}
				struct fig_bp_msg *m = &plan->msgs[plan->count];
				m->rail = (uint8_t)rail;
				m->col = (uint8_t)c;
				int rc = fig_bp_format_cx(val & 0xffffu, fig_bp_cx_vlvl(c),
				    m->text, &m->len);
				if (rc) {
					return rc;
				}
				plan->count++;
			}
		} else {
			if (plan->merged[rail][0] != 0u) {
				if (plan->count >= FIG_BP_PLAN_MSGS_MAX) {
					return -EOVERFLOW;
				}
				struct fig_bp_msg *m = &plan->msgs[plan->count];
				m->rail = (uint8_t)rail;
				m->col = 0u;
				int rc = fig_bp_format_vreg(rail, false, plan->merged[rail][0],
				    m->text, &m->len);
				if (rc) {
					return rc;
				}
				plan->count++;
			}
			if (plan->merged[rail][1] != 0u) {
				if (plan->count >= FIG_BP_PLAN_MSGS_MAX) {
					return -EOVERFLOW;
				}
				uint32_t val = ((int)rail == wlmx_rail)
				    ? FIG_BP_M : plan->merged[rail][1];
				struct fig_bp_msg *m = &plan->msgs[plan->count];
				m->rail = (uint8_t)rail;
				m->col = 1u;
				int rc = fig_bp_format_vreg(rail, true, val, m->text, &m->len);
				if (rc) {
					return rc;
				}
				plan->count++;
			}
		}
	}
	return 0;
}

#endif /* VENICE_FIG_BOARD_POWER_H */
