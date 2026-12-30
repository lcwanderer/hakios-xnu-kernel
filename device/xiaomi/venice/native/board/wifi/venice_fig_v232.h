/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v232 direct_refill BAR0 shadow HP doorbell (slot 19 ->
 * 0x00b50164u), WMI_VDEV_PARAM_DROP_UNENCRY (0x2f = 0) helper, and bounded
 * integer-only FWLOG observer for RX refill / peer RX / RXDMA error / RXOLE.
 *
 * Verified against stock qca_cld3_fig_v2.ko & amss20_r1421.elf:
 *   - fig_tbl_shadow_0_1[19] == fig_tbl_shadow_1_1[19] == 0x00b50164u.
 *   - Shadow register BAR0 offset = 0x8fc + 19 * 4 = 0x0948 (<= 0x0fdf,
 *     unwindowed inside s->mhi_bar_va 0x4000 mapping).
 *   - HP unit is dwords (entry_idx * 2), range [0, 128) for 64 * 8 B BUF1 ring.
 *   - WMI_VDEV_PARAM_DROP_UNENCRY = 0x2f (sent as 0 for WPA2 before PTK).
 *
 * Privacy: zero MAC/BSSID/SSID/key/frame payload bytes.
 * Pure inline header: freestanding (<stdbool.h>, <stddef.h>, <stdint.h>),
 * zero MMIO, zero sleep, zero libc, zero float/SIMD.
 */
#ifndef VENICE_FIG_V232_H
#define VENICE_FIG_V232_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_V232_SHADOW_REG_BASE          0x08fcu
#define VENICE_V232_DR_SHADOW_SLOT           19u
#define VENICE_V232_DR_SHADOW_OFF            (VENICE_V232_SHADOW_REG_BASE + VENICE_V232_DR_SHADOW_SLOT * 4u)
#define VENICE_V232_DR_TARGET_REG            0x00b50164u
#define VENICE_V232_WMI_VDEV_PARAM_DROP_UNENCRY 0x2fu
#define VENICE_V232_BUF1_RING_DW             128u
#define VENICE_V232_BUF1_ESZ_DW              2u

/* FWLOG observer constants */
#define VENICE_J232_WMI_DIAG_EVT             0x1d011u
#define VENICE_J232_REC_CAP                  16384u

/* Refill / peer RX / RXDMA-REO error / RXOLE backpressure FWLOG IDs */
#define VENICE_J232_MSG_RF_0                 0x5c60u
#define VENICE_J232_MSG_RF_1                 0x5c61u
#define VENICE_J232_MSG_RF_2                 0x5c63u
#define VENICE_J232_MSG_RF_3                 0x5c64u
#define VENICE_J232_MSG_PRX_0                0x5c6fu
#define VENICE_J232_MSG_PRX_1                0x5c87u
#define VENICE_J232_MSG_PRX_2                0x5c7fu
#define VENICE_J232_MSG_ERR_0                0x5970u
#define VENICE_J232_MSG_ERR_1                0x5c8bu
#define VENICE_J232_MSG_OLE_0                0x0858u
#define VENICE_J232_MSG_OLE_1                0x085bu

/* Worst-case formatted lengths strictly <= 148 B (verified in test_v232.c) */
#define VENICE_V232_DRHP_FMT \
	"VENICE-WIFI6-DRHP: at=%s en=%u sl=%u off=0x%x hp=%u rb=%u b1tp=%u\n"
#define VENICE_V232_JDUE_FMT \
	"VENICE-WIFI6-JDUE: vid=%u val=%u rc=%d\n"
#define VENICE_V232_J232_FMT \
	"VENICE-WIFI6-J232-RX: rf=%u/%x/%x pr=%u/%x/%x er=%u/%x/%x ol=%u/%x/%x dr=%u/%u\n"

static inline bool
venice_v232_dr_hp_valid(uint32_t hp_dw)
{
	return hp_dw < VENICE_V232_BUF1_RING_DW &&
	    (hp_dw % VENICE_V232_BUF1_ESZ_DW) == 0u;
}

