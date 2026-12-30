/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Cirrus Logic CS35L43 Halo Core DSP firmware loader for SM8950 ("venice", M261DB).
 *
 * Strictly opt-in via boot-arg adsp_dsp_fw=1 (default 0: zero reads, zero writes,
 * 100% write-identical to adsp-v59).
 *
 * Every register address, mux selector, region base, readable bound, MPU entry,
 * mailbox command, and control word offset below is verified against:
 *   - Paired vendor cs35l43_dlkm.ko (SHA-256 e6dc3bc5...27c6179)
 *   - ODM /etc/audio/sku_pebble/mixer_paths_pebble_mtp.xml
 *   - Captured Android mixer controls (docs/venice-r1177/android-mixer-*.txt)
 *   - Stock firmware binaries (drivers/xnu-venice-p2-adsp-fw/out/)
 */
#ifndef VENICE_CS35L43_DSP_H
#define VENICE_CS35L43_DSP_H

/* Verified CS35L43 Halo DSP control & mailbox registers (cs35l43_dlkm.ko) */
#define VENICE_CS35L43_DSP_CORE_BASE       0x02b80000u
#define VENICE_CS35L43_REG_HALO_SOFT_RST   0x02b80010u /* HALO_CORE_SOFT_RESET, bit 0 */
#define VENICE_CS35L43_REG_HALO_MPU_BASE   0x02bc3000u /* cs_dsp_halo_configure_mpu */
#define VENICE_CS35L43_REG_MPU_VIO_BASE    0x02bc3100u /* +0x00..+0x14 XM/YM/PM addr/status, cs_dsp_halo_bus_error:0x10260/0x10338 */
#define VENICE_CS35L43_REG_HALO_MPU_LOCK   0x02bc3140u /* 0x5555, 0xaaaa unlock; 0x0 lock */
#define VENICE_CS35L43_REG_HALO_WDT_CTL    0x02bc7000u /* HALO_WDT_CONTROL, bit 0 */
#define VENICE_CS35L43_REG_AHB_DBG0        0x025e2040u /* base_sysinfo=0x025e0000+0x2040, cs_dsp_halo_bus_error:0x102b8 */
#define VENICE_CS35L43_REG_AHB_DBG1        0x025e2044u /* base_sysinfo=0x025e0000+0x2044, cs_dsp_halo_bus_error:0x102f8 */
#define VENICE_CS35L43_PLL_FORCE_EN        0x00010000u /* bit 16 of PLL_CLK_CTRL 0x2c04, cs35l43_dsp_preload_ev:0xeb3c/0xec14 */
#define VENICE_CS35L43_IRQ1_MBOX_MASK      0x80000000u /* bit 31 of IRQ1_MASK1 0x10110, cs35l43_dsp_audio_ev:0xe6c0 */
#define VENICE_CS35L43_IRQ3_MPU_ERR        0x00000040u /* bit 6 of IRQ1_STAT3 0x10018, cs35l43_irq:0x99c/0xe50 */
#define VENICE_CS35L43_REG_MBOX_CMD        0x00013020u
#define VENICE_CS35L43_MBOX_NO_HIBER       0x02000003u /* cs35l43_dsp_preload_ev:ebcc */
#define VENICE_CS35L43_MBOX_PLAY           0x0b000001u /* cs35l43_dsp_audio_ev:e71c */
#define VENICE_CS35L43_MBOX_PAUSE          0x0b000002u /* cs35l43_dsp_audio_ev:e7b4 */

/* Verified DSP1RX1..6 mux registers & DACPCM1_IN selectors (.rodata+0x9928/0x9b68, 0xfb8..0xff4) */
#define VENICE_CS35L43_REG_DSP_RX3_SRC     0x00004c48u /* 0x29 = VBSTMON */
#define VENICE_CS35L43_REG_DSP_RX4_SRC     0x00004c4cu /* 0x19 = IMON */
#define VENICE_CS35L43_REG_DSP_RX5_SRC     0x00004c50u /* 0x18 = VMON */
#define VENICE_CS35L43_REG_DSP_RX6_SRC     0x00004c54u /* 0x28 = VPMON */
#define VENICE_CS35L43_DAC_SRC_ASPRX1      0x08u
#define VENICE_CS35L43_DAC_SRC_DSP         0x36u       /* DSP1TX1 ("DSP") */

/* Verified Halo memory region bases & exclusive upper bounds (cs35l43_readable_reg 0x2fb0..0x3038) */
#define VENICE_CS35L43_REG_XM_PACKED_BASE  0x02000000u /* type 0x11, (base + off*3) & ~3 */
#define VENICE_CS35L43_REG_XM_PACKED_END   0x02005ffdu
#define VENICE_CS35L43_REG_XM_UNPK_BASE    0x02800000u /* type 0x05, base + off*4 */
#define VENICE_CS35L43_REG_XM_UNPK_END     0x02807ffdu
#define VENICE_CS35L43_REG_YM_PACKED_BASE  0x02c00000u /* type 0x12, (base + off*3) & ~3 */
#define VENICE_CS35L43_REG_YM_PACKED_END   0x02c017f1u
#define VENICE_CS35L43_REG_YM_UNPK_BASE    0x03400000u /* type 0x06, base + off*4 */
#define VENICE_CS35L43_REG_YM_UNPK_END     0x03401ff5u
#define VENICE_CS35L43_REG_PM_PACKED_BASE  0x03800000u /* type 0x10, base + off*5 */
#define VENICE_CS35L43_REG_PM_PACKED_END   0x03804fe9u

/* Verified firmware & algorithm IDs + control registers from cs35l43-dsp1-spk-prot.wmfw */
#define VENICE_CS35L43_FW_ID_PROT          0x001820d6u /* FIRMWARE_PLAYBACK */
#define VENICE_CS35L43_FW_XM_BASE          0x000003eau
#define VENICE_CS35L43_FW_XM_SIZE          0x00000016u
#define VENICE_CS35L43_ALG_AUDIO_SYSTEM    0x0005f212u /* xm_base=0x040c, AUDIO_STATE @ +0x0b */
#define VENICE_CS35L43_ALG_AUDIO_SYS_EXT   0x0005f224u /* xm_base=0x0479, ALLOW_ACT_BOOT @ +0x1e */
#define VENICE_CS35L43_HALO_STATE_OFF      0x00000000u
#define VENICE_CS35L43_CLOCK_OK_OFF        0x0au
#define VENICE_CS35L43_AUDIO_STATE_OFF     0x0000000bu
#define VENICE_CS35L43_LAST_CMD_OFF        0x0cu
#define VENICE_CS35L43_FW_ERR_OFF          0x10u
#define VENICE_CS35L43_ALLOW_ACT_BOOT_OFF  0x0000001eu
#define VENICE_CS35L43_HALO_STATE_RUNNING  0x00000002u /* android-mixer-297-340.txt:336 */
#define VENICE_CS35L43_AUDIO_STATE_OK_MASK 0x000000c6u /* cs35l43_dsp_audio_ev:e79c (states 1,2,6,7) */
#define VENICE_CS35L43_HALO_END_SENTINEL   0x00bedeadu
#define VENICE_CS35L43_HALO_POLL_ROUNDS    50u
#define VENICE_CS35L43_DSP_CHUNK_MAX       60u         /* lcm(3,4,5): aligned to reg/XM/YM/PM; 4+60=64B (16 FIFO words, zero mid-TX refills) */
#define VENICE_CS35L43_DSP_MAX_ALGS        64u

#define VENICE_CS35L43_FW_COUNT            5u
#define VENICE_CS35L43_WMFW_HDR_LEN        40u
#define VENICE_CS35L43_WMDR_HDR_LEN        16u
#define VENICE_CS35L43_WMDR_API_VER        0x01072001u
#define VENICE_CS35L43_WMDR_CORE_VER       0x04030000u

#ifdef __clang__
#define VENICE_CS35_COLD __attribute__((noinline, minsize))
#else
#define VENICE_CS35_COLD __attribute__((noinline))
#endif

/* Pure-C SHA-256 (adapted from public-domain musl 1.2.5 crypt_sha256.c; zero FP/SIMD, zero dc_zva) */
struct venice_cs35_sha256 {
	uint64_t len;
	uint32_t h[8];
	uint8_t buf[64];
};

static inline uint32_t
venice_cs35_ror32(uint32_t n, unsigned k)
{
	return (n >> k) | (n << (32u - k));
}

