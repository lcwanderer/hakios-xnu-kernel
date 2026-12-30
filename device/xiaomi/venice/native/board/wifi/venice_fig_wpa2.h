/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Self-contained freestanding WPA2-PSK (RSN / IEEE 802.11i) cryptography and
 * EAPOL-Key 4-way handshake module for Fig v2 (WCN8841).
 *
 * Implements:
 *   - SHA-1 (FIPS 180-4)
 *   - HMAC-SHA1 (RFC 2104)
 *   - PBKDF2-HMAC-SHA1 (4096 iterations, IEEE 802.11i PSK -> PMK)
 *   - PRF-384 (IEEE 802.11i Pairwise key expansion -> KCK[16] | KEK[16] | TK[16])
 *   - AES-128 block cipher (FIPS 197) + RFC 3394 Key Wrap / Unwrap (GTK KDE)
 *   - Constant-time MIC compare, strict replay-counter monotonicity, strict
 *     bounds checks, zero heap allocation, zero FP/SIMD, zero dc zva.
 */
#ifndef VENICE_FIG_WPA2_H
#define VENICE_FIG_WPA2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VENICE_WPA2_PMK_LEN            32u
#define VENICE_WPA2_PTK_LEN            48u /* KCK(16) + KEK(16) + TK(16) */
#define VENICE_WPA2_KCK_LEN            16u
#define VENICE_WPA2_KEK_LEN            16u
#define VENICE_WPA2_TK_LEN             16u
#define VENICE_WPA2_GTK_MAX_LEN        32u
#define VENICE_WPA2_NONCE_LEN          32u
#define VENICE_WPA2_REPLAY_LEN         8u
#define VENICE_WPA2_MIC_LEN            16u
#define VENICE_WPA2_EAPOL_HDR_LEN      18u /* Eth(14) + EAPOL hdr(4) */
#define VENICE_WPA2_KEY_BODY_MIN       95u
#define VENICE_WPA2_PBKDF2_ITERS       4096u

#define VENICE_WPA2_KI_DESC_VER_MASK   0x0007u
#define VENICE_WPA2_KI_DESC_HMAC_AES   0x0002u
#define VENICE_WPA2_KI_PAIRWISE        0x0008u
#define VENICE_WPA2_KI_INSTALL         0x0040u
#define VENICE_WPA2_KI_ACK             0x0080u
#define VENICE_WPA2_KI_MIC             0x0100u
#define VENICE_WPA2_KI_SECURE          0x0200u
#define VENICE_WPA2_KI_ENCRYPTED_DATA  0x1000u

#define VENICE_WPA2_DESC_TYPE_RSN      2u

#define VENICE_WPA2_OK                 0
#define VENICE_WPA2_ERR_INVAL          (-22)
#define VENICE_WPA2_ERR_MSGSIZE        (-40)
#define VENICE_WPA2_ERR_PROTO          (-71)
#define VENICE_WPA2_ERR_AUTH           (-80) /* bad MIC / unwrap */
#define VENICE_WPA2_ERR_REPLAY         (-81) /* stale/rolled-back replay counter */
#define VENICE_WPA2_ERR_STATE          (-82)

static inline void
venice_wpa2_wipe(void *p, size_t n)
{
	volatile uint8_t *vp = (volatile uint8_t *)p;
	while (n-- > 0u) {
		*vp++ = 0u;
	}
}

static inline bool
venice_wpa2_ct_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
	uint8_t diff = 0u;
	for (size_t i = 0u; i < n; i++) {
		diff |= (uint8_t)(a[i] ^ b[i]);
	}
	return diff == 0u;
}

static inline uint32_t
venice_wpa2_rol32(uint32_t x, unsigned s)
{
	return (x << s) | (x >> (32u - s));
}

static inline uint32_t
venice_wpa2_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void
venice_wpa2_wbe32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xffu);
	p[1] = (uint8_t)((v >> 16) & 0xffu);
	p[2] = (uint8_t)((v >> 8) & 0xffu);
	p[3] = (uint8_t)(v & 0xffu);
}

static inline uint16_t
venice_wpa2_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void
venice_wpa2_wbe16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xffu);
	p[1] = (uint8_t)(v & 0xffu);
}

static inline uint64_t
venice_wpa2_be64(const uint8_t *p)
{
	return ((uint64_t)venice_wpa2_be32(p) << 32) | (uint64_t)venice_wpa2_be32(p + 4u);
}

/* ---- SHA-1 (FIPS 180-4) ---- */
struct venice_sha1_ctx {
	uint32_t h[5];
	uint64_t bits;
	uint8_t buf[64];
	size_t idx;
};

