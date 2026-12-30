/* SPDX-License-Identifier: APSL-2.0 */
/* Opt-in Fig v177 CNSS/A1A0 read-only observers and stock T1 probe-state helper
 * (wifi_p177, default 0). When wifi_p177 is omitted or 0, wifi-v177 performs zero
 * extra MMIO maps/reads/writes, zero extra log lines, and zero extra delays —
 * behaviorally identical to wifi-v176.
 *
 * Bitmask (sanitized to 0x07; bits 3..31 reserved):
 *   bit 0 (0x01) VENICE_P177_CNSS_GPIO_RO:
 *       Read-only TLMM snapshot (CFG +0x0, IN_OUT +0x4, zero writes) of the 5
 *       CNSS/WLAN control GPIOs from vendor_boot-0-merged.dts:1458-1465 right
 *       before SCAN_START (at=pre) and after SCAN_DIAG (at=post):
 *         - GPIO 18  (0x12): qcom,sw-ctrl-gpio (wcn_sw_ctrl)
 *         - GPIO 19  (0x13): qcom,wlan-sw-ctrl-gpio (wcn_sw)
 *         - GPIO 155 (0x9b): qcom,sw-ctrl-data-0-gpio (DT func=gpio; R1251 0x204/1)
 *         - GPIO 156 (0x9c): qcom,sw-ctrl-data-1-gpio (DT func=gpio; R1251 0x204/0)
 *         - GPIO 204 (0xcc): cnss-direct-cx-host-sol-init-gpio (func=gpio, pd)
 *   bit 1 (0x02) VENICE_P177_SPMI_A1A0_RO:
 *       Read-only dual-bus SM8950 SPMI v8.5 observer snapshot (zero writes) right
 *       before SCAN_START (at=pre) and after SCAN_DIAG (at=post):
 *         - pmh0104_c_s3 (bid=0, sid=2, PPID 0x2a1):
 *             reg 0xA0 (0xA1A0; pdc_init_table msg 11 sets 0x08 -> 0x88 in R1251)
 *             reg 0x08 (STATUS1), reg 0x45 (MODE_CTL), reg 0x46 (EN_CTL)
 *         - pmk8850 sdam2 (bid=0, sid=0, PPID 0x071): reg 0x59 (xo_calib_data)
 *         - S1J (pmg1110_s1, bus 1 SID 9) remains unverified in on-disk DT/AOP
 *           tables and is explicitly logged as s1j=skip (never guessed).
 *   bit 2 (0x04) VENICE_P177_T1_DT_OUT_LOW:
 *       Strictly opt-in glitch-free save-drive-restore for the 6 Surge T1 TLMM
 *       GPIOs (68, 83, 94, 110, 118, 143) matching the EXACT stock Venice probe
 *       state from dtbo-0.dts fragment@423 (t1_gpio_ctl: CFG=0x200, func=gpio,
 *       drive=2mA, bias-disable, OE=1) + gpio-mi-t1.ko:gpio_mi_t1_probe
 *       (gpio_defalut_value[0..5]=0 -> OUT=0). Writes IN_OUT &= ~0x2 before
 *       CFG=0x200; restores CFG first, then IN_OUT on exit.
 *       NOTE: gpio-mi-t1.ko on Venice has gpio-count=6 (b_legacy_drv=1, generic
 *       names mi-t1-gpio-1..6, no product-name="nezha"), so neither pin-to-RF
 *       function nor WLAN-active polarity (0 vs 1) is proven from disk. This
 *       bit NEVER drives any pin HIGH; it only tests R1251 (0x001/0) vs stock
 *       probe (0x200/0).
 *
 * Pure inline helpers only: zero MMIO, zero sleep, zero logging side effects.
 */
#ifndef VENICE_FIG_P177_H
#define VENICE_FIG_P177_H

#include <stdbool.h>
#include <stdint.h>

#define VENICE_P177_CNSS_GPIO_RO      (1u << 0)
#define VENICE_P177_SPMI_A1A0_RO      (1u << 1)
#define VENICE_P177_T1_DT_OUT_LOW     (1u << 2)
#define VENICE_P177_MASK              0x07u