static VENICE_CS35_COLD void
venice_cs35_sha256_block(struct venice_cs35_sha256 *s, const uint8_t *buf)
{
	static const uint32_t K[64] = {
		0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
		0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
		0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
		0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
		0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
		0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
		0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
		0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
	};
	uint32_t W[64];
	uint32_t a, b, c, d, e, f, g, h;
	for (unsigned i = 0u; i < 16u; i++) {
		W[i] = ((uint32_t)buf[4u * i] << 24) | ((uint32_t)buf[4u * i + 1u] << 16) |
		    ((uint32_t)buf[4u * i + 2u] << 8) | (uint32_t)buf[4u * i + 3u];
	}
	for (unsigned i = 16u; i < 64u; i++) {
		uint32_t r1 = venice_cs35_ror32(W[i - 2u], 17u) ^ venice_cs35_ror32(W[i - 2u], 19u) ^ (W[i - 2u] >> 10);
		uint32_t r0 = venice_cs35_ror32(W[i - 15u], 7u) ^ venice_cs35_ror32(W[i - 15u], 18u) ^ (W[i - 15u] >> 3);
		W[i] = r1 + W[i - 7u] + r0 + W[i - 16u];
	}
	a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
	e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
	for (unsigned i = 0u; i < 64u; i++) {
		uint32_t s1 = venice_cs35_ror32(e, 6u) ^ venice_cs35_ror32(e, 11u) ^ venice_cs35_ror32(e, 25u);
		uint32_t ch = g ^ (e & (f ^ g));
		uint32_t t1 = h + s1 + ch + K[i] + W[i];
		uint32_t s0 = venice_cs35_ror32(a, 2u) ^ venice_cs35_ror32(a, 13u) ^ venice_cs35_ror32(a, 22u);
		uint32_t maj = (a & b) | (c & (a | b));
		uint32_t t2 = s0 + maj;
		h = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
	}
	s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
	s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static VENICE_CS35_COLD void
venice_cs35_sha256_bytes(const uint8_t *data, uint64_t len, uint8_t out[32])
{
	struct venice_cs35_sha256 s;
	s.len = len;
	s.h[0] = 0x6a09e667u; s.h[1] = 0xbb67ae85u; s.h[2] = 0x3c6ef372u; s.h[3] = 0xa54ff53au;
	s.h[4] = 0x510e527fu; s.h[5] = 0x9b05688cu; s.h[6] = 0x1f83d9abu; s.h[7] = 0x5be0cd19u;

	uint64_t off = 0u;
	while (len - off >= 64u) {
		venice_cs35_sha256_block(&s, data + off);
		off += 64u;
	}
	uint64_t rem = len - off;
	for (uint64_t i = 0u; i < rem; i++) s.buf[i] = data[off + i];
	uint64_t r = rem;
	s.buf[r++] = 0x80u;
	if (r > 56u) {
		while (r < 64u) s.buf[r++] = 0u;
		venice_cs35_sha256_block(&s, s.buf);
		r = 0u;
	}
	while (r < 56u) s.buf[r++] = 0u;
	uint64_t bits = s.len * 8u;
	for (unsigned i = 0u; i < 8u; i++) {
		s.buf[56u + i] = (uint8_t)(bits >> (56u - 8u * i));
	}
	venice_cs35_sha256_block(&s, s.buf);
	for (unsigned i = 0u; i < 8u; i++) {
		out[4u * i]      = (uint8_t)(s.h[i] >> 24);
		out[4u * i + 1u] = (uint8_t)(s.h[i] >> 16);
		out[4u * i + 2u] = (uint8_t)(s.h[i] >> 8);
		out[4u * i + 3u] = (uint8_t)(s.h[i]);
	}
}

static VENICE_CS35_COLD bool
venice_cs35_sha256_match(const uint8_t *data, uint64_t len, const uint8_t expected[32])
{
	uint8_t got[32];
	uint8_t diff = 0u;
	venice_cs35_sha256_bytes(data, len, got);
	for (unsigned i = 0u; i < 32u; i++) diff |= (uint8_t)(got[i] ^ expected[i]);
	return diff == 0u;
}

static inline uint16_t
venice_cs35_le16(const uint8_t *p)
{
	return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static inline uint32_t
venice_cs35_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

struct venice_cs35_fw_spec {
	const char *name;
	uint32_t size;
	uint8_t sha256[32];
};

static const struct venice_cs35_fw_spec venice_cs35_fw_specs[VENICE_CS35L43_FW_COUNT] = {
	{
		"cs35l43-dsp1-spk-prot.wmfw", 46748u,
		{ 0xda, 0xf8, 0x2b, 0x45, 0x2d, 0xc2, 0x4f, 0x6b, 0x44, 0x26, 0xee, 0x76, 0x9f, 0x94, 0xbd, 0x14,
		  0x59, 0x8f, 0xf5, 0x66, 0x83, 0x48, 0xf4, 0x66, 0xc7, 0x68, 0xa8, 0x02, 0x54, 0x74, 0x63, 0x9b }
	},
	{
		"T-cs35l43-dsp1-spk-prot.bin", 13444u,
		{ 0xbb, 0xec, 0x7a, 0x93, 0xb9, 0xa5, 0xbe, 0x59, 0xf2, 0x56, 0xb7, 0xd9, 0xb8, 0xb2, 0xe8, 0x34,
		  0xf3, 0x21, 0x32, 0x4f, 0x2b, 0xeb, 0x3b, 0xb9, 0xca, 0x3b, 0x87, 0x64, 0x0d, 0xe0, 0x88, 0x60 }
	},
	{
		"B-cs35l43-dsp1-spk-prot.bin", 13452u,
		{ 0x76, 0x0e, 0xa3, 0x04, 0x2b, 0xa0, 0x3f, 0xdd, 0x37, 0xfe, 0x3c, 0x72, 0xb3, 0xe0, 0x2c, 0xfc,
		  0xa6, 0x7b, 0x6c, 0xcd, 0x0a, 0xfd, 0x52, 0xed, 0x99, 0xd4, 0x0a, 0x1c, 0x66, 0x0b, 0x9a, 0x4d }
	},
	{
		"T-cs35l43-delta-music-spk-prot.bin", 5032u,
		{ 0x0c, 0xb4, 0xbd, 0xc5, 0xc3, 0xf5, 0x38, 0xe8, 0x16, 0x31, 0xaf, 0xc2, 0x52, 0xed, 0x11, 0x86,
		  0x81, 0x38, 0xb0, 0x75, 0xf5, 0xb3, 0xd7, 0xa1, 0x86, 0x13, 0xce, 0x31, 0x21, 0x23, 0xac, 0xdf }
	},
	{
		"B-cs35l43-delta-music-spk-prot.bin", 4716u,
		{ 0x25, 0x05, 0x86, 0xaf, 0xb4, 0x3a, 0x31, 0x34, 0x5f, 0xb0, 0xf7, 0xbc, 0x9b, 0x63, 0x2a, 0xdd,
		  0xb8, 0xc6, 0xac, 0xe8, 0x7d, 0xef, 0xd5, 0x69, 0xae, 0x18, 0x5a, 0x5e, 0xd4, 0xc1, 0x72, 0x56 }
	},
};

struct venice_cs35_alg_entry {
	uint32_t id;
	uint32_t xm_base;
	uint32_t xm_size;
	uint32_t ym_base;
	uint32_t ym_size;
};

struct venice_cs35_dsp_ctx {
	uint32_t alg_count;
	uint32_t halo_state_reg;
	uint32_t clock_ok_reg;
	uint32_t audio_state_reg;
	uint32_t last_cmd_reg;
	uint32_t fw_err_reg;
	uint32_t allow_act_boot_reg;
	struct venice_cs35_alg_entry algs[VENICE_CS35L43_DSP_MAX_ALGS];
	uint32_t wmfw_blocks;
	uint32_t wmdr_blocks[4];
};

static struct venice_cs35_dsp_ctx v_cs35_dsp;

static bool
venice_cs35_region_bounds(uint32_t rtype, uint32_t *base_out, uint32_t *end_excl_out)
{
	switch (rtype) {
	case 0x05u: *base_out = VENICE_CS35L43_REG_XM_UNPK_BASE;   *end_excl_out = VENICE_CS35L43_REG_XM_UNPK_END;   return true;
	case 0x06u: *base_out = VENICE_CS35L43_REG_YM_UNPK_BASE;   *end_excl_out = VENICE_CS35L43_REG_YM_UNPK_END;   return true;
	case 0x10u: *base_out = VENICE_CS35L43_REG_PM_PACKED_BASE; *end_excl_out = VENICE_CS35L43_REG_PM_PACKED_END; return true;
	case 0x11u: *base_out = VENICE_CS35L43_REG_XM_PACKED_BASE; *end_excl_out = VENICE_CS35L43_REG_XM_PACKED_END; return true;
	case 0x12u: *base_out = VENICE_CS35L43_REG_YM_PACKED_BASE; *end_excl_out = VENICE_CS35L43_REG_YM_PACKED_END; return true;
	default: return false;
	}
}

/* Exact cs_dsp_halo_region_to_reg (cs35l43_dlkm.ko 0xb044..0xb0a0) */
static VENICE_CS35_COLD bool
venice_cs35_region_to_reg(uint32_t rtype, uint32_t word_off, uint32_t *reg_out, uint32_t *end_excl_out)
{
	uint32_t base = 0u, end_excl = 0u;
	if (!venice_cs35_region_bounds(rtype, &base, &end_excl) || word_off > 0x00ffffffu) {
		return false;
	}
	uint32_t delta = 0u;
	if (rtype == 0x05u || rtype == 0x06u) {
		delta = word_off << 2;
	} else if (rtype == 0x11u || rtype == 0x12u) {
		delta = word_off * 3u;
	} else {
		delta = word_off * 5u;
	}
	uint32_t addr = base + delta;
	if (rtype == 0x11u || rtype == 0x12u) {
		addr &= ~3u;
	}
	if (addr < base || addr >= end_excl) {
		return false;
	}
	*reg_out = addr;
	*end_excl_out = end_excl;
	return true;
}

static bool
venice_cs35_span_ok(uint32_t addr, uint32_t len, uint32_t base, uint32_t end_excl)
{
	if (len == 0u || (addr & 3u) != 0u || (len & 3u) != 0u) {
		return false;
	}
	if (addr < base || addr >= end_excl || len > (end_excl - addr) + 3u) {
		return false;
	}
	return (addr + (len - 4u)) < end_excl;
}

/* Decode 4x 24-bit Halo XM_PACKED words from 12 bytes (verified against XM0 & 0x00bedead sentinel) */
static void
venice_cs35_unpack_xm4(const uint8_t b[12], uint32_t w[4])
{
	w[0] = ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | (uint32_t)b[3];
	w[1] = ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 8) | (uint32_t)b[0];
	w[2] = ((uint32_t)b[11] << 16) | ((uint32_t)b[4] << 8) | (uint32_t)b[5];
	w[3] = ((uint32_t)b[8] << 16) | ((uint32_t)b[9] << 8) | (uint32_t)b[10];
}

static const struct venice_cs35_alg_entry *
venice_cs35_find_alg(const struct venice_cs35_dsp_ctx *ctx, uint32_t id)
{
	for (uint32_t i = 0u; i < ctx->alg_count; i++) {
		if (ctx->algs[i].id == id) return &ctx->algs[i];
	}
	return NULL;
}

static VENICE_CS35_COLD bool
venice_cs35_parse_xm0(const uint8_t *xm0, uint32_t len, struct venice_cs35_dsp_ctx *ctx)
{
	uint32_t words[172];
	if (len != 516u) {
		return false;
	}
	for (uint32_t k = 0u; k < 43u; k++) {
		venice_cs35_unpack_xm4(xm0 + k * 12u, &words[k * 4u]);
	}
	if (words[3] != VENICE_CS35L43_FW_ID_PROT ||
	    words[5] != VENICE_CS35L43_FW_XM_BASE ||
	    words[6] != VENICE_CS35L43_FW_XM_SIZE) {
		return false;
	}
	uint32_t n_algs = words[9];
	if (n_algs == 0u || n_algs > VENICE_CS35L43_DSP_MAX_ALGS || (10u + n_algs * 6u + 1u) >= 172u) {
		return false;
	}
	if (words[10u + n_algs * 6u] != VENICE_CS35L43_HALO_END_SENTINEL) {
		return false;
	}
	ctx->alg_count = n_algs;
	for (uint32_t i = 0u; i < n_algs; i++) {
		uint32_t o = 10u + i * 6u;
		ctx->algs[i].id = words[o];
		ctx->algs[i].xm_base = words[o + 2u];
		ctx->algs[i].xm_size = words[o + 3u];
		ctx->algs[i].ym_base = words[o + 4u];
		ctx->algs[i].ym_size = words[o + 5u];
	}
	const struct venice_cs35_alg_entry *as = venice_cs35_find_alg(ctx, VENICE_CS35L43_ALG_AUDIO_SYSTEM);
	const struct venice_cs35_alg_entry *ae = venice_cs35_find_alg(ctx, VENICE_CS35L43_ALG_AUDIO_SYS_EXT);
	if (as == NULL || ae == NULL ||
	    VENICE_CS35L43_CLOCK_OK_OFF >= as->xm_size ||
	    VENICE_CS35L43_AUDIO_STATE_OFF >= as->xm_size ||
	    VENICE_CS35L43_LAST_CMD_OFF >= as->xm_size ||
	    VENICE_CS35L43_FW_ERR_OFF >= as->xm_size ||
	    VENICE_CS35L43_ALLOW_ACT_BOOT_OFF >= ae->xm_size) {
		return false;
	}
	ctx->halo_state_reg = VENICE_CS35L43_REG_XM_UNPK_BASE + ((words[5] + VENICE_CS35L43_HALO_STATE_OFF) << 2);
	ctx->clock_ok_reg = VENICE_CS35L43_REG_XM_UNPK_BASE + ((as->xm_base + VENICE_CS35L43_CLOCK_OK_OFF) << 2);
	ctx->audio_state_reg = VENICE_CS35L43_REG_XM_UNPK_BASE + ((as->xm_base + VENICE_CS35L43_AUDIO_STATE_OFF) << 2);
	ctx->last_cmd_reg = VENICE_CS35L43_REG_XM_UNPK_BASE + ((as->xm_base + VENICE_CS35L43_LAST_CMD_OFF) << 2);
	ctx->fw_err_reg = VENICE_CS35L43_REG_XM_UNPK_BASE + ((as->xm_base + VENICE_CS35L43_FW_ERR_OFF) << 2);
	ctx->allow_act_boot_reg = VENICE_CS35L43_REG_XM_UNPK_BASE + ((ae->xm_base + VENICE_CS35L43_ALLOW_ACT_BOOT_OFF) << 2);
	return ctx->halo_state_reg < VENICE_CS35L43_REG_XM_UNPK_END &&
	    ctx->clock_ok_reg < VENICE_CS35L43_REG_XM_UNPK_END &&
	    ctx->audio_state_reg < VENICE_CS35L43_REG_XM_UNPK_END &&
	    ctx->last_cmd_reg < VENICE_CS35L43_REG_XM_UNPK_END &&
	    ctx->fw_err_reg < VENICE_CS35L43_REG_XM_UNPK_END &&
	    ctx->allow_act_boot_reg < VENICE_CS35L43_REG_XM_UNPK_END;
}

static VENICE_CS35_COLD bool
venice_cs35_validate_wmfw(const uint8_t *data, uint32_t len, struct venice_cs35_dsp_ctx *ctx)
{
	if (data == NULL || len < VENICE_CS35L43_WMFW_HDR_LEN) {
		return false;
	}
	if (memcmp(data, "WMFW", 4u) != 0) {
		return false;
	}
	uint32_t hdr_len = venice_cs35_le32(data + 4u);
	uint8_t core = data[10];
	uint8_t ver = data[11];
	if (hdr_len != VENICE_CS35L43_WMFW_HDR_LEN || hdr_len > len || core != 0x04u || ver != 3u) {
		return false;
	}
	uint32_t pos = hdr_len;
	uint32_t mem_blocks = 0u;
	bool saw_xm0 = false;
	while (pos < len) {
		if (len - pos < 8u) return false;
		uint32_t w0 = venice_cs35_le32(data + pos);
		uint32_t rlen = venice_cs35_le32(data + pos + 4u);
		if (rlen > len - pos - 8u) return false;
		uint32_t rtype = (w0 >> 24) & 0xffu;
		uint32_t roff = w0 & 0x00ffffffu;
		const uint8_t *pay = data + pos + 8u;
		if (rtype == 0xffu || rtype == 0xf2u) {
			/* INFO / algorithm descriptor metadata: validated as in-bounds, not written */
		} else {
			uint32_t reg = 0u, base = 0u, end_excl = 0u;
			if (!venice_cs35_region_bounds(rtype, &base, &end_excl) ||
			    !venice_cs35_region_to_reg(rtype, roff, &reg, &end_excl) ||
			    !venice_cs35_span_ok(reg, rlen, base, end_excl)) {
				return false;
			}
			if ((rtype == 0x11u || rtype == 0x12u) && (rlen % 12u) != 0u) return false;
			if (rtype == 0x10u && (rlen % 20u) != 0u) return false;
			if (rtype == 0x11u && roff == 0u) {
				if (!venice_cs35_parse_xm0(pay, rlen, ctx)) return false;
				saw_xm0 = true;
			}
			mem_blocks++;
		}
		pos += 8u + rlen;
	}
	if (pos != len || !saw_xm0 || mem_blocks == 0u) {
		return false;
	}
	ctx->wmfw_blocks = mem_blocks;
	return true;
}

static VENICE_CS35_COLD bool
venice_cs35_validate_wmdr(const uint8_t *data, uint32_t len, const struct venice_cs35_dsp_ctx *ctx, uint32_t *blocks_out)
{
	if (data == NULL || len < VENICE_CS35L43_WMDR_HDR_LEN) {
		return false;
	}
	if (memcmp(data, "WMDR", 4u) != 0) {
		return false;
	}
	uint32_t hdr_len = venice_cs35_le32(data + 4u);
	uint32_t api_ver = venice_cs35_le32(data + 8u);
	uint32_t core_ver = venice_cs35_le32(data + 12u);
	if (hdr_len != VENICE_CS35L43_WMDR_HDR_LEN || hdr_len > len ||
	    api_ver != VENICE_CS35L43_WMDR_API_VER || core_ver != VENICE_CS35L43_WMDR_CORE_VER) {
		return false;
	}
	uint32_t pos = hdr_len;
	uint32_t mem_blocks = 0u;
	while (pos < len) {
		if (len - pos < 20u) return false;
		uint32_t off_b = venice_cs35_le16(data + pos);
		uint32_t rtype = venice_cs35_le16(data + pos + 2u);
		uint32_t alg_id = venice_cs35_le32(data + pos + 4u);
		uint32_t rlen = venice_cs35_le32(data + pos + 16u);
		if (rlen > len - pos - 20u) return false;
		uint32_t padded = (rlen + 3u) & ~3u;
		if (padded < rlen || padded > len - pos - 20u) return false;
		for (uint32_t p = rlen; p < padded; p++) {
			if (data[pos + 20u + p] != 0u) return false;
		}
		if (rtype == 0xfe00u || rtype == 0xff00u || rtype == 0xfc00u) {
			/* NAME / INFO / JSON metadata block: not written */
		} else if (rtype == 0x05u || rtype == 0x06u || rtype == 0x11u || rtype == 0x12u) {
			const struct venice_cs35_alg_entry *alg = venice_cs35_find_alg(ctx, alg_id);
			uint32_t reg_base = 0u, reg_hdr = 0u, end_excl = 0u;
			if (alg == NULL || !venice_cs35_region_bounds(rtype, &reg_hdr, &end_excl)) {
				return false;
			}
			uint32_t abase = (rtype == 0x05u || rtype == 0x11u) ? alg->xm_base : alg->ym_base;
			uint32_t asize = (rtype == 0x05u || rtype == 0x11u) ? alg->xm_size : alg->ym_size;
			uint32_t max_bytes = (rtype == 0x05u || rtype == 0x06u) ? (asize * 4u) : (asize * 3u);
			if (asize == 0u || off_b > max_bytes || rlen > max_bytes - off_b) {
				return false;
			}
			if (!venice_cs35_region_to_reg(rtype, abase, &reg_base, &end_excl)) {
				return false;
			}
			if (off_b > end_excl - reg_base) return false;
			uint32_t reg = reg_base + off_b;
			if (!venice_cs35_span_ok(reg, rlen, reg_hdr, end_excl)) {
				return false;
			}
			mem_blocks++;
		} else {
			return false;
		}
		pos += 20u + padded;
	}
	if (pos != len || mem_blocks == 0u) {
		return false;
	}
	*blocks_out = mem_blocks;
	return true;
}

#ifndef VENICE_CS35L43_DSP_PARSE_ONLY

static VENICE_CS35_COLD const char *
venice_cs35_write_chunked(struct venice_adsp_i2c3_session *s, uint8_t addr, uint32_t reg,
    const uint8_t *data, uint32_t len)
{
	uint8_t frame[4u + VENICE_CS35L43_DSP_CHUNK_MAX];
	if (s->use_bb || (reg & 3u) != 0u || (len & 3u) != 0u) {
		return "bad_arg";
	}
	uint32_t off = 0u;
	while (off < len) {
		uint32_t chunk = len - off;
		if (chunk > VENICE_CS35L43_DSP_CHUNK_MAX) {
			chunk = VENICE_CS35L43_DSP_CHUNK_MAX;
		}
		uint32_t r = reg + off;
		frame[0] = (uint8_t)(r >> 24);
		frame[1] = (uint8_t)(r >> 16);
		frame[2] = (uint8_t)(r >> 8);
		frame[3] = (uint8_t)(r & 0xffu);
		memcpy(frame + 4u, data + off, chunk);
		struct hakios_geni_i2c_msg msg = { addr, false, frame, 4u + chunk };
		const char *err = hakios_geni_i2c_transfer(&s->i2c, &msg, 1u);
		if (err != NULL) {
			return "i2c_wr";
		}
		off += chunk;
	}
	return NULL;
}

static VENICE_CS35_COLD const char *
venice_cs35_upload_wmfw(struct venice_adsp_i2c3_session *s, uint8_t addr, const uint8_t *data, uint32_t len)
{
	uint32_t pos = venice_cs35_le32(data + 4u);
	while (pos < len) {
		uint32_t w0 = venice_cs35_le32(data + pos);
		uint32_t rlen = venice_cs35_le32(data + pos + 4u);
		uint32_t rtype = (w0 >> 24) & 0xffu;
		uint32_t roff = w0 & 0x00ffffffu;
		if (rtype != 0xffu && rtype != 0xf2u) {
			uint32_t reg = 0u, end_excl = 0u;
			if (!venice_cs35_region_to_reg(rtype, roff, &reg, &end_excl)) return "wmfw_reg";
			const char *err = venice_cs35_write_chunked(s, addr, reg, data + pos + 8u, rlen);
			if (err != NULL) return err;
		}
		pos += 8u + rlen;
	}
	return NULL;
}

static VENICE_CS35_COLD const char *
venice_cs35_upload_wmdr(struct venice_adsp_i2c3_session *s, uint8_t addr,
    const uint8_t *data, uint32_t len, const struct venice_cs35_dsp_ctx *ctx)
{
	uint32_t pos = venice_cs35_le32(data + 4u);
	while (pos < len) {
		uint32_t off_b = venice_cs35_le16(data + pos);
		uint32_t rtype = venice_cs35_le16(data + pos + 2u);
		uint32_t alg_id = venice_cs35_le32(data + pos + 4u);
		uint32_t rlen = venice_cs35_le32(data + pos + 16u);
		uint32_t padded = (rlen + 3u) & ~3u;
		if (rtype == 0x05u || rtype == 0x06u || rtype == 0x11u || rtype == 0x12u) {
			const struct venice_cs35_alg_entry *alg = venice_cs35_find_alg(ctx, alg_id);
			uint32_t reg_base = 0u, end_excl = 0u;
			if (alg == NULL) return "wmdr_alg";
			uint32_t abase = (rtype == 0x05u || rtype == 0x11u) ? alg->xm_base : alg->ym_base;
			if (!venice_cs35_region_to_reg(rtype, abase, &reg_base, &end_excl)) return "wmdr_reg";
			const char *err = venice_cs35_write_chunked(s, addr, reg_base + off_b, data + pos + 20u, rlen);
			if (err != NULL) return err;
		}
		pos += 20u + padded;
	}
	return NULL;
}

/* Pause Halo DSP without asserting HALO_SOFT_RST (matches cs35l43_error_work:0x208; preserves HALO_CORE_CTL bit 7). */
static VENICE_CS35_COLD bool
venice_cs35_halo_pause_preserve_b7(struct venice_adsp_i2c3_session *s, uint8_t addr, uint32_t *core_rb_out)
{
	bool ok = true;
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_HALO_WDT_CTL, 0x1u, 0x0u) != NULL) ok = false;
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_HALO_CORE_CTL, 0x1u, 0x0u) != NULL) ok = false;
	sleep_ms(1);
	if (core_rb_out != NULL) {
		uint32_t core = 0xffffffffu;
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, &core) != NULL) ok = false;
		*core_rb_out = core;
	}
	return ok;
}