static inline void
venice_sha1_compress(uint32_t h[5], const uint8_t block[64])
{
	uint32_t w[80];
	for (unsigned i = 0u; i < 16u; i++) {
		w[i] = venice_wpa2_be32(block + i * 4u);
	}
	for (unsigned i = 16u; i < 80u; i++) {
		w[i] = venice_wpa2_rol32(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
	}
	uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
	for (unsigned i = 0u; i < 80u; i++) {
		uint32_t f, k;
		if (i < 20u) {
			f = (b & c) | ((~b) & d);
			k = 0x5a827999u;
		} else if (i < 40u) {
			f = b ^ c ^ d;
			k = 0x6ed9eba1u;
		} else if (i < 60u) {
			f = (b & c) | (b & d) | (c & d);
			k = 0x8f1bbcdcu;
		} else {
			f = b ^ c ^ d;
			k = 0xca62c1d6u;
		}
		uint32_t tmp = venice_wpa2_rol32(a, 5u) + f + e + k + w[i];
		e = d;
		d = c;
		c = venice_wpa2_rol32(b, 30u);
		b = a;
		a = tmp;
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
	venice_wpa2_wipe(w, sizeof(w));
}

static inline void
venice_sha1_init(struct venice_sha1_ctx *c)
{
	c->h[0] = 0x67452301u;
	c->h[1] = 0xefcdab89u;
	c->h[2] = 0x98badcfeu;
	c->h[3] = 0x10325476u;
	c->h[4] = 0xc3d2e1f0u;
	c->bits = 0u;
	c->idx = 0u;
}

static inline void
venice_sha1_update(struct venice_sha1_ctx *c, const uint8_t *data, size_t len)
{
	if (!data || len == 0u) return;
	c->bits += (uint64_t)len * 8ULL;
	while (len > 0u) {
		size_t take = 64u - c->idx;
		if (take > len) take = len;
		memcpy(c->buf + c->idx, data, take);
		c->idx += take;
		data += take;
		len -= take;
		if (c->idx == 64u) {
			venice_sha1_compress(c->h, c->buf);
			c->idx = 0u;
		}
	}
}

static inline void
venice_sha1_final(struct venice_sha1_ctx *c, uint8_t out[20])
{
	c->buf[c->idx++] = 0x80u;
	if (c->idx > 56u) {
		while (c->idx < 64u) c->buf[c->idx++] = 0u;
		venice_sha1_compress(c->h, c->buf);
		c->idx = 0u;
	}
	while (c->idx < 56u) c->buf[c->idx++] = 0u;
	venice_wpa2_wbe32(c->buf + 56u, (uint32_t)(c->bits >> 32));
	venice_wpa2_wbe32(c->buf + 60u, (uint32_t)(c->bits & 0xffffffffu));
	venice_sha1_compress(c->h, c->buf);
	for (unsigned i = 0u; i < 5u; i++) {
		venice_wpa2_wbe32(out + i * 4u, c->h[i]);
	}
	venice_wpa2_wipe(c, sizeof(*c));
}

/* ---- HMAC-SHA1 (RFC 2104) ---- */
static inline void
venice_hmac_sha1(const uint8_t *key, size_t key_len,
    const uint8_t *msg, size_t msg_len, uint8_t out[20])
{
	uint8_t kblk[64], ipad[64], opad[64], inner[20];
	struct venice_sha1_ctx c;
	memset(kblk, 0, sizeof(kblk));
	if (key_len > 64u) {
		venice_sha1_init(&c);
		venice_sha1_update(&c, key, key_len);
		venice_sha1_final(&c, kblk);
	} else if (key_len > 0u && key) {
		memcpy(kblk, key, key_len);
	}
	for (unsigned i = 0u; i < 64u; i++) {
		ipad[i] = (uint8_t)(kblk[i] ^ 0x36u);
		opad[i] = (uint8_t)(kblk[i] ^ 0x5cu);
	}
	venice_sha1_init(&c);
	venice_sha1_update(&c, ipad, 64u);
	venice_sha1_update(&c, msg, msg_len);
	venice_sha1_final(&c, inner);

	venice_sha1_init(&c);
	venice_sha1_update(&c, opad, 64u);
	venice_sha1_update(&c, inner, 20u);
	venice_sha1_final(&c, out);

	venice_wpa2_wipe(kblk, sizeof(kblk));
	venice_wpa2_wipe(ipad, sizeof(ipad));
	venice_wpa2_wipe(opad, sizeof(opad));
	venice_wpa2_wipe(inner, sizeof(inner));
}

/* ---- PBKDF2-HMAC-SHA1 (RFC 2898 / IEEE 802.11i) ---- */
static inline int
venice_pbkdf2_sha1(const uint8_t *pass, size_t pass_len,
    const uint8_t *salt, size_t salt_len, uint32_t iters,
    uint8_t *dk, size_t dk_len)
{
	if (!pass || !salt || !dk || iters == 0u || salt_len > 64u || dk_len == 0u) {
		return VENICE_WPA2_ERR_INVAL;
	}
	uint8_t sb[68], u[20], t[20];
	uint32_t blk = 1u;
	size_t off = 0u;
	while (off < dk_len) {
		memcpy(sb, salt, salt_len);
		venice_wpa2_wbe32(sb + salt_len, blk);
		venice_hmac_sha1(pass, pass_len, sb, salt_len + 4u, u);
		memcpy(t, u, 20u);
		for (uint32_t i = 1u; i < iters; i++) {
			uint8_t next[20];
			venice_hmac_sha1(pass, pass_len, u, 20u, next);
			memcpy(u, next, 20u);
			for (unsigned j = 0u; j < 20u; j++) {
				t[j] ^= u[j];
			}
		}
		size_t take = dk_len - off;
		if (take > 20u) take = 20u;
		memcpy(dk + off, t, take);
		off += take;
		blk++;
	}
	venice_wpa2_wipe(sb, sizeof(sb));
	venice_wpa2_wipe(u, sizeof(u));
	venice_wpa2_wipe(t, sizeof(t));
	return VENICE_WPA2_OK;
}

/* ---- IEEE 802.11i PRF-384 -> PTK (KCK[16] || KEK[16] || TK[16]) ---- */
static inline void
venice_wpa2_derive_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
    const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48])
{
	static const uint8_t label[23] = "Pairwise key expansion"; /* includes trailing NUL */
	uint8_t buf[23u + 76u + 1u];
	uint8_t digest[20];
	size_t p = 0u;
	memcpy(buf + p, label, sizeof(label));
	p += sizeof(label);
	if (memcmp(aa, spa, 6u) < 0) {
		memcpy(buf + p, aa, 6u);
		memcpy(buf + p + 6u, spa, 6u);
	} else {
		memcpy(buf + p, spa, 6u);
		memcpy(buf + p + 6u, aa, 6u);
	}
	p += 12u;
	if (memcmp(anonce, snonce, 32u) < 0) {
		memcpy(buf + p, anonce, 32u);
		memcpy(buf + p + 32u, snonce, 32u);
	} else {
		memcpy(buf + p, snonce, 32u);
		memcpy(buf + p + 32u, anonce, 32u);
	}
	p += 64u;
	for (uint8_t i = 0u; i < 3u; i++) {
		buf[p] = i;
		venice_hmac_sha1(pmk, 32u, buf, p + 1u, digest);
		size_t out_off = (size_t)i * 20u;
		size_t take = VENICE_WPA2_PTK_LEN - out_off;
		if (take > 20u) take = 20u;
		memcpy(ptk + out_off, digest, take);
	}
	venice_wpa2_wipe(buf, sizeof(buf));
	venice_wpa2_wipe(digest, sizeof(digest));
}

