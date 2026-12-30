/* SPDX-License-Identifier: MIT
 *
 * SM8950 ("venice", Xiaomi 18 M261DB) Goodix GT9926 Touch & HakiOS Input ABI
 *
 * All physical addresses, GPIO numbers, regulator rails, SPI opcodes, register
 * addresses, and packet layouts are offline-verified from:
 *   - out/r198-v15-ufs5-ro/device/android.fdt (spi19@1a80000 / goodix_gt9926@0)
 *   - inputs/xiaomi/touch/goodix_core_9926.ko
 *   - upstream/kernel/drivers/board/{goodix.c,input.c,geni_spi.h,rpmh.h,tlmm.h}
 *   - upstream/kernel/include/board/input.h
 *   - upstream/kernel/userland/userland/src/inject26.c
 */
#ifndef VENICE_TOUCH_ABI_H
#define VENICE_TOUCH_ABI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== */
/* 1. SM8950 Hardware Wiring (QUP4 SE0 / spi19@01a80000 + TLMM + RPMh)        */
/* ========================================================================== */

#define VENICE_PHYS_TLMM                UINT64_C(0x0f000000)
#define VENICE_SIZE_TLMM                UINT64_C(0x01000000)
#define VENICE_PHYS_GCC                 UINT64_C(0x00100000)
#define VENICE_SIZE_GCC                 UINT64_C(0x001f4200)
#define VENICE_PHYS_SPI19_SE            UINT64_C(0x01a80000) /* QUP4 SE0 */
#define VENICE_SIZE_SPI19_SE            UINT64_C(0x00004000)
#define VENICE_SPI19_GIC_SPI            0x398u
#define VENICE_SPI19_GCC_CLK_ID         0x8cu /* gcc_qupv3_wrap4_s0_clk */
#define VENICE_SPI19_MAX_HZ             15000000u /* 15 MHz DT max (start at 1-5 MHz) */

/* TLMM GPIO pin numbers (android.fdt) */
#define VENICE_TOUCH_GPIO_MISO          48u  /* qup4_se0_l0, 6 mA, bias-disable */
#define VENICE_TOUCH_GPIO_MOSI          49u  /* qup4_se0_l1, 6 mA, bias-disable */
#define VENICE_TOUCH_GPIO_CLK           50u  /* qup4_se0_l2, 6 mA, bias-disable */
#define VENICE_TOUCH_GPIO_CS            51u  /* qup4_se0_l3, 6 mA, bias-disable */
#define VENICE_TOUCH_GPIO_RST           122u /* 0x7a, 6 mA, active-low reset */
#define VENICE_TOUCH_GPIO_IRQ           158u /* 0x9e, input pull-up, falling-edge / active-low */

/* RPMh power rails (BOTH rails on PMH0101 via apps_rsc@0x18900000 + cmd_db@0x81c60000) */
#define VENICE_PHYS_APPS_RSC_DRV0       UINT64_C(0x18900000)
#define VENICE_PHYS_APPS_RSC_DRV2       UINT64_C(0x18920000)
#define VENICE_PHYS_AOP_CMD_DB          UINT64_C(0x81c60000)
#define VENICE_SIZE_AOP_CMD_DB          UINT64_C(0x00020000)

#define VENICE_TOUCH_IOVDD_RES_NAME     "L10B_E0" /* pmh0101_l10, pmic7-ldo */
#define VENICE_TOUCH_IOVDD_MV           1800u     /* 0x1b7740 uV */
#define VENICE_TOUCH_AVDD_RES_NAME      "L2B_E0"  /* pmh0101_l2, pmic7-ldo */
#define VENICE_TOUCH_AVDD_MV            3008u     /* 0x2de600 uV */
#define VENICE_TOUCH_LDO_INIT_MODE      3u        /* qcom,init-mode = <3> */

/* ========================================================================== */
/* 2. Goodix GT9926 SPI Framing & Register Protocol (goodix_core_9926.ko)     */
/* ========================================================================== */

#define GT9926_IC_TYPE_ID               9u /* goodix_get_ic_type("goodix,gt9926") == 9 (!= 4 BerlinA) */
#define GT9926_SPI_OP_WRITE             0xf0u
#define GT9926_SPI_OP_READ              0xf1u
#define GT9926_SPI_DUMMY_BYTE           0xffu
#define GT9926_SPI_READ_HDR_LEN         8u /* [0xF1, addr[31:24..7:0], 0xFF, 0xFF, 0xFF] */
#define GT9926_SPI_WRITE_HDR_LEN        5u /* [0xF0, addr[31:24..7:0]] */