static VENICE_CS35_COLD bool
venice_cs35_halo_halt_one(struct venice_adsp_i2c3_session *s, uint8_t addr, bool send_pause, uint32_t *core_rb_out)
{
	bool ok = true;
	if (send_pause) {
		(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_MBOX_CMD, VENICE_CS35L43_MBOX_PAUSE);
		sleep_ms(2);
	}
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_HALO_WDT_CTL, 0x1u, 0x0u) != NULL) ok = false;
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_HALO_CORE_CTL, 0x1u, 0x0u) != NULL) ok = false;
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_HALO_SOFT_RST, 0x1u, 0x1u) != NULL) ok = false;
	sleep_ms(1);
	if (core_rb_out != NULL) {
		uint32_t core = 0xffffffffu;
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, &core) != NULL) ok = false;
		*core_rb_out = core;
	}
	return ok;
}

/* Exact 23-entry cs_dsp_halo_configure_mpu sequence (cs35l43_dlkm.ko 0xb244..0xb380, lock_regions=0xffffffff) */
static VENICE_CS35_COLD const char *
venice_cs35_halo_configure_mpu(struct venice_adsp_i2c3_session *s, uint8_t addr)
{
	static const uint8_t mpu_offs[20] = {
		0x00u, 0x04u, 0x08u, 0x0cu, 0x14u, 0x18u, 0x1cu, 0x20u, 0x24u, 0x2cu,
		0x30u, 0x34u, 0x38u, 0x3cu, 0x44u, 0x48u, 0x4cu, 0x50u, 0x54u, 0x5cu
	};
	static const uint8_t vio_sts_offs[3] = { 0x04u, 0x0cu, 0x14u };
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_HALO_MPU_LOCK, 0x5555u) != NULL ||
	    venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_HALO_MPU_LOCK, 0xaaaau) != NULL) {
		return "mpu_ulck";
	}
	for (uint32_t i = 0u; i < 20u; i++) {
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_MPU_BASE + mpu_offs[i], 0xffffffffu) != NULL) {
			return "mpu_wr";
		}
	}
	/* Clear any stale latched MPU_XM/YM/PM_VIO_STATUS while MPU lock is open (cs35l43_error_work:0x308..0x38c). */
	for (uint32_t i = 0u; i < 3u; i++) {
		uint32_t reg = VENICE_CS35L43_REG_MPU_VIO_BASE + vio_sts_offs[i];
		uint32_t vio = 0u;
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, reg, &vio) == NULL &&
		    vio != 0u && vio != 0xffffffffu) {
			(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, reg, vio);
		}
	}
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_HALO_MPU_LOCK, 0x0u) != NULL) {
		return "mpu_lck";
	}
	return NULL;
}