static inline bool
venice_v232_dr_should_kick(bool cfg_direct_refill, uintptr_t bar_va,
    bool bar_lost, bool ep_lost, uint32_t hp_dw)
{
	return cfg_direct_refill && bar_va != 0u && !bar_lost && !ep_lost &&
	    venice_v232_dr_hp_valid(hp_dw);
}

static inline bool
venice_v232_dr_delta_kick(uint32_t hp_before, uint32_t hp_after)
{
	return hp_after != hp_before && venice_v232_dr_hp_valid(hp_after);
}

static inline uint16_t
venice_jdiag232_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_jdiag232_r32_le(const uint8_t *p)
{
	return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t
venice_jdiag232_clamp(uint32_t v, uint32_t hi)
{
	return v < hi ? v : hi;
}

static inline void
venice_jdiag232_sat_inc(uint32_t *c)
{
	if (*c < 0xffffffffu) (*c)++;
}

struct venice_jdiag232_ext {
	uint32_t rf_cnt, rf_last_id, rf_a0;
	uint32_t prx_cnt, prx_last_id, prx_a0;
	uint32_t err_cnt, err_last_id, err_a0;
	uint32_t ole_cnt, ole_last_id, ole_a0;
	uint32_t dr_kicks, dr_last_hp;
	uint32_t rec_cnt;
	bool     armed;
};

static inline void
venice_jdiag232_reset_for_vdev(struct venice_jdiag232_ext *ext)
{
	if (!ext) return;
	uint8_t *p = (uint8_t *)ext;
	for (uint32_t i = 0u; i < (uint32_t)sizeof(*ext); i++) p[i] = 0u;
}

static inline void
venice_jdiag232_arm(struct venice_jdiag232_ext *ext)
{
	if (!ext) return;
	uint32_t kept_kicks = ext->dr_kicks;
	uint32_t kept_hp = ext->dr_last_hp;
	venice_jdiag232_reset_for_vdev(ext);
	ext->dr_kicks = kept_kicks;
	ext->dr_last_hp = kept_hp;
	ext->armed = true;
}

static inline void
venice_jdiag232_record(struct venice_jdiag232_ext *ext, uint16_t msg_id,
    const uint8_t *args, uint8_t plen)
{
	if (!ext) return;
	uint32_t a0 = (args && plen >= 4u) ? venice_jdiag232_r32_le(args) : 0u;
	switch (msg_id) {
	case VENICE_J232_MSG_RF_0:
	case VENICE_J232_MSG_RF_1:
	case VENICE_J232_MSG_RF_2:
	case VENICE_J232_MSG_RF_3:
		venice_jdiag232_sat_inc(&ext->rf_cnt);
		ext->rf_last_id = (uint32_t)msg_id;
		ext->rf_a0 = a0;
		break;
	case VENICE_J232_MSG_PRX_0:
	case VENICE_J232_MSG_PRX_1:
	case VENICE_J232_MSG_PRX_2:
		venice_jdiag232_sat_inc(&ext->prx_cnt);
		ext->prx_last_id = (uint32_t)msg_id;
		ext->prx_a0 = a0;
		break;
	case VENICE_J232_MSG_ERR_0:
	case VENICE_J232_MSG_ERR_1:
		venice_jdiag232_sat_inc(&ext->err_cnt);
		ext->err_last_id = (uint32_t)msg_id;
		ext->err_a0 = a0;
		break;
	case VENICE_J232_MSG_OLE_0:
	case VENICE_J232_MSG_OLE_1:
		venice_jdiag232_sat_inc(&ext->ole_cnt);
		ext->ole_last_id = (uint32_t)msg_id;
		ext->ole_a0 = a0;
		break;
	default:
		break;
	}
}

static inline uint32_t
venice_jdiag232_feed_raw(struct venice_jdiag232_ext *ext, const uint8_t *wmi,
    uint16_t wmi_len, uint16_t start_off, uint32_t rec_magic, uint32_t max_iters)
{
	if (!ext || !ext->armed || !wmi || wmi_len < 12u || start_off >= wmi_len) return 0u;
	uint16_t tlv_len = venice_jdiag232_r16_le(wmi + 4u);
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	if (ext->rec_cnt >= VENICE_J232_REC_CAP || start_off >= pay_end) return 0u;

	uint32_t off = (uint32_t)start_off;
	uint32_t seen = 0u;
	for (uint32_t iter = 0u;
	     iter < max_iters && ext->rec_cnt < VENICE_J232_REC_CAP &&
	     off <= pay_end && pay_end - off >= 12u;
	     iter++) {
		if (venice_jdiag232_r32_le(wmi + off) == rec_magic) {
			uint8_t plen = wmi[off + 8u];
			uint16_t msg_id = venice_jdiag232_r16_le(wmi + off + 10u);
			uint32_t rem = pay_end - (off + 12u);
			if ((uint32_t)plen > rem) break;
			venice_jdiag232_record(ext, msg_id, wmi + off + 12u, plen);
			ext->rec_cnt++;
			seen++;
			off += 12u + (uint32_t)plen;
			uint32_t pad = (4u - ((uint32_t)plen & 3u)) & 3u;
			if (pad != 0u && off <= pay_end && pay_end - off >= pad + 4u &&
			    venice_jdiag232_r32_le(wmi + off) != rec_magic &&
			    venice_jdiag232_r32_le(wmi + off + pad) == rec_magic) {
				off += pad;
			}
		} else {
			uint32_t adv = (off & 3u) != 0u ? (4u - (off & 3u)) : 4u;
			if (adv > pay_end - off) break;
			off += adv;
		}
	}
	return seen;
}

static inline uint32_t
venice_jdiag232_feed(struct venice_jdiag232_ext *ext, const uint8_t *wmi,
    uint16_t wmi_len, uint32_t rec_magic, uint32_t max_iters)
{
	if (!ext || !ext->armed || !wmi || wmi_len < 12u) return 0u;
	if (venice_jdiag232_r32_le(wmi) != VENICE_J232_WMI_DIAG_EVT) return 0u;
	uint16_t tlv_len = venice_jdiag232_r16_le(wmi + 4u);
	uint16_t tlv_tag = venice_jdiag232_r16_le(wmi + 6u);
	if (tlv_tag != 0x0011u) return 0u;
	uint32_t avail = (uint32_t)(wmi_len - 8u);
	uint32_t pay_len = (tlv_len > 0u && (uint32_t)tlv_len < avail) ? (uint32_t)tlv_len : avail;
	uint32_t pay_end = 8u + pay_len;
	if (ext->rec_cnt >= VENICE_J232_REC_CAP) return 0u;

	uint32_t start = pay_end;
	if (pay_end >= 60u && venice_jdiag232_r32_le(wmi + 48u) == rec_magic) {
		start = 48u;
	} else if (pay_end >= 64u && venice_jdiag232_r32_le(wmi + 52u) == rec_magic) {
		start = 52u;
	} else {
		uint32_t scan_from = (pay_len >= 24u &&
		    venice_jdiag232_r32_le(wmi + 8u) == 0u &&
		    venice_jdiag232_r32_le(wmi + 12u) == 0u &&
		    venice_jdiag232_r32_le(wmi + 16u) != 0u) ? 32u : 8u;
		for (uint32_t p = scan_from; p <= pay_end && pay_end - p >= 12u; p += 4u) {
			if (venice_jdiag232_r32_le(wmi + p) == rec_magic) {
				start = p;
				break;
			}
		}
	}
	if (start >= pay_end || start > 0xffffu) return 0u;
	return venice_jdiag232_feed_raw(ext, wmi, wmi_len, (uint16_t)start, rec_magic, max_iters);
}

#endif /* VENICE_FIG_V232_H */