#define VENICE_P177_LOG_MAX_BYTES     148u
#define VENICE_P177_CNSS_GPIO_COUNT   5u
#define VENICE_P177_T1_GPIO_COUNT     6u
#define VENICE_P177_A1A0_REG_COUNT    5u

/* TLMM register encoding for dtbo-0.dts fragment@423 t1_gpio_ctl:
 *   func=0 (gpio), pull=0 (bias-disable), drv=0 (2mA), OE=1 (bit 9 = 0x200). */
#define VENICE_P177_TLMM_OUT_BIT      (1u << 1)
#define VENICE_P177_TLMM_IN_BIT       (1u << 0)
#define VENICE_P177_T1_DT_CFG_OUT_LOW 0x00000200u

/* Verified SPMI PPIDs (slave << 8 | periph) & register offsets. */
#define VENICE_P177_PPID_S3C          0x2a1u /* pmh0104_c_s3, bus 0 SID 2 */
#define VENICE_P177_PPID_SDAM2        0x071u /* pmk8850 sdam@7100, bus 0 SID 0 */
#define VENICE_P177_REG_S3C_A1A0      0xa0u  /* 0xA1A0; pdc_init_msgs[11] = 0x88 */
#define VENICE_P177_REG_S3C_STATUS1   0x08u
#define VENICE_P177_REG_S3C_MODE_CTL  0x45u
#define VENICE_P177_REG_S3C_EN_CTL    0x46u
#define VENICE_P177_REG_SDAM2_XO_CAL  0x59u

#define VENICE_P177_LOG_FMT \
	"VENICE-WIFI6-P177: flags=0x%x cnss=%u a1a0=%u t1low=%u\n"
#define VENICE_P177_CNSS1_FMT \
	"VENICE-WIFI6-CNSSG1: at=%s g18=%x/%x g19=%x/%x g204=%x/%x\n"
#define VENICE_P177_CNSS2_FMT \
	"VENICE-WIFI6-CNSSG2: at=%s g155=%x/%x(f%u,e%u,p%u,o%u,i%u) g156=%x/%x(f%u,e%u,p%u,o%u,i%u)\n"
#define VENICE_P177_A1A0_LINE_FMT \
	"VENICE-WIFI6-A1A0: at=%s %s\n"
#define VENICE_P177_A1A0_UNAV_FMT \
	"VENICE-WIFI6-A1A0: at=%s unavailable ver=0x%x n0=%u n1=%u\n"
#define VENICE_P177_T1DRV1_FMT \
	"VENICE-WIFI6-T1DRV1: op=%s g68=%x/%x g83=%x/%x g94=%x/%x\n"
#define VENICE_P177_T1DRV2_FMT \
	"VENICE-WIFI6-T1DRV2: op=%s g110=%x/%x g118=%x/%x g143=%x/%x\n"

struct venice_p177_tlmm_decoded {
	uint32_t pull;
	uint32_t func;
	uint32_t oe;
	uint32_t in_val;
	uint32_t out_val;
};

struct venice_p177_t1_saved {
	uint32_t saved_mask;
	uint32_t orig_cfg[VENICE_P177_T1_GPIO_COUNT];
	uint32_t orig_io[VENICE_P177_T1_GPIO_COUNT];
};

struct venice_p177_a1a0_snap {
	bool    s3c_found;
	bool    xo_found;
	uint8_t s3c_err; /* bit0=a0, bit1=status1, bit2=mode_ctl, bit3=en_ctl */
	uint8_t xo_err;  /* bit0=reg 0x59 */
	uint8_t a0;
	uint8_t status1;
	uint8_t mode_ctl;
	uint8_t en_ctl;
	uint8_t xo59;
};

static const unsigned venice_p177_cnss_gpios[VENICE_P177_CNSS_GPIO_COUNT] = {
	18u, 19u, 204u, 155u, 156u,
};

static const unsigned venice_p177_t1_gpios[VENICE_P177_T1_GPIO_COUNT] = {
	68u, 83u, 94u, 110u, 118u, 143u,
};