static VENICE_CS35_COLD const char *
venice_cs35_set_dsp_rx_mux(struct venice_adsp_i2c3_session *s, uint8_t addr, bool defer_rx2)
{
	static const uint8_t rx_vals[6] = {
		0x08u, /* DSP1RX1: ASPRX1 (android-mixer-idle.txt) */
		VENICE_CS35L43_DAC_SRC_ASPRX1, /* DSP1RX2: ASPRX1 */
		0x29u, /* DSP1RX3: VBSTMON (cs35l43_dsp_init:0xfc0) */
		0x19u, /* DSP1RX4: IMON    (cs35l43_dsp_init:0xfd0) */
		0x18u, /* DSP1RX5: VMON    (cs35l43_dsp_init:0xfe0) */
		0x28u, /* DSP1RX6: VPMON   (cs35l43_dsp_init:0xff0) */
	};
	for (uint32_t i = 0u; i < 6u; i++) {
		if (defer_rx2 && i == 1u) continue;
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_DSP_RX1_SRC + i * 4u, rx_vals[i]) != NULL) {
			return "rx_mux";
		}
	}
	return NULL;
}

static VENICE_CS35_COLD const char *
venice_cs35_verify_wmfw_rb(struct venice_adsp_i2c3_session *s, uint32_t side, uint8_t addr,
    const uint8_t *data, uint32_t len)
{
	if (data == NULL || len < VENICE_CS35L43_WMFW_HDR_LEN) {
		return "rb_blk";
	}
	uint32_t pos = venice_cs35_le32(data + 4u);
	if (pos < VENICE_CS35L43_WMFW_HDR_LEN || pos > len) {
		return "rb_blk";
	}
	const uint8_t *xm0 = NULL, *pm = NULL;
	uint32_t xm0_len = 0u, pm_len = 0u;
	while (pos < len) {
		if (len - pos < 8u) return "rb_blk";
		uint32_t w0 = venice_cs35_le32(data + pos);
		uint32_t rlen = venice_cs35_le32(data + pos + 4u);
		if (rlen > len - pos - 8u) return "rb_blk";
		uint32_t rtype = (w0 >> 24) & 0xffu;
		uint32_t roff = w0 & 0x00ffffffu;
		if (rtype == 0x11u && roff == 0u && xm0 == NULL) {
			xm0 = data + pos + 8u;
			xm0_len = rlen;
		} else if (rtype == 0x10u && roff == 0u && pm == NULL) {
			pm = data + pos + 8u;
			pm_len = rlen;
		}
		pos += 8u + rlen;
	}
	if (xm0 == NULL || xm0_len < 0x40u || (xm0_len & 3u) != 0u ||
	    pm == NULL || pm_len < 0x40u || (pm_len & 3u) != 0u) {
		return "rb_blk";
	}
	const uint32_t regs[6] = {
		VENICE_CS35L43_REG_XM_PACKED_BASE + 0x00u,
		VENICE_CS35L43_REG_XM_PACKED_BASE + 0x3cu,
		VENICE_CS35L43_REG_XM_PACKED_BASE + (xm0_len - 4u),
		VENICE_CS35L43_REG_PM_PACKED_BASE + 0x00u,
		VENICE_CS35L43_REG_PM_PACKED_BASE + 0x3cu,
		VENICE_CS35L43_REG_PM_PACKED_BASE + (pm_len - 4u),
	};
	const uint8_t *srcs[6] = {
		xm0 + 0x00u,
		xm0 + 0x3cu,
		xm0 + (xm0_len - 4u),
		pm + 0x00u,
		pm + 0x3cu,
		pm + (pm_len - 4u),
	};
	uint32_t ok = 0u, bad = 0u;
	uint32_t show_idx = 5u, show_r = 0u, show_exp = 0u, show_got = 0u;
	for (uint32_t i = 0u; i < 6u; i++) {
		const uint8_t *p = srcs[i];
		uint32_t exp = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		    ((uint32_t)p[2] << 8) | (uint32_t)p[3];
		uint32_t got = 0xffffffffu;
		const char *re = venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, regs[i], &got);
		if (re != NULL) got = 0xffffffffu;
		if (re == NULL && got == exp) {
			ok++;
			if (bad == 0u) {
				show_idx = i;
				show_r = regs[i];
				show_exp = exp;
				show_got = got;
			}
		} else {
			if (bad == 0u) {
				show_idx = i;
				show_r = regs[i];
				show_exp = exp;
				show_got = got;
			}
			bad++;
		}
	}
	tell("VENICE-ADSP-DSP-RB: s=%u ok=%u bad=%u idx=%u r=0x%x exp=0x%x got=0x%x\n",
	    side, ok, bad, show_idx, show_r, show_exp, show_got);
	return (bad == 0u) ? NULL : "rb_bad";
}