/* ---- AES-128 (FIPS 197, compact table-driven in .rodata, zero FP/SIMD) ---- */
static const uint8_t venice_aes_sbox[256] = {
	0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
	0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
	0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
	0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
	0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
	0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
	0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
	0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
	0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
	0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
	0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
	0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
	0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
	0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
	0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
	0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

static const uint8_t venice_aes_isbox[256] = {
	0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
	0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
	0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
	0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
	0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
	0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
	0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
	0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
	0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
	0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
	0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
	0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
	0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
	0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
	0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
	0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d,
};

static inline uint8_t
venice_aes_xtime(uint8_t x)
{
	return (uint8_t)((x << 1) ^ ((x & 0x80u) ? 0x1bu : 0x00u));
}

static inline uint8_t
venice_aes_mul(uint8_t a, uint8_t b)
{
	uint8_t r = 0u;
	for (unsigned i = 0u; i < 8u; i++) {
		if (b & 1u) r ^= a;
		a = venice_aes_xtime(a);
		b >>= 1;
	}
	return r;
}

static inline void
venice_aes128_expand(const uint8_t key[16], uint8_t rk[176])
{
	static const uint8_t rcon[10] = { 1, 2, 4, 8, 16, 32, 64, 128, 27, 54 };
	memcpy(rk, key, 16u);
	for (unsigned i = 4u; i < 44u; i++) {
		uint8_t tmp[4];
		memcpy(tmp, rk + (i - 1u) * 4u, 4u);
		if ((i & 3u) == 0u) {
			uint8_t t = tmp[0];
			tmp[0] = (uint8_t)(venice_aes_sbox[tmp[1]] ^ rcon[(i / 4u) - 1u]);
			tmp[1] = venice_aes_sbox[tmp[2]];
			tmp[2] = venice_aes_sbox[tmp[3]];
			tmp[3] = venice_aes_sbox[t];
		}
		for (unsigned j = 0u; j < 4u; j++) {
			rk[i * 4u + j] = (uint8_t)(rk[(i - 4u) * 4u + j] ^ tmp[j]);
		}
	}
}

static inline void
venice_aes128_enc(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16];
	for (unsigned i = 0u; i < 16u; i++) s[i] = (uint8_t)(in[i] ^ rk[i]);
	for (unsigned r = 1u; r <= 10u; r++) {
		uint8_t t[16];
		for (unsigned i = 0u; i < 16u; i++) t[i] = venice_aes_sbox[s[i]];
		/* ShiftRows */
		s[0]  = t[0];  s[1]  = t[5];  s[2]  = t[10]; s[3]  = t[15];
		s[4]  = t[4];  s[5]  = t[9];  s[6]  = t[14]; s[7]  = t[3];
		s[8]  = t[8];  s[9]  = t[13]; s[10] = t[2];  s[11] = t[7];
		s[12] = t[12]; s[13] = t[1];  s[14] = t[6];  s[15] = t[11];
		if (r < 10u) {
			for (unsigned c = 0u; c < 4u; c++) {
				uint8_t *col = s + c * 4u;
				uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
				uint8_t xr = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
				col[0] ^= (uint8_t)(xr ^ venice_aes_xtime((uint8_t)(a0 ^ a1)));
				col[1] ^= (uint8_t)(xr ^ venice_aes_xtime((uint8_t)(a1 ^ a2)));
				col[2] ^= (uint8_t)(xr ^ venice_aes_xtime((uint8_t)(a2 ^ a3)));
				col[3] ^= (uint8_t)(xr ^ venice_aes_xtime((uint8_t)(a3 ^ a0)));
			}
		}
		for (unsigned i = 0u; i < 16u; i++) s[i] ^= rk[r * 16u + i];
	}
	memcpy(out, s, 16u);
	venice_wpa2_wipe(s, sizeof(s));
}

