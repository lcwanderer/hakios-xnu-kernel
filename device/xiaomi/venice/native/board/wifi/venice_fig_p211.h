/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fig v2 (WCN8841) v211 WMI_INIT stock resource counts (num_peers / num_tids)
 * and RDDM Q6-SRAM crash-context dump offset helpers.
 *
 * Verified against stock qca_cld3_fig_v2.ko:
 *   - wma_init_max_no_of_peers @ 0x3a6dc8..0x3a6e54:
 *     caps max_no_of_peers at 0x20 (32) for Fig and stores at wma + 0xe40.
 *   - wma_set_default_tgt_config @ 0x3a6ec0..0x3a6f20 and
 *     wma_update_num_peers_tids @ 0x3abb58..0x3abbb0:
 *     num_peers = num_vdevs + max_no_of_peers + 2   (39 for gNumVdevs=5)
 *     num_tids  = (num_vdevs + max_no_of_peers) * 2 + 4  (78 for gNumVdevs=5)
 *     (The mov w9,#1 at 0x3a6efc / 0x3abb90 is only the NULL-wma fallback.)
 *
 * Verified against r1395 RDDM directory & amss20.bin PT_LOAD VAs:
 *   - Q6-SRAM (base=0x01400000) starts at rddm_off = msg_off + 0x50 (0x358),
 *     yielding VA - rddm_off = 0x013ffca8 (matching 0x12929f->0x01528f47 and
 *     0x157130->0x01556dd8).
 *
 * Pure inline helpers only (<stdbool.h>, <stddef.h>, <stdint.h>): zero MMIO,
 * zero sleep, zero libc/memcpy/memset, zero float/SIMD, zero logging, zero
 * SSID/passphrase/key/MAC bytes.
 */
#ifndef VENICE_FIG_P211_H
#define VENICE_FIG_P211_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VENICE_P211_INIT_PEERS_TIDS   (1u << 0) /* 0x01 */
#define VENICE_P211_RDDM_CTX          (1u << 1) /* 0x02 */
#define VENICE_P211_MASK              0x03u
#define VENICE_P211_DEFAULT_MASK      VENICE_P211_MASK

#define VENICE_P211_WMI_CMD_INIT      0x0001u
#define VENICE_P211_WMI_TLV_RSRC_CFG  0x004bu
#define VENICE_P211_INIT_RC_OFF       44u     /* 8 HTC + 4 WMI + 32 fixed_param */
#define VENICE_P211_INIT_RC_LEN       0x15cu
#define VENICE_P211_OFF_VDEVS         0x04u
#define VENICE_P211_OFF_PEERS         0x08u
#define VENICE_P211_OFF_TIDS          0x18u
#define VENICE_P211_FIG_MAX_PEERS     32u

#define VENICE_P211_RDDM_MSG_HDR_BYTES 0x50u
#define VENICE_P211_RDDM_CTX_BYTES     256u
#define VENICE_P211_RDDM_CTX_CHUNK     32u

#define VENICE_P211_INIT_FMT \
	"VENICE-WIFI6-P211-INIT: vdevs=%u peers=%u->%u tids=%u->%u\n"
#define VENICE_P211_RDDM_CTX_FMT \
	"VENICE-WIFI6-RDDM-CTX: va=0x%x off=0x%zx hex=%s\n"

static inline uint32_t
venice_p211_sanitize(uint32_t raw)
{
	return raw & VENICE_P211_MASK;
}

static inline uint16_t
venice_p211_r16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
venice_p211_r32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t
venice_p211_r64_le(const uint8_t *p)
{
	return (uint64_t)venice_p211_r32_le(p) |
	    ((uint64_t)venice_p211_r32_le(p + 4u) << 32);
}

static inline void
venice_p211_w32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t
venice_p211_stock_num_peers(uint32_t n_vdevs)
{
	return n_vdevs + VENICE_P211_FIG_MAX_PEERS + 2u;
}

static inline uint32_t
venice_p211_stock_num_tids(uint32_t n_vdevs)
{
	return (n_vdevs + VENICE_P211_FIG_MAX_PEERS) * 2u + 4u;
}

static inline bool
venice_p211_patch_wmi_init_peers_tids(uint8_t *htc_frame, uint16_t frame_len,
    uint32_t *out_vdevs, uint32_t *out_peers_old, uint32_t *out_peers_new,
    uint32_t *out_tids_old, uint32_t *out_tids_new)
{
	if (!htc_frame || frame_len < VENICE_P211_INIT_RC_OFF + 4u + VENICE_P211_INIT_RC_LEN) {
		return false;
	}
	if (venice_p211_r32_le(htc_frame + 8u) != VENICE_P211_WMI_CMD_INIT) {
		return false;
	}
	uint8_t *rc = htc_frame + VENICE_P211_INIT_RC_OFF;
	uint16_t rc_len = venice_p211_r16_le(rc);
	uint16_t rc_tag = venice_p211_r16_le(rc + 2u);
	if (rc_tag != VENICE_P211_WMI_TLV_RSRC_CFG || rc_len < VENICE_P211_INIT_RC_LEN) {
		return false;
	}
	uint32_t n_vdevs = venice_p211_r32_le(rc + VENICE_P211_OFF_VDEVS);
	if (n_vdevs < 1u || n_vdevs > 16u) {
		return false;
	}
	uint32_t peers_old = venice_p211_r32_le(rc + VENICE_P211_OFF_PEERS);
	uint32_t tids_old = venice_p211_r32_le(rc + VENICE_P211_OFF_TIDS);
	uint32_t peers_new = venice_p211_stock_num_peers(n_vdevs);
	uint32_t tids_new = venice_p211_stock_num_tids(n_vdevs);
	venice_p211_w32_le(rc + VENICE_P211_OFF_PEERS, peers_new);
	venice_p211_w32_le(rc + VENICE_P211_OFF_TIDS, tids_new);
	if (out_vdevs) *out_vdevs = n_vdevs;
	if (out_peers_old) *out_peers_old = peers_old;
	if (out_peers_new) *out_peers_new = peers_new;
	if (out_tids_old) *out_tids_old = tids_old;
	if (out_tids_new) *out_tids_new = tids_new;
	return true;
}

static inline bool
venice_p211_rddm_ctx_offset(const uint8_t *rddm, size_t rddm_bytes,
    uint32_t *out_va, size_t *out_off)
{
	if (!rddm || rddm_bytes < 0x100u) {
		return false;
	}
	uint32_t msg_off = venice_p211_r32_le(rddm + 4u);
	uint64_t ctx_va = venice_p211_r64_le(rddm + 8u);
	uint32_t dir_off = venice_p211_r32_le(rddm + 24u);
	if (dir_off < 0x20u || (size_t)dir_off > rddm_bytes ||
	    rddm_bytes - (size_t)dir_off < 64u) {
		return false;
	}
	if (msg_off < VENICE_P211_RDDM_MSG_HDR_BYTES || (size_t)msg_off >= rddm_bytes) {
		return false;
	}
	const uint8_t *e0 = rddm + dir_off;
	static const uint8_t q6_name[8] = {
		0x51u, 0x36u, 0x2du, 0x53u, 0x52u, 0x41u, 0x4du, 0x00u /* "Q6-SRAM\0" */
	};
	for (size_t i = 0u; i < 8u; i++) {
		if (e0[16u + i] != q6_name[i]) {
			return false;
		}
	}
	uint64_t q6_base = venice_p211_r64_le(e0 + 0u);
	uint64_t q6_size = venice_p211_r64_le(e0 + 8u);
	if (ctx_va < q6_base || (ctx_va - q6_base) >= q6_size) {
		return false;
	}
	size_t rel = (size_t)(ctx_va - q6_base);
	size_t q6_sram_off = (size_t)msg_off + VENICE_P211_RDDM_MSG_HDR_BYTES;
	if (q6_sram_off > rddm_bytes || rel > rddm_bytes - q6_sram_off) {
		return false;
	}
	size_t off = q6_sram_off + rel;
	if (rddm_bytes - off < VENICE_P211_RDDM_CTX_BYTES) {
		return false;
	}
	if (out_va) *out_va = (uint32_t)ctx_va;
	if (out_off) *out_off = off;
	return true;
}

#endif /* VENICE_FIG_P211_H */