static VENICE_CS35_COLD void
venice_cs35_emit_cp(uint32_t side, const uint32_t i3[6], const uint32_t ctl[4],
    uint32_t mpu0, uint32_t rst)
{
	tell("VENICE-ADSP-DSP-CP: s=%u i3=%x/%x/%x/%x/%x/%x ctl=%x/%x/%x/%x mpu0=%x rst=%x\n",
	    side, i3[0], i3[1], i3[2], i3[3], i3[4], i3[5],
	    ctl[0], ctl[1], ctl[2], ctl[3], mpu0, rst);
}

static VENICE_CS35_COLD const char *
venice_cs35_halo_preload_boot(struct venice_adsp_i2c3_session *s, uint8_t addr,
    const struct venice_cs35_dsp_ctx *ctx, bool *started_out, uint32_t *st_out,
    uint32_t *i3_3_out, uint32_t *ctl_2_out, uint32_t *i3_4_out, uint32_t *ctl_3_out,
    uint32_t *i3_5_out, uint32_t *mpu0_out, uint32_t *rst_out)
{
	*st_out = 0xffffffffu;
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr, VENICE_CS35L43_REG_PWRMGT_CTL, 0x2u) != NULL) {
		return "pwrmgt";
	}
	const char *mpu_err = venice_cs35_halo_configure_mpu(s, addr);
	if (mpu_err != NULL) return mpu_err;
	if (mpu0_out != NULL) {
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_MPU_BASE, mpu0_out) != NULL) *mpu0_out = 0xffffffffu;
	}
	if (rst_out != NULL) {
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_SOFT_RST, rst_out) != NULL) *rst_out = 0xffffffffu;
	}
	if (i3_3_out != NULL) {
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_STAT3, i3_3_out) != NULL) *i3_3_out = 0xffffffffu;
	}
	if (ctl_2_out != NULL) {
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, ctl_2_out) != NULL) *ctl_2_out = 0xffffffffu;
	}
	/* Exact cs_dsp_halo_start_core (cs35l43_dlkm.ko 0xb3b0..0xb424) */
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_HALO_CORE_CTL, 0x201u, 0x201u) != NULL ||
	    venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_HALO_CORE_CTL, 0x200u, 0x000u) != NULL) {
		return "start_core";
	}
	/* Poll HALO_STATE == 0x2 FIRST before sending MBOX_NO_HIBER. */
	bool booted = false;
	for (uint32_t r = 0u; r < VENICE_CS35L43_HALO_POLL_ROUNDS; r++) {
		uint32_t st = 0xffffffffu;
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr, ctx->halo_state_reg, &st) != NULL) {
			return "st_rd";
		}
		*st_out = st;
		if (st == VENICE_CS35L43_HALO_STATE_RUNNING) {
			booted = true;
			break;
		}
		if (st == 0xffffffffu) return "st_dead";
		sleep_ms(1);
	}
	if (!booted) return "boot_tmo";
	*started_out = true;
	if (i3_4_out != NULL) {
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_STAT3, i3_4_out) != NULL) *i3_4_out = 0xffffffffu;
	}
	if (ctl_3_out != NULL) {
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, ctl_3_out) != NULL) *ctl_3_out = 0xffffffffu;
	}
	/* Only after HALO_STATE == 0x2: write MBOX_NO_HIBER, settle 2 ms, clear PLL_FORCE_EN, read i3[5]. */
	if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_MBOX_CMD, VENICE_CS35L43_MBOX_NO_HIBER) != NULL) {
		return "mbox_hiber";
	}
	sleep_ms(2);
	if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_PLL_CLK_CTRL, VENICE_CS35L43_PLL_FORCE_EN, 0x0u) != NULL) {
		return "pll_dis";
	}
	if (i3_5_out != NULL) {
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_STAT3, i3_5_out) != NULL) {
			*i3_5_out = 0xffffffffu;
			return "irq3_rd";
		}
	}
	return NULL;
}