static inline void
venice_aes128_dec(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16];
	for (unsigned i = 0u; i < 16u; i++) s[i] = (uint8_t)(in[i] ^ rk[160u + i]);
	for (unsigned r = 9u;; r--) {
		uint8_t t[16];
		/* InvShiftRows */
		t[0]  = s[0];  t[1]  = s[13]; t[2]  = s[10]; t[3]  = s[7];
		t[4]  = s[4];  t[5]  = s[1];  t[6]  = s[14]; t[7]  = s[11];
		t[8]  = s[8];  t[9]  = s[5];  t[10] = s[2];  t[11] = s[15];
		t[12] = s[12]; t[13] = s[9];  t[14] = s[6];  t[15] = s[3];
		for (unsigned i = 0u; i < 16u; i++) s[i] = (uint8_t)(venice_aes_isbox[t[i]] ^ rk[r * 16u + i]);
		if (r == 0u) break;
		for (unsigned c = 0u; c < 4u; c++) {
			uint8_t *col = s + c * 4u;
			uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
			col[0] = (uint8_t)(venice_aes_mul(a0, 14) ^ venice_aes_mul(a1, 11) ^ venice_aes_mul(a2, 13) ^ venice_aes_mul(a3, 9));
			col[1] = (uint8_t)(venice_aes_mul(a0, 9)  ^ venice_aes_mul(a1, 14) ^ venice_aes_mul(a2, 11) ^ venice_aes_mul(a3, 13));
			col[2] = (uint8_t)(venice_aes_mul(a0, 13) ^ venice_aes_mul(a1, 9)  ^ venice_aes_mul(a2, 14) ^ venice_aes_mul(a3, 11));
			col[3] = (uint8_t)(venice_aes_mul(a0, 11) ^ venice_aes_mul(a1, 13) ^ venice_aes_mul(a2, 9)  ^ venice_aes_mul(a3, 14));
		}
	}
	memcpy(out, s, 16u);
	venice_wpa2_wipe(s, sizeof(s));
}