#define GT9926_REG_FW_VERSION           0x00010014u /* 28 bytes (ic_type != 4) */
#define GT9926_FW_VERSION_LEN           28u
#define GT9926_REG_IC_INFO              0x00010070u /* u16 len, then len bytes (max 1024) */
#define GT9926_IC_INFO_MAX_LEN          1024u

#define GT9926_MAX_TOUCHES              10u
#define GT9926_REPORT_HDR_LEN           8u
#define GT9926_POINT_BYTES              8u
#define GT9926_CHECKSUM_LEN             2u
#define GT9926_MAX_REPORT_LEN           (GT9926_REPORT_HDR_LEN + GT9926_POINT_BYTES * GT9926_MAX_TOUCHES + GT9926_CHECKSUM_LEN) /* 90 */

#define GT9926_STATUS_TOUCH             0x80u
#define GT9926_STATUS_REQUEST           0x40u
#define GT9926_REQUEST_RESET            0x03u

#define GT9926_DT_MAX_X                 1120u /* 0x460 */
#define GT9926_DT_MAX_Y                 2436u /* 0x984 */
#define GT9926_DT_SUPER_RES_FACTOR      100u  /* 0x64 (driver multiplies raw coords by factor for Linux ABS_MT) */

/* ========================================================================== */
/* 3. HakiOS /dev/hakios-touch -> inject26.c (backboardd) Wire Record         */
/* ========================================================================== */

#define VENICE_HAKIOS_TOUCH_DEV         "/dev/hakios-touch"
#define VENICE_HAKIOS_TOUCH_DOWN        1u
#define VENICE_HAKIOS_TOUCH_MOVE        2u
#define VENICE_HAKIOS_TOUCH_UP          3u
#define VENICE_HAKIOS_BUTTON_DOWN       4u
#define VENICE_HAKIOS_BUTTON_UP         5u
#define VENICE_HAKIOS_COORD_MAX         65535u

struct venice_hakios_touch {
	uint64_t time;   /* mach_absolute_time() */
	uint32_t type;   /* VENICE_HAKIOS_TOUCH_* or BUTTON_* */
	uint32_t finger; /* finger slot 0..9 or button ID 1..4 */
	uint32_t x;      /* normalized 0..65535 (left..right) */
	uint32_t y;      /* normalized 0..65535 (top..bottom) */
};
_Static_assert(sizeof(struct venice_hakios_touch) == 24, "hakios_touch must be exactly 24 bytes");
_Static_assert(offsetof(struct venice_hakios_touch, time)   == 0,  "time offset");
_Static_assert(offsetof(struct venice_hakios_touch, type)   == 8,  "type offset");
_Static_assert(offsetof(struct venice_hakios_touch, finger) == 12, "finger offset");
_Static_assert(offsetof(struct venice_hakios_touch, x)      == 16, "x offset");
_Static_assert(offsetof(struct venice_hakios_touch, y)      == 20, "y offset");

/* ========================================================================== */
/* 4. Host/Kernel Inline Helpers (SPI Framing, Checksum, Report Parsing)      */
/* ========================================================================== */

static inline uint16_t gt9926_rd_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline size_t gt9926_build_spi_read(uint8_t *tx, size_t cap,
                                           uint32_t reg_addr, size_t read_len)
{
	const size_t total = GT9926_SPI_READ_HDR_LEN + read_len;
	if (!tx || read_len == 0u || total > cap) {
		return 0u;
	}
	tx[0] = GT9926_SPI_OP_READ;
	tx[1] = (uint8_t)(reg_addr >> 24);
	tx[2] = (uint8_t)(reg_addr >> 16);
	tx[3] = (uint8_t)(reg_addr >> 8);
	tx[4] = (uint8_t)(reg_addr);
	tx[5] = GT9926_SPI_DUMMY_BYTE;
	tx[6] = GT9926_SPI_DUMMY_BYTE;
	tx[7] = GT9926_SPI_DUMMY_BYTE;
	memset(tx + GT9926_SPI_READ_HDR_LEN, 0, read_len);
	return total;
}