static VENICE_CS35_COLD void
venice_cs35_dsp_diag(struct venice_adsp_i2c3_session *s, uint32_t fail_side, uint8_t faddr,
    const struct venice_cs35_dsp_ctx *ctx, bool want_vio)
{
	uint32_t d_iq[3] = { 0xffffffffu, 0xffffffffu, 0xffffffffu };
	uint32_t d_clk = 0xffffffffu, d_cmd = 0xffffffffu, d_ferr = 0xffffffffu;
	uint32_t d_dbg[2] = { 0xffffffffu, 0xffffffffu };
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr, VENICE_CS35L43_REG_IRQ1_STAT, &d_iq[0]);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr, VENICE_CS35L43_REG_IRQ1_STAT2, &d_iq[1]);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr, VENICE_CS35L43_REG_IRQ1_STAT3, &d_iq[2]);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr, ctx->clock_ok_reg, &d_clk);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr, ctx->last_cmd_reg, &d_cmd);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr, ctx->fw_err_reg, &d_ferr);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr, VENICE_CS35L43_REG_AHB_DBG0, &d_dbg[0]);
	(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr, VENICE_CS35L43_REG_AHB_DBG1, &d_dbg[1]);
	tell("VENICE-ADSP-DSP-DIAG: s=%u iq=%x/%x/%x c=%x cmd=%x fe=%x dbg=%x/%x\n",
	    fail_side, d_iq[0], d_iq[1], d_iq[2], d_clk, d_cmd, d_ferr, d_dbg[0], d_dbg[1]);
	if (want_vio || (d_iq[2] != 0xffffffffu && (d_iq[2] & VENICE_CS35L43_IRQ3_MPU_ERR) != 0u)) {
		uint32_t vio[6] = {
			0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu
		};
		for (uint32_t k = 0u; k < 6u; k++) {
			(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, faddr,
			    VENICE_CS35L43_REG_MPU_VIO_BASE + k * 4u, &vio[k]);
		}
		tell("VENICE-ADSP-DSP-VIO: s=%u xm=%x/%x ym=%x/%x pm=%x/%x\n",
		    fail_side, vio[0], vio[1], vio[2], vio[3], vio[4], vio[5]);
	}
}

/* The first three snapshots precede the delayed RX2 selection on v68.
 * Sample only this readable, non-IRQ selector at four cold boundaries.
 * All four precede ASP restore, both power-ups and MBOX_PLAY. No retry,
 * rollback, or path decision is allowed in the observer. No PCM collected. */
struct venice_cs35_rx2_trace {
	uint32_t value[4], attempted, valid, us;
};

static VENICE_CS35_COLD void
venice_cs35_observe_rx2(struct venice_adsp_i2c3_session *s, uint8_t addr,
    struct venice_cs35_rx2_trace *r, uint32_t i)
{
	/* 2500 us per side is a cutoff for starting another observation, not
	 * a timeout on the underlying I2C transfer. Stop on the first error. */
	if (v_graph.mi_wire != 4u || i >= 4u || r->attempted != r->valid || r->us >= 2500u) return;
	uint32_t raw = UINT32_MAX;
	r->attempted |= 1u << i;
	uint64_t start = now_us();
	const char *err = venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
	    VENICE_CS35L43_REG_DSP_RX2_SRC, &raw);
	uint64_t dt = now_us() - start;
	r->us = dt >= UINT32_MAX - r->us ? UINT32_MAX : r->us + (uint32_t)dt;
	if (err == NULL && raw != UINT32_MAX) {
		r->value[i] = raw;
		r->valid |= 1u << i;
	}
}