/* ---- RFC 3394 AES-128 Key Wrap & Key Unwrap ---- */
static inline int
venice_aes_kw_wrap(const uint8_t kek[16], const uint8_t *plain, size_t plain_len,
    uint8_t *out, size_t out_cap)
{
	if (!kek || !plain || !out || plain_len < 16u || (plain_len & 7u) != 0u ||
	    plain_len > 256u || out_cap < plain_len + 8u) {
		return VENICE_WPA2_ERR_INVAL;
	}
	size_t n = plain_len / 8u;
	uint8_t rk[176], a[8], b[16], r[32][8];
	venice_aes128_expand(kek, rk);
	memset(a, 0xa6u, 8u);
	for (size_t i = 0u; i < n; i++) memcpy(r[i], plain + i * 8u, 8u);
	for (unsigned j = 0u; j < 6u; j++) {
		for (size_t i = 0u; i < n; i++) {
			memcpy(b, a, 8u);
			memcpy(b + 8u, r[i], 8u);
			venice_aes128_enc(rk, b, b);
			uint64_t t = (uint64_t)(n * j + i + 1u);
			for (unsigned k = 0u; k < 8u; k++) {
				a[k] = (uint8_t)(b[k] ^ (uint8_t)((t >> (56u - k * 8u)) & 0xffu));
			}
			memcpy(r[i], b + 8u, 8u);
		}
	}
	memcpy(out, a, 8u);
	for (size_t i = 0u; i < n; i++) memcpy(out + 8u + i * 8u, r[i], 8u);
	venice_wpa2_wipe(rk, sizeof(rk));
	venice_wpa2_wipe(b, sizeof(b));
	venice_wpa2_wipe(r, sizeof(r));
	return VENICE_WPA2_OK;
}

static inline int
venice_aes_kw_unwrap(const uint8_t kek[16], const uint8_t *cipher, size_t cipher_len,
    uint8_t *out, size_t out_cap)
{
	static const uint8_t iv[8] = { 0xa6u, 0xa6u, 0xa6u, 0xa6u, 0xa6u, 0xa6u, 0xa6u, 0xa6u };
	if (!kek || !cipher || !out || cipher_len < 24u || (cipher_len & 7u) != 0u ||
	    cipher_len > 264u || out_cap < cipher_len - 8u) {
		return VENICE_WPA2_ERR_INVAL;
	}
	size_t n = (cipher_len / 8u) - 1u;
	uint8_t rk[176], a[8], b[16], r[32][8];
	venice_aes128_expand(kek, rk);
	memcpy(a, cipher, 8u);
	for (size_t i = 0u; i < n; i++) memcpy(r[i], cipher + 8u + i * 8u, 8u);
	for (int j = 5; j >= 0; j--) {
		for (int i = (int)n - 1; i >= 0; i--) {
			uint64_t t = (uint64_t)(n * (size_t)j + (size_t)i + 1u);
			for (unsigned k = 0u; k < 8u; k++) {
				b[k] = (uint8_t)(a[k] ^ (uint8_t)((t >> (56u - k * 8u)) & 0xffu));
			}
			memcpy(b + 8u, r[i], 8u);
			venice_aes128_dec(rk, b, b);
			memcpy(a, b, 8u);
			memcpy(r[i], b + 8u, 8u);
		}
	}
	bool ok = venice_wpa2_ct_eq(a, iv, 8u);
	if (ok) {
		for (size_t i = 0u; i < n; i++) memcpy(out + i * 8u, r[i], 8u);
	}
	venice_wpa2_wipe(rk, sizeof(rk));
	venice_wpa2_wipe(b, sizeof(b));
	venice_wpa2_wipe(r, sizeof(r));
	venice_wpa2_wipe(a, sizeof(a));
	return ok ? VENICE_WPA2_OK : VENICE_WPA2_ERR_AUTH;
}

/* ---- WPA2-PSK 4-Way Handshake Context ---- */
struct venice_wpa2_ctx {
	bool active;
	bool have_pmk;
	bool have_ptk;
	bool have_gtk;
	bool m1_done;
	bool m3_done;
	bool port_open;
	uint8_t aa[6];      /* AP BSSID */
	uint8_t spa[6];     /* STA MAC */
	uint8_t pmk[VENICE_WPA2_PMK_LEN];
	uint8_t ptk[VENICE_WPA2_PTK_LEN];
	uint8_t anonce[VENICE_WPA2_NONCE_LEN];
	uint8_t snonce[VENICE_WPA2_NONCE_LEN];
	uint8_t gtk[VENICE_WPA2_GTK_MAX_LEN];
	uint8_t gtk_len;
	uint8_t gtk_id;
	uint64_t last_replay;
	bool have_replay;
	uint8_t rsn_ie[22]; /* 22 B standard WPA2-PSK CCMP RSN IE */
};