static const uint8_t venice_p177_s3c_regs[4] = {
	VENICE_P177_REG_S3C_A1A0,
	VENICE_P177_REG_S3C_STATUS1,
	VENICE_P177_REG_S3C_MODE_CTL,
	VENICE_P177_REG_S3C_EN_CTL,
};

static inline uint32_t
venice_p177_sanitize(uint32_t raw)
{
	return raw & VENICE_P177_MASK;
}

static inline void
venice_p177_decode_tlmm(uint32_t cfg, uint32_t io,
    struct venice_p177_tlmm_decoded *out)
{
	if (out == 0) return;
	out->pull    = cfg & 0x3u;
	out->func    = (cfg >> 2) & 0xfu;
	out->oe      = (cfg >> 9) & 0x1u;
	out->in_val  = io & VENICE_P177_TLMM_IN_BIT;
	out->out_val = (io & VENICE_P177_TLMM_OUT_BIT) != 0u ? 1u : 0u;
}

static inline uint32_t
venice_p177_t1_drive_low_io(uint32_t orig_io)
{
	return orig_io & ~VENICE_P177_TLMM_OUT_BIT;
}

static inline uint32_t
venice_p177_t1_drive_low_cfg(void)
{
	return VENICE_P177_T1_DT_CFG_OUT_LOW;
}

static inline char
venice_p177_hex_ch(uint32_t n)
{
	return (char)((n < 10u) ? ('0' + n) : ('a' + (n - 10u)));
}

static inline void
venice_p177_put_ch(char *out, uint32_t cap, uint32_t *pos, char c)
{
	if (cap > 0u && *pos + 1u < cap) {
		out[(*pos)++] = c;
	}
}

static inline void
venice_p177_put_str(char *out, uint32_t cap, uint32_t *pos, const char *s)
{
	if (s == 0) return;
	for (uint32_t i = 0u; s[i] != '\0'; i++) {
		venice_p177_put_ch(out, cap, pos, s[i]);
	}
}

static inline void
venice_p177_put_reg8(char *out, uint32_t cap, uint32_t *pos,
    bool found, bool err, uint8_t val)
{
	if (!found) {
		venice_p177_put_str(out, cap, pos, "nf");
	} else if (err) {
		venice_p177_put_str(out, cap, pos, "err");
	} else {
		venice_p177_put_ch(out, cap, pos, venice_p177_hex_ch((uint32_t)(val >> 4)));
		venice_p177_put_ch(out, cap, pos, venice_p177_hex_ch((uint32_t)(val & 0xfu)));
	}
}

static inline uint32_t
venice_p177_fmt_a1a0(char *out, uint32_t cap, const struct venice_p177_a1a0_snap *s)
{
	uint32_t pos = 0u;

	if (out == 0 || cap == 0u) return 0u;
	out[0] = '\0';
	if (s == 0) {
		venice_p177_put_str(out, cap, &pos, "s3c(2a1):nf xo(71):nf s1j=skip");
		out[pos] = '\0';
		return pos;
	}
	venice_p177_put_str(out, cap, &pos, "s3c(2a1):a0=");
	venice_p177_put_reg8(out, cap, &pos, s->s3c_found, (s->s3c_err & 1u) != 0u, s->a0);
	venice_p177_put_str(out, cap, &pos, " s=");
	venice_p177_put_reg8(out, cap, &pos, s->s3c_found, (s->s3c_err & 2u) != 0u, s->status1);
	venice_p177_put_str(out, cap, &pos, " m=");
	venice_p177_put_reg8(out, cap, &pos, s->s3c_found, (s->s3c_err & 4u) != 0u, s->mode_ctl);
	venice_p177_put_str(out, cap, &pos, " e=");
	venice_p177_put_reg8(out, cap, &pos, s->s3c_found, (s->s3c_err & 8u) != 0u, s->en_ctl);
	venice_p177_put_str(out, cap, &pos, " xo(71):59=");
	venice_p177_put_reg8(out, cap, &pos, s->xo_found, (s->xo_err & 1u) != 0u, s->xo59);
	venice_p177_put_str(out, cap, &pos, " s1j=skip");
	out[pos] = '\0';
	return pos;
}

#endif /* VENICE_FIG_P177_H */