static VENICE_CS35_COLD bool
venice_cs35_dsp_bringup(struct venice_adsp_i2c3_session *s, bool top_ok, bool bot_ok,
    uint32_t cs_wake, uint32_t t_be_cfg, uint32_t b_be_cfg,
    uint32_t post_t[4], uint32_t post_b[4],
    uint32_t *t_g, uint32_t *t_b, uint32_t *t_d, uint32_t *t_gn,
    uint32_t *b_g, uint32_t *b_b, uint32_t *b_d, uint32_t *b_gn,
    bool pup_called_out[2], bool pup_ok_out[2], bool dsp_active_out[2])
{
	const struct hakios_board *board = hakios_board();
	const uint8_t *blobs[VENICE_CS35L43_FW_COUNT] = { NULL, NULL, NULL, NULL, NULL };
	uint64_t sizes[VENICE_CS35L43_FW_COUNT] = { 0, 0, 0, 0, 0 };
	bool owned[VENICE_CS35L43_FW_COUNT] = { false, false, false, false, false };
	bool touched[2] = { false, false };
	bool started[2] = { false, false };
	bool asp_saved[2] = { false, false };
	uint32_t saved_asp_en1[2] = { 0u, 0u };
	uint32_t st[2] = { 0u, 0u }, ast[2] = { 0u, 0u };
	uint32_t clk[2] = { 0xffffffffu, 0xffffffffu }, cmd[2] = { 0xffffffffu, 0xffffffffu };
	uint32_t ferr[2] = { 0xffffffffu, 0xffffffffu }, irq3[2] = { 0xffffffffu, 0xffffffffu };
	uint32_t cp_i3[2][6] = {
		{ 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu },
		{ 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu }
	};
	uint32_t cp_ctl[2][4] = {
		{ 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu },
		{ 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu }
	};
	uint32_t cp_mpu0[2] = { 0xffffffffu, 0xffffffffu };
	uint32_t cp_rst[2] = { 0xffffffffu, 0xffffffffu };
	bool cp_emitted[2] = { false, false };
	struct venice_cs35_rx2_trace rx2[2] = { 0 };
	const uint8_t addrs[2] = { VENICE_CS35L43_TOP_ADDR, VENICE_CS35L43_BOT_ADDR };
	const char *err = NULL;
	uint32_t fail_side = 2u;
	bool want_vio = false;
	/* Only the stereo Mi S32 speaker configuration from R1296. Both NG
	 * flags imply the explicit ODM preset was selected. top_ok/bot_ok
	 * include its successful readback. No selection by telemetry values. */
	const bool defer_rx2 = top_ok && bot_ok && !s->use_bb &&
	    v_graph.mi_wire == 4u && v_graph.stereo_mode == 1u && v_graph.graph_ch == 2u &&
	    v_graph.tone_mode == 0u && v_graph.sink_unmute == 1u && v_graph.limiter_en &&
	    v_audible.ng_dirty[0] && v_audible.ng_dirty[1];

	pup_called_out[0] = false;
	pup_called_out[1] = false;
	pup_ok_out[0] = false;
	pup_ok_out[1] = false;
	dsp_active_out[0] = false;
	dsp_active_out[1] = false;
	bzero(&v_cs35_dsp, sizeof(v_cs35_dsp));

	if (s->use_bb) {
		err = "bitbang";
		goto done;
	}
	if (!top_ok || !bot_ok) {
		err = "need_dual";
		goto done;
	}

	/* Phase 1: load, exact-size check, pure-C SHA-256 check, and full block/bounds validation BEFORE any Halo write. */
	for (uint32_t i = 0u; i < VENICE_CS35L43_FW_COUNT; i++) {
		const struct venice_cs35_fw_spec *sp = &venice_cs35_fw_specs[i];
		const char *src = NULL;
		blobs[i] = venice_adsp_fw_resolve(board, sp->name, true, &sizes[i], &owned[i], &src);
		if (blobs[i] == NULL || sizes[i] == 0u) {
			err = "fw_miss";
			goto done;
		}
		if (sizes[i] != (uint64_t)sp->size) {
			err = "fw_size";
			goto done;
		}
		if (!venice_cs35_sha256_match(blobs[i], sizes[i], sp->sha256)) {
			err = "fw_sha";
			goto done;
		}
	}
	if (!venice_cs35_validate_wmfw(blobs[0], (uint32_t)sizes[0], &v_cs35_dsp)) {
		err = "wmfw_bad";
		goto done;
	}
	for (uint32_t i = 1u; i < VENICE_CS35L43_FW_COUNT; i++) {
		if (!venice_cs35_validate_wmdr(blobs[i], (uint32_t)sizes[i], &v_cs35_dsp, &v_cs35_dsp.wmdr_blocks[i - 1u])) {
			err = "wmdr_bad";
			goto done;
		}
	}

	/* Phase 2A (DSP1 Preloader, while GLOBAL_EN=0): save/clear ASP_EN1 -> PLL_FORCE_EN -> pause (preserve b7) -> rx_mux -> wmfw -> rb -> spk-prot -> boot -> HALO_STATE==2 -> MBOX_NO_HIBER -> PLL_FORCE_EN=0 -> IRQ3 check. */
	for (uint32_t side = 0u; side < 2u; side++) {
		uint8_t addr = addrs[side];
		fail_side = side;
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_ASP_EN1, &saved_asp_en1[side]) != NULL ||
		    saved_asp_en1[side] == 0xffffffffu) {
			err = "asp_rd";
			goto fail_hw;
		}
		asp_saved[side] = true;
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_ASP_EN1, 0x30000u, 0x0u) != NULL) {
			err = "asp_clr";
			goto fail_hw;
		}
		touched[side] = true;
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_PLL_CLK_CTRL, VENICE_CS35L43_PLL_FORCE_EN, VENICE_CS35L43_PLL_FORCE_EN) != NULL) {
			err = "pll_en";
			goto fail_hw;
		}
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_STAT3, &cp_i3[side][0]) != NULL) cp_i3[side][0] = 0xffffffffu;
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_HALO_CORE_CTL, &cp_ctl[side][0]) != NULL) cp_ctl[side][0] = 0xffffffffu;
		(void)venice_cs35_halo_pause_preserve_b7(s, addr, &cp_ctl[side][1]);
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_STAT3, &cp_i3[side][1]) != NULL) cp_i3[side][1] = 0xffffffffu;
		err = venice_cs35_set_dsp_rx_mux(s, addr, defer_rx2);
		if (err != NULL) goto fail_hw;
		venice_cs35_observe_rx2(s, addr, &rx2[side], 0u);
		err = venice_cs35_upload_wmfw(s, addr, blobs[0], (uint32_t)sizes[0]);
		if (err != NULL) goto fail_hw;
		err = venice_cs35_verify_wmfw_rb(s, side, addr, blobs[0], (uint32_t)sizes[0]);
		if (err != NULL) goto fail_hw;
		err = venice_cs35_upload_wmdr(s, addr, blobs[1u + side], (uint32_t)sizes[1u + side], &v_cs35_dsp);
		if (err != NULL) goto fail_hw;
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_STAT3, &cp_i3[side][2]) != NULL) cp_i3[side][2] = 0xffffffffu;
		venice_cs35_observe_rx2(s, addr, &rx2[side], 1u);
		err = venice_cs35_halo_preload_boot(s, addr, &v_cs35_dsp, &started[side], &st[side],
		    &cp_i3[side][3], &cp_ctl[side][2], &cp_i3[side][4], &cp_ctl[side][3],
		    &cp_i3[side][5], &cp_mpu0[side], &cp_rst[side]);
		if (err != NULL) goto fail_hw;
		irq3[side] = cp_i3[side][5];
		venice_cs35_emit_cp(side, cp_i3[side], cp_ctl[side], cp_mpu0[side], cp_rst[side]);
		cp_emitted[side] = true;
		if (((cp_i3[side][4] != 0xffffffffu ? cp_i3[side][4] : 0u) | irq3[side]) &
		    VENICE_CS35L43_IRQ3_MPU_ERR) {
			want_vio = true;
			err = "mpu_pre";
			goto fail_hw;
		}
		venice_cs35_observe_rx2(s, addr, &rx2[side], 2u);
	}

	/* v68: the R1296 direct bus trace changes from 8 to 9 during
	 * preload. Stock mixer indices 315/328 follow both preloads 240/266.
	 * Both state polls, NO_HIBER, PLL release and MPU checks have now
	 * succeeded. Move the two existing RX2 writes here, still before
	 * either music delta, DAC switch, ASP restore, power-up or PLAY.
	 * No polling, forcing on the active path, retries, or new fallback. */
	if (defer_rx2) {
		for (uint32_t side = 0u; side < 2u; ++side) {
			if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addrs[side],
			    VENICE_CS35L43_REG_DSP_RX2_SRC, VENICE_CS35L43_DAC_SRC_ASPRX1) != NULL) {
				fail_side = side;
				err = "rx_mux";
				goto fail_hw;
			}
		}
	}

	/* Phase 2B (Main AMP POST_PMU): delta-music after HALO_STATE==0x2, switch DAC mux to DSP, restore ASP_EN1, power up both amps. */
	for (uint32_t side = 0u; side < 2u; side++) {
		uint8_t addr = addrs[side];
		uint32_t dac = 0xffffffffu;
		fail_side = side;
		err = venice_cs35_upload_wmdr(s, addr, blobs[3u + side], (uint32_t)sizes[3u + side], &v_cs35_dsp);
		if (err != NULL) goto fail_hw;
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_DACPCM1_IN, 0x3fu, VENICE_CS35L43_DAC_SRC_DSP) != NULL ||
		    venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_DACPCM1_IN, &dac) != NULL ||
		    (dac & 0x3fu) != VENICE_CS35L43_DAC_SRC_DSP) {
			err = "dac_mux";
			goto fail_hw;
		}
		venice_cs35_observe_rx2(s, addr, &rx2[side], 3u);
	}
	fail_side = 0u;
	if (asp_saved[0] && venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addrs[0],
	    VENICE_CS35L43_REG_ASP_EN1, 0x30000u, saved_asp_en1[0] & 0x30000u) != NULL) {
		err = "asp_rst";
		goto fail_hw;
	}
	pup_called_out[0] = true;
	pup_ok_out[0] = venice_adsp_cs35l43_pup_one(s, addrs[0], cs_wake, t_be_cfg, post_t, t_g, t_b, t_d, t_gn);
	if (!pup_ok_out[0]) {
		err = "pup";
		goto fail_hw;
	}
	fail_side = 1u;
	if (asp_saved[1] && venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addrs[1],
	    VENICE_CS35L43_REG_ASP_EN1, 0x30000u, saved_asp_en1[1] & 0x30000u) != NULL) {
		err = "asp_rst";
		goto fail_hw;
	}
	pup_called_out[1] = true;
	pup_ok_out[1] = venice_adsp_cs35l43_pup_one(s, addrs[1], cs_wake, b_be_cfg, post_b, b_g, b_b, b_d, b_gn);
	if (!pup_ok_out[1]) {
		err = "pup";
		goto fail_hw;
	}
	if (post_t[2] != 0xffffffffu && (post_t[2] & VENICE_CS35L43_IRQ3_MPU_ERR) != 0u) {
		fail_side = 0u;
		want_vio = true;
		err = "mpu_pup";
		goto fail_hw;
	}
	if (post_b[2] != 0xffffffffu && (post_b[2] & VENICE_CS35L43_IRQ3_MPU_ERR) != 0u) {
		fail_side = 1u;
		want_vio = true;
		err = "mpu_pup";
		goto fail_hw;
	}

	/* Phase 2C (DSP1 POST_PMU, AFTER GLOBAL_EN=1 + BLK_EN + PLL_LOCK): unmask MBOX, ALLOW_ACT_BOOT=1, MBOX_PLAY, poll AUDIO_STATE, IRQ3 check. */
	for (uint32_t side = 0u; side < 2u; side++) {
		uint8_t addr = addrs[side];
		fail_side = side;
		if (venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_MASK1, VENICE_CS35L43_IRQ1_MBOX_MASK, 0x0u) != NULL) {
			err = "mbox_unmsk";
			goto fail_hw;
		}
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    v_cs35_dsp.allow_act_boot_reg, 0x1u) != NULL) {
			err = "act_boot";
			goto fail_hw;
		}
		if (venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_MBOX_CMD, VENICE_CS35L43_MBOX_PLAY) != NULL) {
			err = "mbox_play";
			goto fail_hw;
		}
		bool ast_ok = false;
		for (uint32_t r = 0u; r < 15u; r++) {
			sleep_ms(2);
			uint32_t v = 0xffffffffu;
			if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
			    v_cs35_dsp.audio_state_reg, &v) != NULL) {
				err = "ast_rd";
				goto fail_hw;
			}
			ast[side] = v;
			if (v == 0xffffffffu) {
				err = "ast_dead";
				goto fail_hw;
			}
			if (v <= 7u && (((1u << v) & VENICE_CS35L43_AUDIO_STATE_OK_MASK) != 0u)) {
				ast_ok = true;
				break;
			}
		}
		if (!ast_ok) {
			err = "ast_bad";
			goto fail_hw;
		}
		if (venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addr,
		    VENICE_CS35L43_REG_IRQ1_STAT3, &irq3[side]) != NULL) {
			err = "irq3_rd";
			goto fail_hw;
		}
		if ((irq3[side] & VENICE_CS35L43_IRQ3_MPU_ERR) != 0u) {
			want_vio = true;
			err = "mpu_play";
			goto fail_hw;
		}
	}

	for (uint32_t side = 0u; side < 2u; side++) {
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addrs[side], v_cs35_dsp.clock_ok_reg, &clk[side]);
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addrs[side], v_cs35_dsp.last_cmd_reg, &cmd[side]);
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addrs[side], v_cs35_dsp.fw_err_reg, &ferr[side]);
		(void)venice_adsp_cs35l43_read32(&s->i2c, &s->sv, false, addrs[side], VENICE_CS35L43_REG_IRQ1_STAT3, &irq3[side]);
	}
	dsp_active_out[0] = true;
	dsp_active_out[1] = true;
	err = NULL;
	goto done;