static inline void
venice_wpa2_build_rsn_ie(uint8_t out[22])
{
	out[0] = 48u;
	out[1] = 20u;
	out[2] = 1u; out[3] = 0u;
	out[4] = 0x00u; out[5] = 0x0fu; out[6] = 0xacu; out[7] = 4u; /* CCMP group */
	out[8] = 1u; out[9] = 0u;
	out[10] = 0x00u; out[11] = 0x0fu; out[12] = 0xacu; out[13] = 4u; /* CCMP pairwise */
	out[14] = 1u; out[15] = 0u;
	out[16] = 0x00u; out[17] = 0x0fu; out[18] = 0xacu; out[19] = 2u; /* PSK AKM */
	out[20] = 0x00u; out[21] = 0x00u;
}

static inline void
venice_wpa2_zero(struct venice_wpa2_ctx *ctx)
{
	if (!ctx) return;
	venice_wpa2_wipe(ctx, sizeof(*ctx));
}

static inline int
venice_wpa2_init_pmk(struct venice_wpa2_ctx *ctx, const uint8_t aa[6], const uint8_t spa[6],
    const uint8_t pmk[32], const uint8_t snonce[32])
{
	if (!ctx || !aa || !spa || !pmk || !snonce) return VENICE_WPA2_ERR_INVAL;
	venice_wpa2_zero(ctx);
	memcpy(ctx->aa, aa, 6u);
	memcpy(ctx->spa, spa, 6u);
	memcpy(ctx->pmk, pmk, 32u);
	memcpy(ctx->snonce, snonce, 32u);
	venice_wpa2_build_rsn_ie(ctx->rsn_ie);
	ctx->have_pmk = true;
	ctx->active = true;
	return VENICE_WPA2_OK;
}

static inline int
venice_wpa2_init_psk(struct venice_wpa2_ctx *ctx, const uint8_t aa[6], const uint8_t spa[6],
    const uint8_t *ssid, size_t ssid_len, const uint8_t *pass, size_t pass_len,
    const uint8_t snonce[32])
{
	if (!ctx || !aa || !spa || !ssid || ssid_len == 0u || ssid_len > 32u ||
	    !pass || pass_len < 8u || pass_len > 63u || !snonce) {
		return VENICE_WPA2_ERR_INVAL;
	}
	uint8_t pmk[32];
	int rc = venice_pbkdf2_sha1(pass, pass_len, ssid, ssid_len,
	    VENICE_WPA2_PBKDF2_ITERS, pmk, sizeof(pmk));
	if (rc == VENICE_WPA2_OK) {
		rc = venice_wpa2_init_pmk(ctx, aa, spa, pmk, snonce);
	}
	venice_wpa2_wipe(pmk, sizeof(pmk));
	return rc;
}

static inline void
venice_wpa2_sign_eapol(const uint8_t kck[16], uint8_t *eth, size_t eth_len)
{
	uint8_t digest[20];
	memset(eth + 14u + 4u + 77u, 0, VENICE_WPA2_MIC_LEN);
	venice_hmac_sha1(kck, VENICE_WPA2_KCK_LEN, eth + 14u, eth_len - 14u, digest);
	memcpy(eth + 14u + 4u + 77u, digest, VENICE_WPA2_MIC_LEN);
	venice_wpa2_wipe(digest, sizeof(digest));
}

static inline bool
venice_wpa2_verify_eapol_mic(const uint8_t kck[16], const uint8_t *eth, size_t eth_len)
{
	uint8_t copy[384], digest[20];
	size_t eapol_len = eth_len - 14u;
	if (eapol_len < 4u + VENICE_WPA2_KEY_BODY_MIN || eapol_len > sizeof(copy)) {
		return false;
	}
	memcpy(copy, eth + 14u, eapol_len);
	const uint8_t *rx_mic = eth + 14u + 4u + 77u;
	memset(copy + 4u + 77u, 0, VENICE_WPA2_MIC_LEN);
	venice_hmac_sha1(kck, VENICE_WPA2_KCK_LEN, copy, eapol_len, digest);
	bool ok = venice_wpa2_ct_eq(rx_mic, digest, VENICE_WPA2_MIC_LEN);
	venice_wpa2_wipe(digest, sizeof(digest));
	return ok;
}