static inline size_t gt9926_build_spi_write(uint8_t *tx, size_t cap,
                                            uint32_t reg_addr,
                                            const uint8_t *data, size_t data_len)
{
	const size_t total = GT9926_SPI_WRITE_HDR_LEN + data_len;
	if (!tx || !data || data_len == 0u || total > cap) {
		return 0u;
	}
	tx[0] = GT9926_SPI_OP_WRITE;
	tx[1] = (uint8_t)(reg_addr >> 24);
	tx[2] = (uint8_t)(reg_addr >> 16);
	tx[3] = (uint8_t)(reg_addr >> 8);
	tx[4] = (uint8_t)(reg_addr);
	memcpy(tx + GT9926_SPI_WRITE_HDR_LEN, data, data_len);
	return total;
}

/* 16-bit LE byte-sum checksum; rejects all-0x00 / all-0xFF floating MISO reads. */
static inline bool gt9926_checksum_ok(const uint8_t *buf, size_t len)
{
	uint32_t sum = 0u;
	bool blank = true;

	if (!buf || len < GT9926_CHECKSUM_LEN + 1u) {
		return false;
	}
	for (size_t i = 0; i < len - GT9926_CHECKSUM_LEN; i++) {
		sum += buf[i];
		blank = blank && (buf[i] == 0x00u || buf[i] == 0xffu);
	}
	if (blank) {
		return false;
	}
	return (uint16_t)sum == gt9926_rd_le16(buf + len - GT9926_CHECKSUM_LEN);
}

/* Overflow-safe 64-bit normalization from raw sensor space [0..max_coord] to [0..65535]. */
static inline uint32_t gt9926_normalize_coord(uint32_t raw, uint32_t max_coord, bool invert)
{
	uint32_t clamped;
	uint32_t norm;

	if (max_coord == 0u) {
		return 0u;
	}
	clamped = raw >= max_coord ? max_coord : raw;
	norm = (uint32_t)(((uint64_t)clamped * (uint64_t)VENICE_HAKIOS_COORD_MAX) / (uint64_t)max_coord);
	return invert ? (VENICE_HAKIOS_COORD_MAX - norm) : norm;
}

struct gt9926_contact {
	uint8_t  id;
	uint8_t  kind; /* 0 = finger; 1, 3 = stylus */
	uint16_t raw_x;
	uint16_t raw_y;
	uint16_t width;
};

struct gt9926_report_parsed {
	uint8_t status;
	uint8_t count;
	struct gt9926_contact contacts[GT9926_MAX_TOUCHES];
};

/* Parse and validate a complete GT9926 touch report buffer (header + 8*count + 2B checksum). */
static inline bool gt9926_parse_report(const uint8_t *buf, size_t len,
                                       struct gt9926_report_parsed *out)
{
	uint8_t count;
	size_t body_len;

	if (!buf || !out || len < GT9926_REPORT_HDR_LEN) {
		return false;
	}
	if (!gt9926_checksum_ok(buf, GT9926_REPORT_HDR_LEN)) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	out->status = buf[0];
	if (!(out->status & GT9926_STATUS_TOUCH)) {
		return true;
	}
	count = (uint8_t)(buf[2] & 0x0fu);
	if (count > GT9926_MAX_TOUCHES) {
		return false;
	}
	if (count > 0u) {
		body_len = (size_t)count * GT9926_POINT_BYTES + GT9926_CHECKSUM_LEN;
		if (len < GT9926_REPORT_HDR_LEN + body_len) {
			return false;
		}
		if (!gt9926_checksum_ok(buf + GT9926_REPORT_HDR_LEN, body_len)) {
			return false;
		}
	}
	uint8_t valid = 0u;
	for (uint8_t i = 0; i < count; i++) {
		const uint8_t *p = buf + GT9926_REPORT_HDR_LEN + (size_t)i * GT9926_POINT_BYTES;
		uint8_t id   = (uint8_t)(p[0] >> 4);
		uint8_t kind = (uint8_t)(p[0] & 0x0fu);
		if (id >= GT9926_MAX_TOUCHES || kind == 1u || kind == 3u) {
			continue;
		}
		out->contacts[valid].id    = id;
		out->contacts[valid].kind  = kind;
		out->contacts[valid].raw_x = gt9926_rd_le16(p + 2);
		out->contacts[valid].raw_y = gt9926_rd_le16(p + 4);
		out->contacts[valid].width = gt9926_rd_le16(p + 6);
		valid++;
	}
	out->count = valid;
	return true;
}

#ifdef __cplusplus
}
#endif

#endif /* VENICE_TOUCH_ABI_H */