fail_hw:
	if (fail_side < 2u) {
		if (touched[fail_side] && !cp_emitted[fail_side]) {
			venice_cs35_emit_cp(fail_side, cp_i3[fail_side], cp_ctl[fail_side],
			    cp_mpu0[fail_side], cp_rst[fail_side]);
			cp_emitted[fail_side] = true;
		}
		venice_cs35_dsp_diag(s, fail_side, addrs[fail_side], &v_cs35_dsp, want_vio);
	}
	for (uint32_t side = 0u; side < 2u; side++) {
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addrs[side],
		    VENICE_CS35L43_REG_DACPCM1_IN, 0x3fu, VENICE_CS35L43_DAC_SRC_ASPRX1);
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addrs[side],
		    VENICE_CS35L43_REG_PLL_CLK_CTRL, VENICE_CS35L43_PLL_FORCE_EN, 0x0u);
		(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addrs[side],
		    VENICE_CS35L43_REG_IRQ1_MASK1, VENICE_CS35L43_IRQ1_MBOX_MASK, VENICE_CS35L43_IRQ1_MBOX_MASK);
		if (touched[side]) {
			(void)venice_cs35_halo_halt_one(s, addrs[side], started[side], NULL);
		}
		(void)venice_adsp_cs35l43_write32(&s->i2c, &s->sv, false, addrs[side],
		    VENICE_CS35L43_REG_PWRMGT_CTL, 0x0u);
		if (asp_saved[side]) {
			(void)venice_adsp_cs35l43_rmw32(&s->i2c, &s->sv, false, addrs[side],
			    VENICE_CS35L43_REG_ASP_EN1, 0x30000u, saved_asp_en1[side] & 0x30000u);
		}
	}

done:
	for (uint32_t i = 0u; i < VENICE_CS35L43_FW_COUNT; i++) {
		if (owned[i] && blobs[i] != NULL && sizes[i] != 0u) {
			kmem_free(kernel_map, (vm_offset_t)blobs[i], (vm_size_t)sizes[i]);
		}
	}
	/* No log calls between hardware transitions or in the feeder. */
	for (uint32_t side = 0; side < 2u; ++side) {
		const struct venice_cs35_rx2_trace *r = &rx2[side];
		if (r->attempted) {
			tell("VENICE-ADSP-RX2: s=%u mux=%x base=%x boot=%x music=%x read=%x valid=%x us=%u\n",
			    side, r->value[0], r->value[1], r->value[2], r->value[3],
			    r->attempted, r->valid, r->us);
		}
	}
	if (err == NULL) {
		if (defer_rx2)
			tell("VENICE-ADSP-RX2-ORDER: v=68 after_preload=1 issued=2 before_music=1\n");
		tell("VENICE-ADSP-DSP: ok=1 fw=5 blks=%u/%u/%u/%u/%u st=0x%x/0x%x ast=0x%x/0x%x dac=0x%x\n",
		    v_cs35_dsp.wmfw_blocks, v_cs35_dsp.wmdr_blocks[0], v_cs35_dsp.wmdr_blocks[1],
		    v_cs35_dsp.wmdr_blocks[2], v_cs35_dsp.wmdr_blocks[3],
		    st[0], st[1], ast[0], ast[1], VENICE_CS35L43_DAC_SRC_DSP);
		tell("VENICE-ADSP-DSP2: clk=0x%x/0x%x cmd=0x%x/0x%x ferr=0x%x/0x%x irq3=0x%x/0x%x\n",
		    clk[0], clk[1], cmd[0], cmd[1], ferr[0], ferr[1], irq3[0], irq3[1]);
		return true;
	}
	tell("VENICE-ADSP-DSP: ok=0 err=%s side=%u st=0x%x/0x%x ast=0x%x/0x%x fallback=asprx1\n",
	    err, fail_side, st[0], st[1], ast[0], ast[1]);
	return false;
}

#endif /* !VENICE_CS35L43_DSP_PARSE_ONLY */

#endif /* VENICE_CS35L43_DSP_H */