static inline uint16_t
venice_wpa2_emit_eapol_hdr(uint8_t *out, const uint8_t dst[6], const uint8_t src[6],
    uint16_t kinfo, const uint8_t replay[8], const uint8_t nonce[32],
    const uint8_t *kdata, uint16_t kdata_len)
{
	uint16_t body_len = (uint16_t)(VENICE_WPA2_KEY_BODY_MIN + kdata_len);
	uint16_t total_len = (uint16_t)(14u + 4u + body_len);
	memset(out, 0, total_len);
	memcpy(out, dst, 6u);
	memcpy(out + 6u, src, 6u);
	out[12] = 0x88u;
	out[13] = 0x8eu;
	out[14] = 2u; /* 802.1X-2004 */
	out[15] = 3u; /* EAPOL-Key */
	venice_wpa2_wbe16(out + 16u, body_len);
	uint8_t *k = out + 18u;
	k[0] = VENICE_WPA2_DESC_TYPE_RSN;
	venice_wpa2_wbe16(k + 1u, kinfo);
	venice_wpa2_wbe16(k + 3u, VENICE_WPA2_TK_LEN);
	memcpy(k + 5u, replay, 8u);
	if (nonce) memcpy(k + 13u, nonce, 32u);
	venice_wpa2_wbe16(k + 93u, kdata_len);
	if (kdata_len > 0u && kdata) memcpy(k + 95u, kdata, kdata_len);
	return total_len;
}

/* Parse GTK KDE (DD len 00-0f-ac 01 keyid|tx rsv gtk[16..32]) from unwrapped Key Data. */
static inline bool
venice_wpa2_extract_gtk(const uint8_t *kdata, size_t len,
    uint8_t *out_gtk, uint8_t *out_len, uint8_t *out_id)
{
	size_t pos = 0u;
	while (pos + 2u <= len) {
		uint8_t eid = kdata[pos];
		uint8_t elen = kdata[pos + 1u];
		pos += 2u;
		if (eid == 0xddu && elen == 0u) break; /* padding */
		if (pos + elen > len) break;
		if (eid == 0xddu && elen >= 6u + 16u &&
		    kdata[pos] == 0x00u && kdata[pos + 1u] == 0x0fu &&
		    kdata[pos + 2u] == 0xacu && kdata[pos + 3u] == 1u) {
			uint8_t glen = (uint8_t)(elen - 6u);
			if (glen > VENICE_WPA2_GTK_MAX_LEN) return false;
			*out_id = (uint8_t)(kdata[pos + 4u] & 0x03u);
			*out_len = glen;
			memcpy(out_gtk, kdata + pos + 6u, glen);
			return true;
		}
		pos += elen;
	}
	return false;
}

/* Process an inbound Ethernet EAPOL-Key frame (M1 or M3).
 * Produces M2 or M4 in reply_out; on M3 success sets *port_ready_out = true. */
static inline int
venice_wpa2_handle_eapol(struct venice_wpa2_ctx *ctx, const uint8_t *eth, size_t len,
    uint8_t *reply_out, size_t reply_cap, uint16_t *reply_len_out,
    uint8_t tk_out[16], uint8_t gtk_out[16], uint8_t *gtk_id_out, bool *port_ready_out)
{
	if (port_ready_out) *port_ready_out = false;
	if (reply_len_out) *reply_len_out = 0u;
	if (!ctx || !ctx->active || !ctx->have_pmk || !eth || !reply_out) {
		return VENICE_WPA2_ERR_STATE;
	}
	if (len < VENICE_WPA2_EAPOL_HDR_LEN + VENICE_WPA2_KEY_BODY_MIN || len > 398u) {
		return VENICE_WPA2_ERR_MSGSIZE;
	}
	if (eth[12] != 0x88u || eth[13] != 0x8eu || eth[15] != 3u) {
		return VENICE_WPA2_ERR_PROTO;
	}
	uint16_t body_len = venice_wpa2_be16(eth + 16u);
	if (body_len < VENICE_WPA2_KEY_BODY_MIN || (size_t)(18u + body_len) > len) {
		return VENICE_WPA2_ERR_MSGSIZE;
	}
	const uint8_t *k = eth + 18u;
	if (k[0] != VENICE_WPA2_DESC_TYPE_RSN) {
		return VENICE_WPA2_ERR_PROTO;
	}
	uint16_t kinfo = venice_wpa2_be16(k + 1u);
	if ((kinfo & VENICE_WPA2_KI_PAIRWISE) == 0u ||
	    (kinfo & VENICE_WPA2_KI_DESC_VER_MASK) != VENICE_WPA2_KI_DESC_HMAC_AES) {
		return VENICE_WPA2_ERR_PROTO;
	}
	uint16_t kdlen = venice_wpa2_be16(k + 93u);
	if ((size_t)(95u + kdlen) > (size_t)body_len) {
		return VENICE_WPA2_ERR_MSGSIZE;
	}
	const uint8_t *replay_bytes = k + 5u;
	uint64_t replay = venice_wpa2_be64(replay_bytes);
	if (ctx->have_replay && replay <= ctx->last_replay) {
		return VENICE_WPA2_ERR_REPLAY;
	}
	bool ack = (kinfo & VENICE_WPA2_KI_ACK) != 0u;
	bool mic = (kinfo & VENICE_WPA2_KI_MIC) != 0u;
	bool inst = (kinfo & VENICE_WPA2_KI_INSTALL) != 0u;
	bool sec = (kinfo & VENICE_WPA2_KI_SECURE) != 0u;
	bool enc = (kinfo & VENICE_WPA2_KI_ENCRYPTED_DATA) != 0u;
	size_t frame_exact = (size_t)(18u + body_len);

	if (ack && !mic) {
		/* Message 1/4: ANonce -> derive PTK -> send M2 with RSN IE + MIC */
		if (reply_cap < 18u + VENICE_WPA2_KEY_BODY_MIN + sizeof(ctx->rsn_ie)) {
			return VENICE_WPA2_ERR_MSGSIZE;
		}
		memcpy(ctx->anonce, k + 13u, VENICE_WPA2_NONCE_LEN);
		venice_wpa2_derive_ptk(ctx->pmk, ctx->aa, ctx->spa, ctx->anonce, ctx->snonce, ctx->ptk);
		ctx->have_ptk = true;
		ctx->last_replay = replay;
		ctx->have_replay = true;
		ctx->m1_done = true;
		uint16_t m2_ki = VENICE_WPA2_KI_DESC_HMAC_AES | VENICE_WPA2_KI_PAIRWISE | VENICE_WPA2_KI_MIC;
		uint16_t m2_len = venice_wpa2_emit_eapol_hdr(reply_out, ctx->aa, ctx->spa, m2_ki,
		    replay_bytes, ctx->snonce, ctx->rsn_ie, (uint16_t)sizeof(ctx->rsn_ie));
		venice_wpa2_sign_eapol(ctx->ptk, reply_out, m2_len);
		if (reply_len_out) *reply_len_out = m2_len;
		return VENICE_WPA2_OK;
	}
	if (ack && mic && inst && sec) {
		/* Message 3/4: verify MIC, unwrap GTK, install PTK+GTK, send M4 */
		if (!ctx->m1_done || !ctx->have_ptk) {
			return VENICE_WPA2_ERR_STATE;
		}
		if (!venice_wpa2_verify_eapol_mic(ctx->ptk, eth, frame_exact)) {
			return VENICE_WPA2_ERR_AUTH;
		}
		if (reply_cap < 18u + VENICE_WPA2_KEY_BODY_MIN) {
			return VENICE_WPA2_ERR_MSGSIZE;
		}
		if (enc && kdlen > 0u) {
			uint8_t plain[256];
			int urc = venice_aes_kw_unwrap(ctx->ptk + VENICE_WPA2_KCK_LEN,
			    k + 95u, kdlen, plain, sizeof(plain));
			if (urc != VENICE_WPA2_OK) {
				venice_wpa2_wipe(plain, sizeof(plain));
				return urc;
			}
			uint8_t glen = 0u, gid = 0u;
			if (!venice_wpa2_extract_gtk(plain, kdlen - 8u, ctx->gtk, &glen, &gid)) {
				venice_wpa2_wipe(plain, sizeof(plain));
				return VENICE_WPA2_ERR_PROTO;
			}
			ctx->gtk_len = glen;
			ctx->gtk_id = gid;
			ctx->have_gtk = true;
			venice_wpa2_wipe(plain, sizeof(plain));
		}
		ctx->last_replay = replay;
		ctx->have_replay = true;
		ctx->m3_done = true;
		ctx->port_open = true;
		if (tk_out) memcpy(tk_out, ctx->ptk + VENICE_WPA2_KCK_LEN + VENICE_WPA2_KEK_LEN, 16u);
		if (gtk_out && ctx->have_gtk) memcpy(gtk_out, ctx->gtk, 16u);
		if (gtk_id_out) *gtk_id_out = ctx->gtk_id;
		uint16_t m4_ki = VENICE_WPA2_KI_DESC_HMAC_AES | VENICE_WPA2_KI_PAIRWISE |
		    VENICE_WPA2_KI_MIC | VENICE_WPA2_KI_SECURE;
		uint16_t m4_len = venice_wpa2_emit_eapol_hdr(reply_out, ctx->aa, ctx->spa, m4_ki,
		    replay_bytes, NULL, NULL, 0u);
		venice_wpa2_sign_eapol(ctx->ptk, reply_out, m4_len);
		if (reply_len_out) *reply_len_out = m4_len;
		if (port_ready_out) *port_ready_out = true;
		return VENICE_WPA2_OK;
	}
	return VENICE_WPA2_ERR_PROTO;
}

#endif /* VENICE_FIG_WPA2_H */
